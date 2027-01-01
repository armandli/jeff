// M20 phase 20ff: the words of external commands, and leaving the shell.
// Glob qualifiers' code in an external command's words runs in its child,
// $_ is the last word before globbing, `builtin nosuch` and CSH_NULL_GLOB
// (zsh 5.9's execcmd_exec); while the shell leaves, subshells that just end
// return 0, realexit leaves from inside functions, `always` blocks and the
// other hooks still run, and an `exit` or `return N` in a TRAPxxx function
// ends what zsh's dotrapargs has it end.  Expected values from zsh 5.9
// (`zsh -f`) but where a comment says they are jfsh's own.  Each script runs
// in the binary as a file, a -c string and standard input, which leave the
// shell by different routes.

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
  sf::path script = io.path / "s", out = io.path / "out";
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
    ::dup2(::open("/dev/null", O_WRONLY), 2);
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

// Code in the glob qualifiers of an external command's words runs in the
// child zsh forks before it globs them; for builtins and functions it runs
// in the shell.
TEST(WordsM20ff, QualifierCodeLeavesNoTraceForExternals) {
  const Case cases[] = {
      {"/bin/echo ab*(e:'x=5':)\n"
       "print \"<$x>\"\n"
       "print q ab*(e:'x=5':)\n"
       "print \"<$x>\"\n"
       "f() { print F $* }\n"
       "f ab*(e:'y=6':)\n"
       "print \"<$y>\"",
       "ab\n"
       "<>\n"
       "q ab\n"
       "<5>\n"
       "F ab\n"
       "<6>\n", 0, All},
      {"integer n=0\n"
       "/bin/echo a*(e:'((n++))':) $((n+=1))\n"
       "print $n",
       "ab ac 1\n"
       "1\n", 0, All},
      {"g() { x=7; reply=(r1 r2) }\n"
       "/bin/echo ab*(+g)\n"
       "print \"<$x> <$reply>\"\n"
       "command echo ab*(e:'x=8':)\n"
       "print \"<$x>\"",
       "r1 r2\n"
       "<> <>\n"
       "ab\n"
       "<>\n", 0, All},
      {"integer i=1\n"
       "/bin/echo a*([i++])\n"
       "print $i",
       "ab\n"
       "1\n", 0, All},
      {"/bin/echo a*(oe:'REPLY=${${REPLY#a}//(#m)[bc]/$((n++))}':)\n"
       "print \"<$n>\"",
       "ab ac\n"
       "<>\n", 0, All},
      {"/bin/echo a*(e:'x=5':) | cat\n"
       "print \"$pipestatus <$x>\"",
       "ab ac\n"
       "0 0 <>\n", 0, All},
      {"print hi | /bin/echo a*(e:'x=5':)\n"
       "print \"$pipestatus <$x>\"",
       "ab ac\n"
       "0 0 <>\n", 0, All},
      {"/bin/pwd a*(Ne:'cd /; false':)\n"
       "[[ $PWD != / ]] && print stayed",
       "/\n"
       "stayed\n", 0, All},
      {"/bin/echo a*(e:'x=5':) &\n"
       "wait $!\n"
       "print $? \"<$x>\"",
       "ab ac\n"
       "0 <>\n", 0, All},
      {"/bin/echo zz*(e:'print Q':)\n"
       "print $?",
       "1\n", 0, All},
      {"/bin/echo zz* a*(e:'print Q':)\n"
       "print $?",
       "1\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An `exit` or `${x?}` there ends just that child, with its status, which
// runs zshexit but not the shell's EXIT trap.
TEST(WordsM20ff, QualifierExitEndsJustTheChild) {
  const Case cases[] = {
      {"/bin/echo ab*(e:'exit 4':)\n"
       "print after $?\n"
       "/bin/echo ab*(e|': ${x?}'|)\n"
       "print after $?\n"
       "print ab*(e:'true':)",
       "after 4\n"
       "ab\n"
       "after 0\n"
       "ab\n", 0, All},
      {"zshexit() { print zx $? }\n"
       "trap 'print ex $?' EXIT\n"
       "/bin/echo ab*(e:'exit 4':)\n"
       "print after $?",
       "zx 4\n"
       "after 4\n"
       "ex 0\n"
       "zx 0\n", 0, All},
      {"zshexit() { print zx $? }\n"
       "trap 'print ex $?' EXIT\n"
       "f() { trap 'print fx $?' EXIT; /bin/echo ab*(e|': ${x?}'|); print in $? }\n"
       "f\n"
       "print after $?",
       "ab\n"
       "in 0\n"
       "fx 0\n"
       "after 0\n"
       "ex 0\n"
       "zx 0\n", 0, All},
      {"zshexit() { print zx $? }\n"
       "trap 'print ex $?' EXIT\n"
       "g() { trap 'print gx' EXIT; exit 5 }\n"
       "f() { trap 'print fx $?' EXIT; /bin/echo ab*(+g); print in $? }\n"
       "f\n"
       "print after $?",
       "gx\n"
       "zx 5\n"
       "in 5\n"
       "fx 0\n"
       "after 0\n"
       "ex 0\n"
       "zx 0\n", 0, All},
      {"trap 'print ex $?' EXIT\n"
       "/bin/echo ab*(e|': $((1/0))'|)\n"
       "print after $?",
       "after 1\n"
       "ex 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// $_ is the last word as it was before it was globbed.
TEST(WordsM20ff, UnderscoreIsTheWordBeforeGlobbing) {
  const Case cases[] = {
      {"print q a*\n"
       "print -r -- \"$_\"\n"
       "/bin/echo q a*\n"
       "print -r -- \"$_\"\n"
       "f() { : }\n"
       "f a*\n"
       "print -r -- \"$_\"\n"
       "print q ab\n"
       "print -r -- \"$_\"",
       "q ab ac\n"
       "a*\n"
       "q ab ac\n"
       "a*\n"
       "a*\n"
       "q ab\n"
       "ab\n", 0, All},
      {"setopt nullglob\n"
       "print q zz*\n"
       "print -r -- \"$_\"\n"
       "/bin/echo q zz*\n"
       "print -r -- \"$_\"",
       "q\n"
       "zz*\n"
       "q\n"
       "zz*\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `builtin nosuch` is an error before anything is globbed; what a word
// before the command matched doesn't count for CSH_NULL_GLOB.
TEST(WordsM20ff, NoSuchBuiltinAndCshNullGlob) {
  const Case cases[] = {
      {"builtin nosuch zz*\n"
       "print $?\n"
       "builtin nosuch ab*(e:'print Q':)\n"
       "print $?",
       "1\n"
       "1\n", 0, All},
      {"setopt cshnullglob\n"
       "zz* noglob print zz*\n"
       "print $?\n"
       "zz* command -v print\n"
       "print $?\n"
       "print zz* ab*\n"
       "print $?\n"
       "(zz* command)\n"
       "print $?\n"
       "(builtin zz*)\n"
       "print $?",
       "zz*\n"
       "0\n"
       "127\n"
       "ab\n"
       "0\n"
       "0\n"
       "1\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// While the shell is leaving, a subshell that runs to its end returns 0
// (_realexit takes exit_val, which entersubsh cleared); an `exit` gives
// its status.
TEST(LeavingM20ff, SubshellsThatJustEndReturn0) {
  const Case cases[] = {
      {"trap 'print t $?; ( false ); print a $?; ( return 3 ); print b $?; ( exit 4 ); "
       "print c $?; x=$(false); print d $?; x=$(return 5); print e $?; x=$(exit 6); print "
       "f $?; false | true; print g $pipestatus; { false } | true; print h $pipestatus; "
       "(false) & wait $!; print i $?; false & wait $!; print j $?; ( /usr/bin/false ); "
       "print k $?; /usr/bin/false | cat; print l $pipestatus; ( : | false ); print m $?; "
       "( nosuchc ) 2>/dev/null; print n $?; ( print hi >/nonexist/a ) 2>/dev/null; print "
       "o $?; ( /bin/echo zz* ) 2>/dev/null; print p $?; /bin/echo zz* 2>/dev/null; print "
       "q $?; /bin/echo hi >/nonexist/a 2>/dev/null; print r $?' EXIT\n"
       "zshexit() { print zx $? }\n"
       "exit 2",
       "t 2\n"
       "a 0\n"
       "b 3\n"
       "c 4\n"
       "d 0\n"
       "e 5\n"
       "f 6\n"
       "g 0 0\n"
       "h 0 0\n"
       "i 0\n"
       "j 0\n"
       "k 1\n"
       "l 1 0\n"
       "m 0\n"
       "n 127\n"
       "o 0\n"
       "p 0\n"
       "q 0\n"
       "r 1\n"
       "zx 2\n", 2, All},
      {"zshexit() { ( false ); print a $?; ( return 3 ); print b $?; ( exit 4 ); print c "
       "$?; x=$(false); print d $?; x=$(return 5); print e $?; false | true; print g "
       "$pipestatus; (false) & wait $!; print i $?; g() { false }; ( g ); print j $?; ( "
       "g; exit ); print k $?; ( false; exit ); print l $?; ( exit 3; ); print m $?; "
       "y=$(f() { return 3 }; f); print n $?; ( : ${x1?a} ) 2>/dev/null; print o $?; ( : "
       "$((1/0)) ) 2>/dev/null; print p $?; : <(false); cat =(false); print q $? }\n"
       "exit 3",
       "a 0\n"
       "b 0\n"
       "c 4\n"
       "d 0\n"
       "e 0\n"
       "g 0 0\n"
       "i 0\n"
       "j 0\n"
       "k 1\n"
       "l 1\n"
       "m 3\n"
       "n 0\n"
       "o 1\n"
       "p 0\n"
       "q 0\n", 3, All},
      {"f() { { exit 3 } always { ( false ); print a $?; x=$(false); print b $?; false; "
       "print c $?; ( exit 5 ); print d $? } }\n"
       "trap 'print ex $?' EXIT\n"
       "f",
       "a 0\n"
       "b 0\n"
       "c 1\n"
       "d 5\n"
       "ex 3\n", 3, All},
      {"trap '( false ); print a $?; x=$(false); print b $?; exit 5' USR1\n"
       "trap '( false ); print c $?' EXIT\n"
       "kill -USR1 $$\n"
       "print no",
       "a 1\n"
       "b 1\n"
       "c 0\n", 5, All},
      {"trap '( false ); print a $?; exit' TERM\n"
       "trap 'print ex $?; ( false ); print c $?' EXIT\n"
       "kill -TERM $$\n"
       "print no",
       "a 1\n"
       "ex 0\n"
       "c 0\n", 0, All},
      {"zshexit() { ( false ); print a $? }\n"
       "trap 'print ex $?; ( false ); print c $?' EXIT\n"
       "kill -HUP $$\n"
       "print no",
       "ex 1\n"
       "c 0\n"
       "a 0\n", 1, All},
      {"( trap '( false ); print a $?; print b $(false; print x) $?' EXIT; exit 3 )\n"
       "print r $?\n"
       "( trap '( false ); print a $?' EXIT; false )\n"
       "print r $?",
       "a 0\n"
       "b x 0\n"
       "r 3\n"
       "a 1\n"
       "r 1\n", 0, All},
      {"trap 'print $(false) $?; print a $?; [[ -n $(false) ]] ; print b $?; if ( false "
       "); then print yes; else print no; fi; ( false ) && print and; ( false ) || print "
       "or; ! ( false ); print n $?; while ( true ); do print once; break; done' EXIT\n"
       "exit 1",
       "0\n"
       "a 0\n"
       "b 1\n"
       "yes\n"
       "and\n"
       "n 1\n"
       "once\n", 1, All},
      {"trap '( exec false ); print a $?; ( exec /usr/bin/false ); print b $?; ( exec "
       "nosuch ) 2>/dev/null; print c $?; ( exec print hi ); print d $?' EXIT\n"
       "exit 2",
       "a 0\n"
       "b 1\n"
       "c 127\n"
       "hi\n"
       "d 0\n", 2, All},
      {"trap 'f() { exit 4; print no }; ( f; print on; false ); print a $?; ( f; exit 5 "
       "); print b $?' EXIT\n"
       "exit 2",
       "on\n"
       "a 4\n"
       "b 5\n", 2, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Not in a function's EXIT trap, a signal's trap or an `always` block of a
// shell that isn't leaving.
TEST(LeavingM20ff, StatusesElsewhereStay) {
  const Case cases[] = {
      {"f() { trap '( false ); print a $?; x=$(false); print b $?' EXIT; true }\n"
       "f\n"
       "trap '( false ); print c $?' USR1\n"
       "kill -USR1 $$\n"
       "f() { trap '( false ); print a2 $?; x=$(false); print b2 $?' EXIT; exit 3 }\n"
       "f",
       "a 1\n"
       "b 1\n"
       "c 1\n"
       "a2 0\n"
       "b2 0\n", 3, All},
      {"f() { ( false ); print $?; ( exit 3 ); print $? }\n"
       "f\n"
       "f() { { return 3 } always { ( false ); print $? } }\n"
       "f\n"
       "print $?",
       "1\n"
       "3\n"
       "1\n"
       "3\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// ERR_EXIT and a failed `exec` in a function the EXIT trap calls leave at
// once.
TEST(LeavingM20ff, RealexitInAFunctionTheTrapCalls) {
  const Case cases[] = {
      {"zshexit() { print zx $? }\n"
       "c() { trap 'print cx' EXIT; { false; print no0 } always { print al }; print no }\n"
       "trap 'set -e; c; print no2' EXIT\n"
       "exit 2",
       "", 2, All},
      {"c() { d; print no1 }\n"
       "d() { false; print no0 }\n"
       "set -e\n"
       "trap 'c; print no2' EXIT",
       "", 0, File | Input},
      {"c() { d; print no1 }\n"
       "d() { false; print no0 }\n"
       "set -e\n"
       "trap 'c; print no2' EXIT",
       "", 1, String},
      {"c() { ( false; print no0 ); print on $? }\n"
       "set -e\n"
       "trap 'c; print on2' EXIT",
       "on 0\n"
       "on2\n", 0, File | Input},
      {"c() { ( false; print no0 ); print on $? }\n"
       "set -e\n"
       "trap 'c; print on2' EXIT",
       "", 1, String},
      {"c() { exit 7 }\n"
       "d() { false; print no }\n"
       "trap 'set -e; c; print after; d; print no2' EXIT\n"
       "exit 2",
       "after\n", 7, All},
      {"zshexit() { print zx }\n"
       "c() { trap 'print cx' EXIT; { exec nosuchx } always { print al }; print no }\n"
       "trap 'c; print no2' EXIT\n"
       "exit 2",
       "", 127, All},
      {"zshexit() { exec nosuchx; print no }\n"
       "h2() { print h2 }\n"
       "zshexit_functions=(h2)\n"
       "exit 2",
       "", 127, All},
      {"zshexit() { print zx $? }\n"
       "set -e; f() { trap 'print fx; : ${y?h}; print no' EXIT; false }; f",
       "fx\n"
       "zx 1\n", 1, All},
      {"zshexit() { print zx $? }; k() { : ${y?h} }; trap 'print ex; k; print no' EXIT\n"
       "set -e; false",
       "ex\n"
       "zx 1\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `return`, `exit` or `${x?}` in the EXIT trap: `always` blocks around it
// still run.
TEST(LeavingM20ff, AlwaysBlocksInTheExitTrapRun) {
  const Case cases[] = {
      {"zshexit() { print zx $? }\n"
       "trap '{ return 5 } always { print alw }; print after' EXIT\n"
       "exit 2",
       "alw\n"
       "zx 2\n", 5, All},
      {"zshexit() { print zx $? }\n"
       "trap '{ exit 5 } always { print alw }; print after' EXIT\n"
       "exit 2",
       "alw\n"
       "zx 2\n", 5, All},
      {"trap '{ { exit 5 } always { print alw; exit 6 } } always { print alw2 }; print "
       "after' EXIT\n"
       "exit 2",
       "alw\n"
       "alw2\n", 6, All},
      {"zshexit() { print zx $? }\n"
       "trap '{ : ${x?a} } always { print alw $TRY_BLOCK_ERROR }; print after' EXIT\n"
       "exit 2",
       "alw 1\n"
       "zx 1\n", 1, All},
      {"zshexit() { print zx $? }\n"
       "trap '{ : ${x?a} } always { print alw $TRY_BLOCK_ERROR; TRY_BLOCK_ERROR=0 }; "
       "print after' EXIT\n"
       "exit 2",
       "alw 1\n"
       "zx 2\n", 1, All},
      {"zshexit() { print zx $? }\n"
       "f() { trap 'print fx' EXIT; { : ${x?a} } always { print al }; print no }\n"
       "trap 'f; print after' EXIT\n"
       "exit 2",
       "al\n"
       "zx 1\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An `exit` in a zshexit hook only sets the status: the hooks after it run,
// in subshells too, and so does the hook after a signal in one.
TEST(LeavingM20ff, ExitInAHookDoesntStopTheOthers) {
  const Case cases[] = {
      {"h1() { print h1 $?; exit 6 }\n"
       "h2() { print h2 $?; false }\n"
       "h3() { print h3 $?; return 4 }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "exit 3",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 6, All},
      {"g() { exit 5; print no }\n"
       "h1() { print h1 $?; g; print after $?; { g } always { print al } }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "( exit 3 )\n"
       "print r $?\n"
       "exit 4",
       "h1 3\n"
       "after 0\n"
       "al\n"
       "h2 3\n"
       "r 5\n"
       "h1 4\n"
       "after 0\n"
       "al\n"
       "h2 4\n", 5, All},
      {"h1() { trap 'print hx $?' EXIT; exit 6 }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "( trap 'print sx $?' EXIT; exit 3 )\n"
       "print r $?",
       "sx 3\n"
       "hx 0\n"
       "h2 3\n"
       "r 6\n"
       "hx 0\n"
       "h2 0\n", 6, All},
      {"h1() { print h1 $?; kill -HUP $$; print on }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "exit 3",
       "h1 3\n"
       "h2 3\n", 1, All},
      {"h1() { print h1 $?; kill -TERM $$; print on }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "trap 'print T; exit 9' TERM\n"
       "exit 3",
       "h1 3\n"
       "T\n"
       "on\n"
       "h2 3\n", 9, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { kill -HUP $$; print no }; g() { f }\n"
       "g",
       "z0 1\n"
       "h1 1\n"
       "h2 1\n", 5, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { : ${x?a}; print no }; g() { f }\n"
       "g",
       "z0 1\n"
       "h1 1\n"
       "h2 1\n", 5, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// An `exit` in a TRAPxxx function past an `eval`, `.` or `(( ))`: the
// functions around run their EXIT traps with the status that ended with.
TEST(LeavingM20ff, ExitInATrapFunction) {
  const Case cases[] = {
      {"trap 'exit 3' USR1\n"
       "f() { trap 'print fx' EXIT; kill -USR1 $$; print no }\n"
       "f",
       "fx\n", 3, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { :; kill -USR1 $$; print on }\n"
       "f\n"
       "print after",
       "", 9, All},
      {"TRAPUSR1() { trap 'print self $?' EXIT; exit 9 }\n"
       "f() { :; kill -USR1 $$; print on }\n"
       "f\n"
       "print after",
       "", 9, All},
      {"TRAPUSR1() { exit 4 }; print 'kill -USR1 $$' >src\n"
       "f() { trap 'print fx $?' EXIT; . ./src; print no }; g() { trap 'print gx $?' "
       "EXIT; f }; g",
       "fx 126\n"
       "gx 126\n", 4, All},
      {"TRAPUSR1() { exit 4 }\n"
       "f() { trap 'print fx $?' EXIT; eval 'kill -USR1 $$'; print no }; g() { trap "
       "'print gx $?' EXIT; f }; g",
       "fx 1\n"
       "gx 1\n", 4, All},
      {"h() { TRAPEXIT() { print hx; return 4 }; exit 3 }\n"
       "f() { trap 'print fx $?' EXIT; eval h; print no }; f",
       "hx\n"
       "fx 4\n", 3, All},
      {"h() { TRAPEXIT() { print hx; return 4 }; exit 3 }; print 'h' >src\n"
       "f() { trap 'print fx $?' EXIT; . ./src; print no }; f",
       "hx\n"
       "fx 126\n", 3, All},
      {"TRAPUSR1() { exit 4 }; m() { kill -USR1 $$; true }; functions -M m 0 0\n"
       "f() { trap 'print fx $?' EXIT; (( m() )); print no }; f",
       "fx 2\n", 4, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A TRAPEXIT that ends with `return N` ends the line, with N.
TEST(LeavingM20ff, TrapExitFunctionThatReturns) {
  const Case cases[] = {
      {"zshexit() { print zx $? }\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "g() { f; print g }\n"
       "g\n"
       "print after $?",
       "ftx\n"
       "zx 4\n", 4, All},
      {"f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "g() { { f; print n1 } always { print al $TRY_BLOCK_ERROR $?; TRY_BLOCK_ERROR=0 }; "
       "print n2 $? }\n"
       "g\n"
       "print after $?",
       "ftx\n"
       "al 1 4\n"
       "after 4\n", 0, All},
      {"f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "( f; print no )\n"
       "print after $?\n"
       "x=$(f; print no)\n"
       "print after $? $x\n"
       "f | cat\n"
       "print after $pipestatus",
       "ftx\n"
       "after 4\n"
       "after 4 ftx\n"
       "ftx\n"
       "after 4 0\n", 0, All},
      {"print 'f; print no' >src\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       ". ./src\n"
       "print after $?",
       "ftx\n"
       "after 126\n", 0, All},
      {"f() { TRAPEXIT() { print ftx; return 0 }; false }\n"
       "f\n"
       "print after $?",
       "ftx\n"
       "after 1\n", 0, All},
      {"f() { trap 'print ftx; return 4' EXIT; : }\n"
       "g() { f; print g $? }\n"
       "g\n"
       "print after $?",
       "ftx\n"
       "after 4\n", 0, All},
      {"zshexit() { print zx $? }\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "g() { eval 'f; print no'; print g $? }\n"
       "g\n"
       "print after $?",
       "ftx\n"
       "after 4\n"
       "zx 0\n", 0, All},
      {"f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "h() { f; print no }\n"
       "eval 'h; print no' || print or $?\n"
       "print after $?",
       "ftx\n"
       "or 4\n"
       "after 0\n", 0, All},
      {"zshexit() { print zx $? }\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "trap 'f; print no' EXIT\n"
       "exit 2",
       "no\n"
       "zx 2\n", 2, All},
      {"zshexit() { print zx $? }\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "g() { f; print no }\n"
       "g",
       "ftx\n"
       "zx 4\n", 4, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A hangup while a pipeline runs: the shell leaves at once.
TEST(LeavingM20ff, HangupDuringAPipeline) {
  const Case cases[] = {
      {"trap 'print ex; [[ -e late ]] && print late' EXIT\n"
       "zshexit() { print zx $? }\n"
       "f() { kill -HUP $$; sleep .4; : >late }\n"
       "f | cat\n"
       "print no",
       "ex\n"
       "zx 1\n", 1, All},
      {"trap 'print ex' EXIT\n"
       "f() { kill -HUP $$; sleep .4; : >late }\n"
       "g() { trap 'print gx; [[ -e late ]] && print late' EXIT; f | cat; print no }\n"
       "g",
       "gx\n", 1, All},
      {"f() { kill -TERM $$; sleep .5; print f }\n"
       "trap 'print T' TERM\n"
       "f | cat\n"
       "print on $?",
       "f\n"
       "T\n"
       "on 0\n", 0, All},
      {"f() { kill -HUP $$; sleep .5; print f }\n"
       "trap 'print H' HUP\n"
       "f | cat\n"
       "print on $?",
       "f\n"
       "H\n"
       "on 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

TEST(LeavingM20ff, CleanupTrapsRunOnce) {
  const Case cases[] = {
      {"trap 'print -n x >>cnt; cat cnt; print' EXIT\n"
       "trap 'print -n y >>cnt; exit' INT TERM HUP\n"
       "kill -TERM $$",
       "yx\n", 0, All},
      {"trap 'exit' EXIT\n"
       "false",
       "", 1, All},
      {"cleanup() { rc=$?; trap - EXIT; print c $rc; exit $rc }\n"
       "trap cleanup EXIT INT TERM\n"
       "kill -INT $$",
       "c 0\n"
       "c 0\n", 0, All},
      {"cleanup() { rc=$?; trap - EXIT; print c $rc; exit $rc }\n"
       "trap cleanup EXIT INT TERM\n"
       "exit 4",
       "c 4\n", 4, All},
      {"TRAPUSR1() { : ${u?m}; }; f() { trap \"print fexit\" EXIT; kill -USR1 $$; print "
       "after; }; f\n"
       "print no",
       "fexit\n", 1, All},
      {"zshexit() { print zx $? }; trap 'print ex $?' EXIT\n"
       "TRAPUSR1() { : ${u?m}; }; f() { trap \"print fexit\" EXIT; kill -USR1 $$; print "
       "after; }; g() { f; print no }; g",
       "fexit\n"
       "zx 1\n", 1, All},
      {"zshexit() { print zx $? }; trap 'print ex $?' EXIT\n"
       "trap ': ${u?m}' USR1; f() { trap \"print fexit\" EXIT; kill -USR1 $$; print after; "
       "}; f",
       "fexit\n"
       "zx 1\n", 1, All},
      {"zshexit() { print zx $? }\n"
       "TRAPUSR1() { kill -HUP $$; print t }; f() { trap \"print fexit\" EXIT; kill -USR1 "
       "$$; print after; }; f\n"
       "print no",
       "fexit\n"
       "zx 1\n", 1, All},
      {"print '( trap \"print sx; return 5\" EXIT; exit 3 ); print r $?; ( trap \"( return 5 "
       "); print s \\$?\" EXIT; exit 3 ); print r $?' >src\n"
       ". ./src",
       "sx\n"
       "r 3\n"
       "s 0\n"
       "r 3\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A TRAPxxx function that ERR_RETURN ended, or a `return` in a function or
// file it called, is not one that did `return N`: the caller goes on.
TEST(LeavingM20ff, OnlyAReturnOfItsOwnForcesATrap) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "trap 'print cleaned' EXIT\n"
       "f() { TRAPEXIT() { print T; [[ -e nosuch ]] }; true }\n"
       "f\n"
       "print after $?",
       "T\n"
       "after 0\n"
       "cleaned\n", 0, All},
      {"setopt errreturn\n"
       "trap 'print cleaned' EXIT\n"
       "f() { TRAPEXIT() { print T; [[ -e nosuch ]] }; true }\n"
       "f || print or\n"
       "print after $?",
       "T\n"
       "after 0\n"
       "cleaned\n", 0, All},
      {"setopt errreturn\n"
       "trap 'print cleaned' EXIT\n"
       "f() { TRAPEXIT() { print T; [[ -e nosuch ]] }; true }\n"
       "g() { f; print g $? }\n"
       "g\n"
       "print after $?",
       "T\n"
       "g 0\n"
       "after 0\n"
       "cleaned\n", 0, All},
      {"( setopt errreturn; trap 'print cleaned; rm -f ab' EXIT\n"
       "f() { TRAPEXIT() { print T; [[ -e nosuch ]] }; true }; f; print in $? )\n"
       "print r $? a*",
       "T\n"
       "in 0\n"
       "cleaned\n"
       "r 0 ac\n", 0, All},
      {"print 'return 3' >sr\n"
       "f() { TRAPEXIT() { . ./sr || :; [[ -e no ]] }; : }\n"
       "setopt errreturn\n"
       "g() { f; print g $? }; g; print a $?",
       "g 0\n"
       "a 0\n", 0, All},
      {"print 'return 3' >sr\n"
       "f() { trap '. ./sr; print t2' EXIT; : }\n"
       "g() { f; print g $? }; g",
       "t2\n"
       "g 0\n", 0, All},
      {"trap 'false; print no' USR1\n"
       "f() { setopt localoptions errreturn; kill -USR1 $$; print b }\n"
       "f; print a $?",
       "b\n"
       "a 0\n", 0, All},
      {"TRAPUSR1() { false; print no }\n"
       "trap 'print ex' EXIT\n"
       "f() { setopt localoptions errreturn; kill -USR1 $$; print b }\n"
       "f; print a $?",
       "b\n"
       "a 0\n"
       "ex\n", 0, All},
      {"TRAPTERM() { setopt localoptions errreturn; rm nosuch 2>/dev/null; print no }\n"
       "trap 'print ex' EXIT\n"
       "kill -TERM $$; print b $?",
       "b 0\n"
       "ex\n", 0, All},
      {"TRAPINT() { setopt localoptions errreturn; false; print no }\n"
       "trap 'print ex' EXIT\n"
       "kill -INT $$; print b $?",
       "b 0\n"
       "ex\n", 0, All},
      {"h() { return 3 }\n"
       "trap 'h || :; false; print no' USR1\n"
       "f() { setopt localoptions errreturn; kill -USR1 $$; print b }\n"
       "f; print a $?",
       "b\n"
       "a 0\n", 0, All},
      {"trap 'return 5' USR2\n"
       "TRAPUSR1() { kill -USR2 $$; print no }\n"
       "f() { kill -USR1 $$; print b $? }\n"
       "f; print a $?",
       "b 0\n"
       "a 0\n", 0, All},
      {"f() { TRAPEXIT() { { return 5 } always { h } }; : }\n"
       "h() { return 0 }\n"
       "g() { f; print no }; g; print a $?",
       "", 5, All},
      {"trap ':' USR1\n"
       "TRAPEXIT() { { return 5 } always { kill -USR1 $$ } }\n"
       "true",
       "", 0, File | Input},
      {"trap ':' USR1\n"
       "TRAPEXIT() { { return 5 } always { kill -USR1 $$ } }\n"
       "true",
       "", 5, String},
      {"f() { trap 'false; print no' EXIT; : }\n"
       "g() { setopt localoptions errreturn; f; print go $? }; g; print a $?",
       "go 0\n"
       "a 0\n", 0, All},
      {"f() { trap 'return 5' EXIT; : }\n"
       "g() { f; print no }; g; print a $?",
       "a 5\n", 0, All},
      {"setopt errreturn\n"
       "trap 'print T; false; print no' EXIT\n"
       "f() { return 0 }; f",
       "T\n", 0, File | Input},
      {"setopt errreturn\n"
       "trap 'print T; false; print no' EXIT\n"
       "f() { return 0 }; f",
       "T\n", 1, String},
      {"setopt errreturn\n"
       "cleanup() { rm -f ab; return 1 }\n"
       "TRAPINT() { { print T; return 130 } always { cleanup } }\n"
       "f() { kill -INT $$; print goes on }\n"
       "f\n"
       "print after $?",
       "T\n", 130, All},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "trap '{ return 3 } always { h }' USR1\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "after 0\n", 0, All},
      {"h() { return 7 }\n"
       "trap '{ return 3 } always { h }' USR1\n"
       "f() { setopt localoptions errreturn; kill -USR1 $$; print goes on }\n"
       "g() { f; print g $? }\n"
       "g\n"
       "print after $?",
       "g 0\n"
       "after 0\n", 0, All},
      {"setopt errreturn\n"
       "print 'return 7' >sr\n"
       "TRAPUSR1() { { return 3 } always { . ./sr; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"setopt errreturn\n"
       "print 'return 7' >sr\n"
       "TRAPUSR1() { { return 3 } always { . ./sr; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"setopt errreturn\n"
       "TRAPUSR1() { { return 3 } always { eval 'false'; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"setopt errreturn\n"
       "TRAPUSR1() { { return 3 } always { eval 'false'; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"setopt errreturn\n"
       "TRAPUSR1() { { return 3 } always { () { return 7 }; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"setopt errreturn\n"
       "TRAPUSR1() { { return 3 } always { () { return 7 }; print no } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"TRAPUSR1() { { return 3 } always { () { trap 'return 7' EXIT; : }; print yes } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "yes\n", 1, File | Input},
      {"TRAPUSR1() { { return 3 } always { () { trap 'return 7' EXIT; : }; print yes } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "yes\n", 0, String},
      {"TRAPUSR1() { { return 3 } always { return 5 } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"TRAPUSR1() { { return 3 } always { return 5 } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"TRAPUSR1() { { return 3 } always { return 0 } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"TRAPUSR1() { { return 3 } always { return 0 } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"trap 'return 7' USR2\n"
       "TRAPUSR1() { { return 3 } always { kill -USR2 $$; print yes } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"trap 'return 7' USR2\n"
       "TRAPUSR1() { { return 3 } always { kill -USR2 $$; print yes } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"h() { return 7 }\n"
       "TRAPUSR1() { trap 'h' EXIT; return 3 }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 1, File | Input},
      {"h() { return 7 }\n"
       "TRAPUSR1() { trap 'h' EXIT; return 3 }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "", 0, String},
      {"setopt errreturn posixtraps\n"
       "h() { return 7 }\n"
       "TRAPUSR1() { { false; return } always { h } }\n"
       "f() { kill -USR1 $$; print goes on }\n"
       "f\n"
       "print after $?",
       "goes on\n"
       "after 0\n", 0, All},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "TRAPZERR() { { return 3 } always { h } }\n"
       "f() { false; print goes on }\n"
       "f\n"
       "print after $?",
       "", 3, All},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "TRAPEXIT() { print ex; { return 3 } always { h } }\n"
       "true",
       "ex\n", 0, File | Input},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "TRAPEXIT() { print ex; { return 3 } always { h } }\n"
       "true",
       "ex\n", 3, String},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "f() { TRAPEXIT() { { return 3 } always { h } }; : }\n"
       "f\n"
       "print after $?",
       "", 3, All},
      {"setopt errreturn\n"
       "h() { return 7 }\n"
       "f() { trap '{ return 3 } always { h }' EXIT; : }\n"
       "f\n"
       "print after $?",
       "", 3, All},
      {"trap 'print ex $?' EXIT\n"
       "h() { return 7 }\n"
       "setopt errreturn\n"
       "trap '{ exit 4 } always { h }' INT\n"
       "f() { trap 'print ft $?' EXIT; kill -INT $$; print on }\n"
       "f\n"
       "print after $?",
       "ft 0\n"
       "ex 4\n", 4, All},
      {"trap 'print ex $?' EXIT\n"
       "h() { return 7 }\n"
       "setopt errreturn\n"
       "f() { TRAPEXIT() { { exit 4 } always { h } }; : }\n"
       "f\n"
       "print after $?",
       "ex 4\n", 4, All},
      {"h() { return 7 }\n"
       "setopt errreturn\n"
       "trap 'print ex $?; { exit 4 } always { h }; print no' EXIT\n"
       "exit 2",
       "ex 2\n", 4, All},
      {"h() { return 7 }\n"
       "setopt errreturn\n"
       "f() { TRAPEXIT() { { exit 4 } always { h } }; : }\n"
       "( trap 'print sx $?' EXIT; f; print in ) || print r $?",
       "sx 4\n"
       "r 4\n", 0, All},
      {"TRAPUSR1() { return -1 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "f && print and\n"
       "print after $?",
       "", 1, All},
      {"TRAPUSR1() { return 2 }\n"
       "kill -USR1 $$ && print and\n"
       "print after $?",
       "", 1, File | Input},
      {"TRAPUSR1() { return 2 }\n"
       "kill -USR1 $$ && print and\n"
       "print after $?",
       "", 0, String},
      {"TRAPUSR1() { return 2 }\n"
       "f() { kill -USR1 $$ && print and && print and2; print no }\n"
       "f || print or\n"
       "print after $?",
       "", 1, File | Input},
      {"TRAPUSR1() { return 2 }\n"
       "f() { kill -USR1 $$ && print and && print and2; print no }\n"
       "f || print or\n"
       "print after $?",
       "", 0, String},
      {"setopt posixtraps\n"
       "TRAPUSR1() { print T; false; return }\n"
       "f() { kill -USR1 $$; print b }\n"
       "f\n"
       "print after $?",
       "T\n"
       "b\n"
       "after 0\n", 0, All},
      {"setopt posixtraps\n"
       "TRAPUSR1() { print T; return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "f\n"
       "print after $?",
       "T\n", 1, File | Input},
      {"setopt posixtraps\n"
       "TRAPUSR1() { print T; return 3 }\n"
       "f() { kill -USR1 $$; print b }\n"
       "f\n"
       "print after $?",
       "T\n", 0, String},
      {"setopt posixtraps\n"
       "trap 'print T; false; return' EXIT\n"
       "(exit 5)",
       "T\n", 1, All},
      {"setopt posixtraps\n"
       "TRAPEXIT() { print T; false; return }\n"
       "(exit 5)",
       "T\n", 5, All},
      {"TRAPEXIT() { print T; false; return }\n"
       "(exit 5)",
       "T\n", 5, File | Input},
      {"TRAPEXIT() { print T; false; return }\n"
       "(exit 5)",
       "T\n", 1, String},
  };
  for (const auto& c : cases) expect_case(c);
}

// What a function's EXIT trap ran doesn't hide the function's own failure
// from ERR_RETURN and ERR_EXIT (zsh's execsave keeps this_noerrexit).
TEST(LeavingM20ff, ErrReturnGoesOnPastAnExitTrap) {
  const Case cases[] = {
      {"setopt errreturn\n"
       "trap 'print ex' EXIT\n"
       "f() { trap 'print t $?; false; print no' EXIT; return 7 }\n"
       "f\n"
       "print end $?",
       "t 7\n", 1, All},
      {"setopt errreturn\n"
       "trap 'print ex' EXIT\n"
       "f() { trap 'print t $?; x=$(exit 6)' EXIT; false }\n"
       "f\n"
       "print end $?",
       "t 1\n", 6, All},
      {"setopt errreturn\n"
       "trap 'print ex' EXIT\n"
       "f() { TRAPEXIT() { print t $?; false; print no }; false }\n"
       "f\n"
       "print end $?",
       "t 1\n"
       "ex\n", 1, All},
      {"trap 'print ex' EXIT\n"
       "f() { trap 'print t $?; false' EXIT; false }\n"
       "g() { setopt localoptions errreturn; f; print g $? }\n"
       "g\n"
       "print end $?",
       "t 1\n"
       "end 1\n"
       "ex\n", 0, All},
      {"setopt errreturn\n"
       "TRAPZERR() { print Z $? }\n"
       "f() { trap 'print t $?; false' EXIT; false }\n"
       "f\n"
       "print end $?",
       "Z 1\n"
       "t 1\n", 1, All},
      {"setopt errexit\n"
       "trap 'print ex $?' EXIT\n"
       "f() { trap 'print t $?; false' EXIT; return 3 }\n"
       "f\n"
       "print end $?",
       "t 3\n", 1, All},
      {"f1() { trap 'print t $?; { x=$(exit 6) }' EXIT; nosuchcmd & wait $! }\n"
       "setopt errreturn\n"
       "f1\n"
       "print end $?",
       "t 127\n", 6, All},
      {"f1() { trap 'print t $?; x=$(exit 6)' EXIT; (exit 9) }\n"
       "setopt errreturn\n"
       "f1\n"
       "print end $?",
       "t 9\n", 6, All},
      {"f1() { trap 'print t $?; { false }' EXIT; false }\n"
       "setopt errreturn\n"
       "f1\n"
       "print end $?",
       "t 1\n", 1, All},
      {"f1() { trap 'print t $?; { false }' EXIT; return 9 }\n"
       "setopt errreturn\n"
       "f1\n"
       "print end $?",
       "t 9\n", 1, All},
      {"f1() { trap 'print t $?; { false }' EXIT; true }\n"
       "setopt errreturn\n"
       "f1\n"
       "print end $?",
       "t 0\n", 1, All},
      {"f1() { trap 'print t $?; { x=$(exit 6) }' EXIT; false & wait $! }\n"
       "setopt errexit\n"
       "f1\n"
       "print end $?",
       "t 1\n", 6, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Under errflag ZERR isn't run, nor then by the `eval` or `.` around.
TEST(LeavingM20ff, NoZerrForAFailureUnderAnError) {
  const Case cases[] = {
      {"eval 'trap \"print Z\" ZERR; f() { TRAPEXIT() { return 2 }; : }; f; print no'",
       "", 2, All},
      {"TRAPZERR() { print Z $? }\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval 'f || print or'; print ev $?\n"
       "eval 'f && print or'; print ev $?",
       "Z 2\n", 2, File | Input},
      {"TRAPZERR() { print Z $? }\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval 'f || print or'; print ev $?\n"
       "eval 'f && print or'; print ev $?",
       "", 2, String},
      {"trap 'print Z $?' ZERR\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval f\n"
       "print after $?",
       "after 2\n", 0, File | Input},
      {"trap 'print Z $?' ZERR\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval f\n"
       "print after $?",
       "", 2, String},
      {"trap 'print Z $?' ZERR\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "print f >src\n"
       ". ./src\n"
       "print after $?",
       "after 126\n", 0, All},
      {"trap 'print Z $?' ZERR\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "g() { eval f; print no }\n"
       "h() { g; print hh $? }\n"
       "h\n"
       "print after $?",
       "hh 2\n"
       "after 0\n", 0, All},
      {"trap 'print Z $?' ZERR\n"
       "TRAPUSR1() { return 2 }\n"
       "eval 'kill -USR1 $$; print no'\n"
       "print after $?",
       "after 1\n", 0, File | Input},
      {"trap 'print Z $?' ZERR\n"
       "TRAPUSR1() { return 2 }\n"
       "eval 'kill -USR1 $$; print no'\n"
       "print after $?",
       "", 1, String},
      {"trap 'print Z $?' ZERR\n"
       "TRAPUSR1() { return 2 }\n"
       "print 'kill -USR1 $$; print no' >src\n"
       ". ./src\n"
       "print after $?",
       "after 126\n", 0, All},
      {"TRAPZERR() { exit 4 }\n"
       "trap 'print ex $?' EXIT\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval f\n"
       "print after $?",
       "after 2\n"
       "ex 0\n", 0, File | Input},
      {"TRAPZERR() { exit 4 }\n"
       "trap 'print ex $?' EXIT\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval f\n"
       "print after $?",
       "ex 2\n", 2, String},
      {"set -e\n"
       "trap 'print ex $?' EXIT\n"
       "trap 'print Z $?' ZERR\n"
       "f() { TRAPEXIT() { return 2 }; : }\n"
       "eval f\n"
       "print after $?",
       "", 2, All},
      {"trap 'print Z $?' ZERR\n"
       "eval 'print $((1/0)); print x'\n"
       "print after $?",
       "after 1\n", 0, All},
      {"trap 'print Z $?' ZERR\n"
       "print 'print $((1/0))' >src\n"
       ". ./src\n"
       "print after $?",
       "after 126\n", 0, All},
      {"trap 'print Z $?' ZERR\n"
       "g() { eval 'print $((1/0))'; print in $? }\n"
       "g\n"
       "print after $?",
       "in 1\n"
       "after 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// Once the shell is leaving, an `exit` in a qualifier only gives the status
// and the command still runs.
TEST(WordsM20ff, ExitInAQualifierOnceLeaving) {
  const Case cases[] = {
      {"trap '/bin/echo ab(e:\"exit 4\":); print st $?' EXIT\n"
       "exit 1",
       "ab\n"
       "st 0\n", 1, All},
      {"trap '/bin/echo ab(e:\"return 4\":); print st $?' EXIT\n"
       "exit 1",
       "ab\n"
       "st 0\n", 1, All},
      {"trap '/bin/echo ab(e:\"exit 4\":) $((1+1)) a*; print st $?; ( false ); print $?' EXIT\n"
       "exit 1",
       "ab 2 ab ac\n"
       "st 0\n"
       "0\n", 1, All},
      {"zshexit() { /bin/echo ab(e:\"exit 4\":); print st $?; print ab(e:\"exit 5\":); print "
       "st $? }\n"
       "exit 1",
       "ab\n"
       "st 0\n"
       "ab\n", 5, All},
      {"g() { { exit 3 } always { print ab(e:\"exit 4\":); print st $? } }\n"
       "g",
       "ab\n", 4, All},
      {"trap '/bin/echo ab(e|\": ${u?m}\"|); print st $?' EXIT\n"
       "exit 1",
       "", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `builtin command cmd` forks for an external command as `command cmd`.
TEST(WordsM20ff, BuiltinCommandForks) {
  const Case cases[] = {
      {"builtin command /bin/echo a*(e:'x=5':)\n"
       "print \"<$x>\"",
       "ab ac\n"
       "<>\n", 0, All},
      {"builtin command -p echo a*(e:'x=5':)\n"
       "print \"<$x>\"",
       "ab ac\n"
       "<>\n", 0, All},
      {"builtin command print a*(e:'x=5':)\n"
       "print \"<$x>\"",
       "<>\n", 0, All},
      {"builtin command -v echo a*(e:'x=5':)\n"
       "print \"<$x>\"",
       "echo\n"
       "<5>\n", 0, All},
      // (Linux has no /usr/bin/command.)
      {"print '#!/bin/sh\\ncommand \"$@\"' >command; chmod +x command; PATH+=:.\n"
       "builtin command command /bin/echo a*(e:'x=5':)\n"
       "print \"<$x>\"",
       "ab ac\n"
       "<>\n", 0, All},
      {"builtin command /bin/echo a >${u?x}\n"
       "print after $?",
       "after 1\n", 0, All},
      {"builtin command nosuchcmd a*(e:'x=5':)\n"
       "print \"<$x>\" $?",
       "<> 127\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `exit` and `return` then return 0 themselves; an external command that
// ends a subshell in a TRAPEXIT function doesn't take its place.
TEST(LeavingM20ff, ExitOnceLeavingReturns0) {
  const Case cases[] = {
      {"trap '{ return 3 } always { print $? }' EXIT",
       "0\n", 3, File | Input},
      {"trap '{ return 3 } always { print $? }' EXIT",
       "", 3, String},
      {"trap 'false; { return 3 } always { print $? }; print x' EXIT\n"
       "exit 7",
       "0\n", 3, All},
      {"trap 'false; { exit 3 } always { print $? }; print x' EXIT\n"
       "exit 7",
       "0\n", 3, All},
      {"trap '{ return 3 && print and || print or } always { print $? }' EXIT\n"
       "exit 7",
       "0\n", 3, All},
      {"trap 'return 3 || print or; print x' EXIT\n"
       "exit 7",
       "", 3, All},
      {"trap '( /usr/bin/false ); print $?; ( :; /usr/bin/false ); print $?; "
       "x=$(/usr/bin/false); print $?; /usr/bin/false | /usr/bin/false; print "
       "$pipestatus; (exec /usr/bin/false); print $?; /usr/bin/false & wait $!; print $?' "
       "EXIT\n"
       "exit 2",
       "1\n"
       "1\n"
       "1\n"
       "1 1\n"
       "1\n"
       "1\n", 2, All},
      {"TRAPEXIT() { ( /usr/bin/false ); print $?; ( :; /usr/bin/false ); print $?; "
       "x=$(/usr/bin/false); print $?; /usr/bin/false | /usr/bin/false; print "
       "$pipestatus; (exec /usr/bin/false); print $?; /usr/bin/false & wait $!; print $? }\n"
       "exit 2",
       "0\n"
       "0\n"
       "0\n"
       "1 1\n"
       "1\n"
       "1\n", 2, All},
      {"zshexit() { ( /usr/bin/false ); print $?; ( :; /usr/bin/false ); print $?; "
       "x=$(/usr/bin/false); print $?; /usr/bin/false | /usr/bin/false; print "
       "$pipestatus; (exec /usr/bin/false); print $?; /usr/bin/false & wait $!; print $? }\n"
       "exit 2",
       "1\n"
       "1\n"
       "1\n"
       "1 1\n"
       "1\n"
       "1\n", 2, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// `${x?}` in a subshell is _exit, also once that subshell is leaving: no
// `always` block runs.
TEST(LeavingM20ff, HardErrorInASubshellIsExitAtOnce) {
  const Case cases[] = {
      {"( trap 'print ex; { : ${u?m} } always { print alw $? }' EXIT; true )\n"
       "print r $?",
       "ex\n"
       "r 1\n", 0, All},
      {"( TRAPEXIT() { print ex; { : ${u?m} } always { print alw $? } }; true )\n"
       "print r $?",
       "ex\n"
       "r 1\n", 0, All},
      {"( trap 'print ex; { : ${u?m} } always { print alw $? }' EXIT; exit 3 )\n"
       "print r $?",
       "ex\n"
       "r 1\n", 0, All},
      {"zshexit() { print zx $?; { : ${u?m} } always { print alw $? } }\n"
       "( true )\n"
       "print r $?",
       "r 0\n"
       "zx 0\n"
       "alw 1\n", 1, All},
      {"zshexit() { print zx $?; { : ${u?m} } always { print alw $? } }\n"
       "( exit 3 )\n"
       "print r $?",
       "zx 3\n"
       "r 1\n"
       "zx 0\n"
       "alw 1\n", 1, All},
      {"zshexit() { print zx $?; { : ${u?m} } always { print alw $? } }\n"
       "x=$(true); print $? $x",
       "0\n"
       "zx 0\n"
       "alw 1\n", 1, All},
      {"( trap 'print ex; { return 3 } always { print alw $? }' EXIT; true )\n"
       "print r $?",
       "ex\n"
       "r 3\n", 0, All},
      {"zshexit() { print zx $?; { : ${u?m} } always { print alw $? } }\n"
       "exit 3",
       "zx 3\n"
       "alw 1\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own values, not zsh's: after an `exit` in a TRAPxxx function the
// functions it interrupted run their EXIT traps, innermost first, then the
// shell, once each, as they do for `trap 'exit 130' INT`.  zsh's errflag
// drops theirs.
TEST(LeavingM20ff, ExitInATrapFunctionKeepsTheExitTraps) {
  const Case cases[] = {
      {"zshexit() { print zx $? }\n"
       "TRAPUSR1() { exit 3 }\n"
       "f() { trap 'print fx' EXIT; kill -USR1 $$; print no }\n"
       "g() { trap 'print gx' EXIT; f; print no2 }\n"
       "trap 'print ex $?' EXIT\n"
       "g",
       "fx\n"
       "gx\n"
       "ex 3\n"
       "zx 3\n", 3, All},
      {"TRAPUSR1() { exit 3 }\n"
       "f() { trap 'print fx' EXIT; { kill -USR1 $$; print no } always { print al "
       "$TRY_BLOCK_ERROR }; print no }\n"
       "g() { trap 'print gx' EXIT; f; print no2 }\n"
       "g",
       "al 1\n"
       "fx\n"
       "gx\n", 3, All},
      {"TRAPUSR1() { exit 3 }\n"
       "f() { trap 'print fx' EXIT; { kill -USR1 $$; print no } always { "
       "TRY_BLOCK_ERROR=0 }; print no }\n"
       "g() { trap 'print gx' EXIT; f; print no2 }\n"
       "g",
       "fx\n"
       "gx\n", 3, All},
      {"TRAPZERR() { print Z; exit 3 }\n"
       "f() { trap 'print fx' EXIT; false; print no }\n"
       "trap 'print ex $?' EXIT\n"
       "f",
       "Z\n"
       "fx\n"
       "ex 3\n", 3, All},
      {"TRAPINT() { print I; exit 130 }\n"
       "f() { trap 'print fx; rm -f tmpf' EXIT; : >tmpf; kill -INT $$; print no }\n"
       "trap 'print ex $?; ls' EXIT\n"
       "f",
       "I\n"
       "fx\n"
       "ex 130\n"
       "ab\n"
       "ac\n", 130, All},
      {"trap ':' USR2; TRAPUSR1() { kill -USR2 $$; exit 5 }\n"
       "f() { trap 'print fx' EXIT; kill -USR1 $$; print no }; g() { trap 'print gx' "
       "EXIT; f }; g",
       "fx\n"
       "gx\n", 5, All},
      {"trap 'print ex $?' EXIT\n"
       "h() { return 7 }\n"
       "setopt errreturn\n"
       "TRAPINT() { { exit 4 } always { h } }\n"
       "f() { trap 'print ft $?' EXIT; kill -INT $$; print on }\n"
       "f\n"
       "print after $?",
       "ft 0\n"
       "ex 4\n", 4, All},
      {"TRAPINT() { exit 130 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; kill -INT $$; print on }\n"
       "f\n"
       "print after",
       "ft 0\n", 130, All},
      {"TRAPINT() { exit 130 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; kill -INT $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 130\n", 130, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { TRAPEXIT() { print ft $?; rm -f ab }; kill -USR1 $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPZERR() { exit 9 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; false; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPDEBUG() { [[ $n = 1 ]] && { n=2; exit 9 } }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; n=1; :; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPTERM() { exit 143 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; kill -TERM $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 143\n", 143, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { trap 'print ft $?; exit 7' EXIT; kill -USR1 $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 7\n", 7, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { trap 'print ft $?; return 7' EXIT; kill -USR1 $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { c() { print c; return 2 }; trap 'print ft $?; c; print c2' EXIT; kill -USR1 "
       "$$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "c\n"
       "c2\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { trap 'print ft $?; eval \"rm -f ab\"; { : } always { print A $TRY_BLOCK_ERROR "
       "}' EXIT; kill -USR1 $$; print on }\n"
       "g() { trap 'print gt $?' EXIT; { f } always { print al $? $TRY_BLOCK_ERROR }; "
       "print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "A 0\n"
       "al 0 1\n"
       "gt 0\n", 9, All},
      {"TRAPUSR1() { trap 'print self $?' EXIT; exit 9 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; kill -USR1 $$; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"q() { TRAPEXIT() { print Q; return 4 }; exit 9 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; q; print on }\n"
       "trap 'print outer $?' EXIT\n"
       "g() { trap 'print gt $?' EXIT; f; print ing }\n"
       "g\n"
       "print after",
       "Q\n"
       "ft 0\n"
       "gt 0\n"
       "outer 9\n", 9, All},
      {"TRAPUSR1() { exit 9 }\n"
       "f() { trap 'print ft $?; rm -f ab' EXIT; zmodload zsh/system; kill -USR1 "
       "$sysparams[pid]; print on }\n"
       "zshexit() { print zx $? }\n"
       "( trap 'print st $?' EXIT; f; print in ); print r $?\n"
       "print after",
       "ft 0\n"
       "st 9\n"
       "zx 9\n"
       "r 9\n"
       "after\n"
       "zx 0\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own values, not zsh's: a function's TRAPEXIT that does `return N`
// ends the line, but the EXIT traps of the shell or subshell and of the
// functions around it still run, where zsh's errflag drops them.
TEST(LeavingM20ff, OwnExitTrapRunsAfterATrapExitReturn) {
  const Case cases[] = {
      {"f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "g() { trap 'print gx $?' EXIT; f && print and || print or; print no }\n"
       "g\n"
       "print after $?",
       "ftx\n"
       "gx 4\n", 4, All},
      {"setopt errreturn\n"
       "trap 'print ex $?; rm -f ab' EXIT\n"
       "f() { TRAPEXIT() { return -1 }; : }\n"
       "f\n"
       "print q",
       "ex -1\n", 255, All},
      {"trap 'print cleaned $?' EXIT\n"
       "f() { TRAPEXIT() { return 4 }; : }\n"
       "f; print after",
       "cleaned 4\n", 4, All},
      {"( trap 'print cleaned $?' EXIT; f() { TRAPEXIT() { return 4 }; : }; f; print "
       "after ); print r $?",
       "cleaned 4\n"
       "r 4\n", 0, All},
      {"x=$( trap 'print cleaned $?' EXIT; f() { TRAPEXIT() { return 4 }; : }; f; print "
       "after ); print r $? $x",
       "r 4 cleaned 4\n", 0, All},
      {"{ trap 'print cleaned $?' EXIT; f() { TRAPEXIT() { return 4 }; : }; f; print "
       "after } | cat; print $pipestatus",
       "cleaned 4\n"
       "4 0\n", 0, All},
      {"{ trap 'print cleaned $?' EXIT; f() { TRAPEXIT() { return 4 }; : }; f; print "
       "after } & wait $!; print $?",
       "cleaned 4\n"
       "4\n", 0, All},
      {"TRAPEXIT() { print cleaned $? }\n"
       "f() { TRAPEXIT() { return 4 }; : }\n"
       "f; print after",
       "cleaned 4\n", 4, All},
      {"trap 'print cleaned $?' EXIT\n"
       "f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx' EXIT; f; print no }; g; print after",
       "gx\n"
       "cleaned 4\n", 4, All},
      {"trap 'print cleaned $?' EXIT\n"
       "f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx $?; true' EXIT; f; print no }; g; print after",
       "gx 4\n"
       "cleaned 4\n", 4, All},
      {"f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { TRAPEXIT() { print gx $? }; f; print no }\n"
       "h() { trap 'print hx $?' EXIT; g; print no }; h; print after",
       "gx 4\n"
       "hx 4\n", 4, All},
      {"f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx $?; exit 7' EXIT; f; print no }\n"
       "trap 'print ex $?' EXIT\n"
       "g; print after",
       "gx 4\n"
       "ex 7\n", 7, All},
      {"f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx $?; : ${u?m}' EXIT; f; print no }\n"
       "trap 'print ex $?' EXIT\n"
       "g; print after",
       "gx 4\n"
       "ex 1\n", 1, All},
      {"f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx $?; return 0' EXIT; f; print no }\n"
       "g || print or; print after",
       "gx 4\n", 0, All},
      {"f() { TRAPEXIT() { return 4 }; : }\n"
       "g() { trap 'print gx $?' EXIT; { f; print no } always { print alw $? } }\n"
       "eval 'g; print after'; print ev $?",
       "alw 4\n"
       "gx 4\n"
       "ev 4\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own values, not zsh's: after an `exit` in a function zsh runs just
// the first zshexit hook, and after a `return` that ended the EXIT trap (or
// a TRAPxxx's that ended the script's line) all but the first, its retflag
// being left set.  Here every hook runs, once, so no cleanup is lost.
TEST(LeavingM20ff, EveryHookRunsOnce) {
  const Case cases[] = {
      {"h1() { print h1 $? }; h2() { print h2 $? }; h3() { print h3 $? }\n"
       "zshexit() { print z0 $? }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "f() { exit 3 }\n"
       "f",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 3, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }; h3() { print h3 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "f() { exit 3 }\n"
       "f",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 5, All},
      {"h1() { print h1 $?; exit 5 }; h2() { print h2 $? }; h3() { print h3 $? }\n"
       "zshexit() { print z0 $? }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "f() { exit 3 }\n"
       "f",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 5, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { exit 3 }; g() { f }\n"
       "g",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n", 5, All},
      {"zshexit() { print z0 $?; exit 5 }; h1() { print h1 $? }\n"
       "zshexit_functions=(h1)\n"
       "trap 'print ex; k() { exit 6; print no }; k; print af $?; k; print af' EXIT\n"
       "f() { exit 3 }\n"
       "f",
       "ex\n"
       "af 0\n"
       "af\n"
       "z0 3\n"
       "h1 3\n", 5, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2)\n"
       "TRAPUSR1() { exit 3 }\n"
       "kill -USR1 $$",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n", 5, All},
      {"h1() { print h1 $?; kill -HUP $$; print on }; h2() { print h2 $? }; h3() { print "
       "h3 $? }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "f() { exit 3 }\n"
       "f",
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 1, All},
      {"h1() { print h1 $?; return 4 }; h2() { print h2 $? }; h3() { print h3 $? }\n"
       "zshexit_functions=(h1 h2 h3)\n"
       "f() { exit 3 }\n"
       "f",
       "h1 3\n"
       "h2 3\n"
       "h3 3\n", 3, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit() { print z0 $?; exit 5 }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { exit 3 }\n"
       "( f )\n"
       "print r $?",
       "z0 3\n"
       "h1 3\n"
       "h2 3\n"
       "r 5\n"
       "z0 0\n"
       "h1 0\n"
       "h2 0\n", 5, All},
      {"zshexit() { print zx $? }\n"
       "h1() { print h1 $? }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { TRAPEXIT() { print ftx; return 4 }; : }\n"
       "f\n"
       "print after $?",
       "ftx\n"
       "zx 4\n"
       "h1 4\n"
       "h2 4\n", 4, All},
      {"zshexit() { print zx $? }\n"
       "h1() { print h1 $? }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "TRAPUSR1() { return 3 }\n"
       "kill -USR1 $$\n"
       "print after $?",
       "zx 1\n"
       "h1 1\n"
       "h2 1\n", 1, File | Input},
      {"zshexit() { print zx $? }\n"
       "h1() { print h1 $? }\n"
       "h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "TRAPUSR1() { return 3 }\n"
       "kill -USR1 $$\n"
       "print after $?",
       "zx 0\n"
       "h1 0\n"
       "h2 0\n", 0, String},
      {"zshexit() { print zx $? }\n"
       "h1() { print h1 $? }\n"
       "zshexit_functions=(h1)\n"
       "TRAPZERR() { return 3 }\n"
       "false\n"
       "print after $?",
       "zx 3\n"
       "h1 3\n", 3, All},
      {"print 'exit 3' >src\n"
       "h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "trap 'print ex; { return 4 } always { print al }; print no' EXIT\n"
       ". ./src",
       "ex\n"
       "al\n"
       "h1 4\n"
       "h2 4\n", 3, All},
      {"print 'f() { exit 3 }; f' >src\n"
       "h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "trap 'print ex; { return 4 } always { print al }; print no' EXIT\n"
       ". ./src",
       "ex\n"
       "al\n"
       "h1 4\n"
       "h2 4\n", 3, All},
      {"h1() { print h1 $? }; h2() { print h2 $? }\n"
       "zshexit_functions=(h1 h2)\n"
       "f() { trap 'print fx; return 4' EXIT; kill -HUP $$; print no }\n"
       "f",
       "fx\n"
       "h1 4\n"
       "h2 4\n", 1, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// jfsh's own values, not zsh's: a subshell inside a trap that sets an EXIT
// trap of its own runs it (zsh runs it only on an `exit`, and not at all
// while the shell is leaving).
TEST(LeavingM20ff, ASubshellsOwnExitTrapInATrap) {
  const Case cases[] = {
      {"trap '( trap \"print in \\$?\" EXIT; false ); print a $?; ( trap \"print in \\$?; exit "
       "6\" EXIT; false ); print b $?; ( TRAPEXIT() { return 7 }; false ); print c $?; ( "
       "set -e; false; print no ); print d $?; ( set -e; trap \"print in \\$?\" EXIT; false; "
       "print no ); print e $?' EXIT\n"
       "exit 2",
       "in 1\n"
       "a 0\n"
       "in 1\n"
       "b 6\n"
       "c 0\n"
       "d 0\n"
       "e 0\n", 2, All},
      {"trap '( trap \"print in\" EXIT; false ); print a $?; ( trap \"print in2\" EXIT; exit "
       "3 ); print b $?; x=$(trap \"print in3\" EXIT; exit 3); print c $? $x; x=$(trap "
       "\"print in4\" EXIT; :); print d $? $x' USR1\n"
       "kill -USR1 $$",
       "in\n"
       "a 1\n"
       "in2\n"
       "b 3\n"
       "c 3 in3\n"
       "d 0 in4\n", 0, All},
      {"f() { trap '( trap \"print in\" EXIT; : ); ( trap \"print in2\" EXIT; exit 3 )' EXIT; }\n"
       "f",
       "in\n"
       "in2\n", 0, All},
  };
  for (const auto& c : cases) expect_case(c);
}

// A glob that fails in preexec ends the hook, not the command typed;
// `${x?}` there ends both.
TEST(WordsM20ff, ErrorInPreexecKeepsTheTypedCommand) {
  Rc rc("preexec() { [[ $1 = *hard* ]] && : ${nosuchvar_m20ff?no}; : zz_nosuch*; print not }\n");
  Pty sh(rc.path(), "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print t''yped");
  EXPECT_TRUE(sh.expect("typed\r\n")) << sh.out;
  EXPECT_NE(sh.out.find("no matches found: zz_nosuch*"), str::npos) << sh.out;
  sh.line("print h''ard hard");
  ASSERT_TRUE(sh.expect("nosuchvar_m20ff: no")) << sh.out;
  sh.line("print a''gain");
  EXPECT_TRUE(sh.expect("again\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("hard hard\r\nhard"), str::npos) << sh.out;
}

// Code that runs while a command's words are expanded doesn't take its
// job's text.
TEST(WordsM20ff, JobTextPastQualifierCode) {
  TempDir d;
  { s::ofstream{d.path / "ab"}; }
  Rc rc("cd " + d.path.string() + "\n");
  Pty sh(rc.path());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("/bin/sleep 3 >a[b](e:'x=1':)");
  EXPECT_TRUE(sh.key_until("\x1a", "suspended  /bin/sleep 3 > a[b](e:'x=1':)")) << sh.out;
  sh.line("kill %1; time /bin/echo hi >a[b](e:'x=1; y=2':)");
  EXPECT_TRUE(sh.expect("/bin/echo hi > a[b](e:'x=1; y=2':)  ")) << sh.out;
}

// `rm *` asks before anything is globbed: a no leaves the files, a yes
// removes them.
TEST(WordsM20ff, RmStarAsksBeforeGlobbing) {
  TempDir d;
  { s::ofstream{d.path / "a"}; }
  { s::ofstream{d.path / "b"}; }
  Rc rc("cd " + d.path.string() + "\n");
  Pty sh(rc.path(), "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  for (const char* cmd : {"rm *", "command rm -f *", "for i in 1; do rm *; done"}) {
    sh.line(cmd);
    ASSERT_TRUE(sh.expect("[yn]? ")) << sh.out;
    sh.send("n");
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    EXPECT_TRUE(sf::exists(d.path / "a") and sf::exists(d.path / "b")) << cmd;
  }
  sh.line("rm *");
  ASSERT_TRUE(sh.expect("[yn]? ")) << sh.out;
  sh.send("y");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  EXPECT_FALSE(sf::exists(d.path / "a") or sf::exists(d.path / "b"));
}
#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
