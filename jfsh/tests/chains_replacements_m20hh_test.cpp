// M20 phase 20hh: chains, loops, traps and leaving, and small expansions.
// Members of a && or || chain after a `return`, signals in the order they
// came, coprocesses that only assign, a :s replacement's `$` expanded after
// the flags (zsh keeps it as a token), and what must never run there, quotes
// around nothing in ${…}, integer parameters.  Expected values from zsh 5.9
// (`zsh -f`) but where a comment says they are jfsh's own.  Each script runs
// in the binary as a file, a -c string and standard input.

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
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
  const char* env = "";   // NAME=value words added to the environment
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
  for (s::istringstream more{c.env}; more >> envs.emplace_back();) {}
  envs.pop_back();
  vec<char*> argv, envp;
  for (auto& a : args) argv.push_back(a.data());
  for (auto& e : envs) envp.push_back(e.data());
  argv.push_back(nullptr);
  envp.push_back(nullptr);
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    ::alarm(30);   // (some never ended before)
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
  EXPECT_EQ(WIFEXITED(st) ? WEXITSTATUS(st) : -1, c.rc) << "form " << form << ":\n" << c.src;
}

void expect_case(const Case& c) {
  for (Form form : {File, String, Input})
    if (c.forms & form) expect_run(c, form);
}

// A member of a && or || chain that runs after a `return` and fails with an
// error leaves the function's subshell with 1, a loop whose condition ran
// `return N` gives N, and a `{ … } always { … }` there runs both its blocks.
TEST(ChainsReplacementsM20hh, ChainMembersAfterAReturn) {
  const Case cases[] = {
      {"readonly R=1\n"
       "f() { return 0 && R=2 }\n"
       "( f )\n"
       "print $?",
       "1\n", 0, All},
      {"set -u\n"
       "f() { return 0 && [[ -n $nope ]] }\n"
       "( f )\n"
       "print $?",
       "1\n", 0, All},
      {"f() { ! while return 3; do true; done; print no }\n"
       "f\n"
       "print $?",
       "0\n", 0, All},
      {"f() { ! until return 3; do true; done; print no }\n"
       "f\n"
       "print $?",
       "0\n", 0, All},
      {"f() { return 0 && { x=1 } always { x=6 }; print end }\n"
       "f\n"
       "print r $? $x",
       "r 0 6\n", 0, All},
      {"for i in 1 2; do break && { x=1 } always { x=6 }; done\n"
       "print r $? $x",
       "r 0 6\n", 0, All},
      {"until break && ! true; do :; done\n"
       "print $?",
       "1\n", 0, All},
      {"while :; do until break && ! false; do :; done; print e $?; break; done",
       "e 1\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `exit` in the condition of an if, `!`, && or || leaves the exemption from
// ERR_EXIT on while the EXIT trap and the zshexit hooks run.
TEST(ChainsReplacementsM20hh, LeavingStatusAndErrExit) {
  const Case cases[] = {
      {"set -e\n"
       "zshexit() { false; print z }\n"
       "if exit 3; then :; fi",
       "z\n", 3, All},
      {"set -e\n"
       "zshexit() { false; print z $? }\n"
       "! exit 3",
       "z 1\n", 3, All},
      {"set -e\n"
       "f() { exit 5 }\n"
       "zshexit() { false; print z $? }\n"
       "f || print no",
       "z 1\n", 5, All},
      {"set -e\n"
       "trap 'false; print t $?' EXIT\n"
       "exit 3 && print no",
       "t 1\n", 3, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An error in a trap's command ends the try list it came in, and the
// `always` block sees its status.
TEST(ChainsReplacementsM20hh, ATrapsErrorInATryList) {
  const Case cases[] = {
      {"setopt trapsasync\n"
       "trap 'break' ALRM\n"
       "{ ( kill -ALRM $$; sleep .05; exit 3 ) } always { print $? }\n"
       "print $?",
       "1\n", 1, All},
      {"setopt trapsasync\n"
       "trap 'break' ALRM\n"
       "{ ! ( kill -ALRM $$; sleep .05 ) } always { print $? }\n"
       "print $?",
       "1\n", 1, All},
      {"trap 'break' ALRM\n"
       "{ /bin/sh -c \"kill -ALRM $$; sleep .05; exit 3\" } always { print $? }\n"
       "print $?",
       "1\n", 1, All},
      {"trap 'break' ALRM\n"
       "{ kill -ALRM $$ } always { print $? }\n"
       "print $?",
       "0\n", 1, All},
      {"setopt trapsasync\n"
       "TRAPINT() { return 7 }\n"
       "{ ( kill -INT $$; sleep .05 ); true } always { print $? }\n"
       "print $?",
       "0\n", 2, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A coprocess that only assigns, with a redirection, closes its pipe.  (main
// never ended here: the harness's alarm did it.)
TEST(ChainsReplacementsM20hh, CoprocessOfAnAssignment) {
  const Case cases[] = {
      {"coproc x=1 <<<h\n"
       "cat <&p\n"
       "print done",
       "done\n", 0, All},
      {"coproc x=1 </dev/null\n"
       "cat <&p\n"
       "print done",
       "done\n", 0, All},
      {"coproc : <<<h\n"
       "cat <&p\n"
       "print done",
       "done\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An external command's target that fails to expand fails the child alone; a
// failed redirection's message goes to the shell's stderr, whatever was
// redirected before it; `command` with a glob that fails gives 0.
TEST(ChainsReplacementsM20hh, RedirectionFailures) {
  const Case cases[] = {
      {"f() { /bin/echo a >${y:?no}; print after $? }\n"
       "f\n"
       "print more",
       "after 1\n"
       "more\n", 0, All},
      {"print b 2>r1 >/nosuch/y\n"
       "print \"$? [$(<r1)]\"",
       "1 []\n", 0, All},
      {"( command zz* )\n"
       "print $?",
       "0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Traps of signals that come close together run in the signals' order.
TEST(ChainsReplacementsM20hh, SignalsRunInTheirOrder) {
  const Case cases[] = {
      {"trap 'print T' TERM\n"
       "trap 'print I' INT\n"
       "trap 'print U' USR1\n"
       "( kill -USR1 $$; sleep .2; kill -TERM $$; sleep .2; kill -INT $$ )\n"
       "print end",
       "U\n"
       "T\n"
       "I\n"
       "end\n", 0, All},
      {"TRAPINT() { return 5 }\n"
       "TRAPTERM() { return 6 }\n"
       "f() { ( kill -TERM $$; sleep .2; kill -INT $$ ); sleep .2; print no }\n"
       "f\n"
       "print $?",
       "", 6, All},
      {"trap 'print T' TERM\n"
       "trap 'print H' HUP\n"
       "( kill -TERM $$; sleep .2; kill -HUP $$ )\n"
       "print end",
       "T\n"
       "H\n"
       "end\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The traps of signals that came with one whose trap waits for a command run
// while it waits, before its `return` can drop them; WINCH's in its place too,
// when the shell was waiting.
TEST(ChainsReplacementsM20hh, DueTrapsRunWhileAnotherWaits) {
  const Case cases[] = {
      {"trap 'print u $?' USR1\n"
       "TRAPUSR2() { print w; /usr/bin/true; print W; return 1 }\n"
       "( kill -USR2 $$; sleep .1; kill -USR1 $$; sleep .05 )\n"
       "print z",
       "w\n"
       "u 0\n"
       "W\n", 1, All},
      {"trap 'print u $?' USR1\n"
       "TRAPUSR2() { print w; x=$(print a); print W }\n"
       "( kill -USR2 $$; sleep .1; kill -USR1 $$; sleep .05 )\n"
       "print z",
       "w\n"
       "u 0\n"
       "W\n"
       "z\n", 0, All},
      {"trap 'print u' TERM\n"
       "trap 'print w' WINCH\n"
       "( kill -WINCH $$; sleep .2; kill -TERM $$ )\n"
       "print z",
       "w\n"
       "u\n"
       "z\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Signals that wait for a trap to end or to wait are the shell's, not its
// subshells'; one whose trap that trap took away is dropped, and one left by an
// `exit` in it has its trap run where the EXIT trap waits.
TEST(ChainsReplacementsM20hh, DueTrapsAreTheShells) {
  const Case cases[] = {
      {"trap 'print t $ZSH_SUBSHELL' TERM\n"
       "trap 'print h $ZSH_SUBSHELL' HUP\n"
       "TRAPUSR1() { print u; ( ( : ); print in $? ); print x $?; ( : ) }\n"
       "( kill -USR1 $$; sleep .05; kill -HUP $$; sleep .05; kill -TERM $$; sleep .05 )\n"
       "print z $?",
       "u\n"
       "in 0\n"
       "h 0\n"
       "t 0\n"
       "x 0\n"
       "z 0\n", 0, All},
      {"trap 'print h' HUP\n"
       "TRAPUSR1() { print u; trap '' HUP; ( : ); print x }\n"
       "( kill -USR1 $$; sleep .05; kill -HUP $$; sleep .05 )\n"
       "print z $?",
       "u\n"
       "x\n"
       "z 0\n", 0, All},
      {"trap 'print h' HUP\n"
       "TRAPUSR1() { print u; trap - HUP; ( : ); print x }\n"
       "( kill -USR1 $$; sleep .05; kill -HUP $$; sleep .05 )\n"
       "print z $?",
       "u\n"
       "x\n"
       "z 0\n", 0, All},
      {"trap 'print h' HUP\n"
       "trap '( : ); print E' EXIT\n"
       "trap 'print u; exit 3' USR1\n"
       "( kill -USR1 $$; sleep .05; kill -HUP $$; sleep .05 )\n"
       "print z $?",
       "u\n"
       "h\n"
       "E\n", 3, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A trap that came while a command ran has run before ERR_RETURN or ERR_EXIT
// acts on the command's failure.
TEST(ChainsReplacementsM20hh, TrapsReturnInAFailingCommand) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "TRAPALRM() { return 3 }\n"
       "( kill -ALRM $$; sleep .05; exit 5 )\n"
       "print n",
       "", 3, All},
      {"set -e\n"
       "trap 'print t $?; exit 2' ALRM\n"
       "( kill -ALRM $$; sleep .05; exit 5 )",
       "t 5\n", 2, All},
      {"setopt errreturn\n"
       "TRAPALRM() { return 7 }\n"
       "f() { ( kill -ALRM $$; sleep .05; exit 5 ); print a $? }\n"
       "f || print $?",
       "", 7, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A trap's `return N` in a try list is still the status after an `always`
// block in the block of another; one in an `always` block ends the line, and
// what runs in the blocks around doesn't make it end the script.
TEST(ChainsReplacementsM20hh, TrapsReturnInAlwaysBlocks) {
  const Case cases[] = {
      {"TRAPQUIT() { return 7 }\n"
       "! { kill -QUIT $$ } always { { true } always { x=$(kill -QUIT $$) }; print $? }\n"
       "print $?",
       "", 7, All},
      {"TRAPUSR2() { return 1 }\n"
       "TRAPTERM() { return 1 }\n"
       "f0() { ( kill -TERM $$ ) }\n"
       "{ { : } always { kill -USR2 $$ } } always { f0 }\n"
       "print $?",
       "0\n", 0, File | Input},
      {"TRAPUSR2() { return 1 }\n"
       "TRAPTERM() { return 1 }\n"
       "f0() { ( kill -TERM $$ ) }\n"
       "{ { : } always { kill -USR2 $$ } } always { f0 }\n"
       "print $?",
       "", 0, String},
      {"trap 'return 5' HUP\n"
       "f1() { { ( kill -HUP $$ ) } always { print $? }; print X; }\n"
       "f1\n"
       "print $?",
       "5\n"
       "5\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `return N` of a trap that ends the `always` block of an eval or a sourced
// file leaves its status to the try list's.
TEST(ChainsReplacementsM20hh, ATrapsReturnInAnAlwaysBlockOfAFile) {
  const Case cases[] = {
      {"TRAPINT() { return 7 }\n"
       "print -r -- '{ true } always { ( kill -INT $$; sleep .03 ) }\n"
       "print S $?' >s2\n"
       ". ./s2\n"
       "print end $?\n"
       "! . ./s2\n"
       "print end $?",
       "end 0\n"
       "end 1\n", 0, All},
      {"TRAPINT() { return 7 }\n"
       "eval '{ true } always { ( kill -INT $$; sleep .03 ) }' || print P $?\n"
       "print end $?",
       "end 0\n", 0, File | Input},
      {"TRAPINT() { return 7 }\n"
       "eval '{ true } always { ( kill -INT $$; sleep .03 ) }' || print P $?\n"
       "print end $?",
       "", 0, String},
      {"TRAPQUIT() { return 7 }\n"
       "TRAPUSR1() { return 5 }\n"
       "f0() { ( kill -QUIT $$; sleep .03 ) }\n"
       "! eval '{ f0 } always { kill -USR1 $$; false }'\n"
       "print no",
       "", 7, All},
      {"setopt errreturn\n"
       "TRAPQUIT() { return 7 }\n"
       "print -r -- '{ false } always { ( kill -QUIT $$; sleep .03 ) || print O $? }' "
       ">s2\n"
       "f() { . ./s2 || print P $?; print f $? }\n"
       "f\n"
       "print end $?",
       "P 1\n"
       "f 0\n"
       "end 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// It leaves its command 1, which a chain, a `!`, ERR_RETURN and ERR_EXIT act on;
// another's `return N` in a trap's command under ERR_RETURN leaves with N.
TEST(ChainsReplacementsM20hh, ATrapThatEndsInAnError) {
  const Case cases[] = {
      {"trap 'continue' ALRM\n"
       "( kill -ALRM $$; sleep .04 ) || print o $?\n"
       "! ( kill -ALRM $$; sleep .04 )\n"
       "print 6 $?\n"
       "{ ( kill -ALRM $$; sleep .04 ) }\n"
       "print 7 $?\n"
       "( kill -ALRM $$; sleep .04; exit 3 )\n"
       "print 8 $?",
       "o 1\n"
       "6 0\n"
       "7 1\n"
       "8 1\n", 0, All},
      {"setopt errreturn\n"
       "TRAPALRM() { continue }\n"
       "trap 'print Z $?' ZERR\n"
       "( kill -ALRM $$; sleep .04 )\n"
       "print end $?\n"
       "{ ( kill -ALRM $$; sleep .04; exit 4 ) } always { print al $? }\n"
       "print no",
       "end 1\n"
       "al 1\n", 1, All},
      {"setopt errreturn\n"
       "TRAPALRM() { continue }\n"
       "f() { ( kill -ALRM $$; sleep .04 ); print f }\n"
       "f\n"
       "print no",
       "", 1, All},
      {"setopt errreturn\n"
       "trap '( : )' ALRM\n"
       "TRAPUSR2() { return 7 }\n"
       "( kill -ALRM $$; sleep .05; kill -USR2 $$; sleep .05 )\n"
       "print no",
       "", 7, All},
      {"setopt trapsasync\n"
       "trap 'continue' TERM; TRAPZERR() { print Z $? }\n"
       "( ( kill -TERM $$; sleep .05 ); ! true )\n"
       "print $?",
       "1\n", 0, All},
      {"TRAPQUIT() { print Q $?; return 4 }\n"
       "eval '{ : $((1 @)) } always { kill -QUIT $$; print al } || :'; print 3 $?\n"
       "print 12 $?",
       "Q 1\n"
       "12 1\n", 0, File | Input},
      {"TRAPQUIT() { print Q $?; return 4 }\n"
       "eval '{ : $((1 @)) } always { kill -QUIT $$; print al } || :'; print 3 $?\n"
       "print 12 $?",
       "Q 1\n", 1, String},
  };
  for (const auto& c : cases) expect_case(c);
}

// Those of a foreground wait have their traps run in the one that waits, and a
// `return` in them isn't its own; what comes while a `$(...)` is read, after it.
TEST(ChainsReplacementsM20hh, SignalsDueWhileATrapWaits) {
  const Case cases[] = {
      {"trap 'print I; return 5' INT\n"
       "TRAPHUP() { /bin/echo r; return 1 }\n"
       "( ( kill -HUP $$; sleep .05 ); ( kill -INT $$; sleep .1; kill -INT $$; sleep "
       ".05 ); false )\n"
       "print 8 $?",
       "r\n"
       "I\n"
       "I\n"
       "8 1\n", 0, All},
      {"TRAPTERM() { ( : ); print kTERM; false }\n"
       "trap '/bin/echo rUSR1; false' USR1\n"
       "x=$( kill -TERM $$; sleep .05; kill -USR1 $$; sleep .05 ) && print A $?\n"
       "print end $?",
       "kTERM\n"
       "rUSR1\n"
       "A 0\n"
       "end 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `break` or `continue` in an always block takes the place of the breaks a
// trap's `return N` brought: `while` and `repeat` then end in its error, 1, but
// `for` in the return, N.
TEST(ChainsReplacementsM20hh, BreaksInAlwaysAfterATrapsReturn) {
  const Case cases[] = {
      {"TRAPTERM() { return 2 }\n"
       "repeat 2; do { ( kill -TERM $$ ) } always { continue }; done\n"
       "print 7 $?",
       "", 1, All},
      {"TRAPTERM() { return 2 }\n"
       "while true; do { ( kill -TERM $$ ) } always { continue }; done\n"
       "print 7 $?",
       "", 1, All},
      {"TRAPTERM() { return 2 }\n"
       "repeat 2; do repeat 2; do { ( kill -TERM $$ ) } always { break }; done; done\n"
       "print 7 $?",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// What a trap's `return N` left is $? for the next signal's trap, whose own
// `return` replaces it.
TEST(ChainsReplacementsM20hh, AReturnOfATrapIsTheNextOnesStatus) {
  const Case cases[] = {
      {"trap 'print q; return 3' USR1\n"
       "TRAPALRM() { print A $?; return 4 }\n"
       "f0() { ( kill -USR1 $$; sleep .1; kill -ALRM $$; sleep .05 ) }\n"
       "f0 a\n"
       "print 3 $?",
       "q\n"
       "A 3\n", 4, All},
      {"trap 'return 3' USR1\n"
       "trap 'print A $?' ALRM\n"
       "f0() { ( kill -USR1 $$; sleep .05; kill -ALRM $$ ); print n }\n"
       "f0 a\n"
       "print 3 $?",
       "A 3\n"
       "3 3\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (As on main:) a trap's `return N` within a compound member of a chain is the
// function's status.
TEST(ChainsReplacementsM20hh, TrapsReturnInChains) {
  const Case cases[] = {
      {"trap 'return 5' HUP\n"
       "f1() { for i in 2; do ( kill -HUP $$ ); done || print X; }\n"
       "f1\n"
       "print $?\n"
       "! f1\n"
       "print $?",
       "5\n"
       "0\n", 0, All},
      {"trap 'return 5' HUP\n"
       "f1() { { ( kill -HUP $$ ) } && print X; }\n"
       "f1\n"
       "print $?",
       "5\n", 0, All},
      {"trap 'return 5' HUP\n"
       "f1() { while ( kill -HUP $$ ); do print a; done || print X; }\n"
       "f1\n"
       "print $?",
       "5\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The `$` of a :s replacement is expanded after the flags and the other
// modifiers have worked on the text (zsh keeps it as a token).
TEST(ChainsReplacementsM20hh, ReplacementsExpandAfterFlags) {
  const Case cases[] = {
      {"b='a b'; p='x y'; v=abcab\n"
       "print -r -- ${(q)b:s/a/$p/} ${(qq)b:s/a/$p/} ${b:s/a/$p/:q}\n"
       "print -r -- \"${(q)b:s/a/$p/}\"",
       "x y\\ b 'x y b' x y\\ b\n"
       "$p\\ b\n", 0, All},
      {"b=ab; p=Xy\n"
       "print -r -- ${(U)b:s/a/$p/} ${(L)b:s/a/$p/} ${(C)b:s/a/$p/} ${b:s/a/$p/:u}",
       "\n", 0, All},
      {"b=ab; x=5; X=6\n"
       "print -r -- ${(U)b:s/a/$x/}",
       "\n", 0, All},
      {"b=a-b; p=x-y\n"
       "print -rl -- ${(s:-:)b:s/a/$p/}",
       "x-y\n"
       "b\n", 0, All},
      {"a=(a b x); p=x\n"
       "print -r -- ${(u)a:s/a/$p/}\n"
       "a=(a b c); p=z\n"
       "print -r -- ${(o)a:s/a/$p/}",
       "x b x\n"
       "b c z\n", 0, All},
      {"b=ab; p=xyz\n"
       "print -r -- \"[${(l:6::.:)b:s/a/$p/}]\" ${(r:6::.:)b:s/a/$p/}",
       "[...$pb] ...\n", 0, All},
      {"b=ab; print -r -- ${(q)b:s/a/$(print z)/} ${(U)b:s/a/$(print z)/} "
       "${b:s/a/`print z`/:q}",
       "zb B zb\n", 0, All},
      {"a=('a 1' a2); p='$q'; q=no\n"
       "print -rl -- ${(q)a:s/a/$p/}",
       "$q\\ 1\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An (A)'s one element that is the whole of another ${…} is expanded there,
// with text beside it not; a replacement's `>` is quoted, and one inside its
// `$(…)` redirects.
TEST(ChainsReplacementsM20hh, ReplacementsInNestedValues) {
  const Case cases[] = {
      {"a=(ab k); p='w v'; P=q\n"
       "print -rl -- ${${(AU)a[1]:s/a/$p-/}} ${${(A)a[1]:s/a/$(print w v)/}} "
       "x${${(A)a[1]:s/a/$p-/}}",
       "q-B\n"
       "w\n"
       "vb\n"
       "x$p-b\n", 0, All},
      {"b=ab; p=w\n"
       "print -r -- ${b:s/a/>$p/:q} ${(q)b:s/a/$p>/} ${(D)b:s/a/$p>/}",
       "\\> w\\>b w\\>b\n", 0, All},
      {"set -- a\n"
       "print -r -- \"[${(r:3:)1:s/a/$((1+1))/}]\" x${(r:3:)1:s/a/$((1+1))/} "
       "${(U)1:s/a/$((1+1))/}",
       "[$((] x$(( 2\n", 0, All},
      {"b=ab; print -r -- ${b:s/a/$(print x >OUT)/}; cat OUT\n"
       "b='a$(touch V)b'; v=${b:s/ /$(print &)/}; print -r -- $v",
       "b\n"
       "x\n"
       "a$(touchV)b\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// So in an index that is read and in the key of an assignment.
TEST(ChainsReplacementsM20hh, ReplacementsInSubscripts) {
  const Case cases[] = {
      {"p=1; x=x; a=(one two)\n"
       "print -r -- ${a[${x:s/x/$p/}]}",
       "one\n", 0, All},
      {"typeset -A h; p=k; x=x\n"
       "h[${x:s/x/$p/:q}]=v\n"
       "print -r -- ${(kv)h}",
       "k v\n", 0, All},
      {"p=2; x=x; s=abcd\n"
       "print -r -- ${s:${x:s/x/$p/}:1}",
       "c\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Only what the script wrote in the replacement is expanded: a command
// substitution in a value, the parameter's or the replacement's own, stays
// text under every flag and in every context.  (No file R is made.)
TEST(ChainsReplacementsM20hh, ReplacementsNeverRunAValue) {
  const Case cases[] = {
      {"v='$(touch R)'; b=ab; p=$v\n"
       "a=(ab \"$v\"); typeset -A h=(\"$v\" ab); touch -- 'ab'\n"
       "print -r -- ${b:s/a/$p/} \"${b:s/a/$p/}\" ${v:s/t/$b/} \"${v:s/t/x$p/}\" "
       "${${(k)h}:s/t/$b/} ${a:s/a/$p/}\n"
       "print -r -- ${(q)b:s/a/$p/} \"${(q)b:s/a/$p/}\" ${(q)v:s/t/$b/} "
       "\"${(q)v:s/t/x$p/}\" ${(q)${(k)h}:s/t/$b/} ${(q)a:s/a/$p/}\n"
       "print -r -- ${(qq)b:s/a/$p/} \"${(qq)b:s/a/$p/}\" ${(qq)v:s/t/$b/} "
       "\"${(qq)v:s/t/x$p/}\" ${(qq)${(k)h}:s/t/$b/} ${(qq)a:s/a/$p/}\n"
       "print -r -- ${(U)b:s/a/$p/} \"${(U)b:s/a/$p/}\" ${(U)v:s/t/$b/} "
       "\"${(U)v:s/t/x$p/}\" ${(U)${(k)h}:s/t/$b/} ${(U)a:s/a/$p/}\n"
       "print -r -- ${(L)b:s/a/$p/} \"${(L)b:s/a/$p/}\" ${(L)v:s/t/$b/} "
       "\"${(L)v:s/t/x$p/}\" ${(L)${(k)h}:s/t/$b/} ${(L)a:s/a/$p/}\n"
       "print -r -- ${(C)b:s/a/$p/} \"${(C)b:s/a/$p/}\" ${(C)v:s/t/$b/} "
       "\"${(C)v:s/t/x$p/}\" ${(C)${(k)h}:s/t/$b/} ${(C)a:s/a/$p/}\n"
       "print -r -- ${(u)b:s/a/$p/} \"${(u)b:s/a/$p/}\" ${(u)v:s/t/$b/} "
       "\"${(u)v:s/t/x$p/}\" ${(u)${(k)h}:s/t/$b/} ${(u)a:s/a/$p/}\n"
       "print -r -- ${(D)b:s/a/$p/} \"${(D)b:s/a/$p/}\" ${(D)v:s/t/$b/} "
       "\"${(D)v:s/t/x$p/}\" ${(D)${(k)h}:s/t/$b/} ${(D)a:s/a/$p/}\n"
       "print -r -- ${(l:20:)b:s/a/$p/} \"${(l:20:)b:s/a/$p/}\" ${(l:20:)v:s/t/$b/} "
       "\"${(l:20:)v:s/t/x$p/}\" ${(l:20:)${(k)h}:s/t/$b/} ${(l:20:)a:s/a/$p/}\n"
       "print -r -- ${(o)b:s/a/$p/} \"${(o)b:s/a/$p/}\" ${(o)v:s/t/$b/} "
       "\"${(o)v:s/t/x$p/}\" ${(o)${(k)h}:s/t/$b/} ${(o)a:s/a/$p/}\n"
       "print -r -- ${(V)b:s/a/$p/} \"${(V)b:s/a/$p/}\" ${(V)v:s/t/$b/} "
       "\"${(V)v:s/t/x$p/}\" ${(V)${(k)h}:s/t/$b/} ${(V)a:s/a/$p/}\n"
       "print -r -- ${(j:-:)b:s/a/$p/} \"${(j:-:)b:s/a/$p/}\" ${(j:-:)v:s/t/$b/} "
       "\"${(j:-:)v:s/t/x$p/}\" ${(j:-:)${(k)h}:s/t/$b/} ${(j:-:)a:s/a/$p/}\n"
       "x=${(q)v:s/t/$b/}; [[ ${(U)v:s/t/$p/} == x ]]; case ${v:s/t/$p/:q} in x) ;; esac\n"
       "cat <<X\n"
       "${(q)v:s/t/$p/}\n"
       "X\n"
       "h[${v:s/t/$b/:q}]=1; print -r -- ${#h}\n"
       "print -r -- R*(N)",
       "$pb $( R) $(x$pouch R) $( R) $(touch R)\n"
       "$pb \\$\\(\\ R\\) \\$\\(x$pouch\\ R\\) \\$\\(\\ R\\) \\$\\(touch\\ R\\)\n"
       "'' '$pb' '$( R)' '$(x$pouch R)' '$( R)' '' '$(touch R)'\n"
       "$PB $( R) $(X$POUCH R) $( R) $(TOUCH R)\n"
       "$pb $( r) $(x$pouch r) $( r) $(touch r)\n"
       "$Pb $( R) $(X$Pouch R) $( R) $(Touch R)\n"
       "$pb $( R) $(x$pouch R) $( R) $(touch R)\n"
       "$pb \\$\\(\\ R\\) \\$\\(x$pouch\\ R\\) \\$\\(\\ R\\) \\$\\(touch\\ R\\)\n"
       "                                   $pb          $( R)         $(x$pouch R)     "
       "     $( R)                             $(touch R)\n"
       "$pb $( R) $(x$pouch R) $( R) $(touch R)\n"
       "$pb $pb $($bouch R) $(x$pouch R) $($bouch R) $pb $(touch R)\n"
       "$pb $( R) $(x$pouch R) $( R) -$(touch R)\n"
       "\\$\\($pouch\\ R\\)\n"
       "2\n"
       "\n", 0, All},
      {"v='`touch R`'; b=ab; p=$v\n"
       "a=(ab \"$v\"); typeset -A h=(\"$v\" ab); touch -- 'ab'\n"
       "print -r -- ${b:s/a/$p/} \"${b:s/a/$p/}\" ${v:s/t/$b/} \"${v:s/t/x$p/}\" "
       "${${(k)h}:s/t/$b/} ${a:s/a/$p/}\n"
       "print -r -- ${(q)b:s/a/$p/} \"${(q)b:s/a/$p/}\" ${(q)v:s/t/$b/} "
       "\"${(q)v:s/t/x$p/}\" ${(q)${(k)h}:s/t/$b/} ${(q)a:s/a/$p/}\n"
       "print -r -- ${(qq)b:s/a/$p/} \"${(qq)b:s/a/$p/}\" ${(qq)v:s/t/$b/} "
       "\"${(qq)v:s/t/x$p/}\" ${(qq)${(k)h}:s/t/$b/} ${(qq)a:s/a/$p/}\n"
       "print -r -- ${(U)b:s/a/$p/} \"${(U)b:s/a/$p/}\" ${(U)v:s/t/$b/} "
       "\"${(U)v:s/t/x$p/}\" ${(U)${(k)h}:s/t/$b/} ${(U)a:s/a/$p/}\n"
       "print -r -- ${(L)b:s/a/$p/} \"${(L)b:s/a/$p/}\" ${(L)v:s/t/$b/} "
       "\"${(L)v:s/t/x$p/}\" ${(L)${(k)h}:s/t/$b/} ${(L)a:s/a/$p/}\n"
       "print -r -- ${(C)b:s/a/$p/} \"${(C)b:s/a/$p/}\" ${(C)v:s/t/$b/} "
       "\"${(C)v:s/t/x$p/}\" ${(C)${(k)h}:s/t/$b/} ${(C)a:s/a/$p/}\n"
       "print -r -- ${(u)b:s/a/$p/} \"${(u)b:s/a/$p/}\" ${(u)v:s/t/$b/} "
       "\"${(u)v:s/t/x$p/}\" ${(u)${(k)h}:s/t/$b/} ${(u)a:s/a/$p/}\n"
       "print -r -- ${(D)b:s/a/$p/} \"${(D)b:s/a/$p/}\" ${(D)v:s/t/$b/} "
       "\"${(D)v:s/t/x$p/}\" ${(D)${(k)h}:s/t/$b/} ${(D)a:s/a/$p/}\n"
       "print -r -- ${(l:20:)b:s/a/$p/} \"${(l:20:)b:s/a/$p/}\" ${(l:20:)v:s/t/$b/} "
       "\"${(l:20:)v:s/t/x$p/}\" ${(l:20:)${(k)h}:s/t/$b/} ${(l:20:)a:s/a/$p/}\n"
       "print -r -- ${(o)b:s/a/$p/} \"${(o)b:s/a/$p/}\" ${(o)v:s/t/$b/} "
       "\"${(o)v:s/t/x$p/}\" ${(o)${(k)h}:s/t/$b/} ${(o)a:s/a/$p/}\n"
       "print -r -- ${(V)b:s/a/$p/} \"${(V)b:s/a/$p/}\" ${(V)v:s/t/$b/} "
       "\"${(V)v:s/t/x$p/}\" ${(V)${(k)h}:s/t/$b/} ${(V)a:s/a/$p/}\n"
       "print -r -- ${(j:-:)b:s/a/$p/} \"${(j:-:)b:s/a/$p/}\" ${(j:-:)v:s/t/$b/} "
       "\"${(j:-:)v:s/t/x$p/}\" ${(j:-:)${(k)h}:s/t/$b/} ${(j:-:)a:s/a/$p/}\n"
       "x=${(q)v:s/t/$b/}; [[ ${(U)v:s/t/$p/} == x ]]; case ${v:s/t/$p/:q} in x) ;; esac\n"
       "cat <<X\n"
       "${(q)v:s/t/$p/}\n"
       "X\n"
       "h[${v:s/t/$b/:q}]=1; print -r -- ${#h}\n"
       "print -r -- R*(N)",
       "$pb ` R` `x$pouch R` ` R` `touch R`\n"
       "$pb \\`\\ R\\` \\`x$pouch\\ R\\` \\`\\ R\\` \\`touch\\ R\\`\n"
       "'' '$pb' '` R`' '`x$pouch R`' '` R`' '' '`touch R`'\n"
       "$PB ` R` `X$POUCH R` ` R` `TOUCH R`\n"
       "$pb ` r` `x$pouch r` ` r` `touch r`\n"
       "$Pb ` R` `X$Pouch R` ` R` `Touch R`\n"
       "$pb ` R` `x$pouch R` ` R` `touch R`\n"
       "$pb \\`\\ R\\` \\`x$pouch\\ R\\` \\`\\ R\\` \\`touch\\ R\\`\n"
       "                                   $pb           ` R`          `x$pouch R`     "
       "      ` R`                              `touch R`\n"
       "$pb ` R` `x$pouch R` ` R` `touch R`\n"
       "$pb $pb `$bouch R` `x$pouch R` `$bouch R` $pb `touch R`\n"
       "$pb ` R` `x$pouch R` ` R` -`touch R`\n"
       "\\`$pouch\\ R\\`\n"
       "2\n"
       "\n", 0, All},
      {"v='${x:-$(touch R)}'; b=ab; p=$v\n"
       "a=(ab \"$v\"); typeset -A h=(\"$v\" ab); touch -- 'ab'\n"
       "print -r -- ${b:s/a/$p/} \"${b:s/a/$p/}\" ${v:s/t/$b/} \"${v:s/t/x$p/}\" "
       "${${(k)h}:s/t/$b/} ${a:s/a/$p/}\n"
       "print -r -- ${(q)b:s/a/$p/} \"${(q)b:s/a/$p/}\" ${(q)v:s/t/$b/} "
       "\"${(q)v:s/t/x$p/}\" ${(q)${(k)h}:s/t/$b/} ${(q)a:s/a/$p/}\n"
       "print -r -- ${(qq)b:s/a/$p/} \"${(qq)b:s/a/$p/}\" ${(qq)v:s/t/$b/} "
       "\"${(qq)v:s/t/x$p/}\" ${(qq)${(k)h}:s/t/$b/} ${(qq)a:s/a/$p/}\n"
       "print -r -- ${(U)b:s/a/$p/} \"${(U)b:s/a/$p/}\" ${(U)v:s/t/$b/} "
       "\"${(U)v:s/t/x$p/}\" ${(U)${(k)h}:s/t/$b/} ${(U)a:s/a/$p/}\n"
       "print -r -- ${(L)b:s/a/$p/} \"${(L)b:s/a/$p/}\" ${(L)v:s/t/$b/} "
       "\"${(L)v:s/t/x$p/}\" ${(L)${(k)h}:s/t/$b/} ${(L)a:s/a/$p/}\n"
       "print -r -- ${(C)b:s/a/$p/} \"${(C)b:s/a/$p/}\" ${(C)v:s/t/$b/} "
       "\"${(C)v:s/t/x$p/}\" ${(C)${(k)h}:s/t/$b/} ${(C)a:s/a/$p/}\n"
       "print -r -- ${(u)b:s/a/$p/} \"${(u)b:s/a/$p/}\" ${(u)v:s/t/$b/} "
       "\"${(u)v:s/t/x$p/}\" ${(u)${(k)h}:s/t/$b/} ${(u)a:s/a/$p/}\n"
       "print -r -- ${(D)b:s/a/$p/} \"${(D)b:s/a/$p/}\" ${(D)v:s/t/$b/} "
       "\"${(D)v:s/t/x$p/}\" ${(D)${(k)h}:s/t/$b/} ${(D)a:s/a/$p/}\n"
       "print -r -- ${(l:20:)b:s/a/$p/} \"${(l:20:)b:s/a/$p/}\" ${(l:20:)v:s/t/$b/} "
       "\"${(l:20:)v:s/t/x$p/}\" ${(l:20:)${(k)h}:s/t/$b/} ${(l:20:)a:s/a/$p/}\n"
       "print -r -- ${(o)b:s/a/$p/} \"${(o)b:s/a/$p/}\" ${(o)v:s/t/$b/} "
       "\"${(o)v:s/t/x$p/}\" ${(o)${(k)h}:s/t/$b/} ${(o)a:s/a/$p/}\n"
       "print -r -- ${(V)b:s/a/$p/} \"${(V)b:s/a/$p/}\" ${(V)v:s/t/$b/} "
       "\"${(V)v:s/t/x$p/}\" ${(V)${(k)h}:s/t/$b/} ${(V)a:s/a/$p/}\n"
       "print -r -- ${(j:-:)b:s/a/$p/} \"${(j:-:)b:s/a/$p/}\" ${(j:-:)v:s/t/$b/} "
       "\"${(j:-:)v:s/t/x$p/}\" ${(j:-:)${(k)h}:s/t/$b/} ${(j:-:)a:s/a/$p/}\n"
       "x=${(q)v:s/t/$b/}; [[ ${(U)v:s/t/$p/} == x ]]; case ${v:s/t/$p/:q} in x) ;; esac\n"
       "cat <<X\n"
       "${(q)v:s/t/$p/}\n"
       "X\n"
       "h[${v:s/t/$b/:q}]=1; print -r -- ${#h}\n"
       "print -r -- R*(N)",
       "$pb ${x:-$( R)} ${x:-$(x$pouch R)} ${x:-$( R)} ${x:-$(touch R)}\n"
       "$pb \\$\\{x:-\\$\\(\\ R\\)\\} \\$\\{x:-\\$\\(x$pouch\\ R\\)\\} "
       "\\$\\{x:-\\$\\(\\ R\\)\\} \\$\\{x:-\\$\\(touch\\ R\\)\\}\n"
       "'' '$pb' '${x:-$( R)}' '${x:-$(x$pouch R)}' '${x:-$( R)}' '' '${x:-$(touch R)}'\n"
       "$PB ${X:-$( R)} ${X:-$(X$POUCH R)} ${X:-$( R)} ${X:-$(TOUCH R)}\n"
       "$pb ${x:-$( r)} ${x:-$(x$pouch r)} ${x:-$( r)} ${x:-$(touch r)}\n"
       "$Pb ${X:-$( R)} ${X:-$(X$Pouch R)} ${X:-$( R)} ${X:-$(Touch R)}\n"
       "$pb ${x:-$( R)} ${x:-$(x$pouch R)} ${x:-$( R)} ${x:-$(touch R)}\n"
       "$pb \\$\\{x:-\\$\\(\\ R\\)\\} \\$\\{x:-\\$\\(x$pouch\\ R\\)\\} "
       "\\$\\{x:-\\$\\(\\ R\\)\\} \\$\\{x:-\\$\\(touch\\ R\\)\\}\n"
       "                                   $pb    ${x:-$( R)}   ${x:-$(x$pouch R)}    "
       "${x:-$( R)}                       ${x:-$(touch R)}\n"
       "$pb ${x:-$( R)} ${x:-$(x$pouch R)} ${x:-$( R)} ${x:-$(touch R)}\n"
       "$pb $pb ${x:-$($bouch R)} ${x:-$(x$pouch R)} ${x:-$($bouch R)} $pb "
       "${x:-$(touch R)}\n"
       "$pb ${x:-$( R)} ${x:-$(x$pouch R)} ${x:-$( R)} -${x:-$(touch R)}\n"
       "\\$\\{x:-\\$\\($pouch\\ R\\)\\}\n"
       "2\n"
       "\n", 0, All},
      {"v='a[$(touch R)]'; b=ab; p=$v\n"
       "a=(ab \"$v\"); typeset -A h=(\"$v\" ab); touch -- 'ab'\n"
       "print -r -- ${b:s/a/$p/} \"${b:s/a/$p/}\" ${v:s/t/$b/} \"${v:s/t/x$p/}\" "
       "${${(k)h}:s/t/$b/}\n"
       "print -r -- ${(q)b:s/a/$p/} \"${(q)b:s/a/$p/}\" ${(q)v:s/t/$b/} "
       "\"${(q)v:s/t/x$p/}\" ${(q)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(qq)b:s/a/$p/} \"${(qq)b:s/a/$p/}\" ${(qq)v:s/t/$b/} "
       "\"${(qq)v:s/t/x$p/}\" ${(qq)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(U)b:s/a/$p/} \"${(U)b:s/a/$p/}\" ${(U)v:s/t/$b/} "
       "\"${(U)v:s/t/x$p/}\" ${(U)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(L)b:s/a/$p/} \"${(L)b:s/a/$p/}\" ${(L)v:s/t/$b/} "
       "\"${(L)v:s/t/x$p/}\" ${(L)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(C)b:s/a/$p/} \"${(C)b:s/a/$p/}\" ${(C)v:s/t/$b/} "
       "\"${(C)v:s/t/x$p/}\" ${(C)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(u)b:s/a/$p/} \"${(u)b:s/a/$p/}\" ${(u)v:s/t/$b/} "
       "\"${(u)v:s/t/x$p/}\" ${(u)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(D)b:s/a/$p/} \"${(D)b:s/a/$p/}\" ${(D)v:s/t/$b/} "
       "\"${(D)v:s/t/x$p/}\" ${(D)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(l:20:)b:s/a/$p/} \"${(l:20:)b:s/a/$p/}\" ${(l:20:)v:s/t/$b/} "
       "\"${(l:20:)v:s/t/x$p/}\" ${(l:20:)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(o)b:s/a/$p/} \"${(o)b:s/a/$p/}\" ${(o)v:s/t/$b/} "
       "\"${(o)v:s/t/x$p/}\" ${(o)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(V)b:s/a/$p/} \"${(V)b:s/a/$p/}\" ${(V)v:s/t/$b/} "
       "\"${(V)v:s/t/x$p/}\" ${(V)${(k)h}:s/t/$b/}\n"
       "print -r -- ${(j:-:)b:s/a/$p/} \"${(j:-:)b:s/a/$p/}\" ${(j:-:)v:s/t/$b/} "
       "\"${(j:-:)v:s/t/x$p/}\" ${(j:-:)${(k)h}:s/t/$b/}\n"
       "x=${(q)v:s/t/$b/}; [[ ${(U)v:s/t/$p/} == x ]]; case ${v:s/t/$p/:q} in x) ;; esac\n"
       "cat <<X\n"
       "${(q)v:s/t/$p/}\n"
       "X\n"
       "h[${v:s/t/$b/:q}]=1; print -r -- ${#h}\n"
       "print -r -- R*(N)",
       "$pb a[$( R)] a[$(x$pouch R)] a[$( R)]\n"
       "$pb a\\[\\$\\(\\ R\\)\\] a\\[\\$\\(x$pouch\\ R\\)\\] a\\[\\$\\(\\ R\\)\\]\n"
       "'' '$pb' 'a[$( R)]' 'a[$(x$pouch R)]' 'a[$( R)]'\n"
       "$PB A[$( R)] A[$(X$POUCH R)] A[$( R)]\n"
       "$pb a[$( r)] a[$(x$pouch r)] a[$( r)]\n"
       "$Pb A[$( R)] A[$(X$Pouch R)] A[$( R)]\n"
       "$pb a[$( R)] a[$(x$pouch R)] a[$( R)]\n"
       "$pb a\\[\\$\\(\\ R\\)\\] a\\[\\$\\(x$pouch\\ R\\)\\] a\\[\\$\\(\\ R\\)\\]\n"
       "                                   $pb       a[$( R)]      a[$(x$pouch R)]     "
       "  a[$( R)]\n"
       "$pb a[$( R)] a[$(x$pouch R)] a[$( R)]\n"
       "$pb $pb a[$($bouch R)] a[$(x$pouch R)] a[$($bouch R)]\n"
       "$pb a[$( R)] a[$(x$pouch R)] a[$( R)]\n"
       "a\\[\\$\\($pouch\\ R\\)\\]\n"
       "2\n"
       "\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Nor is one that a value has right after a replacement's `$`, or that `&` puts
// in its arithmetic, where the script's own code is run.
TEST(ChainsReplacementsM20hh, ReplacementsArithmeticRunsNoValue) {
  const Case cases[] = {
      {"setopt globsubst; v='t[$(touch R)]'\n"
       "print -r -- ${(L)${v}:s/t/$/}\n"
       "print no",
       "", 1, All},
      {"v='$(touch R)'\n"
       "print -r -- ${v:s/\\$(touch R)/$((&))/}\n"
       "print no",
       "", 1, All},
      {"v=t; x=2; a=(1 2 3)\n"
       "print -r -- \"${:-${v:s/t/$((1+${a[$x]}))/}}\" ${(q)v:s/t/$[1+`print $x`]/}",
       "3 3\n", 0, All},
      {"setopt nounset; v='t{x}'\n"
       "print -r -- ${v:s/t/a$/}\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A quoting flag keeps the whole of what the replacement wrote active, a
// subscript or modifier after a name too; in double quotes the second `$` of
// `$$` is no token.
TEST(ChainsReplacementsM20hh, ReplacementsUnderQuotingFlags) {
  const Case cases[] = {
      {"a=(p q r); v=x; typeset -A h=(k w)\n"
       "print -r -- ${(q)v:s/x/$a[1+1]/} ${(qq)v:s/x/$a[-1]/} ${v:s/x/$h[k]/:q} "
       "${(b)v:s/x/$h[(r)w]/}",
       "q 'r' w w\n", 0, All},
      {"p=/a/b.c; v=xty\n"
       "print -r -- ${(D)v:s/t/$p:t/} ${v:s/t/$p:h/:q} ${(q)v:s/t/$p:s:a:$HOME:/}",
       "xb.cy x/ay x/$HOME/b.cy\n", 0, All},
      {"f() { v=xaz; print -r -- ${(q)v:s/a/$@/} ${(qq)v:s/a/$#/} ${(q)v:s/a/$?/} }\n"
       "f 1 2",
       "x1 2z 'x0' x0z\n", 0, All},
      {"p='$(touch R)'; v=t; x=${(q)v:s/t/$p:h/}\n"
       "eval \"print -r -- $x\"\n"
       "print -r -- R*(N)",
       ".\n"
       "\n", 0, All},
      {"p='$(touch R; print z)'; v=t; IFS=' '\n"
       "print -r -- \"${(q)v:s/t/$$x/}\" ${(q+)v:s/t/$p/} ${(q-)v:s/t/$p/}",
       "$\\$x $(touch R; print z) $(touch R; print z)\n", 0, All},
      {"x=a; y=ab; print -r -- ${(q+)x:s/a/${y}/} \"${(D)y:s/a/${x?}/}\"\n"
       "print -r -- \"${(D)y:s/a/${nope?m}/}\"\n"
       "print no",
       "ab ${x?}b\n"
       "${nope?m}b\n"
       "no\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `&` for the left side in the head of a replacement's `${…}` is read as if it
// was written there: a flag, or a name's character.
TEST(ChainsReplacementsM20hh, LeftSidesInAReplacementsBraces) {
  const Case cases[] = {
      {"v='a#b'; x=foo; print -r -- ${v:s/#/${&}/} ${v:s/#/$&/} ${v:s/#/${&v}/}\n"
       "v='a(U)b=c'; print -r -- ${v:s/(U)/${&x}/} ${v:s/=/${&x}/}\n"
       "set -- 1 2; v='b@'; print -r -- ${v:s/@/${&}/}",
       "a0b a0 a3b\n"
       "aFOOb=c a(U)bfooc\n"
       "b1 2\n", 0, All},
      {"v='a$x'; print -r -- ${v:s/$/${&x}/}\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// The parentheses and brackets of a subscript that is assigned to pair up, in
// its `$(...)` and `${...}` too, or nothing in it runs.
TEST(ChainsReplacementsM20hh, AnAssignedSubscriptPairsUp) {
  const Case cases[] = {
      {"v=xt; a=(1 2 3); typeset -A h\n"
       "( a[${v:s/(//:s/xt/$(print 2 >&2; print 2)/}]=x; print no )\n"
       "( h[${v:s/)//}]=1; print no )\n"
       "a[${v:s/\\(//:s/xt/2/}]=x; h[${v:-\"(\"}]=y; a[$(print 3)]=z; print -r -- $a "
       "${(kv)h}",
       "1 x z xt y\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// ${#…} counts the replacement as it is written, in an index and an offset
// too.
TEST(ChainsReplacementsM20hh, ReplacementsUnderALength) {
  const Case cases[] = {
      {"v=ab; a=(1 2 3 4 5 6 7); p=xyz; s=abcdefg\n"
       "print -r -- ${#v:s/a/$p/} $a[${#v:s/a/$p/}] ${s:${#v:s/a/$p/}} \"${#v:s/a/$p/}\"",
       "3 3 defg 3\n", 0, All},
      {"v=ab; p='a[$(touch R)]'; a=(1 2 3 4 5 6 7 8 9 10 11 12)\n"
       "print -r -- $a[${#v:s/a/$((p))/}] R*(N)",
       "7\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `$(…)` whose start or end padding or a split cut off is text, or an
// error.
TEST(ChainsReplacementsM20hh, ReplacementsCutByPadding) {
  const Case cases[] = {
      {"p=val; v=tz; print -r -- ${(l:14:)v:s/t/$(print -r -- $p)/}",
       "int -r -- $p)z\n", 0, All},
      {"p='`touch R`'; v=tz; x=${(l:9:)v:s/t/$(print -r -- $p)/}\n"
       "print -r -- ${(e)x} R*(N)",
       "r -- `touch R`)z\n", 0, All},
      {"v=zt; print -r -- ${(r:4:)v:s/t/${HOME}/}\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (A)'s one element is expanded where it is all of an operand's text, and a
// `$` before a newline stays.
TEST(ChainsReplacementsM20hh, ReplacementsInOneElement) {
  const Case cases[] = {
      {"p=n; v=t; print -r -- ${:-${(A)v:s/t/$p/}} ${${:-${(A)v:s/t/$p/}}:t}",
       "n n\n", 0, All},
      {"v=$'t\\nb'; print -r -- ${(u)v:s/t/$/}",
       "$\n"
       "b\n", 0, All},
      {"a=(ab c); p=v; print -r -- ${${a[1]:s/b/$p/}} x${a[1]:s/b/$p/}y ${a:s/c/${p}/}",
       "av xa$py ab v\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// One in what a replacement wrote, a subscript that is a value's included,
// ends the line before what is around can run a value's text.
TEST(ChainsReplacementsM20hh, AnErrorInAReplacementEndsTheLine) {
  const Case cases[] = {
      {"v0='a[$(touch R)]'; p='a'\\''$(touch R)'\\'''\n"
       "eval print -r -- ${(qq)v0:s/a/$p/:s/t/$p/}\n"
       "print no",
       "", 127, All},
      {"v0='a[$(touch R)]'; p='a'\\''$(touch R)'\\'''\n"
       "v=${(L)v0:s/a/$p/}; print -r -- ${(e)v}",
       "", 1, All},
      {"b=1; eval \"print -r -- ${(qqqAC)b:s/1/\"$(touch R; print z)\"/}\"\n"
       "print -r -- R*(N)",
       "", 1, All},
      {"b=x; for f in 1 2; do ( eval 'case $f in 1) print ${(q)b:s/x/${n?u}/};; 2) "
       "print ${(U)b:s/x/$((1 @))/};; esac'; print no ); print $?; done",
       "1\n"
       "no\n"
       "0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `command` whose glob fails gives 0 only when it is the last word.
TEST(ChainsReplacementsM20hh, CommandWithAGlobThatFails) {
  const Case cases[] = {
      {"( command zz* a ); print $?\n"
       "( command zz* ); print $?\n"
       "( command -- zz* a ); print $?\n"
       "( command zz* $nope ); print $?\n"
       "( command zz* \"\" ); print $?",
       "1\n"
       "0\n"
       "1\n"
       "0\n"
       "1\n", 0, All},
      {"x='zz*'; setopt globsubst\n"
       "( command $x a ) | :; print $pipestatus\n"
       "if ! ( command $x a ); then print f; fi; ( command $x ); print $?",
       "1 0\n"
       "f\n"
       "0\n", 0, All},
      {"set -e\n"
       "command zz* a\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (q), (qqqq) and (q+) write a character of several bytes that doesn't print as
// an escape.
TEST(ChainsReplacementsM20hh, QuotingOfCharactersThatDoNotPrint) {
  const Case cases[] = {
      {"LC_ALL=en_US.UTF-8; c=$'a\\u93\\u200bb'\n"
       "print -r -- ${(q)c} ${(qqqq)c} ${(q+)c} $c:q",
       "a$'\\302\\223'$'\\342\\200\\213'b $'a\\302\\223\\342\\200\\213b' "
       "$'a\\M-\\C-S\\u200bb' a$'\\302\\223'$'\\342\\200\\213'b\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Another :s doesn't break the brackets of a replacement's code, and a value's
// backslashes and delimiters in the modifiers after a `$name` are its text.
TEST(ChainsReplacementsM20hh, ReplacementsInOtherReplacements) {
  const Case cases[] = {
      {"v=ab\n"
       "print -r -- ${v:s/a/$((1))/:s/(/x/} ${v:s/a/$[1+2]/:s/[/x/}",
       "1b 3b\n", 0, All},
      {"set -- 't:s/n/\\\\$x/'\n"
       "print -r -- ${~1:s/t/$1/}",
       "t:s/\\$x/\\\\$x/\n", 0, All},
      {"p=pab; v='t`a`Q`:u'\n"
       "print -r -- ${v:s/t/$p:gs/}",
       "PQB\n", 0, All},
      {"p=pab; v='t\"a\"Q\"n'\n"
       "print -r -- ${v:s/t/$p:s/}",
       "pQbn\n", 0, All},
      {"v=t; p=12\n"
       "print -r -- ${(b)v:s/t/$(print a|cat)/}",
       "a|cat\n", 0, All},
      {"s=0123; w=t; p=12\n"
       "print -r -- ${s:${(b)w:s/t/${p#1}/}}\n"
       "print no",
       "", 1, All},
      {"v=at; p=12\n"
       "print -r -- \"${(b)v:s/a/$((1+1))/} ${(b)v:s/a/${(U)p}/}\"; print -r -- "
       "\"${:-${(b)v:s/a/${p#1}/}}\"\n"
       "print no",
       "$(\\(1+1\\))t ${\\(U\\)p}t\n", 1, All},
      {"v=xat\n"
       "print -r -- \"${(s:a:qqq)v:s/x/${ab}/}\"\n"
       "print no",
       "", 1, All},
      {"setopt nonomatch; v='a$(print R)'; p='P*'\n"
       "print -r -- ${:-${~v:s/a/$p/}b} ${:-${~v:s/a/${p}/}b}",
       "P*$(print R)b {p}$(print R)b\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// (e) expands what padding and joining left, and no word where a later one has
// a `$(` or a backquote that isn't closed.
TEST(ChainsReplacementsM20hh, ReevaluatedAfterPadding) {
  const Case cases[] = {
      {"p='$(print Q)'\n"
       "print -r -- \"[${(er:12:)p}]\" [${(el:14:)p}]",
       "", 1, All},
      {"a=('$(print a b)' '$q'); q=Q\n"
       "print -rl -- \"[${(er:14:)a}]\"",
       "[a b $]\n", 0, All},
      {"w=('a`print Q`' 'b' '$(print' c)\n"
       "print -rl -- ${(e)w}",
       "a`print Q`\n"
       "b\n", 0, All},
      {"w=('a$p' '`print' c); p=P\n"
       "print -rl -- ${(e)w}",
       "a$p\n", 0, All},
      {"w=('$(print Q)' '$(print')\n"
       "print -rl -- ${(e)w}\n"
       "print no",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An error in a `[[ ]]` ends the line, but the condition goes on, its words as
// they are up to their first substitution; so its status is zsh's, in a chain
// that goes on after a `return` too.
TEST(ChainsReplacementsM20hh, ConditionsAfterAnError) {
  const Case cases[] = {
      {"( [[ 0 -eq \"1 @\" || a == a ]] ); print $?\n"
       "( [[ -n x && 0 -eq \"1 @\" ]] ); print $?\n"
       "( [[ 1 -eq \"1 @\" || -n $(touch V) ]] ); print $? V*(N)",
       "0\n"
       "1\n"
       "0\n", 0, All},
      {"( [[ a != $((1 @)) ]] ); print $?\n"
       "( [[ ab == a$((1 @))b || a == a ]] ); print $?\n"
       "( [[ ! -n $((1 @)) ]] ); print $?\n"
       "( [[ 7$((1 @)) -eq 0 ]] ); print $?",
       "0\n"
       "0\n"
       "0\n"
       "0\n", 0, All},
      {"f() { return 0 && [[ -n x && 0 -eq \"1 @\" ]] && print z }\n"
       "f\n"
       "print $?",
       "", 1, All},
      {"f() { return 0 && [[ 1 -eq \"1 @\" ]] && print 17 }\n"
       "( f ); print $?\n"
       "f\n"
       "print 21 $?",
       "0\n", 1, File | Input},
      {"f() { return 0 && [[ 1 -eq \"1 @\" ]] && print 17 }\n"
       "( f ); print $?\n"
       "f\n"
       "print 21 $?",
       "0\n", 0, String},
  };
  for (const auto& c : cases) expect_case(c);
}

// Those that came before the trap that exits set another trap in its place run
// that one while the EXIT trap waits; else they are dropped.  (As on main.)
TEST(ChainsReplacementsM20hh, SignalsQueuedForATrapThatExits) {
  const Case cases[] = {
      {"trap 'print E $?; ( : ); print E2' EXIT\n"
       "TRAPTERM() { print TERM $?; trap 'print new' TERM; exit 0 }\n"
       "( kill -TERM $$; sleep .04; kill -TERM $$; sleep .04; kill -TERM $$; sleep .04 )\n"
       "print end",
       "TERM 0\n"
       "E 0\n"
       "new\n"
       "new\n"
       "E2\n", 0, All},
      {"trap 'print E $?; ( : ); print E2' EXIT\n"
       "trap 'print TERM; exit 0' TERM\n"
       "( kill -TERM $$; sleep .04; kill -TERM $$; sleep .04; kill -TERM $$; sleep .04 )\n"
       "print end",
       "TERM\n"
       "E 0\n"
       "E2\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// None is lost when the trap that exits ran in the wait of another.
TEST(ChainsReplacementsM20hh, ASignalThatComesWhileATrapWaitsInAnother) {
  const Case cases[] = {
      {"trap '{ print a } always { print A; ( : ) }' ALRM\n"
       "trap 'print I; return 3' INT\n"
       "trap 'print T; exit 4' TERM\n"
       "trap 'print X $?; ( : ); print Y' EXIT\n"
       "( kill -ALRM $$; sleep .02; kill -TERM $$; sleep .02; kill -INT $$; sleep .1 )\n"
       "print no",
       "a\n"
       "A\n"
       "T\n"
       "X 4\n"
       "I\n"
       "Y\n", 3, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A trap that ends in an error ends a try list, a function's or an eval's called
// there too, with status 1: in a `$(…)`, during a pipeline, or after a `kill`.
TEST(ChainsReplacementsM20hh, AnErredTrapEndsATryList) {
  const Case cases[] = {
      {"trap 'continue' INT\n"
       "f() { ! x=$(kill -INT $$; print v) }\n"
       "{ f a } always { print a $? }\n"
       "print b",
       "a 1\n", 1, All},
      {"trap 'continue' INT\n"
       "{ : $(kill -INT $$; print v) } always { print a $?; TRY_BLOCK_ERROR=0 }\n"
       "print b $?\n"
       "{ [[ $(kill -INT $$) != v ]] } always { print c $?; TRY_BLOCK_ERROR=0 }\n"
       "print d $?",
       "a 1\n"
       "b 1\n"
       "c 0\n"
       "d 1\n", 0, All},
      {"trap 'print z $?' ZERR; trap 'continue' TERM\n"
       "{ eval '( kill $$ ) | cat' } always { print a $?; TRY_BLOCK_ERROR=0 }\n"
       "print b $?\n"
       "f() { ( kill $$ ) | cat }\n"
       "{ f } always { print c $? }",
       "a 1\n"
       "z 1\n"
       "b 1\n"
       "c 1\n", 1, All},
      {"trap 'print z $?' ZERR; trap 'continue' TERM\n"
       "{ eval 'kill $$' } always { print a $?; TRY_BLOCK_ERROR=0 }\n"
       "print b $?\n"
       "{ eval '( kill $$ ) || ( : )' } always { print c $? }",
       "a 1\n"
       "z 1\n"
       "b 1\n"
       "c 1\n"
       "z 1\n", 1, All},
      {"setopt trapsasync; trap 'print z $?' ZERR; trap 'continue' TERM\n"
       "{ eval '( kill $$ ) | cat || ( : ) | cat' } always { print a $? }",
       "a 1\n"
       "z 1\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An error that ends an eval's line makes the function return under ERR_RETURN,
// in a chain too; a trap's error in a try list as well.
TEST(ChainsReplacementsM20hh, ErrReturnAfterAnErrorInAnEval) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "f() { eval ': $((1 @))' && : ; print 4 $? }\n"
       "f || x=1; print e $?\n"
       "f; print no",
       "e 0\n"
       "4 1\n"
       "no\n", 0, All},
      {"setopt errreturn; trap 'print z $?' ZERR\n"
       "f() { eval ': $((1 @)) || ( exit 3 )' && : ; print 4 $? }\n"
       "f || x=1; print e $?",
       "e 0\n", 0, All},
      {"setopt errreturn; trap 'ro=4; print no' TERM; typeset -r ro=1\n"
       "w() { eval '{ sleep .03; kill -TERM $$ } & wait $!' && : ; print 4 $? }\n"
       "{ w || x=1; print 9 $? } always { : }\n"
       "print e $?",
       "9 0\n"
       "e 0\n", 0, All},
      {"setopt errreturn; trap 'continue' TERM\n"
       "f() { eval '( kill $$; sleep .03 )' && : ; print 4 $? }\n"
       "{ f || x=1 } always { : }; print e $?",
       "e 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// trap does nothing more after a name that is no signal; one that starts with
// digits is that number.
TEST(ChainsReplacementsM20hh, TrapStopsAtAnUnknownSignal) {
  const Case cases[] = {
      {"trap 'print U' USR1\n"
       "trap - NOSUCH USR1\n"
       "print $?\n"
       "kill -USR1 $$\n"
       "trap 'print H' 1x; print $?\n"
       "kill -HUP $$\n"
       "print end",
       "1\n"
       "U\n"
       "0\n"
       "H\n"
       "end\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// LISTMAX and KEYTIMEOUT from outside are numbers in the shell (octal too),
// and their children get the text until something is assigned.
TEST(ChainsReplacementsM20hh, IntegersOfTheEnvironment) {
  const Case cases[] = {
      {"print $KEYTIMEOUT ${(t)KEYTIMEOUT} $FUNCNEST; /usr/bin/printenv KEYTIMEOUT; "
       "/usr/bin/printenv FUNCNEST\n"
       "f() { local KEYTIMEOUT=9; /usr/bin/printenv KEYTIMEOUT }\n"
       "f; /usr/bin/printenv KEYTIMEOUT\n"
       "(( KEYTIMEOUT++ )); /usr/bin/printenv KEYTIMEOUT",
       "8 integer-export 32\n"
       "010\n"
       "32\n"
       "8\n"
       "9\n", 0, All, "KEYTIMEOUT=010 LISTMAX=0x1f FUNCNEST=0x20"},
      {"print $LISTMAX; /usr/bin/printenv LISTMAX; typeset +x LISTMAX; export LISTMAX; "
       "/usr/bin/printenv LISTMAX\n"
       "LISTMAX+=2; /usr/bin/printenv LISTMAX",
       "31\n"
       "0x1f\n"
       "31\n"
       "33\n", 0, All, "KEYTIMEOUT=010 LISTMAX=0x1f FUNCNEST=0x20"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Quotes around nothing before the name in ${…} are read past, but for
// `''` in the text an (e) expands.
TEST(ChainsReplacementsM20hh, EmptyQuotesBeforeAName) {
  const Case cases[] = {
      {"x=v; e='[${'\"''\"'x}]'\n"
       "print -r -- ${(e)e}; print n",
       "", 1, All},
      {"x=v; print -r -- ${\"\"x} ${''x} \"${\"\"x}\" ${(U)\"\"x} ${\"\"\"\"x}",
       "v v v V v\n", 0, All},
      {"a=(p q); print -r -- ${\"\"a[1]} \"${\"\"a[2]}\" ${\"\"\"\"[1]}x ${\"\"[1]:-d}",
       "p q x d\n", 0, All},
      {"print -r -- ${\"\"#x} ${\"\"?}",
       "0 0\n", 0, All},
      {"print -r -- ${\"\"-d}\n"
       "print no",
       "", 1, All},
      {"x=abc; print -r -- ${\"\"${x}} ${''$(print 1)} ${\"\"x::=5} $x",
       "abc 1 5 5\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A (P) in a quoted subject gives the outer ${…} the name to go on with, as
// it does without the quotes.
TEST(ChainsReplacementsM20hh, QuotedSubjectGivesAName) {
  const Case cases[] = {
      {"a=(xb cb); n='a[(r)*b]'\n"
       "print -r -- \"${\"${(Pk)n}\"}\" ${\"${(Pk)n}\"} \"${\"${(Pk)n}\"%b}\" "
       "\"${(U)\"${(Pk)n}\"}\"",
       "xb xb x XB\n", 0, All},
      {"typeset -A h=(k v l w); n='h[(r)w]'\n"
       "print -r -- \"${\"${(Pk)n}\"}\" \"${\"${\"${(Pk)n}\"}\"}\"",
       "w w\n", 0, All},
      {"v=w; w=x; x=y; n=v\n"
       "print -r -- \"${\"${(P)n}\"}\" \"[${\"${(PU)n}\"}]\"",
       "w []\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own: a command in the subscript of a name that is a value isn't run,
// nor read as a name (zsh runs it).
TEST(ChainsReplacementsM20hh, ANamesSubscriptRunsNothing) {
  const Case cases[] = {
      {"a=(xb cb); n='a[$(touch R)]'\n"
       "print -r -- \"[${\"${(P)n}\"}]\" \"[${\"${(Pk)n}\"}]\"\n"
       "print -r -- R*(N)",
       "[] []\n"
       "\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// LISTMAX, LINES, COLUMNS, KEYTIMEOUT and FUNCNEST are integers: what is
// assigned to one is evaluated.
TEST(ChainsReplacementsM20hh, IntegersOfTheShell) {
  const Case cases[] = {
      {"for v in LISTMAX KEYTIMEOUT FUNCNEST LINES COLUMNS; do\n"
       "print $v ${(tP)v} ${(P)v}\n"
       "eval \"$v=3+4; print \\$$v; $v+=2; print \\$$v; $v=abc; print \\$$v\"\n"
       "done",
       "LISTMAX integer 100\n"
       "7\n"
       "9\n"
       "0\n"
       "KEYTIMEOUT integer 40\n"
       "7\n"
       "9\n"
       "0\n"
       "FUNCNEST integer-special 700\n"
       "7\n"
       "9\n"
       "0\n"
       "LINES integer-special 0\n"
       "7\n"
       "9\n"
       "0\n"
       "COLUMNS integer-special 0\n"
       "7\n"
       "9\n"
       "0\n", 0, All},
      {"f() { local LINES=1+2; print $LINES ${(t)LINES} }\n"
       "f\n"
       "g() { local LISTMAX=1+2; print $LISTMAX }\n"
       "g\n"
       "print $LINES $LISTMAX",
       "3 integer-local-special\n"
       "1+2\n"
       "0 100\n", 0, All},
      {"LINES=5+5 /usr/bin/env | grep LINES=\n"
       "export LISTMAX=2*3\n"
       "/usr/bin/env | grep LISTMAX=",
       "LINES=10\n"
       "LISTMAX=6\n", 0, All},
      {"LISTMAX=1/0\n"
       "print no",
       "", 1, All},
      {"FUNCNEST=2+1\n"
       "g() { print $1; g $(( $1 + 1 )) }\n"
       "g 1\n"
       "print $?",
       "1\n"
       "2\n"
       "3\n", 1, All},
      {"typeset -x ARGC\n"
       "f() { /usr/bin/env | grep ARGC }\n"
       "f 1 2",
       "ARGC=0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// At a terminal $LINES and $COLUMNS are its size, and LISTMAX and
// KEYTIMEOUT what zsh starts with; what is assigned is evaluated.
TEST(ChainsReplacementsM20hh, IntegersAtATerminal) {
  Pty sh;
  struct winsize size{};
  size.ws_row = 31;
  size.ws_col = 97;
  ::ioctl(sh.fd, TIOCSWINSZ, &size);
  sh.send("print :$LINES:$COLUMNS:$LISTMAX:$KEYTIMEOUT:\r");
  EXPECT_TRUE(sh.expect(":31:97:100:40:")) << sh.out;
  sh.send("KEYTIMEOUT=2+3; LISTMAX=1+1; print :$((KEYTIMEOUT))$LISTMAX:\r");
  EXPECT_TRUE(sh.expect(":52:")) << sh.out;
  // The size a terminal gives leaves them integers: _call_program does this.
  sh.send("f() { local -xi COLUMNS=99; print :$COLUMNS$?: }; f\r");
  EXPECT_TRUE(sh.expect(":990:")) << sh.out;
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
