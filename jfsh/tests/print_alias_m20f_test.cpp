// M20 phase 20f: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in B03print and A02alias, checked against zsh 5.9 (`zsh -f`):
// printf's `%N$` and `*N$` arguments, %n, Inf and NaN, print -f with -m,
// -O and -v into an array; alias text followed by a space only when no
// blank follows it, aliases for `!`, `{`, `&&` and other separators,
// suffix aliases in whence, `alias -L` of a name with `=`, ALIAS_FUNC_DEF,
// and lines checked for completeness with the aliases.

#include <cstdio>
#include <locale.h>
#if __has_include(<xlocale.h>)
#include <xlocale.h>
#endif

#include <string>

#include <gtest/gtest.h>
#include <more_input.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/alias_table.h>
#include <jfsh/exec/executor.h>
#include <jfsh/parser/parser.h>
#include <jfsh/router/router.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::is_incomplete;
using test::Shell;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// ---- printf ---------------------------------------------------------------

// `%N$` takes argument N of those the pass started at; the next pass
// starts past the highest one used (bin_print's maxarg).
TEST(PrintfM20f, ExplicitArguments) {
  // (The second pass of the second has one argument.)
  expect("printf '%3$s %1$s %2$s\\n' a b c\n"
         "printf '%2$s %s\\n' a b c\n"
         "printf '%s %2$s\\n' a b c d\n",
         "c a b\nb a\na b\nc d\n", "jfsh:printf:2: 2: argument specifier out of range\n");
  expect("printf '%3$.*1$d\\n' 4 0 3\n"
         "printf '%1$*2$d' 1 2 3 4 5 6 7 8 9 10; echo .EoL.\n"
         "printf '%*1$.*d\\n' 1 2\n"
         "print -f '%*.*1$d\\n' 1 2 3\n",
         "0003\n 1   3     5       7         9.EoL.\n00\n2\n000\n");
}

TEST(PrintfM20f, ArgumentOutOfRange) {
  expect("printf '%*0$d'", "", "jfsh:printf:1: 0: argument specifier out of range\n", 1);
  expect("printf '%1$s %1$s\\n'", "", "jfsh:printf:1: 1: argument specifier out of range\n", 1);
  // The second pass has one argument left.
  expect("print -f '%2$s %1$s\\n' a b c", "b a\n",
         "jfsh:print:1: 2: argument specifier out of range\n", 1);
}

// %n sets the count of what this pass printed; a new name is an integer.
TEST(PrintfM20f, CountDirective) {
  expect("printf '%.10e%n\\n' 1 count >/dev/null; printf '%d\\n' $count\n"
         "printf '%5b%n\\n' abc count >/dev/null; echo $count\n"
         "printf '%d%n' 123 val val val > /dev/null; printf '%d\\n' val\n"
         "printf 'ab%n\\n' x; typeset -p x\n"
         "y=str; printf 'abc%n\\n' y; typeset -p y\n",
         "16\n5\n1\nab\ntypeset -i x=2\nabc\ntypeset y=3\n");
}

TEST(PrintfM20f, InfinityAndNaN) {
  expect("nan=0 inf=1 Infinity=2\n"
         "printf '%.1f\\n' -inf Infinity Inf nan NaN -Inf -0.0\n"
         "printf '%5.1f|\\n' inf\n",
         "-inf\ninf\ninf\nnan\nnan\n-inf\n-0.0\ninf|\n");
}

TEST(PrintfM20f, Directives) {
  expect("printf '%1$0'\"'+- #-08.5dx\\n\" 123\n"
         "printf '%5q|%.2q|\\n' 'a b' 'a b'\n"
         "printf '%x %o\\n' 1_000 0b101\n"
         "printf '%.010d|\\n' 5\n"
         "printf 'a\\x25s\\n' b\n",
         "+00123  x\n a\\ b|a\\|\n3e8 5\n00000005|\na%s\n");
  expect("printf $'%\\0'", "", "jfsh:printf:1: %: invalid directive\n", 1);
  expect("printf '%.08d|\\n' 5", "", "jfsh:printf:1: %.08: invalid directive\n", 1);
  // A \c in the format ends it, and it runs once.
  expect("printf 'x\\cy%s\\n' a b; printf '%b-%s\\n' 'a\\cb' z w; echo", "xa\n");
}

TEST(PrintfM20f, PrintFormatOptions) {
  expect("print -Of '%s\\n' foo bar baz\n"
         "print -m -f 'format - %s.\\n' 'z' a b c\n"
         "print -rf '%s-' a b c; echo\n"
         "print -m 'a*' -f '[%s]' ab cd ae\n",
         "foo\nbaz\nbar\na-\nab ae\n");
  expect("print -m -f '%s\\n'", "", "jfsh:print:1: no pattern specified\n", 1);
}

// Results longer than Printf::put's small buffer.
TEST(PrintfM20f, LongResults) {
  expect("printf '%70d|%-66s|%.70f\\n' 5 x 1.5\n",
         str(69, ' ') + "5|x" + str(65, ' ') + "|1.5" + str(69, '0') + "\n");
}

// Numbers are printed in zsh's LC_NUMERIC (arithmetic stays in C).
TEST(PrintfM20f, NumericLocale) {
  locale_t de = ::newlocale(LC_NUMERIC_MASK, "de_DE.UTF-8", nullptr);
  if (not de) GTEST_SKIP() << "no de_DE.UTF-8 locale";
  ::freelocale(de);
  expect("LC_NUMERIC=de_DE.UTF-8\n"
         "printf \"%.2f %'d %'.1f|\" 1.5 1234567 1234.5; printf '%s\\n' $((1.5))\n"
         "LC_NUMERIC=C\n"
         "printf '%.1f\\n' 1.5\n",
         "1,50 1.234.567 1.234,5|1.5\n1.5\n");
  // A math function an argument calls may change it: the next directive
  // has the new one.
  expect("f() { LC_NUMERIC=de_DE.UTF-8; return 0 }; functions -M f 0 0\n"
         "printf '%.1f %.1f %.1f\\n' 1.5 'f()' 2.5\n"
         "LC_NUMERIC=C\n",
         "1.5 0,0 2,5\n");
}

// A name in the environment the system doesn't know: LC_NUMERIC, else LANG
// unless LC_ALL is set (a new jfsh, `env -i`).
TEST(PrintfM20f, NumericLocaleFromABadEnvironment) {
  locale_t de = ::newlocale(LC_NUMERIC_MASK, "de_DE.UTF-8", nullptr);
  if (not de) GTEST_SKIP() << "no de_DE.UTF-8 locale";
  ::freelocale(de);
  auto run = [](const str& env) {
    str cmd = "env -i " + env + " " + str(JFSH_BINARY)
            + " --norouter -f -c 'printf \"%.1f\" 1.5'";
    str out;
    if (s::FILE* p = ::popen(cmd.c_str(), "r")) {
      char buf[64];
      while (s::fgets(buf, sizeof buf, p)) out += buf;
      ::pclose(p);
    }
    return out;
  };
  EXPECT_EQ(run("LC_NUMERIC=bogus LANG=de_DE.UTF-8"), "1,5");
  EXPECT_EQ(run("LC_NUMERIC=de_DE.UTF-8 LC_ALL=bogus"), "1,5");
  EXPECT_EQ(run("LC_ALL=bogus LANG=de_DE.UTF-8"), "1.5");
}

// -v into an array: one element a pass of the format.
TEST(PrintfM20f, IntoAnArray) {
  expect("typeset -a foo\n"
         "print -f '%2$d %4s' -v foo one 1 two 2 three 3\n"
         "typeset -p foo\n"
         "printf -v foo '%s:' x y z; typeset -p foo\n"
         "sc=1; printf -v sc '%s.' x y; typeset -p sc\n",
         "typeset -a foo=( '1  one' '2  two' '3 three' )\n"
         "typeset -a foo=( x: y: z: )\n"
         "typeset sc=x.y.\n");
  // An error leaves the variable alone.
  expect("typeset -a foo=(a)\nprintf -v foo '%d %y' 1 2; typeset -p foo\n",
         "typeset -a foo=( a )\n", "jfsh:printf:2: %y: invalid directive\n");
}

// ---- aliases --------------------------------------------------------------

// The word after an alias is a candidate only if the alias's text ends in
// a space; a global alias's `"` goes straight on into the text after it.
TEST(AliasM20f, NextWordAfterAlias) {
  expect("alias QQQ=echo a='echo ' b=B d=$'echo\\t'\n"
         "alias -g bar=echo\n"
         "alias '\\bar=echo'\n"
         "QQQ QQQ\n"
         "bar bar\n"
         "\\bar \\bar\n"
         "a b\n"
         "d b\n"
         "alias -g S=\\\"\n"
         "echo S a string S \"x\n",
         "QQQ\necho\nbar\nB\nb\n a string S x\n");
  // A word expanded for following such an alias passes that on to the
  // first word of its own text (zsh keeps inalmore until a word isn't
  // expanded).
  expect("alias X='echo ' a=b b=B c='b ' d='echo ' e='d a'\n"
         "X a; X c a; d d a; e; X e\n"
         "alias x='echo ' y='z ' z='echo Z ' w=W\n"
         "x y w\n"
         "alias -s txt='echo '; alias b.txt=Q Q=QQ\n"
         "x b.txt\n"
         "alias sudo='echo sudo ' ll='ls -l'\n"
         "sudo ll\n",
         "B\nB B\necho B\nB\necho B\necho Z W\nQQ\nsudo ls -l\n");
}

TEST(AliasM20f, SeparatorsAndReservedWords) {
  expect("alias -g '&&=(){ return $?; } && '\n"
         "alias not_the_print_command=print\n"
         "eval 'print This is output\n"
         "&& print And so is this\n"
         "&& { print And this too; false; }\n"
         "&& print But not this\n"
         "true\n"
         "&& not_the_print_command And aliases are expanded'\n",
         "This is output\nAnd so is this\nAnd this too\nAnd aliases are expanded\n");
  expect("alias '!=echo bang' \\{=echo time='echo T'\n"
         "! x\n"
         "{ begin\n"
         "{end\n"
         "time y\n"
         "setopt posixaliases\n"
         "! true\n"
         "echo $?\n",
         "bang x\nbegin\nend\nT y\n1\n");
  // A `()` is one token, looked up as `()`, not `(`.
  expect("alias -g '(=X'\n"
         "eval 'f() echo y; f'\n"
         "unalias '('\n"
         "alias -g '()=X'\n"
         "eval 'g () echo z'\n"
         "echo $?\n",
         "y\n127\n", "(eval):1: command not found: g\n");
}

// A suffix alias only in command position, not after an alias ending in a
// space; whence names it by its suffix.
TEST(AliasM20f, SuffixAliases) {
  expect("alias -s txt='echo TXT'\n"
         "alias a='echo '\n"
         "foo.txt\n"
         "a foo.txt\n"
         "type bar.txt; type -w bar.txt; whence bar.txt; which bar.txt\n"
         "alias -g GG=echo\n"
         "type -w 'GG'\n",
         "TXT foo.txt\nfoo.txt\ntxt is a suffix alias for echo TXT\ntxt: suffix alias\n"
         "echo TXT\ntxt: suffix aliased to echo TXT\nGG: global alias\n");
  // A suffix alias's text ending in a space makes the next word an alias
  // candidate (after the file name).
  expect("alias -s txt='echo '\n"
         "alias b.txt=Q b=R\n"
         "a.txt b.txt\n"
         "alias -s txt=echo\n"
         "a.txt b\n",
         "a.txt Q\na.txt b\n");
}

TEST(AliasM20f, ListingAsCommands) {
  expect("aliases[x=y]=z\n"
         "alias -L | grep x=y\n"
         "echo $pipestatus[1]\n"
         "alias -- -x=ls +y=z\n"
         "alias -L -- -x +y\n",
         "0\nalias -- -x=ls\nalias -- +y=z\n",
         "jfsh:2: invalid alias 'x=y' encountered while printing aliases\n");
}

TEST(AliasM20f, AliasFuncDef) {
  expect("alias badalias=notacommand\n"
         "eval 'badalias() { print does not work; }'\n"
         "echo $?\n"
         "alias ok='thisworks() { print That worked; }' fn='f ()'\n"
         "ok; thisworks\n"
         "fn { echo F; }; f\n"
         "alias goodalias=isafunc\n"
         "setopt aliasfuncdef\n"
         "eval 'goodalias() { print does now work; }'\n"
         "isafunc\n",
         "1\nThat worked\nF\ndoes now work\n",
         "(eval):1: defining function based on alias `badalias'\n"
         "(eval):1: parse error near `()'\n");
}
// (A suffix alias is named by its suffix, even with a regular alias
// named `.txt`.)
TEST(AliasM20f, AliasFuncDefOfSuffixAlias) {
  expect("alias -s txt=cat\n"
         "eval 'x.txt() { :; }'\n"
         "echo $?\n"
         "alias .txt=echo\n"
         "eval 'a.txt() { :; }'\n"
         "eval '.txt() { :; }'\n",
         "1\n",
         "(eval):1: defining function based on alias `txt'\n"
         "(eval):1: parse error near `()'\n"
         "(eval):1: defining function based on alias `txt'\n"
         "(eval):1: parse error near `()'\n"
         "(eval):1: defining function based on alias `.txt'\n"
         "(eval):1: parse error near `()'\n",
         1);
}

// An interactive line is complete or not as read with the aliases.
TEST(AliasM20f, IncompleteWithAliases) {
  AliasTable aliases;
  aliases.regular["{"] = AliasDef{"echo", false};
  aliases.regular["i"] = AliasDef{"if true; then", false};
  EXPECT_TRUE(is_incomplete("{ begin"));
  EXPECT_FALSE(is_incomplete("{ begin", &aliases));
  EXPECT_FALSE(is_incomplete("i"));
  EXPECT_TRUE(is_incomplete("i", &aliases));
}

// A line the shell parsed (with its aliases) is the heuristic's shell.
TEST(AliasM20f, ParsedLineRunsUnderHeuristic) {
  Router router;
  auto d = router.classify("{ begin", true);
  EXPECT_TRUE(d.is_run());
  EXPECT_EQ(d.model_name, "heuristic");
}

}  // namespace
}  // namespace jfsh
