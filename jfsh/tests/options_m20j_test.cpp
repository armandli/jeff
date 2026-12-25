// M20 phase 20j: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in E01options, checked against zsh 5.9 (`zsh -f`): BRACE_CCL
// with NUL, `${$…}` and `${+…}` that are bad substitutions, NO_EXEC
// expanding a simple command's words, KSH_TYPESET for builtins and
// MAGIC_EQUAL_SUBST, PATH_DIRS, PRINT_EXIT_VALUE, RESTRICTED,
// WARN_CREATE_GLOBAL, WARN_NESTED_VAR and `functions -W`, LOCAL_LOOPS, the
// `rm *` query (RM_STAR_SILENT) and $REPLY from zpty a scalar.

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include <pty_rig.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Pty;
using test::Shell;
using test::TempDir;
namespace sf = s::filesystem;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// The script run in a scratch directory (in a subshell: the fixture
// doesn't put the directory back).
void expect_in_dir(strv script, strv out, strv err = "", int rc = 0) {
  TempDir dir;
  expect("(cd " + dir.path.string() + "\n" + str(script) + "\n)", out, err, rc);
}

// ---- BRACE_CCL ---------------------------------------------------------------

// A set's characters start from NUL (zsh's xpandbraces walks all 256).
TEST(OptionsM20j, BraceCclFromNul) {
  expect("setopt braceccl\n"
         "for c in {$'\\0'-$'\\3'}; do print -n \"$(( #c )) \"; done; print\n"
         "x=({$'\\0'ab}); print ${#x} $(( #x[1] ))\n",
         "0 1 2 3 \n3 0\n");
}

// ---- Bad substitutions ---------------------------------------------------------

// Only `${`, `$(` and `$((` nest: `${$x}` is $$ followed by `x`, a bad
// substitution, and `${$-x}`, `${$#}`, `${$=x}` are $$ with an operator
// (zsh's paramsubst).  `${+…}` takes a name or a number, or under (P) a
// nested substitution.
TEST(OptionsM20j, DollarAfterBraceIsThePid) {
  expect("p=$$; x=abc; set -- q\n"
         "[[ ${$-x} == $p && ${$:-x} == $p && ${$#} == $p && ${$?} == $p && ${$=x} == $p ]]"
         " && print ok\n"
         "(( ${#$} == ${#p} )) && print ${+x} ${+0} ${+nosuch} ${(P)+${:-x}}\n"
         "for w in '${$x}' '${$1}' '${$*}' '${$$}' '${(e)$x}' '${=$x}' '${+$}' '${+:-x}'"
         " '${+${x}}' '${+}' '\"${$x}\"'; do\n"
         "  (eval \": $w\")\n"
         "done\n",
         "ok\n1 1 0 1\n",
         "(eval):1: bad substitution\n(eval):1: bad substitution\n(eval):1: bad substitution\n"
         "(eval):1: bad substitution\n(eval):1: bad substitution\n(eval):1: bad substitution\n"
         "(eval):1: bad substitution\n(eval):1: bad substitution\n(eval):1: bad substitution\n"
         "(eval):1: bad substitution\n(eval):1: bad substitution\n", 1);
}

// ---- NO_EXEC -------------------------------------------------------------------

// A simple command's words and redirections are still expanded, without
// arithmetic, assignments, `${x?}` errors or globbing (zsh's
// execcmd_exec): an error there is found.  Assignments alone and compound
// commands aren't looked at; $? stays but for a command substitution's.
TEST(OptionsM20j, NoExecExpandsTheWords) {
  expect("(setopt noexec\n"
         ": ${(el.20..X.)$bar}  Rule 11 failure case)\n"
         "print $?\n"
         "(setopt noexec; : $(( 1/0 )) *.nomatch(N) ${y=set} =nosuchcmd_m20j)\n"
         "print $?\n"
         "(setopt noexec; false; x=${$y} && : > ${$y})\n"
         "print $?\n"
         "(setopt noexec; ls -d ${$y}; print ${$y})\n"
         "print $?\n"
         "(setopt noexec; : $(exit 3); : x)\n"
         "print $?\n"
         "(setopt noexec; ! : && : ${$y}; if :; then : ${$y}; fi; for i in ${$y}; do :; done)\n"
         "print $?\n"
         "(setopt noexec; typeset -A h; : ${h[a.b]} ${h[foo:bar]} ${h[/p/x]} ${h[a b]} ${a[1+]}"
         " ${a[(r)x]} $h[x])\n"
         "print $?\n"
         "(setopt noexec; cat <<E\n${$x}\nE\ncat <<<${$x}; time echo ${$x})\n"
         "print $?\n"
         "(setopt noexec; { :; } > ${$x})\n"
         "print $?\n"
         "(setopt noexec; if :; then :; fi < ${$x})\n"
         "print $?\n",
         "1\n1\n1\n1\n0\n1\n0\n0\n1\n1\n",
         "jfsh:2: bad substitution\njfsh:4: nosuchcmd_m20j not found\n"
         "jfsh:6: bad substitution\njfsh:8: bad substitution\n"
         "jfsh:21: bad substitution\njfsh:23: bad substitution\n");
}

// ---- KSH_TYPESET, MAGIC_EQUAL_SUBST ------------------------------------------

// A word of typeset as a builtin, or of any command under
// MAGIC_EQUAL_SUBST, past an `=` after its start is one word under
// KSH_TYPESET (zsh's stringsubst with asssub): no splitting, an array
// joined; brace expansion still makes words.
TEST(OptionsM20j, KshTypesetKeepsTheValueOneWord) {
  expect("setopt kshtypeset magicequalsubst\n"
         "a=(1 2); s='p q'\n"
         "print -l x=$a x=$(echo m n) $(echo m n)=$(echo m n) 'a=b'$(echo 1 2) x=${=s} x={a,b}"
         " --\n"
         "unsetopt kshtypeset\n"
         "print -l x=$(echo m n) --\n"
         "(\n"
         "disable -r typeset\n"
         "setopt kshtypeset\n"
         "typeset kt=`echo arg1 arg2`\n"
         "print $kt\n"
         ")\n",
         "x=1 2\nx=m n\nm\nn=m n\na=b1 2\nx=p q\nx=a\nx=b\n--\nx=m\nn\n--\narg1 arg2\n");
}

// ---- PATH_DIRS -----------------------------------------------------------------

// A name with a slash, not starting with `/`, `./` or `../`, is looked
// for along $PATH too (zsh's execute and findcmd); not found, it is a
// command not found, for command_not_found_handler too.
TEST(OptionsM20j, PathDirs) {
  expect_in_dir("mkdir -p top/sub\n"
                "print '#!/bin/sh\\necho top prog' > top/sub/prog\n"
                "chmod +x top/sub/prog\n"
                "setopt pathdirs\n"
                "PATH=$PWD/top:/bin:/usr/bin\n"
                "sub/prog; print $?\n"
                "./sub/prog; print $?\n"
                "[[ $(whence sub/prog) == $PWD/top/sub/prog ]] && print found\n"
                "nosuchd/zz; print $?\n"
                "command_not_found_handler() { print \"cnf $*\"; return 3 }\n"
                "nosuchd/zz a; print $?\n"
                "unsetopt pathdirs\n"
                "sub/prog; print $?",
                "top prog\n0\n127\nfound\n127\ncnf nosuchd/zz a\n3\n127\n",
                "jfsh:8: no such file or directory: ./sub/prog\n"
                "jfsh:10: command not found: nosuchd/zz\n"
                "jfsh:14: no such file or directory: sub/prog\n");
}

// ---- PRINT_EXIT_VALUE ------------------------------------------------------------

// Reading commands from stdin: a builtin's or a function's failure run in
// the shell is told while its redirections last (zsh's execcmd_exec), not
// in a subshell; an anonymous function's too (execfuncdef).  An anonymous
// function whose arguments fail to expand ends the line, as any command.
TEST(OptionsM20j, PrintExitValue) {
  Shell sh;
  sh.opts.set(OPT_SHINSTDIN);
  auto r = sh.run_script("setopt printexitvalue\n"
                         "func() {\n  false\n}\nfunc\n"
                         "() { false; }\n"
                         "true | false\n"
                         "false | true\n"
                         "(false)\n"
                         "false 2>/dev/null\n"
                         "f3() { return 4 }; f3\n"
                         "f4() { false; true }; f4\n"
                         "eval false\n"
                         "() { false } *.nomatch_m20j; print same\n"
                         "print next\n");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh: exit 1\njfsh: exit 1\njfsh: exit 1\njfsh: exit 4\njfsh: exit 1\n"
                   "jfsh: exit 1\njfsh: no matches found: *.nomatch_m20j\n");
  EXPECT_EQ(r.rc, 1);
}

// In an interactive shell an external command's or pipeline's non-zero
// status, or any signal, is reported as the job's status line (zsh's
// printjob); a last stage run in the shell isn't among its processes.
TEST(OptionsM20j, PrintExitValueOfAJob) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("setopt printexitvalue");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("/usr/bin/false");
  EXPECT_TRUE(sh.expect(": exit 1     /usr/bin/false\r\n")) << sh.out;
  sh.line("/usr/bin/false | true");
  EXPECT_TRUE(sh.expect(": exit 1     /usr/bin/false\r\n")) << sh.out;
  sh.line("true | /usr/bin/false");
  EXPECT_TRUE(sh.expect(": done       true | \r\n")) << sh.out;
  EXPECT_TRUE(sh.expect(": exit 1     /usr/bin/false\r\n")) << sh.out;
  sh.line("sh -c 'kill -INT $$'");
  // (The newline ^C is owed comes first, zsh's doputnl.)
  EXPECT_TRUE(sh.expect("\r\n\r\njfsh: interrupt  sh -c 'kill -INT $$'\r\n")) << sh.out;
}

// ---- RESTRICTED ----------------------------------------------------------------

// No cd, no assigning, making local or unsetting the parameters zsh
// restricts, no command named by a path or from `command -p`, no `hash`
// path, no writing redirection, no exec, no turning it off.
TEST(OptionsM20j, Restricted) {
  expect_in_dir("(setopt restricted; cd /)\n"
                "(setopt restricted; PATH=/bin:/usr/bin)\n"
                "(setopt restricted; /bin/ls)\n"
                "(setopt restricted; hash ls=/bin/ls)\n"
                "(setopt restricted; print ha >outputfile; print $?)\n"
                "(setopt restricted; exec ls)\n"
                "(setopt restricted; unsetopt restricted)\n"
                "(setopt restricted; unset PATH)\n"
                "(setopt restricted; f() { local IFS=x; print in }; f)\n"
                "(setopt restricted; typeset -x SHELL)\n"
                "(setopt restricted; (( HISTSIZE = 3 )))\n"
                "(setopt restricted; print -v path x)\n"
                "(setopt restricted; command -p ls; print $?)\n"
                "(setopt restricted; print ok 2>&1 >&2)\n"
                "(setopt restricted; false; typeset -r PATH)\n"
                "print $? $+outputfile",
                "1\n1\nok\n0 0\n",
                "jfsh:cd:2: restricted\njfsh:3: PATH: restricted\njfsh:4: /bin/ls: restricted\n"
                "jfsh:hash:5: restricted: /bin/ls\n"
                "jfsh:6: writing redirection not allowed in restricted mode\n"
                "jfsh:exec:7: ls: restricted\njfsh:unsetopt:8: can't change option: restricted\n"
                "jfsh:unset:9: PATH: restricted\nf:local: IFS: restricted\n"
                "jfsh:typeset:11: SHELL: restricted\njfsh:12: HISTSIZE: restricted\n"
                "jfsh:13: path: restricted\njfsh:14: ls: restricted\n"
                "jfsh:typeset:16: PATH: restricted\n");
}

// ---- WARN_CREATE_GLOBAL, WARN_NESTED_VAR -------------------------------------

// A global made in a function by an assignment, arithmetic, read, a loop
// or ${x:=…} is warned of (zsh's check_warn_pm); not one in front of a
// command, by typeset or in a subshell.
TEST(OptionsM20j, WarnCreateGlobal) {
  expect("fn() {\n"
         "  emulate -L zsh\n"
         "  setopt warncreateglobal\n"
         "  foo1=bar1\n"
         "  unset foo1\n"
         "  foo1=bar2\n"
         "  local foo2=bar3\n"
         "  foo2=bar4\n"
         "  typeset -g foo3\n"
         "  foo3=bar5\n"
         "  foo4=bar7 true\n"
         "  (( foo5=8 ))\n"
         "  integer foo6=9\n"
         "  (( foo6=10 ))\n"
         "  read foo7 <<< x\n"
         "  for foo8 in a; do :; done\n"
         "  : ${foo9:=x} $(( foo10 = 1 ))\n"
         "  foo11=(a)\n"
         "  (foo12=1)\n"
         "}\n"
         "fn\n",
         "",
         "fn:3: scalar parameter foo1 created globally in function fn\n"
         "fn:5: scalar parameter foo1 created globally in function fn\n"
         "fn:11: numeric parameter foo5 created globally in function fn\n"
         "fn:14: scalar parameter foo7 created globally in function fn\n"
         "fn:15: scalar parameter foo8 created globally in function fn\n"
         "fn:16: scalar parameter foo9 created globally in function fn\n"
         "fn:16: numeric parameter foo10 created globally in function fn\n"
         "fn:17: array parameter foo11 created globally in function fn\n");
}

// select's variable and $REPLY (zsh's setsparam).
TEST(OptionsM20j, WarnCreateGlobalSelect) {
  expect("f() {\n  setopt warncreateglobal\n  select foo13 in a; do break; done <<< 1\n}\nf\n",
         "",
         "1) a  \n?# f:2: scalar parameter REPLY created globally in function f\n"
         "f:2: scalar parameter foo13 created globally in function f\n");
}

// A parameter of an enclosing scope set is warned of (not an element of
// an existing array); `functions -W` turns the option on in the function
// alone, not in those it calls but an anonymous one.
TEST(OptionsM20j, WarnNestedVarAndFunctionsW) {
  expect("(\n"
         "  foo1=global1 foo3=global3\n"
         "  integer foo5=5\n"
         "  foo7=(one two)\n"
         "  fn_wnv() {\n"
         "    foo1=bar1\n"
         "    local foo2=bar3\n"
         "    foo2=bar4\n"
         "    foo3=bar6\n"
         "    fn2() { foo3=bar6 }\n"
         "    fn2\n"
         "    (( foo5=8 ))\n"
         "    foo7[3]=three\n"
         "    () { foo1=x }\n"
         "  }\n"
         "  print off >&2; fn_wnv\n"
         "  print on >&2; setopt warnnestedvar; fn_wnv; unsetopt warnnestedvar\n"
         "  print attribute >&2; functions -W fn_wnv; fn_wnv\n"
         "  print again >&2; functions +W fn_wnv; fn_wnv\n"
         "  setopt warnnestedvar\n"
         "  () { local var=(one two); () { var=three; }; () { var=(four) } }\n"
         "  typeset -A h; () { h=(a 1) }\n"
         ")\n",
         "",
         "off\non\n"
         "fn_wnv:1: scalar parameter foo1 set in enclosing scope in function fn_wnv\n"
         "fn_wnv:4: scalar parameter foo3 set in enclosing scope in function fn_wnv\n"
         "fn2: scalar parameter foo3 set in enclosing scope in function fn2\n"
         "fn_wnv:7: numeric parameter foo5 set in enclosing scope in function fn_wnv\n"
         "(anon): scalar parameter foo1 set in enclosing scope in function (anon)\n"
         "attribute\n"
         "fn_wnv:1: scalar parameter foo1 set in enclosing scope in function fn_wnv\n"
         "fn_wnv:4: scalar parameter foo3 set in enclosing scope in function fn_wnv\n"
         "fn_wnv:7: numeric parameter foo5 set in enclosing scope in function fn_wnv\n"
         "(anon): scalar parameter foo1 set in enclosing scope in function (anon)\n"
         "again\n"
         "(anon): scalar parameter var set in enclosing scope in function (anon)\n"
         "(anon): array parameter var set in enclosing scope in function (anon)\n"
         "(anon): array parameter h set in enclosing scope in function (anon)\n");
}

// ---- LOCAL_LOOPS ---------------------------------------------------------------

// Under the caller's LOCAL_LOOPS a `break` or `continue` a function leaves
// ends with it, warned of (zsh's doshfunc); not an eval's.
TEST(OptionsM20j, LocalLoops) {
  expect("() {\n"
         "  emulate -L zsh\n"
         "  setopt localloops\n"
         "  for (( i = 0; i < 3; i++ )); do\n"
         "    () {\n"
         "      setopt nolocalloops\n"
         "      print $i\n"
         "      break\n"
         "    }\n"
         "  done\n"
         "}\n"
         "setopt localloops\n"
         "for i in 1 2; do\n"
         "  f() { continue; print no }\n"
         "  f; print after $i\n"
         "done\n"
         "for i in 1 2; do eval break; print ev $i; done\n"
         "unsetopt localloops\n"
         "for i in 1 2; do () { break }; print not $i; done\n"
         "print end\n",
         "0\n1\n2\nafter 1\nafter 2\nend\n",
         "(anon):4: `break' active at end of function scope\n"
         "(anon):4: `break' active at end of function scope\n"
         "(anon):4: `break' active at end of function scope\n"
         "jfsh:15: `continue' active at end of function scope\n"
         "jfsh:15: `break' active at end of function scope\n"
         "jfsh:15: `continue' active at end of function scope\n"
         "jfsh:15: `break' active at end of function scope\n");
}

// ---- RM_STAR_SILENT --------------------------------------------------------------

// An interactive shell asks before `rm *` and `rm dir/*` (zsh's
// checkrmall), also after precommand modifiers, once the words are
// expanded and before they are globbed; what was typed ahead is dropped
// (getquery's purge) and a key read: no keeps the files, yes runs rm.
TEST(OptionsM20j, RmStarAsks) {
  TempDir dir;
  sf::create_directory(dir.path / "sub");
  for (const char* name : {"a", "b", ".hid", "sub/x", "sub/y"})
    dir.file(name, "", sf::perms::owner_read | sf::perms::owner_write);
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("cd " + dir.path.string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  str all3 = "sure you want to delete all 3 files in " + dir.path.string() + " [yn]? \a";
  sh.line("rm * $(print SUBST >&2)");
  ASSERT_TRUE(sh.expect("SUBST")) << sh.out;
  ASSERT_TRUE(sh.expect(all3)) << sh.out;
  sh.send("n");
  ASSERT_TRUE(sh.expect("n\r\n")) << sh.out;
  for (const char* cmd : {"command rm *", "- rm *"}) {
    sh.line(cmd);
    ASSERT_TRUE(sh.expect(all3)) << cmd << sh.out;
    sh.send("n");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
  }
  EXPECT_TRUE(sf::exists(dir.path / "a"));
  // Every glob waits for the answer (`/nonexist*` matches nothing); not
  // `builtin rm`, no such builtin.
  sh.line("rm /nonexist_m20j* *");
  ASSERT_TRUE(sh.expect(all3)) << sh.out;
  sh.send("n");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_EQ(sh.out.find("no matches found"), str::npos) << sh.out;
  sh.line("builtin rm *");
  ASSERT_TRUE(sh.expect("no such builtin: rm")) << sh.out;
  // The held-back globs go in order: the first that matches nothing is
  // the one told, and the words keep their places.
  sh.line("rm() { print -r -- \"$@\" }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("rm zz_m20j* yy_m20j*");
  ASSERT_TRUE(sh.expect("no matches found: zz_m20j*")) << sh.out;
  sh.line("rm b* a* $(print x)");
  ASSERT_TRUE(sh.expect("b a x\r\n")) << sh.out;
  sh.line("unfunction rm");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  // ^C at the question is a no, nothing echoed and no newline (the next
  // prompt's PROMPT_SP marks the line), the status 1.
  sh.line("rm *");
  ASSERT_TRUE(sh.expect(all3)) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  str after = sh.out.substr(sh.out.rfind(all3) + all3.size());
  EXPECT_FALSE(after.starts_with("\r") or after.starts_with("\n")) << sh.out;
  sh.line("print rc=$?");
  ASSERT_TRUE(sh.expect("rc=1")) << sh.out;
  EXPECT_TRUE(sf::exists(dir.path / "a"));
  // A `y` typed ahead is dropped; the one after the question counts.
  sh.send("rm sub/*\ny");
  ASSERT_TRUE(sh.expect("sure you want to delete all 2 files in " + dir.path.string()
                        + "/sub [yn]? \a"))
      << sh.out;
  sh.pump(Pty::Ms{300});
  EXPECT_TRUE(sf::exists(dir.path / "sub/x"));
  sh.send("y");
  ASSERT_TRUE(sh.expect("y\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_FALSE(sf::exists(dir.path / "sub/x"));
  dir.file("sub/x", "", sf::perms::owner_read | sf::perms::owner_write);
  sh.line("setopt rmstarsilent; rm sub/*; print gone $?");
  EXPECT_TRUE(sh.expect("gone 0")) << sh.out;
  EXPECT_FALSE(sf::exists(dir.path / "sub/x"));
}

// A no ends the whole line, as an interrupt does: neither the rest of a
// list, a loop, a condition nor a function's body runs, though a glob that
// matches nothing after a yes fails just `rm`.
TEST(OptionsM20j, RmStarRefusedEndsTheLine) {
  TempDir dir;
  sf::create_directory(dir.path / "sub");
  for (const char* name : {"a", "b"})
    dir.file(name, "", sf::perms::owner_read | sf::perms::owner_write);
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("cd " + dir.path.string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  for (const char* cmd : {"rm *; print R''AN", "rm * || print R''AN", "rm * && print R''AN",
                          "if rm *; then print R''AN; else print R''AN; fi; print R''AN",
                          "for i in 1 2; do rm *; print R''AN; done",
                          "f() { rm *; print R''AN; }; f; print R''AN", "! rm *; print R''AN"}) {
    sh.line(cmd);
    ASSERT_TRUE(sh.expect(" [yn]? \a")) << cmd << sh.out;
    sh.send("n");
    ASSERT_TRUE(sh.expect("% ")) << cmd << sh.out;
    sh.line("print rc=$?.");
    ASSERT_TRUE(sh.expect("rc=1.")) << cmd << sh.out;
    ASSERT_TRUE(sh.expect("% ")) << cmd << sh.out;
    EXPECT_EQ(sh.out.find("RAN"), str::npos) << cmd << sh.out;
  }
  EXPECT_TRUE(sf::exists(dir.path / "a"));
  sh.line("rm sub/*; print R''AN $?");
  ASSERT_TRUE(sh.expect(" [yn]? \a")) << sh.out;
  sh.send("y");
  ASSERT_TRUE(sh.expect("no matches found: sub/*")) << sh.out;
  EXPECT_TRUE(sh.expect("RAN 1")) << sh.out;
}

// ^C during RM_STAR_WAIT's wait makes the answer a no, whatever it is,
// the status 1 (zsh's errflag once the queued SIGINT runs).  (On its own:
// it may sit through the wait.)
TEST(OptionsM20j, RmStarWaitInterrupted) {
  TempDir dir;
  for (const char* name : {"a", "b"})
    dir.file(name, "", sf::perms::owner_read | sf::perms::owner_write);
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("cd " + dir.path.string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("setopt rmstarwait; rm *");
  ASSERT_TRUE(sh.expect("? (waiting ten seconds)")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect(" [yn]? ", Pty::Ms{15000})) << sh.out;
  sh.send("y");
  ASSERT_TRUE(sh.expect("y\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print rc=$?");
  ASSERT_TRUE(sh.expect("rc=1")) << sh.out;
  EXPECT_TRUE(sf::exists(dir.path / "a"));
}

// A trap for the ^C runs at the question, before the key is read (M20k,
// from 20j's review); with the signal trapped the answer stands.
TEST(OptionsM20j, RmStarWaitTrapRunsAtTheQuestion) {
  TempDir dir;
  for (const char* name : {"a", "b"})
    dir.file(name, "", sf::perms::owner_read | sf::perms::owner_write);
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("cd " + dir.path.string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("trap 'print TRAPPED' INT; setopt rmstarwait; rm *");
  ASSERT_TRUE(sh.expect("? (waiting ten seconds)")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect(" [yn]? \aTRAPPED\r\n", Pty::Ms{15000})) << sh.out;
  sh.send("y");
  ASSERT_TRUE(sh.expect("y\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print rc=$?");
  ASSERT_TRUE(sh.expect("rc=0")) << sh.out;
  EXPECT_FALSE(sf::exists(dir.path / "a"));
}

// Not in a shell that isn't interactive, nor without the `*` token.
TEST(OptionsM20j, RmStarNotAskedOtherwise) {
  expect_in_dir("touch a b; rm *; print $? *(N)\n"
                "touch c; noglob rm '*' 2>/dev/null; print $? *",
                "0\n1 c\n");
}

// zpty puts the master's fd in $REPLY as text (zsh's
// setiparam_no_convert), so reading into $REPLY afterwards works.
TEST(OptionsM20j, ZptyReplyIsAScalar) {
  expect("zmodload zsh/zpty\n"
         "zpty s cat\n"
         "print ${(t)REPLY}\n"
         "zpty -w s hi\n"
         "zpty -r s REPLY\n"
         "print -r -- ${(q+)REPLY}\n"
         "zpty -d s\n",
         "scalar\n$'hi\\C-M\\n'\n");
}

}  // namespace
}  // namespace jfsh
