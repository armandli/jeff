// Interactive job control (M6) end to end: the jfsh binary runs in a
// pseudo-terminal and is driven with keystrokes, as a user would.  The
// expected lines are what zsh 5.9 prints for the same keystrokes (`zsh -f
// -i`), with "jfsh:" for "zsh:".

#include <cerrno>
#include <cstdio>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include <pty_rig.h>

namespace {

using namespace std::chrono_literals;
using jfsh::test::Pty;

TEST(Interactive, CtrlZSuspendsAndFgResumes) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + suspended  sleep 30")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 30")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 30")) << sh.out;
  sh.line("fg");                              // already running
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 30")) << sh.out;
  // Ctrl-C ends the job; $? is 130.
  std::this_thread::sleep_for(200ms);
  sh.send("\x03");
  sh.line("echo status=$?");
  EXPECT_TRUE(sh.expect("status=130")) << sh.out;
}

// M19a: under a low open-file limit the signal pipe sits below 10, and a
// redirection moves it; the line editor watches where it is now, so the
// next line runs and a signal still wakes the prompt.
TEST(Interactive, TheSignalPipeMovedByARedirection) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f", 13);
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo x 9>/dev/null; exec 8>/dev/null");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("echo after-$((1+1))");
  EXPECT_TRUE(sh.expect("after-2\r\n")) << sh.out;
  sh.line("trap 'echo got-usr1' USR1; (sleep 0.3; kill -USR1 $$) &");
  EXPECT_TRUE(sh.expect("got-usr1")) << sh.out;
  sh.line("echo still-$((2+2))");
  EXPECT_TRUE(sh.expect("still-4\r\n")) << sh.out;
}

TEST(Interactive, CtrlCEndsTheCommandLineButNotTheShell) {
  // B23: Ctrl-C used to kill jfsh along with the foreground command.
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30; echo not-reached");
  std::this_thread::sleep_for(300ms);
  sh.send("\x03");
  sh.line("echo alive");
  ASSERT_TRUE(sh.expect("alive\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("not-reached\r\n"), std::string::npos) << sh.out;
  // A loop of builtins runs in the shell itself; Ctrl-C stops it too.
  sh.line("while true; do :; done");
  std::this_thread::sleep_for(300ms);
  sh.send("\x03");
  sh.line("echo loop-over");
  EXPECT_TRUE(sh.expect("loop-over\r\n")) << sh.out;
}

TEST(Interactive, CtrlCAtThePromptDropsTheLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.send("echo half");
  sh.send("\x03");
  sh.line("if true; then");
  ASSERT_TRUE(sh.expect("> ")) << sh.out;
  sh.send("\x03");
  sh.line("echo whole");
  EXPECT_TRUE(sh.expect("whole\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("half\r\n"), std::string::npos) << sh.out;
}

TEST(Interactive, BackgroundJobsAreReportedAtThePrompt) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 0.2 &");
  EXPECT_TRUE(sh.expect("[1] ")) << sh.out;
  // NOTIFY: reported while the prompt waits, without pressing a key.
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0.2")) << sh.out;
  sh.line("false &");
  EXPECT_TRUE(sh.expect("[1]  + exit 1     false")) << sh.out;
  sh.line("sleep 30 &");
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + terminated  sleep 30")) << sh.out;
  sh.line("sleep 30 &");
  sh.line("kill -STOP %1");
  EXPECT_TRUE(sh.expect("[1]  + suspended (signal)  sleep 30")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + terminated  sleep 30")) << sh.out;
}

TEST(Interactive, PipelinesAreOneJob) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 | cat");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30 | cat")) << sh.out;
  sh.line("jobs -l");
  EXPECT_TRUE(sh.expect(" suspended  sleep 30 | \r\n")) << sh.out;
  EXPECT_TRUE(sh.expect(" suspended  cat")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + terminated  sleep 30 | cat")) << sh.out;
}

// The last stage runs in the shell; a command it runs joins the
// pipeline's process group, so `cat` keeps reading the terminal.  A
// background pipeline lists every pid.
TEST(Interactive, LastPipelineStageRunsInTheShell) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo x | read v; echo v=$v");
  EXPECT_TRUE(sh.expect("v=x\r\n")) << sh.out;
  sh.line("cat | while read l; do /bin/echo got $l; done");
  sh.send("hi\n");
  EXPECT_TRUE(sh.expect("got hi\r\n")) << sh.out;
  sh.send("there\n");
  EXPECT_TRUE(sh.expect("got there\r\n")) << sh.out;
  sh.send("\x04");
  sh.line("echo after");
  EXPECT_TRUE(sh.expect("after\r\n")) << sh.out;
  sh.line("sleep 30 | sleep 30 &");
  EXPECT_TRUE(sh.expect("[1] ")) << sh.out;
  sh.line("jobs -l");
  EXPECT_TRUE(sh.expect(" running    sleep 30 | \r\n")) << sh.out;
  EXPECT_TRUE(sh.expect(" running    sleep 30\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + terminated  sleep 30 | sleep 30")) << sh.out;
}

// Ctrl-Z can't suspend a pipeline whose last stage the shell runs: as
// zsh, it says so and continues the stopped stage.
TEST(Interactive, PipelineWithTheLastStageInTheShellCantBeSuspended) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 1 | while read l; do :; done; echo after");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: job can't be suspended")) << sh.out;
  EXPECT_TRUE(sh.expect("after\r\n")) << sh.out;
}

// A background pipeline whose stages differ in state is listed a line a
// stage, as zsh's printjob does.
TEST(Interactive, JobsListsStagesInDifferentStates) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 0.1 | sleep 30 &");
  ASSERT_TRUE(sh.expect("[1] ")) << sh.out;
  std::this_thread::sleep_for(500ms);
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0.1 | \r\n"
                        "       running    sleep 30\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + done        sleep 0.1 | \r\n"
                        "       terminated  sleep 30")) << sh.out;
}

// Ctrl-C ends an open of a fifo nobody writes to, and a `read` (status
// 130), and the prompt comes back.
TEST(Interactive, CtrlCEndsFifoOpensAndReads) {
  char tmpl[] = "/tmp/jfsh_fifo_XXXXXX";
  std::string dir = ::mkdtemp(tmpl);
  std::string fifo = dir + "/ff";
  ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("exec 3<" + fifo);
  std::this_thread::sleep_for(800ms);
  sh.send("\x03");
  sh.line("echo after1 $?");
  EXPECT_TRUE(sh.expect("after1 1\r\n")) << sh.out;
  sh.line("read x < " + fifo);
  std::this_thread::sleep_for(800ms);
  sh.send("\x03");
  sh.line("echo after2 $?");
  EXPECT_TRUE(sh.expect("after2 1\r\n")) << sh.out;
  sh.line("read x < <(sleep 100)");
  std::this_thread::sleep_for(800ms);
  sh.send("\x03");
  sh.line("echo after3 $?");
  EXPECT_TRUE(sh.expect("after3 130\r\n")) << sh.out;
  ::unlink(fifo.c_str());
  ::rmdir(dir.c_str());
}

TEST(Interactive, SuspendingACommandInALoopGivesThePromptBack) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30; echo after-z");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30")) << sh.out;
  EXPECT_TRUE(sh.expect("after-z\r\n")) << sh.out;   // a list goes on, as in zsh
  sh.line("while true; do sleep 30; echo iter; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30")) << sh.out;
  sh.line("echo prompt-is-back");
  EXPECT_TRUE(sh.expect("prompt-is-back\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("iter\r\n"), std::string::npos) << sh.out;
  sh.line("kill %1 %2");
}

TEST(Interactive, TrapsRunAtThePrompt) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo got-usr1' USR1");
  ASSERT_TRUE(sh.expect("% "));
  std::this_thread::sleep_for(200ms);
  ::kill(sh.pid, SIGUSR1);
  EXPECT_TRUE(sh.expect("got-usr1")) << sh.out;
}

TEST(Interactive, ExitWarnsAboutSuspendedJobsThenHangsThemUp) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30")) << sh.out;
  sh.line("exit");
  EXPECT_TRUE(sh.expect("jfsh: you have suspended jobs.")) << sh.out;
  // zsh 5.9: the `exit` that only warned has status 0, and a stopped job
  // is left to the kernel's SIGHUP of an orphaned group, without a word.
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st 0")) << sh.out;
  // Another command in between: the next `exit` warns again.
  sh.line("exit");
  EXPECT_TRUE(sh.expect("jfsh: you have suspended jobs.")) << sh.out;
  sh.line("exit");
  int status = -1;
  EXPECT_TRUE(sh.exits(status)) << sh.out;
  EXPECT_EQ(sh.out.find("SIGHUPed"), std::string::npos) << sh.out;
}

TEST(Interactive, ExitAfterJobsGoesAhead) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 &");
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 30")) << sh.out;
  sh.line("exit");
  EXPECT_TRUE(sh.expect("jfsh: warning: 1 jobs SIGHUPed")) << sh.out;
  int status = 0;
  EXPECT_TRUE(sh.exits(status)) << sh.out;
}

TEST(Interactive, ExitTrapRunsWhenTheShellExits) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo bye-now' EXIT");
  sh.line("exit 3");
  EXPECT_TRUE(sh.expect("bye-now")) << sh.out;
  int status = 0;
  ASSERT_TRUE(sh.exits(status)) << sh.out;
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 3);
}

}  // namespace

// ---- M8: the interactive loop ---------------------------------------------------

namespace {

// A $ZDOTDIR holding a .jfshrc, removed afterwards.
struct RcDir {
  std::string path;
  explicit RcDir(std::string_view rc) {
    char tmpl[] = "/tmp/jfsh_rc_XXXXXX";
    path = ::mkdtemp(tmpl);
    std::string file = path + "/.jfshrc";
    if (std::FILE* f = std::fopen(file.c_str(), "w")) {
      std::fwrite(rc.data(), 1, rc.size(), f);
      std::fclose(f);
    }
  }
  ~RcDir() {
    std::string file = path + "/.jfshrc";
    ::unlink(file.c_str());
    ::rmdir(path.c_str());
  }
};

}  // namespace

TEST(Interactive, JfshrcHooksAndPromptReload) {
  RcDir rc("precmd() { print -n '<pre>' }\n"
           "preexec() { print -r -- \"<exec $1>\" }\n");
  Pty sh(rc.path);
  // PROMPT_SP comes before precmd (zsh's preprompt), so precmd's output,
  // which doesn't end in a newline, is where the prompt is drawn, as in
  // zsh 5.9.
  ASSERT_TRUE(sh.expect("\x1b[1m\x1b[7m%")) << sh.out;
  ASSERT_TRUE(sh.expect("\r \r<pre>\r")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("echo hi");
  EXPECT_TRUE(sh.expect("<exec echo hi>")) << sh.out;
  EXPECT_TRUE(sh.expect("hi")) << sh.out;
  EXPECT_TRUE(sh.expect("<pre>")) << sh.out;
  EXPECT_TRUE(sh.expect("% ")) << sh.out;
  // A new $PS1 takes effect at the next prompt (B38).
  sh.line("PS1='new> '");
  EXPECT_TRUE(sh.expect("<pre>")) << sh.out;
  EXPECT_TRUE(sh.expect("new> ")) << sh.out;
  sh.line("exit");
  int st;
  EXPECT_TRUE(sh.exits(st)) << sh.out;
}

TEST(Interactive, LineIsInHistoryWhileItRuns) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo one");
  ASSERT_TRUE(sh.expect("one"));
  sh.line("echo $HISTCMD");
  EXPECT_TRUE(sh.expect("2\r\n")) << sh.out;
  sh.line("r");
  // As zsh 5.9: `r` stays event 3 and reruns line 2 as event 4.
  EXPECT_TRUE(sh.expect("echo $HISTCMD\r\n4")) << sh.out;
  sh.line("fc -l");
  EXPECT_TRUE(sh.expect("    1  echo one\r\n    2  echo $HISTCMD\r\n    3  r\r\n"
                        "    4  echo $HISTCMD\r\n"))
      << sh.out;
}

TEST(Interactive, SchedRunsBeforeThePrompt) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sched +0 echo fired");
  EXPECT_TRUE(sh.expect("fired")) << sh.out;
  EXPECT_TRUE(sh.expect("% ")) << sh.out;
}

// ---- M9: the line editor in the real shell ------------------------------------------

TEST(Interactive, TabCompletionAndHistoryKeys) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  // A name only one command has (`ech` is echo, echotc and echoti, as in
  // zsh, whose autoloadable builtins count).
  sh.line("uniquefn() { echo \"$@\"; }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("uniquef\t");
  // The auto-removable space in bold (zle_highlight's suffix), as zsh.
  ASSERT_TRUE(sh.expect("uniquefn\x1b[1m \x1b[0m")) << sh.out;
  sh.line("first-word");
  EXPECT_TRUE(sh.expect("first-word\r\n")) << sh.out;
  // Ctrl-R finds it again; Enter runs it.
  sh.send("\x12" "first");
  EXPECT_TRUE(sh.expect("bck-i-search: first_")) << sh.out;
  sh.send("\r");
  EXPECT_TRUE(sh.expect("first-word\r\n")) << sh.out;
  // Up arrow, then edit.
  sh.send("\x1b[A\x17" "again\r");
  EXPECT_TRUE(sh.expect("again\r\n")) << sh.out;
}

TEST(Interactive, BangHistoryIsShownThenRun) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo one two");
  ASSERT_TRUE(sh.expect("one two\r\n"));
  sh.line("echo !!:2 !$");
  EXPECT_TRUE(sh.expect("echo two two\r\ntwo two\r\n")) << sh.out;
  sh.line("echo !nosuch");
  EXPECT_TRUE(sh.expect("jfsh: event not found: nosuch")) << sh.out;
  // HIST_VERIFY: the expansion comes back to be edited.
  sh.line("setopt histverify");
  sh.line("echo !!:0x");
  EXPECT_TRUE(sh.expect("% echo setoptx")) << sh.out;
  sh.send("\r");
  EXPECT_TRUE(sh.expect("setoptx\r\n")) << sh.out;
}

TEST(Interactive, RcBindingsAndWidgets) {
  RcDir rc("bindkey -s '^Xh' 'echo from-macro\\n'\n"
           "up() { BUFFER=\"echo ${(U)BUFFER#echo }\" }\nzle -N up\nbindkey '^Xu' up\n");
  Pty sh(rc.path);
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("\x18h");
  EXPECT_TRUE(sh.expect("from-macro\r\n")) << sh.out;
  sh.send("echo shout\x18u\r");
  EXPECT_TRUE(sh.expect("SHOUT\r\n")) << sh.out;
}


// ---- M6 review: zsh 5.9's behaviour through a terminal ----------------------------

namespace {

// A trapped Ctrl-C that kills the foreground job runs the trap, and the
// command line goes on (zsh's update_job).
TEST(InteractiveM6Review, TrappedCtrlCRunsTheTrapAndTheLineGoesOn) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo got-$((1+1))' INT");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  // Wait for the line to be read: a Ctrl-C while it is typed ahead drops it.
  sh.line("for i in 1 2; do sleep 30; echo i-$((i*10)); done; echo st-$?");
  ASSERT_TRUE(sh.expect("st-$?")) << sh.out;
  std::this_thread::sleep_for(300ms);
  // A loaded machine can take a while to run the trap: wait longer per key.
  ASSERT_TRUE(sh.key_until("\x03", "got-2\r\ni-10\r\n", 10, 1500ms)) << sh.out;
  std::this_thread::sleep_for(300ms);
  ASSERT_TRUE(sh.key_until("\x03", "got-2\r\ni-20\r\nst-0\r\n", 10, 1500ms)) << sh.out;
}

// A TRAPINT that returns non-zero ends the line, with its status.
TEST(InteractiveM6Review, TrapIntReturningNonZeroEndsTheLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("TRAPINT() { echo got-$((1+1)); return 1 }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 30; echo not-$((1+1))");
  ASSERT_TRUE(sh.expect("not-$((1+1))")) << sh.out;
  std::this_thread::sleep_for(300ms);
  ASSERT_TRUE(sh.key_until("\x03", "got-2\r\n")) << sh.out;
  sh.line("echo st-$?");
  EXPECT_TRUE(sh.expect("st-1\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("not-2"), std::string::npos) << sh.out;
}

// A pipeline a signal killed part of is reported a process a line.
TEST(InteractiveM6Review, KilledPipelineIsReportedPerProcess) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sh -c 'kill -9 $$' | cat; echo st-$?");
  EXPECT_TRUE(sh.expect("jfsh: killed     sh -c 'kill -9 $$' | \r\n"
                        "jfsh: done       cat\r\n"
                        "st-0\r\n")) << sh.out;
}

// What a command sets with stty lasts, but echo comes back.
TEST(InteractiveM6Review, SttySettingsLastButEchoComesBack) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("stty intr ^X -echo");
  sh.line("stty -a | grep -o 'intr = ^.'; stty -a | grep -c -- ' -echo '");
  EXPECT_TRUE(sh.expect("intr = ^X\r\n0\r\n")) << sh.out;
  sh.line("stty sane");
}

// `fg %-` shows the job's mark before it became current.
TEST(InteractiveM6Review, FgShowsTheMarkTheJobHad) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 &");
  sh.line("sleep 31 &");
  ASSERT_TRUE(sh.expect("[2] ")) << sh.out;
  sh.line("fg %-");
  EXPECT_TRUE(sh.expect("[1]  - running    sleep 30\r\n")) << sh.out;
  std::this_thread::sleep_for(200ms);
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30")) << sh.out;
  sh.line("kill -9 %1 %2");
  EXPECT_TRUE(sh.expect("killed")) << sh.out;
}

// Signals ignored when an interactive shell starts are not passed on,
// SIGHUP (nohup) included.
TEST(InteractiveM6Review, SignalsIgnoredAtStartAreNotPassedOn) {
  struct sigaction ign{}, old_usr1{}, old_hup{};
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  ::sigaction(SIGUSR1, &ign, &old_usr1);
  ::sigaction(SIGHUP, &ign, &old_hup);
  Pty sh;
  ::sigaction(SIGUSR1, &old_usr1, nullptr);
  ::sigaction(SIGHUP, &old_hup, nullptr);
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sh -c 'kill -USR1 $$; echo alive'; echo st-$?");
  EXPECT_TRUE(sh.expect("st-" + std::to_string(128 + SIGUSR1) + "\r\n")) << sh.out;
  sh.line("sh -c 'kill -HUP $$; echo alive'; echo st-$?");
  EXPECT_TRUE(sh.expect("st-" + std::to_string(128 + SIGHUP) + "\r\n")) << sh.out;
  sh.line("[[ -o hup ]]; echo hup-$?");
  EXPECT_TRUE(sh.expect("hup-0\r\n")) << sh.out;
}

// A SIGCHLD ignored at start keeps the shell's handler: jobs are reported.
TEST(InteractiveM6Review, SigchldIgnoredAtStartStillReportsJobs) {
  struct sigaction ign{}, old{};
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  ::sigaction(SIGCHLD, &ign, &old);
  Pty sh;
  ::sigaction(SIGCHLD, &old, nullptr);
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 0.2 &");
  ASSERT_TRUE(sh.expect("[1] ")) << sh.out;
  std::this_thread::sleep_for(500ms);
  sh.line("echo x-$((1+1))");
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0.2")) << sh.out;
  EXPECT_TRUE(sh.expect("x-2\r\n")) << sh.out;
}

// Only Ctrl-C owes a newline before the prompt (the terminal echoed ^C
// without one); Ctrl-\ and a TRAPINT that ends the line don't.
TEST(InteractiveM6Review, NoBlankLineAfterQuitOrATrapThatEndsTheLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30; echo next");
  ASSERT_TRUE(sh.expect("echo next")) << sh.out;
  std::this_thread::sleep_for(300ms);
  // (`quit (core dumped)  sleep 30' where the system keeps one.)
  ASSERT_TRUE(sh.key_until("\x1c", "  sleep 30\r\n")) << sh.out;
  EXPECT_NE(sh.out.find(": quit "), std::string::npos) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_EQ(sh.out.find("sleep 30\r\n\r\n"), std::string::npos) << sh.out;
  sh.line("TRAPINT() { echo t-$((1+1)); return 3 }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 31");
  ASSERT_TRUE(sh.expect("sleep 31")) << sh.out;
  std::this_thread::sleep_for(300ms);
  ASSERT_TRUE(sh.key_until("\x03", "t-2\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_EQ(sh.out.find("t-2\r\n\r\n"), std::string::npos) << sh.out;
}

}  // namespace

namespace {

// `trap - INT` and `trap - HUP` inside their own trap: SIGINT then ends the
// trap and the line ($? 1), SIGHUP ends the shell after the trap, with 1.
// Neither kills the shell outright.
TEST(InteractiveM6Review, AResetIntOrHupInItsOwnTrapIsTheShellsOwn) {
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("trap 'echo t-$((1+1)); trap - INT; kill -INT $$; echo after-$((1+1))' INT");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("kill -INT $$; echo next-$((1+1))");
    EXPECT_TRUE(sh.expect("t-2\r\n")) << sh.out;
    sh.line("echo alive-$?");
    EXPECT_TRUE(sh.expect("alive-1\r\n")) << sh.out;
    EXPECT_EQ(sh.out.find("after-2"), std::string::npos) << sh.out;
    EXPECT_EQ(sh.out.find("next-2"), std::string::npos) << sh.out;
  }
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("trap 'echo t-$((1+1)); trap - HUP; kill -HUP $$; echo after-$((1+1))' HUP");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("kill -HUP $$; echo next-$((1+1))");
    EXPECT_TRUE(sh.expect("after-2\r\n")) << sh.out;
    int status = -1;
    ASSERT_TRUE(sh.exits(status)) << sh.out;
    ASSERT_TRUE(WIFEXITED(status)) << sh.out;
    EXPECT_EQ(WEXITSTATUS(status), 1);
  }
}

// Ctrl-C killing a job inside the INT trap: the trap goes on (zsh's
// ZSIG_IGNORED), with no extra newline.
TEST(InteractiveM6Review, CtrlCInsideTheIntTrapLetsItFinish) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo int-$((1+1)); sleep 30; echo done-$((1+1))' INT");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 31");
  ASSERT_TRUE(sh.expect("sleep 31")) << sh.out;
  std::this_thread::sleep_for(300ms);
  ASSERT_TRUE(sh.key_until("\x03", "int-2\r\n")) << sh.out;
  std::this_thread::sleep_for(300ms);
  ASSERT_TRUE(sh.key_until("\x03", "^Cdone-2\r\n")) << sh.out;
}

}  // namespace

namespace {

// An untrapped `kill -INT $$` ends the line with 130 and no blank line.
TEST(InteractiveM6Review, KillIntToTheShellGives130) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("kill -INT $$; echo no-$((1+1))");
  sh.line("echo a-$?");
  EXPECT_TRUE(sh.expect("a-130\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("no-2"), std::string::npos) << sh.out;
  EXPECT_EQ(sh.out.find("$((1+1))\r\n\r\n"), std::string::npos) << sh.out;
}

// A trap that fails at the prompt ends its line with a newline of its own,
// then the prompt comes again (zsh's trashzle and errflag reset).
TEST(InteractiveM6Review, AFailedTrapAtThePromptEndsItsLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("TRAPUSR1() { echo trapped; return 3 }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  ::kill(sh.pid, SIGUSR1);
  EXPECT_TRUE(sh.expect("trapped\r\n\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("echo st-$?");
  EXPECT_TRUE(sh.expect("st-")) << sh.out;
}

// A trap's `return` at the prompt ends there, with a newline of its own:
// the next line runs, and $? is the trap's status (zsh 5.9).
TEST(InteractiveM6Review, ATrapReturnAtThePromptEndsThere) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo trapped; return 3' USR1");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  ::kill(sh.pid, SIGUSR1);
  EXPECT_TRUE(sh.expect("trapped\r\n\r\n")) << sh.out;
  sh.line("echo one-$?");
  EXPECT_TRUE(sh.expect("one-3\r\n")) << sh.out;
  sh.line("echo two-$?");
  EXPECT_TRUE(sh.expect("two-0\r\n")) << sh.out;
}

// A trap's `return` in a typed line ends the line with the status of the
// builtin it ran in (zsh 5.9: `kill`'s 0).
TEST(InteractiveM6Review, ATrapReturnInALineKeepsTheBuiltinsStatus) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo in; return 4' USR1");
  sh.line("kill -USR1 $$; echo no-$((1+1))");
  sh.line("echo st-$?");
  EXPECT_TRUE(sh.expect("st-0\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("no-2"), std::string::npos) << sh.out;
}

// SIGHUP while a foreground job runs: the shell goes at once, SIGHUPs the
// job and says so, with status 1.
TEST(InteractiveM6Review, HangupDuringAForegroundJobExitsAtOnce) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 31");
  ASSERT_TRUE(sh.expect("sleep 31")) << sh.out;
  std::this_thread::sleep_for(300ms);
  ::kill(sh.pid, SIGHUP);
  int status = -1;
  ASSERT_TRUE(sh.exits(status, 3000ms)) << sh.out;
  EXPECT_NE(sh.out.find("jfsh: warning: 1 jobs SIGHUPed"), std::string::npos) << sh.out;
  ASSERT_TRUE(WIFEXITED(status)) << sh.out;
  EXPECT_EQ(WEXITSTATUS(status), 1);
}

}  // namespace

namespace {

// read -k and -q read the terminal a character at a time (zsh's
// setcbreak), still echoing what is typed.
TEST(InteractiveM7Review, ReadKAndQEchoWhatIsTyped) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("read -k 2 x");
  ASSERT_TRUE(sh.expect("read -k 2 x")) << sh.out;
  std::this_thread::sleep_for(300ms);
  sh.send("ab");
  // Echoed by the terminal before anything else is sent.
  EXPECT_TRUE(sh.expect("ab")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("read -q 'y?ok? '");
  ASSERT_TRUE(sh.expect("\nok?")) << sh.out;
  std::this_thread::sleep_for(300ms);
  sh.send("n");
  EXPECT_TRUE(sh.expect(" n")) << sh.out;
  sh.line("echo x-$x y-$y");
  EXPECT_TRUE(sh.expect("x-ab y-n\r\n")) << sh.out;
}

// fc's messages as zsh's, which name fc for history and r too.
TEST(InteractiveM7Review, FcMessagesAndMatching) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo one");
  ASSERT_TRUE(sh.expect("one\r\n")) << sh.out;
  sh.line("echo two");
  ASSERT_TRUE(sh.expect("two\r\n")) << sh.out;
  sh.line("fc -l 100");
  EXPECT_TRUE(sh.expect("fc: no such event: 100\r\n")) << sh.out;
  sh.line("r nosuch");
  EXPECT_TRUE(sh.expect("fc: event not found: nosuch\r\n")) << sh.out;
  sh.line("fc -l 1 2 3");
  EXPECT_TRUE(sh.expect("fc: too many arguments\r\n")) << sh.out;
  sh.line("fc -lm 'echo t*'");
  EXPECT_TRUE(sh.expect("    2  echo two\r\n")) << sh.out;
  // -m matching nothing, listed or run (zsh's fclist).
  sh.line("fc -l -m 'zz*' 1; echo rc-$?");
  EXPECT_TRUE(sh.expect("fc: no matching events found\r\nrc-1\r\n")) << sh.out;
  sh.line("fc -e - -m 'zz*' 1; echo rc-$?");
  EXPECT_TRUE(sh.expect("fc: no matching events found\r\nrc-1\r\n")) << sh.out;
}

// pushd alone with an empty stack goes home and prints the stack, as
// zsh's cd_get_dest; chpwd runs for it.
TEST(InteractiveM7Review, PushdAloneWithAnEmptyStackGoesHome) {
  char tmpl[] = "/tmp/jfsh_m7_XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string d = tmpl;
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("mkdir " + d + "/h; HOME=" + d + "/h; cd " + d);
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("chpwd() { echo hook-${PWD##*/} }; pushd; echo st-$?");
    EXPECT_TRUE(sh.expect("~ ")) << sh.out;
    EXPECT_TRUE(sh.expect("hook-h\r\nst-0\r\n")) << sh.out;
  }
  std::error_code ec;
  std::filesystem::remove_all(d, ec);
}

// ---- M8 review: zsh 5.9's output for the same keystrokes -------------------------

// `r` stays in the history and what it reruns comes after it, run at once
// (zsh's fc: stuff() and loop()); a first `history` lists itself.
TEST(InteractiveM8Review, RerunKeepsItsLineAndHistoryListsItself) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("history");
  EXPECT_TRUE(sh.expect("    1  history\r\n")) << sh.out;
  sh.line("echo one");
  ASSERT_TRUE(sh.expect("one\r\n")) << sh.out;
  sh.line("r; echo after");
  EXPECT_TRUE(sh.expect("echo one\r\none\r\nafter\r\n")) << sh.out;
  sh.line("fc -l");
  EXPECT_TRUE(sh.expect("    1  history\r\n    2  echo one\r\n    3  r; echo after\r\n"
                        "    4  echo one\r\n")) << sh.out;
}

// preexec's $2 and $3 are the parsed line, on one line and in full.
TEST(InteractiveM8Review, PreexecGetsTheParsedLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("preexec() { print -r -- \"1[$1]\"; print -r -- \"2[$2]\"; print -r -- \"3[$3]\" }");
  sh.line("for i in 1; do echo $i; done");
  EXPECT_TRUE(sh.expect("1[for i in 1; do echo $i; done]\r\n2[for i in 1; do; echo $i; done]\r\n"
                        "3[for i in 1\r\ndo\r\n\techo $i\r\ndone]\r\n1\r\n")) << sh.out;
}

// $LINENO counts the lines read; a function counts from its definition.
TEST(InteractiveM8Review, LinenoAndVerbose) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo L$LINENO");
  ASSERT_TRUE(sh.expect("L1\r\n")) << sh.out;
  sh.line("echo L$LINENO");
  EXPECT_TRUE(sh.expect("L2\r\n")) << sh.out;
  sh.line("f() { echo F$LINENO; }; f");
  EXPECT_TRUE(sh.expect("F0\r\n")) << sh.out;
  sh.line("set -v");
  sh.line("echo V$((1))");
  EXPECT_TRUE(sh.expect("echo V$((1))\r\nV1\r\n")) << sh.out;
}

// IGNORE_EOF: each Ctrl-D says how to leave; the tenth leaves.
TEST(InteractiveM8Review, IgnoreEofAndLogout) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("logout");
  EXPECT_TRUE(sh.expect("logout: not login shell\r\n")) << sh.out;
  sh.line("setopt ignoreeof");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  for (int i = 0; i < 9; ++i) {
    std::this_thread::sleep_for(100ms);
    sh.send("\x04");
    ASSERT_TRUE(sh.expect("jfsh: use 'exit' to exit.\r\n")) << i << sh.out;
  }
  int st = 0;
  EXPECT_FALSE(sh.exits(st, 300ms)) << sh.out;
  sh.send("\x04");
  ASSERT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_TRUE(WIFEXITED(st) and WEXITSTATUS(st) == 0) << st;
}

// A login shell's logout file sees $? as it was before `exit`, and an
// `exit` in it sets the shell's status (zsh's zexit).
TEST(InteractiveM8Review, LogoutFileStatus) {
  char tmpl[] = "/tmp/jfsh_m8_XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string d = tmpl;
  std::ofstream(d + "/.jfshenv") << ":\n";
  std::ofstream(d + "/.jfsh_logout") << "echo LO $?; exit 7\n";
  {
    Pty sh(d, "-l");
    ASSERT_TRUE(sh.expect("% "));
    sh.line("exit 4");
    EXPECT_TRUE(sh.expect("LO 0\r\n")) << sh.out;
    int st = 0;
    ASSERT_TRUE(sh.exits(st)) << sh.out;
    EXPECT_TRUE(WIFEXITED(st) and WEXITSTATUS(st) == 7) << st;
  }
  std::filesystem::remove_all(d);
}

// Without RCS (-f) the history file is neither read nor written.
TEST(InteractiveM8Review, NoHistoryFileWithoutRcs) {
  char tmpl[] = "/tmp/jfsh_m8_XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string d = tmpl;
  {
    Pty sh(d, "-f");
    ASSERT_TRUE(sh.expect("% "));
    sh.line("HISTFILE=" + d + "/h; SAVEHIST=10");
    sh.line("echo saved");
    ASSERT_TRUE(sh.expect("saved\r\n")) << sh.out;
    sh.line("exit");
    int st = 0;
    ASSERT_TRUE(sh.exits(st)) << sh.out;
  }
  EXPECT_FALSE(std::filesystem::exists(d + "/h"));
  std::filesystem::remove_all(d);
}

// preexec's $1 is the line read, also when the history drops it.
TEST(InteractiveM8Review, PreexecGetsTheLineTheHistoryDrops) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt histignoredups histignorespace; preexec() { print -r -- \"1[$1]\" }");
  sh.line("echo a");
  ASSERT_TRUE(sh.expect("1[echo a]\r\na\r\n")) << sh.out;
  sh.line("echo a");
  EXPECT_TRUE(sh.expect("1[echo a]\r\na\r\n")) << sh.out;
  sh.line(" echo sp");
  EXPECT_TRUE(sh.expect("1[ echo sp]\r\nsp\r\n")) << sh.out;
}

// `jfsh > file` on a terminal: the line editor draws on the terminal (zsh's
// SHTTY), and only the commands' output goes to the file.
TEST(InteractiveM8Review, EditorUsesTheTerminalWhenStdoutIsAFile) {
  char tmpl[] = "/tmp/jfsh_m8_XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string d = tmpl;
  std::string file = d + "/out";
  int fd = -1;
  pid_t pid = ::forkpty(&fd, nullptr, nullptr, nullptr);
  if (pid == 0) {
    int o = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(o, 1);
    ::close(o);
    ::setenv("PS1", "P> ", 1);
    ::setenv("TERM", "xterm", 1);
    ::setenv("ZDOTDIR", "/nonexistent/jfsh-test-zdotdir", 1);
    ::unsetenv("HISTFILE");
    ::execl(JFSH_BINARY, JFSH_BINARY, "--norouter", "-f", static_cast<char*>(nullptr));
    _exit(127);
  }
  std::string got;
  auto pump = [&](std::chrono::milliseconds t, std::string_view until) {
    auto end = std::chrono::steady_clock::now() + t;
    while (std::chrono::steady_clock::now() < end and got.find(until) == std::string::npos) {
      struct pollfd p{fd, POLLIN, 0};
      if (::poll(&p, 1, 20) <= 0) continue;
      char buf[4096];
      ssize_t n = ::read(fd, buf, sizeof buf);
      if (n <= 0) break;
      got.append(buf, static_cast<std::size_t>(n));
    }
  };
  pump(5000ms, "P> ");
  EXPECT_NE(got.find("P> "), std::string::npos) << got;
  EXPECT_EQ(::write(fd, "echo hi\n", 8), 8);
  pump(3000ms, "hi\r\n");
  EXPECT_EQ(::write(fd, "exit\n", 5), 5);
  int st = 0;
  bool reaped = false;
  for (int i = 0; i < 100 and not reaped; ++i) {
    pump(50ms, "\x01");
    reaped = ::waitpid(pid, &st, WNOHANG) == pid;
  }
  if (not reaped) {
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &st, 0);
  }
  ::close(fd);
  std::ifstream f(file);
  std::string written((std::istreambuf_iterator<char>(f)), {});
  EXPECT_EQ(written, "hi\n");
  std::filesystem::remove_all(d);
}

// The shell's terminal fd is its own (zsh's FDT_INTERNAL): a redirection
// can't use it and `{fd}>&-` won't close it.
TEST(InteractiveM8Review, TheShellsTerminalFdIsInternal) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo hi10 >&10; echo st=$?");
  EXPECT_TRUE(sh.expect("10: bad file descriptor\r\nst=1\r\n")) << sh.out;
  sh.line("fd=10; exec {fd}>&-; echo st=$?");
  EXPECT_TRUE(sh.expect("file descriptor 10 used by shell, not closed\r\nst=1\r\n")) << sh.out;
  sh.line("echo alive");
  EXPECT_TRUE(sh.expect("alive\r\n")) << sh.out;
}

// Ctrl-C at the prompt or at PS2 leaves $? 130; a trapped one doesn't.
TEST(InteractiveM8Review, CtrlCAtThePromptSetsStatus) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("true");
  ASSERT_TRUE(sh.expect("% "));
  std::this_thread::sleep_for(200ms);
  sh.send("abc");
  std::this_thread::sleep_for(200ms);
  sh.send("\x03");
  std::this_thread::sleep_for(200ms);
  sh.line("echo st=$?");
  EXPECT_TRUE(sh.expect("st=130\r\n")) << sh.out;
  sh.line("if true");
  ASSERT_TRUE(sh.expect("> ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("\x03");
  std::this_thread::sleep_for(200ms);
  sh.line("echo st3=$?");
  EXPECT_TRUE(sh.expect("st3=130\r\n")) << sh.out;
  // send-break (^G) ends the line with 1 unless $? already says so.
  sh.line("true");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("abc\x07");
  std::this_thread::sleep_for(200ms);
  sh.line("echo st4=$?");
  EXPECT_TRUE(sh.expect("st4=1\r\n")) << sh.out;
  sh.line("(exit 5)");
  std::this_thread::sleep_for(200ms);
  sh.send("abc\x07");
  std::this_thread::sleep_for(200ms);
  sh.line("echo st5=$?");
  EXPECT_TRUE(sh.expect("st5=5\r\n")) << sh.out;
}

// With INT ignored the interrupt key does nothing; trapped, its trap runs
// and the line goes on, unless a TRAPINT returns non-zero, which ends the
// line with that status (zsh's SIGINT handler and dotrap).
TEST(InteractiveM8Review, CtrlCAtThePromptRunsTheIntTrap) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap '' INT; true");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("echo a");
  sh.send("\x03");
  std::this_thread::sleep_for(300ms);
  sh.line("b; echo st=$?");
  EXPECT_TRUE(sh.expect("ab\r\nst=0\r\n")) << sh.out;
  sh.line("trap 'echo T' INT; false");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("\x03");
  EXPECT_TRUE(sh.expect("T\r\n")) << sh.out;
  std::this_thread::sleep_for(300ms);
  sh.line("echo st2=$?");
  EXPECT_TRUE(sh.expect("st2=1\r\n")) << sh.out;
  sh.line("trap - INT; TRAPINT() { echo TI $1; return 3 }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("yz");
  sh.send("\x03");
  EXPECT_TRUE(sh.expect("TI 2")) << sh.out;
  std::this_thread::sleep_for(300ms);
  sh.line("echo st3=$?");
  EXPECT_TRUE(sh.expect("st3=3\r\n")) << sh.out;
}

// An `exit` in the INT trap at the prompt leaves at once, with nothing
// typed after the Ctrl-C.  As zsh 5.9's zexit from the signal handler, the
// history is saved and the EXIT trap runs, but a login shell reads no
// logout file and zshexit doesn't run (EX, status 3).
TEST(InteractiveM8Review, ExitInTheIntTrapAtThePromptLeavesAtOnce) {
  char tmpl[] = "/tmp/jfsh_m8_XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string d = tmpl;
  std::ofstream(d + "/.jfshrc") << "HISTFILE=" << d << "/hf; SAVEHIST=10\n";
  std::ofstream(d + "/.jfsh_logout") << "echo LOGOUT\n";
  {
    Pty sh(d, "-l");
    ASSERT_TRUE(sh.expect("% "));
    sh.line("zshexit() { echo Z$((6*7)) }; trap 'echo EX' EXIT; trap 'exit 3' INT");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    std::this_thread::sleep_for(200ms);
    sh.send("abc");
    sh.send("\x03");
    EXPECT_TRUE(sh.expect("EX\r\n")) << sh.out;
    int st = 0;
    ASSERT_TRUE(sh.exits(st)) << sh.out;
    EXPECT_TRUE(WIFEXITED(st));
    EXPECT_EQ(WEXITSTATUS(st), 3);
    EXPECT_EQ(sh.out.find("LOGOUT"), std::string::npos) << sh.out;
    EXPECT_EQ(sh.out.find("Z42"), std::string::npos) << sh.out;
  }
  std::ifstream hf(d + "/hf");
  std::string saved((std::istreambuf_iterator<char>(hf)), std::istreambuf_iterator<char>());
  EXPECT_NE(saved.find("trap 'exit 3' INT"), std::string::npos) << saved;
  std::filesystem::remove_all(d);
}

// Ctrl-C in vared goes through the INT trap as at the prompt (zsh 5.9):
// untrapped it ends the command line with $? 130; a trap that returns
// ends it with that status; a trap that doesn't break lets editing go on.
// (The waits read what comes meanwhile: vared's tcsetattr(TCSADRAIN)
// waits until what was written has been read, and a ^C before it is the
// terminal's SIGINT.)
TEST(InteractiveM8Review, CtrlCInVaredRunsTheIntTrap) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.pump(200ms);
  sh.line("x=abc; vared x; echo st=$? x=$x");
  ASSERT_TRUE(sh.expect("abc")) << sh.out;
  sh.pump(300ms);
  sh.send("d");
  sh.send("\x03");
  sh.pump(300ms);
  sh.line("echo s1=$? x=$x");
  EXPECT_TRUE(sh.expect("s1=130 x=abc\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("st=1"), std::string::npos) << sh.out;   // the rest didn't run
  sh.line("trap 'echo T' INT; x=abc; vared x; echo st=$? x=$x");
  sh.pump(300ms);
  sh.send("d");
  sh.send("\x03");
  EXPECT_TRUE(sh.expect("T")) << sh.out;
  sh.pump(300ms);
  sh.send("\r");
  EXPECT_TRUE(sh.expect("st=0 x=abcd\r\n")) << sh.out;
  sh.line("trap - INT; TRAPINT() { return 6 }; vared x; echo st=$?");
  sh.pump(300ms);
  sh.send("\x03");
  sh.pump(300ms);
  sh.line("echo s2=$?");
  EXPECT_TRUE(sh.expect("s2=6\r\n")) << sh.out;
  // In a loop the trap's status stays; untrapped, the loop ends with 1,
  // as after an error (zsh's execfor and execwhile).
  sh.pump(200ms);
  sh.line("for i in 1 2; do vared x; echo i=$i; done");
  sh.pump(500ms);
  sh.send("\x03");
  sh.pump(300ms);
  sh.line("echo s3=$?");
  EXPECT_TRUE(sh.expect("s3=6\r\n")) << sh.out;
  sh.pump(200ms);
  sh.line("unfunction TRAPINT; while true; do vared x; done");
  sh.pump(500ms);
  sh.send("\x03");
  sh.pump(300ms);
  sh.line("echo s4=$?");
  EXPECT_TRUE(sh.expect("s4=1\r\n")) << sh.out;
  sh.pump(200ms);
  sh.line("f() { for i in 1; do vared x; done }; f");
  sh.pump(500ms);
  sh.send("\x03");
  sh.pump(300ms);
  sh.line("echo s5=$?");
  EXPECT_TRUE(sh.expect("s5=1\r\n")) << sh.out;
}

// At end of input the EXIT trap sees the line after the last one read; and
// preexec's $1 is the line as HIST_REDUCE_BLANKS keeps it.
TEST(InteractiveM8Review, LinenoAtEofAndReducedBlanks) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt histreduceblanks; preexec() { print -r -- \"1[$1]\" }");
  sh.line("echo \"a  b\"   c   ");
  EXPECT_TRUE(sh.expect("1[echo \"a  b\" c]\r\na  b c\r\n")) << sh.out;
  sh.line("trap 'echo T $LINENO' EXIT");
  sh.line(":");
  ASSERT_TRUE(sh.expect("1[:]\r\n")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("\x04");
  EXPECT_TRUE(sh.expect("T 5\r\n")) << sh.out;
  int st = 0;
  EXPECT_TRUE(sh.exits(st)) << sh.out;
}


// ---- M15 review ----------------------------------------------------------------------
// Expected output from zsh 5.9 (`zsh -f -i`) on a pty.

// What an interactive shell reads as its commands needs
// INTERACTIVE_COMMENTS for a `#` to start a comment; a sourced file and
// an eval'd string don't (compinit reading its dump).
TEST(InteractiveM15Review, CommentsInSourcedFilesAndEval) {
  char tmpl[] = "/tmp/jfsh-m15-XXXXXX";
  ASSERT_NE(::mkdtemp(tmpl), nullptr);
  std::string f = std::string(tmpl) + "/c.zsh";
  std::ofstream(f) << "#files: 3 version: 5.9\necho sourced-ok # trailing\n";
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line(". " + f);
  EXPECT_TRUE(sh.expect("\r\nsourced-ok\r\n")) << sh.out;
  sh.line("eval '# c'$'\\n''echo ok2'");
  EXPECT_TRUE(sh.expect("\r\nok2\r\n")) << sh.out;
  sh.line("echo a # b");
  EXPECT_TRUE(sh.expect("\r\na # b\r\n")) << sh.out;
  std::filesystem::remove_all(tmpl);
}

// A message while the line is being edited goes below it, the line
// drawn again after it (zsh's zwarning trashes the line).
TEST(InteractiveM15Review, MessagesGoBelowTheLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("f() { : nosuch*; compadd foo }; zle -C cw complete-word f; bindkey '^Xa' cw");
  ASSERT_TRUE(sh.expect("% "));
  sh.send("x f\x18" "a");
  EXPECT_TRUE(sh.expect("f: no matches found: nosuch*\r\n")) << sh.out;
  // Not on the line's row, after its text.
  EXPECT_EQ(sh.out.find("x ff: no matches"), std::string::npos) << sh.out;
}

// Tab with only blanks before it: the completion function says whether a
// tab goes in (compstate[insert] starts with `tab`).
TEST(InteractiveM15Review, TabOnAnEmptyLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("f() { got=$compstate[insert]; compadd foo }; zle -C cw complete-word f; "
          "bindkey '^I' cw");
  ASSERT_TRUE(sh.expect("% "));
  sh.send("\t\n");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("print -r -- \"[$got]\"");
  EXPECT_TRUE(sh.expect("[tab automenu-unambiguous]")) << sh.out;
}

// zsh/zle's boot sets $zle_bracketed_paste (before the startup files, on
// any terminal); each line turns bracketed paste on with it and off.
TEST(InteractiveM16b, ZleBracketedPasteIsSet) {
  Pty sh;
  ASSERT_TRUE(sh.expect("\x1b[?2004h")) << sh.out;
  sh.line("print -r -- ${(t)zle_bracketed_paste} ${(V)zle_bracketed_paste}");
  EXPECT_TRUE(sh.expect("\x1b[?2004l")) << sh.out;
  EXPECT_TRUE(sh.expect("array ^[[?2004h ^[[?2004l")) << sh.out;
  sh.line("unset zle_bracketed_paste");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("echo done");
  ASSERT_TRUE(sh.expect("done\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("\x1b[?2004h", sh.out.find("echo done")), std::string::npos) << sh.out;
}

// zsh/sched's events run while the editor waits for a key (checksched as
// a timed function): a -o one puts the line aside first, and the line is
// drawn again below what it wrote.
TEST(InteractiveM16d, SchedRunsWhileTheEditorWaits) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("zmodload zsh/sched; sched -o +1 echo fired-o");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("abc");
  ASSERT_TRUE(sh.expect("abc")) << sh.out;
  // (Below the line, nothing cleared where nothing was drawn; then all
  // drawn again from there, as zsh's trashzle and zrefresh.)
  EXPECT_TRUE(sh.expect("\r\r\nfired-o\r\n", 4000ms)) << sh.out;
  EXPECT_TRUE(sh.expect("\x1b[0m\x1b[27m\x1b[24m\x1b[J% abc")) << sh.out;
  sh.send("\x15" "echo done\r");
  EXPECT_TRUE(sh.expect("done\r\n")) << sh.out;
  sh.line("sched");
  EXPECT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_EQ(sh.out.find("fired-o", sh.out.find("done\r\n")), std::string::npos) << sh.out;
}

}  // namespace

// ---- M9 review --------------------------------------------------------------
//
// Expected values from zsh -f -i in a pty (scratchpad m9/p/p_m8h.py and
// p_bang.py).

// zsh's history expansion leaves a here-document's body alone.
TEST(InteractiveM9Review, BangInAHereDocumentStays) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo a1");
  ASSERT_TRUE(sh.expect("a1\r\n")) << sh.out;
  sh.line("cat <<E");
  sh.line("x !! y");
  sh.line("E");
  EXPECT_TRUE(sh.expect("\r\nx !! y\r\n")) << sh.out;
}

// A trap run at the interrupt key writes where the cursor is, and an
// `exit` there leaves the screen as it is (zsh's handler doesn't redraw).
TEST(InteractiveM9Review, ExitInATrapAtThePromptLeavesTheScreen) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo TR; exit 3' INT; trap 'echo EX' EXIT");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("abc");
  ASSERT_TRUE(sh.expect("abc")) << sh.out;
  sh.send("\x03");
  EXPECT_TRUE(sh.expect("TR\r\n\r\nEX\r\n")) << sh.out;
  EXPECT_NE(sh.out.find("abcTR"), std::string::npos) << sh.out;
  int st = 0;
  ASSERT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_EQ(WEXITSTATUS(st), 3);
}

// $TMOUT: SIGALRM when no line comes in time; its trap can exit.
TEST(InteractiveM9Review, TmoutSendsAlrmAtThePrompt) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("TMOUT=1; trap 'echo AL; exit 4' ALRM");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_TRUE(sh.expect("AL\r\n", 4000ms)) << sh.out;
  int st = 0;
  ASSERT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_EQ(WEXITSTATUS(st), 4);
}

// which-command and run-help run the alias of their own name (zsh's
// processcmd), with the line pushed for the next prompt.
TEST(InteractiveM9Review, WhichCommandRunsItsName) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("alias which-command='echo WC'");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("ls -l");
  sh.send("\x1b?");
  EXPECT_TRUE(sh.expect("WC ls\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("% ls -l")) << sh.out;
}

// ---- M9 review, round 1 ------------------------------------------------------
//
// Expected values from zsh -f -i in a pty (scratchpad m9rv1/p/r1.py, r2.py,
// r8.py and m9rv1/p2_*.py).

// A subshell of an interactive shell takes SIGALRM's default action: the
// interactive shell's $TMOUT handler isn't its.
TEST(InteractiveM9Review, SubshellsDieOfAlrm) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("(sh -c 'kill -ALRM $PPID'; echo sub $?); echo after $?");
  EXPECT_TRUE(sh.expect("after 142\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("sub 0"), std::string::npos) << sh.out;
  sh.line("x=$(sh -c 'kill -ALRM $PPID'; echo in); echo \"cs [$x] $?\"");
  EXPECT_TRUE(sh.expect("cs [] 142\r\n")) << sh.out;
}

// $TMOUT counts for every read the editor does: at PS2 the shell times out
// (no parse error for the unfinished command), and in vared.
TEST(InteractiveM9Review, TmoutAtEveryEditorRead) {
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("TMOUT=1");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("if true");
    EXPECT_TRUE(sh.expect("jfsh: timeout\r\n", 5000ms)) << sh.out;
    int st = 0;
    ASSERT_TRUE(sh.exits(st)) << sh.out;
    EXPECT_EQ(WEXITSTATUS(st), 14);
    EXPECT_EQ(sh.out.find("parse error"), std::string::npos) << sh.out;
  }
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("TMOUT=1; x=a; vared x");
    EXPECT_TRUE(sh.expect("jfsh: timeout\r\n", 5000ms)) << sh.out;
    int st = 0;
    ASSERT_TRUE(sh.exits(st)) << sh.out;
    EXPECT_EQ(WEXITSTATUS(st), 14);
  }
}

// Bang history keeps the quoting of the lines before (zsh's lexer state).
TEST(InteractiveM9Review, BangKeepsQuotesAcrossLines) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo a");
  ASSERT_TRUE(sh.expect("a\r\n")) << sh.out;
  sh.line("echo 'x");
  sh.line("!! y'");
  EXPECT_TRUE(sh.expect("x\r\n!! y\r\n")) << sh.out;
  sh.line("echo b \\");
  sh.line("^y^Y");
  EXPECT_TRUE(sh.expect("b echo x\r\n!! Y\r\n")) << sh.out;
}

// vared -M and -m link main and vicmd for the edit (zsh's savekeymap), and
// a vi insert at its start is one undo step.
TEST(InteractiveM9Review, VaredKeymapsAndViUndo) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("x=ab; vared -M vicmd x; echo \"[$x]\"");
  std::this_thread::sleep_for(200ms);
  sh.send("0x\r");
  EXPECT_TRUE(sh.expect("[b]\r\n")) << sh.out;
  sh.line("bindkey -lL main");
  EXPECT_TRUE(sh.expect("bindkey -A emacs main\r\n")) << sh.out;
  sh.line("x=ab; vared -M nosuch x; echo \"[$x]\"");
  EXPECT_TRUE(sh.expect("vared: no such keymap: nosuch")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("Q\r");
  EXPECT_TRUE(sh.expect("[abQ]\r\n")) << sh.out;
  sh.line("bindkey -v; KEYTIMEOUT=1");
  sh.line("x=ab; vared x; echo \"[$x]\"");
  std::this_thread::sleep_for(200ms);
  sh.send("cd\x1b");
  std::this_thread::sleep_for(200ms);
  sh.send("u\r");
  EXPECT_TRUE(sh.expect("[ab]\r\n")) << sh.out;
}

// A trap run while the editor reads sees the last widget a key ran
// (zsh's bindk) in $WIDGET, and the line in $BUFFER.
TEST(InteractiveM9Review, TrapSeesTheLastWidget) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'print -r -- \"<$WIDGET|$BUFFER>\"' USR1");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("(sleep 1; kill -USR1 $$) &!");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  std::this_thread::sleep_for(200ms);
  sh.send("abc\x02");
  EXPECT_TRUE(sh.expect("<backward-char|abc>", 4000ms)) << sh.out;
}

// fc's string events start below the newest entry (hcomsearch) and the
// line being run keeps its number (curline): in a function that adds an
// entry with print -s, the listing runs to that entry.
TEST(InteractiveM9Review, FcStringEventsAndTheCurrentLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo a");
  sh.line("echo b");
  sh.line("f() { print -s 'echo z'; fc -l echo; }; f");
  EXPECT_TRUE(sh.expect("    2  echo b\r\n    3  f() { print -s 'echo z'; fc -l echo; }; f\r\n"
                        "    4  echo z\r\n")) << sh.out;
}

// `wait` reports the job it saw end, before the CHLD trap runs, as zsh.
TEST(InteractiveM14Review, WaitReportsTheJobThatEnded) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo chld' CHLD; sleep 0.2 & wait; echo after");
  EXPECT_TRUE(sh.expect("+ done       sleep 0.2\r\nchld\r\nafter")) << sh.out;
  sh.line("trap - CHLD; sleep 0.2 & wait $!; echo after2");
  EXPECT_TRUE(sh.expect("+ done       sleep 0.2\r\nafter2")) << sh.out;
}

// As zsh's update_job and zwaitjob: under NO_NOTIFY a job that ends while
// `wait` waits is reported at the next prompt; the line goes to the
// terminal, not to stderr; a subshell or command substitution (no job
// control) reports nothing.
TEST(InteractiveM14Review, WaitReportsAsNotifyAndJobControlSay) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt nonotify; trap 'echo c' CHLD; sleep .1 & sleep .2 &");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("wait; echo rc=$?");
  EXPECT_TRUE(sh.expect("c\r\nc\r\nrc=0\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("+ done       sleep .2")) << sh.out;
  sh.line("trap - CHLD; setopt notify; sleep .1 & wait >/dev/null 2>&1; echo end");
  EXPECT_TRUE(sh.expect("+ done       sleep .1\r\nend")) << sh.out;
  sh.line("f() { sleep .1 & wait }; x=$(f 2>&1); echo \"<${x//[^d]/}>\"; "
          "(sleep .1 & wait; echo sub)");
  EXPECT_TRUE(sh.expect("<>\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("sub\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("done", sh.out.rfind("<>")), std::string::npos) << sh.out;
}

// zsh's bin_fg runs scanjobs under NO_NOTIFY: what `wait` left for the
// prompt is reported and the done jobs go before fg, bg, jobs, wait and
// disown look.
TEST(InteractiveM14Review, JobBuiltinsScanJobsUnderNoNotify) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt nonotify; sleep .1 & wait %1; fg; echo rc=$?");
  EXPECT_TRUE(sh.expect("+ done       sleep .1\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("fg: no current job\r\nrc=1\r\n")) << sh.out;
  sh.line("sleep .1 & p=$!; wait $p; wait $p; echo rc=$?");
  EXPECT_TRUE(sh.expect("is not a child of this shell\r\nrc=127\r\n")) << sh.out;
  sh.line("sleep .1 & wait %1; disown %1; echo rc=$?");
  EXPECT_TRUE(sh.expect("disown: %1: no such job\r\nrc=127\r\n")) << sh.out;
  sh.line("sleep .1 & wait %1; bg; jobs; echo rc=$?");
  EXPECT_TRUE(sh.expect("+ done       sleep .1\r\nbg: no current job\r\nrc=0\r\n")) << sh.out;
  // The `[1] PID` line: on the terminal, and only with job control.
  std::size_t from = sh.out.size();
  sh.line("{ sleep .1 & } 2>/dev/null; wait; x=$(sleep .1 & wait); echo \"<$x>\"");
  ASSERT_TRUE(sh.expect("<>\r\n")) << sh.out;
  std::string seen = sh.out.substr(from, sh.mark - from);
  // (NO_NOTIFY is still set: no done line from `wait`.  The job is 2: the
  // `{ }` running holds job slot 1, as zsh's execpline; M19b.)
  EXPECT_TRUE(std::regex_search(seen, std::regex(R"(\n\[2\] \d+\r\n<>)"))) << seen;
  from = sh.out.size();
  sh.line("set +m; sleep .1 & echo a; set -m");
  ASSERT_TRUE(sh.expect("a\r\n")) << sh.out;
  EXPECT_EQ(sh.out.substr(from, sh.mark - from).find("[1]"), std::string::npos) << sh.out;
}

// LONG_LIST_JOBS reaches the reports of `wait` and of NO_NOTIFY's scan.
TEST(InteractiveM14Review, JobReportsFollowLongListJobs) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt longlistjobs; sleep .1 & wait");
  sh.line("setopt nonotify; sleep .1 & wait %1; jobs; echo E''ND");
  std::regex long_done(R"(\[1\]  \+ \d+ done       sleep \.1\r\n)");
  ASSERT_TRUE(sh.expect("END\r\n")) << sh.out;
  std::string all = sh.out;
  auto n = std::distance(std::sregex_iterator(all.begin(), all.end(), long_done),
                         std::sregex_iterator());
  EXPECT_EQ(n, 2) << all;
}

// A done job reported while `wait` waits for another goes at once, as
// zsh's printjob deletes it: `fg` doesn't find it later.
TEST(InteractiveM14Review, JobsReportedDuringWaitGo) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo c' CHLD; sleep .5 & sleep .1 & sleep .1 & wait %1 %2");
  sh.line("trap - CHLD; echo n=$#jobstates; fg; echo rc=$?");
  EXPECT_TRUE(sh.expect("n=0\r\nfg: no current job\r\nrc=1\r\n")) << sh.out;
  sh.line("sleep .5 & sleep .1 & p=$!; sleep .1 & wait %1 $p; echo w=$? n=$#jobstates");
  EXPECT_TRUE(sh.expect("w=0 n=0\r\n")) << sh.out;
}

// ^Z's `suspended` line and fg/bg's `continued` go to the terminal.
TEST(InteractiveM14Review, SuspendedAndContinuedGoToTheTerminal) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("exec 2>/dev/null; sleep 5");
  EXPECT_TRUE(sh.key_until("\x1a", "suspended  sleep 5")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("+ continued  sleep 5")) << sh.out;
  sh.line("kill %1");
}

// The foreground job (a pipeline whose last stage runs in the shell) is
// no background job `wait` reports or drops; the shell goes on.
TEST(InteractiveM14Review, WaitInAPipelineStageLeavesTheForegroundJob) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("seq 3 | while read i; do sleep .1 & wait $!; echo i=$i; done; echo ps=$pipestatus");
  EXPECT_TRUE(sh.expect("i=3\r\nps=0 0\r\n")) << sh.out;
  sh.line("sleep .5 & sleep .1 & p=$!; (sleep .2; exit 3) | wait %1 $p; echo ps=$pipestatus");
  EXPECT_TRUE(sh.expect("ps=3 0\r\n")) << sh.out;
  sh.line("echo al''ive");
  EXPECT_TRUE(sh.expect("alive\r\n")) << sh.out;
}

// While `wait` waits for one job, another that ends is reported then (and
// dropped, under NOTIFY), as zsh's waitjob.
TEST(InteractiveM14Review, WaitReportsOtherJobsAsTheyEnd) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep .6 & sleep .1 & wait %1; wait %2; echo w2=$?");
  EXPECT_TRUE(sh.expect("[2]  + done       sleep .1\r\n[1]  + done       sleep .6\r\n"
                        "wait: %2: no such job\r\nw2=127\r\n")) << sh.out;
  sh.line("trap 'echo c' CHLD; sleep .6 & sleep .1 & wait %1");
  EXPECT_TRUE(sh.expect("[2]  + done       sleep .1\r\nc\r\n[1]  + done       sleep .6\r\nc\r\n"))
      << sh.out;
}

// ^Z while `wait` waits in a pipeline's last stage run in the shell: the
// pipeline is no job to report as suspended (zsh: only "job can't be
// suspended").
TEST(InteractiveM14Review, SuspendInAPipelineStageWaitIsNoJob) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  std::size_t from = sh.out.size();
  sh.line("cat | { sleep 1 & wait $!; echo w=$?; }");
  EXPECT_TRUE(sh.key_until("\x1a", "job can't be suspended")) << sh.out;
  EXPECT_TRUE(sh.expect("[2]  + done       sleep 1\r\n")) << sh.out;
  sh.send("\x04");
  EXPECT_TRUE(sh.expect("w=")) << sh.out;
  EXPECT_EQ(sh.out.find("suspended  cat", from), std::string::npos) << sh.out;
}

TEST(InteractiveM17a, ATimedJobStoppedAndContinuedIsReported) {
  // zsh keeps each process's usage and reports the job when it is
  // deleted, after `fg` (zsh 5.9 on a pty).
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("TIMEFMT='[%J done]'; time sleep 1");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1")) << sh.out;
  EXPECT_TRUE(sh.expect("[sleep 1 done]")) << sh.out;
}

// HIST_NO_FUNCTIONS: a line whose first command is a function definition
// on its own stays only until the next line (zsh 5.9 on a pty).
TEST(HistoryM17c, NoFunctionsKeepsADefinitionUntilTheNextLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt histnofunctions");
  sh.line("f() { :; }");
  sh.line("fc -l -1");
  EXPECT_TRUE(sh.expect("    1  setopt histnofunctions\r\n")) << sh.out;
  sh.line("echo a; h() {}");
  sh.line("k() {}; echo b");
  sh.line("fc -l -2");
  EXPECT_TRUE(sh.expect("    2  fc -l -1\r\n    3  echo a; h() {}\r\n")) << sh.out;
  sh.line("m() {} >/dev/null");
  sh.line("g() {}");
  sh.line("!!");
  sh.line("fc -l -2");
  // (`!!` finds the definition, and is one itself.)
  EXPECT_TRUE(sh.expect("g() {}\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("    4  fc -l -2\r\n    5  m() {} >/dev/null\r\n")) << sh.out;
}

// Review round 1: a hangup ends the shell with the history appended, not
// read back and renamed (zsh's HFILE_NO_REWRITE); a file that can't be
// written is told at exit (zsh 5.9 on a pty).
TEST(HistoryM17c, HangupAppendsAndFailuresAreTold) {
  namespace sf = std::filesystem;
  sf::path dir = sf::temp_directory_path() / ("jfsh_hup_" + std::to_string(::getpid()));
  sf::create_directories(dir);
  std::string file = (dir / "hist").string();
  { std::ofstream{file} << "old\n"; }
  struct stat before{}, after{};
  ASSERT_EQ(::stat(file.c_str(), &before), 0);
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("setopt rcs; HISTFILE=" + file + "; SAVEHIST=100 HISTSIZE=100");
    sh.line("echo a");
    ASSERT_TRUE(sh.expect("a\r\n")) << sh.out;
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    ::kill(sh.pid, SIGHUP);
    int status = 0;
    EXPECT_TRUE(sh.exits(status)) << sh.out;
  }
  ASSERT_EQ(::stat(file.c_str(), &after), 0);
  EXPECT_EQ(before.st_ino, after.st_ino);
  std::ifstream in{file};
  std::string text(std::istreambuf_iterator<char>(in), {});
  EXPECT_EQ(text, "old\nsetopt rcs; HISTFILE=" + file + "; SAVEHIST=100 HISTSIZE=100\necho a\n");

  ::chmod(file.c_str(), 0444);
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("setopt rcs; HISTFILE=" + file + "; SAVEHIST=100");
    sh.line("exit");
    EXPECT_TRUE(sh.expect("jfsh: failed to write history file " + file
                          + ": permission denied")) << sh.out;
  }
  ::chmod(file.c_str(), 0644);
  sf::remove_all(dir);
}

// M18: zshaddhistory and $zshaddhistory_functions get each line read
// (with its newline, an empty one too) before it goes into the history:
// status 1 keeps it only until the next line, 2 keeps it in memory but out
// of the file, and a hook in the array counts as the function does (zsh
// 5.9 on a pty).
TEST(HistoryM18, ZshAddHistoryHook) {
  namespace sf = std::filesystem;
  sf::path dir = sf::temp_directory_path() / ("jfsh_addhist_" + std::to_string(::getpid()));
  sf::create_directories(dir);
  std::string file = (dir / "hf").string();
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("setopt incappendhistory; HISTFILE=" + file + " SAVEHIST=10");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("zshaddhistory() { print -r -- \"h:${(q)1}\"; [[ $1 == *secret* ]] && return 1; "
            "[[ $1 == *mem* ]] && return 2; return 0 }");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("echo one");
    EXPECT_TRUE(sh.expect("h:echo\\ one$'\\n'\r\none\r\n")) << sh.out;
    sh.line("echo secret");
    EXPECT_TRUE(sh.expect("h:echo\\ secret$'\\n'\r\nsecret\r\n")) << sh.out;
    sh.line("");
    EXPECT_TRUE(sh.expect("h:$'\\n'\r\n")) << sh.out;
    sh.line("echo mem");
    EXPECT_TRUE(sh.expect("h:echo\\ mem$'\\n'\r\nmem\r\n")) << sh.out;
    sh.line("fc -l 3");
    EXPECT_TRUE(sh.expect("h:fc\\ -l\\ 3$'\\n'\r\n    3  echo one\r\n    4  echo mem\r\n"))
        << sh.out;
    // A hard error in the hook (`${x?}`) drops the line: not run, not
    // kept, $? as it was.
    sh.line("zshaddhistory() { [[ $1 == *e1* ]] && : ${undefined?boom}; return 0 }; false");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("echo e1");
    EXPECT_TRUE(sh.expect("zshaddhistory: undefined: boom\r\n")) << sh.out;
    sh.line("echo st $?");
    EXPECT_TRUE(sh.expect("st 1\r\n")) << sh.out;
    EXPECT_EQ(sh.out.find("e1\r\n", sh.out.find("boom")), std::string::npos) << sh.out;
    sh.line("fc -ln -2");
    EXPECT_TRUE(sh.expect("zshaddhistory() { [[ $1 == *e1* ]] && : ${undefined?boom}; return 0 "
                          "}; false\r\necho st $?\r\n")) << sh.out;
    sh.line("zshaddhistory_functions=(g); g() { return 3 }");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("echo gone");
    EXPECT_TRUE(sh.expect("gone\r\n")) << sh.out;
    sh.line("fc -l -1");
    EXPECT_TRUE(sh.expect("    9  zshaddhistory_functions=(g); g() { return 3 }\r\n")) << sh.out;
    sh.line("exit");
    int status = 0;
    EXPECT_TRUE(sh.exits(status)) << sh.out;
  }
  std::ifstream in{file};
  std::string text(std::istreambuf_iterator<char>(in), {});
  EXPECT_EQ(text, "setopt incappendhistory; HISTFILE=" + file + " SAVEHIST=10\n"
                  "zshaddhistory() { print -r -- \"h:${(q)1}\"; [[ $1 == *secret* ]] && return 1; "
                  "[[ $1 == *mem* ]] && return 2; return 0 }\n"
                  "echo one\n"
                  "fc -l 3\n"
                  "zshaddhistory() { [[ $1 == *e1* ]] && : ${undefined?boom}; return 0 }; false\n"
                  "echo st $?\nfc -ln -2\n"
                  "zshaddhistory_functions=(g); g() { return 3 }\n");
  sf::remove_all(dir);
}

// `fc -p` in zshaddhistory: the line goes into the pushed history, saved to
// its file as the options say, and the history before comes back once the
// line is in (zsh's hend and pophiststack, as zshmisc's example).
TEST(HistoryM18, ZshAddHistoryPushesAHistory) {
  namespace sf = std::filesystem;
  sf::path dir = sf::temp_directory_path() / ("jfsh_addhistp_" + std::to_string(::getpid()));
  sf::create_directories(dir);
  std::string main = (dir / "main").string(), local = (dir / "local").string();
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("setopt incappendhistory; HISTFILE=" + main + " SAVEHIST=10 HISTSIZE=10");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("zshaddhistory() { [[ $1 == *loc* ]] && fc -p " + local + " 10 10; return 0 }");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.line("echo loc");
    EXPECT_TRUE(sh.expect("loc\r\n")) << sh.out;
    sh.line("print -r -- ${HISTFILE:t}; fc -l -1");
    // (fc -l leaves out the line running it.)
    EXPECT_TRUE(sh.expect("main\r\n    2  zshaddhistory() { [[ $1 == *loc* ]] && fc -p " + local
                          + " 10 10; return 0 }\r\n")) << sh.out;
    sh.line("exit");
    int status = 0;
    EXPECT_TRUE(sh.exits(status)) << sh.out;
  }
  std::ifstream m{main}, l{local};
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(m), {}),
            "setopt incappendhistory; HISTFILE=" + main + " SAVEHIST=10 HISTSIZE=10\n"
            "zshaddhistory() { [[ $1 == *loc* ]] && fc -p " + local + " 10 10; return 0 }\n"
            "print -r -- ${HISTFILE:t}; fc -l -1\nexit\n");
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(l), {}), "echo loc\n");
  sf::remove_all(dir);
}

namespace {

// A directory with a fifo `f` in it, for a command in the shell to read
// (`cat f`, its job text short) until the test writes to it.
struct FifoDir {
  FifoDir() {
    char tmpl[] = "/tmp/jfsh_fifo_XXXXXX";
    path = ::mkdtemp(tmpl);
    fifo = path + "/f";
    ::mkfifo(fifo.c_str(), 0600);
  }
  ~FifoDir() {
    ::unlink(fifo.c_str());
    ::rmdir(path.c_str());
  }
  // Writes a line once a reader has the fifo open (up to 5 seconds).
  bool write_line(Pty& sh, std::string_view s) const {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < end) {
      int fd = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK);
      if (fd >= 0) {
        std::string line = std::string(s) + "\n";
        bool ok = ::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size());
        ::close(fd);
        return ok;
      }
      sh.pump(50ms);
    }
    return false;
  }

  std::string path;
  std::string fifo;
};

std::string stopped_status() { return std::to_string(128 + SIGTSTP); }

}  // namespace

// M19b: a job stopped inside a command the shell runs itself (a group, a
// loop, a function, `time`): a forked shell goes on with the rest of that
// command once the job is done, as one suspended job with it (zsh's
// superjob); the rest of the line is dropped, $? is the stop's (zsh 5.9
// on a pty).
TEST(InteractiveM19b, TheRestOfAStoppedCommandIsAJob) {
  FifoDir d;
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("cd " + d.path);
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("{ cat f; echo a; }; echo b");
  // Reported once, as the job, without a newline first.
  ASSERT_TRUE(sh.key_until("\x1a", "Zjfsh: suspended  cat f\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st " + stopped_status() + "\r\n")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + suspended  cat f\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  cat f\r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "one"));
  EXPECT_TRUE(sh.expect("one\r\na\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st 0\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("b\r\n"), std::string::npos) << sh.out;

  // A loop goes on in the forked shell, which then leaves with 0.
  sh.line("for i in 1 2; do cat f; echo it $i; done; echo after");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  cat f\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  cat f\r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "two"));
  EXPECT_TRUE(sh.expect("two\r\nit 1\r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "three"));
  EXPECT_TRUE(sh.expect("three\r\nit 2\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st 0\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("after\r\n"), std::string::npos) << sh.out;

  // An `exit` there is its status.
  sh.line("{ cat f; exit 7 }");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  cat f\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  cat f\r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "four"));
  EXPECT_TRUE(sh.expect("four\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st 7\r\n")) << sh.out;
}

// The stop's status is the line's in a loop too (a stop isn't an error):
// for, while and repeat give 146, a stop in a while's condition leaves
// the body's 0, as zsh's execwhile; the stopped job's slot stays taken
// until it is done, so the next superjob is job 3 (zsh's subjob).
TEST(InteractiveM19b, StatusAfterAStopInALoop) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  const std::string st = "st " + stopped_status() + "\r\n";
  sh.line("for i in 1 2 3; do sleep 30; echo i=$i; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect(st)) << sh.out;
  sh.line("while true; do sleep 31; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 31\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect(st)) << sh.out;
  sh.line("repeat 2 sleep 32");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 32\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect(st)) << sh.out;
  sh.line("while sleep 33; do echo x; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 33\r\n")) << sh.out;
  sh.line("echo st $?");
  EXPECT_TRUE(sh.expect("st 0\r\n")) << sh.out;
  // The superjobs are 1, 3, 5 and 7; in a subshell `jobs` shows them as
  // zsh's oldjobtab does, the forked shell with the whole command.
  sh.line("jobs %2; jobs | cat");
  EXPECT_TRUE(sh.expect("jobs: %2: no such job\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("[1]    suspended  for i in 1 2 3; do; sleep 30; echo i=$i; done\r\n"
                        "[3]    suspended  while true; do; sleep 31; done\r\n"
                        "[5]  - suspended  repeat 2; do; sleep 32; done\r\n"
                        "[7]  + suspended  while sleep 33; do; echo x; done\r\n")) << sh.out;
  sh.line("kill %1 %3 %5 %7; wait");
  EXPECT_TRUE(sh.expect("terminated  while sleep 33; do; echo x; done\r\n")) << sh.out;
}

// A superjob stopped in the shell's last stage of a pipeline (review round
// 2): once the earlier stages are gone the shell leads the job and has the
// terminal, so ^C and ^Z after `fg` reach it (zsh's handle_sub `cp`); a
// stop shows each stage's state; the job's text is the whole pipeline;
// `wait %1` waits for the shell; `jobs` before `fg` leaves the earlier
// stage running again; $pipestatus is the stopped pipeline's.  With a
// stage still running, `fg` and `bg` show the job as `-` (zsh's previous
// mark on the stopped job's own slot).
TEST(InteractiveM19b, PipedSuperjobs) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  // (A ^Z before `true' has ended would stop it too: hence the pauses.)
  sh.line("true | while true; do sleep 1; done");
  sh.pump(std::chrono::milliseconds{300});
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1\r\n")) << sh.out;
  sh.pump(std::chrono::milliseconds{1500});
  sh.send("\x03");
  sh.line("echo st=$?");
  EXPECT_TRUE(sh.expect("st=130\r\n")) << sh.out;

  sh.line("true | while true; do sleep 1; done");
  sh.pump(std::chrono::milliseconds{300});
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1\r\n")) << sh.out;
  sh.pump(std::chrono::milliseconds{1500});
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: done       true | \r\n"
                                    "jfsh: suspended  while true; do; sleep 1; done\r\n"))
      << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("terminated  while true; do; sleep 1; done\r\n")) << sh.out;

  sh.line("true | for i in 1 2; do sleep 1; echo k=$i; done");
  sh.pump(std::chrono::milliseconds{300});
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1\r\n")) << sh.out;
  sh.line("wait %1; echo st=$?");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 1\r\nk=1\r\nk=2\r\n"
                        "[1]  + done       true | for i in 1 2; do; sleep 1; echo k=$i; done\r\n"
                        "st=0\r\n")) << sh.out;

  sh.line("sleep 2 | for i in 1 2; do sleep 1; echo j=$i; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("jobs -l >/dev/null");
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  - continued  sleep 1\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("j=1\r\nj=2\r\n")) << sh.out;
  sh.line("echo st=$?");
  EXPECT_TRUE(sh.expect("st=0\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("suspended  for"), std::string::npos) << sh.out;

  // `wait %1` gives the status of the shell that went on (review round 3).
  sh.line("{ sleep 1; exit 7; }");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1\r\n")) << sh.out;
  sh.line("wait %1; echo st=$?");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 1\r\n"
                        "[1]  + exit 7     { sleep 1; exit 7; }\r\nst=7\r\n")) << sh.out;
  sh.line("true | { sleep 1; exit 7; }");
  sh.pump(std::chrono::milliseconds{300});
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 1\r\n")) << sh.out;
  sh.line("wait %1; echo st=$?");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 1\r\n[1]  + done       true | \r\n"
                        "       exit 7     { sleep 1; exit 7; }\r\nst=7\r\n")) << sh.out;

  // Its shell going on makes it the current job (zsh's handle_sub); while
  // its stage runs, $jobstates shows the stage and the shell (review
  // round 3).  (The shell stops a stage that ^Z hasn't reached yet itself.)
  sh.line("sleep 20 &");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 1 | for i in 1 2 3 4; do sleep 1; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("echo $jobstates");
  EXPECT_TRUE(sh.expect("\nrunning::")) << sh.out;
  EXPECT_TRUE(std::regex_search(
      sh.tail(), std::regex(R"(^\d+=running suspended:\+:\d+=suspended( \(signal\))?:\d+=suspended\r\n)")))
      << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[2]  - continued  sleep 1\r\n")) << sh.out;
  sh.pump(std::chrono::milliseconds{2000});
  sh.line("jobs; echo $jobstates");
  EXPECT_TRUE(sh.expect("[1]    running    sleep 20\r\n[2]  + done       sleep 1 | \r\n"
                        "       running    for i in 1 2 3 4; do; sleep 1; done\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("running::")) << sh.out;
  EXPECT_TRUE(std::regex_search(
      sh.tail(), std::regex(R"(^\d+=running running:\+:\d+=done:\d+=running\r\n)")))
      << sh.out;
  sh.line("wait %2; echo st=$?");
  EXPECT_TRUE(sh.expect("[2]  + done       sleep 1 | for i in 1 2 3 4; do; sleep 1; done\r\n"
                        "st=0\r\n")) << sh.out;
  sh.line("jobs; kill %1");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 20\r\n")) << sh.out;

  sh.line("{ sleep 30 | cat; }");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30 | cat\r\n")) << sh.out;
  sh.line("echo ps=$pipestatus");
  EXPECT_TRUE(sh.expect("ps=" + stopped_status() + " " + stopped_status() + "\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("terminated  { sleep 30 | cat; }\r\n")) << sh.out;
}

// In a function the stopped command has no text (zsh's `!sfcontext`); a
// timed one is reported twice, its own report and the superjob's, and its
// time comes as it ends; killed, the job is the forked shell's, with the
// command's text.
TEST(InteractiveM19b, FunctionsTimeAndKill) {
  FifoDir d;
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("cd " + d.path);
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("f() { cat f; echo fa }; f");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  \r\n")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + suspended  \r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  \r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "x"));
  EXPECT_TRUE(sh.expect("x\r\nfa\r\n")) << sh.out;

  sh.line("TIMEFMT='[%J T]'; time cat f");
  ASSERT_TRUE(sh.key_until("\x1a", "\r\njfsh: suspended  cat f\r\njfsh: suspended  cat f\r\n"))
      << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("[1]  + continued  cat f\r\n")) << sh.out;
  ASSERT_TRUE(d.write_line(sh, "y"));
  EXPECT_TRUE(sh.expect("y\r\n[cat f T]\r\n")) << sh.out;

  sh.line("for i in 1 2; do sleep 30; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("[1]  + terminated  for i in 1 2; do; sleep 30; done\r\n")) << sh.out;
  sh.line("echo end");
  EXPECT_TRUE(sh.expect("end\r\n")) << sh.out;
}

// `bg`: the rest runs once the job is done, in the background; `wait`
// reports the job running first (zsh's printjob left the superjob
// changed), then done with its own text.
TEST(InteractiveM19b, TheRestInTheBackground) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("{ sleep 2; echo one; }");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 2\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 2\r\n")) << sh.out;
  sh.line("wait");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 2\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("one\r\n[1]  + done       { sleep 2; echo one; }\r\n")) << sh.out;
}

// `fg` in a loop: the loop goes on after the job stops again, as after
// zsh's bin_fg, and the job line shows the mark zsh's leaves (the loop's
// own job slot takes the current mark for a moment).
TEST(InteractiveM19b, FgInALoop) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  sh.line("for i in 1; do fg; echo inloop; done; echo after");
  EXPECT_TRUE(sh.expect("[1]  - continued  sleep 30\r\n")) << sh.out;
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("inloop\r\nafter\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("terminated  sleep 30\r\n")) << sh.out;
}

// AUTO_RESUME: a lone word that begins a job's command resumes it; not
// with a redirection.  The `fg` line shows the marks as zsh's bin_fg
// leaves them.
TEST(InteractiveM19b, AutoResume) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("setopt autoresume");
  sh.line("sleep 30");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  sh.line("sleep 31");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 31\r\n")) << sh.out;
  sh.line("sl");
  EXPECT_TRUE(sh.expect("[2]  - continued  sleep 31\r\n")) << sh.out;
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 31\r\n")) << sh.out;
  sh.line("x=1 sleep");
  EXPECT_TRUE(sh.expect("[2]  - continued  sleep 31\r\n")) << sh.out;
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 31\r\n")) << sh.out;
  sh.line("sleep >/dev/null; echo r=$?");
  EXPECT_TRUE(sh.expect("r=1\r\n")) << sh.out;
  sh.line("kill %1 %2; wait");
  EXPECT_TRUE(sh.expect("terminated  sleep 31\r\n")) << sh.out;
  sh.line("echo end");
  EXPECT_TRUE(sh.expect("end\r\n")) << sh.out;
}

// AUTO_CONTINUE: `disown` of a stopped job continues it first, as `bg`
// does; `%N &|` does so whatever the option, and `%N &` is `bg %N`.
// POSIX_JOBS: `fg` and `bg` show just the job's text.
TEST(InteractiveM19b, AutoContinueAndJobWords) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 & p=$!; kill -STOP $p");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("setopt autocontinue; disown; jobs; sleep 0.2; ps -o stat= -p $p; kill $p");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 30\r\nS")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("unsetopt autocontinue; sleep 31 & p=$!; kill -STOP $p");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("%1 &| ; jobs; sleep 0.2; ps -o stat= -p $p; kill $p");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 31\r\nS")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 32");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 32\r\n")) << sh.out;
  sh.line("%1 & echo st=$?");
  EXPECT_TRUE(sh.expect("[1]  + continued  sleep 32\r\nst=0\r\n")) << sh.out;
  sh.line("setopt posixjobs; fg");
  EXPECT_TRUE(sh.expect("\nsleep 32\r\n")) << sh.out;
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 32\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("\nsleep 32\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("terminated  sleep 32\r\n")) << sh.out;
}

// The current and previous jobs as zsh's spawnjob, update_job and bin_fg
// move them: a job started in the background doesn't take the place of a
// stopped current job.
TEST(InteractiveM19b, CurrentAndPreviousJobs) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 30\r\n")) << sh.out;
  sh.line("sleep 31 &");
  sh.line("sleep 32 &");
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + suspended  sleep 30\r\n[2]    running    sleep 31\r\n"
                        "[3]  - running    sleep 32\r\n")) << sh.out;
  sh.line("sleep 33");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 33\r\n")) << sh.out;
  sh.line("kill %4");
  EXPECT_TRUE(sh.expect("[4]  + terminated  sleep 33\r\n")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + suspended  sleep 30\r\n[2]    running    sleep 31\r\n"
                        "[3]  - running    sleep 32\r\n")) << sh.out;
  sh.line("kill %1 %2 %3; wait");
  EXPECT_TRUE(sh.expect("terminated  sleep 30\r\n")) << sh.out;
}

// Under MONITOR a subshell has none (MONITOR is off there) and lists the
// shell's jobs (zsh's oldjobtab) until it starts one, whose numbers go on
// from 2; `kill` finds the shell's jobs but signals none of them.
// POSIX_JOBS gives a `( … )` job control of its own, and its table starts
// empty.
TEST(InteractiveM19b, JobsInSubshells) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 &");
  sh.line("(jobs; [[ -o monitor ]] && echo mon; echo x)");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 30\r\nx\r\n")) << sh.out;
  sh.line("echo $(jobs) | cat");
  EXPECT_TRUE(sh.expect("[1] + running sleep 30\r\n")) << sh.out;
  sh.line("(kill %1; echo k$?)");
  EXPECT_TRUE(sh.expect("k0\r\n")) << sh.out;
  sh.line("(sleep 0 & jobs)");
  EXPECT_TRUE(sh.expect("[2]    running    sleep 0\r\n")) << sh.out;
  sh.line("setopt posixjobs");
  sh.line("(jobs; echo z; sleep 0 & wait; [[ -o monitor ]] && echo mon)");
  EXPECT_TRUE(sh.expect("z\r\n[2]    done       sleep 0\r\nmon\r\n")) << sh.out;
  // Its own job 1, named under job control, has nothing in it.
  sh.line("(jobs -p %1; echo st=$?)");
  EXPECT_TRUE(sh.expect("\nst=0\r\n")) << sh.out;
  sh.line("unsetopt posixjobs; (wait %1; echo w=$?; disown; echo d=$?)");
  EXPECT_TRUE(sh.expect("wait: can't manipulate jobs in subshell\r\nw=1\r\n"
                        "disown: can't manipulate jobs in subshell\r\nd=1\r\n")) << sh.out;
  sh.line("jobs");
  EXPECT_TRUE(sh.expect("[1]  + running    sleep 30\r\n")) << sh.out;
  sh.line("kill %1");
  EXPECT_TRUE(sh.expect("terminated  sleep 30\r\n")) << sh.out;
}

// ---- M19e ------------------------------------------------------------------

namespace {

// At the prompt a trap writes where the cursor is, and the line isn't
// drawn again after it: typing goes on from there (zsh's handler).  After
// a NOTIFY report the prompt is drawn again first (`% CHLD`).
TEST(InteractiveM19e, TrapOutputAtThePromptGoesWhereTheCursorIs) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo CHLD' CHLD");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("sleep 0 &");
  EXPECT_TRUE(sh.expect("[1]  + done       sleep 0\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("CHLD\r\n")) << sh.out;
  sh.line("echo next");
  EXPECT_TRUE(sh.expect("\nnext\r\n")) << sh.out;
  EXPECT_NE(sh.out.find("done       sleep 0\r\n\x1b[0m\x1b[27m\x1b[24m\x1b[J% CHLD\r\necho next"),
            std::string::npos)
      << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("trap - CHLD; trap 'print -n TR' USR1");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("abc");
  ASSERT_TRUE(sh.expect("abc")) << sh.out;
  ::kill(sh.pid, SIGUSR1);
  EXPECT_TRUE(sh.expect("TR")) << sh.out;
  sh.line("d");
  EXPECT_TRUE(sh.expect("command not found: abcd\r\n")) << sh.out;
  EXPECT_NE(sh.out.find("abcTRd"), std::string::npos) << sh.out;
}

// CHECK_JOBS as an `exit` runs (zsh's zexit): in a trap run while the
// shell waits for a command, that command counts as a running job (zsh's
// thisjob is the trap's own then); the warning is an error in the trap,
// which ends, and the line goes on (rv19be/i2, i3).  An `exit` right
// after goes ahead.
TEST(InteractiveM19e, ExitInATrapChecksTheJobs) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo chld-trap; exit 4' CHLD; (true) & /bin/sleep 1; echo after");
  EXPECT_TRUE(sh.expect("chld-trap\r\njfsh: you have running jobs.\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("after\r\n")) << sh.out;
  sh.line("trap - CHLD; sleep 30 &");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("trap 'echo t; exit 4; echo in-trap' USR1; kill -USR1 $$; echo after $?");
  EXPECT_TRUE(sh.expect("t\r\njfsh: you have running jobs.\r\nafter 0\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("in-trap\r\n"), std::string::npos) << sh.out;
  sh.line("exit");
  int st = 0;
  ASSERT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_NE(sh.out.find("jfsh: warning: 1 jobs SIGHUPed"), std::string::npos) << sh.out;
}

// The other ways CHECK_JOBS goes as zsh's: `jobs; exit` on one line
// leaves, an `exit` in a function warns with the function's name and ends
// the line, and `kill -CONT` makes a stopped job running at once (zsh's
// killjb), so NO_CHECK_RUNNING_JOBS lets the exit go.
TEST(InteractiveM19e, CheckJobsAsZsh) {
  {
    Pty sh;
    ASSERT_TRUE(sh.expect("% "));
    sh.line("sleep 30 &");
    sh.line("f() { exit 3; echo inf }; f; echo after2");
    EXPECT_TRUE(sh.expect("f: you have running jobs.\r\n")) << sh.out;
    sh.line("echo $?");
    EXPECT_TRUE(sh.expect("\r\n0\r\n")) << sh.out;
    EXPECT_EQ(sh.out.find("after2\r\n"), std::string::npos) << sh.out;
    sh.line("echo x");
    ASSERT_TRUE(sh.expect("x\r\n")) << sh.out;
    sh.line("jobs; exit");
    int st = 0;
    EXPECT_TRUE(sh.exits(st)) << sh.out;
  }
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 30 &");
  sh.line("kill -STOP %1");
  EXPECT_TRUE(sh.expect("suspended (signal)  sleep 30\r\n")) << sh.out;
  sh.line("setopt nocheckrunningjobs; kill -CONT %1; exit");
  int st = 0;
  EXPECT_TRUE(sh.exits(st)) << sh.out;
  EXPECT_EQ(sh.out.find("you have suspended jobs"), std::string::npos) << sh.out;
  // An `exit` in the EXIT trap or zshexit, once the shell is leaving,
  // isn't checked, and gives the status (review round 2).
  for (const char* line : {"trap '/bin/sleep 1 >/dev/null & exit 5' EXIT",
                           "zshexit() { /bin/sleep 1 >/dev/null & exit 5 }"}) {
    Pty ex;
    ASSERT_TRUE(ex.expect("% "));
    ex.line(line);
    ex.line("exit 2");
    ASSERT_TRUE(ex.exits(st)) << ex.out;
    EXPECT_TRUE(WIFEXITED(st) and WEXITSTATUS(st) == 5) << ex.out;
    EXPECT_EQ(ex.out.find("running jobs"), std::string::npos) << ex.out;
  }
  // What NO_NOTIFY left is reported as the shell exits (zsh's zexit runs
  // scanjobs; review round 1).
  Pty nn;
  ASSERT_TRUE(nn.expect("% "));
  nn.line("setopt nonotify");
  nn.line("sleep 0 &");
  ASSERT_TRUE(nn.expect("[1] ")) << nn.out;
  nn.pump(300ms);
  nn.line("exit");
  EXPECT_TRUE(nn.exits(st)) << nn.out;
  EXPECT_NE(nn.out.find("[1]  + done       sleep 0\r\n"), std::string::npos) << nn.out;
}

// The CHLD trap runs as a superjob's own job is done (its subjob, never
// the job in the foreground): resumed with `fg`, before the rest of the
// command goes on; and as ^C kills it there.
TEST(InteractiveM19e, ChldTrapForASuperjobsOwnJob) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("trap 'echo CHLD' CHLD");
  sh.line("for i in 1 2; do /bin/sleep 1; echo i$i; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  /bin/sleep 1\r\n")) << sh.out;
  sh.line("fg");
  EXPECT_TRUE(sh.expect("continued  /bin/sleep 1\r\nCHLD\r\ni1\r\ni2\r\n")) << sh.out;
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("for i in 1 2; do /bin/sleep 5; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  /bin/sleep 5\r\n")) << sh.out;
  sh.line("fg");
  ASSERT_TRUE(sh.expect("continued  /bin/sleep 5\r\n")) << sh.out;
  sh.pump(300ms);
  sh.send("\x03");
  EXPECT_TRUE(sh.expect("CHLD\r\n")) << sh.out;
  sh.line("echo st=$?");
  EXPECT_TRUE(sh.expect("st=130\r\n")) << sh.out;
  // Its own job done while a trap's wait runs: `fg` goes on waiting for
  // the rest (review round 2, rv19eb/g5); and under TRAPS_ASYNC the CHLD
  // trap runs for it then too, inside the USR1 trap.
  sh.line("for i in 1 2; do /bin/sleep 1; echo i$i; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  /bin/sleep 1\r\n")) << sh.out;
  sh.line("trap 'trap - CHLD; echo T; /bin/sleep 0.9; echo T-end' CHLD; { /bin/sleep 0.2 } & "
          "fg %1; echo after-fg $?");
  EXPECT_TRUE(sh.expect("T\r\ni1\r\nT-end\r\ni2\r\nafter-fg 0\r\n")) << sh.out;
  sh.line("for i in 1 2; do /bin/sleep 1; echo j$i; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  /bin/sleep 1\r\n")) << sh.out;
  sh.line("setopt trapsasync; trap 'echo C' CHLD; trap 'echo U; /bin/sleep 0.9; echo U-end' "
          "USR1; { /bin/sleep 0.2; kill -USR1 $$ } & fg %1; echo after-fg $?");
  EXPECT_TRUE(sh.expect("U\r\n")) << sh.out;
  // (The notice of the `{ … }' job comes before the first C or the second.)
  EXPECT_TRUE(sh.expect("C\r\n")) << sh.out;
  EXPECT_TRUE(sh.expect("C\r\nj1\r\nU-end\r\nj2\r\nafter-fg 0\r\n")) << sh.out;
}

// `${x?}`, an error that ends more than the command (zsh's ERRFLAG_HARD),
// ends the line around a trap too, and only that line: the next one runs
// (it was dropped, the error left set).
TEST(InteractiveM19e, HardErrorsEndOnlyTheirLine) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line(": ${x?boom}; echo no");
  EXPECT_TRUE(sh.expect("x: boom\r\n")) << sh.out;
  sh.line("echo hello");
  EXPECT_TRUE(sh.expect("hello\r\n")) << sh.out;
  sh.line("trap ': ${x?boom}' USR1; kill -USR1 $$; echo after");
  EXPECT_TRUE(sh.expect("x: boom\r\n")) << sh.out;
  sh.line("echo hello2");
  EXPECT_TRUE(sh.expect("hello2\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("after\r\n"), std::string::npos) << sh.out;
  EXPECT_EQ(sh.out.find("no\r\n"), std::string::npos) << sh.out;
  // The trap run at an idle prompt: the error's line is its own, and the
  // next line runs (review round 1).
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.pump(200ms);
  ::kill(sh.pid, SIGUSR1);
  ASSERT_TRUE(sh.expect("x: boom\r\n")) << sh.out;
  sh.line("echo after1");
  EXPECT_TRUE(sh.expect("\nafter1\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("x: boom\r\n\r\n"), std::string::npos) << sh.out;
}

// The current job after a superjob put in the background is done: `kill`
// first moves the mark off a job that is gone (zsh's setcurjob in
// bin_kill), so the killed job is `+` (rv19bc/p16).
TEST(InteractiveM19e, CurrentJobAfterABackgroundSuperjob) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("sleep 20 &");
  sh.line("sleep 1 | for i in 1 2; do sleep 1; done");
  ASSERT_TRUE(sh.key_until("\x1a", "jfsh: suspended  sleep 1\r\n")) << sh.out;
  sh.line("bg");
  EXPECT_TRUE(sh.expect("[2]  - continued  sleep 1\r\n")) << sh.out;
  sh.line("wait %2; echo st=$?");
  EXPECT_TRUE(sh.expect("[2]  + done       sleep 1 | for i in 1 2; do; sleep 1; done\r\n"
                        "st=0\r\n")) << sh.out;
  sh.line("kill -9 %1");
  EXPECT_TRUE(sh.expect("[1]  + killed     sleep 20\r\n")) << sh.out;
}

}  // namespace

// ---- M20b: what the real-world corpus found ------------------------------------

namespace {

// $TTY is the terminal standard input names (zsh's ttystrname):
// powerlevel10k's instant prompt stats it to tell a new terminal.
TEST(InteractiveM20b, TtyParameter) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("[[ $TTY == /dev/* && $TTY -ef /dev/stdin ]] && print tty-ok");
  EXPECT_TRUE(sh.expect("tty-ok\r\n")) << sh.out;
}

// zle reset-prompt shows the status the line began with, not the one a
// widget left (zsh's pre_zle_status): prezto's sorin prompt resets it
// from its async callback.
TEST(InteractiveM20b, ResetPromptShowsTheLinesStatus) {
  RcDir rc("PS1='%?> '\n"
           "w() { false; zle reset-prompt }\n"
           "zle -N w; bindkey '^T' w\n");
  Pty sh(rc.path);
  ASSERT_TRUE(sh.expect("0> ")) << sh.out;
  sh.send("\x14");
  sh.pump(300ms);
  EXPECT_EQ(sh.tail().find("1> "), std::string::npos) << sh.out;
  sh.line("false");
  ASSERT_TRUE(sh.expect("1> ")) << sh.out;
  sh.send("\x14");
  sh.pump(300ms);
  EXPECT_EQ(sh.tail().find("0> "), std::string::npos) << sh.out;
}

// After RPROMPT the attributes the main prompt left are put back (zsh's
// put_rpmpt): text typed after `%F{red}> ` stays red, not RPROMPT's
// blue (powerlevel10k's frame colour after a completion).
TEST(InteractiveM20b, RpromptRestoresThePromptsAttributes) {
  RcDir rc("PS1='%F{red}> '\nRPROMPT='%F{blue}R'\n");
  Pty sh(rc.path);
  EXPECT_TRUE(sh.expect("R\x1b[0;31m")) << sh.out;
}

// Each function of a hook starts with the status the hook did, not the
// one the function before it returned (zsh's doshfunc with noreturnval):
// powerlevel10k's _p9k_precmd reads $? after _p9k_do_nothing.
TEST(InteractiveM20b, HookFunctionsSeeTheStatus) {
  RcDir rc("a() { print \"<a $?>\"; true }\n"
           "b() { print \"<b $? $pipestatus>\" }\n"
           "precmd_functions=(a b)\n");
  Pty sh(rc.path);
  ASSERT_TRUE(sh.expect("<b 0 0>")) << sh.out;
  sh.line("true | (exit 3)");
  EXPECT_TRUE(sh.expect("<a 3>\r\n<b 3 0 3>\r\n")) << sh.out;
}

// zle redisplay draws it all again, from the prompt (zsh's resetneeded):
// what a widget wrote goes (prezto's expand-or-complete-with-indicator
// prints `...` first).
TEST(InteractiveM20b, RedisplayDrawsItAll) {
  RcDir rc("w() { print -n '...'; zle redisplay }\nzle -N w; bindkey '^T' w\n");
  Pty sh(rc.path);
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("ab");
  ASSERT_TRUE(sh.expect("ab")) << sh.out;
  sh.send("\x14");
  EXPECT_TRUE(sh.expect("...\r")) << sh.out;
  EXPECT_TRUE(sh.expect("% ab")) << sh.out;
}

// A $(…) in an interactive shell: the terminal's fd, closed there, may
// be taken by `{fd}>…` and used (_call_program's `2>&$err_fd` in a
// completion function's command substitution).
TEST(InteractiveM20b, TerminalFdFreeInASubstitution) {
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("print -r -- \"<$(exec {e}>/dev/null; print ok 2>&$e; exec {e}>&-)>\"");
  EXPECT_TRUE(sh.expect("<ok>\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("bad file descriptor"), std::string::npos) << sh.out;
  EXPECT_EQ(sh.out.find("used by shell"), std::string::npos) << sh.out;
}

}  // namespace
