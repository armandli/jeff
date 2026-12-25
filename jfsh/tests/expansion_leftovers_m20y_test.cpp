// M20 phase 20y: the expansion leftovers 20u found (TODO.md's Left list).
// A split of nothing is one empty word for an (A) operand; may_glob sees
// the words zsh globs after every substitution, and an operand's words
// split by (s) still glob; `${+name=word}` assigns; an empty subscript is
// no identifier; an index whose arithmetic fails is told and read as 0,
// and the assignment, `?` and the operand as written go on as zsh's
// paramsubst does under errflag; every word's `~` and `=` come before any
// globbing.  Expected values from zsh 5.9 (`zsh -f`).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::InDir;
using test::Shell;
using test::TempDir;

void expect(Shell& sh, strv script, strv out, strv err = {}) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// A split of nothing (an empty scalar, an array joined to one, a (z) of no
// words) is zsh's empty scalar, one empty word for an (A) operand, `x` for
// `x${^${(s:,:)e}}`; one of blanks, a command substitution or an array
// landed in the operand still give none.
TEST(ExpansionLeftoversM20y, EmptySplitIsOneEmptyWord) {
  Shell sh;
  expect(sh,
         "x=; s=; f=(\"\"); e=(); g=(z)\n"
         ": ${(A)g::=${=x}}; typeset -p g\n"
         "d=; : ${(A)=d::=}; typeset -p d\n"
         ": ${(A)g::=${(s:,:)x}}; typeset -p g\n"
         ": ${(A)g::=${(z)x}}; typeset -p g\n"
         ": ${(A)g::=${(f)x}}; typeset -p g\n"
         ": ${(A)g::=${s}${=s}}; typeset -p g\n"
         ": ${(A)g::=${=${s:-$x}}}; typeset -p g\n"
         ": ${(A)g::=${=f}}; typeset -p g\n"
         ": ${(A)g::=${(f)f}}; typeset -p g\n"
         ": ${(A)g::=${=e}}; typeset -p g\n"
         ": ${(A)=d::=$s}; typeset -p d\n"
         ": ${(A)=d::= }; typeset -p d\n"
         ": ${(A)=d::=$(true)}; typeset -p d\n"
         ": ${(A)=d::=$s $(true)}; typeset -p d\n"
         "s=' '; : ${(A)g::=${=s}}; typeset -p g\n"
         ": ${(A)g::=${(z)s}}; typeset -p g\n"
         "s=\n"
         "print -l a x${^${(s:,:)x}} x${^${=x}} ${(s:,:)^x}y b\n"
         "print -r -- ${(qs:,:)x} ${(l:3::-:s:,:)x}\n"
         "(setopt shwordsplit; : ${(A)g::=$s$f}; typeset -p g; : ${(A)g::=$e}; typeset -p g)\n"
         "(setopt rcexpandparam; : ${(A)g::=${=f}}; typeset -p g; : ${(A)g::=$f}; typeset -p g)\n"
         "(setopt globsubst; : ${(A)g::=${=f}}; typeset -p g)\n"
         "(IFS=; x=; f=(\"\"); e=(); : ${(A)g::=${=x}}; typeset -p g\n"
         " : ${(A)g::=${=f}}; typeset -p g; : ${(A)g::=${=e}}; typeset -p g)",
         "typeset -a g=( '' )\n"
         "typeset -a d=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a d=( '' )\n"
         "typeset -a d=( '' )\n"
         "typeset -a d=(  )\n"
         "typeset -a d=(  )\n"
         "typeset -a g=(  )\n"
         "typeset -a g=( '' )\n"
         "a\n"
         "x\n"
         "x\n"
         "y\n"
         "b\n"
         "'' ---\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=(  )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=( '' )\n"
         "typeset -a g=(  )\n");
}

// may_glob sees `${~p}` after other flags, an operand's pattern, a nested
// one's, escapes in quotes and `$'…'`, a quoted `(` in a `$(…)` and
// KSH_ARRAYS' `$a[12]`: those words glob after the later `$(touch a3)`.
TEST(ExpansionLeftoversM20y, GlobsWaitForLaterSubstitutions) {
  TempDir t;
  InDir in{t.path};
  Shell sh;
  expect(sh,
         "cd " + t.path.string() + "; touch a1 a2\n"
         "p='a*'; u=; x=1\n"
         "print -r -- ${^~p} $(touch a3); rm a3\n"
         "print -r -- ${=~p} $(touch a3); rm a3\n"
         "print -r -- ${(j: :)~p} $(touch a3); rm a3\n"
         "print -r -- ${u:-a*} $(touch a3); rm a3\n"
         "print -r -- ${u-a*} $(touch a3); rm a3\n"
         "print -r -- ${u:-\"a\"*} $(touch a3); rm a3\n"
         "print -r -- ${x:+a*} $(touch a3); rm a3\n"
         "print -r -- ${${u:-a*}} $(touch a3); rm a3\n"
         "print -r -- \"a\\\"b\"* $(touch 'a\"b3'); rm 'a\"b3'\n"
         "print -r -- $'a\\'b'* $(touch \"a'b3\"); rm \"a'b3\"\n"
         "print -r -- $(echo \"(\")a* $(touch '(a3'); rm '(a3'\n"
         "print -r -- ${x:s/1/a*/} $(touch a3); rm a3\n"
         "print -r -- ${x:gs/1/a*/} $(touch a3); rm a3\n"
         "(setopt ksharrays; a=(a); print -r -- $a[12] $(touch 'a[12]' a1x))",
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "\n"
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "a\"b3\n"
         "a'b3\n"
         "(a3\n"
         "a1 a2 a3\n"
         "a1 a2 a3\n"
         "a1 a2\n");
}

// An operand's word split by (s) or (f) keeps its active pattern
// characters (zsh's sepsplit keeps the tokens); (z) and a value's don't,
// nor one a pattern removal or substitution, (e), (Q) or (%) worked on.
TEST(ExpansionLeftoversM20y, SplitOperandWordsGlob) {
  TempDir t;
  InDir in{t.path};
  Shell sh;
  expect(sh,
         "cd " + t.path.string() + "; touch a1 a2\n"
         "u=; x='a*'\n"
         "print -r -- ${(s: :)${u:-a*}}\n"
         "print -r -- ${(s: :)${u:-a* x}} $(touch a3); rm a3\n"
         "print -r -- ${(s:,:)${u:-a*,b}} ${(f)${u:-a*}} ${(@s: :)${u:-a*}}\n"
         "print -r -- ${(s: :)u:-a* q} ${(s: :)${:-a*}}\n"
         "print -r -- ${(s: :)${u:-$x}} ${(s: :)${u:-\"a*\" b}} ${(z)${u:-a*}}\n"
         "print -r -- ${${u:-a*}#x} ${(Q)u:-a*} ${${u:-xa*}#x} ${${u:-a*}:#x} ${${u:-a*}/x/y}\n"
         "print -r -- ${(s: :)${u:-a*}#x} ${(s: :)${u:-a*}%%x}\n"
         "print -r -- ${(s: :)${u:-a*}:#x} ${(s: :)${u:-a*}//b/c}\n"
         "print -r -- ${(s: :)${(Q)u:-a*}} ${(f)${u:-a*}#x}\n"
         "print -r -- ${(s: :)${${u:-a*}#x}} ${(Q)u:-\"a*\" b*}\n"
         "print -r -- ${(s: :)${(e)u:-a*}} ${(s: :)${(e)u:-a* b?}} ${(f)${(e)u:-a*}} $(touch a3)\n"
         "print -r -- ${(e)u:-a*} ${(e)u:-a* b}\n"
         "print -r -- ${(z)u:-a*} ${(%)u:-a*} ${(s: :)${(%)u:-a*}} $(touch a3)\n"
         "[[ ${(g::)u:-a*} != a1* ]] && print not globbed",
         "a1 a2\n"
         "a1 a2 a3 x\n"
         "a1 a2 b a1 a2 a1 a2\n"
         "a1 a2 q a1 a2\n"
         "a* a* b a*\n"
         "a* a* a* a* a*\n"
         "a* a*\n"
         "a* a*\n"
         "a* a*\n"
         "a* a* b*\n"
         "a* a* b? a*\n"
         "a* a* b\n"
         "a* a* a*\n"
         "not globbed\n");
}

// `${+name}` with an operator is `${name}`'s (`${+b=y}` assigns and is
// `y`); after a `:` modifier or offset, or with none, the 1 or 0.
// `${#c=yy}` already was the assigned value's length.  Under KSH_ARRAYS
// (P) of a name with other text after it is its first element.
TEST(ExpansionLeftoversM20y, PlusAndLengthTakeAnOperator) {
  Shell sh;
  expect(sh,
         "print ${+b=y} $b; unset b\n"
         "b=x; print ${+b=y} $b\n"
         "b=; print ${+b:=y} $b; unset b\n"
         "print ${+b::=y} $b; unset b\n"
         "print ${+b-y} ${+b:-y} ${+b+y}. ${+b:+y}.\n"
         "b=1; print ${+b-y} ${+b:-y} ${+b+y} ${+b:+y}\n"
         "b=a/bc; print ${+b:h} ${+b:t} ${+b%c} ${+b#a} ${+b/a/q} ${+b:s/1/2/}\n"
         "unset b; print ${+b:h}. ${+b%c}. ${+b/a/q}.\n"
         "b=abc; c=(b); print ${+b:#abc}. ${+b:#1}. ${+b:|c}. ${+b:*c}. ${+b:^c}.\n"
         "print ${+b:/abc/X} ${+b:/1/X}\n"
         "unset b\n"
         "a=(x b c); print ${+a[5]=y}; print $a\n"
         "typeset -A h; print ${+h[k]=v} $h[k]\n"
         "n=b; unset b; print ${(P)+n=y} $b\n"
         "print ${#c=yy} $c; c=abc; print ${#c=yy} ${#c::=qqqq} $c\n"
         "unset c; print ${#c-yy} ${#c:-yyy}\n"
         "(print ${+b?no}); print $?\n"
         "a=(x b c); eval 'print ${+a[1+]=y}'; eval 'print ${#a[1+]=y}'\n"
         "(setopt ksharrays; a=(a1 'b c' ''); p='a*'; n=p; x='a:'\n"
         " print -r -- ${(P)^${(P)+n-a*}:h} ${(P)${(P)+n-a*}} ${(P)x} \"${(P)p}\")",
         "y y\n"
         "x x\n"
         "y y\n"
         "y y\n"
         "y y . .\n"
         "1 1 y y\n"
         ". 1 a/b /bc q/bc 2\n"
         ".. . .\n"
         ". abc. abc. . abc b.\n"
         "X abc\n"
         "y\n"
         "x b c y\n"
         "v v\n"
         "y y\n"
         "1 b\n"
         "3 4 qqqq\n"
         "2 3\n"
         "y\n"
         "0\n"
         ". a1 a1 a1\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// An empty subscript written or given is no identifier (`a[]=y`, typeset's
// `a[$e]=y` with status 1, `(( a[$e]=5 ))`); an empty bound or index from
// an expansion is mathevalarg's empty string, for a number too.
TEST(ExpansionLeftoversM20y, EmptySubscripts) {
  Shell sh;
  expect(sh,
         "a=(x b c); e=\n"
         "eval 'a[]=y'; print $? $a\n"
         "eval 'a[]=$(print run >&2)'; print $?\n"
         "eval 'a[(]=$(print run >&2)'; print $?\n"
         "typeset -A h; eval 'h[]=y'; print $? ${(kv)h}\n"
         "eval 'a[$e]=y'; print $? $a\n"
         "eval 'a[$e,2]=y'; print $? $a\n"
         "eval 'a[2,]=y'; print $? $a\n"
         "eval 'a[,2]=y'; print $? $a\n"
         "integer i=5; eval 'i[$e]=y'; print $? $i\n"
         "eval 'i[,2]=3'; print $? $i\n"
         "eval 'integer n=5; : ${n[$e]:=7}'; print $? $n\n"
         "eval 'typeset a[$e]=y'; print $?\n"
         "eval 'export a[$e]=y'; print $?\n"
         "eval 'typeset a[]=y'; print $?\n"
         "eval 'integer a[$e]=y'; print $?\n"
         "eval 'float a[]=y'; print $?\n"
         "eval 'typeset -a a[$e]=y'; print $?\n"
         "eval 'typeset -A a[1]=y'; print $?\n"
         "eval 'local h[]=y'; print $?\n"
         "f() { local a[$e]=y; print $?; }; f\n"
         "eval 'readonly a[]=y'; print $?\n"
         "eval '(( a[$e]=5 ))'; print $?\n"
         "eval '(( a[]+=5 ))'; print $?\n"
         "eval 'let \"h[]=5\"'; print $?\n"
         "print $a ${(kv)h}",
         "1 x b c\n"
         "1\n"
         "1\n"
         "1\n"
         "1 x b c\n"
         "1 x b c\n"
         "1 x y b c\n"
         "1 x y b c\n"
         "1 5\n"
         "1 5\n"
         "1 5\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n"
         "1\n",
         "(eval):1: not an identifier: a[]\n"
         "run\n"
         "(eval):1: not an identifier: a[]\n"
         "run\n"
         "(eval):1: not an identifier: a[(]\n"
         "(eval):1: not an identifier: h[]\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: not an identifier: a[]\n"
         "(eval):1: not an identifier: a[]\n"
         "(eval):1: not an identifier: a[]\n"
         "(eval):integer:1: a[]: inconsistent array element or slice assignment\n"
         "(eval):float:1: a[]: inconsistent array element or slice assignment\n"
         "(eval):typeset:1: a[]: inconsistent type for assignment\n"
         "(eval):typeset:1: a[1]: inconsistent type for assignment\n"
         "(eval):1: not an identifier: h[]\n"
         "f:local: a[]: can't create local array elements\n");
}

// An element assignment whose index fails is told, the index read as 0
// (a later bound then 0 unevaluated), and goes on: `a[2,1+]=y` is
// `a[2,0]=y`; [0] assigns nothing but makes an unset name an array.
TEST(ExpansionLeftoversM20y, FailedIndexStillAssigns) {
  Shell sh;
  expect(sh,
         "a=(x b c); eval 'a[-4,-1+]=y'; print $? $a\n"
         "a=(x b c); eval 'a[2,1+]=y; print not'; print $? $a\n"
         "a=(x b c); eval 'a[2,1+]=(p q)'; print $? $a\n"
         "a=(x b c); eval 'a[2,x/0]=y'; print $? $a\n"
         "a=(x b c); e=; eval 'a[2,$e]=y'; print $? $a\n"
         "a=(x b c); eval 'a[1+]=y'; print $? $a\n"
         "a=(x b c); eval 'a[1+,2]=y'; print $? $a\n"
         "a=(x b c); eval ': ${a[1,2+]:=y}'; print $? $a\n"
         "a=(x b c); eval 'a[(n:1+:r)x]=y'; print $? $a\n"
         "a=(x b c); eval ': ${a[(n:1+:r)x]::=y}'; print $? $a\n"
         "s=abc; eval 's[2,1+]=y'; print $? $s\n"
         "s='a b c'; eval 's[(w)1+]=z'; print $? $s\n"
         "(setopt ksharrays; a=(x b c); eval 'a[1+]=q'; print $? ${a[@]})\n"
         "eval 'u[1+]=y'; typeset -p u; unset u\n"
         "eval ': ${u[1+]=y}'; typeset -p u; unset u",
         "1 y x b c\n"
         "1 x y b c\n"
         "1 x p q b c\n"
         "1 x y b c\n"
         "1 x y b c\n"
         "1 x b c\n"
         "1 x b c\n"
         "1 y x b c\n"
         "1 y b c\n"
         "1 y b c\n"
         "1 ayabc\n"
         "1 z b c\n"
         "1 q b c\n"
         "typeset -a u=(  )\n"
         "typeset -a u=(  )\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: division by zero\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// A number's range or (w) index that fails sets it to 0 (the value read as
// arithmetic under the error); a plain index or `+=` leaves it.  Through
// `${n[…]::=v}` the fetch tells the error first.
TEST(ExpansionLeftoversM20y, NumberAfterAFailedIndex) {
  Shell sh;
  expect(sh,
         "integer n=5; eval 'n[1,2+]=7'; typeset -p n\n"
         "integer n=5; eval 'n[(w)1+]=7'; typeset -p n\n"
         "integer n=5; eval 'n[1+]=7'; typeset -p n\n"
         "integer n=5; eval 'n[1,2+]+=7'; typeset -p n\n"
         "float f=5; eval 'f[2,1+]=7'; typeset -p f\n"
         "integer n=5; eval ': ${n[(w)1+]::=7}'; typeset -p n\n"
         "integer n=5; eval ': ${n[1,2+]:=7}'; typeset -p n\n"
         "integer n=5; eval ': ${n[1+]::=7}'; typeset -p n\n"
         "integer n=5; eval ': ${n[1,2+]=7}'; typeset -p n\n"
         "integer n=55; eval ': ${n[2]::=3}'; typeset -p n",
         "typeset -i n=0\n"
         "typeset -i n=0\n"
         "typeset -i n=5\n"
         "typeset -i n=5\n"
         "typeset -E f=0.000000000e+00\n"
         "typeset -i n=0\n"
         "typeset -i n=0\n"
         "typeset -i n=5\n"
         "typeset -i n=5\n"
         "typeset -i n=3\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// After a failed index `?` still exits a non-interactive shell (its message
// unsaid); an error expanding the subscript is held as the index's, and
// the assignment tells it again.
TEST(ExpansionLeftoversM20y, QuestionAndNestedErrorsGoOn) {
  Shell sh;
  expect(sh,
         "a=(x b c)\n"
         "(eval ': ${a[1+]?msg}'; print not); print $?\n"
         "(eval ': ${a[1+]:?}'; print not); print $?\n"
         "(s=abc; eval ': ${s[1+]?msg}'; print not); print $?\n"
         "(eval ': ${a[1,2+]?msg}'; print still); print $?\n"
         "eval ': ${a[$((1+))]=y}'; print $? $a\n"
         "b=(1); eval ': ${a[${b[1+]}]=y}'; print $? $a\n"
         "eval ': ${a[${b[1+]=1}]=y}'; print $? $a",
         "1\n"
         "1\n"
         "1\n"
         "still\n"
         "0\n"
         "1 x b c\n"
         "1 x b c\n"
         "1 x b c\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// After an error fetching the value the assignment's operand is the word
// as written (zsh's multsub does nothing under errflag); split by (A)=,
// its first piece.
TEST(ExpansionLeftoversM20y, OperandAsWrittenAfterAFetchError) {
  Shell sh;
  expect(sh,
         "a=(x b c); eval ': ${a[1,2+]:=$(print hi >&2)\"q r\"}'; typeset -p a\n"
         "a=(x b c); eval ': ${a[1,2+]:=\\$x\\ y}'; typeset -p a\n"
         "a=(x b c); eval ': ${(A)a[1,2+]:=a b}'; typeset -p a\n"
         "a=(x b c); eval ': ${(A)=a[1,2+]:=  a b}'; typeset -p a\n"
         "a=(x b c); eval 'print -r -- ${a[1,2+]::=~/x}'; typeset -p a\n"
         "a=(x b c); eval \": \\${a[(i)c,(i)d]::='q r'}\"; typeset -p a",
         "typeset -a a=( '$(print hi >&2)\"q r\"' x b c )\n"
         "typeset -a a=( '\\$x\\ y' x b c )\n"
         "typeset -a a=( 'a b' x b c )\n"
         "typeset -a a=( '  a' x b c )\n"
         "typeset -a a=( '~/x' x b c )\n"
         "typeset -a a=( x b \\''q r'\\' )\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n");
}

// Every word's `~` and `=` come before any word is globbed: a failing one
// runs no glob qualifier's command before it.
TEST(ExpansionLeftoversM20y, GlobQualifiersWaitForTildeAndEquals) {
  TempDir t;
  InDir in{t.path};
  Shell sh;
  expect(sh,
         "cd " + t.path.string() + "; touch a1 a2\n"
         "print *(e:'print run >&2':) =nonexistentcmdq; print $?\n"
         "print a*(e:'print run >&2':) b ~nosuchuserq/x; print $?\n"
         "print *(e:'print run >&2':) $(print x) =nonexistentcmdq; print $?\n"
         "(setopt nonomatch; print *(e:'print run >&2':) =nonexistentcmdq)",
         "",
         "jfsh:2: nonexistentcmdq not found\n");
}

}  // namespace
}  // namespace jfsh
