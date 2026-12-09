// M20 phase 20h: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in D04parameter, checked against zsh 5.9 (`zsh -f`): a
// backslash-newline after `$` and `$(`, ${x:offset:length} as zsh's
// check_colon_subscript reads it (modifiers after it, a quoted array cut
// before it is joined), `#` as a length or as $#, GLOB_SUBST and a quoted
// operand, splitting of ${x:=word} and ${x:-word} operands, (A)= words,
// a quoted subject's words once split, tied and special arrays given an
// empty scalar, unsetting a local tie, (z) after a redirection, at a
// $(…) that doesn't parse and under CSH_JUNKIE_QUOTES, and $SHLVL kept
// when unset.

#include <string>

#include <gtest/gtest.h>

#include <jfsh/exec/loop.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

// Run with the parameters the jfsh binary starts with (init_shell_params:
// $SHLVL, the tied specials).
void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  init_shell_params(sh.ctx);
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// ---- the lexer ------------------------------------------------------------

// zsh's gettokstr drops a backslash-newline after an unquoted `$` (all of
// them), cmd_or_math_sub one after `$(`.
TEST(ParamExpansionM20h, LineContinuationAfterDollar) {
  expect("x=val\n"
         "echo $\\\n(echo hi) $\\\n(( 14 / 2 )) $(\\\n( 15 / 3 )) $\\\n\\\nx $\\\n{x}\n"
         "eval $'$\\\\\\n('\n"
         "echo $?\n",
         "hi 7 5 val val\n1\n", "(eval):2: parse error near `$('\n");
}

// ---- offsets --------------------------------------------------------------

// An empty offset is 0, a blank one too; modifiers may follow the offset
// or the length, and act on an array's elements.  An empty length, or
// one that doesn't parse, is a modifier.  After them only modifiers: an
// operator is the error, which names a character zsh's lexer didn't make
// a token (`/`, `+`; in double quotes `#` too, but not `\` before `$`);
// `:F` needs its `:expr:`.
TEST(ParamExpansionM20h, OffsetsAndModifiers) {
  expect("foo=123456789\n"
         "print ${foo::3} ${foo: } ${foo:1:2:h}\n"
         "a=(a/b c/d e/f)\n"
         "print ${a:1:h}\n"
         "print -r \"${a:0:2}\" \"${(j:-:)a:1}\"\n"
         "str=rts\n"
         "(print ${str:0:})\n"
         "(: ${foo:0:${\\\"}})\n"
         "x=abcdef\n"
         "(: ${x:1:2:#c*})\n"
         "(: ${x:1:2:/b/c})\n"
         "(: ${x:1:2:+z})\n"
         "(: \"${x:1:2:#c*}\")\n"
         "(: ${x:h:#c})\n"
         "(: \"${x:h:\\$}\")\n"
         "(: \"${x:h:\\a}\")\n"
         "(: ${x:1:2:F})\n"
         "(: ${x:h:F:2})\n",
         "123 123456789 .\nc e\na/b c/d c/d-e/f\n",
         "jfsh:7: unrecognized modifier\njfsh:8: unrecognized modifier `$'\n"
         "jfsh:10: unrecognized modifier\njfsh:11: unrecognized modifier `/'\n"
         "jfsh:12: unrecognized modifier `+'\njfsh:13: unrecognized modifier `#'\n"
         "jfsh:14: unrecognized modifier\njfsh:15: unrecognized modifier\n"
         "jfsh:16: unrecognized modifier `\\'\njfsh:17: unrecognized modifier `F'\n"
         "jfsh:18: unrecognized modifier `F'\n",
         1);
}

// In double quotes an array is cut, then joined (zsh's
// quoted_array_with_offset); $* counts $0 at offset 0.
TEST(ParamExpansionM20h, QuotedArrayCutBeforeJoined) {
  expect("() {\n"
         "  emulate -L sh\n"
         "  local a=( one two three )\n"
         "  printf '<%s>' \"${a[*]:0:2}\" \"${*:1:2}\"; echo\n"
         "} one two three\n",
         "<one two><one two>\n");
}

// ---- `#` ------------------------------------------------------------------

// ${##} is the length of $#; `#` before `""`, `1`, `#<->` or `:+` is $#
// with an operator.
TEST(ParamExpansionM20h, HashAsLengthOrCount) {
  expect("set 1 2 3 4 5 6 7 8 9 10\n"
         "print ${##} ${##\"\"} ${##1} ${###<->} ${#:+x} ${#:-x}\n"
         "(print ${#!})\n",
         "2 10 0 x 1\n", "jfsh:3: bad substitution\n", 1);
}

// ---- operands -------------------------------------------------------------

// Under GLOB_SUBST a quoted part of the operand stays literal; ${~x} makes
// it a pattern too.
TEST(ParamExpansionM20h, GlobSubstKeepsOperandQuotes) {
  test::TempDir dir;
  test::InDir in{dir.path};
  expect(": > boringfile\n"
         "foo='boring*'\n"
         "setopt globsubst\n"
         "print ${foo+$foo} ${foo+\"$foo\"} ${~foo+\"$foo\"} ${x:-boring\"*\"}\n",
         "boringfile boring* boringfile boring*\n");
}

// A result split by SH_WORD_SPLIT assigns its `=` operand unsplit
// (PREFORK_SINGLE); IFS whitespace at an operand's start and separators
// at its end cut it from the text beside it; ${==x:-…} splits nothing.
TEST(ParamExpansionM20h, OperandsUnderShWordSplit) {
  expect("setopt shwordsplit\n"
         "v=\n"
         "echo _${v:=$(printf 'a b\\nc')}_\n"
         "echo \"_${v}_\"\n"
         "do_test() { print $#: \"$@\" }\n"
         "do_test x${:- foo }y\n"
         "do_test x${:- foo bar }y\n"
         "do_test x${:-\"\" foo}y\n"
         "do_test x${:-foo \"\"}y\n"
         "foo='1 2' bar='3 4'\n"
         "print -l ${==1:-$foo $bar}\n",
         "_a b c_\n_a b\nc_\n3: x foo y\n4: x foo bar y\n2: x fooy\n2: xfoo y\n1 2 3 4\n");
}

// ${(A)=a=…} splits the words where they aren't quoted, and the result
// isn't split again; a quoted subject's empty words go once split.
TEST(ParamExpansionM20h, SplitWordsOfQuotedText) {
  expect("x='a  b'\n"
         "print -l ${(A)=arr=$x \"c  d\" e \"\"}\n"
         "typeset -p arr\n"
         "print ${#${(f)\"$(print -n)\"}}\n"
         "foo=(${(s.:.)\"$(print -n :)\"})\n"
         "print $#foo\n",
         "a\nb\nc  d\ne\ntypeset -a arr=( a b 'c  d' e '' )\n0\n0\n");
}

// ---- parameters -----------------------------------------------------------

// Unsetting one side of a local tie leaves both locals, unset; an empty
// scalar is one empty element of a tied or special array, but none of a
// special array's new local.
TEST(ParamExpansionM20h, TiesAndEmptyValues) {
  expect("f() {\n"
         "  local S=a:b\n"
         "  typeset -T S s\n"
         "  unset S\n"
         "  s=(x y z)\n"
         "  typeset -p S s\n"
         "  S=c:d\n"
         "  typeset -T S s\n"
         "  print $S $s\n"
         "}\n"
         "f\n"
         "typeset -p S s\n"
         "PATH=; print $#path\n"
         "path=; typeset -p PATH\n"
         "typeset -T FOO foo\n"
         "FOO=; typeset -p foo\n"
         "g() { local path=; print $#path; }\n"
         "g\n",
         "typeset -a s=( x y z )\nc:d c d\n1\nexport -T PATH path=( '' )\n"
         "typeset -aT FOO foo=( '' )\n0\n",
         "jfsh:typeset:12: no such variable: S\njfsh:typeset:12: no such variable: s\n");
}

// $SHLVL is special: unset, it stays an exported integer.
TEST(ParamExpansionM20h, ShlvlKeptWhenUnset) {
  expect("unset SHLVL\n"
         "SHLVL=3\n"
         "typeset -p SHLVL\n",
         "export -i10 SHLVL=3\n");
}

// ---- (z) ------------------------------------------------------------------

// A redirection before a command leaves command position (`(` is a word
// of its own); a $(…) that doesn't parse ends the splitting (in "…" too;
// a comment in it only with (Z:c:); nothing in backquotes); RC_QUOTES
// leaves '…' as written; (Z:n:) takes a newline as no `;`;
// CSH_JUNKIE_QUOTES ends a quote at a newline.
TEST(ParamExpansionM20h, ZSplitting) {
  expect("foo='<five> {six} (seven) >eight< x (nine)'\n"
         "print -rl ${(z)foo}\n"
         "foo='echo $(|||) bar'\n"
         "print -rl ${(z)foo}\n"
         "b=$'a\\n(b)'\n"
         "printf ': %s\\n' \"${(@Z+n+)b}\"\n"
         "b=$'# \\' single\\n# \" double\\nword'\n"
         "(setopt cshjunkiequotes; printf ': %s\\n' \"${(@Z+n+)b}\")\n"
         "b=$'x$(a \\'\\nb\\'\\n)y'\n"
         "printf ': %s\\n' \"${(@Z+n+)b}\"\n"
         "x=$'echo \"it\\'s $(|||)\" c d'\n"
         "print -rl ${(z)x}\n"
         "x=$'echo $(echo a # |||\\n) c'\n"
         "print -rl ${(z)x} -- ${(Z+c+)x}\n"
         "(setopt rcquotes; x=\"echo 'a''b' c\"; print -rl ${(z)x})\n"
         "x=$'echo `echo $(|||)` c \"`echo $(|||)`\" d'\n"
         "print -rl ${(z)x}\n"
         "x='echo $(echo a # b) c'\n"
         "print -rl ${(z)x}\n"
         "x=$'echo $\\'a\\\\\\' #b\\' c'\n"
         "print -rl ${(Z:c:)x}\n",
         "<\nfive\n>\n{six}\n(\nseven\n)\n>\neight\n<\nx\n(nine)\n"
         "echo\n$(|||) bar\n"
         ": a\n: (\n: b\n: )\n"
         ": #\n: ' single\n: #\n: \" double\n: word\n"
         ": x$(a '\nb'\n)y\n"
         "echo\n\"it's $(|||)\" c d\n"
         "echo\n$(echo a # |||\n) c\n--\necho\n$(echo a # |||\n)\nc\n"
         "echo\n'a''b'\nc\n"
         "echo\n`echo $(|||)`\nc\n\"`echo $(|||)`\"\nd\n"
         "echo\n$(echo a # b)\nc\n"
         "echo\n$'a\\' #b'\nc\n");
}

}  // namespace
}  // namespace jfsh
