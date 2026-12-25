// M20 phase 20ee: subscripts in arithmetic (ranges, searches, keys, their
// expansions and errors), parameters unset while theirs are read, and the
// subscripts of unset, typeset and ${(t)...}.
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

// After a second comma zsh's getindex takes no subscript, but a range that
// selects nothing is still assigned nowhere.
TEST(MathSubscriptsM20ee, EmptyRangeBeforeASecondComma) {
  expect("show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( s[(R)z,0,1] = 7 ))'; show\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( s[(K)\" \",(I)b,-0] += 2 ))'; show\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( a[(R)$p] = 7 ))'; show\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( a[(r)2,3,1] = 7 ))'; show\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( s[1,1,0]++ ))'; show\n"
         "s=42 a=(1 2 3) p=\"z,(I)b,0\"\n"
         "eval '(( a[0,0,1] = 7 ))'; show\n",
         "2 <1|2|3> 3 <42> 2\n"
         "2 <1|2|3> 3 <42> 2\n"
         "2 <1|2|3> 3 <42> 2\n"
         "0 <7> 1 <42> 2\n"
         "0 <1|2|3> 3 <43> 2\n"
         "2 <1|2|3> 3 <42> 2\n",
         "(eval):1: s: assignment to invalid subscript range\n"
         "(eval):1: s: assignment to invalid subscript range\n"
         "(eval):1: a: assignment to invalid subscript range\n"
         "(eval):1: a: assignment to invalid subscript range\n");
  expect("show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'a[2,3,1]=x'; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'a[2,2,2]+=x'; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 's[2,3,1]=x'; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'a[0,0,1]=x'; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'typeset '\\''a[2,3,$(print z >&2)]=x'\\'''; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'read '\\''a[2,3,$(print z >&2)]'\\'' <<< x'; show\n"
         "s=1234 a=(1 2 3 4)\n"
         "eval 'a[2,3,$(print z >&2)]=x'; show\n",
         "0 <x> 1 <1234> 4\n"
         "0 <1|2|3|4|x> 5 <1234> 4\n"
         "0 <1|2|3|4> 4 <x> 1\n"
         "1 <1|2|3|4> 4 <1234> 4\n"
         "0 <x> 1 <1234> 4\n"
         "0 <x> 1 <1234> 4\n"
         "0 <x> 1 <1234> 4\n",
         "(eval):1: a: assignment to invalid subscript range\n");
  expect("typeset -A h=()\n"
         "h[1,2,3]=x; typeset \"h[4,5,6]=y\"; n=2; h[a,(rn:$n:)b]=z\n"
         "print -r -- ${(@kvqqo)h}\n",
         "'1,2,3' '4,5,6' 'a,(rn:2:)b' 'x' 'y' 'z'\n");
}

// An index's arithmetic reads the searches nested in it.
TEST(MathSubscriptsM20ee, SearchesInAPlainIndex) {
  expect("a=(one two three)\n"
         "print -r -- $a[a[(i)two]] ${a[1,a[(i)two]]} \"${a[a[(i)two],-1]}\"\n"
         "a[a[(i)two]]=Q\n"
         "print -r -- $a\n"
         "unset \"a[a[(i)Q]]\"\n"
         "print -r -- \"<${(j:|:)a}>\"\n"
         "s=abcd; b=(3 1)\n"
         "print -r -- $s[b[(r)3]]\n",
         "two one two two three\n"
         "one Q three\n"
         "<one||three>\n"
         "c\n");
  expect("setopt ksharrays\n"
         "a=(one two three)\n"
         "print -r -- ${a[a[(i)two]]}\n"
         "unset \"a[a[(i)two]]\"\n"
         "print -r -- $? \"<${(j:|:)a[@]}>\"\n",
         "two\n"
         "0 <one||three>\n");
}

// A pattern's text from an expansion has its comma, whose range is as
// written.
TEST(MathSubscriptsM20ee, PatternsEndingInAComma) {
  expect("s=\"key=value=2\"; p=\"a,\"\n"
         "print -r -- $(( s[(w)1,(re)\"$p\"] ))\n",
         "2\n");
}

// A math function in the subscript that unsets the parameter, or makes it
// another type.  (Where it is unset zsh reads what it freed and may crash;
// those values are jfsh's own.)
TEST(MathSubscriptsM20ee, FunctionsThatUnsetTheParameter) {
  expect("functions -M f 0\n"
         "f() { unset a s; (( r )) }\n"
         "for r in 0 1; do\n"
         "  a=(1 2); unset \"a[f()]\"; print -r -- $? \"${(t)a}\"\n"
         "  s=abc; unset \"s[f()]\"; print -r -- $? \"${(t)s}\"\n"
         "done\n"
         "print end\n",
         "0 \n"
         "0 \n"
         "0 \n"
         "0 \n"
         "end\n");
  expect("functions -M f 0\n"
         "f() { unset a; (( 1 )) }\n"
         "a=(5 6); (( a[f()] = 7 )); print -r -- $? \"<${(j:|:)a}>\" ${(t)a}\n"
         "a=(5 6); (( a[f()]++ )); print -r -- $? \"<${(j:|:)a}>\" ${(t)a}\n"
         "a=(5 6); (( a[f()] += 2 )); print -r -- $? \"<${(j:|:)a}>\" ${(t)a}\n"
         "a=(5 6); (( y = a[f()] )); print -r -- $? $y\n",
         "0 <7> array\n"
         "1 <1> array\n"
         "0 <2> array\n"
         "1 0\n");
  expect("functions -M f 0\n"
         "f() { unset a; a=xy; (( 1 )) }\n"
         "a=(5 6); (( a[f()] = 7 )); print -r -- $? \"<$a>\" ${(t)a}\n"
         "integer a=5; (( a[f()] = 7 )); print -r -- $? \"<$a>\" ${(t)a}\n",
         "0 <7y> scalar\n"
         "0 <7y> scalar\n");
}

// Flags drop off a key in arithmetic, written and read.
TEST(MathSubscriptsM20ee, AssociationKeysAfterFlags) {
  expect("typeset -A h=(a 1 \"x y\" 4); k=a j=\"x y\"\n"
         "(( h[(e)$k]++ )); (( ++h[(e)$k] )); (( h[(e)$k] += 5 )); let \"h[(e)\\$k]*=2\"\n"
         "print -r -- ${(@kvqqo)h} $(( h[(e)$k] ))\n"
         "(( h[(e)$j] = 9 )); (( h[(w)new] = 1 )); (( h[(e)$j]-- ))\n"
         "print -r -- ${(@kvqqo)h}\n"
         "(( h[(r)8] = 3 )); print -r -- $? ${(@kvqqo)h} $(( h[(r)8] )) $(( h[(i)a] ))\n",
         "'16' '4' 'a' 'x y' 16\n"
         "'1' '16' '8' 'a' 'new' 'x y'\n"
         "0 '1' '16' '8' 'a' 'new' 'x y' 8 0\n");
}

// (r), (R), (k) and (K) assign the range or element they find, as in
// a[(r)2]=x.
TEST(MathSubscriptsM20ee, SearchesAssignedInArithmetic) {
  expect("show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( s[(r)5,3] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( s[(r)5] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( s[(R)3,-1] += 2 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( s[2,(r)3] = 0 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(r)2] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(R)2,3] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval 'let \"a[(r)7]=3\"'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(r)2]++ ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(k)2] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(i)2] = 7 ))'; show\n"
         "s=1532 a=(1 2 3)\n"
         "eval '(( a[(rn:2:)?,-1] *= 3 ))'; show\n",
         "0 <1|2|3> 3 <172> 3\n"
         "0 <1|2|3> 3 <1732> 4\n"
         "0 <1|2|3> 3 <1534> 4\n"
         "1 <1|2|3> 3 <102> 3\n"
         "0 <1|7|3> 3 <1532> 4\n"
         "0 <1|7> 2 <1532> 4\n"
         "0 <1|2|3|3> 4 <1532> 4\n"
         "0 <1|3|3> 3 <1532> 4\n"
         "0 <1|7|3> 3 <1532> 4\n"
         "0 <1|7|3> 3 <1532> 4\n"
         "2 <1|2|3> 3 <1532> 4\n",
         "(eval):1: bad math expression: operator expected at `3'\n");
  expect("setopt ksharrays\n"
         "show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "s=1532; set -A a 1 2 3\n"
         "eval '(( s[(r)5,2] = 7 ))'; print -r -- $? \"${a[*]}\" $s\n"
         "s=1532; set -A a 1 2 3\n"
         "eval '(( a[(r)2] = 7 ))'; print -r -- $? \"${a[*]}\" $s\n"
         "s=1532; set -A a 1 2 3\n"
         "eval '(( a[(i)2] = 7 ))'; print -r -- $? \"${a[*]}\" $s\n"
         "s=1532; set -A a 1 2 3\n"
         "eval '(( a[(i)1]++ ))'; print -r -- $? \"${a[*]}\" $s\n",
         "0 1 2 3 172\n"
         "0 1 7 3 1532\n"
         "0 1 7 3 1532\n"
         "1 1 2 3 1532\n");
}

// The `$` of a subscript in text only arithmetic reads is expanded there.
TEST(MathSubscriptsM20ee, ExpansionsInQuotedSubscripts) {
  expect("a=(3 5); i=2; typeset -A h=(x 4 \"a b\" 6); k=x j=\"a b\"\n"
         "[[ 'a[$i]' -eq 5 ]]; print $?\n"
         "[[ 'h[$k]' -eq 4 ]]; print $?\n"
         "let 'h[$j]+=1' 'a[$i]=8'; print -r -- $? ${(@kvqqo)h} $a\n"
         "v='h[$j]'; print -r -- $(( v )) $(( v + 1 )); (( v == 7 )); print $?\n"
         "integer n='a[$i-1]'; print $n\n"
         "(( a['$i'] ))\n"
         "print end\n",
         "0\n"
         "0\n"
         "0 '4' '7' 'a b' 'x' 3 8\n"
         "7 8\n"
         "0\n"
         "3\n"
         "end\n",
         "jfsh:7: bad math expression: operand expected at `'2''\n");
}

// A substitution in such a text runs once, where the text is arithmetic's
// and nowhere else.
TEST(MathSubscriptsM20ee, SubstitutionsInSubscriptsRunOnce) {
  expect("typeset -A h=(k 1); a=(1 2 3)\n"
         "n() { local -a l=(${(f)\"$(<log)\"}); print -r -- \"$1 $#l\"; : > log }\n"
         ": > log\n"
         "x='a[$(print r >> log; print 2)]'\n"
         "[[ $x -eq 2 ]]; n cond\n"
         "(( y = x )); n name\n"
         "y=$(( x )); n subst\n"
         "integer q=x; n integer\n"
         "let \"$x\"; n let\n"
         "let \"$x=5\"; n assign\n"
         "let \"$x++\"; n incr\n"
         "print -r -- $a\n"
         "read -r w <<< $x; (( w )); n read\n"
         "h[z]=$x; (( h[z] )); n value\n",
         "cond 1\n"
         "name 1\n"
         "subst 1\n"
         "integer 1\n"
         "let 1\n"
         "assign 1\n"
         "incr 1\n"
         "1 6 3\n"
         "read 1\n"
         "value 1\n");
  expect("typeset -A h=(k 1); a=(1 2 3); s=abc\n"
         "n() { local -a l=(${(f)\"$(<log)\"}); print -r -- \"$1 $#l\"; : > log }\n"
         ": > log\n"
         "x='a[$(print r >> log; print 2)]'\n"
         "[[ $x == 1 ]]; n match\n"
         "h[$x]=1; (( ${#h} )); n key\n"
         "y=$x; : \"$x\" ${#x} ${x:-1}; n values\n"
         "(( 0 && x )); (( 1 || x )); n skipped\n"
         "x='h[(n:$(print r >> log):r)1]'; eval '(( x ))'; n flags\n",
         "match 0\n"
         "key 0\n"
         "values 0\n"
         "skipped 0\n"
         "flags 0\n",
         "(eval):1: bad math expression: operator expected at `(print r >...'\n");
}

// A backslash before a bracket in a key quotes it.
TEST(MathSubscriptsM20ee, BackslashesInKeys) {
  expect("typeset -A h=()\n"
         "(( h[\\[q\\]]=3 )); u=; (( h[${u:-\\[r\\]}]=4 )); (( h[\\[q\\]]++ ))\n"
         "print -r -- ${(@kvqqo)h}\n",
         "'4' '4' '[q]' '[r]'\n");
  expect("typeset -A h=(); a=(1 2)\n"
         "eval '(( h[\\)1]=1 ))'; print $? $#h; eval '(( h[1\\)]++ ))'; print $? $#h\n"
         "eval '(( a[1\\)]=7 ))'; print $? $a\n",
         "2 0\n"
         "2 0\n"
         "2 1 2\n",
         "(eval):1: not an identifier: h[)1]\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: not an identifier: a[1)]\n");
}

// A failed index is 0 and the assignment goes on, its error told; the
// error of a first bound is forgotten at a second one with expansions.
TEST(MathSubscriptsM20ee, IndexErrorsInArithmetic) {
  expect("show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[2,1+]=7'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[,2]=7'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[]=7'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[2,]++'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[1+,a[1]]=7'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''s[0]=7'\\'''; show\n"
         "s=1234 a=(1 2 3)\n"
         "eval 'let '\\''a[1+]=7'\\'''; show\n",
         "1 <1|7|2|3> 4 <1234> 4\n"
         "1 <1|2|3> 3 <1234> 4\n"
         "1 <1|2|3> 3 <1234> 4\n"
         "1 <1|1|2|3> 4 <1234> 4\n"
         "0 <7|2|3> 3 <1234> 4\n"
         "1 <1|2|3> 3 <1234> 4\n"
         "1 <1|2|3> 3 <1234> 4\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: not an identifier: a[]\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: s: assignment to invalid subscript range\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// The value of an assignment is an lvalue whose subscript is read again.
TEST(MathSubscriptsM20ee, AssignmentResultsReadTheirSubscriptAgain) {
  expect("x=(1 2 3 4); i=1\n"
         "(( (x[i++] += 1) += 2 )); print -r -- $? $i $x\n",
         "0 3 2 4 3 4\n");
}

// A subscript of ${(t)…} is of the type's text.
TEST(MathSubscriptsM20ee, TypeOfAnElementUnderKshArrays) {
  expect("typeset -A h=(k v); a=(1 2)\n"
         "setopt ksharrays\n"
         "print -r -- ${(t)h[k]} ${(t)h[1]} ${(t)a[1]} \"${(t)h}\"\n"
         "unsetopt ksharrays\n"
         "print -r -- ${(t)h[1]} ${(t)a[1,2]}\n",
         "a s r association\n"
         "a ar\n");
}

// typeset takes a subscript that ends before the last `]` for no name.
TEST(MathSubscriptsM20ee, TypesetSubscriptsThatEndEarly) {
  expect("typeset -A h=()\n"
         "x=\"p]q\"\n"
         "eval 'typeset \"h[$x]=1\"'; print -r -- $? ${(k)h}\n"
         "x=\"p[q\"\n"
         "eval 'typeset \"h[$x]=1\"'; print -r -- $? ${(k)h}\n"
         "typeset 'h[~]=1'; print -r -- $? ${(k)h}\n"
         "typeset h[~]=2; print -r -- $? ${(kv)h}\n"
         "typeset \"h[a[b]c]=3\"; print -r -- $? ${(@kvqqo)h}\n",
         "1\n"
         "1\n"
         "0 ~\n"
         "0 ~ 2\n"
         "0 '2' '3' 'a[b]c' '~'\n",
         "(eval):1: not an identifier: h[p]q]\n"
         "(eval):1: not an identifier: h[p[q]\n");
  expect("a=(1 2 3); typeset -A h=()\n"
         "for st in \"typeset a[\\\\\\$\\\\[]=Q\" \\\n"
         "    \"typeset h[x\\\\[]=Q\" \"typeset h[\\\\[1\\\\]]=Q\"; do\n"
         "  eval \"$st\"; print -r -- $? $#a ${(kv)h}\n"
         "done\n",
         "1 3\n"
         "1 3\n"
         "0 3 [1] Q\n",
         "(eval):1: not an identifier: a[$[]\n"
         "(eval):1: not an identifier: h[x[]\n");
}

// unset 'name[sub]' of a name that is none.
TEST(MathSubscriptsM20ee, UnsetBadNames) {
  expect("eval \"unset '*[1]'\"; print -r -- $?\n"
         "eval \"unset '@[1]'\"; print -r -- $?\n"
         "eval \"unset '\\${s}[1]'\"; print -r -- $?\n"
         "eval \"unset '[1]'\"; print -r -- $?\n"
         "eval \"unset '1a[1]'\"; print -r -- $?\n"
         "eval \"unset 'a b[1]'\"; print -r -- $?\n"
         "eval \"unset '?[1]'\"; print -r -- $?\n"
         "set -- a b c; unset '2[1]'; print -r -- $? \"$@\"\n"
         "print end\n",
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "0 a b c\n"
         "end\n",
         "(eval):unset:1: *[1]: invalid parameter name\n"
         "(eval):unset:1: @[1]: invalid parameter name\n"
         "(eval):unset:1: ${s}[1]: invalid parameter name\n"
         "(eval):unset:1: [1]: invalid parameter name\n"
         "(eval):unset:1: 1a[1]: invalid parameter name\n"
         "(eval):unset:1: a b[1]: invalid parameter name\n"
         "(eval):unset:1: ?[1]: invalid parameter name\n");
}

// unset removes a key in place: plain, special, read-only and local
// associations.
TEST(MathSubscriptsM20ee, UnsetAssociationElements) {
  expect("zmodload zsh/parameter\n"
         "typeset -A h=(a 1 b 2 'x y' 3 ']' 4); k='x y'\n"
         "unset 'h[a]' \"h[$k]\" 'h[nope]'; print -r -- $? ${(@kvqqo)h}\n"
         "f() { : }; unset 'functions[f]'; print -r -- $? ${+functions[f]}\n"
         "alias zz=yy; unset 'aliases[zz]'; print -r -- $? ${+aliases[zz]}\n"
         "g() { local -A h=(b 9 c 8); unset 'h[b]'; print -r -- ${(kv)h} }\n"
         "g; print -r -- ${(@kvqqo)h}\n"
         "typeset -r h; eval \"unset 'h[b]'\"; print -r -- $? ${(@kvqqo)h}\n",
         "0 '2' '4' ']' 'b'\n"
         "0 0\n"
         "0 0\n"
         "c 8\n"
         "'2' '4' ']' 'b'\n"
         "0 '4' ']'\n");
}

// (z) of a word with many `}` in an open group, an assignment's or not.
TEST(MathSubscriptsM20ee, SplittingBracesInAGroup) {
  expect("n() { print -r -- $# \"<${(j:|:)@}>\" }\n"
         "for x in 'xy(}}}' 'a=b(}} c' 'x(a=}} b' 'b(} ;c' 'a+=b(}|c' 'x(\"=\"}} b'\n"
         "do n ${(z)x}; done\n",
         "1 <xy(}}}>\n"
         "1 <a=b(}} c>\n"
         "1 <x(a=}} b>\n"
         "3 <b(} |;|c>\n"
         "1 <a+=b(}|c>\n"
         "1 <x(\"=\"}} b>\n");
}

// A `((` whose brackets don't pair is two subshells, a backslash quoting
// none.
TEST(MathSubscriptsM20ee, MathTextThatDoesNotPair) {
  expect("a=(1 2 3)\n"
         "eval '(( a[1] = (2) ))'; print -r -- $? $a\n"
         "eval '(( a[(i)\\]] = 5 ))'; print -r -- $? $a\n"
         "(( 1 ) || print x); ((print y) ; print z)\n",
         "0 2 2 3\n"
         "1 2 2 3\n"
         "x\n"
         "y\n"
         "z\n",
         "(eval):1: no matches found: a[(i)]]\n"
         "jfsh:4: command not found: 1\n");
}

// An error another operand left is forgotten where zsh reads a subscript,
// and an assignment whose value failed changes nothing.
TEST(MathSubscriptsM20ee, ErrorsLeftByAnOperandBefore) {
  expect("show() { print -r -- \"$? <${(j:|:)a}> ${#a} <$s> ${#s}\" }\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( a[1+] + a[i++] ))'; show; print -r -- i=$i\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( a[i++] = a[1+] ))'; show; print -r -- i=$i\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( a[2] = h[] ))'; show; print -r -- i=$i\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( a[(r)5] = h[] ))'; show; print -r -- i=$i\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( h[]++ ))'; show; print -r -- i=$i\n"
         "i=1; a=(4 5 6) s=; h=(k 1); typeset -A h\n"
         "eval '(( s = a[1+] ))'; show; print -r -- i=$i\n",
         "2 <4|5|6> 3 <> 0\n"
         "i=2\n"
         "2 <4|5|6> 3 <> 0\n"
         "i=1\n"
         "2 <4|5|6> 3 <> 0\n"
         "i=1\n"
         "2 <4|5|6> 3 <> 0\n"
         "i=1\n"
         "2 <4|5|6> 3 <> 0\n"
         "i=1\n"
         "2 <4|5|6> 3 <> 0\n"
         "i=1\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// A backslash before a bracket hides it from the search for a range's
// comma, in a nested subscript too.
TEST(MathSubscriptsM20ee, EscapedBracketsBeforeAComma) {
  expect("s=\"3]\" a=(1 2 3 4)\n"
         "print -r -- ${a[s[(i)\\]],3]} : ${a[1,s[(i)\\]]]} : ${a[+s[(i)\\]],-1]}\n"
         "print -r -- $(( s[(r)3,1] )) \"<${a[s[(r)3,1]]}>\"\n"
         "a[s[(i)\\]],3]=x; print -r -- $a\n"
         "a=(1 2 3 4); typeset \"a[s[(i)\\]],3]=x\"; print -r -- $a\n"
         "x=\"),2\"; eval 'print $a[$x]'\n",
         "2 3 : 1 2 : 2 3 4\n"
         "3 <3>\n"
         "1 x 4\n"
         "1 x 4\n",
         "(eval):1: bad math expression: operand expected at `),2'\n");
}

// A comma that an index expands to ends it, the rest unread; a word -v reads
// with two commas has no subscript.
TEST(MathSubscriptsM20ee, CommasAnIndexExpandsTo) {
  expect("k=2,3 i=0\n"
         "for st in 'print ${a[$k]} $a[$k] ${a[$k,3]} ${a[3,$k]} : ${s[(w)$k]}' \\\n"
         "    'a[$k]=x' 'a[$k,3]=x' 'a[1,$k]=x' \"let 'a[\\$k]=9'\" \\\n"
         "    'unset \"a[\\$k]\"' \"typeset 'a[\\$k]=x'\"; do\n"
         "  a=(1 2 3 4) s=\"p q r\"; eval $st; print -r -- $? \"<${(j:|:)a}>\"\n"
         "done\n"
         "k=\"2,i=7\"; print ${a[$k]} $i; k=\"2,1/0\"; print ${a[$k]}\n"
         "k=2,7; [[ -v a[1,$k] ]]; print $?; [[ -v a[$k] ]]; print $?\n"
         "[[ -v \"a[1,2,3]\" ]]; print $?; [[ -v a[1,2] ]]; print $?\n",
         "2 2 2 3 : q\n"
         "0 <1|2|3|4>\n"
         "0 <1|x|3|4>\n"
         "0 <1|x|4>\n"
         "0 <x|3|4>\n"
         "0 <1|9|3|4>\n"
         "0 <1||3|4>\n"
         "0 <1|x|3|4>\n"
         "x 0\n"
         "x\n"
         "1\n"
         "1\n"
         "1\n"
         "0\n");
}

// Flags that neither search nor count words leave a number's subscript as
// it is without them: a range, or an index that must not be 0.
TEST(MathSubscriptsM20ee, FlagsWithoutASearchOnANumber) {
  expect("integer b=0\n"
         "for st in 's[(p)b,9]=7' 's[(e)b]=7' 's[(p)0,0]=7' 's[(p)1,-1]+=7' \\\n"
         "    \"read 's[(p)b,9]' <<< 8\" \"typeset 's[(e)b,9]=9'\"; do\n"
         "  integer s=1234; eval $st; print -r -- $? $s\n"
         "done\n",
         "0 7\n"
         "1 1234\n"
         "1 1234\n"
         "0 1241\n"
         "0 8\n"
         "0 9\n",
         "(eval):1: s: assignment to invalid subscript range\n"
         "(eval):1: s: assignment to invalid subscript range\n");
}

// What is read to see whether a `((` or `$((` is arithmetic is read again as
// commands with its backslash-newlines, its lines numbered as they were (zsh
// drops a character of such commands, main had their text so after `((`).
TEST(MathSubscriptsM20ee, TextReadAheadComesBackAsItWas) {
  expect("((print -r -- 'a\\\n"
         "b') ; print -r -- $'c\\\n"
         "d'\n"
         "print -r -- $LINENO)\n"
         "((cat <<'EOF'\n"
         "make a \\\n"
         "  b\n"
         "EOF\n"
         ") ; print $LINENO)\n"
         "((print a # c\\\n"
         "print d\n"
         ") ; print c)\n"
         "nosuch $LINENO\n",
         "a\\\n"
         "b\n"
         "c\n"
         "d\n"
         "4\n"
         "make a \\\n"
         "  b\n"
         "9\n"
         "a\n"
         "d\n"
         "c\n",
         "jfsh:13: command not found: nosuch\n");
  expect("v=$((print -r -- 'a\\\n"
         "b') ; print -r -- $'c\\\n"
         "d'\n"
         "print -r -- $LINENO); print -r -- $v\n"
         "v=$((cat <<'EOF'\n"
         "make a \\\n"
         "  b\n"
         "EOF\n"
         ") ; print $LINENO); print -r -- $v\n"
         "v=$((print a # c\\\n"
         "print d\n"
         ") ; print c); print -r -- $v\n"
         "nosuch $LINENO\n",
         "a\\\n"
         "b\n"
         "c\n"
         "d\n"
         "4\n"
         "make a \\\n"
         "  b\n"
         "9\n"
         "a\n"
         "d\n"
         "c\n",
         "jfsh:13: command not found: nosuch\n");
  expect("eval '((print a ; print \"(\" ) ; print z)'; print $?\n"
         "v=`(((print ${x:-)} ) ; print \"(\" ))`; print -r -- $v\n"
         "eval '((1)'; print $?\n",
         "a\n"
         "(\n"
         "z\n"
         "0\n"
         ")\n"
         "(\n"
         "1\n",
         "(eval):1: parse error near `)'\n");
  expect("((print \\) $LINENO\n"
         "nosuch) ; nosuch\n"
         "print $LINENO\n"
         "nosuch)\n"
         "nosuch $LINENO\n",
         ") 1\n"
         "3\n",
         "jfsh:2: command not found: nosuch\n"
         "jfsh:2: command not found: nosuch\n"
         "jfsh:4: command not found: nosuch\n"
         "jfsh:5: command not found: nosuch\n");
  expect("((print ${x:-)} $LINENO\n"
         "nosuch) ; nosuch\n"
         "print $LINENO)\n"
         "nosuch $LINENO\n"
         "print $((1+\\\n"
         "2)) $(( 3 \\\n"
         "+ 4 )); (( x = 1 \\\n"
         "+ 2 )); print $x $LINENO\n",
         ") 1\n"
         "3\n"
         "3 7\n"
         "3 8\n",
         "jfsh:2: command not found: nosuch\n"
         "jfsh:2: command not found: nosuch\n"
         "jfsh:4: command not found: nosuch\n");
}

// The number of (n:...:) and (b:...:) is evaluated as written, a `$` in it
// $$: nothing in it runs.  Its error is forgotten where the search's text has a
// special character, and it is evaluated once.
TEST(MathSubscriptsM20ee, ASearchFlagsNumberIsAsWritten) {
  expect("c() { print RAN >&2; print 1 }\n"
         "a=(1 2 3) s=hello; typeset -A h; h=(k 1)\n"
         "for v in 'a[$(c)]' 's[`c`]' 'h[$(c)]' '$(c)'; do\n"
         "  print -r -- ${a[(n:$v:r)?]} \"${a[(b:$v:i)?]}\" ${#a[(n:$v:r)?]} ${+a[(n:$v:r)?]}\n"
         "  print -r -- ${a[1,(n:$v:r)?]} ${s[(n:$v:r)[l]]} ${h[(n:$v:r)?]} ${${a}[(n:$v:r)?]}\n"
         "  [[ -v a[(n:\\$v:r)?] ]]; print $?\n"
         "done\n",
         "1 1 1 1\n"
         "1 l 1 1\n"
         "0\n"
         "1 1 1 1\n"
         "1 l 1 1\n"
         "0\n"
         "1 1 1 1\n"
         "1 l 1 1\n"
         "0\n"
         "1 1 1 1\n"
         "1 l 1 1\n"
         "0\n",
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:6: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:6: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:6: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:4: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:5: bad math expression: operator expected at `v'\n"
         "jfsh:6: bad math expression: operator expected at `v'\n");
  expect("a=(1 2 3) n=2\n"
         "print ${a[(n:n:r)?]} ${a[(n:$n:r)?]} ${a[(b:$n:n:$n:i)?]}\n"
         "eval 'print ${a[(n:$n:r)2]}'; print $?\n",
         "2 1 1\n"
         "1\n",
         "jfsh:2: bad math expression: operator expected at `n'\n"
         "jfsh:2: bad math expression: operator expected at `n'\n"
         "(eval):1: bad math expression: operator expected at `n'\n");
  expect("s=hello i=1\n"
         "print ${s[(n:i++:r)l]} $i ${s[(n:i++:i)l]} $i\n",
         "l 2 4 3\n");
  // zsh crashes here, reading what it freed; the values are jfsh's own.
  expect("functions -M f 0; f() { unset h; (( 1 )) }\n"
         "typeset -A h; h=(a 1 b 2); print \"<${h[(n:f():r)?]}>\"\n"
         "typeset -A h; h=(a 1 b 2); print \"<${h[(r)$((f()))]}>\"\n",
         "<>\n"
         "<>\n");
}

// A function that $FUNCNEST's text calls does not read that text again.
TEST(MathSubscriptsM20ee, FunctionsFuncnestsTextCalls) {
  expect("c() { print -u2 r; print 1 }; f() { print in }\n"
         "a=(9 8); FUNCNEST='a[$(c)]'; f\n"
         "functions -M g; g() { (( 5 )) }; FUNCNEST='g()'; f\n",
         "in\n"
         "in\n",
         "r\n");
}

}  // namespace
}  // namespace jfsh
