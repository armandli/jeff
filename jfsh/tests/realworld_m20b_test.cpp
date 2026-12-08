// M20 phase 20b: what the real-world .zshrc corpus (oh-my-zsh, prezto,
// powerlevel10k, starship; jfsh/tests/realworld) found, checked against
// zsh 5.9 (`zsh -f -c`): parameter elements named to read, sysread and the
// other builtins that assign a name (oh-my-zsh's async prompt,
// powerlevel10k's worker), `functions -M` math functions (powerlevel10k's
// prompt), `{1}>&-` closing the fd a positional parameter holds
// (powerlevel10k's dump), a `{` in a nested ${…} in double quotes
// (powerlevel10k's prompt) and zsh/complist's keymaps (oh-my-zsh's
// `bindkey -M menuselect`).  The interactive ones are in
// interactive_test.cpp and completion_test.cpp (…M20b).

#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// read, sysread and print -v take `name[subscript]` (zsh's isident and
// assignsparam), the subscript expanded as zsh's getarg does: oh-my-zsh's
// `read -u $fd "_OMZ_ASYNC_PIDS[$handler]"`, powerlevel10k's
// `sysread … 'buf[$#buf+1]'`.
TEST(ReadM20b, ElementNames) {
  expect("typeset -A h; echo hi | read \"h[x]\"; print -r -- $h[x]\n"
         "a=(1 2 3); echo z | read \"a[2]\"; print -r -- $a\n"
         "echo p q | read \"a[1]\" \"h[y]\"; print -r -- $a $h[y]\n"
         "echo r | read \"a[1+1]\"; print -r -- $a\n"
         "echo 3 | read \"a[-1]\"; print -r -- $a\n"
         "echo v | read \"c[2]\"; typeset -p c",
         "hi\n1 z 3\np z 3 q\np r 3\np r 3\ntypeset -a c=( '' v )\n");
  expect("typeset -A h; k=x; echo w | read 'h[$k]'; print -r -- ${(kv)h}\n"
         "a=(); echo 1 | read 'a[$#a+1]'; echo 2 | read 'a[$#a+1]'; print -r -- $a\n"
         "print -v 'h[p]' pv; print -r -- $h[p]\n"
         "zmodload zsh/system; b=(); echo hi | sysread 'b[$#b+1]'; print -r -- $#b $b",
         "x w\n1 2\npv\n1 hi\n\n");
  // read -A's name may be an element too: its slice is assigned (zsh's
  // setaparam; review round 1).
  expect("a=(1 2 3); echo x y | read -A 'a[2]'; typeset -p a\n"
         "echo u v | read -A 'a[2,3]'; typeset -p a\n"
         "typeset -i n; echo 3 4 | read -A n; typeset -p n",
         "typeset -a a=( 1 x y 3 )\ntypeset -a a=( 1 u v 3 )\ntypeset -a n=( 3 4 )\n");
  expect("typeset -A h; echo m n | read -A 'h[k]'", "",
         "jfsh:1: h: attempt to set slice of associative array\n");
  // (read's own status, 0, as zsh's bin_read gives it.)
  expect("echo x | read -A 'a[1'", "", "jfsh:1: not an identifier: a[1\n");
  // Not an element: unbalanced brackets, or text after them.
  expect("echo x | read 'a[1'", "", "jfsh:1: not an identifier: a[1\n", 1);
  expect("echo x | read 'a[1]b'", "", "jfsh:1: not an identifier: a[1]b\n", 1);
}

// `functions -M`: math functions that call shell functions, their value
// the last expression's the function evaluated (zsh's lastmathval);
// powerlevel10k's prompt calls `_p9k_on_expand()` so.
TEST(FunctionsM20b, MathFunctions) {
  expect("sum() { local n=0 a; for a; do (( n += a )); done; (( n )) }\n"
         "functions -M sum\n"
         "print $(( sum(1,2,3) )) $(( sum() )) $(( sum(1.5, 2) ))\n"
         "strlen() { (( ${#1} )) }\n"
         "functions -Ms len 1 1 strlen\n"
         "print $(( len(hello world) )) $(( len() ))\n"
         "functions -M\n"
         "functions -M f 1 2 g\n"
         "functions -M x 0 3\n"
         "functions -M\n"
         "functions -M -m 'f*'\n"
         "functions +M f\n"
         "functions -M\n"
         "myzero() { true }; functions -M myzero\n"
         "(( 41 + 1 )); print $(( myzero() ))\n"
         "false; print $(( sum(1) )) $?",
         "6 0 3.5\n11 0\n"
         "functions -Ms len 1 1 strlen\nfunctions -M sum\n"
         "functions -M x 0 3\nfunctions -M f 1 2 g\nfunctions -Ms len 1 1 strlen\n"
         "functions -M sum\n"
         "functions -M f 1 2 g\n"
         "functions -M x 0 3\nfunctions -Ms len 1 1 strlen\nfunctions -M sum\n"
         "42\n1 1\n");
}

// $0 is the math function's name: one shell function serves several.
TEST(FunctionsM20b, MathFunctionName) {
  expect("tm() { [[ $0 = m4 ]] && (( 4 )) || (( 5 )) }\n"
         "functions -M m4 0 0 tm; functions -M m5 0 0 tm\n"
         "sm() { [[ $0 = alpha ]] && set -- ${1//[^[:alpha:]]}; (( $#1 )) }\n"
         "functions -Ms slen 1 1 sm; functions -Ms alpha 1 1 sm\n"
         "print $(( m4() )) $(( m5() )) $(( slen(a, b1) )) $(( alpha(a, b1) ))",
         "4 5 5 2\n");
}

TEST(FunctionsM20b, MathFunctionErrors) {
  expect("functions +M sin; print $?\n"
         "zmodload zsh/mathfunc; functions +M sin; print $?",
         "0\n1\n", "jfsh:functions:2: +M sin: is a library function\n");
  expect("functions -M 1bad\n"
         "functions -M ok 3 2\n"
         "functions -Ms ok 2\n"
         "functions -M ok a\n"
         "functions -M ok 1 2 x y\n"
         "functions -Mt q",
         "",
         "jfsh:functions:1: -M 1bad: bad math function name\n"
         "jfsh:functions:2: -M: invalid max number of arguments: 2\n"
         "jfsh:functions:3: -Ms: must take a single string argument\n"
         "jfsh:functions:4: -M: invalid min number of arguments: a\n"
         "jfsh:functions:5: -M: too many arguments\n"
         "jfsh:functions:6: invalid option(s)\n",
         1);
  // -m with a bad pattern, and with EXTENDED_GLOB's (review round 1).
  expect("ab() { }; functions -M ab; functions -M bb\n"
         "functions -M -m '(a'; print rc=$?\n"
         "setopt extendedglob; functions -M -m '^b*'\n"
         "functions +M -m '(x' 'b*'; print rc=$?; functions -M",
         "rc=1\nfunctions -M ab\nrc=1\nfunctions -M ab\n",
         "jfsh:functions:2: bad pattern : (a\njfsh:functions:4: bad pattern : (x\n");
  // A function that isn't there, and one that calls itself.
  expect("functions -M x; print $(( x(1) ))", "", "jfsh:1: no such function: x\n", 1);
  expect("rec() { (( rec() )) }; functions -M rec; print $(( rec() )); print rc $?",
         "0\nrc 0\n", "rec: math recursion limit exceeded:  rec() \n");
}

// `{N}>&-` with a positional parameter's number: the fd $N holds
// (powerlevel10k's `exec {1}>&-` in its zle -F handler).
TEST(RedirM20b, CloseThroughPositional) {
  expect("f() { exec {1}>&-; print -u2 rc $?; [[ -e /dev/fd/$1 ]]; print closed $? }\n"
         "exec {fd}>/dev/null; f $fd 2>&1\n"
         "h() { exec {2}>&- }; h 1 2>&1",
         "rc 0\nclosed 1\n"
         "h: parameter 2 does not contain a file descriptor\n", "", 1);
}

// In double quotes a `{` in a nested ${…} doesn't pair with a `}` (zsh's
// dquote_parse counts `${` only): powerlevel10k's prompt has
// `${${:-${_p9k__w::=%F{070\}}}+}`.
TEST(SubstM20b, InnerBraceInDoubleQuotes) {
  expect("print -r -- \"1 [${${:-{1\\}}}]\" \"2 [${${:-{1\\}}+}]\" \"3 [${${:-{1\\}}:+X}]\"\n"
         "print -r -- \"4 [${${:-x{}+}]\" \"5 [${#${:-{1\\}}}]\" \"6 [${${:-{}}+}]\"\n"
         "print -r -- \"7 [${${:-${d::=0}${x::=%F{070\\}}}+}]\" \"[$x]\"",
         "1 [{1}] 2 [] 3 [X]\n4 [] 5 [3] 6 [{+}]\n7 [] [%F{070}]\n");
}

// zsh/complist makes its keymaps, menuselect and listscroll, with zsh's
// bindings; unloading it takes them away.  (oh-my-zsh binds keys in
// menuselect.)
TEST(ComplistM20b, Keymaps) {
  expect("bindkey -l | grep -c -e menuselect -e listscroll\n"
         "zmodload -i zsh/complist; bindkey -l | grep -e menuselect -e listscroll\n"
         "bindkey -M menuselect; bindkey -M listscroll\n"
         "bindkey -M menuselect '^o' accept-and-infer-next-history\n"
         "bindkey -M menuselect '^o'\n"
         "zmodload -u zsh/complist; bindkey -l | grep -c menu",
         "0\nlistscroll\nmenuselect\n"
         "\"^I\" complete-word\n\"^J\" accept-line\n\"^M\" accept-line\n"
         "\"^[OA\" up-line-or-history\n\"^[OB\" down-line-or-history\n"
         "\"^[OC\" forward-char\n\"^[OD\" backward-char\n"
         "\"^[[A\" up-line-or-history\n\"^[[B\" down-line-or-history\n"
         "\"^[[C\" forward-char\n\"^[[D\" backward-char\n"
         "\"^I\" complete-word\n\"^J\" accept-line\n\"^M\" accept-line\n"
         "\"^[OB\" down-line-or-history\n\"^[[B\" down-line-or-history\n\" \" complete-word\n"
         "\"^O\" accept-and-infer-next-history\n"
         "0\n",
         "", 1);
}

}  // namespace
}  // namespace jfsh
