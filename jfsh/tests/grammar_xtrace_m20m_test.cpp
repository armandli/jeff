// M20 phase 20m: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in A01grammar and E02xtrace, checked against zsh 5.9 (`zsh
// -f`): `!` before a `}`, `-` and `exec -a` naming the program, select's
// menu in columns, empty case alternatives, a `;` after `|`, xtrace of
// what a builtin runs, `function -T`, and leftovers of 20l's review (a
// short function body is one command, `$(…)` parsed when run, (z) of
// `for ((…))`, a condition's error).

#include <string>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// A01 #15: `{!}` is `{`, `!` and `}`, the `!` a negation of nothing
// (status 1), as zsh's lexer splits a word's last `}` off first.
TEST(GrammarXtraceM20m, BangBeforeAClosingBrace) {
  expect("fn() { ! {!} && ! (!) || ! {!} }\nfunctions -x2 fn\nfn; echo $?\n{!}; echo $?\n",
         "fn () {\n  ! {\n    !\n  } && ! (\n    !\n  ) || ! {\n    !\n  }\n}\n0\n1\n");
}

// A01 #17, #23: `-` puts a `-` before the program's argv[0], for any
// external command; `exec -a`'s value is argv[0] as it is, not globbed
// (as no word of exec's options is), even empty; else an exported $ARGV0,
// which the program doesn't get.  command_not_found_handler gets that
// name.
TEST(GrammarXtraceM20m, ProgramNames) {
  expect("- /bin/sh -c 'echo \"$0\"'\n(exec -l /bin/sh -c 'echo \"$0\"')\n"
         "(exec -a /bin/s* /bin/sh -c 'echo \"$0\"')\n(exec -a '' /bin/sh -c 'echo \"[$0]\"')\n"
         "(exec -a zq_x -l /bin/sh -c 'echo \"$0\"')\n(exec -a* /bin/sh -c 'echo \"[$0]\"')\n"
         "ARGV0=zz /bin/sh -c 'echo \"$0\"'\nARGV0=yy - /bin/sh -c 'echo \"$0\"'\n"
         "export ARGV0=xx; /bin/sh -c 'echo \"$0 <$ARGV0>\"'; unset ARGV0\n"
         "command_not_found_handler() { print -r -- \"h: $*\"; return 3 }\n"
         "- zq_nosuch a; echo $?\n(exec -a zq_foo zq_nosuch b); echo $?\n"
         "ARGV0=uu zq_nosuch c; echo $?\n",
         "-/bin/sh\n-/bin/sh\n/bin/s*\n[]\nzq_x\n[*]\nzz\nyy\nxx <>\n"
         "h: -zq_nosuch a\n3\nh: zq_foo b\n3\nh: uu c\n3\n");
}

// A01 #50: select's menu goes down then across in columns as wide as
// $COLUMNS allows, $LINES - 2 rows at a time; an empty line shows the
// next rows (zsh's selectlist).
TEST(GrammarXtraceM20m, SelectMenuColumns) {
  expect("print 2 | { COLUMNS=80 LINES=3 PS3='input> '\n"
         "  select name in one two three; do print $name; break; done }\n"
         "print -l '' '' 2 | { COLUMNS=20 LINES=4\n"
         "  select x in a bb ccc dddd eeeee f; do print $x; break; done }\n"
         "print 1 | { COLUMNS=30\n"
         "  select x in a bb ccc dddd eeeee f g h i j k l; do print $x; break; done }\n",
         "two\nbb\na\n",
         "1) one     2) two     3) three   \ninput> "
         "1) a               \n2) bb              \ninput> 3) ccc             \n"
         "4) dddd            \ninput> 5) eeeee           \n6) f               \ninput> "
         "1) a          7) g          \n2) bb         8) h          \ninput> ");
}

// A01 #79: a quote in a comment in `$(…)` is the comment's, also where the
// text is looked at again when it is expanded.
TEST(GrammarXtraceM20m, QuoteInACommentInACommandSubstitution) {
  expect("setopt nonomatch\n"
         "contents=$'# comment \\'\\necho value #with \" stuff\\n# comment\\n#comment\\n"
         "  echo not#comment\\n'\n"
         "eval 'VAR=$('\"$contents\"')'\nprint -l $VAR\nv=$(echo v # it's\n)\necho $v\n",
         "value\nnot#comment\nv\n");
}

// A01 #100, #102: in a case pattern `||` is two `|`s, an empty alternative
// between them; after a `|` a `;` is skipped as a newline is (zsh's
// par_pline skips SEPER), as after `&&` and `||`.
TEST(GrammarXtraceM20m, EmptyAlternativesAndSemicolons) {
  expect("for s in '' x jurgle; do\n"
         "  case $s in\n    burble) print 1 No.;;\n    spurble|) print 1 Yes!;;\n  esac\n"
         "  case $s in\n    wurgle||jurgle) print 2 Yikes!;;\n  esac\n"
         "  case $s in\n    ||x) print 3 Ok.;;\n  esac\n"
         "  case $s in\n    (a||x) print 4 paren;;\n  esac\n"
         "done\n"
         "echo pipe | ; sed s/pipe/PIPE/\necho pipe |\n;\nsed s/pipe/PIPE/\n"
         "true && ; echo and\nfalse || ; echo or\n",
         "1 Yes!\n2 Yikes!\n3 Ok.\n4 paren\n3 Ok.\n4 paren\n2 Yikes!\nPIPE\nPIPE\nand\nor\n");
  Shell sh;
  EXPECT_EQ(sh.run("case x in |&) echo E;; esac").err, "jfsh:1: parse error near `|&'\n");
}

// E02 #1: what a builtin runs (`.`, eval) is traced to the stderr it was
// traced to, from before its redirections, even after an `exec 2>file`
// in it; a function's body, anonymous too, to its own stderr.
TEST(GrammarXtraceM20m, XtraceOfWhatABuiltinRuns) {
  TempDir t;
  str script = "(cd " + t.path.string() + "\n"
               "echo 'print \"$*\"' > xt.in\nprintf 'exec 2>log2\\nprint in\\n' > xt2.in\n"
               "xtf() { print f \"$@\" }\nPS4='+ '\nset -x\n"
               ". ./xt.in 'source 2>file' 2>>xtrace.err\n"
               "eval 'print eval' 2>>xtrace.err\neval 'xtf in-eval' 2>>xtrace.err\n"
               ". ./xt2.in\nprint after\n"
               "eval '() { echo an }; echo after-anon' 2>>xtrace.err\nset +x\n"
               "echo ---; cat xtrace.err; echo ---; cat log2)\n";
  expect(script,
         "source 2>file\neval\nf in-eval\nin\nafter\nan\nafter-anon\n---\n"
         "+ print f in-eval\n+ echo an\n+ echo after-anon\n---\n"
         "+ print after\n+ eval '() { echo an }; echo after-anon'\n+ '(anon)'\n+ set +x\n",
         "+ . ./xt.in 'source 2>file'\n+ print 'source 2>file'\n+ eval 'print eval'\n"
         "+ print eval\n+ eval 'xtf in-eval'\n+ xtf in-eval\n+ . ./xt2.in\n+ print in\n");
}

// E02 #7-#9: `function -T` defines a function traced as after `functions
// -T`, named or anonymous (`-T` then `--` before the names); a traced
// function that redefines itself stays traced; `functions -W` isn't
// listed as traced.
TEST(GrammarXtraceM20m, FunctionDashT) {
  expect("PS4='+%N:%i> '\n"
         "function -T { echo traced anonymous function }\n"
         "function -T f { echo traced named function }\n"
         "functions -- -T\nfunctions f\nf\n"
         "function -T -- -T { echo literally -T }\n-T\n"
         "function -T -- { echo anon after -- }\n"
         "function -T a b { echo two }\nfunctions b\n"
         "r() { r() { echo inner } }\nfunctions -T r\nr\nfunctions r\n"
         "w() { echo w }\nfunctions -W w\nfunctions w\n",
         "traced anonymous function\nf () {\n\t# traced\n\techo traced named function\n}\n"
         "traced named function\nliterally -T\nanon after --\n"
         "b () {\n\t# traced\n\techo two\n}\nr () {\n\t# traced\n\techo inner\n}\n"
         "w () {\n\techo w\n}\n",
         "+(anon):0> echo traced anonymous function\n+f:0> echo traced named function\n"
         "+-T:0> echo literally -T\n+(anon):0> echo anon after --\n");
}

// The body of `name() cmd` is the one command (zsh's par_simple calls
// par_cmd): a `&&`, `||` or `|` after it is the definition's, and a `!`
// or `coproc` there is an error.
TEST(GrammarXtraceM20m, ShortFunctionBodyIsOneCommand) {
  expect("eval 'zq_f() echo f &&; echo -; zq_f'\n"
         "zq_g() echo g && echo after; zq_g\nzq_i() echo i | cat; zq_i\n"
         "functions zq_g\n() echo x | tr x y\nzq_m() { echo m } && echo mm; zq_m\n",
         "\nf\nafter\ng\nzq_g () {\n\techo g\n}\ny\nmm\nm\n",
         "jfsh:3: command not found: zq_i\n");
  Shell sh;
  EXPECT_EQ(sh.run("() ! { echo a }").rc, 1);
  EXPECT_EQ(sh.run("() coproc { echo a }").rc, 1);
}

// A `$(…)` the lexer read whole but that doesn't parse when run is zsh's
// parse error in command substitution: the command line ends, status 1.
TEST(GrammarXtraceM20m, CommandSubstitutionParsedWhenRun) {
  expect("eval 'echo a; echo $(if); echo b'; echo st=$?\nx=$(echo ok); echo $x\n",
         "a\nst=1\nok\n",
         "(eval):1: parse error near `if'\n(eval):1: parse error in command substitution\n");
}

// (z) of `for ((…))` has three parts, the first two each up to a `;`
// outside parentheses (a `$(…)`'s, a `$((…))`'s) and not after a
// backslash; `[[ a == $(…) ]]` whose `$(…)` doesn't parse wants a
// condition of `a` (zsh's par_cond_2), but `"$(…)"` is unmatched.
TEST(GrammarXtraceM20m, ForPartsAndConditionErrors) {
  Shell sh;
  EXPECT_EQ(sh.run("print -rl -- ${(z):-'for ((i=$(echo 1;echo 2); i<3; i++)) echo'}").out,
            "for\n((\ni=$(echo 1;echo 2);\ni<3;\ni++\n))\necho\n");
  EXPECT_EQ(sh.run("print -rl -- ${(z):-'for (($((1;2)); a=\";\"; (1;2); b )) :'}").out,
            "for\n((\n$((1;2));\na=\";\n\"; (1;2); b \n))\n:\n");
  EXPECT_EQ(sh.run("print -rl -- ${(z):-'for (( a=\\;; c; b )) :'}").out,
            "for\n((\na=\\;;\nc;\nb \n))\n:\n");
  expect("eval '[[ a == $(echo a # ) ]]'; echo st=$?\n"
         "eval '[[ a = $(|||) ]]'; echo st=$?\n"
         "eval '[[ a -eq $(echo a # ) ]]'; echo st=$?\n"
         "eval '[[ a < $(echo a # ) ]]'; echo st=$?\n"
         "eval '[[ -n $(|||) ]]'; echo st=$?\n"
         "eval '[[ a == \"$(|||)\" ]]'; echo st=$?\n",
         "st=1\nst=1\nst=1\nst=1\nst=1\nst=1\n",
         "(eval):1: parse error: condition expected: a\n"
         "(eval):1: parse error near `||'\n(eval):1: parse error: condition expected: a\n"
         "(eval):1: parse error: condition expected: a\n"
         "(eval):1: parse error near `$(echo a # ) ]]'\n"
         "(eval):1: parse error near `||'\n(eval):1: parse error near `$(|||) ]]'\n"
         "(eval):1: parse error near `||'\n(eval):1: unmatched \"\n");
}

// A file autoloaded as just `function -T name { … }` is the body alone
// (zsh's stripkshdef), so the function isn't traced.
TEST(GrammarXtraceM20m, AutoloadedFunctionDashTIsNotTraced) {
  TempDir t;
  t.file("zq_tg", "function -T zq_tg { echo tg-body }\n", test::sf::perms::owner_all);
  expect("fpath=(" + t.path.string() + "); autoload zq_tg; zq_tg; zq_tg; functions zq_tg\n",
         "tg-body\ntg-body\nzq_tg () {\n\techo tg-body\n}\n");
}

// An error that stops the EXIT trap (`$(if)`, `$((1/0))`) makes a -c
// string or a subshell that ran off its end exit 1 (zsh's errflag, still
// set as it leaves); after `exit 3`, 3.  A script or stdin leaves through
// zexit with its status from before the trap.  A function's EXIT trap that
// errs makes the function's status 1.
TEST(GrammarXtraceM20m, ErrorInTheExitTrap) {
  TempDir t;
  str trap = "trap \"echo \\$((1/0))\" EXIT\necho body\n";
  auto file = t.file("zq_s", trap, test::sf::perms::owner_all);
  str jfsh = str(JFSH_BINARY) + " --norouter -f ";
  expect(jfsh + "-c 'trap \"echo \\$(if)\" EXIT; echo body' 2>/dev/null; echo $?\n"
             + jfsh + "-c 'trap \"echo \\$((1/0))\" EXIT' 2>/dev/null; echo $?\n"
             + jfsh + "-c 'trap \"echo \\$(if)\" EXIT; exit 3' 2>/dev/null; echo $?\n"
             + jfsh + "-c 'trap false EXIT' 2>/dev/null; echo $?\n"
             + jfsh + "-c '(trap \"echo \\$((1/0))\" EXIT; true); echo sub $?' 2>/dev/null\n"
             + jfsh + file.string() + " 2>/dev/null; echo $?\n"
             + jfsh + "-s <" + file.string() + " 2>/dev/null; echo $?\n"
             // -t (SINGLE_COMMAND): zsh's loop runs the trap and realexit.
             + "print -rl -- 'trap \"echo \\$((1/0))\" EXIT; true' 'echo no' | "
             + jfsh + "-t 2>/dev/null; echo $?\n"
             + "print -rl -- 'trap \"echo \\$((1/0))\" EXIT; exit 5' 'echo no' | "
             + jfsh + "-t 2>/dev/null; echo $?\n",
         "body\n1\n1\n3\n0\nsub 1\nbody\n0\nbody\n0\n1\n5\n");
  expect("f() { trap \"echo \\$((1/0))\" EXIT; return 3; }; f; echo $?\n"
         "g() { trap \"echo \\$(if)\" EXIT; }; g && echo and; echo after\n"
         "h() { trap false EXIT; return 3; }; h; echo $?\n",
         "1\nafter\n3\n",
         "jfsh:1: division by zero\njfsh:2: parse error near `if'\n"
         "jfsh:2: parse error in command substitution\n");
}

// xtrace shows each value a for loop's variables take, `name=value`
// unquoted (zsh's execfor).
TEST(GrammarXtraceM20m, XtraceOfForVariables) {
  expect("PS4='+ '; set -x\nfor i j in 1 'a b' 3; do :; done\nforeach m (x) : ; end\nset +x\n",
         "", "+ i=1\n+ j=a b\n+ :\n+ i=3\n+ j=\n+ :\n+ m=x\n+ :\n+ set +x\n");
}

}  // namespace
}  // namespace jfsh
