// M20 phase 20l: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in D06subscript and D08cmdsubst, checked against zsh 5.9
// (`zsh -f`): a subscript's text read as zsh's getarg reads it (quotes are
// characters, a backslash quotes only `$ \ ` [ ] ( ) { }`, `\"` in double
// quotes), the commands of a `$(…)` parsed (a case pattern's `)`, a
// comment's or a here-document's ends nothing), aliases that close a
// group, and a `"` in arithmetic a character.

#include <string>

#include <gtest/gtest.h>
#include <more_input.h>

#include <jfsh/parser/parser.h>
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

// An interactive line that ends inside a `$(…)` goes on, whatever ends it
// in there; one whose `$(…)` is closed is complete.
TEST(SubscriptCmdsubstM20l, IncompleteCommandSubstitution) {
  EXPECT_TRUE(is_incomplete("echo $(case x in"));
  EXPECT_TRUE(is_incomplete("echo $(case x in\nx) echo hi;;"));
  EXPECT_TRUE(is_incomplete("echo $(case x in\nx) echo hi;;\nesac"));
  EXPECT_TRUE(is_incomplete("echo $(echo a"));
  EXPECT_TRUE(is_incomplete("x=$(cat <<E\nbody )"));
  EXPECT_TRUE(is_incomplete("echo $(\n# c )"));
  EXPECT_FALSE(is_incomplete("echo $(case x in\nx) echo hi;;\nesac)"));
  EXPECT_FALSE(is_incomplete("x=$(cat <<E\nbody )\nE\n)"));
  EXPECT_FALSE(is_incomplete("echo $(\n# c )\necho in)"));
}

// D08 #19-#21: the commands of a `$(…)` are parsed, so a case pattern's
// `)` doesn't end it, unquoted or in double quotes; nor does a comment's
// or a here-document's, nested or inside another substitution, and the
// text is kept as written (`which`).
TEST(SubscriptCmdsubstM20l, CommandSubstitutionIsParsed) {
  expect("echo $(case foo in\nfoo)\necho This test worked.\n;;\nbar)\necho failed\n;;\nesac)\n",
         "This test worked.\n");
  expect("echo \"$(case bar in\nfoo)\necho spoobed.\n;;\nbar)\necho plurbled.\n;;\nesac)\"\n",
         "plurbled.\n");
  expect("echo before $(\necho start; echo unpretentious |\nwhile read line; do\n"
         "  case $line in\n  u*)\n  print Word began with u\n  ;;\n  esac\n"
         "done; echo end\n) after\n",
         "before start Word began with u end after\n");
  expect("x=$(cat <<EOT\nhello )\nEOT\n)\necho \"1 $x\"\n"
         "echo 2 $(echo a # comment )\n)\n"
         "f() { echo $(case a in a) echo in-f;; esac) }\nf; which f\n"
         "echo 3 $(case b in (b) echo paren;; esac)\n"
         "echo 4 \"$(echo \"$(case c in c) echo nested;; esac)\")\"\n"
         "echo 6 $(echo ')' \")\" \\))\n"
         "a=( $(case z in z) echo arr;; esac) )\necho 7 $a\n"
         "echo 8 ${$(case q in q) echo brace;; esac)}\n"
         "echo 9 $(( 1 + $(case r in r) echo 2;; esac) ))\n",
         "1 hello )\n2 a\nin-f\nf () {\n\techo $(case a in a) echo in-f;; esac)\n}\n"
         "3 paren\n4 nested\n6 ) ) )\n7 arr\n8 brace\n9 3\n");
  Shell sh;
  EXPECT_EQ(sh.run("print -rl -- ${(z):-'$(case a in a) echo;; esac) b'}").out,
            "$(case a in a) echo;; esac)\nb\n");
  // Process substitutions too.
  expect("cat <(case a in a) echo x;; esac)\ncat <(echo \"a )\" # c )\n)\n"
         "f() { cat <(case a in a) echo y;; esac) }; which f; f\n",
         "x\na )\nf () {\n\tcat <(case a in a) echo y;; esac)\n}\ny\n");
}

// A `$(…)` whose commands don't parse is the line's parse error, as zsh's
// skipcomm makes it: its commands' error, then what encloses it, which
// the rest of the input was read into.  In (z)'s words it is the rest.
TEST(SubscriptCmdsubstM20l, CommandSubstitutionThatDoesNotParse) {
  Shell sh;
  auto r = sh.run("echo before; echo $(|||); echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: parse error near `||'\n"
                   "jfsh:1: parse error near `$(|||); echo after'\n");
  EXPECT_EQ(r.rc, 1);
  auto err = [&](const str& src) { return sh.run(src).err; };
  EXPECT_EQ(err("echo \"$(|||)\" b"), "jfsh:1: parse error near `||'\njfsh:1: unmatched \"\n");
  EXPECT_EQ(err("echo ${x:-$(|||)} b"),
            "jfsh:1: parse error near `||'\njfsh:1: closing brace expected\n");
  EXPECT_EQ(err("a=(1 $(|||) 2)"),
            "jfsh:1: parse error near `||'\njfsh:1: parse error near `$(|||) 2)'\n");
  EXPECT_EQ(err("h[$(|||)]=1"),
            "jfsh:1: parse error near `||'\njfsh:1: parse error near `h[$(|||)]=1'\n");
  EXPECT_EQ(err("echo $(echo $(|||) a) b"),
            "jfsh:1: parse error near `||'\njfsh:1: parse error near `$(echo $(|||) a) b'\n");
  EXPECT_EQ(err("echo \"$(echo \"$(|||)\" a)\" b"),
            "jfsh:1: parse error near `||'\njfsh:1: unmatched \"\njfsh:1: unmatched \"\n");
  // (Backquotes are parsed when run.)
  EXPECT_EQ(err("echo `echo $(|||)`"),
            "jfsh:1: parse error near `||'\njfsh:1: parse error near `$(|||)'\n"
            "jfsh:1: parse error in command substitution\n");
  EXPECT_EQ(err("cat <(|||)"),
            "jfsh:1: parse error near `||'\njfsh:1: parse error near `<(|||)'\n");
  // In (z)'s words an array's elements before it stay apart.
  EXPECT_EQ(sh.run("print -rl -- ${(z):-'a=(1 $(|||) 2) b'}").out, "a=(\n1\n$(|||) 2) b\n");
  EXPECT_FALSE(is_incomplete("echo $(|||)"));
}

// D08 #25: an alias whose text closes a group (`}`, `fi`) does, after a
// separator too, also inside a `$(…)`.
TEST(SubscriptCmdsubstM20l, AliasClosesAGroup) {
  expect("alias O='{' C='};' D='}' F=fi\n"
         "{ O print a; C }\nO O print b; D; D\nif true; then echo c; F\n"
         "(\n  setopt ignoreclosebraces\n"
         "  eval 'var=$({ O print bye; C}) && print $var'\n)\n",
         "a\nb\nc\nbye\n");
}

// D08 #18: in arithmetic a `"` is a character, which the evaluator skips,
// and `\"` keeps its backslash: `##\"` is the code of `"`.
TEST(SubscriptCmdsubstM20l, QuoteInArithmetic) {
  expect("print -r -- $(( ##\\\" )) $(( ##\\\\ )) $(( ##\\\"+1 )) \"$(( ##\\\" ))\" $[ ##\\\" ]\n"
         "(( x = ##\\\" )); print -r -- $x $(( \"1\" + \"2\" ))\n"
         "echo $(( ##\\\" ))\necho $(echo \\\")\necho $((echo \\\"); echo OK)\n",
         "34 32 35 34 34\n34 3\n34\n\"\n\" OK\n");
  expect("print $(( \"\\$i\" ))\n", "",
         "jfsh:1: bad math expression: operator expected at `i\" '\n", 1);
}

// D06 #11, #15: an association's subscript keeps a backslash that quotes
// no `$ \ ` [ ] ( ) { }`, and its quotes: `A[\*]` is the key `\*`, `A["e"]`
// the key `"e"`; (e) makes the rest the key.  The same text finds them.
TEST(SubscriptCmdsubstM20l, KeysKeepTheirQuoting) {
  expect("typeset -A A\nx='*'\nA[$x]=xstar\nA[${(q)x}]=qxstar\nA[(e)*]=star\nA[\\*]=backstar\n"
         "print -rl -- ${(ko)A}\nprint -r -- $A[\\*] $A[(e)*] \"$A[\\*]\"\n",
         "*\n\\*\nbackstar star backstar\n");
  expect("typeset -A B\n"
         "B[a\\b]=1 B[c\"d\"]=2 B[\"e\"]=3 B['f']=4 B[g\\\"h]=5 B[i\\\\j]=6 B[\\$]=7 B[o\\ p]=8 "
         "B[q\\]r]=9\n"
         "print -rl -- ${(ko)B}\n"
         "print -r -- $B[a\\b] $B[c\"d\"] $B[\"e\"] $B['f'] $B[g\\\"h] $B[i\\\\j] $B[\\$] "
         "$B[o\\ p] $B[q\\]r]\n"
         "print -r -- \"[$B[g\\\"h]]\" \"[${B[g\\\"h]}]\" \"$B[i\\\\j]\" \"$B[\"e\"]\"\n",
         "\"e\"\n$\n'f'\na\\b\nc\"d\"\ng\\\"h\ni\\j\no\\ p\nq]r\n1 2 3 4 5 6 7 8 9\n[] [] 6 3\n");
}

// D06 #17-#19: in double quotes a subscript's `\"` is `"` (zsh's
// SCANPM_DQUOTED), in the text of what is nested in it too; typeset's
// `name[sub]` is expanded again (`'A[$k]'` is $k's key, `\[` a `[`).
TEST(SubscriptCmdsubstM20l, DoubleQuotedKeys) {
  expect("typeset -A A\ntypeset -g \"A[one\\\"two]\"=QQQ\ntypeset -g 'A[one\\\"two]'=qqq\n"
         "print -r -- \"$A[one\\\"two]\" $A[one\\\"two]\n"
         "print -r -- $A[$A[(i)one\\\"two]] \"$A[$A[(i)one\\\"two]]\"\n"
         "k=x\ntypeset 'A[$k]'=dollar 'A[a\\[b]'=br\nprint -r -- $A[x] $A[a\\[b]\n"
         "qqq=lower QQQ=upper\n"
         "print ${(P)A[one\\\"two]} \"${(P)A[$A[(i)one\\\"two]]}\"\n",
         "QQQ qqq\nqqq QQQ\ndollar br\nlower upper\n");
}

// A search's pattern reads the text as zsh's getarg does: a backslash
// left in it quotes a pattern character after it and is itself one
// otherwise (`\"` matches a backslash and a quote, also in double quotes).
TEST(SubscriptCmdsubstM20l, SearchPatterns) {
  expect("typeset -A A B\nA[x]='one\"two'\nB[x]='one\\\"two'\n"
         "print -r -- \"1[${(k)A[(r)one\\\"two]}]\" \"2[${(k)B[(r)one\\\"two]}]\"\n"
         "print -r -- 3 ${(k)A[(r)one\\\"two]} 4 ${(k)B[(r)one\\\"two]}\n"
         "a=('1' ']' '?' '\\2' '\\]' '\\?' '\\\\3')\n"
         "print -r -- $a[(i)\\\\\\\\?] $a[(i)\\\\\\\\\\?] $a[(i)\\]]\n"
         "typeset -A C=('\"x\"' k1 x k2 '[a]' k3)\n"
         "print -r -- ${C[(i)\\\"x\\\"]} $C[\"x\"] ${C[\\[a\\]]}\n",
         "1[] 2[x]\n3 4 x\n4 6 2\nk1 k3\n");
}

// A subscript's `"` is a character where zsh's parse_subscript finds its
// end (`$A["]"]` is $A["] and `"]`); an index stops at a character no
// expression takes, unread (zsh's mathevalarg): an escaped comma makes a
// range, `$a[2@]` is $a[2], but `\2` is no operand.
TEST(SubscriptCmdsubstM20l, SubscriptEndsAndIndexes) {
  expect("typeset -A A\nA[\\\"]=q\nprint -r -- 1 $A[\"]\"]\nprint -r -- 2 \"$A[\"]\"]\"\n"
         "a=(a b c d e)\nprint -r -- $a[2\\,3] \"$a[2\\,4]\" $a[2@]\n"
         "a[2\\,3]=Q; print -r -- $a\ns=abcdef; s[2\\,3]=Q; print -r -- $s\n"
         "b=(1 2 3); print -r -- $(( b[2@] + b[3] ))\n",
         "1 ]\n2 ]\nb c b c d b\na Q d e\naQdef\n5\n");
  expect("a=(a b c)\na[\\2]=X\n", "", "jfsh:2: bad math expression: operand expected at `\\2'\n",
         1);
  expect("a=(a b c)\nprint $a['2']\n", "",
         "jfsh:2: bad math expression: operand expected at `'2''\n", 1);
}

// From 20k's review: each option letter's last sign counts outside
// privates too.
TEST(SubscriptCmdsubstM20l, TypesetLastSignWins) {
  expect("typeset +x -x a=5; typeset -p a\ntypeset -x b=1; typeset -x +x b; typeset -p b\n",
         "export a=5\ntypeset b=1\n");
}

// Input that ends inside a `$(…)` (a comment holding its `)`) is the
// line's parse error, named as zsh names it: what encloses the `$(`,
// which the text after it, comment and all, isn't scanned for.
TEST(SubscriptCmdsubstM20l, InputEndingInsideACommandSubstitution) {
  Shell sh;
  auto r = sh.run("echo $(echo a # x)");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: parse error near `$(echo a # x)'\n");
  EXPECT_EQ(r.rc, 1);
  auto err = [&](const str& src) { return sh.run(src).err; };
  EXPECT_EQ(err("echo \"$(echo #x)\""), "jfsh:1: unmatched \"\n");
  EXPECT_EQ(err("zq_v=$(echo #c); echo \"<$zq_v>\""),
            "jfsh:1: parse error near `zq_v=$(echo #c); ech...'\n");
  EXPECT_EQ(err("echo $(case x in"),
            "jfsh:1: parse error near `in'\njfsh:1: parse error near `$(case x in'\n");
  EXPECT_EQ(err("echo $(echo \"a"),
            "jfsh:1: unmatched \"\njfsh:1: parse error near `$(echo \"a'\n");
  EXPECT_EQ(err("echo $(echo $(echo a # x))"),
            "jfsh:1: parse error near `$(echo $(echo a # x)...'\n");
  auto e = sh.run("eval 'echo $(echo a # x)'; echo rc=$?");
  EXPECT_EQ(e.out, "rc=1\n");
  EXPECT_EQ(e.err, "(eval):1: parse error near `$(echo a # x)'\n");
  // A here-document whose end line has the `)` after it never ends.
  expect("echo $(cat <<E\nx\nE)\necho after\n", "", "jfsh:5: parse error near `$(cat <<E'\n", 1);
}

// `((` reads a `$(…)` in it as a command, as zsh's cmd_or_math does, so a
// case pattern's `)` neither ends it nor makes it two subshells; nor does
// it end a `for ((…))` part.  The right side of a `[[ ]]` comparison too.
TEST(SubscriptCmdsubstM20l, CommandSubstitutionInArithmeticAndConditions) {
  expect("(( zq_v = $(case a in a) echo 5;; esac) )); echo $zq_v\n"
         "for (( zq_i = $(case a in a) echo 1;; esac); zq_i < 3; zq_i++ )); do echo $zq_i; done\n"
         "echo $(( $(case b in b) echo 4;; esac) + 1 ))\n"
         "[[ a == $(case a in a) echo a;; esac) ]] && echo R\n"
         "( (echo s) ); ((echo t) | cat)\n",
         "5\n1\n2\n5\nR\ns\nt\n");
}

// After `&&` or `||` separators are skipped, and the end of a list there
// leaves the rest out (zsh's par_sublist): `(echo a &&)`, `$(true ||)`.
TEST(SubscriptCmdsubstM20l, ConnectorBeforeTheEndOfAList) {
  expect("(echo a &&)\n{ echo b && }\nif true; then echo c && fi\n"
         "for zq_i in 1; do echo d && done\ncase x in x) echo e && ;; esac\n"
         "false && ; echo f\necho $(echo g &&)\necho \"$(echo h ||)\"\n"
         "zq_v=$(true &&); echo \"<$zq_v>\"\n(false ||); echo rc=$?\necho i &&\n",
         "a\nb\nc\nd\ne\ng\nh\n<>\nrc=1\ni\n");
  Shell sh;
  EXPECT_EQ(sh.run("echo a && & echo b").err, "jfsh:1: parse error near `&'\n");
  EXPECT_EQ(sh.run("echo a && | cat").err, "jfsh:1: parse error near `|'\n");
  EXPECT_EQ(sh.run("echo a && && echo b").err, "jfsh:1: parse error near `&&'\n");
  EXPECT_EQ(sh.run("false && ;; echo b").err, "jfsh:1: parse error near `;;'\n");
  // The line editor still reads more after one.
  EXPECT_TRUE(is_incomplete("echo a &&"));
}

}  // namespace
}  // namespace jfsh
