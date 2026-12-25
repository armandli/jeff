// M20 phase 20u: subscript and math errors (TODO.md's Left lists).  An
// assignment's name takes one subscript; an empty or unclosed one is an
// invalid subscript; `::=` goes on to assign after an error fetching the
// value, which then tells its own; [[ -v ]] reads the subscript as it is;
// a math error with text left over keeps the value read before it (let,
// [[ -eq ]], return, exit) and ends the line with no builtin's name; every
// word is substituted before any is globbed; `~-` and `cd -` are the
// shell's own previous directory.  Expected values from zsh 5.9 (`zsh -f`).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>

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

// A name to assign to takes one subscript and nothing after it (zsh's
// isident): `${a[2][2]::=Q}`, also through (P), is not an identifier.
TEST(SubscriptErrorsM20u, OneSubscriptToAssignTo) {
  Shell sh;
  expect(sh,
         "a=(x yz); n='a[2][2]'\n"
         "eval ': ${(P)n::=Q}'; print -r -- $? $a\n"
         "eval ': ${a[2][2]::=Q}'; print -r -- $? $a\n"
         "eval ': ${a[2][3]:=Q}'; print -r -- $? $a\n"
         "n='a[3]x'; eval ': ${(P)n::=Q}'; print -r -- $? $a\n"
         "n='a[2]'; : ${(P)n::=Q}; print -r -- $? $a",
         "1 x yz\n1 x yz\n1 x yz\n1 x yz\n0 x Q\n",
         "(eval):1: not an identifier: a[2][2]\n(eval):1: not an identifier: a[2][2]\n"
         "(eval):1: not an identifier: a[2][3]\n(eval):1: not an identifier: a[3]x\n");
}

// A subscript never closed is an invalid subscript (zsh's getindex), as is
// an empty one in a (P) name (parse_subscript takes it for none); written
// in place `${a[]}` is still an empty expression.
TEST(SubscriptErrorsM20u, EmptyOrUnclosedSubscript) {
  Shell sh;
  expect(sh,
         "a=(x); n='a[]'\n"
         "eval 'print ${(P)n}'; print $?\n"
         "typeset -A h=(k v); n='h[]'; eval 'print ${(P)n}'; print $?\n"
         "n='u[]'; print \"<${(P)n}>\" $?\n"
         "for e in '${a[1,}' '${a[}' '\"${a[1}\"' '${#a[1,}' '${+a[1}' '${a[(r)x}' \\\n"
         "         '${${a}[1}' '${a[1][1}' '${u[1,}' '${a[]}'; do\n"
         "  eval \"print $e\"; print $?\n"
         "done",
         "1\n1\n<> 0\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n",
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: bad math expression: empty string\n");
}

// zsh's paramsubst goes on to the assignment after an error fetching the
// value: a math error leaves it unset (`=`, `:=` and `::=` assign), an
// invalid subscript only `::=`; the assignment tells its own error, and
// an (i) search starting a range assigns the element it found first.  The
// subscript assigned keeps its flags as written.
TEST(SubscriptErrorsM20u, AssignmentAfterAFetchError) {
  Shell sh;
  expect(sh,
         "a=(x b c d)\n"
         "eval ': ${a[(i)c,(i)d]::=y}'; print -r -- $? $a\n"
         "s=abcd; eval ': ${s[(i)c,(i)d]::=y}'; print -r -- $s\n"
         "a=(x b c d); n='a[2'; eval ': ${(P)n::=v}'; print -r -- $? $a\n"
         "eval ': ${a[1+]=y}'; eval ': ${a[1/0]:=y}'; eval ': ${a[(i)c,(i)d]:=y}'\n"
         "n='a[1+]'; eval ': ${(P)n::=y}'; print -r -- $a\n"
         ": ${a[(i)c]::=y}; print -r -- $a\n"
         "a=(x b c d); : ${a[2,(i)d]::=y}; print -r -- $a\n"
         "a=(x b c d); : ${a[(r)c,(i)d]::=y}; print -r -- $a\n"
         "typeset -A h=(k v); eval ': ${h[(i)k]::=w}'; : ${h[(e)k]::=w2}; print -r -- ${(kv)h}",
         "1 x b y d\nabyd\n1 x b c d\nx b c d\nx b y d\nx y\nx b y\nk w2\n",
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: not an identifier: a[2\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: division by zero\n(eval):1: division by zero\n"
         "(eval):1: invalid subscript\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: h: attempt to set slice of associative array\n");
  // An empty subscript is no name to assign to, unsaid after the error
  // fetching it; any error of the index's arithmetic counts (zsh's
  // mathevalarg), and one of a range's end leaves a set, empty slice, which
  // `=` doesn't assign over.
  expect(sh,
         "a=(x b); eval ': ${a[]=y}'; eval ': ${a[]::=y}'; s=ab; eval ': ${s[]::=y}'\n"
         "n='a[]'; eval ': ${(P)n::=y}'; n='u[]'; eval ': ${(P)n::=y}'; print -r -- $a $s\n"
         "a=(x); eval ': ${a[37#1]=y}'; x=x; eval ': ${a[x]=y}'; eval ': ${a[sqrt(1)]=y}'\n"
         "readonly r=1; eval ': ${a[r=2]=y}'\n"
         "a=(x b c d); eval ': ${a[1,2+]=y}'; print -r -- $a",
         "x b ab\nx b c d\n",
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: invalid subscript\n(eval):1: not an identifier: u[]\n"
         "(eval):1: invalid base (must be 2 to 36 inclusive): 37\n"
         "(eval):1: invalid base (must be 2 to 36 inclusive): 37\n"
         "(eval):1: math recursion limit exceeded: x\n"
         "(eval):1: math recursion limit exceeded: x\n"
         "(eval):1: unknown function: sqrt\n(eval):1: unknown function: sqrt\n"
         "(eval):1: read-only variable: r\n(eval):1: read-only variable: r\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
  // The failed index read as 0 decides, as for any value: KSH_ARRAYS's
  // first element, a scalar's first word, a range starting before the
  // array (one empty element) are set and not empty, so neither `=` nor
  // `:=` assigns (one message); a later subscript's value goes on to the
  // name with two (`not an identifier`), a (P) name's subscript doesn't;
  // an empty index is mathevalarg's error in the assignment too.
  expect(sh,
         "setopt ksharrays; a=(x b c); eval ': ${a[1+]=y}'; s=abc; eval ': ${s[1+]:=y}'\n"
         "unsetopt ksharrays\n"
         "s='a b c'; eval ': ${s[(w)1+]=y}'; eval ': ${s[(w)1+]:=y}'\n"
         "a=(x b c); eval ': ${a[-4,-1+]:=y}'; eval ': ${a[-5,-1+]:=y}'\n"
         "eval ': ${a[1][1+]=y}'; eval ': ${a[2][1+]:=y}'\n"
         "n=a; eval ': ${(P)n[1+]=y}'; eval ': ${(P)n[1+]::=y}'; eval ': ${(P)a[1+]=y}'\n"
         "e=; eval ': ${a[$e]=y}'; eval ': ${a[$(false)]:=y}'\n"
         "print -r -- $a",
         "x b c\n",
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: not an identifier: a[2][1+]\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n"
         "(eval):1: bad math expression: empty string\n");
}

// A range of an array starting before it, or past its end and more than
// one long, is one empty element (zsh's getarrvalue), which `:=` doesn't
// assign over.
TEST(SubscriptErrorsM20u, RangeOutsideAnArray) {
  Shell sh;
  expect(sh,
         "a=(x b c)\n"
         "for r in -4,0 -4,1 5,6 4,4 4,5 -3,0 2,1; do\n"
         "  eval \"b=(\\\"\\${(@)a[$r]}\\\"); print -r -- $r \\${#b} \\${#a[$r]}\"\n"
         "  eval \": \\${a[$r]:=y}\"; print -r -- $a; a=(x b c)\n"
         "done",
         "-4,0 1 1\nx b c\n-4,1 1 1\nx b c\n5,6 1 1\nx b c\n4,4 0 0\nx b c y\n4,5 1 1\n"
         "x b c\n-3,0 0 0\ny x b c\n2,1 0 0\nx y b c\n");
}

// After a fetch error the assignment is only gone on to for a name zsh
// assigns (not a special or positional parameter, nor a number), not for
// a later subscript on an array with `=` or under (t), and under (A) only
// for an array, whose words go into the element or slice; `[0]` and
// `[0,0]` of a parameter are unset, a later subscript's set; an
// association's search making a range is set; under KSH_ARRAYS too a
// range outside the array is one empty element; a scalar's or number's
// (r) that finds nothing is set and empty (no `=` assignment); (A)'s
// empty operand is one empty word, but a list of words (none, if they are
// all empty) when an unquoted array, command substitution or split made it,
// also through a nested ${…} whose operand gave no word.
TEST(SubscriptErrorsM20u, WhatGoesOnToTheAssignment) {
  Shell sh;
  expect(sh,
         "set -- p q; eval ': ${@[1+]=y}'; eval ': ${*[1+]:=y}'; eval ': ${#[1+]:=y}'\n"
         "eval ': ${1[1+]:=y}'; eval ': ${2[1+]::=y}'; print -r -- $@\n"
         "a=(x b c); eval ': ${a[@][1+]=y}'; eval ': ${a[1,2][1+]=y}'; eval ': ${a[1][1+]=y}'\n"
         "eval ': ${(t)a[1+]=y}'; print -r -- $a\n"
         "eval ': ${(A)a[1+]=y}'; print -r -- $a\n"
         "a=(x b c); : ${(A)a[2]::=y z}; print -r -- \"${(q)a[@]}\"\n"
         "a=(x b c); print -r -- ${(A)a[2,3]::=p q}; print -r -- $a\n"
         "typeset -A h; h=(k v); print ${+h[(i)c,(i)d]} ${+h[(r)b,1]}\n"
         "eval ': ${h[(i)c,(i)d]=y}'; print -r -- ${(kv)h}\n"
         "s=abc; a=(x b c)\n"
         "print ${+s[0]} ${+s[0,0]} ${+a[0,0]} ${+a[0]} ${+s[0,1]} ${+a[0,1]} ${+a[1][0]}\n"
         "eval ': ${s[0]=y}'; eval ': ${s[1+]=y}'; eval ': ${a[1+,2]=y}'; print -r -- $s $a\n"
         "setopt ksharrays; a=(x b c); print -r -- \"${(@qq)a[-6,-6]}\" \"${(@qq)a[-4,1]}\" \\\n"
         "  \"${(@qq)a[3,4]}\" \"${(@qq)a[5,7]}\" ${#a[3,4]}\n"
         "unsetopt ksharrays; setopt kshzerosubscript\n"
         "s=abc; a=(x b c); print ${+s[0]} ${+a[0,0]} \"<${s[0]}>\"\n"
         "unsetopt kshzerosubscript\n"
         "s=abc; print ${+s[(r)x]} \"<${s[(r)x]-unset}>\" ${+s[(R)x]} ${+s[4]}\n"
         "[[ -v s[(r)x] ]]; print $?\n"
         "integer n=5; : ${n[(r)x]=y}; : ${n[(r)7]=3}; float f=1; : ${f[(r)x]=2}; : ${s[(r)x]=y}\n"
         "print -r -- $n $f $s\n"
         "a=(x b c); : ${(A)a[2]::=}; print -r -- \"${(q)a[@]}\"\n"
         "e=(); a=(x b c); : ${(A)a[2]::=$e}; print -r -- \"${(q)a[@]}\"\n"
         ": ${(A)a::=}; print -r -- ${(q)#a}; : ${(A)a::=$e}; print -r -- ${#a}\n"
         "f=(\"\"); s=\n"
         "for w in '$f' '$f[@]' '${f}' '$f$f' '$s$f' '$f$s' \\\n"
         "         '${(@)f}' '$(true)' '$f\"\"' '\"$f\"'; do\n"
         "  eval \": \\${(A)g::=$w}\"; print -rn -- \"${#g} \"\n"
         "done; print\n"
         "f=(\"\" \"\"); s=' '; : ${(A)g::=$f}; print -r -- ${#g}\n"
         ": ${(A)g::=${=s}}; print -r -- ${#g}\n"
         "unset g; : ${(A)g=$(true)}; print -r -- ${#g}\n"
         "e=(); unset u; s=\n"
         "for w in '${s:-$f}' '${s:-$e}' '${s:-$(true)}' '${e:-$e}' '${f:+$e}' '${s:-${e}}' \\\n"
         "         '${s:-$e$e}' '${s:-${s:-$e}}' '${^${s:-$e}}' '${u-$e}' '${s:-$e}\"\"' \\\n"
         "         '${${s:-$e}:-}' '${s:=$e}' '${(P)${s:-$e}}'; do\n"
         "  eval \": \\${(A)g::=$w}\"; print -rn -- \"${#g} \"\n"
         "done; print",
         "p q\n"
         "x b c\n"
         "x b c\n"
         "x y\\ z c\n"
         "p q\n"
         "x p q\n"
         "1 1\n"
         "k v\n"
         "0 0 0 0 1 1 1\n"
         "abc x b c\n"
         "'' '' '' '' 1\n"
         "1 1 <a>\n"
         "1 <> 0 1\n"
         "1\n"
         "5 1.000000000e+00 abc\n"
         "x '' c\n"
         "x c\n"
         "1\n"
         "0\n"
         "0 0 0 0 0 1 0 0 1 1 \n"
         "0\n"
         "0\n"
         "0\n"
         "0 0 0 0 0 0 0 0 0 0 1 1 1 1 \n",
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
         "(eval):1: s: assignment to invalid subscript range\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// [[ -v ]] reads the subscript as it is, not text made of it: a `}`, `"`
// or `)` in a search's pattern; an index's quotes stay for its arithmetic,
// a byte past the expression ends it (zsh's mathevalarg).
TEST(SubscriptErrorsM20u, SetTestReadsTheSubscriptAsItIs) {
  Shell sh;
  expect(sh,
         "typeset -A h=(a '}' b '\"' c ')')\n"
         "for s in '(R)}' '(r)}' '(i)}' '(K)a' '(R)\"' '(r)\"' '(R)\\)' '(R)zz' '(r)zz' \\\n"
         "         \"(R)'}'\"; do\n"
         "  [[ -v \"h[$s]\" ]]; print -r -- \"$s $?\"\n"
         "done\n"
         "a=(x '}' '\"')\n"
         "for s in '(r)}' '(i)}' '(I)}' '(r)\"' '(r)zz' '(I)zz'; do\n"
         "  [[ -v \"a[$s]\" ]]; print -r -- \"$s $?\"\n"
         "done\n"
         "eval '[[ -v \"a[(r))]\" ]]'; print $?\n"
         "eval \"[[ -v \\\"a['1']\\\" ]]\"; print $?\n"
         "a=(1); [[ -v a[1\xdb] ]]; print $?\n"
         "s=ab; [[ -v s[1,1\xdb] ]]; print $?",
         "(R)} 0\n(r)} 0\n(i)} 1\n(K)a 0\n(R)\" 0\n(r)\" 0\n(R)\\) 0\n(R)zz 1\n(r)zz 1\n"
         "(R)'}' 1\n(r)} 0\n(i)} 0\n(I)} 0\n(r)\" 0\n(r)zz 1\n(I)zz 0\n1\n1\n0\n1\n",
         "(eval):1: invalid subscript\n"
         "(eval):1: bad math expression: operand expected at `'1''\n");
}

// An (r) or (R) search starting a number's range reads its (n:N:) and
// (b:N:): `+=` adds only when the range is the whole number.
TEST(SubscriptErrorsM20u, SearchFlagsOnANumbersRange) {
  Shell sh;
  expect(sh,
         "integer j=525; eval 'j[(rb:2:)5,-1]+=1'; print $j\n"
         "j=525; eval 'j[(Rn:2:)5,-1]+=1'; print $j\n"
         "j=525; eval 'j[(rn:3:)5,-1]+=1'; print $j\n"
         "j=525; eval 'j[(Rb:2:)5,-1]+=1'; print $j\n"
         "j=525; eval 'j[(rn:1+:)5,-1]+=1'; print $j",
         "525\n526\n525\n526\n525\n",
         "(eval):1: attempt to add to slice of a numeric variable\n"
         "(eval):1: attempt to add to slice of a numeric variable\n"
         "(eval):1: bad math expression: operand expected at end of string\n");
}

// let's status after an error is the value read before text left over
// (zsh's matheval), 0 for any other error, and for the expressions after
// one (errflag stops them).
TEST(SubscriptErrorsM20u, LetKeepsTheValueBeforeLeftOverText) {
  Shell sh;
  expect(sh,
         "let '1 @'; print $?\n"
         "let '0 @'; print $?\n"
         "let '1+'; print $?\n"
         "let 'z=4 @'; print $? $z\n"
         "let '1 @' 'y=5'; print $? $y\n"
         "let '2 3'; print $?",
         "0\n1\n1\n0 4\n1\n1\n",
         "jfsh:1: bad math expression: illegal character: @\n"
         "jfsh:2: bad math expression: illegal character: @\n"
         "jfsh:3: bad math expression: operand expected at end of string\n"
         "jfsh:4: bad math expression: illegal character: @\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: operator expected at `3'\n");
}

// [[ a -eq b ]] with a bad side: the line ends, the status the comparison
// of the value read before text left over (0 for another error, and for
// the right side after a bad left one); the next pipeline of a && / ||
// chain makes a 0 status 1 (zsh's execcmd_exec under errflag).
TEST(SubscriptErrorsM20u, NumericConditionAfterAMathError) {
  Shell sh;
  expect(sh,
         "([[ '1 @' -eq 1 ]]; print no); print $?\n"
         "([[ 1 -eq '1 @' ]]); print $?\n"
         "([[ 1 -eq '1+' ]]); print $?\n"
         "([[ 1 -eq '1 @' ]] && print y); print $?\n"
         "([[ 1 -eq '1 @' ]] || print y); print $?\n"
         "([[ 1 -eq '1+' ]] || print y); print $?\n"
         "(true && [[ 1 -eq '1 @' ]] && print y || print n); print $?\n"
         "([[ -t '1 @' ]]); print $?\n"
         "([[ 1\xdb -eq 1 ]]); print $?\n"
         "([[ 1 -eq 1\xdb ]]); print $?",
         "1\n0\n1\n1\n0\n1\n1\n1\n1\n0\n",
         "jfsh:1: bad math expression: illegal character: @\n"
         "jfsh:2: bad math expression: illegal character: @\n"
         "jfsh:3: bad math expression: operand expected at end of string\n"
         "jfsh:4: bad math expression: illegal character: @\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: operand expected at end of string\n"
         "jfsh:7: bad math expression: illegal character: @\n"
         "jfsh:8: bad math expression: illegal character: @\n"
         "jfsh:9: bad math expression: illegal character: ^\x1b\n"
         "jfsh:10: bad math expression: illegal character: ^\x1b\n");
}

// shift, return and exit with a bad count: zsh's zerr in mathevali, so no
// builtin's name, the byte from 0xc0 written as zerr's %c does, and the
// line ends; return and exit still go with the value read before text
// left over.
TEST(SubscriptErrorsM20u, ShiftReturnExitMathErrors) {
  Shell sh;
  expect(sh,
         "(set -- a b c; shift '1 @'; print $#); print $?\n"
         "(set -- a b c; shift 1+; print $#); print $?\n"
         "(f() { return '5 @'; print in }; f; print $?); print $?\n"
         "(f() { return 5+ }; f; print $?); print $?\n"
         "(exit '6 @'; print no); print $?\n"
         "(exit 6+); print $?\n"
         "(f() { exit '7 @'; print in }; f; print no); print $?\n"
         "(trap 'print T $?' EXIT; exit '6 @'); print $?\n"
         "(f() { return '0 @' }; f && print y); print $?\n"
         "(f() { return 2 3; print in $? }; f; print $?); print $?\n"
         "(set -- a; shift \"1 \xdb\")\n"
         "(f() { return \"1 \xdb\" }; f)",
         "1\n1\n5\n0\n6\n0\n7\nT 6\n6\n1\nin 1\n0\n0\n",
         "jfsh:1: bad math expression: illegal character: @\n"
         "jfsh:2: bad math expression: operand expected at end of string\n"
         "f: bad math expression: illegal character: @\n"
         "f: bad math expression: operand expected at end of string\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: operand expected at end of string\n"
         "f: bad math expression: illegal character: @\n"
         "jfsh:8: bad math expression: illegal character: @\n"
         "f: bad math expression: illegal character: @\n"
         "f:return: too many arguments\n"
         "jfsh:11: bad math expression: illegal character: ^\x1b\n"
         "f: bad math expression: illegal character: ^\x1b\n");
}

// break and continue with a bad count go on with the value read before
// text left over: a loop left by the `break` has its status (zsh's loops
// look at breaks before errflag), one the error ends otherwise 1; no
// second message for the count or the loop.
TEST(SubscriptErrorsM20u, BreakWithAMathError) {
  Shell sh;
  expect(sh,
         "(for i in 1; do break '1 @'; done); print $?\n"
         "(for i in 1 2; do continue '1 @'; done); print $?\n"
         "(for j in 1; do for i in 1; do break '1 @'; done; done); print $?\n"
         "(for j in 1; do while true; do break '2 @'; done; done); print $?\n"
         "(for i in 1; do break '0 @'; done); print $?\n"
         "(break '1 @'); print $?",
         "0\n1\n1\n0\n1\n1\n",
         "jfsh:1: bad math expression: illegal character: @\n"
         "jfsh:2: bad math expression: illegal character: @\n"
         "jfsh:3: bad math expression: illegal character: @\n"
         "jfsh:4: bad math expression: illegal character: @\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: illegal character: @\n");
  // Every kind of loop, and a `break` in a while's condition.
  expect(sh,
         "(select x in a; do break '1 @'; done <<<1 2>/dev/null); print $?\n"
         "(repeat 2 break '1 @'); print $?\n"
         "(for ((;;)) break '1 @'); print $?\n"
         "(until false; do break '1 @'; done); print $?\n"
         "(false; while break '1 @'; do print body; done; print out); print $?\n"
         "(for i in 1 2; do while break '2 @'; do :; done; done); print $?",
         "0\n0\n0\n0\n0\n0\n",
         "jfsh:2: bad math expression: illegal character: @\n"
         "jfsh:3: bad math expression: illegal character: @\n"
         "jfsh:4: bad math expression: illegal character: @\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: illegal character: @\n");
}

// An `exit` or `return` whose count is bad still exits through the EXIT
// trap in a -c string (zsh's bin_break calls zexit), with the value read
// before text left over.
TEST(SubscriptErrorsM20u, ExitTrapAfterABadCount) {
  auto run_c = [](strv code) {
    Shell sh;
    auto r = sh.run("env -i PATH=/usr/bin:/bin " + str(JFSH_BINARY) + " --norouter -f -c '"
                    + str(code) + "' 2>&1; print st $?");
    return r.out;
  };
  EXPECT_EQ(run_c("trap \"echo ex \\$?\" EXIT; exit \"6 @\""),
            "jfsh:1: bad math expression: illegal character: @\nex 6\nst 6\n");
  EXPECT_EQ(run_c("trap \"echo ex \\$?\" EXIT; exit \"1 2\""),
            "jfsh:1: bad math expression: operator expected at `2'\nex 0\nst 0\n");
  EXPECT_EQ(run_c("TRAPEXIT() { echo ex }; exit \"1 2\""),
            "jfsh:1: bad math expression: operator expected at `2'\nex\nst 0\n");
  EXPECT_EQ(run_c("trap \"echo ex \\$?\" EXIT; f() { exit \"7 @\" }; f"),
            "f: bad math expression: illegal character: @\nex 7\nst 7\n");
  EXPECT_EQ(run_c("trap \"echo ex \\$?\" EXIT; return \"7 @\""),
            "jfsh:1: bad math expression: illegal character: @\nex 7\nst 7\n");
}

// zformat's ternary and zsh/example's -len evaluate with zsh's mathevali:
// an error is told and ends the line, the value before text left over
// still used.
TEST(SubscriptErrorsM20u, ModuleMathErrorsAreTold) {
  Shell sh;
  expect(sh,
         "zmodload zsh/zutil zsh/example\n"
         "(zformat -f r '%(x.t.f)' 'x:1 @'; print $? $r); print $?\n"
         "(zformat -f r '%1(x.t.f)%(y.t.f)' 'x:1+' 'y:2 @'; print $? $r); print $?\n"
         "(zformat -f r '%1(x.t.f)' 'x:1 @' && print y); print $?\n"
         "([[ -len abc '3 @' ]]); print $?\n"
         "([[ -len abc 3+ ]]); print $?\n"
         "([[ -len ab '3 @' ]] || print y); print $?",
         "The example module has now been set up.\n0\n0\n1\n0\n1\n1\n",
         "jfsh:2: bad math expression: illegal character: @\n"
         "jfsh:3: bad math expression: operand expected at end of string\n"
         "jfsh:4: bad math expression: illegal character: @\n"
         "jfsh:5: bad math expression: illegal character: @\n"
         "jfsh:6: bad math expression: operand expected at end of string\n"
         "jfsh:7: bad math expression: illegal character: @\n");
}

// Every word's substitutions come before any word's `~`, `=` and globbing
// (zsh's prefork, then globlist): a bad substitution after a pattern that
// matches nothing is the error, with the status as it was; a `~` or `=`
// error comes before an earlier word's glob error; a command substitution
// runs before any word is globbed.
TEST(SubscriptErrorsM20u, SubstitutionsBeforeGlobbing) {
  TempDir t, g;
  InDir in{t.path};
  Shell sh;
  expect(sh,
         "cd " + t.path.string() + "\n"
         "f() { return 3 }\n"
         "(f; print * ${zq_x@}); print $?\n"
         "(f; print * $(exit 5) ${zq_x@}); print $?\n"
         "(f; print a{1,2}* $((1+))); print $?\n"
         "(f; for i in * ${zq_x@}; do :; done); print $?\n"
         "(print * ~zq_nouser); print $?\n"
         "(print * =zq_nocmd); print $?\n"
         "(print *.c *.h); print $?\n"
         "(print x* $(touch xq)); rm xq",
         "3\n5\n3\n1\n1\n1\n1\nxq\n",
         "jfsh:3: bad substitution\njfsh:4: bad substitution\n"
         "jfsh:5: bad math expression: operand expected at end of string\n"
         "jfsh:6: bad substitution\njfsh:7: no such user or named directory: zq_nouser\n"
         "jfsh:8: zq_nocmd not found\njfsh:9: no matches found: *.c\n");
  // A word that globs after a subscript, a braced name or quotes, or
  // through ${~p} or GLOB_SUBST, waits for the later `$(touch …)`.
  expect(sh,
         "cd " + g.path.string() + "; touch a1 a2; a=(a); x=a; p='a*'\n"
         "print -r -- $a[1]* $(touch a3); rm a3\n"
         "print -r -- ${x}* $(touch a3); rm a3\n"
         "print -r -- \"a\"* $(touch a3); rm a3\n"
         "print -r -- ${~p} $(touch a3); rm a3\n"
         "(setopt globsubst; print -r -- $p $(touch a3)); rm a3",
         "a1 a2 a3\na1 a2 a3\na1 a2 a3\na1 a2 a3\na1 a2 a3\n");
}

// `~-` and `cd -` are the shell's own previous directory, which $OLDPWD
// only shows: assigning, unsetting or making it local changes neither; a
// change of directory sets $PWD and $OLDPWD again, exported, and a
// read-only one is an error that ends the line.
TEST(SubscriptErrorsM20u, PreviousDirectoryIsTheShells) {
  Shell sh;
  expect(sh,
         "(cd /usr; cd /; OLDPWD=/tmp; print -r -- ~-; cd -; pwd; print -r -- ~- $OLDPWD)\n"
         "(cd /usr; cd /; unset OLDPWD; print -r -- ~- x$OLDPWD; cd -; pwd)\n"
         "(f() { local OLDPWD=/etc; print -r -- ~-; cd - }; cd /usr; cd /; f; pwd)\n"
         "(cd /usr; cd /; OLDPWD=; cd ~-; pwd)\n"
         "(cd /usr; unset OLDPWD PWD; cd /; typeset -p OLDPWD PWD)\n"
         "(readonly OLDPWD; cd /usr; print no); print $?",
         "/usr\n/usr\n/ /\n/usr x\n/usr\n/usr\n/usr\n/usr\n"
         "export OLDPWD=/usr\nexport PWD=/\n0\n",
         "jfsh:6: read-only variable: OLDPWD\n");
}

}  // namespace
}  // namespace jfsh
