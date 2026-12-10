// M20 phase 20o: the small classes zsh 5.9's test suite skipped for
// (jfsh/tests/ztst/skip.txt), checked against zsh 5.9 (`zsh -f`): a
// scalar for an array under KSH_ARRAYS and an array added to a range
// (A06), cd -s and cd without $HOME (B01), `-v` on an array's elements
// (C02), %_ in PS4 (D01), `=(…)` in ${…} and process substitutions that
// don't parse (D03), searches of an unset parameter (E03), a local of a
// read-only special (V04) and zsystem flock's retry interval (V14).

#include <string>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// A06 #37, #78: under KSH_ARRAYS an array's name alone is its element 0:
// a scalar assigned (or added with `+=`, read, a loop's, `${x::=v}`,
// arithmetic's) goes there and the array stays; an association takes no
// scalar.  In front of a command the parameter is made anew (zsh's
// addvars unsets it).
TEST(SmallClassesM20o, KshArraysNameIsElementZero) {
  expect("setopt ksharrays\n"
         "a=(first second); a+=last; print -l \"${a[@]}\"\n"
         "a=x; typeset -p a\ne=(); e=y; typeset -p e\n"
         "f() { local -a d=(1 2); d=w; typeset -p d; read d <<< r; typeset -p d; }; f\n"
         "x=(1 2); (( x += 4 )); (( y = x * 2 )); for x in m; do :; done; typeset -p x y\n"
         ": ${x::=v}; typeset -p x\n"
         "typeset -A h=(k v); (h=z); echo $?; (h+=z); echo $?; (( h = 3 )); typeset -p h\n"
         "A=(first second); A=\"${A[*]}\" /bin/sh -c 'echo $A'; print -l \"${A[@]}\"\n"
         "g() { echo \"${(t)A} $A\"; }; A+=x g; typeset -p A\n"
         "typeset -T ZQ zq; zq=(a b); zq=c; echo $ZQ\n",
         "firstlast\nsecond\ntypeset -a a=( x second )\ntypeset -a e=( y )\n"
         "typeset -a d=( w 2 )\ntypeset -a d=( r 2 )\ntypeset -a x=( m 2 )\ntypeset -i y=10\n"
         "typeset -a x=( v 2 )\n1\n1\ntypeset -A h=( [k]=v )\nfirst second\nfirst\nsecond\n"
         "scalar-export x\ntypeset -a A=( first second )\nc:b\n",
         "jfsh:8: h: attempt to set associative array to scalar\n"
         "jfsh:8: h: attempt to set associative array to scalar\n");
}

// A06 #66: an array added to a range goes in by the range's end alone
// (zsh's assignaparam with ASSPM_AUGMENT, then setarrvalue).
TEST(SmallClassesM20o, ArrayAddedToARange) {
  expect("for r in 3,0 1,-10 -1,-3 -1,-10 -10,-10 2,-1 -2,-2 5,0 1,-5 1,-4 3,1; do\n"
         "  a=(1 2 3 4); eval \"a[$r]+=(x)\"; echo \"$r: ${(q)a}\"\n"
         "done\nsetopt ksharrays\n"
         "for r in -1,-3 2,1 0,0 1,-5; do a=(1 2 3 4); eval \"a[$r]+=(x)\"; echo \"k$r: ${a[@]}\"; "
         "done\n",
         "3,0: 1\\ 2\\ 3\\ 4\\ \\ x\n1,-10: x\\ 1\\ 2\\ 3\\ 4\n-1,-3: 1\\ 2\\ x\\ 3\\ 4\n"
         "-1,-10: x\\ 1\\ 2\\ 3\\ 4\n-10,-10: x\\ 1\\ 2\\ 3\\ 4\n2,-1: 1\\ 2\\ 3\\ 4\\ x\n"
         "-2,-2: 1\\ 2\\ 3\\ x\\ 4\n5,0: 1\\ 2\\ 3\\ 4\\ \\ x\n1,-5: x\n1,-4: 1\\ x\\ 2\\ 3\\ 4\n"
         "3,1: 1\\ x\\ 2\\ 3\\ 4\nk-1,-3: 1 2 x 3 4\nk2,1: 1 2 x 3 4\nk0,0: 1 x 2 3 4\nk1,-5: x\n");
  // A scalar's too: after character N for an end N > 0, else after
  // N + size + 1; one 0 there takes the first character's place.
  expect("for r in -1,-3 3,1 2 -1 1,-10 2,9 1,0 -2,-2 1,-5 1,-4 -5; do\n"
         "  s=abcd; eval \"s[$r]+=Y\"; print -n \"$r $s \"\ndone\necho\n",
         "-1,-3 abYcd 3,1 aYbcd 2 abYcd -1 abcdY 1,-10 Yabcd 2,9 abcdY 1,0 abcdY -2,-2 abcYd "
         "1,-5 Ybcd 1,-4 aYbcd -5 Ybcd \n");
}

// B01 #4: `cd -s` refuses a symbolic link anywhere on the way: the
// path from / through $PWD, else the name as given (zsh's lchdir with
// `hard`), `not a directory` for a link, dangling or not.
TEST(SmallClassesM20o, CdWithoutSymbolicLinks) {
  TempDir t;
  expect("(cd " + t.path.string() + "\nmkdir -p real/sub; touch zq_x\n"
         "ln -s nonexistent zq_l; ln -s real zq_rl; ln -s zq_x zq_l2\n"
         "for d in zq_l zq_l2 zq_nope zq_x zq_rl zq_rl/sub real real/../real/sub; do\n"
         "  (cd -s $d && echo ok $d ${PWD:t})\n"
         "done\ncd zq_rl; (cd -s sub; echo $? ${PWD:t}); (cd -s ../real; echo $? ${PWD:t}))\n",
         "ok real real\nok real/../real/sub sub\n0 sub\n0 real\n",
         "jfsh:cd:5: not a directory: zq_l\njfsh:cd:5: not a directory: zq_l2\n"
         "jfsh:cd:5: no such file or directory: zq_nope\njfsh:cd:5: not a directory: zq_x\n"
         "jfsh:cd:5: not a directory: zq_rl\njfsh:cd:5: not a directory: zq_rl/sub\n");
}

// B01 #5: a shell not run as zsh has no $HOME unless the environment gives
// one: cd and pushd alone say so (zsh's `home` is null).  One assigned or
// unset since, or empty, stays put.  Run as zsh, by either name, the
// shell calls itself zsh.
TEST(SmallClassesM20o, CdWithoutHome) {
  TempDir t;
  str jfsh = JFSH_BINARY;
  str zsh = (t.path / "zsh").string();
  test::sf::create_symlink(jfsh, zsh);
  expect("(unset HOME; ARGV0=sh " + jfsh + " -c 'cd; echo $?; pushd; echo $?')\n"
         "(unset HOME; ARGV0=sh " + zsh + " -c 'cd'; echo $?)\n"
         "(unset HOME; ARGV0=sh " + jfsh + " -c 'unset HOME; cd; echo $?')\n"
         "(unset HOME; ARGV0=ksh " + jfsh + " -c 'HOME=; cd; echo $?')\n"
         "(unset HOME; " + jfsh + " -fc 'echo ${+HOME}')\n",
         "1\n1\n1\n0\n0\n1\n",
         "jfsh:cd:1: HOME not set\njfsh:pushd:1: HOME not set\nzsh:cd:1: HOME not set\n");
}

// C02 #45: `-v` on an array's element or range is zsh's issetvar: the
// slice's end is within the array; `[@]` is false and `[*]` true; a
// search with (i) or (I) ends one past the index it gives, one with (r)
// or (R) at it.
TEST(SmallClassesM20o, VCondOnArrayElements) {
  expect("arr=( 1 2 3 4 ) empty=()\n"
         "for t in arr 'arr[1,4]' 'arr[1]' 'arr[4]' 'arr[-4]' 'arr[(i)3]' 'arr[(i)x]' 'arr[0]' \\\n"
         "    'arr[5]' 'arr[-5]' 'arr[2][1]' 'arr[3]extra' empty 'empty[1]' 'arr[@]' 'arr[*]' \\\n"
         "    'empty[@]' 'empty[*]' 'arr[(r)3]' 'arr[(r)x]' 'arr[(I)x]' 'arr[2,1]' 'arr[5,6]' \\\n"
         "    'arr[0,1]' 'arr[(i)4]' 'arr[(r)4]' 'arr[(R)x]' 'arr[-1,-10]' 'arr[-10,-1]' \\\n"
         "    'arr[(n:2:i)3]'; do\n"
         "  [[ -v $t ]]; print -n $?\ndone\necho\ntypeset -A h=(a 1)\n"
         "for t in 'h[a]' 'h[b]' 'h[@]' 'h[*]'; do [[ -v $t ]]; print -n $?; done; echo\n"
         "setopt ksharrays\n"
         "for t in 'arr[(i)4]' 'arr[(I)x]' 'arr[(r)4]' 'arr[(R)x]' 'arr[0]' 'arr[4]' \\\n"
         "    'arr[0,4]'; do\n  [[ -v $t ]]; print -n $?\ndone\necho\n"
         "unsetopt ksharrays; setopt kshzerosubscript\n"
         "[[ -v arr[0] && -v arr[0,0] && -v arr[(R)x] ]]; echo $?\n",
         "000000111111011010010010101101\n0110\n0001011\n0\n");
  // A second bound with flags of its own is read as ${+…} reads it.
  expect("a=(1 2 3)\n[[ -v a[2,(i)3] ]]; echo $?\n[[ -v a[1,(r)2] ]]; echo $?\necho after\n",
         "0\n0\nafter\n");
}

// D01 #3: %_ names the constructs the code runs inside (zsh's cmdstack,
// pushed by execif, the loops, execcase, `{ }` and always, a `&&` or `||`
// run, a pipeline's later stages, `[[ ]]`, `(( ))` and the
// substitutions; a function starts with none); %^ innermost first.
TEST(SmallClassesM20o, PromptCmdStack) {
  expect("PS4='%_> '\nsetopt xtrace\n"
         "if true; then true; elif false; then :; else false; fi\n"
         "if false; then :; elif true; then :; fi\n"
         "for i in 1; do (( i )); done\nwhile false; do :; done\nrepeat 1 true\n"
         "{ true } always { true }\ntrue && true || true\n[[ -n $(true) ]]\n"
         "f() { if true; then :; fi }\nif true; then f; fi\nunsetopt xtrace\n"
         "if true; then print -P '[%_] [%^] [%1_] [%-1_] [%(1_.y.n)] [%(2_.y.n)]'; fi\n"
         "for i in 1; do while true; do print -P '%_|%^|%1^|%-1^'; break; done; done\n"
         "true && print -P %_ ; false || print -P %_\ntrue | { print -P %_ }\n"
         "case a in a) print -P %_;; esac\n"
         "repeat 1 { select s in a; do print -P %_; break; done <<< 1 } 2>/dev/null\n"
         "x=$(print -P %_); echo $x; (( $(print -P %_ >&2; echo 1) ))\nprint -P \"[%_]\"\n",
         "[then] [then] [then] [then] [y] [n]\nfor while|while for|while|for\ncmdand\ncmdor\n"
         "pipe cursh\ncase\nrepeat select\ncmdsubst\n[]\n",
         "if> true\nthen> true\nif> false\nelif> true\nelif-then> :\nfor> i=1\nfor> ((  i  ))\n"
         "while> false\nrepeat> true\ncursh> true\nalways> true\n> true\ncmdand> true\n"
         "> [[cond cmdsubst> true\n> [[ -n '' ]]\nif> true\nthen> f\nif> true\nthen> :\n"
         "> unsetopt xtrace\nmath cmdsubst\n");
  // A trap's code starts outside them (zsh's dotrap: zcontext_save).
  expect("trap 'print -P z%_' ZERR; if true; then false; fi; trap - ZERR\n"
         "trap 'print -P d%_' DEBUG; if true; then :; fi; trap - DEBUG\n"
         "trap 'print -P c%_' USR1; if true; then kill -USR1 $$; fi\n",
         "z\nd\nd\nd\nd\nc\n");
}

// D03 #9, #20: `=(…)` at the start of a ${…} operand or a replacement is
// a process substitution, up to the first unquoted `)` (zsh's
// stringsubst; none: `unterminated`); a process substitution's text is
// parsed in the shell at the line it is on, and one that doesn't parse
// ends the line (zsh's parsecmd).
TEST(SmallClassesM20o, ProcessSubstitutionInEnclosedContext) {
  expect("print something=${:-=(echo 'C,D),(F,G)'}\necho not here\n", "",
         "jfsh:1: unterminated `=(...)'\n", 1);
  expect("print ${:-=(}\n", "", "jfsh:1: unterminated `=(...)'\n", 1);
  expect("cat ${:-=(echo a)} ${x:-=(echo b)}; x=1; cat ${x:+=(echo c)}\n"
         "y=abc; cat ${y/b/=(echo d)}c 2>&1 | sed 's/.*zsh[^ ]*c/F/'\n"
         "print -r -- \"${:-=(echo f)}\" ${:-\"=(echo g)\"}\ncat ${:-=(echo 'h  i')}\n",
         "a\nb\nc\nF: No such file or directory\n=(echo f) =(echo g)\nh i\n");
  expect("print ${:-=(if)}\necho no\n", "",
         "jfsh:1: parse error near `if'\njfsh:1: parse error in process substitution\n", 1);
  expect("print <(if)\necho no\n", "",
         "jfsh:1: parse error near `if'\njfsh:1: parse error in process substitution\n", 1);
  expect("cat < <(if); echo $?\n", "1\n",
         "jfsh:1: parse error near `if'\njfsh:1: parse error in process substitution\n");
  expect("print\ntrue | false =(zq_nosuch)\ncat =(echo $LINENO) <(echo $LINENO)\n", "\n3\n3\n",
         "jfsh:2: command not found: zq_nosuch\n");
}

// E03 #6: a search of a parameter that isn't set finds nothing, not even
// an index (zsh's getvalue gives it no value).
TEST(SmallClassesM20o, SearchOfAnUnsetParameter) {
  expect("print -r -- \"[${empty[(i)]}] [${empty[(I)]}] [${empty[(i)x]}] [${empty[(r)x]}]\" "
         "${+nope[(i)a]}\nempty=(); print -r -- \"[${empty[(i)]}] [${empty[(I)]}]\"\n"
         "setopt typesettounset; typeset -a q; typeset w\n"
         "print -r -- \"[${q[(i)a]}] [${w[(I)a]}] [${#nope[(i)a]}]\"\n",
         "[] [] [] [] 0\n[1] [0]\n[] [] [0]\n");
}

// V04 #12: a local of a read-only special keeps it read-only (zsh's
// typeset_single), also a module's unhidden with +h: a value for it is
// refused.
TEST(SmallClassesM20o, LocalOfAReadOnlySpecial) {
  expect("zmodload zsh/datetime; typeset +h EPOCHSECONDS\n"
         "f2() { local EPOCHSECONDS; echo ${(t)EPOCHSECONDS}; }; f2\n"
         "f3() { local -h EPOCHSECONDS=x; echo ${(t)EPOCHSECONDS} $EPOCHSECONDS; }; f3\n"
         "fn() { local EPOCHSECONDS=scruts; print not here; }; fn\necho not here\n",
         "integer-local-readonly-special\nscalar-local-hide x\n",
         "fn: read-only variable: EPOCHSECONDS\n", 1);
}

// V14 #5: zsystem flock -t sleeps its whole retry interval between tries,
// a signal (the SIGCHLD of a job ending) or not, as zsh's zsleep.
TEST(SmallClassesM20o, FlockSleepsTheWholeInterval) {
  TempDir t;
  str file = (t.path / "lock").string();
  expect("zmodload zsh/system zsh/zselect; : > " + file + "\n"
         "(zsystem flock " + file + " && touch " + file + ".held && zselect -t 20) &\n"
         "while [[ ! -f " + file + ".held ]]; do zselect -t 1; done\n"
         "typeset -F SECONDS; start=$SECONDS\n"
         "zsystem flock -t 2 -i 0.6 " + file + "; echo $?\n"
         "(( SECONDS - start >= 0.55 )) && echo waited\n",
         "0\nwaited\n");
}

}  // namespace
}  // namespace jfsh
