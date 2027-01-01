// M20 phase 20pp: `{` inside `${…}` under IGNORE_BRACES, EXIT traps of forked
// groups with redirections, aliases that begin with a separator, and small
// ones: whence, `hash name=path`, emulate and `disable -p`,
// repeat's `{name}`.  Expected values from zsh 5.9 (`zsh -f`).  Each script runs
// in the binary as a file, a -c string and standard input (a -c string is read
// before its aliases are set); the messages of a file and of standard input are
// compared too (`S` for the script's path).

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

#ifdef JFSH_BINARY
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

// Under IGNORE_BRACES (so in sh) an unquoted `{` in a `${…}` is text, as in zsh's
// gettokstr; else it needs its `}`.  The option counts as the text is read.
TEST(ShScriptsM20pp, BraceInAValue) {
  const Case cases[] = {
      {"emulate sh\n"
       "f() { x=${1#{}; echo $x; }; f '{q'",
       "q\n", 0, File | Input,
       "",
       ""},
      {"emulate sh\n"
       "x=a{b}; echo ${x%{*}",
       "a\n", 0, File | Input,
       "",
       ""},
      {"emulate sh\n"
       "x=a{b}; echo ${x%%{*} ${x#*{} ${x%\\}} ${x%\"}\"}",
       "a b} a{b a{b\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x=1\n"
       "echo ${x:-{}}",
       "1}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "echo ${x:-{}} ${x:-{a}} ${x:-a{b}c}",
       "{} {a} a{bc}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "echo \"${x:-{}}\" \"${x:-{a}}\" \"${x:-a{b}c}\"",
       "{} {a} a{bc}\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; x='a{b}'\n"
       "echo \"${x%{*}\" \"${x#*{}\"",
       "a b}\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; x=5\n"
       "echo $((${x:-{}+1)) $(echo ${x#{})",
       "6 5\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "cat <<X\n"
       "${x#{}\n"
       "X",
       "k\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "case ${x#{} in k) echo y;; esac; [[ ${x#{} == k ]] && echo yy",
       "y\n"
       "yy\n", 0, File | Input,
       "",
       ""},
      {"setopt ignoreclosebraces; x='{k'\n"
       "echo ${x#{}",
       "", 1, All,
       "S:3: closing brace expected\n",
       "jfsh: closing brace expected\n"},
      {"x='{k'\n"
       "echo ${x#{}\n"
       "echo z",
       "", 1, All,
       "S:4: closing brace expected\n",
       "jfsh: closing brace expected\n"},
      {"setopt ignorebraces; x='{k'\n"
       "y=${x#{} z=\"${x#{}\"; echo $y $z; a=(${x#{} b); print $a",
       "k k\n"
       "k b\n", 0, File | Input,
       "",
       ""},
      {"emulate sh; f() { echo {a,b} ${x:-{c,d}} ${x:-p{c,d}q}; }; emulate zsh\n"
       "f",
       "a b c d pcq pdq\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print ${${x#{}#k}Z ${(U)x#{} ${#${x#{}} ${x#{}${x#{}",
       "Z K 1 kk\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print $(print ${x#{} $(print ${x#{}))",
       "k k\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print $(case a in a) print ${x#{};; esac) ${x:-$(case a in a) print ${x#{};; "
       "esac)}",
       "k {k\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print `print ${x#{}` \"`print ${x#{}`\" \"$(print ${x#{} \"${x#{}\")\"",
       "k k k k\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "for i in ${x#{} ${x%k}; do print $i; done; for ((i=${#${x#{}}; i<3; i++)); "
       "do print $i; done",
       "k\n"
       "{\n"
       "1\n"
       "2\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "case k in ${x#{}) print 1;; esac; case k in (${x#{}|b) print 2;; esac\n"
       "case 'k ' in (${x#{} ) print 3;; esac",
       "1\n"
       "2\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; typeset -A h; h[k]=v; x='{k'\n"
       "print $h[${x#{}] ${h[${x#{}]}; h[${x#{}]=w; print $h[k]; a=(1 2 3); i='{2'; "
       "a[${i#{}]=Q; print $a; a[${i#{},3]=(x); print $a",
       "v v\n"
       "w\n"
       "1 Q 3\n"
       "1 x\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='a b'; setopt shwordsplit\n"
       "print -l ${y:-{a b}} ${y:-{a,b}c} ${y:={}}; print $y",
       "{a\n"
       "b}\n"
       "{a,bc}\n"
       "{}\n"
       "{\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='}{'\n"
       "print ${x#\\}} ${x%\\{} ${x#'}'} ${x%'{'} \"${x#\\}}\" \"${x%\\{}\" ${x%\"{\"}",
       "{ } { } { } }\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces\n"
       "print ${x:-${y:-{}}} ${x:-{${y:-{}}} \"${x:-${y:-{}}}\"",
       "{} {{} {}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x=a{b\n"
       "print ${x/{/[} ${x//{/${x%{b}} ${x/#a{/Q} ${x:/a{b/R} ${x:#a{*}",
       "a[b aab Qb R\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "f() { local y=${x#{} z=(${x#{} 2); print $y $z; }; f; typeset q=${x#{}; print $q",
       "k k 2\n"
       "k\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print ${x#{*",
       "", 1, All,
       "S:3: closing brace expected\n",
       "jfsh: closing brace expected\n"},
      {"x='{k'\n"
       "print a ${x#{} b",
       "", 1, All,
       "S:3: closing brace expected\n",
       "jfsh: closing brace expected\n"},
      {"setopt ignorebraces; x='{k'\n"
       "[[ -n ${x#{} && ${x#{} = k && k =~ ${x#{} ]] && print y; (( ${#x} )) && print z",
       "y\n"
       "z\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print -r -- ${(z)x} ${(z):-'a ${x#{} b'} ; print -rl -- ${(z):-'echo ${x#{} b'}",
       "{k a ${x#{} b\n"
       "echo\n"
       "${x#{}\n"
       "b\n", 0, All,
       "",
       ""},
      {"print -rl -- ${(z):-'echo ${x#{} b'}",
       "echo\n"
       "${x#{} b\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "eval 'print ${x#{}'; . /dev/stdin <<'E'\n"
       "print ${x#{} z\n"
       "E",
       "k\n"
       "k z\n", 0, All,
       "",
       ""},
      {"print 'print ${1#{} {a,b}' > f\n"
       "setopt ignorebraces; fpath=(.); autoload f; f '{q'; emulate -R zsh; f '{r'",
       "q {a,b}\n"
       "r {a,b}\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces extendedglob; x='{{k'\n"
       "print ${x##{#} ${x##\\{#} ${(M)x##{#}",
       "k k {{\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k}'\n"
       "print \"${x#{}\" \"${${x#{}%\\}}\" \"${${x#{}%}}\"",
       "k} k k}}\n", 0, All,
       "",
       ""},
      {"emulate sh; PS1='${x#{}'; x='{k'; echo \"${(%%)PS1}\"",
       "${x#{}\n", 0, All,
       "",
       ""},
      {"setopt ignoreclosebraces; print ${x:-{a}b}; print a}",
       "", 1, All,
       "S:1: parse error near `}'\n",
       "jfsh: parse error near `}'\n"},
      {"emulate sh; a={x; b=x}; echo ${a#{} ${b%}}; echo ${b%\\}}",
       "{x\n"
       "x\n", 0, All,
       "",
       ""},
      {"emulate sh\n"
       "x='{\"a\": 1}'; y=${x#{}; y=${y%\\}}; echo \"$y\"",
       "\"a\": 1\n", 0, File | Input,
       "",
       ""},
      {"emulate ksh; x='{\"a\": 1}'; y=${x#\\{}; y=${y%\\}}; echo \"$y\"",
       "\"a\": 1\n", 0, All,
       "",
       ""},
      {"emulate ksh; x='{k'\n"
       "echo ${x#{}",
       "", 1, All,
       "S:3: closing brace expected\n",
       "jfsh: closing brace expected\n"},
      {"setopt ignorebraces; x='a{b}'\n"
       "echo ${x/{/L}",
       "aLb}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='a{b}'\n"
       "echo ${x//[{\\}]/_} \"${x/{/L}\"",
       "a_b_ aLb}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='a{b}'\n"
       "echo ${x:s/{/L/}",
       "aLb}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='a{b}'\n"
       "echo ${x:s/{/(/}",
       "", 1, All,
       "S:2: bad pattern: a(b}\n",
       "jfsh: bad pattern: a(b}\n"},
      {"setopt ignorebraces; x=(a{b c{d)\n"
       "print ${x%%{*} ${(j:-:)x#*{}",
       "a c b-d\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; set -- '{a' b\n"
       "print \"${@#{}\"",
       "a b\n", 0, All,
       "",
       ""},
      {"setopt ignorebraces; set -- '{a' b\n"
       "print ${*#{} ${1+\"$@\"} ${1#{}${2}",
       "a b {a b ab\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "f() { print $1; }; f ${x#{}\n"
       "() { print $1 $2; } ${x#{} b",
       "k\n"
       "k b\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print a${x#{}(N) b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces; x='{k'\n"
       "print ${x#{}*",
       "", 1, All,
       "S:2: no matches found: k*\n",
       "jfsh: no matches found: k*\n"},
      {"setopt ignorebraces\n"
       "print ${x:-\"{\"} ${x:-'{'} ${x:-\\{} ${x:-{'}'} ${x:-{\"}\"}",
       "{ { { {} {}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "print ${x:-a\n"
       "b{} c\n"
       "print d",
       "a\n"
       "b{ c\n"
       "d\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "print ${x:?{bad}}\n"
       "print next",
       "", 1, All,
       "S:2: x: {bad\n",
       "jfsh: x: {bad\n"},
      {"setopt ignorebraces\n"
       "repeat ${y:-{2}} print a",
       "", 1, All,
       "S:2: bad math expression: illegal character: {\n",
       "jfsh: bad math expression: illegal character: {\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A function keeps how it was read, in a .zwc and as text too.
TEST(ShScriptsM20pp, BraceInAValueKept) {
  const Case cases[] = {
      {"setopt ignorebraces\n"
       "f() { x=${1#{}; echo $x; }\n"
       "unsetopt ignorebraces\n"
       "f '{q'; which f",
       "q\n"
       "f () {\n"
       "\tx=${1#{} \n"
       "\techo $x\n"
       "}\n", 0, File | Input,
       "",
       ""},
      {"setopt ignorebraces\n"
       "f() { print ${1#{} {a,b}; }\n"
       "zcompile -c f.zwc f; unfunction f; unsetopt ignorebraces\n"
       "fpath=(.); autoload -w ./f.zwc; f '{q'",
       "q {a,b}\n", 0, File | Input,
       "",
       ""},
      {"print 'print ${1#{} {a,b}' > f\n"
       "setopt ignorebraces; fpath=(.); autoload f; f '{q'; emulate -R zsh; f '{r'",
       "q {a,b}\n"
       "r {a,b}\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A value whose `$(…)` leaves a `${` open gives nothing, and the script goes on.
TEST(ShScriptsM20pp, BraceOpenInAValuesCommand) {
  const Case cases[] = {
      {"exec 2>/dev/null; x='a$(print ${y#{} b)c'; f() { print -r -- ${(e)x}; print in; "
       "}; f; print z",
       "\n"
       "in\n"
       "z\n", 0, All,
       "",
       ""},
      {"exec 2>/dev/null; x='$(print ${y:-{a})'; for i in 1 2; do print -r -- ${(e)x}; "
       "done; print z",
       "\n"
       "\n"
       "z\n", 0, All,
       "",
       ""},
      {"x='$(print ${y:-{a}})'; print -r ${(e)x}; setopt ignorebraces; "
       "print -r ${(e)x}; print z",
       "{a}\n"
       "{a}\n"
       "z\n", 0, All,
       "",
       ""},
      {"x='$(print ${y:-{a})'\n"
       "setopt ignorebraces\n"
       "print -r ${(e)x} \"${(e)x}\"; print z",
       "{a {a\n"
       "z\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// The EXIT trap a forked group sets is run inside the group's redirections.
TEST(ShScriptsM20pp, OwnExitTrapWritesToTheRedirection) {
  const Case cases[] = {
      {"{ trap 'print x' EXIT; print a } >o2 | cat\n"
       "cat o2",
       "a\n"
       "x\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"{ trap 'print x' EXIT; print a } >o2 >o3 &\n"
       "wait; cat o2 o3",
       "a\n"
       "x\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"trap 'print P' EXIT\n"
       "{ print a } >o2 | cat; { print b } >o3 & wait; cat o2 o3",
       "a\n"
       "a\n"
       "b\n"
       "P\n", 0, All,
       "",
       ""},
      {"trap 'print P' EXIT\n"
       "{ print a; exit 2 } >o2 | cat; ( print b ) >o3 & wait; cat o2 o3",
       "a\n"
       "a\n"
       "b\n"
       "P\n", 0, All,
       "",
       ""},
      {"{ trap 'print x$?' EXIT; print a; exit 3 } >o2 >o3 | cat; print $pipestatus; "
       "cat o2 o3",
       "a\n"
       "x3\n"
       "3 0\n"
       "a\n"
       "x3\n"
       "a\n"
       "x3\n", 0, All,
       "",
       ""},
      {"if true; then trap 'print x$?' EXIT; print a; fi >o2 | cat; cat o2",
       "a\n"
       "x0\n"
       "a\n"
       "x0\n", 0, All,
       "",
       ""},
      {"for i in 1 2; do trap 'print x$?' EXIT; print $i; done >o2 | cat; cat o2",
       "1\n"
       "2\n"
       "x0\n"
       "1\n"
       "2\n"
       "x0\n", 0, All,
       "",
       ""},
      {"case a in a) trap 'print x$?' EXIT; print a;; esac >o2 & wait; cat o2",
       "a\n"
       "x0\n", 0, All,
       "",
       ""},
      {"() { trap 'print x$?' EXIT; print a } >o2 | cat; cat o2",
       "a\n"
       "x0\n"
       "a\n"
       "x0\n", 0, All,
       "",
       ""},
      {"eval 'trap \"print x\" EXIT; print a' >o2 | cat; cat o2",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"zmodload zsh/system; { trap 'print x$?' EXIT; print a; "
       "kill -HUP $sysparams[pid] } >o2 & wait $!; print $?; cat o2",
       "1\n"
       "a\n"
       "x1\n", 0, All,
       "",
       ""},
      {"zmodload zsh/system; { trap 'print x$?' EXIT; print a; "
       "kill -TERM $sysparams[pid]; print b } >o2 & wait $!; print $?; cat o2",
       "143\n"
       "a\n", 0, All,
       "",
       ""},
      {"{ trap 'print x$?' EXIT; print a; return 3 } >o2 | cat; print $pipestatus; "
       "cat o2",
       "a\n"
       "x3\n"
       "3 0\n"
       "a\n"
       "x3\n", 0, All,
       "",
       ""},
      {"{ trap 'print x$?' EXIT; print a; exec /bin/echo q } >o2 | cat; "
       "print $pipestatus; cat o2",
       "a\n"
       "q\n"
       "0 0\n"
       "a\n"
       "q\n", 0, All,
       "",
       ""},
      {"{ trap 'exec 5>&1; print x$?' EXIT; print a } >o2 >o3 | cat; print $pipestatus; "
       "cat o2 o3",
       "a\n"
       "x0\n"
       "0 0\n"
       "a\n"
       "x0\n"
       "a\n"
       "x0\n", 0, All,
       "",
       ""},
      {"{ exec 5>&1; trap 'print x$? >&5' EXIT; print a } >o2 | cat; print $pipestatus; "
       "cat o2",
       "a\n"
       "x0\n"
       "0 0\n"
       "a\n"
       "x0\n", 0, All,
       "",
       ""},
      {"{ trap 'print x$? >o4; { print q } >o5 | cat' EXIT; print a } >o2 | cat; "
       "print $pipestatus; cat o2 o4 o5",
       "a\n"
       "q\n"
       "0 0\n"
       "a\n"
       "q\n"
       "x0\n"
       "q\n", 0, All,
       "",
       ""},
      {"{ trap '/bin/echo x' EXIT; /bin/echo a } >o2 | cat; cat o2",
       "a\n"
       "x\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"{ trap 'print x' EXIT; print a } > >(sed 's/^/s:/') | cat",
       "a\n"
       "x\n"
       "s:a\n"
       "s:x\n", 0, All,
       "",
       ""},
      {"{ trap 'cat' EXIT; print a } <<<h >o2 | cat; cat o2",
       "a\n"
       "h\n"
       "a\n"
       "h\n", 0, All,
       "",
       ""},
      {"print q | { trap 'cat' EXIT; print a } <<<h >o2 | cat; cat o2",
       "a\n"
       "q\n"
       "h\n"
       "a\n"
       "q\n"
       "h\n", 0, All,
       "",
       ""},
      {"{ trap 'print x >&2' EXIT; print a } 2>o2 |& cat; cat o2",
       "a\n"
       "x\n"
       "x\n", 0, All,
       "",
       ""},
      {"{ { trap 'print x' EXIT; print a } always { print b } } >o2 | cat; cat o2",
       "a\n"
       "b\n"
       "x\n"
       "a\n"
       "b\n"
       "x\n", 0, All,
       "",
       ""},
      {"x=$( { trap 'print x' EXIT; print a } >o2 ); print $x; cat o2",
       "\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"x=$( { trap 'print x' EXIT; print a } >o2 | cat ); print $x; cat o2",
       "a\n"
       "x\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"emulate sh; echo a | { trap 'echo x' EXIT; cat; } >o2; cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"{ trap 'print x' EXIT; print a } >o2; print b; cat o2",
       "b\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a } >o2 ); cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a; exit 2 } >o2 ); print $?; cat o2",
       "2\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( f() { trap 'print x' EXIT; print a }; f >o2 ); cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a } >o2; ); cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a } >o2; : ); cat o2",
       "x\n"
       "a\n", 0, All,
       "",
       ""},
      {"( if true; then { trap 'print x' EXIT; print a } >o2; fi ); cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( true && { trap 'print x' EXIT; print a } >o2 ); cat o2",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( true && ! { trap 'print x' EXIT; print a } >o2 ); cat o2",
       "x\n"
       "a\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a } >o2 | cat ); cat o2",
       "a\n"
       "x\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"( { trap 'print x' EXIT; print a } always { print b } >o2 ); cat o2",
       "a\n"
       "b\n"
       "x\n", 0, All,
       "",
       ""},
      {"x=`{ trap 'print x' EXIT; print a } >o2`; print $x; cat o2",
       "\n"
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"cat <({ trap 'print x' EXIT; print a } 2>o2)",
       "a\n"
       "x\n", 0, All,
       "",
       ""},
      {"{ trap 'print x' EXIT; print a } >o2\n"
       "print b",
       "b\n"
       "x\n", 0, All,
       "",
       ""},
      {"trap 'print x' EXIT; ( { print a } >o2 )",
       "x\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// An alias whose text begins with a separator, where a command may start.
TEST(ShScriptsM20pp, AliasesOfSeparators) {
  const Case cases[] = {
      {"print a; ; print b",
       "a\n"
       "b\n", 0, All,
       "",
       ""},
      {"; print b",
       "b\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "S",
       "", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "S; print b",
       "b\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "S S print b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';;'\n"
       "S print b",
       "", 1, File | Input,
       "S:2: parse error near `;;'\n",
       "jfsh: parse error near `;;'\n"},
      {"alias S='&'\n"
       "S print b",
       "", 1, File | Input,
       "S:2: parse error near `&'\n",
       "jfsh: parse error near `&'\n"},
      {"alias S='& print q'\n"
       "print a; S; wait",
       "", 1, File | Input,
       "S:2: parse error near `&'\n",
       "jfsh: parse error near `&'\n"},
      {"alias S='&& print q'\n"
       "print a; S",
       "", 1, File | Input,
       "S:2: parse error near `&&'\n",
       "jfsh: parse error near `&&'\n"},
      {"alias S='|| print q'\n"
       "S",
       "", 1, File | Input,
       "S:2: parse error near `||'\n",
       "jfsh: parse error near `||'\n"},
      {"alias S='| cat'\n"
       "S",
       "", 1, File | Input,
       "S:2: parse error near `|'\n",
       "jfsh: parse error near `|'\n"},
      {"alias S='|& cat'\n"
       "print a\n"
       "S",
       "a\n", 1, File | Input,
       "S:3: parse error near `|&'\n",
       "jfsh: parse error near `|&'\n"},
      {"alias S='& '\n"
       "{ print a; S }",
       "", 1, File | Input,
       "S:2: parse error near `&'\n",
       "jfsh: parse error near `&'\n"},
      {"alias S=';'\n"
       "while true; do print a; break; S done",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "while true; do S print a; break; done",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if S true; S then S print a; S else S fi",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if true; then print a; else print b; S fi",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "{ S }",
       "", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "{ S print a }",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "( print a; S )",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "( S print a )",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "print $(S print a; S)",
       "a\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "print a | S cat",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "! S",
       "", 1, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "f() { S print a; S }; f",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "f() S print a",
       "", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "f() { print a }; S f",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "case a in a) S print x; S ;; esac",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "case a in a) print x; S esac",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "case S a in a) print x;; esac",
       "", 1, All,
       "S:2: parse error near `a'\n",
       "jfsh: parse error near `a'\n"},
      {"alias S=';'\n"
       "for i in a; S do print $i; done",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "for i in a b; do S print $i; done",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "repeat 2 S print a",
       "a\n"
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "S x=1; print $x",
       "1\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "x=1 S print $x",
       "1\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       ">o1 S print a",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S='; ' T='print t'\n"
       "print a; S T",
       "a\n"
       "t\n", 0, File | Input,
       "",
       ""},
      {"alias S='; ' T='print t'\n"
       "S T",
       "t\n", 0, File | Input,
       "",
       ""},
      {"alias S=';' T='S print t'\n"
       "print a; T",
       "a\n"
       "t\n", 0, File | Input,
       "",
       ""},
      {"alias S=';;'\n"
       "case a in a) print x; S b) print y; S esac",
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias S=';;'\n"
       "case a in a) S b) print y; S esac",
       "", 0, File | Input,
       "",
       ""},
      {"alias S=';|'\n"
       "case a in a) print x; S a) print y; S esac",
       "x\n"
       "y\n", 0, File | Input,
       "",
       ""},
      {"alias S=';&'\n"
       "case a in a) print x; S b) print y;; esac",
       "x\n"
       "y\n", 0, File | Input,
       "",
       ""},
      {"alias S='\n"
       "'\n"
       "print a; S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S='\n"
       "print q'\n"
       "S",
       "q\n", 0, File | Input,
       "",
       ""},
      {"alias S=')'\n"
       "( print a; S",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S='('\n"
       "S print a )",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S='(('\n"
       "S 1 )); print $?",
       "0\n", 0, File | Input,
       "",
       ""},
      {"alias S='#'\n"
       "S print a\n"
       "print b",
       "b\n", 0, All,
       "",
       ""},
      {"alias S='; # c'\n"
       "print a; S print a\n"
       "print b",
       "a\n"
       "b\n", 0, All,
       "",
       ""},
      {"alias S='<o1'\n"
       "print k >o1\n"
       "S cat",
       "k\n", 0, File | Input,
       "",
       ""},
      {"alias S='>o1'\n"
       "S print a; cat o1",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=''\n"
       "print a; S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S='' T='S'\n"
       "print a; T print b; T",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=' ; '\n"
       "print a; S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "eval 'S print a'; eval 'print a; S'",
       "a\n"
       "a\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "{ print a; S } always { S print b; S }",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if true; then S fi; print $?",
       "0\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if true; then; fi; print $?",
       "0\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "print a\n"
       "S\n"
       "print b",
       "a\n"
       "b\n", 0, All,
       "",
       ""},
      {"alias -g S=';'\n"
       "print a; S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias -g S=';'\n"
       "S print b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S='; print x; }'\n"
       "{ print a; S",
       "a\n"
       "x\n", 0, File | Input,
       "",
       ""},
      {"alias S='; fi'\n"
       "if true; then print a; S",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "[[ a == a ]] S print b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S='&!'\n"
       "S print",
       "", 1, File | Input,
       "S:2: parse error near `&|'\n",
       "jfsh: parse error near `&|'\n"},
      {"alias S='&|'\n"
       "print a; S",
       "", 1, File | Input,
       "S:2: parse error near `&|'\n",
       "jfsh: parse error near `&|'\n"},
      {"alias S=';'\n"
       "S; S",
       "", 0, File | Input,
       "",
       ""},
      {"alias S=';;'\n"
       "{ S }",
       "", 1, File | Input,
       "S:2: parse error near `;;'\n",
       "jfsh: parse error near `;;'\n"},
      {"alias S='& print z'\n"
       "if true; then S fi",
       "", 1, All,
       "S:2: parse error near `&'\n",
       "jfsh: parse error near `&'\n"},
      {"alias S=';'\n"
       "until S true; S do S done; print ok",
       "ok\n", 0, All,
       "",
       ""},
      {"alias S=';'\n"
       "S if true; then print a; fi S print b",
       "", 1, All,
       "S:2: parse error near `S'\n",
       "jfsh: parse error near `S'\n"},
      {"alias S=';'\n"
       "function f { S print a; S } S f",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if true { S print a; S } else { S print b }",
       "", 1, All,
       "S:2: parse error near `}'\n",
       "jfsh: parse error near `}'\n"},
      {"alias S=';'\n"
       "\\S print a; 'S' print b",
       "", 127, All,
       "S:2: command not found: S\n"
       "S:2: command not found: S\n",
       "jfsh: command not found: S\n"
       "jfsh: command not found: S\n"},
      {"alias S=';'\n"
       "- S print a",
       "", 127, All,
       "S:2: command not found: S\n",
       "jfsh: command not found: S\n"},
      {"alias S=';'\n"
       "exec S print a; noglob S print b; command S print c",
       "", 127, All,
       "S:2: command not found: S\n",
       "jfsh: command not found: S\n"},
      {"alias S=';'\n"
       "; S print a",
       "a\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "print a; S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "S print b",
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S='; print q'\n"
       "print a S\n"
       "S",
       "a S\n"
       "q\n", 0, File | Input,
       "",
       ""},
      {"alias S=';;'\n"
       "case a in a) print x S esac",
       "", 1, All,
       "S:3: parse error near `\\n'\n",
       "jfsh: parse error near `\\n'\n"},
      {"alias N='&& print n'\n"
       "true N\n"
       "N",
       "", 1, File | Input,
       "S:3: parse error near `&&'\n",
       "jfsh: parse error near `&&'\n"},
      {"alias S=';'\n"
       "{ print a } S print b",
       "a\n"
       "b\n", 0, File | Input,
       "",
       ""},
      {"alias S=';'\n"
       "if true; then print a; S fi",
       "a\n", 0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// whence -a is content with one name found; `hash name=path` counts with no such
// file.
TEST(ShScriptsM20pp, WhenceAndHashedNames) {
  const Case cases[] = {
      {"whence -a print nosuch; print $?",
       "print\n"
       "0\n", 0, All,
       "",
       ""},
      {"whence -a nosuch print; print $?",
       "print\n"
       "0\n", 0, All,
       "",
       ""},
      {"whence -va nosuch print; print $?",
       "nosuch not found\n"
       "print is a shell builtin\n"
       "1\n", 0, All,
       "",
       ""},
      {"where print nosuch; print $?",
       "print: shell built-in command\n"
       "0\n", 0, All,
       "",
       ""},
      {"whence -m \"prin[t]\" \"nosu*\"; print $?",
       "print\n"
       "0\n", 0, All,
       "",
       ""},
      {"whence print nosuch; print $?",
       "print\n"
       "1\n", 0, All,
       "",
       ""},
      {"whence -a nosuch; print $?",
       "1\n", 0, All,
       "",
       ""},
      {"hash foo=/bar; command -v foo; print $?; whence -v foo; whence -c foo; "
       "whence -w foo; whence -p foo; print $?",
       "/bar\n"
       "0\n"
       "foo is hashed to /bar\n"
       "/bar\n"
       "foo: hashed\n"
       "1\n", 0, All,
       "",
       ""},
      {"hash foo=/nosuch/x; hash foo; print $?; hash -v foo; hash foo nosuch; print $?",
       "0\n"
       "foo=/nosuch/x\n"
       "1\n", 0, All,
       "S:hash:1: no such command: nosuch\n",
       "hash: no such command: nosuch\n"},
      {"hash foo=/bar; foo; print $?; hash | grep \"^foo=\"; whence foo",
       "127\n"
       "foo=/bar\n"
       "/bar\n", 0, All,
       "S:1: command not found: foo\n",
       "jfsh: command not found: foo\n"},
      {"hash foo=/bin/echo; foo a; whence -a foo; type foo",
       "a\n"
       "/bin/echo\n"
       "foo is hashed to /bin/echo\n", 0, All,
       "",
       ""},
      {"PATH=/bin; hash ls=/nosuch/ls; command -v ls; whence -p ls; whence -a ls",
       "/nosuch/ls\n"
       "/bin/ls\n"
       "/nosuch/ls\n"
       "/bin/ls\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Every emulation starts without `disable -p`; with -L, in the function only.
TEST(ShScriptsM20pp, EmulateTurnsPatternCharactersOn) {
  const Case cases[] = {
      {"disable -p '?'; emulate zsh; print a?; touch ab; print a?",
       "", 1, All,
       "S:1: no matches found: a?\n",
       "jfsh: no matches found: a?\n"},
      {"touch ab; disable -p '*'; print a*; f() { emulate -L zsh; print a*; }; f; "
       "print a*",
       "a*\n"
       "ab\n"
       "a*\n", 0, All,
       "",
       ""},
      {"touch ab; disable -p '*'; f() { emulate zsh; print a*; }; f; print a*",
       "ab\n"
       "ab\n", 0, All,
       "",
       ""},
      {"touch ab; disable -p '*'; f() { emulate -L sh; print a*; disable -p; }; f; "
       "disable -p; emulate -R zsh; disable -p",
       "ab\n"
       "'*'\n", 0, All,
       "",
       ""},
      {"disable -p '*'; emulate zsh -c 'disable -p; print x'; disable -p",
       "x\n"
       "'*'\n", 0, All,
       "",
       ""},
      {"disable -p '*' '?'; f() { emulate -L zsh; disable -p '['; disable -p; print -; "
       "}; f; disable -p",
       "'['\n"
       "\n"
       "'?' '*'\n", 0, All,
       "",
       ""},
      {"disable -p '*'; f() { setopt localoptions; emulate zsh; disable -p; print -; }; "
       "f; disable -p",
       "\n", 0, All,
       "",
       ""},
      {"disable -p '*'; f() { setopt localoptions localpatterns; enable -p '*'; "
       "disable -p '?'; }; f; disable -p",
       "'*'\n", 0, All,
       "",
       ""},
      {"disable -p '*'; emulate -l zsh >/dev/null; disable -p; emulate; disable -p; "
       "emulate -L zsh; disable -p",
       "'*'\n"
       "zsh\n"
       "'*'\n", 0, All,
       "",
       ""},
      {"disable -p '*'; f() { emulate -L zsh; }; f; disable -p; g() { emulate -L ksh; "
       "h; }; h() { disable -p; print -; }; g; disable -p",
       "'*'\n"
       "\n"
       "'*'\n", 0, All,
       "",
       ""},
      {"emulate zsh -c 'f() { disable -p; print a*; print -; }'; touch ab; "
       "disable -p '*'; f; print a*; disable -p",
       "ab\n"
       "\n"
       "ab\n", 0, All,
       "",
       ""},
      {"emulate zsh -c 'f() { disable -p; print - }'; disable -p '*'; f; disable -p",
       "\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Under POSIX_BUILTINS nothing after `exec` is a modifier; `{name}` before a
// redirection is a word after `repeat`.
TEST(ShScriptsM20pp, ExecNoglobAndRepeat) {
  const Case cases[] = {
      {"setopt posixbuiltins; exec noglob echo '*'",
       "", 127, All,
       "S:1: command not found: noglob\n",
       "jfsh: command not found: noglob\n"},
      // (Linux has no /usr/bin/command.)
      {"print '#!/bin/sh\\ncommand \"$@\"' >command; chmod +x command; PATH+=:.; "
       "setopt posixbuiltins; "
       "(exec noglob echo a*); echo $?; (exec command echo b); "
       "echo $?; (exec builtin echo c); echo $?; (exec nocorrect echo d); echo $?; "
       "(exec -a x noglob echo e); echo $?",
       "1\n"
       "b\n"
       "0\n"
       "127\n"
       "127\n"
       "127\n", 0, All,
       "S:1: no matches found: a*\n"
       "S:1: command not found: builtin\n"
       "S:1: command not found: nocorrect\n"
       "S:1: command not found: noglob\n",
       "jfsh: no matches found: a*\n"
       "jfsh: command not found: builtin\n"
       "jfsh: command not found: nocorrect\n"
       "jfsh: command not found: noglob\n"},
      {"emulate sh; print '#!/bin/sh\\ncommand \"$@\"' >command; chmod +x command; PATH+=:.; "
       "(exec noglob echo a*); echo $?; (exec command echo b); "
       "(exec exec echo c); echo $?",
       "127\n"
       "b\n"
       "127\n", 0, All,
       "S:1: command not found: noglob\n"
       "S:1: command not found: exec\n",
       "jfsh: command not found: noglob\n"
       "jfsh: command not found: exec\n"},
      {"(exec noglob echo a*); echo $?; (command noglob echo a*); echo $?",
       "a*\n"
       "0\n"
       "1\n", 0, All,
       "S:1: no matches found: a*\n",
       "jfsh: no matches found: a*\n"},
      {"repeat {fd}>x; do print a; done",
       "", 1, All,
       "S:1: parse error near `do'\n",
       "jfsh: parse error near `do'\n"},
      {"repeat {fd}>x; do",
       "", 1, All,
       "S:1: parse error near `do'\n",
       "jfsh: parse error near `do'\n"},
      {"repeat {fd}>x",
       "", 1, All,
       "S:1: bad math expression: illegal character: {\n",
       "jfsh: bad math expression: illegal character: {\n"},
      {"repeat 2 {fd}>x; do print a; done",
       "", 1, All,
       "S:1: parse error near `do'\n",
       "jfsh: parse error near `do'\n"},
      {"repeat >x; do print a; done",
       "", 1, All,
       "S:1: parse error near `>'\n",
       "jfsh: parse error near `>'\n"},
      {"repeat {fd} >x; do print a; done",
       "", 1, All,
       "S:1: parse error near `do'\n",
       "jfsh: parse error near `do'\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Not as zsh, on purpose.
TEST(ShScriptsM20pp, KeptDifferences) {
  const Case cases[] = {
      // (POSIX 2024; `condition expected: <` and 2 in zsh.)
      {"[ a \\< b ]; echo $?; [ b \\< a ]; echo $?; emulate sh\n"
       "[ a \\< b ]; echo $?; [ b \\< a ]; echo $?",
       "0\n1\n0\n1\n", 0, All, "", ""},
      // (0 in zsh, whose stage forgets the status when it has a tee.)
      {"{ false } >o2 | cat; print $pipestatus",
       "1 0\n", 0, All, "", ""},
      // (zsh's cat reads what it writes, for ever.)
      {"trap 'cat log' EXIT; { print a; exit 3 } >log",
       "a\n", 3, All, "", ""},
      {"( trap 'cat log' EXIT; { print a; exit 3 } >log ); print $?",
       "a\n3\n", 0, All, "", ""},
      // (zsh runs no EXIT trap a loop sets that is a stage of its own.)
      {"repeat 1 do trap 'print x' EXIT; print a; done >o2 | cat; cat o2",
       "a\nx\na\nx\n", 0, All, "", ""},
  };
  for (const auto& c : cases) expect_case(c);
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
