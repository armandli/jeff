// M20 phase 20kk: empty pieces of split words, flags on nested values, errors
// in subscripts that zsh goes on after, and small cases of the parser.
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

// Empty pieces of (s), (f) and (0) in double quotes under RC_EXPAND_PARAM, and what
// ${=…} and SH_WORD_SPLIT split before the flags that work on the words.
TEST(PiecesLeftoversM20kk, EmptyPiecesAndSplits) {
  const Case cases[] = {
      {"setopt rcexpandparam; v='a::b:'; print -rl -- \"x${(@s.:.)v}y\"",
       "xay\n"
       "xy\n"
       "xby\n"
       "xy\n", 0, All,
       ""},
      {"setopt rcexpandparam; v='a::b:'; print -rl -- \"x${(s.:.)v}y\"",
       "xay\n"
       "xy\n"
       "xby\n"
       "xy\n", 0, All,
       ""},
      {"setopt rcexpandparam; v=$'a\\n\\nb\\n'; print -rl -- \"x${(@f)v}y\"",
       "xay\n"
       "xy\n"
       "xby\n"
       "xy\n", 0, All,
       ""},
      {"setopt rcexpandparam; v=$'a\\n\\nb'; print -rl -- \"${(f)v}\"",
       "a\n"
       "\n"
       "b\n", 0, All,
       ""},
      {"v='a::b'; print -rl -- \"x${(@s.:.)^v}y\"",
       "xay\n"
       "xy\n"
       "xby\n", 0, All,
       ""},
      {"v=':'; print -rl -- \"x${(s.:.)^v}y\" \"${(@s.:.)^v}\"",
       "xy\n"
       "xy\n"
       "\n"
       "\n", 0, All,
       ""},
      {"setopt rcexpandparam; v=$'a\\0\\0b'; print -rl -- \"x${(0)v}y\"",
       "xay\n"
       "xy\n"
       "xby\n", 0, All,
       ""},
      {"setopt shwordsplit; v=$'a b\\tc\\nd'; print -rl -- ${(V)v}",
       "a\n"
       "b\n"
       "c\n"
       "d\n", 0, All,
       ""},
      {"o=(); setopt shwordsplit; v=(${(g::)\"${(@)${o[1]}:^o}\"}); print $#v",
       "0\n", 0, All,
       ""},
      {"IFS=,; t=(a,,b c); print -rl -- ${${(V)=t}} ${(V)=t}",
       "a\n"
       "b\n"
       "c\n"
       "a\n"
       "b\n"
       "c\n", 0, All,
       ""},
      {"IFS=,; t=(a,,b c); print -rl -- ${${(%)=t}}",
       "a\n"
       "b\n"
       "c\n", 0, All,
       ""},
      {"IFS=,; t=(a,,b c); print -rl -- ${${(Q)=t}}",
       "a\n"
       "b\n"
       "c\n", 0, All,
       ""},
      {"c='a,,b,'; print -rl -- \"${(q-%us:,:)c}\"",
       "a\n"
       "''\n"
       "b\n", 0, All,
       ""},
      {"setopt rcexpandparam; v='a::b:'; "
       "print -rl -- \"x${(oq)${(s.:.)v}}y\" \"x${${(s.:.)v}}y\"",
       "xa\\ by\n"
       "xa by\n", 0, All,
       ""},
      {"s=t; a=(1 '' 3); setopt rcexpandparam shwordsplit\n"
       "print -rl -- x${(Q)${s:+$(true)}:^^a}y x${(V)${s:+$(true)}:^a}y "
       "x${(j:,:)${s:+$(true)}:^^a}y",
       "x1y\n"
       "x3y\n"
       "xy\n"
       "x1,,3y\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// Each half's own (~), braces a split cut apart, empty arrays and names given by an
// inner (P).
TEST(PiecesLeftoversM20kk, PaddingOperandsAndNames) {
  const Case cases[] = {
      {"x=a; print -r -- ${(l:1::?:~r:2::?:)x}",
       "", 1, All,
       "S:1: no matches found: ?a?\n"},
      {"IFS=,; w=a,b; print -rl -- ${=u:-{$w,3}}",
       "{a\n"
       "b,3}\n", 0, All,
       ""},
      {"o=(); print -r -- ${${(P)^${:-$o}[2]}-d}\n"
       "print next",
       "", 1, All,
       "S:1: bad substitution\n"},
      {"setopt rcexpandparam; o=(); print -rl -- x${${(A)${:-$o}[(r)a]}#a}y z",
       "z\n", 0, All,
       ""},
      {"v='${x'; print \"${${(e)v}[1]}\"; print next",
       "\n"
       "next\n", 0, All,
       "S:1: bad substitution\n"},
      {"set -- \"\" q; setopt rcexpandparam; "
       "print -r -- x${(q)\"${(w)#${(V)=${@}-d}/#%/w}\"}y",
       "x1y\n", 0, All,
       ""},
      {"typeset -A h; h=(k \"\" \"\" v); print -r -- \"${(V)^^${(V)=\"${(@k)h}\"-d}:0:1}\"",
       "k\n", 0, All,
       ""},
      {"u=r; v=u; print -r -- ${${(P)${(P)v}::=x}} $u $v $r",
       "x u\n", 0, All,
       ""},
      {"x='\\*'; v=${(q)u:-\"b\"$~x}; print -r -- $v",
       "b\\\\\\*\n", 0, All,
       ""},
      {"a=(x y); u=p,q; print -r -- $(( "
       "${#${(bg::)${(Qe)a[@]:t}-\"${(q+~l:9::;:)u:gs/,/;/}\"}} ))",
       "3\n", 0, All,
       ""},
      {"typeset -A V; y=2; [[ x == ${(AA)V::=k $y} ]]; print $?",
       "", 1, All,
       "S:1: bad set of key/value pairs for associative array\n"},
      {"typeset -A h; h[${u:-\"a\"\"b\"\"c\"}]=1; print -r -- ${(k)h}",
       "", 1, All,
       "S:1: parse error\n"},
      {"setopt nonomatch kshglob; IFS=,; b='a b'; a=(p 'q r' ''); p='(a b)'\n"
       "print -rl -- ${=u:-x{!(b),<->b$a}{$~p,(?),[a-c]}}",
       "", 1, All,
       "S:2: number expected\n"},
      {"w='a b'; print -rl -- ${=u:-{$w,3}}; print -rl -- ${=u:-{1,$w}{x,y}}",
       "{a\n"
       "b,3}\n"
       "{1,a\n"
       "b}x\n"
       "b}y\n", 0, All,
       ""},
      {"[[ x == \"${(~r:4::*:)\"${(A)^unsetv}\"}\" ]]; print $?\n"
       "x=\"${(~l:4::*:q)\"${(A)^:-}\"}\"; print -r -- \"$x\"",
       "0\n"
       "***\n", 0, All,
       ""},
      {"v='for i ( )'; print -rl -- ${(z)v}; v='function ( ) {'; print -rl -- ${(z)v}; "
       "v='for >x (a b)'; print -rl -- ${(z)v}",
       "for\n"
       "i\n"
       "(\n"
       ")\n"
       "function\n"
       "(\n"
       ")\n"
       "{\n"
       "for\n"
       ">\n"
       "x\n"
       "(a b)\n", 0, All,
       ""},
      {"a=(q '' 1); print \"${a[(r)${\"${x y}\"[1]}]}\"; print n",
       "", 1, All,
       "S:1: bad substitution\n"},
      {"print \"${${x y}[1]}\"; print n",
       "\n"
       "n\n", 0, All,
       "S:1: bad substitution\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// Where zsh tells an error in a subscript and goes on, and the numbers of flags
// that search for nothing.
TEST(PiecesLeftoversM20kk, SubscriptErrors) {
  const Case cases[] = {
      {"s=abcdef; r=2,3; print -r -- $s[$r,(r)e]; s[$r,(r)e]=Q; print -r -- $s",
       "bcde\n"
       "aQf\n", 0, All,
       ""},
      {"integer s=4; a=(1 2 3 4 5); a[s[1+]]=Q; print $? $a",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"s=$'a\\nb\\nc'; print -r -- ${s[(f)1+,(r)*b]}; print $?",
       "a\n"
       "b\n"
       "0\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"a=(1 2 3); n=1; print -r -- $a[(n:$n:r)2,(r)?]; print $?",
       "\n"
       "0\n", 0, All,
       "S:1: bad math expression: operator expected at `n'\n"},
      {"a=(1 2); n=1; print -r -- $a[(n:$n:)1]; print $?\n"
       "typeset -A h; h[(n::e)k]=1; print $?",
       "", 1, All,
       "S:1: bad math expression: operator expected at `n'\n"},
      {"s=2341; ( [[ 's[(in:1+:)x]' -eq 5 ]] ); print $?",
       "1\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"setopt nounset; y=$(( nn[(w)1]-- )); print $? $y",
       "0 0\n", 0, All,
       "S:1: nn[(w)1]: parameter not set\n"},
      {"s=abc; n=x; let 's[(in:$n:)z]'; print $?",
       "0\n", 0, All,
       "S:1: bad math expression: operator expected at `n'\n"},
      {"integer i=5; i[0,0,3]+=7; print $? $i",
       "", 1, All,
       "S:1: i: assignment to invalid subscript range\n"},
      {"typeset -A h; h=(k v); h[(eb:1+:)1]=Q; print $?",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"a=(1 2 3); a[(n:1+:)2]=x; print $? $a",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"x=2; E=(); [[ -v 'E[(r)a,2]' ]]; print $?; [[ -v 'E[(b:1+:r)1,(i)$x]' ]]; print $?",
       "0\n"
       "1\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"E=(a b); [[ -v 'E[1,(r)b]' ]]; print $?; [[ -v 'E[2,(R)a]' ]]; print $?; "
       "[[ -v 'E[(i)a,2]' ]]; print $?",
       "0\n"
       "1\n", 1, File | Input,
       "S:1: invalid subscript\n"},
      {"a=(1 2 3); print ${a[(b:$(print no >&2):)2]}; print $?",
       "", 1, All,
       "S:1: bad math expression: operator expected at `(print no ...'\n"},
      {"v=; print -r -- \"${(P)${v:gs}[(n:1+:r)a]}\"; print next",
       "", 1, All,
       "S:1: bad substitution\n"
       "S:1: bad math expression: operand expected at end of string\n"},
      {"v=; print -r -- \"${(P)${v}[(n:1+:r)a]}\"; print next",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"print -r -- ${$[1+][1]}; print next",
       "\n"
       "next\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"typeset -A h; h[(eb:1+:)2,3,(f)1]=Q; print $? ${(kv)h}",
       "0 2,3,(f)1 Q\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"typeset -A h; h[(n::w)k,2,\"2\"]=Q; print $? ${(kv)h}",
       "0 k,2,\"2\" Q\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"print -r -- ${${${(P)u}-d}:1}; x=\"${${v:x}: -1}y\"; print e $? $x",
       "\n"
       "e 0 y\n", 0, All,
       "S:1: bad substitution\n"
       "S:1: unrecognized modifier `x'\n"},
      {"print -r -- ${${v:x}:/x/y}; print e",
       "", 1, All,
       "S:1: unrecognized modifier `x'\n"},
      {"print -r -- ${${v:x}:t}; print e",
       "", 1, All,
       "S:1: unrecognized modifier `x'\n"},
      {"a=(p q); print -r -- ${a[1+]:0:1} b; print e",
       "b\n"
       "e\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"setopt nounset; print a \"${^^}\" b; print n",
       "", 1, All,
       "S:1: : parameter not set\n"},
      {"setopt nounset; v=abc; print a ${(P)${${v}[9]}} b; print n",
       "", 1, All,
       "S:1: : parameter not set\n"},
      {"setopt nounset; v=; print a ${(P)${v}:-d} ${(P)${v}+d} b; print n",
       "a d b\n"
       "n\n", 0, All,
       ""},
      {"x=(abc d); print -r -- \"${x[1+][1]:-d}y\"; print next",
       "dy\n"
       "next\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"typeset -A h; h=(k v); print -r -- \"${h[(n:1+:)k][1]}y\"; print next",
       "vy\n"
       "next\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); print -r -- \"${a[(n:1+:r)p][1]}y\" \"${a[1][1+]}\"; print next",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: bad math expression: operand expected at end of string\n"},
      {"setopt globsubst; a=('zz*(q'); x=(${${=~${:-\"zz*\"}}[(w)1]}); print e $? \"$x\"",
       "", 1, All,
       "S:1: no matches found: zz*\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// Parentheses under SH_GLOB and KSH_GLOB, and process substitutions as names of
// functions, which nothing of runs.
TEST(PiecesLeftoversM20kk, GroupsAndFunctionNames) {
  const Case cases[] = {
      {"setopt shglob\n"
       "function c ( print x )\n"
       "c",
       "x\n", 0, File | Input,
       ""},
      {"setopt shglob\n"
       "function c ( print x )\n"
       "c",
       "", 0, String,
       ""},
      {"emulate ksh\n"
       "case x in (a|b)) print a;; esac\n"
       "print after",
       "", 1, File,
       "S:2: parse error near `)'\n"},
      {"emulate ksh\n"
       "case x in (a|b)) print a;; esac\n"
       "print after",
       "after\n", 0, String | Input,
       ""},
      {"setopt shglob\n"
       "case (a|b) in x) print a;; esac\n"
       "print after",
       "", 1, File,
       "S:2: parse error near `('\n"},
      {"setopt shglob\n"
       "case (a|b) in x) print a;; esac\n"
       "print after",
       "after\n", 0, String | Input,
       ""},
      {"function f =(true) { print b }\n"
       "print after",
       "", 1, All,
       "S:1: process substitution =(true) cannot be used here\n"},
      {"function }<(print) a { print x }\n"
       "print after",
       "", 1, All,
       "S:1: process substitution <(print) cannot be used here\n"},
      {"emulate ksh\n"
       "case x in (a|x)|c) print a;; esac\n"
       "print after",
       "", 1, File,
       "S:2: parse error near `|'\n"},
      {"emulate ksh\n"
       "case x in (a|x)|c) print a;; esac\n"
       "print after",
       "after\n", 0, String | Input,
       ""},
      {"emulate ksh\n"
       "case x in ((a|x)) print a;; esac\n"
       "print after",
       "", 1, File,
       "S:2: parse error near `('\n"},
      {"emulate ksh\n"
       "case x in ((a|x)) print a;; esac\n"
       "print after",
       "after\n", 0, String | Input,
       ""},
      {"setopt shglob\n"
       "function a b ( print x )\n"
       "a; b\n"
       "function ( print anon ) >/dev/null\n"
       "print after",
       "x\n"
       "x\n"
       "after\n", 0, File | Input,
       ""},
      {"setopt shglob\n"
       "function a b ( print x )\n"
       "a; b\n"
       "function ( print anon ) >/dev/null\n"
       "print after",
       "", 1, String,
       ""},
      {"setopt shglob; g() { print x }; function h() { print y }; g; h",
       "x\n"
       "y\n", 0, All,
       ""},
      {"a <(print run >&2) () { print x }\n"
       "print after",
       "", 1, All,
       "S:1: process substitution <(print run >&2) cannot be used here\n"},
      {"=(true) () { print x }\n"
       "print after",
       "", 1, All,
       "S:1: process substitution =(true) cannot be used here\n"},
      {"f <(true) () { print x } | cat; print $?\n"
       "f <(true) () { print x } >/dev/null; print $?",
       "0\n"
       "0\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// An arithmetic or command substitution a here-document's body ends in is a parse
// error of its line; a quoted delimiter's body is text.
TEST(PiecesLeftoversM20kk, HereDocumentsNeverClosed) {
  const Case cases[] = {
      {"cat <<E\n"
       "$((1 + \n"
       "E\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "$((1 + \n"
       "E\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"cat <<E\n"
       "$(print\n"
       "E\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "$(print\n"
       "E\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"cat <<E\n"
       "`print\n"
       "E\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "`print\n"
       "E\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"cat <<E\n"
       "$[1 +\n"
       "E\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "$[1 +\n"
       "E\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"if true; then cat <<E\n"
       "$((1 +\n"
       "E\n"
       "fi\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"if true; then cat <<E\n"
       "$((1 +\n"
       "E\n"
       "fi\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"f() {\n"
       "cat <<E\n"
       "$((1 +\n"
       "E\n"
       "}\n"
       "print after",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"f() {\n"
       "cat <<E\n"
       "$((1 +\n"
       "E\n"
       "}\n"
       "print after",
       "after\n", 0, Input,
       ""},
      {"cat <<'E'\n"
       "$((1 +\n"
       "E\n"
       "print after",
       "$((1 +\n"
       "after\n", 0, All,
       ""},
      {"cat <<E\n"
       "\\$((1 +\n"
       "E\n"
       "print after",
       "$((1 +\n"
       "after\n", 0, All,
       ""},
      {"cat <<E\n"
       "$((1 + 2)) $(print a) `print b`\n"
       "E\n"
       "print after",
       "3 a b\n"
       "after\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// `$$` is one unit in double quotes and here-documents: a bracket after it opens
// nothing.
TEST(PiecesLeftoversM20kk, DollarDollarBeforeBrackets) {
  const Case cases[] = {
      {"cat <<E | tr -d 0-9\n"
       "$$(0, 1]$$ $$((a+b)(c+d))$$ tmp.$$(date +%s\n"
       "E\n"
       "print after $?",
       "(, ] ((a+b)(c+d)) tmp.(date +%s\n"
       "after 0\n", 0, All,
       ""},
      {"cat <<E | tr -d 0-9\n"
       "$$$(print a) $$$$( $$$$$(print b) $$\\$(\n"
       "E\n"
       "print after $?",
       "a ( b $(\n"
       "after 0\n", 0, All,
       ""},
      {"cat <<E\n"
       "price $$[\n"
       "E\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:1: invalid subscript\n"},
      {"cat <<E\n"
       "a $#( b $?( c $!( e $*( f $@( \\$$( $'(' $\"(\"\n"
       "E\n"
       "print after $?",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "a $#( b $?( c $!( e $*( f $@( \\$$( $'(' $\"(\"\n"
       "E\n"
       "print after $?",
       "after 1\n", 0, Input,
       ""},
      {"cat <<E\n"
       "$[\"] # c\n"
       "E\n"
       "print after $?",
       "0 # c\n"
       "after 0\n", 0, All,
       ""},
      {"cat <<E\n"
       "${x:-\"a} b\n"
       "E\n"
       "print after $?",
       "", 1, File | String,
       "S:4: parse error\n"},
      {"cat <<E\n"
       "${x:-\"a} b\n"
       "E\n"
       "print after $?",
       "after 1\n", 0, Input,
       ""},
      {"print -r -- \"a$$(b\" \"$$((\" \"$$$(print a)\" | tr -d 0-9; print after",
       "a(b (( a\n"
       "after\n", 0, All,
       ""},
      {"print -r -- \"${x:-\"$$(\"}\" \"${x:-$$(}\" $(print \"$$(\") | tr -d 0-9; "
       "print after",
       "( ( (\n"
       "after\n", 0, All,
       ""},
      {"y=$(cat <(print \"$$(\") ); print ${y##*[0-9]}",
       "(\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// A here-document the input ends in is checked too.
TEST(PiecesLeftoversM20kk, HereDocumentsReadToTheEnd) {
  const Case cases[] = {
      {"cat <<E\n"
       "$(print a",
       "", 1, All,
       "S:3: parse error\n"},
      {"cat <<E\n"
       "$(print a)",
       "a\n", 0, File | Input,
       ""},
      {"cat <<E\n"
       "$(print a)",
       "a", 0, String,
       ""},
      {"cat <<'E'\n"
       "$(print a",
       "$(print a\n", 0, File | Input,
       ""},
      {"cat <<'E'\n"
       "$(print a",
       "$(print a", 0, String,
       ""},
      {"alias foo='print ('\n"
       "cat <<E\n"
       "$(foo)\n"
       "E\n"
       "print after $?",
       "", 1, File,
       "S:5: parse error\n"},
      {"alias foo='print ('\n"
       "cat <<E\n"
       "$(foo)\n"
       "E\n"
       "print after $?",
       "\n"
       "after 0\n", 0, String,
       ""},
      {"alias foo='print ('\n"
       "cat <<E\n"
       "$(foo)\n"
       "E\n"
       "print after $?",
       "after 1\n", 0, Input,
       ""},
      {"cat <<E\n"
       "$(print if then) $(print a.b/c,d:e%f+g@h-i_j) $(if)\n"
       "E\n"
       "print after $?",
       "after 1\n", 0, All,
       "S:1: parse error near `if'\n"
       "S:1: parse error in command substitution\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// What is around an inner (P) that failed, or gave no text, is a parameter of no
// name: not set, so NO_UNSET ends the line once its error is forgotten.
TEST(PiecesLeftoversM20kk, NamesNestedThatAreNotSet) {
  const Case cases[] = {
      {"set -u; print \"${${(P)NOPE}[1]}\"; print on",
       "", 1, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: : parameter not set\n"},
      {"set -u; print ${${(P)1}[1,3]}; print on",
       "", 1, String | Input,
       ""},
      {"set -u; print \"${${(P)1}:0:3}\"; print on",
       "", 1, String | Input,
       ""},
      {"set -u; print \"${${(P)NOPE}[1]:-d}\" \"${${(P)NOPE}[1]-d}\" "
       "\"<${${(P)NOPE}[1]+d}>\"; print on",
       "d d <>\n"
       "on\n", 0, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: NOPE: parameter not set\n"
       "S:1: NOPE: parameter not set\n"},
      {"set -u; print \"${#${(P)NOPE}[1]}\"; print on",
       "", 1, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: : parameter not set\n"},
      {"set -u; f() { print -r -- \"$1\" }; f \"${${(P)NOPE}[1]}\"; print on",
       "", 1, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: : parameter not set\n"},
      {"set -u; f() { local n=${${(P)1}[1,3]}; print -r -- \"used <$n>\" }; f; print on",
       "", 0, String,
       ""},
      {"set -u; f() { local n=${${(P)1}[1,3]}; print -r -- \"used <$n>\" }; f; print on",
       "", 1, Input,
       ""},
      {"set -eu; v=\"${${(P)1}[1]}\"; print on",
       "", 1, String | Input,
       ""},
      {"set -u; [[ -z \"${${(P)1}[1]}\" ]] && print passed; print on",
       "", 1, String | Input,
       ""},
      {"set -u; print \"${\"${(P)NOPE}\"[1]}\"; print on",
       "", 1, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: : parameter not set\n"},
      {"set -u; e=; print \"${${(P)e}[1]}\"; print on",
       "", 1, All,
       "S:1: : parameter not set\n"},
      {"set -u; typeset -A h; print \"${${(P)h[zz]}:0:2}\"; print on",
       "", 1, String | Input,
       ""},
      {"set -u; n=NOPE; print \"${(o)${(P)${(P)n}/a/b}[@]}\"; print on",
       "", 1, All,
       "S:1: NOPE: parameter not set\n"
       "S:1: : parameter not set\n"},
      {"v=abc; print \"${${(P)v:x}[1]-d}\" \"${${v:x}[1]-d}\"; print on",
       "d \n"
       "on\n", 0, All,
       "S:1: unrecognized modifier `x'\n"
       "S:1: unrecognized modifier `x'\n"},
      {"v=abc; set -u; print \"${${v:x}[1]}\"; print on",
       "\n"
       "on\n", 0, All,
       "S:1: unrecognized modifier `x'\n"},
      {"v=abc; set -u; print \"${${(P)v:x}[1]}\"; print on",
       "", 1, All,
       "S:1: unrecognized modifier `x'\n"
       "S:1: : parameter not set\n"},
      {"r=NOPE; a=(x); print \"${${(P)${(P)a}-r}[1]}\"; print on",
       "N\n"
       "on\n", 0, All,
       ""},
      {"setopt ksharrays; e=(); r=NOPE; print \"<${${(P)e+r}[0]}>\" \"${${(P)e-r}[0]}\"; "
       "print on",
       "<> N\n"
       "on\n", 0, All,
       ""},
      {"setopt ksharrays; set -u; typeset -A h; print \"${${(Pk)h}:-d}\"; print on",
       "d\n"
       "on\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// A bad index after an inner (P), or in the name it gives, ends the line, but where
// a subscript or an offset after it makes zsh forget it.
TEST(PiecesLeftoversM20kk, BadIndexOfANestedName) {
  const Case cases[] = {
      {"cfg=(a b); ref=cfg; i=; f=${${(P)ref}[$i]}; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; f=\"${${(P)ref}[$i]}\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; print ${${(P)ref}[1+]}; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"cfg=(a b); ref=cfg; i=; print ${${(P)ref}[1,1+]}; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"cfg=(a b); ref=cfg; i=; print \"${${(P)ref}[$i]:-d}\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; print ${#${(P)ref}[$i]}; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; [[ -z ${${(P)ref}[$i]} ]] && print passed; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; f() { local f=\"${${(P)1}[$i]}\"; print in }; f cfg; "
       "print on",
       "", 1, File | Input,
       "f: bad math expression: empty string\n"},
      {"cfg=(a b); ref=cfg; i=; f() { local f=\"${${(P)1}[$i]}\"; print in }; f cfg; "
       "print on",
       "", 0, String,
       ""},
      {"n='a[1+]'; a=(x y); print \"${${(P)n}}\"; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"n='a[1+]'; a=(x y); print \"${${(P)n}[1]}\"; print on",
       "\n"
       "on\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"cfg=(a b); ref=cfg; i=; print \"${${(P)ref}[1+][1]}\" \"${${(P)ref}[1+]:0:1}\"; "
       "print on",
       " \n"
       "on\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: bad math expression: operand expected at end of string\n"},
      {"set -u; i=; cfg=(a b); ref='cfg[K]'; f=${${(P)ref}[$i]:-d}; print on",
       "", 1, All,
       "S:1: K: parameter not set\n"
       "S:1: bad math expression: empty string\n"},
      {"set -u; n=; v=\"${(M)${(P)n}[k]:1:1}\"; print on",
       "", 1, All,
       "S:1: k: parameter not set\n"},
      {"set -u; a=(x y); print \"${a[1+]:1}\"; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"cfg=(a b); ref=cfg; eval 'print \"${${(P)ref}[1+]:?m}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"n='a[1+]'; a=(x y); eval 'print ${${(P)n}?m}'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"x=abc; n=x; eval 'print ${(P)${(P)n}[1,1+]:?m}'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"x=abc; n=x; eval 'print ${${(P)n}[1+]:-m}'; print on $?",
       "on 1\n", 0, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"x=abc; n=x; i=; a=(p q); v=${${${x}[$i]:?m}:1}; print REACHED \"<$v>\"",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"x=abc; n=x; i=; a=(p q); v=\"${${(P)n[$i]:?m}:1}\"; print REACHED",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"x=abc; n=x; i=; a=(p q); v=\"${${$(print a b)[$i]:?m}:1}\"; print REACHED",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"x=abc; n=x; i=; a=(p q); v=\"${${${(f)$(print a b)}[$i]:?no line}:1:3}\"; "
       "print REACHED",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"set -eu; i=; a=(p q); v=\"${${${a}[$i]:?m}:1}\"; print REACHED",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"x=abc; n=x; i=; a=(p q); eval 'print \"${(t)${(P)n}[1+]:?m}\"; print in'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"x=abc; n=x; i=; a=(p q); eval 'print \"${${x}[1+]:?m}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"x=abc; n=x; i=; a=(p q); eval 'print \"${(P)n[1+]:?m}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"set -u; print \"<${$(print a b)[1+][1]}>\"; print on",
       "<>\n"
       "on\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"print \"<${${(P)nosuch:-x}[1+]:?m}>\"; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// `${…:?}` ends the shell after an error in what it guards too; a subscript
// whose parentheses do not pair ends the line whatever follows.
TEST(PiecesLeftoversM20kk, GuardsAfterAnError) {
  const Case cases[] = {
      {"a=(p q); eval 'print \"${${a[1+]}:?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); na=a; eval 'print \"${${${(P)na}[1+]}:?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${${${a[1+]}:t}:?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${${${a[1+]}:?z}:1}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${#${a[1+]}:?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"(( ${${a[1+]}:?z} )); print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"eval 'print ${$(( 1+ )):?z}'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"eval 'print ${\"${a[1+]}\":?z}'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"eval 'print ${${x~}:?z}'; print on",
       "", 1, All,
       "(eval):1: bad substitution\n"},
      {"set -u; eval 'print ${${nosuch}:?z}'; print on",
       "", 1, All,
       "(eval):1: nosuch: parameter not set\n"},
      {"{ eval 'print ${${a[1+]}:?z}' } always { print al }; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"trap 'print bye' EXIT; eval 'print ${${a[1+]}:?z}'; print on",
       "bye\n", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"( print ${${a[1+]}:?z}; print in ); print on $?",
       "on 1\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${${a[1+]}?z}\"'; print on",
       "on\n", 0, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${(P)${a[1+]}?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${${a[1+]}:t:?z}\"'; print on",
       "on\n", 0, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"a=(p q); eval 'print \"${${a[1+]}:-d}\"'; print on",
       "on\n", 0, All,
       "(eval):1: bad math expression: operand expected at end of string\n"},
      {"typeset -A h; h=(k v); eval 'print \"${h[${x~}]:?z}\"'; print on",
       "", 1, All,
       "(eval):1: bad substitution\n"},
      {"a=(p q); print \"<${a[(r]:1}>\"; print on",
       "", 1, All,
       "S:1: invalid subscript\n"},
      {"a=(p q); print \"<${a[(r][1]}>\"; print on",
       "", 1, All,
       "S:1: invalid subscript\n"},
      {"a=(p q); eval 'print \"${${a}[(r]:?z}\"'; print on",
       "on\n", 0, All,
       "(eval):1: invalid subscript\n"},
      {"a=(p q); eval 'print \"${${${a}[(r]}:?z}\"'; print on",
       "", 1, All,
       "(eval):1: invalid subscript\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// An inner (P) takes a missing key or character of a parameter for set.
TEST(PiecesLeftoversM20kk, NamesOfElementsNotThere) {
  const Case cases[] = {
      {"typeset -A h; h=(k v); s=hello; "
       "print \"${${(P)h[(e)none]+s}-d}\"  \"${${(P)h[(w)none]+s}-d}\"",
       "hello hello\n", 0, All,
       ""},
      {"pem=em; em=(); print \"<${${(P)pem[one]+s}#a}>\"; print on",
       "<>\n"
       "on\n", 0, All,
       ""},
      {"typeset -A h; s=S; print \"<${${(P)h[k]+s}-d}>\" \"<${${(P)h[k]+s}#a}>\"; print on",
       "<S> <S>\n"
       "on\n", 0, All,
       ""},
      {"pem=em; em=E; print \"<${${(P)${(P)pem[0]+s}+em}-d}>\"; print on",
       "", 1, All,
       "S:1: bad substitution\n"},
      {"print \"<${${(P)nosuch+s}#a}>\"; print on",
       "", 1, All,
       "S:1: bad substitution\n"},
      {"pem=(em); print \"<${${(P)pem[9]+s}#a}>\"; print on",
       "", 1, All,
       "S:1: bad substitution\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// A bad index zsh forgets was read as 0: the first element or character under
// KSH_ARRAYS and KSH_ZERO_SUBSCRIPT, nothing otherwise.
TEST(PiecesLeftoversM20kk, BadIndexIsPlaceZero) {
  const Case cases[] = {
      {"emulate ksh; hashes=(0123456789 abcdef); i=; print ${hashes[$i]:0:7}/cache; print on",
       "0123456/cache\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"emulate sh; hashes=(0123456789 abcdef); print \"${hashes[$nosuch]:0:7}/cache\"; "
       "print on",
       "0123456/cache\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"emulate ksh; names=(web db); i=; print new > ${names[$i]:0:1}.log; "
       "print -r -- .*log(N) *log(N)",
       ".*log(N) *log(N)\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"hashes=(0123456789 abcdef); i=; "
       "print \"<${hashes[$i]:0:7}>\" \"<${hashes[1+][1]}>\"; print on",
       "<> <>\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: operand expected at end of string\n"},
      {"setopt ksharrays; a=(pqr stu); x=wxyz; i=; "
       "print \"${x[$i]:0:2} ${x[1+][0]} ${a[$i][1]} ${a[$i]:1}\"; print on",
       "w w q qr\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt kshzerosubscript; a=(pqr stu); x=wxyz; i=; "
       "print \"${x[$i]:0:2} ${x[1+][1]} ${a[$i][1]} ${a[$i]:1}\"; print on",
       "w w p qr\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; a=(pqr stu); i=; "
       "print \"<${a[$i,1]:0:1}>\" \"<${a[1,$i]:0:1}>\" \"<${a[$i,1+]:0:1}>\"; print on",
       "<pqr> <> <pqr>\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt kshzerosubscript; a=(pqr stu); i=; "
       "print \"<${a[$i,1]:0:1}>\" \"<${a[1,$i]:0:1}>\" \"<${a[$i,1+]:0:1}>\"; print on",
       "<pqr> <> <pqr>\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; a=(p q r); j=2; i=; "
       "print \"<${a[$i,2][1]}>\" \"<${a[$i,$j][1]}>\"; print on",
       "<> <q>\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; typeset -A h; h=(k vw); i=; "
       "print \"${h[k][$i][0]} ${h[k][$i]:0:1}\"; print on",
       "v v\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; a=(pqr stu); set -- ab cd; i=; "
       "print \"${${a}[$i]:0:1}\" \"${@[$i]:0:1}\" \"${${a[@]}[$i][1]}\"; print on",
       "p a q\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; a=(pq rs); na=a; x=xyz; nx=x; i=; "
       "print \"${(P)na[$i]:0:1}\" \"${(P)nx[$i]:0:1}\" \"${${(P)na}[$i]:0:1}\"; print on",
       "p x p\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"
       "S:1: bad math expression: empty string\n"},
      {"setopt kshzerosubscript; x=xyz; print \"${x[(b:1+:)1][1]}\" \"${x[(w)1+]:0:2}\"; "
       "print on",
       "x xy\n"
       "on\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: bad math expression: operand expected at end of string\n"},
      {"a=(pqr stu); i=; print \"<${(k)a[2,$i]:0:1}>\" \"<${(k)a[$i,1]:0:1}>\" "
       "\"<${(k)a[1,2][1]}>\"; print on",
       "<2> <0> <1>\n"
       "on\n", 0, All,
       "S:1: invalid subscript\n"
       "S:1: bad math expression: empty string\n"
       "S:1: invalid subscript\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// What a bad index of 0 found answers a `:?` after another subscript, and an array
// has no place past its end, nor 0 after one: NO_UNSET ends the line there.
TEST(PiecesLeftoversM20kk, GuardsAfterAPlaceZero) {
  const Case cases[] = {
      {"setopt ksharrays; a=(pqr stu); i=; print \"${a[$i][1]:?m}\"; print on",
       "q\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"setopt ksharrays; a=(pqr stu); i=; print \"${a[$i][7]:?m}\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"
       "S:1: a[$i][7]: m\n"},
      {"a=(pqr stu); i=; print \"${a[$i][1]:?m}\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"
       "S:1: a[$i][1]: m\n"},
      {"emulate ksh; set -u; a=(p q r); (( ${${a[1+]:0:1}:?m} )); print R $?",
       "R 2\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"
       "S:1: p: parameter not set\n"},
      {"emulate ksh; x=xyz; nx=x; i=; f() { print -r -- \"$#\" }; "
       "f ${${(P)nx[$i,$i][1]:?m}[1]}; print on",
       "", 1, String | Input,
       ""},
      {"set -u; a=(pqr stu); i=; print \"${${a[@]}[$i][1]}\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"
       "S:1: : parameter not set\n"},
      {"set -u; a=(pqr stu); i=; print \"<${${a[@]}[$i][0]}>\"; print on",
       "<>\n"
       "on\n", 0, All,
       "S:1: bad math expression: empty string\n"},
      {"set -u; a=(pqr stu); i=; print ${${a[1,$i]:0:1}[1]}; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"
       "S:1: : parameter not set\n"},
      {"set -u; a=(pqr stu); print ${${a[@]}[9]}; print on",
       "", 1, All,
       "S:1: : parameter not set\n"},
      {"a=(pqr stu); em=(); print \"<${${a[@]}[9]-d}>\" \"<${${a}[9]-d}>\" "
       "\"<${${a[@]}[0]-d}>\" \"<${a[@][0]-d}>\" \"<${a[0][0]-d}>\" \"<${em[@][0]-d}>\"",
       "<d> <> <> <> <d> <>\n", 0, All,
       ""},
      {"f() { print -r -- $# }; a=(pqr stu); f \"${a[@][0]}\"; f \"${a[1,2][0]}\"; "
       "f ${a[1,2][0]}",
       "0\n"
       "1\n"
       "0\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// An error in the words of typeset and its like ends a shell with 1 under
// POSIX_BUILTINS, without its EXIT trap.
TEST(PiecesLeftoversM20kk, TypesetErrorsAreFatal) {
  const Case cases[] = {
      {"emulate sh; trap 'print T' EXIT; export w=$((1/0)); print on",
       "", 1, All,
       "S:1: division by zero\n"},
      {"emulate sh; f() { local w=$((1/0)); print in; }; f; print on",
       "", 1, All,
       "f: division by zero\n"},
      {"emulate ksh; na=a; a=(pqr); typeset w=${${(P)na}[1+]:?m}; print on",
       "", 1, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"emulate sh; x=$(typeset w=$((1/0)); print in); print \"on $? <$x>\"",
       "on 1 <>\n", 0, All,
       "S:1: division by zero\n"},
      {"emulate sh; typeset w=$((1/0)) & wait $!; print on $?",
       "on 0\n", 0, All,
       "S:1: division by zero\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// `${x:?m}` in the words of typeset and its like ends the shell as exit does, so with
// its traps, under POSIX_BUILTINS too; another error there does not.
TEST(PiecesLeftoversM20kk, AGuardInTypesetsWordsRunsTheTraps) {
  const Case cases[] = {
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "export DIR=${DIR:?must be set}; echo no",
       "cleanup\n", 1, All,
       "S:2: DIR: must be set\n"},
      {"emulate sh; zshexit() { echo hook; }\n"
       "readonly DIR=\"${1:?usage: x dir}\"; echo no",
       "hook\n", 1, All,
       "S:2: 1: usage: x dir\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "f() { local d=${1:?no dir}; echo no; }; f; echo no",
       "cleanup\n", 1, All,
       "f: 1: no dir\n"},
      {"emulate ksh; trap 'echo cleanup' EXIT\n"
       "f() { trap 'echo ftrap' EXIT; typeset d=${1:?no dir}; echo no; }; f; echo no",
       "ftrap\n", 1, All,
       "f: 1: no dir\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "eval 'export w=${u:?m}'; echo no",
       "cleanup\n", 1, All,
       "S:2: u: m\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "x=${u:?m} export w; echo no",
       "cleanup\n", 1, All,
       "S:2: u: m\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "export w >${u:?m}; echo no",
       "cleanup\n", 1, All,
       "S:2: u: m\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "(trap 'echo sub' EXIT; export w=${u:?m}; echo no); echo on $?",
       "on 1\n"
       "cleanup\n", 0, All,
       "S:2: u: m\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "x=$(trap 'echo sub' EXIT; export w=${u:?m}; echo no); echo on $? $x",
       "on 1\n"
       "cleanup\n", 0, All,
       "S:2: u: m\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "export w=$((1/0)); echo no",
       "", 1, All,
       "S:2: division by zero\n"},
      {"emulate sh; trap 'echo cleanup' EXIT\n"
       "set -u; export w=$unset; echo no",
       "", 1, All,
       "S:2: unset: parameter not set\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// An offset of $@, $* and $argv counts $0, but not after a second subscript nor from the
// end.
TEST(PiecesLeftoversM20kk, OffsetsOfPositionalParameters) {
  const Case cases[] = {
      {"set -- ab cd ef; print -r -- ${argv:1} . ${argv:2:1} . \"${argv[@]:1}\" . ${@:1} . "
       "${#argv:1}",
       "ab cd ef . cd . ab cd ef . ab cd ef . 3\n", 0, All,
       ""},
      {"set -- ab cd ef; print -r -- ${@[1,1][@]:0:1} . ${@[2,3][@]:1} . ${*[@][1,2]:0:1} . "
       "${@[2,-1]:1:1}",
       "ab . ef . ab . cd\n", 0, All,
       ""},
      {"set -- ab cd; print -r -- ${@: -1} . ${@: -9:1} . ${argv: -2:1} . ${@:1:-1}; "
       "set --; print \"<${@: -1}>\" \"<${argv:1}>\"",
       "cd . ab . ab . ab\n"
       "<> <>\n", 0, All,
       ""},
      {"set -- ab cd ef; n=argv; print -r -- ${(P)n:1} . ${(P)n:2:1}; f() { local argv; "
       "argv=(x y z); print ${argv:1} }; f",
       "ab cd ef . cd\n"
       "x y z\n", 0, All,
       ""},
      {"set -- ab cd ef; i=; print -r -- x${${*[1,(w)$i][@]:0:1}:?no}y; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"
       "S:1: : no\n"},
      {"set -- ab cd ef; [[ ${argv[1,1+]:0:1} == $0 ]]; print $?",
       "0\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"f() { print -r -- \"${argv[2,-1]:1:-1}\" }; f a",
       "", 1, All,
       "f: substring expression: -1 < 0\n"},
      {"f() { print -r -- ${@:0:-3} }; f a",
       "", 1, All,
       "f: substring expression: -1 < 0\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// A subscript after a bad index of a (P) name still lets `:?` end the shell; (k) takes a
// character that is not there for unset, as zsh does.
TEST(PiecesLeftoversM20kk, IndirectNamesAndKeysAfterABadIndex) {
  const Case cases[] = {
      {"setopt ksharrays; a=(p q r); na=a; eval 'print -r -- \"<${(P)na[1+][1]:?m}>\"'; "
       "print on",
       "", 1, String | Input,
       ""},
      {"a=(p q r); na=a; eval 'print -r -- \"<${(P)\"${na}\"[1+][1]:?m}>\"'; print on",
       "", 1, String | Input,
       ""},
      {"a=(p q r); na=a; print -r -- \"<${(P)${na}[1+][1]-d}>\"; print on",
       "<d>\n"
       "on\n", 0, All,
       "S:1: bad math expression: operand expected at end of string\n"},
      {"x=abc; print -r -- \"<${(k)x[0]-d}>\" \"<${(kv)x[0]-d}>\" \"<${(k)x[0,0]-d}>\" "
       "\"<${(k)x[2]-d}>\"",
       "<d> <d> <d> <b>\n", 0, All,
       ""},
      {"a=(p q); print -r -- \"<${(k)a[0]-d}>\" \"<${(kv)a[0]-d}>\"",
       "<0> <d>\n", 0, All,
       ""},
      {"set -u; x=abc; i=; print -r -- \"<${(k)x[$i]:1}>\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"set -u; x=abc; print -r -- \"<${(k)x[nosuch]:1}>\"; print on",
       "", 1, All,
       "S:1: nosuch: parameter not set\n"},
      {"set -- ab; print \"<${1[0]-d}>\" \"<${(k)1[0]-d}>\" \"<${2[0]-d}>\" "
       "\"<${1[0,0]-d}>\" \"<${1[0]+s}>\" \"<${0[0]-d}>\"",
       "<> <> <d> <> <s> <d>\n", 0, All,
       ""},
      {"set -u; set -- \"\"; p=1; i=; print \"<${${(P)p}[0]}>\" \"<${1[$i]}>\"; print on",
       "", 1, All,
       "S:1: bad math expression: empty string\n"},
      {"print -rl -- \"${@[(e)k][0]/#%*/z}\" . \"${@[(e)k][0]}\" . \"${argv[1][0]}\" .",
       "z\n"
       ".\n"
       "\n"
       ".\n"
       "\n"
       ".\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// `2=(…)`, `[k]=…`, and what stays a glob.
TEST(PiecesLeftoversM20kk, PositionalArraysAndEmptyNames) {
  const Case cases[] = {
      {"2=(a b); print -r -- $1,$2,$3",
       ",a,b\n", 0, All,
       ""},
      {"[a]=foo\n"
       "print $?",
       "", 1, All,
       "S:1: not an identifier: [a]\n"},
      {"set -- x y z; 2=(a b); print -r -- $#,$1,$2,$3,$4; 2=(); print -r -- $#,$1,$2,$3; "
       "2+=(p q); print -r -- $#,\"$@\"",
       "4,x,a,b,z\n"
       "3,x,b,z\n"
       "5,x b p q z\n", 0, All,
       ""},
      {"set -- x y z; 5=(a b); print -r -- $# \"<${^@}>\"; f() { 02=(p q); "
       "print -r -- $# \"$@\" }; f 1 2 3",
       "6 <x> <y> <z> <> <a> <b>\n"
       "4 1 p q 3\n", 0, All,
       ""},
      {"set -- x y z; 2=([1]=a [2]=b); print -r -- $# \"$@\"; set -A 3 m n; "
       "print -r -- $# \"$@\"",
       "4 x a b z\n"
       "5 x a m n z\n", 0, All,
       ""},
      {"set -- a b c; 0=(a b); print no",
       "", 1, All,
       "S:1: 0: attempt to assign array value to non-array\n"},
      {"[a]= foo\n"
       "print $?",
       "1\n", 0, All,
       "S:1: not an identifier: [a]\n"},
      {"x=1 [$x]+=foo\n"
       "print $?",
       "", 1, All,
       "S:1: not an identifier: [$x]\n"},
      {"[a]=(foo)\n"
       "print $?",
       "", 1, All,
       "S:1: not an identifier: [a]\n"},
      {"setopt nonomatch; [a]=foo\n"
       "print $?",
       "", 1, All,
       "S:1: not an identifier: [a]\n"},
      {"[a][b]=foo\n"
       "print $?",
       "", 1, All,
       "S:1: no matches found: [a][b]=foo\n"},
      {"setopt nonomatch; [a]b=foo; print $?",
       "127\n", 0, All,
       "S:1: command not found: [a]b=foo\n"},
      {"typeset [a]=foo; print $?",
       "", 1, All,
       "S:1: not an identifier: [a]\n"},
  };
  for (const Case& c : cases) expect_case(c);
}

// autoload -m: the functions there are, changed as the flags say or printed.
TEST(PiecesLeftoversM20kk, AutoloadPatterns) {
  const Case cases[] = {
      {"autoload -m 'x)'; print $?",
       "1\n", 0, All,
       "S:autoload:1: bad pattern : x)\n"},
      {"f() { print a; }; fg() { print b; }; autoload h1 h2; autoload -m 'f*'; print $?",
       "f () {\n"
       "\tprint a\n"
       "}\n"
       "fg () {\n"
       "\tprint b\n"
       "}\n"
       "0\n", 0, All,
       ""},
      {"f() { print a; }; autoload h1 h2; autoload -m 'h*'; print $?; functions h1",
       "h1 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -X\n"
       "}\n"
       "h2 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -X\n"
       "}\n"
       "0\n"
       "h1 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -X\n"
       "}\n", 0, All,
       ""},
      {"f() { print a; }; autoload h1 h2; autoload -Um 'h*'; print $?; functions h1 h2",
       "0\n"
       "h1 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -XU\n"
       "}\n"
       "h2 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -XU\n"
       "}\n", 0, All,
       ""},
      {"f() { print a; }; autoload h1 h2; autoload -tm 'h*' f; print $?; functions h1 h2 f",
       "0\n"
       "h1 () {\n"
       "\t# undefined\n"
       "\t# traced\n"
       "\tbuiltin autoload -Xt\n"
       "}\n"
       "h2 () {\n"
       "\t# undefined\n"
       "\t# traced\n"
       "\tbuiltin autoload -Xt\n"
       "}\n"
       "f () {\n"
       "\t# traced\n"
       "\tprint a\n"
       "}\n", 0, All,
       ""},
      {"f() { print a; }; autoload -m 'zz*'; print $?; functions zz\\*",
       "0\n", 1, All,
       ""},
      {"f() { print a; }; functions -um 'f*'; print $?",
       "f () {\n"
       "\tprint a\n"
       "}\n"
       "0\n", 0, All,
       ""},
      {"autoload h1; autoload -m; print $?",
       "h1 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -X\n"
       "}\n"
       "0\n", 0, All,
       ""},
      {"autoload h1; autoload -mz 'h*' 'x)' 'h1'; print $?; functions h1",
       "1\n"
       "h1 () {\n"
       "\t# undefined\n"
       "\tbuiltin autoload -Xz\n"
       "}\n", 0, All,
       "S:autoload:1: bad pattern : x)\n"},
      {"typeset -fm 'x)'; print $?",
       "1\n", 0, All,
       "S:typeset:1: bad pattern : x)\n"},
      {"foo() { print 1 }; autoload -tm foo; autoload +tm foo; functions foo",
       "foo () {\n"
       "\tprint 1\n"
       "}\n", 0, All,
       ""},
      {"foo() { print 1 }; autoload +m 'f*'; print $?; functions +m 'f*'",
       "foo () {\n"
       "\tprint 1\n"
       "}\n"
       "0\n"
       "foo () {\n"
       "\tprint 1\n"
       "}\n", 0, All,
       ""},
      {"foo() { print 1 }; typeset -fm 'q*'; print $?; functions -m 'q*'; print $?; "
       "functions -tm 'q*'; print $?",
       "0\n"
       "0\n"
       "0\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

// The slot of a timed command and the pipeline in its place.
TEST(PiecesLeftoversM20kk, JobsOfTimedCommands) {
  const Case cases[] = {
      {"time { sleep 0.1 & jobs; wait } 2>/dev/null & wait 2>/dev/null",
       "[2]    running    sleep 0.1\n", 0, All,
       ""},
      {"emulate ksh; time [k]=v; print $?",
       "0\n", 0, All,
       ""},
      {"time [k]+=(a)\n"
       "print on",
       "", 1, All,
       "S:1: not an identifier: [k]\n"},
      {"print 1\n"
       "\n"
       "f() { time [k]=v; print in $?; }; f",
       "1\n"
       "in 0\n", 0, All,
       ""},
      {"{ time { sleep 0.1 & jobs; wait } 2>/dev/null; } &\n"
       "wait",
       "[3]    running    sleep 0.1\n", 0, All,
       ""},
      {"( time { sleep 0.1 & jobs; wait } 2>/dev/null )",
       "[3]    running    sleep 0.1\n", 0, File | Input,
       ""},
      {"( time { sleep 0.1 & jobs; wait } 2>/dev/null )",
       "[3]  + running    sleep 0.1\n", 0, String,
       ""},
      {"time if true; then sleep 0.1 & jobs; wait; fi 2>/dev/null &\n"
       "wait",
       "[3]    running    sleep 0.1\n", 0, All,
       ""},
      {"{ sleep 0.1 & jobs; wait } &\n"
       "wait",
       "[2]    running    sleep 0.1\n", 0, All,
       ""},
  };
  for (const Case& c : cases) expect_case(c);
}

#endif  // JFSH_BINARY

}  // namespace
}  // namespace jfsh
