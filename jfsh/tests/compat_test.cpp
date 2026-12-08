// M20: the zsh compatibility corpus.  Each tests/compat/NAME.zsh runs under
// the jfsh binary as `zsh -f ../NAME.zsh` (argv[0] is `zsh`, so error
// messages carry the same prefix as zsh's) in a scratch directory, with a
// plain environment (PATH=/usr/bin:/bin, LC_ALL=C, TZ=UTC, HOME the
// scratch directory); its stdout, stderr and exit status must equal zsh
// 5.9's, recorded in NAME.out, NAME.err and NAME.status.  The scratch
// directory's path is written as $TMP in both.
//
// With JFSH_COMPAT_REGEN set to a shell (`make compat-regen` sets it to
// COMPAT_SHELL, /bin/zsh), the tests run that shell instead and write its
// results as the expected files.
//
// ZtstHarness.* check the ztst runner (ztst_runner.cpp) on test files of
// its own (ztst/selftest).

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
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

struct Outcome {
  str out;
  str err;
  int status;
};

str read_file(const sf::path& p) {
  s::ifstream f{p, s::ios::binary};
  return str(s::istreambuf_iterator<char>(f), {});
}

void write_file(const sf::path& p, strv text) {
  s::ofstream f{p, s::ios::binary | s::ios::trunc};
  f.write(text.data(), static_cast<s::streamsize>(text.size()));
}

str replace_all(str text, strv from, strv to) {
  if (from.empty()) return text;
  for (s::size_t at = text.find(from); at != str::npos; at = text.find(from, at + to.size()))
    text.replace(at, from.size(), to);
  return text;
}

// Runs `script` under `shell` in a fresh scratch directory; a script that
// runs longer than 30 seconds is killed (status -1).
Outcome run_script(const str& shell, const sf::path& script) {
  TempDir dir;
  sf::path root = sf::canonical(dir.path);
  sf::path work = root / "work";
  sf::create_directory(work);
  str name = script.filename().string();
  sf::copy_file(script, root / name);
  sf::path out_path = root / "stdout", err_path = root / "stderr";
  vec<str> env{"PATH=/usr/bin:/bin", "LC_ALL=C", "TZ=UTC", "TERM=dumb",
               "HOME=" + work.string()};
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setpgid(0, 0);
    if (::chdir(work.c_str()) != 0) _exit(126);
    int in = ::open("/dev/null", O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int err = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(err, 2);
    for (int fd = 3; fd < 256; ++fd) ::close(fd);
    vec<str> args{"zsh", "-f", "../" + name};
    vec<char*> argv, envp;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(shell.c_str(), argv.data(), envp.data());
    _exit(127);
  }
  ::setpgid(pid, pid);
  int st = 0;
  int status = -1;
  auto end = s::chrono::steady_clock::now() + s::chrono::seconds(30);
  for (;;) {
    if (::waitpid(pid, &st, WNOHANG) == pid) {
      status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
      break;
    }
    if (s::chrono::steady_clock::now() > end) {
      ::kill(-pid, SIGKILL);
      ::waitpid(pid, &st, 0);
      break;
    }
    ::poll(nullptr, 0, 10);
  }
  ::kill(-pid, SIGKILL);   // what it left running
  Outcome o{read_file(out_path), read_file(err_path), status};
  for (str* text : {&o.out, &o.err})
    *text = replace_all(replace_all(*text, root.string(), "$TMP"), dir.path.string(), "$TMP");
  return o;
}

vec<str> scripts() {
  vec<str> names;
  for (const auto& e : sf::directory_iterator(JFSH_COMPAT_DIR))
    if (e.path().extension() == ".zsh") names.push_back(e.path().stem().string());
  s::sort(names.begin(), names.end());
  return names;
}

struct Compat : ::testing::TestWithParam<str> {};

TEST_P(Compat, MatchesZsh) {
  sf::path dir = JFSH_COMPAT_DIR;
  str name = GetParam();
  sf::path script = dir / (name + ".zsh");
  if (const char* regen = s::getenv("JFSH_COMPAT_REGEN"); regen and *regen) {
    // Nothing is written unless the shell ran: a wrong JFSH_COMPAT_REGEN
    // would otherwise blank the whole corpus.
    ASSERT_TRUE(::access(regen, X_OK) == 0 and sf::is_regular_file(regen))
      << "JFSH_COMPAT_REGEN is not an executable file: " << regen;
    Outcome o = run_script(regen, script);
    ASSERT_FALSE(o.status == 127 and o.out.empty()) << regen << " didn't run: " << o.err;
    write_file(dir / (name + ".out"), o.out);
    write_file(dir / (name + ".err"), o.err);
    write_file(dir / (name + ".status"), s::to_string(o.status) + "\n");
    return;
  }
  ASSERT_TRUE(sf::exists(dir / (name + ".status"))) << "no expected output: run make compat-regen";
  Outcome o = run_script(JFSH_BINARY, script);
  EXPECT_EQ(o.out, read_file(dir / (name + ".out")));
  EXPECT_EQ(o.err, read_file(dir / (name + ".err")));
  EXPECT_EQ(s::to_string(o.status) + "\n", read_file(dir / (name + ".status")));
}

// Test names are the scripts' names with characters outside [A-Za-z0-9] as `_'.
str test_name(const ::testing::TestParamInfo<str>& info) {
  str n = info.param;
  for (char& c : n)
    if (not s::isalnum(static_cast<unsigned char>(c))) c = '_';
  return n;
}

INSTANTIATE_TEST_SUITE_P(Corpus, Compat, ::testing::ValuesIn(scripts()), test_name);

// The ztst runner's own rules, on the files in ztst/selftest (under jfsh,
// with that directory's skip lists).  H01harness's verdicts are the ones
// zsh 5.9's ztst.zsh gives too, but for the timeout and the shell's death,
// which end ztst.zsh.

struct ZtstRun {
  str lines;   // the verdict and summary lines
  int rc;
};

// jfsh_ztst `args` on selftest/FILE.ztst, with selftest/SKIP_LIST.
ZtstRun run_ztst(strv file, strv skip_list, strv args = {}) {
  sf::path dir = sf::path(JFSH_ZTST_DIR) / "selftest";
  str cmd = str("'") + JFSH_ZTST + "' --timeout 2 --results " + str(args) + " --skip-list '" +
            (dir / skip_list).string() + "' '" + (dir / (str(file) + ".ztst")).string() +
            "' </dev/null 2>&1";
  s::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {"popen failed", -1};
  str out;
  char buf[4096];
  for (s::size_t n; (n = s::fread(buf, 1, sizeof buf, p)) > 0;) out.append(buf, n);
  int st = ::pclose(p);
  ZtstRun run{"", WIFEXITED(st) ? WEXITSTATUS(st) : -1};
  for (s::size_t at = 0, nl; (nl = out.find('\n', at)) != str::npos; at = nl + 1) {
    str line = out.substr(at, nl - at);
    for (strv kind : {"PASS ", "FAIL ", "XFAIL ", "SKIP ", "SELF-SKIP ", "LISTED BUT PASSES ",
                      "H0"})
      if (line.starts_with(kind)) {
        run.lines += line + "\n";
        break;
      }
  }
  return run;
}

TEST(ZtstHarness, Rules) {
  ZtstRun r = run_ztst("H01harness", "skip.txt");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.lines,
    "H01harness.ztst: starting.\n"
    "PASS H01harness.ztst #1: prep state reaches the tests\n"
    "FAIL H01harness.ztst #2: plain stdout differs (stdout)\n"
    "FAIL H01harness.ztst #3: plain stderr differs (stderr)\n"
    "FAIL H01harness.ztst #4: bad status (bad status 3, expected 0)\n"
    "PASS H01harness.ztst #5: any status with -\n"
    "PASS H01harness.ztst #6: d and D ignore both outputs\n"
    "PASS H01harness.ztst #7: patterns match\n"
    "FAIL H01harness.ztst #8: pattern differs (stdout)\n"
    "PASS H01harness.ztst #9: pattern and plain lines mix\n"
    "PASS H01harness.ztst #10: q substitutes expected output\n"
    "PASS H01harness.ztst #11: q substitutes stdin\n"
    "PASS H01harness.ztst #12: stdin without q stays literal\n"
    "PASS H01harness.ztst #13: \n"
    "XFAIL H01harness.ztst #14: expected to fail, and fails\n"
    "FAIL H01harness.ztst #15: expected to fail, but passes (expected to fail, but passed)\n"
    "FAIL H01harness.ztst #16: skips itself, unlisted (skipped itself: not here)\n"
    "SELF-SKIP H01harness.ztst #17: skips itself, listed (not here)\n"
    "SKIP H01harness.ztst #18: listed test (M20: listed, not run)\n"
    "FAIL H01harness.ztst #19: hangs past the timeout (timed out)\n"
    "PASS H01harness.ztst #20: a restart runs %prep again\n"
    "FAIL H01harness.ztst #21: the shell dies (the shell died)\n"
    "PASS H01harness.ztst #22: and comes back\n"
    "PASS H01harness.ztst #23: comments are dropped\n"
    "PASS H01harness.ztst #24: listed to skip itself, but passes\n"
    "FAIL H01harness.ztst #25: listed to skip itself, but fails (stdout)\n"
    "SKIP H01harness.ztst #26:  (M20: listed by number, passes when run)\n"
    "H01harness.ztst: 14 passed, 9 failed, 2 skipped (list), 1 skipped (ztst)\n");
}

// --run-skipped runs the listed tests too and names those that pass.
TEST(ZtstHarness, RunSkipped) {
  ZtstRun r = run_ztst("H01harness", "skip.txt", "--run-skipped");
  EXPECT_EQ(r.rc, 1);
  EXPECT_NE(r.lines.find("LISTED BUT PASSES H01harness.ztst #26: \n"), str::npos) << r.lines;
  EXPECT_EQ(r.lines.find("LISTED BUT PASSES H01harness.ztst #18"), str::npos) << r.lines;
  EXPECT_NE(r.lines.find("H01harness.ztst: 14 passed, 9 failed, 2 skipped (list), "
                         "1 skipped (ztst), 1 listed but passing\n"),
            str::npos) << r.lines;
}

// A file that sets ZTST_unimplemented fails, its tests not run, unless the
// skip list expects it (`* | self-skip:`).
TEST(ZtstHarness, Unimplemented) {
  ZtstRun r = run_ztst("H02unimplemented", "skip.txt");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.lines,
    "H02unimplemented.ztst: starting.\n"
    "H02unimplemented.ztst: skipped (not here), not on the skip list\n"
    "H02unimplemented.ztst: 0 passed, 0 failed, 0 skipped (list), 0 skipped (ztst), "
    "2 not run\n");
  r = run_ztst("H02unimplemented", "skip-self.txt");
  EXPECT_EQ(r.rc, 0);
  EXPECT_EQ(r.lines,
    "H02unimplemented.ztst: starting.\n"
    "H02unimplemented.ztst: skipped (not here)\n"
    "H02unimplemented.ztst: 0 passed, 0 failed, 0 skipped (list), 2 skipped (ztst)\n");
}

// A failing %prep fails the file, its tests not run.
TEST(ZtstHarness, PrepFails) {
  ZtstRun r = run_ztst("H03prepfail", "skip.txt");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.lines,
    "H03prepfail.ztst: starting.\n"
    "H03prepfail.ztst: 0 passed, 0 failed, 0 skipped (list), 0 skipped (ztst), 2 not run, "
    "FILE ERROR\n");
}

}  // namespace
}  // namespace jfsh
