// M20 phase 20jj: joined empty elements, the order of flags, what splits an
// operand, and small cases of conditions, functions, loops and EXIT traps.
// Expected values from zsh 5.9 (`zsh -f`).  Each script runs in the binary
// as a file, a -c string and standard input; a file's messages are compared
// too (`S` for the script's path).

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

// What the C library says of EILSEQ.
#ifdef __GLIBC__
#define EILSEQ_TEXT "invalid or incomplete multibyte or wide character"
#else
#define EILSEQ_TEXT "illegal byte sequence"
#endif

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
  const char* err;   // as a file's
};

str slurp(const sf::path& p) {
  s::ifstream f{p};
  return str(s::istreambuf_iterator<char>(f), {});
}

// Runs `src` in an empty directory, in a session of its own (some signal
// themselves).
void expect_run(const Case& c, Form form) {
  TempDir io, dir;
  sf::path script = io.path / "s", out = io.path / "out",
           err = io.path / "err";
  { s::ofstream{script} << c.src << '\n'; }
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
  if (form != File) return;
  str told = slurp(err);
  const str path = script.string();
  for (auto at = told.find(path); at != str::npos; at = told.find(path, at + 1))
    told.replace(at, path.size(), "S");
  EXPECT_EQ(told, c.err) << c.src;
}

void expect_case(const Case& c) {
  for (Form form : {File, String, Input})
    if (c.forms & form) expect_run(c, form);
}

// INT before a WINCH that came after it, a comment before a condition's `(` or `}`,
// and (Q) of a value with a quote or substitution left open.
TEST(JoinsFlagsM20jj, SignalsCommentsAndBadPatterns) {
  const Case cases[] = {
      {"trap 'echo term; exit 143' TERM\n"
       "( kill -TERM $$; kill -HUP $$; sleep .05 )\n"
       "echo no",
       "", 1, All,
       ""},
      {"setopt nomultibyte\n"
       "v='a:s\"x\"y\"'\n"
       "for ((i=0;i<256;i++)); do v+=${(#)i}; done\n"
       "p=x\n"
       "y=${v:s/a/$p/}\n"
       "print $#y",
       "257\n", 0, All,
       ""},
      {"set -e\n"
       "TRAPINT() { return 7 }\n"
       "f1() { ( kill -INT $$; sleep .03 ) }\n"
       "f3() { while f1; do print w; break; done }\n"
       "{ f3 } always { break }",
       "", 1, All,
       "S:break:5: not in while, until, select, or repeat loop\n"},
      {"trap 'print w' WINCH; trap 'print i' INT; ( kill -INT $$; kill -WINCH $$; sleep .02 ) | cat; print e",
       "i\n"
       "w\n"
       "e\n", 0, All,
       ""},
      {"n=x; setopt shglob kshglob\n"
       "[[ $n = # c\n"
       "(a b) ]]; print $?",
       "", 1, File | Input,
       "S:3: parse error: condition expected: $n\n"},
      {"[[ ab = # c\n"
       "} ]]; print $?",
       "", 1, All,
       "S:2: parse error: condition expected: ab\n"},
      {"v=$'\\nq`t>\\\\| r\\\\)'; print -m ${(Q)v} x y; print $?",
       "\n"
       "0\n", 0, All,
       ""},
      {"v='a$('; print -r -- \"x${${(QX)v}[1]}y\"; print e $?",
       "xy\n"
       "e 0\n", 0, All,
       "S:1: parse error in parameter value\n"},
      {"v='a`'; print -r -- \"x${${(QX)v}[1]:-d}y\"; print e $?",
       "xdy\n"
       "e 0\n", 0, All,
       "S:1: unmatched `\n"},
      {"v='a${'; print -r -- x ${${(QX)v}[@]} y; print e $?",
       "x y\n"
       "e 0\n", 0, All,
       "S:1: closing brace expected\n"},
      {"v='a\"'; f() { print -r -- \"x${${u:-${(QX)v}}[1]}y\"; print in }; f; print e $?",
       "xy\n"
       "in\n"
       "e 0\n", 0, All,
       "f: unmatched \"\n"},
      {"v='a$('; print -r -- \"x${${(QX)v}}y\"; print e $?",
       "", 1, All,
       "S:1: parse error in parameter value\n"},
      {"v='a$('; print -r -- \"x${${(QX)v}:-d}y\"; print e $?",
       "", 1, All,
       "S:1: parse error in parameter value\n"},
      {"v='a$('; print x > f\"${${(QX)v}[1]}\"; print e $?; ls",
       "e 0\n"
       "f\n", 0, All,
       "S:1: parse error in parameter value\n"},
      {"v='a$('; print -r -- \"x${\"${(QX)v}\"[1]}y\"; print e $?",
       "xy\n"
       "e 0\n", 0, All,
       "S:1: parse error in parameter value\n"},
      {"v=$'\\nq`t>\\\\| r\\\\)'; print -r -- ${(Q)v} | cat -e",
       "$\n"
       "q`t>\\| r\\)$\n", 0, All,
       ""},
      {"v=$'q`t\\\\|'; print -r -- ${(Q)v} | cat -e; print -m ${(Q)v} x; print $?",
       "q`t\\|$\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"v=$'q`t\\\\)'; print -r -- ${(Q)v}; print -m ${(Q)v} x y; print $?",
       "q`t\\)\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"v=$'q`t\\\\) \\\\('; print -r -- ${(Q)v}; print -m ${(Q)v} x y; print $?",
       "q`t\\) \\(\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"v=$'q`\\\\| r\\\\)'; w=${(Q)v}; print -m $w x y; print $?",
       "\n"
       "0\n", 0, All,
       ""},
      {"v='a$(b\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a$(b\\) a$(b\\) a$(b\\)\n"
       "a$(b\\)\n"
       "a$(b\\) x\n", 0, All,
       ""},
      {"v='a$((1\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a$((1\\) a$((1\\) a$((1\\)\n"
       "a$((1\\)\n"
       "a$((1\\) x\n", 0, All,
       ""},
      {"v='a$[1\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a$[1\\) a$[1\\) a$[1\\)\n"
       "a$[1\\)\n"
       "a$[1\\) x\n", 0, All,
       ""},
      {"v='a`b\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a`b\\) a`b\\) a`b\\)\n"
       "a`b\\)\n"
       "a`b\\) x\n", 0, All,
       ""},
      {"v='a`b\\`c\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a`b\\`c\\) a`b\\`c\\) a`b\\`c\\)\n"
       "a`b\\`c\\)\n"
       "a`b\\`c\\) x\n", 0, All,
       ""},
      {"v='a`b`c`\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a`b`c`\\) a`b`c`\\) a`b`c`\\)\n"
       "a`b`c`\\)\n"
       "a`b`c`\\) x\n", 0, All,
       ""},
      {"v='\"a`b\\)\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"a`b\\)\" \"a`b\\)\" \"a`b\\)\"\n"
       "\"a`b\\)\"\n"
       "\"a`b\\)\" x\n", 0, All,
       ""},
      {"v='\"a`b\"\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"a`b\"\\) \"a`b\"\\) \"a`b\"\\)\n"
       "\"a`b\"\\)\n"
       "\"a`b\"\\) x\n", 0, All,
       ""},
      {"v='\\``a\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\\``a\\) \\``a\\) \\``a\\)\n"
       "\\``a\\)\n"
       "\\``a\\) x\n", 0, All,
       ""},
      {"v=''\\''x'\\''`y'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "'x'`y 'x'`y 'x'`y\n"
       "'x'`y\n"
       "'x'`y x\n", 0, All,
       ""},
      {"v='\"x\"`y \"z\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"x\"`y \"z\" \"x\"`y \"z\" \"x\"`y \"z\"\n"
       "\"x\"`y \"z\"\n"
       "\"x\"`y \"z\" x\n", 0, All,
       ""},
      {"v='x`\"y\"`\\z'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "x`\"y\"`z x`\"y\"`z x`\"y\"`z\n"
       "x`\"y\"`z\n"
       "x`\"y\"`z x\n", 0, All,
       ""},
      {"v='\"x`y\\`z\"\\q'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"x`y\\`z\"\\q \"x`y\\`z\"\\q \"x`y\\`z\"\\q\n"
       "\"x`y\\`z\"\\q\n"
       "\"x`y\\`z\"\\q x\n", 0, All,
       ""},
      {"v='\"x$(y\"\\q'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"x$(y\"\\q \"x$(y\"\\q \"x$(y\"\\q\n"
       "\"x$(y\"\\q\n"
       "\"x$(y\"\\q x\n", 0, All,
       ""},
      {"v=' `\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       " `\\)  `\\)  `\\)\n"
       " `\\)\n"
       " `\\) x\n", 0, All,
       ""},
      {"v='a b`\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a b`\\) a b`\\) a b`\\)\n"
       "a b`\\)\n"
       "a b`\\) x\n", 0, All,
       ""},
      {"v='$'\\''\\n'\\''`\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$'\\n'`\\) $'\\n'`\\) $'\\n'`\\)\n"
       "$'\\n'`\\)\n"
       "$'\\n'`\\) x\n", 0, All,
       ""},
      {"v='a)b`\\)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a)b`\\) a)b`\\) a)b`\\)\n"
       "a)b`\\)\n"
       "a)b`\\) x\n", 0, All,
       ""},
      {"v='$(echo \"x\") \"y\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$(echo \"x\") y $(echo \"x\") y $(echo \"x\") y\n"
       "$(echo \"x\") y\n"
       "$(echo \"x\") y x\n", 0, All,
       ""},
      {"v='`echo \"x\"` \"y\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "`echo \"x\"` y `echo \"x\"` y `echo \"x\"` y\n"
       "`echo \"x\"` y\n"
       "`echo \"x\"` y x\n", 0, All,
       ""},
      {"v='\"a$(echo \"x\")b\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a$(echo \"x\")b a$(echo \"x\")b a$(echo \"x\")b\n"
       "a$(echo \"x\")b\n"
       "a$(echo \"x\")b x\n", 0, All,
       ""},
      {"v='$((1+\"2\"))\"b\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$((1+\"2\"))b $((1+\"2\"))b $((1+\"2\"))b\n"
       "$((1+\"2\"))b\n"
       "$((1+\"2\"))b x\n", 0, All,
       ""},
      {"v='$[ \"1\" ]\"b\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$[ \"1\" ]b $[ \"1\" ]b $[ \"1\" ]b\n"
       "$[ \"1\" ]b\n"
       "$[ \"1\" ]b x\n", 0, All,
       ""},
      {"v='\"a$(b\" \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"a$(b\" \\c \"a$(b\" \\c \"a$(b\" \\c\n"
       "\"a$(b\" \\c\n"
       "\"a$(b\" \\c x\n", 0, All,
       ""},
      {"v='\"a$[b\" \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"a$[b\" \\c \"a$[b\" \\c \"a$[b\" \\c\n"
       "\"a$[b\" \\c\n"
       "\"a$[b\" \\c x\n", 0, All,
       ""},
      {"v='\"a${b\" \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "\"a${b\" \\c \"a${b\" \\c \"a${b\" \\c\n"
       "\"a${b\" \\c\n"
       "\"a${b\" \\c x\n", 0, All,
       ""},
      {"v='$(a \\\"b) \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$(a \\\"b) c $(a \\\"b) c $(a \\\"b) c\n"
       "$(a \\\"b) c\n"
       "$(a \\\"b) c x\n", 0, All,
       ""},
      {"v='$(a '\\''b'\\'') \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$(a 'b') c $(a 'b') c $(a 'b') c\n"
       "$(a 'b') c\n"
       "$(a 'b') c x\n", 0, All,
       ""},
      {"v='`a \\b \\`c\\`` \\d'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "`a \\b `c`` d `a \\b `c`` d `a \\b `c`` d\n"
       "`a \\b `c`` d\n"
       "`a \\b `c`` d x\n", 0, All,
       ""},
      {"v='a$(b)$(c \\d'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "a$(b)$(c \\d a$(b)$(c \\d a$(b)$(c \\d\n"
       "a$(b)$(c \\d\n"
       "a$(b)$(c \\d x\n", 0, All,
       ""},
      {"v='$(case x in x) echo \"y\";; esac) \\c'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}; a=(\"$v\" \"$v x\"); print -rl -- ${(Q)a}",
       "$(case x in x) echo \"y\";; esac) c $(case x in x) echo \"y\";; esac) c $(case x in x) echo \"y\";; esac) c\n"
       "$(case x in x) echo \"y\";; esac) c\n"
       "$(case x in x) echo \"y\";; esac) c x\n", 0, All,
       ""},
      {"v='a`b'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a`b\n", 0, All,
       "(eval):1: unmatched `\n"},
      {"v='a$(b'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a$(b\n", 0, All,
       "(eval):1: parse error in parameter value\n"},
      {"v='a$[b'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a$[b\n", 0, All,
       "(eval):1: parse error in parameter value\n"},
      {"v='a$((b'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a$((b\n", 0, All,
       "(eval):1: parse error in parameter value\n"},
      {"v='a`b\"c'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a`b\"c\n", 0, All,
       "(eval):1: unmatched `\n"},
      {"v='a${b'; eval 'print -r -- ${(QX)v}'; print $?; print -r -- ${(Q)v}",
       "1\n"
       "a${b\n", 0, All,
       "(eval):1: closing brace expected\n"},
      {"v='`a \\\\ b \\$c \\q \"\\\\\"`'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}",
       "`a \\ b $c \\q \"\\\"` `a \\ b $c \\q \"\\\"` `a \\ b $c \\q \"\\\"`\n", 0, All,
       ""},
      {"v='\"`a \\\\ b \\$c \\q \\\"\\\\\"`\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}",
       "`a \\ b $c \\q \"\\\"` `a \\ b $c \\q \"\\\"` `a \\ b $c \\q \"\\\"`\n", 0, All,
       ""},
      {"v='$(a \\\\ \\$ \\q)'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}",
       "$(a \\\\ \\$ \\q) $(a \\\\ \\$ \\q) $(a \\\\ \\$ \\q)\n", 0, All,
       ""},
      {"v='\"$(a \\\\ \\$ \\\" \\q)\"'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}",
       "$(a \\\\ \\$ \\\" \\q) $(a \\\\ \\$ \\\" \\q) $(a \\\\ \\$ \\\" \\q)\n", 0, All,
       ""},
      {"v='$'\\''a'\\'' `b '\\''c'\\''`'; print -r -- ${(Q)v} \"${(Q)v}\" ${v:Q}",
       "a `b 'c'` a `b 'c'` a `b 'c'`\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// An empty element joined, split, quoted or measured (zsh's Nularg).
TEST(JoinsFlagsM20jj, EmptyElementsJoined) {
  const Case cases[] = {
      {"o=(git '' ab); print -r -- \"[${(l:4::.:)\"${o[@]}\"}]\"",
       "[ ab]\n", 0, All,
       ""},
      {"o=(git '' ab); print -r -- \"${(qqqq)\"${o[@]}\"}\"",
       "$'git \\241 ab'\n", 0, All,
       ""},
      {"o=(''); n=(git); print -rl -- [${${u:-$o}:^n}]",
       "", 1, All,
       "S:1: no matches found: []\n"},
      {"o=(); print -rl -- x ${(q)^${u:-\"${o[@]}\"}} y",
       "x\n"
       "y\n", 0, All,
       ""},
      {"a=(${=:-x}); print -rl -- \"${=u:-a }${=u:- b}\"",
       "a\n"
       "b\n", 0, All,
       ""},
      {"IFS=; b=(1 2); a=(); set -- \"${=b:^a}\"; print $#",
       "0\n", 0, All,
       ""},
      {"o=('' ''); print -r -- \"[${(j::)${:-\"${o[@]}\"}:Q}]\"",
       "[ ]\n", 0, All,
       ""},
      {"IFS=; l='a b'; print \"${#${(A)=u::=$l}}\"",
       "1\n", 0, All,
       ""},
      {"IFS=; a=('' ''); print -r -- \"[${(A)${a[@]}:-u}]\"",
       "[]\n", 0, All,
       ""},
      {"IFS=; a=('' ''); print -r -- \"[${(A)${a[@]}:+z}]\"",
       "[z]\n", 0, All,
       ""},
      {"set -A s; print -r -- \"[${s[0,2][@]:-u}]\"",
       "[]\n", 0, All,
       ""},
      {"a=; set -- \"${(@)\"$a\"}\"; print $#; set -- \"${(A)\"$a\"}\"; print $#",
       "", 1, All,
       "S:1: bad substitution\n"},
      {"a=(); set -- \"${(q)^u:-${a[@]}}\"; print $#",
       "0\n", 0, All,
       ""},
      {"a=(); print ${#a[(R)x]} \"${#a[(R)x]}\"",
       "1 1\n", 0, All,
       ""},
      {"o=(''); print -r -- \"[${(g::)\"${o[@]}\"}]\" | od -c | sed 's/  */ /g; s/ $//'",
       "0000000 [ 241 ] \\n\n"
       "0000004\n", 0, All,
       ""},
      {"o=(git '' ab); print -r -- \"${(q+)\"${o[@]}\"}\" | od -c | sed 's/  */ /g; s/ $//'",
       "0000000 ' g i t 241 a b ' \\n\n"
       "0000013\n", 0, All,
       ""},
      {"o=('' '' ''); print -r -- \"[${(j::)${:-\"${o[@]}\"}:Q}]\"",
       "[ ]\n", 0, All,
       ""},
      {"a=('a*' '(b|c)'); eval \"${(zU)=u-\"${a[@]}\"}\"; print $?",
       "1\n", 0, All,
       "(eval):1: no matches found: A*\n"},
      {"l='k m'; unset IFS; v=${(zq)=1+${(z)=l}}; print -r -- $v",
       "''\n", 0, All,
       ""},
      {"a=(x y); print -r -- ${(q)${(~j:|:)a}}",
       "", 1, All,
       "S:1: no matches found: x|y\n"},
      {"setopt shwordsplit; typeset -A h; a=(p q); h[${(q)${(~j:|:)u:-${a[@]}}}]=1; print -rl -- ${(k)h}",
       "p|q\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-${v:-a,b}}",
       "a,b\n", 0, All,
       ""},
      {"emulate ksh; IFS='!'; g() { print $#; }; g ${u:-*(!(ab))}",
       "1\n", 0, All,
       ""},
      {"l='abc'; IFS=$'\\n'; print -rl -- ${(A)=u:-${(s:b:)l} pp}",
       "a\n"
       "c pp\n", 0, All,
       ""},
      {"setopt ksharrays; a=(); b=(1 2); print -r -- [${${(P)=a:^b}}]",
       "", 1, All,
       "S:1: no matches found: []\n"},
      {"a=(); print -rl -- ${#a[(R)x]} \"${#a[(R)x]}\" ${#a[(r)x]} ${#a[(I)x]} ${#a[1]} ${#a[2]} \"[${a[(R)x]}]\"",
       "1\n"
       "1\n"
       "0\n"
       "1\n"
       "0\n"
       "0\n"
       "[]\n", 0, All,
       ""},
      {"a=(); print -rl -- ${#a[(Re)x]} ${#a[(RI)x]} ${#a[(k)x]} ${#a[(K)x]} ${#a[0]} ${#a[0,0]} ${#a[1,0]} ${#a[1,1]}",
       "1\n"
       "1\n"
       "0\n"
       "1\n"
       "1\n"
       "1\n"
       "0\n"
       "0\n", 0, All,
       ""},
      {"o=('' ''); print -r -- \"[${(Qj::)${:-\"${o[@]}\"}}]\"",
       "[ ]\n", 0, All,
       ""},
      {"o=('' '' a); print -r -- \"${(l:5::.:j::)${:-\"${o[@]}\"}}\"",
       "..a\n", 0, All,
       ""},
      {"o=('' '' a); print -r -- \"${(l:5::.:j::)\"${o[@]}\"}\"",
       "..a\n", 0, All,
       ""},
      {"print -rl -- \"${=u:-a }${=u:- b}\" | cat -e",
       "a$\n"
       "b$\n", 0, All,
       ""},
      {"print -rl -- \"${=u:- }${=u:- }\" | cat -e",
       "$\n"
       "$\n", 0, All,
       ""},
      {"print -rl -- \"x${=u:- }${=u:- }y\" | cat -e",
       "x$\n"
       "y$\n", 0, All,
       ""},
      {"print -rl -- \"${=u:-a }${=u:- }${=u:-b}\" | cat -e",
       "a$\n"
       "b$\n", 0, All,
       ""},
      {"a=(1 ''); print -rl -- \"$a[@]${=u:- b}\" | cat -e",
       "1$\n"
       "b$\n", 0, All,
       ""},
      {"print -rl -- \"${=u:-a }${e}${=u:- b}\" | cat -e",
       "a$\n"
       "b$\n", 0, All,
       ""},
      {"v=\"${=u:-a }${=u:- b}\"; print -rl -- \"${v[@]}\" | cat -e",
       "a$\n"
       "b$\n", 0, All,
       ""},
      {"print -rl -- \"${=u:-a }${=u:- b}${=u:- c}${=u:-d }\" | cat -e",
       "a$\n"
       "b$\n"
       "cd$\n"
       "$\n", 0, All,
       ""},
      {"print -rl -- \"${=u:-a }${=u:- b }${=u:- c}\" | cat -e",
       "a$\n"
       "b$\n"
       "c$\n", 0, All,
       ""},
      {"IFS=,; print -rl -- \"${=u:-,}${=u:-,b}\" ${=u:-,}x x${=u:-,} | cat -e",
       "$\n"
       "b$\n"
       "x$\n"
       "x$\n", 0, All,
       ""},
      {"IFS=' ,'; print -rl -- \"${=u:-a ,}${=u:- ,b}\" | cat -e",
       "a$\n"
       "b$\n", 0, All,
       ""},
      {"IFS=,; y=(${=u:-${v:-a,b},c}); print -rl -- $y",
       "a,b\n"
       "c\n", 0, All,
       ""},
      {"IFS=,; for i in ${=u:-${v:-{a,b}}}; do print -r -- $i; done",
       "a\n"
       "b\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-x{a,${v:-b,c}}}",
       "xa\n"
       "xb,c\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-(a,b)} ${=u:-((a,b),c),d} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"IFS=' '; print -rl -- ${=u:-(a b)} ${=u:-((a b) c) d} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"setopt nonomatch; print -rl -- ${=u:-(a b)} ${=u:-((a b) c) d} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"setopt nonomatch; print -rl -- ${=u:-a) b c} ${=u:-a) b (c d) e} | cat",
       "", 0, All,
       "S:1: bad pattern: a) b (c\n"},
      {"setopt nonomatch; IFS=-; print -rl -- ${=u:-(a-b)} ${=u:-([a-b])} ${=u:-[a-b]} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"setopt nonomatch shwordsplit; print -rl -- ${u:-(a b)} ${u:-(a b) c} \"${u:-(a b)}\" | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"setopt nonomatch; set -- ${=u:-(a b)}; print $#; f() { print $#; }; f ${=u:-x$(print a b)y (c d)}",
       "", 1, All,
       "S:1: number expected\n"},
      {"setopt nonomatch; v=${=u:-(a b) c}; print -r -- $v; v=(${=u:-(a b) c}); print $#v",
       "(a b) c\n", 1, All,
       "S:1: number expected\n"},
      {"emulate sh; g() { echo $#; }; g ${u:-(a b)} ; g ${u:-(a b) c}",
       "1\n"
       "2\n", 0, All,
       ""},
      {"touch ab ac; print -rl -- ${=u:-a(b|c) x} ${=u:-a(b |c) x} ${=u:-(a)[b c] x}(N) | cat",
       "", 0, All,
       "S:1: bad pattern: (a)[b\n"},
      {"IFS=é; print -rl -- ${=u:-(aéb)} ${=u:-aéb} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"IFS=,; print -rl -- ${=u:-(${w:-a,b},c)} ${=u:-(${w:-(a,b)},c),d} | cat",
       "", 0, All,
       "S:1: number expected\n"},
      {"setopt shglob; print -rl -- ${=u:-(a b)}",
       "(a b)\n", 0, All,
       ""},
      {"f() { emulate -L sh; g() { echo $#; }; g ${u:-(a b)} ; g ${u:-(a b) c}; }; f",
       "1\n"
       "2\n", 0, All,
       ""},
      {"emulate ksh; g() { echo $#; }; g ${u:-*(a b)} ; g ${u:-*(a b) c}",
       "1\n"
       "2\n", 0, All,
       ""},
      {"emulate ksh; g() { echo $#; }; g ${u:-(a b)} ; g ${u:-@(a b|c d) c}; touch 'a b'; print -r -- ${u:-@(a b|c d)}",
       "1\n"
       "2\n"
       "a b\n", 0, All,
       ""},
      {"emulate ksh; touch 'a b'; print -r -- ${u:-@(a b|c d)} ${=u:-(a b)}",
       "a b (a b)\n", 0, All,
       ""},
      {"a=(); print -r -- ${#a[0]} \"${#a[0]}\" ${(q)a[0]} \"${(q)a[0]}\" x${^a[0]}y ${(l:3::.:)a[0]} ${+a[0]} ${a[0]-d} \"${a[0]:-d}\" ${#a[0,0]} ${+a[0,0]}",
       "1 1 '' '' xy ... 0 d d 1 0\n", 0, All,
       ""},
      {"a=(); print -r -- ${#${a}[0]} ${#${a}[(R)x]} \"${#${a[@]}[0]}\" ${#${a[@]}[(R)x]}",
       "1 1 1 1\n", 0, All,
       ""},
      {"a=(); print -r -- ${#a[0,1]} ${#a[0,2]} ${#a[0,3]} ${#a[1,2]} ${#a[1,1]} ${#a[2,3]} ${#a[0,-1]} ${#a[-1]} ${#a[-1,1]} ${#a[-2,-1]}",
       "0 1 1 1 0 1 0 0 1 1\n", 0, All,
       ""},
      {"a=(); print -r -- ${#a[0,1][@]} ${#a[0,2][@]} \"[${a[0,2][@]:-u}]\" \"[${a[0,2]:-u}]\" [${a[0,2]:-u}] ${(q)a[0,2]} \"${(q)a[0,3]}\"",
       "", 1, All,
       "S:1: no matches found: []\n"},
      {"a=(); setopt ksharrays; print -r -- ${#a[0]} ${#a[(R)x]} ${#a[0,2]} ${#a[-1]}",
       "0 1 1 0\n", 0, All,
       ""},
      {"a=(); setopt kshzerosubscript; print -r -- ${#a[0]} ${#a[(R)x]} ${#a[0,2]} ${#a[0,0]} ${#a[-1]}",
       "0 0 1 0 0\n", 0, All,
       ""},
      {"print -r -- ${#argv[0]} ${#argv[(R)x]} ${#@[0]} ${#@[1]} ${#argv[0,2]}",
       "1 1 1 0 1\n", 0, All,
       ""},
      {"a=(); print -r -- $#a[0] $#a[(R)x] $a[0]x $a[0,2]x",
       "1 1 x x\n", 0, All,
       ""},
      {"a=(); print -r -- ${a[0]:^a} ${(j:-:)a[0,2]} ${(j:-:)a[0]} ${(P)a[0]} ${a[0]:#x} ${a[0]:0} ${#a[0]:0}",
       "1\n", 0, All,
       ""},
      {"a=(); (( ${#a[0]} )) && print y; [[ -n ${a[0]} ]] || print n; [[ -v a[0] ]]; print $?; (( x = ${a[0]:-3} )); print $x",
       "y\n"
       "n\n"
       "1\n"
       "3\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// The empty words of a split under (V), (%), (Q) and (q), and an operand of no
// words under ${^…}, joined or split.
TEST(JoinsFlagsM20jj, FlagsOnEmptyWords) {
  const Case cases[] = {
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V)t} y${(V)\"${t[@]}\"}x ${(V)w}'",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n"
       "5:\n"
       "<a\n"
       "<ya\n"
       "<bx\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V)t} y${(V)\"${t[@]}\"}x ${(V)w}'",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n"
       "6:\n"
       "< a\n"
       "<y\n"
       "< a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V)t} y${(V)\"${t[@]}\"}x ${(V)w}'",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n"
       "4:\n"
       "<y\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(V)=t}\n"
       "p x${(V)=t}y ${(V)=w} \"${(V)=t}\"\n"
       " p ${(V)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V)t} y${(V)\"${t[@]}\"}x ${(V)w}'",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n"
       "5:\n"
       "<y\n"
       "<a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q)t} y${(Q)\"${t[@]}\"}x ${(Q)w}'",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n"
       "5:\n"
       "<a\n"
       "<ya\n"
       "<bx\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q)t} y${(Q)\"${t[@]}\"}x ${(Q)w}'",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n"
       "6:\n"
       "< a\n"
       "<y\n"
       "< a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q)t} y${(Q)\"${t[@]}\"}x ${(Q)w}'",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n"
       "4:\n"
       "<y\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(Q)=t}\n"
       "p x${(Q)=t}y ${(Q)=w} \"${(Q)=t}\"\n"
       " p ${(Q)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q)t} y${(Q)\"${t[@]}\"}x ${(Q)w}'",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n"
       "5:\n"
       "<y\n"
       "<a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}\n"
       "emulate sh -c 'p ${(%)t} y${(%)\"${t[@]}\"}x ${(%)w}'",
       "2:\n"
       "<a\n"
       "<b\n"
       "6:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n"
       "5:\n"
       "<a\n"
       "<ya\n"
       "<bx\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}\n"
       "emulate sh -c 'p ${(%)t} y${(%)\"${t[@]}\"}x ${(%)w}'",
       "1:\n"
       "< a\n"
       "8:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "1:\n"
       "< a\n"
       "6:\n"
       "< a\n"
       "<y\n"
       "< a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}\n"
       "emulate sh -c 'p ${(%)t} y${(%)\"${t[@]}\"}x ${(%)w}'",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n"
       "4:\n"
       "<y\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(%)=t}\n"
       "p x${(%)=t}y ${(%)=w} \"${(%)=t}\"\n"
       " p ${(%)\"${=t}\"}\n"
       "emulate sh -c 'p ${(%)t} y${(%)\"${t[@]}\"}x ${(%)w}'",
       "1:\n"
       "<a\n"
       "8:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "1:\n"
       "<a\n"
       "5:\n"
       "<y\n"
       "<a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}",
       "2:\n"
       "<a\n"
       "<b\n"
       "8:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<\n"
       "<\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q@)t} y${(Q@)\"${t[@]}\"}x ${(Q@)w}'",
       "2:\n"
       "<a\n"
       "<b\n"
       "8:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<\n"
       "<\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n"
       "5:\n"
       "<a\n"
       "<ya\n"
       "<bx\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}",
       "1:\n"
       "< a\n"
       "9:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "<\n"
       "1:\n"
       "< a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q@)t} y${(Q@)\"${t[@]}\"}x ${(Q@)w}'",
       "1:\n"
       "< a\n"
       "9:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "<\n"
       "1:\n"
       "< a\n"
       "6:\n"
       "< a\n"
       "<y\n"
       "< a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q@)t} y${(Q@)\"${t[@]}\"}x ${(Q@)w}'",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n"
       "4:\n"
       "<y\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}",
       "1:\n"
       "<a\n"
       "9:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "<\n"
       "1:\n"
       "<a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(Q@)=t}\n"
       "p x${(Q@)=t}y ${(Q@)=w} \"${(Q@)=t}\"\n"
       " p ${(Q@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(Q@)t} y${(Q@)\"${t[@]}\"}x ${(Q@)w}'",
       "1:\n"
       "<a\n"
       "9:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "<\n"
       "1:\n"
       "<a\n"
       "5:\n"
       "<y\n"
       "<a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}",
       "2:\n"
       "<a\n"
       "<b\n"
       "8:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<\n"
       "<\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(a, ,b)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V@)t} y${(V@)\"${t[@]}\"}x ${(V@)w}'",
       "2:\n"
       "<a\n"
       "<b\n"
       "8:\n"
       "<xa\n"
       "<by\n"
       "<a\n"
       "<b\n"
       "<a\n"
       "<\n"
       "<\n"
       "<b\n"
       "2:\n"
       "<a\n"
       "<b\n"
       "5:\n"
       "<a\n"
       "<ya\n"
       "<bx\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}",
       "1:\n"
       "< a\n"
       "9:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "<\n"
       "1:\n"
       "< a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\", a\" ,)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V@)t} y${(V@)\"${t[@]}\"}x ${(V@)w}'",
       "1:\n"
       "< a\n"
       "9:\n"
       "<x\n"
       "< a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "< a\n"
       "<\n"
       "<\n"
       "1:\n"
       "< a\n"
       "6:\n"
       "< a\n"
       "<y\n"
       "< a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\",\")\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V@)t} y${(V@)\"${t[@]}\"}x ${(V@)w}'",
       "0:\n"
       "6:\n"
       "<x\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<\n"
       "0:\n"
       "4:\n"
       "<y\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}",
       "1:\n"
       "<a\n"
       "9:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "<\n"
       "1:\n"
       "<a\n", 0, All,
       ""},
      {"p() { print -rl -- \"$#:\" \"${@[@]/#/<}\"; }\n"
       "IFS=,; w=\",,a,,b,\"\n"
       "t=(\"\" a,,)\n"
       "p ${(V@)=t}\n"
       "p x${(V@)=t}y ${(V@)=w} \"${(V@)=t}\"\n"
       " p ${(V@)\"${=t}\"}\n"
       "emulate sh -c 'p ${(V@)t} y${(V@)\"${t[@]}\"}x ${(V@)w}'",
       "1:\n"
       "<a\n"
       "9:\n"
       "<x\n"
       "<a\n"
       "<y\n"
       "<a\n"
       "<b\n"
       "<\n"
       "<a\n"
       "<\n"
       "<\n"
       "1:\n"
       "<a\n"
       "5:\n"
       "<y\n"
       "<a\n"
       "<x\n"
       "<a\n"
       "<b\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "IFS=,; for x in 1; do p \"${(q+%)=c}\" ${(q+%)=c} \"${(q+%)t}\" ${(q+%)t} \"${(q+%)${o[@]:-\"\"}}\" ${(q+%)${(s:,:)c}} \"${(q+%)${(@s:,:)c}}\" x${(q+%s:,:)c}y \"${(q+%s:,:)c}\"; done",
       "24:a|''|b|''|a|''|b|''|git,,ab|git|''|ab|,|a|b|a,,b,|xa|''|b|''y|a|''|b|''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "IFS=,; for x in 1; do p \"${(%q)=c}\" ${(%q)=c} \"${(%q)t}\" ${(%q)t} \"${(%q)${o[@]:-\"\"}}\" ${(%q)${(s:,:)c}} \"${(%q)${(@s:,:)c}}\" x${(%qs:,:)c}y \"${(%qs:,:)c}\"; done",
       "24:a|''|b|''|a|''|b|''|git,,ab|git|''|ab|,|a|b|a,,b,|xa|''|b|''y|a|''|b|''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "IFS=,; for x in 1; do p \"${(j::q+%)=c}\" ${(j::q+%)=c} \"${(j::q+%)t}\" ${(j::q+%)t} \"${(j::q+%)${o[@]:-\"\"}}\" ${(j::q+%)${(s:,:)c}} \"${(j::q+%)${(@s:,:)c}}\" x${(j::q+%s:,:)c}y \"${(j::q+%s:,:)c}\"; done",
       "21:a|''|b|''|a|''|b|''|gitab|gitab|''|ab|ab|xa|''|b|''y|a|''|b|''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "IFS=,; for x in 1; do p \"${(g::q)=c}\" ${(g::q)=c} \"${(g::q)t}\" ${(g::q)t} \"${(g::q)${o[@]:-\"\"}}\" ${(g::q)${(s:,:)c}} \"${(g::q)${(@s:,:)c}}\" x${(g::qs:,:)c}y \"${(g::qs:,:)c}\"; done",
       "24:a|$'\\241'|b|$'\\241'|a|$'\\241'|b|$'\\241'|git,,ab|git|''|ab|$'\\241',$'\\241'|a|b|a,$'\\241',b,$'\\241'|xa|''|b|''y|a|''|b|''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(q@s: :z)u:-$o}y\"\n"
       "p ${(q@s: :z)u:-$o}y",
       "2:''|''y\n"
       "1:''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(q@s: :z)u:-$t}y\"\n"
       "p ${(q@s: :z)u:-$t}y",
       "3:git|''|aby\n"
       "2:git|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(q@s: :)u:-${o[@]}}y\"\n"
       "p ${(q@s: :)u:-${o[@]}}y",
       "2:|y\n"
       "1:''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(q@s: :)u:-${t[@]}}y\"\n"
       "p ${(q@s: :)u:-${t[@]}}y",
       "3:git||aby\n"
       "2:git|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(q@s: :)u:-\"${o[@]}\"}y\"\n"
       "p ${(q@s: :)u:-\"${o[@]}\"}y",
       "2:|y\n"
       "2:|y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)u:-${o[@]}}y\"\n"
       "p ${(qs: :z)u:-${o[@]}}y",
       "1:y\n"
       "1:''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)u:-${t[@]}}y\"\n"
       "p ${(qs: :z)u:-${t[@]}}y",
       "2:git|aby\n"
       "2:git|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)u:-\"${o[@]}\"}y\"\n"
       "p ${(qs: :z)u:-\"${o[@]}\"}y",
       "1:y\n"
       "1:y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)u:-$o}y\"\n"
       "p ${(qs: :z)u:-$o}y",
       "2:''|''y\n"
       "1:''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)o[@]}y\"\n"
       "p ${(qs: :z)o[@]}y",
       "2:''|''y\n"
       "2:''|''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)o}y\"\n"
       "p ${(qs: :z)o}y",
       "2:''|''y\n"
       "2:''|''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)t}y\"\n"
       "p ${(qs: :z)t}y",
       "3:git|''|aby\n"
       "3:git|''|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :z)u:-$t}y\"\n"
       "p ${(qs: :z)u:-$t}y",
       "3:git|''|aby\n"
       "2:git|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :)u:-${o[@]}}y\"\n"
       "p ${(qs: :)u:-${o[@]}}y",
       "2:|y\n"
       "1:''y\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :)u:-${t[@]}}y\"\n"
       "p ${(qs: :)u:-${t[@]}}y",
       "3:git||aby\n"
       "2:git|aby\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "p \"${(qs: :)u:-\"${o[@]}\"}y\"\n"
       "p ${(qs: :)u:-\"${o[@]}\"}y",
       "2:|y\n"
       "2:|y\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(z)z[@]}} \"${#${(z)z[@]}}\"\n"
       "set -- ${(z)z[@]}; print $#; set -- \"${(z)z[@]}\"; print $#; set -- \"x${(z)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(z)o[@]}} \"${#${(z)o[@]}}\"\n"
       "set -- ${(z)o[@]}; print $#; set -- \"${(z)o[@]}\"; print $#; set -- \"x${(z)o[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zq)z[@]}} \"${#${(zq)z[@]}}\"\n"
       "set -- ${(zq)z[@]}; print $#; set -- \"${(zq)z[@]}\"; print $#; set -- \"x${(zq)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zq+)z[@]}} \"${#${(zq+)z[@]}}\"\n"
       "set -- ${(zq+)z[@]}; print $#; set -- \"${(zq+)z[@]}\"; print $#; set -- \"x${(zq+)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zU)z[@]}} \"${#${(zU)z[@]}}\"\n"
       "set -- ${(zU)z[@]}; print $#; set -- \"${(zU)z[@]}\"; print $#; set -- \"x${(zU)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zU)o[@]}} \"${#${(zU)o[@]}}\"\n"
       "set -- ${(zU)o[@]}; print $#; set -- \"${(zU)o[@]}\"; print $#; set -- \"x${(zU)o[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zD)z[@]}} \"${#${(zD)z[@]}}\"\n"
       "set -- ${(zD)z[@]}; print $#; set -- \"${(zD)z[@]}\"; print $#; set -- \"x${(zD)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zD)o}} \"${#${(zD)o}}\"\n"
       "set -- ${(zD)o}; print $#; set -- \"${(zD)o}\"; print $#; set -- \"x${(zD)o}y\"; print -r -- $# \"$@\"",
       "0\n"
       "2\n"
       "0\n"
       "1\n"
       "1 x\\ y\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zD)o[@]}} \"${#${(zD)o[@]}}\"\n"
       "set -- ${(zD)o[@]}; print $#; set -- \"${(zD)o[@]}\"; print $#; set -- \"x${(zD)o[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zQ)z[@]}} \"${#${(zQ)z[@]}}\"\n"
       "set -- ${(zQ)z[@]}; print $#; set -- \"${(zQ)z[@]}\"; print $#; set -- \"x${(zQ)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zQ)o[@]}} \"${#${(zQ)o[@]}}\"\n"
       "set -- ${(zQ)o[@]}; print $#; set -- \"${(zQ)o[@]}\"; print $#; set -- \"x${(zQ)o[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"emulate sh; z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(z)z[@]}} \"${#${(z)z[@]}}\"\n"
       "set -- ${(z)z[@]}; print $#; set -- \"${(z)z[@]}\"; print $#; set -- \"x${(z)z[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"emulate sh; z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(z)o[@]}} \"${#${(z)o[@]}}\"\n"
       "set -- ${(z)o[@]}; print $#; set -- \"${(z)o[@]}\"; print $#; set -- \"x${(z)o[@]}y\"; print -r -- $# \"$@\"",
       "0\n"
       "1\n"
       "0\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"emulate sh; z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zq)z[@]}} \"${#${(zq)z[@]}}\"\n"
       "set -- ${(zq)z[@]}; print $#; set -- \"${(zq)z[@]}\"; print $#; set -- \"x${(zq)z[@]}y\"; print -r -- $# \"$@\"",
       "2\n"
       "1\n"
       "1\n"
       "1\n"
       "1 xy\n", 0, All,
       ""},
      {"emulate sh; z=(); o=(\"\" \"\"); e=\n"
       "print -rl -- ${#${(zq)o[@]}} \"${#${(zq)o[@]}}\"\n"
       "set -- ${(zq)o[@]}; print $#; set -- \"${(zq)o[@]}\"; print $#; set -- \"x${(zq)o[@]}y\"; print -r -- $# \"$@\"",
       "2\n"
       "2\n"
       "2\n"
       "2\n"
       "2 x'' ''y\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// What splits a written operand, a nested one's comma, a `!`, a `-` and
// parentheses, and padding that globs.
TEST(JoinsFlagsM20jj, SplitOperands) {
  const Case cases[] = {
      {"a=('a b' 'c|d'); print -rl -- ${(zU)a}",
       "A\n"
       "B\n"
       "C\n"
       "|\n"
       "D\n", 0, All,
       ""},
      {"a=($'a\\tb c'); print -rl -- ${(zV)a}",
       "a\\tb\n"
       "c\n", 0, All,
       ""},
      {"emulate sh; IFS=','; set -- ${u:-(a,b)}; echo $#",
       "1\n", 0, All,
       ""},
      {"IFS='<'; print -rl -- ${=u:-<1-5>}",
       "", 1, All,
       "S:1: no matches found: <1-5>\n"},
      {"x=a; print -r -- ${(q)${(~l:4::|:)x}}",
       "", 1, All,
       "S:1: no matches found: |||a\n"},
      {"print -r -- ${${u:-a=b}:s/=/x/} ${${u:-a-b}[(i)-]}",
       "a=b 4\n", 0, All,
       ""},
      {"typeset -A V; y=2; [[ x == ${(AA)V::=k $y} ]]; print $?",
       "", 1, All,
       "S:1: bad set of key/value pairs for associative array\n"},
      {"y='a-b'; print -rl -- ${(~s:-:)=u-$~y-q}",
       "a\n"
       "b-q\n", 0, All,
       ""},
      {"x='a!b'; print -rl -- ${(s:!:)${~x}}",
       "a!b\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-${v:-a,b},c}",
       "a,b\n"
       "c\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-{a,b}}",
       "a\n"
       "b\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-x{a,b}c,d}",
       "xac\n"
       "xbc\n"
       "d\n", 0, All,
       ""},
      {"IFS=,; w=1,2; print -rl -- ${=u:-${v:-$w,3}}",
       "1\n"
       "2,3\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-${w:-${v:-a,b}}}",
       "a,b\n", 0, All,
       ""},
      {"setopt shwordsplit; IFS=,; print -rl -- ${u:-${v:-a,b}}",
       "a,b\n", 0, All,
       ""},
      {"IFS=,; print -rl -- ${=u:-(a,b)}",
       "", 1, All,
       "S:1: number expected\n"},
      {"IFS=,; print -rl -- ${=u:-a)b,c}",
       "a)b,c\n", 0, All,
       ""},
      {"setopt nonomatch; print -rl -- ${=u:-(a b) c}",
       "", 1, All,
       "S:1: number expected\n"},
      {"setopt nonomatch shwordsplit; print -rl -- ${u:-(a b) c}",
       "", 1, All,
       "S:1: number expected\n"},
      {"IFS='<'; setopt nonomatch;  print -rl -- ${=u:-<1-5>}",
       "<1-5>\n", 0, All,
       ""},
      {"IFS='<'; setopt nonomatch;  print -rl -- ${=u:-a<1-5>b<c}",
       "a<1-5>b\n"
       "c\n", 0, All,
       ""},
      {"IFS='>'; setopt nonomatch;  print -rl -- ${=u:-<1-5>c>d}",
       "<1-5>c\n"
       "d\n", 0, All,
       ""},
      {"IFS='!'; setopt nonomatch kshglob; print -rl -- ${=u:-*(!(ab))}",
       "*(!(ab))\n", 0, All,
       ""},
      {"IFS='!'; setopt nonomatch kshglob; print -rl -- ${=u:-a!b(!(ab))}",
       "a\n"
       "b(!(ab))\n", 0, All,
       ""},
      {"emulate ksh; IFS=','; g() { print $#; }; g ${u:-*(a,b)}",
       "1\n", 0, All,
       ""},
      {"emulate sh; IFS=','; g() { echo $#; }; g ${u:-(a,b)}  ${u:-(a,b} ${u:-a,b)}",
       "4\n", 0, All,
       ""},
      {"x='a!b'; print -rl -- ${(s:!:)${~x}} ${(s:!:)~x} ${(~s:!:)~x} ${(~s:!:)${~x}} ${(~s:!:)x} \"${(s:!:)${~x}}\"",
       "a!b\n"
       "a\n"
       "b\n"
       "a!b\n"
       "a\n"
       "b\n"
       "a!b\n"
       "a\n"
       "b\n", 0, All,
       ""},
      {"x='a!b'; print -rl -- ${(s:!:)u:-$~x} ${(s:!:)u:-$x} ${(s:!:)u:-a!b} ${(~s:!:)u:-a!b} ${(~s:!:)u:-$~x} ${(~s:!:)u:-\"$~x\"}",
       "a!b\n"
       "a\n"
       "b\n"
       "a\n"
       "b\n"
       "a!b\n"
       "a\n"
       "b\n"
       "a!b\n", 0, All,
       ""},
      {"x='a!b'; setopt globsubst; print -rl -- ${(s:!:)${x}} ${(s:!:)x} ${(~s:!:)x} ${(s:!:)u:-$x} ${(s:!:)u:-a!b}",
       "a!b\n"
       "a\n"
       "b\n"
       "a!b\n"
       "a!b\n"
       "a\n"
       "b\n", 0, All,
       ""},
      {"x='a!b'; setopt shglob; print -rl -- ${(s:!:)${~x}} ${(~s:!:)~x} ${(s:!:)u:-$~x}",
       "a!b\n"
       "a!b\n"
       "a!b\n", 0, All,
       ""},
      {"a=(p q); x='z!w'; print -rl -- ${(s:!:)${(~j:!:)a}} ${(~s:!:)${(~j:!:)a}} ${(s:!:)${(j:!:)a}}",
       "p!q\n"
       "p\n"
       "q\n"
       "p\n"
       "q\n", 0, All,
       ""},
      {"x='a!!b!c'; print -rl -- ${(s:!:)${~x}} ${(s:!!:)${~x}} ${(~s:!!:)${~x}} ${(~s:!:)${~x}}",
       "a!!b!c\n"
       "a!!b!c\n"
       "a\n"
       "b!c\n"
       "a\n"
       "b\n"
       "c\n", 0, All,
       ""},
      {"x='a!b'; print -rl -- ${${~x}//!/X} ${${~x}:s/!/X/} ${(q)${~x}} ${(q)~x} ${(q)${(~j:!:)x}} \"${(q)${~x}}\"",
       "aXb\n"
       "a!b\n"
       "a!b\n"
       "a!b\n"
       "a!b\n"
       "a!b\n", 0, All,
       ""},
      {"y='a-b'; print -rl -- ${(~s:-:)=u-$~y-q} ${(s:-:)=u-$~y-q} ${(~s:-:)u-$~y-q} ${(s:-:)u-$~y-q}",
       "a\n"
       "b-q\n"
       "a-b\n"
       "q\n"
       "a\n"
       "b\n"
       "q\n"
       "a-b-q\n", 0, All,
       ""},
      {"y='a-b'; setopt globsubst; print -rl -- ${(~s:-:)=u-$y-q} ${(s:-:)=u-$y-q} ${(~s:-:)u-$y-q} ${(s:-:)u-$y-q}",
       "a\n"
       "b-q\n"
       "a-b\n"
       "q\n"
       "a\n"
       "b\n"
       "q\n"
       "a-b-q\n", 0, All,
       ""},
      {"y='a-b'; print -rl -- ${(~s:-:)=u-$~y} ${(~s:-:)=u-x-$~y} ${(~s:-:)=u-$~y$~y}",
       "a\n"
       "b\n"
       "x-a\n"
       "b\n"
       "a\n"
       "ba\n"
       "b\n", 0, All,
       ""},
      {"print -r -- ${${u:-a-b}[(r)-]} ${${u:-a-b}[(I)-]} ${${u:-a=b}[(i)=]} ${${u:-a~b}[(i)\\~]} ${${u:-a^b}[(i)^]} ${${u:-a#b}[(i)\\#]} ${${u:-a*b}[(ie)*]}",
       "0 4 4 4 4 4\n", 0, All,
       ""},
      {"print -r -- \"${${u:-a-b}[(i)-]}\" ${\"${u:-a-b}\"[(i)-]} ${${:-a-b}[(i)b]} ${${:-a-b}[(re)-]} ${${:-x a-b}[(w)2]} ${${:-a-b c-d}[(wr)*-*]}",
       "2 2 3 a-b\n", 0, All,
       ""},
      {"x=a-b; print -r -- ${${x}[(i)-]} ${${~x}[(i)-]} ${~x[(i)-]} ${${(q)x}[(i)-]} ${${:-$x}[(i)-]} ${${:-$~x}[(i)-]}",
       "2 4 2 2 2 4\n", 0, All,
       ""},
      {"v=${${:-a-b}[(i)-]}; print $v; [[ ${${:-a-b}[(i)-]} = 2 ]] && print y; print ${#${:-a-b}[(i)-]}",
       "4\n"
       "1\n", 0, All,
       ""},
      {"print -r -- ${${:-a-b}[(i)[-]]} ${${:-a-b}[(i)?b]} ${${:-a-b}[(i)[a-c]b]} ${${:-a=b}[(i)?b]}",
       "4 2 4 2\n", 0, All,
       ""},
      {"x=a; print -r -- ${(q)${(~l:4::|:)x}} ${(q)${(~r:4::|:)x}} ${(q)${(l:4::|:)x}} ${(~l:4::|:)x}",
       "", 1, All,
       "S:1: no matches found: |||a\n"},
      {"x=a; print -r -- ${(~l:4::|:)x} ${(q~l:4::|:)x} ${(~l:4::*:)x}(N) ${(q)${(~l:4::*:)x}} ${(q)${(~l:6::*::|:)x}} \"${(q)${(~l:4::|:)x}}\"",
       "", 1, All,
       "S:1: no matches found: |||a\n"},
      {"a=(a bb); print -r -- ${(q)${(~l:4::|:)a}} ${(q)${(~l:4::|:)a[@]}} \"${(q)${(~l:4::|:)a}}\" ${(q~l:4::|:)a}",
       "", 1, All,
       "S:1: no matches found: |||a\n"},
      {"x='a*'; print -r -- ${(q)${(~l:4::|:)x}} ${(q)${(~l:4::|:)~x}} ${(q)${(~l:1::|:)x}} ${(q)${(~l:4::ab:)x}}",
       "", 1, All,
       "S:1: no matches found: ||a\\*\n"},
      {"x=ab; print -r -- ${${(~l:4::|:)x}//|/X} ${${(~l:4::|:)x}//\\|/X} ${(M)${(~l:4::*:)x}:#x} ${(Q)${(~l:4::|:)x}} ${(L)${(~l:4::|:)x}} ${${(~l:4::|:)x}[1]}",
       "", 1, All,
       "S:1: no matches found: ||ab\n"},
      {"x=ab; [[ zzab == ${(~l:4::?:)x} ]]; print $?; [[ zzab == ${(l:4::?:)x} ]]; print $?; case zzab in ${(~l:4::?:)x}) print y;; esac",
       "0\n"
       "1\n"
       "y\n", 0, All,
       ""},
      {"setopt shwordsplit; a=(p q); v=${(q)${(~j:|:)u:-${a[@]}}}; print -r -- $v; b[${#${(q)${(~j:|:)u:-${a[@]}}}}]=1; print $#b",
       "p|q\n"
       "3\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Ol:4::.:q-)${u:-$z}:#a}\n"
       "p \"${(Ol:4::.:q-)${u:-$z}:#a}\"",
       "0:\n"
       "1:..''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Ol:4::.:q-)${u:-$z}}\n"
       "p \"${(Ol:4::.:q-)${u:-$z}}\"",
       "0:\n"
       "1:..''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Ol:4::.:q-)${u:-$z}%b}\n"
       "p \"${(Ol:4::.:q-)${u:-$z}%b}\"",
       "0:\n"
       "1:..''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Ol:4::.:q-)${u:-$z}:#ab*}\n"
       "p \"${(Ol:4::.:q-)${u:-$z}:#ab*}\"",
       "0:\n"
       "1:..''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(l:4::.:)${u:-$z}:#a}\n"
       "p \"${(l:4::.:)${u:-$z}:#a}\"",
       "0:\n"
       "1:....\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(l:4::.:)${u:-$z}}\n"
       "p \"${(l:4::.:)${u:-$z}}\"",
       "0:\n"
       "1:....\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(l:4::.:)${u:-$z}%b}\n"
       "p \"${(l:4::.:)${u:-$z}%b}\"",
       "0:\n"
       "1:....\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(l:4::.:)${u:-$z}:#ab*}\n"
       "p \"${(l:4::.:)${u:-$z}:#ab*}\"",
       "0:\n"
       "1:....\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(q-)${u:-$z}:#a}\n"
       "p \"${(q-)${u:-$z}:#a}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(q-)${u:-$z}}\n"
       "p \"${(q-)${u:-$z}}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(q-)${u:-$z}%b}\n"
       "p \"${(q-)${u:-$z}%b}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(q-)${u:-$z}:#ab*}\n"
       "p \"${(q-)${u:-$z}:#ab*}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Oq)${u:-$z}:#a}\n"
       "p \"${(Oq)${u:-$z}:#a}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Oq)${u:-$z}}\n"
       "p \"${(Oq)${u:-$z}}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Oq)${u:-$z}%b}\n"
       "p \"${(Oq)${u:-$z}%b}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
      {"p() { local IFS=\" \"; print -r -- \"$#:${(j:|:)@}\" }\n"
       "e=\n"
       "o=(\"\" \"\")\n"
       "t=(git \"\" ab)\n"
       "z=()\n"
       "c=\"a,,b,\"\n"
       "setopt rcexpandparam; p ${(Oq)${u:-$z}:#ab*}\n"
       "p \"${(Oq)${u:-$z}:#ab*}\"",
       "0:\n"
       "1:''\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// (z) after (D), (V) and the case flags, and (D) after (Q); `( )` is two words.
TEST(JoinsFlagsM20jj, FlagOrder) {
  const Case cases[] = {
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)u:-*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)x:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)${x}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a\\*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)${(qqs:|:)a}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)u:-*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)x:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)${x}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)${(qqs:|:)a}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQz)${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a\\*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)^u:-*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)^x:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)^${x}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)^${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(Dz)^${(qqs:|:)a}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQz)^${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a\\*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)^u:-*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)^x:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)^${x}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)^${x}:+a* b}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "a\\*\\ b\n", 0, All,
       ""},
      {"x=x; a=('a|b' c)\n"
       "v=(${(DQ)^${(qqs:|:)a}:+*}); print -rl -- $#v \"${v[@]}\"",
       "1\n"
       "\\*\n", 0, All,
       ""},
      {"v=(${(z)u-( )}); print -rl -- $#v \"${v[@]}\"; x='( )'; v=(${(z)x}); print -rl -- $#v \"${v[@]}\"; v=(${(z)${u-( )}}); print -rl -- $#v \"${v[@]}\"; print -rl -- ${(z)u-( )}",
       "2\n"
       "(\n"
       ")\n"
       "2\n"
       "(\n"
       ")\n"
       "2\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"v=(${(zq)=u-( )}); print -rl -- $#v \"${v[@]}\"; x='( )'; v=(${(zq)=x}); print -rl -- $#v \"${v[@]}\"; v=(${(zq)=${u-( )}}); print -rl -- $#v \"${v[@]}\"; print -rl -- ${(zq)=u-( )}",
       "3\n"
       "(\n"
       "\\ \n"
       ")\n"
       "2\n"
       "\\(\n"
       "\\)\n"
       "2\n"
       "(\n"
       ")\n"
       "(\n"
       "\\ \n"
       ")\n", 0, All,
       ""},
      {"v=(${(zq)=u-(a b)}); print -rl -- $#v \"${v[@]}\"; x='(a b)'; v=(${(zq)=x}); print -rl -- $#v \"${v[@]}\"; v=(${(zq)=${u-(a b)}}); print -rl -- $#v \"${v[@]}\"; print -rl -- ${(zq)=u-(a b)}",
       "3\n"
       "(\n"
       "a\\ b\n"
       ")\n"
       "2\n"
       "\\(a\n"
       "b\\)\n"
       "4\n"
       "(\n"
       "a\n"
       "b\n"
       ")\n"
       "(\n"
       "a\\ b\n"
       ")\n", 0, All,
       ""},
      {"v=(${(zq)=u-( a )}); print -rl -- $#v \"${v[@]}\"; x='( a )'; v=(${(zq)=x}); print -rl -- $#v \"${v[@]}\"; v=(${(zq)=${u-( a )}}); print -rl -- $#v \"${v[@]}\"; print -rl -- ${(zq)=u-( a )}",
       "3\n"
       "(\n"
       "\\ a\\ \n"
       ")\n"
       "3\n"
       "\\(\n"
       "a\n"
       "\\)\n"
       "3\n"
       "(\n"
       "a\n"
       ")\n"
       "(\n"
       "\\ a\\ \n"
       ")\n", 0, All,
       ""},
      {"v=(${(zq)=u-a ( )}); print -rl -- $#v \"${v[@]}\"; x='a ( )'; v=(${(zq)=x}); print -rl -- $#v \"${v[@]}\"; v=(${(zq)=${u-a ( )}}); print -rl -- $#v \"${v[@]}\"; print -rl -- ${(zq)=u-a ( )}",
       "4\n"
       "a\n"
       "(\n"
       "\\ \n"
       ")\n"
       "3\n"
       "a\n"
       "\\(\n"
       "\\)\n"
       "3\n"
       "a\n"
       "(\n"
       ")\n"
       "a\n"
       "(\n"
       "\\ \n"
       ")\n", 0, All,
       ""},
      {"x='( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<( )>\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='(  )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<(  )>\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='( ) b'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<( ) b>\n"
       "(\n"
       ")\n"
       "b\n"
       "(\n"
       ")\n"
       "b\n"
       "(\n"
       ")\n"
       "b\n"
       "(\n"
       ")\n"
       "b\n", 0, All,
       ""},
      {"x='( ( ) )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<( ( ) )>\n"
       "(\n"
       "(\n"
       ")\n"
       ")\n"
       "(\n"
       "(\n"
       ")\n"
       ")\n"
       "(\n"
       "(\n"
       ")\n"
       ")\n"
       "(\n"
       "(\n"
       ")\n"
       ")\n", 0, All,
       ""},
      {"x='(\t)'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<(\t)>\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='; ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<; ( )>\n"
       ";\n"
       "(\n"
       ")\n"
       ";\n"
       "(\n"
       ")\n"
       ";\n"
       "(\n"
       ")\n"
       ";\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='(  )( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<(  )( )>\n"
       "(\n"
       ")\n"
       "( )\n"
       "(\n"
       ")\n"
       "( )\n"
       "(\n"
       ")\n"
       "( )\n"
       "(\n"
       ")\n"
       "( )\n", 0, All,
       ""},
      {"x='f () { ( ) }'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<f () { ( ) }>\n"
       "f\n"
       "()\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "f\n"
       "()\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "f\n"
       "()\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "f\n"
       "()\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n", 0, All,
       ""},
      {"x='a | ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<a | ( )>\n"
       "a\n"
       "|\n"
       "(\n"
       ")\n"
       "a\n"
       "|\n"
       "(\n"
       ")\n"
       "a\n"
       "|\n"
       "(\n"
       ")\n"
       "a\n"
       "|\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='{ ( ) }'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<{ ( ) }>\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n"
       "{\n"
       "(\n"
       ")\n"
       "}\n", 0, All,
       ""},
      {"x='if ( ) then'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<if ( ) then>\n"
       "if\n"
       "(\n"
       ")\n"
       "then\n"
       "if\n"
       "(\n"
       ")\n"
       "then\n"
       "if\n"
       "(\n"
       ")\n"
       "then\n"
       "if\n"
       "(\n"
       ")\n"
       "then\n", 0, All,
       ""},
      {"x='[[ ( ) ]]'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<[[ ( ) ]]>\n"
       "[[\n"
       "(\n"
       ")\n"
       "]]\n"
       "[[\n"
       "(\n"
       ")\n"
       "]]\n"
       "[[\n"
       "(\n"
       ")\n"
       "]]\n"
       "[[\n"
       "(\n"
       ")\n"
       "]]\n", 0, All,
       ""},
      {"x='a; ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<a; ( )>\n"
       "a\n"
       ";\n"
       "(\n"
       ")\n"
       "a\n"
       ";\n"
       "(\n"
       ")\n"
       "a\n"
       ";\n"
       "(\n"
       ")\n"
       "a\n"
       ";\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='( ) { x }'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<( ) { x }>\n"
       "(\n"
       ")\n"
       "{\n"
       "x\n"
       "}\n"
       "(\n"
       ")\n"
       "{\n"
       "x\n"
       "}\n"
       "(\n"
       ")\n"
       "{\n"
       "x\n"
       "}\n"
       "(\n"
       ")\n"
       "{\n"
       "x\n"
       "}\n", 0, All,
       ""},
      {"x='repeat 2 ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<repeat 2 ( )>\n"
       "repeat\n"
       "2\n"
       "(\n"
       ")\n"
       "repeat\n"
       "2\n"
       "(\n"
       ")\n"
       "repeat\n"
       "2\n"
       "(\n"
       ")\n"
       "repeat\n"
       "2\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='a && ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<a && ( )>\n"
       "a\n"
       "&&\n"
       "(\n"
       ")\n"
       "a\n"
       "&&\n"
       "(\n"
       ")\n"
       "a\n"
       "&&\n"
       "(\n"
       ")\n"
       "a\n"
       "&&\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='> x ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<> x ( )>\n"
       ">\n"
       "x\n"
       "(\n"
       ")\n"
       ">\n"
       "x\n"
       "(\n"
       ")\n"
       ">\n"
       "x\n"
       "(\n"
       ")\n"
       ">\n"
       "x\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='x=1 ( )'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<x=1 ( )>\n"
       "x=1\n"
       "(\n"
       ")\n"
       "x=1\n"
       "(\n"
       ")\n"
       "x=1\n"
       "(\n"
       ")\n"
       "x=1\n"
       "(\n"
       ")\n", 0, All,
       ""},
      {"x='(\\\n"
       ")'; print -rl -- \"<$x>\" ${(z)x} ${(Z:C:)x} ${(Z:c:)x} ${(Z:n:)x}",
       "<(\\\n"
       ")>\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n"
       "(\n"
       ")\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `}` and a `(` in a condition.
TEST(JoinsFlagsM20jj, ConditionsAndBraces) {
  const Case cases[] = {
      {"f() [[ a == > ]]\n"
       "print after",
       "", 1, File | String,
       "S: parse error: condition expected: a\n"},
      {"[[ x == <(fi) ]]\n"
       "print after",
       "", 1, File | String,
       "S:1: parse error near `fi'\n"
       "S:2: parse error: condition expected: x\n"},
      {"emulate ksh\n"
       "a=b; [[ a == (a|b) ]]; print $?",
       "", 1, File | Input,
       "S:2: parse error: condition expected: a\n"},
      {"[[ a < b} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ }} == }} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ } == } ]]; print $?",
       "", 1, All,
       "S:1: parse error near `=='\n"},
      {"[[ a == } ]]; print $?",
       "", 1, All,
       "S:1: parse error: condition expected: a\n"},
      {"[[ a} == a} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ {a}} == x ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a == x}} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ -n a} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ } ]]; print $?",
       "0\n", 0, All,
       ""},
      {"[[ 1 -eq 1} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a =~ a} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a == ${x}} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"setopt ignoreclosebraces\n"
       "[[ a < b} ]]; print $?; [[ a == x} ]]; print $?; [[ }} == }} ]]; print $?",
       "", 1, All,
       "S:2: parse error near `}'\n"},
      {"[[ a && b} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a == b} && c ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ ( a == b} ) ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"{ [[ a == b} ]]; print $? }",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"f() { [[ a == b} ]]; }",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ -f /etc} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"[[ a != b}c} ]]; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"emulate ksh\n"
       "[[ a = (a) ]]; print $?",
       "", 1, File | Input,
       "S:2: parse error: condition expected: a\n"},
      {"emulate ksh\n"
       "[[ a -eq (1) ]]; print $?",
       "", 1, File | Input,
       "S:2: parse error: condition expected: a\n"},
      {"emulate ksh\n"
       "[[ a =~ (a|b) ]]; print $?",
       "", 1, File | Input,
       "S:2: parse error: condition expected: a\n"},
      {"[[ ab = \n"
       "} ]]; print $?",
       "", 1, All,
       "S:2: parse error: condition expected: ab\n"},
      {"[[ ab =~ # c\n"
       "} ]]; print $?",
       "", 1, All,
       "S:2: parse error: condition expected: ab\n"},
      {"[[ # c\n"
       "} ]]",
       "", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A word `{(` among a function's names, a `&` where its body would be, and errors in
// arrays.
TEST(JoinsFlagsM20jj, FunctionNamesAndArrays) {
  const Case cases[] = {
      {"f() { local r=(#x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"function g {( echo a )\n"
       "}\n"
       "g",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"setopt ignoreclosebraces\n"
       "r=(a } b); print -rl -- $r",
       "a\n"
       "}\n"
       "b\n", 0, File | Input,
       ""},
      {"setopt ignoreclosebraces\n"
       "r=(a b} c {d} e{f}); print -rl -- $r; print x} }",
       "a\n"
       "b\n"
       "}\n"
       "c\n"
       "{d}\n"
       "e{f}\n"
       "x } }\n", 0, File | Input,
       ""},
      {"setopt ignorebraces\n"
       "r=(a } b} c); print -rl -- $r",
       "a\n"
       "}\n"
       "b}\n"
       "c\n", 0, File | Input,
       ""},
      {"setopt ignoreclosebraces\n"
       "typeset r=(a } b) q=(}); print -rl -- $r $q; typeset -A h=(} {); print -r -- ${(kv)h}",
       "a\n"
       "}\n"
       "b\n"
       "}\n"
       "} {\n", 0, File | Input,
       ""},
      {"setopt ignorebraces\n"
       "typeset r=(a } b) q=(}); print -rl -- $r $q",
       "a\n"
       "}\n"
       "b\n"
       "}\n", 0, File | Input,
       ""},
      {"setopt extendedglob\n"
       "r=(#x)][[]]\n"
       "{ touch R })\n"
       "touch R2",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"r=({ a }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=({ a}); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(x { a b } ); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=({a } b); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(\"{\" }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(\\{ }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=('a }' \"b }\" ${u:-c d} $'}' {x,y} a{b}c ${u:-{ a}); print -rl -- $r",
       "", 1, All,
       "S:2: closing brace expected\n"},
      {"r=(\"{\" '}' {} a{} {}b \\}); print -rl -- $r",
       "{\n"
       "}\n"
       "{}\n"
       "a{}\n"
       "{}b\n"
       "}\n", 0, All,
       ""},
      {"r=($(f() { echo a; }; f) `f() { echo b; }; f`); print -rl -- $r",
       "a\n"
       "b\n", 0, All,
       ""},
      {"r=(${(j:}:)u:-a} \"x{\" y}); print -rl -- $r",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"print a; r=({ a }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"f() { r=({ a }) }; touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"typeset r=({ a }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r+=({ a }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(a # { x\n"
       "}); touch R",
       "", 1, All,
       "S:2: parse error near `}'\n"},
      {"eval 'r=({ a })'; print $?; touch R",
       "1\n", 0, All,
       "(eval):1: parse error near `}'\n"},
      {"r=([k]=} b); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"typeset -A h; h=(${(kv)h} k \"}\"); h=([a]={ }); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(# }\n"
       "a); print $r",
       "a\n", 0, All,
       ""},
      {"r=(\"{\"}); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=('{'}); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"r=(a\"{\"b}); touch R",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"function g {(echo a)\n"
       "}\n"
       "g",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"function g {( echo a )}\n"
       "g",
       "", 1, All,
       "S:1: no matches found: {( echo a )}\n"},
      {"function g {(echo a); }",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"function g h {( echo a )\n"
       "}\n"
       "g",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"function {( echo a )\n"
       "}",
       "", 1, All,
       "S:2: parse error near `}'\n"},
      {"function g {((x=1)); print $x\n"
       "}\n"
       "g",
       "", 1, All,
       "S:1: no matches found: {((x=1))\n"},
      {"function g {(( x = 1 )); print $x\n"
       "}\n"
       "g",
       "", 1, All,
       "S:1: no matches found: {(( x = 1 ))\n"},
      {"function g {(a|b) c\n"
       "}",
       "", 1, All,
       "S:2: parse error near `}'\n"},
      {"function g {(\n"
       "echo a )\n"
       "}\n"
       "g",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"function {(echo a)}",
       "", 1, All,
       "S:1: no matches found: {(echo a)}\n"},
      {"function g {(print a)\n"
       "} 2>&1\n"
       "g",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"function g {( print a ) > /dev/null\n"
       "}\n"
       "g; print z",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"setopt nonomatch; print -r -- {( echo a ) {(a|b)} x{(a) {(a\n"
       "b)",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"setopt nonomatch; for i in {(a|b) c; do print -r -- $i; done",
       "{(a|b)\n"
       "c\n", 0, All,
       ""},
      {"setopt nonomatch; x=({(a|b) c); print -r -- $x",
       "{(a|b) c\n", 0, All,
       ""},
      {"case '{a' in {(a|b)) print m;; esac",
       "m\n", 0, All,
       ""},
      {"setopt nonomatch; print {(a)}; { print x }",
       "{(a)}\n"
       "x\n", 0, All,
       ""},
      {"function {(a|b) { print x }",
       "", 1, All,
       "S:1: no matches found: {(a|b)\n"},
      {"setopt nonomatch; function {(a|b) c { print x }; c",
       "x\n", 0, All,
       ""},
      {"setopt nonomatch; function c {(a|b) { print x }; c",
       "x\n", 0, All,
       ""},
      {"function -T {(a) { print x }",
       "", 1, All,
       "S:1: number expected\n"},
      {"setopt shglob kshglob\n"
       "function c {(print x) }; c",
       "", 1, All,
       "S:2: parse error near `}'\n"},
      {"function c ( ) { print x }; c",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"function c (a) { print x }; c",
       "", 1, All,
       "S:1: number expected\n"},
      {"function c (\n"
       ") { print x }; c",
       "", 1, All,
       "S:1: unknown file attribute: \\n\n"},
      {"setopt nonomatch; function c (a|b) { print x }; c",
       "x\n", 0, All,
       ""},
      {"function (a) { print x }",
       "", 1, All,
       "S:1: number expected\n"},
      {"function ( ) { print x }",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"function ( print x )",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"function c ( print x ); c",
       "", 1, All,
       "S:1: unknown file attribute:  \n"},
      {"function c (( 1 )); c; print $?",
       "", 1, All,
       "S:1: no matches found: (( 1 ))\n"},
      {"function (a & { : }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function ( ; { : }\n"
       "echo a",
       "", 1, All,
       "S:1: bad pattern: ( \n"},
      {"function ( | { : }\n"
       "echo a",
       "", 1, All,
       "S:1: bad pattern: ( | { : }\\necho a\\n\n"},
      {"function (\n"
       "& { : }\n"
       "echo a",
       "", 1, File | String,
       "S:2: parse error near `&'\n"},
      {"function a(b & { : }\n"
       "echo $?",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function a & { : }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function a & \n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function a &",
       "", 1, All,
       "S:1: parse error near `&'\n"},
      {"function a\n"
       "& { echo in; }\n"
       "echo a",
       "", 1, File | String,
       "S:2: parse error near `&'\n"},
      {"function & { echo in; }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function a() & { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"unsetopt shortloops; function a & { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function a &| { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&|'\n"},
      {"function a \\\n"
       "\n"
       "\n"
       "& { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:4: parse error near `&'\n"},
      {"function a () & { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"function () & { echo in }\n"
       "echo a",
       "", 1, File | String,
       "S:1: parse error near `&'\n"},
      {"f() { r=(#x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() { local r=(a #x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() { r=(a #x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() {\n"
       " local r=(a #x)\n"
       "\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error near `}'\n"},
      {"f() { r=(a\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"r=(a\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"r=(a #x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() {\n"
       "r=(a\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"f() {\n"
       "r=(a # b\n"
       "\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error near `}'\n"},
      {"f() { r=(a #x)\n"
       "b\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"f() { r=(a #x)\n"
       "b }\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() { r=(a\n"
       "b }\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() { r=(a\n"
       "b\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"f() { r=(a # b\n"
       "c\n"
       "# d\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error near `}'\n"},
      {"f() { r=(# b\n"
       "# c\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:3: parse error near `}'\n"},
      {"f() { r=(a #x)\n"
       "; }\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"f() { r=(a #x)\n"
       ";;\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `;;'\n"},
      {"f() { r=(a #x)\n"
       "b;; }\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `;;'\n"},
      {"g() { f() { r=(a #x)\n"
       "}\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"{ r=(a #x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
      {"function f { r=(a #x)\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:2: parse error near `}'\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// The padding of (~l) and (~r) is active in double quotes, the value isn't: quoted by
// another ${…} it runs nothing.
TEST(JoinsFlagsM20jj, PaddingKeepsValuesText) {
  const Case cases[] = {
      {"setopt nonomatch; x='a|touch R'; v=\"${(b)${(~l:12::?:)~x}}\"; print -r -- \"$v\"; eval \"print -r -- $v\"; ls",
       "?" "?" "?a\\|touch R\n"
       "?" "?" "?a|touch R\n", 0, All,
       ""},
      {"setopt nonomatch; x='a|touch R'; v=\"${(q)${(~r:12::?:)~x}}\"; print -r -- \"$v\"; eval \"print -r -- $v\"; ls",
       "a\\|touch\\ R?" "?" "?\n"
       "a|touch R?" "?" "?\n", 0, All,
       ""},
      {"setopt nonomatch globsubst; x='a|touch R'; v=\"${(b)${(~l:8::|:)x}}\"; print -r -- \"$v\"; eval \"print -r -- $v\"; ls",
       "\\|touch R\n"
       "|touch R\n", 0, All,
       ""},
      {"setopt nonomatch globsubst; x='a>R'; v=\"${(q-)${(~l:6::*:)x}}\"; print -r -- \"$v\"; eval \"print -r -- $v\"; ls",
       "'***a>R'\n"
       "***a>R\n", 0, All,
       ""},
      {"setopt nonomatch; a=('a|touch R' 'b>R'); v=\"${(@b)${(@~r:12::?:)~a}}\"; print -r -- \"$v\"; eval \"print -r -- $v\"; ls",
       "a\\|touch R?" "?" "? b\\>R?" "?" "?" "?" "?" "?" "?" "?" "?\n"
       "a|touch R?" "?" "? b>R?" "?" "?" "?" "?" "?" "?" "?" "?\n", 0, All,
       ""},
      {"x='a*'; [[ aab == \"${(~l:3::?:)~x}\" ]]; print $?",
       "1\n", 0, All,
       ""},
      {"x='a*'; [[ aa* == \"${(~l:3::?:)~x}\" ]]; print $?",
       "0\n", 0, All,
       ""},
      {"x='a)'; case x in \"${(~l:2::?:)~x}\") print y;; *) print n;; esac",
       "n\n", 0, All,
       ""},
      {"x='[a'; [[ aab == \"${(~r:1::|:)~x}\" ]]; print $?",
       "1\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// An operand of no words under ${^…} is an empty text where a word stays one, and
// leaves a redirection what stands before it.
TEST(JoinsFlagsM20jj, NoWordsWhereAWordStaysOne) {
  const Case cases[] = {
      {"setopt rcexpandparam; o=(); v=${(q)${o:-$o}}; print -r -- \"[$v]\"; v=x${(q)${o:-$o}}y; print -r -- \"[$v]\"; typeset w=${(q)${o:-$o}}; print -r -- \"[$w]\"\n"
       "[[ -z ${(q)${o:-$o}} ]]; print $?; case \"\" in ${(q)${o:-$o}}) print y;; *) print n;; esac; cat <<<${(q)${o:-$o}}\n"
       "print -rl -- a${(q)${o:-$o}}b ${(q)${o:-$o}}; v=(${(q)${o:-$o}}); print $#v",
       "['']\n"
       "[x''y]\n"
       "['']\n"
       "1\n"
       "n\n"
       "''\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); v=${(qq)${:-$o}}; print -r -- \"[$v]\"; v=x${(qq)${:-$o}}y; print -r -- \"[$v]\"; typeset w=${(qq)${:-$o}}; print -r -- \"[$w]\"\n"
       "[[ -z ${(qq)${:-$o}} ]]; print $?; case \"\" in ${(qq)${:-$o}}) print y;; *) print n;; esac; cat <<<${(qq)${:-$o}}\n"
       "print -rl -- a${(qq)${:-$o}}b ${(qq)${:-$o}}; v=(${(qq)${:-$o}}); print $#v",
       "['']\n"
       "[x''y]\n"
       "['']\n"
       "1\n"
       "n\n"
       "''\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); v=${(b)${:-$o}}; print -r -- \"[$v]\"; v=x${(b)${:-$o}}y; print -r -- \"[$v]\"; typeset w=${(b)${:-$o}}; print -r -- \"[$w]\"\n"
       "[[ -z ${(b)${:-$o}} ]]; print $?; case \"\" in ${(b)${:-$o}}) print y;; *) print n;; esac; cat <<<${(b)${:-$o}}\n"
       "print -rl -- a${(b)${:-$o}}b ${(b)${:-$o}}; v=(${(b)${:-$o}}); print $#v",
       "[]\n"
       "[xy]\n"
       "[]\n"
       "0\n"
       "y\n"
       "\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); v=${(D)${:-$o}}; print -r -- \"[$v]\"; v=x${(D)${:-$o}}y; print -r -- \"[$v]\"; typeset w=${(D)${:-$o}}; print -r -- \"[$w]\"\n"
       "[[ -z ${(D)${:-$o}} ]]; print $?; case \"\" in ${(D)${:-$o}}) print y;; *) print n;; esac; cat <<<${(D)${:-$o}}\n"
       "print -rl -- a${(D)${:-$o}}b ${(D)${:-$o}}; v=(${(D)${:-$o}}); print $#v",
       "[]\n"
       "[xy]\n"
       "[]\n"
       "0\n"
       "y\n"
       "\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); v=${(qq)${(@)o}}; print -r -- \"[$v]\"; v=x${(qq)${(@)o}}y; print -r -- \"[$v]\"; typeset w=${(qq)${(@)o}}; print -r -- \"[$w]\"\n"
       "[[ -z ${(qq)${(@)o}} ]]; print $?; case \"\" in ${(qq)${(@)o}}) print y;; *) print n;; esac; cat <<<${(qq)${(@)o}}\n"
       "print -rl -- a${(qq)${(@)o}}b ${(qq)${(@)o}}; v=(${(qq)${(@)o}}); print $#v",
       "['']\n"
       "[x''y]\n"
       "['']\n"
       "1\n"
       "n\n"
       "''\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"o=(); v=${(q)^${:-$o}}; print -r -- \"[$v]\"; typeset w=x${(q)^${:-$o}}y; print -r -- \"[$w]\"\n"
       "[[ -z ${(q)^${:-$o}} ]]; print $?; case \"\" in ${(q)^${:-$o}}) print y;; *) print n;; esac; cat <<<${(q)^${:-$o}}\n"
       "print -rl -- a${(q)^${:-$o}}b ${(q)^${:-$o}}; v=(${(q)^${:-$o}}); print $#v",
       "['']\n"
       "[x''y]\n"
       "1\n"
       "n\n"
       "''\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"o=(); v=${(qq)^${o:-$o}}; print -r -- \"[$v]\"; typeset w=x${(qq)^${o:-$o}}y; print -r -- \"[$w]\"\n"
       "[[ -z ${(qq)^${o:-$o}} ]]; print $?; case \"\" in ${(qq)^${o:-$o}}) print y;; *) print n;; esac; cat <<<${(qq)^${o:-$o}}\n"
       "print -rl -- a${(qq)^${o:-$o}}b ${(qq)^${o:-$o}}; v=(${(qq)^${o:-$o}}); print $#v",
       "['']\n"
       "[x''y]\n"
       "1\n"
       "n\n"
       "''\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"o=(); v=${(D)^${:-$o}}; print -r -- \"[$v]\"; typeset w=x${(D)^${:-$o}}y; print -r -- \"[$w]\"\n"
       "[[ -z ${(D)^${:-$o}} ]]; print $?; case \"\" in ${(D)^${:-$o}}) print y;; *) print n;; esac; cat <<<${(D)^${:-$o}}\n"
       "print -rl -- a${(D)^${:-$o}}b ${(D)^${:-$o}}; v=(${(D)^${:-$o}}); print $#v",
       "[]\n"
       "[xy]\n"
       "0\n"
       "y\n"
       "\n"
       "\n"
       "0\n", 0, All,
       ""},
      {"o=(); print x > f${(b)^${:-$o}}; ls",
       "f\n", 0, All,
       ""},
      {"o=(); y=k; print x > f$y${(D)^${:-$o}}g; ls",
       "f\n", 0, All,
       ""},
      {"o=(); print x > f${^o}; cat < f${^o}",
       "x\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print x >> f${(b)${:-$o}}; ls",
       "f\n", 0, All,
       ""},
      {"o=(); print x > ${^o}; print $?; ls",
       "1\n", 0, All,
       "S:1: no such file or directory: \n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// An inner ${…} of no words is an empty array to what the outer one does next.
TEST(JoinsFlagsM20jj, NoWordsInANestedExpansion) {
  const Case cases[] = {
      {"setopt rcexpandparam; print -r -- --opt${${FOO:-$(true)}:+=on} file",
       "--opt file\n", 0, All,
       ""},
      {"print -r -- x${^${FOO:-$(true)}:+-f}y z",
       "xy z\n", 0, All,
       ""},
      {"setopt rcexpandparam; print -r -- x${${FOO:-$(true)}[1]}y z",
       "xy z\n", 0, All,
       ""},
      {"setopt rcexpandparam; print keep > f; print a > f${${FOO:-$(true)}:+-$FOO}.txt; ls; cat f",
       "f\n"
       "f.txt\n"
       "keep\n", 0, All,
       ""},
      {"print keep > f; print a > f${^${FOO:-$(true)}[1]}.txt; ls; cat f",
       "f\n"
       "f.txt\n"
       "keep\n", 0, All,
       ""},
      {"f() { emulate -L zsh; setopt rcexpandparam; local -a files; print -r -- pre${${1:-$files}:+/$1}post z; }; f",
       "prepost z\n", 0, All,
       ""},
      {"typeset -A h; o=(); h=(k${^${o:-$o}:+f} v); print -r -- ${(kv)h}",
       "k v\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}[@]}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}[*]}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}[1,-1]}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}[2,1]}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}[1,2]}y z",
       "xy z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}:-w}y z",
       "xwy z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}+w}y z",
       "xwy z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}#a}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}/a/b}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}:h}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${:-$o}:0:1}y z",
       "z\n", 0, All,
       ""},
      {"o=(); print -r -- x${^${${:-$o}:+f}:-g}y z",
       "xgy z\n", 0, All,
       ""},
      {": > fa; : > fb; x=f; print ${(~r:4::*:~r:4::*:)x}",
       "f***\n", 0, All,
       ""},
      {"{ [[ a = }a}<(print) ]] }; print $?",
       "", 2, All,
       "S:1: process substitution <(print) cannot be used here\n"},
      {"x=f; print ${(~r:4::*:)x}",
       "", 1, All,
       "S:1: no matches found: f***\n"},
      {"setopt rcexpandparam; o=(); print -r -- x${(P)${o:-$o}:-$o}y z",
       "xy z\n", 0, All,
       ""},
      {"{ [[ a = b}<(print) ]] }; print $?",
       "", 2, All,
       "S:1: process substitution <(print) cannot be used here\n"},
      {"{ [[ a = }<1-2>} ]] }; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"{ [[ a = b} ]] }; print $?",
       "", 1, All,
       "S:1: parse error near `}'\n"},
      {"o=(); print -r -- x${^${(z)${:-$o}}[@]}y z",
       "z\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print -r -- f${${(z)o}%a}h z",
       "z\n", 0, All,
       ""},
      {"setopt rcexpandparam; print -r -- f${${(z)$(true)}:h}h z",
       "z\n", 0, All,
       ""},
      {"setopt rcexpandparam; u=; print -r -- f${${(z)u}:h}h z",
       "f.h z\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print x > f${${(z)^${o:-$o}}%a}h; ls",
       "f\n", 0, All,
       ""},
      {"setopt shwordsplit; IFS=; n=(\"\"); print -r -- ${(qqq)${(zo)n}}b; n=(\" \"); print -r -- ${(qqq)${(z)n}}b; n=; print -r -- ${(q)${(z)n}}b",
       "\"\"b\n"
       "\"\"b\n"
       "''b\n", 0, All,
       ""},
      {"setopt shwordsplit; n=(\"\"); print -r -- ${(qqq)${(zo)n}}b; n=(\" \"); print -r -- ${(qqq)${(z)n}}b; n=; print -r -- ${(q)${(z)n}}b",
       "\"\"b\n"
       "\"\"b\n"
       "''b\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// The file written is the one the whole word names; `>&` writes every file of its
// word, and an error names a word that has gone.
TEST(JoinsFlagsM20jj, RedirectionsOfNoWordsOrSeveral) {
  const Case cases[] = {
      {"o=(); print x >& f${^o}h; ls",
       "f\n", 0, All,
       ""},
      {"o=(); print x >& ${^o}; ls",
       "", 0, All,
       "S:1: no such file or directory: \n"},
      {"o=(); print x >& f${^o}h$w; ls",
       "f\n", 0, All,
       ""},
      {"a=(p q); print x >& $a; ls; cat p q",
       "p\n"
       "q\n"
       "x\n"
       "x\n", 0, All,
       ""},
      {"a=(p q); print x >& w$^a; ls",
       "wp\n"
       "wq\n", 0, All,
       ""},
      {": >fa; : >fb; print x >& f*; cat fa fb",
       "x\n"
       "x\n", 0, All,
       ""},
      {"f=(); print x >&$f; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: \n"},
      {"o=(); cat <&0${^o}; print $?",
       "1\n", 0, All,
       "S:1: file number expected\n"},
      {"o=(); cat <& f${^o}; print $?",
       "1\n", 0, All,
       "S:1: file number expected\n"},
      {"a=(0 0); cat <&$a; print $?",
       "1\n", 0, All,
       "S:1: file number expected\n"},
      {"setopt shwordsplit; w='p q'; print x >& $w; ls",
       "p\n"
       "q\n", 0, All,
       ""},
      {"unsetopt multios; o=(); print x >& f${^o}h; ls",
       "fh\n", 0, All,
       ""},
      {"unsetopt multios; a=(p q); print x >& $a; ls",
       "p q\n", 0, All,
       ""},
      {"print x >& {p,q}; ls",
       "p\n"
       "q\n", 0, All,
       ""},
      {"print x >& nof*(N); ls",
       "", 0, All,
       "S:1: " EILSEQ_TEXT ": nof*(N)\n"},
      {"print x >& nof*; ls",
       "", 1, All,
       "S:1: no matches found: nof*\n"},
      {"w='~'; print x >& $w; ls",
       "~\n", 0, All,
       ""},
      {"print x >& $(print p q); ls",
       "p\n"
       "q\n", 0, All,
       ""},
      {"o=(); print x >& a-b${^o}; ls",
       "", 0, All,
       "S:1: " EILSEQ_TEXT ": a-b\n"},
      {"o=(); cat < a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: a-b\n"},
      {"o=(); cat < a=b${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: a=b\n"},
      {"o=(); cat < f~${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: f~\n"},
      {"o=(); cat < f^b${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: f^b\n"},
      {"o=(); cat < f]${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: f]\n"},
      {"o=(); cat < \"f\"${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: \"f\"\n"},
      {"o=(); cat < ~/f${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: ~/f\n"},
      {"o=(); print x > a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: " EILSEQ_TEXT ": a-b\n"},
      {"o=(); print x >> a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: " EILSEQ_TEXT ": a-b\n"},
      {"o=(); print x <> a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: " EILSEQ_TEXT ": a-b\n"},
      {"o=(); print x &> a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: " EILSEQ_TEXT ": a-b\n"},
      {"setopt rcexpandparam; o=(); print keep > f; print a > f${${o:-$o}:h}.txt; for i in *; do print \"= $i\"; cat $i; done",
       "= f\n"
       "a\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print keep > f; print a >> f${(P)${o:-$o}:-$o}.txt; for i in *; do print \"= $i\"; cat $i; done",
       "= f\n"
       "keep\n"
       "= f.txt\n"
       "a\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print keep > f; print a >| f${${o:-$o}[@]}.txt; for i in *; do print \"= $i\"; cat $i; done",
       "= f\n"
       "a\n", 0, All,
       ""},
      {"setopt rcexpandparam; o=(); print keep > f; print a &> f${${${o:-$o}:+x}#x}.txt; for i in *; do print \"= $i\"; cat $i; done",
       "= f\n"
       "keep\n"
       "= f.txt\n"
       "a\n", 0, All,
       ""},
      {"setopt rcexpandparam noclobber; o=(); print keep > f; print a > f${${o:-$o}[1]}.txt; for i in *; do print \"= $i\"; cat $i; done",
       "= f\n"
       "keep\n"
       "= f.txt\n"
       "a\n", 0, All,
       ""},
      {"setopt noclobber; o=(); print x >> a-b${^o}; print $?",
       "1\n", 0, All,
       "S:1: no such file or directory: a-b\n"},
      {"setopt restricted; print x >& f; print $?; ls",
       "1\n", 0, All,
       "S:1: writing redirection not allowed in restricted mode\n"},
      {"setopt restricted; print x >& 1; print x >&-; print x 2>&1; print $?",
       "x\n"
       "x\n"
       "0\n", 0, All,
       ""},
      {"a=(p q); exec {fd}>& $a; print $?; ls; print -u $fd hi; cat p q",
       "0\n"
       "p\n"
       "q\n"
       "hi\n", 0, All,
       ""},
      {"o=(); exec {fd}>& f${^o}h; print $?; ls",
       "0\n"
       "f\n", 0, All,
       ""},
      {"{ print x; sleep 0.2; print y >&2 } >& {p,q}; cat p q",
       "x\n"
       "y\n"
       "x\n"
       "y\n", 0, All,
       ""},
      {"print x >& {1,2}; ls",
       "1\n"
       "2\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}

// A `$(…)` in the condition or step of a `for ((…))` leaves its status.
TEST(JoinsFlagsM20jj, LoopStatus) {
  const Case cases[] = {
      {"for ((i=0;i<$(echo 2);i++)) { false }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<$(echo 2);i++)) { (exit 4) }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<2;i+=$(echo 1))) { false }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<2;i+=$(echo 1; exit 5))) { false }; echo $?",
       "5\n", 0, All,
       ""},
      {"for ((i=0;i<$(echo 2; false);i++)) { print -n \"$? \"; true }; echo $?",
       "1 1 1\n", 0, All,
       ""},
      {"f() { for ((i=0;i<$(echo 2);i++)) { false }; }; f; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<`echo 2`;i++)) { false }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;$((i<$(echo 2)));i++)) { false }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<${:-$(echo 2)};i++)) { false }; echo $?",
       "0\n", 0, All,
       ""},
      {"for ((i=0;i<$(echo 2);i++)) { false } && print y || print n",
       "y\n", 0, All,
       ""},
      {"for ((i=0;i<$(echo 2);)) { ((i++)); false }; echo $?",
       "0\n", 0, All,
       ""},
      {"trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" EXIT | cat; print e",
       "e\n", 0, All,
       ""},
      {"eval 'trap \"echo bye\" EXIT' | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" EXIT & wait",
       "", 0, All,
       ""},
      {"x=$(trap \"echo bye\" EXIT | cat); print \"[$x]\"",
       "[]\n", 0, All,
       ""},
      {"builtin trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" INT EXIT | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" 0 >/dev/null | cat",
       "", 0, All,
       ""},
      {"true && trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"! trap \"echo bye\" EXIT | cat",
       "", 1, All,
       ""},
      {"trap \"echo out\" EXIT; trap \"echo bye\" EXIT | cat; print e",
       "e\n"
       "out\n", 0, All,
       ""},
      {"source =(print 'trap \"echo bye\" EXIT') | cat; print e",
       "e\n", 0, All,
       ""},
      {". =(print 'trap \"echo bye\" EXIT') | cat; print e",
       "e\n", 0, All,
       ""},
      {"coproc trap \"echo bye\" EXIT; cat <&p; print e",
       "e\n", 0, All,
       ""},
      {"[[ x == >(cat) ]]; print $?",
       "", 1, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"[[ x == =(echo) ]]; print $?",
       "", 1, All,
       "S:1: process substitution =(echo) cannot be used here\n"},
      {"[[ x == >(cat) || a == a ]]; print $?",
       "", 1, File | Input,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"[[ x == >(cat) ]] ; [[ a == a ]]; print $?",
       "", 1, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"f() { [[ x == >(cat) ]]; print in $? }; f; print $?",
       "", 1, All,
       "f: process substitution >(cat) cannot be used here\n"},
      {"[[ x == >(cat) ]] || print n; print z",
       "", 1, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"if [[ x == >(cat) ]]; then print y; else print n; fi; print z",
       "", 1, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"( [[ x == >(cat) ]] ); print $?",
       "1\n", 0, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"eval '[[ x == >(cat) ]]'; print $?",
       "1\n", 0, All,
       "(eval):1: process substitution >(cat) cannot be used here\n"},
  };
  for (const auto& c : cases) expect_case(c);
}

// A builtin alone in a stage or a job runs no EXIT trap at its end, but at an
// `exit`; a failed `>(…)` in a condition is 1.
TEST(JoinsFlagsM20jj, ExitTrapsInPipelines) {
  const Case cases[] = {
      {"[[ x == >(cat) ]]; print $?\n"
       "[[ x == =(echo) ]]; print $?",
       "", 1, All,
       "S:1: process substitution >(cat) cannot be used here\n"},
      {"TRAPEXIT() { print bye } & wait",
       "", 0, All,
       ""},
      {"function TRAPEXIT { print bye } & wait",
       "", 0, All,
       ""},
      {"TRAPEXIT() { print bye; }; true & wait",
       "bye\n", 0, All,
       ""},
      {"{ TRAPEXIT() { print bye } } & wait",
       "bye\n", 0, All,
       ""},
      {"f() { TRAPEXIT() { print bye } }; f & wait",
       "bye\n", 0, All,
       ""},
      {"trap 'print z' ZERR; for ((i=0;i<$(echo 2);i++)) { false }; echo $?",
       "z\n"
       "z\n"
       "0\n", 0, All,
       ""},
      {"false | trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"eval '{ trap \"echo bye\" EXIT }' | cat",
       "", 0, All,
       ""},
      {"eval 'trap \"echo bye\" EXIT; /bin/echo x' | cat",
       "x\n", 0, All,
       ""},
      {"a=1 trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" EXIT >&1 | cat",
       "", 0, All,
       ""},
      {"eval 'trap \"echo bye\" EXIT' & wait; print e",
       "e\n", 0, All,
       ""},
      {"setopt monitor; trap \"echo bye\" EXIT | cat; print e",
       "e\n", 0, All,
       "S:setopt:1: can't change option: monitor\n"},
      {"emulate zsh -c 'trap \"echo bye\" EXIT' | cat",
       "", 0, All,
       ""},
      {"trap \"echo bye\" EXIT &| sleep .1",
       "", 0, All,
       ""},
      {"noglob trap \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"- trap \"echo bye\" EXIT | cat",
       "", 0, File | Input,
       ""},
      {"x=trap; $x \"echo bye\" EXIT | cat",
       "", 0, All,
       ""},
      {"trap 'echo $1' EXIT | cat",
       "", 0, All,
       ""},
      {"zshexit() { print hook }; trap \"echo bye\" EXIT | cat; print e",
       "e\n"
       "hook\n", 0, All,
       ""},
      {"trap \"echo b1\" EXIT; { trap \"echo b2\" EXIT | cat; } | cat",
       "b1\n", 0, All,
       ""},
      {"alias t='trap \"echo bye\" EXIT'\n"
       "t | cat",
       "", 0, All,
       ""},
      {"$(print true) trap | cat; eval 'TRAPEXIT() { print fn }' | cat; print z",
       "z\n", 0, All,
       ""},
      {"TRAPEXIT() { print fn } | cat; print z",
       "z\n", 0, All,
       ""},
  };
  for (const auto& c : cases) expect_case(c);
}
#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
