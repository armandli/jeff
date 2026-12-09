// M20 phase 20i: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in C04funcdef, checked against zsh 5.9 (`zsh -f`):
// command_not_found_handler, the arguments of `() …` after a body that
// ends out of command position (a process substitution, a glob group),
// `}` as a word under IGNORE_BRACES and IGNORE_CLOSE_BRACES, the token a
// parse error names cut at 20 bytes, an autoload read under its sticky
// emulation, the file a zsh-style autoload's first run is from (whence
// -v, %x, %I), autoload with a named directory (-d, -r, -R, -X) and the
// FUNCNEST error named by the function.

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

// The script run with $D a scratch directory.
void expect_in_dir(strv script, strv out, strv err = "", int rc = 0) {
  TempDir dir;
  expect("D=" + dir.path.string() + "\n" + str(script), out, err, rc);
}

// ---- command_not_found_handler -------------------------------------------

// Run in the child for a command not found (a name without a slash), with
// the command line as its arguments; its status (or exit) is the
// command's, and what it sets stays there (zsh's commandnotfound).
TEST(FuncdefM20i, CommandNotFoundHandler) {
  expect("command_not_found_handler() { print \"handled $1 ($#): ${argv[2,-1]}\"; x=2; "
         "return 42 }\n"
         "x=1\n"
         "NoSuchCommandM20i a \"b c\"\n"
         "echo $? $x\n"
         "command_not_found_handler() { exit 7 }\n"
         "NoSuchCommandM20i; echo $?\n"
         "/no/such/m20i; echo $?\n"
         "unfunction command_not_found_handler\n"
         "NoSuchCommandM20i\n"
         "echo $?\n",
         "handled NoSuchCommandM20i (3): a b c\n42 1\n7\n127\n127\n",
         "jfsh:7: no such file or directory: /no/such/m20i\n"
         "jfsh:9: command not found: NoSuchCommandM20i\n");
}

// Its $0 is the command (FUNCTION_ARGZERO takes commandnotfound's first
// argument), its $funcstack its own name.  `command -p` and `exec` run it
// too (zsh's execute()): `exec` in the shell, which exits with its status
// and no EXIT trap (`exec command -p` too); `command -p` says it found
// nothing after the redirections.
TEST(FuncdefM20i, CommandNotFoundHandlerAfterCommandAndExec) {
  expect("command_not_found_handler() { echo \"H $0 $* $funcstack\"; return 5 }\n"
         "NoSuchCommandM20i 1 2\n"
         "command -p NoSuchCommandM20i x; echo $?\n"
         "(exec NoSuchCommandM20i y); echo $?\n"
         "(trap 'echo T' EXIT; exec NoSuchCommandM20i z); echo $?\n"
         "(exec command -p NoSuchCommandM20i w); echo $?\n"
         "unfunction command_not_found_handler\n"
         "command -p NoSuchCommandM20i 2>/dev/null; echo $?\n",
         "H NoSuchCommandM20i NoSuchCommandM20i 1 2 command_not_found_handler\n"
         "H NoSuchCommandM20i NoSuchCommandM20i x command_not_found_handler\n5\n"
         "H NoSuchCommandM20i NoSuchCommandM20i y command_not_found_handler\n5\n"
         "H NoSuchCommandM20i NoSuchCommandM20i z command_not_found_handler\n5\n"
         "H NoSuchCommandM20i NoSuchCommandM20i w command_not_found_handler\n5\n127\n");
}

// ---- the arguments of `() …` ------------------------------------------------

// After a body zsh's parser leaves out of command position (a subshell or
// group, a loop's end, an `if`'s `fi`) `(` starts a word; a process
// substitution is an argument after any body.  Not after `esac`, `]]`,
// `))` or a timed pipeline, nor after a compound that isn't a body.
TEST(FuncdefM20i, AnonymousFunctionArguments) {
  expect_in_dir("(cd $D; touch yes no\n"
                "() (cat $1 $2) <(print process expanded) =(print expanded to file)\n"
                "() { echo $1 } (y|z)*\n"
                "() { echo $* } some (y|z)*\n"
                "() if true; then echo $1; fi (y|z)*\n"
                "() for i in 1; do echo $1; done (y|z)*\n"
                "() case a in (a) cat $1;; esac <(echo case)\n"
                "() (cat $1) >out <(echo zz); cat out\n"
                "eval '() case a in (a) :;; esac (y|z)*'\n"
                "eval '(echo a) <(echo b)'\n"
                "eval '() time (echo $1) (y|z)*'\n"
                ")\n",
                "process expanded\nexpanded to file\nyes\nsome yes\nyes\nyes\ncase\nzz\n",
                "(eval):1: parse error near `('\n"
                "(eval):1: parse error near `<(echo b)'\n"
                "(eval):1: parse error near `('\n",
                1);
}

// ---- IGNORE_BRACES, IGNORE_CLOSE_BRACES ------------------------------------

// `}` is reserved only in command position then: an argument, a `for`
// word, an argument of `() …`, a redirection's target, a word in `[[ ]]`
// (zsh's exalias).  `}(…)` is one word, as zsh's lexer reads it.
TEST(FuncdefM20i, CloseBraceAsWord) {
  expect("setopt ignoreclosebraces\n"
         "eval 'echo x }'\n"
         "eval 'for i in a }; do echo $i; done'\n"
         "eval '{ echo a }'\n"
         "eval '{ echo b; }'\n"
         "unsetopt ignoreclosebraces; setopt ignorebraces\n"
         "eval 'echo {a,b} }'\n"
         "eval '() { echo $1 } x'\n",
         "x }\na\n}\nb\n{a,b} }\n",
         "(eval):1: parse error near `}'\n"
         "(eval):1: parse error near `x'\n",
         1);
  expect_in_dir("(cd $D\n"
                "setopt ignoreclosebraces\n"
                "eval 'echo a >}; cat }'\n"
                "eval '[[ } == } ]] && echo ok'\n"
                "eval '() { echo $1 }(y|z)*'\n"
                "eval '{ echo a; }(x)'\n"
                "x=}(a); echo $x; echo x}(N) y; x=(a}(N)); echo $#x\n"
                ")\n",
                "a\nok\n}(a)\ny\n0\n",
                "(eval):1: parse error near `}(y|z)*'\n"
                "(eval):1: parse error near `}(x)'\n");
}

// The token a parse error names is cut at a newline and after 20 bytes
// (zsh's yyerror).
TEST(FuncdefM20i, ParseErrorTokenCut) {
  expect("eval \"{ echo a; } 'a long string of words here'\"\n"
         "eval \"{ echo a; } 'exactly 20 chars ab'\"\n"
         "eval \"{ echo a; } 'exactly 19 chars a'\"\n"
         "eval $'{ echo a; } \"a\\nb\"'\n"
         "eval 'f() { echo a; }() ; f'\n"
         "eval '{ echo a; }()'\n",
         "",
         "(eval):1: parse error near `'a long string of wo...'\n"
         "(eval):1: parse error near `'exactly 20 chars ab...'\n"
         "(eval):1: parse error near `'exactly 19 chars a'...'\n"
         "(eval):2: parse error near `\"a'\n"
         "(eval):1: parse error near `()'\n"
         "(eval):1: parse error near `()'\n",
         1);
}

// ---- autoload ---------------------------------------------------------------

// The file is parsed with the options of the call: under the sticky
// emulation it was marked in (zsh's loadautofn runs inside doshfunc).
TEST(FuncdefM20i, AutoloadParsedInStickyEmulation) {
  expect_in_dir("(cd $D\n"
                "setopt ignorebraces\n"
                "fpath=(.)\n"
                "print \"{ echo OK }\\n[[ -o ignorebraces ]] || print 'ignorebraces is off'\" "
                ">emufunctest\n"
                "(autoload -z emufunctest; emufunctest) 2>&1\n"
                "emulate zsh -c 'autoload -Uz emufunctest'\n"
                "emufunctest\n"
                "[[ -o ignorebraces ]] && print 'ignorebraces is still on here'\n"
                ")\n",
                "emufunctest:3: parse error near `\\n'\nOK\nignorebraces is off\n"
                "ignorebraces is still on here\n");
}

// A zsh-style autoload's first run is read as from its file, its
// directory made absolute: functions it defines are from there.  %x and
// %I in a function or an eval are the file it is from and the line there:
// an anonymous function's or a ksh-style autoload's is the file being
// read; one defined in an eval counts from the eval's line.
TEST(FuncdefM20i, AutoloadFileNames) {
  expect_in_dir("(cd $D; mkdir fp\n"
                "printf '%s\\n' '' 'print -P \"%1x:%I %N\"' "
                "'g() { print -P \"g %1x:%I\"; }; g' > fp/li\n"
                "printf '%s\\n' 'oops(){}' 'ninjas-earring(){}' 'oops \"$@\"' >oops\n"
                "fpath=(. fp)\n"
                "autoload oops li\n"
                "oops\n"
                "whence -v oops ninjas-earring | sed \"s|${PWD:A}|PWD|\"\n"
                "li; li; g\n"
                "functions -c li cp; cp\n"
                "f() { print -P \"f %1x:%I\"\n"
                "  eval 'print -P \"e %1x:%I\"' }\n"
                "f\n"
                "printf '%s\\n' 'ks() { print -P \"ks %x:%I\"; }' "
                "'print -r -- \"kbody [${(%):-%x}] $funcsourcetrace\"' >fp/ks\n"
                "autoload -k ks; ks\n"
                ")\n"
                "() { print -P \"anon %x:%I\" }\n"
                "h() {\n"
                "  () { print -P \"anon-in-h %x:%I\" }\n"
                "}\n"
                "h\n"
                "eval '\n"
                "e() { print -P \"e %x:%I\" }\n"
                "() { print -P \"ae %x:%I\" }'\n"
                "e\n",
                "oops is a shell function from PWD/oops\n"
                "ninjas-earring is a shell function from PWD/oops\n"
                "li:2 li\ng li:3\nli:2 li\ng jfsh:3\ng jfsh:3\nli:2 cp\ng jfsh:3\n"
                "f jfsh:11\ne jfsh:13\nkbody [] :0\nks jfsh:0\n"
                "anon jfsh:17\nanon-in-h jfsh:19\nae jfsh:25\ne jfsh:24\n");
}

// `autoload /dir/name` and `autoload -X /dir` load only from there, but
// with -d; -r and -R look the file up at once (-R failing when it isn't
// found), and whence -v names the file then; any other word with a slash
// is a function's name.
TEST(FuncdefM20i, AutoloadNamedDirectories) {
  expect_in_dir("(cd $D; mkdir extra rel\n"
                "print 'print \"loaded by explicit path.\"' >extra/spec\n"
                "print 'print \"loaded by default path.\"' >def\n"
                "print 'print \"loaded as rel/x.\"' >rel/x\n"
                "fpath=(.)\n"
                "(autoload -Uz $PWD/extra/def; def); echo $?\n"
                "(autoload -dUz $PWD/extra/def; def); echo $?\n"
                "(cd extra; autoload -r spec; cd ..; spec; "
                "whence -v spec | sed \"s|${PWD:A}|PWD|\")\n"
                "(cd extra; autoload -r def; cd ..; def)\n"
                "(cd extra; autoload -R def; echo not reached); echo $?\n"
                "(def() { autoload -XUz $PWD/extra; }; def); echo $?\n"
                "(def() { autoload -dXUz $PWD/extra; }; def); echo $?\n"
                "(autoload rel/x; whence -w rel/x; rel/x); echo $?\n"
                "autoload /nonexist/m20i; whence -v m20i\n"
                "(fpath=($PWD); autoload -r def; whence -v def | sed \"s|$PWD|PWD|\")\n"
                ")\n",
                "1\nloaded by default path.\n0\nloaded by explicit path.\n"
                "spec is a shell function from PWD/extra/spec\nloaded by default path.\n"
                "1\n1\nloaded by default path.\n0\nrel/x: function\nloaded as rel/x.\n0\n"
                "m20i is an autoload shell function from /nonexist/m20i\n"
                "def is an autoload shell function from PWD/def\n",
                "jfsh:7: def: function definition file not found\n"
                "jfsh:11: def: function definition file not found\n"
                "(eval):1: def: function definition file not found\n");
}

// ---- FUNCNEST ----------------------------------------------------------------

// Named by the function, at the caller's line (doshfunc has set
// scriptname), but for an autoload still to be loaded, whose scriptname
// is still the caller's (only its $0 is the function's).
TEST(FuncdefM20i, FuncnestErrorNamedByFunction) {
  expect("FUNCNEST=0\n"
         "fn() { true; }\n"
         "(fn); echo $?\n"
         "(FUNCNEST=2; r() { r }; r); echo $?\n",
         "1\n1\n",
         "fn:3: maximum nested function level reached; increase FUNCNEST?\n"
         "r: maximum nested function level reached; increase FUNCNEST?\n");
  expect_in_dir("(cd $D; mkdir fp\n"
                "print 'print -P \"body %N\"' >fp/al\n"
                "print 'ks() { print -P \"ks %N\"; }' >fp/ks\n"
                "fpath=($PWD/fp)\n"
                "autoload al; autoload -k ks\n"
                "ks\n"
                "(FUNCNEST=0; al); echo $?\n"
                "(FUNCNEST=1; x() { al }; x); echo $?\n"
                "(FUNCNEST=0; ks); echo $?\n"
                ")\n",
                "ks ks\n1\n1\n1\n",
                "jfsh:8: maximum nested function level reached; increase FUNCNEST?\n"
                "x: maximum nested function level reached; increase FUNCNEST?\n"
                "ks:10: maximum nested function level reached; increase FUNCNEST?\n");
}

}  // namespace
}  // namespace jfsh
