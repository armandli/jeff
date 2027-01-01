// M20 phase 20oo: pipeline stages that keep a copy of their output, redirection
// operators in [[ … ]], aliases after what closes a command, disabled aliases,
// and `command` after `exec`.  Expected values from zsh 5.9 (`zsh -f`).  Each
// script runs in the binary as a file, a -c string and standard input (a -c
// string is read before its aliases are set); the messages of a file and of
// standard input are compared too (`S` for the script's path).

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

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
  const char* err;         // as a file's; nullptr: not compared
  const char* input_err;   // as standard input's
};

str slurp(const sf::path& p) {
  s::ifstream f{p};
  return str(s::istreambuf_iterator<char>(f), {});
}

// Runs `src` in an empty directory, in a session of its own.
void expect_run(const Case& c, Form form) {
  TempDir io, dir;
  sf::path script = io.path / "s", out = io.path / "out",
           err = io.path / "err";
  { s::ofstream{script} << c.src << '\n'; }
  vec<str> args{"jfsh", "--norouter", "--no-zsh-compat-rc", "-f"};
  if (form == File)        args.push_back(script.string());
  else if (form == String) args.insert(args.end(), {"-c", c.src});
  else                     args.push_back("-s");
  vec<str>   envs{"PATH=/usr/bin:/bin", "HOME=" + dir.path.string(), "PS1=", "PS2=",
                  "PS4=+", "TERM=dumb"};
  vec<char*> argv, envp;
  for (auto& a : args) argv.push_back(a.data());
  for (auto& e : envs) envp.push_back(e.data());
  argv.push_back(nullptr);
  envp.push_back(nullptr);
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setsid();
    ::alarm(30);
    // (A script that reads what it writes ends.)
    rlimit size{1 << 20, 1 << 20};
    ::setrlimit(RLIMIT_FSIZE, &size);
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
  ::kill(-pid, SIGKILL);   // a `<(sleep 60)` of its
  const char* expected = form == File ? c.err : form == Input ? c.input_err : nullptr;
  if (not expected) return;
  str told = slurp(err);
  const str path = script.string();
  for (auto at = told.find(path); at != str::npos; at = told.find(path, at + 1))
    told.replace(at, path.size(), "S");
  EXPECT_EQ(told, expected) << "form " << form << ":\n" << c.src;
}

void expect_case(const Case& c) {
  for (Form form : {File, String, Input})
    if (c.forms & form) expect_run(c, form);
}

// A stage of a pipeline that keeps a copy of its output, a file and the pipe:
// it used to wait for the writer of both, which waits for the copy to close.
TEST(RedirectionsAliasesM20oo, StagesKeepingTheirOutput) {
  const Case cases[] = {
      {"{ exec 5>&1; print a } >o2 | cat; print r; cat o2",
       "a\n"
       "r\n"
       "a\n", 0, All,
       "",
       ""},
      {"f() { exec 5>&1; print a }\n"
       "f >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"if true; then exec 5>&1; print a; fi >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"{ exec 3>&1 4>&2; print a; print b >&2 } >>o2 2>&1 | sort; sort o2",
       "a\n"
       "b\n"
       "a\n"
       "b\n", 0, All,
       "",
       ""},
      {"{ exec {fd}>&1; print a; print b >&$fd } >o2 | cat; cat o2",
       "a\n"
       "b\n"
       "a\n"
       "b\n", 0, All,
       "",
       ""},
      {"{ exec 5<&0; cat } <<<a <<<b | cat; print r",
       "a\n"
       "b\n"
       "r\n", 0, All,
       "",
       ""},
      {"{ exec 5>&1; for i in {1..3000}; do print line $i; done } >o2 >o3 | tail -n 1\n"
       "tail -n 1 o2; cmp o2 o3",
       "line 3000\n"
       "line 3000\n", 0, All,
       "",
       ""},
      {"{ exec 5>&1; exit 3 } >o2 | cat; print $pipestatus",
       "3 0\n", 0, All,
       "",
       ""},
      {"{ exec 5>&1; exec /bin/echo a } >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"trap 'print T' EXIT; { exec 5>&1; print a } >o2 | cat; cat o2",
       "a\n"
       "a\n"
       "T\n", 0, All,
       "",
       ""},
      {"set -e; { exec 5>&1; print a; false; print b } >o2 | cat; print r; cat o2",
       "a\n"
       "r\n"
       "a\n", 0, All,
       "",
       ""},
      {"{ exec 5>&1; print a } >o2 | true; print r",
       "r\n", 0, All,
       "",
       ""},
      {"x=$({ exec 5>&1; print a } >o2 | cat); print $x; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"{ { exec 5>&1; print a } >o2 | { exec 6>&1; cat } >o3 } >o4 | cat; cat o2 o3 o4",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"repeat 3 { { exec 5>&1; print a } >>o2 | cat }; cat o2",
       "a\n"
       "a\n"
       "a\n"
       "a\n"
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"( exec 5>&1; print a ) >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"{ sleep 0.1 & print a } >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"print a | { exec 5>&1; cat } >o2; print z >&5; cat o2",
       "a\n"
       "z\n", 0, All,
       "",
       ""},
      {"coproc { exec 5>&1; print hi } >o2; read -p y; wait; print $y; cat o2",
       "hi\n"
       "hi\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// In [[ … ]] a redirection operator is a word or an operator: no file is opened,
// and the number before it is dropped.
TEST(RedirectionsAliasesM20oo, InConditions) {
  const Case cases[] = {
      {"[[ -n 2>/dev/null ]]\n"
       "print $?",
       "1\n", 0, All,
       "",
       ""},
      {"[[ a == 2>x ]]\n"
       "print $?",
       "", 1, File | String,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ -n == 2>x ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ -n >> x ]]",
       "", 1, All,
       "S:1: parse error near `>>'\n",
       "jfsh: parse error near `>>'\n"},
      {"[[ -n 2>> x ]]",
       "", 1, All,
       "S:1: parse error near `>>'\n",
       "jfsh: parse error near `>>'\n"},
      {"[[ -n 2>&1 ]]",
       "", 1, All,
       "S:1: parse error near `>&'\n",
       "jfsh: parse error near `>&'\n"},
      {"[[ a > 2>x ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ a 1>2 ]]; print $?",
       "0\n", 0, All,
       "",
       ""},
      {"[[ 1>2 ]]; print $?",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ 3 1>2 && a == b ]]; print $?",
       "1\n", 0, All,
       "",
       ""},
      {"[[ a == 1<1-5> ]]; print $?; [[ 13 == 1<1-5> ]]; print $?",
       "1\n"
       "0\n", 0, All,
       "",
       ""},
      {"[[ a == a > b ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ a b > c ]]",
       "", 1, All,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ -n a > b ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ -n &> b ]]",
       "", 1, All,
       "S:1: parse error near `&>'\n",
       "jfsh: parse error near `&>'\n"},
      {"[[ -n a 2>| b ]]",
       "", 1, All,
       "S:1: parse error near `>|'\n",
       "jfsh: parse error near `>|'\n"},
      {"[[ -n a <<< b ]]",
       "", 1, All,
       "S:1: parse error near `<<<'\n",
       "jfsh: parse error near `<<<'\n"},
      {"[[ -n 2<<< b ]]",
       "", 1, All,
       "S:1: parse error near `<<<'\n",
       "jfsh: parse error near `<<<'\n"},
      {"[[ -f a b 2>x c ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ a -nt 2>x ]]",
       "", 1, All,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ a -eq 2>x ]]",
       "", 1, All,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ a =~ 2>x ]]",
       "", 1, All,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ ! 2>x ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ ( 2>x ) ]]",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ (-n 2>x) ]]; print $?",
       "1\n", 0, All,
       "",
       ""},
      {"[[ -n 2>(print x) ]]; print $?",
       "", 1, File | Input,
       "S:1: process substitution >(print x) cannot be used here\n",
       "jfsh: process substitution >(print x) cannot be used here\n"},
      {"[[ -n 12>x ]]; print $?",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ a 12>x ]]; print $?",
       "", 1, All,
       "S:1: parse error: condition expected: a\n",
       "jfsh: parse error: condition expected: a\n"},
      {"[[ -n a 2>&- ]]",
       "", 1, All,
       "S:1: parse error near `>&'\n",
       "jfsh: parse error near `>&'\n"},
      {"[[ -n {fd}>x ]]; print $?",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"[[ 2<1-3> ]]; print $?; [[ -n 2<1-3> ]]; print $?; "
       "[[ 21 == 2<1-3> && a != 2<-> ]]; print $?",
       "0\n"
       "0\n"
       "0\n", 0, All,
       "",
       ""},
      {"alias -g NE=\"2>/dev/null\"\n"
       "[[ -f NE ]]; print $?; f() { [[ -n NE ]] }; functions f",
       "1\n"
       "f () {\n"
       "\t[[ -n > /dev/null ]]\n"
       "}\n", 0, File | Input,
       "",
       ""},
      {"alias -g NE=\"2>/dev/null\"\n"
       "[[ x == NE ]]",
       "", 1, All,
       "S:2: parse error: condition expected: x\n",
       "jfsh: parse error: condition expected: x\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Elsewhere a parse error names the operator without its descriptor; {fd}> is an
// argument of an anonymous function, and nothing under IGNORE_BRACES.
TEST(RedirectionsAliasesM20oo, NamedInParseErrors) {
  const Case cases[] = {
      {"for i in a {fd}>x; do :; done",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"for i in a 2>&1; do :; done",
       "", 1, All,
       "S:1: parse error near `>&'\n",
       "jfsh: parse error near `>&'\n"},
      {"repeat 2>x; do :; done",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"repeat 1 2>x do :; done",
       "", 1, All,
       "S:1: parse error near `do'\n",
       "jfsh: parse error near `do'\n"},
      {"{ : } 2>x 2>y a",
       "", 1, All,
       "S:1: parse error near `a'\n",
       "jfsh: parse error near `a'\n"},
      {"{ : } {fd}>x",
       "", 1, All,
       "S:1: parse error near `{'\n",
       "jfsh: parse error near `{'\n"},
      {"for i in 1; do :; done {fd}>x",
       "", 1, All,
       "S:1: parse error near `{fd}'\n",
       "jfsh: parse error near `{fd}'\n"},
      {"case a in 2>x) ;; esac",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"case 2>x in a) ;; esac",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"a=(1 2>x)",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"print a 2>",
       "", 1, All,
       "S:2: parse error near `\\n'\n",
       "jfsh: parse error near `\\n'\n"},
      {"() { print x; } args {fd}>o3; cat o3",
       "x\n", 0, All,
       "",
       ""},
      {"() { print x $@; } args {fd} >o3 y; cat o3",
       "x args {fd} y\n", 0, All,
       "",
       ""},
      {"function { print x $@; } args {fd}>o3 ; cat o3",
       "x args {fd}\n", 0, All,
       "",
       ""},
      {"function { print x $@; } args {fd}>o3 y ; cat o3",
       "", 1, All,
       "S:1: parse error near `y'\n",
       "jfsh: parse error near `y'\n"},
      {"() { print x $@; } args {fd}<f.txt ",
       "", 1, All,
       "S:1: no such file or directory: f.txt\n",
       "jfsh: no such file or directory: f.txt\n"},
      {"setopt ignorebraces\n"
       "print a {fd} >o1; cat o1",
       "a {fd}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "exec {fd}>o1; print $?",
       "", 127, File | Input,
       "S:2: command not found: {fd}\n",
       "jfsh: command not found: {fd}\n"},
      {"touch 21; print 2<1-3>; a=(2<1-3>); print $a; for i in 2<->; do print $i; done",
       "21\n"
       "21\n"
       "21\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Aliases after what closes a command, where zsh reads the next word as a
// command; after `fi`, `done` and the like it doesn't.
TEST(RedirectionsAliasesM20oo, AliasesAfterClosers) {
  const Case cases[] = {
      {"alias A=always\n"
       "() { print a } A { print b }",
       "", 1, All,
       "S:2: parse error near `}'\n",
       "jfsh: parse error near `}'\n"},
      {"alias A=always\n"
       "{ print a } >o1 A { print b }",
       "", 1, All,
       "S:2: parse error near `always'\n",
       "jfsh: parse error near `always'\n"},
      {"alias O=\">o1\"\n"
       "{ print a } >o2 O; cat o1 o2",
       "a\n"
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "for i (1) { print a } O; cat o1",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"alias O=\">o1\"\n"
       "for i (1) ( print a ) O; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "for i (1) if true; then print a; fi O; cat o1",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"alias O=\">o1\"\n"
       "while (( i++ < 1 )) { print a } O; cat o1",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"alias O=\">o1\"\n"
       "if true; then print a; else :; fi >o2 O; cat o1",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"alias O=\">o1\"\n"
       "if [[ a == a ]] { print a } O; cat o1",
       "", 1, All,
       "S:2: parse error near `o1'\n",
       "jfsh: parse error near `o1'\n"},
      {"alias E=else\n"
       "if [[ a == b ]] { print a } E { print b }",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias E=else O=\">o1\"\n"
       "if [[ a == b ]] { print a } E { print b } O; cat o1",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"alias E='elif true'\n"
       "if [[ a == b ]] { print a } E { print b }",
       "", 1, All,
       "S:2: parse error near `}'\n",
       "jfsh: parse error near `}'\n"},
      {"alias O=\">o1\"\n"
       "{ print a } always { print b } O; cat o1",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "function f { print a } O; f; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "function f ( print a ) O; f; cat o1",
       "", 1, All,
       "S:2: unknown file attribute:  \n",
       "jfsh: unknown file attribute:  \n"},
      {"alias O=\">o1\"\n"
       "f() ( print a ) O; f; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "() ( print a $@ ) O; ls",
       "a O\n", 0, All,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "() if true; then print a $@; fi O; ls",
       "a O\n", 0, All,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "() case a in a) print a $@;; esac O; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "() [[ a == a ]] O; ls",
       "o1\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "function { print a $@ } O; ls",
       "a O\n", 0, All,
       "",
       ""},
      {"alias -s txt=print\n"
       "{ print a } f.txt",
       "", 1, All,
       "S:2: parse error near `print'\n",
       "jfsh: parse error near `print'\n"},
      {"alias X=''\n"
       "{ print a } X\n"
       "print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias X=';'\n"
       "{ print a } X print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias X='}'\n"
       "{ { print a } X",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias D=done\n"
       "for i in 1 2; do [[ a == a ]] D; print x",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias D='; done'\n"
       "for i in 1 2; do [[ a == a ]] D; print x",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias D=done\n"
       "for i in 1 2; do ( print $i ) D; print x",
       "1\n"
       "2\n"
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias D=';;'\n"
       "case a in a) { print x } D b) ;; esac",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias N=\"$(print '\\nprint n')\"\n"
       "{ print a } N",
       "a\n"
       "n\n", 0, File | Input,
       "",
       ""},
      {"alias W=do\n"
       "while [[ $((i++)) -lt 2 ]] W print $i; done",
       "1\n"
       "2\n", 0, File | Input,
       "",
       ""},
      {"setopt cshjunkieloops; alias O=\">o1\"\n"
       "while (( i++ < 1 )) print a; end O; ls",
       "o1\n", 0, File | Input,
       "",
       ""},
      {"setopt cshjunkieloops; alias O=\">o1\"\n"
       "for i in 1; print a; end O; ls",
       "", 1, All,
       "S:2: parse error near `O'\n",
       "jfsh: parse error near `O'\n"},
      {"setopt cshjunkieloops; alias O=\">o1\"\n"
       "repeat 1; print a; end O; ls",
       "o1\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "time { print a } O; ls",
       "o1\n", 0, File | Input,
       "",
       ""},
      {"alias O=\">o1\"\n"
       "case a { a) print a;; } O; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias A='B ' B='| cat -n'\n"
       "{ print a } A",
       "     1\ta\n", 0, File | Input,
       "",
       ""},
      {"alias A='>o1 ' B='>o2'\n"
       "{ print a } A B; ls",
       "o1\n"
       "o2\n", 0, File | Input,
       "",
       ""},
      {"alias A=x x=A\n"
       "{ print a } A",
       "", 1, All,
       "S:2: parse error near `A'\n",
       "jfsh: parse error near `A'\n"},
      {"setopt posixaliases; alias O=\">o1\" A=always\n"
       "{ print a } O; ls; { print b } A { print c }",
       "o1\n"
       "b\n"
       "c\n", 0, File | Input,
       "",
       ""},
      {"unsetopt aliases; alias A=always\n"
       "{ print b } A { print c }",
       "", 1, All,
       "S:2: parse error near `A'\n",
       "jfsh: parse error near `A'\n"},
      {"alias always=foo\n"
       "{ print b } always { print c }",
       "", 1, File | Input,
       "S:2: parse error near `foo'\n",
       "jfsh: parse error near `foo'\n"},
      {"alias s='a=( ' zz='1 2'\n"
       "s zz )\n"
       "print $a $#a",
       "1 2 2\n", 0, File | Input,
       "",
       ""},
      {"alias s='a=( ' zz='1 2 ' yy='3 4'\n"
       "s zz yy yy)\n"
       "print $a $#a",
       "1 2 3 4 yy 5\n", 0, File | Input,
       "",
       ""},
      {"alias s='a=(' zz='1 2'\n"
       "s zz )\n"
       "print $a $#a",
       "zz 1\n", 0, File | Input,
       "",
       ""},
      {"alias s='a=(x ' zz='1 \"a b\" )'\n"
       "s zz ; print $a $#a",
       "x 1 a b 3\n", 0, File | Input,
       "",
       ""},
      {"alias s='print ' zz='a=(1 2)'\n"
       "s zz ; print $a $#a",
       "", 1, File | Input,
       "S:2: unknown file attribute: 1\n",
       "jfsh: unknown file attribute: 1\n"},
      {"alias OB='{ print b }'\n"
       "{ print a } always OB",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias OB='{ print b }' A=always\n"
       "{ print a } A OB; print c",
       "a\n"
       "b\n"
       "c\n", 0, File | Input,
       "",
       ""},
      {"alias OB='{ print b }' N='\n"
       "{ print n }'\n"
       "{ print a } always N",
       "a\n"
       "n\n", 0, File | Input,
       "",
       ""},
      {"alias -g GB='{ print b }'\n"
       "{ print a } always GB",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias B='{'\n"
       "{ print a } always B print b }",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias N='; print n'\n"
       "if true; then print i; else N\n"
       "fi",
       "i\n", 0, All,
       "",
       ""},
      {"alias OB='{ print b }'\n"
       "if [[ a == b ]] { print a } else OB",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias OB='{ print b }'\n"
       "if [[ a == b ]] { print a } elif [[ a == a ]] OB",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias OB='{ print b }'\n"
       "while (( x++ < 1 )) OB",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias OB='{ print b }'\n"
       "for i in 1; OB",
       "b\n", 0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// disable and enable -a and -s, and $dis_aliases, $dis_galiases, $dis_saliases.
TEST(RedirectionsAliasesM20oo, DisabledAliases) {
  const Case cases[] = {
      {"alias a=print b=c\n"
       "disable -a a\n"
       "alias; disable -a; print -- ${(k)dis_aliases}",
       "b=c\n"
       "run-help=man\n"
       "which-command=whence\n"
       "a=print\n"
       "a\n", 0, All,
       "",
       ""},
      {"alias -g G=hi; alias a=x; disable -a G a; disable -a; "
       "print ${(kv)dis_galiases} : ${(kv)dis_aliases}; print ${#galiases}\n"
       "eval 'print G'; enable -a G; eval 'print G'",
       "G=hi\n"
       "a=x\n"
       "G hi : a x\n"
       "0\n"
       "G\n"
       "hi\n", 0, All,
       "",
       ""},
      {"alias -s txt=print; disable -s txt; disable -s; enable -s; "
       "print $dis_saliases[txt] $saliases[txt]; alias -s; unalias -s txt; print $?; "
       "disable -s",
       "txt=print\n"
       "print\n"
       "0\n", 0, All,
       "",
       ""},
      {"alias a=x; disable -a a; alias a; print $?; alias -L; alias -m 'a*'; print $?; "
       "alias -r; alias -Lm '*'",
       "1\n"
       "alias run-help=man\n"
       "alias which-command=whence\n"
       "0\n"
       "run-help=man\n"
       "which-command=whence\n"
       "alias run-help=man\n"
       "alias which-command=whence\n", 0, All,
       "",
       ""},
      {"alias a=x; disable -a a; type a; which a; whence -a a; whence -m 'a'; "
       "command -v a; command -V a; print $?",
       "a not found\n"
       "a not found\n"
       "a not found\n"
       "1\n", 0, All,
       "",
       ""},
      {"alias a=x; disable -a a; alias a=y; disable -a; alias a; unalias a; enable -a a",
       "a=y\n", 1, All,
       "S:enable:1: no such hash table element: a\n",
       "enable: no such hash table element: a\n"},
      {"alias a=x b=y; disable -a a; unalias -m 'a*'; print $?; disable -a; unalias -a; "
       "alias; enable -a; print $?",
       "0\n"
       "0\n", 0, All,
       "",
       ""},
      {"alias a=x b=y; disable -a a; (enable -a a; alias a); alias a; print $?; "
       "disable -a a; print $?; enable -a b; print $?",
       "a=x\n"
       "1\n"
       "0\n"
       "0\n", 0, All,
       "",
       ""},
      {"alias a=x b=y; dis_aliases=(c 1 b 2); alias; print -; disable -a",
       "a=x\n"
       "run-help=man\n"
       "which-command=whence\n"
       "\n"
       "b=2\n"
       "c=1\n", 0, All,
       "",
       ""},
      {"alias a=x b=y; disable -a a; aliases=(c 1); alias; print -; disable -a",
       "c=1\n"
       "\n"
       "a=x\n", 0, All,
       "",
       ""},
      {"alias a=x b=y; disable -a a; aliases=(a 1); alias; print -; disable -a",
       "a=1\n"
       "\n", 0, All,
       "",
       ""},
      {"alias -g a=x b=y; disable -a a; dis_galiases=(q 1); alias; print -; disable -a; "
       "print $+dis_galiases[q] $+galiases[q]",
       "b=y\n"
       "run-help=man\n"
       "which-command=whence\n"
       "\n"
       "q=1\n"
       "1 0\n", 0, All,
       "",
       ""},
      {"alias a=x; disable -a a; unset 'dis_aliases[a]'; disable -a; print $?; "
       "alias b=1; unset 'dis_aliases[b]'; alias",
       "a=x\n"
       "0\n"
       "b=1\n"
       "run-help=man\n"
       "which-command=whence\n", 0, All,
       "S:1: dis_aliases: assignment to invalid subscript range\n"
       "S:1: dis_aliases: assignment to invalid subscript range\n",
       "jfsh: dis_aliases: assignment to invalid subscript range\n"
       "jfsh: dis_aliases: assignment to invalid subscript range\n"},
      {"alias a=x; disable -a a; unset 'aliases[a]'; disable -a; print $+dis_aliases[a]",
       "a=x\n"
       "1\n", 0, All,
       "S:1: aliases: assignment to invalid subscript range\n",
       "jfsh: aliases: assignment to invalid subscript range\n"},
      {"alias -s t=x; dis_saliases[t]=y; alias -s; print -; disable -s; saliases[t]=z; "
       "disable -s; alias -s",
       "\n"
       "t=y\n"
       "t=z\n", 0, All,
       "",
       ""},
      {"alias -s t=x u=y; disable -s t; saliases=(q 1); alias -s; print -; disable -s; "
       "dis_saliases=(); disable -s; dis_saliases=(w 1); disable -s",
       "q=1\n"
       "\n"
       "t=x\n"
       "t=x\n"
       "w=1\n", 0, All,
       "",
       ""},
      {"disable -am '['; print $?; disable -am 'x*'; print $?; disable -am 'x*' 'run*'; "
       "print $?; disable -am '[' 'which*'; print $?; disable -a",
       "1\n"
       "1\n"
       "0\n"
       "1\n"
       "run-help=man\n"
       "which-command=whence\n", 0, All,
       "S:disable:1: bad pattern : [\n"
       "S:disable:1: bad pattern : [\n",
       "disable: bad pattern : [\n"
       "disable: bad pattern : [\n"},
      {"alias a=1; disable -afr a; print $?; disable -as a; print $?; disable -sa a; "
       "print $?;  disable -af a; print $?; disable -fa; disable -rs; enable -as; "
       "disable -rf; print $?",
       "1\n"
       "1\n"
       "1\n"
       "1\n"
       "0\n", 0, All,
       "S:disable:1: no such hash table element: a\n"
       "S:disable:1: no such hash table element: a\n"
       "S:disable:1: no such hash table element: a\n"
       "S:disable:1: no such hash table element: a\n",
       "disable: no such hash table element: a\n"
       "disable: no such hash table element: a\n"
       "disable: no such hash table element: a\n"
       "disable: no such hash table element: a\n"},
      {"alias a=1; disable -ap a; print $?",
       "", 1, All,
       "S:disable:1: invalid pattern: a\n",
       "disable: invalid pattern: a\n"},
      {"alias if=print; disable -a if; if true; then print y; fi; enable -a if\n"
       "eval 'if true'",
       "y\n"
       "true\n", 0, All,
       "",
       ""},
      {"f() { a hi }; alias a=print; disable -a a; g() { a hi }; enable -a a; "
       "h() { a hi }\n"
       "f; g; h",
       "", 127, All,
       "f: command not found: a\n"
       "g: command not found: a\n"
       "h: command not found: a\n",
       "f: command not found: a\n"
       "g: command not found: a\n"
       "h: command not found: a\n"},
      {"f() { alias a=x; disable -a a; disable -a; }; f; disable -a -- a; print $?; "
       "disable -a a b c; print $?",
       "a=x\n"
       "0\n"
       "1\n", 0, All,
       "S:disable:1: no such hash table element: b\n"
       "S:disable:1: no such hash table element: c\n",
       "disable: no such hash table element: b\n"
       "disable: no such hash table element: c\n"},
      {"alias -- -x=1; disable -a -- -x; disable -a; alias 'a b=c d'; disable -a 'a b'; "
       "disable -a; enable -a; ",
       "-x=1\n"
       "-x=1\n"
       "'a b'='c d'\n"
       "run-help=man\n"
       "which-command=whence\n", 0, All,
       "",
       ""},
      {"alias -g G=1; disable -a G; alias G=2; alias; alias -g; enable -a; ",
       "G=2\n"
       "run-help=man\n"
       "which-command=whence\n"
       "G=2\n"
       "run-help=man\n"
       "which-command=whence\n", 0, All,
       "",
       ""},
      {"alias a=x; dis_aliases[a]=q; alias a; print $?; disable -a; "
       "print $+aliases[a] ${(t)dis_aliases} ${(t)dis_galiases} ${#dis_saliases}",
       "1\n"
       "a=q\n"
       "0 association-hide-hideval-special association-hide-hideval-special 0\n", 0, All,
       "",
       ""},
      {"unhash -a run-help; alias; alias a=x; disable -a a; unhash -a a; print $?; "
       "unhash -a a; print $?; unhash -am '*'; alias",
       "which-command=whence\n"
       "0\n"
       "1\n", 0, All,
       "S:unhash:1: no such hash table element: a\n",
       "unhash: no such hash table element: a\n"},
      {"emulate sh; alias a=x; disable -a a; disable -a; command -v a; echo $?",
       "a=x\n"
       "1\n", 0, All,
       "",
       ""},
      // (macOS has a /usr/bin/alias.)
      {"path=(); disable alias; alias a=x; print $?; enable alias; alias a=x; print $?",
       "127\n"
       "0\n", 0, All,
       "S:1: command not found: alias\n",
       "jfsh: command not found: alias\n"},
      {"alias a=x; disable -a a; hash -r; "
       "print ${(k)aliases[(I)a]}-${(k)dis_aliases[(I)a]}-${dis_aliases[(R)x]}",
       "", 1, All,
       "S:print:1: argument expected: -x\n",
       "print: argument expected: -x\n"},
      {"alias -g a=x; alias b=y; disable -a a b; enable -am '*'; print G a; alias",
       "G a\n"
       "a=x\n"
       "b=y\n"
       "run-help=man\n"
       "which-command=whence\n", 0, All,
       "",
       ""},
      {"alias foo='print hi ' bar=baz; disable -a bar\n"
       "foo bar; enable -a bar\n"
       "foo bar",
       "hi bar\n"
       "hi baz\n", 0, File | Input,
       "",
       ""},
      {"alias e1='print '\\''a'; disable -a e1; print x\n"
       "e1 b'",
       "x\n", 1, File | Input,
       "S:3: unmatched '\n",
       "jfsh: unmatched '\n"},
      {"dis_saliases=(); alias -s H=1; unset 'dis_saliases[H]'; alias -s",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias -s H=1; unset 'dis_saliases[H]'; alias -s",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias -s H=1; unset 'saliases[H]'; alias -s",
       "", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias -s H=1; disable -s H; unset 'saliases[H]'; "
       "alias -s; disable -s",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias -s H=1; disable -s H; unset 'dis_saliases[H]'; "
       "alias -s; disable -s",
       "", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; unset 'dis_aliases[H]'; alias H",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; unset 'galiases[H]'; alias H",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; unset 'aliases[H]'; alias H",
       "", 1, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias -g H=1; unset 'aliases[H]'; alias \"H\"",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; disable -a H; unset 'aliases[H]'; disable -a",
       "H=1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; disable -a H; unset 'dis_aliases[H]'; "
       "disable -a",
       "", 0, All,
       "",
       ""},
      {"zmodload zsh/parameter; alias H=1; disable -a H; unset 'dis_galiases[H]'; "
       "disable -a",
       "H=1\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// An external `command` in the script's directory: macOS has /usr/bin/command,
// Linux none.
#define COMMAND_FILE \
  "print '#!/bin/sh\\ncommand \"$@\"' >command; chmod +x command; PATH+=:."

// `command -p` after exec: the shell ends, and `command -pv` shows builtins and
// the default path only.
TEST(RedirectionsAliasesM20oo, CommandAfterExec) {
  const Case cases[] = {
      {"alias ls=x; f() :; command -pv ls f; print $?; disable print; "
       "command -pv print; print -r $?",
       "/bin/ls\n"
       "1\n", 127, All,
       "S:1: command not found: print\n",
       "jfsh: command not found: print\n"},
      {"path=(); command -pv ls; print $?",
       "/bin/ls\n"
       "0\n", 0, All,
       "",
       ""},
      {"emulate sh; " COMMAND_FILE "\n"
       "exec command -p export x=1; echo here",
       "", 0, All,
       "",
       ""},
      {"emulate sh; " COMMAND_FILE "\n"
       "exec command -p; echo here",
       "", 0, All,
       "",
       ""},
      {"emulate sh; " COMMAND_FILE "\n"
       "exec command echo a b; echo here",
       "a b\n", 0, All,
       "",
       ""},
      {"emulate sh\n"
       "exec - echo a b; echo here",
       "", 127, All,
       "S:2: command not found: -\n",
       "jfsh: command not found: -\n"},
      {"emulate sh\n"
       "exec builtin echo a b; echo here",
       "", 127, All,
       "S:2: command not found: builtin\n",
       "jfsh: command not found: builtin\n"},
      {"emulate sh\n"
       "exec exec echo a b; echo here",
       "", 127, All,
       "S:2: command not found: exec\n",
       "jfsh: command not found: exec\n"},
      {"emulate sh; " COMMAND_FILE "\n"
       "exec -a foo command echo a b; echo here",
       "a b\n", 0, All,
       "",
       ""},
      {"emulate sh; " COMMAND_FILE "\n"
       "exec command >o1; echo here; ls",
       "", 0, All,
       "",
       ""},
      {"emulate sh\n"
       "command -p exec nosuch; echo here",
       "", 127, All,
       "S:2: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"emulate sh\n"
       "command -p exec echo a; echo here",
       "a\n", 0, All,
       "",
       ""},
      {"emulate sh\n"
       "command -p exec >o1; echo here",
       "", 0, All,
       "",
       ""},
      {"emulate sh\n"
       "command exec nosuch; echo here",
       "", 127, All,
       "S:2: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"trap 'print T' EXIT; exec command -p nosuch; echo here",
       "", 127, All,
       "S:1: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"trap 'print T' EXIT; exec command -p nosuch 2>o1; echo here",
       "", 127, All,
       "",
       ""},
      {"command_not_found_handler() { print H $@; return 3 }; exec command -p nosuch a; "
       "echo here",
       "H nosuch a\n", 3, All,
       "",
       ""},
      {"command_not_found_handler() { print H $@; return 3 }; "
       "exec command -p nosuch a >o1; echo here",
       "", 3, All,
       "",
       ""},
      {"( exec command -p nosuch; echo here ); print $?",
       "127\n", 0, All,
       "S:1: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"exec command -p nosuch >/no/such; print here $?",
       "here 1\n", 0, All,
       "S:1: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: /no/such\n"},
      {"exec command -p echo a; print here",
       "a\n", 0, All,
       "",
       ""},
      {"exec command -p print a; print here",
       "", 127, All,
       "S:1: command not found: print\n",
       "jfsh: command not found: print\n"},
      {"exec command print a; print here",
       "", 127, All,
       "S:1: command not found: print\n",
       "jfsh: command not found: print\n"},
      {"exec builtin print a; print here",
       "a\n", 0, All,
       "",
       ""},
      {"exec noglob print a; print here",
       "a\n", 0, All,
       "",
       ""},
      {"exec command; print here",
       "here\n", 0, All,
       "",
       ""},
      {"exec command -p; print here",
       "here\n", 0, All,
       "",
       ""},
      {"exec builtin; print here",
       "here\n", 0, All,
       "",
       ""},
      {"path=(/bin); exec command -v ls; print here",
       "/bin/ls\n", 0, All,
       "",
       ""},
      {"x=1 exec command -p nosuch; print here",
       "", 127, All,
       "S:1: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"exec -a q command -p nosuch; print here",
       "", 127, All,
       "S:1: command not found: nosuch\n",
       "jfsh: command not found: nosuch\n"},
      {"command -p exec ls; print $?",
       "127\n", 0, All,
       "S:1: command not found: exec\n",
       "jfsh: command not found: exec\n"},
      {COMMAND_FILE "; setopt posixbuiltins; exec command nosuch 2>o1; print here",
       "", 127, All,
       "",
       ""},
      {COMMAND_FILE "; setopt posixbuiltins; f() { exec command -p test a = b }; f; print here",
       "", 1, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A command's process substitutions don't hold each other's pipes: one that lives
// on keeps no other from seeing the end of its input.
TEST(RedirectionsAliasesM20oo, SubstitutionsBesideEachOther) {
  const Case cases[] = {
      {"f() { read -u $fd l; print $l }\n"
       "f > >(sed 's/^/log: /' >o1) {fd}< <(print hi; tail -f /dev/null)\n"
       "print done; cat o1",
       "done\n"
       "log: hi\n", 0, All,
       "",
       ""},
      {"print a > >(cat >o1) {fd}< <(sleep 60)\n"
       "print done; cat o1",
       "done\n"
       "a\n", 0, All,
       "",
       ""},
      {"print a {fd}< <(sleep 60) > >(cat >o1) 2> >(cat >o2)\n"
       "print done; cat o1 o2",
       "done\n"
       "a\n", 0, All,
       "",
       ""},
      {"print a > >(cat >/dev/null; ls /dev/fd | wc -l >o1) "
       "2> >(sleep 0.2; ls /dev/fd | wc -l >o2)\n"
       "print $(( $(<o1) - $(<o2) ))",
       "0\n", 0, All,
       "",
       ""},
      {"f() { exec 5>&1; print a }\n"
       "f >o2 > >(cat >o1) {fd}< <(sleep 60) | cat\n"
       "print done; cat o1 o2",
       "a\n"
       "done\n"
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      // (Their pipes, of whichever number, aren't the user's to copy or close;
      // zsh waits for ever after refusing to close one.)
      {"for n in {11..20}; do eval \"cat <&$n < <(print x)\" 2>/dev/null; print -n \"$? \"; done",
       "1 1 1 1 1 1 1 1 1 1 ", 0, All,
       "",
       ""},
      {"for fd in {11..20}; do print a {fd}>&- > >(cat >o1); done 2>&1 | grep -c dup2",
       "0\n", 1, All,
       "",
       ""},
      {"exec 3> >(cat >o1; print eof >&2) 4> >(cat >o2)\n"
       "print -u3 a; exec 3>&-; sleep 0.3; print -u2 mid; cat o1",
       "a\n", 0, All,
       "eof\n"
       "mid\n",
       "eof\n"
       "mid\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Under IGNORE_BRACES a word that begins with { is one where a command may start
// too.
TEST(RedirectionsAliasesM20oo, WordsUnderIgnoreBraces) {
  const Case cases[] = {
      {"setopt ignorebraces\n"
       "{fd}>o1\n"
       "print $?",
       "127\n", 0, All,
       "S:2: command not found: {fd}\n",
       "jfsh: command not found: {fd}\n"},
      {"setopt ignorebraces\n"
       "{a,b} c",
       "", 127, File | Input,
       "S:2: command not found: {a,b}\n",
       "jfsh: command not found: {a,b}\n"},
      {"setopt ignorebraces\n"
       "{} a; print a | {cat}",
       "", 127, File | Input,
       "S:2: command not found: {}\n"
       "S:2: command not found: {cat}\n",
       "jfsh: command not found: {}\n"
       "jfsh: command not found: {cat}\n"},
      {"setopt ignorebraces\n"
       "if true; then {fd}>o1; fi",
       "", 127, All,
       "S:2: command not found: {fd}\n",
       "jfsh: command not found: {fd}\n"},
      {"setopt ignorebraces\n"
       "f() {print a}; f",
       "", 127, File | Input,
       "f:2: command not found: {print\n",
       "f:2: command not found: {print\n"},
      {"setopt ignorebraces\n"
       "{fd}() { print $1; }; {fd} b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "{ print a; }",
       "a\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces\n"
       "{print a; }",
       "", 1, File | Input,
       "S:2: parse error near `}'\n",
       "jfsh: parse error near `}'\n"},
      {"setopt ignorebraces\n"
       "{(a)}",
       "", 1, File | Input,
       "S:2: no matches found: {(a)}\n",
       "jfsh: no matches found: {(a)}\n"},
      {"emulate sh; if true; then {fd}>o1; fi",
       "", 127, All,
       "S:1: command not found: fd\n",
       "jfsh: command not found: fd\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// $dis_reswords and $dis_patchars, which the tables' other halves leave out.
TEST(RedirectionsAliasesM20oo, DisabledWordsAndPatternCharacters) {
  const Case cases[] = {
      {"disable -r while if \"{\"; print $dis_reswords; print $reswords; enable -r if; "
       "print $dis_reswords",
       "if { while\n"
       "export declare function else float end do typeset then integer "
       "select readonly coproc } ! case [[ repeat "
       "done for time esac until local fi nocorrect foreach elif\n"
       "{ while\n", 0, All,
       "",
       ""},
      {"disable -p \"*\" \"<\"; print $dis_patchars; print $patchars",
       "* <\n"
       "| ~ ( ? [ ^ # ?( *( +( !( !( @(\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Where zsh waits for ever for a copy the shell itself keeps, jfsh goes on: the
// descriptor stays usable, and the files get all of it.
TEST(RedirectionsAliasesM20oo, TheShellKeepingItsOutput) {
  const Case cases[] = {
      {"{ exec 5>&1; print a } >o2 >o3\n"
       "print r $?; print z >&5; exec 5>&-; sleep 0.3; cat o2 o3",
       "r 0\na\nz\na\nz\n", 0, All, "", ""},
      {"print q | { exec 5>&1; cat } >o2 >o3\n"
       "print z >&5; exec 5>&-; sleep 0.3; cat o2 o3",
       "q\nz\nq\nz\n", 0, All, "", ""},
      {"f() { exec 5>&1; print a }; f >o2 >o3; exec 5>&-; sleep 0.3; cat o2 o3",
       "a\na\n", 0, All, "", ""},
      {"( { exec 5>&1; print a } >o2 >o3; print r ); sleep 0.3; cat o2 o3",
       "r\na\na\n", 0, All, "", ""},
      {"{ exec 5>&1; print a } > >(cat); exec 5>&-; sleep 0.3",
       "a\n", 0, All, "", ""},
      // (The cat that fd 5 keeps has the tee's pipe.)
      {"h() { exec 5>&1; print m } > >(cat)\n"
       "h >o2 >o3; print r; exec 5>&-; sleep 0.3; cat o2 o3",
       "r\nm\nm\n", 0, All, "", ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// The lines read before Ctrl-C at PS2 go into the history, but not without a
// whole word.
TEST(RedirectionsAliasesM20oo, HistoryAfterAnInterrupt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("HISTSIZE=50");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("if true");
  ASSERT_TRUE(sh.expect("if> ")) << sh.out;
  sh.line("then print a");
  ASSERT_TRUE(sh.expect("then> ")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("'abc");
  ASSERT_TRUE(sh.expect("quote> ")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print -r -- \"$?<$(fc -ln 1)>\"");
  EXPECT_TRUE(sh.expect("130<HISTSIZE=50\r\nif true\\nthen print a>\r\n")) << sh.out;
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
