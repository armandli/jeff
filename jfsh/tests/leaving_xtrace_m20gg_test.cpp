// M20 phase 20gg: leaving the shell, xtrace and small expansion cases.
// An `exit` that unwinds functions outlives a failure in their EXIT traps,
// loops around a function a trap ended, `always` blocks after an `exit`,
// assignments traced as they expand (zsh 5.9's addvars and execcmd_exec),
// (z) with (qq), MAGIC_EQUAL_SUBST in (q), $ARGC.  Expected values from zsh
// 5.9 (`zsh -f`) but where a comment says they are jfsh's own.  Each script
// runs in the binary as a file, a -c string and standard input, which leave
// the shell by different routes.

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>
#include <pty_rig.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

#ifdef JFSH_BINARY
using test::Pty;
using test::TempDir;
namespace sf = s::filesystem;

// How a script is given to the shell.
enum Form : int { File = 1, String = 2, Input = 4, All = 7 };

struct Case {
  const char* src;
  const char* out;
  int         rc;
  int         forms;
  const char* err = nullptr;   // its stderr, where the test looks at it
};

// A $ZDOTDIR with `rc` as its .jfshrc.
struct Rc {
  TempDir dir;
  explicit Rc(strv rc) {
    dir.file(".jfshrc", rc, sf::perms::owner_read | sf::perms::owner_write);
  }
  str path() const { return dir.path.string(); }
};

str slurp(const sf::path& p) {
  s::ifstream f{p};
  return str(s::istreambuf_iterator<char>(f), {});
}

// Runs `src` in a directory of its own with files ab and ac, in a session
// of its own (some signal themselves).
void expect_run(const Case& c, Form form) {
  TempDir io, dir;
  sf::path script = io.path / "s", out = io.path / "out",
           err = io.path / "err";
  { s::ofstream{script} << c.src << '\n'; }
  { s::ofstream{dir.path / "ab"}; }
  { s::ofstream{dir.path / "ac"}; }
  vec<str> args{"jfsh", "--norouter", "--no-zsh-compat-rc", "-f"};
  if (form == File)        args.push_back(script.string());
  else if (form == String) args.insert(args.end(), {"-c", c.src});
  else                     args.push_back("-s");
  vec<str>   envs{"PATH=/usr/bin:/bin", "HOME=" + dir.path.string(), "PS1=", "PS2=", "TERM=dumb"};
  vec<char*> argv, envp;
  for (auto& a : args) argv.push_back(a.data());
  for (auto& e : envs) envp.push_back(e.data());
  argv.push_back(nullptr);
  envp.push_back(nullptr);
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    ::dup2(::open(form == Input ? script.c_str() : "/dev/null", O_RDONLY), 0);
    ::dup2(::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600), 1);
    ::dup2(::open(err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600), 2);
    if (::chdir(dir.path.c_str()) != 0) _exit(126);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  EXPECT_EQ(slurp(out), c.out) << "form " << form << ":\n" << c.src;
  if (c.err) { EXPECT_EQ(slurp(err), c.err) << "form " << form << ":\n" << c.src; }
  EXPECT_EQ(WIFEXITED(st) ? WEXITSTATUS(st) : -1, c.rc) << "form " << form << ":\n" << c.src;
}

void expect_case(const Case& c) {
  for (Form form : {File, String, Input})
    if (c.forms & form) expect_run(c, form);
}

// An `exit` unwinds a function whose EXIT trap calls a cleanup function that
// fails: under ERR_RETURN or ERR_EXIT only that trap ends, and the traps
// around it still run, with the exit's status.
TEST(LeavingXtraceM20gg, HeldExitOutlivesACleanupThatFails) {
  const Case cases[] = {
      {"trap 'print out $?' EXIT\n"
       "cl() { [[ -e nosuch ]] && rm nosuch }\n"
       "setopt errreturn\n"
       "f() { trap 'cl; print c' EXIT; exit 9 }\n"
       "f\n"
       "print no",
       "out 9\n", 9, All},
      {"zshexit() { print zx $? }\n"
       "trap 'print out $?' EXIT\n"
       "cl() { [[ -e nosuch ]] && rm nosuch }\n"
       "setopt errreturn\n"
       "g() { trap 'print g $?' EXIT; f }\n"
       "f() { trap 'cl; print c' EXIT; exit 9 }\n"
       "g\n"
       "print no",
       "g 0\n"
       "out 9\n"
       "zx 9\n", 9, All},
      {"cl() { [[ -e nosuch ]] && rm nosuch }\n"
       "setopt errreturn\n"
       "f() { trap 'cl; print c' EXIT; exit 9 }\n"
       "( trap 'print sub $?' EXIT; f )\n"
       "print after $?",
       "sub 9\n", 9, All},
      {"trap 'print out $?' EXIT\n"
       "f() { trap 'print t $?' EXIT; true; exit 9 }\n"
       "setopt errexit\n"
       "f",
       "t 0\n"
       "out 9\n", 9, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own: zsh loses the outer traps where the failing command is in the
// trap itself or under ERR_EXIT.  No cleanup is lost here.
TEST(LeavingXtraceM20gg, HeldExitOutlivesATrapsFailure) {
  const Case cases[] = {
      {"trap 'print out $?' EXIT\n"
       "setopt errexit\n"
       "f() { trap 'false; print c' EXIT; exit 9 }\n"
       "f",
       "out 9\n", 9, All},
      {"trap 'print out $?' EXIT\n"
       "setopt errreturn\n"
       "f() { trap 'false; print c' EXIT; exit 9 }\n"
       "f",
       "out 9\n", 9, All},
      {"zshexit() { print zx $? }\n"
       "trap 'print out $?' EXIT\n"
       "setopt errexit\n"
       "cl() { false; print no }\n"
       "g() { trap 'print g $?' EXIT; f }\n"
       "f() { trap 'cl; print c' EXIT; exit 9 }\n"
       "g",
       "g 0\n"
       "out 9\n"
       "zx 9\n", 9, All},
      {"trap 'print out $?' EXIT\n"
       "setopt errexit\n"
       "TRAPUSR1() { exit 7 }\n"
       "f() { trap 'false; print c' EXIT; kill -USR1 $$; print no }\n"
       "f",
       "out 7\n", 7, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own: in a function's EXIT trap that an `exit` runs zsh ends the
// trap once a function it called returns, and skips the `rm` after it.
TEST(LeavingXtraceM20gg, AnExitsTrapGoesOnAfterAFunction) {
  const Case cases[] = {
      {"g() { : }\n"
       "f() { trap 'g; rm ab; print removed' EXIT; exit 3 }\n"
       "( f )\n"
       "print $? *",
       "removed\n"
       "3 ac\n", 0, All},
      {"g() { return 2 }\n"
       "f() { trap 'g; print rest $?' EXIT; exit 3 }\n"
       "trap 'print out $?' EXIT\n"
       "f",
       "rest 2\n"
       "out 3\n", 3, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A function that a TRAPxxx's `return N` ended leaves the error only: the
// loop around it ends with 1, not N.
TEST(LeavingXtraceM20gg, LoopsEndWithOneAfterATrappedFunction) {
  const Case cases[] = {
      {"TRAPZERR() { return 2 }\n"
       "f() { false; print b }\n"
       "eval 'for i in 1 2; do f; done'\n"
       "print a $?",
       "a 1\n", 0, All},
      {"trap 'print ex $?' EXIT\n"
       "TRAPZERR() { return -1 }\n"
       "f() { false; print b }\n"
       "for i in 1 2; do f; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPZERR() { return -1 }\n"
       "f() { false; print b }\n"
       "for i in 1 2; do f; done",
       "", 1, String},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "while :; do f; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "while :; do f; done",
       "", 1, String},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "until false; do f; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "until false; do f; done",
       "", 1, String},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "repeat 3; do f; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "repeat 3; do f; done",
       "", 1, String},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "for ((i=0;i<3;i++)); do f; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "for ((i=0;i<3;i++)); do f; done",
       "", 1, String},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "for i in 1; do kill -USR1 $$; done",
       "ex 1\n", 1, File | Input},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { return 3 }\n"
       "for i in 1; do kill -USR1 $$; done",
       "", 0, String},
  };
  for (const auto& c : cases) expect_case(c);
}

// `return`, `break` and `continue` in an always block don't take back the
// `exit` of its try list.
TEST(LeavingXtraceM20gg, AlwaysBlocksKeepAnExit) {
  const Case cases[] = {
      {"f() { { exit 3 } always { return 4 } }\n"
       "f\n"
       "print after $?",
       "", 3, All},
      {"f() { { { exit 3 } always { print a } } always { return 4 } }\n"
       "f\n"
       "print after $?",
       "a\n", 3, All},
      {"f() { { exit 3 } always { eval 'return 4' } }\n"
       "f\n"
       "print after $?",
       "", 3, All},
      {"for i in 1 2; do { exit 3 } always { break }; done\n"
       "print after $?",
       "", 3, All},
      {"trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { exit 5 }\n"
       "f() { { kill -USR1 $$ } always { return 4 } }\n"
       "f\n"
       "print after $?",
       "ex 5\n", 5, All},
      {"f() { for i in 1 2; do { return 3 } always { break }; done; print no }\n"
       "f\n"
       "print after $?",
       "after 3\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `break` that leaves the caller's loop waits for the function's EXIT trap.
TEST(LeavingXtraceM20gg, BreakOutOfAFunctionRunsItsExitTrap) {
  const Case cases[] = {
      {"f() { trap 'print Q; for i in 1 2; do print $i; break; done; print r' EXIT; break }\n"
       "for i in 1 2; do f; print l; done\n"
       "print a",
       "Q\n"
       "1\n"
       "r\n"
       "a\n", 0, All},
      {"f() { TRAPEXIT() { print Q }; continue; print no }\n"
       "for i in 1 2; do f; print l; done\n"
       "print a",
       "Q\n"
       "Q\n"
       "a\n", 0, All},
      {"trap 'print OUT $?' EXIT\n"
       "f() { trap 'print Q $?' EXIT; { exit 5 } always { break }; print b }\n"
       "for i in 1 2; do f; done\n"
       "print after $?",
       "Q 0\n"
       "OUT 5\n", 5, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// With ERR_RETURN the caller of a function a TRAPINT ended returns too, so
// the loop around keeps N.
TEST(LeavingXtraceM20gg, ErrReturnKeepsATrapIntsStatus) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "TRAPINT() { print T; return 3 }\n"
       "f() { kill -INT $$; print b }\n"
       "g() { for i in 1 2; do f; print l; done; print g }\n"
       "g\n"
       "print after $?",
       "T\n", 3, All},
      {"setopt errreturn\n"
       "TRAPINT() { print T; return 3 }\n"
       "f() { kill -INT $$; print b }\n"
       "while :; do f; print l; done",
       "T\n", 3, All},
      {"setopt errreturn\n"
       "TRAPINT() { print T; return 3 }\n"
       "f() { kill -INT $$; print b }\n"
       "for i in 1; do f || print x; done",
       "T\n", 3, All},
      {"setopt errreturn\n"
       "TRAPINT() { print T; return 3 }\n"
       "f() { kill -INT $$; print b }\n"
       "for i in 1; do f && print x; done",
       "T\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `builtin command` is a precommand modifier after another, with
// POSIX_BUILTINS too.
TEST(LeavingXtraceM20gg, BuiltinCommandRunsTheCommand) {
  const Case cases[] = {
      {"setopt posixbuiltins\n"
       "builtin command print x",
       "x\n", 0, All},
      {"builtin command print x; builtin command -v print",
       "print\n", 0, All},
      {"A=1 builtin command env | grep '^A='",
       "A=1\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The target of an external command's redirection is expanded in the child
// that runs it, a builtin's in the shell.
TEST(LeavingXtraceM20gg, RedirectionTargetsExpandInTheChild) {
  const Case cases[] = {
      {"/bin/echo a >${y:=ff}\n"
       "print \"<$y>\"; cat ff",
       "<>\n"
       "a\n", 0, All},
      {"print a >${y:=ff}\n"
       "print \"<$y>\"; cat ff",
       "<ff>\n"
       "a\n", 0, All},
      {"integer n=0\n"
       "/bin/echo a >f$((++n))\n"
       "print $n; cat f1\n"
       "/bin/echo a >$((1/0)); print r $?",
       "0\n"
       "a\n"
       "r 1\n", 0, All},
      {"f() { print F; }\n"
       "f >${y:=ff}\n"
       "print \"<$y>\"; cat ff",
       "<ff>\n"
       "F\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The prompt and `name=` are written before a value is expanded, so that what
// the value runs is traced after them, and again once it is done.
TEST(LeavingXtraceM20gg, AssignmentsAreTracedAsTheyExpand) {
  const Case cases[] = {
      {"PS4='+%i> '\n"
       "set -x\n"
       "x=$(print 2) y=3\n"
       "print $x",
       "2\n", 0, All,
       "+3> x=+3> print 2\n"
       "+3> x=2 y=3 \n"
       "+4> print 2\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "typeset -A h\n"
       "h[$(print 1)]=1\n"
       "print ${(kv)h}",
       "1 1\n", 0, All,
       "+3> typeset -A h\n"
       "+4> h[$(print 1)]=1 +4> print 1\n"
       "+4> h[$(print 1)]=1 \n"
       "+5> print 1 1\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "a=(1 $(print 2) 'c d')\n"
       "a+=($(print 3))\n"
       "a[2]=$(print z)\n"
       "x+=1",
       "", 0, All,
       "+3> a=+3> print 2\n"
       "+3> a=( 1 2 'c d' ) \n"
       "+4> a+=+4> print 3\n"
       "+4> a+=( 3 ) \n"
       "+5> a[2]=+5> print z\n"
       "+5> a[2]=z \n"
       "+6> x+=1 \n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "x=$(print 1) y=2 print q\n"
       "x=1 /bin/echo r",
       "q\n"
       "r\n", 0, All,
       "+3> x=+3> print 1\n"
       "+3> x=1 y=2 +3> print q\n"
       "+4> x=1 /bin/echo r\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "x=1; f() { print $x }; x=$(f) f",
       "1\n", 0, All,
       "+3> x=1 \n"
       "+3> x=+3> f\n"
       "+0> print 1\n"
       "+3> x=1 +3> f\n"
       "+0> print 1\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "x=$(set +x; print 1)\n"
       "y=2",
       "", 0, All,
       "+3> x=+3> set +x\n"
       "+3> x=1 \n"
       "+4> y=2 \n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "PS4='+$(print p)> '\n"
       "x=$(print 1)\n"
       "print $x",
       "1\n", 0, All,
       "+3> PS4='+$(print p)> ' \n"
       "+$(print p)> x=+$(print p)> print 1\n"
       "+$(print p)> x=1 \n"
       "+$(print p)> print 1\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// `local x=a y` in the order written.
TEST(LeavingXtraceM20gg, DeclarationsAreTracedInOrder) {
  const Case cases[] = {
      {"PS4='+%i> '\n"
       "set -x\n"
       "f() { local x=$1 y; local -a z=(1 '2 3') w; integer i=3 j; }\n"
       "f a",
       "", 0, All,
       "+4> f a\n"
       "+0> local x=a y\n"
       "+0> local -a z=( 1 '2 3' ) w\n"
       "+0> integer i=3 j\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "typeset -i n=3 m\n"
       "export A=b C\n"
       "readonly R='a b' S=2\n"
       "float -F 2 g=1.5\n"
       "typeset -g x= y=1 z",
       "", 0, All,
       "+3> typeset -i n=3 m\n"
       "+4> export A=b C\n"
       "+5> readonly R='a b' S=2\n"
       "+6> float -F 2 g=1.5\n"
       "+7> typeset -g x='' y=1 z\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A command is traced to the stderr it had, once its redirections stand, and
// a compound's commands to the redirected one.
TEST(LeavingXtraceM20gg, TracesOfRedirectedCommands) {
  const Case cases[] = {
      {"PS4='+%i> '\n"
       "set -x\n"
       "print a 2>/dev/null\n"
       "{ print b } 2>/dev/null\n"
       "( print c ) 2>e; cat e",
       "a\n"
       "b\n"
       "c\n"
       "+5> print c\n", 0, All,
       "+3> print a\n"
       "+5> cat e\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "/bin/echo a 2>/dev/null\n"
       "f() { print f }; f 2>e; cat e",
       "a\n"
       "f\n"
       "+0> print f\n", 0, All,
       "+3> /bin/echo a\n"
       "+4> f\n"
       "+4> cat e\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "[ 1 = 1 ]; [[ a = b* && -n x ]]\n"
       "case a in (b) ;; (a*) print m;; esac",
       "m\n", 0, All,
       "+3> [ 1 '=' 1 ']'\n"
       "+3> [[ a = b* ]]\n"
       "+4> case a (b)\n"
       "+4> case a (a*)\n"
       "+4> print m\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "f() { print t }; functions -t f; set +x; f",
       "t\n", 0, All,
       "+3> functions -t f\n"
       "+3> set +x\n"
       "+0> print t\n"},
      {"PS4='+%i> '\n"
       "set -x\n"
       "setopt localoptions; f() { setopt localoptions noxtrace; print u }; f; print v",
       "u\n"
       "v\n", 0, All,
       "+3> setopt localoptions\n"
       "+3> f\n"
       "+0> setopt localoptions noxtrace\n"
       "+3> print v\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own: a pattern's trace, read again, is the same test.  zsh writes a
// backslash more, `a\\\\>R`, a parse error to `eval`.
TEST(LeavingXtraceM20gg, PatternTracesCanBeReadAgain) {
  const Case cases[] = {
      {"PS4='+ '\n"
       "x='a\\>R'\n"
       "t=$( { set -x; [[ x == ${(q)${~x}} ]] } 2>&1 )\n"
       "print -r -- $t\n"
       "[[ 'a\\>R' == ${(q)${~x}} ]]; print $?\n"
       "eval \"${${t#+ }/x ==/\\$x ==}\"; print $?",
       "+ [[ x == a\\\\\\>R ]]\n"
       "0\n"
       "0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The empty pieces of a (z) with ${=x} split are quoted by (qq) and (qqq).
TEST(LeavingXtraceM20gg, EmptyPiecesQuoted) {
  const Case cases[] = {
      {"IFS=:; x=aa:\n"
       "print -r -- ${(zqq)=x} . ${(zqqq)=x} . ${(zq)=x}\n"
       "x=:; print -r -- ${(zqq)=x} . ${(zq)=x} .",
       "'aa' '' . \"aa\" \"\" . aa\n"
       "'' '' . .\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (q) quotes a `~` or `=` after `=` or `:` under MAGIC_EQUAL_SUBST only.
TEST(LeavingXtraceM20gg, MagicEqualSubstQuoting) {
  const Case cases[] = {
      {"x='a=~b:=c'\n"
       "print -r -- ${(q)x} ${(q-)x} ${x:q}\n"
       "setopt magicequalsubst\n"
       "print -r -- ${(q)x} ${(q-)x} ${x:q}",
       "a=~b:=c a=~b:=c a=~b:=c\n"
       "a=\\~b:\\=c 'a=~b:=c' a=\\~b:\\=c\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (k) with (P) and a subscripted name.
TEST(LeavingXtraceM20gg, IndirectionKeepsKeysAndValues) {
  const Case cases[] = {
      {"typeset -A h=(k1 v1 k2 v2); a=(p q)\n"
       "n='h[k1]'; print -r -- ${(Pk)n} ${(Pkv)n} ${(P)n}\n"
       "n='a[1]'; print -r -- ${(Pk)n} ${(Pkv)n}\n"
       "n='h[(r)v2]'; print -r -- ${(Pk)n}",
       "k1 v1 v1\n"
       "1 p\n"
       "k2\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Quotes nest only around one whole ${ } or $( ).
TEST(LeavingXtraceM20gg, QuotedNestedNames) {
  const Case cases[] = {
      {"x=5\n"
       "print \"${\"${x}\"}\" ${(f)\"$(print a)\"}\n"
       "eval 'print ${\"$x\"}'\n"
       "print r $?\n"
       "eval 'print ${(f)\"${x}b\"}'\n"
       "print r $?",
       "5 a\n"
       "r 1\n"
       "r 1\n", 0, All},
      {"x=5; print \"<${^}><${~}><${=}>\" ${^}y",
       "<><><> y\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// $ARGC and the anonymous function after nocorrect.
TEST(LeavingXtraceM20gg, ArgcIsReadOnly) {
  const Case cases[] = {
      {"f() { print $ARGC; ARGC=3; print no }\n"
       "f a b\n"
       "print no",
       "2\n", 1, All},
      {"f() { (( ARGC=3 )); print $? $ARGC }\n"
       "f a",
       "2 1\n", 0, All},
      {"f() { local ARGC=3; print $ARGC }\n"
       "f a; print $ARGC",
       "", 1, File | Input},
      {"f() { local ARGC=3; print $ARGC }\n"
       "f a; print $ARGC",
       "", 0, String},
      {"nocorrect () { print anon $1 } x\n"
       "print $?",
       "anon x\n"
       "0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A subscript of an assignment zsh refuses first isn't expanded.
TEST(LeavingXtraceM20gg, SubscriptsNotExpandedBeforeTheError) {
  const Case cases[] = {
      {"typeset -A h\n"
       "h[$(touch R)]=(1 2)\n"
       "print $? *",
       "", 1, All},
      {"typeset -A h\n"
       "print x y | read -A 'h[$(touch R)]'\n"
       "print $? *",
       "", 1, File | Input},
      {"typeset -A h\n"
       "print x y | read -A 'h[$(touch R)]'\n"
       "print $? *",
       "", 0, String},
      {"readonly s=abc\n"
       "read 's[$(touch R)1]' <<<x\n"
       "print $? *",
       "", 1, All},
      {"a=(1 2); v='a[)$(touch R)]'\n"
       "( print a*(N[$v]) )\n"
       "print $? *",
       "1 ab ac\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An empty (n::) is an error, and quoted text in one runs nothing.
TEST(LeavingXtraceM20gg, EmptyFlagNumbers) {
  const Case cases[] = {
      {"typeset -A h=(a 1)\n"
       "eval \"[[ -v 'h[(n:\\$(touch R):r)1]' ]]\"\n"
       "print *",
       "ab ac\n", 0, All},
      {"typeset -A h=(a 1)\n"
       "print ${h[(n::r)1]}\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// In a pipeline's stage or a job, which keeps no copy of its stderr, the trace
// still doesn't go where the command's own redirections send it.
TEST(LeavingXtraceM20gg, TracesOfRedirectedStages) {
  const Case cases[] = {
      {"set -x\n"
       "n=$(print -l foo bar 2>&1 | grep -c .)\n"
       "v=$(command -v env 2>&1 | head -1)\n"
       "set +x\n"
       "print -r -- $n $v",
       "2 /usr/bin/env\n", 0, All},
      {"f() { print in; print err >&2 }\n"
       "set -x\n"
       "print b 2>x1 | cat\n"
       "f 2>x2 | cat\n"
       "x=1 print c 2>x3 | cat\n"
       "eval 'print e' 2>x4 | cat\n"
       "[ a = a ] 2>x5 | cat\n"
       "set +x\n"
       "for i in 1 2 3 4 5; do print -r -- \"$i<$(<x$i)>\"; done",
       "b\n"
       "in\n"
       "c\n"
       "e\n"
       "1<>\n"
       "2<+f:0> print in\n"
       "+f:0> print err\n"
       "err>\n"
       "3<>\n"
       "4<>\n"
       "5<>\n", 0, All},
      {"f() { print in }\n"
       "set -x\n"
       "print b 2>x1 & wait\n"
       "f 2>x2 & wait\n"
       "typeset b=1 2>x3 & wait\n"
       "set +x\n"
       "print -r -- \"<$(<x1)|$(<x2)|$(<x3)>\"",
       "b\n"
       "in\n"
       "<|+f:0> print in|>\n", 0, All},
      {"set -x\n"
       "v=$(echo a 2>&1 | { read z; print -r - $z })\n"
       "print d 2>x1 2>x2 | cat\n"
       "print e 3>x3 {fd}>x4 2>x5 | cat\n"
       "set +x\n"
       "print -r -- \"$v<$(<x1)|$(<x2)|$(<x3)|$(<x4)|$(<x5)>\"",
       "d\n"
       "e\n"
       "a<||||>\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Under ERR_EXIT a TRAPINT's `return N` in a function that is exempt itself
// (`f || g`) has the shell leave with N from the loops around it.
TEST(LeavingXtraceM20gg, ErrExitKeepsATrapIntsStatus) {
  const Case cases[] = {
      {"set -e\n"
       "TRAPINT() { return $((128+$1)) }\n"
       "b() { kill -INT $$; print no }\n"
       "for i in 1 2; do b $i || { print failed; exit 1 }; done\n"
       "print after",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 7 }\n"
       "b() { kill -INT $$; print no }\n"
       "i=0\n"
       "while (( i++ < 2 )); do ! b; print in; done\n"
       "print after",
       "", 7, All},
      {"set -e\n"
       "TRAPQUIT() { return 7 }\n"
       "b() { kill -QUIT $$; print no }\n"
       "g() { for i in 1 2; do repeat 2; do b || print failed; done; done; print g }\n"
       "g\n"
       "print after",
       "", 7, All},
      // jfsh's own: zsh leaves with 7 too, but runs neither trap nor hook.
      {"zshexit() { print zx $? }\n"
       "trap 'print out $?' EXIT\n"
       "set -e\n"
       "TRAPINT() { return 7 }\n"
       "b() { kill -INT $$; print no }\n"
       "repeat 2; do b || print failed; done",
       "out 7\n"
       "zx 7\n", 7, All},
      // An `exit` that was already on keeps its status.
      {"trap 'print out $?' EXIT\n"
       "set -e\n"
       "TRAPINT() { return 7 }\n"
       "b() { kill -INT $$; print no }\n"
       "f() { trap 'b || print x; print c' EXIT; exit 9 }\n"
       "f",
       "out 9\n", 9, All},
      {"trap 'b || print y; print out' EXIT\n"
       "set -e\n"
       "TRAPINT() { return 7 }\n"
       "b() { kill -INT $$; print no }\n"
       "exit 3",
       "", 3, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A function a TRAPxxx's `return N` ended leaves its caller open to ERR_EXIT
// and ERR_RETURN again, whichever construct the command stood in (zsh's
// doshfunc and execlist): the loop around ends with N, without them with 1.
TEST(LeavingXtraceM20gg, ConstructsATrapsReturnEnded) {
  const Case cases[] = {
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "g() { if ( kill -INT $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "g() { for i in 1 2; do ( kill -INT $$; sleep .1 ); done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "g() { while ( kill -INT $$; sleep .1 ); do print w; done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "g() { case a in a) ( kill -INT $$; sleep .1 );; esac; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "g() { ( kill -INT $$; sleep .1 ); print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { if ( kill -TERM $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { for i in 1 2; do ( kill -TERM $$; sleep .1 ); done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { while ( kill -TERM $$; sleep .1 ); do print w; done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { case a in a) ( kill -TERM $$; sleep .1 );; esac; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { ( kill -TERM $$; sleep .1 ); print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { if ( kill -INT $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { for i in 1 2; do ( kill -INT $$; sleep .1 ); done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { while ( kill -INT $$; sleep .1 ); do print w; done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { case a in a) ( kill -INT $$; sleep .1 );; esac; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { ( kill -INT $$; sleep .1 ); print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 130, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { if ( kill -TERM $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { for i in 1 2; do ( kill -TERM $$; sleep .1 ); done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { while ( kill -TERM $$; sleep .1 ); do print w; done; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { case a in a) ( kill -TERM $$; sleep .1 );; esac; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { ( kill -TERM $$; sleep .1 ); print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 143, All},
      {"TRAPINT() { return 130 }\n"
       "g() { if ( kill -INT $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 1, All},
      {"TRAPTERM() { return 143 }\n"
       "g() { if ( kill -TERM $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// … also through an eval, a sourced file, `||`, a second function and a ZERR
// trap, or after a `return` in an always block.
TEST(LeavingXtraceM20gg, TrapsReturnsAcrossCallers) {
  const Case cases[] = {
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { if ( kill -TERM $$; sleep .1 ); then print t; fi; print g }\n"
       "eval 'for j in a b; do g; done'\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { if ( kill -TERM $$; sleep .1 ); then print t; fi; print g }\n"
       "print 'for j in a b; do g; done' > inc\n"
       ". ./inc\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPUSR1() { return 7 }\n"
       "g() { ( kill -USR1 $$; sleep .1 ); print g }\n"
       "for j in a b; do g || { print f; exit 3 }; done\n"
       "print after $?",
       "", 7, All},
      {"setopt errreturn\n"
       "TRAPUSR1() { return 7 }\n"
       "g() { if ( kill -USR1 $$; sleep .1 ); then print t; fi; print g }\n"
       "m() { for j in a b; do g; done; print m }\n"
       "m\n"
       "print after $?",
       "", 7, All},
      {"TRAPZERR() { print Z }\n"
       "setopt errreturn\n"
       "TRAPQUIT() { return 131 }\n"
       "g() { if ( kill -QUIT $$; sleep .1 ); then print t; fi; print g }\n"
       "for j in a b; do g; done\n"
       "print after $?",
       "", 131, All},
      {"TRAPZERR() { return 2 }\n"
       "setopt errreturn\n"
       "TRAPUSR1() { return 7 }\n"
       "g() { eval \"false\"; print g }\n"
       "eval \"g\"\n"
       "print after $?",
       "after 2\n", 0, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { kill -TERM $$ && print a; print g }\n"
       "g\n"
       "print after $?",
       "", 1, File | Input},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { kill -TERM $$ && print a; print g }\n"
       "g\n"
       "print after $?",
       "", 0, String},
      {"TRAPINT() { return 7 }\n"
       "g() { while { ( kill -INT $$; sleep .1 ) } always { return 2 }; do print w; done\n"
       "print g }\n"
       "g\n"
       "print after $?",
       "", 7, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { ( kill -TERM $$; sleep .1 ) && x=3; print g }\n"
       "{ g } always { print A $? }\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "g() { ( kill -TERM $$; sleep .1 ) && x=3; print g }\n"
       "h() { { g } always { print A $? } }; h\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 143 }\n"
       "g() { ( kill -TERM $$; sleep .1 ) && x=3; print g }\n"
       "{ g } always { print A $? }\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPINT() { return 131 }\n"
       "b() { kill -INT $$; print b }\n"
       "g() { b || ! ls; print g }\n"
       "{ g } always { print A $? }\n"
       "print after $?",
       "A 131\n", 131, All},
      {"setopt errreturn\n"
       "TRAPINT() { return 130 }\n"
       "g() { [[ -n $(kill -INT $$; sleep .1) ]] && print z; print g }\n"
       "g\n"
       "print after $?",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own: the EXIT trap of a function ERR_EXIT leaves so runs (zsh loses
// it), with the trap's status in $?.
TEST(LeavingXtraceM20gg, ExitTrapAroundATrapsReturnSeesItsStatus) {
  const Case cases[] = {
      {"set -e\n"
       "f() { TRAPEXIT() { print T; return 2 }; : }\n"
       "h() { trap 'print ex $?' EXIT; f || print or; print x }\n"
       "h\n"
       "print after $?",
       "T\nex 2\n", 2, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// In a function that runs in a condition ERR_RETURN acts before a `||` too,
// as zsh's doshfunc turns only that back on and execlist leaves both alone.
TEST(LeavingXtraceM20gg, ErrReturnBeforeOrInACondition) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "g() { { false; print q } || print o; print g }\n"
       "g || print G\n"
       "g\n"
       "print after $?",
       "G\n"
       "q\n"
       "g\n"
       "after 0\n", 0, All},
      {"setopt errreturn\n"
       "g() { ! { false; print q }; print g }\n"
       "if g; then print y; else print n; fi",
       "q\n"
       "g\n"
       "y\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `""` in the name's place is no name, whatever follows it.
TEST(LeavingXtraceM20gg, EmptyQuotesAsTheName) {
  const Case cases[] = {
      {"print ${\"\":-d} ${\"\":+p}x ${\"\":u}x ${\"\"/a/Z}x ${\"\"%c}x ${\"\"[1]}x\n"
       "print \"${(l:5::-:)\"\":-}\" \"${\"\":-a b}\" ${\"${\"\":-abc}\"[2]}\n"
       "print after",
       "d x x x x x\n"
       "a b b\n"
       "after\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The shell looks an external command up before its child expands `>${y:=f}`.
TEST(LeavingXtraceM20gg, CommandOfAnAssigningRedirectionIsHashed) {
  const Case cases[] = {
      {"ls > ${y:=ff}\n"
       "hash | grep -c '^ls='\n"
       "print x$y",
       "1\n"
       "x\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// <sourcetrace> names the file's first line, wherever its `.` stands.
TEST(LeavingXtraceM20gg, SourceTraceNamesTheFirstLine) {
  const Case cases[] = {
      {"print ': ; print x$LINENO' > inc\n"
       "setopt sourcetrace\n"
       "f() {\n"
       "  . ./inc\n"
       "}\n"
       "f\n"
       "print l$LINENO",
       "x1\n"
       "l7\n", 0, All,
       "+./inc:1> <sourcetrace>\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// After `n` to rm's question $_ is the last word, before globbing.
TEST(LeavingXtraceM20gg, UnderscoreAfterRmStarsQuestion) {
  TempDir dir;
  sf::create_directory(dir.path / "d");
  { s::ofstream{dir.path / "d" / "a"}; }
  Pty sh;
  ASSERT_TRUE(sh.expect("% "));
  sh.line("cd " + dir.path.string() + "; echo in=ok");
  ASSERT_TRUE(sh.expect("in=ok\r\n")) << sh.out;
  sh.line("rm d/*");
  ASSERT_TRUE(sh.expect("[yn]? ")) << sh.out;
  sh.send("n");
  sh.line("echo \"last=<$_>\"");
  EXPECT_TRUE(sh.expect("last=<d/*>\r\n")) << sh.out;
  EXPECT_TRUE(sf::exists(dir.path / "d" / "a"));
}

// A TRAPxxx's `return N` that ended a try list goes on after functions its
// always block called (zsh's exectry keeps retflag): the loops around keep N.
TEST(LeavingXtraceM20gg, AlwaysBlockKeepsTheTrapsReturn) {
  const Case cases[] = {
      {"TRAPINT() { return $((128+$1)) }\n"
       "cleanup() { print cleanup }\n"
       "for i in 1 2; do { print work; ( kill -INT $$; sleep .1 ) } always { cleanup }; done\n"
       "print after $?",
       "work\n"
       "cleanup\n", 130, All},
      {"TRAPTERM() { return 143 }\n"
       "cleanup() { print cleanup }\n"
       "main() { while true; do { ( kill -TERM $$; sleep .1 ) } always { cleanup }; done }\n"
       "main\n"
       "print after $?",
       "cleanup\n", 143, All},
      {"TRAPINT() { return 130 }\n"
       "while true; do { ( kill -INT $$; sleep .1 ) } always { () { print cleanup } }; done",
       "cleanup\n", 130, All},
      {"TRAPINT() { return 130 }\n"
       "cleanup() { print cleanup }\n"
       "repeat 2; do\n"
       "{ { ( kill -INT $$; sleep .1 ) } always { cleanup } } always { eval cleanup }\n"
       "done",
       "cleanup\n"
       "cleanup\n", 130, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "cleanup() { return 3 }\n"
       "main() { for i in 1 2; do { ( kill -TERM $$; sleep .1 ) } always { cleanup || print c }\n"
       "done }\n"
       "main\n"
       "print after $?",
       "", 143, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 5 }\n"
       "{ : } always { ( kill -TERM $$; sleep .1 ); print a }\n"
       "print after $?",
       "", 5, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 5 }\n"
       "{ : } always { ( kill -TERM $$; sleep .1 ) || print b }\n"
       "print after $?",
       "", 5, All},
      {"setopt errreturn\n"
       "TRAPTERM() { return 5 }\n"
       "{ : } always { case a in a) ( kill -TERM $$; sleep .1 );; esac || print b }\n"
       "print after $?",
       "after 0\n", 0, File | Input},
  };
  for (const auto& c : cases) expect_case(c);
}

// In a function that runs in a condition a `!` in a chain turns ERR_RETURN off
// for the rest of it (zsh's execlist sets noerrexit).
TEST(LeavingXtraceM20gg, BangInAChainUnderErrReturn) {
  const Case cases[] = {
      {"set -o errreturn\n"
       "check() { ! grep -q nosuchuser /etc/passwd && { false; print cleanup } || print other\n"
       "print done }\n"
       "if check; then print ok; else print failed; fi",
       "cleanup\n"
       "done\n"
       "ok\n", 0, All},
      {"setopt errreturn\n"
       "f() { ! true || { false; print in; } && print x; print y }\n"
       "f || print G",
       "in\n"
       "x\n"
       "y\n", 0, All},
      {"set -o errreturn\n"
       "f() { ! false && { false; print in }; print y }\n"
       "f || print G",
       "in\n"
       "y\n", 0, All},
      {"set -o errreturn\n"
       "f() { true && { ! false } && { false; print in } && print x; print y }\n"
       "f || print G",
       "G\n", 0, All},
      {"set -o errreturn\n"
       "f() { false && ! true || { false; print in }; print y }\n"
       "f || print G",
       "G\n", 0, All},
      {"set -o errreturn\n"
       "f() { ! false && { false; print in }; { false; print in2 } || print z; print y }\n"
       "f || print G",
       "in\n"
       "G\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// What arrives once a trap's `return N` has set errflag runs no trap (zsh's
// dotrap), so that N stays the status.
TEST(LeavingXtraceM20gg, SecondSignalUnderATrapsReturn) {
  const Case cases[] = {
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "( kill -INT $$; sleep .1; kill -INT $$; sleep .1 ) || print failed\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPTERM() { return 143 }\n"
       "! ( kill -TERM $$; sleep .1; kill -TERM $$; sleep .1 )\n"
       "print after $?",
       "", 143, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "f() { ( kill -INT $$; sleep .1; kill -INT $$; sleep .1 ) && print ok }\n"
       "f\n"
       "print after $?",
       "", 130, All},
      {"set -e\n"
       "TRAPINT() { return 130 }\n"
       "TRAPTERM() { return 143 }\n"
       "( kill -INT $$; sleep .1; kill -TERM $$; sleep .1 ) || print failed\n"
       "print after $?",
       "", 130, All},
      {"TRAPINT() { return 130 }\n"
       "TRAPTERM() { return 143 }\n"
       "for i in 1 2; do ( kill -INT $$; sleep .1; kill -TERM $$; sleep .1 ); done\n"
       "print after $?",
       "", 130, All},
      {"TRAPINT() { print I; return 0 }\n"
       "TRAPTERM() { print T; return 143 }\n"
       "( kill -INT $$; sleep .1; kill -TERM $$; sleep .1 ) || print failed\n"
       "print after $?",
       "I\n"
       "T\n", 143, All},
      {"TRAPINT() { return 5 }\n"
       "f() { ( kill -INT $$; sleep .1 ) }\n"
       "f || ! x=3\n"
       "print after $?",
       "", 1, All},
      {"TRAPINT() { return 5 }\n"
       "f() { ( kill -INT $$; sleep .1 ) }\n"
       "f || ! x=3 true\n"
       "print after $?",
       "", 5, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// zsh goes on through a chain a member of which returned (or ERR_RETURN did for
// it, or it broke out of a loop): a `!` inverts the status, and an assignment,
// `[[ ]]` or `(( ))` alone runs.
TEST(LeavingXtraceM20gg, ChainAfterAReturn) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "f() { { false } || ! false }\n"
       "if f; then print Y; else print N; fi",
       "Y\n", 0, All},
      {"setopt errreturn\n"
       "f() { { false; print q } || failed=1; print end }\n"
       "if f; then print Y $failed; else print N $failed; fi",
       "Y 1\n", 0, All},
      {"setopt errreturn\n"
       "f() { { false; print q } || [[ -z a ]] || print o; print end }\n"
       "f || print G $?",
       "G 1\n", 0, All},
      {"f() { return 3 || ! print h; print end }\n"
       "f\n"
       "print r $?",
       "r 0\n", 0, All},
      {"f() { return 3 || print o && x=5; print end }\n"
       "f\n"
       "print r $? $x",
       "r 3\n", 0, All},
      {"f() { return 0 && x=5; print end }\n"
       "f\n"
       "print r $? $x",
       "r 0 5\n", 0, All},
      {"for i in 1 2; do break && ! print h; print end; done\n"
       "print r $?",
       "r 1\n", 0, All},
      {"trap 'print z' ZERR\n"
       "setopt errreturn\n"
       "g() { return 3 || print o }\n"
       "g\n"
       "print after $?",
       "z\n"
       "after 3\n", 0, All},
      {"set -e\n"
       "f() { return 0 && (( 0 )); print end }\n"
       "f\n"
       "print r $?",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The same after a `break` or `continue`, in conditions and with anonymous
// functions, which run nothing but take a `return`; a ZERR trap runs whole while
// one is pending (zsh's dotrapargs keeps breaks); repeat and `for (( ))` start
// with $? 0.
TEST(LeavingXtraceM20gg, ChainAfterABreak) {
  const Case cases[] = {
      {"for i in 1 2; do if break && ! print h; then print t; fi; done\n"
       "print r $?",
       "r 0\n", 0, All},
      {"n=0\n"
       "while (( n++ < 2 )); do while continue 2 && ! print h; do print b; done; done\n"
       "print r $? $n",
       "r 0 3\n", 0, All},
      {"for i in 1 2; do while continue && ! print h; do print b; done; print e $?; done\n"
       "print r $?",
       "e 0\n"
       "e 0\n"
       "r 0\n", 0, All},
      {"set -e\n"
       "n=0\n"
       "while (( n++ < 2 )); do if true; then ! continue && (( 0 )); fi || () { print h }; "
       "print e; done\n"
       "print r $?",
       "r 1\n", 0, All},
      {"f() { ! for i in 1 2; do continue 2; done || () { print h } || print l; }\n"
       "repeat 2; do f; print e; done\n"
       "print r $?",
       "r 1\n", 0, All},
      {"TRAPZERR() { print Z $?; return 6 }\n"
       "set -e\n"
       "f() { return 2 || () { print h } }\n"
       "for i in 1 2; do f; print e; done\n"
       "print r $?",
       "Z 2\n", 6, All},
      {"trap 'for j in 1 2; do print Z$j; done' ZERR\n"
       "for i in 1 2; do { continue 2 } always { false; print a }; done\n"
       "print r $?",
       "Z1\n"
       "Z2\n"
       "a\n"
       "Z1\n"
       "Z2\n"
       "a\n"
       "r 0\n", 0, All},
      {"f() { for i in 1 2; do { false; ! break || x=$(print h) }; done }\n"
       "f\n"
       "print r $?",
       "r 1\n", 0, All},
      {"setopt errreturn\n"
       "trap 'print Z $?' ZERR\n"
       "f() { for i in 1; do { false } always { break }; done; print e }\n"
       "g() { f; print g $? }\n"
       "g",
       "Z 1\n"
       "Z 1\n"
       "g 1\n", 0, All},
      {"false\n"
       "repeat 1; do print $?; done\n"
       "false\n"
       "for ((i = 0; i < 1; i++)); do print $?; done",
       "0\n"
       "0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
