// M19 phase 19a: `{name}` fd allocation (`{name}>file`, `{name}<file`,
// `{name}>&N`, `{name}>&-`, here-documents, `{name}&>file`), checked
// against zsh 5.9 (`zsh -f -c`).  The numbers given out are zsh's: the
// lowest free fd from 10, after the ones the shell keeps (zsh's SHTTY and
// SHIN), so they are checked running the binary with no terminal and only
// fds 0-2 open; the rest runs in process.

#include <cctype>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;
namespace sf = s::filesystem;

str out(Shell& sh, strv src) { return sh.run(src).out; }

// Runs the jfsh binary with `args` in `dir`, standard input /dev/null,
// standard output and error together, no controlling terminal and no fd
// above 2 open: what jfsh opens for itself is all there is.  `nofile`
// lowers the open-file limit first; a signal's death is 128 + it.
test::Run jfsh(const vec<str>& args, const sf::path& dir, rlim_t nofile = 0) {
  TempDir io;
  sf::path out_path = io.path / "out";
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    int in  = ::open("/dev/null", O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(out, 2);
    for (int fd = 3; fd < 1024; ++fd) ::close(fd);
    if (nofile) {
      struct rlimit rl{nofile, nofile};
      ::setrlimit(RLIMIT_NOFILE, &rl);
      // LeakSanitizer (a build with sanitizers) wants fds of its own.
      ::setenv("ASAN_OPTIONS", "detect_leaks=0", 1);
    }
    if (::chdir(dir.c_str()) != 0) _exit(126);
    vec<char*> argv{const_cast<char*>(JFSH_BINARY), const_cast<char*>("--norouter"),
                    const_cast<char*>("--no-zsh-compat-rc"), const_cast<char*>("-f")};
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    ::execv(JFSH_BINARY, argv.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  s::ifstream f{out_path};
  int rc = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
  return {rc, str(s::istreambuf_iterator<char>(f), {}), {}};
}

// -c and a script keep their input open on fd 10 (zsh's SHIN), standard
// input doesn't; `.` keeps the file it reads; the coprocess's pipes and
// the shell's children's own fds count; jfsh's own (its signal pipe) are
// out of the way.
TEST(FdallocM19a, NumbersAsZshGivesThem) {
  TempDir dir;
  auto rw = sf::perms::owner_read | sf::perms::owner_write;
  auto c = [&](strv src) { return jfsh({"-c", str(src)}, dir.path).out; };
  EXPECT_EQ(c("exec {a}>/dev/null {b}</dev/null; echo $a $b; : {c}>/dev/null; echo c=$c; "
              "exec 3>/dev/null; exec {d}>&3; echo d=$d"),
            "11 12\nc=13\nd=14\n");
  EXPECT_EQ(c("coproc cat; exec {a}>/dev/null; echo $a; kill %1"), "12\n");
  EXPECT_EQ(c("exec {f}>/dev/null; echo f=$f; (exec {h}>/dev/null; echo h=$h); "
              "echo $(exec {i}>/dev/null; echo i=$i); f() { exec {j}>/dev/null; echo j=$j; }; f; "
              "eval 'exec {k}>/dev/null; echo k=$k'"),
            "f=11\nh=12\ni=12\nj=12\nk=13\n");
  dir.file("srcf", "exec {a}>/dev/null; echo $a\n", rw);
  EXPECT_EQ(c(". ./srcf; exec {b}>/dev/null; echo b=$b"), "12\nb=11\n");
  EXPECT_EQ(jfsh({"./srcf"}, dir.path).out, "11\n");
  EXPECT_EQ(jfsh({"-s"}, dir.path).out, "");
  // The shell's own are refused.
  EXPECT_EQ(c("x=10; exec {x}>&-; echo rc=$?; x=11; exec {x}>&-; echo rc=$?; "
              "exec {a}>/dev/null; x=$a; exec {x}>&-; echo rc=$?; echo hi >&$a; echo rc=$?"),
            "jfsh:1: file descriptor 10 used by shell, not closed\nrc=1\n"
            "jfsh:1: failed to close file descriptor 11: bad file descriptor\nrc=0\nrc=0\n"
            "jfsh:1: 11: bad file descriptor\nrc=1\n");
  EXPECT_EQ(c("true >&10; echo rc=$?; exec {a}>&10; echo rc=$?"),
            "jfsh:1: 10: bad file descriptor\nrc=1\njfsh:1: 10: bad file descriptor\nrc=1\n");
  // The parameter's fd as zsh's zstrtol reads it.
  EXPECT_EQ(c("x=16#c; exec {a}>/dev/null {b}>/dev/null; exec {x}>&-; echo rc=$?; x=0x0d; "
              "exec {x}>&-; echo rc=$?; x=' 13'; exec {x}>&-; echo rc=$?"),
            "rc=0\njfsh:1: failed to close file descriptor 13: bad file descriptor\nrc=0\n"
            "jfsh:1: failed to close file descriptor 13: bad file descriptor\nrc=0\n");
  // NO_CLOBBER keeps a parameter holding an fd `{name}` opened (zsh's
  // read redirection then also says errno 0).
  str errno0 = s::strerror(0);
  errno0[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(errno0[0])));
  EXPECT_EQ(c("setopt noclobber; exec {a}>/dev/null; exec {a}>/dev/null; echo rc=$? $a; "
              "exec {a}</dev/null; echo rc=$? $a; exec {a}>|/dev/null; echo rc=$? $a; "
              "a=011; exec {a}>/dev/null; echo rc=$?; exec {a}>&-; exec {a}>/dev/null; echo $a"),
            "jfsh:1: can't clobber parameter a containing file descriptor 11\nrc=1 11\n"
            "jfsh:1: can't clobber parameter a containing file descriptor 11\n"
            "jfsh:1: " + errno0 + ": /dev/null\nrc=1 11\n"
            "jfsh:1: can't clobber parameter a containing file descriptor 11\nrc=1 11\n"
            "jfsh:1: can't clobber parameter a containing file descriptor 11\nrc=1\n11\n");
}

// The coprocess's pipes (11 and 14 here), print -p after it is gone (the
// shell dies of SIGPIPE, as zsh), and a low open-file limit: the signal
// pipe then stays below 10 (moved out of a redirection's way), and pipes
// that can't go above 9 stay where they are.
TEST(FdallocM19a, CoprocessFdsAndLimits) {
  TempDir dir;
  auto c = [&](strv src, rlim_t nofile = 0) { return jfsh({"-c", str(src)}, dir.path, nofile); };
  // (zsh leaves print -p writing to the closed fd 14, and read -p reading
  // the closed 11: jfsh forgets a pipe closed so.)
  EXPECT_EQ(c("coproc cat; x=14; exec {x}>&-; print -p hi; echo rc=$?").out,
            "jfsh:print:1: -p: no coprocess\nrc=1\n");
  EXPECT_EQ(c("coproc cat; x=11; exec {x}<&-; read -p l; echo rc=$?; kill %1").out,
            "jfsh:read:1: -p: no coprocess\nrc=1\n");
  auto r = c("coproc true; wait; print -p hi; echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 128 + SIGPIPE);
  // The signal pipe's ends are no fds of the user's: under no low limit
  // they are 1022 and 1023, under one 8 and 9, and print -u, read -u,
  // syswrite, sysread, sysseek, zselect and `{x}>&-` see a closed fd
  // there, as zsh (which has no such pipe) does; sysopen -u, zsocket -d and
  // ztcp -d move it out of the way, so a signal's byte never lands in the
  // user's file.
  EXPECT_EQ(c("print -u 1022 hi; echo rc=$?; read -t 0.1 -u 1023 x; echo rc=$? x=$x", 1024).out,
            "jfsh:print:1: bad file number: 1022\nrc=1\nrc=1 x=\n");
  EXPECT_EQ(c("print -u 8 hi; echo rc=$?; read -t 0.1 -u 9 x; echo rc=$? x=$x; "
              "zmodload zsh/system zsh/zselect; syswrite -o 8 x; echo rc=$?; sysread -i 9 y; "
              "echo rc=$?; sysseek -u 9 0; echo rc=$?; x=8; exec {x}>&-; echo rc=$?; "
              "zselect -t 10 -r 9; echo rc=$?; sleep 0.1 & wait; echo ok", 16).out,
            "jfsh:print:1: bad file number: 8\nrc=1\nrc=1 x=\nrc=2\nrc=2\nrc=2\n"
            "jfsh:1: failed to close file descriptor 8: bad file descriptor\nrc=0\n"
            "jfsh:zselect:1: error on select: bad file descriptor\nrc=1\nok\n");
  for (rlim_t n : {13u, 16u})
    EXPECT_EQ(c("trap 'echo got' USR1; zmodload zsh/system; sysopen -w -o creat -u 9 h; "
                "sysopen -w -o creat -u 8 f; kill -USR1 $$; sleep 0.1 & wait; echo ok; "
                "[[ -s f || -s h ]] || echo empty", n).out,
              "got\nok\nempty\n") << n;
  // read -q of one is read's end of input (2); `[[ -e /dev/fd/N ]]` finds
  // no file.
  EXPECT_EQ(c("read -u 1023 -q v; echo q=$?; [[ -e /dev/fd/1023 ]]; echo e=$?", 1024).out,
            "q=2\ne=1\n");
  EXPECT_EQ(c("read -u 9 -q v; echo q=$?; [[ -e /dev/fd/9 ]]; echo e=$?; "
              "[[ -e /dev/fd/1 ]]; echo e1=$?", 13).out,
            "q=2\ne=1\ne1=0\n");
  // With no fd left to move the signal pipe to, it goes for the time being
  // (a redirection's fd closed after a group is never it).
  for (rlim_t n : {13u, 14u})
    EXPECT_EQ(c("exec 3>/dev/null 5>/dev/null 6>/dev/null 7>/dev/null; exec {a}>x {b}>y; "
                "{ exec 4>&-; exec 9>h; echo in } 4>/dev/null; echo out; trap 'echo got' USR1; "
                "kill -USR1 $$; sleep 0.1 & wait; echo end", n).out,
              "in\nout\ngot\nend\n") << n;
  // A redirection copies its fd away before opening anything above 9
  // (zsh's addfd); one that can't be copied is zsh's error, which ends the
  // line, the fd left alone.
  EXPECT_EQ(c("exec 8>f8; echo hi >&8; echo b $?; echo x >&2; cat f8", 13).out,
            "b 0\nx\nhi\n");
  auto r12 = c("exec 8>f9; echo hi >&8; echo b $?; echo x >&2; cat f9", 12);
  EXPECT_EQ(r12.out, "jfsh:1: cannot duplicate fd 1: too many open files\n");
  EXPECT_EQ(r12.rc, 1);
  // Out of fds there, zsh's addfd message, which ends the line.
  EXPECT_EQ(c("exec {a}>/dev/null; exec {b}>/dev/null; echo b=$b", 12).out,
            "jfsh:1: cannot moved fd 3: too many open files\n");
  EXPECT_EQ(c("exec {a}>/dev/null; exec {b}>/dev/null; echo b=$b", 12).rc, 1);
  for (rlim_t n : {12u, 13u, 16u}) {
    EXPECT_EQ(c("exec {a}>/dev/null; echo a=$a; exec 8>/dev/null 9>/dev/null; sleep 0.1 & wait; "
                "echo ok", n).out,
              "a=11\nok\n") << n;
    EXPECT_EQ(c("coproc cat; print -p x; read -p y; echo y=$y; kill %1", n).out, "y=x\n") << n;
  }
}

// A fifo is opened once, sourced or run as a script.
TEST(FdallocM19a, FifoInput) {
  TempDir dir;
  sf::path fifo = dir.path / "ff";
  ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
  Shell sh;
  test::InDir in{dir.path};
  EXPECT_EQ(out(sh, "(echo 'echo sourced $1' > ff &); source ./ff arg; echo after"),
            "sourced arg\nafter\n");
  pid_t writer = ::fork();
  if (writer == 0) {
    int fd = ::open(fifo.c_str(), O_WRONLY);
    strv text = "echo script $0\n";
    if (fd >= 0) test::write_text(fd, text);
    _exit(0);
  }
  EXPECT_EQ(jfsh({"./ff"}, dir.path).out, "script ./ff\n");
  int st = 0;
  ::waitpid(writer, &st, 0);
}

// A background job's child keeps its redirections (nothing copied to put
// back, as zsh's forked child) but still waits for its process
// substitutions and MULTIOS copies, its own fds closed first so they see
// the end of their input: `wait` waits for them too.
TEST(FdallocM19a, ProcessSubstitutionsInTheBackground) {
  Shell sh;
  TempDir t;
  test::InDir in{t.path};
  EXPECT_EQ(out(sh, "echo z > >(sleep .3; cat >h1) & wait; echo h=$(cat h1)"), "h=z\n");
  EXPECT_EQ(out(sh, "echo z 2> >(sleep .3; cat >h2) >&2 & wait; echo h=$(cat h2)"), "h=z\n");
  EXPECT_EQ(out(sh, "coproc echo z > >(sleep .3; cat >h3); wait; echo h=$(cat h3)"), "h=z\n");
  EXPECT_EQ(out(sh, "{ echo y > >(sleep .3; cat >h4) } & wait; echo h=$(cat h4)"), "h=y\n");
  EXPECT_EQ(out(sh, "echo a >h5 >h6 & wait; cat h5 h6"), "a\na\n");
  EXPECT_EQ(out(sh, "cat < <(echo pp) & wait"), "pp\n");
}

// Every kind of redirection gives an fd; `{name}>&-` (or `<&-`) closes it.
TEST(FdallocM19a, Forms) {
  Shell sh;
  TempDir t;
  test::InDir in{t.path};
  EXPECT_EQ(out(sh, "exec {a}>f; echo hi >&$a; exec {a}>&-; cat f; exec {a}>>f; echo two >&$a; "
                    "exec {a}>&-; cat f"),
            "hi\nhi\ntwo\n");
  EXPECT_EQ(out(sh, "echo x > g; exec {a}<>g; read l <&$a; echo $l; exec {a}<&-; echo rc=$?"),
            "x\nrc=0\n");
  EXPECT_EQ(out(sh, "exec {a}<<<\"here\"; read l <&$a; echo $l; exec {a}<&-"), "here\n");
  EXPECT_EQ(out(sh, "exec {a}<<E\ndoc $((1+1))\nE\nread l <&$a; echo $l; exec {a}<&-"),
            "doc 2\n");
  EXPECT_EQ(out(sh, "exec {a}<<-E\n\ttab\n\tE\ncat <&$a; exec {a}<&-"), "tab\n");
  EXPECT_EQ(out(sh, "exec {a}< <(echo ps); read l <&$a; echo $l; exec {a}<&-"), "ps\n");
  EXPECT_EQ(out(sh, "exec {a}>&1; echo viaa >&$a; exec {a}>&-"), "viaa\n");
  // `{name}&>file` and `{name}>&file` send standard error there too.
  EXPECT_EQ(out(sh, "exec {a}&>f2; echo rc=$?; echo err >&2; echo out >&$a; exec 2>&- {a}>&-; "
                    "cat f2"),
            "rc=0\nerr\nout\n");
  EXPECT_EQ(out(sh, "eval 'echo x; echo y >&2' {a}&>f3; cat f3; exec {a}>&-; "
                    "echo hi {a}&>>f3; echo z >&$a; cat f3; exec {a}>&-"),
            "x\ny\nhi\ny\nz\n");
  // Not only after `exec`: the fd stays open after the command.
  EXPECT_EQ(out(sh, "f() { echo inf; }; f {a}>/dev/null; echo hi >&$a && echo open; "
                    "exec {a}>&-"),
            "inf\nopen\n");
  EXPECT_EQ(out(sh, "echo {a}>/dev/null x; echo hi >&$a && echo open; exec {a}>&-"),
            "x\nopen\n");
  EXPECT_EQ(out(sh, "f() { exec {a}<<E\nin func\nE\ncat <&$a; exec {a}<&-; }; f; which f"),
            "in func\nf () {\n\texec {a}<<E\nin func\nE\n\tcat <&$a\n\texec {a}<&-\n}\n");
  EXPECT_EQ(out(sh, "f() { exec {a}<<<x {b}&>/dev/null {c}>&-; }; which f"),
            "f () {\n\texec {a}<<< x {b}&> /dev/null {c}>&-\n}\n");
}

// The parameter: an integer when new (or an array or association), its
// type kept otherwise (zsh's setiparam); any identifier, `{9}` too.
TEST(FdallocM19a, TheParameter) {
  Shell sh;
  auto typed = [&](strv src) {
    return out(sh, str(src) + "; typeset -p a | sed 's/=.*//'; exec {a}>&-");
  };
  EXPECT_EQ(typed("unset a; exec {a}>/dev/null"), "typeset -i a\n");
  EXPECT_EQ(typed("unset a; a=x; exec {a}>/dev/null"), "typeset a\n");
  // (In a subshell: a float is no fd for `{a}>&-` to close.)
  EXPECT_EQ(out(sh, "(unset a; typeset -F a=1.5; exec {a}>/dev/null; "
                    "typeset -p a | sed 's/=.*//')"),
            "typeset -F a\n");
  EXPECT_EQ(typed("unset a; typeset -A a; exec {a}>/dev/null"), "typeset -i a\n");
  EXPECT_EQ(typed("unset a; a=(1 2); exec {a}>/dev/null"), "typeset -i a\n");
  EXPECT_EQ(out(sh, "unset a; f() { local a; exec {a}>/dev/null; typeset -p a | sed 's/=.*//'; "
                    "exec {a}>&-; }; f; (( ${+a} )) || echo unset"),
            "typeset a\nunset\n");
  EXPECT_EQ(out(sh, "set --; exec {9}>/dev/null; echo $#; exec {9}>&-; exec {_x9}>/dev/null; "
                    "[[ $_x9 == <10-> ]] && echo ok; exec {_x9}>&-"),
            "9\nok\n");
  auto r = sh.run("exec {1a}>/dev/null; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:1: not an identifier: 1a\n");
  EXPECT_EQ(r.out, "");
  r = sh.run("readonly r; exec {r}>/dev/null; echo rc=$? r=$r; exec {r}<<<x; echo rc=$?; "
             "exec {r}>&-; echo rc=$?");
  EXPECT_EQ(r.out, "rc=1 r=\nrc=1\nrc=1\n");
  EXPECT_EQ(r.err, "jfsh:1: can't allocate file descriptor to readonly parameter r\n"
                   "jfsh:1: can't allocate file descriptor to readonly parameter r\n"
                   "jfsh:1: can't close file descriptor from readonly parameter r\n");
  r = sh.run("for x in abc '' 12abc 0#2; do exec {x}>&-; echo rc=$?; done; unset x; "
             "exec {x}>&-; echo rc=$?");
  EXPECT_EQ(r.out, "rc=1\nrc=1\nrc=1\nrc=1\nrc=1\n");
  str bad = "jfsh:1: parameter x does not contain a file descriptor\n";
  EXPECT_EQ(r.err, bad + bad + bad + bad + bad);
  r = sh.run("x=1#2; exec {x}>&-; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:1: invalid base (must be 2 to 36 inclusive): 1\n");
  EXPECT_EQ(r.out, "");
  r = sh.run("exec {a}<&abc; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:1: file number expected\n");
  EXPECT_EQ(r.out, "");
}

// Blanks may come between `{name}` and a redirection with no fd of its
// own; the redirections after a `{name}` see the fd it put there.
TEST(FdallocM19a, BlanksAndLaterRedirections) {
  Shell sh;
  TempDir t;
  test::InDir in{t.path};
  EXPECT_EQ(out(sh, "echo {a} >/dev/null; echo hi >&$a && echo open; exec {a}>&-"),
            "\nopen\n");
  EXPECT_EQ(out(sh, "echo x {a}\t>>f0; echo hi >&$a; exec {a}>&-; cat f0"), "x\nhi\n");
  EXPECT_EQ(out(sh, "unset a; echo {a} 2>/dev/null; echo a=$a"), "{a}\na=\n");
  EXPECT_EQ(out(sh, "echo {a} x"), "{a} x\n");
  EXPECT_EQ(out(sh, "f() { echo {a} >/dev/null }; which f"), "f () {\n\techo {a}> /dev/null\n}\n");
  EXPECT_EQ(out(sh, "exec {a}>f1 8>&$a; echo hi >&8; cat f1; exec 8>&- {a}>&-"), "hi\n");
  EXPECT_EQ(out(sh, "echo hi {a}>f2 >&$a; cat f2; exec {a}>&-"), "hi\n");
  EXPECT_EQ(out(sh, "cat {a}<<<x <&$a; exec {a}<&-"), "x\n");
  EXPECT_EQ(out(sh, "exec {fd}>f3 2>&$fd; echo err >&2; exec {fd}>&-; cat f3"), "err\n");
  // (In a subshell: the fd stays open.)
  auto r = sh.run("(echo hi {a}>f5 >gg*; echo after)");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: gg*\n");
  EXPECT_EQ(r.out, "");
}

// `{name}>` is a simple command's: in command position its `{` opens a
// group, and after a compound command it is out of place.
TEST(FdallocM19a, OnlyASimpleCommandsRedirection) {
  Shell sh;
  TempDir t;
  test::InDir in{t.path};
  auto r = sh.run("{a}>/dev/null; echo a=$a");
  EXPECT_EQ(r.err, "jfsh:1: command not found: a\n");
  EXPECT_EQ(r.out, "a=\n");
  for (auto [src, near] : {s::pair{"{a}>/dev/null echo hi", "echo"},
                           {"x=1 {a}>/dev/null", "{"},
                           {"nocorrect {a}>/dev/null", "{"},
                           {"while false; do :; done {a}>/dev/null", "{a}"},
                           {"if true; then :; fi {a}>/dev/null", "{a}"},
                           {"case x in x) ;; esac {a}>/dev/null", "{"},
                           {"[[ x ]] {a}>/dev/null", "{"},
                           {"(( 1 )) {a}>/dev/null", "{"},
                           {"f() { : } {a}>/dev/null", "{"},
                           {"( : ) {a}>/dev/null", "{"},
                           {"{ : } {a}>/dev/null", "{"}}) {
    r = sh.run(src);
    EXPECT_EQ(r.err, "jfsh:1: parse error near `" + str(near) + "'\n") << src;
    EXPECT_EQ(r.rc, 1) << src;
  }
  // Redirections may come before a compound command (zsh's par_cmd),
  // and a `{name}>` after them opens a group.
  r = sh.run("2>/dev/null {a}>/dev/null; echo a=$a");
  EXPECT_EQ(r.out, "a=\n");
  r = sh.run(">/dev/null {a}>/dev/null echo hi");
  EXPECT_EQ(r.err, "jfsh:1: parse error near `echo'\n");
  EXPECT_EQ(out(sh, ">/dev/null {echo hi}; echo rc=$?; >/dev/null if true; then echo x; fi; "
                    ">/dev/null ( echo x ); >/dev/null for i in 1; do echo x; done; "
                    ">/dev/null [[ x ]]; echo rc=$?"),
            "rc=0\nrc=0\n");
  EXPECT_EQ(out(sh, "f() { >/dev/null {echo x}; >o3 if true; then echo x; fi 2>&1 }; which f"),
            "f () {\n\t{\n\t\techo x\n\t} > /dev/null\n\tif true\n\tthen\n\t\techo x\n"
            "\tfi > o3 2>&1\n}\n");
  // Before a named function's definition they are the function's (zsh's
  // redir_prog), shown after its `}`; before an anonymous one the call's.
  EXPECT_EQ(out(sh, ">fo1 function foo { echo foo; }; [[ -e fo1 ]] || echo none; foo; cat fo1; "
                    "functions foo"),
            "none\nfoo\nfoo () {\n\techo foo\n} > fo1\n");
  EXPECT_EQ(out(sh, ">s2 foo() echo y; foo; cat s2; functions foo"),
            "y\nfoo () {\n\techo y\n} > s2\n");
  EXPECT_EQ(out(sh, ">s3 function foo { echo z; } >s4; foo; cat s3 s4; functions foo"),
            "z\nz\nfoo () {\n\techo z\n} > s3 > s4\n");
  EXPECT_EQ(out(sh, "2>/dev/null >s5 foo bar() { echo w; }; bar; cat s5; functions foo"),
            "w\nfoo () {\n\techo w\n} 2> /dev/null > s5\n");
  EXPECT_EQ(out(sh, "f() { >o6 function g { echo in; }; }; which f"),
            "f () {\n\tg () {\n\t\techo in\n\t} > o6\n}\n");
  EXPECT_EQ(out(sh, ">/dev/null function { echo anon; }; >/dev/null () { echo anon2; }; "
                    "echo rc=$?"),
            "rc=0\n");
  // And before `time`.
  EXPECT_EQ(out(sh, ">o7 time { echo t; }; cat o7"), "t\n");
  EXPECT_EQ(out(sh, "echo {a} {b}>/dev/null; exec {b}>&-"), "{a}\n");
  EXPECT_EQ(out(sh, "repeat 1 : {a}>/dev/null; echo hi >&$a && echo open; exec {a}>&-"),
            "open\n");
}

}  // namespace
}  // namespace jfsh
