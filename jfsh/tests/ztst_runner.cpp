// jfsh_ztst: runs zsh's own test files (Test/*.ztst) under a shell.
//
// The format and its semantics are zsh 5.9's Test/ztst.zsh (vendored in
// ztst/zsh-5.9/Test/, under zsh's MIT-style licence in ztst/zsh-5.9/
// LICENCE); its README and the comments in B01cd.ztst document it.  This
// file ports ztst.zsh's reading of a test file: ZTST_getline,
// ZTST_getsect, ZTST_getchunk, ZTST_getredir, the parsing half of
// ZTST_test and the main loop over %prep, %test and %clean, with their
// error cases and quirks (comment lines dropped everywhere, the chunk code
// kept from one test to the next, `<' substituted by the flags of the last
// status line read).
//
// Design.  ztst.zsh runs every chunk of a file in the one shell that reads
// the file, so state carries from %prep through the tests.  The runner
// keeps that: per file it starts one child of the shell under test, given
// ztst/driver.zsh as Test/jfsh-driver.zsh (ztst.zsh's set-up,
// ZTST_execchunk, ZTST_test's substitutions and its pattern diff, kept in
// the shell since they need its expansion and patterns), and sends it each
// chunk over a pipe as it reads the file; the driver's reply gives the
// status and the pattern comparisons, and the runner compares the plain
// outputs itself and decides pass or fail as ZTST_test does, but always
// goes on to the next test (ztst.zsh's ZTST_continue).  A chunk that takes
// longer than --timeout, or a shell that dies, fails that test; the runner
// starts a new shell, runs the %prep chunks again and goes on.
//
// The child runs in a scratch tree laid out as a zsh build would be, so
// the tests' paths work: Test/ (the working directory, ZTST_testdir and
// ZTST_srcdir, with the driver and the vendored Test files, ztst.zsh and
// comptest among them), Src/zsh (the shell, as ZTST_exe=../Src/zsh),
// Misc/ (the vendored glob tests), Functions/ (the shell's function
// library for $fpath), Completion/, config.h (the configure results the
// tests look for), with HOME and TMPPREFIX inside it too; the
// environment is otherwise plain (PATH, by default /usr/bin:/bin:/usr/sbin:
// /sbin, USER, LOGNAME, TERM=dumb).
//
// With --shell /bin/zsh --no-skip-list the runner runs zsh 5.9 itself:
// everything passes there but V01zmodload (it needs a build's
// config.modules), E02xtrace's test 6 (macOS's C locale), V06parameter's
// tests 1-2 (a build tree's module_path) and the tests zsh skips itself
// here (skip.txt's `self-skip:' entries; V11db_gdbm without gdbm).
//
// A skip list (ztst/skip.txt) names tests by file and test message, or
// `#N' for the Nth test of a file, or `*' for a whole file:
//   FILE | SELECTOR | REASON
// A listed test isn't run, unless its reason starts `self-skip:': such a
// test runs and is expected to skip itself (ZTST_skip, or for `*'
// ZTST_unimplemented), as it does under zsh here.  A file passes when
// every test not listed passes; a test or a file that skips itself
// without such an entry fails.

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <jfsh/core/aliases.h>

namespace jfsh {
namespace {

namespace sf = s::filesystem;

// The shell's process group, for a fatal signal to the runner (SIGTERM,
// SIGINT, SIGHUP) to kill; the scratch tree is the watchdog's (see
// FileRun::start_watchdog), which also covers a SIGKILL.
volatile s::sig_atomic_t LivePgid = 0;

extern "C" void on_fatal_signal(int sig) {
  if (LivePgid > 0) ::kill(-LivePgid, SIGKILL);
  ::signal(sig, SIG_DFL);
  ::raise(sig);
}

struct Options {
  str shell = JFSH_BINARY;
  str ztst_dir = JFSH_ZTST_DIR;
  str functions = JFSH_FUNCTIONS_DIR;
  str path = "/usr/bin:/bin:/usr/sbin:/sbin";
  str skip_list;
  str emit_reason;
  str only;
  int timeout = 15;
  int verbose = 0;
  bool use_skip_list = true;
  bool run_skipped = false;
  bool results = false;
  bool keep = false;
};

// ---------------------------------------------------------------------------
// The skip list.

struct SkipEntry {
  bool self_skip() const { return reason.starts_with("self-skip:"); }

  str selector;
  str reason;
};

struct SkipList {
  // The entry naming test `index` (1-based) with `message`, if any.
  optref<const SkipEntry> find(const str& file, int index, const str& message) const {
    auto it = by_file.find(file);
    if (it == by_file.end()) return s::nullopt;
    for (const SkipEntry& e : it->second)
      if (e.selector == "*" or e.selector == "#" + s::to_string(index) or
          (not message.empty() and e.selector == message))
        return e;
    return s::nullopt;
  }

  optref<const SkipEntry> whole_file(const str& file) const {
    auto it = by_file.find(file);
    if (it == by_file.end()) return s::nullopt;
    for (const SkipEntry& e : it->second)
      if (e.selector == "*") return e;
    return s::nullopt;
  }

  s::map<str, vec<SkipEntry>> by_file;
};

SkipList read_skip_list(const str& path) {
  SkipList list;
  s::ifstream in{path};
  str line;
  while (s::getline(in, line)) {
    if (line.empty() or line[0] == '#') continue;
    s::size_t a = line.find(" | ");
    s::size_t b = line.rfind(" | ");
    if (a == str::npos or a == b) {
      s::fprintf(stderr, "%s: bad skip-list line: %s\n", path.c_str(), line.c_str());
      continue;
    }
    list.by_file[line.substr(0, a)].push_back(
      {line.substr(a + 3, b - a - 3), line.substr(b + 3)});
  }
  return list;
}

// ---------------------------------------------------------------------------
// Small helpers.

str slurp(const sf::path& p) {
  s::ifstream f{p, s::ios::binary};
  return str(s::istreambuf_iterator<char>(f), {});
}

void spew(const sf::path& p, strv text) {
  s::ofstream f{p, s::ios::binary | s::ios::trunc};
  f.write(text.data(), static_cast<s::streamsize>(text.size()));
}

bool is_blank(char c) { return c == ' ' or c == '\t'; }

bool is_space(char c) {
  return c == ' ' or c == '\t' or c == '\n' or c == '\r' or c == '\f' or c == '\v';
}

// [[:blank:]]# (or [[:space:]]# with `space'): nothing else on the line.
bool all_blank(strv line, bool space) {
  for (char c : line)
    if (not (space ? is_space(c) : is_blank(c))) return false;
  return true;
}

// [[:blank:]]##[^[:blank:]]*: indented code.
bool indented(strv line, bool space) {
  return not line.empty() and (space ? is_space(line[0]) : is_blank(line[0])) and
         not all_blank(line, space);
}

// '%'([[:alnum:]]##)*: a section line; its name in `name'.
bool section_line(strv line, str* name) {
  auto alnum = [](char c) { return s::isalnum(static_cast<unsigned char>(c)) != 0; };
  if (line.size() < 2 or line[0] != '%' or not alnum(line[1])) return false;
  s::size_t n = 1;
  while (n < line.size() and alnum(line[n])) ++n;
  if (name) *name = str(line.substr(1, n - 1));
  return true;
}

str chomp(str text) {
  if (not text.empty() and text.back() == '\n') text.pop_back();
  return text;
}

bool same(const sf::path& a, const sf::path& b) { return slurp(a) == slurp(b); }

str shell_quote(strv text) {
  str q = "'";
  for (char c : text) {
    if (c == '\'') q += "'\\''";
    else q += c;
  }
  return q + "'";
}

// `name' as a command: a name without `/' is looked up on $PATH.
sf::path find_program(const str& name) {
  if (name.find('/') != str::npos) return sf::absolute(name);
  const char* path = s::getenv("PATH");
  strv dirs = path ? path : "/usr/bin:/bin";
  while (true) {
    s::size_t colon = dirs.find(':');
    sf::path p = sf::path(dirs.substr(0, colon)) / name;
    if (::access(p.c_str(), X_OK) == 0 and sf::is_regular_file(p)) return sf::absolute(p);
    if (colon == strv::npos) break;
    dirs.remove_prefix(colon + 1);
  }
  return sf::absolute(name);
}

// Makes everything under `root' writable and removes it: tests leave
// directories without permissions behind.
void remove_tree(const sf::path& root) {
  s::error_code ec;
  sf::recursive_directory_iterator it(root, ec), end;
  for (; not ec and it != end; it.increment(ec))
    if (it->is_directory(ec) and not it->is_symlink(ec)) ::chmod(it->path().c_str(), 0700);
  ::chmod(root.c_str(), 0700);
  sf::remove_all(root, ec);
}

// ---------------------------------------------------------------------------
// The shell under test, running the driver.

struct Reply {
  enum Kind : int { OK, TIMEOUT, DIED };

  Kind kind = DIED;
  int status = 0;
  bool skip = false;
  bool unimplemented = false;
  char outcmp = '-';
  char errcmp = '-';
};

struct Child {
  ~Child() { stop(); }

  bool running() const { return pid > 0; }
  void stop();
  void quit(int timeout);
  void send(strv line) {
    str l = str(line) + "\n";
    if (::write(req, l.data(), l.size()) < 0) {}   // a dead shell: read_line sees it
  }
  // Tells the watchdog the process group to kill if the runner dies (0:
  // none).
  void watch(pid_t group) {
    str l = s::to_string(group) + "\n";
    if (watchdog >= 0 and ::write(watchdog, l.data(), l.size()) < 0) {}
  }
  opt<str> read_line(int timeout, Reply::Kind* why);
  Reply run(strv request, int timeout);

  str buffer;
  sf::path tmp;       // the driver's ZTST_tmp
  pid_t pid = -1;
  pid_t pgid = -1;    // outlives `pid': what the shell left running
  int req = -1;
  int rep = -1;
  int watchdog = -1;  // the watchdog's stdin
};

void Child::stop() {
  if (pgid > 0) {
    ::kill(-pgid, SIGKILL);
    watch(0);
  }
  pgid = -1;
  LivePgid = 0;
  if (pid > 0) {
    ::kill(pid, SIGKILL);
    int st;
    ::waitpid(pid, &st, 0);
    pid = -1;
  }
  if (req >= 0) ::close(req);
  if (rep >= 0) ::close(rep);
  req = rep = -1;
  buffer.clear();
}

// Ends the driver politely (its ZTST_cleanup runs), then whatever it left
// running in its process group.
void Child::quit(int timeout) {
  if (pid <= 0) return;
  send("quit");
  auto end = s::chrono::steady_clock::now() + s::chrono::seconds(timeout);
  while (s::chrono::steady_clock::now() < end) {
    int st;
    if (::waitpid(pid, &st, WNOHANG) == pid) {
      pid = -1;
      break;
    }
    ::usleep(10000);
  }
  stop();
}

// The next reply line, or none if the child is gone or `timeout' seconds
// pass first.
opt<str> Child::read_line(int timeout, Reply::Kind* why) {
  auto end = s::chrono::steady_clock::now() + s::chrono::seconds(timeout);
  for (;;) {
    s::size_t nl = buffer.find('\n');
    if (nl != str::npos) {
      str line = buffer.substr(0, nl);
      buffer.erase(0, nl + 1);
      return line;
    }
    if (s::chrono::steady_clock::now() >= end) { *why = Reply::TIMEOUT; return s::nullopt; }
    pollfd p{rep, POLLIN, 0};
    if (::poll(&p, 1, 100) > 0) {
      char buf[4096];
      ssize_t got = ::read(rep, buf, sizeof buf);
      if (got > 0) { buffer.append(buf, static_cast<s::size_t>(got)); continue; }
      if (got == 0) { *why = Reply::DIED; return s::nullopt; }
    }
    int st;
    if (::waitpid(pid, &st, WNOHANG) == pid) {
      pid = -1;
      // Whatever it wrote before it went is still in the pipe.
      char buf[4096];
      ssize_t got;
      ::fcntl(rep, F_SETFL, O_NONBLOCK);
      while ((got = ::read(rep, buf, sizeof buf)) > 0)
        buffer.append(buf, static_cast<s::size_t>(got));
      if (buffer.find('\n') != str::npos) continue;
      *why = Reply::DIED;
      return s::nullopt;
    }
  }
}

Reply Child::run(strv request, int timeout) {
  Reply r;
  send(request);
  Reply::Kind why = Reply::DIED;
  opt<str> line = read_line(timeout, &why);
  if (not line) { r.kind = why; return r; }
  char out = '-', err = '-';
  int skip = 0, unimpl = 0;
  if (s::sscanf(line->c_str(), "done %d %d %d %c %c", &r.status, &skip, &unimpl, &out,
                &err) != 5)
    return r;
  r.kind = Reply::OK;
  r.skip = skip;
  r.unimplemented = unimpl;
  r.outcmp = out;
  r.errcmp = err;
  return r;
}

// ---------------------------------------------------------------------------
// One test file.

struct Counts {
  int passed = 0;
  int failed = 0;
  int listed = 0;      // on the skip list, not run
  int ztst_skip = 0;   // ZTST_skip or ZTST_unimplemented, as listed
  int not_run = 0;     // after a %prep failure or an unlisted ZTST_unimplemented
  int listed_pass = 0; // with --run-skipped: listed, but passing
  bool file_error = false;
};

// A test as read: its redirections, ready for the driver.
struct TestText {
  str in;
  str in_raw;   // the `<' lines unsubstituted, for `qin'
  str out;
  str err;
  char diff_out = 'd';
  char diff_err = 'd';
  bool qin = false;
};

struct FileRun {
  FileRun(const Options& o, const SkipList& sk, sf::path p);
  ~FileRun() {
    child.stop();
    if (not root.empty() and not cfg.keep) remove_tree(root);
    if (child.watchdog >= 0) ::close(child.watchdog);   // the watchdog ends
  }

  Counts run();

  const Options& cfg;
  const SkipList& skips;
  str name;          // A01grammar.ztst
  sf::path path;     // the file read
  sf::path root;     // the scratch tree
  sf::path testdir;  // root/Test
  Child child;
  vec<str> prep_code;   // to run again after a restart

  // ztst.zsh's globals.
  vec<str> lines;
  s::size_t pos = 0;
  str curline;
  str cursect;
  str code;
  str xstatus;
  str flags;
  str message;
  str failmsg;
  str unimplemented_text;
  str dry_reason;     // why `dry': "listed", "prep" or "unimplemented"
  vec<str> messages;  // by test index - 1
  vec<int> failures;
  Counts counts;
  int test_index = 0;
  bool unimplemented = false;
  bool unexpected_unimplemented = false;
  bool only_done = false;
  bool dry = false;   // parse only: the file is skipped or its prep failed

protected:
  void say(strv text) { s::fwrite(text.data(), 1, text.size(), stdout); s::fflush(stdout); }
  void error(strv what) {
    say(str("Test ") + path.string() + " failed: " + str(what) + "\n");
    counts.file_error = true;
  }
  str label(int index) const { return name + " #" + s::to_string(index) + ": " + message; }

  bool getline();
  bool getsect(bool skipok);
  bool getchunk();
  str getredir();
  void test_section();

  bool setup();
  void start_watchdog();
  bool start_child();
  // Starts a new shell after a hang or a crash and runs the %prep chunks
  // again.
  bool restart() {
    if (not start_child()) return false;
    return s::all_of(prep_code.begin(), prep_code.end(), [&](const str& c) {
      Reply r = exec("prep", "prep", c);
      return r.kind == Reply::OK and r.status == 0;
    });
  }
  Reply exec(strv kind, strv request, const str& chunk);
  bool prep_or_clean(bool clean);
  void run_test(const TestText& t);
  str judge(const Reply& r);
  // With --results, one line per counted test: KIND FILE #N: MESSAGE.
  void result(strv kind, int index, strv detail = {}) {
    if (not cfg.results and not (kind == "SKIP" and cfg.verbose >= 2)) return;
    say(str(kind) + " " + label(index) + (detail.empty() ? str() : " (" + str(detail) + ")") +
        "\n");
  }
  void show_diff(const char* what, const sf::path& expected, const sf::path& actual) {
    say(str(what) + " differs:\n");
    str cmd = "diff -a -u " + shell_quote(expected.string()) + " " + shell_quote(actual.string());
    if (s::system(cmd.c_str())) {}   // diff's status is the difference shown
  }
  void report_fail(int index, strv why, const Reply* r);
  void emit_skips();
};

FileRun::FileRun(const Options& o, const SkipList& sk, sf::path p)
  : cfg{o}, skips{sk}, path{s::move(p)}
{
  name = path.filename().string();
  str text = slurp(path);
  s::size_t start = 0;
  // zsh's read fails on a last line without a newline: it is dropped.
  for (s::size_t nl; (nl = text.find('\n', start)) != str::npos; start = nl + 1)
    lines.push_back(text.substr(start, nl - start));
}

// ZTST_getline: the next line that isn't a comment.
bool FileRun::getline() {
  while (pos < lines.size()) {
    curline = lines[pos++];
    if (curline.empty() or curline[0] != '#') return true;
  }
  curline.clear();
  return false;
}

// ZTST_getsect
bool FileRun::getsect(bool skipok) {
  str sect;
  while (not section_line(curline, &sect)) {
    if (not getline()) return false;
    if (all_blank(curline, false)) continue;
    if (not skipok and not section_line(curline, nullptr)) {
      error("bad line found before or after section:\n" + curline);
      return false;
    }
  }
  getline();
  cursect = sect;
  return true;
}

// ZTST_getchunk
bool FileRun::getchunk() {
  code.clear();
  while (all_blank(curline, false))
    if (not getline()) break;
  while (indented(curline, false)) {
    if (not code.empty()) code += '\n';
    code += curline;
    if (not getline()) break;
  }
  return not code.empty();
}

// ZTST_getredir: the lines' contents, without their first character.
str FileRun::getredir() {
  char c = curline[0];
  str redir = curline.substr(1);
  while (getline()) {
    if (curline.empty() or curline[0] != c) break;
    redir += '\n';
    redir += curline.substr(1);
  }
  return redir;
}

// ZTST_test's reading of a %test section, running each test as read.
void FileRun::test_section() {
  bool last = false;
  for (;;) {
    TestText t;
    message.clear();
    failmsg.clear();
    bool found = false;
    for (;;) {
      if (not curline.empty() and curline[0] == '%') {
        if (not found) return;
        last = true;
        break;
      } else if (all_blank(curline, true)) {
        if (not found) {
          if (not getline()) return;
          continue;
        }
        break;
      } else if (indented(curline, true)) {
        getchunk();
        // (#b)([-0-9]##)([[:alpha:]]#)(:*)#
        auto digit = [](char c) { return c == '-' or (c >= '0' and c <= '9'); };
        auto alpha = [](char c) { return s::isalpha(static_cast<unsigned char>(c)) != 0; };
        s::size_t i = 0;
        while (i < curline.size() and digit(curline[i])) ++i;
        s::size_t j = i;
        while (j < curline.size() and alpha(curline[j])) ++j;
        if (i == 0 or (j < curline.size() and curline[j] != ':')) {
          error("expecting test status at:\n" + curline);
          return;
        }
        xstatus = curline.substr(0, i);
        flags = curline.substr(i, j - i);
        message = j < curline.size() ? curline.substr(j + 1) : str();
        getline();
        found = true;
      } else if (curline[0] == '<') {
        // print -r -- "$ZTST_redir" >>$ZTST_in, or "${(e)ZTST_redir}"
        // under a `q' flag (the last status line's, as in ztst.zsh),
        // which is left to the driver.
        if (flags.find('q') != str::npos) t.qin = true;
        str redir = getredir();
        t.in += redir + "\n";
        if (not t.in_raw.empty()) t.in_raw += '\n';
        t.in_raw += redir;
        found = true;
      } else if (curline.starts_with("*>") or curline[0] == '>') {
        if (curline[0] == '*') { curline.erase(0, 1); t.diff_out = 'p'; }
        t.out += getredir() + "\n";
        found = true;
      } else if (curline.starts_with("*?") or curline[0] == '?') {
        if (curline[0] == '*') { curline.erase(0, 1); t.diff_err = 'p'; }
        t.err += getredir() + "\n";
        found = true;
      } else if (curline.starts_with("F:")) {
        if (not failmsg.empty()) failmsg += '\n';
        failmsg += "  " + curline.substr(2);
        getline();
        found = true;
      } else {
        error("bad line in test block:\n" + curline);
        return;
      }
    }
    if (not code.empty()) run_test(t);
    if (last) break;
  }
}

bool FileRun::setup() {
  const char* base = s::getenv("TMPDIR");
  str t = str(base and *base ? base : "/tmp") + "/jfsh-ztst.XXXXXX";
  vec<char> buf(t.begin(), t.end());
  buf.push_back('\0');
  char* made = ::mkdtemp(buf.data());
  if (not made) return false;
  root = sf::canonical(made);
  start_watchdog();
  if (cfg.keep) say(name + ": scratch tree " + root.string() + "\n");
  testdir = root / "Test";
  sf::path vendor = sf::path(cfg.ztst_dir) / "zsh-5.9";
  sf::create_directories(testdir);
  sf::create_directories(root / "Src");
  // comptest's fpath has ../Completion/*/*(/), an error with no match.
  sf::create_directories(root / "Completion" / "Base" / "Core");
  sf::create_directories(root / "home");
  sf::create_directories(root / "tmp");
  sf::copy_file(sf::path(cfg.ztst_dir) / "driver.zsh", testdir / "jfsh-driver.zsh");
  // ZTST_srcdir is the working directory, as in an in-tree build: the
  // test files are there (V10private reads B02typeset.ztst and runs it
  // with ztst.zsh).
  for (const auto& e : sf::directory_iterator(vendor / "Test"))
    sf::create_symlink(e.path(), testdir / e.path().filename());
  sf::create_symlink(vendor / "Misc", root / "Misc");
  sf::create_symlink(find_program(cfg.shell), root / "Src" / "zsh");
  // ztst.zsh's fpath is ../Functions/*(/), and (/) doesn't take a
  // symlink: Functions is one to the library's parent instead.
  sf::create_directory_symlink(sf::absolute(cfg.functions).parent_path(), root / "Functions");
  // The configure results the tests look for (D03procsubst, C02cond).
  spew(root / "config.h", "#define PATH_DEV_FD \"/dev/fd\"\n#define HAVE_FIFOS 1\n");
  return true;
}

// The scratch tree's and the shell's cleanup when the runner dies by any
// signal, SIGKILL too (CTest's timeout): a shell script, outside the
// runner's process tree and session (CTest kills the tree; ^C the
// terminal's group), that reads its stdin, a pipe only the runner holds,
// until it closes; then it kills the last process group it was told of
// (Child::watch) and removes the tree (but under --keep).  After a normal
// end it finds the tree gone and no group to kill.
void FileRun::start_watchdog() {
  int fds[2];
  if (::pipe(fds) != 0) return;
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  str dir = cfg.keep ? str() : root.string();
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    if (::fork() != 0) _exit(0);
    int null = ::open("/dev/null", O_RDWR);
    ::dup2(fds[0], 0);
    ::dup2(null, 1);
    ::dup2(null, 2);
    for (int fd = 3; fd < 256; ++fd) ::close(fd);
    const char* script =
      "last=0; while read -r g; do last=$g; done; "
      "[ \"$last\" -gt 0 ] && kill -9 -\"$last\" 2>/dev/null; "
      "[ -n \"$1\" ] && { chmod -R u+rwx \"$1\"; rm -rf \"$1\"; }";
    ::execl("/bin/sh", "sh", "-c", script, "sh", dir.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  ::close(fds[0]);
  int st;
  if (pid > 0) ::waitpid(pid, &st, 0);
  child.watchdog = fds[1];
}

bool FileRun::start_child() {
  child.stop();
  int req[2], rep[2];
  if (::pipe(req) != 0 or ::pipe(rep) != 0) return false;
  ::fcntl(req[1], F_SETFD, FD_CLOEXEC);
  ::fcntl(rep[0], F_SETFD, FD_CLOEXEC);
  sf::path log = root / "ztst.log";
  str exe = "../Src/zsh";
  str driver = (testdir / "jfsh-driver.zsh").string();
  str file = path.string();
  vec<str> envs{
    "PATH=" + cfg.path,
    "HOME=" + (root / "home").string(),
    "TMPPREFIX=" + (root / "tmp" / "zsh").string(),
    "ZTST_exe=" + exe,
    "TERM=dumb",
  };
  for (const char* keep : {"USER", "LOGNAME"})
    if (const char* v = s::getenv(keep)) envs.push_back(str(keep) + "=" + v);
  vec<str> args{exe, "+Z", "-f", driver, file};
  vec<char*> argv, envp;
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  for (auto& e : envs) envp.push_back(e.data());
  envp.push_back(nullptr);
  str shell = (root / "Src" / "zsh").string();
  pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    ::setpgid(0, 0);
    ::signal(SIGPIPE, SIG_DFL);   // the runner ignores it; the shell mustn't
    if (::chdir(testdir.c_str()) != 0) _exit(126);
    int in = ::open("/dev/null", O_RDONLY);
    int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(out, 2);
    ::dup2(req[0], 3);
    ::dup2(rep[1], 4);
    for (int fd = 5; fd < 256; ++fd) ::close(fd);
    ::execve(shell.c_str(), argv.data(), envp.data());
    _exit(127);
  }
  ::setpgid(pid, pid);
  ::close(req[0]);
  ::close(rep[1]);
  child.pid = pid;
  child.pgid = pid;
  LivePgid = pid;
  child.watch(pid);
  child.req = req[1];
  child.rep = rep[0];
  Reply::Kind why;
  opt<str> ready = child.read_line(cfg.timeout, &why);
  if (not ready or not ready->starts_with("ready ")) {
    say(name + ": the shell didn't start the driver (see " + log.string() + ")\n");
    child.stop();
    return false;
  }
  child.tmp = ready->substr(6);
  return true;
}

Reply FileRun::exec(strv kind, strv request, const str& chunk) {
  spew(child.tmp / "ztst.code", chunk);
  Reply r = child.run(request, cfg.timeout);
  if (r.kind != Reply::OK) child.stop();
  if (cfg.verbose >= 2 or (cfg.verbose and r.kind != Reply::OK)) {
    str what = r.kind == Reply::OK      ? "status " + s::to_string(r.status)
             : r.kind == Reply::TIMEOUT ? str("timed out")
                                        : str("shell died");
    say(str("  [") + str(kind) + "] " + what + "\n");
  }
  return r;
}

// ZTST_prep, ZTST_clean
bool FileRun::prep_or_clean(bool clean) {
  while (not unimplemented and getchunk()) {
    if (dry) continue;
    if (not child.running() and not restart()) {
      if (clean) continue;
      error("the shell died in %prep");
      return false;
    }
    str c = code;
    Reply r = exec(clean ? "clean" : "prep", clean ? "clean" : "prep", c);
    if (r.kind == Reply::OK and r.unimplemented) {
      unimplemented = true;
      unimplemented_text = chomp(slurp(child.tmp / "ztst.skip"));
    }
    if (clean) continue;
    if (r.kind != Reply::OK or r.status != 0) {
      error("non-zero status from preparation code:\n" + c);
      return false;
    }
    prep_code.push_back(c);
  }
  return true;
}

// One test, read; runs it and judges it as ZTST_test does.  Under --only
// the tests before the one chosen run too, for their state, but quietly
// and uncounted.
void FileRun::run_test(const TestText& t) {
  int index = ++test_index;
  messages.push_back(message);
  if (dry) {
    if (dry_reason == "listed") ++counts.listed;
    else if (dry_reason == "unimplemented" and not unexpected_unimplemented) ++counts.ztst_skip;
    else ++counts.not_run;
    return;
  }
  bool chosen = not cfg.only.empty() and
                (cfg.only == "#" + s::to_string(index) or cfg.only == message);
  bool quiet = not cfg.only.empty() and not chosen;
  if (not cfg.only.empty() and only_done) return;
  only_done = chosen;
  optref<const SkipEntry> skip;
  if (cfg.use_skip_list and not chosen) skip = skips.find(name, index, message);
  bool self_skip = skip and skip->get().self_skip();
  if (skip and not self_skip and not cfg.run_skipped) {
    if (quiet) return;
    ++counts.listed;
    result("SKIP", index, skip->get().reason);
    return;
  }

  str why;
  Reply r;
  if (not child.running() and not restart()) {
    why = "the shell could not be started again";
  } else {
    if (cfg.verbose >= 2 and not quiet) say("Running test " + label(index) + "\n");
    sf::path dir = child.tmp;
    spew(dir / "ztst.in", t.qin ? t.in_raw : t.in);
    spew(dir / "ztst.out", t.out);
    spew(dir / "ztst.err", t.err);
    ::unlink((dir / "ztst.skip").c_str());
    str request = "test " + (flags.empty() ? str("-") : flags) + " " + t.diff_out + " " +
                  t.diff_err + " " + (t.qin ? "1" : "0");
    r = exec("test", request, code);
    why = judge(r);
  }
  if (quiet) return;
  if (why == "skip") {
    str text = chomp(slurp(child.tmp / "ztst.skip"));
    if (self_skip) {
      ++counts.ztst_skip;
      result("SELF-SKIP", index, text);
      return;
    }
    why = "skipped itself: " + text;
  }
  if (skip and not self_skip) {
    ++counts.listed;
    if (why.empty()) {
      ++counts.listed_pass;
      say("LISTED BUT PASSES " + label(index) + "\n");
    }
    return;
  }
  if (why.empty()) {
    ++counts.passed;
    result(flags.find('f') != str::npos ? "XFAIL" : "PASS", index);
    if (cfg.verbose >= 2) say("Test successful.\n");
    return;
  }
  failures.push_back(index);
  report_fail(index, why, &r);
}

// ZTST_test's verdict on a test run: empty if it passed, "skip" for
// ZTST_skip, else what failed.
str FileRun::judge(const Reply& r) {
  if (r.kind == Reply::TIMEOUT) return "timed out";
  if (r.kind == Reply::DIED) return "the shell died";
  sf::path t = child.tmp;
  if (r.unimplemented) {
    unimplemented = true;
    unimplemented_text = chomp(slurp(t / "ztst.skip"));
  }
  if (r.skip) return "skip";
  bool xfail = flags.find('f') != str::npos;
  str why;
  if (xstatus != "-" and xstatus != s::to_string(r.status)) {
    why = "bad status " + s::to_string(r.status) + ", expected " + xstatus;
  } else if (flags.find('d') == str::npos and
             not (r.outcmp == '-' ? same(t / "ztst.out", t / "ztst.tout") : r.outcmp == '0')) {
    why = "stdout";
  } else if (flags.find('D') == str::npos and
             not (r.errcmp == '-' ? same(t / "ztst.err", t / "ztst.terr") : r.errcmp == '0')) {
    why = "stderr";
  }
  if (xfail) {
    if (why.empty()) return "expected to fail, but passed";
    if (cfg.verbose >= 2) say("Test failed, as expected.\n");
    return "";
  }
  return why;
}

void FileRun::report_fail(int index, strv why, const Reply* r) {
  ++counts.failed;
  say("FAIL " + label(index) + " (" + str(why) + ")\n");
  if (not cfg.verbose) return;
  say("  code:\n" + code + "\n");
  if (r and r->kind == Reply::OK) {
    sf::path t = child.tmp;
    if (why == "stdout") {
      if (r->outcmp != '-') say(slurp(t / "ztst.outdiff"));
      else show_diff("stdout", t / "ztst.out", t / "ztst.tout");
    } else if (why == "stderr") {
      if (r->errcmp != '-') say(slurp(t / "ztst.errdiff"));
      else show_diff("stderr", t / "ztst.err", t / "ztst.terr");
    } else {
      str err = slurp(t / "ztst.terr");
      if (not err.empty()) say("  error output:\n" + err);
    }
  }
  if (not failmsg.empty())
    say("  The following may (or may not) help identifying the cause:\n" + failmsg + "\n");
}

// Skip-list lines for the failures: by message where it names one test.
void FileRun::emit_skips() {
  if (counts.not_run or counts.file_error) {
    say(name + " | * | " + cfg.emit_reason + "\n");
    return;
  }
  for (int index : failures) {
    const str& m = messages[static_cast<s::size_t>(index - 1)];
    bool unique = not m.empty() and s::count(messages.begin(), messages.end(), m) == 1 and
                  m.find(" | ") == str::npos;
    say(name + " | " + (unique ? m : "#" + s::to_string(index)) + " | " + cfg.emit_reason +
        "\n");
  }
}

Counts FileRun::run() {
  optref<const SkipEntry> whole;
  if (cfg.use_skip_list and cfg.only.empty()) whole = skips.whole_file(name);
  bool whole_self_skip = whole and whole->get().self_skip();
  if (whole and not whole_self_skip and not cfg.run_skipped) {
    dry = true;
    dry_reason = "listed";
    if (cfg.verbose) say(name + ": skipped (" + whole->get().reason + ")\n");
  } else if (not setup() or not start_child()) {
    counts.file_error = true;
    return counts;
  }
  if (not dry) say(name + ": starting.\n");

  bool prep = false, test = false, clean = false, skipok = false;
  while (not unimplemented and getsect(skipok)) {
    if (cursect == "prep") {
      if (prep or test or clean) { error("`prep' section must come first"); break; }
      if (not prep_or_clean(false)) {
        skipok = true;
        dry = true;
        dry_reason = "prep";
      }
      prep = true;
    } else if (cursect == "test") {
      if (test or clean) { error("bad placement of `test' section"); break; }
      // The tests after a failed %prep aren't run; they are counted.
      test_section();
      test = true;
    } else if (cursect == "clean") {
      if (not test or clean) {
        error("bad use of `clean' section");
      } else {
        prep_or_clean(true);
        clean = true;
      }
      skipok = false;
    } else {
      error("bad section name: " + cursect);
    }
  }
  if (unimplemented) {
    // The rest of the file isn't read: count what it holds, as expected
    // self-skips if the skip list says so, else as not run (a failure).
    unexpected_unimplemented = not whole_self_skip;
    dry = true;
    dry_reason = "unimplemented";
    if (cursect == "prep") {
      while (getsect(true) and cursect != "test") {}
      if (cursect == "test") test_section();
    }
    say(name + ": skipped (" + unimplemented_text + ")" +
        (unexpected_unimplemented ? ", not on the skip list" : "") + "\n");
  }
  if (child.running()) child.quit(5);
  if (not cfg.emit_reason.empty()) emit_skips();
  return counts;
}

// ---------------------------------------------------------------------------

void usage() {
  s::fputs(
    "usage: jfsh_ztst [options] FILE...\n"
    "Runs zsh .ztst test files (a name like A01grammar is looked up in the\n"
    "vendored zsh-5.9/Test) under the shell.\n"
    "  --shell PATH        the shell under test (default: the built jfsh)\n"
    "  --path PATH         the tests' $PATH (default /usr/bin:/bin:/usr/sbin:/sbin)\n"
    "  --skip-list FILE    the skip list (default: ztst/skip.txt)\n"
    "  --no-skip-list      run every test\n"
    "  --run-skipped       also run listed tests; report those that pass\n"
    "  --only SEL          run only test SEL of the file (#N or its message)\n"
    "  --emit-skips REASON print skip-list lines for the failures\n"
    "  --results           print a line for every test counted\n"
    "  --timeout SECONDS   per chunk (default 15)\n"
    "  --functions DIR     the shell's function library for $fpath\n"
    "  --keep              keep the scratch tree\n"
    "  -v, -vv             show failures' diffs; also every test\n",
    stderr);
}

int main_(int argc, char** argv) {
  Options cfg;
  cfg.skip_list = cfg.ztst_dir + "/skip.txt";
  vec<str> files;
  for (int i = 1; i < argc; ++i) {
    str a = argv[i];
    auto value = [&]() -> str {
      if (i + 1 >= argc) { usage(); s::exit(2); }
      return argv[++i];
    };
    if (a == "--shell") cfg.shell = value();
    else if (a == "--path") cfg.path = value();
    else if (a == "--skip-list") cfg.skip_list = value();
    else if (a == "--no-skip-list") cfg.use_skip_list = false;
    else if (a == "--run-skipped") cfg.run_skipped = true;
    else if (a == "--only") cfg.only = value();
    else if (a == "--emit-skips") cfg.emit_reason = value();
    else if (a == "--results") cfg.results = true;
    else if (a == "--timeout") cfg.timeout = s::atoi(value().c_str());
    else if (a == "--functions") cfg.functions = value();
    else if (a == "--keep") cfg.keep = true;
    else if (a == "-v") cfg.verbose = 1;
    else if (a == "-vv") cfg.verbose = 2;
    else if (a == "-h" or a == "--help") { usage(); return 0; }
    else if (a.starts_with("-")) { usage(); return 2; }
    else files.push_back(a);
  }
  if (files.empty()) { usage(); return 2; }
  SkipList skips;
  if (cfg.use_skip_list) skips = read_skip_list(cfg.skip_list);

  // A write to a shell that died fails instead of killing the runner; a
  // SIGTERM, SIGINT or SIGHUP takes the shell's process group with it at
  // once, and the watchdog removes the scratch tree (after a SIGKILL it
  // kills the group too).
  ::signal(SIGPIPE, SIG_IGN);
  struct sigaction sa{};
  sa.sa_handler = on_fatal_signal;
  sigemptyset(&sa.sa_mask);
  for (int sig : {SIGTERM, SIGINT, SIGHUP}) ::sigaction(sig, &sa, nullptr);

  Counts total;
  int file_failures = 0;
  for (str f : files) {
    sf::path p = f;
    if (f.find('/') == str::npos) {
      if (not f.ends_with(".ztst")) f += ".ztst";
      p = sf::path(cfg.ztst_dir) / "zsh-5.9" / "Test" / f;
    }
    if (not sf::exists(p)) {
      s::fprintf(stderr, "jfsh_ztst: no such file: %s\n", p.c_str());
      ++file_failures;
      continue;
    }
    p = sf::absolute(p);
    Counts c;
    {
      FileRun run{cfg, skips, p};
      c = run.run();
    }
    str extra;
    if (c.not_run) extra += ", " + s::to_string(c.not_run) + " not run";
    if (c.listed_pass) extra += ", " + s::to_string(c.listed_pass) + " listed but passing";
    if (c.file_error) extra += ", FILE ERROR";
    s::printf("%s: %d passed, %d failed, %d skipped (list), %d skipped (ztst)%s\n",
              p.filename().c_str(), c.passed, c.failed, c.listed, c.ztst_skip, extra.c_str());
    total.passed += c.passed;
    total.failed += c.failed;
    total.listed += c.listed;
    total.ztst_skip += c.ztst_skip;
    total.not_run += c.not_run;
    total.listed_pass += c.listed_pass;
    if (c.failed or c.file_error or c.not_run) ++file_failures;
  }
  if (files.size() > 1)
    s::printf("total: %d passed, %d failed, %d skipped (list), %d skipped (ztst), %d not run, "
              "%d files failing\n",
              total.passed, total.failed, total.listed, total.ztst_skip, total.not_run,
              file_failures);
  return file_failures ? 1 : 0;
}

}  // namespace
}  // namespace jfsh

int main(int argc, char** argv) { return jfsh::main_(argc, argv); }
