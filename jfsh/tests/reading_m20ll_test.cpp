// M20 phase 20ll: reading.  The parser asks for the lines a command needs,
// at a prompt and on standard input; words with a `$(…)` whose end an alias
// had a part in; errors of (P) and of a pipeline's last stage.  Expected
// values from zsh 5.9 (`zsh -f`).  Each script runs in the binary as a file,
// a -c string and standard input; the messages of a file and of standard
// input are compared too (`S` for the script's path).

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>
#include <jfsh/parser/parser.h>
#include <pty_rig.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

// Characters read in all while `lines` + 1 lines are asked for one at a time.
s::size_t chars_read(strv first, strv line, strv last, int lines) {
  struct Counting : StringInputSource {
    using StringInputSource::StringInputSource;
    int next_char() override {
      ++count;
      return StringInputSource::next_char();
    }
    s::size_t count = 0;
  } in{str(first)};
  int asked = 0;
  in.on_more([&](str& text) {
    if (asked > lines) return false;
    text += asked++ < lines ? line : last;
    return true;
  });
  Lexer lex{in};
  lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex};
  auto prog = parser.parse_input();
  EXPECT_TRUE(prog.has_value()) << first;
  EXPECT_EQ(asked, lines + 1) << first;
  return in.count;
}

// A command of twice the lines takes twice the reading: no line is read
// again for the next one.
TEST(ReadingM20ll, ReadingIsLinear) {
  const char* const commands[][3] = {
      {"cat <<E\n", "a $x `b` c\n", "E\n"},
      {"f() {\n", "print a \"$b\"; if x; then y; fi\n", "}\n"},
      {"a=(\n", "one 'two' $three # c\n", ")\n"},
      {"print \"\n", "a $b ${c:-d}\n", "\"\n"},
      {"print '\n", "a\n", "'\n"},
      {"x=$(\n", "print a\n", ")\n"},
      {"case x in\n", "a) print b;;\n", "esac\n"},
      {"while x; do\n", "y && z\n", "done\n"},
      {"print \\\n", "a \\\n", "b\n"},
  };
  for (const auto& c : commands) {
    s::size_t one = chars_read(c[0], c[1], c[2], 500);
    s::size_t two = chars_read(c[0], c[1], c[2], 1000);
    EXPECT_LT(two, one * 2 + 100) << c[0];
  }
}

// Nor is a line read again for each quote in it: an array of 30,000 groups
// and quotes takes a fraction of a second (minutes when it was).
TEST(ReadingM20ll, AnArrayOnOneLineIsLinear) {
  str line = "a=(";
  for (int i = 0; i < 30000; ++i) line += " (a|b)(N) 'c'";
  auto start = s::chrono::steady_clock::now();
  EXPECT_GT(chars_read("{\n", line + ")\n", "}\n", 1), line.size());
  EXPECT_LT(s::chrono::steady_clock::now() - start, s::chrono::seconds{10});
}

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

// An array with an error in it ends at the line of the error, and the lines
// after it are read on their own.
TEST(ReadingM20ll, ErrorsInArraysOnStandardInput) {
  const Case cases[] = {
      {"print one\n"
       "a=(1 2 ;; 3\n"
       "print two\n"
       "b=)\n"
       "print three",
       "one\n", 1, File,
       "S:2: parse error near `;;'\n",
       ""},
      {"print one\n"
       "a=(1 2 ;; 3\n"
       "print two\n"
       "b=)\n"
       "print three",
       "", 1, String,
       "",
       ""},
      {"print one\n"
       "a=(1 2 ;; 3\n"
       "print two\n"
       "b=)\n"
       "print three",
       "one\n"
       "two\n"
       "three\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"
       "jfsh: parse error near `)'\n"},
      {"a=(1\n"
       "2 & 3\n"
       "print b",
       "", 1, File | String,
       "S:2: parse error near `&'\n",
       ""},
      {"a=(1\n"
       "2 & 3\n"
       "print b",
       "b\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"},
      {"a=(1 ;; \"x\n"
       "print b",
       "", 1, File | String,
       "S:1: parse error near `;;'\n",
       ""},
      {"a=(1 ;; \"x\n"
       "print b",
       "b\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"},
      {"a=(x | 'b\n"
       "print c\n"
       "print 'd",
       "", 1, File | String,
       "S:1: parse error near `|'\n",
       ""},
      {"a=(x | 'b\n"
       "print c\n"
       "print 'd",
       "c\n", 1, Input,
       "",
       "jfsh: parse error near `|'\n"
       "jfsh: unmatched '\n"},
      {"print $(a=(& ${y[1]}); print $#a)\n"
       "print b",
       "", 1, File | String,
       "S:1: parse error near `&'\n"
       "S:2: parse error near `$(a=(& ${y[1]}); pri...'\n",
       ""},
      {"print $(a=(& ${y[1]}); print $#a)\n"
       "print b",
       "b\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"
       "jfsh: parse error near `$(a=(& ${y[1]}); pri...'\n"},
      {"a=(1 # ;; c (\n"
       "\"x ;; y\n"
       "z\" (a|b)(N) <1-2>(N) $(print \";;\"\n"
       "print c) # )\n"
       ")\n"
       "print -l $#a $a",
       "4\n"
       "1\n"
       "x ;; y\n"
       "z\n"
       ";;\n"
       "c\n", 0, All,
       "",
       ""},
      {"a=(<(print a) \"x\n"
       "y\" )\n"
       "print $#a",
       "2\n", 0, All,
       "",
       ""},
      {"x=$(print $(a=(1 ;; 2\n"
       "3)\n"
       ")\n"
       ")\n"
       "print after",
       "", 1, All,
       nullptr,
       nullptr},
      {"print \"$(print \"$(a=(1 ;; 2\n"
       "3)\n"
       ")\"\n"
       ")\"\n"
       "print after",
       "", 1, All,
       nullptr,
       nullptr},
      {"x=$(print \"$(q\n"
       "a=(1 ;; 2\n"
       "3)\n"
       "fi\n"
       ")\n"
       "print after",
       "", 1, All,
       nullptr,
       "jfsh: parse error near `;;'\n"
       "jfsh: unmatched \"\n"
       "jfsh: parse error near `x=$(print \"$(q'\n"},
      {"x=$(a=(1 ;; 2\n"
       "3)\n"
       ")\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `;;'\n"
       "S:2: parse error near `x=$(a=(1 ;; 2'\n",
       ""},
      {"x=$(a=(1 ;; 2\n"
       "3)\n"
       ")\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"
       "jfsh: parse error near `x=$(a=(1 ;; 2'\n"
       "jfsh: parse error near `)'\n"
       "jfsh: parse error near `)'\n"},
      {"x=$(print 6; a=(\"d\" ;; $(print a\n"
       ") ))\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `;;'\n"
       "S:2: parse error near `x=$(print 6; a=(\"d\" ...'\n",
       ""},
      {"x=$(print 6; a=(\"d\" ;; $(print a\n"
       ") ))\n"
       "print after",
       "after\n", 0, Input,
       "",
       nullptr},
      {"print \"$(a=(1 ;; 2\n"
       "3)\n"
       ")\"\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `;;'\n"
       "S:2: unmatched \"\n",
       ""},
      {"print \"$(a=(1 ;; 2\n"
       "3)\n"
       ")\"\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"
       "jfsh: unmatched \"\n"
       "jfsh: parse error near `)'\n"
       "jfsh: parse error near `)'\n"},
      {"a=( (a|\"b\n"
       "c\")(N) x|\"y\n"
       "z\" )\n"
       "print after",
       "", 1, All,
       "S:2: parse error near `|'\n",
       "jfsh: parse error near `|'\n"
       "jfsh: unmatched \"\n"},
      {"setopt shglob; h=(#*); print\n"
       "x.@(\n"
       "print y",
       "", 1, All,
       "S:4: parse error near `x.@('\n",
       "jfsh: parse error near `x.@('\n"},
      {"for (( i=${v%\\\"}; i<3; i++ )); do print a; done\n"
       "print b",
       "", 1, File | String,
       nullptr,
       ""},
      {"for (( i=${v%\\\"}; i<3; i++ )); do print a; done\n"
       "print b",
       "b\n", 0, Input,
       "",
       "jfsh: parse error near `i=${v%\\\"}; i<3; i++ ...'\n"},
      {"function f >(:) h ( x=((a))\n"
       "print b",
       "", 1, All,
       "S:1: process substitution >(:) cannot be used here\n",
       "jfsh: process substitution >(:) cannot be used here\n"},
      {"emulate sh\n"
       "local r=(#x)$((Efi\n"
       "{ touch R }; )\n"
       "echo e",
       "e\n", 0, File | Input,
       "",
       ""},
      {"emulate sh\n"
       "local r=(#x)$((Efi\n"
       "{ touch R }; )\n"
       "echo e",
       "", 1, String,
       "",
       ""},
      {"setopt shglob\n"
       "x=((a))\n"
       "print b",
       "", 1, File,
       "S:2: parse error near `('\n",
       ""},
      {"setopt shglob\n"
       "x=((a))\n"
       "print b",
       "b\n", 0, String | Input,
       "",
       "jfsh: parse error near `('\n"},
      {"setopt shglob\n"
       "x=(a (b))\n"
       "print b",
       "", 1, File,
       "S:2: parse error near `('\n",
       ""},
      {"setopt shglob\n"
       "x=(a (b))\n"
       "print b",
       "b\n", 0, String | Input,
       "",
       "jfsh: parse error near `('\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// No line after the one a command ends on is read before it runs: `read`,
// `cat` and `exec` get them.
TEST(ReadingM20ll, LinesAfterACommandAreLeft) {
  const Case cases[] = {
      {"f() {\n"
       "read x\n"
       "}\n"
       "f\n"
       "abc\n"
       "print \"[$x]\"",
       "[]\n", 0, File | String,
       "S:5: command not found: abc\n",
       ""},
      {"f() {\n"
       "read x\n"
       "}\n"
       "f\n"
       "abc\n"
       "print \"[$x]\"",
       "[abc]\n", 0, Input,
       "",
       ""},
      {"if true; then\n"
       "cat <<E; read y\n"
       "in\n"
       "E\n"
       "fi\n"
       "print \"[$y]\"\n"
       "print after",
       "in\n"
       "[]\n"
       "after\n", 0, File | String,
       "",
       ""},
      {"if true; then\n"
       "cat <<E; read y\n"
       "in\n"
       "E\n"
       "fi\n"
       "print \"[$y]\"\n"
       "print after",
       "in\n"
       "after\n", 0, Input,
       "",
       ""},
      {"a=(1\n"
       "2); read x\n"
       "q r\n"
       "print \"$a $x\"",
       "1 2 \n", 0, File | String,
       "S:3: command not found: q\n",
       ""},
      {"a=(1\n"
       "2); read x\n"
       "q r\n"
       "print \"$a $x\"",
       "1 2 q r\n", 0, Input,
       "",
       ""},
      {"{ head -n 1 >/dev/null; cat\n"
       "}\n"
       "skipped\n"
       "one\n"
       "two",
       "", 127, File | String,
       "S:3: command not found: skipped\n"
       "S:4: command not found: one\n"
       "S:5: command not found: two\n",
       ""},
      {"{ head -n 1 >/dev/null; cat\n"
       "}\n"
       "skipped\n"
       "one\n"
       "two",
       "one\n"
       "two\n", 0, Input,
       "",
       ""},
      {"exec cat\n"
       "print 1 ;; 2\n"
       "\"",
       "", 0, File,
       "",
       ""},
      {"exec cat\n"
       "print 1 ;; 2\n"
       "\"",
       "", 1, String,
       "",
       ""},
      {"exec cat\n"
       "print 1 ;; 2\n"
       "\"",
       "print 1 ;; 2\n"
       "\"\n", 0, Input,
       "",
       ""},
      {"fi\n"
       "print a $LINENO\n"
       "if fi\n"
       "print b $LINENO",
       "", 1, File | String,
       "S:1: parse error near `fi'\n",
       ""},
      {"fi\n"
       "print a $LINENO\n"
       "if fi\n"
       "print b $LINENO",
       "a 2\n"
       "b 4\n", 0, Input,
       "",
       "jfsh: parse error near `fi'\n"
       "jfsh: parse error near `fi'\n"},
      {"print \"a\n"
       "b\" $LINENO\n"
       "\n"
       "# c \"\n"
       "print $LINENO",
       "a\n"
       "b 1\n"
       "5\n", 0, All,
       "",
       ""},
      {"alias x=print\n"
       "{ x a; }\n"
       "unalias x; alias y=\"print y\"\n"
       "y",
       "a\n"
       "y\n", 0, File | Input,
       "",
       ""},
      {"alias x=print\n"
       "{ x a; }\n"
       "unalias x; alias y=\"print y\"\n"
       "y",
       "", 127, String,
       "",
       ""},
      {"trap 'print bye $LINENO' EXIT\n"
       "print a\n"
       "\n",
       "a\n"
       "bye 5\n", 0, File | Input,
       "",
       ""},
      {"trap 'print bye $LINENO' EXIT\n"
       "print a\n"
       "\n",
       "a\n"
       "bye 1\n", 0, String,
       "",
       ""},
      {"set -v\n"
       "print a\n"
       "f() {\n"
       "print x\n"
       "}\n"
       "# c\n"
       "f",
       "a\n"
       "x\n", 0, All,
       "print a\n"
       "f() {\n"
       "print x\n"
       "}\n"
       "# c\n"
       "f\n",
       "print a\n"
       "f() {\n"
       "print x\n"
       "}\n"
       "# c\n"
       "f\n"},
      {"print a\n"
       "return 3\n"
       "print b",
       "a\n", 3, All,
       "",
       ""},
      {"print a \\\n"
       "b\n"
       "print \"c",
       "a b\n", 1, File | Input,
       "S:4: unmatched \"\n",
       "jfsh: unmatched \"\n"},
      {"print a \\\n"
       "b\n"
       "print \"c",
       "", 1, String,
       "",
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// A command whose reading stopped at an error, or that the input ended in,
// runs and assigns nothing, also where a `$(…)` before it holds a `)` that
// isn't its end.
TEST(ReadingM20ll, UnfinishedWordsNeverRun) {
  const Case cases[] = {
      {"pkgs=(\n"
       "  curl\n"
       "  $(case $(print x) in x) echo mas;; esac)\n"
       "  git & vim\n"
       ")\n"
       "echo \"install ${pkgs}\"; echo \"status $?\"",
       "", 1, File | String,
       "S:4: parse error near `&'\n",
       ""},
      {"pkgs=(\n"
       "  curl\n"
       "  $(case $(print x) in x) echo mas;; esac)\n"
       "  git & vim\n"
       ")\n"
       "echo \"install ${pkgs}\"; echo \"status $?\"",
       "install \n"
       "status 0\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"
       "jfsh: parse error near `)'\n"},
      {"a=( $(case x in x) print f;; esac)\n"
       " ;;\n"
       ")\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:2: parse error near `;;'\n",
       ""},
      {"a=( $(case x in x) print f;; esac)\n"
       " ;;\n"
       ")\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"
       "jfsh: parse error near `)'\n"},
      {"a=( $(print # )\n"
       ")\n"
       " | b)\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:3: parse error near `|'\n",
       ""},
      {"a=( $(print # )\n"
       ")\n"
       " | b)\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `|'\n"},
      {"a=( $(cat <<E\n"
       "it is )\n"
       "E\n"
       ")\n"
       " && b)\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:5: parse error near `&&'\n",
       ""},
      {"a=( $(cat <<E\n"
       "it is )\n"
       "E\n"
       ")\n"
       " && b)\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `&&'\n"},
      {"a=( =(case x in x) print f;; esac)\n"
       " > )\n"
       "print \"${(t)a}\"",
       "", 1, File | String,
       "S:2: parse error near `>'\n",
       ""},
      {"a=( =(case x in x) print f;; esac)\n"
       " > )\n"
       "print \"${(t)a}\"",
       "\n", 0, Input,
       "",
       "jfsh: parse error near `>'\n"},
      {"export a=( $(case x in x) print f;; esac)\n"
       " &\n"
       ")\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:2: parse error near `&'\n",
       ""},
      {"export a=( $(case x in x) print f;; esac)\n"
       " &\n"
       ")\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"
       "jfsh: parse error near `)'\n"},
      {"f() {\n"
       " a=( $(case x in x) print f;; esac)\n"
       " }\n"
       ")\n"
       "}\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:3: parse error near `}'\n",
       ""},
      {"f() {\n"
       " a=( $(case x in x) print f;; esac)\n"
       " }\n"
       ")\n"
       "}\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `}'\n"
       "jfsh: parse error near `)'\n"
       "jfsh: parse error near `}'\n"},
      {"set -e; a=( $(case x in x) print f;; esac)\n"
       " & )\n"
       "print \"${(t)a}[$a]\"",
       "", 1, File | String,
       "S:2: parse error near `&'\n",
       ""},
      {"set -e; a=( $(case x in x) print f;; esac)\n"
       " & )\n"
       "print \"${(t)a}[$a]\"",
       "[]\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"},
      {"eval \"a=( \\$(case x in x) print f;; esac)\n"
       " b\"; print \"$? ${(t)a}\"",
       "1 \n", 0, All,
       "(eval):2: parse error near `b'\n",
       "jfsh: parse error near `b'\n"},
      {"print a; a=( $(case x in x) print f;; esac)\n"
       " b",
       "", 1, All,
       "S:3: parse error near `\\n'\n",
       "jfsh: parse error near `\\n'\n"},
      {"print a; print <(case x in x) print f;; esac",
       "", 1, All,
       "S:2: parse error near `<(case x in x) print...'\n",
       "jfsh: parse error near `<(case x in x) print...'\n"},
      {"print a; print $(print # it's\n"
       ")'abc",
       "", 1, All,
       nullptr,
       nullptr},
      {"print a; print \"$(case x in x) print \"",
       "", 1, All,
       "S:2: unmatched \"\n"
       "S:2: unmatched \"\n",
       "jfsh: unmatched \"\n"
       "jfsh: unmatched \"\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// An array's error is found at the end of a line that a backslash joins to
// the next.
TEST(ReadingM20ll, ErrorsBeforeAnEscapedNewline) {
  const Case cases[] = {
      {"arr=(\n"
       "  --flag one \\\n"
       "  --other two & \\\n"
       "  \"multi\n"
       "line\" \\\n"
       ")\n"
       "print after",
       "", 1, File | String,
       "S:3: parse error near `&'\n",
       ""},
      {"arr=(\n"
       "  --flag one \\\n"
       "  --other two & \\\n"
       "  \"multi\n"
       "line\" \\\n"
       ")\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"
       "jfsh: parse error near `)'\n"},
      {"a=(1 & \\\n"
       " 'x\n"
       "y' )\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `&'\n",
       ""},
      {"a=(1 & \\\n"
       " 'x\n"
       "y' )\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `&'\n"
       "jfsh: parse error near `)'\n"},
      {"a=(1 \\\n"
       " 2;; \\\n"
       " $(print a\n"
       "print b) )\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `;;'\n",
       ""},
      {"a=(1 \\\n"
       " 2;; \\\n"
       " $(print a\n"
       "print b) )\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `;;'\n"
       "jfsh: parse error near `)'\n"},
      {"a=(1 () \\\n"
       " \"x\n"
       "y\")\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `()'\n",
       ""},
      {"a=(1 () \\\n"
       " \"x\n"
       "y\")\n"
       "print after",
       "after\n", 0, Input,
       "",
       "jfsh: parse error near `()'\n"
       "jfsh: parse error near `)'\n"},
      {"a=(1 \\\n"
       " \"x\n"
       "y\" a\\\n"
       "b \\\n"
       ")\n"
       "print $#a",
       "3\n", 0, All,
       "",
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// The end of a `$(…)` is where the parser found it, aliases and all, each
// time its word is read again.
TEST(ReadingM20ll, CaseFromAnAlias) {
  const Case cases[] = {
      {"alias c1='case x in'\n"
       "x=$(c1 x) print hit;; esac)\n"
       "print \"[$x]\"",
       "[hit]\n", 0, File | Input,
       "",
       ""},
      {"alias c1='case x in'\n"
       "x=$(c1 x) print hit;; esac)\n"
       "print \"[$x]\"",
       "", 1, String,
       "",
       ""},
      {"alias c1='case x in'\n"
       "print \"<$(c1 x) print hit;; esac)>\" ${u:-$(c1 x) print hit;; esac)} a$(c1 x) print hit;; esac)b",
       "<hit> hit ahitb\n", 0, File | Input,
       "",
       ""},
      {"alias c1='case x in'\n"
       "print \"<$(c1 x) print hit;; esac)>\" ${u:-$(c1 x) print hit;; esac)} a$(c1 x) print hit;; esac)b",
       "", 1, String,
       "",
       ""},
      {"alias c1='case x in'\n"
       "f() {\n"
       "  print $(c1 x) print hit;; esac) $1\n"
       "}\n"
       "unalias c1\n"
       "f z",
       "", 1, All,
       "f:1: parse error near `)'\n"
       "f:1: parse error in command substitution\n",
       "f:1: parse error near `)'\n"
       "f:1: parse error in command substitution\n"},
      {"alias c1='case x in'\n"
       "f() { local a=($(c1 x) print hit;; esac) b); print $#a $a }\n"
       "unalias c1; f; functions f",
       "", 1, All,
       "f: parse error near `)'\n"
       "f: parse error in command substitution\n",
       "f: parse error near `)'\n"
       "f: parse error in command substitution\n"},
      {"alias c1='case x in'\n"
       "eval 'print $(c1 x) print hit;; esac)'\n"
       "print $(print $(c1 x) print hit;; esac) in)",
       "hit\n"
       "hit in\n", 0, File | Input,
       "",
       ""},
      {"alias c1='case x in'\n"
       "eval 'print $(c1 x) print hit;; esac)'\n"
       "print $(print $(c1 x) print hit;; esac) in)",
       "", 1, String,
       "",
       ""},
      {"alias c1='case x in'\n"
       "cat <<E\n"
       "<$(c1 x) print hit;; esac)>\n"
       "E\n"
       "cat <(c1 x) print p;; esac)",
       "<hit>\n"
       "p\n", 0, File | Input,
       "",
       ""},
      {"alias c1='case x in'\n"
       "cat <<E\n"
       "<$(c1 x) print hit;; esac)>\n"
       "E\n"
       "cat <(c1 x) print p;; esac)",
       "", 1, String,
       "",
       ""},
      {"alias c1='case x in'\n"
       "setopt noaliases\n"
       "x=\"$(c1 x) print hq;; esac)\"; print -r -- $x",
       " print hq;; esac)\n", 0, All,
       "S:3: command not found: c1\n",
       "jfsh: command not found: c1\n"},
      {"alias c1='case x in'\n"
       "unsetopt aliases\n"
       "x=\"$(c1 x)\"; print -r -- \"<$x>\"",
       "<>\n", 0, All,
       "S:3: command not found: c1\n",
       "jfsh: command not found: c1\n"},
      {"alias -g P=') print q; print $(print r'\n"
       "unsetopt aliases\n"
       "x=\"$(print a P)\"; print -r -- \"<$x>\"",
       "<a P>\n", 0, All,
       "",
       ""},
      {"alias c1='case x in'\n"
       "set -x\n"
       "print ${#$(c1 x) print hit;; esac)} 2>/dev/null",
       "1\n", 0, File | Input,
       "+case x (x)\n"
       "+print hit\n"
       "+print 1\n",
       "+case x (x)\n"
       "+print hit\n"
       "+print 1\n"},
      {"alias c1='case x in'\n"
       "set -x\n"
       "print ${#$(c1 x) print hit;; esac)} 2>/dev/null",
       "", 1, String,
       "",
       ""},
      {"alias c1='case x in'\n"
       "print $(( $(c1 x) print 3;; esac) + 1 )); [[ hit == $(c1 x) print hit;; esac) ]] && print m",
       "4\n"
       "m\n", 0, File | Input,
       "",
       ""},
      {"alias c1='case x in'\n"
       "print $(( $(c1 x) print 3;; esac) + 1 )); [[ hit == $(c1 x) print hit;; esac) ]] && print m",
       "", 1, String,
       "",
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// The value a nested (P) names counts as set under NO_UNSET.
TEST(ReadingM20ll, ErrorsUnderP) {
  const Case cases[] = {
      {"set -u; typeset -A m; k=x; print \"${${(P)m[$k]}:-d}\"; print on",
       "d\n"
       "on\n", 0, All,
       "",
       ""},
      {"set -u; typeset -A m; k=x; print \"${m[$k]:-d}\"; print \"${${m[$k]}:-e}\"; print \"[${(P)m[$k]}]\"; print on",
       "d\n", 1, All,
       "S:1: m[$k]: parameter not set\n",
       "jfsh: m[$k]: parameter not set\n"},
      {"set -u; v=nosuch; print \"${${(P)v}:-d}\"; print \"${(P)v}\"; print on",
       "d\n", 1, All,
       "S:1: nosuch: parameter not set\n",
       "jfsh: nosuch: parameter not set\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// A fatal error in a pipeline's last stage gives the stage its status.
TEST(ReadingM20ll, ErrorsInTheLastStage) {
  const Case cases[] = {
      {"emulate sh; set -e; readonly R=1; : | R=3; echo \"p $?\"",
       "", 1, All,
       "S:1: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
      {"emulate sh; readonly R=1; : | R=3; echo \"p $?\"",
       "p 1\n", 0, All,
       "S:1: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
      {"readonly R=1; : | R=3; echo \"p $? $pipestatus\"",
       "", 1, All,
       "S:1: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
      {"set -e; readonly R=1; : | R=3; echo \"p $?\"",
       "", 1, All,
       "S:1: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
      {"emulate sh; set -e; readonly R=1; ( : | R=3; echo in ); echo \"p $?\"",
       "", 1, All,
       "S:1: read-only variable: R\n",
       "jfsh: read-only variable: R\n"},
      {"emulate sh; set -e; readonly R=1; f() { : | R=3; echo in; }; f; echo \"p $?\"",
       "", 1, All,
       "f: read-only variable: R\n",
       "f: read-only variable: R\n"},
      {"emulate sh; : | : ${n:?m}; echo \"p $?\"",
       "p 1\n", 0, All,
       "S:1: n: m\n",
       "jfsh: n: m\n"},
      {"emulate sh; set -eu; : | echo $nosuch; echo \"p $?\"",
       "", 1, All,
       "S:1: nosuch: parameter not set\n",
       "jfsh: nosuch: parameter not set\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// The status of standard input under -n after an error is its last command's.
TEST(ReadingM20ll, ReadsOnUnderNoExec) {
  TempDir dir;
  const sf::path script = dir.path / "s", out = dir.path / "out";
  auto told = [&](const char* src) {
    { s::ofstream{script} << src << '\n'; }
    str cmd = str(JFSH_BINARY) + " --norouter --no-zsh-compat-rc -f -n <'" + script.string()
              + "' 2>'" + out.string() + "'";
    int st = s::system(cmd.c_str());
    return s::to_string(WEXITSTATUS(st)) + ' ' + slurp(out);
  };
  EXPECT_EQ(told("fi\necho a"), "1 jfsh: parse error near `fi'\n");
  EXPECT_EQ(told("fi\nx=1"), "0 jfsh: parse error near `fi'\n");
  EXPECT_EQ(told("fi\nf() { a }"), "0 jfsh: parse error near `fi'\n");
  EXPECT_EQ(told("x=1\nfi\ndone\n# c"),
            "1 jfsh: parse error near `fi'\njfsh: parse error near `done'\n");
}

// At a prompt a line is parsed with its newline, and an error it has is
// told before another line is asked for.
TEST(ReadingM20ll, ErrorsAtAPromptAreToldAtOnce) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("echo >");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `\\n'\r\n")) << sh.out;
  sh.line("while false; do echo >");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `\\n'\r\n")) << sh.out;
  sh.line("case a in");
  ASSERT_TRUE(sh.expect("case> ")) << sh.out;
  sh.line("a|");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `\\n'\r\n")) << sh.out;
  sh.line("a=(1 2 ;; 3");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `;;'\r\n")) << sh.out;
  sh.line("a=(1");
  ASSERT_TRUE(sh.expect("array> ")) << sh.out;
  sh.line("2 & 3");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `&'\r\n")) << sh.out;
  sh.line("echo a (");
  ASSERT_TRUE(sh.expect("J> ")) << sh.out;
  sh.line("b|c)");
  EXPECT_TRUE(sh.expect("jfsh: no matches found: (\\nb|c)\r\n")) << sh.out;
  sh.line("echo on $((1+1))");
  EXPECT_TRUE(sh.expect("on 2\r\n")) << sh.out;
}

// So is one after a `$(…)` that holds a `)` that isn't its end, and nothing
// is assigned.
TEST(ReadingM20ll, ArrayErrorsAfterACaseAtAPrompt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("a=( $(case x in x) print f;; esac)");
  ASSERT_TRUE(sh.expect("array> ")) << sh.out;
  sh.line("two &");
  ASSERT_TRUE(sh.expect("jfsh: parse error near `&'\r\n")) << sh.out;
  sh.line("print \"1<${(t)a}$a>\"");
  EXPECT_TRUE(sh.expect("1<>\r\n")) << sh.out;
  sh.line("setopt interactivecomments");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("a=( $(print # )");
  ASSERT_TRUE(sh.expect("array cmdsubst> ")) << sh.out;
  sh.line(") ;; b");
  ASSERT_TRUE(sh.expect("jfsh: parse error near `;;'\r\n")) << sh.out;
  sh.line("print \"2<${(t)a}$a>\"");
  EXPECT_TRUE(sh.expect("2<>\r\n")) << sh.out;
}

// Lines asked for at PS2: what they are inside, Ctrl-C and an error there,
// history expansion, preexec's text and the history's, $LINENO.
TEST(ReadingM20ll, LinesAskedForAtPS2) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("if true; then");
  ASSERT_TRUE(sh.expect("then> ")) << sh.out;
  sh.line("while true; do \"");
  ASSERT_TRUE(sh.expect("then while dquote> ")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("echo c-$((1+1))");
  EXPECT_TRUE(sh.expect("c-2\r\n")) << sh.out;
  sh.line("f() {");
  ASSERT_TRUE(sh.expect("function> ")) << sh.out;
  sh.line("echo >");
  EXPECT_TRUE(sh.expect("jfsh: parse error near `\\n'\r\n")) << sh.out;
  sh.line("preexec() { print -r -- \"1<$1> 3<$3>\" }");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("{ echo a $LINENO");
  ASSERT_TRUE(sh.expect("cursh> ")) << sh.out;
  sh.line("echo !#:1 }");
  EXPECT_TRUE(sh.expect("1<{ echo a $LINENO\r\necho echo }> 3<{\r\n\techo a $LINENO\r\n"
                        "\techo echo\r\n}>\r\n")) << sh.out;
  sh.line("fc -ln -1");
  EXPECT_TRUE(sh.expect("{ echo a $LINENO\\necho echo }\r\n")) << sh.out;
}

// A continuation line whose history expansion fails counts in $LINENO.
TEST(ReadingM20ll, LineNumbersAfterAFailedExpansionAtPS2) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line(": one");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("{ : a");
  ASSERT_TRUE(sh.expect("cursh> ")) << sh.out;
  sh.line("!nosuch");
  ASSERT_TRUE(sh.expect("jfsh: event not found: nosuch")) << sh.out;
  sh.line("print line-$LINENO");
  EXPECT_TRUE(sh.expect("line-4\r\n")) << sh.out;
}

// An alias whose text ends inside a quote or a `$(…)` at a prompt.
TEST(ReadingM20ll, CaseFromAnAliasAtAPrompt) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "-f");
  ASSERT_TRUE(sh.expect("% "));
  sh.line("alias c1='case x in'");
  sh.line("print \"$(c1 x) print h$((1+1));;");
  ASSERT_TRUE(sh.expect("dquote cmdsubst case> ")) << sh.out;
  sh.line("esac)\"-");
  EXPECT_TRUE(sh.expect("h2-\r\n")) << sh.out;
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
