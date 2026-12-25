// M20 phase 20cc: the regressions 20bb left (TODO.md's Left list): nested
// splits at a separator that isn't blank or with $IFS empty, (P) with (k),
// (v), an assignment or an unset name read on, an operand's split pieces
// under GLOB_SUBST, (z) after the quotings, scalar and SH_GLOB searches,
// lone empty elements, (e)'s kept escapes and cut assignments.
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

// A nested value split at an $IFS character that isn't blank keeps the
// empty pieces between separators as words (zsh's spacesplit gives them as
// nulstring), SH_WORD_SPLIT's split of a nested array too.
TEST(ExpansionRegressionsM20cc, NonBlankSeparatorsLeaveWords) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "setopt shwordsplit; IFS=,; o=(git \"\" ab); v=${${\"${o[@]}\"##*}:-1}; print -r -- \"$v\"\n"
         "n ${${\"${o[@]}\"##*}:-1}; v=${${\"${o[@]}\"#git}:-1}; print -r -- \"$v\"; print ${#${\"${o[@]}\"##*}}\n"
         "unsetopt shwordsplit; x=a,,b; print ${#${=x}}; n ${${=x}}; x=,a,,b,; n ${(o)${=x}}",
         ",,\n"
         "3 <||>\n"
         ",,ab\n"
         "3\n"
         "3\n"
         "3 <a||b>\n"
         "5 <a|b|||>\n");
}

// With $IFS set and empty a nested array that is split stays its elements
// (zsh's nojoin), its words GLOB_SUBST or ${~…} made active too.
TEST(ExpansionRegressionsM20cc, EmptyIfsKeepsNestedElementsApart) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "IFS=; n=(g h); a=(${=${~n}}); print $#a; a=(${=${~n}:-x}); print $#a\n"
         "setopt shwordsplit; a=(${${~n}}); print $#a; a=(${${n}}); n $a; n \"${${n}}\"",
         "2\n"
         "2\n"
         "2\n"
         "2 <g|h>\n"
         "1 <gh>\n");
}

// Under (P) a (k) or (v) is the named parameter's, not the subscript's.
TEST(ExpansionRegressionsM20cc, IndirectKeysAndValuesAreTheNamed) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "typeset -A h; h=(git \"a b\" foo.c 2); print -r -- \"${${(Pkv)h[(i)g*]}:#g*}|\" ${${(Pv)h[(i)g*]}:t}\"|\"\n"
         "h=(git x foo.c 2); x=y; git=G; n ${(Pv)h[(i)g*]} ${(Pk)h[(r)x]} ${${(Pv)h[(i)g*]}} ${${(Pk)h[(r)x]}}",
         "| |\n"
         "4 <G|y|G|y>\n");
}

// An inner (P)'s unset name with a character read on (`b1#`) is no name
// to assign to.
TEST(ExpansionRegressionsM20cc, UnsetNameReadOnIsNoName) {
  Shell sh;
  expect(sh,
         "print -rl -- ${${(P)b1#=ls}}; print -r -- $?\n"
         "(print -r -- ${${(qqq)=${(Pq)+b1#=ls}:l}}); (print ${${(P)b1-=x}}); (print ${${(P)b1#:=x}}); print ${+b1}",
         "",
         "jfsh:1: not an identifier: b1#\n");
}

// An inner (P)'s assignment goes to the parameter its value names, its
// subject a nested ${…} too.
TEST(ExpansionRegressionsM20cc, InnerIndirectAssignsTheNamedParameter) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "u=r; x=X; n \"${${(P)u::=x}}\"; typeset -p r\n"
         "unset r; n ${${(P)${u}::=x}} \"${${(P)${:-r}::=y}}\"; print -r -- $r\n"
         "u=a[2]; a=(1 2 3); n ${${(P)u::=x}}; n $a; u=1; set -- a b; n ${${(P)u::=x}}; n \"$@\"\n"
         "(u=\"r \"; print ${${(P)u::=r }}); (u=\"a b\"; print ${${(P)u:=x}}); (u=1x; print ${${(P)u::=x}})",
         "1 <X>\n"
         "typeset r=x\n"
         "2 <X|>\n"
         "y\n"
         "1 <X>\n"
         "3 <1|x|3>\n"
         "1 <X>\n"
         "2 <x|b>\n",
         "jfsh:5: not an identifier: r \n"
         "jfsh:5: bad substitution\n"
         "jfsh:5: not an identifier: 1x\n");
}

// What an operand's (s) or (f) left unsplit is text to the split of
// ${=x:-…}, GLOB_SUBST or not.
TEST(ExpansionRegressionsM20cc, SplitOperandPiecesStayText) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "setopt globsubst; l=$'k m\\nR b'; v=${(j:;:)=u:-${(f)l}}; print -r -- $v\n"
         "n ${=u:-${(f)l}} ${(q)=u:-${(f)l}}; l='k m,R b'; n ${#${=u:-${(s:,:)l}}}; setopt shwordsplit; n ${(q)u:-${(s:,:)l}}",
         "k m;R b\n"
         "4 <k m|R b|k\\ m|R\\ b>\n"
         "1 <2>\n"
         "2 <k\\ m|R\\ b>\n");
}

// (A)= with $IFS empty or unset keeps the words apart in double quotes.
TEST(ExpansionRegressionsM20cc, EmptyIfsArrayAssignmentStaysApart) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "IFS=; a=(x y); b=(\"${(A)=u::=${a[@]}}\"); print $#b ${#u}; unset IFS; b=(\"${(A)=u:=${a[@]}}\"); print $#b ${#u}",
         "2 2\n"
         "2 2\n");
}

// Under ${^…} an operand of no words in double quotes is one empty word
// after (z) or (P), whose value is a new one.
TEST(ExpansionRegressionsM20cc, LexedOrIndirectEmptyOperandIsAWord) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(); setopt rcexpandparam; b=(\"${(z)u:-${a[@]}}\"); print $#b; b=(\"${(P)u:-${a[@]}}\"); print $#b\n"
         "unsetopt rcexpandparam; b=(\"${(z)^u:-${a[@]}}\" \"${(@z)^u:-\"${a[@]}\"}\" \"${^u:-${a[@]}}\"); print $#b\n"
         "n \"${#${(zk)x:+$@}}\"",
         "1\n"
         "1\n"
         "2\n"
         "1 <0>\n");
}

// In double quotes a list of no words is no name for (P), but an empty
// array (zsh's multsub returning 1).
TEST(ExpansionRegressionsM20cc, EmptyListIsNoNameForIndirect) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "n=(git a1); o=(); n \"${${(PA)^${o[@]}:^n}}\" z; n \"${${(P)${o[@]}:^n}:1}\" z; n \"${(PA)^${o[@]}:^n}\" z\n"
         "x=; (n \"${${(P)${x}:^n}}\")",
         "2 <|z>\n"
         "2 <|z>\n"
         "1 <z>\n",
         "jfsh:3: parameter name reference used with array\n");
}

// Double quotes beside nothing but (A) or (u) values of one empty element
// make no word.
TEST(ExpansionRegressionsM20cc, LoneEmptyElementIsNoWord) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "e=; a=(\"${(A)e}\"); print $#a; a=(\"${(A)nosuch}\" \"${(A)e}${(A)e}\" \"${(A)e:-}\"); print $#a\n"
         "a=(x\"${(A)e}\" \"\"${(A)e} \"${(A)e}x\" \"${(A)e}$e\"); print $#a; o=(\"\" \"\"); a=(\"${(u)o[@]}\"); print $#a; a=(\"${(u)o}\"); print $#a\n"
         "print ${#:-\"${(A)nosuch}\"} \"${#:-\"${(A)nosuch}\"}\" ${#:-\"\"}; a=(1 2 3); (a[${#:-\"${(A)nosuch}\"}]=Q; print $a)\n"
         "f() { print $#; }; f \"${(A)e}\" \"${=u:-a \"${(A)e}\" b}\"",
         "0\n"
         "0\n"
         "4\n"
         "0\n"
         "1\n"
         "0 0 1\n"
         "2\n",
         "jfsh:4: a: assignment to invalid subscript range\n");
}

// An (e) after (q), (b) or :q takes one backslash of each two, as zsh's,
// but where GLOB_SUBST or ${~…} makes the value zsh's tokens unquoted: there
// it takes none.
TEST(ExpansionRegressionsM20cc, EvalKeepsEscapesOnlyWhereTheyCount) {
  Shell sh;
  expect(sh,
         "print -r -- ${(qe)u:-a\\\\b} ${(qe)${u:-a\\\\b}} ${(be)u:-a\\\\b} ${(qe)${u:-a\\\\ b}}; x='a\\;b'; print -r -- ${(qe)${~x}}\n"
         "setopt globsubst; x='\\g*'; print -r -- \"${(e)${x}:q}\" \"${(qe)${x}}\" ${(qe)${x}}; x='a\\\\b'; print -r -- \"${(qe)${x}}\" ${(qe)${x}}\n"
         "x='a\\;b'; print -r -- \"${(qe)${x}}\" ${(qe)${x}} ${(be)${x}}",
         "a\\b a\\b a\\b a\\\\ b\n"
         "a\\\\;b\n",
         "jfsh:2: no matches found: \\\\g*\n");
}

// (q), (b) and (Q) work before (z) lexes, as in zsh; with $IFS unset a
// scalar assignment keeps (zq)='s elements apart.
TEST(ExpansionRegressionsM20cc, ZLexesWhatIsQuoted) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(print RUN); x=abc; (unset IFS; v=${(zq)=x:+${a[@]}}; print -r -- \"$v\"); v=${(zq)=x:+${a[@]}}; print -r -- \"$v\"\n"
         "x='a (b|c)'; n \"${(zq)=x}\" ${(zq)x} \"${(zb)=x}\"; x='a;b'; n \"${(zq)=x}\"\n"
         "x=\"a 'b c'\"; n ${(Qz)x}; a=(\"a 'b c'\" \"d e\"); n \"${(Qz)a[@]}\"\n"
         "IFS=:; x=aa:; n ${(zq)=x}; a=(aa ''); n ${(zq)=a} \"${(zq)a[@]}\"; a=(); n ${(zq)=a}",
         "print RUN\n"
         "print\\ RUN\n"
         "5 <a|\\(b\\|c\\)|a\\ \\(b\\|c\\)|a|\\(b\\|c\\)>\n"
         "1 <a\\;b>\n"
         "3 <a|b|c>\n"
         "5 <a|b|c|d|e>\n"
         "1 <aa>\n"
         "3 <aa|aa|''>\n"
         "1 <''>\n");
}

// A scalar's search pattern is the text with `*` after it, matched
// against the whole rest (zsh's getarg): `foo|x` is `foo|x*`.
TEST(ExpansionRegressionsM20cc, ScalarSearchMatchesTheRest) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "s='a foo x'; p='foo|x'; n ${s[(i)$p]} ${s[(i)foo|x]} ${s[(i)x|foo]} ${s[(i)(foo|x)]} ${s[(r)$p]} ${s[(I)$p]}\n"
         "b=(foo x); n ${s[(i)${(~j:|:)b}]}; s[(i)$p]=Q; n $s\n"
         "(setopt shglob; s='a foo x'; n ${s[(i)$p]}); (emulate sh; s='a foo x'; n ${s[(i)$p]} ${s[(r)$p]})",
         "6 <7|7|3|3|x|7>\n"
         "1 <7>\n"
         "1 <a foo Q>\n"
         "1 <7>\n"
         "2 <6|x>\n");
}

// A search pattern with a `)` that closes nothing matches nothing (zsh's
// patcompile fails).
TEST(ExpansionRegressionsM20cc, UnclosedParenMatchesNothing) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(x ')x'); p='x|)x'; n \"${a[(i)$p]}\" \"${a[(I)$p]}\" \"${a[(r)$p]}\" \"${a[(R)$p]}\"\n"
         "p=')x'; n ${a[(I)$p]} ${a[(i)$p]}; p='[)]x'; n ${a[(I)$p]}; n ${a[(I)\\)x]}\n"
         "s='x)x'; p='x|)x'; n ${s[(i)$p]} ${s[(I)$p]}; p='x|)x'; a[(i)$p]=Q; n $a\n"
         "(emulate sh; a=(x ')x'); p='x|)x'; n ${a[(I)$p]} ${a[(i)$p]})",
         "4 <3|0||>\n"
         "2 <0|3>\n"
         "1 <2>\n"
         "1 <2>\n"
         "2 <4|0>\n"
         "3 <x|)x|Q>\n"
         "2 <0|2>\n");
}

// Under SH_GLOB a search's `(` is a character (zsh's patcompile has no
// groups then), so is a `)` but where an alternative starts; in element
// assignments too.
TEST(ExpansionRegressionsM20cc, ShGlobSearchHasNoGroups) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "setopt shglob; a=(foo x); p='foo|x|'; n \"${a[(r)($p)]}\" \"${a[(r)(foo|x|)]}\" \"${a[(r)$p]}\"\n"
         "p='(foo|x)'; n \"${a[(r)$p]}\"; p='foo|x'; n \"${a[(r)($p)]}\" \"${a[(r)$p]}\"\n"
         "p='foo|x|'; a[(r)($p)]=Q; n $a; a=('(x)' x); p='(x)'; a[(i)$p]=Q; n $a\n"
         "s='a(b)c x'; p='(b)'; s[(i)$p]=Q; n $s; s='a)b x'; p='x|)'; s[(i)$p]=Q; n $s; (s=x; s[(i)$p,(I)$p]=Q)",
         "3 <||foo>\n"
         "1 <>\n"
         "2 <|foo>\n"
         "3 <foo|x|Q>\n"
         "2 <Q|x>\n"
         "1 <aQb)c x>\n"
         "1 <a)b xQ>\n",
         "jfsh:5: invalid subscript\n");
}

// In a subscript a (~j) separator stays active after a :s whose
// replacement has a `$`.
TEST(ExpansionRegressionsM20cc, JoinSeparatorAfterACodeReplacement) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(xa y 1a '$pa'); b=(xa y); p=1; n \"${a[(r)${(~j:|:q)b:s/x/$p/}]}\" \"${a[(i)${(~j:|:q)b:s/x/$p/}]}\"\n"
         "n \"${a[(r)${(~j:|:b)b:s/x/$p/}]}\" \"${a[(r)${(~j:|:q)b:s/x/1/}]}\"",
         "2 <y|2>\n"
         "2 <y|y>\n");
}

// A command line's assignment of double-quoted text an operand's end cuts
// assigns the words as an array (zsh's addvars), which a tied scalar
// refuses.
TEST(ExpansionRegressionsM20cc, CutQuotedValueAssignsAnArray) {
  Shell sh;
  expect(sh,
         "(typeset -T P p; P=\"${=u:-a }\"); (typeset -T P p; P=(a b)); (typeset -T P p; readonly P; P=(a b)); typeset -T P p; p=\"${=u:- b}\"; print -r -- \"<$P>\"\n"
         "v=\"${=u:-a }\"; print -r -- ${#v} \"<$v>\"; v=\"x${=u:- a }y\"; typeset -p v; v=${=u:-a }; typeset -p v\n"
         "a=(1 2 3); a[2]=\"${=u:-a }\"; print -r -- ${#a}; v=x; v+=\"${=u:-a }\"; print -r -- ${#v}\n"
         "typeset -A h; (h[k]=\"${(z)=u:-a }\"); readonly r=\"${=u:-a }\"; typeset -p r; (setopt ksharrays; x=b; v=\"${(z)=u:-$x }\"; print -r -- \"<$v>\")",
         "<:b>\n"
         "2 <a >\n"
         "typeset -a v=( x a y )\n"
         "typeset v=a\n"
         "4\n"
         "3\n"
         "typeset -r r=a\n"
         "<b>\n",
         "jfsh:1: P: attempt to assign array value to non-array\n"
         "jfsh:1: P: attempt to assign array value to non-array\n"
         "jfsh:1: read-only variable: P\n"
         "jfsh:4: h: attempt to set slice of associative array\n");
}

// Under GLOB_SUBST (emulate sh and ksh too, where SH_GLOB makes `|` no
// token) an (e) takes no backslash whatever level wrote it: `emulate sh;
// eval print -r -- ${(e)${(qe)${x}}}` ran the command x holds.
TEST(ExpansionRegressionsM20cc, EvalAfterAnEvalUnderGlobSubst) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "for o in 'emulate sh' 'emulate ksh' 'emulate zsh; setopt globsubst shwordsplit'; do\n"
         "  eval $o; x='a\\;touch R'; eval print -r -- ${(e)${(qe)${x}}} ${(be)${(qe)${x}}}; y=${(e)${(qe)${x}}}; eval \"print -r -- $y\"\n"
         "  [[ $o = *zsh* ]] || { x='a\\|touch R'; eval print -r -- ${(e)${(qe)${x}}}; y=${(e)${(qe)${x}}}; eval \"print -r -- $y\"; }\n"
         "done\n"
         "print -rl -- *(N)",
         "a\\;touch R a\\\\;touch R\n"
         "a\\;touch R\n"
         "a\\|touch R\n"
         "a\\|touch R\n"
         "a\\;touch R a\\\\;touch R\n"
         "a\\;touch R\n"
         "a\\|touch R\n"
         "a\\|touch R\n"
         "a\\;touch R a\\\\;touch R\n"
         "a\\;touch R\n"
         "\n");
}

// What ${~x} makes a token, a value's backslash before a `>`, `<` or `|` and
// the `>`, a (q), (b) or :q leaves bare, as zsh's (its Bnullkeep), so that an
// (e) of it takes the right ones; a `#`, `%` or `/` between them makes it
// text.  Quoted twice, zsh's eval writes Q.
TEST(ExpansionRegressionsM20cc, QuotedTokensAreZshs) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "x='a\\>M'; eval print -r -- ${(qe)${~x}}\n"
         "(setopt globsubst; eval print -r -- ${(qe)u:-$x})\n"
         "eval print -r -- ${(e)${${~x}:q}}; eval print -r -- ${${(e)${${~x}:q}}}\n"
         "eval print -r -- ${(e)${${~x:q}}:q}; eval print -r -- ${(e)${(qe)${~x}}}\n"
         "x='a\\<M'; eval print -r -- ${(qe)${~x}}\n"
         "(setopt shwordsplit; x='a\\|touch N'; eval print -r -- ${(e)${${~x}:q}})\n"
         "x='a\\>M'; eval print -r -- ${(e)${${${~x}:q}#x}}; eval print -r -- ${(e)${${${~x}:q}/a/b}}\n"
         "eval print -r -- ${(e)${${${~x}:q}%x}}; y=${(e)${${${~x}:q}//a/b}}; eval print -r -- $y\n"
         "eval print -r -- ${(e)${${(qe)${~x}}#a}}\n"
         "[[ -e M || -e N ]] || print none\n"
         "x='a\\>Q'; eval print -r -- ${(qe)${(q)${~x}}}; [[ -e Q ]] && print Q",
         "a>M\n"
         "a>M\n"
         "a>M\n"
         "a>M\n"
         "a\\>M\n"
         "a>M\n"
         "a<M\n"
         "a|touch N\n"
         "a>M\n"
         "b>M\n"
         "a>M\n"
         "b>M\n"
         ">M\n"
         "none\n"
         "Q\n");
}

// They stay tokens through (U), (j), (l), a subscript and :s, and are text
// after (e), (V), (z) and (Q).  Only where the quoted value goes into the
// word itself does jfsh escape them on purpose: zsh's `${(q)${~x}}` of `a\>b`
// is `a\\>b` and of that quoted again `a\\\\>b`, an `eval` of which writes b.
TEST(ExpansionRegressionsM20cc, QuotedTokensThroughOtherLevels) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "x='a\\&>R'; eval print -r -- ${(qe)${(qe)${~x}}}; y=${(qe)${(U)${(qe)${~x}}}}; eval \"print -r -- $y\"\n"
         "x='a\\>R'; eval print -r -- ${(qe)${(Q)${(qq)${${~x}:q}}}} ${(be)${${(qq)${${~x}:q}}:Q}}\n"
         "eval print -r -- ${(qe)${${(V)${${(q)${~x}}:q}}:s/a/b/}} ${(be)${${(z)${${(q)${~x}}:q}}:s/a/b/}} ${(qe)${~x}:s/a/b/}\n"
         "eval print -r -- ${(e)${(j:,:)${(q)${~x}}}} ${(e)${(l:4:)${(q)${~x}}}} ${(e)${${(q)${~x}}[1,-1]}} ${(qe)${(q-)${~x}}}\n"
         "eval print -r -- ${(qe)${${(z)${${~x}:q}}#a}}; x='a\\|touch R'; eval print -r -- ${(qe)${${(z)${${~x}:q}}#a}} ${(qe)${(z)${${~x}:q}}}\n"
         "print -rl -- *(N)\n"
         "x='a>b'; print -r -- ${(qe)${(q)${~x}}} ${#${(q)${~x}}}; x='a\\>b'; print -r -- ${#${(q)${~x}}} ${(q)${~x}} ${(q)${(q)${~x}}}",
         "a\\&>R\n"
         "A\\&>R\n"
         "a\\>R a\\>R\n"
         "b\\\\>R b\\\\ > R b>R\n"
         "a>R >R a>R 'a>R'\n"
         "\\ > R\n"
         "\\ | touch\\ R a\\ | touch\\ R\n"
         "\n"
         "a>b 3\n"
         "5 a\\\\\\>b a\\\\\\\\\\>b\n");
}

// With GLOB_SUBST or ${~…} at the (e)'s own level it takes no backslash,
// a plain ${(qe)~x} too, and quoting leaves a pair's first bare; a
// substitution in the value runs as written.
TEST(ExpansionRegressionsM20cc, GlobSubstEvalTakesNoBackslash) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "x='a\\\\b'; print -r -- ${(q)${~x}} ${(qe)${(q)${~x}}} ${(e)~x} ${(qe)~x}; x='a\\-b'; print -r -- ${(q)${~x}}\n"
         "setopt globsubst; x='a\\\\b'; print -r -- ${(qe)${x}} ${(e)${x}} ${(e)x} ${(e)${(q)${x}}} ${(q)${(q)${x}}} \"${(qe)${x}}\"\n"
         "x='a\\>R'; eval print -r -- ${(qe)x} ${(e)~x:q}; x='$(print -r -- \"a\\\\b\")'; print -r -- ${(e)x}\n"
         "print -rl -- *(N)",
         "a\\\\\\b a\\\\\\b a\\\\b a\\\\\\\\b\n"
         "a\\-b\n"
         "a\\\\\\b a\\\\b a\\\\b a\\\\\\b a\\\\\\\\\\b a\\\\b\n"
         "a\\>R a\\>R\n"
         "a\\b\n"
         "\n");
}

// (z) lexes a quoted operand's elements each as one word, in double quotes
// too, with (j)'s separators and an active one that is no pattern character.
TEST(ExpansionRegressionsM20cc, ZLexesAQuotedOperand) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=('a*' '(b|c)'); n \"${(zq)u:-${a[@]}}\"; n \"${(zb)u-$a}\" \"${(zqq)u:-${a[@]}}\"; n ${(zq)u:-'a|b'} \"${(zq)u:-a|b}\"\n"
         "a=('(b|c)' d); n \"${(zq)u-${(j:|:)a}}\" \"${(zq)u-${(~j:,:)a}}\"; x=ab; n \"${(zq)u-${(~r:4::;:)x}}\"",
         "2 <a\\*|\\(b\\|c\\)>\n"
         "4 <a\\*|\\(b\\|c\\)|'a*'|'(b|c)'>\n"
         "2 <a\\|b|a\\|b>\n"
         "2 <\\(b\\|c\\)\\|d|\\(b\\|c\\),d>\n"
         "1 <ab\\;\\;>\n");
}

// An active separator, (~j)'s or (~l)'s, that is a pattern character ends a
// word there.  jfsh has it as text in an operand on purpose, so it is quoted:
// zsh's words are `\$x`, `|`, `b` and `||`, `ab`.
TEST(ExpansionRegressionsM20cc, ZLexesActiveSeparatorsFirst) {
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=('$x' b); n ${(zq)u-${(~j:|:)a}}; n \"${(zq)u-${(~j:|:)a}}\"; x=ab; n \"${(zq)u-${(~l:4::|:)x}}\"",
         "3 <\\$x|\\||b>\n"
         "3 <\\$x|\\||b>\n"
         "2 <\\|\\||ab>\n");
}

// ${(@)^…} with $IFS empty is one word split, as zsh joins it; a quoted value
// is text to an (e) after (V), (%) and (z).
TEST(ExpansionRegressionsM20cc, SplitsAndEvalsOfRoundFour) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=(\"q r\" t); (IFS=; setopt shwordsplit; b=(${${(@)^a}}); n $b; b=(${=${(@)^a}}); n $b; b=(${${(@)a}}); n $b; b=(${${^a}}); n $b)\n"
         "x='a\\>M'; eval print -r -- ${(qe)${(V)${${~x}:q}}} ${(be)${(V)${(q)${~x}}}} ${(qe)${(%)${${~x}:q}}} ${(be)${(%)${(b)${~x}}}}\n"
         "eval print -r -- ${(qe)${(z)${${~x}:q}}} ${(be)${(z)${(q)${~x}}}}; eval print -r -- ${(e)${(o)${(q)${~x}}}} ${(e)${(U)${${~x}:q}}} ${(e)${(@)${(b)${~x}}}}\n"
         "print -rl -- *(N)",
         "1 <q rt>\n"
         "1 <q rt>\n"
         "1 <q rt>\n"
         "2 <q r|t>\n"
         "a\\>M a\\>M a\\>M a\\>M\n"
         "a\\ > M a\\ > M\n"
         "a>M A>M a>M\n"
         "\n");
}

// (q-) puts no quotes around a word for a token `>` and leaves it a token
// for an outer level, and (q+) and (qqqq) write a token's byte (zsh's) in
// theirs, so that no outer (e) makes it code.
TEST(ExpansionRegressionsM20cc, QuotesAroundTokensAsZshs) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "setopt globsubst; x='a\\>R'; eval print -r -- ${(be)${(q-)${(q+)${x}}}} | od -An -tx1 | tr -d ' \\n'; print; eval print -r -- ${(Qe)${(q-)${(q)${x}}}} ${(qe)${(q-)${x}}}\n"
         "x='a\\>b c'; print -r -- ${(q+)${x}} ${(qqqq)${x}} ${(q-)${x}} | od -An -tx1 | tr -d ' \\n'; print\n"
         "x='a\\;touch R'; eval print -r -- ${(qe)${(qqq)${${x}:q:q}}}; x='a>b'; print -r -- ${#${(q-)${x}}}\n"
         "print -rl -- *(N)",
         "5c61a03e525c5c0a\n"
         "2761a03e62206327202427615c3234303e622063272027615c3e622063270a\n"
         "\"a\\\\\\\\\\\\\\\\;touch\\\\\\\\ R\"\n"
         "3\n"
         "R\n"
         "R'\n");
}

// A `>` ${~x} made a token gets a backslash in the word itself, on purpose:
// zsh prints `a>b a>b`, and its eval writes y.
TEST(ExpansionRegressionsM20cc, BareTokensAreEscapedInTheWord) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "x='a>b'; print -r -- ${(q-)${~x}} ${(q+)${~x}}; a=('x>y' 'p>q r'); eval print -r -- ${(q-)${~a}}; print -rl -- *(N)",
         "a\\>b a\\>b\n"
         "x>y p>q r\n"
         "\n");
}

// A value's backslash before a character that is no token (`a\&b`) is text
// beside a word whose backslashes are known tokens, or put in by a :s.
TEST(ExpansionRegressionsM20cc, JoinedWordsKeepTheirBackslashes) {
  Shell sh;
  expect(sh,
         "x='a\\&b'; y='c\\\\d'; print -r -- ${(b)${u:-${~y}${~x}}} ${(b)${u:-$~y$~x}} ${(b)${u:-${~x}${~y}}}\n"
         "x='a\\&touch M'; a=(\"$x\" z); setopt globsubst; y=${(qe)${(~j:|:)a:s/z/$x/}}; print -r -- ${(q)y}\n"
         "v=${(b)${a:s/z/$x/}}; print -r -- \"$v\"",
         "c\\\\\\da\\\\&b c\\\\\\da\\\\&b a\\\\&bc\\\\\\d\n"
         "a\\\\\\\\\\\\\\&touch\\\\\\ M\\|a\\\\\\\\\\\\\\&touch\\\\\\ M\n"
         "a\\\\&touch M a\\\\&touch M\n");
}

// A value's backslash that ends an operand's word is text: a (j) or a cut
// that puts a `|` after it makes it no quote of that, under SH_GLOB or not.
TEST(ExpansionRegressionsM20cc, BackslashAtAWordsEndIsText) {
  Shell sh;
  expect(sh,
         "a=('b\\' '|t'); for o in 'emulate sh' 'emulate zsh; setopt globsubst'; do eval $o; v=\"${(q)${(j:,:)u:-${a[@]}}}\"; print -r -- \"$v\"; v=${(qe)${(j:|:)u:-${a[@]}}}; print -r -- \"$v\"; done\n"
         "emulate sh; x='\\\\|touch M'; v=${(qe)${(l:9:)u:-$x}}; print -r -- \"$v\"",
         "b\\\\,\\|t\n"
         "b\\\\\\|\\|t\n"
         "b\\\\,\\|t\n"
         "b\\\\\\||t\n"
         "\\ \\\\\\\\|touch\\ \\ \\ \\ \\ \\ \\ \\ \\ M\n");
}

// Past the first `$` an (e) took a backslash from, a value's token
// backslashes are text (zsh's remnulargs).
TEST(ExpansionRegressionsM20cc, BackslashAfterAnEscapedDollarIsText) {
  Shell sh;
  expect(sh,
         "x='$a|b'; print -r -- ${(q)${(qe)~x}}\n"
         "x='$y>b'; print -r -- ${(q)${(q)${(qe)~x}}}",
         "\\$a\\\\\\|b\n"
         "\\\\\\$y\\\\\\\\\\\\\\>b\n");
}

// An operand's word lands with its token backslash still quoting what is after
// it: `foo\*` of a value matches `foo*`, not a backslash (round 6's review).
TEST(ExpansionRegressionsM20cc, LandedOperandBackslashQuotes) {
  Shell sh;
  expect(sh,
         "emulate sh\n"
         "x='foo*bar'; p='foo\\*'\n"
         "echo ${x#${pat:-$p}} ${x#${pat:-${p}}} ${x#${pat:-${pat:-$p}}} ${x/${pat:-$p}/_}\n"
         "case 'foo*' in ${1:-$p}) echo case;; esac\n"
         "[[ 'foo*' = ${1:-$p} ]] && echo cond\n"
         "[[ 'foo\\*' = ${1:-$p} ]] || echo no backslash\n"
         "emulate zsh\n"
         "a=('foo*' 'foo\\*' fooX)\n"
         "print -r -- ${a:#${u:-$~p}} , ${a[(i)${u:-$~p}]} , ${a#${u:-${u:-$~p}}}\n"
         "setopt globsubst\n"
         "print -r -- ${a:#${u:-$p}} , ${a:#${${p}}} , ${a:#${=u:-$p}}\n"
         "p='\\[x\\]*'; case '[x]y' in ${u:-$p}) print brackets;; esac",
         "bar bar bar _bar\n"
         "case\n"
         "cond\n"
         "no backslash\n"
         "foo\\* fooX , 1 , foo\\* fooX\n"
         "foo\\* fooX , foo\\* fooX , foo\\* fooX\n"
         "brackets\n");
}

// ... in a file glob too: `rm -f -- ${1:-$p}` takes the file p names.
TEST(ExpansionRegressionsM20cc, LandedOperandBackslashGlobs) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "touch 'g*1' 'g\\*2' keep\n"
         "p='g\\**'\n"
         "print -rl -- ${u:-$~p}\n"
         "setopt globsubst\n"
         "for f in ${u:-${p}}; do print -r -- for $f; done\n"
         "(emulate sh; rm -f -- ${1:-$p}; echo *)",
         "g*1\n"
         "for g*1\n"
         "g\\*2 keep\n");
}

// A (~s) separator is a token where the value's character is one: under
// SH_GLOB a `|` splits, and `eval` runs nothing of the rest.
TEST(ExpansionRegressionsM20cc, TokenSeparatorsAsZshs) {
  Shell sh;
  expect(sh,
         "touch() { print ran $* }\n"
         "x='\\\\|touch M'\n"
         "(emulate sh; eval print -r -- ${(qe)${(~s:|:)x}}\n"
         " eval print -r -- ${(e)${(~s:|:)x}}; a=(\"$x\" z); print -rl -- ${(~s:|:)a})\n"
         "setopt globsubst\n"
         "y='\\\\>M'; eval print -r -- ${(qe)${(~s:\\\\:)y}}\n"
         "z='\\\\\\\\|touch M'; v=${(qe)${(~s:|:)u:-$z}}; eval \"print -r -- $v\"",
         "\\ touch M\n"
         "\\ touch M\n"
         "\\\\\n"
         "touch M\n"
         "\\>M\n"
         "\\\\\\ touch M\n");
}

// A separator matches characters that are tokens as its own are: (~s:*:) a
// value's pattern character, (s:*:) one that is text.
TEST(ExpansionRegressionsM20cc, SeparatorsMatchTokensOnly) {
  Shell sh;
  expect(sh,
         "setopt noglob\n"
         "x='a*b|c'; y='a*b'\n"
         "print -rl -- ${(~s:*:)${~x}} , ${(s:*:)${~x}} , ${(~s:*:)x} , ${(s:*:)x} , ${(~s:|:)u:-$~x}\n"
         "print -rl -- ${(~s:*:)u:-a*b} , ${(~s:*:)u:-\"a*b\"} , \"${(~s:*:)${~y}}\" , ${#${(~s:*:)${~x}}}\n"
         "z='a\\*b\\c'; print -rl -- ${(~s:\\*:)${~z}} , ${(s:\\*:)${~z}} , ${(~s:*:)${~z}} , ${(s:\\:)${~z}}\n"
         "w='a>b<1-3>c-d=e'; print -rl -- ${(~s:>:)${~w}} , ${(~s:<1-3>:)${~w}} , ${(~s:-:)${~w}} , ${(~s:=:)${~w}}\n"
         "setopt shglob; print -rl -- ${(~s:|:)${~x}} , ${(~s:|:)x} , ${(s:|:)${~x}}",
         "a\n"
         "b|c\n"
         ",\n"
         "a*b|c\n"
         ",\n"
         "a*b|c\n"
         ",\n"
         "a\n"
         "b|c\n"
         ",\n"
         "a*b\n"
         "c\n"
         "a\n"
         "b\n"
         ",\n"
         "a*b\n"
         ",\n"
         "a*b\n"
         ",\n"
         "2\n"
         "a\n"
         "b\\c\n"
         ",\n"
         "a\\*b\\c\n"
         ",\n"
         "a\\*b\\c\n"
         ",\n"
         "a\\*b\n"
         "c\n"
         "a\n"
         "b<1-3\n"
         "c-d=e\n"
         ",\n"
         "a>b\n"
         "c-d=e\n"
         ",\n"
         "a>b<1-3>c\n"
         "d=e\n"
         ",\n"
         "a>b<1-3>c-d\n"
         "e\n"
         "a*b\n"
         "c\n"
         ",\n"
         "a*b\n"
         "c\n"
         ",\n"
         "a*b\n"
         "c\n");
}

// In a `[...]` a value's token backslash is a member, one written is not.
TEST(ExpansionRegressionsM20cc, TokenBackslashIsASetsMember) {
  Shell sh;
  expect(sh,
         "t=('\\b' ab ']b' cb 1b); x='[\\]a]*'\n"
         "print -r -- ${(M)t:#${~x}} , ${(M)t:#${u:-$~x}} , ${(M)t:#[\\]a]*}\n"
         "x='[!\\]a]*'; print -r -- ${(M)t:#${~x}}; x='[[:digit:]\\]]*'; print -r -- ${(M)t:#${${~x}}}",
         "\\b ab ]b , \\b ab ]b , ab ]b\n"
         "cb 1b\n"
         "\\b ]b 1b\n");
}

// A quoted value with two backslashes is a pattern for itself: zsh reads a
// backslash that isn't a token as a character, one that ends it too.
TEST(ExpansionRegressionsM20cc, QuotedValueMatchesItself) {
  Shell sh;
  expect(sh,
         "x='C:\\\\dir'\n"
         "for f in '${(q)${x}}' '${(b)${x}}' '${(q)${~x}}' '${(b)${~x}}' '${~x:q}'; do\n"
         "  eval \"case \\$x in $f) print m;; *) print n;; esac\"\n"
         "done\n"
         "emulate sh\n"
         "for f in '${(q)${x}}' '${(b)${x}}' '${x:q}' '${u:-${(q)x}}'; do\n"
         "  eval \"case \\$x in $f) print m;; *) print n;; esac\"\n"
         "done\n"
         "f='\\\\dir'; a=(\"$x\" other); print -r -- \"${x%${(q)f}}\" ${a:#${(b)${x}}}\n"
         "emulate zsh\n"
         "x='g\\1'; case $x in ${~x}) print one;; esac; case g1 in ${~x}) print no;; *) print two;; esac\n"
         "x='g\\'; case $x in ${~x}) print last;; esac\n"
         "p='\\\\*'; setopt globsubst; for s in '\\*' '\\\\*'; do [[ $s = ${(b)${p}} ]]; echo $?; done",
         "n\n"
         "n\n"
         "m\n"
         "m\n"
         "m\n"
         "m\n"
         "m\n"
         "m\n"
         "m\n"
         "C:\n"
         "one\n"
         "two\n"
         "last\n"
         "1\n"
         "0\n");
}

// An (e) value with a `$(`, `$[` or backquote not closed in it is empty and
// runs nothing, so an `eval` of the rest doesn't either.
TEST(ExpansionRegressionsM20cc, UnclosedSubstitutionFailsTheE) {
  Shell sh;
  expect(sh,
         "z() { echo ran; }; touch() { echo ran; }\n"
         "for x in 'a` z' 'a$(z' '$(z) `' 'a$[1'; do v=${(e)x}; echo \"[$v]\"; [[ -z ${(e)x} ]]; echo $?; done\n"
         "x='100$ `echo q` \\` \\$( $'; print -r -- \"${(e)x}\"\n"
         "x='\\\\`touch M`'; a=(\"$x\" z); setopt globsubst; for f in qe be Qe; do eval \"eval print -r -- p \\${($f)\\${(~s:|:)a}}\"; done",
         "[]\n"
         "0\n"
         "[]\n"
         "0\n"
         "[]\n"
         "0\n"
         "[]\n"
         "0\n"
         "100$ q ` $( $\n"
         "p\n"
         "p\n"
         "p\n");
}

// GLOB_ASSIGN's error shows the pattern as written, and a value whose only
// pattern character is quoted by its backslash is no pattern.
TEST(ExpansionRegressionsM20cc, GlobAssignNamesThePattern) {
  Shell sh;
  expect(sh,
         "setopt globassign\n"
         "p='\\\\*'; for v in '${~p}' '${${~p}}' '${u:-$~p}'; do (eval \"v=$v\") 2>&1; done\n"
         "x='b\\*'; v=p; v+=${u:-$~x}; print -r -- $v",
         "(eval):1: no matches found: \\\\*\n"
         "(eval):1: no matches found: \\\\*\n"
         "(eval):1: no matches found: \\\\*\n"
         "pb\\*\n");
}

// Splitting an operand's or a nested value, and escaping its tokens, take time
// in proportion to its length (were quadratic: minutes here).
TEST(ExpansionRegressionsM20cc, SplittingALongValueIsLinear) {
  Shell sh;
  expect(sh,
         "a=({1..200000}); x=\"${(F)a}\"; SECONDS=0\n"
         "b=(${(f)${u:-$x}}); print $#b $b[-1]\n"
         "b=(${(ps:\\n:)u:-$x}); print $#b\n"
         "b=(${(f)${~x}}); print $#b\n"
         "g=${(l:200000::> :)}; v=${(q)${~g}}; print $#g\n"
         "(( SECONDS < 20 )); print $?",
         "200000 200000\n"
         "200000\n"
         "200000\n"
         "200000\n"
         "0\n");
}

// In a subscript's search a value's last backslash quotes what follows it.
TEST(ExpansionRegressionsM20cc, SearchPatternEndsInABackslash) {
  Shell sh;
  expect(sh,
         "a=('C:*' 'C:\\x' 'C:x'); d='C:\\'; print -r -- $a[(r)$d*] ${a[(i)${d}*]} ${a[(i)${u:-$d}*]}\n"
         "typeset -A h; h=('C:*' 1 'C:\\x' 2); print -r -- ${h[(I)$d*]}\n"
         "b=('\\' '|b' b); x='\\'; print -r -- ${b[(r)$x|b]} ${b[(r)\"$x\"|b]}\n"
         "a[(r)$d*]=(); print -r -- $a",
         "C:* 1 1\n"
         "C:*\n"
         "|b b\n"
         "C:\\x C:x\n");
}

// A bad operand pattern is reported with a value's backslashes.
TEST(ExpansionRegressionsM20cc, BadPatternIsShownAsWritten) {
  Shell sh;
  expect(sh,
         "t=q; x='a\\-b'\n"
         "(eval 'print -r -- ${t:#(${~x}#}') 2>&1\n"
         "(setopt globsubst; eval 'print -r -- ${t:#(${x:+$x}#}') 2>&1",
         "(eval):1: bad pattern: (a\\-b#\n"
         "(eval):1: bad pattern: (a\\-b#\n");
}

// The backslash jfsh adds before a token that quoting left bare is no part of
// the pattern the word is, and the `!` of a `[!...]` stays one.
TEST(ExpansionRegressionsM20cc, EscapedTokensGlobAsZshs) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "s() { : > abc; : > 'a b'; : > ']z'; : > keep; }\n"
         "setopt extendedglob\n"
         "x='[\\]a]*'\n"
         "s; rm -f -- ${(q)${~x}}; print -rl -- *\n"
         "s; rm -f -- ${${~x}:q}; print -rl -- *\n"
         "s; rm -f -- ${(b)${~x}}; print -rl -- *\n"
         "s; rm -f -- ${(D)${~x}}; print -rl -- *\n"
         "x='[!\\]]*'\n"
         "s; rm -f -- ${(q)${~x}}; print -rl -- *\n"
         "x='[!a]*'\n"
         "s; rm -f -- ${(b)${~x}}; print -rl -- *\n"
         "s; print -r -- ${(q-)${~x}}\n"
         "s; print -r -- ${(q)u:-[!a]*}\n"
         "print -r -- ${u:-[!a]*}\n"
         "x='\\~*'; : > '~z'; (eval 'print -r -- ${(q)${~x}}') 2>&1; rm '~z'\n"
         "emulate sh\n"
         "x='[\\]a]*'\n"
         "s; rm -f -- ${(q)${x}}; print -rl -- *\n"
         "v=${(q)${x}}; for i in $v; do print -r -- \"$i\"; done\n"
         "rm -f -- $v; print -rl -- *",
         "keep\n"
         "keep\n"
         "keep\n"
         "keep\n"
         "]z\n"
         "a b\n"
         "abc\n"
         "]z keep\n"
         "a b abc\n"
         "a b abc\n"
         "(eval):1: no matches found: \\\\~*\n"
         "]z\n"
         "a b\n"
         "abc\n"
         "keep\n"
         "[\\\\]a]*\n"
         "]z\n"
         "a b\n"
         "abc\n"
         "keep\n");
}

// A KSH_GLOB group never closed is a bad pattern (`*(` never returned), and
// under SH_GLOB text; a `(` written in an operand is text there.
TEST(ExpansionRegressionsM20cc, UnclosedKshGroups) {
  Shell sh;
  expect(sh,
         "setopt kshglob\n"
         "for p in '*(a|b' '+(a' '?(' '@(a|' '!((a|b)' '*(a)*(b' '**(a'; do x=ab; (eval 'print -r -- ${x##${~p}}') 2>&1; (eval '[[ ab == ${~p} ]]') 2>&1; done\n"
         "emulate ksh\n"
         "x='(a|b)'\n"
         "print -r -- \"${x##*($x|b}\" \"${x##*(a|b}\" ${x#@(a}\n"
         "for p in '*(a|b' '+(a' '?(' '@(a|' '!((a|b)' '*(a)*(b' '**(a'; do x=\"z$p\"; print -r -- \"${x#z$p}\" \"[${x##$p}]\"; done\n"
         "x=foo.c; print ${x%@(.c|.h)}; case $x in *@(.c|.h)) print case;; esac\n"
         "setopt extendedglob noshglob\n"
         "x=aab\n"
         "for p in '(a#)#' '((a#)#)##' '(|a)##b' '*(*(a))b' '+(|a)' '?(*(a|))'; do (eval 'print -r -- \"${p} ${x##${~p}}\"') 2>&1; done",
         "(eval):1: bad pattern: *(a|b\n"
         "(eval):1: bad pattern: *(a|b\n"
         "(eval):1: bad pattern: +(a\n"
         "(eval):1: bad pattern: +(a\n"
         "(eval):1: bad pattern: ?(\n"
         "(eval):1: bad pattern: ?(\n"
         "(eval):1: bad pattern: @(a|\n"
         "(eval):1: bad pattern: @(a|\n"
         "(eval):1: bad pattern: !((a|b)\n"
         "(eval):1: bad pattern: !((a|b)\n"
         "(eval):1: bad pattern: *(a)*(b\n"
         "(eval):1: bad pattern: *(a)*(b\n"
         "(eval):1: bad pattern: **(a\n"
         "(eval):1: bad pattern: **(a\n"
         "(a|b) ) (a|b)\n"
         " []\n"
         " [z+(a]\n"
         " [z?(]\n"
         " [z@(a|]\n"
         " [z!((a|b)]\n"
         " []\n"
         " []\n"
         "foo.c\n"
         "case\n"
         "(a#)# b\n"
         "((a#)#)## b\n"
         "(|a)##b \n"
         "*(*(a))b \n"
         "+(|a) aab\n"
         "?(*(a|)) b\n");
}

// Only a `-` the split operand wrote itself is text to a (~s) separator.
TEST(ExpansionRegressionsM20cc, DashOfAValueSeparates) {
  Shell sh;
  expect(sh,
         "setopt globsubst; y='&-&'\n"
         "print -rl -- ${(~s:-:)=u-${(~l:6::x:)y}}\n"
         "print -rl -- ${(~s:-:)=u-$y} , ${(~s:-:)=u-a-b} , ${(s:-:)=u-a-b}",
         "xxx&\n"
         "&\n"
         "&\n"
         "&\n"
         ",\n"
         "a-b\n"
         ",\n"
         "a\n"
         "b\n");
}

// A split's empty first or last piece keeps what it is glued to apart.
TEST(ExpansionRegressionsM20cc, SplitsEmptyEndsKeepTheWordsApart) {
  Shell sh;
  expect(sh,
         "x='a,'; print -rl -- ${(s:,:)x}y x${(s:,:)x}y x${(@s:,:)x}y ${(s:,:)x}\n"
         "x='1,,2,'; print -rl -- pre${(s:,:)x}post\n"
         "x=',a'; print -rl -- x${(s:,:)x}y x${(os:,:)x}y x${(Os:,:)x}y\n"
         "x=','; print -rl -- x${(s:,:)x}y ${(s:,:)x}\n"
         "x=$'a\\n'; a=(x${(f)x}y ${(f)x}); print -r -- $#a \"$a[2]\"\n"
         "x='a,'; v=x${(s:,:)x}y; print -r -- $v \"x${(s:,:)x}y\" x${(qs:,:)x}y x${(l:2:s:,:)x}y\n"
         "v=${=${(s:,:)u-a','}}; print -r -- \"[$v]\"; v=${${(s:*:)u:-\\*'*'}}; print -r -- \"[$v]\"",
         "a\n"
         "y\n"
         "xa\n"
         "y\n"
         "xa\n"
         "y\n"
         "a\n"
         "pre1\n"
         "2\n"
         "post\n"
         "x\n"
         "ay\n"
         "x\n"
         "ay\n"
         "xa\n"
         "y\n"
         "x\n"
         "y\n"
         "3 y\n"
         "xa,y xa y xa ''y x a   y\n"
         "[a]\n"
         "[]\n");
}

// Each piece of a split operand is quoted as it was written, an empty one
// before it or not.
TEST(ExpansionRegressionsM20cc, SplitPiecesKeepTheirQuoting) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "setopt nonomatch\n"
         ": > ab; : > keep\n"
         "x=1; print -rl -- q${(~s:*:)x:+*\\*}[ab]* , ${(~s:*:)x:+*\"*\"} , q${(s:*a:)x:+\"*a\"*}b\n"
         "rm -f -- q${(~s:*:)x:+*\\*}[ab]*; print -r -- *\n"
         "a=(${(~s:*:)^x:+\"q\"*}); print -r -- $#a $a",
         "q\n"
         "*[ab]*\n"
         ",\n"
         "*\n"
         ",\n"
         "q\n"
         "ab\n"
         "ab keep\n"
         "1 q\n");
}

// An active `~` within a word stays one through a modifier or subscript;
// :q escapes only one that is text.
TEST(ExpansionRegressionsM20cc, ModifiersKeepAnExclusionsTilde) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "setopt extendedglob; x='a~b'\n"
         "v=${${~x}:q}; print -r -- \"$v\"; v=${x:q}; print -r -- \"$v\"; v=${${~x}:u:q}; print -r -- \"$v\"\n"
         "u=; v=${${u:-\"a~b\"*}:q}; print -r -- \"$v\"\n"
         ": > a1; : > a2; : > keep\n"
         "x='a*~a1'; print -r -- ${${~x}:q} ${${~x}:s/a/a/} ${${~x}[1,9]}\n"
         "rm -f -- ${${~x}:q}; print -r -- *\n"
         "x='a~b'; print -r -- ${(q-)x} ${(q-)${~x}}",
         "a~b\n"
         "a\\~b\n"
         "A~B\n"
         "a\\~b*\n"
         "a2 a2 a2\n"
         "a1 keep\n"
         "'a~b' a~b\n");
}

// Under EXTENDED_GLOB a `~` that starts a pattern, or a component of one,
// excludes from an empty pattern, which no file matches (`rm -rf d/~b*`
// took d).  And :Q drops a last backslash, as (Q).
TEST(ExpansionRegressionsM20cc, LeadingTildeExcludesFromNothing) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "setopt extendedglob nonomatch\n"
         "mkdir d; : > d/b; : > d/c; : > '~b'; : > a1\n"
         "x='~b*'; print -rl -- ~*b ${~x} a*\n"
         "print -r -- d/~b* , d/* d/~q , d/*~d/b , [ad]*~a*\n"
         "[[ '~b' == ${~x} ]]; print $?; [[ '' == ${~x} ]]; print $?; x='~a'; [[ '' == ${~x} ]]; print $?\n"
         "x='a\\'; print -r -- \"${x:Q}\" \"${(Q)x}\"; x='\"a'; print -r -- \"${x:Q}\"",
         "~*b\n"
         "~b*\n"
         "a1\n"
         "d/~b* , d/b d/c d/~q , d/c , d\n"
         "1\n"
         "0\n"
         "0\n"
         "a a\n"
         "\"a\n");
}

// A glob that fails in an external command's words fails just that command
// (zsh globs them in the child); a builtin's or function's ends the list.
TEST(ExpansionRegressionsM20cc, ExternalCommandsGlobError) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "for c in \\\n"
         "  '/bin/echo zz*; print -r -- next $?' \\\n"
         "  '/bin/echo zz* || print or' \\\n"
         "  'rm zz* && print and; print -r -- $?' \\\n"
         "  'f() { command ls zz*; print in $?; }; f; print -r -- $?' \\\n"
         "  'for i in 1 2; do nosuch zz*; print $i $?; done' \\\n"
         "  ': | /bin/cat zz*; print -r -- $pipestatus[2]' \\\n"
         "  '/bin/echo a*(q); print -r -- $?' \\\n"
         "  'print zz*; print no' \\\n"
         "  'f() { print no; }; f zz*; print no' \\\n"
         "  'zz* a; print no' \\\n"
         "  'exec /bin/echo zz*; print no' \\\n"
         "  'setopt cshnullglob; /bin/echo zz*; print -r -- csh $?' \\\n"
         "  'setopt errexit; /bin/echo zz*; print no'; do\n"
         "  (eval $c) 2>&1; print -r -- \"= $?\"\n"
         "done",
         "(eval):1: no matches found: zz*\n"
         "next 1\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "or\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "1\n"
         "= 0\n"
         "f: no matches found: zz*\n"
         "in 1\n"
         "0\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "1 1\n"
         "(eval):1: no matches found: zz*\n"
         "2 1\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "1\n"
         "= 0\n"
         "(eval):1: unknown file attribute: q\n"
         "1\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "= 1\n"
         "(eval):1: no matches found: zz*\n"
         "= 1\n"
         "(eval):1: no matches found: zz*\n"
         "= 1\n"
         "(eval):1: no matches found: zz*\n"
         "= 1\n"
         "(eval):1: no match\n"
         "csh 1\n"
         "= 0\n"
         "(eval):1: no matches found: zz*\n"
         "= 1\n");
}

// A `${...}` whose braces can't be matched in another's operand (`{}` as the
// default of a default) is passed over by the split's search for a `-`,
// which never returned.
TEST(ExpansionRegressionsM20cc, NestedDefaultNeverClosed) {
  Shell sh;
  expect(sh,
         "f() { print -rl -- \"$#\" \"$@\"; }\n"
         "print -r -- ${u:-\"${v:-{}\"} ${=u:-\"${v:-{}\"}\n"
         "print -r -- ${(~s:-:)=u:-\"${v-{}\"-b}\n"
         "(setopt shwordsplit; f -d \"${1:-${BODY:-{}}}\")\n"
         "(emulate sh; f \"${a:-${b:-{}}}\" \"${a:-${b:-{\\\"k\\\":1}}}\" \"${a:-x-${b:-{}}}\")",
         "{ {\n"
         "{-b\n"
         "2\n"
         "-d\n"
         "{}\n"
         "3\n"
         "{}\n"
         "{\"k\":1}\n"
         "x-{}\n");
}

// Under SH_GLOB a `|`, `(` or `)` written in a default within ${x%...},
// ${x#...} or ${x/.../} is text; in case and [[ ]] the `|` still separates in
// a command parsed before SH_GLOB was on, as these are.
TEST(ExpansionRegressionsM20cc, NestedDefaultOfAPatternIsText) {
  Shell sh;
  expect(sh,
         "(emulate sh; x='k|v'; echo \"${x%%${SEP:-|}*}\" \"${x#*${SEP:-|}}\" \"${x/${SEP:-|}/ }\")\n"
         "(emulate sh; x='k(v)'; echo \"${x%%${SEP:-(}*}\" ${x%${a:-${b:-)}}})\n"
         "(emulate ksh; x=foo.c; echo ${x%${s:-.@(c|h)}})\n"
         "(emulate sh; x='a|b'; case a in ${s:-a|b}) echo alt;; *) echo text;; esac; [[ a == ${s:-a|b} ]]; echo $?)\n"
         "x='k|v'; print -r -- ${x%%${SEP:-|}*} ${x#${SEP:-(k|v)}}",
         "k v k v\n"
         "k k(v\n"
         "foo.c\n"
         "alt\n"
         "0\n"
         "|v\n");
}

// A `(`, `)` or `|` written in a default is text in case, [[ ]] and a command's
// words when SH_GLOB was on as the command was parsed: in a script file with
// `emulate sh` on a line before it, but not in one command with it.
// (${x#...} and ${x/.../} read their pattern as SH_GLOB is when they run.)
TEST(ExpansionRegressionsM20cc, DefaultsGroupsAreTextWhereShGlobWasOn) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "BIN='" JFSH_BINARY "'; J=($BIN --norouter -f)\n"
         "one() {\n"
         "  print -r -- \"== $1\"\n"
         "  print -r -- \"$1\" >s1\n"
         "  cat >>s1\n"
         "  : >ab; : >a1; : >x.c\n"
         "  $J ./s1 2>&1\n"
         "}\n"
         "body=$(cat <<'B'\n"
         "case a in ${s:-a|b}) echo alt;; *) echo text;; esac\n"
         "case 'a|b' in ${s:-a|b}) echo text;; *) echo alt;; esac\n"
         "[[ a == ${s:-a|b} ]]; echo $?\n"
         "case foo.c in ${s:-*.@(c|h)}) echo alt;; *) echo text;; esac\n"
         "x='k|v'; echo \"${x%%${s:-|}*}\" ${x#*${s:-|}} ${x/${s:-(k|v)}/_}\n"
         "x=foo.c; echo ${x%${s:-.@(c|h)}} ${x/${s:-@(o|c)}/_}\n"
         "echo ${s:-@(ab|a1)} ${s:-!(ab|s1)} ${s:-a[!b]}\n"
         "rm -f ${1:-!(ab|s1)}; echo *\n"
         "B\n"
         ")\n"
         "one 'emulate sh' <<<$body\n"
         "one 'emulate ksh' <<<$body\n"
         "one '{ emulate ksh' <<<$body$'\\n}'\n"
         "one '{ emulate sh' <<<$body$'\\n}'\n"
         "one 'setopt kshglob' <<<$body\n"
         "one 'setopt shglob; unsetopt shglob' <<<$body\n",
         "== emulate sh\n"
         "text\n"
         "text\n"
         "1\n"
         "text\n"
         "k v k|v\n"
         "foo.c foo.c\n"
         "@(ab|a1) !(ab|s1) ab\n"
         "a1 ab s1 x.c\n"
         "== emulate ksh\n"
         "text\n"
         "text\n"
         "1\n"
         "text\n"
         "k v k|v\n"
         "foo.c foo.c\n"
         "@(ab|a1) !(ab|s1) ab\n"
         "a1 ab s1 x.c\n"
         "== { emulate ksh\n"
         "alt\n"
         "alt\n"
         "0\n"
         "alt\n"
         "k v k|v\n"
         "foo.c foo.c\n"
         "a1 ab a1 x.c ab\n"
         "ab s1\n"
         "== { emulate sh\n"
         "alt\n"
         "alt\n"
         "0\n"
         "text\n"
         "k v k|v\n"
         "foo.c foo.c\n"
         "@(ab|a1) !(ab|s1) ab\n"
         "a1 ab s1 x.c\n"
         "== setopt kshglob\n"
         "alt\n"
         "alt\n"
         "0\n"
         "alt\n"
         " k|v _|v\n"
         "foo f_o.c\n"
         "a1 ab a1 x.c ab\n"
         "ab s1\n"
         "== setopt shglob; unsetopt shglob\n"
         "alt\n"
         "alt\n"
         "0\n"
         "text\n"
         " k|v _|v\n"
         "foo.c foo.c\n"
         "./s1:8: no matches found: @(ab|a1)\n");
}

// ... a function's, a trap's, a sourced or autoloaded file's as when it was
// parsed, a $(...)'s when it runs.
TEST(ExpansionRegressionsM20cc, DefaultsGroupsAreAsTheirProgramWasParsed) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "BIN='" JFSH_BINARY "'; J=($BIN --norouter -f)\n"
         ": >ab; : >a1\n"
         "c='echo ${s:-@(ab|a1)}'\n"
         "print -r -- $c >f1; print -r -- $c >fa\n"
         "one() { print -r -- $1 >s1; $J ./s1 2>&1; }\n"
         "one $'setopt kshglob\\nf() { '$c$'; }\\nemulate ksh\\ng() { '$c$'; }\\nf; g; functions -c f h; h; eval \"$(functions f)\"; f'\n"
         "one $'f() {\\n  emulate -L ksh\\n  '$c$'\\n}\\nf'\n"
         "one $'emulate ksh\\nunsetopt shglob; '$c$'; eval \\''$c$'\\'; . ./f1; echo $('$c$') `'$c$'`; '$c\n"
         "one $'emulate ksh -c \\''$c$'; unsetopt shglob; '$c$'\\'; setopt kshglob; '$c\n"
         "one $'emulate ksh\\ntrap \\''$c$'\\' USR1; unsetopt shglob\\nkill -USR1 $$; :'\n"
         "one $'setopt kshglob; fpath=(.); autoload fa; setopt shglob\\nfa; unsetopt shglob; fa; '$c\n"
         "one $'setopt kshglob shglob\\nx=foo.c; unsetopt shglob; echo ${x%${s:-.(c|h)}} ${(e):-\\'${s:-@(ab|a1)}\\'}\\necho ${x%${s:-.(c|h)}}; setopt shglob; echo ${x%${s:-.(c|h)}}'\n"
         "one $'emulate ksh\\ng() { print -r -- $#; }; IFS=\\'<\\'; g ${u:-@(a<b)}'\n"
         "one $'emulate ksh\\ng() { print -r -- $#; }; IFS=\\'|\\'; g ${u:-a|b} ${u:-(a|b)}; v=${u:-a|b}; [[ $v = a\\\\|b ]]; echo $?'\n"
         "$BIN --emulate ksh $J[2,-1] -c $c 2>&1\n"
         "$BIN --emulate ksh $J[2,-1] ./f1 2>&1\n"
         "(ARGV0=ksh $J -c $c 2>&1)\n",
         "a1 ab\n"
         "@(ab|a1)\n"
         "a1 ab\n"
         "@(ab|a1)\n"
         "a1 ab\n"
         "@(ab|a1)\n"
         "a1 ab\n"
         "a1 ab\n"
         "a1 ab a1 ab\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "a1 ab\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "foo @(ab|a1)\n"
         "foo\n"
         "foo.c\n"
         "2\n"
         "4\n"
         "0\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n"
         "@(ab|a1)\n");
}

// A `<`, `>` or `!` an operand to be split writes separates its words where
// $IFS has it, unquoted and outside parentheses, as any other character.
TEST(ExpansionRegressionsM20cc, RedirectionCharactersOfIfsSplitAnOperand) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "(emulate sh; IFS='<'; for i in ${u:-a<b}; do echo $i; done; IFS=\"${u:-<}\"; set -- \"$\"${u:-<}\"\"; echo $#)\n"
         "(emulate sh; IFS='>'; set -- ${u:-a>b} \"${u:-a>b}\" ${u:-\"a>b\"}; echo $#)\n"
         "f() { print -r -- \"$#\" \"$@\"; }\n"
         "IFS='<'; f ${=u:-a<b} ${=u:-\"a<b\"} ${=u:-a\\<b} ${=u:-a'<'b<c}\n"
         "IFS='!'; f ${=u:-a!b} ${=u:-'a!b'} ${=u:-[!g]b}\n"
         "IFS='<>!'; f ${=u:-a<b>c!d} ${=u:-<a>}\n"
         "IFS='<'; y=1; f ${=z:=a<b} \"$z\" ${=y:+c<d} ${=y+c<d} ${=u-c<d} ${=u:-$z\"<\"}\n"
         "IFS='<'; f \"${(@)${=u:-(a<b)c<d}}\" ${=u:-x\\(a<b}; v=${=u:-a<b}; print -r -- \"$v\"\n"
         "IFS='>'; f ${(e)=u:-a>b} ${(q)=u:-a>b} ${(z)=u:-a>b} ${(s:x:)=u:-a>b}\n"
         "(setopt globsubst; IFS='>'; x='a>M'; eval print -r -- ${=x} ${=u:-$x} ${(q)=u:-a>M}; [[ -e M ]]; print $?)\n"
         "IFS=','; f ${=u:-a<b,c!d}",
         "a\n"
         "b\n"
         "2\n"
         "4\n"
         "6 a b a<b a<b a<b c\n"
         "5 a b a!b [ g]b\n"
         "5 a b c d a\n"
         "11 a b a<b c d c d c d a b<\n"
         "5 (a b)c d x(a b\n"
         "a<b\n"
         "7 a b a b a b a>b\n"
         "a M a M a M\n"
         "1\n"
         "2 a<b c!d\n");
}

// The `!` of a KSH_GLOB `!(...)` written in an operand is active, but not
// one that starts a bracket (in a command parsed before SH_GLOB was on).
TEST(ExpansionRegressionsM20cc, DefaultKeepsAKshNegation) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         ": >x.c; : >x.o\n"
         "(emulate ksh; set -- ${1:-x.!(o)}; print -r -- \"$@\")\n"
         "(emulate ksh; print -r -- ${1:-!(x.o)} ${u:-!()})\n"
         "(emulate ksh; print -r -- ${1:-[!(y]*} \"${1:-!(x.o)}\")\n"
         "(emulate ksh; [[ x.c == ${1:-x.!(o)} ]]; print -r -- $?)\n"
         "(eval 'print -r -- ${1:-!(x)}') 2>&1",
         "x.c\n"
         "x.c x.c x.o\n"
         "[!(y]* !(x.o)\n"
         "0\n"
         "(eval):1: no matches found: !(x)\n");
}

// Only a `~` outside groups and brackets, unquoted and with something after
// it starts an exclusion (`*~*\~` kept the `a~` it leaves out).
TEST(ExpansionRegressionsM20cc, ExclusionsSplitAsZshs) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         ": >a >'a~' >b\n"
         "setopt extendedglob\n"
         "print -r -- *~*~\n"
         "print -r -- *~*\\~\n"
         "print -r -- *~(*~)\n"
         "print -r -- *~*'~'\n"
         "print -r -- *~*[~]\n"
         "print -r -- *~a~*\\~\n"
         "print -r -- *~a*~b(N)\n"
         "print -r -- *~*~(.)\n"
         "mkdir d; : >d/x >d/y\n"
         "print -r -- */*~*/x\n"
         "x='*~*\\~'; print -r -- ${~x}\n"
         "setopt kshglob; print -r -- *~@(*\\~|d)",
         "a b\n"
         "a b\n"
         "a b\n"
         "a b\n"
         "a b\n"
         "b\n"
         "\n"
         "a b\n"
         "d/y\n"
         "a b d\n"
         "a b\n");
}

// After a glob that failed in an external command's words $_ is the last of
// them expanded, not globbed.
TEST(ExpansionRegressionsM20cc, LastWordAfterAFailedGlob) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         "(exec 2>/dev/null\n"
         "x='q w'\n"
         "/bin/echo zz* \"q r\"; print -r -- \"$_\"\n"
         "/bin/echo zz* $x; print -r -- \"$_\"\n"
         "/bin/echo zz* a \"\"; print -r -- \"[$_]\"\n"
         "/bin/echo \"a b\"zz*; print -r -- \"$_\"\n"
         "/bin/echo zz* {a,b} $nope; print -r -- \"$_\"\n"
         "setopt cshnullglob; /bin/echo zz* yy*; print -r -- \"$_\")",
         "q r\n"
         "q w\n"
         "[]\n"
         "a bzz*\n"
         "b\n"
         "yy*\n");
}

// Under CSH_NULL_GLOB a pattern before the command that matches nothing
// goes; "no match" is for the words after it, or when there is none.
TEST(ExpansionRegressionsM20cc, CshNullGlobBeforeTheCommand) {
  TempDir t;
  test::InDir in{t.path};
  Shell sh;
  expect(sh,
         ": >a1; f() { print -r -- f $#; }\n"
         "setopt cshnullglob\n"
         "for c in 'zz* print a' 'zz* yy* print a' 'zz* print a*' 'zz* f a' 'command zz* /bin/echo a' \\\n"
         "         'x=1 zz* print a' '- zz* print a' 'zz* print zz*' 'zz* yy*' 'zz* print zz* a*' 'print zz*'; do\n"
         "  (eval $c) 2>&1; print -r -- \"= $?\"\n"
         "done\n"
         "zz* >out </dev/null; print -r -- $? out",
         "a\n"
         "= 0\n"
         "a\n"
         "= 0\n"
         "a1\n"
         "= 0\n"
         "f 1\n"
         "= 0\n"
         "a\n"
         "= 0\n"
         "a\n"
         "= 0\n"
         "a\n"
         "= 0\n"
         "(eval):1: no match\n"
         "= 1\n"
         "(eval):1: no match\n"
         "= 1\n"
         "a1\n"
         "= 0\n"
         "(eval):1: no match\n"
         "= 1\n"
         "0 out\n");
}

// A subscript search's `)` in a bracket expression is a member, after a
// `[:class:]` too, and so closes nothing.
TEST(ExpansionRegressionsM20cc, SearchForABracketWithAClassAndAParenthesis) {
  Shell sh;
  expect(sh,
         "word='name) rest'; end='[[:space:])]'; i=${word[(i)$end]}; print -r -- \"tok=${word[1,i-1]}\"\n"
         "s='foo) bar'; p='[[:space:])]'; s[1,(i)$p]=''; print -r -- \"<$s>\"\n"
         "a=(x 'y)' z); p='*[[:digit:])]'; a[(r)$p]=Q; print $a\n"
         "s='ab) c'; p='[^[:alnum:])]'; q='[[:space:];)]'; print ${s[(i)$p]} ${s[(i)$q]} ${s[(I)$q]}\n"
         "p='[])]'; q='[^])]'; print ${s[(i)$p]} ${s[(I)$q]}\n"
         "s='ab( c'; p='[[:space:](]'\n"
         "(setopt shglob; print ${s[(i)$p]} ${s[(I)$p]})",
         "tok=name\n"
         "< bar>\n"
         "x Q z\n"
         "4 3 4\n"
         "3 5\n"
         "3 4\n");
}

// A search as a scalar range's second bound ends the range where the first
// (or last) start of the value ends that `*pattern` matches (zsh's getarg
// with a2), in an assignment as in a read.
TEST(ExpansionRegressionsM20cc, SearchEndsAScalarsRange) {
  Shell sh;
  expect(sh,
         "(LC_ALL=en_US.UTF-8\n"
         "s='usr/lib:bin'; p='/|:'; s[1,(i)$p]=''; print -r -- \"$s\"\n"
         "s='a:b,c:d'; p=':|,'; repeat 4; do print -r -- \"${s[1,(i)$p]}\"; s[1,(i)$p]=''; done\n"
         "s='/a:/b;/c'; p=':|;'; s[1,(r)$p]=; print -r -- \"$s\"\n"
         "p=',|;'\n"
         "for f in I R in:2: rb:3: ib:-1: Rb:2: In:2: ie; do s='a,b;c'; eval \"r=\\${s[1,($f)\\$p]}; s[1,($f)\\$p]=X\"; print -r -- \"$f <$r> $s\"; done\n"
         "s='xfoobar'; print -r -- ${s[1,(i)foo]}; s[1,(i)foo]=Q; print -r -- $s\n"
         "s='a?b'; print -r -- ${s[1,(ie)?]}; s[1,(ie)?]=Q; print -r -- $s\n"
         "s='é,ü;日本'; print -r -- ${s[2,(I)$p]}; s[2,(I)$p]=Q; print -r -- $s\n"
         "s='a,b'; s[2,(i)$p]+=X; print -r -- $s; s[(r)a,(I)$p]=Y; print -r -- $s\n"
         "a=(x b c); a[1,(r)b]=Q; print -r -- $a\n"
         "(setopt extendedglob; s='x)1'; s[1,(i)?~x]=Q; print -r -- $s)\n"
         "(setopt kshglob; s='a*b'; p='(a|b)'; print -r -- \"<${s[1,(i)$p]}>\"; s[1,(i)$p]=Q; print -r -- $s)\n"
         "setopt ksharrays\n"
         "for f in i I in:2: R; do s='a,b;c'; eval \"r=\\${s[0,($f)\\$p]}; s[0,($f)\\$p]=X\"; print -r -- \"$f <$r> $s\"; done\n"
         "s='a,b;c'; s[0,(R)z]=X; print -r -- $s\n"
         "a=(a b c); a[0,(R)z]=X; print -r -- ${a[*]}\n"
         ")",
         "lib:bin\n"
         "a:\n"
         "b,c:\n"
         "d\n"
         "\n"
         "/b;/c\n"
         "I <a,> Xb;c\n"
         "R <a,> Xb;c\n"
         "in:2: <a,b;c> X\n"
         "rb:3: <a,> Xb;c\n"
         "ib:-1: <a,b;c> X\n"
         "Rb:2: <> Xa,b;c\n"
         "In:2: <> Xa,b;c\n"
         "ie <a,b;c> X\n"
         "xfoo\n"
         "Qbar\n"
         "a?\n"
         "Qb\n"
         ",\n"
         "éQü;日本\n"
         "a,Xb\n"
         "YXb\n"
         "Q c\n"
         "Q1\n"
         "<>\n"
         "Qa*b\n"
         "i <a,> Xb;c\n"
         "I <a,> Xb;c\n"
         "in:2: <a,b;c> X\n"
         "R <a,> Xb;c\n"
         "Xa,b;c\n"
         "X a b c\n");
}

// A scalar's range is unset only where both bounds are 0 as written (zsh's
// getindex: VALFLAG_EMPTY); one from 0 that ends before the first character
// is set and empty.  KSH_ZERO_SUBSCRIPT takes an end of 0 for 1 only there.
TEST(ExpansionRegressionsM20cc, RangeEndingBeforeTheFirstCharacterIsSet) {
  Shell sh;
  expect(sh,
         "(LC_ALL=en_US.UTF-8\n"
         "(setopt nounset; s=x; print -r -- \"<${s[0,-2]}> ${#s[0,-3]}\"; print next)\n"
         "s=; print -r -- \"<${s[0,-1]-u}> <${s[0,-2]-u}> <${s[0,0]-u}> <${s[0]-u}> ${+s[0,-1]}\"\n"
         "s=x; print -r -- \"<${s[0,-2]-u}> <${s[1,-2]-u}> <${s[1,-3]-u}> <${s[1,0]-u}> <${s[0,-2]:-u}> <${s[0,-2]+u}> ${+s[0,-2]}\"\n"
         "s=aéb; print -r -- \"<${s[0,-4]-u}> <${s[0,-5]-u}> <${s[0,-3]-u}> <${s[(R)z,-4]-u}> <${s[(R)z,0]-u}> <${s[(R)z,(R)z]-u}>\"\n"
         "s=ab; : ${s[0,-3]=v}; print -r -- \"$s <${s[0,-3]=v}>\"\n"
         "a=(x y); print -r -- \"<${a[0,-3]-u}> <${a[0,0]-u}> <${a[1][0,-2]-u}>\"\n"
         "for o in ksharrays kshzerosubscript; do (setopt $o; s=ab; print -r -- \"<${s[0,-3]-u}> <${s[0,-2]-u}> <${s[0,0]-u}> <${s[1,0]-u}> <${s[(w)1,0]-u}> <${s[0,(R)z]-u}>\"); done\n"
         ")\n",
         "<> 0\n"
         "next\n"
         "<> <> <u> <u> 1\n"
         "<> <> <> <> <u> <u> 1\n"
         "<> <> <a> <> <u> <u>\n"
         "ab <>\n"
         "<> <u> <>\n"
         "<> <a> <a> <> <a> <>\n"
         "<> <a> <a> <> <> <a>\n");
}

// A `[:` is a class only as far as a `:]` that is not quoted.
TEST(ExpansionRegressionsM20cc, QuotedClassEndInABracket) {
  Shell sh;
  expect(sh,
         "x=')'; print -r -- \"${x:#[[:)]\"[[:space:])]\"}\"\n"
         "x=':[[:space:])]'; print -r -- \"<${x:#[[:)]\"[[:space:])]\"}>\"\n"
         "[[ 'f(x) y' = [[:]\"[[:space:])]\" ]]; print $?",
         ")\n"
         "<>\n"
         "1\n");
}

}  // namespace
}  // namespace jfsh
