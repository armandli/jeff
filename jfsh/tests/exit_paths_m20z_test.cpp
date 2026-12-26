// M20 phase 20z: the shell's exit paths, as zsh 5.9's zexit and realexit.
// zexit from inside a function (`${x?}`, a failed index, a hangup) runs the
// EXIT trap in force there and no other; ERR_EXIT (and ERR_RETURN at the
// top), a failed `exec` and -t leave by realexit: no zshexit, logout files
// or history save.  A script whose later line fails to parse keeps the
// status before it when that isn't 0, and `${x?}` in a sourced file ends
// the interactive command line around `.`.  Expected values from zsh 5.9
// (`zsh -f`, its name where jfsh prints its own); what depends on the shell
// exiting runs the binary.

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <pty_rig.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;
namespace sf = s::filesystem;

#ifdef JFSH_BINARY
struct Proc {
  str out;   // stdout
  str err;   // stderr
  int rc;
};

// Runs the jfsh binary with `args` in `dir`, `input` on its stdin, HOME
// the directory and a plain PATH.
Proc run_jfsh(const vec<str>& args, const sf::path& dir, const str& input = {}) {
  TempDir io;
  sf::path in_path = io.path / "in", out_path = io.path / "out", err_path = io.path / "err";
  { s::ofstream{in_path} << input; }
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open(in_path.c_str(), O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int err = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(err, 2);
    if (::chdir(dir.c_str()) != 0) _exit(126);
    vec<str> all{"jfsh", "--norouter", "--no-zsh-compat-rc"};   // (not /etc/zshrc)
    all.insert(all.end(), args.begin(), args.end());
    vec<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    vec<str> envs{"PATH=/usr/bin:/bin", "HOME=" + dir.string(), "PS1=", "PS2=", "TERM=dumb"};
    vec<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  auto slurp_file = [](const sf::path& p) {
    s::ifstream f{p};
    return str(s::istreambuf_iterator<char>(f), {});
  };
  return {slurp_file(out_path), slurp_file(err_path), WIFEXITED(st) ? WEXITSTATUS(st) : -1};
}

struct Case {
  const char* src;
  const char* out;
  const char* err;
  int         rc;
};

void expect_c(const Case& c, const sf::path& dir) {
  auto r = run_jfsh({"-f", "-c", c.src}, dir);
  EXPECT_EQ(r.out, c.out) << c.src;
  EXPECT_EQ(r.err, c.err) << c.src;
  EXPECT_EQ(r.rc, c.rc) << c.src;
}

// `${x?}` (or a failed index) in a function of a shell that isn't
// interactive: zsh's zexit runs the EXIT trap in force in the function, in
// its scope with $? 1, then zshexit (which sees 1); the traps of the
// functions around it and the shell's never run (POSIX_TRAPS's, not hidden
// in functions, does).  An `exit N` there gives the status; a `return`
// there, or `${x?}`, keeps zshexit from running.  A subshell leaves at once.
TEST(ExitPathsM20z, FunctionExitTrapRunsAsTheShellLeaves) {
  TempDir d;
  Case cases[] = {
      {"trap 'print top' EXIT; zshexit() { print zx $? }; f() { trap 'print fexit $?' EXIT;"
       " : ${u?msg}; }; f",
       "fexit 1\nzx 1\n", "f: u: msg\n", 1},
      {"trap 'print top' EXIT; f() { trap 'print fexit' EXIT; g; print after; };"
       " g() { trap 'print gexit' EXIT; : ${u?msg}; }; f",
       "gexit\n", "g: u: msg\n", 1},
      {"trap 'print top' EXIT; f() { trap 'print fexit' EXIT; g; print after; };"
       " g() { : ${u?msg}; }; f",
       "", "g: u: msg\n", 1},
      {"trap 'print ex $?' EXIT; zshexit() { print zx $? }; f() { : ${u?msg} }; f", "zx 1\n",
       "f: u: msg\n", 1},
      {"setopt posixtraps; trap 'print top' EXIT; f() { : ${u?msg}; }; f", "top\n",
       "f: u: msg\n", 1},
      {"trap 'print top' EXIT; f() { trap 'print fexit' EXIT; : ${a[1+]?msg}; }; f", "fexit\n",
       "f: bad math expression: operand expected at end of string\n", 1},
      {"f() { local x=loc; trap 'print fexit $x $0 $1' EXIT; : ${u?msg}; }; f arg",
       "fexit loc f arg\n", "f: u: msg\n", 1},
      {"f() { TRAPEXIT() { print tfexit $?; }; { : ${u?msg} } always { print alw }; }; f",
       "tfexit 1\n", "f: u: msg\n", 1},
      {"zshexit() { print zx $? }; f() { trap 'print fexit; exit 7' EXIT; : ${u?msg}; }; f",
       "fexit\nzx 1\n", "f: u: msg\n", 7},
      // (jfsh's own: zsh's retflag, left set by the `return`, keeps the
      // first zshexit hook from running; here every hook runs.)
      {"zshexit() { print zx }; f() { trap 'print fexit; return 5' EXIT; : ${u?msg}; }; f",
       "fexit\nzx\n", "f: u: msg\n", 1},
      {"zshexit() { print zx }; f() { trap 'print fx; : ${u?again}; print no' EXIT;"
       " : ${u?msg}; }; f",
       "fx\n", "f: u: msg\nf: u: again\n", 1},
      {"(f() { trap 'print fexit' EXIT; : ${u?msg}; }; f); print after $?", "after 1\n",
       "f: u: msg\n", 0},
      {"f() { TRAPEXIT() { print ftx $?; return 3 }; : ${u?msg}; }; zshexit() { print zx }; f",
       "ftx 1\n", "f: u: msg\n", 1},
      {"f() { trap 'print fx $?' EXIT; : ${u?msg} }; zshexit() { print zx $?; f; print no };"
       " exit 4",
       "zx 4\n", "f: u: msg\n", 1},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// A hangup is zsh's zexit too: in a function its EXIT trap runs and the
// shell's doesn't; `always` blocks don't run.
TEST(ExitPathsM20z, HangupLeavesAtOnce) {
  TempDir d;
  Case cases[] = {
      {"zshexit() { print zx }; trap 'print ex' EXIT; f() { trap 'print fx' EXIT;"
       " kill -HUP $$; print after; }; f; print no",
       "fx\nzx\n", "", 1},
      {"{ kill -HUP $$; print after } always { print alw }", "", "", 1},
      {"f() { { kill -HUP $$; print after } always { print alw }; }; f", "", "", 1},
      {"( f() { trap 'print fx' EXIT; /bin/sh -c 'kill -HUP $PPID'; sleep 0.3; print no };"
       " trap 'print sx' EXIT; f ); print after $?",
       "fx\nafter 1\n", "", 0},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// ERR_EXIT, and ERR_RETURN where there is nothing to return from, leave by
// zsh's realexit: the EXIT trap in force where the command failed runs (a
// function's own; none inside another trap, nor in a function that hid the
// shell's), then nothing more: no zshexit.  An `exit` in that trap at the
// top is zsh's zexit, and zshexit sees its status; in a function it isn't.
TEST(ExitPathsM20z, ErrExitLeavesThroughRealexit) {
  TempDir d;
  Case cases[] = {
      {"zshexit() { print zx }; setopt errexit; trap 'print ex' EXIT; false; print no", "ex\n", "",
       1},
      {"zshexit() { print zx }; setopt errreturn; trap 'print ex' EXIT; false; print no", "ex\n",
       "", 1},
      {"zshexit() { print zx }; setopt errexit; trap 'print ex' EXIT; f() { trap 'print fx' EXIT;"
       " false; print no; }; f; print no2",
       "fx\n", "", 1},
      {"zshexit() { print zx $? }; setopt errexit; trap 'print ex' EXIT; f() {"
       " trap 'print fx $?' EXIT; g; }; g() { false; }; f; print no",
       "", "", 1},
      {"zshexit() { print zx $? }; trap 'print ex $?; exit 7' EXIT; setopt errexit; false",
       "ex 1\nzx 7\n", "", 7},
      {"zshexit() { print zx $? }; setopt errexit; f() { trap 'print fx $?; exit 7' EXIT;"
       " false; }; f",
       "fx 1\n", "", 7},
      {"zshexit() { print zx }; setopt errexit; trap 'print ex' EXIT; trap 'false; print no' USR1;"
       " kill -USR1 $$; print after",
       "", "", 1},
      {"setopt errexit; zshexit() { print zx }; trap 'print ex; false; print exno' EXIT; exit 3",
       "ex\n", "", 3},
      {"zshexit() { print zx }; setopt errexit; trap 'print ex' EXIT; print $((1/0)); print no", "",
       "jfsh:1: division by zero\n", 1},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// An `exec` whose command can't be run leaves the shell, interactive or
// not, with its status (zsh's _exit after saving the history): no EXIT
// trap, no zshexit, also in a function or a subshell.
TEST(ExitPathsM20z, FailedExecLeavesAtOnce) {
  TempDir d;
  d.file("s2", "echo hi\n", sf::perms::owner_read | sf::perms::owner_write);
  Case cases[] = {
      {"zshexit() { print zx }; trap 'print ex' EXIT; exec nosuchcmd_q; print no", "",
       "jfsh:1: command not found: nosuchcmd_q\n", 127},
      {"zshexit() { print zx }; trap 'print ex' EXIT; f() { trap 'print fx' EXIT;"
       " exec nosuchcmd_q; }; f; print no",
       "", "f: command not found: nosuchcmd_q\n", 127},
      {"(trap 'print sx' EXIT; exec nosuchcmd_q); print after $?", "after 127\n",
       "jfsh:1: command not found: nosuchcmd_q\n", 0},
      {"trap 'print ex' EXIT; exec ./s2; print no", "", "jfsh:1: permission denied: ./s2\n", 126},
      {"zshexit() { print zx }; trap 'print ex' EXIT; x=$((1/0)) exec true; print no", "zx\n",
       "jfsh:1: division by zero\n", 1},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// An error in the shell's EXIT trap doesn't stop zshexit, which sees $? 1.
// A -c string that ran off its end runs its EXIT trap before zexit (zsh's
// execstring): ERR_EXIT there leaves with the failure's status, a TRAPEXIT
// function's `return N` with N, and an `exit`, a top-level `return` or
// `${x?}` there is zexit for real (zshexit sees its status; an `exit` in a
// TRAPEXIT function, by realexit, runs none).  A script or standard input
// runs the trap inside zexit: the status stays, zshexit sees the old one.
TEST(ExitPathsM20z, ExitTrapOfACStringThatRanOff) {
  TempDir d;
  struct Mode {
    const char* src;
    const char* c_out;
    const char* s_out;   // a script, and standard input
    int         c_rc;
    int         s_rc;
  } cases[] = {
      {"trap 'echo in $?; set -e; false; echo nn' EXIT; true",
       "in 0\n", "in 0\n", 1, 0},
      {"trap 'set -e; (exit 3)' EXIT; (exit 2)",
       "", "", 3, 2},
      {"TRAPEXIT() { set -e; false }; true",
       "", "", 1, 0},
      {"TRAPEXIT() { print tx $?; return 4 }; (exit 2)",
       "tx 2\n", "tx 2\n", 4, 2},
      {"zshexit() { print zx $? }; TRAPEXIT() { print tx; return 4 }; false",
       "tx\n", "tx\n", 4, 1},
      {"zshexit() { print zx $? }; trap 'print ex $?; exit 5' EXIT; true",
       "ex 0\nzx 5\n", "ex 0\nzx 0\n", 5, 5},
      {"zshexit() { print zx $? }; TRAPEXIT() { print tx $?; exit 4 }; false",
       "tx 1\n", "tx 1\nzx 1\n", 4, 4},
      {"zshexit() { print zx $? }; trap 'print in; return 3' EXIT; true",
       "in\nzx 3\n", "in\nzx 0\n", 3, 3},
      {"zshexit() { print zx $? }; trap 'print ${u?q}' EXIT; true",
       "zx 1\n", "", 1, 1},
      // ERR_RETURN ending a TRAPEXIT function is no forced trap return
      // (only the `return` builtin is, zsh's trap_return).
      {"setopt errreturn; zshexit() { echo zx $? }; TRAPEXIT() { echo te; [[ -e /nonexistent ]];"
       " echo e1 }; true",
       "te\nzx 0\n", "te\nzx 0\n", 0, 0},
      {"(TRAPEXIT() { setopt errreturn; false }; true); echo $?",
       "0\n", "0\n", 0, 0},
      {"zshexit() { echo zx $? }; f() { TRAPEXIT() { setopt errreturn; false }; : ${u?x} }; f",
       "zx 1\n", "zx 1\n", 1, 1},
      // An error in the EXIT trap under ERR_RETURN at the top (ERR_EXIT
      // there) leaves by realexit, keeping the exit's status, no zshexit.
      {"zshexit() { echo zx $? }; trap 'setopt errreturn; echo $((1/0)); echo e1' EXIT; exit 2",
       "", "", 2, 2},
      {"zshexit() { echo zx $? }; trap 'set -e; echo $((1/0)); echo e1' EXIT; exit 2",
       "", "", 2, 2},
      {"zshexit() { echo zx $? }; set -e; trap 'echo $((1/0))' EXIT; true",
       "", "", 1, 0},
      // An `exit` in a function the -c string's trap calls waits for it:
      // no zshexit there, unless the trap's own `exit` follows.
      {"cleanup() { echo c1; exit 4 }; trap cleanup EXIT; zshexit() { echo zx $? }; echo body",
       "body\nc1\n", "body\nc1\nzx 0\n", 4, 4},
      {"zshexit() { echo zx $? }; trap 'f() { exit 6 }; f; exit 7' EXIT; true",
       "zx 7\n", "zx 0\n", 7, 7},
      // A hangup in the trap: zexit for real in a -c string's; in a
      // script's (inside zexit) it only returns, so `always` still runs.
      {"zshexit() { echo zx $? }; TRAPEXIT() { { kill -HUP $$; echo no } always { echo alw };"
       " echo after }; false",
       "zx 1\n", "alw\nzx 1\n", 1, 1},
      {"zshexit() { echo zx $? }; trap 'f() { kill -HUP $$; echo inf }; f; echo te $?' EXIT; true",
       "zx 1\n", "te 0\nzx 0\n", 1, 1},
      // `${x?}` in a function the -c string's trap calls runs its own trap.
      {"zshexit() { echo zx $? }; trap 'f() { trap \"echo fx \\$?\" EXIT; echo ${x?b} }; f;"
       " echo after $?' EXIT; true",
       "fx 1\nzx 1\n", "", 1, 1},
  };
  for (const auto& m : cases) {
    auto c = run_jfsh({"-f", "-c", m.src}, d.path);
    EXPECT_EQ(c.out, m.c_out) << m.src;
    EXPECT_EQ(c.rc, m.c_rc) << m.src;
    d.file("s", m.src, sf::perms::owner_all);
    auto sc = run_jfsh({"-f", "./s"}, d.path);
    EXPECT_EQ(sc.out, m.s_out) << m.src;
    EXPECT_EQ(sc.rc, m.s_rc) << m.src;
    auto in = run_jfsh({"-f"}, d.path, str(m.src) + "\n");
    EXPECT_EQ(in.out, m.s_out) << m.src;
    EXPECT_EQ(in.rc, m.s_rc) << m.src;
  }
  // ERR_EXIT in a function a script's EXIT trap calls ends just the
  // function, as on main (zsh's `$(…)` there returns 0, so nothing fails:
  // see TODO.md),
  // and the shell still leaves by zexit, with zshexit.
  const char* src = "zshexit() { print zx $? }; f() { x=$((exit 6); print -u2 in) };"
                    " trap 'setopt errexit; f; print e2' EXIT; false\n";
  d.file("s", src, sf::perms::owner_all);
  auto sc = run_jfsh({"-f", "./s"}, d.path);
  EXPECT_EQ(sc.out, "e2\nzx 1\n");
  EXPECT_EQ(sc.rc, 1);
}

// A TRAPEXIT function's `return N` (N not 0) keeps zshexit from running
// (zsh's forced trap return sets errflag); a -c string that ran off its
// end leaves with N.
TEST(ExitPathsM20z, ZshexitAfterAnErrorInTheExitTrap) {
  TempDir d;
  Case cases[] = {
      {"TRAPEXIT() { print tx $?; return 3 }; zshexit() { print zx $? }; exit 2", "tx 2\n", "",
       2},
      {"TRAPEXIT() { print tx $?; return 3 }; zshexit() { print zx $? }; true", "tx 0\n", "", 3},
      {"TRAPEXIT() { print tx $?; false }; zshexit() { print zx $? }; exit 2", "tx 2\nzx 2\n",
       "", 2},
      {"trap 'print ex; print $((1/0)); print no' EXIT; zshexit() { print zx $? }; exit 3",
       "ex\nzx 1\n", "jfsh:1: division by zero\n", 3},
      {"trap 'print ex; f' EXIT; f() { print $((1/0)); }; zshexit() { print zx $? }; true",
       "ex\nzx 1\n", "f: division by zero\n", 1},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// An interactive login shell leaving by realexit reads no logout file and
// saves no history (a failed `exec` saved it first); one leaving by `exit`
// in a function has $? 0 in its logout file, the deferred `exit`'s status.
TEST(ExitPathsM20z, RealexitSkipsLogoutFilesAndHistory) {
  auto login = [](const str& input) {
    TempDir d;
    d.file(".jfshenv", "HISTFILE=$HOME/hist; SAVEHIST=10\n", sf::perms::owner_all);
    d.file(".jfsh_logout", "print logout $?\n", sf::perms::owner_all);
    auto r = run_jfsh({"-i", "-l"}, d.path, input);
    return s::pair{r, sf::exists(d.path / "hist")};
  };
  {
    auto [r, hist] = login("print hi\n");
    EXPECT_EQ(r.out, "hi\nlogout 0\n");
    EXPECT_EQ(r.rc, 0);
    EXPECT_TRUE(hist);
  }
  {
    auto [r, hist] = login("trap 'print ex' EXIT; zshexit() { print zx }; setopt errexit\n"
                           "false\nprint no\n");
    EXPECT_EQ(r.out, "ex\n");
    EXPECT_EQ(r.rc, 1);
    EXPECT_FALSE(hist);
  }
  {
    auto [r, hist] = login("trap 'print ex' EXIT; zshexit() { print zx }; exec nosuchcmd_q\n"
                           "print no\n");
    EXPECT_EQ(r.out, "");
    EXPECT_EQ(r.err, "jfsh: command not found: nosuchcmd_q\n");
    EXPECT_EQ(r.rc, 127);
    EXPECT_TRUE(hist);
  }
  {
    auto [r, hist] = login("f() { exit 3 }; f\n");
    EXPECT_EQ(r.out, "logout 0\n");
    EXPECT_EQ(r.rc, 3);
  }
  // A hangup: the logout files see $? as it was when it came.
  for (auto [in, out] : {s::pair{"{ kill -HUP $$ }\n", "logout 0\n"},
                         s::pair{"(exit 3); kill -HUP $$\n", "logout 3\n"},
                         s::pair{"f() { (exit 4); kill -HUP $$; print no }; f\n", "logout 4\n"}}) {
    auto [r, hist] = login(in);
    EXPECT_EQ(r.out, out) << in;
    EXPECT_EQ(r.rc, 1) << in;
  }
}

// A script or standard input whose later line doesn't parse exits with the
// status before it when that isn't 0 (127 after a command not found), else
// 1; an interactive shell keeps it in $?.  A -c string is parsed whole
// (1), a sourced file gives `.` 126 and `eval` 1, as before.
TEST(ExitPathsM20z, ParseErrorKeepsTheStatusBefore) {
  TempDir d;
  struct Script {
    const char* text;
    const char* out;
    const char* err;
    int         rc;
  } scripts[] = {
      {"nosuchcmd_q\nfi\n", "",
       "./s:1: command not found: nosuchcmd_q\n./s:2: parse error near `fi'\n", 127},
      {"(exit 5)\nfi\n", "", "./s:2: parse error near `fi'\n", 5},
      {"true\nfi\n", "", "./s:2: parse error near `fi'\n", 1},
      {"trap 'print ex $?' EXIT\n(exit 5)\nfi\n", "ex 5\n", "./s:3: parse error near `fi'\n", 5},
  };
  for (const auto& sc : scripts) {
    d.file("s", sc.text, sf::perms::owner_all);
    auto r = run_jfsh({"-f", "./s"}, d.path);
    EXPECT_EQ(r.out, sc.out) << sc.text;
    EXPECT_EQ(r.err, sc.err) << sc.text;
    EXPECT_EQ(r.rc, sc.rc) << sc.text;
  }
  auto r = run_jfsh({"-f"}, d.path, "(exit 5)\nfi\n");
  EXPECT_EQ(r.err, "jfsh: parse error near `fi'\n");
  EXPECT_EQ(r.rc, 5);
  r = run_jfsh({"-f", "-i"}, d.path, "(exit 5)\nfi\nprint st $?\nnosuchcmd_q\nfi\nprint st $?\n");
  EXPECT_EQ(r.out, "st 5\nst 127\n");
  d.file("s3", "(exit 5)\nfi\n", sf::perms::owner_all);
  expect_c({"(exit 5)\nfi", "", "jfsh:2: parse error near `fi'\n", 1}, d.path);
  expect_c({". ./s3; print st $?", "st 126\n", "./s3:2: parse error near `fi'\n", 0}, d.path);
}

// `${x?}` in a file sourced by an interactive shell: `.` gives 126 and the
// error (zsh's ERRFLAG_HARD, which source() leaves) ends the command line
// around it, in a function or a loop too; an `always` block clears it, but
// not one of its own.
TEST(ExitPathsM20z, HardErrorInASourcedFileEndsTheLine) {
  TempDir d;
  d.file("s2", "echo ${y?b}\nprint s-after\n", sf::perms::owner_all);
  struct Line {
    const char* in;
    const char* out;
    const char* err = "./s2:1: y: b\n";
  } lines[] = {
      {". ./s2; echo still $?\necho next $?\n", "next 126\n"},
      {"f() { . ./s2; echo inf $?; }; f; echo still $?\necho next $?\n", "next 126\n"},
      {"{ . ./s2 } always { print alw $? $TRY_BLOCK_ERROR }; echo still $?\n",
       "alw 126 0\nstill 126\n"},
      {"for i in 1 2; do . ./s2; echo in $i; done; echo still $?\necho next $?\n", "next 1\n"},
      {"(. ./s2; echo sub $?); echo still $?\n", "still 126\n"},
      {"setopt errexit; . ./s2 && false; echo still\necho next $?\n", "next 126\n"},
      // One in the `always` block itself still ends the line (exectry
      // keeps ERRFLAG_HARD).
      {"{ . ./s2 } always { print alw; . ./s2; print in2 }; print after $?\necho next $?\n",
       "alw\nnext 126\n", "./s2:1: y: b\n./s2:1: y: b\n"},
      {"{ . ./s2 } always { print alw; : ${z?x}; print in2 }; print after $?\necho next $?\n",
       "alw\nnext 126\n", "./s2:1: y: b\njfsh: z: x\n"},
  };
  for (const auto& l : lines) {
    auto r = run_jfsh({"-f", "-i"}, d.path, l.in);
    EXPECT_EQ(r.out, l.out) << l.in;
    EXPECT_EQ(r.err, l.err) << l.in;
  }
}

// An `always` block drops the try block's `${x?}` (zsh's exectry clears
// errflag and puts back only ERRFLAG_ERROR): with TRY_BLOCK_ERROR=0 the
// line goes on, without it the error still ends it, and an `eval` or a
// sourced file around it ends there.  A `${x?}` of the block's own ends
// the line.
TEST(ExitPathsM20z, AlwaysDropsTheTryBlocksHardError) {
  TempDir d;
  d.file("s2", "echo ${y?b}\nprint s-after\n", sf::perms::owner_all);
  struct Line {
    const char* in;
    const char* out;
  } lines[] = {
      {"{ : ${x?m} } always { TRY_BLOCK_ERROR=0 }; print after $?", "after 1\n"},
      {"f() { { : ${x?m} } always { TRY_BLOCK_ERROR=0 }; print fafter }; f; print after $?",
       "fafter\nafter 0\n"},
      {"{ { : ${x?m} } always { print in } } always { print out }; print after $?", "in\nout\n"},
      {"{ { : ${x?m} } always { TRY_BLOCK_ERROR=0 } } always { print out }; print after $?",
       "out\nafter 1\n"},
      {"{ : } always { { : ${z?q} } always { print inner }; print no }; print after $?",
       "inner\nafter 0\n"},
      {"{ : } always { { : ${z?q} } always { TRY_BLOCK_ERROR=0 }; print yes }; print after $?",
       "yes\nafter 0\n"},
      {"eval '{ : ${x?m} } always { :; }; print ein'; print after $?", "after 1\n"},
      {"eval '{ : ${x?m} } always { TRY_BLOCK_ERROR=0 }; print ein'; print after $?",
       "ein\nafter 0\n"},
      {"echo '{ : ${x?m} } always { TRY_BLOCK_ERROR=0 }; print sin' > s5; . ./s5; "
       "print after $?",
       "sin\nafter 0\n"},
      {"echo '{ : ${x?m} } always { print alw }; print sin' > s5; . ./s5; print after $?",
       "alw\nafter 126\n"},
  };
  for (const auto& l : lines) {
    auto r = run_jfsh({"-f", "-i"}, d.path, str(l.in) + "\nprint next $?\n");
    str next = str(l.in).find("print in }") != str::npos ? "next 1\n" : "next 0\n";
    EXPECT_EQ(r.out, str(l.out) + next) << l.in;
  }
}

// A subshell that leaves by zexit (`exit`, a hangup) runs zshexit after
// its EXIT trap, seeing the status from before the trap; one that runs
// off its end, `${x?}` (_exit) or ERR_EXIT (realexit) runs none.
TEST(ExitPathsM20z, ZshexitInASubshellLeavingByExit) {
  TempDir d;
  Case cases[] = {
      {"( zshexit() { print sub }; exit 2 ); print $?", "sub\n2\n", "", 0},
      {"x=$(zshexit() { print sub }; exit 2); print \"[$x]\"", "[sub]\n", "", 0},
      {"zshexit() { print zx $? }; (exit 4) | cat", "zx 4\nzx 0\n", "", 0},
      {"zshexit() { print zx $? }; f() { exit 3 }; (f)", "zx 3\n", "", 3},
      {"zshexit() { print zx $? }; (trap 'print sx $?; exit 6' EXIT; exit 3); print $?",
       "sx 3\nzx 3\n6\nzx 0\n", "", 0},
      {"zshexit() { print zx $?; exit 7 }; (exit 3); print $?", "zx 3\n7\nzx 0\n", "", 7},
      {"zshexit() { print zx $? }; ( /bin/sh -c 'kill -HUP $PPID'; sleep 0.3 ); print $?",
       "zx 1\n1\nzx 0\n", "", 0},
      {"zshexit() { print zx $? }; ( : ); ( setopt errexit; false ); print $?", "1\nzx 0\n", "",
       0},
      {"setopt errexit; zshexit() { print zx $? }; trap 'print ex $?' EXIT; (exit 4)",
       "zx 4\nex 4\n", "", 4},
      // As the shell's own exit: `${x?}` in the EXIT trap stops zshexit,
      // another error there leaves it $? 1.
      {"zshexit() { print zx $? }; ( trap ': ${u?q}' EXIT; exit 3 ); print after $?",
       "after 1\nzx 0\n", "jfsh:1: u: q\n", 0},
      {"zshexit() { print zx $? }; ( TRAPEXIT() { : ${u?q} }; exit 3 ); print after $?",
       "after 1\nzx 0\n", "TRAPEXIT: u: q\n", 0},
      {"zshexit() { print zx $? }; ( trap ': ${u?q}' EXIT; exit 3 )", "", "jfsh:1: u: q\n", 1},
      {"zshexit() { print zx $? }; ( trap 'print $((1/0))' EXIT; exit 3 ); print after $?",
       "zx 1\nafter 3\nzx 0\n", "jfsh:1: division by zero\n", 0},
      // (An error from before the exit, held over an `always` block, isn't
      // the trap's.)
      // In a -c string's EXIT trap (run before zexit) a subshell's exit is
      // zexit too.
      {"zshexit() { print -u2 zx $? }; trap 'x=$(exit 2); print ex $?' EXIT; true", "ex 2\n",
       "zx 2\nzx 0\n", 0},
      {"zshexit() { print zx $? }; ( { : $((1/0)) } always { exit 4 } ); print after $?",
       "zx 4\nafter 4\nzx 0\n", "jfsh:1: division by zero\n", 0},
  };
  for (const auto& c : cases) expect_c(c, d.path);
}

// The jfsh binary as `jfsh -f -c src` in a session of its own, hung up
// (killpg SIGHUP) after `after`; what it wrote to stderr and its status.
Proc hang_up(const str& src, s::chrono::milliseconds after) {
  TempDir io;
  sf::path err_path = io.path / "err";
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    int null = ::open("/dev/null", O_RDWR);
    int err  = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(null, 0);
    ::dup2(null, 1);
    ::dup2(err, 2);
    const char* argv[] = {"jfsh", "--norouter", "-f", "-c", src.c_str(), nullptr};
    const char* envp[] = {"PATH=/usr/bin:/bin", "HOME=/tmp", nullptr};
    ::execve(JFSH_BINARY, const_cast<char**>(argv), const_cast<char**>(envp));
    _exit(127);
  }
  s::this_thread::sleep_for(after);
  ::killpg(pid, SIGHUP);
  int st = 0;
  for (int i = 0; i < 100 and ::waitpid(pid, &st, WNOHANG) == 0; ++i)
    s::this_thread::sleep_for(s::chrono::milliseconds{50});
  if (::waitpid(pid, &st, WNOHANG) == 0) {   // still there: no hang in the suite
    ::killpg(pid, SIGKILL);
    ::waitpid(pid, &st, 0);
  }
  s::ifstream f{err_path};
  return {{}, str(s::istreambuf_iterator<char>(f), {}), WIFEXITED(st) ? WEXITSTATUS(st) : -1};
}

// A hangup while the shell waits for a command (its terminal closed under
// a `set -e` script): zsh's zexit from the signal handler, before ERR_EXIT
// sees the job's status (129): zshexit runs, the EXIT trap sees 1.
TEST(ExitPathsM20z, HangupDuringAWaitBeatsErrExit) {
  using namespace std::chrono_literals;
  struct HupCase {
    const char* src;
    const char* err;
  } cases[] = {
      {"zshexit(){ print -u2 zx $? }; setopt errexit; sleep 5; print after", "zx 1\n"},
      {"zshexit(){ print -u2 zx $? }; setopt errexit; f(){ sleep 5 }; f; print after",
       "zx 1\n"},
      {"zshexit(){ print -u2 zx $? }; setopt errexit; trap 'print -u2 ex $?' EXIT; sleep 5",
       "ex 1\nzx 1\n"},
      {"zshexit(){ print -u2 zx $? }; setopt errreturn; sleep 5; print after", "zx 1\n"},
  };
  for (const auto& c : cases) {
    auto r = hang_up(c.src, 500ms);
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, 1) << c.src;
  }
  // A hangup in a -c string's EXIT trap (run before zexit) is zexit:
  // zshexit sees 1, also from a TRAPEXIT function or a function with a trap.
  HupCase in_trap[] = {
      {"trap 'print -u2 t; sleep 2; print -u2 t2' EXIT; zshexit() { print -u2 zx $? }; true",
       "t\nzx 1\n"},
      {"TRAPEXIT() { print -u2 t; sleep 2; print -u2 t2 }; zshexit() { print -u2 zx $? }; true",
       "t\nzx 1\n"},
      {"trap 'print -u2 t; f() { trap \"print -u2 fx \\$?\" EXIT; sleep 2; print -u2 f2 }; f;"
       " print -u2 t2' EXIT; zshexit() { print -u2 zx $? }; true",
       "t\nfx 1\nzx 1\n"},
  };
  for (const auto& c : in_trap) {
    auto r = hang_up(c.src, 500ms);
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, 1) << c.src;
  }
  TempDir d;
  // Another signal pending then: its trap runs first, then ERR_EXIT.
  expect_c({"set -e; trap 'print usr1 $?' USR1; trap 'print ex $?' EXIT; "
            "/bin/sh -c 'kill -USR1 $PPID; sleep 0.2; exit 3'; print after",
            "usr1 3\nex 3\n", "", 3},
           d.path);
  expect_c({"zshexit(){ print zx $? }; setopt errexit; ( kill -HUP $$; print sub ); print after",
            "sub\nzx 1\n", "", 1},
           d.path);
  expect_c({"zshexit(){ print zx $? }; setopt errexit; "
            "( /bin/sh -c 'kill -HUP $PPID'; sleep 0.3 ); print after",
            "zx 1\n", "", 1},
           d.path);
}

// With job control (a terminal), leaving by realexit doesn't stop for
// running jobs ("you have running jobs") nor hang them up: ERR_EXIT and a
// failed `exec` leave at once, the job left running (zsh's realexit and
// _exit).  The job marks a SIGHUP in a file.
TEST(ExitPathsM20z, RealexitLeavesJobsAlone) {
  using namespace std::chrono_literals;
  for (const char* last : {"setopt errexit; false", "exec nosuchcmd_zz"}) {
    TempDir d;
    test::Pty sh;
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("cd '" + d.path.string() + "'");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("perl -e '$SIG{HUP}=sub{open F,q(>M_hup);exit}; sleep 2' &");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    std::this_thread::sleep_for(300ms);
    sh.line(last);
    int st = -1;
    ASSERT_TRUE(sh.exits(st)) << last << sh.out;
    EXPECT_EQ(WEXITSTATUS(st), str(last).starts_with("exec") ? 127 : 1) << last;
    EXPECT_EQ(sh.out.find("running jobs"), str::npos) << last << sh.out;
    EXPECT_EQ(sh.out.find("SIGHUPed"), str::npos) << last << sh.out;
    std::this_thread::sleep_for(500ms);
    EXPECT_FALSE(sf::exists(d.path / "M_hup")) << last;
  }
}

// A hangup at the prompt (the terminal closed) is zsh's zexit(SIGHUP,
// ZEXIT_SIGNAL): the logout files and zshexit run, not only the EXIT trap.
TEST(ExitPathsM20z, HangupAtThePromptRunsLogoutFiles) {
  using namespace std::chrono_literals;
  TempDir d;
  d.file(".jfsh_logout", "touch $HOME/M_logout_$?\n", sf::perms::owner_all);
  d.file(".jfshrc", "", sf::perms::owner_all);   // (no new-user setup)
  for (const char* zle : {"", "unsetopt zle; "}) {
    test::Pty sh{d.path.string(), "-l"};
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line(str(zle) + "HOME='" + d.path.string() + "'; zshexit() { touch $HOME/M_zx_$? };"
            " trap 'touch $HOME/M_ex_$?' EXIT");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    std::this_thread::sleep_for(300ms);
    ::close(sh.fd);
    sh.fd = -1;
    int st = -1;
    ASSERT_TRUE(sh.exits(st)) << zle;
    for (const char* m : {"M_ex_1", "M_logout_0", "M_zx_1"}) {
      EXPECT_TRUE(sf::exists(d.path / m)) << zle << m;
      sf::remove(d.path / m);
    }
  }
}

// $TMOUT running out in a function (zsh's zexit(SIGALRM); the first
// SIGALRM finds the terminal just used and sets the alarm again): the
// function's EXIT trap runs, then zshexit, which sees 14; the shell's
// doesn't.
TEST(ExitPathsM20z, TmoutInAFunction) {
  using namespace std::chrono_literals;
  test::Pty sh;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("zshexit() { print zx $? }; trap 'print ex' EXIT");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("f() { trap 'print fx' EXIT; TMOUT=1; kill -ALRM $$; sleep 3; print no }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("f");
  EXPECT_TRUE(sh.expect("f: timeout\r\nfx\r\nzx 14\r\n", 5000ms)) << sh.out;
  int st = -1;
  ASSERT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_EQ(WEXITSTATUS(st), 14);
  EXPECT_EQ(sh.out.find("\nex\r\n"), str::npos) << sh.out;
  EXPECT_EQ(sh.out.find("\nno\r\n"), str::npos) << sh.out;
}
#endif

// Under ERR_EXIT an error in a sourced file whose own ERR_EXIT was off (a
// `&&` around `.`) ends the file only: `.` gives 126 and the shell goes on.
TEST(ExitPathsM20z, ErrExitAfterAnErrorInASourcedFile) {
  TempDir d;
  Shell sh;
  str cd = "(cd '" + d.path.string() + "'; setopt errexit; ";
  auto r = sh.run(cd + "echo 'print $((1/0))' > s5; . ./s5 && false; echo still $?)");
  EXPECT_EQ(r.out, "still 126\n");
  EXPECT_EQ(r.err, "./s5:1: division by zero\n");
  r = sh.run(cd + "if . ./s5; then :; fi; echo still $?)");
  EXPECT_EQ(r.out, "still 0\n");
}

}  // namespace
}  // namespace jfsh
