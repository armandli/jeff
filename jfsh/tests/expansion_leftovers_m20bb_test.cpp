// M20 phase 20bb: the expansion leftovers 20aa found (TODO.md's Left list).
// Empty words of quoted lists (zsh's Nularg) through operators, flags and
// subscripts; an emptied array padded; flags after a length; an operand's
// list in double quotes; its tokens in patterns, assignments, subscripts,
// :a, :s and the quotings that print them; (w) at both ends of a range;
// nested splits in an assignment; a nested (P)'s name; xtrace's subscripts.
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

// An empty element of a quoted list is a word only until something works
// on its text (zsh's Nularg): what `#`, `%`, `/`, `:#` or `:e` empties goes,
// with the elements that were empty.
TEST(ExpansionLeftoversM20bb, EmptiedQuotedListsGo) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "o=(git gut); a=(${(M)\"${o[@]}\":#[0-9]*}); n \"${a[@]}\"\n"
         "o=(git \"\" ab); n ${\"${o[@]}\"#git}; n ${\"${o[@]}\"%%*}; n ${\"${o[@]}\"/git/}; n ${\"${o[@]}\":#git}\n"
         "n ${\"${o[@]}\":e}; n ${\"${o[@]}\"}; n ${\"${o[@]}\":t}; n ${(U)\"${o[@]}\"}; n ${\"${(@)o}\"#x}\n"
         "b=(git); n ${\"${o[@]}\":|b}; n ${\"${o[@]}\":^b}; n ${(V)\"${o[@]}\"}; n ${(Q)\"${o[@]}\"}\n"
         "for x in ${\"${o[@]}\"#a}; do print -rn -- \"[$x]\"; done; print\n"
         "setopt shwordsplit; n ${\"${o[@]}\"#git}; n ${\"${o[@]}\"}",
         "0 <>\n"
         "1 <ab>\n"
         "0 <>\n"
         "1 <ab>\n"
         "1 <ab>\n"
         "0 <>\n"
         "3 <git||ab>\n"
         "3 <git||ab>\n"
         "3 <GIT||AB>\n"
         "2 <git|ab>\n"
         "1 <ab>\n"
         "2 <git|git>\n"
         "2 <git|ab>\n"
         "2 <git|ab>\n"
         "[git][b]\n"
         "1 <ab>\n"
         "3 <git||ab>\n");
}

// While nothing works on it such an element is a word: one alone too,
// through a subscript, an offset, (U) or a nested ${…}; it isn't quoted by
// (q), sorts last, and pads as a character.
TEST(ExpansionLeftoversM20bb, QuotedEmptyElementsStay) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "one=(\"\"); n ${\"${one[@]}\"[@]}; n ${${:-\"${one[@]}\"}:0:1}; n ${(o)${u:-\"${one[@]}\"}[-1]}\n"
         "n ${(U)\"${one[@]}\"}; n ${(M)${\"${one[@]}\"}}; n ${(@)\"${one[@]}\"}; n ${\"${one[@]}\"#x}; n ${one}\n"
         "n ${${\"${one[@]}\"}}; n ${(q)\"${one[@]}\"}; n ${\"${one[@]}\"[1]}; n ${\"${one[@]}\":h}\n"
         "o=(x \"\" y); n ${(q)\"${o[@]}\"}; n ${(o)\"${o[@]}\"}; n ${(r:3::.:)\"${o[@]}\"}; n ${=\"${o[@]}\"}\n"
         "n ${(@s:,:)\"${o[@]}\"}; n ${\"${o[@]}\"[2]}; n ${\"${o[@]}\"[2,3]}; n ${^\"${o[@]}\"}; n ${(s:,:)\"${one[@]}\"}\n"
         "print -r -- ${#${\"${one[@]}\"[1]}} ${#${u:-\"${one[@]}\"}[1]}\n"
         "setopt shwordsplit; n ${${u:-\"${one[@]}\"}}; n ${${u:-\"${one[@]}\"}:0:1}",
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "0 <>\n"
         "0 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <.>\n"
         "3 <x||y>\n"
         "3 <x|y|>\n"
         "3 <x..|..|y..>\n"
         "3 <x||y>\n"
         "3 <x||y>\n"
         "1 <>\n"
         "2 <|y>\n"
         "3 <x||y>\n"
         "0 <>\n"
         "0 1\n"
         "0 <>\n"
         "0 <>\n");
}

// An array left with no elements is one empty scalar to the padding and
// to (q), but not with (@), [@] or ${^…} (paramsubst's YUK chunk).
TEST(ExpansionLeftoversM20bb, EmptiedArrayIsAnEmptyScalar) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "one=(git); o=(git gut); a=()\n"
         "n ${(r:3:)one:#g*}; n ${(r:3:)o:#g*}; n x${(r:3:)o:#g*}y; n ${(r:3:)a}; n ${(l:3:)\"${one[@]}\":1:1}\n"
         "n ${(r:3:)${u:-$one}:#g*}; n ${(r:3:)\"${one[@]}\":#g*}; n ${(r:3:)a[@]}; n ${(@r:3:)a}; n ${(r:3:)^a}\n"
         "n \"${(r:3:)o:#g*}\"; n ${(q)a}; n ${o:#g*}\n"
         "print -r -- ${#${(q)u:-\"${a[@]}\"}} ${#${(q)a}} ${#${(r:3:)a}} ${#${u:-\"${a[@]}\"}}\n"
         "setopt shwordsplit; n ${(r:3:)one:#g*}; n ${(r:3:)$(print git):#g*}",
         "1 <   >\n"
         "1 <   >\n"
         "1 <x   y>\n"
         "1 <   >\n"
         "1 <   >\n"
         "1 <   >\n"
         "1 <   >\n"
         "0 <>\n"
         "0 <>\n"
         "0 <>\n"
         "1 <   >\n"
         "1 <''>\n"
         "0 <>\n"
         "1 1 1 0\n"
         "1 <   >\n"
         "1 <   >\n");
}

// The flags work on a length: quoting, padding, splitting.  (#) comes
// before it.
TEST(ExpansionLeftoversM20bb, LengthThenFlags) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "x=abcdefghijkl; a=(1 2 3); y=65\n"
         "n ${(qq)#x} \"${(l:4:)#x}\" ${(l:4::0:)#a} \"${(r:5::-:)#x}\" ${(s::)#x} ${(U)#x} ${(V)#x} ${(q)#x}\n"
         "n ${(#)y} ${(#)#y} ${#x} ${#a} ${(c)#a} ${(w)#x} ${(Q)#x} ${(l:4::0:)#a[@]}\n"
         "print -r -- ${#${(l:4:)#x}} ${${(l:4::0:)#x}[2]} $(( ${(l:4::0:)#x} + 1 ))",
         "9 <'12'|  12|0003|12---|1|2|12|12|12>\n"
         "8 <A|1|12|3|5|1|12|0003>\n"
         "4 0 13\n");
}

// In double quotes an operand's list stays apart (zsh joins before the
// operators), its empty words too; a split's empty pieces go.
TEST(ExpansionLeftoversM20bb, OperandListInDoubleQuotes) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(b \"\" a); set -- p \"\" q; e=\n"
         "n \"${(o)u:-${a[@]}}\"; n \"${u:-${a[@]}}\"; n \"${1+$@}\"; n \"x${1+\"$@\"}y\"; n \"${a+${a[@]}}\"; n \"${(U)u:-${a[@]}}\"\n"
         "n \"${(q)u:-${a[@]}}\"; n \"${(qq)u:-${a[@]}}\"; n \"${(j:,:)u:-${a[@]}}\"; n \"${u:-$a}\"; n \"${${u:-${a[@]}}}\"\n"
         "n \"${(Q)u:-${a[@]}}\"; n \"${(l:2:)u:-${a[@]}}\"; n \"${u:-${(s:p:)1}}\"; n \"${a:+${(s: :)a}}\"\n"
         "v=\"${u:-${a[@]}}\"; n \"$v\"; v=${u:-\"${a[@]}\"}; n \"$v\"\n"
         "f=(); n \"${\"${u:-${f[@]}}\":-x}\"; n ${\"${u:-\"${f[@]}\"}\":-x}; n ${\"${(s:/:)u:-\"${f[@]}\"}\":-x}; n \"${#:-${(A)e}}\" \"${#:-${(@)${(A)e}}}\"\n"
         "(setopt rcexpandparam; n \"${${u:-${f[@]}}:-x}\"; n x\"${u:-${f[@]}}\"y)\n"
         "print -r -- \"${#u:-$e}\" \"${#u:-}\" \"${#u:-$(true)}\" \"${#u:-$@}\" ${#u:-\"$e\"} ${#u:-$e} \"${#${u:-$e}}\"",
         "3 <a|b|>\n"
         "3 <b||a>\n"
         "3 <p||q>\n"
         "3 <xp||qy>\n"
         "3 <b||a>\n"
         "3 <B||A>\n"
         "3 <b||a>\n"
         "3 <'b'|''|'a'>\n"
         "1 <b,,a>\n"
         "1 <b  a>\n"
         "1 <b  a>\n"
         "3 <b||a>\n"
         "3 < b| | a>\n"
         "1 <>\n"
         "2 <b|a>\n"
         "1 <b  a>\n"
         "1 <b  a>\n"
         "1 <x>\n"
         "1 <>\n"
         "1 <x>\n"
         "2 <0|0>\n"
         "1 <x>\n"
         "0 <>\n"
         "1 0 1 3 1 0 0\n");
}

// Each bound of a scalar's range reads its own flags: (w), (f) or
// (s:…:) ends it at that word's end.
TEST(ExpansionLeftoversM20bb, WordBoundsOfARange) {
  Shell sh;
  expect(sh,
         "s=\"a b c d\"\n"
         "print -r -- \"${s[(w)1,(w)2]}\" \"${s[1,(w)2]}\" \"${s[(w)2,(w)-1]}\" \"${s[(w)3,(w)1]}\" \"${s[2,(w)9]}\" \"${s[(w)2,4]}\"\n"
         "t=\"a:b:c d\"; print -r -- \"${t[(ws.:.)1,(ws.:.)2]}\" \"${t[(ws.:.)2,(w)2]}\" \"${t[(w)1,(i)c]}\" \"${t[(r)b,(w)1]}\"\n"
         "l=$'a b\\nc d\\ne'; print -r -- \"${l[(f)1,(f)2]}\" \"${l[(w)1,(f)2]}\"\n"
         "print -r -- \"${s[(w)1,(w)2][2]}.\"\n"
         "print -r -- \"<${e[(w)1,(w)2]}>\"; a=(x y z); print -r -- ${a[(w)1,(w)2]} ${a[1,(w)2]}\n"
         "setopt ksharrays; print -r -- \"${s[(w)1,(w)2]}\" \"${s[(w)0,(w)1]}\" \"${s[(w)0,2]}\"",
         "a b a b b c d   b c d b \n"
         "a:b b:c d a:b:c b:c\n"
         "a b\n"
         "c d a b\n"
         "c d\n"
         " .\n"
         "<>\n"
         "x y x y\n"
         "b c a b a b\n");
}

// A search from the end of a scalar starts past its last character, where
// the empty string is.
TEST(ExpansionLeftoversM20bb, EndOfAScalarMatchesEmpty) {
  Shell sh;
  expect(sh,
         "s=abc; print -r -- \"<${s[(R)*]}>\" ${s[(R)c]} ${s[(I)*]} ${s[(I)?]} \"<${s[(R)]}>\" ${s[(In:2:)*]} ${s[(Ib:2:)*]}\n"
         "s[(I)*]=X; print -r -- $s; a=(a b); print -r -- ${a[(R)*]} ${a[(I)*]}",
         "<> c 4 3 <> 3 2\n"
         "abcX\n"
         "b 2\n");
}

// In [[ ]], case and ${x#…} an operand's unquoted characters are a
// pattern and its quoted ones text, GLOB_SUBST or not; (q) leaves them.
TEST(ExpansionLeftoversM20bb, OperandIsAPattern) {
  Shell sh;
  expect(sh,
         "t() { print -rn -- \"$? \" }\n"
         "[[ ab = ${u:-a*} ]]; t; [[ ab = ${u:-'a*'} ]]; t; [[ ab = ${(q)u:-a*} ]]; t; [[ 'a\\ b' = ${(q)u:-'a '*} ]]; t\n"
         "[[ ab = ${${u:-a*}} ]]; t; [[ ab = ${(Q)u:-a*} ]]; t; [[ b = ${${u:-a/b*}:t} ]]; t; [[ ab = \"${u:-a*}\" ]]; t; print\n"
         "case ab in ${u:-a*}) print yes;; *) print no;; esac\n"
         "case AB in ${(U)u:-a*}) print yes;; *) print no;; esac\n"
         "x=abc; print -r -- ${x##${u:-a*}}. ${x##${u:-'a*'}} ${x/${u:-b*}/X}\n"
         "setopt globsubst\n"
         "[[ ab = ${u:-a*} ]]; t; [[ ab = ${u:-'a*'} ]]; t; [[ ab = ${(Q)u:-a*} ]]; t; [[ ab = ${${u:-'a*'}} ]]; t; print",
         "0 1 0 0 0 1 0 1 \n"
         "yes\n"
         "yes\n"
         ". abc aX\n"
         "0 1 1 0 \n");
}

// In an assignment's value quoting leaves an operand's tokens; GLOB_ASSIGN
// globs them.
TEST(ExpansionLeftoversM20bb, AssignmentKeepsTokens) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "x=${(q)u:-a*}; print -r -- $x; x=${(b)u:-a*}; print -r -- $x; x=${(q-)u:-a*}; print -r -- $x\n"
         "x=${${u:-a*}:q}; print -r -- $x; x=${(q)u:-'a*'}; print -r -- $x; x=${(D)u:-a*}; print -r -- $x\n"
         "x=${(q)${u:-a*}}; print -r -- $x; x=${(Q)u:-a*}; print -r -- $x; typeset y=${(q)u:-a*}; print -r -- $y\n"
         "setopt globassign; x=${u:-a*}; print -r -- $x; x=${u:-'a*'}; print -r -- $x)",
         "a*\n"
         "a*\n"
         "a*\n"
         "a*\n"
         "a\\*\n"
         "a*\n"
         "a*\n"
         "a*\n"
         "a*\n"
         "a1 a2 ab\n"
         "a*\n");
}

// A nested ${…} in a word that stays one word splits as in any other
// under SH_WORD_SPLIT (zsh's multsub is no singsub).
TEST(ExpansionLeftoversM20bb, NestedSplitsInAnAssignment) {
  Shell sh;
  expect(sh,
         "setopt shwordsplit\n"
         "v=${${#:-vim -u NONE}}; print -r -- $v\n"
         "o=(\"\" git); v=${${u:-$o}[1]}; print -r -- $v\n"
         "v=${(j:,:)${u:-a b}}; print -r -- $v; v=${(j:,:)u:-a b}; print -r -- \"$v\"; v=${u:-a b}; print -r -- \"$v\"\n"
         "x=\"p q\"; v=${(j:,:)${u:-$x b}}; print -r -- $v; v=${#${x}}; print -r -- $v\n"
         "[[ a,b = ${(j:,:)${u:-a b}} ]]; print -r -- $?\n"
         "(( n = ${#:-${=${(A)\"$(print git)\"}[2]}} )); print -r -- $n",
         "3\n"
         "git\n"
         "a,b\n"
         "a b\n"
         "a b\n"
         "p,q,b\n"
         "2\n"
         "0\n"
         "1\n");
}

// Where zsh quotes a token's text it prints the token's byte.
TEST(ExpansionLeftoversM20bb, TokensPrintTheirBytes) {
  Shell sh;
  expect(sh,
         "print -r -- ${(qqqq)u:-a*} ${(qqqq)u:-a*b?[c]#} ${(qqqq)u:-a-b} ${(qqqq)u:-'a*'} ${(qqqq)${u:-a*}}\n"
         "print -r -- ${(q+)u:-\"x y\"*} ${(q+)u:-\"x y\"}\n"
         "print -r -- ${${u:-/nosuch/a*}:A} ${${u:-/nosuch/'a*'}:A} ${${u:-/nosuch/a*}:P}",
         "$'a\\207' $'a\\207b\\227\\221c\\222\\204' $'a\\233b' $'a*' $'a\\207'\n"
         "'x y\207' 'x y'\n"
         "/nosuch/a\207 /nosuch/a* /nosuch/a\207\n");
}

// A part of an operand's word keeps its tokens, as a subscript, an
// offset or :a takes it.
TEST(ExpansionLeftoversM20bb, SubscriptsKeepTokens) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "print -r -- ${${u:-ba*}[2,3]} ${${u:-ba*}:1} ${${u:-b'a*'}[2,3]}\n"
         "print -r -- ${${${u:-./a*}:a}:t} ${${u:-x/../a?}:a:t} ${${u:-a*/../a1}:a:t}\n"
         "setopt shwordsplit; print -r -- ${${u:-x a*}[2]})",
         "a1 a2 ab a1 a2 ab a*\n"
         "a1 a2 ab a1 a2 ab a1\n"
         "a1 a2 ab\n");
}

// :s finds no token: not a `*`, nor an unquoted `-`.
TEST(ExpansionLeftoversM20bb, TokensAreNotSubstituted) {
  Shell sh;
  expect(sh,
         "print -r -- ${${u:-a-b}:s/-/x/} ${${u:-'a-b'}:s/-/x/} \"${${u:-a*}:s/*/x/}\" ${${u:-a-b}:s/b/x/}\n"
         "d=my-dir; print -r -- ${${d:-other-x}:s/-/_/} ${${u:-$d}:gs/-/_/}; x=abc; print -r -- ${x:s/b/-/:s/-/Z/}\n"
         "setopt shwordsplit; print -r -- ${${u:-a-b}:s/-/x/}",
         "a-b axb ax a-x\n"
         "my_dir my_dir\n"
         "a-c\n"
         "axb\n");
}

// ${${(P)…}…} goes on with the name the inner (P) gives, its operand or
// what the operators made of it.
TEST(ExpansionLeftoversM20bb, NestedNameReadOn) {
  Shell sh;
  expect(sh,
         "x=a/v; print -r -- ${${(P):-x}:t} ${${(P):-x}}\n"
         "n=xb; x=abc; print -r -- ${${(P)n%b}} ${${(P)n%b}:u} ${${(P)n/b/}[2]}\n"
         "x=y; y=(p q); print -r -- ${${(P)x}[2]} ${#${(P)x}} ${(j:,:)${(P)x}} \"${${(P)x}}\"\n"
         "(print -r -- ${${(P):-^a}:t})\n"
         "print -r -- \"<${${(P)nosuch}:-d}>\"\n"
         "setopt ksharrays; a=(a1 b); a1=q; print -r -- ${${(P)a}:u}",
         "v a/v\n"
         "abc ABC b\n"
         "q 2 p,q p q\n"
         "<d>\n"
         "Q\n",
         "jfsh:4: bad substitution\n");
}

// xtrace shows an assignment's subscript unexpanded.
TEST(ExpansionLeftoversM20bb, TraceShowsTheSubscriptAsWritten) {
  Shell sh;
  expect(sh,
         "PS4='+ '; i=2; k='x y'; typeset -A h\n"
         "set -x\n"
         "a[$i]=3\n"
         "h[$k]=1 h[\"$k\"]+=2\n"
         "a[$i,-1]=(p q)\n"
         "a[i+1]=4\n"
         "typeset a[$i]=5",
         "",
         "+ a[$i]=3 \n"
         "+ h[$k]=1 h[\"$k\"]+=2 \n"
         "+ a[$i,-1]=( p q ) \n"
         "+ a[i+1]=4 \n"
         "+ typeset 'a[2]'=5\n");
}

// A read-only parameter is refused before its subscript is expanded.
TEST(ExpansionLeftoversM20bb, ReadOnlyBeforeTheSubscript) {
  Shell sh;
  expect(sh,
         "(readonly a; a[$(print -u2 ran)]=y)\n"
         "(typeset -A h; readonly h; h[$(print -u2 ran)]=y)\n"
         "(a=(1 2); readonly a; a[$(print -u2 ran; print 1)]+=y)\n"
         "(a=(1 2); readonly a; a[$(print -u2 ran; print 1)]=(y))\n"
         "(a=(1 2); readonly a; : ${a[$(print -u2 ran; print 1)]::=3})\n"
         "(readonly a; a[1]=$(print -u2 value))",
         "",
         "jfsh:1: read-only variable: a\n"
         "jfsh:2: read-only variable: h\n"
         "jfsh:3: read-only variable: a\n"
         "ran\n"
         "jfsh:4: read-only variable: a\n"
         "ran\n"
         "jfsh:5: read-only variable: a\n"
         "value\n"
         "jfsh:6: read-only variable: a\n");
}

// (A) with no assignment, and (u) leaving one word, put their element in
// the word without padding it or (e).
TEST(ExpansionLeftoversM20bb, AOneElementIsNotPadded) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "x=ab; s='$x'; a=(ab ab); b=(ab cd)\n"
         "n ${(Al:4:)x}; n ${(ul:4:)a}; n ${(ul:4:)b}; n ${(Ae)s}; n ${(e)s}; n ${(Al:4:)b}",
         "1 <ab>\n"
         "1 <ab>\n"
         "2 <  ab|  cd>\n"
         "1 <$x>\n"
         "1 <ab>\n"
         "2 <  ab|  cd>\n");
}

// What GLOB_SUBST or ${~…} made active in a nested value is tokens to the
// outer flags, as an operand's: quoting and :q leave them.
TEST(ExpansionLeftoversM20bb, GlobSubstTokensAreLeftByQuoting) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "p='a*'; print -r -- ${(q)${~p}} ${(qqqq)${~p}} ${${~p}:u:l}\n"
         "setopt globsubst; a=('a*' b1 'x y'); print -r -- ${(q)${a}}; print -r -- ${${p}:q} ${(Q)${p}} \"${(q)${p}}\"\n"
         "q='a-b'; print -r -- ${${q}:s/-/x/} ${(s:-:)${q}} ${(q)${q}}\n"
         "[[ ab = ${(q)${p}} ]]; print -r -- $?; x=${(q)${p}}; print -r -- $x)",
         "a1 a2 ab $'a\\207' a1 a2 ab\n"
         "a1 a2 ab b1 x\\ y\n"
         "a1 a2 ab a1 a2 ab a\\*\n"
         "a-b a-b a-b\n"
         "0\n"
         "a1 a2 ab\n");
}

// A subscript is double-quoted text to zsh (parse_subscript): nothing in it
// globs, is made a token by GLOB_SUBST or ${~…}, or splits under
// SH_WORD_SPLIT, at any depth.
TEST(ExpansionLeftoversM20bb, SubscriptsAreDoubleQuotedText) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "typeset -A h; k() { print -rl -- \"${(@ko)h}\"; h=() }; x='a*'\n"
         "h[${(q)${~x}}]=1; h[${(q)u:-a*}b]=1; k\n"
         "setopt globsubst; h[${(q)${x}}]+=1; k; h[${${x}:q}z]=1; print -r -- \"${h[${${x}:q}z]}\" ${h[${${x}:q}z]}; k\n"
         "y=a-b; h[${${y}:s/-/_/}]=1; print -r -- \"${h[${${y}:s/-/_/}]}\" ${h[${${y}:s/-/_/}]}; (( h[${${y}:s/-/_/}]++ )); k\n"
         "h[${u:-${${y}:gs/-/_/}}]=1; typeset \"h[${${y}:s/-/+/}]=2\"; k\n"
         "a=(a_b c 'a\\*'); print -r -- ${a[(r)${${y}:s/-/_/}]} ${a[(i)${${y}:s/-/_/}]} ${a[(re)${(q)${x}}]}\n"
         "unsetopt globsubst; print -r -- ${a[(re)${(q)${~x}}]} ${a[(ie)${(q)${~x}}]}\n"
         "setopt shwordsplit; x='a b'; a=(1 2 3 4 5); a[${#:-${${x}%c}}]=Q; print -r -- $a ${a[${#${x}}]} $(( a[${#${x}} - 1] ))\n"
         "x='a  b'; h[${u:-${${x}:u}}]=Q; h[${${x}}]=R; h[${u:-${${x}%b}}]=S; print -r -- ${h[${${x}:u}]} \"${h[${${x}}]}\"; print -r -- \"${(@qqko)h}\")",
         "a\\*\n"
         "a\\*b\n"
         "a\\*\n"
         "1 1\n"
         "a\\*z\n"
         "1 1\n"
         "a_b\n"
         "a+b\n"
         "a_b\n"
         "a_b 1 a\\*\n"
         "a\\* 3\n"
         "1 2 Q 4 5 Q 2\n"
         "Q R\n"
         "'A  B' 'a  ' 'a  b'\n");
}

// In a subscript a backslash quotes brackets, parentheses and braces in an
// operand or a replacement too.
TEST(ExpansionLeftoversM20bb, SubscriptEscapesAtAnyDepth) {
  Shell sh;
  expect(sh,
         "typeset -A h; k() { print -rl -- \"${(@ko)h}\"; h=() }; b=abc\n"
         "h[${u:-\\[q\\]}]=1; k; h[${u:-\\(q\\)}]=1; k; h[${b:+\\{q\\}}]=1; k; h[${b/b/\\[q\\]}]=1; k; h[${(L)u:-\\[Q\\]}]=1; k\n"
         "h[${${u:-\\[q\\]}}]=1; h[\\[r\\]]=2; print -r -- ${h[${:-\\[q\\]}]} \"${h[${:-\\[q\\]}]}\" $h[${:-\\[q\\]}] ${h[\\[r\\]]}",
         "[q]\n"
         "(q)\n"
         "{q}\n"
         "a[q]c\n"
         "[q]\n"
         "1 1 1 2\n");
}

// A value quoted with (q) or (b), once or over a nested one, is text to
// eval: what GLOB_SUBST, ${~…}, SH_GLOB or an (e) made of it changes nothing.
TEST(ExpansionLeftoversM20bb, QuotedDataIsNeverRun) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "p() { eval \"print -r -- $1\"; }\n"
         "for o in zsh sh ksh; do\n"
         "  emulate $o\n"
         "  for x in '|touch M' '(touch M)' '<a1' ';touch M' '$(touch M)' '`touch M`' '&touch M'; do\n"
         "    v=${(q)${(q)x}}; print -r -- \"$v\"; p \"$v\"\n"
         "    v=${(b)x}; print -r -- \"$v\"; eval \"print -r -- ${(q)${(qq)x}}\" \"${(q)${x:q}}\"\n"
         "  done\n"
         "done\n"
         "emulate zsh; print -rl -- M*(N)\n"
         "for x in '$>M' '$|touch M' '$;touch M' '$<a1'; do\n"
         "  v=${(q)${(qe)~x}}; print -r -- \"$v\"; p \"$v\"\n"
         "  setopt globsubst; v=${(q)${(qe)x}}; print -r -- \"$v\"; p \"$v\"; v=${(b)${(qe)x}}; print -r -- \"$v\"; unsetopt globsubst\n"
         "done\n"
         "for o in sh ksh; do emulate $o; for x in '\\|touch M' 'a\\(b'; do v=${(q)${x}}; print -r -- \"$v\"; p \"$v\"; done; done\n"
         "emulate zsh; print -rl -- M*(N))",
         "\\\\\\|touch\\\\\\ M\n"
         "\\|touch\\ M\n"
         "\\|touch M\n"
         "'|touch M' \\|touch\\ M\n"
         "\\\\\\(touch\\\\\\ M\\\\\\)\n"
         "\\(touch\\ M\\)\n"
         "\\(touch M\\)\n"
         "'(touch M)' \\(touch\\ M\\)\n"
         "\\\\\\<a1\n"
         "\\<a1\n"
         "\\<a1\n"
         "'<a1' \\<a1\n"
         "\\\\\\;touch\\\\\\ M\n"
         "\\;touch\\ M\n"
         ";touch M\n"
         "';touch M' \\;touch\\ M\n"
         "\\\\\\$\\\\\\(touch\\\\\\ M\\\\\\)\n"
         "\\$\\(touch\\ M\\)\n"
         "$\\(touch M\\)\n"
         "'$(touch M)' \\$\\(touch\\ M\\)\n"
         "\\\\\\`touch\\\\\\ M\\\\\\`\n"
         "\\`touch\\ M\\`\n"
         "`touch M`\n"
         "'`touch M`' \\`touch\\ M\\`\n"
         "\\\\\\&touch\\\\\\ M\n"
         "\\&touch\\ M\n"
         "&touch M\n"
         "'&touch M' \\&touch\\ M\n"
         "\\\\\\|touch\\ M\n"
         "\\|touch M\n"
         "\\|touch M\n"
         "'|touch M' \\|touch\\ M\n"
         "\\\\\\(touch\\ M\\\\\\)\n"
         "\\(touch M\\)\n"
         "\\(touch M\\)\n"
         "'(touch M)' \\(touch\\ M\\)\n"
         "\\\\\\<a1\n"
         "\\<a1\n"
         "\\<a1\n"
         "'<a1' \\<a1\n"
         "\\\\\\;touch\\ M\n"
         "\\;touch M\n"
         ";touch M\n"
         "';touch M' \\;touch\\ M\n"
         "\\\\\\$\\\\\\(touch\\ M\\\\\\)\n"
         "\\$\\(touch M\\)\n"
         "$\\(touch M\\)\n"
         "'$(touch M)' \\$\\(touch\\ M\\)\n"
         "\\\\\\`touch\\ M\\\\\\`\n"
         "\\`touch M\\`\n"
         "`touch M`\n"
         "'`touch M`' \\`touch\\ M\\`\n"
         "\\\\\\&touch\\ M\n"
         "\\&touch M\n"
         "&touch M\n"
         "'&touch M' \\&touch\\ M\n"
         "\\\\\\|touch\\ M\n"
         "\\|touch M\n"
         "\\|touch M\n"
         "'|touch M' \\|touch\\ M\n"
         "\\\\\\(touch\\ M\\\\\\)\n"
         "\\(touch M\\)\n"
         "\\(touch M\\)\n"
         "'(touch M)' \\(touch\\ M\\)\n"
         "\\\\\\<a1\n"
         "\\<a1\n"
         "\\<a1\n"
         "'<a1' \\<a1\n"
         "\\\\\\;touch\\ M\n"
         "\\;touch M\n"
         ";touch M\n"
         "';touch M' \\;touch\\ M\n"
         "\\\\\\$\\\\\\(touch\\ M\\\\\\)\n"
         "\\$\\(touch M\\)\n"
         "$\\(touch M\\)\n"
         "'$(touch M)' \\$\\(touch\\ M\\)\n"
         "\\\\\\`touch\\ M\\\\\\`\n"
         "\\`touch M\\`\n"
         "`touch M`\n"
         "'`touch M`' \\`touch\\ M\\`\n"
         "\\\\\\&touch\\ M\n"
         "\\&touch M\n"
         "&touch M\n"
         "'&touch M' \\&touch\\ M\n"
         "\n"
         "\\$\\\\\\>M\n"
         "$\\>M\n"
         "\\$\\\\\\>M\n"
         "$\\>M\n"
         "$\\\\\\>M\n"
         "\\$\\\\\\|touch\\\\\\ M\n"
         "$\\|touch\\ M\n"
         "\\$\\\\\\|touch\\\\\\ M\n"
         "$\\|touch\\ M\n"
         "$\\\\\\|touch\\\\ M\n"
         "\\$\\\\\\;touch\\\\\\ M\n"
         "$\\;touch\\ M\n"
         "\\$\\\\\\;touch\\\\\\ M\n"
         "$\\;touch\\ M\n"
         "$\\\\;touch\\\\ M\n"
         "\\$\\\\\\<a1\n"
         "$\\<a1\n"
         "\\$\\\\\\<a1\n"
         "$\\<a1\n"
         "$\\\\\\<a1\n"
         "\\\\\\|touch\\ M\n"
         "\\|touch M\n"
         "a\\\\\\(b\n"
         "a\\(b\n"
         "\\\\\\|touch\\ M\n"
         "\\|touch M\n"
         "a\\\\\\(b\n"
         "a\\(b\n"
         "\n");
}

// A backslash at the end of a value used as a pattern doesn't quote the
// text after it, nor one before a character SH_GLOB makes plain.
TEST(ExpansionLeftoversM20bb, BackslashInAPatternValue) {
  Shell sh;
  expect(sh,
         "m() { case $1 in (0) print -rn -- \"y \";; (*) print -rn -- \"n \";; esac }\n"
         "x='a\\'; y='-b'; [[ 'a\\-b' == ${~x}$y ]]; m $?; [[ 'a\\*' == ${~x}\"*\" ]]; m $?; [[ 'a*' == ${~x}\"*\" ]]; m $?\n"
         "p='a\\*b'; [[ 'a*b' == ${~p} ]]; m $?; [[ 'axb' == ${~p} ]]; m $?; print\n"
         "for o in sh ksh; do\n"
         "  emulate $o\n"
         "  p='a\\(b'; [[ 'a(b' == $p ]]; m $?; [[ 'a\\(b' == $p ]]; m $?; s='a(b)'; print -rn -- \"${s#$p} \"\n"
         "  d='C:\\'; [[ 'C:\\-x' == $d\"-\"* ]]; m $?; p='\\|x'; [[ '|x' == $p ]]; m $?; p='a\\*b'; [[ 'a*b' == $p ]]; m $?; print\n"
         "done",
         "y y n y n \n"
         "n y a(b) y n y \n"
         "n y a(b) y n y \n");
}

// A `~` at the start of ${x#pat}'s pattern is expanded, and so is one a
// nested ${~…} or GLOB_SUBST makes active, at its own level.
TEST(ExpansionLeftoversM20bb, TildeInAPattern) {
  Shell sh;
  expect(sh,
         "HOME=/h/me; v=/h/me/x; print -r -- ${v#~/} \"${v/#~/H}\" ${v/~/H} ${v:#~/*}. ${v#\\~} ; w='a~b'; print -r -- ${w#*~} ${w/\\~/X}\n"
         "x='~/a'; print -r -- ${${~x}} ${(U)${~x}} ${(D)${~x}} ${${~x}:h} ${v#${~x}}; w=a=b; print -r -- ${w/=/:} ${w%%=*}\n"
         "setopt globsubst; t='~'; print -r -- ${v#$t/} ${(q)${x}} \"${(q)${x}}\"\n"
         "emulate sh; print -r -- ${v#~/} \"${v#~}\"",
         "x H/x H/x . /h/me/x\n"
         "b aXb\n"
         "/h/me/a /H/ME/A ~/a /h/me /h/me/x\n"
         "a:b a\n"
         "x /h/me/a \\~/a\n"
         "x /x\n");
}

// A :s replacement's `$y` is expanded in a subscript, not in double quotes.
TEST(ExpansionLeftoversM20bb, ReplacementInASubscript) {
  Shell sh;
  expect(sh,
         "typeset -A h; x=abc; y='Q*'; h[${x:s/c/$y/}]=1; print -r -- \"${(k)h}\" ${h[${x:s/c/${y}/}]} \"${x:s/c/$y/}\"\n"
         "h=(); x='$(print no)b'; h[${x:s/b/$y/}]=1; h[${${x:s/b/${y}/}}]=2; print -r -- \"${(kv)h}\"; print -r -- ${x:s/b/\"${y}\"/}",
         "abQ* 1 ab$y\n"
         "$(print no)Q* 2\n"
         "$(print no)Q*\n");
}

// A search subscript's text is tokens whatever SH_GLOB says (zsh's getarg):
// a (~j) separator, or a value's `|`, separates alternatives there.
TEST(ExpansionLeftoversM20bb, SearchTextIgnoresShGlob) {
  Shell sh;
  expect(sh,
         "a=(foo bar 'x|foo'); b=(foo x); typeset -A h; h=(foo 1 bar 2); set -- foo x\n"
         "for o in 'emulate zsh; setopt shglob' 'emulate sh' 'emulate ksh'; do\n"
         "  eval $o\n"
         "  print -r -- \"${a[(r)${(~j:|:)b}]}\" ${a[(I)${(~j:|:)b}]} \"${a[(r)${(~j:|:)@}]}\" ${a[(i)${(~j:|:)@}]}\n"
         "  print -r -- \"${h[(I)${(~j:|:)b}]}\" \"${h[(R)${(~j:|:)b/foo/1}]}\" ${a[(I)${(~j:|:)b%d}]} ${a[(I)${(~j:|:)b:-x}]} ${a[(I)${(~j:|:)b/o/?}]}\n"
         "  print -r -- ${a[(I)${(~j:|:)b:t}]} ${a[(I)${(~j:|:)b:#d}]} $(( ${a[(I)${(~j:|:)b}]} )); x='q|bar'; print -r -- ${a[(i)$x]} ${a[(ie)${a[3]}]}\n"
         "done",
         "foo 1 foo 1\n"
         "foo 1 1 1 1\n"
         "1 1 1\n"
         "2 3\n"
         "foo 0 foo 0\n"
         "foo 1 0 0 0\n"
         "0 0 0\n"
         "1 3\n"
         "foo 0 foo 0\n"
         "foo 1 0 0 0\n"
         "0 0 0\n"
         "1 3\n");
}

// In a subscript a (~j) separator is still one after `:-word`, an offset or a
// modifier, for a (q), (b) or :q to leave, as a key or a search's text.
TEST(ExpansionLeftoversM20bb, JoinSeparatorStaysBeforeQuoting) {
  Shell sh;
  expect(sh,
         "a=(foo bar); b=(foo x); typeset -A h; h=(foo 1 bar 2)\n"
         "print -r -- ${a[(r)${(~j:|:)b:q}]} \"${a[(r)${(~j:|:)b:q}]}\" $(( ${a[(I)${(~j:|:)b:q}]} )) ${(k)h[(I)${(~j:|:)b:q}]} ${a[(r)(${(~j:|:)b:q})]}\n"
         "print -r -- ${a[(r)${(~j:|:)b:t:q}]} ${a[(r)${(~j:|:)b:q:t}]} ${a[(r)${(~j:|:)b:s/x/y/:q}]} ${a[(r)${(~j:|:)b:0:2:q}]}\n"
         "print -r -- ${a[(r)${(q)${(~j:|:)b:-z}}]} ${a[(r)${(~j:|:q)b:-z}]} ${a[(r)${(b)${(~j:|:)b:0:2}}]} ${(k)h[(I)${(q)${(~j:|:)b:-z:q}}]}\n"
         "h=(); h[${(~j:|:)b:q}]=1; h[${(q)${(~j:|:)b:0:1}}y]=2; print -rl -- \"${(@ok)h}\" \"${h[${(~j:|:)b:q}]}\"; b=('a b' c); h=(); h[${(~j:|:q)b:-z}]+=3; print -rl -- \"${(@kv)h}\"",
         "foo foo 1 foo foo\n"
         "foo foo foo foo\n"
         "foo foo foo foo\n"
         "fooy\n"
         "foo|x\n"
         "1\n"
         "a\\ b|c\n"
         "3\n");
}

// A `[@]` list in the operand of ${=x:-…} in double quotes, so in a subscript,
// stays several words.
TEST(ExpansionLeftoversM20bb, ListInASplitOperand) {
  Shell sh;
  expect(sh,
         "b=('a b' c ''); print -rl -- \"${=u:-${b[@]}}\" - \"${=u:-a${b[@]}c}\" - \"${=u:-$b}\"; print -r -- \"${#${=u:-${b[@]}}}\" \"${(j:,:)${=u:-x ${b[@]}}}\"\n"
         "a=({1..9}); a[${#${=u:-${b[@]}}}]=Q; a[${#${=u:-a ${b[@]} c}}]=R; print -r -- $a; typeset -A h; h[${(j:+:)${=u:-${b[@]}}}]=1; print -rl -- \"${(@k)h}\"\n"
         "b=(foo x); a=(p foo); print -r -- ${a[(I)${(q)${(~j:|:)b:^b}}]} ${a[(I)${(q)${(~j:|:)b:|u}}]}",
         "a b\n"
         "c\n"
         "\n"
         "-\n"
         "aa b\n"
         "c\n"
         "c\n"
         "-\n"
         "a b c \n"
         "3 x,a b,c,\n"
         "1 2 Q 4 R 6 7 8 9\n"
         "a b+c+\n"
         "2 2\n");
}

// What a :s's `$p` gives in a key is text under GLOB_SUBST too: quoted, an
// `eval` of the key runs nothing.
TEST(ExpansionLeftoversM20bb, ReplacementInAKeyIsText) {
  Shell sh;
  expect(sh,
         "RUN() { print ran; }; setopt globsubst; b=(a x); n=x; p='|RUN'; typeset -A h; h[${(q)${b:s/x/$p/}}]=1; h[${(b)${n:s/x/$p/}}]=1\n"
         "for k in \"${(@ok)h}\"; do print -r -- \"$k\"; eval \"print -r -- $k\"; done\n"
         "setopt shglob; a=(foo 'foo|x'); b=(foo x); print -r -- ${a[(I)${(~j:|:)b}]} ${a[(I)${(q)${(~j:|:)b}}]} ${a[(i)${(~j:|:)b:-z}]} ${a[(i)${(q)${(~j:|:)b:-z}}]}",
         "\\|RUN\n"
         "|RUN\n"
         "a\\ \\|RUN\n"
         "a |RUN\n"
         "1 2 1 2\n");
}

// A ${(z)=x} in a key splits at $IFS before it lexes, as unquoted: no `;` of a
// newline gets into the key.
TEST(ExpansionLeftoversM20bb, LexedKeyIsSplitFirst) {
  Shell sh;
  expect(sh,
         "x=$'a\\nprint b'; typeset -A h; h[${${(z)=x}}]=1; print -rl -- \"${(@k)h}\"; for k in \"${(@k)h}\"; do eval \"print -r -- $k\"; done\n"
         "setopt shwordsplit; h=(); h[${(b)${(z)x}}]=1; print -rl -- \"${(@k)h}\"\n"
         "unsetopt shwordsplit; a=({1..9}); x=\"a 'b c' d\"; a[${#${(z)=x}}]=Q; b=('x y' 'b c'); a[${#:-${(z)=u-\"${(@q)b}\"}}]=R; print -r -- $a; x=$'$(p\\nq) r'; h=(); h[${(b)${(z)=x}}]=1; print -rl -- \"${(@k)h}\"",
         "a print b\n"
         "a print b\n"
         "a ; print b\n"
         "1 R 3 Q 5 6 7 8 9\n"
         "$\\(p q \\) r\n");
}

// Of several words under (e), one with a substitution cut open ends them: it
// is not left as text for an eval.
TEST(ExpansionLeftoversM20bb, EvalEndsAtACutWord) {
  Shell sh;
  expect(sh,
         "setopt shwordsplit; x='p `print a b` $(print c d) q'; v=${${(e)x}}; print -r -- \"<$v>\"; v=(${${(e)x}} z); print -r -- $v\n"
         "unsetopt shwordsplit; a=(p 'a`b' q); v=(${(e)a}); print -r -- $v; v=${${(e)x}}; print -r -- \"<$v>\"",
         "<p>\n"
         "p z\n"
         "p\n"
         "<p a b c d q>\n");
}

// The name in an argument of the reserved word typeset is expanded as a
// word: its quotes go, and it splits nothing but nested.
TEST(ExpansionLeftoversM20bb, TypesetNameIsAWord) {
  Shell sh;
  expect(sh,
         "typeset -A h; x='a b'; typeset h[\"a b\"]=1 h['c d']=2 h[e\\ f]=3 h[\"$x\"q]=4; print -rl -- \"${(@kvqo)h}\"\n"
         "a=(x y z); typeset a[\"2\"]=q; print -r -- $a; typeset a['1']=(Q R); print -r -- $a\n"
         "setopt shwordsplit; a=(1 2 3 4); typeset a[${#${x}}]=Q; print -r -- $a",
         "1\n"
         "2\n"
         "3\n"
         "4\n"
         "a\\ b\n"
         "a\\ bq\n"
         "c\\ d\n"
         "e\\ f\n"
         "x q z\n"
         "Q R q z\n"
         "1 Q 3 4\n");
}

// Under ${~…} an (e)'s own text is pattern text, what its substitutions give
// is not.
TEST(ExpansionLeftoversM20bb, EvalUnderTildeKeepsItsResults) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "x='$y'; y='a*'; print -r -- ${(q)${(e)~x}} ${(e)~x}; v=${(q)${(e)~x}}; print -r -- $v\n"
         "x='a?$y'; y='*'; setopt nonomatch; print -r -- ${(q)${(e)~x}}; x='$z?'; z=a; print -r -- ${(e)~x}\n"
         "setopt globsubst; x='$y'; y='a*'; print -r -- ${(q)${(e)x}})",
         "a\\* a*\n"
         "a\\*\n"
         "a?\\*\n"
         "a1 a2 ab\n"
         "a1 a2 ab\n");
}

// Each bound reads its flags alike; without a search (e), (s:…:) and the
// rest change nothing.
TEST(ExpansionLeftoversM20bb, SubscriptFlagsOfBothBounds) {
  Shell sh;
  expect(sh,
         "s=abc; print -r -- \"${s[(e)2,3]}\" \"${s[(e)2,(e)3]}\" \"${s[(r)b,(I)c]}\" \"${s[(w)1,(i)b]}\"\n"
         "s=a,b,c; print -r -- \"${s[1,(s:,:)2]}\" \"${s[(s:,:)2,(ws:,:)2]}\"; a=(a b c); print -r -- \"${a[(e)1,(e)2]}\" \"${a[(w)1,(f)2]}\"\n"
         "s=abcabc; print -r -- \"${s[1,(rn:2:)b]}\" \"${s[(r)b,(rn:2:)c]}\" \"${s[2,(Rb:4:)b]}\"",
         "bc bc bc ab\n"
         "a, ,b\n"
         "a b a b\n"
         "abcab bcabc b\n");
}

// (t) of an unset name gives no value: the operators take it as unset, and
// NO_UNSET refuses it.
TEST(ExpansionLeftoversM20bb, TypeOfAnUnsetNameIsUnset) {
  Shell sh;
  expect(sh,
         "a=1; print -r -- \"<${(t)nosuch-x}>\" \"<${(t)nosuch+x}>\" \"<${(t)nosuch}>\" \"<${(t)a-x}>\" \"<${(t)a+x}>\"\n"
         "n=nosuch; print -r -- \"<${(Pt)n-x}>\" \"<${(Pt)n+x}>\"; set -- one; print -r -- ${(t)1} ${(t)9} ${(t)1+x}\n"
         "(setopt nounset; print -r -- \"${(t)a}\"; print -r -- \"${(t)nosuch}\"); print -r -- $?",
         "<x> <> <> <scalar> <x>\n"
         "<x> <>\n"
         "array-special array-special x\n"
         "scalar\n"
         "1\n",
         "jfsh:3: nosuch: parameter not set\n");
}

// zsh 5.9 runs some of these itself (`emulate sh; x='\|touch M'`: its
// Bnullkeep stays before the `|`); here quoting always escapes.
TEST(ExpansionLeftoversM20bb, QuotingEscapesWhereZshDoesNot) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "for o in 'emulate zsh' 'emulate zsh; setopt globsubst' 'emulate sh' 'emulate ksh'; do\n"
         "  eval $o\n"
         "  for x in '\\|touch M' '\\\\|touch M' '>M' '\\>M' '\\$>M' '\\(touch M\\)' '$\\|touch M' '\\`touch M\\`' '|touch M'; do\n"
         "    v=${(q)${(q)x}}; eval \"print -r -- $v\"; v=${(q)${(qe)x}}; eval \"print -r -- $v\"\n"
         "    v=${(q)${x}}; eval \"print -r -- $v\"; v=${(q)${x:q}}; eval \"print -r -- $v\"\n"
         "    v=${(q)${u:-$~x}}; eval \"print -r -- $v\"; v=${(q)${u:-$x}}; eval \"print -r -- $v\"\n"
         "    v=${(q)${:-${^x}}}; eval \"print -r -- $v\"\n"
         "  done\n"
         "done >/dev/null 2>&1; emulate zsh; x='\\|touch M'\n"
         "{ v=${(qe)${:-${~x}}}; eval \"print -r -- $v\"; v=${(e)${:-${~x}}:q}; eval \"print -r -- $v\"; } >/dev/null 2>&1\n"
         "print -rl -- *)",
         "a1\na2\nab\n");
}

// An (e) after the quoting takes the escapes, as zsh's: the eval writes M.
TEST(ExpansionLeftoversM20bb, EvalAfterQuotingAsZshs) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "for o in 'emulate zsh; setopt globsubst' 'emulate sh' 'emulate ksh'; do\n"
         "  eval $o\n"
         "  for x in '\\|touch M' '\\\\|touch M' '>M' '\\>M' '\\$>M' '\\(touch M\\)' '$\\|touch M' '|touch M'; do\n"
         "    v=${(qe)${:-${^x}}}; eval \"print -r -- $v\"; [[ -e M ]] && printf 1; rm -f M\n"
         "    v=${(e)${:-${^x}}:q}; eval \"print -r -- $v\"; [[ -e M ]] && printf 2; rm -f M\n"
         "    printf ,\n"
         "  done; echo\n"
         "done 2>/dev/null)",
         ",\\|touch M\n"
         "\\|touch M\n"
         ",12,12,12,,,,\n"
         "\\|touch M\n"
         "\\|touch M\n"
         ",2,12,12,12,\\(touch M\\)\n"
         "\\(touch M\\)\n"
         ",$\\|touch M\n"
         "$\\|touch M\n"
         ",|touch M\n"
         "|touch M\n"
         ",\n"
         "\\|touch M\n"
         "\\|touch M\n"
         ",2,12,12,12,\\(touch M\\)\n"
         "\\(touch M\\)\n"
         ",$\\|touch M\n"
         "$\\|touch M\n"
         ",|touch M\n"
         "|touch M\n"
         ",\n");
}

// A (~j) separator is a value's text under SH_GLOB, and an operand's in
// double quotes: an `eval` of the quoted value never runs the next element.
TEST(ExpansionLeftoversM20bb, JoinSeparatorNeverRuns) {
  Shell sh;
  expect(sh,
         "RUN() { print ran; }; a=(x RUN); set -- x RUN\n"
         "for o in 'emulate sh' 'emulate ksh' 'emulate zsh; setopt shglob'; do\n"
         "  eval $o\n"
         "  eval \"print -r -- ${(q)${(~j:|:)u:-\"${a[@]}\"}} ${(b)${(~j:|:)u:-\"${a[@]}\"}}\"\n"
         "  eval \"print -r -- ${(D)${(~j:|:)9:-\"${a[@]}\"}} ${${(~j:|:)1+$@}:q}\"\n"
         "  v=${(q)${(~j:|:)u:-\"${a[@]}\"}}; eval \"print -r -- $v\"; v=\"${(q)${(~j:|:)@}}\"; eval \"print -r -- $v\"\n"
         "  [[ RUN = ${(~j:|:)u:-\"${a[@]}\"} ]]; print $?\n"
         "done\n"
         "emulate zsh; eval \"print -r -- ${(q)${(~j:|:)u:-\"${a[@]}\"}}\"; [[ RUN = ${(~j:|:)u:-\"${a[@]}\"} ]]; print $?",
         "x|RUN x|RUN\nx|RUN x|RUN\nx|RUN\nx|RUN\n1\n"
         "x|RUN x|RUN\nx|RUN x|RUN\nx|RUN\nx|RUN\n1\n"
         "x|RUN x|RUN\nx|RUN x|RUN\nx|RUN\nx|RUN\n1\n"
         "x|RUN\n0\n");
}

// A backslash of a value under GLOB_SUBST: (qe) keeps the pair (q) wrote,
// and before a literal character it is a backslash to a glob.
TEST(ExpansionLeftoversM20bb, BackslashOfAValueDoesNotGlob) {
  Files f;
  Shell sh;
  expect(sh,
         "(cd " + f.t.path.string() + "\n"
         "emulate sh; x='\\a*'; eval print -r -- ${(qe)${x}}\n"
         "emulate zsh; setopt shglob globsubst nonomatch; x='x|a*'; print -r -- ${(q)${x}}; a=(x 'a*'); print -r -- ${(q)${(~j:|:)a}}\n"
         "setopt ksharrays; typeset -A h; h=(k v); print -r -- ${(t)h}\n"
         "emulate sh; x='|a M'; v=${(b)${x:s/M/|/}}; print -r -- $v\n"
         "emulate zsh; setopt globsubst; x='a|b'; v=${(q)${(~l:5::|:)u:-$x}}; print -r -- \"$v\")",
         "\\a*\nx\\|a*\nx\\|a*\nassociation\n\\|a |\n||a|b\n");
}

// (z) in double quotes lexes each piece ${=…} split, and each element of a
// list kept apart (an operand's, `[@]`), on its own: an $IFS of a newline is
// no `;` between them, so that an `eval` runs one command.
TEST(ExpansionLeftoversM20bb, LexedElementsStayApart) {
  Shell sh;
  expect(sh,
         "RUN() { print ran; }; set -- print RUN; (IFS=$'\\n'; eval \"${(z)=1+$@}\"; eval \"${(z)u:-$@}\"; eval \"${(z)@}\"; x=$'print a\\nRUN'; eval \"${(z)=x}\")\n"
         "(IFS=:; a=('a b' 'c;d'); print -r -- \"${(z)=u:-${a[@]}}\"; print -r -- \"${(z)u:-${a[@]}}\"; print -r -- \"${(z)a[@]}\"; print -r -- \"${(z)a}\"; print -r -- \"${#${(z)=u:-${a[@]}}} ${#${(z)a}} ${${(z)=1+$@}[2]}\")\n"
         "x=\"a 'b c' d\"; a=({1..9}); print -rl -- \"${(z)=x}\"; print -r -- ${a[${#${(z)=x}}]} \"${a[${#${(z)=x}}]}\" ${#${(z)=x}}\n"
         "(IFS=; a=('a b' 'c;d'); print -rl -- \"${(z)=a}\" - \"${(z)a}\"); (IFS=$'\\n'; v=\"${(z)=u:-${@}}\"; print -r -- \"$v\")",
         "RUN\n"
         "RUN\n"
         "RUN\n"
         "a RUN\n"
         "a b c ; d\n"
         "a b c ; d\n"
         "a b c ; d\n"
         "a b:c ; d\n"
         "5 4 RUN\n"
         "a\n"
         "'b\n"
         "c'\n"
         "d\n"
         "4 4 4\n"
         "a\n"
         "b\n"
         "c\n"
         ";\n"
         "d\n"
         "-\n"
         "a\n"
         "bc\n"
         ";\n"
         "d\n"
         "print\n"
         ";\n"
         "RUN\n");
}

// SH_WORD_SPLIT splits nothing in a subscript: a :s replacement's `$p` is
// expanded there as without it, but for an (A) value's, which zsh puts in the
// word as it is.
TEST(ExpansionLeftoversM20bb, ReplacementUnderShWordSplitInAKey) {
  Shell sh;
  expect(sh,
         "setopt shwordsplit; typeset -A h; b=(x y); for p in '|RUN' 'a b'; do h[${b:s/x/$p/}]=1; h[${(q)${b:s/x/$p/}}]=1; h[${=u:-${b[@]:s/x/$p/}}]=1; print -rl -- \"${(@ok)h}\"; h=(); done\n"
         "p=2; a=(p q r); a[${b[1]:s/x/$p/}]=Q; print -r -- $a \"${b:s/x/$p/}\"; setopt globsubst; p='q*'; a=(p qr); print -r -- ${a[(r)${b[1]:s/x/$p/}]}\n"
         "RUN() { print ran; }; p='|RUN'; h=(); h[${(q)${b:s/x/$p/}}]=1; eval \"print -r -- ${(k)h}\"\n"
         "unsetopt globsubst shwordsplit; for o in '' 'setopt shwordsplit'; do eval $o; h=(); h[${(A)b:s/x/$p/}]=1; print -r -- \"${(@k)h}\"; eval \"print -r -- ${(@k)h}\"; done\n"
         "b=(y x); h=(); h[${(A)b[@]:s/x/$p/}]=1; print -r -- \"${(@k)h}\"",
         "\\|RUN\\ y\n"
         "|RUN y\n"
         "a b y\n"
         "a\\ b\\ y\n"
         "p Q r $p y\n"
         "qr\n"
         "|RUN y\n"
         "$p y\n|RUN y\n"
         "$p y\n|RUN y\n"
         "y $p\n");
}

// The blanks at the ends of ${=x:-…}'s operand in double quotes cut the word
// there, unless the operand's words are joined; they are no words of it, nor
// are the empty pieces of a split in it.
TEST(ExpansionLeftoversM20bb, CutsAtTheEndsOfAQuotedOperand) {
  Shell sh;
  expect(sh,
         "n() { print -rn -- $#; printf '<%s>' \"$@\"; print; }; l='k mb,R b'; x=abc; a=(aa bb)\n"
         "n \"${=u:-${(s:b:)l}}\"; n \"${(z)=u:-${(s:b:)l}}\"; n \"${(j:;:)=u:-${(s:b:)l}}\"; n \"${#${=u:-${(s:b:)l}}}\"\n"
         "n \"${=u:- $x }\" \"${(q)=u:- $x }\" \"${(j:,:)=u:- $x }\" \"${#${=u:- $x }}\" \"${${=u:- $x y }}\"; n \"${=u:-${a[@]} }\" \"${#${=u:-${a[@]} }}\" \"${(j:,:)=u:-${a[@]} }\"\n"
         "v=\"${=u:-${a[@]} }\"; n \"$v\"; v=\"${(@)=u:-${a[@]} }\"; n \"$v\"; v=\"${=u:-x }\"; n \"$v\"; v=${=u:- x }; n \"$v\"; v=a${=u:- x}; n \"$v\"; typeset -A h; h[${=u:- ${a[@]} }]=1; n \"${(@k)h}\"\n"
         "(setopt rcexpandparam; n \"${u:-${(s:b:)l}}\"; n \"${(j:,:)u:-${(s:b:)l}}\"); a=(aa ''); n \"${=u:-${a[@]} }\"\n"
         "(setopt shwordsplit; n \"${(A)u::= $x}\" \"${(A)=u::= $x y}\")",
         "2<k m><,R >\n"
         "3<k><m><,R>\n"
         "1<k m;,R >\n"
         "1<2>\n"
         "11<><abc><><><abc><><><abc><><3><abc y>\n"
         "5<aa><bb><><2><aa,bb>\n"
         "1<aa bb>\n"
         "1<aa bb >\n"
         "1<x >\n"
         "1<x>\n"
         "1<a x>\n"
         "1<aa bb>\n"
         "2<k m><,R >\n"
         "1<k m,,R >\n"
         "3<aa><><>\n"
         "3< abc><><abc y>\n");
}

// ${=a} with $IFS empty or unset doesn't join $a, quoted either, before the
// operators (zsh's nojoin).
TEST(ExpansionLeftoversM20bb, EmptyIfsKeepsElementsApart) {
  Shell sh;
  expect(sh,
         "n() { print -rn -- $#; printf '<%s>' \"$@\"; print; }; a=(x yy z); b=(1 2); typeset -A h\n"
         "IFS=; n \"${=a:#x}\" \"${#${=a:#x}}\" \"${=a:^b}\" \"${=a#x}\" \"${a:#x}\"; h[${=a:^b}]=1; n \"${(@k)h}\"\n"
         "unset IFS; n \"${=a:#x}\" \"${#${=a:#x}}\" \"${=a:^b}\" \"${a:#x}\"; h=(); h[${=a:^b}]=1; n \"${(@k)h}\"",
         "11<yy><z><2><x><1><yy><2><><yy><z><xyyz>\n"
         "1<x1yy2>\n"
         "8<yy><z><2><x><1><yy><2><x yy z>\n"
         "1<x 1 yy 2>\n");
}

// Zipped with an empty array a scalar, or an array joined by the quotes, is one
// empty word in double quotes; a list kept apart, an (A)'s and a ${^…}'s none.
TEST(ExpansionLeftoversM20bb, ZipWithNothing) {
  Shell sh;
  expect(sh,
         "n() { print -rn -- $#; (( $# )) && printf '<%s>' \"$@\"; print; }; a=(); x=b; e=; b=(1 2); cmd=(\"${x:^a}\"); print $#cmd; n \"${x:^a}\"; n \"${b:^a}\"; n \"${a:^a}\"; n \"${e:^a}\"; n \"p${x:^a}q\"; n \"${nosuch:^a}\"; n \"${${:-x}:^a}\"; n \"${(@)x:^a}\"\n"
         "n \"${b[@]:^a}\"; n \"${(@)b:^a}\"; n \"${(A)x:^a}\"; n \"${^x:^a}z\"; n \"${(q)x:^a}\"; n \"${#${x:^a}}\"; n \"${a:^b}\"; n ${x:^a}\n"
         "n \"${x:^^a}\"; n \"${b:^^a}\"; n \"${a:^^a}\"; n \"${a[@]:^^a}\"; n \"${b[@]:^^a}\"; n \"${e:^^a}\"\n"
         "n \"${#x:^a}\"; n \"${#b:^a}\"; n \"${#a:^a}\"; (( ${#b:^a} == 0 )) && print zero",
         "1\n"
         "1<>\n"
         "1<>\n"
         "1<>\n"
         "1<>\n"
         "1<pq>\n"
         "1<>\n"
         "1<>\n"
         "1<>\n"
         "0\n"
         "0\n"
         "0\n"
         "0\n"
         "1<''>\n"
         "1<1>\n"
         "2<><1>\n"
         "0\n"
         "1<b>\n"
         "1<1 2>\n"
         "1<>\n"
         "0\n"
         "2<1><2>\n"
         "1<>\n"
         "1<0>\n"
         "1<0>\n"
         "1<0>\n"
         "zero\n");
}

// With a (P) to come ${(P)=x:-…}'s operand isn't split as written, quoted or
// not: its blanks stay.  What its expansions give still splits.
TEST(ExpansionLeftoversM20bb, NameOperandIsNotSplit) {
  Shell sh;
  expect(sh,
         "n() { print -rn -- $#; printf '<%s>' \"$@\"; print; }; r=v; v=val\n"
         "n \"${(P)=u:-a }\"; n \"p${(P)=u:- a }q\"; n \"${(P)=u:-a  b}\"; n \"${(P)=u:-r }\"; n \"${(P)=u:-r}\"; n \"${(P)=r:+r }\"; n \"${(P)=r+ r}\"; s=\"${(P)=u:- a b }\"; n \"$s\"; n \"${=u:- a b }\"\n"
         "n p${(P)=u:- a }q; export t=p${(P)=u:-a }q; print -r -- \"<$t>\"; case \"pa q\" in p${(P)=u:-a }q) print y;; esac\n"
         "y=' d e '; n ${(P)=u:-$y}; s=${(P)=u:-$y}; n \"$s\"",
         "1<a >\n"
         "1<p a q>\n"
         "1<a  b>\n"
         "1<r >\n"
         "1<r>\n"
         "1<r >\n"
         "1< r>\n"
         "1< a b >\n"
         "4<><a><b><>\n"
         "1<p a q>\n"
         "<pa q>\n"
         "y\n"
         "1<d e>\n"
         "1<d e>\n");
}

// Text that must stay one word (`[[ ]]`, case, here-strings, a replacement or a
// pattern, typeset's value) ends where an operand's end cuts it: zsh's singsub
// takes the first word.  An assignment's value is joined.
TEST(ExpansionLeftoversM20bb, CutsInOneWord) {
  Shell sh;
  expect(sh,
         "[[ \"${(z)=u:-a }\" == a ]]; print $?; [[ -z \"${(z)=u:- }\" ]]; print $?; [[ \"${=u:-a }\" == 'a ' ]]; print $?; [[ a = \"${=u:-a }\" ]]; print $?; [[ ${=u:-a } = a ]]; print $?; [[ \"p${=u:- a }q\" = p ]]; print $?\n"
         "case \"${(z)=u:-a }\" in 'a ') print y;; a) print z;; esac; case a in \"${=u:-a }\") print z;; esac\n"
         "cat <<< \"${(z)=u:-a }\"; cat <<< \"${=u:-a }\"; cat <<< \"${=u:- a }\"; x=abca; print -r -- \"${x/b/${(z)=u:-a }}\" \"${x#\"${=u:-a }\"}\"\n"
         "v=\"${=u:- a }\"; print -r -- \"<$v>\"; export V=\"${(z)=u:-a }\"; print -r -- \"<$V>\"; typeset w=\"p${=u:-a }q\"; print -r -- \"<$w>\"",
         "0\n"
         "0\n"
         "1\n"
         "0\n"
         "0\n"
         "0\n"
         "z\n"
         "z\n"
         "a\n"
         "a\n"
         "\n"
         "aaca bca\n"
         "< a >\n"
         "<a>\n"
         "<pa>\n");
}

}  // namespace
}  // namespace jfsh
