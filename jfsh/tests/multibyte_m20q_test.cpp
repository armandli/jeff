// M20 phase 20q: the multibyte class of 20a's skip list, as zsh 5.9's
// D07multibyte expects it (jfsh/tests/ztst/skip.txt): identifiers with
// letters past ASCII under MULTIBYTE without POSIX_IDENTIFIERS (zsh's
// itype_end with IIDENT), \u and \U that the locale has no character for
// ("character not in range"), a byte that starts no character in a
// bracket (U+DC00 plus the byte) and the [[:INCOMPLETE:]] and
// [[:INVALID:]] classes.  Then the items 20h and 20p's review left: an
// offset with a multibyte identifier, the character zsh's messages name
// for a high byte, ${(P)…} leaving text after the name, and a scalar
// assigned through a reversed range; from 20q's review an assignment's
// name checked again when it runs, ${(P)n=…} refusing a name with text
// after it, and only ASCII identifiers taken from the environment.
// Expected values from zsh 5.9 (`zsh -f -c`, in en_US.UTF-8).

#include <clocale>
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

using test::Shell;
using test::TempDir;
using test::Utf8Ctype;
namespace sf = s::filesystem;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// Whether the system has locale `name` (the process's LC_CTYPE is kept).
bool has_locale(const char* name) {
  str saved = s::setlocale(LC_CTYPE, nullptr);
  bool ok = s::setlocale(LC_CTYPE, name) != nullptr;
  s::setlocale(LC_CTYPE, saved.c_str());
  return ok;
}

TEST(MultibyteM20q, WideIdentifiers) {
  Utf8Ctype utf8;
  expect(
      "hähä=3; print $hähä ${hähä} ${#hähä} \"${hähä}x\" $hähä.x\n"
      "typeset hö=1; local lö=2; export eö=3; readonly rö=4; print $hö $lö $eö $rö\n"
      "(( ä = 5 )); print $ä $(( ä + 1 ))\n"
      "for ü in 1 2; do print -n $ü; done; print\n"
      "ä=(x y); print $ä[2] ${ä[1]} ${#ä}\n"
      "name=hähä; print ${(P)name}\n"
      "read ö <<< hi; print $ö\n"
      "[[ -v hähä ]] && print v\n"
      "print ${hä:-dflt} ${hähä:+alt}\n"
      "unset hähä; print ${+hähä}\n"
      "exec {fdä}>/dev/null; print ${fdä:+fd}; exec {fdä}>&-\n"
      "ö+=x; ö[1]=H; print $ö ${(t)ö}\n"
      "typeset -p ö\n"
      "x=1; print ${x}ä $xä\n"
      "f() { local fö=7; print $fö }; f\n"
      "zq_é=X zq_xé=Y; print -r -- ${(pj:$zq_é:)${(s: :):-a b}} ${(pj:$zq_xé:)${(s: :):-a b}}\n",
      "3 3 1 3x 3.x\n"
      "1 2 3 4\n"
      "5 6\n"
      "12\n"
      "y x 2\n"
      "3\n"
      "hi\n"
      "v\n"
      "dflt alt\n"
      "0\n"
      "fd\n"
      "Hix scalar\n"
      "typeset ö=Hix\n"
      "1ä\n"
      "7\n"
      "a$zq_éb a$zq_xéb\n",
      "", 0);
}

TEST(MultibyteM20q, IdentifiersStayAsciiOtherwise) {
  Utf8Ctype utf8;
  expect(
      "h=H; name=hähä\n"
      "for c in 'typeset hö=1' 'for ü in 1 2; do print -n $ü; done; print' 'ö=1' 'read ö <<< x' "
      "\\\n"
      "    'exec {fdä}>/dev/null' 'print ${(P)name}' 'unset ö' 'print ${#hähä}' 'x=(1); print $x["
      "1]ä' \\\n"
      "    'integer ä' 'print ${ö:-d}' 'f() { local fö=7; print $fö }; f' 'print -v ö hi' \\\n"
      "    'zö=1 true; print $?' 'export ö=1' 'print A $hähä'; do\n"
      "  for o in posixidentifiers nomultibyte; do\n"
      "    (setopt $o; eval \"$c\"; print \"$o st=$?\") 2>&1\n"
      "  done\n"
      "done\n"
      "(LC_ALL=C; eval 'ö=1'; eval 'print $hähä'; eval 'typeset hö=1') 2>&1\n",
      "(eval):typeset:1: not valid in this context: hö\n"
      "posixidentifiers st=1\n"
      "(eval):typeset:1: not valid in this context: hö\n"
      "nomultibyte st=1\n"
      "(eval):1: parse error near `ü'\n"
      "posixidentifiers st=1\n"
      "(eval):1: parse error near `ü'\n"
      "nomultibyte st=1\n"
      "(eval):1: command not found: ö=1\n"
      "posixidentifiers st=127\n"
      "(eval):1: command not found: ö=1\n"
      "nomultibyte st=127\n"
      "(eval):1: not an identifier: ö\n"
      "posixidentifiers st=1\n"
      "(eval):1: not an identifier: ö\n"
      "nomultibyte st=1\n"
      "(eval):1: command not found: {fdä}\n"
      "(eval):1: command not found: {fdä}\n"
      "H\n"
      "posixidentifiers st=0\n"
      "H\n"
      "nomultibyte st=0\n"
      "(eval):unset:1: ö: invalid parameter name\n"
      "posixidentifiers st=1\n"
      "(eval):unset:1: ö: invalid parameter name\n"
      "nomultibyte st=1\n"
      "(eval):1: bad substitution\n"
      "posixidentifiers st=1\n"
      "(eval):1: bad substitution\n"
      "nomultibyte st=1\n"
      "1ä\n"
      "posixidentifiers st=0\n"
      "1ä\n"
      "nomultibyte st=0\n"
      "(eval):integer:1: not valid in this context: ä\n"
      "posixidentifiers st=1\n"
      "(eval):integer:1: not valid in this context: ä\n"
      "nomultibyte st=1\n"
      "(eval):1: bad substitution\n"
      "posixidentifiers st=1\n"
      "(eval):1: bad substitution\n"
      "nomultibyte st=1\n"
      "f:local: not valid in this context: fö\n"
      "posixidentifiers st=1\n"
      "f:local: not valid in this context: fö\n"
      "nomultibyte st=1\n"
      "(eval):1: not an identifier: ö\n"
      "posixidentifiers st=1\n"
      "(eval):1: not an identifier: ö\n"
      "nomultibyte st=1\n"
      "(eval):1: command not found: zö=1\n"
      "127\n"
      "posixidentifiers st=0\n"
      "(eval):1: command not found: zö=1\n"
      "127\n"
      "nomultibyte st=0\n"
      "(eval):export:1: not valid in this context: ö\n"
      "posixidentifiers st=1\n"
      "(eval):export:1: not valid in this context: ö\n"
      "nomultibyte st=1\n"
      "A Hähä\n"
      "posixidentifiers st=0\n"
      "A Hähä\n"
      "nomultibyte st=0\n"
      "(eval):1: command not found: ö=1\n"
      "Hähä\n"
      "(eval):typeset:1: not valid in this context: hö\n",
      "", 1);
}

TEST(MultibyteM20q, PosixIdentifiersOption) {
  Utf8Ctype utf8;
  expect(
      "unsetopt posix_identifiers\n"
      "expr='hähä=3 || exit 1; print $hähä'\n"
      "eval $expr\n"
      "setopt posix_identifiers\n"
      "(eval $expr)\n"
      "print st=$?\n",
      "3\n"
      "st=1\n",
      "(eval):1: command not found: hähä=3\n", 0);
}

TEST(MultibyteM20q, UnicodeEscapeOutOfRange) {
  Utf8Ctype utf8;
  expect(
      "(LC_ALL=C; print -r $'\\u00e9'; print after1); print st=$?\n"
      "(LC_ALL=C; print -r $'a\\u0041b'; print -r $'\\u007f' | od -An -c)\n"
      "(LC_ALL=C; print -r x$'\\u00e9'y z; print after2); print st=$?\n"
      "(LC_ALL=C; x=$'\\u00e9'; print after3); print st=$?\n"
      "(LC_ALL=C; print -r \"$'\\u00e9'\")\n"
      "(LC_ALL=C; eval 'print -r $'\"'\"'\\u00e9'\"'\"; print after4); print st=$?\n"
      "(LC_ALL=C; print -r -- $'\\U0001F600'; print after5); print st=$?\n"
      "(LC_ALL=C; print 'a\\u00e9b' c; print after6); print st=$?\n"
      "(LC_ALL=C; echo 'a\\u00e9b' c; print after7); print st=$?\n"
      "(LC_ALL=C; printf 'a\\u00e9b %s\\n' c; print after8); print st=$?\n"
      "(LC_ALL=C; printf '%b|%s\\n' 'a\\u00e9b' c); print st=$?\n"
      "(LC_ALL=C; printf \"%s\\u00e9|\" a b; print; printf 'L %s\\u00e9 %s\\n' a b; print)\n"
      "(LC_ALL=C; print -f '%s\\u00e9|' a b; print after11); print st=$?\n"
      "(LC_ALL=C; x=aXb; print -r -- \"<${x[(ps:\\u00e9:)1]}>\"; print after12); print st=$?\n"
      "(LC_ALL=C; x=(aXb c); print -r -- \"<${x[(ps:\\u00e9:)1]}>\"; print after13); print st=$?"
      "\n"
      "(LC_ALL=C; x=aXb; x[(ps:\\u00e9:)1]=Q; print -r -- $x; print after14); print st=$?\n"
      "(LC_ALL=C; print -r -- ${(g::)${:-'a\\u00e9b'}} c; print after9); print st=$?\n"
      "(LC_ALL=C; x=(a b); print ${(pj:\\u00e9:)x}; print after10); print st=$?\n"
      "print -r -- $'\\u00e9' $'\\U0001F600'\n"
      "print -r -- $'\\U7fffffff' $'\\Uffffffff' '\\U7fffffff' | od -An -tx1\n",
      "st=1\n"
      "aAb\n"
      "         177  \\n                                                        \n"
      "\n"
      "st=1\n"
      "st=1\n"
      "$'\\u00e9'\n"
      "after4\n"
      "st=0\n"
      "st=1\n"
      "a c\n"
      "st=0\n"
      "a c\n"
      "st=0\n"
      "ast=0\n"
      "a|c\n"
      "st=0\n"
      "ababst=0\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "é 😀\n"
      "           fd  bf  bf  bf  bf  bf  20  ff  bf  bf  bf  bf  bf  20  5c  55\n"
      "           37  66  66  66  66  66  66  66  0a                            \n"
      "\n",
      "jfsh:1: character not in range\n"
      "jfsh:3: character not in range\n"
      "jfsh:4: character not in range\n"
      "(eval):1: character not in range\n"
      "jfsh:7: character not in range\n"
      "jfsh:8: character not in range\n"
      "jfsh:9: character not in range\n"
      "jfsh:10: character not in range\n"
      "jfsh:11: character not in range\n"
      "jfsh:12: character not in range\n"
      "jfsh:13: character not in range\n"
      "jfsh:14: character not in range\n"
      "jfsh:15: character not in range\n"
      "jfsh:16: character not in range\n"
      "jfsh:17: character not in range\n"
      "jfsh:18: character not in range\n", 0);
}

TEST(MultibyteM20q, InvalidByteInABracket) {
  Utf8Ctype utf8;
  expect(
      "for t in '[[ \\xcc = \\xcc ]]' '[[ \\xcc != \\xcd ]]' '[[ \\xcc != \\ucc ]]' \\\n"
      "    '[[ \\ucc = [\\ucc] ]]' '[[ \\xcc != [\\ucc] ]]' '[[ \\xcc = [\\xcc] ]]' \\\n"
      "    '[[ \\xcc != [^\\xcc] ]]' '[[ \\xcc = [\\xc0-\\xff] ]]' '[[ \\xcc = ? ]]' \\\n"
      "    '[[ \\xcc != (#i)[\\uec] ]]'; do\n"
      "  eval ${(g::)t} && print -r -- \"ok $t\" || print -r -- \"FAIL $t\"\n"
      "done\n"
      "case $'\\xcc' in ([$'\\u00cc']) print yes;; (*) print no;; esac\n"
      "setopt nomultibyte; [[ $'\\xcc' = [$'\\xcc'] ]] && print same\n",
      "ok [[ \\xcc = \\xcc ]]\n"
      "ok [[ \\xcc != \\xcd ]]\n"
      "ok [[ \\xcc != \\ucc ]]\n"
      "ok [[ \\ucc = [\\ucc] ]]\n"
      "ok [[ \\xcc != [\\ucc] ]]\n"
      "ok [[ \\xcc = [\\xcc] ]]\n"
      "ok [[ \\xcc != [^\\xcc] ]]\n"
      "ok [[ \\xcc = [\\xc0-\\xff] ]]\n"
      "ok [[ \\xcc = ? ]]\n"
      "ok [[ \\xcc != (#i)[\\uec] ]]\n"
      "no\n"
      "same\n",
      "", 0);
}

TEST(MultibyteM20q, IncompleteAndInvalidClasses) {
  Utf8Ctype utf8;
  expect(
      "[[ $'\\xe3' == [[:INCOMPLETE:]] ]] || print fail 1\n"
      "[[ $'\\xe3\\x83' == [[:INCOMPLETE:]][[:INVALID:]] ]] || print fail 2\n"
      "[[ $'\\xe3\\x83\\x9b' != [[:INCOMPLETE:][:INVALID:]] ]] || print fail 3\n"
      "[[ $'\\xe3\\x83\\x9b' = ? ]] || print fail 4\n"
      "for x in $'\\xcc' $'\\xe3\\x41' $'\\xed\\xa0' $'\\xf4\\x8f' $'\\xf4\\x90' a; do\n"
      "  [[ $x = [[:INCOMPLETE:]]* ]]; i=$?; [[ $x = [[:INVALID:]]* ]]; v=$?\n"
      "  [[ $x = [^[:INVALID:]]* ]]; n=$?\n"
      "  print -r -- ${(V)x} $i $v $n\n"
      "done\n"
      "x=$'a\\xe3'; print -r -- ${x%[[:INCOMPLETE:]]}\n"
      "x=$'\\xe3\\x83b'; print -r -- ${x##[[:INVALID:][:INCOMPLETE:]]#}\n"
      "[[ $'\\xe3' = [[:alpha:][:INCOMPLETE:]] ]] && print alpha-or\n"
      "(setopt nomultibyte; [[ $'\\xe3' = [[:INCOMPLETE:]] ]] || print never)\n"
      "(LC_ALL=C; [[ $'\\xe3' = [[:INCOMPLETE:]] ]] || print never)\n",
      "\\M-L 0 1 0\n"
      "\\M-cA 1 0 1\n"
      "\\M-m\\M-  1 0 1\n"
      "\\M-t\\M-^O 0 1 0\n"
      "\\M-t\\M-^P 1 0 1\n"
      "a 1 1 0\n"
      "a\n"
      "\xe3\x83" "b\n"
      "alpha-or\n"
      "never\n"
      "never\n",
      "", 0);
}

TEST(MultibyteM20q, OffsetsAndCharacterNames) {
  Utf8Ctype utf8;
  expect(
      "x=abc\n"
      "print -r -- \"<${x:1:éb}>\"\n"
      "(print ${x:té}) 2>&1\n"
      "for c in $'\\xa5' $'\\xbf' $'\\x81' $'\\x83' $'\\x84' $'\\xa2' $'\\xa3' $'\\x01' $'\\x7f';"
      " do\n"
      "  (eval \"print \\$(( 1 $c ))\") 2>&1\n"
      "  (eval \"print \\${x:$c}\") 2>&1\n"
      "done\n",
      "<>\n"
      "jfsh:3: unrecognized modifier\n"
      "(eval):1: bad math expression: illegal character: \\M-e\n"
      "(eval):1: bad math expression: illegal character: \\M-e\n"
      "(eval):1: bad math expression: illegal character: \\M-^?\n"
      "(eval):1: bad math expression: illegal character: \\M-^?\n"
      "(eval):1: bad math expression: illegal character: \\M-A\n"
      "(eval):1: bad math expression: illegal character: \\M-A\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-C\n"
      "(eval):1: bad math expression: illegal character: \\M-c\n"
      "(eval):1: bad math expression: illegal character: \\M-c\n"
      "(eval):1: bad math expression: illegal character: ^A\n"
      "(eval):1: bad math expression: illegal character: ^A\n"
      "(eval):1: bad math expression: illegal character: ^?\n"
      "(eval):1: bad math expression: illegal character: ^?\n",
      "", 1);
}

TEST(MultibyteM20q, IndirectLeavesTrailingText) {
  Utf8Ctype utf8;
  expect(
      "h=H; a=(1 2 3)\n"
      "for n in 'h!x' 'h x' 'h.y' 'a[2]x' 'a[2][1]' 'h[1]!' 'h-'; do print -r -- \"$n <${(P)n}>\""
      "; done\n"
      "(LC_ALL=C; n=hähä; print -r -- ${(P)n})\n",
      "h!x <H>\n"
      "h x <H>\n"
      "h.y <H>\n"
      "a[2]x <2>\n"
      "a[2][1] <2>\n"
      "h[1]! <H>\n"
      "h- <H>\n"
      "H\n",
      "", 0);
}

TEST(MultibyteM20q, ScalarThroughAReversedRange) {
  Utf8Ctype utf8;
  expect(
      "for r in '3,1' '4,2' '-1,0' '2,-10' '2,3' '9,2' '-2,-3' '0,2' '3,-4' '4,1'; do\n"
      "  x=abcd; eval \"x[$r]=X\"; print -r -- \"$r $x\"\n"
      "done\n"
      "x=aébd; x[3,1]=X; print $x\n"
      "x=aébd; x[4,2]=X; print $x\n"
      "a=(a b c d); a[3,1]=X; print -r -- \"${(qq)a}\"\n",
      "3,1 abXbcd\n"
      "4,2 abcXcd\n"
      "-1,0 abcXabcd\n"
      "2,-10 aXabcd\n"
      "2,3 aXd\n"
      "9,2 abcdXcd\n"
      "-2,-3 abXcd\n"
      "0,2 Xcd\n"
      "3,-4 abXbcd\n"
      "4,1 abcXbcd\n"
      "aéXébd\n"
      "aébXbd\n"
      "'a b X c d'\n",
      "", 0);
}

TEST(MultibyteM20q, AssignmentChecksTheNameAgain) {
  Utf8Ctype utf8;
  expect(
      "(setopt posixidentifiers; zq_ö=1; print ${zq_ö-u})\n"
      "print st=$?\n"
      "(setopt posixidentifiers; zq_ö=(a b); print after) ; print st=$?\n"
      "(setopt posixidentifiers; zq_ö+=1; print after) ; print st=$?\n"
      "(setopt posixidentifiers; zq_ö[1]=1; print after) ; print st=$?\n"
      "(setopt posixidentifiers; zq_ö=1 true; print after) ; print st=$?\n"
      "(LC_ALL=C; zq_ö=3; print -r -- $zq_ö; print after) ; print st=$?\n"
      "zq_ö=4; print -r -- $zq_ö\n",
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "st=1\n"
      "4\n",
      "jfsh:1: not an identifier: zq_ö\n"
      "jfsh:3: not an identifier: zq_ö\n"
      "jfsh:4: not an identifier: zq_ö\n"
      "jfsh:5: not an identifier: zq_ö[1]\n"
      "jfsh:6: not an identifier: zq_ö\n"
      "jfsh:7: not an identifier: zq_ö\n", 0);
}

TEST(MultibyteM20q, IndirectAssignmentTakesTheWholeName) {
  Utf8Ctype utf8;
  expect(
      "n='zq_h!x'\n"
      "(print -r -- \"<${(P)n=V}>\"; print after) ; print st=$?\n"
      "(zq_h=H; print -r -- \"<${(P)n::=V}>\"; print after $zq_h) ; print st=$?\n"
      "(zq_h=H; print -r -- \"<${(P)n=V}>\"; print after $zq_h) ; print st=$?\n"
      "n='zq_a[2]x'\n"
      "(zq_a=(1 2); print -r -- \"<${(P)n::=V}>\"; print after $zq_a) ; print st=$?\n"
      "n='zq_a[2]'\n"
      "(zq_a=(1 2); print -r -- \"<${(P)n::=V}>\"; print after $zq_a) ; print st=$?\n",
      "st=1\n"
      "st=1\n"
      "<H>\n"
      "after H\n"
      "st=0\n"
      "st=1\n"
      "<V>\n"
      "after 1 V\n"
      "st=0\n",
      "jfsh:2: not an identifier: zq_h!x\n"
      "jfsh:3: not an identifier: zq_h!x\n"
      "jfsh:6: not an identifier: zq_a[2]x\n", 0);
}

TEST(MultibyteM20q, UnicodeEscapeInOtherCharsets) {
  Utf8Ctype utf8;
  if (not has_locale("en_US.ISO8859-15") or not has_locale("ja_JP.eucJP"))
    GTEST_SKIP() << "no ISO8859-15 or eucJP locale";
  expect(
      "(LC_ALL=en_US.ISO8859-15; print -r -- $'\\u20ac' $'\\u00e9' | od -An -tx1)\n"
      "(LC_ALL=en_US.ISO8859-15; print -r -- $'\\u3042'; print after) ; print st=$?\n"
      "(LC_ALL=ja_JP.eucJP; print -r -- $'\\u3042' | od -An -tx1)\n",
      "           a4  20  e9  0a                                                \n"
      "\n"
      "st=1\n"
      "           a4  a2  0a                                                    \n"
      "\n",
      "jfsh:2: character not in range\n", 0);
}

// zsh's createparamtable takes only ASCII identifiers from the
// environment (MULTIBYTE isn't set yet), and the others go to no child.
TEST(MultibyteM20q, EnvironmentGivesOnlyAsciiIdentifiers) {
  TempDir io;
  sf::path out_path = io.path / "out";
  pid_t pid = ::fork();
  if (pid == 0) {
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(out, 1);
    ::dup2(out, 2);
    const char* argv[] = {JFSH_BINARY, "-f", "-c",
                          "print ${zq_\xc3\xa9-unset}; env | grep zq | sort; zq_\xc3\xa9=new; "
                          "env | grep -c zq_\xc3\xa9",
                          nullptr};
    const char* envp[] = {"PATH=/usr/bin:/bin", "LC_ALL=en_US.UTF-8", "zq_\xc3\xa9=envval",
                          "zq_a-b=2", "zq_x=1", "1zq=3", "_zq=4", nullptr};
    ::execve(JFSH_BINARY, const_cast<char**>(argv), const_cast<char**>(envp));
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  s::ifstream f{out_path};
  str out(s::istreambuf_iterator<char>(f), {});
  EXPECT_EQ(out, "unset\n_zq=4\nzq_x=1\n0\n");
  EXPECT_TRUE(WIFEXITED(st));
  EXPECT_EQ(WEXITSTATUS(st), 1);
}

}  // namespace
}  // namespace jfsh
