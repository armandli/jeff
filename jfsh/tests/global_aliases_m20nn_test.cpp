// M20 phase 20nn: global aliases wherever zsh's lexer expands them, the
// redirections a function is defined with, `command -p` under POSIX_BUILTINS,
// and the EXIT trap of an `exit` with redirections.  Expected values from zsh
// 5.9 (`zsh -f`).  Each script runs in the binary as a file, a -c string and
// standard input (a -c string is read before its aliases are set); the messages
// of a file and of standard input are compared too (`S` for the script's path).

#include <fcntl.h>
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

// The words of `for` and `select`, and what ends them.
TEST(GlobalAliasesM20nn, InForLoops) {
  const Case cases[] = {
      {"alias -g ...=../.. two='b c'\n"
       "for d in ... x; do print $d; done\n"
       "for d (a two) print $d\n"
       "for d in a two\n"
       "do print $d; done\n"
       "select d in a two; do print; break; done </dev/null; print $?",
       "../..\nx\na\nb\nc\na\nb\nc\n0\n", 0, File | Input,
       "1) a  2) b  3) c  \n?# \n",
       "1) a  2) b  3) c  \n?# \n"},
      {"alias -g L='x y; do print $d; done' go='; do' fin=done\n"
       "for d in L\n"
       "for d in 1 2 go print $d; fin",
       "x\ny\n1\n2\n", 0, File | Input,
       "",
       ""},
      {"alias -g n=x in=on\n"
       "for n in n; do print $n; done\n"
       "for a n in n 2; do print $a $n; done\n"
       "for i in \"n\" \\n 'n' n; do print $i; done",
       "\nx 2\nn\nn\nn\nx\n", 0, File | Input,
       "",
       ""},
      {"alias q=no\nfor i in q; do print $i; done\ncase q in q) print hit;; esac",
       "q\nhit\n", 0, File | Input,
       "",
       ""},
      {"alias -g n=6\n"
       "for ((i=n+1; i < 3; i++)); do print $i; done\n"
       "while print n; do break; done",
       "1\n2\n6\n", 0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// The word of `case` and its patterns.
TEST(GlobalAliasesM20nn, InCase) {
  const Case cases[] = {
      {"alias -g pat='a|b' w=b\n"
       "case a in pat) print hit;; esac\n"
       "case w in b) print word;; esac\n"
       "case b in (pat) print paren;; esac\n"
       "case b in x|w) print second;; esac",
       "hit\nword\nsecond\n", 0, File | Input,
       "",
       ""},
      {"alias -g e=esac s=';;'\ncase a in a) print one s b) print no;; e\nprint $?",
       "one\n0\n", 0, File | Input,
       "",
       ""},
      {"alias -g pat='a|b' p2='c)'\n"
       "case a in\n"
       "  pat) print hit;;\n"
       "esac\n"
       "case c in p2 print aliased;; esac\n"
       "case pat in 'a|b') print no;; *) print other;; esac",
       "hit\naliased\n", 1, File | Input,
       "S:6: parse error near `|'\n",
       "jfsh: parse error near `|'\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// The count of `repeat`, the words of `[[ ]]`, and redirections' files.
TEST(GlobalAliasesM20nn, InRepeatConditionsAndRedirections) {
  const Case cases[] = {
      {"alias -g n=2\n"
       "repeat n print x\n"
       "[[ n == 2 ]] && print eq\n"
       "[[ 2 = n ]] && print right\n"
       "[[ ! n -eq 2 ]] || print not\n"
       "[[ (n == 2) && -n n ]] && print group",
       "x\nx\neq\nright\nnot\ngroup\n", 0, File | Input,
       "",
       ""},
      {"alias -g f=out.txt P='o*' Z='-f out.txt'\n"
       "print a >f; print b >>f; cat <f; cat <<<f; ls\n"
       "[[ -f f ]] && print is\n"
       "[[ out.txt == P ]] && print pattern\n"
       "[[ Z ]] && print test",
       "a\nb\nout.txt\nout.txt\nis\npattern\ntest\n", 0, File | Input,
       "",
       ""},
      {"alias -g E=END\ncat <<E\nbody E\nE\nprint after",
       "body E\nE\nprint after\n", 0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A function's name and an anonymous function's arguments.
TEST(GlobalAliasesM20nn, InFunctionDefinitions) {
  const Case cases[] = {
      {"alias -g n=foo b='{ print body; }'\n"
       "function n { print in $0; }\n"
       "foo\n"
       "() { print $1 $#; } n n\n"
       "function g b\n"
       "g",
       "in foo\nfoo 2\nbody\n", 0, File | Input,
       "",
       ""},
      {"alias -g n=foo\nn() { print q; }\nfoo; print $?\n{ time print n } 2>/dev/null",
       "", 1, File,
       "S:2: defining function based on alias `n'\nS:2: parse error near `()'\n",
       nullptr},
      {"alias -g n=foo\nn() { print q; }\nfoo; print $?\n{ time print n } 2>/dev/null",
       "127\nfoo\n", 0, Input,
       nullptr,
       "jfsh: defining function based on alias `n'\n"
       "jfsh: parse error near `()'\n"
       "jfsh: command not found: foo\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// What an alias in an array may hold: a quote, a comment, the `)`.
TEST(GlobalAliasesM20nn, InArrays) {
  const Case cases[] = {
      {"alias -g cl=')'\n"
       "a=(x cl; print $a\n"
       "b=(1\n"
       "2 cl; print $#b; typeset c=(3 cl; print $c",
       "x\n2\n3\n", 0, File | Input,
       "",
       ""},
      {"alias -g cm='# note'\na=(x cm)\ny)\nprint $a",
       "x y\n", 0, File | Input,
       "",
       ""},
      {"alias -g q=\"'\"\na=(x q)\nprint no",
       "", 1, File | Input,
       "S:4: unmatched '\n",
       "jfsh: unmatched '\n"},
      {"alias -g G='| cat'\na=(a () b)",
       "", 1, File | Input,
       "S:2: parse error near `()'\n",
       "jfsh: parse error near `()'\n"},
      {"alias -g n='1 2' o='n 3' d='[k]=v'\n"
       "a=(o \"n\" $(print n)); print $#a $a\n"
       "typeset -A h=(d); print $h[k]\n"
       "a+=(n); print $#a",
       "6 1 2 3 n 1 2\nv\n8\n", 0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Quoted words, NO_ALIASES, and an alias that names itself.
TEST(GlobalAliasesM20nn, WhereNoneExpand) {
  const Case cases[] = {
      {"alias -g n='n x' y=z z=y\n"
       "print n\n"
       "for i in n; do print $i; done\n"
       "print y z\n"
       "a=(n y); print $a",
       "n x\nn\nx\ny z\nn x y\n", 0, File | Input,
       "",
       ""},
      {"alias -g n=x\n"
       "unsetopt aliases\n"
       "for i in n; do print $i; done; [[ n == x ]] || print no\n"
       "setopt aliases\n"
       "for i in n; do print $i; done",
       "n\nno\nx\n", 0, File | Input,
       "",
       ""},
      {"alias -g n=x\n"
       "f() { for i in n; do print $i; done; }\n"
       "unalias n\n"
       "f; for i in n; do print $i; done\n"
       "functions f",
       "x\nx\nf () {\n\tfor i in x\n\tdo\n\t\tprint $i\n\tdone\n}\n", 0, File | Input,
       "S:unalias:3: no such hash table element: x\n",
       "unalias: no such hash table element: x\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Text read after the alias is set: an eval, `$(…)`, a sourced file, a -c string.
TEST(GlobalAliasesM20nn, InAnEvalAndASubstitution) {
  const Case cases[] = {
      {"alias -g n='x y' pat='a|b'\n"
       "eval 'for i in n; do print $i; done; a=(n); print $#a; case a in pat) print hit;; esac'\n"
       "print 'for i in n; do print $i; done; [[ n == q ]] || print no' >s; . ./s 2>/dev/null\n"
       "mkdir d; print 'print n' >d/ff; print 'print n' >d/gg; "
       "fpath=($PWD/d); autoload ff; autoload -U gg; ff; gg",
       "x\ny\n2\nhit\nx y\nn\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A function's own redirections are the command's: where they fail the function
// isn't entered, the message is the caller's, and every cleanup runs.
TEST(GlobalAliasesM20nn, AFunctionsRedirectionsFail) {
  const Case cases[] = {
      {"f() { x=1; } 2>/no/such\ntrap 'print bye $?' EXIT\nset -e\nf\nprint no",
       "bye 1\n", 1, All,
       "S:4: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: /no/such\n"},
      {"f() { print in; } <nosuch\n"
       "zshexit() { print hook $?; }\n"
       "trap 'print bye $?' EXIT\n"
       "f; print $?\n"
       "{ f } always { print always $? }\n"
       "g() { trap 'print g $?' EXIT; set -e; f; print no }\n"
       "g",
       "1\nalways 1\ng 1\n", 1, All,
       "S:4: no such file or directory: nosuch\n"
       "S:5: no such file or directory: nosuch\n"
       "g: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "g: no such file or directory: nosuch\n"},
      {"f() { print in; } >>/no/such\n"
       "f 2>&1; print $?\n"
       "g() {\n"
       "  f\n"
       "}\n"
       "{ g } 2>&1\n"
       "f || print or; (f) || print sub",
       "1\ng:1: no such file or directory: /no/such\nor\nsub\n", 0, All,
       "S:2: no such file or directory: /no/such\n"
       "S:7: no such file or directory: /no/such\n"
       "S:7: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: /no/such\n"
       "jfsh: no such file or directory: /no/such\n"
       "jfsh: no such file or directory: /no/such\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Not as zsh, on purpose: there a function's own redirections are made with
// the call's, expanded in the caller, and under MULTIOS both files (or a
// pipe) get the output.  Here they take the place of the call's, inside the
// function.
TEST(GlobalAliasesM20nn, AFunctionsRedirectionsWork) {
  const Case cases[] = {
      {"f() { print in $1; print e >&2; } >own\n"
       "f 1 >call; cat own; print -n - >>call; cat call; print\n"
       "f 2 | cat; cat own; f 3 2>&1 >/dev/null | cat",
       "in 1\n\nin 2\ne\n", 0, All,
       "e\ne\n",
       "e\ne\n"},
      {"f() { print in $2; } >\"$1\"\n"
       "set -- out; f arg x; cat arg\n"
       "g() { print $#; read v; print $v; } <<<\"$# x\"\n"
       "g a b\n"
       "x=file; h() { local x=no; print h; } >$x\n"
       "h; ls",
       "in x\n2\n2 x\narg\nfile\n", 0, All,
       "",
       ""},
      {"f() { print in; return 3; } >o\n"
       "f; print $?; noglob f; eval f; cat o\n"
       "v=$(f); print \"[$v]\"; x=1 f; cat o",
       "3\nin\n[]\nin\n", 0, All,
       "",
       ""},
      {"log() { print \"$@\" } >>x.log > >(sed s/^/P:/)\n"
       "log b | cat; log a >o2; cat x.log o2\n"
       "g() { print m1 } >o1 > >(cat); g >o3; cat o1 o3",
       "b\nP:b\na\nP:a\nm1\nm1\n", 0, All,
       "",
       ""},
      {"main() { exec 3>&1 4>&2; print work; print -u4 warn } >>log 2>&1\n"
       "main | cat; cat log\n"
       "f() { exec 3>&1; print -u3 a } >>l2; f | cat; cat l2",
       "work\nwarn\na\n", 0, All,
       "",
       ""},
      {"f() { print -u2 m1; print m2 } >o3\n"
       "f <<<x |& cat; cat o3; f >o4 |& cat; cat o3 o4\n"
       "unsetopt multios\n"
       "h() { print -u2 m1; print m2 } 2>>o5; h |& cat; cat o5",
       "m1\nm2\nm1\nm2\nm1\nm2\nm1\n", 0, All,
       "",
       ""},
      {"exec 5>&-; g() { print in } >nz*\n"
       "g >&5; print on $?\n"
       "f() { print keep } >>log; f | true; cat log",
       "on 1\nkeep\n", 0, All,
       "S:2: 5: bad file descriptor\n",
       "jfsh: 5: bad file descriptor\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// `command -p` runs a builtin as `command` does.
TEST(GlobalAliasesM20nn, CommandPUnderPosixBuiltins) {
  const Case cases[] = {
      {"emulate sh\n"
       "command -p :; echo $?\n"
       "command -p export x=1; echo $? $x\n"
       "command -p eval 'echo hi'\n"
       "command -p set -- a b; echo $*\n"
       "command -p . /nosuch; echo $?\n"
       "command -p shift 9; echo $?\n"
       "command -p test 1 = 1; echo $?",
       "0\n0 1\nhi\na b\n127\n1\n0\n", 0, All,
       "S:.:6: no such file or directory: /nosuch\n"
       "S:shift:7: shift count must be <= $#\n",
       ".: no such file or directory: /nosuch\nshift: shift count must be <= $#\n"},
      {"emulate sh\n"
       "f() { command -p return 3; echo no; }; f; echo $?\n"
       "command -p nosuchcmd; echo $?\n"
       "ls() { echo fn; }; command -p ls /nosuch/x 2>/dev/null || echo real\n"
       "PATH=/nosuch; command -p cat </dev/null; echo $?\n"
       "command -pv :\n"
       "command -p exit 4",
       "3\n127\nreal\n0\n:\n", 4, All,
       "S:3: command not found: nosuchcmd\n",
       "jfsh: command not found: nosuchcmd\n"},
      {"command -p :; print $?\ncommand -p . /nosuch; print $?",
       "127\n127\n", 0, All,
       "S:1: command not found: :\nS:2: command not found: .\n",
       "jfsh: command not found: :\njfsh: command not found: .\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// Not as zsh, on purpose: there the EXIT trap and zshexit of an `exit` with
// redirections write where it does, so one that prints that file reads what
// it writes for ever.  Here they write to the shell's own output.
TEST(GlobalAliasesM20nn, ExitWithARedirectionLeavesOnce) {
  const Case cases[] = {
      {"trap 'cat log; print bye' EXIT\n{ print a; exit 3 } >log",
       "a\nbye\n", 3, All,
       "",
       ""},
      {"trap 'cat log; print bye' EXIT\nf() { print a; exit 3 } >log\nf",
       "a\nbye\n", 3, All,
       "",
       ""},
      {"zshexit() { cat log; print hook }\nf() { print a; exit 3 } >log >log2\nf >log3; print no",
       "a\nhook\n", 3, All,
       "",
       ""},
      {"( trap 'cat log; print bye' EXIT; f() { print a; exit 3 } >log; f ); print $?\n"
       "print b >log; ( trap 'cat log' EXIT; exit 4 >>log ); print $?",
       "a\nbye\n3\nb\n4\n", 0, All,
       "",
       ""},
      {"f() { zshexit() { cat log; print hook }; print a; exit 3 } >log\n"
       "f | cat\n"
       "f & wait $!; print $?",
       "a\nhook\na\nhook\n3\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Nor, on purpose, does the EXIT trap a function sets itself write to its own
// redirections: they end with its body.
TEST(GlobalAliasesM20nn, AFunctionsExitTrapAndItsRedirections) {
  const Case cases[] = {
      {"f() { trap 'cat log; print bye' EXIT; print a; return 3 } >log\n"
       "f; print $?\n"
       "f >l2; print $?; cat l2",
       "a\nbye\n3\n3\na\nbye\n", 0, All,
       "",
       ""},
      {"f() { trap 'cat log' EXIT; print a; exit 3 } >log; f",
       "a\n", 3, All,
       "",
       ""},
      {"f() { TRAPEXIT() { cat log }; print a } >log\n"
       "f; f | cat; f & wait",
       "a\na\na\n", 0, All,
       "",
       ""},
      {"f() { trap 'cat log' EXIT; print a; print ${x?no}; print b } >log\n"
       "f",
       "a\n", 1, All,
       "f: x: no\n",
       nullptr},
      {"f() { trap 'print bye >&2' EXIT; print e >&2 } >log 2>&1\n"
       "f |& cat; f 2>l2; cat l2",
       "bye\nbye\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// `noglob` isn't for the redirections, the command's or the function's.
TEST(GlobalAliasesM20nn, NoglobAndRedirections) {
  const Case cases[] = {
      {": >a.x; f() { print $1 } >*.x\n"
       "noglob f *; ls; cat a.x\n"
       "noglob print hi * >*.x; ls; cat a.x",
       "a.x\n*\na.x\nhi *\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// An assignment isn't a file for a suffix alias.
TEST(GlobalAliasesM20nn, SuffixAliasesAndAssignments) {
  const Case cases[] = {
      {"alias -s txt=print\n"
       "f=notes.txt; print \"[$f]\"\n"
       "f+=b.txt g=c.txt; print $f $g; a[2]=q.txt; print $a\n"
       "typeset -A h; h[k=1]=v.txt; print $h; 1=p.txt; print $1\n"
       "./v=x.txt; notes.txt a; f=1.txt notes.txt",
       "[notes.txt]\nnotes.txtb.txt c.txt\nq.txt\nv.txt\np.txt\n"
       "./v=x.txt\nnotes.txt a\nnotes.txt\n",
       0, File | Input,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// Values with an alias's `case` in their `$(…)`, one after another and one in
// another: each ends where it was read to.
TEST(GlobalAliasesM20nn, ManyValuesWithACaseFromAnAlias) {
  const Case cases[] = {
      {"alias c1='case x in'\n"
       "bad=0\n"
       "for ((i = 0; i < 400; i++)); do\n"
       "  v=\"\\$(c1 x) print $i;; esac)-\\$(print ')$i')\"\n"
       "  w=\"\\$(c1 x) print in;; esac; print \\${(e)v})\"\n"
       "  [[ ${(e)v} == \"$i-)$i\" ]] || ((++bad))\n"
       "  (( i % 50 )) || [[ ${(e)w} == $'in\\n'\"$i-)$i\" ]] || ((++bad))\n"
       "done\n"
       "print $bad ${(e)v}",
       "0 399-)399\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// At a prompt a command goes on over the lines as its aliases say, and
// HIST_REDUCE_BLANKS closes up the words as they were typed.
TEST(GlobalAliasesM20nn, AtAPrompt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("HISTSIZE=50; setopt histreduceblanks; alias -g n='x y' cl=')' go='; do'");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("for i in n go print $i-");
  ASSERT_TRUE(sh.expect("for> ")) << sh.out;
  sh.line("done");
  EXPECT_TRUE(sh.expect("\r\nx-\r\ny-\r\n")) << sh.out;
  sh.line("a=(1   n");
  ASSERT_TRUE(sh.expect("array> ")) << sh.out;
  sh.line("n   cl;   print   $#a:$a");
  EXPECT_TRUE(sh.expect("5:1 x y x y\r\n")) << sh.out;
  sh.line("b=(n    m)   c=(  )");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print -r -- \"<$(fc -ln -2 -1)>\"");
  EXPECT_TRUE(sh.expect("<a=(1 n\\nn cl; print $#a:$a\r\nb=(n m) c=( )>\r\n")) << sh.out;
}

// A function typed at a prompt and compiled from there keeps the `#` of its
// `$(…)` in the .zwc file, for the autoload that reads it.
TEST(GlobalAliasesM20nn, CompiledFunctionsKeepTheirReading) {
  TempDir dir;
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("cd " + dir.path.string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("typed() { print -r -- $(print a # b)- }; zcompile -c typed typed; unfunction typed");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("fpath=($PWD); autoload typed; typed; ls");
  EXPECT_TRUE(sh.expect("\r\na # b-\r\ntyped.zwc\r\n")) << sh.out;
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
