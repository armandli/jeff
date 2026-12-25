// M20 phase 20dd: words and patterns.  A word's unclosed `(`; SH_GLOB as it
// was at parsing (case patterns, splits, .zwc files) and in searches;
// bracket expressions with unknown or malformed classes; empty elements in
// double quotes; searches bounding a scalar's range, read and assigned.
// Expected values from zsh 5.9 (`zsh -f`, scripts read from a file).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::InDir;
using test::Shell;
using test::TempDir;
using test::Utf8Ctype;

// Runs script a line at a time, as a file is, in a directory of its own.
void expect(const std::string& script, strv out, strv err = {}) {
  TempDir dir;
  InDir in{dir.path};
  Utf8Ctype utf8;
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// A word whose `(` is never closed ends at a `;`, `&`, `<`, `>`, newline or
// the input's end (zsh's gettokstr, LX2_BREAK), and is a bad pattern.
TEST(WordsPatternsM20dd, UnclosedGroupsEndAtSeparators) {
  expect("/bin/echo zz(; print r\n"
         "/bin/echo zz(a|b & wait; print s\n"
         "eval \"print -r -- x(y > out; print t\"; print -r -- . *(N)\n"
         "print u\n",
         "r\n"
         "s\n"
         ".\n"
         "u\n",
         "jfsh:1: bad pattern: zz(\n"
         "jfsh:2: bad pattern: zz(a|b \n"
         "(eval):1: bad pattern: x(y \n");
  expect("until /bin/echo zz(; do print B; break; done\n"
         "print after\n",
         "B\n"
         "after\n",
         "jfsh:1: bad pattern: zz(\n");
  expect("eval \"for i in 1 2; do print a(b; print $i; done\"\n"
         "print end\n",
         "end\n",
         "(eval):1: bad pattern: a(b\n");
  expect("x=ab; case $x in a(b|c)) print y;; esac; eval \"print a(; print z\"\n"
         "print end\n",
         "y\n"
         "end\n",
         "(eval):1: bad pattern: a(\n");
}

// (z) ends an unclosed group's word at the same places.
TEST(WordsPatternsM20dd, UnclosedGroupsInZ) {
  expect("n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "n ${(z):-'echo a(b; c'}\n"
         "n ${(z):-'a(b|c) d(e & f'}\n"
         "n ${(z):-'x=(a b; c) d'}\n",
         "4 <echo|a(b|;|c>\n"
         "4 <a(b|c)|d(e |&|f>\n"
         "7 <x=(|a|b|;|c|)|d>\n");
  expect("n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=('for f in *(.}' 'foo(a}' '{ echo a(b }' 'foo(a} ')\n"
         "for x in $a 'foo(a}}' 'foo(a)}' 'foo(a};b'; do\n"
         "  n ${(z)x}\n"
         "done\n"
         "eval 'echo a(b}'\n"
         "print $?\n"
         "eval 'x=a(b};print b'\n"
         "print $? $x\n"
         "eval 'local x=c(d}'\n"
         "print $? $x\n",
         "4 <for|f|in|*(.}>\n"
         "1 <foo(a}>\n"
         "3 <{|echo|a(b }>\n"
         "1 <foo(a} >\n"
         "1 <foo(a}}>\n"
         "2 <foo(a)|}>\n"
         "4 <foo(a|}|;|b>\n"
         "1\n"
         "b\n"
         "0 a(b}\n"
         "0 c(d}\n",
         "(eval):1: parse error near `}'\n");
}

// The `>(` of `<1-3>(` starts no process substitution where the input ends.
TEST(WordsPatternsM20dd, NumericRangesBeforeAnUnclosedGroup) {
  expect("for r in 1-3 - 1- -3; do eval \"x=a<$r>(b\"; print -r -- $? $x; done\n"
         "eval 'print a<1-3>(b'\n"
         "print $?\n"
         "eval 'x=a>(b'\n"
         "print $?\n",
         "0 a<1-3>(b\n"
         "0 a<->(b\n"
         "0 a<1->(b\n"
         "0 a<-3>(b\n"
         "1\n"
         "1\n",
         "(eval):1: bad pattern: a<1-3>(b\n"
         "(eval):1: parse error near `x=a>(b'\n");
}

// A closed group is one word with its blanks and separators where zsh's is:
// array assignments, qualifiers, process substitutions, numeric globs.
TEST(WordsPatternsM20dd, ClosedGroupsAreOneWord) {
  expect("touch ab ac b1 b7\n"
         "a=(x (ab|b) y b<1-5> )\n"
         "print 'one' $#a\n",
         "one 4\n");
  expect("touch ab ac b1 b7\n"
         "print a(b|c) b<1-5> a*(N) a*(e:'[[ $REPLY = ab ]]':)\n"
         "print x(a b|c)(N) y\n"
         "a=(1 2 # c )\n"
         "3)\n"
         "print $a\n"
         "cat <(print q; print r)\n",
         "ab ac b1 ab ac ab\n"
         "y\n"
         "1 2 3\n"
         "q\n"
         "r\n");
}

// The parentheses and `|` of a ${…} in a parenthesized case pattern are not
// the pattern's.
TEST(WordsPatternsM20dd, CasePatternsWithADefaultsGroup) {
  expect("case a in\n"
         "(${s:-a|b}) print y;;\n"
         "esac\n"
         "case b in (${s:-a|b}|c) print y;; esac\n"
         "case c in (${s:-a|b}|c) print y;; esac\n"
         "case 'a)' in ($(print 'a)')) print y;; esac\n",
         "y\n"
         "y\n"
         "y\n"
         "y\n");
}

// A `|` of a default is a pattern character as SH_GLOB was when the program
// was parsed, so that $IFS doesn't separate at it.
TEST(WordsPatternsM20dd, ShGlobAsParsedInSplits) {
  expect("f() { emulate -L ksh; IFS='|'; set -- ${1:-a|b}; echo $#; }\n"
         "f\n"
         "emulate ksh\n"
         "IFS='|'; set -- ${1:-a|b}; echo $#\n",
         "1\n"
         "2\n");
}

// Under SH_GLOB a `)` nothing opens ends a search's pattern after a bracket
// expression, `*` or `?` too.
TEST(WordsPatternsM20dd, ShGlobSearchEndsAtAClosingParenthesis) {
  expect("setopt shglob\n"
         "s='1) 2)'\n"
         "p='[1-9])'\n"
         "print ${s[(i)$p]} ${s[(r)$p]}\n"
         "p='?)'; print ${s[(i)$p]}\n"
         "p='*)'; print ${s[(i)$p]}\n",
         "6\n"
         "6\n"
         "6\n");
}

// A `[:name:]` that names no class adds nothing to its set.
TEST(WordsPatternsM20dd, UnknownClassesAreSkipped) {
  expect("p='[[:nope:])]'\n"
         "[[ ')' = ${~p} ]]; print $?\n"
         "[[ n = ${~p} ]]; print $?\n"
         "p='[[:nope:]a]'; [[ a = ${~p} ]]; print $?\n"
         "[[ : = ${~p} ]]; print $?\n"
         "s='a)'; p='|[[:nope:])]'; print ${s[(i)$p]} ${s[1,(I)$p]}\n",
         "0\n"
         "1\n"
         "0\n"
         "1\n"
         "2 a)\n");
}

// A character cut short by the end a search tries is incomplete there, not
// invalid.
TEST(WordsPatternsM20dd, InvalidClassEndsAScalarsRange) {
  expect("s=$'ab\\xe6a,'\n"
         "print ${#${s[1,(i)[[:INVALID:]]]}} ${#${s[1,(i)[[:INCOMPLETE:]]]}}\n",
         "5 3\n");
}

// A `(` in a bracket expression with a class in it opens no group, in an
// operand's pattern and in functions -M's arguments.
TEST(WordsPatternsM20dd, ParenthesesInBracketExpressions) {
  expect("x='(a'\n"
         "print -r -- ${x#[[:space:](]} ${x/[[:digit:](]/Q} ${x:#[[:space:](]a} .\n",
         "a Qa .\n");
  expect("zf() { return 1 }; functions -M zf 1; functions -Mm '[[:space:](z]f'; print $?\n",
         "functions -M zf 1\n"
         "0\n");
}

// An exclusion whose bracket expression is malformed after a whole one makes
// the search find nothing.
TEST(WordsPatternsM20dd, MalformedExclusions) {
  expect("setopt extendedglob\n"
         "s=abc; p='~[a][[:b[:]'\n"
         "print -r -- \"<${s[1,(R)$p]}> <${s[(r)$p]}> ${s[(i)$p]}\"\n"
         "s[1,(R)$p]=Q; print -r -- $s\n",
         "<> <> 4\n"
         "Qabc\n");
}

// In double quotes a nested array's one empty element is a word under (A) and
// the like (zsh's Nularg).
TEST(WordsPatternsM20dd, OneEmptyElementInDoubleQuotes) {
  expect("n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "a=('')\n"
         "n \"${(A)${a[@]}}\"\n"
         "n \"${(@)${a[@]}}\"\n"
         "n \"${${(@)a}}\"\n"
         "n ${(A)${a[@]}}\n"
         "a=('' ''); n \"${(A)${a[@]}}\"\n"
         "a=(); n \"${(A)${a[@]}}\"\n",
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "0 <>\n"
         "1 < >\n"
         "0 <>\n");
  expect("n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "IFS=\n"
         "for k in 1 2 3; do\n"
         "  a=(); repeat $k a+=('')\n"
         "  n \"${(A)${a[@]}}\"\n"
         "  n \"${(A)${a[@]#x}}\"\n"
         "  n \"${(A)${(@)a}}\"\n"
         "  n \"${${a[@]}}\"\n"
         "  n ${(A)${a[@]}}\n"
         "  v=\"${(A)${a[@]}}\"; print $#v ${#${(A)${a[@]}}}\n"
         "  b=(\"${(A)${a[@]}}\"); print $#b\n"
         "  [[ -n \"${(A)${a[@]}}\" ]]; print $?\n"
         "done\n"
         "a=('' x ''); n \"${(A)${a[@]}}\"\n",
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "0 <>\n"
         "0 0\n"
         "1\n"
         "1\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "0 <>\n"
         "0 0\n"
         "1\n"
         "1\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "1 <>\n"
         "0 <>\n"
         "0 0\n"
         "1\n"
         "1\n"
         "1 <x>\n");
}

// The empty pieces of a split are quoted before they go.
TEST(WordsPatternsM20dd, EmptyPiecesOfAQuotedSplit) {
  expect("emulate sh\n"
         "[[ -n ${${(qs:,:)=~u:-,}:Q} ]]; echo $?\n"
         "emulate zsh\n"
         "n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "eval 'n ${${(qs:|:)=~u:-|}}'\n"
         "n ${(s:,:)${:-,}}\n",
         "0\n"
         "0 <>\n",
         "(eval):1: no matches found: |\n");
}

// The backslash of an escaped bracket stays in an (e) search's text; an
// association's keys are matched as patterns with (k), (e) or not.
TEST(WordsPatternsM20dd, EscapedBracketsInExactSearches) {
  expect("a=('[q]' x)\n"
         "print -r -- \"<${a[(ie)\\[q\\]]}> <${a[(i)\\[q\\]]}> <${a[(re)\\[q\\]]}>\"\n"
         "typeset -A h; h=('a*' 1 x 2)\n"
         "print -r -- \"<${h[(k)ab]}> <${h[(ke)ab]}> <${h[(ie)x]}>\"\n",
         "<3> <1> <>\n"
         "<1> <1> <x>\n");
}

// Under KSH_ARRAYS a failed (r) is past the end and a failed (R) before the
// start, in reads and in assignments.
TEST(WordsPatternsM20dd, KshArraysFailedSearches) {
  expect("setopt ksharrays\n"
         "a=(Q . b ,)\n"
         "print -r -- \"<${a[@][0,(R)z]}> <${a[(R)z]}> <${a[(r)z]-u}> <${a[(r)b,(r)z]}>\"\n"
         "s=; print -r -- \"${s[(R)z,(R)z]-u}\"\n"
         "set -A t p; print -r -- \"<${t[-1,(R)z]-u}>\"\n",
         "<> <> <u> <b ,>\n"
         "u\n"
         "<>\n");
  expect("setopt ksharrays\n"
         "s=abc\n"
         "(s[(R)z]=X); print $? $s\n"
         "(s[(R)z,1]=X; print $s); print $?\n"
         "s[(r)z]=X; print $s\n"
         "s=abc; s[(R)b]=X; print $s\n"
         "s=abc; s[(r)b,(r)c]=X; print $s\n"
         "s=abc; s[(r)b,-1]+=X; print $s\n",
         "1 abc\n"
         "Xc\n"
         "0\n"
         "abcX\n"
         "aXc\n"
         "aX\n"
         "abcX\n",
         "jfsh:3: s: assignment to invalid subscript range\n");
}

// A range a search bounds is what the read gives, in assignments too.
TEST(WordsPatternsM20dd, ScalarSearchAssignments) {
  expect("s=foo.tar.gz\n"
         "t=$s; eval 't[(i).]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(I).,-1]='; print -r -- $t\n"
         "t=$s; t[1,(I).]=; print -r -- $t\n"
         "t=$s; eval 't[(r).*,(I)z]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(in:2:).]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(ib:5:).]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(r)zz]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(R)zz]=Q'; print -r -- $t\n",
         "fooQtar.gz\n"
         "foo.targz\n"
         "gz\n"
         "fooQ\n"
         "foo.tarQgz\n"
         "foo.tarQgz\n"
         "foo.tar.gzQ\n"
         "foo.tar.gz\n",
         "(eval):1: invalid subscript\n"
         "(eval):1: t: assignment to invalid subscript range\n");
}

// (w), (f) and (s:x:) searches look at words in assignments and as a
// scalar's second bound.
TEST(WordsPatternsM20dd, WordSearchesInScalars) {
  expect("s='foo bar baz'\n"
         "t=$s; eval 't[(w)2]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(wr)b*]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(wR)b*]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(w)1,(w)2]=Q'; print -r -- $t\n"
         "t=$s; eval 't[(w)2]+=Q'; print -r -- $t\n"
         "t=$s; eval 't[(wr)zz]=Q'; print -r -- $t\n"
         "t='a:b:c'; eval 't[(ws.:.)2]=Q'; print -r -- $t\n"
         "t=$'a\\nb\\nc'; eval 't[(f)2]=Q'; print -r -- ${(q)t}\n",
         "foo Q baz\n"
         "foo Q baz\n"
         "foo bar Q\n"
         "Q baz\n"
         "foo barQ baz\n"
         "foo bar baz\n"
         "a:Q:c\n"
         "a$'\\n'Q$'\\n'c\n",
         "(eval):1: t: assignment to invalid subscript range\n");
  expect("s='foo bar baz'\n"
         "print -r -- \"<${s[1,(w)2]}> <${s[2,(wr)b*]}>\"\n"
         "print -r -- \"<${s[(w)2,(w)3]}> <${s[(wr)b*,(wr)baz]}>\"\n"
         "s=a1; print -r -- \"<${s[1,(ws: :K)1]}>\"\n"
         "s=; print -r -- \"<${s[(w)1,-9]-u}> <${s[(w)1]-u}>\"\n"
         "s='a b'; print -r -- \"<${s[(w)5,-1]-u}> <${s[1,(w)5]-u}>\"\n",
         "<foo bar> <oo bar>\n"
         "<bar baz> <bar baz>\n"
         "<>\n"
         "<> <u>\n"
         "<b> <a b>\n");
}

// An (i) or (I) first bound gives an index, which can't start a range: zsh
// assigns there, whatever commas follow, before it says so.
TEST(WordsPatternsM20dd, SearchIndexBeforeCommas) {
  expect("a=(1 2 3 4); eval 'a[(i)3,1,2]=Q'; print $? $a\n"
         "a=(1 2 3 4); eval 'a[(i)3,4]=Q'; print $? $a\n"
         "a=(1 2 3 4); eval 'a[(i)3,1,2]+=Q'; print $? $a\n"
         "s='foo bar baz'; eval 's[(i)b,1,2]=Q'; print $? $s\n"
         "s='foo bar baz'; eval 's[(I)b,1]=Q'; print $? $s\n"
         "a=(one two three four); eval 'a[(iws.:.)b*,(k)0,-3]=()'; print $? $a\n"
         "setopt ksharrays\n"
         "a=(1 2 3 4); eval 'a[(i)3,0,1]=Q'; print $? ${a[@]}\n",
         "1 1 2 Q 4\n"
         "1 1 2 Q 4\n"
         "1 1 2 3Q 4\n"
         "1 foo Qar baz\n"
         "1 foo bar Qaz\n"
         "1 one two three four\n"
         "1 1 2 Q 4\n",
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n");
}

// A second bound left out is told and read as 0, and the assignment made.
TEST(WordsPatternsM20dd, BoundsLeftOut) {
  expect("s='foo bar baz'; eval 's[(w)2,]=Q'; print $? $s\n"
         "s='foo bar baz'; eval 's[(r)b,]=Q'; print $? $s\n"
         "e=' '; s='foo bar baz'; eval 's[(w)2,$e]=Q'; print $? $s\n"
         "s='foo bar baz'; eval 's[(w)2,(w)]=Q'; print $? $s\n"
         "a=(1 2 3 4); eval 'a[(r)3,]=Q'; print $? $a\n"
         "a=(1 2 3 4); eval 'a[(r)3,]=()'; print $? $a\n"
         "a=(1 2 3 4); eval 'a[2,(r)]=Q'; print $? $a\n",
         "1 foo Qfoo bar baz\n"
         "1 foo Qfoo bar baz\n"
         "1 foo Qfoo bar baz\n"
         "1 foo Q bar baz\n"
         "1 1 2 Q 3 4\n"
         "1 1 2 3 4\n"
         "0 1 Q\n",
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n");
}

// (k) of an array gives an index, which can't start a range; the second
// bound is not read.
TEST(WordsPatternsM20dd, KeyOfAnArrayStartsNoRange) {
  expect("a=(foo bar baz)\n"
         "for x in '(Iw)^b,2' '1,(r)b' '(r)b,2' '1,2' '1,2+' '1,(w)' '1+,2'; do\n"
         "  eval \"print -r -- \\${(k)a[$x]}\"; print $?\n"
         "done\n"
         "print -r -- ${(k)a[2]} ${(k)a[(r)baz]}\n",
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "2 3\n",
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// An index's arithmetic error is told and read as 0; a later bound with a
// special character is parsed, which forgets the error, and while it stands
// no pattern matches a scalar's characters.
TEST(WordsPatternsM20dd, ErrorsBeforeAParsedBound) {
  expect("a=(1 2 3); eval 'a[1+,(r)2*]=Q'; print $? $a\n"
         "a=(1 2 3); eval 'a[1+,(r)2]=Q'; print $? $a\n"
         "a=(1 2 3); eval 'a[1+,$#a]=Q'; print $? $a\n"
         "a=(1 2 3); eval 'a[1+,2]=Q'; print $? $a\n"
         "a=(1 2 3); eval 'a[(rn:1+:)2,1+]=Q'; print $? $a\n"
         "s=abcd; e=; eval 's[$e,(R)b]=Q'; print $? $s\n"
         "s=abcd; eval 's[$e,(r)b]=Q'; print $? $s\n"
         "s=abcd; eval 's[$e,(R)b*]=Q'; print $? $s\n"
         "s=abcd; eval 's[,-1,(1)]=Q'; print $? $s\n"
         "unset u; eval 'u[1+,(R)b]=Q'; typeset -p u\n"
         "unset u; eval 'u[0]=Q'; typeset -p u\n",
         "0 Q 3\n"
         "1 Q 3\n"
         "0 Q\n"
         "1 1 2 3\n"
         "1 1 Q 2 3\n"
         "1 abcd\n"
         "1 Q\n"
         "0 Q\n"
         "1 abcd\n"
         "typeset -a u=(  )\n"
         "typeset -a u=(  )\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: u: assignment to invalid subscript range\n");
}

// typeset -u, -L, -R and -Z change what a value reads as, not what a search
// goes through; arithmetic takes the value as it is held.
TEST(WordsPatternsM20dd, SearchesSeeTheHeldValue) {
  expect("typeset -u s=abc; print -r -- \"<${s[1,(r)b]}> <${s[(r)B]}>\"\n"
         "print -r -- \"<${s[(i)b]}> <${s[-3,(rw)a*]}>\"\n"
         "typeset -Z5 z=42; print -r -- \"<${z[1,(r)4]}> <${z[(R)0,(r)z]}>\"\n"
         "print -r -- \"<${z[(i)4]}> $((z[(R)?]))\"\n"
         "(( z[(R)?]++ )); print $z\n",
         "<AB> <>\n"
         "<2> <ABC>\n"
         "<0> <000>\n"
         "<1> 2\n"
         "00043\n");
}

// Under KSH_ARRAYS (( )) assigns to the element a search finds.
TEST(WordsPatternsM20dd, KshArraysSearchesInArithmetic) {
  expect("setopt ksharrays\n"
         "a=(1 2 1); (( a[(R)1] = 7 )); (( a[(r)1]++ )); (( a[(i)z] = 4 )); print ${a[@]}\n"
         "(( a[(I)z] = 5 )); print ${a[@]}\n"
         "(eval '(( a[(R)z] = 6 ))'; print ${a[@]})\n"
         "s=ab; (( s[(re)1] = 7 )); print $s\n"
         "s=ab; (( s[(r)a] = 7 )); print $s\n",
         "2 2 7 4\n"
         "5 2 7 4\n"
         "5 2 7 4\n"
         "ab7\n"
         "7b\n",
         "(eval):1: a: assignment to invalid subscript range\n");
}

// A backslash before no pattern character is one, in an assignment's search
// as in a read's.
TEST(WordsPatternsM20dd, BackslashesInAssignedSearches) {
  expect("a=(1 b '*' ' '); a[(r)\\b]=Q; print -r -- $a; a[(r)\\*]=Z; print -r -- $a\n"
         "s='a b*c'; s[(r)\\ ]=_; print $s; s[(r)\\*]=X; print $s\n",
         "1 b *   Q\n"
         "1 b Z   Q\n"
         "a b*c_\n"
         "a bXc_\n");
}

// A second comma after a range is no subscript: text after an unbraced name,
// a bad substitution in braces; the bounds are read first.
TEST(WordsPatternsM20dd, SubscriptsWithTwoCommas) {
  expect("s=abcde x=2; a=(1 2 3)\n"
         "print -r -- $s[1,2,3]:t x$s[(r)b,$x,3]y \"$a[1,2,3]\"\n"
         "typeset -A h; h=(a,b,c 1); print -r -- $h[a,b,c]\n"
         "for t in '${s[1,2,3]}' '${a[(r)2,3,3]}' '$s[(i)b,2,3]' '$s[1,2+,3]'; do\n"
         "  eval \"print -r -- $t\"; print $?\n"
         "done\n",
         "abcde[1,2,3]:t xabcde[(r)b,$x,3]y 1 2 3[1,2,3]\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n",
         "(eval):1: bad substitution\n"
         "(eval):1: bad substitution\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// In arithmetic a range with flags and a second comma is the whole value, its
// bounds read first.
TEST(WordsPatternsM20dd, FlaggedRangesWithTwoCommasInArithmetic) {
  expect("s=7; print $(( s[(r)7,1,1] ))\n"
         "s=123; print $(( s[(r)1,2,3] )) $(( s[(w)1,(r)2,3] + 1 )) $(( s[(r)1,y=2,3] )) $y\n"
         "a=(5); print $(( a[(r)5,1,1] ))\n"
         "typeset -Z5 z=42; print $(( z[(r)4,2,3] ))\n"
         "(print $(( s[(r)1,2+,3] )))\n"
         "(print $(( s[(i)1,2,3] )))\n"
         "s=123; (( s[(w)1,2,3] += 7 )); print $s\n"
         "s=1532; (( s[(e)2,(w)-1,-1] += 1 )); print $s\n"
         "s=1532; (( s[(w)2,3,1] = 7 )); print $s\n",
         "7\n"
         "123 124 123 2\n"
         "5\n"
         "42\n"
         "130\n"
         "1533\n"
         "7\n",
         "jfsh:5: bad math expression: operand expected at end of string\n"
         "jfsh:6: invalid subscript\n");
}

// A comma that a range's first bound expands to is its own.
TEST(WordsPatternsM20dd, CommasFromAFirstBound) {
  expect("s='a,b;c'; p='a,'; s[(r)$p,2]=Q; print -r -- $s\n"
         "s='a,b;c'; p=','; q=';'; s[(r)$p,(r)$q]=Q; print -r -- $s\n"
         "a=(1 2 3); i=2; a[$i,(r)3]=(x); print $a\n",
         "Qb;c\n"
         "aQc\n"
         "1 x\n");
}

// unset of a scalar's element with a search; one with unbalanced
// parentheses is an invalid subscript.
TEST(WordsPatternsM20dd, UnsetWithSearches) {
  expect("s='foo bar'\n"
         "unset 's[(w)1]'; print -r -- \"<$s>\"\n"
         "s=abcb; unset 's[(I)b]'; print -r -- $s\n"
         "s=abcb; unset 's[(R)z]'; print -r -- $? $s\n"
         "s=abc; unset 's[(I)[(]]'; print -r -- $? $s\n"
         "a=(1 2 3); unset 'a[(]'; print -r -- $? $a\n",
         "< bar>\n"
         "abc\n"
         "1 abcb\n"
         "1 abc\n"
         "1 1 2 3\n",
         "jfsh:4: s: assignment to invalid subscript range\n"
         "jfsh:5: invalid subscript\n"
         "jfsh:6: invalid subscript\n");
  expect("a=(1 2 3); unset 'a[3,]'; print -r -- $? $#a\n"
         "setopt ksharrays\n"
         "a=(1 2 3); unset 'a[(r),]'; print -r -- $? $#a ${#a[@]}\n"
         "s='foo bar'; unset 's[(w)2,]'; print -r -- $? $s\n"
         "s='foo bar'; unset 's[2,]'; print -r -- $? $s\n"
         "s='foo bar'; unset 's[1+,(r)o*]'; print -r -- $? $s\n",
         "1 4\n"
         "1 1 3\n"
         "1 foo oo bar\n"
         "1 fooo bar\n"
         "0 o bar\n",
         "jfsh:1: bad math expression: empty string\n"
         "jfsh:3: bad math expression: empty string\n"
         "jfsh:4: bad math expression: empty string\n"
         "jfsh:5: bad math expression: empty string\n"
         "jfsh:6: bad math expression: operand expected at end of string\n");
}

// unset of a part expands and reads its subscript as an assignment does, once;
// an association's key is taken as written.
TEST(WordsPatternsM20dd, UnsetReadsItsSubscript) {
  expect("s='a(b)c'; p='*'; unset 's[(I)$p]'; print -r -- $? $s\n"
         "s=foo.bar; p=.; unset 's[(i)${p}]'; print -r -- $? $s\n"
         "s='$p.x'; p=.; unset 's[(i)$p]'; print -r -- $? $s\n"
         "s=abcde n=2; unset 's[$n]'; print $? $s; unset 's[$n,-2]'; print $? $s\n"
         "s=abcde n=2,3; unset 's[$n]'; print $? $s; unset 's[1,$n]'; print $? $s\n"
         "s=abc; unset 's[`print 2`]'; print $? $s; unset 's[2,3,1]'; print $? \"<$s>\"\n"
         "typeset -A h=('$k' 1 k 2); k=k; unset 'h[$k]'; print -r -- $? ${(kv)h}\n",
         "0 a(b)c\n"
         "0 foobar\n"
         "0 $px\n"
         "0 acde\n"
         "0 ae\n"
         "0 acde\n"
         "0 de\n"
         "0 ac\n"
         "0 <>\n"
         "0 k 2\n");
  expect("a=(x y z) n=2 p=y; unset 'a[$n]'; print $? $#a $a\n"
         "a=(x y z); unset 'a[(i)$p]'; print $? $#a $a\n"
         "a=(x y z); unset \"a[(r)$p]\"; print $? $#a $a\n"
         "a=(x y z); unset 'a[-2,-1]' 'a[-2]' 'a[4]' 'a[(r)q]'; print $? $#a $a\n"
         "a=(x y z); unset 'a[-1]'; print $? $#a $a; unset 'a[0,2]'; print $? $#a $a\n"
         "a=(x y z); unset 'a[@]'; print $? $#a; a=(); unset 'a[@]' 'a[0,2]'; print $? $#a\n"
         "i=1; a=(x y z); unset 'a[i++]'; print $? $i $#a $a\n"
         "a=(x y z); unset 'a[$(print 2; print r >&2)]' 2>&1; print $? $#a $a\n"
         "typeset -T T t; T=/a:/b; unset 't[$n]'; print -r -- $T\n"
         "setopt ksharrays; a=(x y z); unset 'a[(r)$p]' 'a[$n]'; print $? ${#a[@]} ${a[@]}\n",
         "0 3 x z\n"
         "0 3 x z\n"
         "0 3 x z\n"
         "0 3 x y z\n"
         "0 3 x y\n"
         "0 2\n"
         "0 1\n"
         "0 0\n"
         "0 2 3 y z\n"
         "r\n"
         "0 3 x z\n"
         "/a:\n"
         "0 3 x\n");
}

// unset with a subscript that doesn't parse or evaluate changes nothing; a
// read-only one's is read first.
TEST(WordsPatternsM20dd, UnsetWithBadSubscripts) {
  expect("s=abc a=(x y z)\n"
         "unset 's[$(false)]'; print $? $s; unset 's[$((1+))]'; print $? $s\n"
         "unset 's[2,${(]' ; print $? $s; unset 's[(i)[]'; print $? $s\n"
         "unset 's[$(]' 's[2'\\]']'; print $? $s; unset 's[]' 's[3]'; print $? $s\n"
         "unset 'a[1+]' 'a[9]'; print $? $a; unset 'a[0]'; print $? $a\n"
         "unset 'a[(in:1+:)y,2]'; print $? $a\n"
         "readonly r=abc ra=(1 2); unset 'r[$(print 2; print run >&2)]'; print $? $r\n"
         "unset 'ra[1]'; print $? $ra; unset 'ra[9]'; print $? $ra\n"
         "integer i=5; (unset 'i[1]'; print no); (unset '[1]'; print no); print $i\n"
         "(unset 's[${x?oops}]'; print no); print $s\n"
         "s=abc; unset 'i[1]' 's[2]'; print $? $s\n",
         "1 abc\n"
         "1 abc\n"
         "1 abc\n"
         "1 abc\n"
         "0 ac\n"
         "0 ac\n"
         "0 x y z\n"
         "1 x y z\n"
         "1 x y z\n"
         "1 abc\n"
         "1 1 2\n"
         "0 1 2\n"
         "5\n"
         "ac\n"
         "0 ac\n",
         "jfsh:2: bad math expression: empty string\n"
         "jfsh:2: bad math expression: operand expected at end of string\n"
         "jfsh:3: invalid subscript\n"
         "jfsh:3: invalid subscript\n"
         "jfsh:4: invalid subscript\n"
         "jfsh:4: invalid subscript\n"
         "jfsh:5: bad math expression: operand expected at end of string\n"
         "jfsh:5: a: assignment to invalid subscript range\n"
         "jfsh:6: bad math expression: operand expected at end of string\n"
         "run\n"
         "jfsh:7: read-only variable: r\n"
         "jfsh:8: read-only variable: ra\n"
         "jfsh:unset:9: i: invalid element for unset\n"
         "jfsh:unset:9: [1]: invalid parameter name\n"
         "jfsh:10: x: oops\n"
         "jfsh:unset:11: i: invalid element for unset\n");
}

// A search whose pattern expands to a `(` never closed finds nothing.
TEST(WordsPatternsM20dd, UnclosedGroupsInSearches) {
  expect("s='a(b)c' q='('\n"
         "print -r ${s[(i)$q]} \"<${s[(r)$q]}>\" ${s[(ie)$q]}\n"
         "unset 's[(i)$q]'; print -r $? $s; s[(i)$q]=Q; print -r $s\n"
         "a=('(' x); print ${a[(i)$q]}; unset 'a[(r)$q]'; print -r $a; a[(i)$q]=Q; print -r $a\n"
         "setopt shglob; print ${a[(i)$q]}\n",
         "6 <> 2\n"
         "0 a(b)c\n"
         "a(b)cQ\n"
         "3\n"
         "( x\n"
         "( x Q\n"
         "1\n");
}

// A comma that a range's second bound expands to ends its number.
TEST(WordsPatternsM20dd, CommasFromASecondBound) {
  expect("r=2,3; s=abcde; s[1,$r]=Q; print $s\n"
         "r=2,3; a=(1 2 3 4 5); a[1,$r]=(Q R); print $a\n"
         "r='(1,3)'; a=(1 2 3 4 5); a[1,$r]=Q; print $a\n",
         "Qcde\n"
         "Q R 3 4 5\n"
         "Q 4 5\n");
}

// A .zwc's functions have SH_GLOB as zcompile parsed them.
TEST(WordsPatternsM20dd, ZwcKeepsShGlobOfItsParse) {
  expect("print 'f() { case a in ${s:-a|b}) print m;; *) print n;; esac }' > fz\n"
         "zcompile fz\n"
         "setopt shglob\n"
         ". ./fz\n"
         "f\n"
         "unsetopt shglob; zcompile fz; . ./fz; f\n",
         "m\n"
         "m\n");
  expect("print 'case a in ${s:-a|b}) print m;; *) print n;; esac' > g\n"
         "zcompile g\n"
         "rm g; touch -t 200001010000 g\n"
         "fpath=(.); autoload g\n"
         "setopt shglob; g\n",
         "m\n");
}

}  // namespace
}  // namespace jfsh
