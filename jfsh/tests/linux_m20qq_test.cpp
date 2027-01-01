// M20 phase 20qq: what the suite found on Linux.  The expected values are
// zsh 5.9's, there and on macOS.

#include <cerrno>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

str out(Shell& sh, const str& script) {
  auto r = sh.run(script);
  EXPECT_EQ(r.err, "") << script;
  return r.out;
}

// Signals that wait together run their traps from the highest number down, but
// WINCH last, whatever order they came in.
TEST(LinuxM20qq, TrapsOfSignalsThatWaitTogether) {
  Shell sh;
  out(sh, "for s in INT TERM HUP WINCH; do trap \"print $s\" $s; done");
  sigset_t held, old;
  sigemptyset(&held);
  for (int sig : {SIGINT, SIGTERM, SIGHUP, SIGWINCH}) sigaddset(&held, sig);
  pthread_sigmask(SIG_BLOCK, &held, &old);
  for (int sig : {SIGWINCH, SIGHUP, SIGTERM, SIGINT}) ::kill(::getpid(), sig);
  pthread_sigmask(SIG_SETMASK, &old, nullptr);
  EXPECT_EQ(out(sh, ":"), "TERM\nINT\nHUP\nWINCH\n");
}

// $signals is EXIT, the signals of <signal.h>, ZERR and DEBUG: nothing for
// the numbers that glibc keeps to itself, and ABRT, not IOT.
TEST(LinuxM20qq, SignalNames) {
  Shell sh;
  EXPECT_EQ(out(sh, "print $signals[1] $signals[7] $signals[-2,-1] ${(M)signals:#(|UNKNOWN|IOT)}"),
            "EXIT ABRT ZERR DEBUG\n");
  EXPECT_EQ(out(sh, "kill -l 6 134; kill -l ABRT; trap : ABRT; trap; trap - ABRT"),
            "ABRT\nABRT\n6\ntrap -- : ABRT\n");
#ifdef __linux__
  EXPECT_EQ(out(sh, "print $#signals $signals[-3]"), "34 SYS\n");
#endif
  EXPECT_EQ(sh.run("trap : IOT").err, "jfsh:trap:1: undefined signal: IOT\n");
}

// An error number without a name is `E' and the number in $errnos.
TEST(LinuxM20qq, ErrnosWithoutAName) {
  Shell sh;
  EXPECT_EQ(out(sh, "zmodload zsh/system; print $errnos[1] $errnos[2] ${(M)errnos:#}"),
            "EPERM ENOENT\n");
#ifdef __linux__
  EXPECT_EQ(out(sh, "print $errnos[41] $errnos[58] $errnos[11] $errnos[95]"),
            "E41 E58 EAGAIN ENOTSUP\n");
#endif
}

TEST(LinuxM20qq, Vendor) {
  Shell sh;
#if defined(__APPLE__)
  EXPECT_EQ(out(sh, "print $VENDOR"), "apple\n");
#elif defined(__x86_64__)
  EXPECT_EQ(out(sh, "print $VENDOR"), "pc\n");
#else
  EXPECT_EQ(out(sh, "print $VENDOR"), "unknown\n");
#endif
}

// A $FUNCNEST that the stack can't hold is an error, not a crash.
TEST(LinuxM20qq, FunctionsNestedPastTheStack) {
  test::on_stack(4 << 20, [] {
    Shell sh;
    auto r = sh.run("FUNCNEST=-1; f() { f; :; }; f; print here");
    EXPECT_EQ(r.out, "");
    EXPECT_EQ(r.err, "f: maximum nested function level reached; increase FUNCNEST?\n");
    EXPECT_EQ(out(sh, "print $?"), "1\n");
  });
}

// `command -p' searches the system's own default path, confstr()'s.
TEST(LinuxM20qq, DefaultPath) {
  Shell sh;
  str def(::confstr(_CS_PATH, nullptr, 0), '\0');
  ::confstr(_CS_PATH, def.data(), def.size());
  def.pop_back();
  str first;
  for (s::size_t at = 0, end = 0; first.empty() and end != str::npos; at = end + 1) {
    end = def.find(':', at);
    str file = def.substr(at, end - at) + "/ls";
    if (::access(file.c_str(), X_OK) == 0) first = file;
  }
  EXPECT_EQ(out(sh, "path=(/nowhere); command -pv ls"), first + "\n");
}

}  // namespace
}  // namespace jfsh
