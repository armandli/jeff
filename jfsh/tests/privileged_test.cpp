// M17 phase 17c: PRIVILEGED (`-p`), checked against zsh 5.9 through what
// it changes for a shell that isn't set-user-ID: the startup files read,
// $PS4 from the environment, and the option itself.

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::TempDir;
namespace sf = s::filesystem;

struct Proc {
  int rc;
  str out;
  str err;
};

// Runs the jfsh binary with `args`, `env` added to the environment and
// `input` on stdin, without zsh's startup files (the system's differ).
Proc jfsh(const vec<str>& args, const vec<str>& env = {}, strv input = "") {
  TempDir io;
  auto in_path = io.file("in", input, sf::perms::owner_read | sf::perms::owner_write);
  sf::path out_path = io.path / "out", err_path = io.path / "err";
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open(in_path.c_str(), O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int err = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(err, 2);
    for (const auto& e : env) ::putenv(const_cast<char*>(e.c_str()));
    vec<char*> argv{const_cast<char*>(JFSH_BINARY), const_cast<char*>("--norouter"),
                    const_cast<char*>("--no-zsh-compat-rc")};
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    ::execv(JFSH_BINARY, argv.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  auto slurp = [](const sf::path& p) {
    s::ifstream f{p};
    return str(s::istreambuf_iterator<char>(f), {});
  };
  return {WIFEXITED(st) ? WEXITSTATUS(st) : -1, slurp(out_path), slurp(err_path)};
}

// The user's startup files each say their name.
struct Home {
  TempDir dir;
  str     zdotdir;

  Home() : zdotdir("ZDOTDIR=" + dir.path.string()) {
    for (const char* f : {"jfshenv", "jfsh_profile", "jfshrc", "jfsh_login", "jfsh_logout"})
      dir.file(str(".") + f, str("echo ") + f + "\n",
               sf::perms::owner_read | sf::perms::owner_write);
  }
};

// zsh's run_init_scripts: under PRIVILEGED none of the user's files
// (~/.zshenv, .zprofile, .zshrc, .zlogin) is read, and zsh 5.9 reads no
// ~/.zlogout either (`zsh -p -l -i`, or `setopt privileged` before exit).
TEST(PrivilegedM17c, NoUserStartupFiles) {
  Home h;
  EXPECT_EQ(jfsh({"-c", "echo run"}, {h.zdotdir}).out, "jfshenv\nrun\n");
  EXPECT_EQ(jfsh({"-p", "-c", "echo run"}, {h.zdotdir}).out, "run\n");
  EXPECT_EQ(jfsh({"-l", "-c", "echo run"}, {h.zdotdir}).out,
            "jfshenv\njfsh_profile\njfsh_login\nrun\n");
  EXPECT_EQ(jfsh({"-p", "-l", "-c", "echo run"}, {h.zdotdir}).out, "run\n");
  EXPECT_EQ(jfsh({"-l", "-i"}, {h.zdotdir}, "echo i; exit\n").out,
            "jfshenv\njfsh_profile\njfshrc\njfsh_login\ni\njfsh_logout\n");
  EXPECT_EQ(jfsh({"-p", "-l", "-i"}, {h.zdotdir}, "echo i; exit\n").out, "i\n");
  EXPECT_EQ(jfsh({"-l", "-i"}, {h.zdotdir}, "echo i; setopt privileged; exit\n").out,
            "jfshenv\njfsh_profile\njfshrc\njfsh_login\ni\n");
}

// $IFS is never taken from the environment; under PRIVILEGED $PS4 isn't
// either (zsh's PM_DONTIMPORT_SUID), nor passed on.  Unsetting the option
// (no set-user-ID to give up here) succeeds, and LOCAL_OPTIONS doesn't put
// it back (zsh 5.9).
TEST(PrivilegedM17c, EnvironmentAndTheOption) {
  str script = "print -r -- \"${(q)IFS} [$PS4] ${(t)PS4}\"; env | grep -E \"^(IFS|PS4)=\"; "
               "[[ -o privileged ]] && echo priv; set -p; echo $-; "
               "f() { setopt localoptions; unsetopt privileged }; f; "
               "[[ -o privileged ]] || echo dropped; unsetopt privileged; echo $?";
  auto p = jfsh({"-f", "-p", "-c", script}, {"IFS=:", "PS4=Q"});
  EXPECT_EQ(p.out, "\\ $'\\t'$'\\n'$'\\0' [+%N:%i> ] scalar-special\npriv\n569Xfp\ndropped\n0\n");
  EXPECT_EQ(p.err, "");
  p = jfsh({"-f", "-c", script}, {"IFS=:", "PS4=Q"});
  EXPECT_EQ(p.out, "\\ $'\\t'$'\\n'$'\\0' [Q] scalar-export-special\nPS4=Q\n569Xfp\ndropped\n0\n");
  EXPECT_EQ(p.err, "");
}

}  // namespace
}  // namespace jfsh
