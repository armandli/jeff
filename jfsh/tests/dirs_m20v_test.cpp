// M20 phase 20v: the shell's own idea of its directory (zsh's pwd), and the
// directory builtins ported from zsh's bin_cd and its helpers: `pushd -`,
// `~+`, a relative cd, pwd, dirs and the prompt read the shell's
// directory, not $PWD; a logical `..` needs a directory before it; `cd -s`
// walks $CDPATH's paths without links and names the argument; CDABLE_VARS
// takes a path after the name; popd, pushd, dirs and pwd's edge cases.
// Expected values from zsh 5.9 (`zsh -f`), run in the same tree.

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>

namespace jfsh {
namespace {

using test::InDir;
using test::Shell;
using test::TempDir;

// Builds the tree (r/a/b, home/h1, l -> r, r/a/up -> ../.., a file f) in
// a new directory, $T, its real path, and runs `script` after; T stands
// for it in `out` and `err`.
void expect_in_tree(strv script, strv out, strv err) {
  TempDir dir;
  InDir in{dir.path};
  str t = test::sf::canonical(dir.path).string();
  Shell sh;
  sh.params.assign("T", t, PM_SCALAR);
  sh.params.assign("HOME", t + "/home", PM_SCALAR);
  auto r = sh.run("cd $T; mkdir -p r/a/b home/h1; ln -s r l; ln -s ../.. r/a/up; : > f\n"
                  + str(script));
  auto unroot = [&](str s) {
    for (s::size_t at; (at = s.find(t)) != str::npos;) s.replace(at, t.size(), "T");
    return s;
  };
  EXPECT_EQ(unroot(r.out), out) << script;
  EXPECT_EQ(unroot(r.err), err) << script;
}

// `pushd -` (and `popd -`, which changes to nothing new) is the shell's own
// previous directory, as `cd -`, not $OLDPWD.
TEST(DirsM20v, PushdMinusIsThePreviousDirectory) {
  expect_in_tree("(cd l; pushd -q /; pushd -; print -r -- $PWD; dirs -l)\n"
                 "(cd l; OLDPWD=/x; pushd -q -; print -r -- $PWD; dirs -l)\n"
                 "(cd r; cd ..; pushd -; print -r -- $PWD; dirs -l)\n"
                 "(cd l; pushd -q a; popd -q -; print -r -- $? $PWD; dirs -l)\n",
                 "T/l\n"
                 "T/l / T/l\n"
                 "T\n"
                 "T T/l\n"
                 "T/r\n"
                 "T/r T\n"
                 "0 T/l/a\n"
                 "T/l/a T/l\n",
                 "");
}

// The shell keeps its own directory (zsh's pwd): assigning, unsetting or
// making $PWD local changes neither `~+`, a relative cd, pwd, dirs nor
// the prompt's %~ and %/; a change of directory sets $PWD again.
TEST(DirsM20v, TheShellsOwnDirectory) {
  expect_in_tree("(cd l; PWD=/x; print -r -- ~+ ~0; cd .; print -r -- $PWD)\n"
                 "(cd l; PWD=/usr; cd a; print -r -- $PWD; PWD=/usr; pwd; pwd -L; pwd -P; "
                 "dirs -l)\n"
                 "(cd l; unset PWD; print -r -- ~+; cd a; print -r -- $PWD)\n"
                 "(cd l; f() { local PWD=/x; print -r -- ~+; cd a; print -r -- $PWD; }; f; "
                 "print -r -- $PWD)\n"
                 "(cd l; PWD=(a b); cd a; typeset -p PWD)\n"
                 "(cd l; PWD=/x; print -rP -- '%~ %/ %d %1~ %c')\n"
                 "(cd l; PWD=/x; cd -; cd -; print -r -- $PWD ~-)\n",
                 "T/l T/l\n"
                 "T/l\n"
                 "T/l/a\n"
                 "T/l/a\n"
                 "T/l/a\n"
                 "T/r/a\n"
                 "T/l/a\n"
                 "T/l\n"
                 "T/l/a\n"
                 "T/l\n"
                 "T/l/a\n"
                 "T/l\n"
                 "export PWD=T/l/a\n"
                 "T/l T/l T/l l l\n"
                 "T/l T\n",
                 "");
}

// A logical `x/..` goes only when x is a directory (zsh's fixdir), else the
// path is tried as it is; CHASE_DOTS reads `..` physically.
TEST(DirsM20v, ALogicalParentMustBeADirectory) {
  expect_in_tree("(cd l; cd nope/..; print -r -- $? $PWD)\n"
                 "(cd l; cd f/..; print -r -- $? $PWD)\n"
                 "(cd l; cd a/nope/../b; print -r -- $? $PWD)\n"
                 "(cd l/a; cd ..; print -r -- $PWD; cd a/up/..; print -r -- $PWD; cd up/../..; "
                 "print -r -- $PWD)\n"
                 "(cd l/a; setopt chasedots; cd ..; print -r -- $PWD)\n"
                 "(cd l/a/up/l; setopt chasedots; cd -L ..; print -r -- $PWD)\n",
                 "1 T/l\n"
                 "1 T/l\n"
                 "1 T/l\n"
                 "T/l\n"
                 "T/l/a\n"
                 "T/l\n"
                 "T/r\n"
                 "T\n",
                 "jfsh:cd:2: no such file or directory: nope/..\n"
                 "jfsh:cd:3: no such file or directory: f/..\n"
                 "jfsh:cd:4: no such file or directory: a/nope/../b\n");
}

// In a directory removed under the shell: `cd .` keeps the logical path,
// and `..` that fixdir can't take is chased (zsh's cd_new_pwd).
TEST(DirsM20v, ARemovedDirectory) {
  expect_in_tree("(mkdir -p r/z; cd l/z; rmdir ../z; cd .; print -r -- $? $PWD; cd ..; "
                 "print -r -- $? $PWD; pwd)\n"
                 "(mkdir -p r/z; cd l/z; rmdir ../z; cd ../a; print -r -- $? $PWD)\n",
                 "0 T/l/z\n"
                 "0 T/r\n"
                 "T/r\n"
                 "0 T/r/a\n",
                 "");
}

// `cd -s` walks a $CDPATH entry's path too, without links, and the error
// names the argument (zsh's cd_try_chdir and cd_do_chdir).
TEST(DirsM20v, CdSNamesTheArgument) {
  expect_in_tree("(CDPATH=$T/l; cd -s a; print -r -- $? $PWD)\n"
                 "(CDPATH=l; cd -s a; print -r -- $? $PWD)\n"
                 "(CDPATH=r; cd -s a; print -r -- $? $PWD)\n"
                 "(setopt posixcd; CDPATH=$T/l; cd -s a; print -r -- $? $PWD)\n"
                 "(cd -s l; print -r -- $?; cd -s $T/r/a; print -r -- $? $PWD; cd -s up; "
                 "print -r -- $?)\n"
                 "(cd l; cd -s a; print -r -- $? $PWD; cd -sP .; print -r -- $?)\n",
                 "1 T\n"
                 "1 T\n"
                 "0 T/r/a\n"
                 "1 T\n"
                 "1\n"
                 "0 T/r/a\n"
                 "1\n"
                 "0 T/l/a\n"
                 "0\n",
                 "jfsh:cd:2: not a directory: a\n"
                 "jfsh:cd:3: not a directory: a\n"
                 "jfsh:cd:5: not a directory: a\n"
                 "jfsh:cd:6: not a directory: l\n"
                 "jfsh:cd:6: not a directory: up\n");
}

// CDABLE_VARS takes the name before the first `/` (zsh's cd_able_vars),
// with -s, -P and named directories too.
TEST(DirsM20v, CdableVarsWithAPath) {
  expect_in_tree("(setopt cdablevars; v=$T/r; cd v/a; print -r -- $? $PWD)\n"
                 "(setopt cdablevars; v=$T/l; cd v/a/b; print -r -- $? $PWD; cd -s v/a; "
                 "print -r -- $?)\n"
                 "(setopt cdablevars; v=$T/l; cd -P v/a; print -r -- $? $PWD)\n"
                 "(setopt cdablevars; v=$T/r; cd -s v/a; print -r -- $? $PWD)\n"
                 "(setopt cdablevars; hash -d nd=$T/r; cd nd/; print -r -- $? $PWD)\n"
                 "(setopt cdablevars; v=$T/f; cd v; print -r -- $?; v=$T/r; cd v/nope; "
                 "print -r -- $?)\n",
                 "0 T/r/a\n"
                 "0 T/l/a/b\n"
                 "1\n"
                 "0 T/r/a\n"
                 "0 T/r/a\n"
                 "0 T/r\n"
                 "1\n"
                 "1\n",
                 "jfsh:cd:3: not a directory: v/a\n"
                 "jfsh:cd:7: not a directory: v\n"
                 "jfsh:cd:7: no such file or directory: v/nope\n");
}

// zsh's cd_get_dest and cd_new_pwd as they are: popd with a word that is
// not ±N, popd's own options (q), a failed popd or pushd leaving the stack
// as zsh does, `cd +0`, `cd ''` changing to the same directory.
TEST(DirsM20v, PopdPushdAndCdEdgeCases) {
  expect_in_tree("(pushd -q r; popd x; print -r -- $? $PWD; dirs -l)\n"
                 "(pushd -q r; popd -s; print -r -- $? $PWD; dirs -l; popd a b; print -r -- $?)\n"
                 "(dirs /nonexist; popd; print -r -- $?; dirs -l)\n"
                 "(dirs /nonexist $T/r; pushd; print -r -- $?; dirs -l)\n"
                 "(dirs /nonexist $T/r; cd +1; print -r -- $?; dirs -l)\n"
                 "(pushd -q r; pushd -q a; cd +0; dirs -l)\n"
                 "(pushd -q r; pushd -q a; setopt autopushd; cd +0; dirs -l; cd -1; dirs -l)\n"
                 "(cd r; chpwd() { print -r -- chpwd $OLDPWD; }; cd ''; print -r -- $? $PWD)\n",
                 "0 T/r\n"
                 "T/r T\n"
                 "0 T/r\n"
                 "T/r T\n"
                 "1\n"
                 "1\n"
                 "T\n"
                 "1\n"
                 "T T T/r\n"
                 "1\n"
                 "T /nonexist T/r\n"
                 "T/r/a T\n"
                 "T/r/a T/r T\n"
                 "T/r T/r/a T\n"
                 "chpwd T/r\n"
                 "0 T/r\n",
                 "jfsh:popd:3: too many arguments\n"
                 "jfsh:popd:4: no such file or directory: /nonexist\n"
                 "jfsh:pushd:5: no such file or directory: /nonexist\n"
                 "jfsh:cd:6: no such file or directory: /nonexist\n");
}

// `dirs -c` with arguments sets the stack, -v and -p print it whatever the
// arguments; pwd's -r and -P win over -L; DIRSTACKSIZE is evaluated, an
// error ending the line.
TEST(DirsM20v, DirsAndPwdOptions) {
  expect_in_tree("(dirs -c x; dirs -l; dirs -v r a; print -r -- $?; dirs -l)\n"
                 "(cd l; pwd -rL; pwd -LP; pwd -PL; setopt chaselinks; pwd; pwd -L)\n"
                 "(DIRSTACKSIZE=2+2; pushd -q r; pushd -q /; pushd -q /usr; pushd -q /bin; "
                 "dirs -l)\n"
                 "(DIRSTACKSIZE='1+'; pushd -q r; print -r -- not reached); print -r -- $?\n",
                 "T x\n"
                 "0\tT\n"
                 "1\tx\n"
                 "0\n"
                 "T x\n"
                 "T/r\n"
                 "T/r\n"
                 "T/r\n"
                 "T/r\n"
                 "T/l\n"
                 "/bin /usr / T/r\n"
                 "0\n",
                 "jfsh:5: bad math expression: operand expected at end of string\n");
}

// `~N`, `~+N` and `~-N` swap under PUSHD_MINUS (zsh's dstackent); one past
// the stack is left as written without NOMATCH.
TEST(DirsM20v, TildeStackEntries) {
  expect_in_tree("(pushd -q r; pushd -q a; print -r -- ~0 ~1 ~2 ~-0 ~-1 ~-2 ~+0 ~+2)\n"
                 "(pushd -q r; pushd -q a; setopt pushdminus; "
                 "print -r -- ~0 ~1 ~2 ~-0 ~-1 ~-2 ~+0 ~+2)\n"
                 "(pushd -q r; setopt nonomatch; print -r -- ~3 ~-3 ~+3 ~09)\n"
                 "(pushd -q r; print -r -- ~3)\n",
                 "T/r/a T/r T T T/r T/r/a T/r/a T\n"
                 "T/r/a T/r T T/r/a T/r T T T/r/a\n"
                 "~3 ~-3 ~+3 ~09\n",
                 "jfsh:5: not enough directory stack entries.\n");
}

// A failed `cd -s` from a directory that can be searched but not read goes
// back there (zsh's lchdir and restoredir).
TEST(DirsM20v, AnUnreadableDirectory) {
  expect_in_tree("(mkdir np; chmod 300 np; cd np; cd -s $T/l/a; print -r -- $?; pwd; /bin/pwd; "
                 ": > zz; cd ..; chmod 700 np; ls np)\n"
                 "(mkdir nq; chmod 100 nq; cd nq; cd -s $T/l/a; print -r -- $?; /bin/pwd; "
                 "cd ..; chmod 700 nq)\n",
                 "1\n"
                 "T/np\n"
                 "T/np\n"
                 "zz\n"
                 "1\n"
                 "T/nq\n",
                 "jfsh:cd:2: not a directory: T/l/a\n"
                 "jfsh:cd:3: not a directory: T/l/a\n");
}

// Paths longer than PATH_MAX: changed to a piece at a time (zsh's zchdir),
// the real directory found by walking up (zgetdir).
TEST(DirsM20v, PathsLongerThanPathMax) {
  expect_in_tree("n=${(l:200::d:)}\n"
                 "(for i in {1..6}; do mkdir $n; cd $n; print -n $(( ${#PWD} - ${#T} )) ''; "
                 "done; cd ..; print $(( ${#PWD} - ${#T} ))\n"
                 " print $(( $(pwd -P | wc -c) - ${#T} )); cd -s ..; "
                 "print -r -- $? $(( ${#PWD} - ${#T} )))\n"
                 "(cd $T/$n/$n/$n/$n/$n/$n/../$n; print -r -- $? $(( ${#PWD} - ${#T} )))\n"
                 "rm -rf $n\n",
                 "201 402 603 804 1005 1206 1005\n"
                 "1006\n"
                 "0 804\n"
                 "0 1206\n",
                 "");
}

// $jobdirs, `jobs -d` and the `_` a program is given read the shell's
// directory, not $PWD.
TEST(DirsM20v, ReadersOfTheShellsDirectory) {
  expect_in_tree("cd l; zmodload zsh/parameter; sleep 0.3 & PWD=/x; print -r -- ${jobdirs}; "
                 "cd a; sleep 0.3 & print -r -- ${(o)jobdirs}; jobs -d; wait; cd $T\n"
                 "(cd l; print '#!/bin/sh\\necho $_' > s; chmod +x s; PWD=/x; ./s)\n",
                 "T/l\n"
                 "T/l T/l/a\n"
                 "[1]  - running    sleep 0.3\n"
                 "(pwd : T/l)\n"
                 "[2]  + running    sleep 0.3\n"
                 "(pwd : T/l/a)\n"
                 "T/l/./s\n",
                 "");
}

// An unquoted `(` ends a tilde's name (zsh's isend): a glob qualifier
// after `~+`, `~`, `~N`, `~-` applies to the directory.
TEST(DirsM20v, GlobQualifierAfterATilde) {
  expect_in_tree("(cd r; pushd -q a; print -r -- ~+(:t) ~(:t) ~1(:t) ~-(:t) ~+(/:t) ~+'(:t)')\n",
                 "a home r r a ~+(:t)\n",
                 "");
}

// A failed `cd -s` that can't go back (the directory can't be searched)
// goes home, else to `/`, telling the walk's error and nothing more (zsh's
// lchdir).
TEST(DirsM20v, LostCurrentDirectory) {
  expect_in_tree("(mkdir d; cd d; chmod 000 .; cd -s /nonexist; print -r -- not reached)\n"
                 "print -r -- $?; chmod 700 d\n"
                 "(mkdir e; cd e; chmod 000 .; HOME=; cd -s /nonexist\n"
                 " print -r -- $PWD; pwd)\n"
                 "chmod 700 e\n"
                 "(mkdir g; cd g; chmod 000 .; pushd -s $T/l\n"
                 " print -r -- $? $PWD; dirs -l)\n"
                 "chmod 700 g\n",
                 "1\n",
                 "jfsh:2: lost current directory: no such file or directory: changed to `T/home'\n"
                 "jfsh:4: lost current directory: no such file or directory: changed to `/'\n"
                 "jfsh:7: lost current directory: permission denied: changed to `T/home'\n");
}

}  // namespace
}  // namespace jfsh
