#ifndef JFSH_TESTS_PTY_RIG_H
#define JFSH_TESTS_PTY_RIG_H
// The jfsh binary in a pseudo-terminal, driven with keystrokes as a user
// would, for the interactive tests (job control, traps, the prompt).

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <poll.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include <chrono>
#include <string>
#include <string_view>

namespace jfsh::test {

// jfsh -i on the slave side of a fresh pty.
struct Pty {
  using Ms = std::chrono::milliseconds;

  pid_t       pid = -1;
  int         fd  = -1;
  std::string out;           // everything read so far
  std::size_t mark = 0;      // where the next expect() starts looking

  // The startup files come from `zdotdir`: by default one that doesn't
  // exist, so the user's own files stay out of the tests.
  // `flag` is one more option for the shell (`-l`, `-f`); `nofile`, when
  // set, its open-file limit.
  explicit Pty(const std::string& zdotdir = "/nonexistent/jfsh-test-zdotdir",
               const char* flag = nullptr, rlim_t nofile = 0) {
    pid = ::forkpty(&fd, nullptr, nullptr, nullptr);
    if (pid == 0) {
      if (nofile) {
        struct rlimit rl{nofile, nofile};
        ::setrlimit(RLIMIT_NOFILE, &rl);
      }
      ::setenv("PS1", "%% ", 1);
      ::setenv("TERM", "dumb", 1);
      ::setenv("ZDOTDIR", zdotdir.c_str(), 1);
      ::unsetenv("HISTFILE");
      // vi editing would follow an $EDITOR that mentions vi.
      ::unsetenv("EDITOR");
      ::unsetenv("VISUAL");
      // (Nor the system's zsh files: /etc/zshrc sets a prompt on macOS.)
      ::execl(JFSH_BINARY, JFSH_BINARY, "--norouter", "--no-zsh-compat-rc", "-i", flag,
              static_cast<char*>(nullptr));
      _exit(127);
    }
  }
  // The master is closed before the wait: on macOS a dying process blocks
  // closing its tty until unread output drains, so it would never be reaped.
  ~Pty() {
    if (pid > 0) ::kill(pid, SIGKILL);
    if (fd >= 0) ::close(fd);
    if (pid > 0) {
      int st;
      ::waitpid(pid, &st, 0);
    }
  }

  void send(std::string_view s) const {
    while (not s.empty()) {
      ssize_t n = ::write(fd, s.data(), s.size());
      if (n < 0) {
        if (errno == EINTR) continue;
        return;
      }
      s.remove_prefix(static_cast<std::size_t>(n));
    }
  }

  // Reads whatever arrives within `t`.
  void pump(Ms t) {
    auto end = std::chrono::steady_clock::now() + t;
    while (std::chrono::steady_clock::now() < end) {
      struct pollfd p{fd, POLLIN, 0};
      if (::poll(&p, 1, 20) <= 0) continue;
      char buf[4096];
      ssize_t n = ::read(fd, buf, sizeof buf);
      if (n <= 0) return;
      out.append(buf, static_cast<std::size_t>(n));
    }
  }

  // Waits until `needle` shows up after the last match.
  bool expect(std::string_view needle, Ms t = Ms{5000}) {
    auto end = std::chrono::steady_clock::now() + t;
    for (;;) {
      auto at = out.find(needle, mark);
      if (at != std::string::npos) {
        mark = at + needle.size();
        return true;
      }
      if (std::chrono::steady_clock::now() >= end) return false;
      pump(Ms{50});
    }
  }

  // Sends `key` until `needle` appears: a key sent before the command has
  // started reaches the line editor instead, which ignores it.
  bool key_until(std::string_view key, std::string_view needle, int tries = 20,
                 Ms wait = Ms{300}) {
    // Time for the line before it to be read and run: a ^Z that the terminal
    // takes earlier throws away what was typed.
    pump(Ms{200});
    for (int i = 0; i < tries; ++i) {
      send(key);
      if (expect(needle, wait)) return true;
    }
    return false;
  }

  // Sends a command line and waits for the prompt that follows it.
  void line(std::string_view cmd) {
    send(cmd);
    send("\n");
  }

  bool exits(int& status, Ms t = Ms{5000}) {
    auto end = std::chrono::steady_clock::now() + t;
    while (std::chrono::steady_clock::now() < end) {
      pump(Ms{50});
      if (::waitpid(pid, &status, WNOHANG) == pid) {
        pid = -1;
        return true;
      }
    }
    return false;
  }

  std::string tail() const { return out.substr(mark); }
};

}  // namespace jfsh::test

#endif  // JFSH_TESTS_PTY_RIG_H
