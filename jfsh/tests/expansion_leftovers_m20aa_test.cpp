// M20 phase 20aa: the expansion leftovers 20y found (TODO.md's Left list).
// An operand's tokens: GLOB_SUBST no longer applies to its words, which
// keep their marks when split, counted, sorted, quoted or modified, and
// which no separator matches; a nested split of nothing in double quotes;
// (P) of an unset name; subscripts zsh can't read; an assignment's value
// before its subscript; a scalar's (w) ranges; KSH_ARRAYS' empty array.
// Expected values from zsh 5.9 (`zsh -f`).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(Shell& sh, const std::string& script, strv out, strv err = {}) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// A directory with a1 a2 ab in it.
struct Files {
  Files() {
    for (const char* f : {"a1", "a2", "ab"})
      t.file(f, "", test::sf::perms::owner_read | test::sf::perms::owner_write);
  }

  TempDir t;
};

// An operand's words keep their own tokens, GLOB_SUBST no longer applies
// to them (zsh's multsub, then `globsubst = 0`): (Q), (e), (z), (%) leave
// `a*`; (A) with no assignment, and (u) leaving one of several, make one
// element zsh puts in the word untokenized.
TEST(ExpansionLeftoversM20aa, OperandsIgnoreGlobSubst) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; setopt globsubst; u=; p='a*'; a=('a*' 'a*'); b=('a*' 'a*' 'b1')\n"
         "print -r -- ${(Q)u:-a*} ${(e)u:-a*} ${(z)u:-a*} ${(%)u:-a*}\n"
         "print -r -- ${(Q)+ea:-a* b?} ${(Q)u:-$p} ${(A)u:-'a*'}\n"
         "print -r -- ${u:-a*} ${u:-$p} ${~u:-'a*'}\n"
         "print -r -- ${(A)p#x} ${(A)+p#x} ${(A)p} ${(A)~p} x${(A)p}\n"
         "print -r -- ${(A)p:-x} ${(Ae)p} ${(A)p//x/y} ${(A)=p}\n"
         "print -r -- ${(A)u:-a*}\n"
         "print -r -- ${(u)a} x${(u)a} ${~${(u)a}}\n"
         "print -r -- ${(u)b})",
         "a* a* a* a*\n"
         "a* b? a* a*\n"
         "a1 a2 ab a1 a2 ab a1 a2 ab\n"
         "a* a* a* a* xa*\n"
         "a* a* a* a*\n"
         "a1 a2 ab\n"
         "a* xa* a1 a2 ab\n"
         "a1 a2 ab b1\n");
}

// Under SH_WORD_SPLIT an operand is split into words where it is
// unquoted (zsh's multsub): `${#u:-x a*}` counts them, and a nested one's
// words keep their pattern characters through an outer split and sort.
TEST(ExpansionLeftoversM20aa, ShWordSplitOperandIsWords) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "setopt shwordsplit; e=\n"
         "print -r -- ${#u:-x a*} ${#u:-x a b} ${#u:-\"x y\" z} \"${#u:-x a*}\"\n"
         "print -r -- ${#${=e}:-x a*} ${(@)#${u:-$e}:-x a*} ${#${u:-\"x y\" a*}}\n"
         "print -r -- ${(c)#u:-x y} ${(w)#u:-x y} ${#u:-\"\"}\n"
         "(cd " + t.path.string() + "; print -r -- ${(o)${u:-x a*}}; print -rl -- ${(o)${u:-\"x y\" a*}} ${${u:-\"x y\" a*}})\n"
         "(cd " + t.path.string() + "; HOME=/h; print -r -- ${(e)u:-~/a*} ${#u:-{a,b}1 x}; print -r -- ${(j:,:)u:-~/a1 {a,b}1} ${(q)u:-{a,b}1 ~/a1})",
         "2 3 2 4\n"
         "2 2 2\n"
         "3 2 1\n"
         "a1 a2 ab x\n"
         "a1\n"
         "a2\n"
         "ab\n"
         "x\n"
         "y\n"
         "x\n"
         "y\n"
         "a1\n"
         "a2\n"
         "ab\n"
         "/h/a* 3\n"
         "/h/a1,a1,b1 a1 b1 /h/a1\n");
}

// An operand's words sorted or made unique keep their marks.
TEST(ExpansionLeftoversM20aa, ReorderedWordsGlob) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; u=\n"
         "print -r -- ${(os: :)${u:-x a*}}\n"
         "print -r -- ${(Os: :)${u:-x a*}}\n"
         "print -r -- ${(us: :)${u:-x a* x}}\n"
         "print -r -- ${(Oas: :)${u:-x a*}}\n"
         "(print -r -- ${(o)u:-x a*}); print -r -- ${(o)u:-x \"a*\"}\n"
         "(print -r -- ${(on)u:-x a* 'b*'})\n"
         "setopt shwordsplit; print -r -- ${(o)${u:-x a*}} ${(o)u:-x a*})",
         "a1 a2 ab x\n"
         "x a1 a2 ab\n"
         "x a1 a2 ab\n"
         "a1 a2 ab x\n"
         "x a*\n"
         "a1 a2 ab x a1 a2 ab x\n",
         "jfsh:6: no matches found: x a*\n"
         "jfsh:7: no matches found: x a* b*\n");
}

// Quoting (:q, (q), (qq), (q-), (b), (D)) leaves an operand's tokens
// alone, so they still glob; :u, :l and :t keep them on the characters
// they keep.
TEST(ExpansionLeftoversM20aa, QuotingKeepsTokens) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; u=\n"
         "print -r -- ${(s: :)${u:-a*}:q} ${(q)u:-a*} ${${u:-a*}:q}\n"
         "print -r -- ${(q-)u:-a*} ${(q+)u:-a*} ${(b)u:-a*} ${(D)u:-a*}\n"
         "print -r -- ${(s: :)${u:-A*}:l} ${${u:-x/a*}:t}\n"
         "(print -r -- ${(oq)${u:-a* a?}}); (setopt shwordsplit; print -r -- ${(oq)${u:-a* a?}})\n"
         "print -r -- ${(V)u:-a*}; (print -r -- ${(q)u:-'*'a*})\n"
         "(print -r -- ${(qq)u:-a*}); (print -r -- ${(qqq)u:-a*})\n"
         "(print -r -- ${(q)u:-'x y'a*}); (print -r -- ${(s: :)${u:-a*}:u})\n"
         "(print -r -- ${${u:-a*}:u}))",
         "a1 a2 ab a1 a2 ab a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab a1 a2 ab a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab\n"
         "a*\n",
         "jfsh:5: no matches found: a*\\ a?\n"
         "jfsh:6: no matches found: \\*a*\n"
         "jfsh:7: no matches found: 'a*'\n"
         "jfsh:7: no matches found: \"a*\"\n"
         "jfsh:8: no matches found: x\\ ya*\n"
         "jfsh:8: no matches found: A*\n"
         "jfsh:9: no matches found: A*\n");
}

// A :s keeps the tokens of the text it leaves, :q those it brought in, and
// GLOB_SUBST makes a nested operand's whole text active.
TEST(ExpansionLeftoversM20aa, SubstitutedWordsKeepTokens) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; touch b1; u=; x=1; s=ab\n"
         "print -r -- ${${u:-a*}:s/a/b/} ${x:s/1/a*/:s/a/b/} ${${x:s/1/a*/}:q}\n"
         "print -r -- ${${x:s/1/a*/}:u:s/A/a/} ${(q)${x:s/1/a*/}} ${(s: :)${x:+a* x}:s/a/b/}\n"
         "print -r -- ${${u:-ab}:s/b/*/:q} ${s:s/b/*/:q}\n"
         "(print -r -- ${${u:-'a*'b?}:s/b/*/:q}); (print -r -- ${${u:-'x y'b}:s/b/*/:q})\n"
         "setopt globsubst\n"
         "print -r -- ${${u:-'a*'}} ${${u:-\"a*\"}:r} ${(L)${u:-'A*'}} ${(s: :)${u:-\"a*\" b?}}\n"
         "print -r -- ${(Q)${u:-\"a*\"}} ${~~${u:-'a*'}} \"${${u:-'a*'}}\" ${:-${u:-'a*'}}\n"
         "(print -r -- ${${u:-x'a*'}:-y})\n"
         "setopt shwordsplit; print -r -- ${${u:-a*}:s/a/b/} ${(s: :)${u:-a* x}:s/a/b/})",
         "b1 b1 a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab b1 x\n"
         "a1 a2 ab a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab a1 a2 ab a1 a2 ab b1\n"
         "a1 a2 ab a* 'a*' a*\n"
         "b1 b1 x\n",
         "jfsh:5: no matches found: a\\**?\n"
         "jfsh:5: no matches found: x\\ y*\n"
         "jfsh:9: no matches found: xa*\n");
}

// A separator never matches an operand's active pattern character.
TEST(ExpansionLeftoversM20aa, SeparatorIsNoToken) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; u=; x='a*b'\n"
         "print -r -- ${(s:*:)${u:-a*b}} ${(s:*:)u:-a*b}\n"
         "print -rl -- ${(s:*:)${u:-'a*b'}} ${(s:*:)${u:-$x}} \"${(s:*:)u:-a*b}\" ${(s:,:)${u:-a,a*}}\n"
         "(print -r -- ${(s:*:)${u:-a'*'b*c}}))",
         "ab ab\n"
         "a\n"
         "b\n"
         "a\n"
         "b\n"
         "a\n"
         "b\n"
         "a\n"
         "a1\n"
         "a2\n"
         "ab\n",
         "jfsh:4: no matches found: b*c\n");
}

// In double quotes a nested split of nothing is the empty scalar too.
TEST(ExpansionLeftoversM20aa, QuotedSplitOfNothing) {
  Shell sh;
  expect(sh,
         "x=; e=; a=(\"\")\n"
         "print -r -- \"${#${(@s:,:)x}}\" \"${#${(s:,:)x}}\" ${#${(s:,:)x}} \"${#${(@s:,:)a}}\"\n"
         "print -r -- \"${(@)${(s:,:)e}:-q}\" \"${(@)${(@s:,:)e}:-q}\" \"${(@)${(f)e}:-q}\"\n"
         "set -- \"${(@s:,:)x}\"; print -r -- $#\n"
         "set -- \"${(@)${(s:,:)e}}\"; print -r -- $#\n"
         "b=(\"${(@s:,:)x}\"); print -r -- ${#b}\n"
         "print -r -- ${#x[@]} \"${#x[*]}\" ${#${:-}[@]} \"${#a[@]}\"; f=(); print -r -- ${#f[@]}; print -r -- \"${#u[@]}\"",
         "0 0 0 0\n"
         "q q q\n"
         "1\n"
         "1\n"
         "1\n"
         "0 0 0 1\n"
         "0\n"
         "0\n");
}

// (P) of an unset name reads its text again for a name: `-`, `#` and `?`
// after it is taken (zsh's second fetchvalue), and operators go on.
TEST(ExpansionLeftoversM20aa, IndirectUnsetNameReadAgain) {
  Shell sh;
  expect(sh,
         "print -r -- ${(P)+u+x}. ${(P)+u:-x} ${(P)u:-x} ${(P)+u}\n"
         "u=v; print -r -- ${(P)+u-x} ${(P)+u#x}.\n"
         "u=v; v=2; print -r -- ${(P)+u-x} ${(P)+u#x}\n"
         "print -r -- ${(P)1-x}\n"
         "(print -r -- ${(P)+u-x}); print -r -- $?\n"
         "(print -r -- ${(P)u-x}); print -r -- $?\n"
         "(print -r -- ${(P)u#x}); print -r -- $?\n"
         "(print -r -- ${(P)u?x}); print -r -- $?\n"
         "unset u; print -r -- \"${(P)u##*/}\" \"${(P)u##}\" \"${(P)u##a b}\" \"${(P)u#%x}\" \"${(P)u##*/:-d}\"; print no\n"
         "[[ -n ${(P)TERM_X##* } ]]; print -r -- $?\n"
         "print -r -- ${(P)u#:-x} ${(P)u--}. ${(P)u-/a/b}. ${(P)u-:u}. ${(P)u?}.\n"
         "(print -r -- ${(P)u??}); (print -r -- ${(P)u:=q} $u)\n"
         "(setopt shwordsplit; print -rl -- ${(P)u:-a b} ${#${u}} ${${nosuch}-x}.)",
         ". x x 0\n"
         "x .\n"
         "2 2\n"
         "x\n"
         "2\n"
         "0\n"
         "2\n"
         "0\n"
         "2\n"
         "0\n"
         "2\n"
         "0\n"
         "    \n"
         "no\n"
         "1\n"
         "x . . . .\n"
         "q q\n"
         "a b\n"
         "0\n"
         ".\n",
         "jfsh:12: u?: parameter not set\n");
}

// Subscripts zsh's parse_subscript can't read: getopts' name is no
// identifier, math says so or `invalid subscript`, ${…} `invalid
// subscript`; an index's backslash before a bracket stays.
TEST(ExpansionLeftoversM20aa, SubscriptsZshCannotRead) {
  Shell sh;
  expect(sh,
         "(getopts a 'o[]' -a; print -r -- in $?); print -r -- $?\n"
         "(getopts a 'o[(]' -a; print -r -- in $?)\n"
         "(getopts a '1x' -a; print -r -- in $?)\n"
         "getopts a 'o[1]' -a; print -r -- $? $o\n"
         "let 'a[(]=5'; print -r -- $?\n"
         "let 'a[)]=5'; print -r -- $?\n"
         "let 'a[(]++'; print -r -- $?\n"
         "let 'x=a[(]'; print -r -- $?\n"
         "(a=(1 2); let 'x=a[(]'; print -r -- $?; let 'x=a[]'; print -r -- $?; let 'a[(]+=1'; print -r -- $?)\n"
         "(a=(1 2); (( a[]+=5 )); print -r -- $?; (( a[]++ )); print -r -- $?)\n"
         "(a=(1 2); print -r -- $(( a[] )); print -r -- in); print -r -- $?\n"
         "(s=abc; print -r -- $(( s[] )))\n"
         "(: ${a[(]::=y}); print -r -- $?\n"
         "(: ${a[)]::=y}); print -r -- $?\n"
         "(a=(1 2); print -r -- ${a[(]}); (a=(1 2); print -r -- ${a[\"(\"]})\n"
         "(a=(1 2); print -r -- ${a[)]}); (typeset -A h; print -r -- ${h[(]})\n"
         "(a[\\(]=y); (a[\\)]=y); (a[\\(1]=y)\n"
         "(: ${a[\\(]::=y})\n"
         "(x=(); x[\\(]+=y); (a=(1); a[\\(]=(y))\n"
         "a[1\\)]=y; print -r -- $? $a\n"
         "typeset -A h; h[\\(]=y; print -r -- ${(k)h}\n"
         "a=(1 2); print -r -- ${a[(r)[(]]}.",
         "0\n"
         "0 a\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "2\n"
         "2\n"
         "1\n"
         "1\n"
         "1\n"
         "0 y\n"
         "(\n",
         "jfsh:1: not an identifier: o[]\n"
         "jfsh:2: not an identifier: o[(]\n"
         "jfsh:3: not an identifier: 1x\n"
         "jfsh:5: not an identifier: a[(]\n"
         "jfsh:6: not an identifier: a[)]\n"
         "jfsh:7: not an identifier: a[(]\n"
         "jfsh:9: invalid subscript\n"
         "jfsh:9: invalid subscript\n"
         "jfsh:9: invalid subscript\n"
         "jfsh:10: invalid subscript\n"
         "jfsh:10: invalid subscript\n"
         "jfsh:11: invalid subscript\n"
         "jfsh:12: invalid subscript\n"
         "jfsh:13: invalid subscript\n"
         "jfsh:14: invalid subscript\n"
         "jfsh:15: invalid subscript\n"
         "jfsh:15: invalid subscript\n"
         "jfsh:16: invalid subscript\n"
         "jfsh:16: invalid subscript\n"
         "jfsh:17: bad math expression: operand expected at `\\('\n"
         "jfsh:17: bad math expression: operand expected at `\\)'\n"
         "jfsh:17: bad math expression: operand expected at `\\(1'\n"
         "jfsh:18: bad math expression: operand expected at `\\('\n"
         "jfsh:18: bad math expression: operand expected at `\\('\n"
         "jfsh:19: bad math expression: operand expected at `\\('\n"
         "jfsh:19: bad math expression: operand expected at `\\('\n"
         "jfsh:22: invalid subscript\n");
}

// An operand SH_WORD_SPLIT leaves one word is a scalar: its length counts
// characters, and a nested one's subscript picks them.
TEST(ExpansionLeftoversM20aa, OneWordOperandIsAScalar) {
  Shell sh;
  expect(sh,
         "(emulate sh; set -- one; x=ab; y=\"p q\"\n"
         "print -r -- ${#1:-x} ${#2:-two} ${#2-two} ${#1+two} ${#x:+abcd}\n"
         "print -r -- ${#u:-\"a b\"} ${#u-\"a b\"c} ${#u:-$y x} ${#u:- a} ${#u:- }\n"
         "[ ${#u:-abc} -gt 2 ] && print long)\n"
         "(emulate ksh; x=ab; print -r -- ${#x:+abcd} ${#u-abc})\n"
         "(setopt shwordsplit; p='a b'\n"
         "print -r -- ${${u:-\"a b\"}[1]} ${#${u:-abc}} ${${u:-abc}[1]} ${#${u:-\"a b\"}} ${${u-{a,b}1}[2]}\n"
         "IFS=; print -r -- ${#u:-$p x})",
         "3 3 3 3 4\n"
         "3 4 3 1 0\n"
         "long\n"
         "4 3\n"
         "a 3 a 3 b1\n"
         "5\n");
}

// `<` and `>` are tokens only in a numeric glob: `<user@host>` is quoted.
TEST(ExpansionLeftoversM20aa, AngleBracketsAreText) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; u=\n"
         "print -r -- ${(q)u:-<user@host>} ${(q-)u:-foo>bar} ${${u:-<none>}:q} ${(q+)u:-<a>}\n"
         "print -r -- ${(b)u:-<a>} ${(D)u:-<a>} ${(q)u:-a<b} ${(q)u:-a<-} ${(qq)u:-<n>}\n"
         "print -r -- ${(q)u:-a<1-2>} ${(q)u:-a<->} ${(q)u:-a'<'1-2>} ${(s:<:)${u:-a<b}}\n"
         "(print -r -- ${(q)u:-a<1-2>b}))",
         "\\<user@host\\> 'foo>bar' \\<none\\> '<a>'\n"
         "\\<a\\> \\<a\\> a\\<b a\\<- '<n>'\n"
         "a1 a2 a1 a2 a\\<1-2\\> a b\n",
         "jfsh:5: no matches found: a<1-2>b\n");
}

// The name (D) puts in, and any letters of the word, leave the tokens be.
TEST(ExpansionLeftoversM20aa, TokensBesideADirectoryName) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(setopt nonomatch; u=; hash -d Good=/x/foo GH=/x GHIJKLMNOPRSTVWYZ=/y\n"
         "print -r -- ${(D)u:-/x/foo/a*} ${(D)u:-/x/b*} ${(D)u:-/y/a*} ${(D)u:-/x/foo/'a*'})\n"
         "(cd " + t.path.string() + "; touch GHIJKLMNOPRSTVWYZ1; print -r -- ${(q)u:-GHIJKLMNOPRSTVWYZ*})",
         "~Good/a* /x/b* /y/a* ~Good/a\\*\n"
         "GHIJKLMNOPRSTVWYZ1\n");
}

// A modifier keeps the marks of the part it keeps, whatever the others'
// text.
TEST(ExpansionLeftoversM20aa, ModifiersKeepTheRightMarks) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "(cd " + t.path.string() + "; u=\n"
         "print -r -- ${${u:-a*/'a*'}:t} ${${u:-a*.'a*'}:e}\n"
         "print -r -- ${${u:-\"a*\"/a*}:t} ${${u:-\"a*\".a*}:e} ${${u:-a*/}:t}\n"
         "print -r -- ${${u:-a*/'a*'}:h} ${${u:-a*.'a*'}:r} ${${u:-'a*'/a*}:h}\n"
         "print -r -- ${${u:-a*}:a:t} ${${u:-'a*'}:a:t} ${(L)${u:-'A*'}})",
         "a* a*\n"
         "a1 a2 ab a1 a2 ab a1 a2 ab\n"
         "a1 a2 ab a1 a2 ab a*\n"
         "a1 a2 ab a* a*\n");
}

// A blank at either end of an operand split at once still cuts it from the
// text beside it; a multibyte $IFS character splits whole.
TEST(ExpansionLeftoversM20aa, EdgeBlanksAndWideSeparators) {
  Shell sh;
  expect(sh,
         "(setopt shwordsplit\n"
         "print -rl -- pre${(U)u:- a b }post\n"
         "print -rl -- pre${(L)u:- a}post pre${(L)u:-a }post pre${(q)u:- }post\n"
         "print -rl -- pre${(j:,:)u:- a b }post pre${#u:- a b }post pre${(o)u:- b a }post\n"
         "LC_ALL=en_US.UTF-8; IFS=é; print -r -- ${(qq)u:-aèb} ${(j:,:)u:-cèb} ${(j:,:)u:-céb} ${u:-cèb})\n"
         "h=1; print -rl -- x${(@s: :)=h:+ a b}y; (setopt shwordsplit; print -rl -- x${(@s: :)h:+ a b}y x${(@s:,:)h:+ a b}y)",
         "pre\n"
         "A\n"
         "B\n"
         "post\n"
         "pre\n"
         "apost\n"
         "prea\n"
         "post\n"
         "pre\n"
         "''post\n"
         "prea,bpost\n"
         "pre2post\n"
         "pre\n"
         "a\n"
         "b\n"
         "post\n"
         "'aèb' cèb c,b cèb\n"
         "xa\n"
         "by\n"
         "xa\n"
         "by\n"
         "xa\n"
         "by\n");
}

// An operand's quotes are gone one level out: a split there cuts its
// quoted text too, and the pieces keep its tokens.
TEST(ExpansionLeftoversM20aa, QuotesGoWithTheNesting) {
  Files f;
  TempDir& t = f.t;
  Shell sh;
  expect(sh,
         "u=; p=\"vim -u x\"\n"
         "print -rl -- ${${=${u:-\"vim -u NONE\"}}[1]} ${${=${u:-$p}}[1]} ${#${=${u:-\"-O2 -g\"}}}\n"
         "cmd=(${(u)${=${u:-\"-O2 -g -O2\"}}}); print -r -- $#cmd $cmd\n"
         "for f in ${(o)${=${u:-\"c b a\"}}}; do print -r -- \"<$f>\"; done\n"
         "(setopt shwordsplit; print -rl -- ${${${u:-\"less -R\"}}[1]} ${(j:,:)${${u:-\"a b\" c}}} ${(qq)${${u:-\"a b\"}}})\n"
         "(cd " + t.path.string() + "; print -r -- ${=${u:-\"x a\"*}}; print -r -- ${(o)${=${u:-\"x a\"*}}})\n"
         "(setopt shwordsplit; p=$'a\\nb'; print -r -- ${(z)${(F)u:-$p}} ${(z)p})",
         "vim\n"
         "vim\n"
         "2\n"
         "2 -O2 -g\n"
         "<a>\n"
         "<b>\n"
         "<c>\n"
         "less\n"
         "a,b,c\n"
         "'a'\n"
         "'b'\n"
         "x a1 a2 ab\n"
         "a1 a2 ab x\n"
         "a b a b\n");
}

// So a nested operand's word a modifier empties is no word, quoted or
// from braces.
TEST(ExpansionLeftoversM20aa, EmptiedNestedWordsGo) {
  Shell sh;
  expect(sh,
         "u=; f=(a b.c)\n"
         "a=(${${u:-\"Makefile\"}:e}); print -r -- $#a; a=(${${u:-{foo.c,bar.h,Makefile}}:e}); print -r -- $#a $a\n"
         "a=(${${u:-\"${f[@]}\"}:e}); print -r -- $#a $a; a=(${${u:-{.zshrc,a.b}}:r}); print -r -- $#a $a\n"
         "a=(${${u:-\"/\" \"a/b\"}:t}); print -r -- $#a $a; a=(${${u:-\"\"}}); print -r -- $#a; a=(${u:-\"\"}); print -r -- $#a\n"
         "print -rl -- ${${u:-\"Makefile\"}:e} end \"${${u:-\"Makefile\"}:e}\" end\n"
         "(setopt shwordsplit; IFS=:; a=(b \"\" a); print -rl -- ${(o)u:-\"${a[@]}\"} end ${(q)u:-\"\" b} end)\n"
         "a=(${${u:-{a,\"\",b}}:u}); print -r -- $#a; a=(${u:-{a,,b}}); print -r -- $#a; a=(${(q)u:-{a,,b}}); print -r -- $#a $a; a=(${(o)u:-{b,,a}}); print -r -- $#a $a",
         "0\n"
         "2 c h\n"
         "1 c\n"
         "1 a\n"
         "1 b\n"
         "0\n"
         "1\n"
         "end\n"
         "\n"
         "end\n"
         "a\n"
         "b\n"
         "\n"
         "end\n"
         "\\ b\n"
         "end\n"
         "2\n"
         "2\n"
         "3 a '' b\n"
         "2 a b\n");
}

// One word is an array for (A) and after a command substitution; an (s),
// (f) or (z) that splits nothing leaves a scalar.
TEST(ExpansionLeftoversM20aa, OneElementArrays) {
  Shell sh;
  expect(sh,
         "u=; x=abc\n"
         "(setopt shwordsplit; print -r -- ${${(A)u:-abc}[1]} ${${u:-$(print abc)}[1]} ${#u:-$(print abc)} ${#u:-$x})\n"
         "print -r -- ${${(A)x}[1]} ${#${(A)u}} ${#u:-$(print abc)} ${#u:-\"$(print abc)\"} ${${u:-$(print abc)}[1]}\n"
         "print -r -- ${${(s:,:)x}[1]} ${#${(f)x}} \"${${(s:,:)x}[1]}\" ${${(As:,:)x}[1]}\n"
         "print -r -- ${(s:-:)u:-2024-01-02}; print -rl -- ${(s:-:)${u:-\"a-b\"}}; (setopt shwordsplit; print -r -- ${(s:-:)u:-a-b})\n"
         "setopt nonomatch; print -r -- ${(qq)u:-Z*Zk*GHIJKLMNOPRSTVWYZZk?Zk}",
         "abc abc 1 3\n"
         "abc 0 1 3 abc\n"
         "a 3 a abc\n"
         "2024-01-02\n"
         "a\n"
         "b\n"
         "a b\n"
         "'Z*Zk*GHIJKLMNOPRSTVWYZZk?Zk'\n");
}

// Whether one word is an array for an outer ${…}, as zsh's LF_ARRAY: (z)
// leaves what the value was; a join, (s), (f), ${=x} and SH_WORD_SPLIT
// make it a scalar, (A) an array; `$(…)`, $@ and arrays are ones.
TEST(ExpansionLeftoversM20aa, OneWordArrayOrScalar) {
  Shell sh;
  expect(sh,
         "u=; a=(abc); x=abc; set -- abc\n"
         "print -r -- ${${(z)$(print abc)}[1]} ${#${(z)$(print abc)}} ${${(z)a}[1]} ${#${(z)@}} \"${${(@z)a}[1]}\" \"${#${(@z)a}}\"\n"
         "[[ ${${(z)$(print abc)}[1]} == abc ]]; print -r -- $? ${${(z)$(print ab cd)}[2]} ${#${(z)$(print)}} ${${(z)x}[1]} ${#${(z)\"$(print abc)\"}}\n"
         "print -r -- ${${(s:,:)a}[1]} ${#${(f)$(print abc)}} ${${=a}[1]} ${#${=x}} ${${(@s:,:)@}[1]} ${${(j:,:)a}[1]} ${${(F)$(print abc)}[1]} \"${${(@f)a}[1]}\"\n"
         "print -r -- ${${(A)x}[1]} ${${(zA)x}[1]} ${${(s:,:A)x}[1]} ${${(o)a}[1]} ${${(u)$(print abc)}[1]} ${${(U)a}[1]} ${${a}[1]}\n"
         "print -r -- ${${u:-$a}[1]} ${#u:-\"${a[@]}\"} ${#u:-\"$x\"} ${${\"${a[@]}\"}[1]} \"${${u:-\"${a[@]}\"}[1]}\" ${#x[@]}\n"
         "(setopt shwordsplit; print -r -- ${${a}[1]} ${${(A)a}[1]} ${${(@)@}[1]} ${${(z)a}[1]} ${#${u:-$(print abc)}} \"${${(@)a}[1]}\" \"${#${(z)@}}\")\n"
         "(emulate ksh; a=(x y); b=(); print -rl -- ${(A)a} ${#${(A)a}} ${(A)+b} ${+b})",
         "abc 1 abc 1 abc 1\n"
         "0 cd 0 a 3\n"
         "a 3 a 3 a a a a\n"
         "abc abc abc abc abc ABC abc\n"
         "abc 1 3 abc abc 3\n"
         "a abc a a 1 abc 1\n"
         "x\n"
         "y\n"
         "2\n"
         "1\n"
         "0\n");
}

// An operand's quoted empty words in an array stay words (zsh's Nularg).
TEST(ExpansionLeftoversM20aa, QuotedEmptyWordsOfOperands) {
  Shell sh;
  expect(sh,
         "u=; f=('' x ''); g=(\"\")\n"
         "a=(${${u:-\"${f[@]}\"}}); print -r -- $#a; a=(${${u:-\"${f[@]}\"}:t}); print -r -- $#a ${#${u:-\"${f[@]}\"}}\n"
         "print -rl -- ${(o)u:-\"${f[@]}\"} . ${(q)u:-\"${f[@]}\"} . ${(qq)${u:-\"${f[@]}\"}} . ${${u:-\"${f[@]}\"}:1:1}\n"
         "a=(${(j: :)u:-\"${g[@]}\"}); print -r -- $#a; print -r -- ${#u:-\"${g[@]}\"} ${#${u:-\"${g[@]}\"}}\n"
         "(setopt shwordsplit; a=(${${u:-\"\" b}}); print -r -- $#a; a=(x${${u:-\"\" b}}y); print -rl -- $#a $a)",
         "3\n"
         "3 3\n"
         "x\n"
         "\n"
         "\n"
         ".\n"
         "\n"
         "x\n"
         "\n"
         ".\n"
         "''\n"
         "'x'\n"
         "''\n"
         ".\n"
         "x\n"
         "1\n"
         "1 1\n"
         "2\n"
         "2\n"
         "x\n"
         "by\n");
}

// One word of a quoted `"${a[@]}"` is an array's, but goes when an
// operator empties it, as a scalar would.
TEST(ExpansionLeftoversM20aa, OneWordOfAQuotedList) {
  Shell sh;
  expect(sh,
         "u=; o=(git); set -- git\n"
         "f() { print -rn -- $#; print -r -- \"<${(j:|:)@}>\"; }\n"
         "a=(${(M)\"${o[@]}\":#[0-9]*}); f \"${a[@]}\"; a=(${\"${o[@]}\":#git}); f \"${a[@]}\"; f ${\"${o[@]}\"#git} ${\"${@}\"//[a-z]/}\n"
         "f ${\"${@:t}\":#git} ${\"${(@)o}\":e} ${(M)${(U)\"${o[@]}\"}:#x*} ${\"${o[@]}\":#git} last\n"
         "for i in ${\"${o[@]}\":#git} ${\"${@}\":e}; do print -r -- \"<$i>\"; done; ${\"${o[@]}\":#git} print -r -- hi\n"
         "o=(\"\" git); a=(${\"${o[@]}\"}); f \"${a[@]}\"\n"
         "o=(git); print -r -- ${${\"${o[@]}\"}[1]} ${\"${o[@]}\"[1]} ${#${\"${o[@]}\"}} \"${(k)\"${o[@]}\"[(r)g*]}\" ${(k)${o}[(r)g*]}\n"
         "(emulate sh; print -r -- ${${u:-\"${o[@]}\"}[(i)b]} ${#u:-\"${o[@]}\"}; x=\" abc\"; y=\"abc \"; print -r -- ${#u:-$x} ${#u:-$y} ${#u:-\"$x\"})\n"
         "(setopt shwordsplit; o=(\"\" git); print -r -- ${${u:-$o}[1]} ${#${u:-$o}} ${${u:-$o}:0:1})",
         "0<>\n"
         "0<>\n"
         "0<>\n"
         "1<last>\n"
         "hi\n"
         "2<|git>\n"
         "git git 1 git git\n"
         "1 1\n"
         "1 1 4\n"
         "git 1 git\n");
}

// An assignment's value is expanded before its subscript (addvars).
TEST(ExpansionLeftoversM20aa, ValueBeforeSubscript) {
  Shell sh;
  expect(sh,
         "(a[$((1+))]=$(print RUN >&2)); print -r -- $?\n"
         "a[$(print SUB >&2)1]=$(print VAL >&2)v; print -r -- $? $a\n"
         "a[$(print SUB >&2)1]=($(print VAL >&2) x); print -r -- $? $a\n"
         "typeset -A h; h[$(print K >&2)k]=$(print V >&2)v; print -r -- ${(kv)h}\n"
         "a=(1 2 3); i=1; a[$((i++))]=$((i)); print -r -- $a $i\n"
         "a=(1 2 3); i=1; a[$((i+=1))]=$i; print -r -- $a $i",
         "1\n"
         "0 v\n"
         "0 x\n"
         "k v\n"
         "1 2 3 2\n"
         "1 1 3 2\n",
         "RUN\n"
         "jfsh:1: bad math expression: operand expected at end of string\n"
         "VAL\n"
         "SUB\n"
         "VAL\n"
         "SUB\n"
         "V\n"
         "K\n");
}

// A scalar's (w) range starts at the word and ends at the second bound's
// character, as zsh's getindex reckons it.
TEST(ExpansionLeftoversM20aa, ScalarWordRanges) {
  Shell sh;
  expect(sh,
         "s=\"a b c\"; s[(w)1,2]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)2,0]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)3,1]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)2,-1]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)-1,4]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)2,(w)3]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)9,5]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)2,3]+=z; print -r -- $s\n"
         "s=\"ab cd ef\"; s[(w)2,5]=z; print -r -- $s\n"
         "(LC_ALL=en_US.UTF-8; s=\"aé bé c\"; s[(w)2,5]=z; print -r -- $s)\n"
         "s=\"a:b:c\"; s[(ws.:.)2,4]=z; print -r -- $s\n"
         "s=\"a b c\"; s[(w)2,(ws: :)3]=z; print -r -- $s\n"
         "(setopt ksharrays; s=\"a b c\"; s[(w)1,2]=z; print -r -- $s; s=\"a b c\"; s[(w)1]=z; print -r -- $s\n"
         " s=\"a b c\"; s[(w)0]=z; print -r -- $s; s=\"a b c\"; s[(w)-1]=z; print -r -- $s\n"
         " s=\"a b c\"; s[(w)0,(w)1]=z; print -r -- $s)\n"
         "s=\"\"; s[(w)1,2]=z; print -r -- $s; s=\"a b c\"; s[2,(w)3]=z; print -r -- $s",
         "zb c\n"
         "a za b c\n"
         "a b z b c\n"
         "a z\n"
         "a b zc\n"
         "a z\n"
         "a b z\n"
         "a bz c\n"
         "ab z ef\n"
         "aé z c\n"
         "a:zc\n"
         "a z\n"
         "a z c\n"
         "a z c\n"
         "z b c\n"
         "a b z\n"
         "z c\n"
         "z\n"
         "az\n");
}

// Under KSH_ARRAYS an empty array named alone reads its unset first
// element.
TEST(ExpansionLeftoversM20aa, KshEmptyArrayIsUnset) {
  Shell sh;
  expect(sh,
         "setopt ksharrays\n"
         "a=(); x=a; print -r -- ${(P)+x} ${+a} ${a-unset} ${(P)x-unset}\n"
         "print -r -- ${a:-e} ${#a} \"${a-u}\" ${a[@]-u} ${a[0]-u} ${(P)x:-e} ${(P)#x}\n"
         "(setopt nounset; print -r -- ${a}); print -r -- $?\n"
         "print -r -- ${(t)a} ${a=z}; print -r -- ${a[@]}\n"
         "b=(); : ${b:=z}; print -r -- ${b[@]}\n"
         "a=(); [[ -v a ]]; print -r -- $?; a=(1); [[ -v a ]]; print -r -- $?\n"
         "typeset -A m; [[ -v m ]]; print -r -- $?; m[k]=1; [[ -v m ]]; print -r -- $?",
         "0 0 unset unset\n"
         "e 0 u u e 0\n"
         "1\n"
         "array z\n"
         "z\n"
         "z\n"
         "1\n"
         "0\n"
         "1\n"
         "1\n",
         "jfsh:4: a: parameter not set\n");
}

}  // namespace
}  // namespace jfsh
