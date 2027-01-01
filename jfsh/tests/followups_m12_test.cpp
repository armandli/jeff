// Tests for the follow-ups to the M12 review (branch jfsh-m12-followups):
// zsh's error-message prefixes, the errors for input that ends inside a
// word, an operand's `~`, `=cmd` and braces, a case pattern's `~` and
// `=cmd`, `"${=x:-…}"`, read-only special locals, select's input, a
// function's EXIT trap, autoloaded TRAPxxx functions and `exec` of a
// builtin or a function.  Each expected value is zsh 5.9's (`zsh -f`),
// with jfsh's name where zsh prints its own.  The in-process Shell runs
// like `jfsh -c`; what depends on a script's name, an interactive shell
// or the shell exiting runs the binary.

#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>

#include <gtest/gtest.h>
#include <more_input.h>

#include <jfsh/parser/parser.h>
#include <shell_fixture.h>

namespace jfsh::test {

namespace {

#ifdef JFSH_BINARY
struct Proc {
  int rc;
  str out;   // stdout
  str err;   // stderr
};

// Runs the jfsh binary with `args` in `dir`, `input` on its stdin, HOME
// the directory and a plain PATH.
Proc run_jfsh(const vec<str>& args, const sf::path& dir, const str& input = {}) {
  TempDir io;
  sf::path in_path = io.path / "in", out_path = io.path / "out", err_path = io.path / "err";
  { s::ofstream{in_path} << input; }
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open(in_path.c_str(), O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int err = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(err, 2);
    if (::chdir(dir.c_str()) != 0) _exit(126);
    vec<str> all{"jfsh", "--norouter", "--no-zsh-compat-rc"};   // (not /etc/zshrc)
    all.insert(all.end(), args.begin(), args.end());
    vec<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    vec<str> envs{"PATH=/usr/bin:/bin", "HOME=" + dir.string(), "PS1=", "PS2=", "TERM=dumb"};
    vec<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  auto slurp_file = [](const sf::path& p) {
    s::ifstream f{p};
    return str(s::istreambuf_iterator<char>(f), {});
  };
  return {WIFEXITED(st) ? WEXITSTATUS(st) : -1, slurp_file(out_path), slurp_file(err_path)};
}
#endif

}  // namespace

// zsh's zwarning and zerrmsg: the script, sourced file, function or
// `(eval)` that is running, a builtin's name and the line; `jfsh` for a -c
// string.
TEST(FollowupsM12, ErrorPrefixesAsZshC) {
  Shell sh;
  struct Case {
    const char* src;
    const char* err;
  } cases[] = {
      {"cd /nonexist", "jfsh:cd:1: no such file or directory: /nonexist\n"},
      {"nosuchcmd_x", "jfsh:1: command not found: nosuchcmd_x\n"},
      {"echo $((1+))", "jfsh:1: bad math expression: operand expected at end of string\n"},
      {"f() { cd /nonexist; nosuchcmd_y; }; f",
       "f:cd: no such file or directory: /nonexist\nf: command not found: nosuchcmd_y\n"},
      {"f() {\n  :\n  cd /nonexist\n}\nf", "f:cd:2: no such file or directory: /nonexist\n"},
      {"eval '\n:\ncd /nonexist'", "(eval):cd:3: no such file or directory: /nonexist\n"},
      {"f() { eval 'nosuch_z' }; f", "(eval):1: command not found: nosuch_z\n"},
      {"setopt noevallineno; eval ':\ncd /b'", "jfsh:cd:1: no such file or directory: /b\n"},
      {"() { cd /nonexist }", "(anon):cd: no such file or directory: /nonexist\n"},
      {"TRAPUSR1() { cd /n; }; kill -USR1 $$", "TRAPUSR1:cd: no such file or directory: /n\n"},
      {"trap 'cd /nonexist' USR1; kill -USR1 $$",
       "jfsh:cd:1: no such file or directory: /nonexist\n"},
      {"x=$(cd /nonexist)", "jfsh:cd:1: no such file or directory: /nonexist\n"},
      {"f() { emulate sh -c 'cd /nonexist' }; f", "f:cd: no such file or directory: /nonexist\n"},
      {"FUNCNEST=2; f(){ f }; f", "f: maximum nested function level reached; increase FUNCNEST?\n"},
      {"test 1 -eq", "jfsh:1: parse error: condition expected: 1\n"},
      {"test -nosuch x", "jfsh:test:1: unknown condition: -nosuch\n"},
      {"typeset -i x=1+", "jfsh:1: bad math expression: operand expected at end of string\n"},
      {"typeset \"1a=3\"", "jfsh:typeset:1: not an identifier: 1a\n"},
      {"while :; do break 1+; done",
       "jfsh:1: bad math expression: operand expected at end of string\n"},
      {"fg %3", "jfsh:fg:1: no job control in this shell.\n"},
      {"echo $funcfiletrace; f() { echo $funcfiletrace }; f", ""},
  };
  for (const auto& c : cases) EXPECT_EQ(sh.run(c.src).err, c.err) << c.src;
}

#ifdef JFSH_BINARY
// A script and the files it sources name themselves; standard input and
// an interactive shell name nothing at the top (zsh's SHIN_STDIN), and a
// sourced file at the top is called from the shell itself.
TEST(FollowupsM12, ErrorPrefixesOfFilesAndStdin) {
  TempDir d;
  d.file("s",
         ":\ncd /nonexist\nnosuchcmd_q\nf() { cd /n2; }\nf\n"
         "echo 'cd /x\n:\nnosuch_r' > t; . ./t\n",
         sf::perms::owner_all);
  auto r = run_jfsh({"-f", "./s"}, d.path);
  EXPECT_EQ(r.err, "./s:cd:2: no such file or directory: /nonexist\n"
                   "./s:3: command not found: nosuchcmd_q\n"
                   "f:cd: no such file or directory: /n2\n"
                   "./t:cd:1: no such file or directory: /x\n"
                   "./t:3: command not found: nosuch_r\n");
  str lines = "cd /nonexist\neval 'cd /n4'\nsetopt nosuchopt\nf() { cd /n3; }; f\n"
              "r=1; readonly r; r=2\n";
  EXPECT_EQ(run_jfsh({"-f"}, d.path, lines).err,
            "cd: no such file or directory: /nonexist\n"
            "cd: no such file or directory: /n4\n"
            "setopt: no such option: nosuchopt\n"
            "f:cd: no such file or directory: /n3\n"
            "jfsh: read-only variable: r\n");
  auto i = run_jfsh({"-f", "-i"}, d.path, "nosuchcmd_s\necho ok\n");
  EXPECT_NE(i.err.find("jfsh: command not found: nosuchcmd_s\n"), str::npos) << i.err;
  d.file("ft", "echo ft=$funcfiletrace\n", sf::perms::owner_all);
  EXPECT_EQ(run_jfsh({"-f", "-c", ". ./ft"}, d.path).out, "ft=jfsh:1\n");
  d.file("s2", ". ./ft\n", sf::perms::owner_all);
  EXPECT_EQ(run_jfsh({"-f", "./s2"}, d.path).out, "ft=./s2:1\n");
  // The prompt's %N names `(eval)` too.
  EXPECT_EQ(run_jfsh({"-f", "-c", "eval 'print ${(%):-%N}'"}, d.path).out, "(eval)\n");
}
#endif

// zsh's lexer errors for input that ends inside a word: nothing of a -c
// string or an eval runs.
TEST(FollowupsM12, InputEndingInsideAWordIsAnError) {
  Shell sh;
  struct Case {
    const char* src;
    const char* out;
    const char* err;
  } cases[] = {
      {"echo 1; echo 2 \"abc", "", "jfsh:1: unmatched \"\n"},
      {"echo 'abc", "", "jfsh:1: unmatched '\n"},
      {"echo `abc", "", "jfsh:1: unmatched `\n"},
      {"echo $'a", "", "jfsh:1: unmatched '\n"},
      {"echo ${abc", "", "jfsh:1: closing brace expected\n"},
      {"echo ${(z", "", "jfsh:1: closing brace expected\n"},
      {"echo $(abc", "", "jfsh:1: parse error near `$(abc'\n"},
      {"echo $((1+2", "", "jfsh:1: parse error near `$((1+2'\n"},
      {"echo abcdefghijklmnopqrstuvwxyz$(a", "",
       "jfsh:1: parse error near `abcdefghijklmnopqrst...'\n"},
      {"echo $(a \"b", "", "jfsh:1: unmatched \"\njfsh:1: parse error near `$(a \"b'\n"},
      {"echo \"${a:-$(b", "", "jfsh:1: unmatched \"\n"},
      {"echo ${a:-'b", "", "jfsh:1: unmatched '\n"},
      {"echo $(a ${b", "", "jfsh:1: closing brace expected\njfsh:1: parse error near `$(a ${b'\n"},
      {"echo \"a\nb\nc", "", "jfsh:3: unmatched \"\n"},
      {"x=(a b\nc", "", "jfsh:2: parse error near `c'\n"},
      {"x=(", "", "jfsh:1: parse error near `x'\n"},
      {"case a in (a|b", "", "jfsh:1: parse error near `(a|b'\n"},
      {"for i in a; do echo \"a", "", "jfsh:1: unmatched \"\n"},
      {"fi; echo \"a", "", "jfsh:1: parse error near `fi'\n"},
      // Inside a function's body the line counts from the body's start
      // (zsh's par_funcdef), and line 0 is named by none.
      {"f() { echo ${", "", "jfsh: closing brace expected\n"},
      {"f() {\necho \"a", "", "jfsh:1: unmatched \"\n"},
      // A backslash the input ends in is dropped; a glob group is the
      // pattern code's to report.
      {"echo a\\", "a\n", ""},
      {"echo (a", "", "jfsh:1: bad pattern: (a\n"},
      {"eval 'echo \"abc'; echo after $?", "after 1\n", "(eval):1: unmatched \"\n"},
      {"trap \"'a\" INT; echo $?", "1\n",
       "jfsh:1: unmatched '\njfsh:trap:1: couldn't parse trap command\n"},
  };
  for (const auto& c : cases) {
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
  }
  EXPECT_EQ(sh.run("echo 1; echo 2 \"abc").rc, 1);
  // A script runs the lines before the one the input ends in.
  auto s = sh.run_script("echo 1\necho \"2\necho 3");
  EXPECT_EQ(s.out, "1\n");
  EXPECT_EQ(s.err, "jfsh:3: unmatched \"\n");
  // The line editor still reads more for such a line.
  EXPECT_TRUE(test::is_incomplete("echo \"abc"));
  EXPECT_TRUE(test::is_incomplete("echo `abc"));
  EXPECT_TRUE(test::is_incomplete("echo ${a"));
}

// An autoloaded file that doesn't parse: zsh names the function and the
// file's line, the call fails with 1 and the shell goes on.
TEST(FollowupsM12, AutoloadParseErrorFailsTheCall) {
  TempDir d;
  d.file("af1", "echo body ${\n", sf::perms::owner_all);
  d.file("af2", ":\n:\necho body ${\n", sf::perms::owner_all);
  d.file("af3", "echo ok \"abc\n", sf::perms::owner_all);
  Shell sh;
  auto r = sh.run("fpath=(" + d.path.string() + "); autoload af1 af2 af3; af1; echo st=$?; "
                  "af2; echo st=$?; af3; echo st=$?; f() { af1 }; f; echo $?");
  EXPECT_EQ(r.out, "st=1\nst=1\nst=1\n1\n");
  EXPECT_EQ(r.err, "af1:2: closing brace expected\naf2:4: closing brace expected\n"
                   "af3:2: unmatched \"\naf1:2: closing brace expected\n");
}

// zsh's multsub runs prefork on an operand: braces, and `~` and `=cmd` at
// the start of each word, also in a word that stays one word.
TEST(FollowupsM12, OperandTildeEqualsAndBraces) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"echo ${x:=~/b}; echo $x", "/h/b\n/h/b\n"},
      {"echo ${x::=~/b}; echo $x", "/h/b\n/h/b\n"},
      {"echo ${x=~/b}; echo $x", "/h/b\n/h/b\n"},
      {"y=${x:-~}; echo $y", "/h\n"},
      {"y=${x:-~/a}; echo $y", "/h/a\n"},
      {"z=1; y=${z:+~}; echo $y", "/h\n"},
      {"t=1; y=${t:+{1,2}}; echo $y", "1 2\n"},
      {"t=1; y=${t:+x{1,2}}; echo $y", "x1 x2\n"},
      {"echo ${z::=x{1,2}}; echo $z", "x1 x2\nx1 x2\n"},
      {"echo ${x:=~/{a,b}}; echo $x", "/h/a /h/b\n/h/a /h/b\n"},
      {"echo a${x:-~} ${x:-a~}", "a/h a~\n"},
      {"echo \"${x:=~/b}\"; echo $x", "~/b\n~/b\n"},
      {"echo ${x:-\"~\"} ${x:-\\~}", "~ ~\n"},
      {"echo ${x:==ls}; echo $x", "/bin/ls\n/bin/ls\n"},
      {"y=${x:-=ls}; echo $y", "/bin/ls\n"},
      {"setopt ignorebraces; echo ${x:-{a,b}}", "{a,b}\n"},
      {"x==ls; echo $x", "/bin/ls\n"},
      {"x=a:=ls:b; echo $x", "a:/bin/ls:b\n"},
      {"[[ =ls == /bin/ls ]] && echo c", "c\n"},
  };
  for (const auto& c : cases) {
    sh.run("unset x y z t; unsetopt ignorebraces");
    EXPECT_EQ(sh.run(c.src).out, c.out) << c.src;
  }
}

// A case pattern, each alternative, and a [[ = ]] pattern get `~` and
// `=cmd` at their start (zsh's singsub); so does the case word.  An error
// there ends the line with status 0.
TEST(FollowupsM12, CasePatternTildeAndEquals) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"case $HOME in ~) echo y;; *) echo n;; esac", "y\n"},
      {"case /h/x in ~/x) echo y;; *) echo n;; esac", "y\n"},
      {"case /h in x|~) echo y;; *) echo n;; esac", "y\n"},
      {"case /h/a in ~/*) echo y;; *) echo n;; esac", "y\n"},
      {"case '~' in ~) echo y;; *) echo n;; esac", "n\n"},
      {"case ~ in \"~\") echo q;; ~) echo t;; esac", "t\n"},
      {"case /bin/ls in =ls) echo y;; *) echo n;; esac", "y\n"},
      {"case =ls in =ls) echo y;; *) echo n;; esac", "y\n"},
      {"p='~'; case /h in $~p) echo y;; *) echo n;; esac", "y\n"},
      {"[[ /h == ~ ]] && echo y", "y\n"},
  };
  for (const auto& c : cases) EXPECT_EQ(sh.run(c.src).out, c.out) << c.src;
  auto r = sh.run("false; case x in =nosuchcmd_z) echo y;; *) echo n;; esac");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: nosuchcmd_z not found\n");
  EXPECT_EQ(r.rc, 0);
  r = sh.run("case $((1+)) in x) ;; esac");
  EXPECT_EQ(r.rc, 0);
}

// In double quotes zsh's multsub splits `${=x:-…}`'s operand as written at
// $IFS, each piece one double-quoted word.
TEST(FollowupsM12, DoubleQuotedSplitOperand) {
  Shell sh;
  auto words = [&](strv src) {
    return sh.run(str("for w in ") + str(src) + "; do echo \"[$w]\"; done").out;
  };
  EXPECT_EQ(words("\"${=x:-a b c}\""), "[a]\n[b]\n[c]\n");
  EXPECT_EQ(words("\"${=x:+a b c}\""), "[]\n");
  sh.run("x=1");
  EXPECT_EQ(words("\"${=x:+a b c}\""), "[a]\n[b]\n[c]\n");
  sh.run("unset x; v='a b'");
  EXPECT_EQ(words("\"${=x:-$v c}\""), "[a b]\n[c]\n");
  EXPECT_EQ(words("\"${=x:-a \"b c\" d}\""), "[a]\n[b c]\n[d]\n");
  EXPECT_EQ(words("\"x${=x:-a b}y\""), "[xa]\n[by]\n");
  EXPECT_EQ(words("\"${=x:-  a  b }\""), "[]\n[a]\n[b]\n[]\n");
  EXPECT_EQ(words("\"${=x:- }\""), "[]\n[]\n");
  EXPECT_EQ(words("\"${=x:-'a b' c}\""), "['a]\n[b']\n[c]\n");
  EXPECT_EQ(words("\"${=x:-}\""), "[]\n");
  EXPECT_EQ(sh.run("a=(\"${=x:-a b c}\"); echo $#a").out, "3\n");
  EXPECT_EQ(sh.run("IFS=:; for w in \"${=x:-a:b c}\"; do echo \"[$w]\"; done").out,
            "[a]\n[b c]\n");
}

// zsh's PM_READONLY_SPECIAL parameters refuse a value for a local: the
// line ends, and a function with status 0.  Without one the local is made.
TEST(FollowupsM12, ReadonlySpecialLocals) {
  Shell sh;
  struct Case {
    const char* src;
    const char* out;
    const char* err;
    int rc;
  } cases[] = {
      {"f() { local status=1; echo $?; }; f; echo $?", "", "f: read-only variable: status\n", 0},
      {"f() { local ZSH_EVAL_CONTEXT=1; echo in; }; f", "",
       "f: read-only variable: ZSH_EVAL_CONTEXT\n", 0},
      {"false; f() { local PPID=1 }; f", "", "f: read-only variable: PPID\n", 0},
      {"f() { typeset status=2 }; f; echo $?", "", "f: read-only variable: status\n", 0},
      {"f() { local LINENO=1 }; f; echo $?", "", "f: read-only variable: LINENO\n", 0},
      {"f() { local x=1 status=1; echo $x }; f", "", "f: read-only variable: status\n", 0},
      {"typeset status=1; echo after", "", "jfsh:1: read-only variable: status\n", 1},
      {"f() { local +r status=1 }; f; echo st=$?", "",
       "f:local: status: can't change type of a special parameter\n", 1},
      {"f() { local status; echo in $status; }; f", "in 0\n", "", 0},
      {"f() { local LINENO; echo in $LINENO; }; f", "in 0\n", "", 0},
      {"f() { local -r status; echo in; }; f", "in\n", "", 0},
      {"f() { local -h status=1; echo $status }; f", "1\n", "", 0},
  };
  for (const auto& c : cases) {
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, c.rc) << c.src;
  }
}

// select reads through a buffer as zsh's fdopen(dup(0)) and fgets(…, 256)
// do; at the end of the input $REPLY is emptied.
TEST(FollowupsM12, SelectInput) {
  Shell sh;
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"REPLY=old; select x in a b; do :; done </dev/null; echo \"<$REPLY>\"", "<>\n"},
      {"REPLY=old; select x in a b; do echo \"[$x][$REPLY]\"; done <<< $'2\\n'; "
       "echo \"<$REPLY> <$x>\"",
       "[b][2]\n<> <b>\n"},
      // The outer one took the whole here-string: the inner one finds the
      // end at once.
      {"select x in a b; do select y in c d; do echo \"in $y $REPLY\"; break; done; "
       "echo \"out $x $REPLY\"; break; done <<< $'1\\n2\\n'",
       "out a \n"},
      {"select x in a b; do read q; echo \"q=$q\"; break; done <<< $'1\\nfoo\\n'", "q=\n"},
      // A file's offset goes back to what select used.
      {"{ select x in a; do break; done; read y; echo \"y=$y\"; } <<< $'1\\nfoo'", "y=foo\n"},
      {"printf '1\\nfoo\\n' | { select x in a; do break; done; read y; echo \"y=$y\"; }", "y=\n"},
  };
  for (const auto& c : cases) EXPECT_EQ(sh.run(c.src).out, c.out) << c.src;
  // fgets(…, 256): a longer line comes in pieces.
  TempDir d;
  str f = (d.path / "long").string();
  EXPECT_EQ(sh.run("printf '%s\\n' ${(l:300::0:)} > " + f + "; select x in a; do echo ${#REPLY}; "
                   "done < " + f).out,
            "255\n45\n");
}

// Here-documents and here-strings are temp files named after $TMPPREFIX, as
// zsh's.
TEST(FollowupsM12, HereDocumentsAreFiles) {
  Shell sh;
  EXPECT_EQ(sh.run("[[ -f /dev/stdin ]] <<< x && echo file").out, "file\n");
  EXPECT_EQ(sh.run("x=${(l:70000::0:)}; cat <<< $x | wc -c | tr -d ' '").out, "70001\n");
  auto r = sh.run("TMPPREFIX=/nonexist/x; cat <<< hi; echo $?");
  EXPECT_EQ(r.out, "1\n");
  EXPECT_EQ(r.err, "jfsh:1: can't create temp file for here document: no such file or directory\n");
}

// A function's EXIT trap runs once its frame is gone: the caller's
// $funcstack, parameters, $0 and script name.
TEST(FollowupsM12, FunctionExitTrapRunsAfterTheFrame) {
  Shell sh;
  struct Case {
    const char* src;
    const char* out;
    const char* err;
  } cases[] = {
      {"f() { trap 'echo \"fs=$funcstack 1=$1 l=$l\"' EXIT; local l=loc; }; f arg",
       "fs= 1= l=\n", ""},
      {"f() { trap 'echo \"fs=$funcstack\"' EXIT; }; g() { f; }; g", "fs=g\n", ""},
      {"f() { trap 'cd /nonexist' EXIT; }; f", "",
       "jfsh:cd:1: no such file or directory: /nonexist\n"},
      {"f() { TRAPEXIT() { echo \"fs=$funcstack 0=$0\"; }; }; f a", "fs=TRAPEXIT 0=TRAPEXIT\n", ""},
      {"f() { trap 'echo \"$#=$# argv=$argv\"' EXIT; }; f a b", "0=0 argv=\n", ""},
      {"f() { trap 'g' EXIT; }; g() { echo \"g fs=$funcstack\"; }; f", "g fs=g\n", ""},
  };
  for (const auto& c : cases) {
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
  }
}

// Review round 1: an operand in an assignment's value gets `~` and `=cmd`
// after each `:` (PREFORK_ASSIGN), as an array assignment's elements do;
// the errors zsh's lexer reports inside a command substitution come first;
// a grouped case arm is one pattern; and the like.
TEST(FollowupsM12, ReviewRound1AsZshC) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
    const char* err;
  } cases[] = {
      {"unset x; y=${x:-a:~}; echo $y; y=${x:-~:~}; echo $y; y=${x:-a:=ls}; echo $y",
       "a:/h\n/h:/h\na:/bin/ls\n", ""},
      {"unset x; export y=${x:-b:~}; echo $y; f() { local y=${x:-b:=ls}; echo $y; }; f",
       "b:/h\nb:/bin/ls\n", ""},
      {"unset x; a=(${x:-a:~}); echo $a; a=(a:~ ~:~ =ls:x); echo $a",
       "a:/h\na:/h /h:/h /bin/ls:x\n", ""},
      {"echo ${x:-a:~}", "a:~\n", ""},
      {"echo a \\", "a \n", ""},
      {"echo \"$(echo 'x)\"", "", "jfsh:1: unmatched '\njfsh:1: unmatched \"\n"},
      {"echo ${x:-$(echo 'a}", "", "jfsh:1: unmatched '\njfsh:1: closing brace expected\n"},
      {"case /h in (a|~) echo y;; *) echo n;; esac; case /h in (~|a) echo y;; *) echo n;; esac",
       "n\nn\n", ""},
      {"case /bin/ls in (a|=ls) echo y;; *) echo n;; esac", "n\n", ""},
      {"case a in (=ls|a) echo y;; *) echo n;; esac", "", "jfsh:1: ls|a not found\n"},
      {"case /h in a|~) echo y;; *) echo n;; esac", "y\n", ""},
      {"f() { local '#'=5; echo in; }; f; echo $?", "", "f: not an identifier: #\n"},
      {"f() { local argv=1; echo $argv; }; f a; echo $?", "1\n0\n", ""},
      {"x=$(printf '\\033'); cd $x; cd \"a\tb\"; y=$(printf 'p\\nq'); cd $y", "",
       "jfsh:cd:1: no such file or directory: ^[\njfsh:cd:1: no such file or directory: a\\tb\n"
       "jfsh:cd:1: no such file or directory: p\\nq\n"},
      {"echo 1; echo `echo \"a`; echo 2", "1\n",
       "jfsh:1: unmatched \"\njfsh:1: parse error in command substitution\n"},
      {"echo first; (( 1 +", "", "jfsh:1: parse error near ` 1 +'\n"},
      {"echo first; for ((i=0; i<", "", "jfsh:1: parse error near `i<'\n"},
      {"(( 1 )", "", "jfsh:1: parse error near `)'\n"},
  };
  for (const auto& c : cases) {
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
  }
  // stdin closed: select finds its end at once (zsh 5.9 crashes there).
  auto r = sh.run("select x in a b; do echo got $x; done <&-; echo st $?");
  EXPECT_EQ(r.out, "st 0\n");
}

// Review round 2: an operand's own prefork is not PREFORK_ASSIGN; a
// global special array refuses a scalar; nicezputs for arguments, also
// multibyte; `for ((` cut off; `"${=…}"` and backslashes; MAGIC_EQUAL_SUBST
// after `:`.
TEST(FollowupsM12, ReviewRound2AsZshC) {
  Utf8Ctype utf8;
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
    const char* err;
  } cases[] = {
      {"x=(${y:-=ls:a}); echo $x", "", "jfsh:1: ls:a not found\n"},
      {"x=${y:-{a,b}:~}; echo $x", "a:~ b:/h\n", ""},
      {"typeset argv=q; echo $# $1", "",
       "jfsh:typeset:1: argv: inconsistent type for assignment\n"},
      {"typeset -g pipestatus=4", "",
       "jfsh:typeset:1: pipestatus: inconsistent type for assignment\n"},
      {"cd $'tab\\tq\\n'", "", "jfsh:cd:1: no such file or directory: tab\\tq\\n\n"},
      {"trap 'echo x' NOSUCHSIG$'\\n'", "", "jfsh:trap:1: undefined signal: NOSUCHSIG\\n\n"},
      {"echo `echo a; echo $LINENO`; x=`exit 3`; echo $?", "a 1\n3\n", ""},
      {"echo a; for (( i=0;", "", "jfsh:1: parse error near `i=0'\n"},
      {"for ((", "", "jfsh:1: parse error near `(('\n"},
      {"print -l \"${=x:-a\\ b c}\"", "a\\\nb\nc\n", ""},
      {"setopt magicequalsubst; echo foo=a:~:=ls", "foo=a:/h:/bin/ls\n", ""},
  };
  for (const auto& c : cases) {
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
  }
  // (U+0378 is unassigned, so no C library calls it printable; whether
  // U+200B is varies.)
  if (utf8.ok) {
    EXPECT_EQ(sh.run("cd $'a\\xffb\\xc3c\\u0378d\\u00e9e'").err,
              "jfsh:cd:1: no such file or directory: a\\M-^?b\\M-Cc\\u0378d\u00e9e\n");
  }
}

// Review round 3: the assignment's own `~` and `=cmd` after `:` reach only
// an operand that is the value itself: not what `=` assigns and reads
// back, nor after flags, `#`, or an outer ${…}.  A C1 control is `\M-^X`.
TEST(FollowupsM12, ReviewRound3AsZshC) {
  Utf8Ctype utf8;
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"y=${x:=a:~}; echo $y $x", "a:~ a:~\n"},
      {"y=${x::=a:~}; echo $y $x", "a:~ a:~\n"},
      {"y=${x=a:~}; echo $y $x", "a:~ a:~\n"},
      {"y=${x:=a:=ls}; echo $y $x", "a:=ls a:=ls\n"},
      {"a=(${x:=a:~}); echo $a $x", "a:~ a:~\n"},
      {"y=${${x:=a:~}}; echo $y", "a:~\n"},
      {"f() { local y=${x:=a:~}; echo $y $x; }; f", "a:~ a:~\n"},
      {"y=${x:=a:~}b; echo $y", "a:~b\n"},
      {"y=${(e)x:-a:~}; echo $y", "a:~\n"},
      {"y=${(V)x:-a:~}; echo $y", "a:~\n"},
      {"y=${(Q)x:-a:~}; echo $y", "a:~\n"},
      {"y=${(%)x:-a:~}; echo $y", "a:~\n"},
      {"y=${${x:-a:~}:h}; echo $y", ".\n"},
      {"y=${#x:-a:~}; echo $y", "3\n"},
      {"y=${x:-a:~}; echo $y", "a:/h\n"},
      {"y=${x:-a:=ls:b}; echo $y", "a:/bin/ls:b\n"},
  };
  for (const auto& c : cases) {
    sh.run("unset x y a");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  if (utf8.ok) {
    EXPECT_EQ(sh.run("cd $'\\xc2\\x80'").err, "jfsh:cd:1: no such file or directory: \\M-^@\n");
    EXPECT_EQ(sh.run("cd $'\\xc2\\x9b'").err, "jfsh:cd:1: no such file or directory: \\M-^[\n");
  }
}

// Review round 4: an operand's `~`, `=` and `:` stay zsh's tokens in an
// assignment's value through nesting, case and join flags, so the
// assignment's own filesub sees them; (e), (V), (Q), (%), `#`, modifiers,
// pattern operations and `=` rebuild the text.
TEST(FollowupsM12, ReviewRound4AsZshC) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"y=${(e)x:-${z:-a:~}}; echo $y", "a:~\n"},
      {"y=${#x:-${z:-a:~}}; echo $y", "3\n"},
      {"y=${${x:-${z:-a:~}}:h}; echo $y", ".\n"},
      {"y=${x:=${z:-a:~}}; echo $y $x", "a:~ a:~\n"},
      {"y=${x::=${z:-a:=ls}}; echo $y $x", "a:=ls a:=ls\n"},
      {"y=${(Q)x:-${z:-a:~}}; echo $y", "a:~\n"},
      {"y=${(V)x:-${z:-a:~}}; echo $y", "a:~\n"},
      {"y=${${x:-${z:-a:~}}%b}; echo $y", "a:~\n"},
      {"y=${x:-${z:-a:~}}; echo $y", "a:/h\n"},
      {"y=${x:-b${z:-a:~}}; echo $y", "ba:/h\n"},
      {"f() { local y=${x:=${z:-a:~}}; echo $y; }; f", "a:~\n"},
      {"a=(${x:=${z:-a:~}}); echo $a", "a:~\n"},
      {"y=${${x:-a:~}}; echo $y", "a:/h\n"},
      {"x=1; y=${${x:+a:~}}; echo $y", "a:/h\n"},
      {"y=${${x:=a:~}}; echo $y", "a:~\n"},
      {"y=${${${x:-a:~}}}; echo $y", "a:/h\n"},
      {"y=${${x:-a:~}#a}; echo $y", ":~\n"},
      {"y=${(j: :)${x:-a:~}}; echo $y", "a:/h\n"},
      {"y=${(L)${x:-a:~}}; echo $y", "a:/h\n"},
      {"y=${(U)x:-a:~}; echo $y", "A:/h\n"},
      {"y=${(s: :)x:-a:~}; echo $y", "a:/h\n"},
      {"y=${(q)x:-a:~}; echo $y", "a:/h\n"},
      {"y=${=x:-a:~}; echo $y", "a:/h\n"},
      {"y=${x:-a:~:h}; echo $y", "a:/h:h\n"},
      {"y=${${x:-a:=ls}}; echo $y", "a:/bin/ls\n"},
      {"y=${=x:-a:=ls}; echo $y", "a:/bin/ls\n"},
      {"a=(${=x:-a:~ b:~}); echo $a", "a:/h b:/h\n"},
      {"f() { local y=${${x:-a:~}}; echo $y; }; f", "a:/h\n"},
  };
  for (const auto& c : cases) {
    sh.run("unset x y z a");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  // Tokens past the operand's end: `~bc` is a user name.
  auto r = sh.run("unset x; y=${x:-a:~}bc; echo $y");
  EXPECT_EQ(r.err, "jfsh:1: no such user or named directory: bc\n");
}

// Review round 5: an assignment's `~` and `=cmd` come after any `:`
// (quoted or from an expansion); only the operand's own unquoted `~` and
// `=` are tokens, character by character (none from (e), (Q), (V), (%),
// a substitution or a parameter's value).
TEST(FollowupsM12, ReviewRound5AsZshC) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"y=\"a:\"~; echo $y", "a:/h\n"},
      {"y='a:'~; echo $y", "a:/h\n"},
      {"y=a\\:~; echo $y", "a:/h\n"},
      {"y=a:\\~; echo $y", "a:~\n"},
      {"v=a:; y=$v~; echo $y", "a:/h\n"},
      {"y=$(echo a:)~; echo $y", "a:/h\n"},
      {"y=${x:-a:}~; echo $y", "a:/h\n"},
      {"y=${x:-a:}=ls; echo $y", "a:/bin/ls\n"},
      {"a=(x \"b:\"~ c:\\~); echo $a", "x b:/h c:~\n"},
      {"y=${x:-${(e):-a:~}}; echo $y", "a:~\n"},
      {"y=${x:-${(%):-a:~}}; echo $y", "a:~\n"},
      {"y=${x:-${(Q):-a:~}}; echo $y", "a:~\n"},
      {"y=${x:-${(V):-a:~}}; echo $y", "a:~\n"},
      {"y=${x:-${(e)x:-a:~}b}; echo $y", "a:~b\n"},
      {"y=${x:-${(e)x:-a:~}:~}; echo $y", "a:~:/h\n"},
      {"y=${x:-a:~$(echo ':~')}; echo $y", "a:/h:~\n"},
      {"v=':~'; y=${x:-~$v}; echo $y", "/h:~\n"},
      {"v=':~'; y=${x:-a$v:~}; echo $y", "a:~:/h\n"},
  };
  for (const auto& c : cases) {
    sh.run("unset x y a v");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
}

// Review round 6: an assignment's value and an array's elements get `~`
// and `=cmd` at the start and after `:` (PREFORK_ASSIGN), not after `=`,
// which only a MAGIC_EQUAL_SUBST command word has (PREFORK_TYPESET, with
// `=cmd` too).  A case flag that changes a character's byte length keeps
// the operand's tokens in place.  Under SH_FILE_EXPANSION an assignment's
// are done on the word as written, after each `:` outside expansions.
TEST(FollowupsM12, ReviewRound6AsZshC) {
  Utf8Ctype utf8;
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"o=(--prefix=~/x); print -r -- $o", "--prefix=~/x\n"},
      {"f() { local -a t=(k=~); print -r -- $t; }; f", "k=~\n"},
      {"h=(k a=~); print -r -- $h", "k a=~\n"},
      {"y=${x:-a=~}; echo $y", "a=~\n"},
      {"y=${x:-a=~/x}; echo $y", "a=~/x\n"},
      {"typeset t=${x:-a=~}; echo $t", "a=~\n"},
      {"o=(${x:-a=~}); echo $o", "a=~\n"},
      {"S=${HOME:+--x=~}; echo $S", "--x=~\n"},
      {"y=a=~; echo $y", "a=~\n"},
      {"y=--opt=~/x; echo $y", "--opt=~/x\n"},
      {"typeset t=a=~; echo $t", "a=~\n"},
      {"export t=a=~; echo $t", "a=~\n"},
      {"o=(a=~); setopt magicequalsubst; o+=(b=~); echo $o", "a=~ b=~\n"},
      {"setopt magicequalsubst; print -r -- k==ls x=a:=ls a:=ls k=~ k=a:~",
       "k=/bin/ls x=a:/bin/ls a:=ls k=/h k=a:/h\n"},
      {"typeset -A h=(k a:~ j a=~); print -r -- ${h[k]} ${h[j]}", "a:/h a=~\n"},
      // SH_FILE_EXPANSION: as written, before the parameters.
      {"setopt globsubst shfileexpansion; y=${x:-a:~}; echo $y; y=a:~:=ls; echo $y; "
       "y=${x:-a}:~; echo $y; y=\"a:~\":~; echo $y",
       "a:~\na:/h:/bin/ls\na:/h\na:~:/h\n"},
      {"setopt globsubst shfileexpansion; v='~'; y=$v; echo $y; y=a:$v; echo $y; v='=ls'; "
       "y=$v; echo $y",
       "~\na:~\n=ls\n"},
      {"emulate sh -c 'y=${x:-a:~}; echo $y'", "a:~\n"},
      {"setopt shfileexpansion; a=(~ a:~); echo $a; setopt magicequalsubst; a=(x=~ b:x=~); "
       "echo $a; print x=~ a:x=~",
       "/h a:/h\nx=~ b:x=~\nx=/h a:x=/h\n"},
  };
  for (const auto& c : cases) {
    sh.run("unsetopt magicequalsubst globsubst shfileexpansion; unset x y o h t S v a");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  sh.run("unsetopt magicequalsubst globsubst shfileexpansion");
  auto r = sh.run("o=(=~)");
  EXPECT_EQ(r.err, "jfsh:1: ~ not found\n");
  EXPECT_EQ(r.rc, 1);
  if (utf8.ok) {
    EXPECT_EQ(sh.run("unset x; y=(${(L)x:-\u2c6f:\"~\" \u0130:~}); echo $y").out,
              "\u0250:~ i:/h\n");
  }
}

// Review round 7: SH_FILE_EXPANSION's `~` and `=cmd` are on the lexed
// word: those in a `${…}` count, those of a `$(…)` or `…` never, and any
// `:` (also `\:`) starts one in an assignment.  Under PREFORK_TYPESET the
// start goes first.  A BINF_MAGICEQUALS builtin not parsed as the reserved
// word (`builtin typeset`, `$t`, alias, hash) has PREFORK_TYPESET words;
// the reserved word's are never MAGIC_EQUAL_SUBST's.
TEST(FollowupsM12, ReviewRound7AsZshC) {
  Shell sh;
  sh.run("HOME=/h");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"emulate sh -c 'y=${x:-a:~/b}; echo $y; y=${x:-a:~:b}; echo $y; y=${x:-a:~}; echo $y'",
       "a:/h/b\na:/h:b\na:~\n"},
      {"emulate sh -c 'y=${x:+b}${x:-a:~/b}; echo $y; y=`echo a:~/x`; echo $y; "
       "y=$(echo a:~); echo $y'",
       "a:/h/b\na:~/x\na:~\n"},
      {"emulate sh -c 'a=(`echo a:~/x`); echo $a; y=$( (echo b) ; echo c:~/x):~; echo $y'",
       "a:~/x\nb c:~/x:/h\n"},
      {"emulate sh -c 'a=(${x:-a:~:b}); echo $a; y=a\\:~; echo $y; a=(a\\:~); echo $a'",
       "a:/h:b\na:/h\na:/h\n"},
      {"setopt magicequalsubst; echo k=$(echo a:~/x) k=`echo a:~/x`", "k=a:~/x k=a:~/x\n"},
      {"setopt magicequalsubst nonomatch; echo =ls=~ =zz=~", "=ls=/h =zz=/h\n"},
      {"builtin typeset a=b:~ c=x=~; echo $a $c", "b:/h x=~\n"},
      {"t=typeset; $t a=b:~; echo $a; \\typeset b=b:~; echo $b; noglob typeset c=b:~; echo $c",
       "b:/h\nb:/h\nb:/h\n"},
      {"builtin export a=b:~; echo $a; f() { builtin local a=b:~; echo $a; }; f",
       "b:/h\nb:/h\n"},
      {"alias x=~ y=a:~ z=a=~; alias x y z; alias q==ls; alias q",
       "x=/h\ny=a:/h\nz='a=~'\nq=/bin/ls\n"},
      {"hash foo==ls; hash | grep foo", "foo=/bin/ls\n"},
      {"setopt magicequalsubst; typeset \"a\"=b:~ \"c=d:~\"; echo $a $c", "b:~ d:~\n"},
      {"setopt posixbuiltins; command typeset a=b:~; echo $a", "b:/h\n"},
      {"setopt cshnullglob; echo /nonex* /bi?", "/bin\n"},
  };
  for (const auto& c : cases) {
    sh.run("emulate zsh; unset x y a b c t; unalias -m '*'; unhash -m foo");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  sh.run("emulate zsh");
  auto r = sh.run("setopt magicequalsubst; echo =ls=~");
  EXPECT_EQ(r.err, "jfsh:1: ls=~ not found\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("setopt magicequalsubst; echo =ls==ls").err, "jfsh:1: ls==ls not found\n");
  r = sh.run("unsetopt magicequalsubst; command typeset a=b:~");
  EXPECT_EQ(r.err, "jfsh:1: command not found: typeset\n");
  EXPECT_EQ(r.rc, 127);
}

namespace {

// A directory with an external `alias` that prints its first argument, as
// it reached it: the one the system may have (macOS's /usr/bin/alias runs
// sh's builtin) isn't everywhere.
sf::path external_alias() {
  static TempDir dir;
  static bool made = [] {
    dir.file("alias", "#!/bin/sh\nprintf '%s\\n' \"$1\"\n", sf::perms::owner_all);
    return true;
  }();
  (void)made;
  return dir.path;
}

}  // namespace

// Review round 8: a word read as the command (or a modifier) that gives
// no words or keeps a token (an active glob character, a literal `-`) ends
// the search for a BINF_MAGICEQUALS builtin; `builtin` and `exec` (with
// its options) may follow `builtin`.  Under PREFORK_TYPESET a word without
// `=` has only its start, ended by a `:`.  filesub's errors come left to
// right: the start, after the first `=`, after each `:`.
TEST(FollowupsM12, ReviewRound8AsZshC) {
  TempDir d;
  d.file("export", "", sf::perms::owner_read | sf::perms::owner_write);
  Shell sh;
  sh.run("HOME=/h");
  sh.run("PATH=" + external_alias().string() + ":$PATH");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"c=; $c export b=~/x; echo $b", "~/x\n"},
      {"c=(); \"${c[@]}\" local b=~/x; echo $b", "~/x\n"},
      {"c=; builtin $c export b=~/x; echo $b", "~/x\n"},
      {"setopt nullglob; nomatch* export b=~/x; echo $b", "~/x\n"},
      {" - typeset b=~/y; echo $b", "~/y\n"},
      {"x=-; $x typeset b=~/y; echo $b", "/h/y\n"},
      {"builtin builtin export b=~/x; echo $b", "/h/x\n"},
      {"c=(builtin); $c $c export b=~/x; echo $b", "/h/x\n"},
      {"(exec -l -a foo alias q=~/x q)", "q=/h/x\n"},
      {"builtin command alias q=~/x q", "q=~/x\n"},
      {"setopt magicequalsubst; echo ~:x =ls:x", "/h:x /bin/ls:x\n"},
      {"setopt magicequalsubst shfileexpansion; echo ~:x =ls:x", "/h:x /bin/ls:x\n"},
      {"setopt nonomatch magicequalsubst; echo =zz=~ =zz:~ k=~:=zz:~",
       "=zz=/h =zz:~ k=/h:=zz:/h\n"},
  };
  for (const auto& c : cases) {
    sh.run("emulate zsh; unset b c x; unalias -m '*'");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  sh.run("emulate zsh; unset b");
  EXPECT_EQ(sh.run("(cd " + d.path.string() + " && expor? b=~/x; echo $b)").out, "~/x\n");
  struct Error {
    const char* src;
    const char* err;
  } errors[] = {
      {"x=export; $x ~:x", "jfsh:export:1: not valid in this context: /h:x\n"},
      {"x=export; $x a==nosuch:=nosuch2", "jfsh:1: nosuch not found\n"},
      {"x=export; $x a==nosuch:~nosuchuser", "jfsh:1: nosuch not found\n"},
      {"a==nosuch:=nosuch2", "jfsh:1: nosuch not found\n"},
      {"setopt magicequalsubst; echo a==nosuch:=nosuch2", "jfsh:1: nosuch not found\n"},
      {"setopt shfileexpansion; x=export; $x a==nosuch:=nosuch2", "jfsh:1: nosuch not found\n"},
      {"y=a:=nosuch:~nosuchu", "jfsh:1: nosuch not found\n"},
  };
  for (const auto& e : errors) {
    sh.run("emulate zsh");
    auto r = sh.run(e.src);
    EXPECT_EQ(r.err, e.err) << e.src;
    EXPECT_EQ(r.rc, 1) << e.src;
  }
}

// Review round 9: each word read as the command or a modifier is checked
// for tokens, also after exec's and command's options; under POSIX_BUILTINS
// nothing after exec names a BINF_MAGICEQUALS builtin; exec's -a takes a
// word only when its value isn't in the same one; a later modifier clears
// what `builtin` or `command` chose, and noglob drops a `builtin` before
// it.  A local of a read-only special without a value has its value, type
// and base, read-only.
TEST(FollowupsM12, ReviewRound9AsZshC) {
  TempDir d;
  for (const char* f : {"export", "alias", "ab"})
    d.file(f, "", sf::perms::owner_read | sf::perms::owner_write);
  Shell sh;
  sh.run("HOME=/h");
  sh.run("PATH=" + external_alias().string() + ":$PATH");
  struct Case {
    const char* src;
    const char* out;
  } cases[] = {
      {"setopt posixbuiltins; command expor? b=~/x; echo $b", "~/x\n"},
      {"(exec alia? q=~/x q)", "q='~/x'\n"},
      {"(exec - alias q=~/x q)", "q='~/x'\n"},
      {"setopt posixbuiltins; (exec alias q=~/x q)", "q=~/x\n"},
      {"f() { echo fn \"$@\"; }; builtin noglob f; builtin noglob f a*; builtin - noglob f a*",
       "fn\nfn a*\nfn a*\n"},
      {"(exec -afoo alias q=~/x q); (exec -lafoo alias q=~/y q); (exec -al alias q=~/z q); "
       "(exec -aa alias q=~/w q)",
       "q=/h/x\nq=/h/y\nq=/h/z\nq=/h/w\n"},
      {"hash() { echo \"fn $@\"; }; (builtin exec hash a=~/x)", "fn a=~/x\n"},
      {":; - noglob echo a*; - builtin - noglob echo a*", "a*\na*\n"},
      {"f() { local LINENO HISTCMD; typeset -p LINENO HISTCMD; }; f",
       "typeset -i10 -r LINENO=0\ntypeset -i10 -r HISTCMD=0\n"},
  };
  for (const auto& c : cases) {
    sh.run("emulate zsh; unset b; unalias -m '*'; unfunction -m '*'");
    auto r = sh.run("(cd " + d.path.string() + " && " + c.src + ")");
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, "") << c.src;
  }
  auto ppid = sh.run("echo $PPID").out;
  EXPECT_EQ(sh.run("f() { local PPID; typeset -p PPID; echo $PPID; }; f").out,
            "typeset -i10 -r PPID=" + ppid + ppid);
}

// Review round 10: a read-only special, or a function's local of one,
// keeps -r and its type (an integer one, but $SECONDS, becomes no float);
// a nested local of one takes its caller's; -i alone gives no base.  An
// empty word after exec's options is zsh's error.
TEST(FollowupsM12, ReviewRound10AsZshC) {
  struct Case {
    const char* src;
    const char* out;
    const char* err;
    int         rc;
  } cases[] = {
      {"f() { local PPID; typeset +r PPID; echo $?; }; f", "",
       "f:typeset: PPID: can't change type of a special parameter\n", 1},
      {"f() { local PPID; local +r PPID; echo $?; }; f", "",
       "f:local: PPID: can't change type of a special parameter\n", 1},
      {"f() { local -F LINENO; echo $?; }; f", "",
       "f:local: LINENO: can't change type of a special parameter\n", 1},
      {"f() { local -E PPID; echo $?; }; f", "",
       "f:local: PPID: can't change type of a special parameter\n", 1},
      {"f() { local -F EUID; echo $?; }; f", "",
       "f:local: EUID: can't change type of a special parameter\n", 1},
      {"f() { local -F RANDOM; echo $?; }; f", "",
       "f:local: RANDOM: can't change type of a special parameter\n", 1},
      {"f() { local -E SECONDS; echo $?; }; f", "0\n", "", 0},
      {"f() { local PPID; typeset -F PPID; echo $?; }; f", "",
       "f:typeset: PPID: can't change type of a special parameter\n", 1},
      {"typeset +r PPID; echo $?", "",
       "jfsh:typeset:1: PPID: can't change type of a special parameter\n", 1},
      {"f() { local -i LINENO EUID; typeset -p LINENO; typeset -p EUID | sed 's/=.*//'; }; f",
       "typeset -ir LINENO=0\ntypeset -i EUID\n", "", 0},
      {"f() { local PPID; typeset -i8 PPID; echo $?; typeset -p PPID | sed 's/=.*//'; }; f",
       "0\ntypeset -i8 -r PPID\n", "", 0},
      {"x=; (exec -l $x alias q=~/x q)", "", "jfsh:1: exec requires a command to execute\n", 1},
      {"x=; (exec -- $x alias q=~/x q)", "", "jfsh:1: exec requires a command to execute\n", 1},
      {"x=; (exec -a $x foo alias q=~/x q)", "", "jfsh:1: exec requires a command to execute\n",
       1},
      {"x=; (exec -a foo $x alias q=~/x q)", "", "jfsh:1: exec flag -a requires a parameter\n",
       1},
      {"x=; (exec -afoo $x alias q=~/x q)", "", "jfsh:1: exec requires a command to execute\n",
       1},
      {"x=; (exec $x alias q=~/x q)", "q='~/x'\n", "", 0},
  };
  for (const auto& c : cases) {
    Shell sh;
    sh.run("HOME=/h");
    auto r = sh.run(c.src);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, c.rc) << c.src;
  }
  Shell sh;
  auto ppid = sh.run("echo -n $PPID").out;
  EXPECT_EQ(sh.run("g() { local PPID; typeset -p PPID; }; f() { local PPID; g; }; f; "
                   "h() { local -i8 PPID; g; }; h; f() { local -i PPID; typeset -p PPID; }; f")
                .out,
            "typeset -i10 -r PPID=" + ppid + "\ntypeset -i8 -r PPID=" + ppid
                + "\ntypeset -ir PPID=" + ppid + "\n");
}

#ifdef JFSH_BINARY
// An autoloaded TRAPxxx is the signal's trap, loaded when the signal
// comes; `trap` lists it, and replaces it.
TEST(FollowupsM12, AutoloadedTrapFunctions) {
  {
    // A load error in a script names $0, the function under
    // FUNCTION_ARGZERO; after a failed `autoload +X` it is an empty body.
    TempDir s;
    s.file("s", "autoload TRAPUSR1; kill -USR1 $$; echo after\n", sf::perms::owner_all);
    auto a = run_jfsh({"-f", "./s"}, s.path);
    EXPECT_EQ(a.out, "after\n");
    EXPECT_EQ(a.err, "TRAPUSR1:1: TRAPUSR1: function definition file not found\n");
    s.file("s2", "fpath=(./x); autoload +X TRAPUSR1; echo rc=$?; kill -USR1 $$; echo after $?\n",
           sf::perms::owner_all);
    auto b = run_jfsh({"-f", "./s2"}, s.path);
    EXPECT_EQ(b.out, "rc=1\nafter 0\n");
    EXPECT_EQ(b.err, "./s2:1: TRAPUSR1: function definition file not found\n");
  }
  {
    // Each `autoload +X` tries again; a call in between runs nothing.
    TempDir s;
    auto a = run_jfsh({"-f", "-c", "fpath=($PWD); autoload +X f; echo rc=$?; autoload +X f; "
                                   "echo rc=$?; f; echo call=$?; autoload +X f; echo rc=$?; "
                                   "whence -v f"}, s.path);
    EXPECT_EQ(a.out, "rc=1\nrc=1\ncall=0\nrc=1\nf is an autoload shell function\n");
    EXPECT_EQ(a.err, "jfsh:1: f: function definition file not found\n"
                     "jfsh:1: f: function definition file not found\n"
                     "jfsh:1: f: function definition file not found\n");
    auto b = run_jfsh({"-f", "-c", "fpath=($PWD); autoload +X f 2>/dev/null; echo 'echo body' > f; "
                                   "autoload +X f; f"}, s.path);
    EXPECT_EQ(b.out, "body\n");
    // A call after the failure is one of an empty function: redirections,
    // and `exec`, as for any other.
    auto c = run_jfsh({"-f", "-c", "fpath=(); autoload +X f 2>/dev/null; f > out; echo $?; "
                                   "ls out; f < nofile; echo $?; exec f; echo notreached"},
                      s.path);
    EXPECT_EQ(c.out, "0\nout\n1\n");
    EXPECT_EQ(c.err, "jfsh:1: no such file or directory: nofile\n");
    EXPECT_EQ(c.rc, 0);
    // `.` of a missing file in a script names it ($0 under FUNCTION_ARGZERO).
    s.file("s", ". ./nofile\n", sf::perms::owner_all);
    EXPECT_EQ(run_jfsh({"-f", "./s"}, s.path).err,
              "./nofile:.:1: no such file or directory: ./nofile\n");
  }
  TempDir d;
  sf::create_directories(d.path / "fp");
  d.file("fp/TRAPUSR1", "echo got usr1 $1\n", sf::perms::owner_all);
  d.file("fp/TRAPEXIT", "echo exiting\n", sf::perms::owner_all);
  str pre = "fpath=(" + (d.path / "fp").string() + "); ";
  auto r = run_jfsh(
      {"-f", "-c", pre + "autoload TRAPUSR1; kill -USR1 $$; kill -USR1 $$; echo after"}, d.path);
  // (Its argument is the signal's number, which varies: 30 on macOS.)
  str usr1 = "got usr1 " + s::to_string(SIGUSR1) + "\n";
  EXPECT_EQ(r.out, usr1 + usr1 + "after\n");
  EXPECT_EQ(r.rc, 0);
  EXPECT_EQ(run_jfsh({"-f", "-c", pre + "autoload TRAPUSR1; trap"}, d.path).out,
            "TRAPUSR1 () {\n\t# undefined\n\tbuiltin autoload -X\n}\n");
  EXPECT_EQ(run_jfsh({"-f", "-c", pre + "autoload TRAPUSR1; trap 'echo cmd' USR1; "
                                         "kill -USR1 $$; functions TRAPUSR1"},
                     d.path).out,
            "cmd\n");
  EXPECT_EQ(run_jfsh({"-f", "-c", pre + "autoload TRAPEXIT; echo body"}, d.path).out,
            "body\nexiting\n");
  auto missing = run_jfsh({"-f", "-c", "fpath=(); autoload TRAPUSR1; kill -USR1 $$; echo after $?"},
                          d.path);
  EXPECT_EQ(missing.out, "after 0\n");
  EXPECT_EQ(missing.err, "jfsh:1: TRAPUSR1: function definition file not found\n");
}

// $UID, $EUID, $GID and $EGID: never taken from the environment (zsh's
// PM_DONTIMPORT), nor histchars; a failed setuid ends the line with 1, but
// a new local's with 0, and `(( ))` takes it back with 2.
TEST(FollowupsM12, ProcessIdParameters) {
  if (::geteuid() == 0) GTEST_SKIP() << "root may change its IDs";
  TempDir d;
  str uid = s::to_string(::getuid());
  struct Case {
    const char* src;
    const char* out;
    const char* err;
    int rc;
  } cases[] = {
      {"typeset UID=12345; echo after", "",
       "jfsh:1: failed to change user ID: operation not permitted\n", 1},
      {"read UID <<< 12345; echo after", "",
       "jfsh:1: failed to change user ID: operation not permitted\n", 1},
      {": ${UID::=12345}; echo after", "",
       "jfsh:1: failed to change user ID: operation not permitted\n", 1},
      {"(( UID = 12345 )); echo after $?", "after 2\n",
       "jfsh:1: failed to change user ID: operation not permitted\n", 0},
      {"unset EUID; EUID=12345; echo after", "",
       "jfsh:1: failed to change effective user ID: operation not permitted\n", 1},
      {"f() { local UID=1; }; f", "", "f: failed to change user ID: operation not permitted\n", 0},
      {"f() { typeset -g UID=1; }; f", "",
       "f: failed to change user ID: operation not permitted\n", 1},
      {"autoload -Uz nosuchfn; exec nosuchfn; echo after $?", "",
       "jfsh:1: nosuchfn: function definition file not found\n", 1},
      // In front of a command the setter runs too: a failure stops the
      // command (a function's line); a success exports the value.
      {"UID=0 /usr/bin/id -u; echo st=$?", "st=1\n",
       "jfsh:1: failed to change user ID: operation not permitted\n", 0},
      {"f() { echo $UID; }; UID=0 f; echo after", "",
       "jfsh:1: failed to change user ID: operation not permitted\n", 1},
      {"(( x=1, UID=0, y=2 )); echo st=$? x=$x y=$y", "st=2 x=1 y=\n",
       "jfsh:1: failed to change user ID: operation not permitted\n", 0},
      {"a[UID=0]=1; echo after", "", "jfsh:1: failed to change user ID: operation not permitted\n",
       1},
  };
  for (const auto& c : cases) {
    auto r = run_jfsh({"-f", "-c", c.src}, d.path);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, c.rc) << c.src;
  }
  auto r = run_jfsh({"-f", "-c",
                     "exec /usr/bin/env UID=12345 EUID=12345 GID=12345 EGID=12345 histchars=xyz "
                     JFSH_BINARY " -f -c 'echo $UID $EUID $histchars; typeset -p UID; "
                     "env | grep -c \"^E\\?[UG]ID=\"'"},
                    d.path);
  EXPECT_EQ(r.out, uid + " " + s::to_string(::geteuid()) + " !^#\ntypeset -i10 UID=" + uid
                   + "\n0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(run_jfsh({"-f", "-c", "UID=" + uid + " env | grep '^UID'"}, d.path).out,
            "UID=" + uid + "\n");
}

// `exec` of a builtin or a function runs it in the shell, which then exits
// with its status, without the EXIT trap (zsh's fake exec); POSIX_BUILTINS
// leaves exec to external commands.
TEST(FollowupsM12, ExecOfBuiltinsAndFunctions) {
  TempDir d;
  struct Case {
    const char* src;
    const char* out;
    const char* err;
    int rc;
  } cases[] = {
      {"exec . ./nosuch; echo after $?", "", "jfsh:.:1: no such file or directory: ./nosuch\n",
       127},
      {"echo 'echo in-s; exit 4' > s; exec . ./s; echo after $?", "in-s\n", "", 4},
      {"f() { trap 'echo fbye' EXIT; echo in-f; }; trap 'echo bye' EXIT; exec f; echo after",
       "in-f\nfbye\n", "", 0},
      {"exec print -r p; echo after", "p\n", "", 0},
      {"exec : ; echo after $?", "", "", 0},
      {"exec false; echo after", "", "", 1},
      {"exec cd /nonexist; echo after $?", "",
       "jfsh:cd:1: no such file or directory: /nonexist\n", 1},
      {"x() { exec print in-x; echo no; }; x; echo after", "in-x\n", "", 0},
      {"( exec print sub ); echo after $?", "sub\nafter 0\n", "", 0},
      {"exec print out > /dev/null; echo after", "", "", 0},
      {"trap 'echo bye' EXIT; exec exit 3", "bye\n", "", 3},
      {"f() { exec return 4; echo no; }; f; echo after $?", "", "", 4},
      {"zshexit() { echo hook; }; exec true", "", "", 0},
      {"setopt posixbuiltins; exec print hi; echo after $?", "",
       "jfsh:1: command not found: print\n", 127},
      {"exec builtin print bb; echo after", "bb\n", "", 0},
      // A redirection that fails leaves the shell going on, status 1.
      {"exec echo hi < /nonexist; echo after $?", "after 1\n",
       "jfsh:1: no such file or directory: /nonexist\n", 0},
      {"exec echo hi > /nonexist/x; echo after $?", "after 1\n",
       "jfsh:1: no such file or directory: /nonexist/x\n", 0},
      {"f() { echo inf; }; exec f < /nonexist; echo after $?", "after 1\n",
       "jfsh:1: no such file or directory: /nonexist\n", 0},
      {"g() { exec echo x < /nonexist; echo inf $?; }; g; echo after $?", "inf 1\nafter 0\n",
       "g: no such file or directory: /nonexist\n", 0},
      {"exec noglob echo *", "*\n", "", 0},
      {"exec -a x noglob echo *", "*\n", "", 0},
      {"EUID=1; echo after $?", "",
       "jfsh:1: failed to change effective user ID: operation not permitted\n", 1},
      {"f() { local EUID=1; echo in; }; f; echo after $?", "",
       "f: failed to change effective user ID: operation not permitted\n", 0},
  };
  for (const auto& c : cases) {
    // (root may change its IDs)
    if (strv(c.src).find("EUID") != strv::npos and ::geteuid() == 0) continue;
    auto r = run_jfsh({"-f", "-c", c.src}, d.path);
    EXPECT_EQ(r.out, c.out) << c.src;
    EXPECT_EQ(r.err, c.err) << c.src;
    EXPECT_EQ(r.rc, c.rc) << c.src;
  }
}
#endif

}  // namespace jfsh::test
