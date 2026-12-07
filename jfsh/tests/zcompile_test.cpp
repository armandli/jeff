// M10z: zcompile and .zwc files, checked against zsh 5.9: option errors,
// the -t listing, digests of files and of the shell's functions, and the
// files read back by autoload (along $fpath and with -w) and by `.`.  jfsh
// writes its own wordcode, under its own version string, so the listing
// and messages name zwc_version() where zsh's name "zsh-5.9"; zsh's files
// are refused as zsh refuses another version's.  Also: files cut short,
// overwritten or made of random bytes are refused, never run.

#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <jfsh/exec/zwc.h>
#include <jfsh/parser/parser.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;
namespace sf = s::filesystem;

constexpr auto RW = sf::perms::owner_read | sf::perms::owner_write;

// Sets a file's modification time (seconds since the epoch).
void set_mtime(const sf::path& p, time_t t) {
  struct timeval tv[2] = {{t, 0}, {t, 0}};
  ASSERT_EQ(::utimes(p.c_str(), tv), 0) << p;
}

str read_bytes(const sf::path& p) {
  s::ifstream in{p, s::ios::binary};
  return {s::istreambuf_iterator<char>(in), s::istreambuf_iterator<char>()};
}

void write_bytes(const sf::path& p, strv bytes) {
  sf::remove(p);
  s::ofstream out{p, s::ios::binary};
  out.write(bytes.data(), static_cast<s::streamsize>(bytes.size()));
}

// `cd dir`, then `cmds`, in a subshell (the fixture keeps the directory).
str in_dir(const TempDir& d, strv cmds) {
  return "( cd " + d.path.string() + " && { " + str(cmds) + "\n} )";
}

constexpr s::int64_t T2020 = 1577836800;   // 2020-01-01
constexpr s::int64_t T2021 = 1609459200;
constexpr s::int64_t T2022 = 1640995200;

// SerializedFormIsStable's program, as this build writes it.
constexpr s::size_t   GOLDEN_SIZE = 396;
constexpr s::uint32_t GOLDEN_HASH = 30508548u;

TEST(Zcompile, OptionErrors) {
  Shell sh;
  auto r = sh.run("zcompile; echo $?; zcompile -t; echo $?; zcompile -kz a; echo $?; "
                  "zcompile -RM a; echo $?; zcompile -cU x; echo $?; zcompile -ck x; echo $?; "
                  "zcompile -cz x; echo $?; zcompile -m x; echo $?; zcompile -q a; echo $?; "
                  "zcompile -U; echo $?");
  EXPECT_EQ(r.out, "1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:zcompile:1: too few arguments\n"
                   "jfsh:zcompile:1: too few arguments\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: illegal combination of options\n"
                   "jfsh:zcompile:1: bad option: -q\n"
                   "jfsh:zcompile:1: too few arguments\n");
}

TEST(Zcompile, ListingAndNames) {
  TempDir d;
  d.file("a", "echo hi from a\n", RW);
  d.file("b", "b() { echo in b; }\n", RW);
  sf::create_directory(d.path / "sub");
  d.file("sub/x", "echo x\n", RW);
  str v = zwc_version();
  Shell sh;
  // `zcompile file` writes file.zwc, read-only; -t lists it, or with
  // names says whether they're all in it (by their last component).
  auto r = sh.run(in_dir(d, "zcompile a; echo $?; ls -l a.zwc | cut -c1-10; zcompile -t a; "
                            "echo $?; zcompile -t a.zwc a; echo $?; zcompile -t a.zwc b; echo $?; "
                            "zcompile all.zwc a b; zcompile -t all; zcompile -t all a b; echo $?; "
                            "zcompile -t all a nope; echo $?; "
                            "zcompile sub/x; zcompile -t sub/x; zcompile -t sub/x x; echo $?; "
                            "zcompile -t sub/x sub/x; echo $?"));
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.out, "0\n-r--r--r--\nzwc file (read) for " + v + "\na\n0\n0\n1\n"
                   "zwc file (read) for " + v + "\na\nb\n0\n1\n"
                   "zwc file (read) for " + v + "\nsub/x\n0\n1\n");
  // -k and -z among the files change the style of the ones after; -M
  // and -R record mapping (a file of 4096 bytes or more is mapped by
  // default); a .zwc file named alone is compiled to name.zwc.zwc.
  r = sh.run(in_dir(d, "zcompile out.zwc a -k b -z a; zcompile -t out; "
                       "zcompile -M m a; zcompile -t m; zcompile -R r a; zcompile -t r; "
                       "rm -f a.zwc; cp a a.zwc; zcompile a.zwc; echo $?; ls a.zwc*; "
                       "zcompile -t a.zwc.zwc"));
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.out, "zwc file (read) for " + v + "\na\nb\na\n"
                   "zwc file (mapped) for " + v + "\na\n"
                   "zwc file (read) for " + v + "\na\n"
                   "0\na.zwc\na.zwc.zwc\n"
                   "zwc file (read) for " + v + "\na.zwc\n");
  str big = "echo " + str(5000, 'x') + "\n";
  d.file("big", big, RW);
  r = sh.run(in_dir(d, "zcompile big; zcompile -t big; zcompile -R big; zcompile -t big"));
  EXPECT_EQ(r.out, "zwc file (mapped) for " + v + "\nbig\nzwc file (read) for " + v + "\nbig\n");
}

TEST(Zcompile, WriteErrors) {
  TempDir d;
  d.file("a", "echo a\n", RW);
  sf::create_directory(d.path / "d");
  Shell sh;
  // What can't be read leaves no .zwc file (zsh unlinks it).
  auto r = sh.run(in_dir(d, "zcompile nonexist; echo $?; ls nonexist.zwc 2>/dev/null; "
                            "zcompile d; echo $?; zcompile out a nonexist; echo $?; "
                            "ls out.zwc 2>/dev/null; zcompile /nonexistdir/x a; echo $?; "
                            "zcompile -t nonexist; echo $?"));
  EXPECT_EQ(r.out, "1\n1\n1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:zcompile:1: can't open file: nonexist\n"
                   "jfsh:zcompile:1: can't open file: d\n"
                   "jfsh:zcompile:1: can't open file: nonexist\n"
                   "jfsh:zcompile:1: can't write zwc file: /nonexistdir/x.zwc\n"
                   "jfsh:zcompile:1: can't open zwc file: nonexist.zwc\n");
  // A file with a parse error: the error, at the file's line, then
  // zsh's "can't read file".
  for (strv text : {"}\n", "if true\n", "fi\n", "f() {\n", "echo \"unterminated\n"}) {
    d.file("perr", text, RW);
    r = sh.run(in_dir(d, "zcompile perr; echo $?; ls perr.zwc 2>/dev/null"));
    EXPECT_EQ(r.out, "1\n") << text;
    EXPECT_TRUE(r.err.ends_with("jfsh:zcompile:1: can't read file: perr\n")) << r.err;
  }
  d.file("perr", "echo ok\n}\n", RW);
  r = sh.run(in_dir(d, "zcompile perr"));
  EXPECT_EQ(r.err, "jfsh:2: parse error near `}'\njfsh:zcompile:1: can't read file: perr\n");
}

TEST(Zcompile, SourceReadsTheCompiledFile) {
  TempDir d;
  d.file("s1", "echo line $LINENO\n"
               "x() { echo in x $LINENO; }\n"
               "x\n"
               "print -r -- $ZSH_EVAL_CONTEXT\n"
               "alias zz='echo aliased'\n"
               "zz\n", RW);
  Shell sh;
  // Aliases were expanded when it was compiled; it runs as a whole (the
  // alias it defines comes too late), in eval context "filecode".
  auto r = sh.run(in_dir(d, "alias zz='echo pre-alias'; zcompile s1; rm s1; . ./s1; echo rc=$?"));
  EXPECT_EQ(r.out, "line 1\nin x 0\ntoplevel:filecode\npre-alias\nrc=0\n");
  EXPECT_EQ(r.err, "");
  // The newer of the file and its .zwc (the same second counts as newer).
  d.file("s1", "echo old\n", RW);
  r = sh.run(in_dir(d, "zcompile s1"));
  d.file("s1", "echo new\n", RW);
  set_mtime(d.path / "s1", T2021);
  set_mtime(d.path / "s1.zwc", T2020);
  r = sh.run(in_dir(d, ". ./s1"));
  EXPECT_EQ(r.out, "new\n");
  set_mtime(d.path / "s1.zwc", T2022);
  r = sh.run(in_dir(d, ". ./s1; source s1; PATH=.:$PATH; . s1"));
  EXPECT_EQ(r.out, "old\nold\nold\n");
  set_mtime(d.path / "s1", T2022);
  EXPECT_EQ(sh.run(in_dir(d, ". ./s1")).out, "old\n");
  // A path with a slash may name just the .zwc file; looking along $PATH
  // or in the current directory needs the file itself, as in zsh.
  d.file("t", "echo compiled $*; return 3; echo no\n", RW);
  r = sh.run(in_dir(d, "zcompile t; rm t; . ./t a b; echo $?; source ./t; . t; echo $?; "
                       "source t; echo $?"));
  EXPECT_EQ(r.out, "compiled a b\n3\ncompiled\n127\n127\n");
  EXPECT_EQ(r.err, "jfsh:.:1: no such file or directory: t\n"
                   "jfsh:source:1: no such file or directory: t\n");
  // A .zwc file sourced by name is read as text (its name isn't in it).
  r = sh.run(in_dir(d, "source ./t.zwc >/dev/null 2>&1; echo $?"));
  EXPECT_NE(r.out, "0\n");
}

TEST(Zcompile, FpathDigests) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/f1", "echo f1 body\n", RW);
  d.file("fn/f2", "f2() { echo f2 def; }\n", RW);
  d.file("fn/f3", "f3() { echo f3 inner; }\necho f3 outer\n", RW);
  Shell sh;
  auto r = sh.run(in_dir(d, "zcompile fn.zwc fn/f1 fn/f2 fn/f3"));
  ASSERT_EQ(r.err, "");
  d.file("fn/f1", "echo f1 NEW\n", RW);
  for (auto f : {"fn/f1", "fn/f2", "fn/f3"}) set_mtime(d.path / f, T2020);
  set_mtime(d.path / "fn.zwc", T2021);
  str fp = "fpath=(" + (d.path / "fn").string() + "); ";
  // The digest dir.zwc has them, when it is as new as their files.
  r = sh.run("(" + fp + "autoload f1 f2 f3; f1; f2; f3; f3; functions f1 f2 f3)");
  EXPECT_EQ(r.out, "f1 body\nf2 def\nf3 outer\nf3 inner\n"
                   "f1 () {\n\techo f1 body\n}\nf2 () {\n\techo f2 def\n}\n"
                   "f3 () {\n\techo f3 inner\n}\n");
  EXPECT_EQ(r.err, "");
  // A newer file is read instead, for that function only.
  set_mtime(d.path / "fn/f1", T2022);
  r = sh.run("(" + fp + "autoload f1 f2 f3; f1; f2; f3)");
  EXPECT_EQ(r.out, "f1 NEW\nf2 def\nf3 outer\n");
  // An element of $fpath may be a .zwc file.
  r = sh.run("(fpath=(" + (d.path / "fn.zwc").string() + "); autoload f1 f2 f4; f1; f2; f4)");
  EXPECT_EQ(r.out, "f1 body\nf2 def\n");
  EXPECT_EQ(r.err, "jfsh:1: f4: function definition file not found\n");
}

// Redirections before a compound command, and before a named function's
// definition (whose they are), compile and read back (M19a).
TEST(Zcompile, RedirectionsBeforeACompoundCommand) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/f", ">o { echo braced; }\n2>/dev/null if true; then echo iffed; fi\n"
                 ">o2 function g { echo gee; }\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile fn.zwc fn/f")).err, "");
  sf::remove(d.path / "fn/f");
  auto r = sh.run(in_dir(d, "(fpath=($PWD/fn.zwc); autoload f; f; cat o; g; cat o2; "
                            "functions f g)"));
  EXPECT_EQ(r.out, "iffed\nbraced\ngee\n"
                   "f () {\n\t{\n\t\techo braced\n\t} > o\n\tif true\n\tthen\n"
                   "\t\techo iffed\n\tfi 2> /dev/null\n\tg () {\n\t\techo gee\n\t} > o2\n}\n"
                   "g () {\n\techo gee\n} > o2\n");
  EXPECT_EQ(r.err, "");
}

TEST(Zcompile, FpathFunctionFiles) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/g", "echo g compiled\n", RW);
  d.file("fn/h", "echo h src\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile fn/g")).err, "");
  d.file("fn/g", "echo g src\n", RW);
  set_mtime(d.path / "fn/g", T2020);
  set_mtime(d.path / "fn/g.zwc", T2021);
  str fp = "fpath=(" + (d.path / "fn").string() + "); ";
  // dir/name.zwc when it is as new as dir/name, or there is no dir/name.
  auto r = sh.run("(" + fp + "autoload g h; g; h)");
  EXPECT_EQ(r.out, "g compiled\nh src\n");
  set_mtime(d.path / "fn/g", T2022);
  EXPECT_EQ(sh.run("(" + fp + "autoload g; g)").out, "g src\n");
  sf::remove(d.path / "fn/g");
  EXPECT_EQ(sh.run("(" + fp + "autoload g; g)").out, "g compiled\n");
  // `autoload /dir/name` looks in dir.zwc and dir/name.zwc too.
  EXPECT_EQ(sh.run("(fpath=(); autoload " + (d.path / "fn/g").string() + "; g)").out,
            "g compiled\n");
}

TEST(Zcompile, AutoloadStyles) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/k", "k() { echo k inner $*; }\necho k outer $*\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile -k kk.zwc fn/k; zcompile -z zz.zwc fn/k; "
                             "zcompile nn.zwc fn/k")).err, "");
  auto run = [&](strv zwc, strv pre) {
    return sh.run("(" + str(pre) + "fpath=(" + (d.path / zwc).string()
                  + "); autoload k; k 1; k 2)").out;
  };
  str ksh = "k outer 1\nk inner 1\nk inner 2\n";
  str zsh = "k outer 1\nk inner 2\n";
  // -k and -z come before KSH_AUTOLOAD and autoload's -k / -z; a file
  // compiled with neither goes by them.
  EXPECT_EQ(run("kk.zwc", ""), ksh);
  EXPECT_EQ(run("zz.zwc", ""), zsh);
  EXPECT_EQ(run("nn.zwc", ""), zsh);
  EXPECT_EQ(run("nn.zwc", "setopt kshautoload; "), ksh);
  EXPECT_EQ(run("zz.zwc", "setopt kshautoload; "), zsh);
  EXPECT_EQ(sh.run("(fpath=(" + (d.path / "kk.zwc").string() + "); autoload -z k; k 1; k 2)").out,
            ksh);
  EXPECT_EQ(sh.run("(fpath=(" + (d.path / "nn.zwc").string() + "); autoload -k k; k 1; k 2)").out,
            ksh);
}

TEST(Zcompile, TheShellsFunctions) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/f1", "echo f1 body\n", RW);
  d.file("fn/f3", "f3() { echo f3 inner; }\necho f3 outer\n", RW);
  str fp = "fpath=(" + (d.path / "fn").string() + "); ";
  Shell sh;
  auto r = sh.run(in_dir(d, "zcompile -c out; echo $?; ls out.zwc 2>/dev/null; "
                            "a(){echo a}; b(){echo b}; zcompile -c out; echo $?; zcompile -t out; "
                            "zcompile -c out a nope; echo $?; ls out.zwc 2>/dev/null; "
                            + fp + "autoload f1 f3; zcompile -c out f1; echo $?; "
                            "zcompile -a out f1 a; echo $?; "
                            "zcompile -cm out3 '['; echo $?; "
                            "autoload zz; zcompile -a out zz; echo $?; "
                            "zcompile -c out 'f*'; echo $?; "
                            "setopt kshautoload; zcompile -ca out a; unsetopt kshautoload"));
  str v = zwc_version();
  EXPECT_EQ(r.out, "1\n0\nzwc file (read) for " + v + "\na\nb\n1\n1\n1\n1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:zcompile:1: no functions\n"
                   "jfsh:zcompile:1: unknown function: nope\n"
                   "jfsh:zcompile:1: function is not loaded: f1\n"
                   "jfsh:zcompile:1: function is already loaded: a\n"
                   "jfsh:zcompile:1: bad pattern: [\n"
                   "jfsh:zcompile:1: can't load function: zz\n"
                   "jfsh:zcompile:1: unknown function: f*\n"
                   "jfsh:zcompile:1: functions will use zsh style autoloading\n");
  // -ca takes both; -m patterns, each function once.  Read back, an
  // autoloaded one is its file, which defines it when it runs.
  r = sh.run(in_dir(d, fp + "autoload f1 f3; a(){echo a}; zcompile -ca out f3 a f1; echo $?; "
                    "zcompile -t out; zcompile -cam out4 'f*' f3 a; zcompile -t out4; "
                    "unfunction a f1 f3; fpath=($PWD/out.zwc); autoload f1 f3 a; f1; f3; a; f3; "
                    "functions f3"));
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.out, "0\nzwc file (read) for " + v + "\nf3\na\nf1\n"
                   "zwc file (read) for " + v + "\nf1\nf3\na\n"
                   "f1 body\nf3 outer\na\nf3 inner\nf3 () {\n\techo f3 inner\n}\n");
  // A ksh-style autoload loaded but not yet run is stored in ksh style.
  r = sh.run(in_dir(d, "setopt kshautoload; " + fp + "autoload +X f3; zcompile -c out3 f3; "
                       "fpath=($PWD/out3.zwc); unfunction f3; unsetopt kshautoload; autoload f3; "
                       "f3; f3"));
  EXPECT_EQ(r.out, "f3 outer\nf3 inner\nf3 inner\n");
  EXPECT_EQ(r.err, "jfsh:zcompile:1: functions will use zsh style autoloading\n");
  // A function's $LINENO counts from its definition, as before.
  r = sh.run(in_dir(d, "f() { echo L$LINENO\necho L$LINENO; }\n"
                       "f; zcompile -c o f; unfunction f; fpath=($PWD/o.zwc); autoload f; f; "
                       "functions f"));
  EXPECT_EQ(r.out, "L0\nL1\nL0\nL1\nf () {\n\techo L$LINENO\n\techo L$LINENO\n}\n");
}

TEST(Zcompile, AliasesAndU) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/al", "greet one\ngreet two\n", RW);
  Shell sh;
  auto r = sh.run(in_dir(d, "alias greet='echo aliased-greet'\n"
                            "zcompile aa.zwc fn/al; zcompile -U uu.zwc fn/al\n"
                            "unalias greet\n"
                            "greet() { echo function-greet $* }\n"
                            "fpath=($PWD/aa.zwc); autoload al; al; unfunction al\n"
                            "fpath=($PWD/uu.zwc); autoload al; al; unfunction al\n"
                            "alias greet='echo aliased-later'\n"
                            "fpath=($PWD/uu.zwc); autoload al; al"));
  EXPECT_EQ(r.out, "aliased-greet one\naliased-greet two\n"
                   "function-greet one\nfunction-greet two\n"
                   "function-greet one\nfunction-greet two\n");
}

// Every kind of construct runs the same compiled as from its source, and
// prints the same (as checked against zsh, but for `select`'s layout).
TEST(Zcompile, RoundTripOfEveryConstruct) {
  TempDir d;
  sf::create_directory(d.path / "src");
  sf::create_directory(d.path / "bin");
  str body =
      "local i x=3\n"
      "for i in a b c; do echo for $i; done\n"
      "for (( i = 0; i < 2; i++ )) echo cfor $i\n"
      "while (( x-- > 1 )); do echo while $x; done\n"
      "until (( x >= 2 )); do (( x++ )); echo until $x; done\n"
      "repeat 2 echo rep\n"
      "case $1 in\n"
      "  (a|b) echo case ab ;&\n"
      "  (c) echo case fall ;;\n"
      "  (*) echo case star ;|\n"
      "  (*) echo case testnext ;;\n"
      "esac\n"
      "if [[ $1 == a* && -n $1 ]]; then echo cond yes; elif [[ $1 = q ]]; then echo elif;"
      " else echo cond no; fi\n"
      "[[ ! -d $1 || $1 =~ ^x ]] && echo cond2\n"
      "(( x = 6 * 7 )); echo arith $x\n"
      "cat <<EOT\nheredoc $x\nEOT\n"
      "cat <<'EOT'\nliteral $x\nEOT\n"
      "cat <<-EOT\n\tstripped $x\n\tEOT\n"
      "cat <<< \"herestring $x\"\n"
      "echo redir > $TMPF; cat < $TMPF; echo app >> $TMPF; cat $TMPF; exec {fd}<$TMPF;"
      " read -u $fd line; echo fd $line; exec {fd}<&-\n"
      "{ echo try; false } always { echo always }\n"
      "inner() { echo nested $1 }\n"
      "inner deep\n"
      "() { echo anon $* } p q\n"
      "( echo subshell $x )\n"
      "{ echo cursh } 2>&1\n"
      "echo a | tr a b; echo e 2>&1 | cat\n"
      "true && echo and || echo or\n"
      "! false && echo negated\n"
      "arr=(one two three); echo ${#arr} ${arr[2]} ${(j:,:)arr}; arr+=(four); echo $arr[-1]\n"
      "typeset -A h; h=(k v); echo $h[k]; integer n=5; readonly r=1; export E=e; echo $n $r $E\n"
      "echo $(echo cmdsubst) `echo bq` $((1+2))\n"
      "cat <(echo procsub)\n"
      "echo {1..3} ~/x\n"
      "x=foo; echo ${x:u} ${x/o/0}\n"
      "print -r -- \"quoted 'str' \\\"dq\\\" $x\" $'esc\\tx'\n"
      "time true\n"
      "f2() { echo f2 } >&2\n"
      "f2 2>&1\n"
      "echo done $LINENO\n";
  d.file("src/big", body, RW);
  d.file("bin/big", body, RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile bin/big; rm bin/big")).err, "");
  auto run = [&](strv dir, strv arg) {
    return sh.run("(TMPF=" + (d.path / "tmpf").string() + " HOME=/h; fpath=("
                  + (d.path / dir).string() + "); autoload big; big " + str(arg)
                  + " 2>&1; functions big inner)");
  };
  for (strv arg : {"a", "c", "z"}) {
    auto src = run("src", arg);
    auto bin = run("bin", arg);
    EXPECT_EQ(bin.out, src.out) << arg;
    EXPECT_EQ(bin.err, src.err) << arg;
    EXPECT_NE(src.out.find("heredoc 42"), str::npos) << src.out;
  }
  // The same through `.`.
  str env = "TMPF=" + (d.path / "tmpf").string() + " HOME=/h; ";
  auto a = sh.run("(" + env + ". " + (d.path / "src/big").string() + " a 2>&1)");
  sf::copy_file(d.path / "src/big", d.path / "s");
  ASSERT_EQ(sh.run(in_dir(d, "zcompile s; rm s")).err, "");
  auto b = sh.run("(" + env + ". " + (d.path / "s").string() + " a 2>&1)");
  EXPECT_EQ(b.out, a.out);
  EXPECT_EQ(b.err, a.err);
}

TEST(Zcompile, AutoloadW) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/wa", "echo wa\n", RW);
  d.file("fn/wb", "echo wb\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile w.zwc fn/wa fn/wb")).err, "");
  // Each function in the file is marked for autoloading, a defined one
  // too, and found along $fpath as any other; the status is the last
  // file's.
  auto r = sh.run(in_dir(d, "wa() { echo defined }\n"
                            "autoload -w w; echo $?; functions wa wb\n"
                            "fpath=($PWD/fn); wa; wb\n"
                            "autoload -w nonexist; echo $?\n"
                            "echo junk > junk.zwc; autoload -w junk.zwc; echo $?\n"
                            "autoload -w w nonexist; echo $?\n"
                            "autoload -w nonexist w; echo $?\n"
                            "unfunction wa wb; autoload -Uw w; functions wa\n"
                            "unfunction wa; autoload +X -w w.zwc; echo $?; functions wa"));
  EXPECT_EQ(r.out, "0\nwa () {\n\t# undefined\n\tbuiltin autoload -X\n}\n"
                   "wb () {\n\t# undefined\n\tbuiltin autoload -X\n}\n"
                   "wa\nwb\n1\n1\n1\n0\n"
                   "wa () {\n\t# undefined\n\tbuiltin autoload -XU\n}\n"
                   "0\nwa () {\n\techo wa\n}\n");
  EXPECT_EQ(r.err, "jfsh:autoload:4: can't open zwc file: nonexist.zwc\n"
                   "jfsh:autoload:5: invalid zwc file: junk.zwc\n"
                   "jfsh:autoload:6: can't open zwc file: nonexist.zwc\n"
                   "jfsh:autoload:7: can't open zwc file: nonexist.zwc\n");
}

// A file with zsh's header and another version: what zsh makes, and what
// a later jfsh would.
str foreign_zwc(strv version, strv name) {
  vec<s::uint32_t> w(12, 0);
  w[0] = 0x04050607;
  str bytes(reinterpret_cast<const char*>(w.data()), w.size() * 4);
  s::memcpy(bytes.data() + 8, version.data(), version.size());
  s::uint32_t entry[6] = {20, 4, 0, 4, 8, 0};
  bytes.append(reinterpret_cast<const char*>(entry), sizeof entry);
  str n(name);
  n.resize(8, '\0');
  bytes += n;
  bytes.append(4, '\0');
  return bytes;
}

TEST(Zcompile, OtherVersionsAreRefused) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/zf", "echo zf source\n", RW);
  d.file("s", "echo s source\n", RW);
  write_bytes(d.path / "fn.zwc", foreign_zwc("5.9", "zf"));
  write_bytes(d.path / "fn/zf.zwc", foreign_zwc("5.9", "zf"));
  write_bytes(d.path / "s.zwc", foreign_zwc("5.8.1", "s"));
  write_bytes(d.path / "later.zwc", foreign_zwc("jfsh-9.9.9-zwc99", "zf"));
  for (auto f : {"fn.zwc", "fn/zf.zwc", "s.zwc", "later.zwc"}) set_mtime(d.path / f, T2022);
  // Older than the .zwc files, so that those are read (and refused).
  set_mtime(d.path / "fn/zf", T2020);
  set_mtime(d.path / "s", T2020);
  Shell sh;
  // Looking for a function or a sourced file passes them over silently,
  // to the source; -t and -w say why, as zsh does of another version's.
  auto r = sh.run(in_dir(d, "fpath=($PWD/fn); autoload zf; zf; . ./s; "
                            "zcompile -t fn; echo $?; autoload -w fn; echo $?; "
                            "zcompile -t s; echo $?; autoload -w later; echo $?; "
                            "fpath=($PWD/later.zwc); autoload zf2; zf2; echo $?"));
  EXPECT_EQ(r.out, "zf source\ns source\n1\n1\n1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:zcompile:1: zwc file has wrong version (zsh-5.9): fn.zwc\n"
                   "jfsh:autoload:1: zwc file has wrong version (zsh-5.9): fn.zwc\n"
                   "jfsh:zcompile:1: zwc file has wrong version (zsh-5.8.1): s.zwc\n"
                   "jfsh:autoload:1: zwc file has wrong version (jfsh-9.9.9-zwc99): later.zwc\n"
                   "jfsh:1: zf2: function definition file not found\n");
  // With only zsh's file, there is nothing to read.
  sf::remove(d.path / "s");
  r = sh.run(in_dir(d, ". ./s; echo $?"));
  EXPECT_EQ(r.out, "127\n");
  EXPECT_EQ(r.err, "jfsh:.:1: no such file or directory: ./s\n");
}

// A program serialized and read back is the same program; any byte
// changed or cut off makes it unreadable.
TEST(Zcompile, SerializedPrograms) {
  Shell sh;
  auto prog = sh.exec.parse_file("for i in 1 2; do echo $i; done\n"
                                 "case x in (x) cat <<EOT\nbody\nEOT\n;; esac\n", true);
  ASSERT_TRUE(prog);
  (*prog)->line_base = 7;
  vec<char> bytes = serialize_program(**prog);
  ProgRef back = deserialize_program(bytes.data(), bytes.size());
  ASSERT_TRUE(back);
  EXPECT_EQ(back->prog, (*prog)->prog);
  EXPECT_EQ(back->strs, (*prog)->strs);
  EXPECT_EQ(back->line_map, (*prog)->line_map);
  EXPECT_EQ(back->line_base, 7u);
  for (s::size_t n = 0; n < bytes.size(); ++n)
    EXPECT_FALSE(deserialize_program(bytes.data(), n)) << n;
  for (s::size_t i = 0; i < bytes.size(); ++i) {
    vec<char> b = bytes;
    b[i] = static_cast<char>(b[i] ^ 0x20);
    EXPECT_FALSE(deserialize_program(b.data(), b.size())) << i;
  }
}

// Files cut short, with bytes changed, or of random bytes: -t, -w,
// autoload and `.` refuse them (or read them whole), and nothing crashes.
TEST(Zcompile, DamagedFilesAreRefused) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/f", "for i in 1 2; do echo $i; done\ncase x in (x) echo y;; esac\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile fn.zwc fn/f; zcompile fn/f")).err, "");
  str good = read_bytes(d.path / "fn.zwc");
  ASSERT_GT(good.size(), 100u);
  str fp = "fpath=(" + (d.path / "r.zwc").string() + "); ";
  auto check = [&](strv bytes, const str& what) {
    write_bytes(d.path / "r.zwc", bytes);
    auto r = sh.run("(zcompile -t " + (d.path / "r").string() + " >/dev/null; autoload -w "
                    + (d.path / "r").string() + "; " + fp + "autoload f; f)");
    // Either the whole function, or no function at all.
    bool ran = r.out == "1\n2\ny\n";
    EXPECT_TRUE(ran or r.out.empty()) << what << ": " << r.out;
    EXPECT_TRUE(r.err.find("f: function definition file not found") != str::npos or ran)
        << what << ": " << r.err;
    return ran;
  };
  EXPECT_TRUE(check(good, "intact"));
  for (s::size_t n = 0; n < good.size(); ++n)
    EXPECT_FALSE(check(good.substr(0, n), "cut at " + s::to_string(n)));
  s::mt19937 rng{12345};
  for (int i = 0; i < 300; ++i) {
    str b = good;
    for (int k = 0; k < 3; ++k)
      b[rng() % b.size()] = static_cast<char>(rng() & 0xff);
    check(b, "changed bytes " + s::to_string(i));
  }
  for (int i = 0; i < 100; ++i) {
    str b(rng() % 300, '\0');
    for (auto& c : b) c = static_cast<char>(rng() & 0xff);
    // Half with a good header in front.
    if (i % 2) b = good.substr(0, 60) + b;
    EXPECT_FALSE(check(b, "random " + s::to_string(i)));
  }
  // A damaged fn/f.zwc newer than fn/f falls back to the source.
  sf::remove(d.path / "fn.zwc");
  str b = read_bytes(d.path / "fn/f.zwc");
  b[b.size() - 3] ^= 1;
  write_bytes(d.path / "fn/f.zwc", b);
  d.file("fn/f", "echo from source\n", RW);
  set_mtime(d.path / "fn/f", T2020);
  set_mtime(d.path / "fn/f.zwc", T2022);
  EXPECT_EQ(sh.run("(fpath=(" + (d.path / "fn").string() + "); autoload f; f)").out,
            "from source\n");
}


// The checksum zwc.cpp keeps in a serialized program's word 4, made again
// after a change, so that only the structure check can refuse it.
void resum(vec<char>& b) {
  s::uint32_t h = 2166136261u;
  for (s::size_t i = 0; i < b.size(); ++i) {
    unsigned char c = (i >= 16 and i < 20) ? 0 : static_cast<unsigned char>(b[i]);
    h = (h ^ c) * 16777619u;
  }
  s::memcpy(b.data() + 16, &h, 4);
}

s::uint32_t word_at(const vec<char>& b, s::size_t i) {
  s::uint32_t w;
  s::memcpy(&w, b.data() + 20 + 4 * i, 4);
  return w;
}

void set_word(vec<char>& b, s::size_t i, s::uint32_t w) {
  s::memcpy(b.data() + 20 + 4 * i, &w, 4);
  resum(b);
}

// A program whose wordcode doesn't have the parser's layout (a file from a
// build whose wordcode differs, its checksum right) is refused, not run:
// counts and skips that leave their construct, and operands that aren't
// the strings they should be.
TEST(Zcompile, StructureIsChecked) {
  Shell sh;
  auto simple = sh.exec.parse_file("echo hi there\n", true);
  ASSERT_TRUE(simple);
  vec<char> b = serialize_program(**simple);
  ASSERT_TRUE(deserialize_program(b.data(), b.size()));
  // LIST SUBLIST PIPE SIMPLE(3): argc 3 made 100000.
  ASSERT_EQ(word_at(b, 3), make_wc(WC_SIMPLE, 3));
  set_word(b, 3, make_wc(WC_SIMPLE, 100000));
  EXPECT_FALSE(deserialize_program(b.data(), b.size()));
  auto fn = sh.exec.parse_file("g() { echo g; }\n", true);
  ASSERT_TRUE(fn);
  b = serialize_program(**fn);
  ASSERT_EQ(wc_code(word_at(b, 5)), WC_STRING);
  set_word(b, 5, make_wc(WC_ARITH, 0x7ffffff));
  EXPECT_FALSE(deserialize_program(b.data(), b.size()));
  // Each word of a program with every kind of construct, changed to each
  // opcode and to extreme data, with the checksum made again: whatever is
  // let through has the layout (the verifier and executor agree), and
  // nothing crashes.
  auto big = sh.exec.parse_file(
      "a=1 b+=(x) echo $a >f 2>&1 <<<s\n"
      "typeset -i n=1 m\n"
      "if [[ -n $a && ( $a == 1 || ! -z $a ) ]]; then :; elif (( a )); then :; else :; fi\n"
      "while false; do :; done; until true; do :; done\n"
      "for i in 1 2; do :; done; for i; do :; done; for ((i=0;i<1;i++)) :\n"
      "select s in a; do break; done </dev/null; repeat 1 :\n"
      "case $a in (1|2) : ;; (*) : ;& esac\n"
      "( : ) | { : } always { : }; time : ; ! : && : || :\n"
      "f() { : } >/dev/null; () { : } x; [[ -nt a b ]]; : & : &|\n", true);
  ASSERT_TRUE(big);
  vec<char> good = serialize_program(**big);
  s::size_t nwords = (*big)->prog.size();
  vec<ProgRef> accepted;
  for (s::size_t i = 0; i < nwords; ++i) {
    s::uint32_t w = word_at(good, i);
    vec<s::uint32_t> tries;
    for (s::uint32_t op = 0; op < WC_MAX; ++op) tries.push_back(make_wc(op, wc_data(w)));
    for (s::uint32_t d : {0u, 1u, 2u, 7u, 1000u, 0x7ffffffu, wc_data(w) + 1, wc_data(w) - 1})
      tries.push_back(make_wc(wc_code(w), d & 0x7ffffffu));
    tries.push_back(0xffffffffu);
    for (s::uint32_t t : tries) {
      if (t == w) continue;
      vec<char> m = good;
      set_word(m, i, t);
      if (auto prog = deserialize_program(m.data(), m.size())) accepted.push_back(s::move(prog));
    }
  }
  // (Some changes keep a valid layout: another flag, another string, a
  // count of a region as long…)  Each of those is printed and run, in a
  // child of its own, given 0.2 s: none may die of a signal (a
  // loop it made may run until it is killed).
  ASSERT_LT(accepted.size(), nwords * 10);
  TempDir d;
  int timeouts = 0;
  for (s::size_t k = 0; k < accepted.size(); ++k) {
    const ProgRef& prog = accepted[k];
    pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
      ::setpgid(0, 0);
      int null = ::open("/dev/null", O_RDWR);
      ::dup2(null, 0);
      ::dup2(null, 1);
      ::dup2(null, 2);
      if (::chdir(d.path.c_str()) != 0) ::_exit(3);
      (void)function_text("f", *prog);
      (void)program_text(*prog);
      (void)sh.exec.exec_parsed(*prog);
      ::_exit(0);
    }
    // Up to 0.2 s for it to end, looked at each millisecond without
    // reaping it (WNOWAIT): its process group is killed (what it forked)
    // while its zombie still holds the id, then it is reaped.
    bool done = false;
    for (int tick = 0; tick < 200 and not done; ++tick) {
      siginfo_t si{};
      done = ::waitid(P_PID, static_cast<id_t>(pid), &si, WEXITED | WNOHANG | WNOWAIT) == 0
             and si.si_pid == pid;
      if (not done) ::usleep(1000);
    }
    ::kill(-pid, SIGKILL);
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (not done) {
      ++timeouts;
      continue;
    }
    EXPECT_TRUE(WIFEXITED(status)) << "mutant " << k << " died of signal "
                                   << (WIFSIGNALED(status) ? WTERMSIG(status) : 0) << ": "
                                   << program_text(*prog);
  }
  EXPECT_LT(timeouts, static_cast<int>(accepted.size()) / 4);
}

// A `for` or `select` with no names (the parser always has one): refused,
// where an otherwise equal program with one name is taken.  (exec_for
// steps by the count of names, exec_select sets the first.)
TEST(Zcompile, LoopsNeedNames) {
  auto check = [](vec<WordCode> words, vec<str> strs) {
    CompiledProgram prog;
    prog.prog = s::move(words);
    prog.strs = s::move(strs);
    prog.line_map.assign(prog.prog.size(), 1);
    vec<char> b = serialize_program(prog);
    return deserialize_program(b.data(), b.size()) != nullptr;
  };
  // for: names WORDS(0), values WORDS(2) "1" "2" (the review's file).
  vec<WordCode> for0{3649, make_wc_sublist(0, 13), 35, 2826, 24, 88, 86, 118,
                     1345, make_wc_sublist(0, 4), 35, 69, 22, 54, 0, 0};
  EXPECT_FALSE(check(for0, {"echo", "x", "1", "2"}));
  // The same length with names WORDS(1) "x" and values WORDS(1) "1".
  vec<WordCode> for1 = for0;
  for1[4] = make_wc(WC_WORDS, 1);
  for1[5] = make_wc(WC_STRING, 1);
  for1[6] = make_wc(WC_WORDS, 1);
  for1[7] = make_wc(WC_STRING, 2);
  EXPECT_TRUE(check(for1, {"echo", "x", "1", "2"}));
  vec<WordCode> select0{3393, make_wc_sublist(0, 12), 35, 2572, 24, 56, 86,
                        1345, make_wc_sublist(0, 4), 35, 69, 22, 54, 0, 0};
  EXPECT_FALSE(check(select0, {"echo", "x", "1"}));
}

// The other shapes the executor counts on: a named function has a name,
// and a typeset's first item is its command name (a string), not an
// assignment; each refused next to an otherwise equal program taken.
TEST(Zcompile, FunctionsAndTypesetsNeedTheirNames) {
  auto check = [](vec<WordCode> cmd) {
    // One list, one sublist, a pipeline of the command, and the end.
    vec<WordCode> pipe{make_wc_pipe(1, 0)};
    pipe.insert(pipe.end(), cmd.begin(), cmd.end());
    CompiledProgram prog;
    prog.prog = {make_wc_list(WC_LIST_END, static_cast<WordCode>(pipe.size() + 1)),
                 make_wc_sublist(WC_SUBLIST_END, static_cast<WordCode>(pipe.size()))};
    prog.prog.insert(prog.prog.end(), pipe.begin(), pipe.end());
    prog.prog.push_back(make_wc(WC_END, 0));
    prog.strs = {"typeset", "a", "1"};
    prog.line_map.assign(prog.prog.size(), 1);
    vec<char> b = serialize_program(prog);
    return deserialize_program(b.data(), b.size()) != nullptr;
  };
  auto S = [](WordCode i) { return make_wc(WC_STRING, i); };
  // `typeset() { }` and the same with no name.
  EXPECT_TRUE(check({make_wc_cmd(WC_FUNCDEF, WC_FUNCDEF_NAMED, 3), make_wc(WC_WORDS, 1), S(0),
                     make_wc(WC_END, 0)}));
  EXPECT_FALSE(check({make_wc_cmd(WC_FUNCDEF, WC_FUNCDEF_NAMED, 2), make_wc(WC_WORDS, 0),
                      make_wc(WC_END, 0)}));
  // `typeset a=1`, the same with its items the other way round, and a
  // typeset of nothing.
  EXPECT_TRUE(check({make_wc(WC_TYPESET, 2), S(0), make_wc(WC_ASSIGN, 0), S(1), S(2)}));
  EXPECT_FALSE(check({make_wc(WC_TYPESET, 2), make_wc(WC_ASSIGN, 0), S(1), S(2), S(0)}));
  EXPECT_TRUE(check({make_wc(WC_SIMPLE, 0)}));
  EXPECT_FALSE(check({make_wc(WC_TYPESET, 0)}));
}

// Compound commands nested 2500 deep (each counted once) read back from
// their .zwc; one more and zcompile refuses to write what wouldn't, with
// no file left.
TEST(Zcompile, NestingLimit) {
  test::on_stack(256 << 20, [] {
    TempDir d;
    auto nest = [](int n) {
      str text;
      for (int i = 0; i < n; ++i) text += "{ ";
      text += "echo deep" + s::to_string(n);
      for (int i = 0; i < n; ++i) text += " }";
      return text + "\n";
    };
    d.file("d", nest(2500), RW);
    Shell sh;
    auto r = sh.run(in_dir(d, "zcompile d; echo $?; mv d d.src; . ./d; echo $?"));
    EXPECT_EQ(r.out, "0\ndeep2500\n0\n");
    EXPECT_EQ(r.err, "");
    d.file("d", nest(2501), RW);
    sf::remove(d.path / "d.zwc");
    r = sh.run(in_dir(d, "zcompile d; echo $?; ls d.zwc 2>/dev/null"));
    EXPECT_EQ(r.out, "1\n");
    EXPECT_EQ(r.err, "jfsh:zcompile:1: can't write zwc file: d.zwc\n");
  });
}

// `|&` after a pipeline's 19th stage is a plain `|` (WC_PIPE has 19 bits
// for them; zsh pipes stderr there too): at run time, in `functions` and
// through a .zwc alike, and with no shift past the word's width.
TEST(Zcompile, LongPipelinesKeepTheirFirstStderrPipes) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  str line = "{ echo o1; echo e1 >&2 } |& cat";
  for (int i = 3; i <= 21; ++i) line += " | cat";
  line += " | { cat; echo e22 >&2 } |& cat | cat | sort";
  d.file("fn/p", line + "\n", RW);
  Shell sh;
  auto r = sh.run(line);
  EXPECT_EQ(r.out, "e1\no1\n");
  EXPECT_EQ(r.err, "e22\n");
  r = sh.run("p() {\n" + line + "\n}\nfunctions p");
  // (`|&` shows as `2>&1 |`, as zsh shows it.)
  str shown = "{\n\t\techo o1\n\t\techo e1 >&2\n\t} 2>&1 | cat";
  for (int i = 3; i <= 21; ++i) shown += " | cat";
  shown += " | {\n\t\tcat\n\t\techo e22 >&2\n\t} | cat | cat | sort";
  EXPECT_EQ(r.out, "p () {\n\t" + shown + "\n}\n");
  r = sh.run(in_dir(d, "zcompile fn/p; rm fn/p; fpath=($PWD/fn); autoload p; p; functions p"));
  EXPECT_EQ(r.out, "e1\no1\np () {\n\t" + shown + "\n}\n");
  EXPECT_EQ(r.err, "e22\n");
}

// The two damaged files from the review, on disk: `.` and autoload pass
// them over for their sources, nothing crashes.
TEST(Zcompile, StructurallyDamagedFilesFallBack) {
  TempDir d;
  d.file("s", "echo hi there\n", RW);
  d.file("g", "g() { echo g; }\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile s; zcompile g")).err, "");
  auto damage = [&](const char* file, s::size_t word, s::uint32_t w) {
    str bytes = read_bytes(d.path / file);
    // The body starts at the first description's `start` (word 12).
    s::uint32_t start;
    s::memcpy(&start, bytes.data() + 48, 4);
    vec<char> body(bytes.begin() + 4 * start, bytes.end());
    set_word(body, word, w);
    bytes.replace(4 * start, body.size(), body.data(), body.size());
    write_bytes(d.path / file, bytes);
    set_mtime(d.path / file, T2022);
  };
  damage("s.zwc", 3, make_wc(WC_SIMPLE, 100000));
  damage("g.zwc", 5, make_wc(WC_ARITH, 0x7ffffff));
  set_mtime(d.path / "s", T2020);
  set_mtime(d.path / "g", T2020);
  auto r = sh.run(in_dir(d, ". ./s; fpath=($PWD); autoload g; g"));
  EXPECT_EQ(r.out, "hi there\ng\n");
  EXPECT_EQ(r.err, "");
}

// Every function zsh's library ships parses to a program that reads back
// (so the structure check takes all the parser makes).
TEST(Zcompile, ShippedFunctionsReadBack) {
  Shell sh;
  int n = 0;
  for (const auto& e : sf::directory_iterator(JFSH_SOURCE_FUNCTIONS_DIR)) {
    if (not e.is_regular_file()) continue;
    auto prog = sh.exec.parse_file(read_bytes(e.path()), true);
    if (not prog) continue;
    vec<char> b = serialize_program(**prog);
    ProgRef back = deserialize_program(b.data(), b.size());
    ASSERT_TRUE(back) << e.path();
    EXPECT_EQ(back->prog, (*prog)->prog) << e.path();
    ++n;
  }
  EXPECT_GT(n, 500);
}

// The serialized form of a fixed program.  When this changes, the format
// did: raise ZWC_FORMAT in exec/zwc.h (the version's hash changes with
// the files anyway) and update the numbers here.
TEST(Zcompile, SerializedFormIsStable) {
  Shell sh;
  auto prog = sh.exec.parse_file("for i in 1 2; do echo $i >&2; done\n"
                                 "[[ -n $x ]] && f() { cat <<E\nbody\nE\n}\n", true);
  ASSERT_TRUE(prog);
  vec<char> b = serialize_program(**prog);
  s::uint32_t h = 2166136261u;
  for (char c : b) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
  EXPECT_EQ(b.size(), GOLDEN_SIZE) << "the .zwc format changed: raise ZWC_FORMAT";
  EXPECT_EQ(h, GOLDEN_HASH) << "the .zwc format changed: raise ZWC_FORMAT";
}

// zsh's dump_autoload marks a TRAPxxx without making it the trap; a file
// `/name` is looked for in `/` and `/.zwc`, not in the current directory's
// `.zwc`.
TEST(Zcompile, AutoloadWTrapsAndRootFiles) {
  TempDir d;
  sf::create_directory(d.path / "fn");
  d.file("fn/TRAPUSR1", "echo trapped\n", RW);
  d.file("zzqq", "echo from cwd digest\n", RW);
  Shell sh;
  auto r = sh.run(in_dir(d, "zcompile w.zwc fn/TRAPUSR1; autoload -w w; trap | wc -l | tr -d ' '; "
                            "zcompile .zwc zzqq; autoload /zzqq; zzqq"));
  EXPECT_EQ(r.out, "0\n");
  EXPECT_EQ(r.err, "jfsh:1: zzqq: function definition file not found\n");
}

// A startup file that is only its .zwc is read, as zsh's source() reads it.
TEST(Zcompile, StartupFileThatIsOnlyItsZwc) {
  TempDir d;
  d.file(".zshenv", "echo env only-zwc\n", RW);
  Shell sh;
  ASSERT_EQ(sh.run(in_dir(d, "zcompile .zshenv; rm .zshenv")).err, "");
  str cmd = "ZDOTDIR=" + d.path.string() + " HOME=" + d.path.string() + " " JFSH_BINARY
            " -c 'echo cmd' 2>&1";
  s::FILE* f = ::popen(cmd.c_str(), "r");
  ASSERT_NE(f, nullptr);
  str out;
  char buf[256];
  while (s::size_t n = s::fread(buf, 1, sizeof buf, f)) out.append(buf, n);
  ::pclose(f);
  EXPECT_TRUE(out.ends_with("env only-zwc\ncmd\n")) << out;
}

}  // namespace
}  // namespace jfsh
