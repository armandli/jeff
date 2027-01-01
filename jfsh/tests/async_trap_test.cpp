// M19b: what the shell does about other jobs and signals while it waits
// for a foreground command: under NOTIFY a background job's end is
// reported at once, and the CHLD trap runs then, as zsh's SIGCHLD handler
// does (signal_suspend), rather than after the command; also while `read`
// waits.  Expected output is zsh 5.9's (`zsh -f -c`, `zsh -f -i` on a
// pty).  Each wait ends on the test's own write to a fifo, not on time.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include <pty_rig.h>

namespace {

using jfsh::test::Pty;
namespace sf = std::filesystem;

// A fifo in a directory of its own, both gone at the end.
struct Fifo {
  Fifo() {
    static int count = 0;
    dir = sf::temp_directory_path() / ("jfsh_async_" + std::to_string(::getpid()) + "_"
                                       + std::to_string(++count));
    sf::create_directories(dir);
    path = (dir / "f").string();
    ::mkfifo(path.c_str(), 0600);
  }
  ~Fifo() {
    std::error_code ec;
    sf::remove_all(dir, ec);
  }
  // Writes a line once a reader has the fifo open (up to 5 seconds), so a
  // reader that never comes fails the test rather than hanging it.
  bool write_line(std::string_view s) const {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (std::chrono::steady_clock::now() < end) {
      int fd = ::open(path.c_str(), O_WRONLY | O_NONBLOCK);
      if (fd >= 0) {
        std::string line = std::string(s) + "\n";
        bool ok = ::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size());
        ::close(fd);
        return ok;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return false;
  }

  sf::path    dir;
  std::string path;
};

// `jfsh -c src` with stderr merged, run in a process group of its own
// that is killed after 10 seconds (perl's alarm), children and all (a
// `cat fifo` that would keep the pipe open), so a wait that never ends
// fails the test instead of hanging it.
std::string run_jfsh(const std::string& src) {
  std::string cmd = "perl -e 'setpgrp; $SIG{ALRM} = sub { kill 9, -$$ }; alarm 10; "
                    "system @ARGV' "
                  + std::string(JFSH_BINARY) + " --norouter -f -c '" + src + "' 2>&1 </dev/null";
  std::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {};
  std::string o;
  char buf[256];
  while (std::fgets(buf, sizeof buf, p)) o += buf;
  ::pclose(p);
  return o;
}

// The CHLD trap runs as a background job ends, while the foreground
// command is still waited for: here the trap is what lets that command
// end (it opens the fifo `cat` reads), so a trap held back until after the
// command would never come.  Also without a terminal.
TEST(AsyncTrapM19b, ChldTrapRunsWhileTheForegroundCommandRuns) {
  Fifo f;
  EXPECT_EQ(run_jfsh("trap \"echo chld >" + f.path + "\" CHLD; true & cat " + f.path
                     + "; echo after"),
            "chld\nafter\n");
  // A pipeline's stages and a `( … )` are waited for the same way.
  EXPECT_EQ(run_jfsh("trap \"echo chld >" + f.path + "\" CHLD; true & cat " + f.path
                     + " | cat; echo after"),
            "chld\nafter\n");
  EXPECT_EQ(run_jfsh("trap \"echo chld >" + f.path + "\" CHLD; true & (cat " + f.path
                     + "); echo after"),
            "chld\nafter\n");
}

// On a terminal under NOTIFY, the `done` line of a background job comes
// while the foreground command still runs, before the CHLD trap (zsh's
// update_job); NO_NOTIFY leaves it for the prompt, but the trap runs at
// once all the same.
TEST(AsyncTrapM19b, NotifyReportsDuringAForegroundCommand) {
  Fifo f;
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo chld' CHLD");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 0 & cat " + f.path + "; echo fg");
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0\r\nchld\r\n")) << sh.out;
  ASSERT_TRUE(f.write_line("x"));
  EXPECT_TRUE(sh.expect("x\r\nfg\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;

  sh.line("setopt nonotify");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 0 & cat " + f.path + "; echo fg2");
  EXPECT_TRUE(sh.expect("chld\r\n")) << sh.out;
  ASSERT_TRUE(f.write_line("y"));
  EXPECT_TRUE(sh.expect("y\r\nfg2\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0\r\n")) << sh.out;
}

// While `read` waits for its line, under NOTIFY (zsh's handler prints it).
TEST(AsyncTrapM19b, NotifyReportsWhileReadWaits) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 0 & read x; echo got $x");
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0\r\n")) << sh.out;
  sh.line("abc");
  EXPECT_TRUE(sh.expect("got abc\r\n")) << sh.out;
}

// Another trapped signal waits for the foreground command unless
// TRAPS_ASYNC (M12), with the waits now woken by any signal.  (Before the
// `cat' is there, the trap would wait for a reader for ever.)
TEST(AsyncTrapM19b, TrapsAsyncDuringAForegroundCommand) {
  Fifo f;
  EXPECT_EQ(run_jfsh("trap \"echo usr1 >" + f.path + "\" USR1; setopt trapsasync; "
                     "{ sleep 0.3; kill -USR1 $$ } & cat " + f.path + "; echo after"),
            "usr1\nafter\n");
  EXPECT_EQ(run_jfsh("trap \"echo usr1\" USR1; (kill -USR1 $$; exec >" + f.path
                     + "; echo x) & cat " + f.path + "; echo after"),
            "x\nusr1\nafter\n");
}

// `jfsh -f file` for a script `text`, with the same bound as run_jfsh;
// `rc` gets its exit status (128 + the signal for one that killed it).
std::string run_jfsh_script(const std::string& text, int& rc) {
  Fifo f;
  std::string file = (f.dir / "script").string();
  if (std::FILE* out = std::fopen(file.c_str(), "w")) {
    std::fputs(text.c_str(), out);
    std::fclose(out);
  }
  // (A shell a signal killed: 128 + the signal, as a shell reports it.)
  std::string cmd = "perl -e 'setpgrp; $SIG{ALRM} = sub { kill 9, -$$ }; alarm 10; "
                    "my $r = system @ARGV; exit($r & 127 ? 128 + ($r & 127) : $r >> 8)' "
                  + std::string(JFSH_BINARY) + " --norouter -f " + file + " 2>&1 </dev/null";
  std::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {};
  std::string o;
  char buf[256];
  while (std::fgets(buf, sizeof buf, p)) o += buf;
  int st = ::pclose(p);
  rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return o;
}

// $SECONDS where `what` was printed (`what 0.2`), or -1.
double printed_at(const std::string& out, const std::string& what) {
  auto i = out.find(what + " ");
  return i == std::string::npos ? -1.0 : std::stod(out.substr(i + what.size() + 1));
}

// An `exit` in a trap run while the shell waits for a command leaves at
// once at the top level (TRAPCHLD and TRAPS_ASYNC too), the command left
// be, as zsh's zexit; in a function it waits for the command and the
// function to end, as zsh's exit_pending (review rounds 4 and 5).
TEST(AsyncTrapM19b, ExitInATrapWhileWaiting) {
  int rc = 0;
  std::string out = run_jfsh_script(
      "typeset -F1 SECONDS\ntrap 'echo usr1 $SECONDS' USR1\n"
      "trap 'echo exit-trap $SECONDS' EXIT\n"
      "trap 'echo chld $SECONDS; kill -USR1 $$; echo after-kill; exit 5' CHLD\n"
      "( /bin/sleep 0.2 ) &\n/bin/sleep 2\necho fg-done $SECONDS\n", rc);
  EXPECT_LT(printed_at(out, "exit-trap"), 1.0) << out;
  EXPECT_NE(out.find("after-kill\n"), std::string::npos) << out;
  EXPECT_EQ(out.find("fg-done"), std::string::npos) << out;
  EXPECT_EQ(rc, 5) << out;
  out = run_jfsh_script(
      "setopt trapsasync\ntypeset -F1 SECONDS\ntrap 'echo exit-trap $SECONDS' EXIT\n"
      "trap 'echo usr1 $SECONDS; exit 4' USR1\n{ /bin/sleep 0.2; kill -USR1 $$ } &\n"
      "/bin/sleep 2\necho fg-done $SECONDS\n", rc);
  EXPECT_LT(printed_at(out, "exit-trap"), 1.0) << out;
  EXPECT_EQ(out.find("fg-done"), std::string::npos) << out;
  EXPECT_EQ(rc, 4) << out;
  out = run_jfsh_script(
      "typeset -F1 SECONDS\ntrap 'echo exit-trap $SECONDS' EXIT\n"
      "TRAPCHLD() { echo chld $SECONDS; exit 5 }\n( /bin/sleep 0.2 ) & /bin/sleep 2\n"
      "echo after $SECONDS\n", rc);
  EXPECT_LT(printed_at(out, "exit-trap"), 1.0) << out;
  EXPECT_EQ(out.find("after"), std::string::npos) << out;
  EXPECT_EQ(rc, 5) << out;
  out = run_jfsh_script(
      "typeset -F1 SECONDS\ntrap 'echo exit-trap $SECONDS' EXIT\n"
      "f() { trap 'echo chld $SECONDS; exit 5' CHLD; ( /bin/sleep 0.2 ) & /bin/sleep 1; "
      "echo in-f-after $SECONDS; }\nf\necho after-f $SECONDS\n", rc);
  EXPECT_GE(printed_at(out, "exit-trap"), 0.9) << out;
  EXPECT_LT(printed_at(out, "chld"), 0.6) << out;
  EXPECT_EQ(out.find("after"), std::string::npos) << out;
  EXPECT_EQ(rc, 5) << out;
}

// A trap that runs inside another after that one's `return` (a SIGCHLD or
// a signal that came meanwhile) leaves that return be, `return_forced`
// and all: the function returns (review round 5).
TEST(AsyncTrapM19b, ATrapInsideAnotherAfterItsReturn) {
  int rc = 0;
  EXPECT_EQ(run_jfsh_script("trap 'echo chld' CHLD\n"
                            "f() { trap '( : ) & return $(( 3 + 0 * ${#${(l:30000000:)x}} ))' "
                            "USR1; kill -USR1 $$; echo inner=$?; }; f; echo out=$?\n", rc),
            "chld\nout=0\n");
  EXPECT_EQ(run_jfsh_script("trap 'echo usr2' USR2\n"
                            "f() { trap '{ kill -USR2 $$ } & return $(( 3 + 0 * "
                            "${#${(l:30000000:)x}} ))' USR1; kill -USR1 $$; echo inner=$?; }; "
                            "f; echo out=$?\n", rc),
            "usr2\nout=0\n");
}

// The CHLD trap that runs during a foreground wait doesn't let another
// trapped signal in (without TRAPS_ASYNC): that one waits for the job, and
// its `return` still returns from the function (review round 3).
TEST(AsyncTrapM19b, OtherTrapsWaitWhileTheChldTrapRuns) {
  for (const char* job : {"sleep 1", "sleep 1 | cat"}) {
    std::string src = "typeset -F 1 SECONDS=0; trap \"echo chld \\$SECONDS\" CHLD; "
                      "f() { trap \"echo usr1 \\$SECONDS; return 3\" USR1; kill -USR1 $$ & ";
    std::string out = run_jfsh(src + job + "; echo inner=$?; }; f; echo out=$?");
    auto at = [&](const std::string& what) {
      auto i = out.find(what + " ");
      return i == std::string::npos ? -1.0 : std::stod(out.substr(i + what.size() + 1));
    };
    EXPECT_GE(at("chld"), 0.0) << out;
    EXPECT_LT(at("chld"), 0.6) << out;
    EXPECT_GE(at("usr1"), 0.8) << out;
    EXPECT_NE(out.find("\nout=3\n"), std::string::npos) << out;
    EXPECT_EQ(out.find("inner"), std::string::npos) << out;
  }
}

// A job the CHLD trap starts while the shell waits for another runs its own
// traps: the hold on the shell's goes with it only until its first wait
// ends, as zsh's zwaitjob unqueues them (review round 4: TERM's trap never
// ran, and the job couldn't be stopped).  And a CHLD trap that waits for a
// command lets a signal held meanwhile in when that command ends.
TEST(AsyncTrapM19b, TheChldTrapsHoldEndsWithItsWaits) {
  Fifo f;
  std::string pidf = (f.dir / "pid").string();
  EXPECT_EQ(run_jfsh("trap \"trap - CHLD; { trap \\\"echo cleanup; exit 3\\\" TERM; while :; "
                     "do /bin/sleep 0.1; done } & echo \\$! >" + pidf + "\" CHLD; "
                     "( /bin/sleep 0.1 ) & /bin/sleep 0.5; kill -TERM $(<" + pidf + "); "
                     "wait $(<" + pidf + "); echo st=$?"),
            "cleanup\nst=3\n");
  EXPECT_EQ(run_jfsh("trap \"echo usr1\" USR1; trap \"kill -USR1 \\$\\$; /bin/sleep 0.3; "
                     "echo chld-end\" CHLD; ( /bin/sleep 0.1 ) & /bin/sleep 1; echo fg-done"),
            "usr1\nchld-end\nfg-done\n");
}

// A trap's `return` that ends a function's `read` lets the CHLD trap that
// comes meanwhile run, its commands and all (zsh's dotrapargs keeps the
// return aside while a trap runs).
TEST(AsyncTrapM19b, ChldTrapRunsWhileATrapsReturnIsPending) {
  EXPECT_EQ(run_jfsh("trap \"echo chld\" CHLD; f() { trap \"echo usr1; return 3\" USR1; "
                     "(sleep 0.3; kill -USR1 $$; sleep 0.2) & read x < <(sleep 1; echo r); }; "
                     "f; echo out=$?"),
            "usr1\nchld\nout=1\n");
}

// A `read -t` goes on reading after the CHLD trap (zsh exempts SIGCHLD),
// and holds the trap (and a NOTIFY report) until it is done, as zsh's
// read_poll; a read without -t runs it as the job ends.  Another trapped
// signal ends a `-t` read as a timeout, status 1.  (The job ends, or the
// signal comes, while the read waits for its input.)
TEST(AsyncTrapM19b, ReadTimeoutGoesOnAfterTheChldTrap) {
  // When the trap ran: $SECONDS then.
  auto when = [](const std::string& out) {
    return out.starts_with("chld ") ? std::stod(out.substr(5)) : -1.0;
  };
  std::string held = run_jfsh("typeset -F 1 SECONDS=0; trap \"echo chld \\$SECONDS\" CHLD; "
                              "sleep 0.1 & read -t 5 x < <(sleep 0.8; echo r); echo x=$x st=$?");
  EXPECT_GE(when(held), 0.6) << held;
  EXPECT_NE(held.find("\nx=r st=0\n"), std::string::npos) << held;
  std::string plain = run_jfsh("typeset -F 1 SECONDS=0; trap \"echo chld \\$SECONDS\" CHLD; "
                               "sleep 0.1 & read x < <(sleep 0.8; echo r); echo x=$x st=$?");
  EXPECT_GE(when(plain), 0.0) << plain;
  EXPECT_LT(when(plain), 0.6) << plain;
  EXPECT_NE(plain.find("\nx=r st=0\n"), std::string::npos) << plain;
  EXPECT_EQ(run_jfsh("trap \"echo u\" USR1; (sleep 0.1; kill -USR1 $$) & "
                     "read -t 5 x < <(sleep 0.6; echo r); echo x=$x st=$?"),
            "u\nx= st=1\n");
  // That trap comes before the held CHLD one, which runs as the read ends.
  // (The job that sends USR1 outlives the shell: its own CHLD came sooner or
  // later, in zsh too.)
  EXPECT_EQ(run_jfsh("trap \"echo chld\" CHLD; trap \"echo usr1\" USR1; exec 3< <(sleep 3); "
                     "sleep 0.1 & { sleep 0.4; kill -USR1 $$; sleep 3 } &>/dev/null & "
                     "read -t 2 x <&3; echo read=$?"),
            "usr1\nchld\nread=1\n");
}

// ---- M19e ------------------------------------------------------------------

// Seconds since `t0`.
double since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// An untrapped SIGINT that comes while the shell waits for a foreground
// command waits for it (zsh's signal_suspend holds it), and for a CHLD
// trap that runs meanwhile, which finishes; then a shell without a
// handler for it dies of it.  Not under TRAPS_ASYNC, nor with an INT
// trap (rv19bd/s.sh).
TEST(AsyncTrapM19e, InterruptWaitsForTheCommandAndTheChldTrap) {
  int rc = 0;
  auto t0 = std::chrono::steady_clock::now();
  std::string out = run_jfsh_script(
      "{ /bin/sleep 0.2; kill -INT $$; /bin/sleep 2 } >/dev/null 2>&1 &\n/bin/sleep 1\n"
      "echo after\n", rc);
  EXPECT_GE(since(t0), 0.9) << out;
  EXPECT_LT(since(t0), 1.8) << out;
  EXPECT_EQ(out, "");
  EXPECT_EQ(rc, 128 + SIGINT);
  t0  = std::chrono::steady_clock::now();
  out = run_jfsh_script(
      "{ /bin/sleep 0.2; kill -INT $$; /bin/sleep 2 } >/dev/null 2>&1 &\n"
      "/bin/sleep 1 | /bin/sleep 1\necho after\n", rc);
  EXPECT_GE(since(t0), 0.9) << out;
  EXPECT_EQ(rc, 128 + SIGINT) << out;
  out = run_jfsh_script(
      "typeset -F1 SECONDS\n"
      "trap 'echo chld; while (( SECONDS < 1 )); do :; done; echo chld-end' CHLD\n"
      "{ /bin/sleep 0.1 } &\n{ /bin/sleep 0.3; kill -INT $$ } &\n/bin/sleep 3 >/dev/null 2>&1\n"
      "echo fg-done\n", rc);
  EXPECT_EQ(out, "chld\nchld-end\n");
  EXPECT_EQ(rc, 128 + SIGINT);
  t0  = std::chrono::steady_clock::now();
  out = run_jfsh_script("setopt trapsasync\n"
                        "{ /bin/sleep 0.2; kill -INT $$; /bin/sleep 2 } >/dev/null 2>&1 &\n"
                        "/bin/sleep 1 >/dev/null 2>&1\necho after\n", rc);
  EXPECT_LT(since(t0), 0.8) << out;
  EXPECT_EQ(rc, 128 + SIGINT);
  EXPECT_EQ(run_jfsh_script("trap 'echo int' INT\n{ /bin/sleep 0.2; kill -INT $$ } &\n"
                            "/bin/sleep 0.6\necho after\n", rc),
            "int\nafter\n");
  // The `wait` builtin lets it through, in a CHLD trap during the wait too
  // (zsh's signal_suspend with wait_cmd; review round 1, rv19ea/iw.sh).
  t0  = std::chrono::steady_clock::now();
  out = run_jfsh_script(
      "trap 'trap - CHLD; echo chld; /bin/sleep 1 >/dev/null 2>&1 & wait $!; echo chld-end $?' "
      "CHLD\n{ /bin/sleep 0.1 } &\n{ /bin/sleep 0.4; kill -INT $$ } &\n"
      "/bin/sleep 3 >/dev/null 2>&1\necho fg-done\n", rc);
  EXPECT_LT(since(t0), 0.9) << out;
  EXPECT_EQ(out, "chld\n");
  EXPECT_EQ(rc, 128 + SIGINT);
}

// A signal that comes while a trap runs builtins is handled as the
// builtin ends, inside the trap (zsh's unqueue_signals), not after the
// commands that follow the trap (rv19be/r7.sh and r4.sh, made
// deterministic: the trap is busy until well after the signal comes, or
// sends it itself).
TEST(AsyncTrapM19e, ASignalDuringATrapRunsInsideIt) {
  int rc = 0;
  EXPECT_EQ(run_jfsh_script(
                "trap 'echo usr2' USR2\n"
                "f() { trap 'echo t; while (( SECONDS < 1 )); do :; done; echo t-end' USR1; "
                "kill -USR1 $$; echo inner=$?; }\n{ /bin/sleep 0.2; kill -USR2 $$ } &\n"
                "f; echo out=$?; /bin/sleep 0.3; echo end\n", rc),
            "t\nusr2\nt-end\ninner=0\nout=0\nend\n");
  EXPECT_EQ(run_jfsh_script(
                "trap 'echo usr2' USR2\n"
                "f() { trap 'return $(( 3 + $(/bin/kill -USR2 $$; echo 0) ))' USR1; "
                "kill -USR1 $$; echo inner=$?; }; f; echo out=$?\n"
                "g() { trap '/bin/kill -USR2 $$; echo t-end' USR1; kill -USR1 $$; "
                "echo inner=$?; }; g; echo out=$?\n"
                "h() { trap 'echo t; /bin/kill -USR2 $$; : $(/bin/sleep 0.2); echo t-end' "
                "USR1; kill -USR1 $$; echo inner=$?; }; h; echo out=$?\n", rc),
            "usr2\nout=0\nusr2\nt-end\ninner=0\nout=0\nt\nusr2\nt-end\ninner=0\nout=0\n");
}

// Under TRAPS_ASYNC a job that ends while another trap runs has its CHLD
// trap run inside that one (zsh's SIGCHLD handler; rv19be/e10.sh, with
// the USR1 trap kept busy until the job is done).
TEST(AsyncTrapM19e, ChldTrapRunsInsideAnotherUnderTrapsAsync) {
  int rc = 0;
  EXPECT_EQ(run_jfsh_script(
                "setopt trapsasync\ntypeset -F1 SECONDS\n"
                "trap 'echo chld ${(j:,:)zsh_eval_context}' CHLD\n"
                "f() { trap 'echo usr1 ${(j:,:)zsh_eval_context}; while (( SECONDS < 0.9 )); "
                "do :; done; echo u2; return 3' USR1; { kill -USR1 $$; /bin/sleep 0.1 } & "
                "/bin/sleep 1; echo inner=$?; }; f; echo out=$?\n", rc),
            "usr1 toplevel,shfunc,trap\nchld toplevel,shfunc,trap,trap\nu2\nout=0\n");
  // Without it, the USR1 trap waits for the command, and the CHLD trap
  // doesn't (zsh too).
  EXPECT_EQ(run_jfsh_script(
                "typeset -F1 SECONDS\ntrap 'echo chld ${(j:,:)zsh_eval_context}' CHLD\n"
                "f() { trap 'echo usr1 ${(j:,:)zsh_eval_context}; echo u2; return 3' USR1; "
                "{ kill -USR1 $$; /bin/sleep 0.1 } & /bin/sleep 0.5; echo inner=$?; }; f; "
                "echo out=$?\n", rc),
            "chld toplevel,shfunc,trap\nusr1 toplevel,shfunc,trap\nu2\nout=3\n");
}

// A foreground command a trap's own wait reaps keeps its status (19b's
// JobTable::expect: `waitpid: No child processes` before), where zsh loses
// it (rv19bf/a1.sh and a6.sh: zsh's rc=0; jfsh keeps 7 on purpose).  And
// a trap's `return` that comes while the CHLD trap waits for a command
// still returns from the function, with the status of the command it
// waited for, as when no CHLD trap runs (rv19be/e5.sh: zsh loses it).
TEST(AsyncTrapM19e, ATrapsWaitAndTheForegroundCommand) {
  int rc = 0;
  EXPECT_EQ(run_jfsh_script("trap 'echo chld; wait' CHLD\n"
                            "( /bin/sleep 0.1 ) & /bin/sh -c 'sleep 0.4; exit 7'; echo rc=$?\n",
                            rc),
            "chld\nrc=7\n");
  EXPECT_EQ(run_jfsh_script("setopt trapsasync\ntrap 'echo usr1; wait; echo waited $?' USR1\n"
                            "( /bin/sleep 0.1; kill -USR1 $$ ) & "
                            "/bin/sh -c 'sleep 0.4; exit 7'; echo rc=$?\n", rc),
            "usr1\nwaited 0\nrc=7\n");
  EXPECT_EQ(run_jfsh_script("setopt trapsasync\n"
                            "trap 'echo chld; /bin/sleep 0.2; echo chld-end' CHLD\n"
                            "f() { trap 'echo usr1; return 3' USR1; "
                            "{ kill -USR1 $$; /bin/sleep 0.05 } & "
                            "/bin/sleep 0.1; (/bin/sleep 0.05; kill -USR1 $$) & /bin/sleep 1; "
                            "echo inner=$?; }; f; echo out=$?\n", rc),
            "usr1\nchld\nchld-end\nout=0\n");
  EXPECT_EQ(run_jfsh_script("setopt trapsasync\n"
                            "trap 'echo chld; /bin/sleep 0.3; echo chld-end' CHLD\n"
                            "f() { trap 'echo usr1; return 3' USR1; ( /bin/sleep 0.1 ) & "
                            "( /bin/sleep 0.2; kill -USR1 $$ ) & /bin/sleep 1; echo inner=$?; }; "
                            "f; echo out=$?\n", rc),
            "chld\nusr1\nout=0\n");
}

}  // namespace
