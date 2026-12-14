// M7 builtins.  Expected output is what zsh 5.9 prints for the same input
// (`zsh -f -c`), with jfsh's name for zsh's own (`jfsh:cmd:1: msg`).

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <string>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/editor/completion.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/history/history.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Run;
using test::Shell;
using test::TempDir;
using test::Utf8Ctype;
namespace sf = s::filesystem;

constexpr sf::perms RW = sf::perms::owner_read | sf::perms::owner_write;

str out(Shell& sh, strv src) { return sh.run(src).out; }

// cd changes the test process's directory: put it back.
struct CwdGuard {
  str dir;
  CwdGuard() {
    char buf[PATH_MAX];
    dir = ::getcwd(buf, sizeof buf) ? buf : "/";
  }
  ~CwdGuard() { [[maybe_unused]] int r = ::chdir(dir.c_str()); }
};

// mkdtemp under /tmp may be a symlink (macOS); compare real paths.
str real(const sf::path& p) { return sf::canonical(p).string(); }

// ---- the option table --------------------------------------------------------

// B50: the table is indexed by OptIndex, so every row must sit at its index.
TEST(Options, TableIsInIndexOrder) {
  for (int i = 0; i < OPT_COUNT; ++i) {
    EXPECT_EQ(static_cast<int>(OPTION_INFO[i].index), i) << OPTION_INFO[i].name;
    EXPECT_NE(OPTION_INFO[i].name, nullptr);
  }
}

TEST(Options, LettersAndDollarHyphen) {
  Shell sh;
  EXPECT_EQ(out(sh, "echo $-"), "569X\n");
  EXPECT_EQ(out(sh, "set -e; echo $-; set +e"), "569Xe\n");
  EXPECT_EQ(out(sh, "setopt shoptionletters; echo $-; unsetopt shoptionletters"), "b\n");
  auto r = sh.run("set -j");
  EXPECT_EQ(r.err, "jfsh:set:1: bad option: -j\n");
  EXPECT_EQ(r.rc, 1);
}

// ---- set, setopt, unsetopt, emulate --------------------------------------

TEST(Set, ErrExitAndNoUnsetCanBeTurnedOn) {
  Shell sh;
  auto r = sh.run("set -e; false; echo not-reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 1);
  r = sh.run("set +e; set -o errexit; if false; then :; fi; echo ok; set +o errexit");
  EXPECT_EQ(r.out, "ok\n");
  // An expansion error ends a non-interactive shell (zsh's errflag).
  r = sh.run("set -u; echo $nope; echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: nope: parameter not set\n");
  EXPECT_TRUE(sh.ctx.exiting);
  sh.run("set +u");
}

TEST(Set, XTrace) {
  Shell sh;
  auto r = sh.run("set -x; echo hi; set +x; echo bye");
  EXPECT_EQ(r.out, "hi\nbye\n");
  EXPECT_EQ(r.err, "+jfsh:1> echo hi\n+jfsh:1> set +x\n");
}

TEST(Set, PositionalParameters) {
  Shell sh;
  EXPECT_EQ(out(sh, "set -- a b c; echo $# $2"), "3 b\n");
  EXPECT_EQ(out(sh, "set -s c a b; echo $@"), "a b c\n");
  EXPECT_EQ(out(sh, "set -- -x; echo $1"), "-x\n");
  EXPECT_EQ(out(sh, "set - a; echo $1"), "a\n");
  EXPECT_EQ(out(sh, "set --; echo $#"), "0\n");
  EXPECT_EQ(out(sh, "set -A arr x y z; echo $arr[2]; set +A arr Q; echo $arr"), "y\nQ y z\n");
}

TEST(Set, OptionListings) {
  Shell sh;
  auto r = sh.run("set -o");
  EXPECT_NE(r.out.find("noaliases             off\n"), str::npos);
  EXPECT_NE(r.out.find("errexit               off\n"), str::npos);
  EXPECT_NE(r.out.find("nonomatch             off\n"), str::npos);
  EXPECT_EQ(s::count(r.out.begin(), r.out.end(), '\n'), OPT_COUNT);
  EXPECT_EQ(out(sh, "set +o | head -2"), "set +o noaliases\nset +o aliasfuncdef\n");
  EXPECT_EQ(out(sh, "set -o errexit; set -o | grep '^errexit'; set +o errexit"),
            "errexit               on\n");
}

TEST(Setopt, NamesNegationAndListing) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt"), "");
  EXPECT_EQ(out(sh, "setopt EXTENDED_GLOB ksharrays; setopt"), "extendedglob\nksharrays\n");
  EXPECT_EQ(out(sh, "unsetopt extendedglob; setopt no_ksh_arrays; setopt"), "");
  EXPECT_EQ(out(sh, "setopt nonomatch; setopt; setopt nomatch"), "nonomatch\n");
  EXPECT_EQ(out(sh, "setopt -m 'ext*'; setopt; unsetopt -m 'ext*'"),
            "extendedglob\nextendedhistory\n");
  auto r = sh.run("setopt nosuch; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:setopt:1: no such option: nosuch\n");
  EXPECT_EQ(r.out, "rc=1\n");
  r = sh.run("setopt interactive");
  EXPECT_EQ(r.err, "jfsh:setopt:1: can't change option: interactive\n");
  // KSH_OPTION_PRINT makes setopt list every option.
  r = sh.run("setopt kshoptionprint; setopt | head -1; unsetopt kshoptionprint");
  EXPECT_EQ(r.out, "noaliases             off\n");
}

TEST(Emulate, ChangesTheEmulationOptions) {
  Shell sh;
  EXPECT_EQ(out(sh, "emulate"), "zsh\n");
  EXPECT_EQ(out(sh, "emulate sh; emulate; x='a b'; for w in $x; do echo $w; done; emulate zsh"),
            "sh\na\nb\n");
  EXPECT_EQ(out(sh, "emulate"), "zsh\n");
  EXPECT_EQ(out(sh, "emulate sh -c 'echo $-'; emulate"), "b\nzsh\n");
  // Plain `emulate` leaves the non-emulation options alone; -R resets them.
  EXPECT_EQ(out(sh, "setopt histignoredups; emulate zsh; setopt"), "histignoredups\n");
  EXPECT_EQ(out(sh, "emulate -R zsh; setopt"), "");
  // -L: local to the function.
  EXPECT_EQ(out(sh, "f() { emulate -L sh; emulate; }; f; emulate"), "sh\nzsh\n");
  // Any other name is zsh, as zsh's emulate() reads only the first letter.
  EXPECT_EQ(out(sh, "emulate perl; emulate"), "zsh\n");
}

TEST(Shift, DropsPositionalsAndArrayElements) {
  Shell sh;
  EXPECT_EQ(out(sh, "set -- a b c d; shift; echo $@; shift 2; echo $@"), "b c d\nd\n");
  auto r = sh.run("set -- a b; shift 5; echo rc=$? $#");
  EXPECT_EQ(r.err, "jfsh:shift:1: shift count must be <= $#\n");
  EXPECT_EQ(r.out, "rc=1 2\n");
  r = sh.run("shift -1");
  EXPECT_EQ(r.err, "jfsh:shift:1: argument to shift must be non-negative\n");
  EXPECT_EQ(out(sh, "a=(1 2 3 4); shift 2 a; echo $a; shift -p a; echo $a"), "3 4\n3\n");
  EXPECT_EQ(out(sh, "set -- a b c; n=2; shift n; echo $@"), "c\n");
}

// ---- typeset, export, readonly, unset --------------------------------------

TEST(Typeset, PrintsDefinitions) {
  Shell sh;
  auto r = sh.run(
      "x='a b'; y=\"it's\"; z=plain; e=''; n=$'a\\nb'; arr=(1 '2 3' ''); typeset -A h; "
      "h=(k v 'a b' c); integer i=3; typeset -r ro=1; export ex=1; float f=1.5; "
      "typeset -p x y z e n arr h i ro ex f");
  EXPECT_EQ(r.out,
            "typeset x='a b'\n"
            "typeset y='it'\\''s'\n"
            "typeset z=plain\n"
            "typeset e=''\n"
            "typeset n=$'a\\nb'\n"
            "typeset -a arr=( 1 '2 3' '' )\n"
            "typeset -A h=( ['a b']=c [k]=v )\n"
            "typeset -i i=3\n"
            "typeset -r ro=1\n"
            "export ex=1\n"
            "typeset -E f=1.500000000e+00\n");
  r = sh.run("typeset -p nope");
  EXPECT_EQ(r.err, "jfsh:typeset:1: no such variable: nope\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "typeset -m '[xyz]'"), "x='a b'\ny='it'\\''s'\nz=plain\n");
  // The integer specials ($SECONDS, $LINENO, …) are listed too, as in zsh.
  EXPECT_EQ(out(sh, "typeset -i | grep -v -e '^[A-Z]' -e '^status='"), "i=3\n");
  EXPECT_EQ(out(sh, "typeset -i | grep -c -e '^SECONDS=' -e '^LINENO='"), "2\n");
  EXPECT_EQ(out(sh, "readonly -p | grep ro="), "typeset -r ro=1\n");
  EXPECT_EQ(out(sh, "export -p | grep ex="), "export ex=1\n");
}

TEST(Typeset, CaseAndUniqueStayInForce) {
  Shell sh;
  EXPECT_EQ(out(sh, "typeset -u U=abc; echo $U; U=xyz; echo $U"), "ABC\nXYZ\n");
  EXPECT_EQ(out(sh, "typeset -l L=ABC; L+=DEF; echo $L"), "abcdef\n");
  EXPECT_EQ(out(sh, "typeset -U u=(a b a c b); echo $u; u+=(c d a); echo $u"),
            "a b c\na b c d\n");
}

TEST(Typeset, FloatIsExponentForm) {
  Shell sh;
  EXPECT_EQ(out(sh, "float f=1.5; echo $f"), "1.500000000e+00\n");
}

TEST(Unset, RemovesParametersElementsAndFunctions) {
  Shell sh;
  EXPECT_EQ(out(sh, "x=1; unset x; echo ${x-unset}"), "unset\n");
  EXPECT_EQ(out(sh, "a=(1 2 3); unset 'a[2]'; echo $a $#a"), "1 3 3\n");
  EXPECT_EQ(out(sh, "typeset -A h; h=(k v j w); unset 'h[k]'; echo ${(k)h}"), "j\n");
  EXPECT_EQ(out(sh, "f() { :; }; unset -f f; whence f; echo rc=$?"), "rc=1\n");
  auto r = sh.run("unset -f nosuch");
  EXPECT_EQ(r.err, "jfsh:unset:1: no such hash table element: nosuch\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("unset nosuch").rc, 0);
  EXPECT_EQ(out(sh, "ab=1 ac=2 b=3; unset -m 'a*'; echo ${ab-u} ${ac-u} $b"), "u u 3\n");
  // A local stays local when unset: the global doesn't show through.
  EXPECT_EQ(out(sh, "g=out; f() { local g=in; unset g; echo ${g-gone}; }; f; echo $g"),
            "gone\nout\n");
  r = sh.run("readonly r=1; unset r");
  EXPECT_EQ(r.err, "jfsh:1: read-only variable: r\n");
  EXPECT_EQ(r.rc, 1);
}

// zsh ends a non-interactive shell on an assignment to a readonly
// parameter, as on any other error that sets errflag.
TEST(Unset, ReadonlyAssignmentAbortsTheScript) {
  Shell sh;
  auto r = sh.run("readonly x=5; x=6; echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: read-only variable: x\n");
  EXPECT_TRUE(sh.ctx.exiting);
}

// ---- cd, pushd, popd, dirs, pwd ---------------------------------------------

TEST(Cd, ChangesDirectoryAndPwd) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  str d = real(t.path);
  sf::create_directories(t.path / "sub" / "deep");
  sf::create_directories(t.path / "a1" / "x");
  sf::create_directories(t.path / "a2" / "x");
  t.file("f.txt", "", RW);
  EXPECT_EQ(out(sh, "cd " + d + "; cd sub; pwd; echo $OLDPWD; cd -; pwd"),
            d + "/sub\n" + d + "\n" + d + "\n");
  auto r = sh.run("cd /nonexist");
  EXPECT_EQ(r.err, "jfsh:cd:1: no such file or directory: /nonexist\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("cd f.txt").err, "jfsh:cd:1: not a directory: f.txt\n");
  EXPECT_EQ(sh.run("cd a b c").err, "jfsh:cd:1: too many arguments\n");
  // cd old new: substitution in $PWD.
  EXPECT_EQ(out(sh, "cd " + d + "/a1/x; cd a1 a2; pwd"), d + "/a2/x\n");
  EXPECT_EQ(sh.run("cd zzz yyy").err, "jfsh:cd:1: string not in pwd: zzz\n");
  EXPECT_EQ(out(sh, "cd " + d + "; cd ''; pwd"), d + "\n");
  // CDPATH.
  EXPECT_EQ(out(sh, "CDPATH=" + d + "/sub; cd /; cd deep; pwd; unset CDPATH"),
            d + "/sub/deep\n");
  // ~+ and ~-.
  EXPECT_EQ(out(sh, "cd " + d + "; cd sub; echo ~+ ~-"), d + "/sub " + d + "\n");
}

TEST(Cd, LogicalAndPhysicalPaths) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  str d = real(t.path);
  sf::create_directories(t.path / "r" / "s");
  sf::create_directory_symlink(t.path / "r" / "s", t.path / "l");
  EXPECT_EQ(out(sh, "cd " + d + "/l; pwd; pwd -P; cd ..; pwd; cd -P l; pwd"),
            d + "/l\n" + d + "/r/s\n" + d + "\n" + d + "/r/s\n");
}

TEST(Cd, ChpwdHookAndAutoPushd) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  str d = real(t.path);
  sf::create_directories(t.path / "a");
  EXPECT_EQ(out(sh, "cd " + d + "; chpwd() { echo now $PWD; }; cd a; unset -f chpwd"),
            "now " + d + "/a\n");
  EXPECT_EQ(out(sh, "cd " + d + "; dirs -c; setopt autopushd; cd a; dirs -p; unsetopt autopushd"),
            d + "/a\n" + d + "\n");
}

TEST(Pushd, StackOperations) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  str d = real(t.path);
  sf::create_directories(t.path / "a");
  sf::create_directories(t.path / "b");
  str a = d + "/a", b = d + "/b";
  EXPECT_EQ(out(sh, "cd " + d + "; pushd a; pushd ../b; dirs; dirs -v; echo $dirstack"),
            b + " " + a + " " + d + "\n0\t" + b + "\n1\t" + a + "\n2\t" + d + "\n" + a + " " + d + "\n");
  EXPECT_EQ(out(sh, "pushd; dirs"), a + " " + b + " " + d + "\n");
  EXPECT_EQ(out(sh, "pushd +1; dirs"), b + " " + d + " " + a + "\n");
  EXPECT_EQ(out(sh, "echo ~1 ~-0"), d + " " + a + "\n");
  EXPECT_EQ(out(sh, "popd; dirs; popd; dirs"), d + " " + a + "\n" + a + "\n");
  auto r = sh.run("popd");
  EXPECT_EQ(r.err, "jfsh:popd:1: directory stack empty\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("cd -2").err, "jfsh:cd:1: no such entry in dir stack\n");
  // dirs abbreviates $HOME.
  EXPECT_EQ(out(sh, "HOME=" + d + "; dirs; dirs -l"), "~/a\n" + a + "\n");
}

// ---- echo, print, printf --------------------------------------------------------

TEST(Echo, EscapesAndOptions) {
  Shell sh;
  EXPECT_EQ(out(sh, "echo -n a; echo b"), "ab\n");
  EXPECT_EQ(out(sh, "echo -e 'a\\tb\\c'; echo x"), "a\tbx\n");
  EXPECT_EQ(out(sh, "echo -E 'a\\tb'; echo 'a\\tb'"), "a\\tb\na\tb\n");
  EXPECT_EQ(out(sh, "echo -- -n; echo -x"), "-- -n\n-x\n");
  {
    // \u in a UTF-8 locale (in C it is "character not in range").
    Utf8Ctype utf8;
    EXPECT_EQ(out(sh, "echo '\\x41\\0101\\u00e9\\e'"), "AA\xc3\xa9\x1b\n");
  }
  EXPECT_EQ(out(sh, "setopt bsdecho; echo 'a\\tb'; echo -e 'a\\tb'; unsetopt bsdecho"),
            "a\\tb\na\tb\n");
}

// A failed write is reported with its own errno, lowercased as zsh's, and
// status 1; nothing stays buffered to come out later.  Output keeps its
// order with what other commands write.  zsh is silent, status 0, for a
// stdout closed by the command (see RedirM20e.ClosedStdout).
TEST(Echo, WriteErrors) {
  Shell sh;
  for (str cmd : {"echo", "print", "printf"}) {
    auto r = sh.run(cmd + " x >&-; echo st=$?");
    EXPECT_EQ(r.err, "");
    EXPECT_EQ(r.out, "st=0\n");
  }
  auto r = sh.run("(trap '' PIPE; sleep 0.2; echo a) | true");
  EXPECT_NE(r.err.find("write error: broken pipe"), str::npos) << r.err;
  // Output a builtin buffered for a closed fd is dropped, as zsh's.
  r = sh.run("type echo >&-; pwd >&-; echo y");
  EXPECT_EQ(r.out, "y\n");
  TempDir dir;
  str f = (dir.path / "f").string();
  EXPECT_EQ(out(sh, "{ echo -n a; printf b; print -n c; /bin/echo d; type echo; echo e; } > " + f
                    + "; cat " + f),
            "abcd\necho is a shell builtin\ne\n");
}

TEST(Print, Options) {
  Shell sh;
  EXPECT_EQ(out(sh, "print -r 'a\\tb'; print 'a\\tb'"), "a\\tb\na\tb\n");
  EXPECT_EQ(out(sh, "print -l a b; print -n a b; echo"), "a\nb\na b\n");
  EXPECT_EQ(out(sh, "print -N a b"), str("a\0b\0", 4));
  EXPECT_EQ(out(sh, "print -o c a b; print -O c a b; print -i -o B a C"),
            "a b c\nc b a\na B C\n");
  EXPECT_EQ(out(sh, "print -a -C 2 a b c d"), "a  b\nc  d\n");
  EXPECT_EQ(out(sh, "print -C 2 a b c d"), "a  c\nb  d\n");
  EXPECT_EQ(out(sh, "print -f '%s-%s\\n' a b c"), "a-b\nc-\n");
  EXPECT_EQ(out(sh, "print -u2 err 2>&1"), "err\n");
  EXPECT_EQ(out(sh, "print -R -n x; print - -n"), "x-n\n");
  EXPECT_EQ(out(sh, "print -P '%%x'"), "%x\n");
  EXPECT_EQ(out(sh, "print -m 'a*' ab cd ac"), "ab ac\n");
  EXPECT_EQ(out(sh, "print -v v hello; echo $v"), "hello\n");
  EXPECT_EQ(out(sh, "HOME=/h; print -D /h/x"), "~/x\n");
  EXPECT_EQ(sh.run("print -u").err, "jfsh:print:1: argument expected: -u\n");
}

TEST(Printf, Conversions) {
  Shell sh;
  EXPECT_EQ(out(sh, "printf '%s|%5s|%-5s|%.2s\\n' a b c defg"), "a|    b|c    |de\n");
  EXPECT_EQ(out(sh, "printf '%d %i %x %X %o %5.2f %e %g %c %%\\n' 42 -3 255 255 8 3.14159 1234.5 0.0001 xyz"),
            "42 -3 ff FF 10  3.14 1.234500e+03 0.0001 x %\n");
  EXPECT_EQ(out(sh, "printf '%5d|%-5d|%05d|%+d|% d\\n' 1 2 3 4 5"), "    1|2    |00003|+4| 5\n");
  EXPECT_EQ(out(sh, "printf '%#x %#o %.3d\\n' 255 8 7"), "0xff 010 007\n");
  EXPECT_EQ(out(sh, "printf '%*d|%-*d|\\n' 4 1 3 2"), "   1|2  |\n");
  EXPECT_EQ(out(sh, "printf '%d\\n' \"'A\" 1.5 0x1f 010"), "65\n1\n31\n10\n");
  EXPECT_EQ(out(sh, "printf '\\x41\\101\\n'"), "AA\n");
}

TEST(Printf, ArgumentsAndQuoting) {
  Shell sh;
  EXPECT_EQ(out(sh, "printf '%s\\n' a b c"), "a\nb\nc\n");
  EXPECT_EQ(out(sh, "printf '%s %s\\n' a b c"), "a b\nc \n");
  EXPECT_EQ(out(sh, "printf 'x\\n' extra"), "x\n");
  EXPECT_EQ(out(sh, "printf '%2$s %1$s\\n' a b"), "b a\n");
  EXPECT_EQ(out(sh, "printf '%b|' 'a\\tb\\c' more; echo"), "a\tb\n");
  EXPECT_EQ(out(sh, "printf '%q\\n' 'a b' \"it's\" '' '$x'"), "a\\ b\nit\\'s\n''\n\\$x\n");
  EXPECT_EQ(out(sh, "printf -v var '%s=%d' k 3; echo $var"), "k=3\n");
  auto r = sh.run("printf");
  EXPECT_EQ(r.err, "jfsh:printf:1: not enough arguments\n");
  EXPECT_EQ(r.rc, 1);
  r = sh.run("printf '%z\\n' 1");
  EXPECT_EQ(r.err, "jfsh:printf:1: %z: invalid directive\n");
  EXPECT_EQ(r.rc, 1);
}

// ---- read -----------------------------------------------------------------------

// At the end of input with nothing read, `read` still empties its names
// (status 1), as zsh; a timeout leaves them.
TEST(Read, EndOfInputEmptiesTheNames) {
  Shell sh;
  EXPECT_EQ(out(sh, "x=5; read x </dev/null; echo \"[$x] $?\"; a=1 b=2; read a b </dev/null; "
                    "echo \"[$a][$b]\"; REPLY=r; read </dev/null; echo \"[$REPLY]\""),
            "[] 1\n[][]\n[]\n");
  EXPECT_EQ(out(sh, "arr=(1 2); read -A arr </dev/null; echo \"${#arr} [$arr]\"; "
                    "z=9; read -d: z </dev/null; echo \"z[$z]\"; "
                    "seq 1 3 | while read x; do :; done; echo \"[$x]\""),
            "1 []\nz[]\n[]\n");
  EXPECT_EQ(out(sh, "t=9; sleep 1 | { read -t 0.2 t; echo \"t[$t] $?\"; }"), "t[9] 1\n");
  // -k gives what it got, -q `n` with status 2.
  EXPECT_EQ(out(sh, "k=z; read -u0 -k 3 k </dev/null; echo \"st=$? [$k]\"; "
                    "printf ab | { k=z; read -u0 -k 3 k; echo \"st=$? [$k]\"; }; "
                    "k=z; read -u0 -q k </dev/null; echo \"st=$? [$k]\""),
            "st=1 []\nst=1 [ab]\nst=2 [n]\n");
}

TEST(Read, MoreOptions) {
  Shell sh;
  // -k and -q read the terminal unless -u names an fd, as in zsh.
  EXPECT_EQ(out(sh, "read -u 0 -k 3 x <<< abcdef; echo $x"), "abc\n");
  EXPECT_EQ(out(sh, "read -u 0 -k x <<< zq; echo $x"), "z\n");
  EXPECT_EQ(out(sh, "read -u 0 -q x <<< y; echo rc=$? $x; read -u 0 -q x <<< n; echo rc=$? $x"),
            "rc=0 y\nrc=1 n\n");
  EXPECT_EQ(out(sh, "printf 'a,b;c' | { read -d ';' x; echo $x rc=$?; }"), "a,b rc=0\n");
  EXPECT_EQ(out(sh, "read -e <<< line1; read -E y <<< zz; echo y=$y"), "line1\nzz\ny=zz\n");
  EXPECT_EQ(out(sh, "read 'x?prompt: ' <<< q; echo \"<$x>\""), "<q>\n");
  EXPECT_EQ(out(sh, "exec 9<<< fromfd; read -u 9 w; exec 9<&-; echo $w"), "fromfd\n");
  EXPECT_EQ(out(sh, "sleep 0.3 | { read -t 0.05 x; echo rc=$?; }"), "rc=1\n");
  // -z: the editor's buffer stack (M17a), empty here.
  auto r = sh.run("read -z");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.err, "");
}

// ---- ., source, eval, exec, exit, return ------------------------------------

TEST(Source, RunsAFileInThisShell) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  str d = real(t.path);
  t.file("src.zsh", "echo in-src $# $1 $0\nsrcvar=set\nreturn 4\necho no\n", RW);
  auto r = sh.run("source " + d + "/src.zsh p q; echo rc=$? $# $srcvar");
  EXPECT_EQ(r.out, "in-src 2 p " + d + "/src.zsh\nrc=4 0 set\n");
  EXPECT_EQ(out(sh, "cd " + d + "; source src.zsh; . ./src.zsh x"), "in-src 0 src.zsh\nin-src 1 x ./src.zsh\n");
  // `.` searches $PATH, not the current directory.
  r = sh.run(". src.zsh; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:.:1: no such file or directory: src.zsh\n");
  EXPECT_EQ(r.out, "rc=127\n");
  EXPECT_EQ(out(sh, "PATH=" + d + ":$PATH; cd /; . src.zsh"), "in-src 0 src.zsh\n");
  EXPECT_EQ(sh.run("source /nofile").err, "jfsh:source:1: no such file or directory: /nofile\n");
  // return in a file sourced from a function ends only the file.
  EXPECT_EQ(out(sh, "f() { source " + d + "/src.zsh >/dev/null; echo f-goes-on $?; }; f"),
            "f-goes-on 4\n");
}

TEST(Source, AliasesApplyFromTheNextLine) {
  CwdGuard g;
  Shell sh;
  TempDir t;
  t.file("al.zsh", "alias x=echo\nx hi\n", RW);
  EXPECT_EQ(out(sh, "source " + real(t.path) + "/al.zsh"), "hi\n");
}

TEST(Eval, RunsItsArguments) {
  Shell sh;
  EXPECT_EQ(out(sh, "eval 'echo e1;' 'echo e2'; eval 'x=5'; echo $x"), "e1\ne2\n5\n");
  EXPECT_EQ(sh.run("eval").rc, 0);
  EXPECT_EQ(sh.run("eval false").rc, 1);
  EXPECT_EQ(out(sh, "eval 'echo $((1+1))'"), "2\n");
}

TEST(Exec, RedirectionsAloneArePermanent) {
  Shell sh;
  TempDir t;
  str f = real(t.path) + "/o.txt";
  EXPECT_EQ(out(sh, "exec 9>" + f + "; echo to9 >&9; exec 9>&-; cat " + f), "to9\n");
}

// Runs `jfsh -c src` (fds 3 and up are free there, unlike in this test
// process) and returns its output and status.
s::pair<str, int> run_binary(strv src) {
  str cmd = str(JFSH_BINARY) + " --norouter --no-zsh-compat-rc -c '" + str(src)
          + "' 2>&1 </dev/null";
  s::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {"", -1};
  str o;
  char buf[256];
  while (s::fgets(buf, sizeof buf, p)) o += buf;
  int st = ::pclose(p);
  return {o, WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st)};
}

// The signal self-pipe lives on a high fd: `exec 3<…` used to close its
// read end, and the next SIGCHLD killed the shell with SIGPIPE.
TEST(Exec, LowFdsAreTheUsers) {
  auto [o, rc] = run_binary("exec 3>&- 4>&-; exec 3</dev/null 4>/dev/null; sleep 0.01 & wait; echo ok");
  EXPECT_EQ(o, "ok\n");
  EXPECT_EQ(rc, 0);
  // A here-string whose pipe lands on the target fd itself, and is gone
  // again after the command.
  auto [o2, rc2] = run_binary("exec 3>&-; cat 3<<<a <&3; echo x >&3");
  EXPECT_EQ(o2.substr(0, 2), "a\n");
  EXPECT_NE(o2.find("jfsh:1: 3: bad file descriptor"), str::npos) << o2;
  EXPECT_EQ(rc2, 1);
}

// A trap runs while `read` blocks, not once it returns.
TEST(Read, TrapsRunWhileItBlocks) {
  TempDir dir;
  str f = (dir.path / "f").string();
  auto [o, rc] = run_binary("trap \"echo T >" + f + "\" USR1; { kill -USR1 $$; sleep 0.5; "
                            "[[ -e " + f + " ]] && echo seen; } | { read x; echo got $x; }");
  EXPECT_EQ(o, "got seen\n");
  EXPECT_EQ(rc, 0);
  // A trap ends `read -t` as a timeout would, as zsh.
  auto [o2, rc2] = run_binary("zmodload zsh/datetime; t=$EPOCHREALTIME; trap : USR1; "
                              "(sleep 0.3; kill -USR1 $$) & "
                              "{ read -t 2 x; echo rc=$? $(( EPOCHREALTIME - t < 1 )); } "
                              "< <(sleep 3)");
  EXPECT_EQ(o2, "rc=1 1\n");
}

TEST(Exec, ReplacesTheProcess) {
  Shell sh;
  // In a subshell, so the test process isn't the one replaced.
  EXPECT_EQ(out(sh, "(exec echo replaced; echo not-here); echo after"), "replaced\nafter\n");
  EXPECT_EQ(out(sh, "(x=1 exec sh -c 'echo $x $0') "), "1 sh\n");
  EXPECT_EQ(out(sh, "(exec -a NAME sh -c 'echo $0')"), "NAME\n");
  auto r = sh.run("(exec nosuchcmd; echo not-here)");
  EXPECT_EQ(r.err, "jfsh:1: command not found: nosuchcmd\n");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 127);
}

TEST(Exit, StatusIsArithmeticModulo256) {
  Shell sh;
  EXPECT_EQ(sh.run("exit 300").rc, 44);
  EXPECT_EQ(sh.run("x=3; exit x+1").rc, 4);
  auto r = sh.run("exit 1 2");
  EXPECT_EQ(r.err, "jfsh:exit:1: too many arguments\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "f() { return 3; echo no; }; f; echo $?"), "3\n");
}

// ---- precommand modifiers -------------------------------------------------------

TEST(Precommand, CommandBuiltinNoglob) {
  Shell sh;
  EXPECT_EQ(out(sh, "echo() { print func; }; builtin echo real; echo x; unset -f echo"),
            "real\nfunc\n");
  EXPECT_EQ(out(sh, "ls() { echo func; }; command ls -d /; unset -f ls"), "/\n");
  auto r = sh.run("builtin nosuch");
  EXPECT_EQ(r.err, "jfsh:1: no such builtin: nosuch\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "FOO=bar command env | grep '^FOO='"), "FOO=bar\n");
  EXPECT_EQ(sh.run("command nosuchcmd").rc, 127);
  TempDir t;
  t.file("a1", "", RW);
  EXPECT_EQ(out(sh, "noglob echo " + real(t.path) + "/a*"), real(t.path) + "/a*\n");
  EXPECT_EQ(out(sh, "echo " + real(t.path) + "/a*"), real(t.path) + "/a1\n");
}

// ---- aliases ----------------------------------------------------------------------

TEST(Alias, ExpandsInCommandPosition) {
  Shell sh;
  sh.run("alias ll='echo LL' e=echo");
  EXPECT_EQ(out(sh, "ll x"), "LL x\n");
  EXPECT_EQ(out(sh, "echo ll"), "ll\n");                 // not a command word
  EXPECT_EQ(out(sh, "X=1 ll y"), "LL y\n");              // after an assignment
  EXPECT_EQ(out(sh, "true && ll z | cat"), "LL z\n");
  // Quoting the word stops expansion.
  EXPECT_EQ(sh.run("\\e hi").rc, 127);
  EXPECT_EQ(sh.run("'e' hi").rc, 127);
  // Text with several commands.
  EXPECT_EQ(out(sh, "alias two='echo one; echo two'"), "");
  EXPECT_EQ(out(sh, "two"), "one\ntwo\n");
  // Reserved words can be aliased.
  EXPECT_EQ(out(sh, "alias for=echo"), "");
  EXPECT_EQ(out(sh, "for hi"), "hi\n");
}

TEST(Alias, RecursionTrailingBlankGlobalSuffix) {
  Shell sh;
  TempDir t;
  str d = real(t.path);
  t.file("f.txt", "file body\n", RW);
  sh.run("alias a=b b=a ls='ls -d' l='echo ' d=DIR; alias -g G='| wc -l'; alias -s txt=cat");
  auto r = sh.run("a");
  EXPECT_EQ(r.err, "jfsh:1: command not found: a\n");
  EXPECT_EQ(out(sh, "ls /"), "/\n");               // ls inside its own text stays ls
  EXPECT_EQ(out(sh, "l d"), "DIR\n");              // the blank makes `d` an alias too
  EXPECT_EQ(out(sh, "echo a b G | tr -d ' '"), "1\n");
  EXPECT_EQ(out(sh, d + "/f.txt"), "file body\n");
}

TEST(Alias, ParsedWholeForDashCLineByLineForScripts) {
  Shell sh;
  // zsh -c parses the whole string first, so an alias it defines doesn't
  // apply in it; a script is parsed a line at a time. The alias names must
  // not be commands on $PATH (x-cmd installs an `x`).
  EXPECT_EQ(sh.run("alias jfsh_ax=echo\njfsh_ax hi").rc, 127);
  sh.run("unalias jfsh_ax");
  EXPECT_EQ(sh.run_script("alias jfsh_ax=echo\njfsh_ax hi\n").out, "hi\n");
  // Function bodies keep the aliases of when they were defined.
  EXPECT_EQ(sh.run_script("f() { jfsh_ay in-f; }\nalias jfsh_ay=echo\nf\n").rc, 127);
  EXPECT_EQ(sh.run_script("unsetopt aliases\njfsh_ax hi\nsetopt aliases\njfsh_ax back\n").out, "back\n");
}

TEST(Alias, ListingAndUnalias) {
  Shell sh;
  sh.run("alias q=\"it's\" r='a b'; alias -g G=x; alias -s txt=cat");
  // run-help and which-command are there from the start, as in zsh.
  EXPECT_EQ(out(sh, "alias"), "G=x\nq='it'\\''s'\nr='a b'\nrun-help=man\nwhich-command=whence\n");
  EXPECT_EQ(out(sh, "alias -g; alias -s"), "G=x\ntxt=cat\n");
  // zsh's alias -L lists the regular and global aliases, not the suffix ones.
  EXPECT_EQ(out(sh, "alias -L"), "alias -g G=x\nalias q='it'\\''s'\nalias r='a b'\n"
                                 "alias run-help=man\nalias which-command=whence\n");
  EXPECT_EQ(out(sh, "alias q; alias -m 'r*'"), "q='it'\\''s'\nr='a b'\nrun-help=man\n");
  EXPECT_EQ(sh.run("alias nosuch").rc, 1);
  // Quoted: a global alias expands anywhere, in unalias's arguments too.
  auto r = sh.run("unalias 'G' nosuch");
  EXPECT_EQ(r.err, "jfsh:unalias:1: no such hash table element: nosuch\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "unalias -s txt; unalias -m 'q*'; alias; alias -s"),
            "r='a b'\nrun-help=man\nwhich-command=whence\n");
  EXPECT_EQ(out(sh, "unalias -a; alias"), "");
}

// ---- whence, which, type, command -v, hash --------------------------------------

TEST(Whence, Styles) {
  Shell sh;
  sh.run("f() { :; }; alias ll='ls -l'");
  str ls = out(sh, "command -v ls");
  ASSERT_FALSE(ls.empty());
  ls.pop_back();
  EXPECT_EQ(out(sh, "whence ll f echo if ls; whence nosuch; echo rc=$?"),
            "ls -l\nf\necho\nif\n" + ls + "\nrc=1\n");
  auto r = sh.run("whence -v ll f echo if ls nosuch");
  EXPECT_EQ(r.out, "ll is an alias for ls -l\nf is a shell function from jfsh\n"
                   "echo is a shell builtin\nif is a reserved word\nls is " + ls + "\nnosuch not found\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "type echo"), "echo is a shell builtin\n");
  EXPECT_EQ(out(sh, "whence -c ll f echo if"),
            "ll: aliased to ls -l\nf () {\n\t:\n}\necho: shell built-in command\nif: shell reserved word\n");
  EXPECT_EQ(out(sh, "which echo nosuch; echo rc=$?"), "echo: shell built-in command\nnosuch not found\nrc=1\n");
  EXPECT_EQ(out(sh, "whence -w ll f echo if ls nosuch noglob '[['"),
            "ll: alias\nf: function\necho: builtin\nif: reserved\nls: command\nnosuch: none\n"
            "noglob: builtin\n[[: reserved\n");
  EXPECT_EQ(out(sh, "command -v ll f echo if"), "alias ll='ls -l'\nf\necho\nif\n");
  EXPECT_EQ(out(sh, "command -V echo"), "echo is a shell builtin\n");
  EXPECT_EQ(out(sh, "whence -p echo | grep -c /echo"), "1\n");
  EXPECT_EQ(out(sh, "whence -f f"), "f () {\n\t:\n}\n");
  EXPECT_EQ(out(sh, "alias -g G=x; whence -v G"), "G is a global alias for x\n");
}

TEST(Hash, CommandTable) {
  Shell sh;
  EXPECT_EQ(out(sh, "hash -r; hash foo=/bin/ls; hash"), "foo=/bin/ls\n");
  EXPECT_EQ(out(sh, "hash -r; hash | wc -l | tr -d ' '"), "0\n");
  auto r = sh.run("hash nosuchcmd");
  EXPECT_EQ(r.err, "jfsh:hash:1: no such command: nosuchcmd\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(out(sh, "hash -r; hash sh; hash | cut -d= -f1"), "sh\n");
  EXPECT_EQ(out(sh, "rehash; hash"), "");
  // A hashed path is what runs.
  EXPECT_EQ(out(sh, "hash -r; hash zzecho=/bin/echo; whence zzecho"), "/bin/echo\n");
}

// ---- ulimit, umask, times ------------------------------------------------------

TEST(Ulimit, ShowsAndSetsLimits) {
  struct rlimit saved{};
  ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &saved), 0);
  Shell sh;
  EXPECT_EQ(out(sh, "ulimit -n 200; ulimit -n"), "200\n");
  EXPECT_EQ(out(sh, "ulimit -Sn"), "200\n");
  auto r = sh.run("ulimit -a");
  EXPECT_NE(r.out.find("-n: file descriptors                200\n"), str::npos);
  EXPECT_NE(r.out.find("-t: cpu time (seconds)              "), str::npos);
  if (saved.rlim_max != RLIM_INFINITY) {
    r = sh.run("ulimit -n " + s::to_string(saved.rlim_max + 1));
    EXPECT_EQ(r.err, "jfsh:ulimit:1: value exceeds hard limit\n");
  }
  EXPECT_EQ(sh.run("ulimit -Z").err, "jfsh:ulimit:1: bad option: -Z\n");
  EXPECT_EQ(out(sh, "ulimit -t -n"), "-t: cpu time (seconds)              " +
            out(sh, "ulimit -t") + "-n: file descriptors                200\n");
  ::setrlimit(RLIMIT_NOFILE, &saved);
}

TEST(Umask, OctalAndSymbolic) {
  mode_t saved = ::umask(022);
  Shell sh;
  EXPECT_EQ(out(sh, "umask; umask -S"), "022\nu=rwx,g=rx,o=rx\n");
  EXPECT_EQ(out(sh, "umask 027; umask; umask -S"), "027\nu=rwx,g=rx,o=\n");
  EXPECT_EQ(out(sh, "umask u=rwx,g=rx,o=; umask; umask g+w; umask; umask a-x; umask"),
            "027\n007\n0117\n");
  auto r = sh.run("umask 99");
  EXPECT_EQ(r.err, "jfsh:umask:1: bad umask\n");
  EXPECT_EQ(r.rc, 1);
  ::umask(saved);
}

TEST(Times, PrintsFourTimes) {
  Shell sh;
  str o = out(sh, "times");
  EXPECT_TRUE(s::regex_match(o, s::regex(R"(\d+m\d+\.\d\ds \d+m\d+\.\d\ds\n\d+m\d+\.\d\ds \d+m\d+\.\d\ds\n)")))
      << o;
}

// ---- functions, autoload, trap listing ---------------------------------------------

TEST(Functions, PrintsDefinitionsAsZshDoes) {
  Shell sh;
  sh.run(
      "f() { echo hi; ls | wc -l && echo a || echo b; x=1 y=(a b) cmd >out 2>&1 <in; "
      "if true; then echo t; elif false; then :; else echo e; fi; for i in 1 2; do echo $i; done; "
      "for ((i=0;i<3;i++)) { echo $i }; while true; do break; done; "
      "case $x in a|b) echo ab ;; c) echo c ;& *) ;; esac; (cd /; ls); { echo g; }; "
      "repeat 3 echo r; [[ -n $x && $y == a* ]]; (( x++ )); sleep 1 & ; g() { echo inner; }; "
      "select s in a b; do break; done; { a } always { b }; local z=3; ! true; echo \"q $x\" 's' }");
  EXPECT_EQ(out(sh, "functions f"),
            "f () {\n"
            "\techo hi\n"
            "\tls | wc -l && echo a || echo b\n"
            "\tx=1 y=(a b) cmd > out 2>&1 < in\n"
            "\tif true\n\tthen\n\t\techo t\n\telif false\n\tthen\n\t\t:\n\telse\n\t\techo e\n\tfi\n"
            "\tfor i in 1 2\n\tdo\n\t\techo $i\n\tdone\n"
            "\tfor ((i=0; i<3; i++)) do\n\t\techo $i\n\tdone\n"
            "\twhile true\n\tdo\n\t\tbreak\n\tdone\n"
            "\tcase $x in\n\t\t(a | b) echo ab ;;\n\t\t(c) echo c ;&\n\t\t(*)  ;;\n\tesac\n"
            "\t(\n\t\tcd /\n\t\tls\n\t)\n"
            "\t{\n\t\techo g\n\t}\n"
            "\trepeat 3\n\tdo\n\t\techo r\n\tdone\n"
            "\t[[ -n $x && $y == a* ]]\n"
            "\t(( x++ ))\n"
            "\tsleep 1 &\n"
            "\tg () {\n\t\techo inner\n\t}\n"
            "\tselect s in a b\n\tdo\n\tbreak\n\tdone\n"
            "\t{\n\t\ta\n\t} always {\n\t\tb\n\t}\n"
            "\tlocal z=3 \n"
            "\t! true\n"
            "\techo \"q $x\" 's'\n"
            "}\n");
}

TEST(Functions, HereDocumentsListingAndMatching) {
  Shell sh;
  sh.run("h() { cat <<EOF >out\nx $y\nEOF\necho after; }");
  EXPECT_EQ(out(sh, "functions h"), "h () {\n\tcat <<EOF > out\nx $y\nEOF\n\techo after\n}\n");
  sh.run("unset -f h; g() { :; }; f() { case $x in (a) echo 1; echo 2 ;; esac; }");
  EXPECT_EQ(out(sh, "functions"),
            "f () {\n\tcase $x in\n\t\t(a) echo 1\n\t\t\techo 2 ;;\n\tesac\n}\ng () {\n\t:\n}\n");
  EXPECT_EQ(out(sh, "functions +"), "f\ng\n");
  EXPECT_EQ(out(sh, "functions -m '[g]'"), "g () {\n\t:\n}\n");
  EXPECT_EQ(out(sh, "typeset -f g"), "g () {\n\t:\n}\n");
  EXPECT_EQ(sh.run("functions nosuch").rc, 1);
}

TEST(Autoload, LoadsFromFpath) {
  Shell sh;
  TempDir t;
  str d = real(t.path);
  t.file("af", "echo body-of-af \"$@\"\n", RW);
  t.file("kf", "kf() { echo ksh-style $1; }\n", RW);
  EXPECT_EQ(out(sh, "fpath=(" + d + "); autoload af kf; functions af"),
            "af () {\n\t# undefined\n\tbuiltin autoload -X\n}\n");
  EXPECT_EQ(out(sh, "af 1 2; kf 3; kf 4"), "body-of-af 1 2\nksh-style 3\nksh-style 4\n");
  EXPECT_EQ(out(sh, "whence -v af"), "af is a shell function from " + d + "/af\n");
  EXPECT_EQ(out(sh, "functions af"), "af () {\n\techo body-of-af \"$@\"\n}\n");
  auto r = sh.run("autoload -U zz; zz; echo rc=$?");
  EXPECT_EQ(r.err, "jfsh:1: zz: function definition file not found\n");
  EXPECT_EQ(r.out, "rc=1\n");
  // autoload /path/name loads from that file.
  t.file("other", "echo other-file\n", RW);
  EXPECT_EQ(out(sh, "autoload " + d + "/other; other"), "other-file\n");
}

TEST(Trap, ListsTrapFunctions) {
  Shell sh;
  EXPECT_EQ(out(sh, "TRAPUSR1() { echo x; }; trap 'echo y' USR2; trap"),
            "TRAPUSR1 () {\n\techo x\n}\ntrap -- 'echo y' USR2\n");
  EXPECT_EQ(out(sh, "unset -f TRAPUSR1; trap"), "trap -- 'echo y' USR2\n");
}

// ---- fc, history, r ------------------------------------------------------------------

TEST(History, ListsAndReruns) {
  Shell sh;
  HistoryManager hist{HistOptions{}};
  hist.add("echo a");
  hist.add("echo b");
  hist.add("ls x");
  sh.ctx.history = &hist;
  // An interactive shell's history, with a line being run (zsh's curline).
  sh.opts.assign(OPT_INTERACTIVE, true);
  EXPECT_EQ(out(sh, "fc -l"), "    1  echo a\n    2  echo b\n    3  ls x\n");
  EXPECT_EQ(out(sh, "history -2"), "    2  echo b\n    3  ls x\n");
  EXPECT_EQ(out(sh, "fc -ln 1 2"), "echo a\necho b\n");
  EXPECT_EQ(out(sh, "fc -lr 1 2"), "    2  echo b\n    1  echo a\n");
  EXPECT_EQ(out(sh, "fc -l echo"), "    2  echo b\n    3  ls x\n");
  // The command run again is shown on stderr and added to the history
  // (zsh's stuff()); an `old=new` that applies nowhere stops it (fclist).
  // As the interactive loop runs them: each line is in the history first,
  // and fc's string search starts below it (hcomsearch).
  auto line = [&](const str& cmd) {
    sh.ctx.hist_line = hist.add(cmd);
    auto res = sh.run(cmd);
    sh.ctx.hist_line = 0;
    return res;
  };
  auto r = line("fc -s a=Z 1");
  EXPECT_EQ(r.out + r.err, "Z\necho Z\n");
  EXPECT_EQ(hist.entries().back().text, "echo Z");
  EXPECT_EQ(line("r b=B echo").err, "jfsh:fc:1: no substitutions performed\n");
  EXPECT_EQ(line("r Z=Y echo").out, "Y\n");
  EXPECT_EQ(line("fc -e - 2").out, "b\n");
  EXPECT_EQ(sh.run("fc -l 99").err, "jfsh:fc:1: no such event: 99\n");
  sh.ctx.history = nullptr;
  // As zsh -c, whose history is empty.
  EXPECT_EQ(sh.run("history").err, "jfsh:fc:1: no such event: 1\n");
}

// ---- builtins that need later milestones ---------------------------------------

// zpty was a "not implemented" stub until zsh/zpty (M11) took it over: as
// in zsh, it is there once the module is loaded.
TEST(Unimplemented, ZptyComesFromItsModule) {
  Shell sh;
  EXPECT_EQ(sh.run("whence -w zpty").out, "zpty: none\n");
  EXPECT_EQ(sh.run("zmodload zsh/zpty; whence -w zpty").out, "zpty: builtin\n");
}

// ---- parser fixes found on the way ----------------------------------------------

TEST(Parse, AsyncThenSemicolonAndKeywordTargets) {
  Shell sh;
  TempDir t;
  str d = real(t.path);
  EXPECT_EQ(out(sh, "true & ; echo x; wait"), "x\n");
  EXPECT_EQ(out(sh, "echo hi >" + d + "/in; cat <" + d + "/in"), "hi\n");
  CwdGuard g;
  EXPECT_EQ(out(sh, "cd " + d + "; echo kw > in; cat < in"), "kw\n");
}

// ---- M15c: shell features compsys needs ------------------------------------------

// typeset -H: listings show the name only (M15c).
TEST(Builtins15c, TypesetHHidesTheValue) {
  Shell sh;
  EXPECT_EQ(out(sh, "typeset -H x=1; echo $x; typeset -p x; typeset -H; echo ${(t)x}"),
            "1\ntypeset x\nx\nscalar-hideval\n");
}

// typeset -T: the array holds the value, the scalar joins it.
TEST(Builtins15c, TypesetTTiesAScalarAndAnArray) {
  Shell sh;
  EXPECT_EQ(out(sh, "typeset -T FOO foo; foo=(a b); echo $FOO; FOO=x:y; echo $foo[2]; "
                "typeset -T BAR bar=(1 2) ';'; echo $BAR ${(t)bar} ${(t)BAR}"),
            "a:b\ny\n1;2 array-tied scalar-tied\n");
}

TEST(Builtins15c, TypesetTInAFunctionIsLocal) {
  Shell sh;
  EXPECT_EQ(out(sh, "f() { typeset -T cc=\"a:b:c\" ccarr; ccarr[2]=X; echo $cc; }; f; "
                "echo \"[$cc]\""),
            "a:X:c\n[]\n");
}

// local OPTIND starts at 0 and gives the value back.
TEST(Builtins15c, LocalKeepsASpecialSpecial) {
  Shell sh;
  EXPECT_EQ(out(sh, "OPTIND=5; f() { local OPTIND; echo \"[$OPTIND]\"; }; f; "
                "echo $OPTIND"),
            "[0]\n5\n");
}

TEST(Builtins15c, GetoptsClustersAndArguments) {
  Shell sh;
  EXPECT_EQ(out(sh, "t() { local o; while getopts \"ab:c\" o \"$@\"; "
                "do echo \"$o ${OPTARG-} $OPTIND\"; done; echo end $OPTIND; }; "
                "t -a -b val -ca x"),
            "a  1\nb val 4\nc  4\na  4\nend 5\n");
}

TEST(Builtins15c, GetoptsQuietReportsInTheName) {
  Shell sh;
  EXPECT_EQ(out(sh, "t() { local o; while getopts \":ab:\" o \"$@\"; "
                "do echo \"$o [$OPTARG]\"; done; }; t -x -b"),
            "? [x]\n: [b]\n");
}

TEST(Builtins15c, GetoptsPlusOptionsAndDashDash) {
  Shell sh;
  EXPECT_EQ(out(sh, "t() { local o; while getopts \"ab\" o \"$@\"; do echo \"$o\"; "
                "done; echo $OPTIND; }; t +a -- -b"),
            "+a\n3\n");
}

// set -A name: the rest are values, even -x.
TEST(Builtins15c, SetAStopsAtTheArrayName) {
  Shell sh;
  EXPECT_EQ(out(sh, "set -A arr -J x -t; echo $arr; set -sA b c a; echo $b"),
            "-J x -t\na c\n");
}

TEST(Builtins15c, Unfunction) {
  Shell sh;
  EXPECT_EQ(out(sh, "f() { :; }; unfunction f; whence -w f; "
                "unfunction nope 2>/dev/null; echo $?"),
            "f: none\n1\n");
}

TEST(Builtins15c, EnableDisableFunctions) {
  Shell sh;
  EXPECT_EQ(out(sh, "disable -f nope 2>/dev/null; echo $?; f() { echo f; }; "
                "disable -f f; f 2>/dev/null; echo $?; enable -f f; f"),
            "1\n127\nf\n");
}

// 2=x sets $2.
TEST(Builtins15c, PositionalParameterAssignment) {
  Shell sh;
  EXPECT_EQ(out(sh, "set -- a b; 2=X; echo $@; 4=Y; echo $# \"$@\"; 1+=z; echo $1"),
            "a X\n4 a X  Y\naz\n");
}

TEST(Builtins15c, ArgvIsThePositionalParameters) {
  Shell sh;
  EXPECT_EQ(out(sh, "argv=(--x a b); argv[(r)--x]=(); echo $argv $#"),
            "a b 2\n");
}

// ---- M7 review ---------------------------------------------------------------

TEST(BuiltinsM7Review, BuiltinsAsZshC) {
  // Expected stdout and stderr from zsh 5.9 -f -c (stable over three runs),
  // its "zsh:cmd:1: msg" as "jfsh:cmd:1: msg".  Each runs in a fresh shell;
  // the directory ones in a subshell of a scratch directory.
  struct Case {
    const char* script;
    const char* out;
    const char* err;
  };
  const Case cases[] = {
    {"typeset -a x; typeset -p x; typeset -A h; typeset -p h",
     "typeset -a x=(  )\ntypeset -A h=( )\n",
     ""},
    {"x=1; typeset x; typeset -a y=(1 2); typeset y",
     "x=1\ny=( 1 2 )\n",
     ""},
    {"f() { typeset -g g=1; local l=2; typeset -p g l; }; f",
     "typeset -g g=1\ntypeset l=2\n",
     ""},
    {"typeset -xr x=5; typeset -p x; typeset -ir i=5; typeset -p i",
     "export -r x=5\ntypeset -ir i=5\n",
     ""},
    {"typeset -i 16 n=255; typeset -p n; typeset -lu c=Ab; typeset"
     " -p c",
     "typeset -i16 n=255\ntypeset c=Ab\n",
     ""},
    {"typeset -a a=(1 '' 'x y'); typeset -p1 a",
     "typeset -a a=(\n  1\n  ''\n  'x y'\n)\n",
     ""},
    {"typeset x=$'\\e[0m'; typeset -p x; typeset y=$'a\\x80b'; types"
     "et -p y",
     "typeset x=$'\\C-[[0m'\ntypeset y=$'a\\M-\\C-@b'\n",
     ""},
    {"typeset x=1; typeset -a x; typeset -p x; typeset -a y=(1); t"
     "ypeset +a y; typeset -p y",
     "typeset -a x=(  )\ntypeset y=''\n",
     ""},
    {"readonly r=1; typeset +r r; r=2; echo $r",
     "2\n",
     ""},
    {"typeset x+=a; echo after",
     "",
     "jfsh:typeset:1: not valid in this context: x+\n"},
    {"typeset -a arr; typeset arr+=(1); echo after",
     "",
     "jfsh:typeset:1: not valid in this context: arr+\n"},
    {"typeset -A h=(a); echo after",
     "",
     "jfsh:1: bad set of key/value pairs for associative array\n"},
    {"f() { local x=1; unset x; typeset -p x; echo st $?; }; f",
     "st 0\n",
     ""},
    {"typeset -p HISTCMD; echo st $?",
     "st 0\n",
     ""},
    {"typeset -z; echo st $?",
     "st 0\n",
     ""},
    {"export -n x; echo st $?",
     "st 1\n",
     "jfsh:export:1: bad option: -n\n"},
    {"abc=1 abd=2; typeset -m 'ab*'",
     "abc=1\nabd=2\n",
     ""},
    {"unset; echo st $?",
     "st 1\n",
     "jfsh:unset:1: not enough arguments\n"},
    {"unset 1x; echo after",
     "",
     "jfsh:unset:1: 1x: invalid parameter name\n"},
    {"readonly r=1; unset r; echo after",
     "",
     "jfsh:1: read-only variable: r\n"},
    {"set -o nosuch; echo after",
     "",
     "jfsh:set:1: no such option: nosuch\n"},
    {"set -Q; echo after",
     "after\n",
     ""},
    {"set -n; echo not run",
     "",
     ""},
    {"unsetopt exec; echo not run",
     "",
     ""},
    {"echo -e -E 'a\\tb'; echo -E -e 'a\\tb'; echo - - a",
     "a\tb\na\tb\n- a\n",
     ""},
    {"echo '\\E|\\q|\\101|\\0101|\\x41'",
     "\\E|\\q|\\101|A|A\n",
     ""},
    {"print '\\E|\\q|\\101|\\0101|\\M-a|\\C-a|\\C-?|\\x41|\\08' | od -An -c | t"
     "r -d ' \\n'; print",
     "033|q|A|\\b1|341|001|177|A|\\08\\n\n",
     ""},
    {"print 'a\\c' b; echo",
     "a\n",
     ""},
    {"print -n -l a 'b\\c' c; echo",
     "a\nb\n",
     ""},
    {"print -v 1x a; echo after",
     "",
     "jfsh:1: not an identifier: 1x\n"},
    {"print -lv x a b; echo \"[$x]\"",
     "[a\nb\n]\n",
     ""},
    {"print -u 9 x; echo st $?",
     "st 1\n",
     "jfsh:print:1: bad file number: 9\n"},
    {"print -p x; echo st $?",
     "st 1\n",
     "jfsh:print:1: -p: no coprocess\n"},
    {"print -C 0 a; echo st $?; print -C x a; echo st $?",
     "st 1\nst 1\n",
     "jfsh:print:1: invalid number of columns: 0\njfsh:print:1: numbe"
     "r expected after -C: x\n"},
    {"print -C 2 -a a b c | sed 's/$/|/'",
     "a  b|\nc  |\n",
     ""},
    {"print -c a b c",
     "a\nb\nc\n",
     ""},
    {"print -x 0 a; echo st $?",
     "st 1\n",
     "jfsh:print:1: positive integer expected after -x: 0\n"},
    {"printf '%q\\n' 'a b' \"it's\" '' $'\\n' $'\\t' $'\\e' '*' '$x' '~a"
     "' 'a~' 'a=b' '=a' '!'",
     "a\\ b\nit\\'s\n''\n$'\\n'\n$'\\t'\n$'\\033'\n\\*\n\\$x\n\\~a\na~\na=b\n\\=a\n!\n",
     ""},
    {"printf '%q\\n' $'\\x80' $'\\x01'",
     "$'\\200'\n$'\\001'\n",
     ""},
    {"printf '%c|%5c|%c|\\n' abc x '' | od -An -tx1 | tr -d ' \\n'; print",
     "617c20202020787c007c0a\n",
     ""},
    {"printf '%5.2s|%-4s|\\n' éèà ab",
     "   éè|ab  |\n",
     ""},
    {"printf '%2$s\\n' a; echo st $?",
     "st 1\n",
     "jfsh:printf:1: 2: argument specifier out of range\n"},
    {"printf '%0$s\\n' a; echo st $?",
     "st 1\n",
     "jfsh:printf:1: %0$: invalid directive\n"},
    {"printf '%ld %lld\\n' 1 2; echo st $?",
     "1 st 1\n",
     "jfsh:printf:1: %ll: invalid directive\n"},
    {"printf '%5'; echo st $?",
     "st 1\n",
     "jfsh:printf:1: %5: invalid directive\n"},
    {"printf '%a\\n' 1; echo st $?",
     "st 1\n",
     "jfsh:printf:1: %a: invalid directive\n"},
    {"printf '%d\\n' 12abc; echo st $?",
     "0\nst 1\n",
     "jfsh:1: bad math expression: operator expected at `abc'\n"},
    {"printf '%b|\\n' '\\101|\\0101|\\q|\\E'",
     "\\101|A|\\q|\\E|\n",
     ""},
    {"echo 'a,b,,' | IFS=, read -A arr; typeset -p arr",
     "typeset -a arr=( a b '' '' )\n",
     ""},
    {"echo '' | read -A arr; typeset -p arr",
     "typeset -a arr=( '' )\n",
     ""},
    {"echo ' a  b ' | read -A arr; typeset -p arr",
     "typeset -a arr=( a b '' )\n",
     ""},
    {"printf 'a \\\\ \\n' | read x y; echo \"[$x][$y]\"",
     "[a][]\n",
     ""},
    {"echo 'a::b' | IFS=: read x y; echo \"[$x][$y]\"",
     "[a][:b]\n",
     ""},
    {"echo 'a b' | read -A x y; echo st $?",
     "st 1\n",
     "jfsh:read:1: only one array argument allowed\n"},
    {"read -k x </dev/null; echo st $?",
     "st 1\n",
     "not interactive and can't open terminal\n"},
    {"( mkdir -p d/a; cd d; cd -x; echo st $?; mkdir -- -x; cd -x;"
     " echo ${PWD##*/} )",
     "st 1\n-x\n",
     "jfsh:cd:1: no such file or directory: -x\n"},
    {"( mkdir -p d/a; cd d; chpwd() { echo hook ${PWD##*/}; }; cd "
     "a; cd .; cd -q ..; echo ${PWD##*/} )",
     "hook a\nhook a\nd\n",
     ""},
    {"( mkdir -p d/a; cd d; chpwd_functions=(f); f() { echo f; }; "
     "cd a )",
     "f\n",
     ""},
    {"( mkdir -p d/a d/b; cd d; dirstack=($PWD/a $PWD/b); dirs -lv"
     " | sed 's#/.*/##'; popd >/dev/null; echo ${PWD##*/} )",
     "0\td\n1\ta\n2\tb\na\n",
     ""},
    {"( mkdir -p d; cd d; pushd; echo st $? )",
     "st 0\n",
     ""},
    {"( mkdir -p d/a; cd d; setopt autopushd pushdignoredups; cd a"
     "; cd ..; cd a; cd ..; print -l $dirstack | sed 's#.*/##' )",
     "a\n",
     ""},
    {"( mkdir -p d/a d/b d/c; cd d; DIRSTACKSIZE=2; pushd a >/dev/"
     "null; pushd ../b >/dev/null; pushd ../c >/dev/null; print -l"
     " $dirstack | sed 's#.*/##' )",
     "b\n",
     ""},
    {"( mkdir -p d/x/sub; cd d; setopt posixcd; cdpath=($PWD/x); c"
     "d sub | sed 's#.*/##' )",
     "sub\n",
     ""},
    {"pwd a; echo st $?",
     "st 1\n",
     "jfsh:pwd:1: too many arguments\n"},
    {"eval -- echo x",
     "x\n",
     ""},
    {"eval 'return 5'; echo after",
     "",
     ""},
    {"f() { eval 'return 5'; echo no; }; f; echo $?",
     "5\n",
     ""},
    {". /dev/null; echo st $?",
     "st 0\n",
     ""},
    {"autoload foo; autoload -Uz bar; functions foo bar",
     "foo () {\n\t# undefined\n\tbuiltin autoload -X\n}\nbar () {\n\t# und"
     "efined\n\tbuiltin autoload -XUz\n}\n",
     ""},
    {"autoload -X; echo after",
     "",
     "jfsh:autoload:1: bad autoload\n"},
    {"f() { autoload -X; }; f 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"f() { echo a; }; functions -x 2 f; functions -x0 f",
     "f () {\n  echo a\n}\nf () {\necho a\n}\n",
     ""},
    {"whence -v typeset in; whence -w end always",
     "typeset is a reserved word\nin not found\nend: reserved\nalways"
     ": none\n",
     ""},
    {"f() { :; }; whence -vf f",
     "f () {\n\t:\n}\n",
     ""},
    {"whence; echo st $?; command -v; echo st $?",
     "st 1\nst 1\n",
     ""},
    {"command -x; echo st $?",
     "st 127\n",
     "jfsh:1: command not found: -x\n"},
    {"alias -L a=b c; echo st $?; alias a",
     "st 1\n",
     ""},
    {"alias -gs a=b; echo st $?",
     "st 1\n",
     "jfsh:alias:1: illegal combination of options\n"},
    {"alias -s txt=cat; alias -L a1 txt; alias a1=b '=x=1'; echo a"
     "fter",
     "",
     "jfsh:1: bad assignment\n"},
    {"( ulimit -c 0 -n 256; ulimit -c -n; ulimit -c hard; ulimit -"
     "c soft; echo st $? )",
     "-c: core file size (blocks)         0\n-n: file descriptors  "
     "              256\nst 1\n",
     "jfsh:ulimit:1: invalid number: soft\n"},
    {"ulimit -a -c; echo st $?",
     "st 1\n",
     "jfsh:ulimit:1: no limits allowed with -a\n"},
    {"ulimit -N 4 -N4 | wc -l | tr -d ' '; ulimit -N 0 -t -N 0 | w"
     "c -l | tr -d ' '",
     "1\n1\n",
     ""},
    {"( umask 022; umask a-w; umask; umask =; umask; umask 0; umas"
     "k )",
     "0222\n0777\n000\n",
     ""},
    {"( umask u=q; echo st $?; umask abc; echo st $?; umask 1 2; e"
     "cho st $?; umask -x; echo st $? )",
     "st 1\nst 1\nst 1\nst 1\n",
     "jfsh:umask:1: bad symbolic mode permission: q\njfsh:umask:1: ba"
     "d symbolic mode operator: b\njfsh:umask:1: too many arguments\n"
     "jfsh:umask:1: bad option: -x\n"},
    {"times x; echo st $?",
     "st 1\n",
     "jfsh:times:1: too many arguments\n"},
    {"history; echo st $?",
     "st 1\n",
     "jfsh:fc:1: no such event: 1\n"},
    {"fc -W /dev/null; echo st $?",
     "st 0\n",
     ""},
    // (Commands of their own: where /bin/ls leads varies.)
    {"( mkdir r b; : > r/x; chmod +x r/x; ln -s $PWD/r/x b/l; ln -s l b/m; PATH=$PWD/b:$PA"
     "TH; whence -S m | sed \"s#$PWD#P#g\"; whence -s m | sed \"s#$PWD#P#g\" )",
     "P/b/m -> P/b/l -> P/r/x\nP/b/m -> P/r/x\n",
     ""},
    {"( mkdir r b c; : > r/x; chmod +x r/x; ln -s $PWD/r/x c/l; ln -s ../c/l b/m; PATH=$P"
     "WD/b:$PATH; whence -S m | sed \"s#$PWD#P#g\" )",
     "P/b/m -> P/b/../c/l -> P/r/x\n",
     ""},
    {"( mkdir r; : > r/x; chmod +x r/x; PATH=$PWD/r; whence -S x | /usr/bin/sed \"s#$PWD#P#g"
     "\"; whence -s x | /usr/bin/sed \"s#$PWD#P#g\" )",
     "P/r/x\nP/r/x -> P/r/x\n",
     ""},
    {"f() { autoload -X x; echo rc $?; }; f 2>/dev/null; echo next",
     "rc 1\nnext\n",
     ""},
    {"f() { autoload -X a b; echo rc $?; }; f 2>/dev/null; echo ne"
     "xt",
     "rc 1\nnext\n",
     ""},
    {"( mkdir fd; echo 'echo from dir $1' > fd/f; f() { autoload -"
     "X $PWD/fd; }; f a; echo next )",
     "from dir a\nnext\n",
     ""},
    {"set -o nosuch -o >/dev/null; echo rc $?; echo next",
     "",
     "jfsh:set:1: no such option: nosuch\n"},
    {"set +o nosuch -o | head -2",
     "set +o noaliases\nset +o aliasfuncdef\n",
     "jfsh:set:1: no such option: nosuch\n"},
    {"a=(1); set +A | grep \"^a\"",
     "a\nargv\n",
     ""},
    {"print -cv v a b; echo \"[$v]\"",
     "[a\nb\n]\n",
     ""},
    {"print -C2 -v w a b c; echo \"[$w]\"",
     "[a  c\nb\n]\n",
     ""},
    {"command - echo hi; echo $?",
     "127\n",
     "jfsh:1: command not found: -\n"},
    {"command nocorrect echo hi; echo $?",
     "127\n",
     "jfsh:1: command not found: nocorrect\n"},
    {"unset -m \"nosuch*\"; echo $?",
     "1\n",
     ""},
    {"x=1; unset -m \"x*\" \"nosuch*\"; echo $?",
     "0\n",
     ""},
    {"read -E b c <<< \"x y\"; echo \"[$b][$c]\"",
     "x\ny\n[x][y]\n",
     ""},
    {"read -e b c <<< \"x y  z\"; echo \"[$b][$c]\"",
     "x\ny  z\n[][]\n",
     ""},
    {"read -E -A a <<< \"x y\"; echo ${#a}",
     "x\ny\n2\n",
     ""},
    {"r; echo rc $?",
     "rc 1\n",
     "jfsh:fc:1: current history line would recurse endlessly, abor"
     "ted\n"},
    {"r foo; history 5; fc -l 3 4",
     "",
     "jfsh:fc:1: event not found: foo\njfsh:fc:1: no such event: 5\njfsh:fc:1"
     ": no events in that range\n"},
    {"autoload -U g; autoload g; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -XU\n}\n",
     ""},
    {"autoload -Uz g; autoload +U g; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -Xz\n}\n",
     ""},
    {"autoload -U g; autoload -z g; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -XUz\n}\n",
     ""},
    {"autoload -z g; autoload -k g; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -Xk\n}\n",
     ""},
    {"fc -l -1; fc -l -3 -2; fc -l 0 0; fc -l 3 3; fc -l -0; fc -l"
     " 3 4",
     "",
     "jfsh:fc:1: no such event: 0\njfsh:fc:1: no such event: 0\njfsh:fc:1"
     ": no such event: 0\njfsh:fc:1: no such event: 3\njfsh:fc:1: ev"
     "ent not found: -0\njfsh:fc:1: no events in that range\n"},
    {"setopt posixbuiltins; command nocorrect echo hi; echo $?",
     "127\n",
     "jfsh:1: command not found: nocorrect\n"},
    {"noglob nocorrect echo hi; echo $?",
     "127\n",
     "jfsh:1: command not found: nocorrect\n"},
    {"readonly zzr=1; unset -m \"zz*\"; echo rc $?",
     "",
     "jfsh:1: read-only variable: zzr\n"},
    {"g() { autoload -X; }; g 2>/dev/null; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -X\n}\n",
     ""},
    {"nocorrect nocorrect echo hi; echo $?",
     "hi\n0\n",
     ""},
    {"nocorrect x=1; echo $x",
     "1\n",
     ""},
    {"x=1 nocorrect y=2; echo $x $y",
     "1 2\n",
     ""},
    {"autoload -kz g; echo $?",
     "1\n",
     "jfsh:autoload:1: invalid option(s)\n"},
    {"( mkdir d; print 'echo outer; g() { echo inner }' > d/g; fpa"
     "th=($PWD/d); autoload -k g; g; g )",
     "outer\ninner\ninner\n",
     ""},
    {"( mkdir d; print 'echo outer; g() { echo inner }' > d/g; fpa"
     "th=($PWD/d); setopt kshautoload; autoload -z g; g; g )",
     "outer\ninner\n",
     ""},
    {"( mkdir d; print 'echo outer; g() { echo inner }' > d/g; fpa"
     "th=($PWD/d); autoload g; g; g )",
     "outer\ninner\n",
     ""},
    {"( mkdir d; print 'foo' > d/g; fpath=($PWD/d); alias foo='ech"
     "o aliased'; autoload -U g; g 2>/dev/null; echo st $? )",
     "st 127\n",
     ""},
    {"( mkdir d; print 'foo' > d/g; fpath=($PWD/d); alias foo='ech"
     "o aliased'; autoload g; g )",
     "aliased\n",
     ""},
    {"( mkdir d; print 'echo body' > d/g; fpath=($PWD/d); function"
     "s -u g; g )",
     "body\n",
     ""},
    {"autoload -U g h; unfunction -m 'g*'; functions",
     "h () {\n\t# undefined\n\tbuiltin autoload -XU\n}\n",
     ""},
    {"autoload -U g h; unset -fm 'g*'; functions",
     "h () {\n\t# undefined\n\tbuiltin autoload -XU\n}\n",
     ""},
    {"unfunction -m 'zz*'; echo $?",
     "1\n",
     ""},
    {"autoload -Uz g; disable -f g; functions g; echo $?",
     "1\n",
     ""},
    {"typeset -fu g; echo $?; functions g",
     "0\ng () {\n\t# undefined\n\tbuiltin autoload -X\n}\n",
     ""},
    {"g(){ echo hi }; typeset -fu g; echo $?",
     "0\n",
     ""},
    {"functions -uz g; echo $?; functions g",
     "0\ng () {\n\t# undefined\n\tbuiltin autoload -Xz\n}\n",
     ""},
    {"autoload -U /abs/d/g; functions g",
     "g () {\n\t# undefined\n\tbuiltin autoload -XU /abs/d\n}\n",
     ""},
    {"nocorrect",
     "",
     ""},
    {"echo a; nocorrect",
     "a\n",
     ""},
    {"false; { nocorrect }; echo $?",
     "0\n",
     ""},
    {"false; ( nocorrect ); echo $?",
     "0\n",
     ""},
    {"case a in a) nocorrect;; esac; echo $?",
     "0\n",
     ""},
    {"false; eval nocorrect; echo $?",
     "0\n",
     ""},
    {"if true; then nocorrect fi; echo $?",
     "0\n",
     ""},
    {"for i in 1; do nocorrect done; echo $?",
     "0\n",
     ""},
    {"( mkdir d; print 'echo outer $1 $#; g() { echo inner $1; }' "
     "> d/g; fpath=($PWD/d); autoload -k g; g x; g y )",
     "outer x 1\ninner x\ninner y\n",
     ""},
    {"( mkdir d; print 'local v=1; g() { echo inner; }' > d/g; fpa"
     "th=($PWD/d); autoload -k g; g; echo v=$v )",
     "inner\nv=\n",
     ""},
    {"( mkdir d; print 'echo $0; g() { echo inner; }' > d/g; fpath"
     "=($PWD/d); autoload -k g; g )",
     "g\ninner\n",
     ""},
    {"( mkdir d; print 'return 3; g() { :; }' > d/g; fpath=($PWD/d"
     "); autoload -k g; g; echo st $?; echo next )",
     "st 1\nnext\n",
     "jfsh:1: g: function not defined by file\n"},
    {"( mkdir d; print 'echo body $1' > d/g; fpath=($PWD/d); autol"
     "oad -k g; g x; echo st $?; g y; echo st $? )",
     "body x\nst 1\nbody y\nst 1\n",
     "jfsh:1: g: function not defined by file\njfsh:1: g: function not "
     "defined by file\n"},
    {"( mkdir d; print 'echo outer $1; g() { echo inner $1; }' > d"
     "/g; fpath=($PWD/d); g() { autoload -X -k; }; g a b )",
     "outer a\ninner a\n",
     ""},
    {"! nocorrect; echo rc $?",
     "rc 1\n",
     ""},
    {"true; ! nocorrect; echo $?",
     "1\n",
     ""},
    {"eval $'[[ -n x ]] && nocorrect\\necho rc $?'",
     "rc 0\n",
     ""},
    {"while nocorrect; do echo x; break; done",
     "x\n",
     ""},
    {"until nocorrect; do echo x; break; done; echo rc $?",
     "rc 0\n",
     ""},
    {"if nocorrect; then echo y; fi",
     "y\n",
     ""},
    {"false && nocorrect; echo rc $?",
     "rc 1\n",
     ""},
    {"eval $'true || nocorrect\\necho rc $?'",
     "rc 0\n",
     ""},
    {"(setopt errexit; false || nocorrect; echo ok); echo st $?",
     "st 1\n",
     ""},
    {"false; nocorrect",
     "",
     ""},
    {"f() { false; nocorrect }; f; echo rc $?",
     "rc 1\n",
     ""},
    {"f() { echo a; nocorrect }; functions f",
     "f () {\n\techo a\n}\n",
     ""},
    {"f() { ! nocorrect; }; functions f",
     "f () {\n\t!\n}\n",
     ""},
    {"eval 'nocorrect; echo a' 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"eval 'echo a | nocorrect' 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"eval 'false && nocorrect && echo z' 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"eval '{ nocorrect; }' 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"eval 'f() nocorrect' 2>/dev/null; echo st $?",
     "st 1\n",
     ""},
    {"( mkdir d; print -r 'echo out; g() { return 5; }; return 2' "
     "> d/g; fpath=($PWD/d); autoload -k g; g; echo st $? )",
     "out\nst 2\n",
     ""},
    {"( mkdir d; print -r 'echo out; false; g() { echo in; }' > d/"
     "g; fpath=($PWD/d); setopt errexit; autoload -k g; g ); echo "
     "st $?",
     "out\nst 1\n",
     ""},
    {"( mkdir d; print -r 'echo outer; g a; g() { echo inner $1; }"
     "' > d/g; fpath=($PWD/d); FUNCNEST=5; autoload -k g; g first "
     "2>/dev/null; echo st $? )",
     "outer\nouter\nouter\nouter\nouter\n",
     ""},
    {"( mkdir d; print -r 'local x=in; g() { echo x=$x; }' > d/g; "
     "fpath=($PWD/d); autoload -k g; g; echo x=$x )",
     "x=in\nx=\n",
     ""},
    {"( mkdir d; print -r 'trap \"echo exittrap\" EXIT; g() { echo i"
     "n; }' > d/g; fpath=($PWD/d); autoload -k g; g; echo back )",
     "in\nexittrap\nback\n",
     ""},
    {"( mkdir d; print -r 'echo nodef' > d/g; fpath=($PWD/d); auto"
     "load -k g; g; echo st $?; functions g )",
     "nodef\nst 1\ng () {\n\t# undefined\n\tbuiltin autoload -Xk\n}\n",
     "jfsh:1: g: function not defined by file\n"},
    {"( mkdir d; print -r 'return 3; g() { :; }' > d/g; fpath=($PW"
     "D/d); autoload -k g; g; echo st $? )",
     "st 1\n",
     "jfsh:1: g: function not defined by file\n"},
    {"( mkdir d; print -r 'echo outer $1; g() { echo inner $1; }' "
     "> d/g; fpath=($PWD/d); autoload -k g; autoload +X g; functio"
     "ns g; g q )",
     "g () {\n\techo outer $1\n\tg () {\n\t\techo inner $1\n\t}\n\tg \"$@\"\n}\no"
     "uter q\ninner q\n",
     ""},
    {"{ echo a } always { nocorrect; }; echo r$?",
     "a\nr0\n",
     ""},
    {"{ echo a } always { echo b; nocorrect; }; echo r$?",
     "a\nb\nr0\n",
     ""},
    {"eval $'{ echo a } always { nocorrect\\n}; echo r$?'",
     "a\nr0\n",
     ""},
    {"eval '{ nocorrect; } always { echo b }' 2>/dev/null; echo r$"
     "?",
     "r1\n",
     ""},
  };
  // (zsh ran in a UTF-8 locale, where printf's widths count characters.)
  Utf8Ctype utf8;
  TempDir t;
  CwdGuard guard;
  ASSERT_EQ(::chdir(t.path.c_str()), 0);
  str dir = real(t.path);
  for (const auto& c : cases) {
    Shell sh;
    sh.run("cd " + dir);   // for $PWD
    auto r = sh.run(c.script);
    EXPECT_EQ(r.out, c.out) << c.script;
    EXPECT_EQ(r.err, c.err) << c.script;
    for (const auto& e : sf::directory_iterator(t.path)) sf::remove_all(e.path());
  }
}

TEST(BuiltinsM7Review, AFatalErrorEndsAScriptWithOne) {
  // zsh's main loop: a script that an error ended with status 0 exits 1;
  // a -c string keeps 0 (zsh 5.9, `zsh -f file` and `zsh -f -c`).
  for (const char* src : {"true; print -v 1x hi\n", "false; print -v 1x hi\n",
                          "printf -v 1x hi\n", "typeset -A h=(a)\n"}) {
    Shell sh;
    EXPECT_EQ(sh.run_script(src).rc, 1) << src;
    Shell sh2;
    EXPECT_EQ(sh2.run(src).rc, 0) << src;
  }
}

// ---- M17a: builtins ---------------------------------------------------------

struct Case17a {
  const char* script;
  const char* out;
  const char* err;
};

void expect_cases(const vec<Case17a>& cases) {
  for (const auto& c : cases) {
    Shell sh;
    auto r = sh.run(c.script);
    EXPECT_EQ(r.out, c.out) << c.script;
    EXPECT_EQ(r.err, c.err) << c.script;
  }
}

TEST(BuiltinsM17a, TypesetPaddingAndTags) {
  // typeset -L/-R/-Z N pad what a substitution gives (zsh's getstrvalue),
  // not what typeset -p or the environment shows; -t only tags.
  Utf8Ctype utf8;
  ASSERT_TRUE(utf8.ok);
  expect_cases({
    {"typeset -Z5 x=42; echo \"[$x]\"; typeset -p x",
     "[00042]\ntypeset -Z5 x=42\n",
     ""},
    {"typeset -Z 5 x=42; echo \"[$x]\"",
     "[00042]\n",
     ""},
    {"typeset -L5 x=abc; echo \"[$x]\"; typeset -p x",
     "[abc  ]\ntypeset -L5 x=abc\n",
     ""},
    {"typeset -R5 x=ab; echo \"[$x]\"; typeset -p x",
     "[   ab]\ntypeset -R5 x=ab\n",
     ""},
    {"typeset -R2 x=abcdef; echo \"[$x]\"; typeset -L2 y='  abcdef'; echo \"[$y]\"",
     "[ef]\n[ab]\n",
     ""},
    {"typeset -Z5 -i x=42; echo \"[$x]\"; typeset -p x; echo $((x+1))",
     "[00042]\ntypeset -iZ5 x=42\n43\n",
     ""},
    {"typeset -iZ5 x=-42; echo \"[$x]\"; typeset -i16 -Z8 y=255; echo \"[$y]\"; typeset -p y",
     "[-0042]\n[16#000FF]\ntypeset -i16 -Z8 y=255\n",
     ""},
    {"typeset -Z5 x=ab; echo \"[$x]\"; typeset -Z5 y='  12'; echo \"[$y]\"",
     "[   ab]\n[  012]\n",
     ""},
    {"typeset -LZ5 x=0012; echo \"[$x]\"; typeset -p x",
     "[12   ]\ntypeset -L5 -Z5 x=0012\n",
     ""},
    {"typeset -L x=abc; x=abcdef; echo \"[$x]\"; typeset -p x",
     "[abc]\ntypeset -L3 x=abcdef\n",
     ""},
    {"typeset -Z x; x=12; echo \"[$x]\"; x=123; echo \"[$x]\"; typeset -p x",
     "[12]\n[23]\ntypeset -Z2 x=123\n",
     ""},
    {"typeset -Z5 x; typeset -p x; echo \"[$x]\"; typeset -Z5 -a a; typeset -p a",
     "typeset -Z5 x=''\n[     ]\ntypeset -aZ5 a=(  )\n",
     ""},
    {"typeset -Z0 x=12; echo \"[$x]\"; typeset -p x",
     "[12]\ntypeset -Z2 x=12\n",
     ""},
    {"typeset -RL5 x=ab; echo \"[$x]\"; typeset -p x",
     "[ab]\ntypeset x=ab\n",
     ""},
    {"x=abc; typeset -R6 x; echo \"[$x]\"; typeset +R x; echo \"[$x]\"; typeset -p x",
     "[   abc]\n[abc]\ntypeset x=abc\n",
     ""},
    {"typeset -R6 x=abc; typeset -L3 y; typeset -Z3 z; echo ${(t)x} ${(t)y} ${(t)z}",
     "scalar-right_blanks scalar-left scalar-right_zeros\n",
     ""},
    {"typeset -R6 x=abc; echo \"${#x}\" \"[${x[1,2]}]\"; [[ $x == '   abc' ]] && echo eq; y="
     "$x; echo \"[$y]\"",
     "6 [  ]\neq\n[   abc]\n",
     ""},
    {"typeset -Z5 -F 2 f=3.5; echo \"[$f]\"; typeset -p f; typeset -FZ8 g=-1.5; echo \"[$g]\"",
     "[03.50]\ntypeset -FZ5 f=3.50\n[00000000]\n",
     ""},
    {"typeset -R5 x=abc; typeset -L3 x; echo \"[$x]\"; typeset -p x; typeset -uL5 y=abc; ech"
     "o \"[$y]\"",
     "[abc]\ntypeset -L3 x=abc\n[ABC  ]\n",
     ""},
    {"typeset -Z3 x=1 y=2; typeset -Z; typeset +Z",
     "x=1\ny=2\nx\ny\n",
     ""},
    {"typeset -Z 5x x=1; echo $?; typeset -i5x y=1; echo $?",
     "1\n1\n",
     "jfsh:typeset:1: bad width value: 5x\njfsh:typeset:1: bad base value: 5x\n"},
    {"typeset -L5 -Z3 x=1; typeset -p x; typeset -Z99999999999 y=1; typeset -p y",
     "typeset -L5 -Z5 x=1\ntypeset -Z1215752191 y=1\n",
     ""},
    {"typeset -Z5 x=1; typeset -Z x; typeset -p x; typeset +Z x; typeset -Z x; typeset -p x",
     "typeset -Z5 x=1\ntypeset -Z5 x=1\n",
     ""},
    {"typeset -Z5 x=1; typeset -i x; typeset -p x; typeset -u y=abc; typeset -i y; typeset -p y",
     "typeset -i x=1\ntypeset -i y=0\n",
     ""},
    {"typeset -L5 x; x=(a b); typeset -p x; export y=1; y=(c); typeset -p y",
     "typeset -a x=( a b )\ntypeset -a y=( c )\n",
     ""},
    {"readonly -Z4 r=5; typeset -p r; export -Z4 e=5; typeset -p e; env | grep '^e='",
     "typeset -Z4 -r r=5\nexport -Z4 e=5\ne=5\n",
     ""},
    {"typeset -Z4 x=5; f(){ typeset -p x; local x=3; typeset -p x }; f",
     "typeset -g -Z4 x=5\ntypeset x=3\n",
     ""},
    {"typeset -Z4 x=5; x+=1; echo $x; typeset -p x; typeset -Z y=5; y+=12; echo $y",
     "0051\ntypeset -Z4 x=51\n2\n",
     ""},
    {"typeset -iZ4 x; echo \"[$x]\"; typeset -p x; typeset -iZ y=7; typeset -p y",
     "[0000]\ntypeset -iZ4 x=0\ntypeset -iZ1 y=7\n",
     ""},
    {"typeset -R3 x=1; typeset -pR; typeset +R",
     "typeset -R3 x=1\nx\n",
     ""},
    {"typeset -Z4 x=5; echo ${x[2]} ${x[-1]} ${#x} ${x/0/a}",
     "0 5 4 a005\n",
     ""},
    {"typeset -Z3 x=ééé4; echo \"[$x]\"; typeset -R5 y=héé; echo \"[$y]\"",
     "[éé4]\n[  héé]\n",
     ""},
    {"integer -Z5 n=3; echo \"[$n]\"; typeset -p n",
     "[00003]\ntypeset -iZ5 n=3\n",
     ""},
    {"typeset -t x=1; typeset -p x; echo ${(t)x}; typeset -t; typeset +t; typeset +t x; type"
     "set -p x",
     "typeset -t x=1\nscalar-tag\nx=1\nx\ntypeset x=1\n",
     ""},
    {"typeset -tL3 x=1; typeset -p x; typeset -t y=1; typeset -i y; typeset -p y",
     "typeset -L3 -t x=1\ntypeset -i y=1\n",
     ""},
    {"typeset -Z5 x=1; unset x; x=2; typeset -p x",
     "typeset x=2\n",
     ""},
  });
}

TEST(BuiltinsM17a, NamedDirectories) {
  // hash -d, ~name, ${(D)…}, print -D, %~, dirs and $nameddirs; a
  // non-interactive shell keeps no parameter's or user's directory.
  expect_cases({
    {"foo=/tmp; echo ~foo; hash -d",
     "/tmp\n",
     ""},
    {"hash -d foo=/usr; echo ~foo ~foo/bin; hash -d; hash -dL",
     "/usr /usr/bin\nfoo=/usr\nhash -d foo=/usr\n",
     ""},
    {"hash -d foo=/usr bar=/usr/bin; hash -d; hash -dm 'f*'; hash -dv foo",
     "bar=/usr/bin\nfoo=/usr\nfoo=/usr\nfoo=/usr\n",
     ""},
    {"hash -d foo=/usr/bin; x=/usr/bin/env; print ${(D)x}; print -D /usr/bin/a /tmp",
     "~foo/env\n~foo/a /tmp\n",
     ""},
    {"hash -d foo=/usr; unhash -d foo; echo ~foo; echo next",
     "",
     "jfsh:1: no such user or named directory: foo\n"},
    {"hash -d foo=/usr; hash -dr; hash -d; echo $?",
     "0\n",
     ""},
    {"hash -d nosuchdirname; echo $?; hash -d root; echo $?; hash -d",
     "1\n0\n",
     "jfsh:hash:1: no such directory name: nosuchdirname\n"},
    {"hash -d foo=relative; echo ~foo; hash -d foo=/x/; echo ~foo/a; hash -d",
     "relative\n/x//a\nfoo=/x/\n",
     ""},
    {"hash -d \"a b=/x\"; echo $?; hash -d \"a.b-c_d=/x\"; hash -d",
     "1\na.b-c_d=/x\n",
     "jfsh:hash:1: invalid character in directory name: a b\n"},
    {"hash -d -- -x=/tmp; hash -dL; hash -dr foo; echo $?",
     "hash -d -- -x=/tmp\n1\n",
     "jfsh:hash:1: too many arguments\n"},
    {"hash -d foo=/usr; unhash -d foo bar; echo $?; unhash -dm 'q*'; echo $?",
     "1\n1\n",
     "jfsh:unhash:1: no such hash table element: bar\n"},
    {"hash -d foo=/usr fob=/x; unhash -dm 'fo*'; echo $?; hash -d",
     "0\n",
     ""},
    {"hash -d \"=x\"; echo $?",
     "",
     "jfsh:1: bad assignment\n"},
    {"hash -d f=/usr/bin; hash -d foo=/usr; print -D /usr/bin/x; hash -d ab=/usr/bin a=/usr;"
     " print -D /usr/bin/x",
     "~f/x\n~f/x\n",
     ""},
    {"HOME=/usr; hash -d u=/usr/bin; print -D /usr/bin/a /usr/a; hash -d l=/u; print -D /u/a",
     "~u/a ~/a\n~l/a\n",
     ""},
    {"(hash -d foo=/usr; cd /usr/bin; print -P '%~ %(1~.y.n) %(2~.y.n) %1~'; dirs)",
     "~foo/bin y y bin\n~foo/bin\n",
     ""},
    {"nameddirs[q]=/etc; echo ~q; hash -d; print -l ${(kv)nameddirs}",
     "/etc\nq=/etc\nq\n/etc\n",
     ""},
    {"hash -d a=/x b=/y; nameddirs=(c /z); hash -d; unset 'nameddirs[c]'; echo ${#nameddirs}"
     "; hash -d a=/x; nameddirs=(); hash -d",
     "c=/z\n0\na=/x\n",
     ""},
    {"(setopt autonamedirs; d=/usr/lib; cd /usr/lib; print -P %~; hash -d)",
     "/usr/lib\n",
     ""},
  });
}

TEST(BuiltinsM17a, NamedDirectoriesInAnInteractiveShell) {
  // `~name` keeps a parameter's or a user's directory, and the parameter
  // keeps it in step (zsh 5.9 -f -i on a pty).
  struct passwd* pw = ::getpwnam("root");
  ASSERT_NE(pw, nullptr);
  str root = pw->pw_dir;
  struct Case {
    const char* script;
    str         out;
  };
  vec<Case> cases = {
    {"echo ~root >/dev/null; hash -d", "root=" + root + "\n"},
    {"foo=/tmp; echo ~foo; hash -d; foo=/usr; hash -d; foo=rel; hash -d",
     "/tmp\nfoo=/tmp\nfoo=/usr\n"},
    {"foo=/tmp/; echo ~foo; hash -d; unset foo; hash -d", "/tmp/\nfoo=/tmp\n"},
    {"hash -d foo=/x; foo=/y; hash -d", "foo=/x\n"},
    {"hash -d foo; foo=/tmp; hash -d foo; hash -d", "foo=/tmp\n"},
    {"f() { local foo=/usr; echo ~foo; }; f; hash -d", "/usr\n"},
    {"foo=/tmp; echo ~foo; f() { local foo=/usr; echo ~foo; hash -d }; f; hash -d",
     "/tmp\n/tmp\nfoo=/tmp\nfoo=/tmp\n"},
    {"(setopt autonamedirs; cd /usr; d=/usr/lib; cd /usr/lib; print -P %~; hash -d)",
     "~d\nOLDPWD=/usr\nPWD=/usr/lib\nd=/usr/lib\n"},
  };
  for (const auto& c : cases) {
    Shell sh;
    sh.opts.assign(OPT_INTERACTIVE, true);
    auto r = sh.run(c.script);
    EXPECT_EQ(r.out, c.out) << c.script;
  }
}

TEST(BuiltinsM17a, TimeAndReportTime) {
  // `time` reports each process its pipeline forks (not those of commands
  // it runs in the shell); alone it times the shell; $REPORTTIME reports
  // any job over it.
  expect_cases({
    {"TIMEFMT=\"[%J]\"; time (true); time { true }; time true | cat; time echo a b",
     "a b\n",
     "[( true; )]\n[true]\n[cat]\n"},
    {"TIMEFMT=\"[%J]\"; time ! true; echo $?; ! time false; echo $?; time false || echo no",
     "1\n0\nno\n",
     ""},
    {"TIMEFMT=\"[%J]\"; f() { :; }; time f; time builtin true; time sleep 0",
     "",
     "[sleep 0]\n"},
    {"echo time; time=3; echo $time",
     "time\n3\n",
     ""},
    {"TIMEFMT=\"[%J]\"; time { sleep 0; sleep 0 }; time sleep 0 | { sleep 0 }; time echo $(s"
     "leep 0)",
     "\n",
     "[sleep 0]\n"},
    {"TIMEFMT=\"[%J]\"; time (sleep 0; sleep 0); time sleep 0 > /dev/null; time x=1 sleep 0",
     "",
     "[( sleep 0; sleep 0; )]\n[sleep 0 > /dev/null]\n[x=1 sleep 0]\n"},
    {"TIMEFMT=\"[%J]\"; time while false; do :; done; time sleep 0 | sleep 0 | sleep 0",
     "",
     "[sleep 0]\n[sleep 0]\n[sleep 0]\n"},
    {"TIMEFMT=\"[%J]\"; time /bin/echo \"a  b\" 'c'; time sleep 0 |& cat",
     "a  b c\n",
     "[/bin/echo \"a  b\" 'c']\n[sleep 0 2>&1]\n[cat]\n"},
    {"TIMEFMT=\"%J|%q %m %u %* %%|%\"; time sleep 0",
     "",
     "sleep 0|%q %m %u %* %|\n"},
    {"TIMEFMT=; time sleep 0",
     "",
     "\n"},
    {"TIMEFMT=%J; time; time ; echo x",
     "x\n",
     "shell\nchildren\nshell\nchildren\n"},
    {"TIMEFMT=%J; time && echo y; time || echo z",
     "y\n",
     "shell\nchildren\nshell\nchildren\n"},
    {"TIMEFMT=\"[%J]\"; if time false; then echo y; else echo n; fi; time true && echo t",
     "n\nt\n",
     ""},
    {"echo $TIMEFMT",
     "%J  %U user %S system %P cpu %*E total\n",
     ""},
    {"TIMEFMT=\"[%J]\"; setopt errexit; time false; echo after",
     "",
     ""},
    {"TIMEFMT=\"[%J]\"; time if true; then sleep 0; fi; time repeat 2 sleep 0; time nocorrec"
     "t sleep 0; time command sleep 0",
     "",
     "[sleep 0]\n[command sleep 0]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; sleep 0; echo x; true; (exit 3); echo $?",
     "x\n3\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; sleep 0 | cat; true",
     "",
     "[sleep 0]\n[]\n"},
    {"REPORTTIME=5; TIMEFMT=\"[%J]\"; sleep 0 | cat; true",
     "",
     ""},
    {"f() { ! time true; time ! false; time; time true | cat; time ; }; functions f",
     "f () {\n\t! time true\n\ttime ! false\n\ttime\n\ttime true | cat\n\ttime\n}\n",
     ""},
  });
}

TEST(BuiltinsM17a, TimeFormat) {
  // $TIMEFMT's escapes, from what one `sleep` used.
  Shell sh;
  auto r = sh.run("TIMEFMT='%E|%U|%S|%P|%*E|%mE|%uE|%M|%F|%R|%w|%c'; time sleep 0.05");
  s::regex line(R"(\d+\.\d\ds\|\d+\.\d\ds\|\d+\.\d\ds\|\d+%\|)"
                R"(\d+\.\d{3}\|\d+ms\|\d+us(\|\d+){5}\n)");
  EXPECT_TRUE(s::regex_match(r.err, line)) << r.err;
  r = sh.run("TIMEFMT=%E; time sleep 0.1");
  double elapsed = s::strtod(r.err.c_str(), nullptr);
  EXPECT_GE(elapsed, 0.09) << r.err;
  EXPECT_LT(elapsed, 2.0) << r.err;
}

TEST(BuiltinsM17a, PrintReadAndPrintf) {
  // print -z and read -z share the editor's buffer stack; read -c/-l only
  // in a compctl function; no coprocess; `--x` is `-x`; printf widths
  // aren't capped.
  expect_cases({
    {"print -z foo; read -z x; echo \"[$x] $?\"; read -z y; echo \"[$y] $?\"",
     "[foo] 0\n[] 1\n",
     ""},
    {"print -z a b; print -z c; read -z x; read -z y; read -z w; echo \"[$x][$y][$w] $?\"",
     "[c][a b][] 1\n",
     ""},
    {"print -z -- \"a  b\"; read -z x y; echo \"[$x][$y]\"; print -zn foo; read -z x; echo "
     "\"[$x]\"",
     "[a][b]\n[foo]\n",
     ""},
    {"print -zr 'a\\tb'; read -z x; echo \"[$x]\"; print -zr 'a\\tb'; read -zr x; echo \"[$x]\"",
     "[atb]\n[a\tb]\n",
     ""},
    {"print -z $'a\\nb'; read -z x; echo \"[$x]\"; print -z; read -z y; echo \"[$y] $?\"",
     "[a\nb]\n[] 1\n",
     ""},
    {"print -zl a b; read -z x; echo \"[$x]\"; print -z a b; read -zA arr; echo $arr $#arr",
     "[a b]\na b 2\n",
     ""},
    {"print -z abc; read -z -e; print -z abc; read -z -E x; echo \"<$x>\"; print -z ab c; re"
     "ad -z; echo \"<$REPLY>\"",
     "abc\nabc\n<abc>\n<ab c>\n",
     ""},
    {"print -z -- a; (read -z x; echo \"sub[$x]\"); read -z y; echo \"[$y]\"",
     "sub[a]\n[a]\n",
     ""},
    {"print -zf '%s-%s' a b; read -z x; echo \"[$x]\"",
     "[a-b]\n",
     ""},
    {"print -zv x a; echo $?; print -zs a; echo $?; print -zc a; echo $?; print -zu1 a; echo"
     " $?; print -sv x a",
     "1\n1\n1\n1\n",
     "jfsh:print:1: only one of -s, -S, -v, or -z allowed\njfsh:print:1: only one of -s, -S"
     ", -v, or -z allowed\njfsh:print:1: -c or -C not allowed with -s, -S, or -z\njfsh:prin"
     "t:1: -p or -u not allowed with -s, -S, -v, or -z\njfsh:print:1: only one of -s, -S, -"
     "v, or -z allowed\n"},
    {"read -p x; echo $?; read -u p x; echo $?; print -u p x; echo $?; print -p x; echo $?",
     "1\n1\n1\n1\n",
     "jfsh:read:1: -p: no coprocess\njfsh:read:1: -p: no coprocess\njfsh:print:1: -p: no co"
     "process\njfsh:print:1: -p: no coprocess\n"},
    {"read -c x; echo $?; read -l x; echo $?; read -ln x; echo $?; echo hi | read -n x; echo"
     " \"$? [$x]\"",
     "1\n1\n1\n0 [hi]\n",
     "jfsh:read:1: no loaded module provides read for completion context\njfsh:read:1: no l"
     "oaded module provides read for completion context\njfsh:read:1: no loaded module prov"
     "ides read for completion context\n"},
    {"zmodload zsh/compctl; read -c x; echo $?; read -l x; echo $?",
     "1\n1\n",
     "jfsh:read:1: option valid only in functions called via compctl\njfsh:read:1: option v"
     "alid only in functions called via compctl\n"},
    {"print --abc x; print ---; print -- --abc; print -n--abc y; echo; print -a --b c; print"
     " -l --- -a",
     "x\n\n--abc\ny\n\nc\n-a\n",
     ""},
    {"print --abc; echo rc $?; print --x y; echo rc $?",
     "rc 0\nrc 1\n",
     "jfsh:print:1: positive integer expected after -x: y\n"},
    // (Not %2147483647d: macOS's snprintf refuses it, glibc's writes 2 GB,
    // and zsh does what the C library does.)
    {"for f in %0600d %.600f %600c %-600d %.1000e %0600x; do x=$(printf $f 1); "
     "echo $f ${#x}; done; x=$(printf \"%*d\" 600 1); echo ${#x}",
     "%0600d 600\n%.600f 602\n%600c 600\n%-600d 600\n%.1000e 1006\n%0600x 600\n600\n",
     ""},
    {"suspend x; echo $?",
     "1\n",
     "jfsh:suspend:1: too many arguments\n"},
    {"setopt posixbuiltins; export 1x=2; echo after $?",
     "",
     "jfsh:export:1: not an identifier: 1x\n"},
    {"setopt posixbuiltins; typeset -i i=1+; echo after $?",
     "",
     "jfsh:1: bad math expression: operand expected at end of string\n"},
    {"setopt posixbuiltins; unset -v 'a['; echo after $?",
     "",
     "jfsh:unset:1: a[: invalid parameter name\n"},
    {"setopt posixbuiltins; break 0; echo after $?",
     "",
     "jfsh:break:1: argument is not positive: 0\n"},
    {"setopt posixbuiltins; shift 5; echo after $?",
     "after 1\n",
     "jfsh:shift:1: shift count must be <= $#\n"},
    {"setopt posixbuiltins; command set -o nosuch; echo after $?",
     "after 1\n",
     "jfsh:set:1: no such option: nosuch\n"},
    // (typeset -n makes a named reference since M19c; export has no -n.)
    {"export -n r=x; echo $?",
     "1\n",
     "jfsh:export:1: bad option: -n\n"},
  });
}

TEST(BuiltinsM17a, ReadInACompctlFunction) {
  // read -c (the words), -cn (the current word's index), -l (the line),
  // -ln (the cursor), as zsh 5.9 gives them in a compctl -K function on a
  // pty, completing `gen aa b` with the cursor after `aa`.
  Shell sh;
  auto r = sh.run("zmodload zsh/compctl\n"
                  "_gen() { read -c a b c; read -cn n; read -l l; read -ln ln; read -cA arr;"
                  " read -c one; got=\"[$a][$b][$c][$n][$l][$ln][${(j:,:)arr}][$one]\"; rep"
                  "ly=() }\n"
                  "compctl -K _gen gen");
  ASSERT_EQ(r.rc, 0) << r.err;
  (void)sh.ctx.zle->completion->complete("gen aa b", 6);
  EXPECT_EQ(sh.get("got"), "[gen][aa][b][2][gen aa b][7][gen,aa,b][gen aa b]");
}

TEST(BuiltinsM17a, PrintZFeedsTheNextLine) {
  // What print -z pushes is the next line edited, as zsh's bufstack.
  Shell sh;
  sh.run("print -z echo pushed; print -z first");
  ASSERT_EQ(sh.ctx.zle->buffer_stack.size(), 2u);
  EXPECT_EQ(sh.ctx.zle->buffer_stack.back(), "first");
}

TEST(BuiltinsM17a, FcPushWithoutAFileUnsetsHistfile) {
  // zsh's bin_fc passes "" for no file: $HISTFILE is unset until fc -P.
  Shell sh;
  HistoryManager hist{HistOptions{}};
  sh.ctx.history = &hist;
  EXPECT_EQ(out(sh, "HISTFILE=h0 HISTSIZE=10 SAVEHIST=5; fc -p; echo \"[$HISTFILE] $HISTSIZE "
                    "$SAVEHIST\"; fc -P; echo $HISTFILE $HISTSIZE $SAVEHIST"),
            "[] 30 0\nh0 10 5\n");
}

TEST(BuiltinsM17a, FunctionTracing) {
  // functions -t / -T (typeset -ft, autoload -t): XTRACE in the function,
  // -T not in what it calls but anonymous functions; `# traced` in
  // listings; a new definition isn't traced; emulate keeps it.
  expect_cases({
    {"f() { echo a; g }; g() { echo b }; functions -t f; f",
     "a\nb\n",
     "+f:0> echo a\n+f:0> g\n+g:0> echo b\n"},
    {"f() { echo a; g }; g() { echo b }; functions -T f; f",
     "a\nb\n",
     "+f:0> echo a\n+f:0> g\n"},
    {"f() { echo a; () { echo anon } }; functions -T f; f",
     "a\nanon\n",
     "+f:0> echo a\n+f:0> '(anon)'\n+(anon):0> echo anon\n"},
    {"f() { echo a }; functions -t f; functions f; functions -t; functions +t; functions + ;"
     " functions -T",
     "f () {\n\t# traced\n\techo a\n}\nf () {\n\t# traced\n\techo a\n}\nf\nf\n",
     ""},
    {"f() { echo a }; functions -t f; functions +t f; f; functions f",
     "a\nf () {\n\techo a\n}\n",
     ""},
    {"f() { echo a }; functions -t nosuch; echo $?",
     "1\n",
     ""},
    {"f() { echo a }; functions -t f; f() { echo b }; f",
     "b\n",
     ""},
    {"f() { echo a }; functions -t f; unfunction f; f() { echo c }; f",
     "c\n",
     ""},
    {"functions -t f; echo $?; f() { echo a }; f",
     "1\na\n",
     ""},
    {"f() { echo a }; typeset -ft f; f; typeset +ft f; f",
     "a\na\n",
     "+f:0> echo a\n"},
    {"f() { echo a }; functions -tT f; f; functions f",
     "a\nf () {\n\t# traced\n\techo a\n}\n",
     "+f:0> echo a\n"},
    {"f() { echo a }; g() { :; }; functions -tm 'f*'; f; g",
     "a\n",
     "+f:0> echo a\n"},
    {"f() { echo a; setopt xtrace; }; functions -t f; f; echo x",
     "a\nx\n",
     "+f:0> echo a\n+f:0> setopt xtrace\n"},
    {"f() { echo a }; autoload -t h; functions h; functions -t",
     "h () {\n\t# undefined\n\t# traced\n\tbuiltin autoload -Xt\n}\nh () {\n\t# undefined\n"
     "\t# traced\n\tbuiltin autoload -Xt\n}\n",
     ""},
    {"f() { echo a }; functions -t f; functions -x2 f",
     "f () {\n  # traced\n  echo a\n}\n",
     ""},
    {"f() { local x=1; echo $x }; functions -t f; f",
     "1\n",
     "+f:0> local x=1\n+f:0> echo 1\n"},
    {"setopt xtrace; () { echo anon } a \"b c\"",
     "anon\n",
     "+jfsh:1> '(anon)' a 'b c'\n+(anon):0> echo anon\n"},
    {"g() { emulate -R zsh; echo c }; functions -T g; g; h() { emulate -R zsh; echo e }; h",
     "c\ne\n",
     "+g:0> emulate -R zsh\n+g:0> echo c\n"},
  });
}

TEST(BuiltinsM17a, ReviewRound1) {
  // Widths only from a whole value; `time !` negates inside the time
  // (ERR_EXIT, ZERR and $pipestatus see the time's status); `time` inside
  // a time is a word; no %J text for a command a function forks; a forked
  // child's last command (which zsh execs) isn't reported, a background
  // job is; a bad $REPORTTIME is reported; $HOME as it is for `~`; `--x`
  // as `-x` for read and typeset, as `--` for set and setopt; typeset's
  // numeric arguments with either sign; multibyte directory names.
  Utf8Ctype utf8;
  ASSERT_TRUE(utf8.ok);
  expect_cases({
    {"typeset -L x; x+=ab; x+=cde; echo \"[$x]\"; typeset -p x",
     "[abcde]\ntypeset -L x=abcde\n",
     ""},
    {"typeset -Z x; x+=12; x+=3; echo \"[$x]\"; typeset -p x",
     "[123]\ntypeset -Z x=123\n",
     ""},
    {"typeset -iZ x; x+=12; typeset -p x; typeset -R y; y[1]=abc; typeset -p y; y=ab; typeset -p y",
     "typeset -iZ x=12\ntypeset -R y=abc\ntypeset -R2 y=ab\n",
     ""},
    {"TIMEFMT='[%J]'; setopt errexit; time ! /usr/bin/true; echo reached",
     "",
     "[/usr/bin/true]\n"},
    {"trap 'echo ERR' ZERR; time ! true; echo after",
     "ERR\nafter\n",
     ""},
    {"TIMEFMT='[%J]'; time /usr/bin/true | /usr/bin/false; echo $? $pipestatus",
     "1 1\n",
     "[/usr/bin/true]\n[/usr/bin/false]\n"},
    // (`time` the command made one that is quiet everywhere.)
    {"hash time=/usr/bin/true; TIMEFMT=%J; time time; TIMEFMT=; time !; echo $?",
     "1\n",
     "time\n"},
    {"TIMEFMT='[%J]'; f() { time /usr/bin/true; }; f; :",
     "",
     "[]\n"},
    {"TIMEFMT='[%J]'; f() { time /bin/echo a | /bin/cat; }; f",
     "a\n",
     "[/bin/echo a]\n[]\n"},
    {"TIMEFMT='[%J]'; f() { time ( /bin/echo a ); }; f",
     "a\n",
     "[]\n"},
    {"TIMEFMT='[%J]'; trap 'time /usr/bin/true' USR1; kill -USR1 $$; :",
     "",
     "[/usr/bin/true]\n"},
    {"TIMEFMT='[%J]'; REPORTTIME=0; x=$(/usr/bin/true); echo $(/usr/bin/true) done",
     "done\n",
     ""},
    {"TIMEFMT='[%J]'; REPORTTIME=0; ( /usr/bin/true ); ( /usr/bin/true; /usr/bin/true ); echo done",
     "done\n",
     "[]\n[]\n[]\n"},
    {"TIMEFMT='[%J]'; REPORTTIME=0; cat <(/usr/bin/true); echo done",
     "done\n",
     "[]\n"},
    {"TIMEFMT='[%J]'; REPORTTIME=0; /usr/bin/true & wait; echo done",
     "done\n",
     "[/usr/bin/true]\n"},
    {"TIMEFMT='[%J]'; REPORTTIME='1+'; /usr/bin/true; echo done",
     "done\n",
     "jfsh:1: bad math expression: operand expected at end of string\n[]\n"},
    {"(HOME=/usr/; cd /usr/lib; print -P %~; echo ${(D)PWD}; print -D $PWD; HOME=/usr; print"
     " -D $PWD)",
     "/usr/lib\n/usr/lib\n/usr/lib\n~/lib\n",
     ""},
    {"read --r x <<< 'a\\b'; print -r -- $x; typeset --x y=1; typeset -p y; export --r q=1; "
     "typeset -p q",
     "a\\b\nexport y=1\nexport -r q=1\n",
     ""},
    {"set --x; echo $#; set -- a b; set --o xtrace c; echo $# $1; setopt --x; setopt --xtrac"
     "e; [[ -o xtrace ]] && echo on || echo off",
     "0\n2 xtrace\noff\n",
     ""},
    {"typeset +L5 x=abc; typeset -p x; typeset -iL 5 y=1; typeset -p y; typeset -L -5 z=a",
     "typeset x=abc\ntypeset -i5 y=1\n",
     "jfsh:typeset:1: not valid in this context: -5\n"},
    {"hash -d 'é=/usr'; echo $?; hash -d '€=/usr'; echo $?",
     "0\n1\n",
     "jfsh:hash:1: invalid character in directory name: €\n"},
  });
}

TEST(BuiltinsM17a, SuspendRefusesALoginShell) {
  Shell sh;
  sh.opts.assign(OPT_LOGIN, true);
  auto r = sh.run("suspend; echo $?");
  EXPECT_EQ(r.out, "1\n");
  EXPECT_EQ(r.err, "jfsh:suspend:1: can't suspend login shell\n");
}

// ---- M17b: exec in place, specials, output bases, `time` as a command --
// Expected values are zsh 5.9's for the same -c string.

TEST(BuiltinsM17b, LastCommandRunsInPlaceOfAForkedChild) {
  // A forked child's last command, with no trap that runs code set, runs
  // in its place (zsh's execcmd with last1): it isn't a job the child
  // reports; nor in the last list of a `{ }`, if, case (`;;`), for's last
  // pass or an `always` block; not after `!`, nor in a function.
  expect_cases({
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( /usr/bin/true; /usr/bin/true ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( if true; then /usr/bin/true; fi ); ( { /usr/bin/true } ); "
     "echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( if /usr/bin/true; then /usr/bin/true; else "
     "/usr/bin/false; fi ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( trap 'echo t' EXIT; /usr/bin/true ); echo e",
     "t\ne\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( trap 'echo z' ZERR; /usr/bin/true ); ( trap 'echo i' INT; "
     "/usr/bin/true ); echo e",
     "e\n",
     "[]\n[]\n[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( trap '' INT; /usr/bin/true ); echo e",
     "e\n",
     "[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( for i in 1 2; do /usr/bin/true; done ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( case a in a) /usr/bin/true;& b) /usr/bin/true;; esac ); "
     "echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( { /usr/bin/true } always { /usr/bin/true } ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( ! /usr/bin/true; /usr/bin/true && /usr/bin/true ); echo e",
     "e\n",
     "[]\n[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( f() { /usr/bin/true }; f ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( x=1 /usr/bin/true 2>/dev/null ); ( ( /usr/bin/true ) ); "
     "echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( /usr/bin/true | /usr/bin/true ); echo e",
     "e\n",
     "[/usr/bin/true]\n[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; ( cat <(/usr/bin/true) ); echo e",
     "e\n",
     "[]\n[]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; /usr/bin/true && /bin/echo x & wait; echo e",
     "x\ne\n",
     "[]\n[/bin/echo x]\n"},
    {"REPORTTIME=0; TIMEFMT=\"[%J]\"; x=$(/usr/bin/true; /usr/bin/true); echo e",
     "e\n",
     "[]\n"},
    // (printenv: whether sh counts itself in $SHLVL varies.)
    {"export SHLVL=1; ( printenv SHLVL ); SHLVL=1; cat < <(printenv SHLVL)",
     "1\n1\n",
     ""},
  });
}

TEST(BuiltinsM17b, LastCommandOfMinusCRunsInPlaceOfTheShell) {
  // `jfsh -c`: nothing is left to report the last command; one less $SHLVL.
  EXPECT_EQ(run_binary("REPORTTIME=0; TIMEFMT=\"[%J]\"; /usr/bin/true").first, "");
  EXPECT_EQ(run_binary("REPORTTIME=0; TIMEFMT=\"[%J]\"; { /usr/bin/true }").first, "");
  EXPECT_EQ(run_binary("REPORTTIME=0; TIMEFMT=\"[%J]\"; /usr/bin/true; :").first, "[]\n");
  EXPECT_EQ(run_binary("REPORTTIME=0; TIMEFMT=\"[%J]\"; trap \"echo t\" EXIT; /usr/bin/true").first,
            "[]\nt\n");
  EXPECT_EQ(run_binary("SHLVL=1; printenv SHLVL").first, "0\n");
  EXPECT_EQ(run_binary("SHLVL=1; ( printenv SHLVL )").first, "0\n");
  EXPECT_EQ(run_binary("SHLVL=1; printenv SHLVL; :").first, "1\n");
  // The command is the shell's own process.
  auto [o, rc] = run_binary("echo $$; sh -c \"echo \\$\\$\"");
  auto nl = o.find('\n');
  ASSERT_NE(nl, str::npos);
  EXPECT_EQ(o.substr(0, nl + 1), o.substr(nl + 1));
  auto [o2, rc2] = run_binary("echo $$; sh -c \"echo \\$\\$\"; :");
  nl = o2.find('\n');
  ASSERT_NE(nl, str::npos);
  EXPECT_NE(o2.substr(0, nl + 1), o2.substr(nl + 1));
}

TEST(BuiltinsM17b, ZshSubshellAndTtyIdle) {
  expect_cases({
    {"echo $ZSH_SUBSHELL $(echo $ZSH_SUBSHELL) $( (echo $ZSH_SUBSHELL) ) $( (echo $ZSH_SUBSHELL); "
     ": )",
     "0 1 2 2\n",
     ""},
    {"echo $ZSH_SUBSHELL | cat; (echo $ZSH_SUBSHELL) | cat; { echo $ZSH_SUBSHELL } & wait; cat "
     "<(echo $ZSH_SUBSHELL)",
     "1\n1\n1\n1\n",
     ""},
    {"typeset -p ZSH_SUBSHELL; echo ${(t)ZSH_SUBSHELL}; ZSH_SUBSHELL=3; echo no",
     "integer-readonly-special\n",
     "jfsh:1: read-only variable: ZSH_SUBSHELL\n"},
    {"f() { local ZSH_SUBSHELL; typeset -p ZSH_SUBSHELL }; f",
     "typeset -i10 -r ZSH_SUBSHELL=0\n",
     ""},
    {"echo $TTYIDLE ${(t)TTYIDLE}; typeset -p TTYIDLE; TTYIDLE=3",
     "-1 integer-readonly-special\n",
     "jfsh:1: read-only variable: TTYIDLE\n"},
  });
}

TEST(BuiltinsM17b, ZshArgzero) {
  // The -c name or the script as given, else the shell's argv[0] (zsh's
  // posixzero), as a plain parameter.
  auto run = [](const str& cmd) {
    s::FILE* p = ::popen(cmd.c_str(), "r");
    if (not p) return str{};
    str o;
    char buf[256];
    while (s::fgets(buf, sizeof buf, p)) o += buf;
    ::pclose(p);
    return o;
  };
  EXPECT_EQ(run(str(JFSH_BINARY) + " --norouter -f -c 'echo $ZSH_ARGZERO $0' name"),
            "name name\n");
  EXPECT_EQ(run(str(JFSH_BINARY) + " --norouter -f -c 'echo $ZSH_ARGZERO'"),
            str(JFSH_BINARY) + "\n");
  EXPECT_EQ(run(str(JFSH_BINARY) + " --norouter -f -c 'typeset -p ZSH_ARGZERO' x"),
            "typeset ZSH_ARGZERO=x\n");
}

TEST(BuiltinsM17b, OutputBasesAndCBases) {
  // `[#base]` in arithmetic and C_BASES (with OCTAL_ZEROES) as zsh's
  // convbase.
  expect_cases({
    {"setopt cbases; typeset -i16 x=255 n=-255; typeset -i8 y=8; echo $x $n $y; setopt "
     "octalzeroes; echo $y",
     "0xFF -0xFF 8#10\n010\n",
     ""},
    {"setopt cbases; typeset -i16 x=255; export x; env | grep '^x='; typeset -p x; typeset -i16 "
     "-Z8 w=255; echo $w ${#x} ${x[1,2]}",
     "x=0xFF\nexport -i16 x=255\n0x0000FF 4 0x\n",
     ""},
    {"setopt cbases; typeset -i16 -R6 r=255; echo \"[$r]\"; [[ $r = '  0xFF' ]] && echo eq",
     "[  0xFF]\neq\n",
     ""},
    {"echo $(( [#16] 255 )) $(( [##16] 255 )) $(( [#16] 255 + [#8] 1 )) $(( [#2] 5 ))",
     "16#FF FF 8#400 2#101\n",
     ""},
    {"echo $(( [#16_2] 255 )) $(( [#_] 1234567 )) $(( [#16] 1.5 )) $(( [#_] 1234567.25 )) $(( "
     "[#16] ))",
     "16#FF 1_234_567 16#1 1_234_567.25 16#0\n",
     ""},
    {"setopt cbases; echo $(( [#16] 255 )) $(( [#8] 8 )); setopt octalzeroes; echo $(( [#8] 8 )) "
     "$(( [##8] 8 ))",
     "0xFF 8#10\n010 10\n",
     ""},
    {"(( [#16] y = 255 )); echo $y; typeset -p y; z=3; (( [#16] z = 255 )); echo $z; integer i; "
     "(( [#16] i = 255 )); echo $i",
     "16#FF\ntypeset -i16 y=255\n16#FF\n255\n",
     ""},
    {"x='[#16] 5'; echo $(( x )); let '[#16] q = 20'; echo $q",
     "16#5\n16#14\n",
     ""},
    {"echo $(( [#1] 3 ))",
     "",
     "jfsh:1: invalid base (must be 2 to 36 inclusive): 1\n"},
    {"echo $(( [#] 3 ))",
     "",
     "jfsh:1: bad output format specification\n"},
    {"echo $(( [#16 ] 3 ))",
     "",
     "jfsh:1: bad output format specification\n"},
    {"echo $(( [#37] 3 ))",
     "",
     "jfsh:1: invalid base (must be 2 to 36 inclusive): 37\n"},
    {"echo $(( [16] 3 ))",
     "",
     "jfsh:1: bad base syntax\n"},
  });
}

TEST(BuiltinsM17b, TimeIsACommand) {
  // `time` as zsh's par_cmd has it: a pipeline's stage (timing the rest
  // of the pipeline), or before a `|` timing nothing.
  expect_cases({
    {"TIMEFMT='[%J]'; echo a | time /bin/cat; echo $?",
     "a\n0\n",
     "[/bin/cat]\n"},
    {"TIMEFMT='[%J]'; /bin/echo x | time /bin/cat | /bin/cat; echo $?",
     "x\n0\n",
     "[/bin/cat]\n[/bin/cat]\n"},
    {"TIMEFMT='%J'; time | cat; echo $?",
     "0\n",
     "shell\nchildren\n"},
    {"TIMEFMT='%J'; echo x | time; echo $?",
     "0\n",
     "shell\nchildren\n"},
    {"TIMEFMT='[%J]'; time 2>/dev/null; time >/dev/null; echo $?",
     "0\n",
     "[ 2> /dev/null]\n[ > /dev/null]\n"},
    {"TIMEFMT='[%J]'; echo x | time ! /bin/cat; echo $? $pipestatus",
     "x\n1 0 1\n",
     "[/bin/cat]\n"},
    {"TIMEFMT='[%J]'; echo a | time ( /bin/cat )",
     "a\n",
     "[( /bin/cat; )]\n"},
    {"TIMEFMT='[%J]'; setopt errexit; echo | time /usr/bin/false; echo no",
     "",
     "[/usr/bin/false]\n"},
    {"f() { echo a | time /bin/cat; time | cat; time 2>/dev/null }; functions f",
     "f () {\n\techo a | time /bin/cat\n\ttime | cat\n\ttime  2> /dev/null\n}\n",
     ""},
  });
}

TEST(BuiltinsM17b, TypesetTypeChangesAndTies) {
  expect_cases({
    {"typeset -ru x=abc; typeset -i x; typeset -p x; echo $x",
     "typeset -ir x=0\n0\n",
     ""},
    {"typeset -r x=abc; typeset -i x=3; typeset -p x; typeset -r y=5; typeset -a y=(1 2); typeset "
     "-p y",
     "typeset -ir x=3\ntypeset -ar y=( 1 2 )\n",
     ""},
    {"typeset -rx x=abc; typeset -F x; typeset -p x; typeset -r z=abc; typeset -A z; typeset -p z",
     "export -Fr x=0.0000000000\ntypeset -Ar z=( )\n",
     ""},
    {"typeset -ri x=5; typeset -i16 x; typeset -p x; typeset -i x=3; echo no",
     "typeset -i16 -r x=5\n",
     "jfsh:1: read-only variable: x\n"},
    {"typeset -ra x=(1); typeset -a x=(2); echo no",
     "",
     "jfsh:1: read-only variable: x\n"},
    {"typeset -T AA aa=(a b); typeset -p AA aa; export AA; typeset -p AA",
     "typeset -T AA aa=( a b )\ntypeset -aT AA aa=( a b )\nexport -T AA aa=( a b )\n",
     ""},
    {"typeset -T AA aa=(a b) '+'; typeset -U aa; typeset -p AA aa",
     "typeset -T AA aa=( a b ) +\ntypeset -aUT AA aa=( a b ) +\n",
     ""},
    {"f() { typeset -T AA aa=(1 2); typeset -p AA aa }; f",
     "typeset -T AA aa=( 1 2 )\ntypeset -aT AA aa=( 1 2 )\n",
     ""},
    {"typeset -L 2147483648 x=a; typeset -p x; typeset -Z 3000000000 y=a; typeset -p y; typeset | "
     "grep '^zero'",
     "typeset -L2147483648 x=a\ntypeset -Z3000000000 y=a\nzero filled 3000000000 y=a\n",
     ""},
    {"typeset -T AA aa; typeset | grep -i '^[a-z ]*aa'; typeset +T | grep -x -e AA -e aa",
     "tied aa AA=''\narray tied AA aa=(  )\nAA\naa\n",
     ""},
  });
  // The shell's own ties.
  EXPECT_EQ(run_binary("typeset -p PATH FPATH path | sed \"s/=.*//\"; "
                       "typeset +T | grep -x PATH").first,
            "export -T PATH path\ntypeset -T FPATH fpath\ntypeset -aT PATH path\nPATH\n");
}

TEST(BuiltinsM17b, OptionsOfTypesetVariantsAndSetopt) {
  expect_cases({
    {"export -x Y=1; echo $?",
     "1\n",
     "jfsh:export:1: bad option: -x\n"},
    {"export --x Y=1; echo $?",
     "1\n",
     "jfsh:export:1: bad option: -x\n"},
    {"export -g Y=1; echo $?",
     "1\n",
     "jfsh:export:1: bad option: -g\n"},
    {"export +x Y; echo $?",
     "1\n",
     "jfsh:export:1: bad option: +x\n"},
    {"readonly -r x=1; echo $?",
     "1\n",
     "jfsh:readonly:1: bad option: -r\n"},
    {"local -m x; echo $?",
     "1\n",
     "jfsh:local:1: bad option: -m\n"},
    {"integer -a x; echo $?",
     "1\n",
     "jfsh:integer:1: bad option: -a\n"},
    {"float -i x; echo $?",
     "1\n",
     "jfsh:float:1: bad option: -i\n"},
    {"declare -k x; echo $?",
     "0\n",
     ""},
    {"typeset - x=1; typeset -p x; typeset -L3 - y=abcd; typeset -p y; echo \"[$y]\"; typeset -i "
     "- z=3; typeset -p z",
     "typeset x=1\ntypeset -L3 y=abcd\n[abc]\ntypeset -i z=3\n",
     ""},
    {"f() { local - x=2; typeset -p x }; f",
     "typeset x=2\n",
     ""},
    {"setopt -; echo $?; setopt +; echo $?; setopt -- extendedglob; [[ -o extendedglob ]] && echo "
     "y",
     "0\n0\ny\n",
     ""},
    {"[[ \"$(setopt --)\" == \"$(setopt)\" ]] && echo same; [[ \"$(unsetopt --)\" == "
     "\"$(unsetopt)\" ]] && echo same",
     "same\nsame\n",
     ""},
  });
}

TEST(BuiltinsM17b, ReviewRound1) {
  // A read-only array's value alone can't change (status 1); an array
  // value makes a read-only scalar an array; a `-U` tie shows on both
  // sides; `unset argv` leaves $argv empty; `local -h RANDOM` reads no
  // number.
  expect_cases({
    {"typeset -ra x=(1); typeset -a x=(2); echo no",
     "",
     "jfsh:1: read-only variable: x\n"},
    {"typeset -ra x=(1); { typeset -a x=(2) } always { echo $? }",
     "1\n",
     "jfsh:1: read-only variable: x\n"},
    {"typeset -ra x=(1); ( typeset -a x=(2) ); echo $?; ( local -a x=(2) ); echo $?",
     "1\n1\n",
     "jfsh:1: read-only variable: x\njfsh:1: read-only variable: x\n"},
    {"typeset -r q=1; typeset q=(2); typeset -p q; f() { local q=(2 3); typeset -p q }; f",
     "typeset -ar q=( 2 )\ntypeset -a q=( 2 3 )\n",
     ""},
    {"typeset -r q=1; local q=(2 3); typeset -p q",
     "typeset -ar q=( 2 3 )\n",
     ""},
    {"x=1; typeset x=(2); typeset -p x",
     "typeset -a x=( 2 )\n",
     ""},
    {"typeset -UT AA aa=(a b a); typeset -p AA aa; AA=x:y:x; echo $AA $aa",
     "typeset -UT AA aa=( a b )\ntypeset -aUT AA aa=( a b )\nx:y x y\n",
     ""},
    {"echo $(( [37]1 ))",
     "",
     "jfsh:1: invalid base (must be 2 to 36 inclusive): 37\n"},
    {"echo $(( [1]0 ))",
     "",
     "jfsh:1: invalid base (must be 2 to 36 inclusive): 1\n"},
    {"set a b; unset argv; set c d; echo \"[$argv]\" ${#argv} ${+argv} \"[${argv[1]}]\" $@ $#; "
     "argv=(e); echo $argv $1",
     "[] 0 0 [] c d 2\ne e\n",
     ""},
    {"RANDOM=1; f() { local -h RANDOM=5 }; f; a=$RANDOM; RANDOM=1; b=$RANDOM; [[ $a == $b ]] && "
     "echo kept",
     "kept\n",
     ""},
    // Restored by seeding with the value read when it was made local
    // (rand()'s sequences differ: the seed is made explicit).
    {"RANDOM=1; f() { local RANDOM=5 }; f; a=$RANDOM; RANDOM=1; s=$RANDOM; RANDOM=$s; c=$RANDO"
     "M; [[ $a == $c ]] && echo one",
     "one\n",
     ""},
  });
}

TEST(BuiltinsM17b, ReviewRound2) {
  // typeset_single's checks on a value against the type given and the
  // parameter's own (an array value for a number, a scalar for an array),
  // before anything changes; several type letters as zsh's bin_typeset;
  // -x global under GLOBAL_EXPORT; an array value assigned as its word is
  // declared; -U on a tie's scalar; a float $SECONDS.
  expect_cases({
    {"typeset -ra x=(1); typeset -i x=(2); echo no",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"typeset -ra x=(1); typeset -F x=(2); echo $?",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"typeset -ra x=(1); integer x=(2)",
     "",
     "jfsh:integer:1: x: inconsistent type for assignment\n"},
    {"typeset -r x=1; typeset -i x=(2); echo no",
     "",
     "jfsh:typeset:1: x: can't assign array value to non-array\n"},
    {"typeset -r x=1; typeset -E x=(2)",
     "",
     "jfsh:typeset:1: x: can't assign array value to non-array\n"},
    {"typeset -i x=(2)",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"x=1; typeset -i x=(2)",
     "",
     "jfsh:typeset:1: x: can't assign array value to non-array\n"},
    {"x=1; f() { typeset -i x=(2) }; f",
     "",
     "f:typeset: x: inconsistent type for assignment\n"},
    {"typeset -a x=2",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"x=(1); typeset x=2",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"typeset -ra x=(1); typeset x=2",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"typeset -A x=(k v); typeset -A x=2",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"typeset -A x=(k v); typeset x=(2); echo no",
     "",
     "jfsh:1: bad set of key/value pairs for associative array\n"},
    {"typeset -A x=(2); echo $?; typeset -p x",
     "",
     "jfsh:1: bad set of key/value pairs for associative array\n"},
    {"typeset -T X x=(1 2); typeset -i x=2; typeset -p x; typeset -p X",
     "typeset -i x=2\n",
     "jfsh:typeset:1: no such variable: X\n"},
    {"typeset -T X x=(1 2); typeset -A x=(k v); typeset -p x",
     "typeset -A x=( [k]=v )\n",
     ""},
    {"typeset -ia x=2; typeset -p x; typeset -iF y=2; typeset -p y; typeset -Ea z=2; typeset -p z",
     "typeset -i x=2\ntypeset y=2\ntypeset -E z=2.000000000e+00\n",
     ""},
    {"typeset -aA x=2",
     "",
     "jfsh:typeset:1: x: inconsistent type for assignment\n"},
    {"f() { typeset -x x=2; typeset -x y=(1) }; f; typeset -p x y; g() { typeset +g -x z=3 }; g; "
     "echo ${+z}",
     "export x=2\ntypeset -ax y=( 1 )\n0\n",
     ""},
    {"typeset -ra x=(1); f() { readonly x=(2); typeset -p x }; f; typeset -p x",
     "typeset -ar x=( 2 )\ntypeset -ar x=( 1 )\n",
     ""},
    {"typeset -r x=1; f() { typeset -r x=(); typeset -p x }; f",
     "typeset -ar x=(  )\n",
     ""},
    {"typeset -A x=(k v); f() { export x=(2) }; f; echo no",
     "",
     "f: bad set of key/value pairs for associative array\n"},
    {"x=(1); typeset x x=(2); typeset -p x",
     "x=( 1 )\ntypeset -a x=( 2 )\n",
     ""},
    {"x=1; typeset x=(2) x",
     "x=( 2 )\n",
     ""},
    {"x=1; typeset x x=(2) x",
     "x=1\nx=( 2 )\n",
     ""},
    {"typeset -T AA aa=(a b a); typeset -U AA; typeset -p AA aa; AA=x:x; echo $AA",
     "typeset -UT AA aa=( a b )\ntypeset -aT AA aa=( a b )\nx\n",
     ""},
    {"typeset -F SECONDS=2; echo ${(t)SECONDS}; f() { local -F SECONDS; echo ${(t)SECONDS} }; f",
     "float-special\nfloat-local-special\n",
     ""},
  });
}

TEST(VarsM17b, SpecialsStaySpecial) {
  // Unset, a special stays special (zsh's aren't PM_REMOVABLE); `local
  // SECONDS` gives back the clock, not the value.
  expect_cases({
    {"unset SECONDS; echo ${+SECONDS} \"[$SECONDS]\"; typeset -p SECONDS; echo $?; SECONDS=5; "
     "echo $SECONDS; typeset -p SECONDS",
     "0 []\n0\n5\ntypeset -i10 SECONDS=5\n",
     ""},
    {"unset SECONDS; (( SECONDS = 7 )); echo $SECONDS",
     "7\n",
     ""},
    {"RANDOM=5; a=$RANDOM; unset RANDOM; echo ${+RANDOM}; RANDOM=5; [[ $RANDOM == $a ]] && echo "
     "special",
     "0\nspecial\n",
     ""},
    {"unset HISTSIZE; echo ${+HISTSIZE}; HISTSIZE=0; echo $HISTSIZE",
     "0\n1\n",
     ""},
    {"set a b; unset argv; echo $# ${+argv}; argv=(x y); echo $1 $#",
     "0 0\nx 2\n",
     ""},
    {"unset OPTIND; echo ${+OPTIND}; OPTIND=3; echo $OPTIND",
     "0\n3\n",
     ""},
    {"SECONDS=10; f() { local SECONDS; echo $SECONDS; SECONDS=100 }; f; echo $SECONDS",
     "0\n10\n",
     ""},
    {"typeset -F SECONDS; SECONDS=0; f() { local SECONDS=50; sleep 0.3 }; f; (( SECONDS >= 0.3 && "
     "SECONDS < 5 )) && echo kept",
     "kept\n",
     ""},
    {"f() { local SECONDS; unset SECONDS; echo ${+SECONDS} }; f; echo ${SECONDS/<->/n}",
     "0\nn\n",
     ""},
    {"f() { local HISTSIZE=5; echo $HISTSIZE }; f; echo $HISTSIZE",
     "5\n30\n",
     ""},
    {"USERNAME=nosuchuserxx; [[ $USERNAME == $(id -un) ]] && echo same",
     "same\n",
     ""},
    {"unset USERNAME; echo ${+USERNAME}; USERNAME=$(id -un); echo ${+USERNAME}",
     "0\n1\n",
     ""},
  });
}

TEST(VarsM17b, AssigningUsername) {
  if (::geteuid() == 0) GTEST_SKIP() << "needs a user who can't become root";
  expect_cases({
    {"USERNAME=root; echo $?; f() { local USERNAME=root; echo in }; f",
     "0\nin\n",
     "jfsh:1: failed to change group ID: operation not permitted\n"
     "f: failed to change group ID: operation not permitted\n"},
  });
}


// ---- M17 phase 17c ----------------------------------------------------------

TEST(BuiltinsM17c, ANameThatFailsSilencesTheRest) {
  // zsh's errflag: after one name fails typeset declares and assigns the
  // rest without a word, a number value as 0; an array value is assigned
  // as its name is declared, not after a bad name or with -m (zsh 5.9).
  expect_cases({
    {"typeset -r x=1; typeset -i x=(2) y=(4); echo no",
     "",
     "jfsh:typeset:1: x: can't assign array value to non-array\n"},
    {"typeset -ra x=(1); typeset -i y=(3) x=(2); echo no",
     "",
     "jfsh:typeset:1: y: inconsistent type for assignment\n"},
    {"typeset -r x=1; eval 'typeset -i x=(2) y=4 z=(5)'; typeset -p y; echo ${z-unset}",
     "typeset -i y=0\nunset\n",
     "(eval):typeset:1: x: can't assign array value to non-array\n"},
    {"typeset -r x=1; eval 'typeset x=3 y=(4) z=5'; echo $?; typeset -p y z",
     "1\ntypeset -a y=( 4 )\ntypeset z=5\n",
     "(eval):1: read-only variable: x\n"},
    {"typeset -r r=(1); eval 'typeset a=(1) -r r=(2) b=(3) -i c=4'; typeset -p a b r c",
     "typeset -a a=( 1 )\ntypeset -a b=( 3 )\ntypeset -ar r=( 1 )\ntypeset c=4\n",
     "(eval):typeset:1: not valid in this context: -r\n"},
    {"typeset -r r=1; eval 'typeset -A r=(2) b=(3 4) c=4 d'; typeset -p b d; echo ${c-unset}",
     "typeset -A b=( [3]=4 )\ntypeset -A d=( )\nunset\n",
     "(eval):1: bad set of key/value pairs for associative array\n"},
    {"typeset 1a 2b; echo no",
     "",
     "jfsh:typeset:1: not an identifier: 1a\n"},
    {"eval 'typeset -i a=1+ b'; echo $? $a $b; eval 'typeset -F f=1+'; echo $f",
     "1 0 0\n0.0000000000\n",
     "(eval):1: bad math expression: operand expected at end of string\n"
     "(eval):1: bad math expression: operand expected at end of string\n"},
    {"f() { typeset -i a=1+; echo in }; f; echo $?",
     "",
     "f: bad math expression: operand expected at end of string\n"},
    {"typeset -m a=(1); typeset +m b=(1); typeset -p a b",
     "",
     "jfsh:typeset:1: no such variable: a\njfsh:typeset:1: no such variable: b\n"},
  });
}

TEST(BuiltinsM17c, TiesAndSpecialArrays) {
  // A read-only side of a user's tie changes type made anew (the tie and
  // the other side gone); a read-only other side can't go.  -rT makes both
  // sides read-only, before an array value; `typeset AA` shows a tie's
  // scalar; a special array keeps its type (zsh 5.9).
  expect_cases({
    {"typeset -T AA aa=(a b); readonly aa; typeset -i aa; echo $?; typeset -p aa; echo ${AA-gone}",
     "0\ntypeset -ir aa=0\ngone\n",
     ""},
    {"typeset -T AA aa=(12); readonly AA; typeset -i AA; typeset -p AA; echo ${aa-gone}",
     "typeset -ir AA=12\ngone\n",
     ""},
    {"typeset -T AA aa=(a b); export AA; readonly AA; typeset -F AA=4; typeset -p AA",
     "export -Fr AA=4.0000000000\n",
     ""},
    // (zsh then shows a half-made tie; jfsh leaves both as they were.)
    {"typeset -T BB bb=(a); readonly BB bb; eval 'typeset -i bb'; echo $?",
     "1\n",
     "(eval):1: read-only variable: BB\n"},
    {"eval 'typeset -rT AA aa=(a b)'; echo $?; typeset -p AA aa",
     "1\ntypeset -rT AA aa=(  )\ntypeset -arT AA aa=(  )\n",
     "(eval):1: read-only variable: aa\n"},
    {"typeset -rT AA=x:y aa; typeset -p AA aa",
     "typeset -rT AA aa=( x y )\ntypeset -arT AA aa=( x y )\n",
     ""},
    // (Review round 1: a read-only other side stops a change of type.)
    {"typeset -T AA aa=(a b); readonly aa; typeset -i AA; echo no",
     "",
     "jfsh:1: read-only variable: aa\n"},
    {"typeset -T AA aa=(a b); readonly aa; typeset -F AA; echo no",
     "",
     "jfsh:1: read-only variable: aa\n"},
    {"typeset -T AA aa=(a b); readonly AA; typeset -i aa; echo no",
     "",
     "jfsh:1: read-only variable: AA\n"},
    {"typeset -T AA=x aa=(a b); echo no",
     "",
     "jfsh:typeset:1: only one tied parameter can have value: AA\n"},
    {"typeset -T AA aa=(a b); typeset AA",
     "AA=a:b\n",
     ""},
    {"f() { local -A argv; }; f; echo no",
     "",
     "f:local: argv: can't change type of a special parameter\n"},
    {"typeset -a path; echo $?",
     "0\n",
     ""},
  });
  // $path and $PATH as the shell has them; a special pair takes its value
  // as a user's tie does.
  EXPECT_EQ(run_binary("path=(/bin); typeset PATH"), (s::pair<str, int>{"PATH=/bin\n", 0}));
  EXPECT_EQ(run_binary("typeset -T FPATH fpath=(/a /b); echo $FPATH"),
            (s::pair<str, int>{"/a:/b\n", 0}));
  // The refused array value of `-rT` leaves status 0 (zsh's zerr).
  EXPECT_EQ(run_binary("typeset -rT CC cc=(x y)"),
            (s::pair<str, int>{"jfsh:1: read-only variable: cc\n", 0}));
  EXPECT_EQ(run_binary("typeset -T AA aa=(a b); readonly aa; typeset -i AA"),
            (s::pair<str, int>{"jfsh:1: read-only variable: aa\n", 0}));
  EXPECT_EQ(run_binary("typeset -i path; echo no"),
            (s::pair<str, int>{"jfsh:typeset:1: path: can't change type of a special parameter\n",
                               1}));
}

TEST(BuiltinsM17c, DynamicNamedDirectories) {
  // zsh_directory_name and $zsh_directory_name_functions (zsh's
  // subst_string_by_hook): `n` for ~[name], `d` for the abbreviation; the
  // first that returns 0 with $reply an array; $? stays (zsh 5.9).
  expect_cases({
    {"zsh_directory_name() { [[ $1 == n && $2 == foo ]] && { reply=(/tmp/foo); return 0 }; "
     "[[ $1 == d && $2 == /tmp/foo* ]] && { reply=(foo 8); return 0 }; return 1 }; "
     "echo ~[foo] ~[foo]/x ~[foo]bar; a=~[foo]:~[foo]; echo $a; echo ${(D):-/tmp/foo/sub}; "
     "print -D /tmp/foo/sub /tmp/foobar; echo \"~[foo]\" ~\"[foo]\"; echo ~[nope]; echo after",
     "/tmp/foo /tmp/foo/x /tmp/foobar\n/tmp/foo:/tmp/foo\n~[foo]/sub\n~[foo]/sub ~[foo]bar\n"
     "~[foo] ~[foo]\n",
     "jfsh:1: no directory expansion: ~[nope]\n"},
    {"h1() { [[ $1 == n && $2 == a ]] && { reply=(/A); return 0 }; return 1 }; "
     "h2() { [[ $1 == n ]] && { reply=(/B extra); return 0 }; "
     "[[ $1 == d && $2 == /B* ]] && { reply=(bee 2); return 0 }; return 1 }; "
     "zsh_directory_name_functions=(h1 nosuch h2); echo ~[a] ~[b]/x; print -D /B/x /A/y; "
     "false; echo ~[a] $?; setopt nonomatch; echo ~[zz]; HOME=/B; print -D /B/x; "
     "hash -d BB=/B/x; print -D /B/x/y",
     "/A /B/x\n~[bee]/x /A/y\n/A 1\n/B\n~/x\n~/x/y\n",
     ""},
    {"zsh_directory_name() { reply=/S; return 0 }; echo ~[b]",
     "",
     "jfsh:1: no directory expansion: ~[b]\n"},
    {"zsh_directory_name() { echo called $1 $2 >&2; return 1 }; echo ~[a/b]x",
     "",
     "called n a/b\njfsh:1: no directory expansion: ~[a/b]\n"},
  });
}

TEST(BuiltinsM17c, ChaseLinksForAUsersHome) {
  // Under CHASE_LINKS ~user is the real path of the user's home (zsh's
  // xsymlink: macOS's /var/root is /private/var/root).
  struct passwd* pw = ::getpwnam("root");
  ASSERT_NE(pw, nullptr);
  str home = pw->pw_dir;
  char buf[PATH_MAX];
  str chased = ::realpath(home.c_str(), buf) ? str(buf) : home;
  Shell sh;
  EXPECT_EQ(sh.run("echo ~root/x").out, home + "/x\n");
  EXPECT_EQ(sh.run("setopt chaselinks; echo ~root/x").out, chased + "/x\n");
}

TEST(BuiltinsM17c, AutoloadZwcFilesAndFlockFds) {
  // `autoload -w` refuses what isn't a `.zwc` file (zsh's messages; the
  // files zcompile writes are in zcompile_test.cpp);
  // a lock zsystem flock holds keeps a subshell's last command from
  // running in its place, unless it is -e (left open across exec) or
  // given back (zsh's fdtable_flocks).
  TempDir dir;
  auto bad = dir.file("bad.zwc", "not wordcode", sf::perms::owner_all);
  Shell sh;
  auto r = sh.run("autoload -w /nonexistent/x; echo $?; autoload -w /nonexistent/y.zwc z; "
                  "echo $?; autoload -w " + (dir.path / "bad").string() + "; echo $?");
  EXPECT_EQ(r.out, "1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:autoload:1: can't open zwc file: /nonexistent/x.zwc\n"
                   "jfsh:autoload:1: can't open zwc file: /nonexistent/y.zwc\n"
                   "jfsh:autoload:1: can't open zwc file: z.zwc\n"
                   "jfsh:autoload:1: invalid zwc file: " + bad.string() + "\n");
  str test = "p=$sysparams[pid]; /bin/sh -c \"[ \\$PPID = $p ] && echo forked || echo inplace\"";
  // (A lock fd closed by a redirection isn't counted any more: zsh's
  // zclose.)
  r = sh.run("zmodload zsh/system; ( zsystem flock /dev/null; " + test + " ); "
             "( zsystem flock -e /dev/null; " + test + " ); "
             "( zsystem flock -f fd /dev/null; zsystem flock -u $fd; " + test + " ); "
             "( zsystem flock -f fd /dev/null; exec {fd}>&-; " + test + " )");
  EXPECT_EQ(r.out, "forked\ninplace\ninplace\ninplace\n");
  EXPECT_EQ(r.err, "");
}

// M17's leftover, done in M18: `typeset -T` of a special pair in a
// function makes both local, and the outer values come back after it
// (zsh 5.9).
TEST(BuiltinsM18, TypesetTieOfASpecialInAFunction) {
  // (The binary: the in-process shell has no special pairs.)
  auto [out, rc] = run_binary("PATH=/a:/b; f() { typeset -T PATH path=(/bin); "
                              "echo in:$PATH $path; }; f; echo $PATH $path; MANPATH=/m; "
                              "g() { typeset -T MANPATH manpath=(/x /y) }; g; "
                              "echo $MANPATH $manpath ${(t)manpath}; "
                              "h() { local path=(/q); echo $PATH }; h; echo $PATH");
  EXPECT_EQ(out, "in:/bin /bin\n/a:/b /a /b\n/m /m array-tied-special\n/q\n/a:/b\n");
  EXPECT_EQ(rc, 0);
}

// zsh/rlimits' limit and unlimit (M18: `limit coredumpsize 0` is a common
// .zshrc line): without -s they set the limits of the commands the shell
// starts, not its own; units and messages as zsh 5.9's.
TEST(BuiltinsM18, LimitAndUnlimit) {
  Shell sh;
  auto r = sh.run("limit coredumpsize 0; limit core; limit cputime 1:30; limit cputime; "
                  "( ulimit -t ); /bin/sh -c 'ulimit -t'; limit cputime 2m; limit cputime; "
                  "limit cputime 1h; limit cputime; limit stacksize 2M; limit stack; "
                  "limit filesize 100; limit filesize; limit descriptors 64; limit desc; "
                  "limit cputime 1:2:3; limit cputime");
  EXPECT_EQ(r.out, "coredumpsize    0kB\ncputime         0:01:30\n90\n90\n"
                   "cputime         0:02:00\ncputime         1:00:00\nstacksize       2MB\n"
                   "filesize        100kB\ndescriptors     64\ncputime         0:01:02\n");
  EXPECT_EQ(r.err, "");
  r = sh.run("limit desc x; limit filesize 3x; limit m; limit nosuch; limit -x; unlimit -y; "
             "unlimit nosuch");
  EXPECT_EQ(r.err, "jfsh:limit:1: limit must be a number\n"
                   "jfsh:limit:1: unknown scaling factor: x\n"
                   "jfsh:limit:1: ambiguous resource specification: m\n"
                   "jfsh:limit:1: no such resource: nosuch\n"
                   "jfsh:limit:1: bad option: -x\n"
                   "jfsh:unlimit:1: bad option: -y\n"
                   "jfsh:unlimit:1: no such resource: nosuch\n");
  // unlimit: the soft limit up to the hard one; -s sets the shell's own.
  r = sh.run("unlimit cputime; [[ $(limit cputime) == $(limit -h cputime) ]] && echo hard; "
             "( limit -s coredumpsize 1k; ulimit -c; limit -h coredumpsize 1k; "
             "limit -h coredumpsize; limit coredumpsize 2k; echo $? )");
  EXPECT_EQ(r.out, "hard\n2\ncoredumpsize    1kB\n1\n");
  EXPECT_EQ(r.err, "jfsh:limit:1: limit exceeds hard limit\n");
}

// getln (`read -zr`) and pushln (`print -nz`), zsh's core builtins that
// run-help uses (M18).
TEST(BuiltinsM18, GetlnAndPushln) {
  Shell sh;
  auto r = sh.run("print -z 'a b'; getln x; echo \"[$x] $?\"; getln y; echo \"[$y] $?\"; "
                  "pushln a 'b\\tc' -n; read -z y; echo \"[$y]\"; getln -x v; echo $?; "
                  "print -z one; print -z two; getln -A arr; echo $arr; whence -w getln pushln");
  EXPECT_EQ(r.out, "[a b] 0\n[] 1\n[a b\tc -n]\n1\ntwo\ngetln: builtin\npushln: builtin\n");
  EXPECT_EQ(r.err, "jfsh:getln:1: bad option: -x\n");
  // (A first `--` goes, as for any builtin without options.)
  r = sh.run("pushln -- -n; getln v; echo \"[$v]\"; pushln --; getln v; echo $? \"[$v]\"; "
             "pushln -- --; getln v; echo \"[$v]\"");
  EXPECT_EQ(r.out, "[-n]\n1 []\n[--]\n");
}

}  // namespace
}  // namespace jfsh
