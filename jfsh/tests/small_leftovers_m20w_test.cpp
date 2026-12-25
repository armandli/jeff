// M20 phase 20w: a second sweep of small differences from zsh 5.9 the
// earlier M20 phases left (TODO.md's Left lists): xtrace and the status of
// `case` after an error, a case pattern `\<tab>`, AUTO_CD, ERR_EXIT after
// an error that ends the line (and zsh's this_noerrexit), `read -t`'s
// arithmetic, a glob qualifier after a process substitution, the current
// job in a subshell and (z) of `{fd}>x`.  Expected values from zsh 5.9
// (`zsh -f -c`, `zsh -f -i` reading standard input).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(Shell& sh, strv script, strv out, strv err = {}) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// Every `from` in `s` replaced by `to`.
str replace_all(str s, strv from, strv to) {
  for (s::size_t at = 0; (at = s.find(from, at)) != str::npos; at += to.size())
    s.replace(at, from.size(), to);
  return s;
}

// The jfsh binary run on `script` in a new directory, T in the output (its
// real path, also $HOME), stderr with stdout and the status after: with
// `interactive` as `jfsh -f -i` reading the script from standard input,
// $PS1 and $PS2 empty, else as `jfsh -f -c`.
str run_binary(strv script, bool interactive) {
  TempDir dir;
  test::InDir in{dir.path};
  str t = test::sf::canonical(dir.path).string();
  Shell sh;
  sh.params.assign("T", t, PM_SCALAR);
  str cmd = "cd $T; env -i PATH=/usr/bin:/bin PS1= PS2= HOME=$T " + str(JFSH_BINARY)
          + " --norouter -f ";
  if (interactive) cmd += "-i 2>&1 <<'EOF'\n" + str(script) + "EOF\n";
  else cmd += "-c '" + str(script) + "' 2>&1\n";
  auto r = sh.run(cmd + "print \"[st=$?]\"");
  return replace_all(replace_all(r.out, t, "T"), JFSH_BINARY, "jfsh");
}

// After a bad pattern or an error in a pattern's expansion zsh's execcase
// goes on under errflag: the arm's later alternatives and the later arms
// are traced as written (what a failed substitution left of one: the text
// before it), nothing is expanded, and an arm matches only as plain text;
// no body runs.
TEST(SmallLeftoversM20w, CaseTraceGoesOnAfterAnError) {
  // (A shell each: the trace stays on.)
  auto traced = [](strv script, strv err) {
    Shell sh;
    expect(sh, script, "", err);
  };
  traced("set -x\n"
         "case a in ([|b) :;; (b) :;; (c|d) :;; (a) echo A;; (e) :;; esac",
         "+jfsh:2> case a ([|bjfsh:2: bad pattern: [|b\n)\n"
         "+jfsh:2> case a (b)\n"
         "+jfsh:2> case a (c|d)\n"
         "+jfsh:2> case a (a)\n");
  traced("set -x\n"
         "case a in b | [ | \"a b\" | \\* | $y | ${z:-q}) :;; ('x*') ;; ($(echo hi)) ;; "
         "($((1+2))) ;; (a) echo A;; esac",
         "+jfsh:2> case a (b | [jfsh:2: bad pattern: [\n"
         " | \"a\\ b\" | \\\\* | $y | ${z:-q})\n"
         "+jfsh:2> case a ('x\\*')\n"
         "+jfsh:2> case a ($(echo\\ hi))\n"
         "+jfsh:2> case a ($(\\(1+2\\)))\n"
         "+jfsh:2> case a (a)\n");
  traced("set -x\n"
         "x=1\n"
         "case a in (b|x${x:y:z}y|c) :;; (c | $x[ | d) :;; (=nope|b) :;; (\"a\") echo A;; esac",
         "+jfsh:2> x=1 \n"
         "+jfsh:3> case a (jfsh:3: unrecognized modifier `y'\nb|x)\n"
         "+jfsh:3> case a (c|$x[|d)\n"
         "+jfsh:3> case a (=nope|b)\n"
         "+jfsh:3> case a (\"a\")\n");
}

// The status after such a case: 0 when no arm matched or the one that did
// has no body, else what it was (zsh's execlist doesn't run it).
TEST(SmallLeftoversM20w, CaseStatusAfterAnError) {
  EXPECT_EQ(run_binary("false; case a in ([) ;; (a) print no;; esac\n"
                       "print $?\n"
                       "false; case a in ([) ;; (a) ;; esac\n"
                       "print $?\n"
                       "false; case a in ([) ;; (b) print no;; esac\n"
                       "print $?\n"
                       "set -x; case a in (${x?boom}) ;; (a) ;; (b) ;; esac; set +x\n"
                       "print $?\n",
                       true),
            "jfsh: bad pattern: [\n"
            "1\n"
            "jfsh: bad pattern: [\n"
            "0\n"
            "jfsh: bad pattern: [\n"
            "0\n"
            "+jfsh:7> case a (jfsh: x: boom\n)\n"
            "+jfsh:7> case a (a)\n"
            "+jfsh:8> print 0\n"
            "0\n"
            "[st=0]\n");
}

// zsh's par_case drops the blanks before a `(…)`'s `|` and `)`, quoted or
// not: the `\` left there quotes nothing, so `(\<tab>)` matches the empty
// string.  Not without the parentheses, nor a blank not at the end.
TEST(SmallLeftoversM20w, CasePatternBackslashBlank) {
  Shell sh;
  expect(sh,
         "set -x\n"
         "case '' in (\\\t) echo e1;; esac\n"
         "case '' in (a | \\\t) echo e2;; esac\n"
         "case ' ' in (\\ ) echo no;; (*) echo e3;; esac\n"
         "case x in (x\\ ) echo e4;; esac\n"
         "case 'x ' in x\\ ) echo e5;; esac\n"
         "case '' in ( \\\t | b ) echo e6;; esac",
         "e1\ne2\ne3\ne4\ne5\ne6\n",
         "+jfsh:2> case  ()\n+jfsh:2> echo e1\n"
         "+jfsh:3> case  (a|)\n+jfsh:3> echo e2\n"
         "+jfsh:4> case   ()\n+jfsh:4> case   (*)\n+jfsh:4> echo e3\n"
         "+jfsh:5> case x (x)\n+jfsh:5> echo e4\n"
         "+jfsh:6> case x  (x\\ )\n+jfsh:6> echo e5\n"
         "+jfsh:7> case  (|b)\n+jfsh:7> echo e6\n");
}

// AUTO_CD (zsh's execcmd and cancd): in a shell reading commands from
// standard input a word alone, without redirections, that is no function,
// builtin or command but a directory, from here, through $cdpath or
// CDABLE_VARS, runs `cd -- dir`; one found through $cdpath or CDABLE_VARS
// prints where it went.  Not a word that can be run, nor `./x` through
// $cdpath; not in a -c string.
TEST(SmallLeftoversM20w, AutoCd) {
  EXPECT_EQ(run_binary("mkdir -p ac/sub/inner ac/cdp/target; touch ac/exe; chmod +x ac/exe; "
                       "cd ac\n"
                       "setopt autocd\n"
                       "sub; print -r -- $PWD; cd ..\n"
                       "sub/inner; print -r -- $PWD; ..; ..; print -r -- $PWD\n"
                       "set -x; sub; set +x; cd ..\n"
                       "cdpath=($PWD/cdp); target; print -r -- $PWD; cd ../..\n"
                       "./target; print -r -- $? $PWD\n"
                       "sub >/dev/null; print -r -- $?\n"
                       "exe; print -r -- $? $PWD\n"
                       "setopt cdablevars; v=$PWD/sub/inner; v; print -r -- $PWD; cd ../..\n"
                       "sub(){ echo func }; sub; unfunction sub\n"
                       "unsetopt autocd; sub; print -r -- $? $PWD\n",
                       true),
            "T/ac/sub\n"
            "T/ac/sub/inner\n"
            "T/ac\n"
            "+jfsh:5> cd -- sub\n"
            "+jfsh:5> set +x\n"
            "~/ac/cdp/target\n"
            "T/ac/cdp/target\n"
            "jfsh: no such file or directory: ./target\n"
            "127 T/ac\n"
            "jfsh: command not found: sub\n"
            "127\n"
            "jfsh: command not found: exe\n"
            "127 T/ac\n"
            "~v\n"
            "T/ac/sub/inner\n"
            "func\n"
            "jfsh: command not found: sub\n"
            "127 T/ac\n"
            "[st=0]\n");
  EXPECT_EQ(run_binary("mkdir d; setopt autocd; d; print -r -- $PWD", false),
            "jfsh:1: command not found: d\nT\n[st=0]\n");
  // The builtin runs, not a function named cd; what it was found through
  // reaches only that cd, and $_ is the word typed.  With cd disabled the
  // command `cd` is looked for (one of the test's own: macOS has a
  // /usr/bin/cd, Linux none).
  EXPECT_EQ(run_binary("mkdir -p d e; cdpath=(~/d); mkdir d/x; setopt autocd\n"
                       "cd() { print fn \"$@\" }\n"
                       "d; print -r -- $PWD; x; print -r -- $PWD $_; unfunction cd\n"
                       "cd ~; cd e; print -r -- $PWD\n"
                       "cd ~; mkdir g bin; print '#!/bin/sh\\necho ext cd \"$@\"' > bin/cd\n"
                       "chmod +x bin/cd; path=(~/bin $path); disable cd; g; print -r -- $? $PWD\n"
                       "enable cd\n",
                       true),
            "T/d\nT/d/x x\nT/e\next cd -- g\n0 T\n[st=0]\n");
}

// An error that ends the line in an interactive shell: zsh's execlist
// still looks at the status for ERR_EXIT, but under errflag no ZERR or
// EXIT trap runs, nor zshexit; `!` (whose status isn't inverted then) and
// a `&&` that skips the rest keep it off; past a `||` the next pipeline
// "runs", failing.  Assignments alone after `${x?}` have zsh's errflag, 5,
// as their status.
TEST(SmallLeftoversM20w, ErrExitAfterALineError) {
  EXPECT_EQ(run_binary("trap 'print exit trap' EXIT; zshexit() { print zshexit }\n"
                       "setopt errexit\n"
                       "f() { setopt localoptions noerrexit; echo $((1+)) }; f\n"
                       "print not reached\n",
                       true),
            "f: bad math expression: operand expected at end of string\n[st=1]\n");
  EXPECT_EQ(run_binary("setopt errexit\n"
                       "echo ${x?boom} && true; print reached $?\n"
                       "case a in ([) ;; esac && true; print reached $?\n"
                       "eval '! echo $((1+))'; print reached $?\n"
                       "! echo ${x?boom}; print reached\n"
                       "print $?\n"
                       "x=${y?boom}; print reached $?\n"
                       "print not reached\n",
                       true),
            "jfsh: x: boom\n"
            "jfsh: bad pattern: [\n"
            "jfsh: bad math expression: operand expected at end of string\n"
            "reached 1\n"
            "jfsh: x: boom\n"
            "1\n"
            "jfsh: y: boom\n"
            "[st=5]\n");
  EXPECT_EQ(run_binary("setopt errexit\necho ${x?boom} || true\nprint not reached\n", true),
            "jfsh: x: boom\n[st=1]\n");
  // With an array among the assignments (zsh's execcmd_exec) it is 1.
  EXPECT_EQ(run_binary("a=(\"${y?b}\")\nprint $?\nx=${y?b} a=(1)\nprint $?\n"
                       "{ a=(${y?b}) }\nprint $?\ntrue && a=(${y?b})\nprint $?\n"
                       "x=${y?b} z=1\nprint $?\n",
                       true),
            "jfsh: y: b\n1\njfsh: y: b\n1\njfsh: y: b\n1\njfsh: y: b\n1\njfsh: y: b\n5\n"
            "[st=0]\n");
  EXPECT_EQ(run_binary("trap 'print zerr' ZERR; a=(1); print ${a[1+]}; print $?\n", true),
            "jfsh: bad math expression: operand expected at end of string\n[st=1]\n");
}

// zsh's this_noerrexit: once a compound command (`{ }`, if, a loop, case)
// or a `!` before the last pipeline has run, ZERR and ERR_EXIT stay off
// until the next sublist of the list starts, also after an `eval` or a
// function that ran one last, unless the function returned.
TEST(SmallLeftoversM20w, ThisNoErrexit) {
  EXPECT_EQ(run_binary("setopt errexit; { true } && false; print a; eval \"! true\"; print b; "
                       "f() { ! true }; f; print c; g() { ! true; return 1 }; g; print not",
                       false),
            "a\nb\nc\n[st=1]\n");
  EXPECT_EQ(run_binary("setopt errexit; trap \"print zerr\" ZERR; "
                       "if true; then :; fi && false; print a; false",
                       false),
            "a\nzerr\n[st=1]\n");
  // Not a for or select that returns before its body, as zsh's execfor
  // and execselect do for a list written empty (select also for one that
  // expands to nothing), nor the `{ … }` of a function with redirections;
  // a `{ … }` as a pipeline's last stage is one.
  for (strv loop : {"for x in; do :; done", "select x in $e; do :; done",
                    "f() { select x in; do :; done }; f", "f() { true } >/dev/null; f",
                    "trap \"{ : }\" DEBUG; f() { true } >/dev/null; f",
                    "g() { : }; trap g DEBUG; f() { true } >/dev/null; f"})
    EXPECT_EQ(run_binary("setopt errexit; " + str(loop) + " && false; print top", false),
              "[st=1]\n")
        << loop;
  EXPECT_EQ(run_binary("setopt errexit; for x in $e; do :; done && false; "
                       "true | { true } && false; print top",
                       false),
            "top\n[st=0]\n");
}

// read -t's number is an arithmetic expression (zsh's matheval), whose
// error ends the line; -k's is a number (`number expected after -k`).  As
// zsh's execbuiltin reads them, the number is the rest of the word, or the
// next word, when that starts with a digit.
TEST(SmallLeftoversM20w, ReadTimeoutIsArithmetic) {
  EXPECT_EQ(run_binary("read -t \"1 @\" x </dev/null; print not", false),
            "jfsh:1: bad math expression: illegal character: @\n[st=1]\n");
  EXPECT_EQ(run_binary("read -t 1+1 x </dev/null; print $?; read -t \"0+.1\" x </dev/null; "
                       "print $?; read -t .1 x </dev/null",
                       false),
            "1\n1\njfsh:1: not an identifier: .1\n[st=1]\n");
  EXPECT_EQ(run_binary("read -k \"1 @\" x; print $?; read -t1x x; print not", false),
            "jfsh:read:1: number expected after -k: 1 @\n1\n"
            "jfsh:1: bad math expression: operator expected at `x'\n[st=1]\n");
  // (A `-` and a digit is no option; -k's number is zsh's zstrtol's.)
  EXPECT_EQ(run_binary("read -t -1 x", false), "jfsh:1: not an identifier: -1\n[st=1]\n");
  // (What it then reads zsh doesn't say: it runs out of memory.)
  EXPECT_TRUE(run_binary("read -k 99999999999999999999 -u 0 x </dev/null", false)
                  .starts_with("jfsh:1: number truncated after 19 digits: 99999999999999999999\n"));
}

// A glob qualifier right after `=(…)` or `<(…)` is part of the word
// (as zsh's lexer reads it), applied to the file's name.
TEST(SmallLeftoversM20w, GlobQualifierAfterProcessSubstitution) {
  EXPECT_EQ(run_binary("x=(=(print hi)(:t)); print ${#x} ${x[1]:0:3}; "
                       "cat =(print hi)(:a) <(print ho)(N); print =(:)(.:h)",
                       false),
            "1 zsh\nhi\nho\n/tmp\n[st=0]\n");
  Shell sh;
  expect(sh, "f() { print =(echo hi)(:t) <(echo)(:t) }; functions f",
         "f () {\n\tprint =(echo hi)(:t) <(echo)(:t)\n}\n");
  // Where none can be used, the message names the word from it on.
  expect(sh, "[[ -f =(echo hi)(:a) ]]; [[ -f \"x\"<(echo)y<(echo)z ]]", "",
         "jfsh:1: process substitution =(echo hi)(:a) cannot be used here\n");
  expect(sh, "[[ -f \"x\"<(echo)y<(echo)z ]]", "",
         "jfsh:1: process substitution <(echo)y<(echo)z cannot be used here\n");
}

// The jobs of a subshell (zsh's clearjobtab): job 1 is the subshell's own,
// also in a `( … ) &` or `{ … } &`, with no line but its directory for
// `jobs -d` until a `wait` deletes it; a background job marks the current
// one in a `( … )` the shell became as its last command (zsh's ESUB_FAKE),
// not in a forked one.
TEST(SmallLeftoversM20w, JobsInASubshell) {
  EXPECT_EQ(run_binary("( sleep 0.1 & jobs; wait %%; print w=$? )", false),
            "[2]  + running    sleep 0.1\nw=0\n[st=0]\n");
  EXPECT_EQ(run_binary("true; ( sleep 0.1 & sleep 0.1 & jobs -d; wait %-; print w=$?; "
                       "wait %+; print w=$? )",
                       false),
            "(pwd : ~)\n[2]  - running    sleep 0.1\n(pwd : ~)\n"
            "[3]  + running    sleep 0.1\n(pwd : ~)\nw=0\nw=0\n[st=0]\n");
  // (One the shell becomes inside a forked subshell is in a subshell.)
  EXPECT_EQ(run_binary("( true; ( sleep 0.1 & jobs; wait ) ); true", false),
            "[2]    running    sleep 0.1\n[st=0]\n");
  EXPECT_EQ(run_binary("( sleep 0.1 & jobs; ) & wait; { sleep 0.1 & jobs; } & wait", false),
            "[2]    running    sleep 0.1\n[2]    running    sleep 0.1\n[st=0]\n");
  EXPECT_EQ(run_binary("(sleep 0.1 & jobs -d; wait); (jobs -d %1); (sleep 0.1 & wait; jobs -d); "
                       "(cd /tmp; jobs -d)",
                       false),
            "(pwd : ~)\n[2]    running    sleep 0.1\n(pwd : ~)\n(pwd : ~)\n(pwd : ~)\n"
            "[st=0]\n");
  // Once `wait` has deleted it, the next job is 1.  A spec without `%` is
  // a command's name.
  EXPECT_EQ(run_binary("(wait; sleep 0.1 & jobs; wait); (jobs -d 1; print $?); "
                       "sleep 0.1 & jobs 1; jobs sl; wait",
                       false),
            "[1]    running    sleep 0.1\njfsh:jobs:1: job not found: 1\n127\n"
            "jfsh:jobs:1: job not found: 1\n[1]  + running    sleep 0.1\n[st=0]\n");
}

// (z) gives `{fd}` and the redirection operator as two words, as zsh's
// lexer does (its parser makes the pair); in command position the `{` is
// one of its own.
TEST(SmallLeftoversM20w, ZSplitOfAnFdRedirection) {
  Shell sh;
  expect(sh,
         "print -rl -- ${(z):-'{fd}>x'} - ${(z):-'echo {fd}>>x {a} >&- {b}<(c)'} - "
         "${(z):-'{a b}'}",
         "{\nfd\n}\n>\nx\n-\necho\n{fd}\n>>\nx\n{a}\n>&\n-\n{b}<(c)\n-\n{\na\nb\n}\n");
  // A `}` that ends a word is a token of its own, but not before a process
  // substitution, which goes on the word.
  expect(sh, "print -rl -- ${(z):-'{a}>(b)'} - ${(z):-'echo a}<(b) c}'}",
         "{\na}>(b)\n-\necho\na}<(b)\nc\n}\n");
}

}  // namespace
}  // namespace jfsh
