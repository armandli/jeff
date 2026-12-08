// M20 phase 20g: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in B02typeset, checked against zsh 5.9 (`zsh -f`): typeset -m
// listing each pattern's parameters in turn, -u and -l mapping the case of
// what a substitution reads (and the environment), not the value, a tie's
// NUL join character, re-splitting when the join character changes, a
// scalar keeping its value and export when tied, tied specials' locals,
// $ZSH_EVAL_CONTEXT tied to $zsh_eval_context, read-only parameters under
// POSIX_BUILTINS, POSIX `readonly -p` with arrays, and `disable -r`.

#include <string>

#include <gtest/gtest.h>

#include <jfsh/exec/loop.h>
#include <jfsh/lexer/lexer.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

// Run with the parameters the jfsh binary starts with (init_shell_params:
// the tied specials).
void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  init_shell_params(sh.ctx);
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// ---- listings -------------------------------------------------------------

// bin_typeset scans the table for each pattern in turn.
TEST(TypesetM20g, PatternsListedInTurn) {
  expect("scalar=s; array=(a)\n"
         "typeset -m scalar array\n"
         "typeset +m scalar array\n",
         "scalar=s\narray=( a )\nscalar\narray array\n");
}

// zsh_eval_context and ZSH_EVAL_CONTEXT are a tied pair (and read-only
// by design: typeset -p leaves them out).
TEST(TypesetM20g, EvalContextIsTied) {
  expect("typeset +m zsh_eval_context ZSH_EVAL_CONTEXT\n"
         "typeset -p zsh_eval_context ZSH_EVAL_CONTEXT\n",
         "array readonly tied ZSH_EVAL_CONTEXT zsh_eval_context\n"
         "readonly tied zsh_eval_context ZSH_EVAL_CONTEXT\n");
}

// A NUL join character ends zsh's string of it: `''`.
TEST(TypesetM20g, NulJoinCharacterShownEmpty) {
  expect("typeset -T S=$'a\\0b' s $'\\0'\n"
         "typeset -p S\n",
         "typeset -T S s=( a b ) ''\n");
}

// ---- case mapping ---------------------------------------------------------

// -u and -l map what a substitution reads after any padding, and what goes
// in the environment; the value, ${(P)name}'s name and typeset -p keep
// theirs.
TEST(TypesetM20g, CaseMappedWhereRead) {
  expect("case1=upper; typeset -u case1; upper=V\n"
         "print $case1 ${(P)case1} \"$case1\" ${case1[2]} ${#case1}\n"
         "typeset -p case1\n"
         "typeset -L5 n=x; x=1\n"
         "print \"[${(P)n}] [$n]\"\n"
         "typeset -u e=lo; export e; /usr/bin/printenv e\n",
         "UPPER V UPPER P 5\ntypeset -u case1=upper\n[1] [x    ]\nLO\n");
  expect("case2=LOWER; typeset -l case2; LOWER=v\n"
         "print $case2 ${(P)case2}; typeset -m case2\n",
         "lower v\ncase2=LOWER\n");
}

// ---- ties -----------------------------------------------------------------

// Tying again with another join character splits the array joined with
// it (zsh's getsparam once the join character changed); with a value the
// old join character stays.
TEST(TypesetM20g, TieReSplitWithNewJoinCharacter) {
  expect("typeset -T VAR=a+b var; typeset -T VAR var +; print $var\n"
         "typeset -T V2 v2=(a b); typeset -T V2 v2 +; print $V2\n"
         "typeset -T V3=c+d v3; typeset -T V3=e+f v3 +; print $v3\n",
         "a b\na+b\ne+f\n");
}

// A scalar keeps its value and its export when tied (but +x); a local
// tied with -x or +x (global) makes a global array, gone with the local.
TEST(TypesetM20g, TiedScalarKeepsValueAndExport) {
  expect("FOO=a:b; export FOO; typeset -T FOO foo; typeset -p FOO; /usr/bin/printenv FOO\n"
         "f() { typeset BAR=a:b; export BAR; typeset +x -T BAR bar; typeset -p BAR; }\n"
         "f; typeset -p bar\n",
         "export -T FOO foo=( a b )\na:b\ntypeset -T BAR bar=( a b )\n",
         "jfsh:typeset:3: no such variable: bar\n", 1);
  expect("typeset -r RO=a:b; typeset -T RO ro\nprint not reached\n", "",
         "jfsh:1: read-only variable: RO\n", 1);
  // (The value is in the array all the same.)
  expect("readonly A=a:b\n"
         "eval 'typeset -T A a'\n"
         "print next $?; typeset -p A a; print -r -- \"$A\"\n",
         "next 1\ntypeset -rT A a=( a b )\ntypeset -aT A a=( a b )\na:b\n",
         "(eval):1: read-only variable: A\n");
  // The global array is untied and unset when the local scalar goes, also
  // past a local of the array's name.
  expect("f() { local BAR=a:b; typeset +x -T BAR bar; bar=(q); local bar=(z); }\n"
         "f; typeset -p bar\n"
         "bar=(r s); BAR=x; typeset -p BAR bar\n",
         "typeset BAR=x\ntypeset -a bar=( r s )\n",
         "jfsh:typeset:2: no such variable: bar\n");
  // A function's tie of another scalar to a local of a tied global's
  // array leaves the global pair as it was.
  expect("typeset -T X x=(1 2)\n"
         "f() { local -T Y x=(5); }; f; print \"[$x] [$X]\"\n"
         "g() { typeset -T Y x; }; g; typeset -p X x\n"
         "h() { local -T Y x=(5); k; }; k() { local -T Z x=(6); }; h; typeset -p x\n",
         "[1 2] [1:2]\ntypeset -T X x=( 1 2 )\ntypeset -aT X x=( 1 2 )\n"
         "typeset -aT X x=( 1 2 )\n");
}

// A tied special's local is tied too; its array's local keeps the value
// the scalar's local of the scope gave it (one store in zsh).
TEST(TypesetM20g, TiedSpecialLocals) {
  expect("f() {\n"
         "  local PATH=/x:/y; typeset -p PATH\n"
         "  local MANPATH; manpath=(/ /); typeset -UT MANPATH manpath; print $manpath\n"
         "}\n"
         "f\n",
         "typeset -T PATH path=( /x /y )\n/\n");
  expect("f() { local -a path; print -r \"[$path]\"; }; f\n", "[]\n");
}

// ---- read-only and POSIX listings -----------------------------------------

// Under POSIX_BUILTINS typeset of a read-only parameter without -r (but
// export) is zsh's zerr.
TEST(TypesetM20g, PosixBuiltinsReadonlyRedeclared) {
  expect("setopt posixbuiltins\n"
         "readonly r=1\n"
         "typeset -r r; print $?\n"
         "export r; print $?\n"
         "typeset +r r\n"
         "print not reached\n",
         "0\n0\n", "jfsh:5: read-only variable: r\n", 1);
}

// POSIX readonly -p lists arrays and associations only when -a or -A asks.
TEST(TypesetM20g, PosixListingWithArrays) {
  expect("f() {\n"
         "  local -rax ro_array=(2)\n"
         "  local -rAx ro_hash=(3 3)\n"
         "  local -rx ro_scalar=1\n"
         "  emulate -L sh\n"
         "  readonly -p\n"
         "  readonly -ap\n"
         "  readonly -Ap\n"
         "}\n"
         "f\n",
         "readonly ro_scalar=1\n"
         "readonly ro_array=( 2 )\nreadonly ro_scalar=1\n"
         "readonly ro_hash=( [3]=3 )\nreadonly ro_scalar=1\n");
}

// A special that was made read-only can be restored: typeset -p shows it.
TEST(TypesetM20g, SpecialMadeReadonlyShown) {
  expect("emulate sh; PATH=/bin; export PATH; readonly PATH\n"
         "typeset -p PATH; readonly -p\n",
         "export -rT PATH path=( /bin )\nreadonly PATH=/bin\n");
}

// ---- reserved words -------------------------------------------------------

// `disable -r typeset` makes it a builtin's name (its words split); the
// reserved word runs the builtin even when that is disabled, and no
// function of its name.
TEST(TypesetM20g, DisabledReservedWord) {
  expect("fn='fn() { typeset foo=`echo one word=two`; print $foo; print $word; }'\n"
         "disable -r typeset; eval $fn; fn\n"
         "enable -r typeset; disable typeset; eval $fn; fn\n"
         "enable typeset; disable -r typeset local; disable -r; enable -r typeset local\n"
         "function typeset { print function; }; typeset x=1; print $x\n",
         "one\ntwo\none word=two\n\nlocal\ntypeset\n1\n");
  EXPECT_FALSE(Lexer::reserved_word_disabled("typeset"));
  EXPECT_FALSE(Lexer::reserved_word_disabled("local"));
  // A pattern matching none is status 1.
  expect("disable -rm 'x*'; print $?; enable -rm 'x*'; print $?\n", "1\n1\n");
  // Status 1 only when no pattern matched; one that doesn't compile is
  // warned of.
  expect("disable -m 'zz*' 'ech*'; print $?; enable -m 'ech*' 'qq*'; print $?\n"
         "disable -rm 'zz*' 'whi*'; print $?; enable -rm 'whi*'; print $?\n"
         "disable -m '[' 'ech*'; print $?; enable echo\n",
         "0\n0\n0\n0\n1\n", "jfsh:disable:3: bad pattern : [\n");
}

// `!`, `{`, `}`, `[[` and `nocorrect` disabled are commands' names;
// enabled again, reserved words.
TEST(TypesetM20g, DisabledSyntaxWords) {
  expect("disable -r '!' '{' '}' nocorrect '[['\n"
         "eval '! echo c'\n"
         "eval '{ echo d }'\n"
         "eval 'nocorrect echo a'\n"
         "eval '[[ a ]]'\n"
         "enable -r '!' '{' '}' nocorrect '[['\n"
         "eval '! echo c'; print $?\n"
         "eval '{ echo d }'\n"
         "eval 'nocorrect echo a'\n"
         "eval '[[ -n a ]]'; print $?\n",
         "c\n1\nd\na\n0\n",
         "(eval):1: command not found: !\n(eval):1: command not found: {\n"
         "(eval):1: command not found: nocorrect\n(eval):1: bad pattern: [[\n");
  for (strv w : {"!", "{", "}", "nocorrect", "[["}) EXPECT_FALSE(Lexer::reserved_word_disabled(w));
}

}  // namespace
}  // namespace jfsh
