// M20 phase 20mm: failing redirections and builtins under sh and ksh, and what
// was left at the prompt; aliases in arrays and in the `$(…)`s of values.
// Expected values from zsh 5.9 (`zsh -f`).  Each script runs in the binary as a
// file, a -c string and standard input; the messages of a file and of standard
// input are compared too (`S` for the script's path).

#include <fcntl.h>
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

// Under POSIX_BUILTINS the redirection of a command that is one alone may fail
// without ending the shell, and so may that of a builtin whose name an expansion
// before it hid from the first look at the words.
TEST(PromptErrorsM20mm, LoneRedirectionsUnderSh) {
  const Case cases[] = {
      {"emulate sh\n"
       "<nosuch\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:2: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate ksh\n"
       ">/no/such\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:2: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: /no/such\n"},
      {"emulate sh\n"
       "if <nosuch; then print y; else print n; fi\n"
       "f() { <nosuch; print in $?; }; f; print o\n"
       "( <nosuch; print in $? ); print o $?\n"
       "eval '<nosuch'; print o $?\n"
       "<nosuch || print or\n"
       "x=$(<nosuch; print a); print $x\n"
       "while <nosuch; do :; done; print $?\n"
       "! <nosuch; print $?",
       "n\n"
       "in 1\n"
       "o\n"
       "in 1\n"
       "o 0\n"
       "o 1\n"
       "or\n"
       "a\n"
       "0\n"
       "0\n", 0, All,
       "S:2: no such file or directory: nosuch\n"
       "f: no such file or directory: nosuch\n"
       "S:4: no such file or directory: nosuch\n"
       "S:5: no such file or directory: nosuch\n"
       "S:6: no such file or directory: nosuch\n"
       "S:7: no such file or directory: nosuch\n"
       "S:8: no such file or directory: nosuch\n"
       "S:9: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"
       "f: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "{ <nosuch; print b $?; } 2>/dev/null | cat\n"
       "print c $?",
       "b 1\n"
       "c 0\n", 0, All,
       nullptr,
       nullptr},
      {"print '<nosuch\\nprint in $?' >lib\n"
       "emulate sh\n"
       ". ./lib; print o $?",
       "in 1\n"
       "o 0\n", 0, All,
       "./lib:1: no such file or directory: nosuch\n",
       "./lib:1: no such file or directory: nosuch\n"},
      {"setopt posixbuiltins\n"
       "<nosuch\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:2: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"setopt posixbuiltins\n"
       "NULLCMD=:\n"
       "READNULLCMD=eval\n"
       "<nosuch\n"
       ">/no/such\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:4: no such file or directory: nosuch\n"
       "S:5: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: /no/such\n"},
      {"emulate sh\n"
       "trap 'print bye $?' EXIT\n"
       "<nosuch\n"
       "print after $?",
       "after 1\n"
       "bye 0\n", 0, All,
       "S:3: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "e=\n"
       "$e : <nosuch\n"
       "print one $?\n"
       "command : <nosuch\n"
       "print three $?\n"
       "{ print a; } <nosuch\n"
       "print four $?\n"
       "<nosuch cat\n"
       "print five $?\n"
       "x=1 <nosuch\n"
       "print six $? $x\n"
       "echo a | <nosuch\n"
       "print seven $?",
       "one 1\n"
       "three 1\n"
       "four 1\n"
       "five 1\n"
       "six 1\n"
       "seven 1\n", 0, All,
       "S:3: no such file or directory: nosuch\n"
       "S:5: no such file or directory: nosuch\n"
       "S:7: no such file or directory: nosuch\n"
       "S:9: no such file or directory: nosuch\n"
       "S:11: no such file or directory: nosuch\n"
       "S:13: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "jfsh: no such file or directory: nosuch\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A special builtin's still ends it, or the subshell it is in.
TEST(PromptErrorsM20mm, RedirectionsThatEndSh) {
  const Case cases[] = {
      {"emulate sh\n"
       ": <nosuch\n"
       "print after",
       "", 1, All,
       "S:2: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "exec <nosuch\n"
       "print after",
       "", 1, All,
       "S:2: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "f() { : <nosuch; print in; }\n"
       "f\n"
       "print after",
       "", 1, All,
       "f: no such file or directory: nosuch\n",
       "f: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "( : <nosuch; print in ); print o $?",
       "o 1\n", 0, All,
       "S:2: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "set -e\n"
       "<nosuch\n"
       "print after",
       "", 1, All,
       "S:3: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "trap 'print bye $?' EXIT\n"
       "export x=1 >/no/such\n"
       "print after",
       "", 1, All,
       "S:3: no such file or directory: /no/such\n",
       "jfsh: no such file or directory: /no/such\n"},
      {"emulate sh\n"
       "e=\n"
       "$e exec <nosuch\n"
       "print after",
       "", 1, All,
       "S:3: no such file or directory: nosuch\n",
       "jfsh: no such file or directory: nosuch\n"},
      {"emulate sh\n"
       "readonly R=1\n"
       "e=\n"
       "R=2 $e :\n"
       "print after",
       "", 1, All,
       "S:4: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A stage of a pipeline ended by `.` of no file has the status 127.
TEST(PromptErrorsM20mm, AMissingFileUnderSh) {
  const Case cases[] = {
      {"emulate sh\n"
       "echo x | . /nosuch; print $?\n"
       "echo x | command . /nosuch; print $?\n"
       ". /nosuch | cat; print $?\n"
       "(. /nosuch); print $?\n"
       "(echo a | . /nosuch); print $?\n"
       "(echo a | . /nosuch; print b $?); print $?\n"
       "x=$(echo a | . /nosuch); print $?\n"
       "echo a | . /nosuch & wait $!; print $?",
       "127\n"
       "127\n"
       "0\n"
       "1\n"
       "1\n"
       "b 127\n"
       "0\n"
       "1\n"
       "127\n", 0, All,
       nullptr,
       nullptr},
      {"emulate sh\n"
       "echo x | { print a; . /nosuch; }; print $?\n"
       "echo x | : <nosuch; print $?\n"
       "echo x | export 1x=3; print $?\n"
       "echo x | eval '('; print $?",
       "a\n"
       "1\n"
       "1\n"
       "1\n"
       "1\n", 0, All,
       "S:.:2: no such file or directory: /nosuch\n"
       "S:3: no such file or directory: nosuch\n"
       "S:export:4: not an identifier: 1x\n"
       "S:1: parse error near `('\n",
       ".: no such file or directory: /nosuch\n"
       "jfsh: no such file or directory: nosuch\n"
       "export: not an identifier: 1x\n"
       "jfsh: parse error near `('\n"},
      {"emulate sh\n"
       ". /nosuch\n"
       "print after",
       "", 1, All,
       "S:.:2: no such file or directory: /nosuch\n",
       ".: no such file or directory: /nosuch\n"},
      {"emulate sh\n"
       "e=\n"
       "trap 'print bye $?' EXIT\n"
       "$e . /nosuch\n"
       "print after",
       "bye 127\n", 127, File | Input,
       "S:.:4: no such file or directory: /nosuch\n",
       ".: no such file or directory: /nosuch\n"},
      {"emulate sh\n"
       "e=\n"
       "trap 'print bye $?' EXIT\n"
       "$e . /nosuch\n"
       "print after",
       "", 127, String,
       "",
       ""},
      {"emulate sh\n"
       "command . /nosuch\n"
       "print after $?",
       "after 127\n", 0, All,
       "S:.:2: no such file or directory: /nosuch\n",
       ".: no such file or directory: /nosuch\n"},
      {"echo x | . /nosuch; print $?\n"
       ". /nosuch; print $?",
       "127\n"
       "127\n", 0, All,
       "/nosuch:.:1: no such file or directory: /nosuch\n"
       "/nosuch:.:2: no such file or directory: /nosuch\n",
       ".: no such file or directory: /nosuch\n"
       ".: no such file or directory: /nosuch\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// The elements of an array are words of the line, whose global aliases are expanded.
TEST(PromptErrorsM20mm, GlobalAliasesInArrays) {
  const Case cases[] = {
      {"alias -g two=\"2 3\"\n"
       "a=(x two)\n"
       "print -r -- $#a $a\n"
       "typeset b=(two) c=(one\n"
       "two # note\n"
       "'two' \"two\" \\two t$x)\n"
       "print -r -- $#b $#c $c\n"
       "f() { a=(two two); print $#a; }; f",
       "3 x 2 3\n"
       "2 7 one 2 3 two two two t\n"
       "4\n", 0, File | Input,
       "",
       ""},
      {"alias -g two=\"2 3\"\n"
       "a=(x two)\n"
       "print -r -- $#a $a\n"
       "typeset b=(two) c=(one\n"
       "two # note\n"
       "'two' \"two\" \\two t$x)\n"
       "print -r -- $#b $#c $c\n"
       "f() { a=(two two); print $#a; }; f",
       "2 x two\n"
       "1 6 one two two two two t\n"
       "2\n", 0, String,
       "",
       ""},
      {"alias -g two=\"2 3\"\n"
       "typeset -A h\n"
       "h=(k0 two)\n"
       "print after",
       "", 1, File | Input,
       "S:3: bad set of key/value pairs for associative array\n",
       "jfsh: bad set of key/value pairs for associative array\n"},
      {"alias -g two=\"2 3\"\n"
       "typeset -A h\n"
       "h=(k0 two)\n"
       "print after",
       "after\n", 0, String,
       "",
       ""},
      {"alias -g two=\"2 3\"\n"
       "typeset -A h\n"
       "h=([k]=two two two); print -r -- \"${h[k]}\" ${(kv)#h}",
       "", 1, All,
       "S:3: bad [key]=value syntax for associative array\n",
       "jfsh: bad [key]=value syntax for associative array\n"},
      {"alias two=\"2 3\"\n"
       "a=(x two); print $#a",
       "2\n", 0, All,
       "",
       ""},
      {"alias -g two=\"2 3\"\n"
       "setopt noaliases\n"
       "eval 'a=(x two); print $#a'\n"
       "unalias two; eval 'a=(two); print $#a'",
       "2\n"
       "1\n", 0, All,
       "",
       ""},
      {"alias -g bad='a & b'\n"
       "a=(x bad)\n"
       "print after $#a",
       "", 1, File,
       "S:2: parse error near `&'\n",
       ""},
      {"alias -g bad='a & b'\n"
       "a=(x bad)\n"
       "print after $#a",
       "after 2\n", 0, String,
       "",
       ""},
      {"alias -g bad='a & b'\n"
       "a=(x bad)\n"
       "print after $#a",
       "after 0\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// `autoload +X` loads nothing where the function is there, status 1.
TEST(PromptErrorsM20mm, LoadingADefinedFunction) {
  const Case cases[] = {
      {"f() { :; }\n"
       "autoload +Xm f; print $?\n"
       "autoload +X f; print $?\n"
       "autoload -m f; print $?",
       "1\n"
       "1\n"
       "f () {\n"
       "\t:\n"
       "}\n"
       "0\n", 0, All,
       "",
       ""},
      {"print 'print hi' >zz\n"
       "fpath=(.)\n"
       "autoload zz\n"
       "autoload +Xm zz; print $?\n"
       "autoload +Xm zz; print $?\n"
       "zz",
       "0\n"
       "1\n"
       "hi\n", 0, All,
       "",
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A negative length is told with the offset as it was given, past the end too.
TEST(PromptErrorsM20mm, LengthsPastTheEnd) {
  const Case cases[] = {
      {"print ${@:5:-1}\n"
       "print after",
       "", 1, All,
       "S:1: substring expression: -1 < 4\n",
       "jfsh: substring expression: -1 < 4\n"},
      {"set -- a b c\n"
       "print ${@:2:-1}\n"
       "print ${@:5:-1}",
       "b\n", 1, All,
       "S:3: substring expression: 2 < 4\n",
       "jfsh: substring expression: 2 < 4\n"},
      {"a=(1 2 3)\n"
       "print ${a:5:-1}",
       "", 1, All,
       "S:2: substring expression: 2 < 5\n",
       "jfsh: substring expression: 2 < 5\n"},
      {"a=(1 2 3)\n"
       "print ${a:-1:-3}",
       "1 2 3\n", 0, All,
       "",
       ""},
      {"emulate ksh\n"
       "a=(1 2 3)\n"
       "print ${a[@]:5:-1}",
       "", 1, All,
       "S:3: substring expression: 2 < 5\n",
       "jfsh: substring expression: 2 < 5\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A second word in a condition is the one the error names, a keyword too.
TEST(PromptErrorsM20mm, TwoWordsInACondition) {
  const Case cases[] = {
      {"[[ a\n"
       "if [[ ! -f b ]]; then\n"
       "print x\n"
       "fi",
       "", 1, File | String,
       "S:2: condition expected: if\n",
       ""},
      {"[[ a\n"
       "if [[ ! -f b ]]; then\n"
       "print x\n"
       "fi",
       "x\n", 1, Input,
       "",
       "jfsh: condition expected: if\n"
       "jfsh: parse error near `fi'\n"},
      {"[[ a\n"
       "print y",
       "", 1, All,
       "S:3: condition expected: print\n",
       "jfsh: condition expected: print\n"},
      {"[[ a\n"
       "]]\n"
       "print y $?",
       "y 0\n", 0, All,
       "",
       ""},
      {"[[ ! a\n"
       "if x ]]; then",
       "", 1, All,
       "S:2: condition expected: if\n",
       "jfsh: condition expected: if\n"},
      {"[[ a\n"
       "! x ]]",
       "", 1, All,
       "S:2: parse error near `!'\n",
       "jfsh: parse error near `!'\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `$(…)` in the text of (e), or of a prompt under PROMPT_SUBST, ends where it
// does with the aliases there are.
TEST(PromptErrorsM20mm, CaseFromAnAliasInAValue) {
  const Case cases[] = {
      {"alias c1='case x in'\n"
       "v='$(c1 x) print hit;; esac)'\n"
       "print -r -- \"${(e)v}\" ${(e)v}\n"
       "v='a \"$(c1 x) print one;; esac)\" ${:-$(c1 x) print two;; esac)} "
       "$(( $(c1 x) print 3;; esac) + 1 ))'\n"
       "print -r -- \"${(e)v}\"\n"
       "a=(\"$v\" '$(print four)')\n"
       "print -rl -- \"${(e)a[@]}\"\n"
       "unalias c1\n"
       "v='$(print a) b)'; print -r -- \"${(e)v}\"",
       "hit hit\n"
       "a \"one\" two 4\n"
       "a \"one\" two 4\n"
       "four\n"
       "a b)\n", 0, All,
       "",
       ""},
      {"alias c1='case x in'\n"
       "setopt promptsubst\n"
       "v='$(c1 x) print hit;; esac)-%#'\n"
       "print -P -- $v\n"
       "print -r -- \"${(%%)v}\"\n"
       "PS4='$(c1 x) print hit;; esac)+ '\n"
       "set -x\n"
       ": x",
       "hit-%\n"
       "hit-%\n", 0, All,
       "hit+ : x\n",
       "hit+ : x\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `#` at a prompt starts no comment without INTERACTIVE_COMMENTS, in a
// `$(…)`, a backquote or an array neither.
TEST(PromptErrorsM20mm, CommentsInSubstitutionsAtAPrompt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("print $(print # )-$(print a # b)-\"$(print c # d)\"-`print e # f`-");
  EXPECT_TRUE(sh.expect("#-a # b-c # d-e # f-\r\n")) << sh.out;
  sh.line("x=(a # b) y=$(print $(print n # m) # k); print $#x-$y-");
  EXPECT_TRUE(sh.expect("3-n # m # k-\r\n")) << sh.out;
  sh.line("f() { print $(print in # f); }; f; unfunction f");
  EXPECT_TRUE(sh.expect("in # f\r\n")) << sh.out;
  sh.line("setopt interactivecomments");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("print $(print a # b)");
  ASSERT_TRUE(sh.expect("cmdsubst> ")) << sh.out;
  sh.line(")-");
  EXPECT_TRUE(sh.expect("a-\r\n")) << sh.out;
}

// A function's `$(…)` stays as it was read, whatever text like it is read later:
// one of a sourced file with comments, one typed at the prompt without.
TEST(PromptErrorsM20mm, FunctionsKeepTheirReading) {
  TempDir dir;
  {
    s::ofstream{dir.path / "lib"} << "show() { print -r -- $#:$1:$2 }\n"
                                     "clean() { show $(print a # b)\n) }\n";
  }
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line(". " + (dir.path / "lib").string());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("clean");
  EXPECT_TRUE(sh.expect("1:a:\r\n")) << sh.out;
  sh.line("typed() { show $(print a # b) }; functions -c typed copied");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("typed; clean; copied");
  EXPECT_TRUE(sh.expect("3:a:#\r\n1:a:\r\n3:a:#\r\n")) << sh.out;
  sh.line(". " + (dir.path / "lib").string() + "; typed; clean; functions typed");
  EXPECT_TRUE(sh.expect("3:a:#\r\n1:a:\r\ntyped () {\r\n\tshow $(print a # b)\r\n}\r\n"))
      << sh.out;
}

// What `r` and `fc -s` run again is read as the line was.
TEST(PromptErrorsM20mm, LinesRunAgainHaveNoComments) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("print -r -- $(print a # b)-");
  ASSERT_TRUE(sh.expect("\r\na # b-\r\n")) << sh.out;
  sh.line("r");
  EXPECT_TRUE(sh.expect("\r\na # b-\r\n")) << sh.out;
  sh.line("print -r -- c # d");
  ASSERT_TRUE(sh.expect("\r\nc # d\r\n")) << sh.out;
  sh.line("fc -s");
  EXPECT_TRUE(sh.expect("\r\nc # d\r\n")) << sh.out;
}

// VERBOSE shows each line as it is read.
TEST(PromptErrorsM20mm, VerboseAtAPrompt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("PS1='P> '; unsetopt promptsp zle; setopt verbose");
  ASSERT_TRUE(sh.expect("P> ")) << sh.out;
  sh.line("if true; then");
  EXPECT_TRUE(sh.expect("\r\nif true; then\r\nthen> ")) << sh.out;
  sh.line("print a$((1+1)); fi");
  EXPECT_TRUE(sh.expect("\r\nprint a$((1+1)); fi\r\na2\r\nP> ")) << sh.out;
}

// A paste of several lines counts them all in $LINENO.
TEST(PromptErrorsM20mm, LineNumbersAfterAPaste) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("\x1b[200~{\nprint pasted\n}\x1b[201~");
  ASSERT_TRUE(sh.expect("pasted\r\n")) << sh.out;
  sh.line("print line-$LINENO");
  EXPECT_TRUE(sh.expect("line-4\r\n")) << sh.out;
}

// Ctrl-D on an empty line at PS2 runs its widget and ends nothing.
TEST(PromptErrorsM20mm, CtrlDAtPS2) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("w() { LBUFFER+=\"print wid; \" }; zle -N w; bindkey '^D' w");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("if true; then");
  ASSERT_TRUE(sh.expect("then> ")) << sh.out;
  sh.send("\x04");
  sh.line("fi");
  EXPECT_TRUE(sh.expect("\r\nwid\r\n")) << sh.out;
}

// Without the line editor a Ctrl-C at PS2 drops the command, with the line
// under way.
TEST(PromptErrorsM20mm, CtrlCAtPS2WithoutTheEditor) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("PS1='P> '; unsetopt promptsp zle");
  ASSERT_TRUE(sh.expect("P> ")) << sh.out;
  sh.line("if true; then");
  ASSERT_TRUE(sh.expect("then> ")) << sh.out;
  sh.send("\x03");
  sh.line("print lost; fi");
  ASSERT_TRUE(sh.expect("P> ")) << sh.out;
  sh.line("print st-$?");
  EXPECT_TRUE(sh.expect("st-130\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("\nlost"), str::npos) << sh.out;
}

// A line whose first word is a parse error isn't kept in the history.
TEST(PromptErrorsM20mm, ParseErrorsInTheHistory) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("HISTSIZE=50");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  for (const char* bad : {"fi", "done x", "$(fi)"}) {
    sh.line(bad);
    ASSERT_TRUE(sh.expect("parse error near")) << sh.out;
  }
  sh.line("if fi");
  ASSERT_TRUE(sh.expect("parse error near")) << sh.out;
  sh.line("print -r -- \"<$(fc -ln 1)>\"");
  EXPECT_TRUE(sh.expect("<HISTSIZE=50\r\nif fi>\r\n")) << sh.out;
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
