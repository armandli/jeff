// Tests for the M13 review (branch jfsh-m13-review): KSH_GLOB, filename
// generation as zsh's zglob() runs it, the parameter flags, modifiers and
// subscript flags, GLOB_ASSIGN, `disable -p`.  Every expected value is
// zsh 5.9's (zsh -f -c on the same text, in the same tree).  Uses the
// in-process Shell fixture; a tree's commands run in a subshell that cds
// there, as the fixture does not restore the directory.

#include <sys/stat.h>

#include <filesystem>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh::test {

namespace {

// The files the glob cases look at.
struct Tree {
  TempDir dir;

  Tree() {
    for (auto d : {"d1/sub", "d2", ".hid"}) sf::create_directories(dir.path / d);
    for (auto f : {"a.c", "b.c", "c.h", ".dot", "d1/x.c", "d1/sub/y.c", "d2/z.txt", "file1",
                   "file10", "file2"})
      dir.file(f, "", sf::perms::owner_read | sf::perms::owner_write);
    dir.file("s5", "12345", sf::perms::owner_read | sf::perms::owner_write);
  }
  // `script` run in the tree.
  str in(strv script) const { return "( cd '" + dir.path.string() + "' && " + str(script) + " )"; }
};

// `script` run in `dir` (the qualifier cases make their own files there).
str in(const TempDir& dir, strv script) {
  return "( cd '" + dir.path.string() + "' && " + str(script) + " )";
}

// LC_COLLATE "C" for one test.
struct CollateC {
  CollateC() : saved{s::setlocale(LC_COLLATE, nullptr)} { s::setlocale(LC_COLLATE, "C"); }
  ~CollateC() { s::setlocale(LC_COLLATE, saved.c_str()); }

  str saved;
};

}  // namespace

TEST(ExpansionM13Review, KshGlobGroups) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt kshglob; for p in '*(f*(o))' '+(ab)' '?(x)ab' )zsh"
                  R"zsh('@(a|b)c' '!(*.c)' 'x!(a)'; do [[ foooofo = $~p ]]; print -n )zsh"
                  R"zsh($?; [[ abab = $~p ]]; print -n $?; [[ ac = $~p ]]; print -n )zsh"
                  R"zsh($?; [[ a.c = $~p ]]; print $?; done)zsh");
  EXPECT_EQ(r.out, "0111\n"
                  "1011\n"
                  "1111\n"
                  "1101\n"
                  "0001\n"
                  "1111\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, KshGlobFlagsAndBadRepeats) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt kshglob extendedglob; [[ fooXx = (#i)FOO@(#I)X@(#i)X )zsh"
                  R"zsh(]]; echo $?; [[ a = @(a)# ]]; echo $?; [[ x = \!(a) ]]; echo )zsh"
                  R"zsh($?; x=abab; print ${x/+(ab)/X} ${x//?(a)b/X})zsh");
  EXPECT_EQ(r.out, "0\n");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: @(a)#\n");
  EXPECT_EQ(r.rc, 2);
}

TEST(ExpansionM13Review, KshGlobInFilenames) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt kshglob; print @(a|b).c; print !(*.c|d*|*.h|s*|f*); )zsh"
                  R"zsh(print +(a).c)zsh"));
  EXPECT_EQ(r.out, "a.c b.c\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: !(*.c|d*|*.h|s*|f*)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, NamedShellClasses) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt extendedglob; [[ MY_ID = [[:IDENT:]]## ]]; echo $?; [[ )zsh"
                  R"zsh(a:b = [[:IDENT:]]## ]]; echo $?; IFS=: ; [[ : = [[:IFS:]] ]]; )zsh"
                  R"zsh(echo $?; [[ : = [[:IFSSPACE:]] ]]; echo $?; IFS=' '; [[ ' ' = )zsh"
                  R"zsh([[:IFSSPACE:]] ]]; echo $?; WORDCHARS=/; [[ / = [[:WORD:]] )zsh"
                  R"zsh(]]; echo $?; WORDCHARS=; [[ / = [[:WORD:]] ]]; echo $?)zsh");
  EXPECT_EQ(r.out, "0\n"
                  "1\n"
                  "0\n"
                  "1\n"
                  "0\n"
                  "0\n"
                  "1\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QuotedDashAndBangInBrackets) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh([[ - = ['a-z'] ]]; echo $?; [[ a = ['!a'] ]]; echo $?; )zsh"
                  R"zsh(cset="^a-z"; [[ - = ["$cset"] ]]; echo $?; [[ b = ["$cset"] )zsh"
                  R"zsh(]]; echo $?; x=-cdef; print -r -- ${x#['a-z']})zsh");
  EXPECT_EQ(r.out, "0\n"
                  "0\n"
                  "0\n"
                  "1\n"
                  "cdef\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, NumericGlobsAreWords) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(: > N123; print N<->(N); print <1-500>(N) x; print -r -- d<->)zsh"));
  EXPECT_EQ(r.out, "N123\n"
                  "x\n"
                  "d1 d2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobClosuresAndStarShort) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt extendedglob; print (*/)#x.c; print (d1/)#*.c; print )zsh"
                  R"zsh((*/)##*.c; setopt globstarshort; print **.c; print d1/**)zsh"));
  EXPECT_EQ(r.out, "d1/x.c\n"
                  "a.c b.c d1/x.c\n"
                  "d1/sub/y.c d1/x.c\n"
                  "a.c b.c d1/sub/y.c d1/x.c\n"
                  "d1/sub d1/sub/y.c d1/x.c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobPathsAsWritten) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print .//a.c; print ./*.c; print d1/sub/; print */; print )zsh"
                  R"zsh(d1/(.))zsh"));
  EXPECT_EQ(r.out, ".//a.c\n"
                  "./a.c ./b.c\n"
                  "d1/sub/\n"
                  "d1/ d2/\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: d1/(.)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, GlobNoCaseMatchesDirectories) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt nocaseglob; print D1/*; print A.*)zsh"));
  EXPECT_EQ(r.out, "d1/sub d1/x.c\n"
                  "a.c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobQualifierErrors) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *(/)(.) ; print *(#q.); print *([); print *(.[1))zsh"));
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: *(/)(.)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, GlobSubscriptsOfMatches) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *.c([2]); print *.c([-1]); print *(.on[2,-2]); print )zsh"
                  R"zsh(*(.om[5,3])x; print *(.on[100])x; print *(.on[x])x; setopt )zsh"
                  R"zsh(nonomatch; print nosuch*([2]))zsh"));
  EXPECT_EQ(r.out, "b.c\n"
                  "b.c\n"
                  "b.c c.h file1 file10 file2\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: *(.om[5,3])x\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, GlobSortKeysRun) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *.?(Oe:'REPLY=${REPLY/./}':); f(){ REPLY=${REPLY[-1]} )zsh"
                  R"zsh(}; print *(/O+f); print *.?(oe:'REPLY=${REPLY:r}':))zsh"));
  EXPECT_EQ(r.out, "c.h b.c a.c\n"
                  "d2 d1\n");
  EXPECT_EQ(r.err, "jfsh:1: unknown file attribute: }\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, GlobPreAndPostWords) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *.c(P:-x:); print *.c(^P:y:); print *.c(P:a:P:b:))zsh"));
  EXPECT_EQ(r.out, "a.c y b.c y\n"
                  "a b a.c a b b.c\n");
  EXPECT_EQ(r.err, "jfsh:print:1: positive integer expected after -x: b.c\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobQualifierAlternativesMerge) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *(.,/)(N); print *(.,); print -l *(#q/)(#q:t))zsh"));
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: *(.,/)(N)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, GlobExpressionQualifier) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(print *(e:'[[ $REPLY = a* ]]':); print *.c(e:'reply=($REPLY )zsh"
                  R"zsh($REPLY.x)':); print *.c(e:'REPLY=X$REPLY':))zsh"));
  EXPECT_EQ(r.out, "a.c\n"
                  "a.c a.c.x b.c b.c.x\n"
                  "Xa.c Xb.c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ParamVisibleIsNicechar) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=$'a\tb\nc\x01d\x7f'; print -r -- ${(V)x}; x=$'\x80'; print )zsh"
                  R"zsh(-r -- ${(V)x}; a=('' x); print -r -- ${(V)a}; print -r )zsh"
                  R"zsh("[${(V):-}]" )zsh");
  EXPECT_EQ(r.out, "a\\tb\\nc^Ad^?\n"
                  "\\M-^@\n"
                  "x\n"
                  "[]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ParamHashIsCharacter) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(65 66 0x43); print ${(#)a}; x=9731; print ${(#)x}; a=(65 )zsh"
                  R"zsh(1+); print x ${(#)a} foo; print x${(#)a}y foo; echo rc $?)zsh");
  EXPECT_EQ(r.out, "A B C\n"
                  "\xe2""\x98""\x83""\n"
                  "x  foo\n"
                  "x foo\n"
                  "rc 0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ParamCountsNeedLength) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x='a b'; print ${(w)x} ${(c)x}; a=(ab cde 'f g'); print )zsh"
                  R"zsh(${(c)#a} ${(w)#a} ${(W)#a} ${#a}; x='a::b::'; print )zsh"
                  R"zsh(${(s.:.w)#x} ${(s.:.W)#x}; x='  a  b  '; print ${(w)#x} )zsh"
                  R"zsh(${(W)#x})zsh");
  EXPECT_EQ(r.out, "a b a b\n"
                  "10 4 4 3\n"
                  "3 5\n"
                  "2 7\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ParamFlagErrors) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print ${(lr:9:)x}; print ${(Y)x}; print ${(qb)x}; )zsh"
                  R"zsh(print ${(bq)x}; print ${(q-q)x}; print ${(Z:x:)x}; print )zsh"
                  R"zsh(${(g:z:)x}; print ${(_:a:)x}; print "${${(Y)x}}" )zsh");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: error in flags near position 5 in '${(lr:9:)x}'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ParamPaddingWidths) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print ${(l{5}{*})x}. ${(l:0:)x}. ${(l:-1:)x}. )zsh"
                  R"zsh(${(r:-2:)x}. ${(l:3+1:)x}. ${(_::)x})zsh");
  EXPECT_EQ(r.out, "**abc. abc. c. ab.  abc. abc\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ParamSortAsZsh) {
  // (zsh sorts by LC_COLLATE: in the C locale here.)
  Utf8Ctype loc;
  CollateC coll;
  Shell sh;
  auto r = sh.run(R"zsh(foo=(I could be watching that programme I recorded); print )zsh"
                  R"zsh(${(o)foo}; print ${(oi)foo}; print ${(O)foo}; print )zsh"
                  R"zsh(${(Oi)foo}; foo=(a-6 a117 a-17 a-34 b6 b-117 b17 b-2); print )zsh"
                  R"zsh(${(-)foo}; print ${(O-)foo}; foo=(c a b); print ${(Oa)foo} )zsh"
                  R"zsh(${(oa)foo})zsh");
  EXPECT_EQ(r.out, "I I be could programme recorded that watching\n"
                  "be could I I programme recorded that watching\n"
                  "watching that recorded programme could be I I\n"
                  "watching that recorded programme I I could be\n"
                  "a-34 a-17 a-6 a117 b-117 b-2 b6 b17\n"
                  "b17 b6 b-2 b-117 a117 a-6 a-17 a-34\n"
                  "b a c c a b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierSubstitutionQuoting) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; y=Z; print -r -- "${x:s/b/"q"/}" "${x:s/b/'q'/}" )zsh"
                  R"zsh(${x:s/b/'$y'/} ${x:s/b/"$y"-/} ${x:s/b/\$y/} ${x:s/b/${y}/} )zsh"
                  R"zsh("${x:s/b/${y}/}" ${x:s/b/$((1+2))/})zsh");
  EXPECT_EQ(r.out, "aqc a'q'c a$yc aZ-c a$yc aZc a${y}c a3c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierSubstitutionTokens) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(x=abc; y=Z; print -r -- ${x:s/b/$y/}; x=abc; print -r -- )zsh"
                  R"zsh("${x:s/b/*/}"; print ${${:-?.c}:s/?/[ab]/})zsh"));
  EXPECT_EQ(r.out, "a\n"
                  "a*c\n"
                  "a.c b.c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierSubstitutionAmpersand) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=foo; print ${x:s/o/&&/} "${x:s/o/\&/}"; print -r )zsh"
                  R"zsh(${${:-one/two}:s,/,X&Y,} ${${:-one/two}:s,/,X\&Y,} )zsh"
                  R"zsh(${${:-one/two}:s,/,X\\&Y,})zsh");
  EXPECT_EQ(r.out, "fooo f&o\n"
                  "oneX/Ytwo oneX&Ytwo oneX\\/Ytwo\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierSubstitutionDelimiters) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(baz=foo/bar; zab=oof+rab; print ${baz:s/\//+/} )zsh"
                  R"zsh("${baz:s/\//+/}" ${zab:s/+/\//}; x=a/b; print ${x:s:/:\::})zsh");
  EXPECT_EQ(r.out, "foo+bar foo+bar oof/rab\n"
                  "a:b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierPreviousSubstitution) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=foobar; print ${x:s/o/0/:s//1/}; x=abab; print )zsh"
                  R"zsh(${x:s/a/A/:&} ${x:s/a/A/:g&}; print ${x:s//y/})zsh");
  EXPECT_EQ(r.out, "f01bar\n"
                  "AbAb AbAb\n"
                  "ybab\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierNoPrevious) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=foobar; print ${x:s//y/}; echo $?)zsh");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: no previous substitution\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ModifierHistSubstPattern) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt histsubstpattern extendedglob; x=foobar; print )zsh"
                  R"zsh(${x:s/#f/F/} ${x:s/%r/R/} )zsh"
                  R"zsh(${x:s/(#b)(o)(b)/$match[2]$match[1]/}; x=ab; print )zsh"
                  R"zsh(${x:s/\*/Z/} ${x:s/*/Z/} ${x:gs/?/Q/}; x=abcb; print -r -- )zsh"
                  R"zsh(${x:s/b|c/Z/} ${x:s/(b|c)/Z/})zsh");
  EXPECT_EQ(r.out, "Foobar foobaR foboar\n"
                  "Z Z QQ\n"
                  "abcb aZcb\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, ModifierRepetitionAndWords) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(file=/one/two/three/four; print ${file:fh} ${file:F.1.h} )zsh"
                  R"zsh(${file:F+2+h} ${file:F(3)h} ${file:F<4>h} ${file:F{5}h}; x='a )zsh"
                  R"zsh(b c'; print ${x:w:u} ${x:W.b.u} ${x:gw:s/a/X/}; x=aaa; print )zsh"
                  R"zsh(${x:fs/a/b/})zsh");
  EXPECT_EQ(r.out, "/ /one/two/three /one/two /one / /\n");
  EXPECT_EQ(r.err, "jfsh:1: unrecognized modifier `w'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ModifierPhysicalPath) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(ln -s d1/sub lnk2; print -r -- ${${:-lnk2/../x.c}:P:t2} )zsh"
                  R"zsh(${${:-lnk2/../nosuch/f}:P:t3})zsh"));
  EXPECT_EQ(r.out, "d1/x.c d1/nosuch/f\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SubscriptWordRanges) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x="a b c d"; print -r "[${x[(w)2,3]}]" "[${x[(w)1,2]}]" )zsh"
                  R"zsh("[${x[(w)1,4]}]" "[${x[(w)2,-1]}]" "[${x[(w)-2,-1]}]" )zsh"
                  R"zsh("[${x[(w)3,3]}]"; x=$'a\nb c\nd'; print ${x[(f)2]} )zsh"
                  R"zsh(${x[(f)-1]}; x='a:b::c'; print ${x[(s.:.)3]}; a=('a b' c); )zsh"
                  R"zsh(print ${a[(w)2]})zsh");
  EXPECT_EQ(r.out, "[b] [a ] [a b ] [b c d] [c d] []\n"
                  "b c d\n"
                  "b\n"
                  "c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SubscriptFlagsWithoutSearch) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(foo bar baz); print "[${a[(e)bar]}]"; bar=2; print )zsh"
                  R"zsh(${a[(e)bar]}; a=(5 6 7); echo $(( a[(e)2] )); (( a[(e)2] = 1 )zsh"
                  R"zsh()); echo $a)zsh");
  EXPECT_EQ(r.out, "[]\n"
                  "bar\n"
                  "6\n"
                  "5 1 7\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SubscriptBadFlagIsAnExpression) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print ${x[(W)2]})zsh");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: operator expected at `2'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, SubscriptRangeEndSearches) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=énébive; print ${a[(r)én,(r)éb]} ${a[(R)én,(R)éb]} )zsh"
                  R"zsh(${a[(r)é,(r)é]}; s='abcabc'; print ${s[(r)b,(r)c]} )zsh"
                  R"zsh(${s[(r)b,(R)c]} ${s[1,(rn:2:)b]} ${s[2,(r)zz]}x; )zsh"
                  R"zsh(s='ab]cd[ef'; print ${s[(r)\],(R)\[]} ${s[(r)c,(R)e]} )zsh"
                  R"zsh(${s[(r)\],-1]})zsh");
  EXPECT_EQ(r.out, "\xc3""\xa9""n\xc3""\xa9""b \xc3""\xa9""n\xc3""\xa9""b \xc3""\xa9""\n"
                  "bc bcabc abcab bcabcx\n"
                  "]cd[ cd[e ]cd[ef\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SubscriptPatternBackslashes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=('\' '\\' '\\\' '\\\\' '\?' '?' ']' '\]'); print -R )zsh"
                  R"zsh($a[(i)\\\\?] $a[(i)\\\\\?] $a[(i)\]] $a[(i)\\\\\]])zsh");
  EXPECT_EQ(r.out, "2 5 7 8\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobAssign) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt globassign; x=*.c; print $x ${(t)x}; x=a.*; print $x )zsh"
                  R"zsh(${(t)x}; integer i n x2; float f; i=tmpfile1; n=*.c; x2=a.*; )zsh"
                  R"zsh(f=2+2; typeset -p i n x2 f; local l=*.c; print $l; x=(*.h); )zsh"
                  R"zsh(print $x)zsh"));
  EXPECT_EQ(r.out, "a.c b.c array\n"
                  "a.c scalar\n"
                  "typeset -i i=0\n"
                  "typeset -a n=( a.c b.c )\n"
                  "typeset x2=a.c\n"
                  "typeset -E f=4.000000000e+00\n"
                  "*.c\n"
                  "c.h\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobAssignNoMatch) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt globassign; x=nosuch*; print $x)zsh"));
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: nosuch*\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ConditionQualifiersGlob) {
  Utf8Ctype loc;
  Shell sh;
  Tree t;
  auto r = sh.run(t.in(R"zsh(setopt extendedglob; [[ -n a*(#qN) ]] && print A; [[ -z )zsh"
                  R"zsh(z*(#qN) ]] && print Z; [[ a*(#q.) = a.c ]]; echo $?; setopt )zsh"
                  R"zsh(nonomatch; [[ -n z*(#q) ]] && print N)zsh"));
  EXPECT_EQ(r.out, "A\n"
                  "Z\n"
                  "0\n"
                  "N\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, DisablePatterns) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(tpd() { [[ $1 = $~2 ]]; print -n $? }; f() { emulate -L zsh; )zsh"
                  R"zsh(tpd fog 'f*g'; disable -p '*'; tpd fog 'f*g'; tpd 'f*g' )zsh"
                  R"zsh('f*g'; disable -p '('; tpd ab '(ab|c)'; tpd '(ab)' '(ab)'; )zsh"
                  R"zsh(setopt kshglob; tpd ab '@(ab|c)'; disable -p '@('; tpd ab )zsh"
                  R"zsh('@(ab|c)'; print; disable -p }; f; disable -p; enable -p; )zsh"
                  R"zsh(disable -p '%'; echo $?)zsh");
  EXPECT_EQ(r.out, "0101001\n"
                  "'(' '*' '@('\n"
                  "'|' '~' '(' '?' '*' '[' '<' '^' '#' '?(' '*(' '+(' '!(' "
                  "'\\!(' '@('\n");
  EXPECT_EQ(r.err, "jfsh:disable:1: invalid pattern: %\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ZipArrays) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(foo=(a b c d); bar=(1 2); print ${foo:^bar}; print )zsh"
                  R"zsh(${foo:^^bar}; foo=('a a' b); bar=(1 '2 2'); print -l )zsh"
                  R"zsh("${foo:^bar}"; foo=(); bar=(1 2); print ${foo:^bar}x )zsh"
                  R"zsh(${foo:^^bar}x; foo=abc; print ${foo:^bar} ${foo:^^bar}; )zsh"
                  R"zsh(foo=(a b); print ${foo:^nosuch}; print ${foo:^1bad})zsh");
  EXPECT_EQ(r.out, "a 1 b 2\n"
                  "a 1 b 2 c 1 d 2\n"
                  "a a b\n"
                  "1\n"
                  "x 1 2x\n"
                  "abc 1 abc 1 abc 2\n"
                  "a b\n"
                  "a b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SubstituteBothAnchors) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(1 "" 3); print -rl -- "${(@)a//#%*/x}"; x=abc; print )zsh"
                  R"zsh(${x/#%abc/X} ${x/#%ab/X} ${x//#%a*/X})zsh");
  EXPECT_EQ(r.out, "x\n"
                  "x\n"
                  "x\n"
                  "X abc X\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, HashSearchKeysAndValues) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(typeset -A h; h=(star '*' of '*this*'); print ${(kv)h[(re)*]} )zsh"
                  R"zsh(${(kv)h[(r)*this*]} ${(k)h[(re)*]} ${(v)h[(re)*]})zsh");
  EXPECT_EQ(r.out, "star * of *this* star *\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, SeparatorFromParameter) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(expr="a@b,c@d"; sep=,; print -l ${(ps.$sep.)expr}; print -l )zsh"
                  R"zsh(${(s.$sep.)expr})zsh");
  EXPECT_EQ(r.out, "a@b\n"
                  "c@d\n"
                  "a@b,c@d\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QuotePlusRcQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(print -r -- ${(q+):-three so-called \'words\'}; setopt )zsh"
                  R"zsh(rcquotes; print -r -- ${(q+):-three so-called \'words\'})zsh");
  EXPECT_EQ(r.out, "'three so-called '\\''words'\\'\n"
                  "'three so-called ''words'''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, StarFlagIsExtendedGlob) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(print -r -- ${(*)=${(@s.+.):-A+B}/(#b)(?)/-${(L)match[1]} )zsh"
                  R"zsh(${match[1]}})zsh");
  EXPECT_EQ(r.out, "-a A -b B\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, UnquoteLeavesUnclosedQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(foo='a "b'; print -r -- ${(Q)foo}; foo="a 'b' \"c\" \\d"; )zsh"
                  R"zsh(print -r -- ${(Q)foo}; foo='unmatched "'; print ${(QX)foo}; )zsh"
                  R"zsh(echo $?)zsh");
  EXPECT_EQ(r.out, "a \"b\n"
                  "a b c d\n");
  EXPECT_EQ(r.err, "jfsh:1: unmatched \"\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, ReevalSplitsSubstitutions) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(foo='$(print Howzat usay)'; print -l ${(e)foo}; foo='a b )zsh"
                  R"zsh($(echo c d) e'; print -l ${(e)foo}; print -l "${(e)foo}"; )zsh"
                  R"zsh(x='${y:-q} {a,b}'; print -l ${(e)x})zsh");
  EXPECT_EQ(r.out, "Howzat\n"
                  "usay\n"
                  "a b c\n"
                  "d e\n"
                  "a b c d e\n"
                  "q {a,b}\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, PromptFlagCountsPromptSubst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(psvar=(dog); setopt promptsubst; foo='It shouldn'\''t )zsh"
                  R"zsh($(happen) to a %1v.'; bar='But `echo what can you do\?`'; )zsh"
                  R"zsh(print -r ${(%)foo}; print -r ${(%%)bar})zsh");
  EXPECT_EQ(r.out, "It shouldn't $(happen) to a dog.\n"
                  "But what can you do?\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, GlobSubstNoMatchKeepsBackslashes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt globsubst nonomatch; s='\\*z\\'; print -r $s x$s; [[ )zsh"
                  R"zsh(\\\\ = $s ]]; echo $?)zsh");
  EXPECT_EQ(r.out, "\\\\*z\\\\ x\\\\*z\\\\\n"
                  "1\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierTypes) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(.); print *(/); print *(@); print )zsh"
                  R"zsh([*(=)]; print *(p); print [*(%)]; print *(*); print *(-.); )zsh"
                  R"zsh(print *(-/); print *(-@); print *(^.^/))zsh"));
  EXPECT_EQ(r.out, "big g h s0 s1k s3k x\n"
                  "d e st\n"
                  "dl l ld\n"
                  "\n"
                  "p\n"
                  "\n"
                  "g s3k x\n"
                  "big g h l s0 s1k s3k x\n"
                  "d e ld st\n"
                  "dl\n"
                  "d e st\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierSizes) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(L0); print *(L+1000^/); print )zsh"
                  // (Without the directories, whose size is the file system's.)
                  R"zsh(*(L-1000^/); print *(.Lk1); print *(Lk+2^/); print *(.Lk-1); )zsh"
                  R"zsh(print *(Lp2); print *(Lp+5^/); print *(Lm2); print *(Lm+1); )zsh"
                  R"zsh(print *(.Lm-1); print *(LK-1); print *(LM2); print *(Lg1^/); )zsh"
                  R"zsh(print *(Lt-1))zsh"));
  EXPECT_EQ(r.out, "p s0\n"
                  "big h s1k s3k\n"
                  "dl g l ld p s0 x\n"
                  "g h s1k x\n"
                  "big s3k\n"
                  "s0\n"
                  "h s1k\n"
                  "big s3k\n"
                  "big\n"
                  "big\n"
                  "s0\n"
                  "p s0\n"
                  "big\n"
                  "big dl g h l ld s1k s3k x\n"
                  "p s0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierTimes) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(m+3650); print *(mM+120); print )zsh"
                  R"zsh(*(mw+500); print *(mh+100000); print *(mm+1000000); print )zsh"
                  R"zsh(*(ms+100000000); print *(md+3650); print [*(m-1)]; print )zsh"
                  R"zsh(*(.a+3650); print *(c-1))zsh"));
  EXPECT_EQ(r.out, "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "big d e g h s0 s1k s3k st x\n"
                  "\n"
                  "big g h s0 s1k s3k x\n"
                  "big d dl e g h l ld p s0 s1k s3k st x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierOwners) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(U); print *(G); print [*(u0)]; print )zsh"
                  R"zsh(*(u$EUID); print [*(^U)])zsh"));
  EXPECT_EQ(r.out, "big d dl e g h l ld p s0 s1k s3k st x\n"
                  "big d dl e g h l ld p s0 s1k s3k st x\n"
                  "\n"
                  "big d dl e g h l ld p s0 s1k s3k st x\n"
                  "\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

namespace {

// Whether the symbolic links made in `dir` have every permission: Linux's
// do, macOS's take the umask's (and so aren't world-writable).
bool links_are_0777(const TempDir& dir) {
  struct stat st{};
  return ::lstat((dir.path / "l").c_str(), &st) == 0 and (st.st_mode & 07777) == 0777;
}

}  // namespace

TEST(ExpansionM13Review, QualifierModes) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(f644); print *(f600); print )zsh"
                  R"zsh(*(f-100); print *(f+4000); print *(f:u+x:); print )zsh"
                  R"zsh(*(f:a=r,u+w:); print *(f:o-w:); print *(f.u+s.); print )zsh"
                  R"zsh(*(f[g+s]); print *(f=755); print *(f+?7?); print *(f:gu+x:); )zsh"
                  R"zsh(print *(f{u+t}); print *(f{+t}))zsh"));
  bool open = links_are_0777(dir);
  EXPECT_EQ(r.out, str("big p s0\n"
                       "h s1k\n"
                       "big h p s0 s1k\n"
                       "x\n"
                       "d dl e g l ld s3k st x\n"
                       "\n")
                 + (open ? "big d e g h p s0 s1k s3k x\n" : "big d dl e g h l ld p s0 s1k s3k x\n")
                 + "x\n"
                   "g\n"
                 + (open ? "d e s3k x\n" "dl l ld st\n" : "d dl e l ld s3k x\n" "st\n")
                 + "d dl e g l ld s3k st x\n"
                   "big d dl e g h l ld p s0 s1k s3k st x\n");
  EXPECT_EQ(r.err, "jfsh:1: invalid mode specification\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, QualifierModeBits) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(s); print *(S); print *(t); print )zsh"
                  R"zsh(*(r); print *(w); print *(x); print *(R); print *(W); print )zsh"
                  R"zsh(*(X); print *(A); print *(I); print *(E))zsh"));
  str world_writable = links_are_0777(dir) ? "dl l ld st\n" : "st\n";
  EXPECT_EQ(r.out, "x\n"
                   "g\n"
                   "st\n"
                   "big d dl e g h l ld p s0 s1k s3k st x\n"
                   "big d dl e g h l ld p s0 s1k s3k st x\n"
                   "d dl e g l ld s3k st x\n"
                   "big d dl e l ld p s0 s3k st x\n"
                 + world_writable
                 + "d dl e l ld s3k st x\n"
                   "big d dl e g l ld p s0 s3k st x\n"
                 + world_writable
                 + "d dl e g l ld s3k st x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierDirsLinksDevices) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(F); print *(^F); print *(/F); print )zsh"
                  R"zsh(*(-/F); print *(.l2); print *(.l+1); print *(.l-2); )zsh"
                  R"zsh(dev=$(stat -c %d s0 2>/dev/null || stat -f %d s0); print )zsh"
                  R"zsh(*(.d$dev))zsh"));
  EXPECT_EQ(r.out, "d\n"
                  "big dl e g h l ld p s0 s1k s3k st x\n"
                  "d\n"
                  "d ld\n"
                  "h s1k\n"
                  "h s1k\n"
                  "big g s0 s3k x\n"
                  "big g h s0 s1k s3k x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierMarksAndLimits) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(M); print *(T); y=(*(Y2)); print )zsh"
                  R"zsh($#y; y=(*(.Y1)); print $#y; print *(n); print *(D); print )zsh"
                  R"zsh(*(.D); print *(N.^D))zsh"));
  EXPECT_EQ(r.out, "big d/ dl e/ g h l ld p s0 s1k s3k st/ x\n"
                  "big  d/ dl@ e/ g* h  l@ ld@ p| s0  s1k  s3k* st/ x*\n"
                  "2\n"
                  "1\n"
                  "big d dl e g h l ld p s0 s1k s3k st x\n"
                  ".hid big d dl e g h l ld p s0 s1k s3k st x\n"
                  ".hid big g h s0 s1k s3k x\n"
                  "big g h s0 s1k s3k x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, QualifierSortKeys) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt nullglob; umask 022; head -c 1024 /dev/zero > s1k; )zsh"
                  R"zsh(head -c 3000 /dev/zero > s3k; head -c 1572864 /dev/zero > )zsh"
                  R"zsh(big; printf 0123456789 > x; printf %020d 0 > g; : > s0; : > )zsh"
                  R"zsh(.hid; chmod 755 s3k; chmod 600 s1k; chmod 4755 x; chmod 2750 )zsh"
                  R"zsh(g; mkdir d e st; : > d/f; chmod 1777 st; ln -s s0 l; ln -s )zsh"
                  R"zsh(nowhere dl; ln -s d ld; ln s1k h; mkfifo p; touch -t )zsh"
                  R"zsh(200101010000 s0; touch -t 200102010000 s1k; touch -t )zsh"
                  R"zsh(200103010000 s3k; touch -t 200104010000 big; touch -t )zsh"
                  R"zsh(200105010000 x; touch -t 200106010000 g; touch -t )zsh"
                  R"zsh(200201010000 d; touch -t 200202010000 e; touch -t )zsh"
                  R"zsh(200203010000 st; print *(.l1oL); print *(.l1OL); print )zsh"
                  R"zsh(*(.l1oa); print *(.l1Om); print *(.l1om[2,3]); y=(*(oN[1])); )zsh"
                  R"zsh(print $#y; print *(/On))zsh"));
  EXPECT_EQ(r.out, "s0 x g s3k big\n"
                  "big s3k g x s0\n"
                  "g x big s3k s0\n"
                  "s0 s3k big x g\n"
                  "x big\n"
                  "1\n"
                  "st e d\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1QualifierModeThenModifier) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a; chmod 640 a; print *(f:640:) *(f:640::t) *(:) *(::) )zsh"
                  R"zsh(*(:t:) *(:x) *(:t:x); print ${a:z})zsh"));
  EXPECT_EQ(r.out, "a a a a a a a\n");
  EXPECT_EQ(r.err, "jfsh:1: unrecognized modifier `z'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round1FlagsCarryIntoPureSegments) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt extendedglob; mkdir -p x/y z/y; touch x/y/a z/y/a; )zsh"
                  R"zsh(print (#i)X/(#I)y/*(N); print (#i)Z/(#I)y/a(N))zsh"));
  EXPECT_EQ(r.out, "x/y/a\n"
                  "z/y/a\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1ReplyArrays) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a b; print 8 *(e:'reply=("")':) 9; print *(e:'reply=(x )zsh"
                  R"zsh(y)':); print *(e:"reply=()":))zsh"));
  EXPECT_EQ(r.out, "8   9\n"
                  "x x y y\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: *(e:reply=():)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round1ExitInQualifier) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch e; print *(e:'exit 3':); echo after)zsh"));
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 3);
}

TEST(ExpansionM13Review, Round1GlobAssignForms) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt globassign; touch q1 q2; x=a; x+=q*; print $x; z=(a b )zsh"
                  R"zsh(c); z[2]=q*; print $z $#z; typeset -A h; h[k]=q*)zsh"));
  EXPECT_EQ(r.out, "q1 q2\n"
                  "a q1 q2 c 4\n");
  EXPECT_EQ(r.err, "jfsh:1: h: attempt to set slice of associative array\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round1NoUnsetOperators) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt nounset; (print ${foo/bar}); (print ${foo:s/a/b/}); )zsh"
                  R"zsh((print ${foo:|bar}); (print ${foo:^bar}); echo end)zsh");
  EXPECT_EQ(r.out, "end\n");
  EXPECT_EQ(r.err, "jfsh:1: foo: parameter not set\n"
                  "jfsh:1: foo: parameter not set\n"
                  "jfsh:1: foo: parameter not set\n"
                  "jfsh:1: foo: parameter not set\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1ArrayExclusionQuoted) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(args=(two words); mod=("one word" "two words"); print -l )zsh"
                  R"zsh("${args:|mod}" -- "${args:*mod}"; scalar='two words'; print )zsh"
                  R"zsh(${scalar:|mod}x ${scalar:*mod}; empty=; print ${args:*empty}x )zsh"
                  R"zsh(${args:|empty}; print ${args:|1x})zsh");
  EXPECT_EQ(r.out, "\n"
                  "--\n"
                  "two words\n"
                  "x two words\n"
                  "x two words\n"
                  "two words\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1TildeFlagSeparators) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(foo=("|" "?"); [[ x = ${(~j.|.)foo} ]] && print -n y || print )zsh"
                  R"zsh(-n n; [[ "|" = ${(~j.|.)foo} ]] && print -n y || print -n n; )zsh"
                  R"zsh([[ "|" = ${(~~j.|.)foo} ]] && print -n y || print -n n; [[ )zsh"
                  R"zsh("|" = ${(j.|.~)foo} ]] && print y || print n; a=('*' b); [[ )zsh"
                  R"zsh(zz = ${(~j:|:)a} ]] && print y || print n; x='a*b:c'; print )zsh"
                  R"zsh(${(~s:*:)x} ${(~s.:.)x})zsh");
  EXPECT_EQ(r.out, "nynn\n"
                  "n\n"
                  "a*b:c a*b c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1IndirectThenSubscript) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y z); m=a; print "C:${${(P)m}[2]}" D:${${(P)m}[2]} )zsh"
                  R"zsh("F:${${(P)m}[@]}"; typeset -A h; h=(a 1 b 2); n=h; print )zsh"
                  R"zsh(E:${${(P)n}[b]} "G:${${(P)n}[a]}"; x=hello; m=x; print )zsh"
                  R"zsh(${${(P)m}[2]})zsh");
  EXPECT_EQ(r.out, "C:y D:y F:x y z\n"
                  "E:2 G:1\n"
                  "e\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1GetKeyString) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(foo='\u65\0123^X\C-x'; print -r ${(g::)foo}; )zsh"
                  R"zsh(foo='\101\0101\x41'; print -r ${(g:e:)foo} ${(g:o:)foo} )zsh"
                  R"zsh(${(g::)foo}; foo='^X'; bar='\C-\130'; [[ ${(g:c:)foo} == )zsh"
                  R"zsh(${(g:oe:)bar} ]]; echo $?; foo='a\M-a\q\\z'; print -r )zsh"
                  R"zsh(${(g::)foo} ${(g:e:)foo})zsh");
  EXPECT_EQ(r.out, "eS^X\\C-x\n"
                  "\\101AA A\x08""1A \\101AA\n"
                  "0\n"
                  "a\\M-a\\q\\z a\xe1""q\\z\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1SubscriptStarAfterFlags) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(array=(fimble x); setopt kshzerosubscript; print )zsh"
                  R"zsh(X$array[(R)notfound]X X$array[(r)notfound]X; a=('*' b); print )zsh"
                  R"zsh(${a[(e)*]})zsh");
  EXPECT_EQ(r.out, "XfimbleX XX\n");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: operand expected at `*'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round1ParamSeparatorUnset) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print ${(pj:$nosuch:)${(s::)x}}; y=-; print )zsh"
                  R"zsh(${(pj:$y:)${(s::)x}})zsh");
  EXPECT_EQ(r.out, "a$nosuchb$nosuchc\n"
                  "a-b-c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1ClosureLoopWarns) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(mkdir -p a/b; ln -s ../.. a/b/loop; print -l ***/b(N) | sed )zsh"
                  R"zsh(-n 1,2p)zsh"));
  EXPECT_EQ(r.out, "a/b\n"
                  "a/b/loop/a/b\n");
  EXPECT_EQ(r.err, "jfsh:1: too many levels of symbolic links: loop\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round1ArrayOperatorNames) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y); s=q; print -r -- "[${a:|}]" "[${a:*}]" "[${a:^}]" )zsh"
                  R"zsh("[${s:|}]" "[${s:*}]" "${a:|1b}"; args() { print $#; }; args )zsh"
                  R"zsh(${:*}; args ${:|}; (print ${a:|b-c}); (print ${a:^b-}))zsh");
  EXPECT_EQ(r.out, "[x y] [] [x y] [q] [] x y\n"
                  "0\n"
                  "0\n");
  EXPECT_EQ(r.err, "jfsh:1: not an identifier: b-c\n"
                  "jfsh:1: not an identifier: b-\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round2ApproxErrorsAcrossComponents) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt extendedglob; mkdir -p sub Abc/Def abcb/q; touch )zsh"
                  R"zsh(sub/abc sub/xbc Abc/Def/g; print -r -- 1 (#a1)sux/xbc; print )zsh"
                  R"zsh(-r -- 2 (#a2)sux/xyc; print -r -- 3 (#a1)Abx/Dxf/g(N); print )zsh"
                  R"zsh(-r -- 4 (#a2)Abx/Dxf/g(N); print -r -- 5 (#a1)(ab)#(cb)#/q; )zsh"
                  R"zsh(print -r -- 6 (#a1)Abc/Dxf/g(N) (#a1)Abc/Def/x(N))zsh"));
  EXPECT_EQ(r.out, "1 sub/xbc\n"
                  "2 sub/xbc\n"
                  "3\n"
                  "4 Abc/Def/g\n"
                  "5 abcb/q\n"
                  "6 Abc/Def/g Abc/Def/g\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2CasePathsIgnoresCaseOfPatterns) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(mkdir -p Abc/Def; touch Abc/Def/g Abc/Def/H; setopt )zsh"
                  R"zsh(nocaseglob casepaths; print -r -- 1 ab?/D?F/G(N); print -r -- 2 )zsh"
                  R"zsh(*/*/h(N); setopt extendedglob; print -r -- 3 (#I)ab?/*/g(N) )zsh"
                  R"zsh((ab?/)#Def/g(N); unsetopt nocaseglob; print -r -- 4 ab?/*/g(N))zsh"));
  // A component with no pattern in it is looked up as written: found
  // where the file system ignores case (macOS's), not where it doesn't.
  bool ignores_case = sf::exists(dir.path / "aBC");
  EXPECT_EQ(r.out, ignores_case ? "1 Abc/Def/G\n"
                                  "2 Abc/Def/h\n"
                                  "3 Abc/Def/g Abc/Def/g\n"
                                  "4\n"
                                : "1\n"
                                  "2\n"
                                  "3 Abc/Def/g Abc/Def/g\n"
                                  "4\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2CaseFlagsKeepTildeSeparators) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(X Y); [[ y = ${(L~j.|.)a} ]] && print -n m || print -n n; )zsh"
                  R"zsh([[ y = ${(~Lj.|.)a} ]] && print -n m || print -n n; a=(x y); )zsh"
                  R"zsh([[ XabY = ${(U~j.*.)a} ]] && print -n m || print -n n; [[ )zsh"
                  R"zsh(XabY = ${(~Uj.*.)a} ]] && print -n m || print -n n; [[ 'X*Y' )zsh"
                  R"zsh(= ${(U~j.*.)a} ]] && print m || print n)zsh");
  EXPECT_EQ(r.out, "mmmmm\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2CondHashQNeedsUnquotedList) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a; setopt extendedglob; [[ -n \(#q.\) ]] && print -n y )zsh"
                  R"zsh(|| print -n n; [[ -n x\(#q.\) ]] && print -n y || print -n n; )zsh"
                  R"zsh([[ -n "(#q.)" ]] && print -n y || print -n n; [[ a = *(#q.) )zsh"
                  R"zsh(]] && print -n y || print -n n; [[ -n *(\#q.) ]] && print y )zsh"
                  R"zsh(|| print n)zsh"));
  EXPECT_EQ(r.out, "yyyyy\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2NoUnsetFilterAndOffsets) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt nounset; (print A${x:#a}); (print B${x:1}); (print )zsh"
                  R"zsh(C${x:1:2}); (print D${x: -1}); x=; print E${x:1} ${x:#a})zsh");
  EXPECT_EQ(r.out, "E\n");
  EXPECT_EQ(r.err, "jfsh:1: x: parameter not set\n"
                  "jfsh:1: x: parameter not set\n"
                  "jfsh:1: x: parameter not set\n"
                  "jfsh:1: x: parameter not set\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2IndirectNameTakesFlags) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(pq qr rs); n=a; print -r -- 1 "[${${(PU)n}[2]}]" )zsh"
                  R"zsh("[${${(PL)n}[2]}]" "[${${(PC)n}[2]}]" "[${${(Pq)n}[2]}]"; )zsh"
                  R"zsh((print -r -- 2 "[${${(Pl:4:)n}[2]}]"); n2='a[2]'; print -r -- )zsh"
                  R"zsh(3 "[${${(P)n2}[1]}]" "[${${(P)nosuch}[1]}]"; v=(a s); (print )zsh"
                  R"zsh(-r -- 4 ${${(P)v}[2]}); setopt nounset; (print -r -- 5 )zsh"
                  R"zsh(${${(P)n}[5]}x))zsh");
  EXPECT_EQ(r.out, "1 [] [qr] [] [qr]\n"
                  "3 [q] []\n");
  EXPECT_EQ(r.err, "jfsh:1: bad substitution\n"
                  "jfsh:1: parameter name reference used with array\n"
                  "jfsh:1: : parameter not set\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round2QuotedCloseBracketInQualifier) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab c; print -r -- 1 *(e['[[ $REPLY = a* ]]']); print -r )zsh"
                  R"zsh(-- 2 *(e[[[ \$REPLY = a\* \]\]]); print -r -- 3 )zsh"
                  R"zsh(*(oe['REPLY=${REPLY/]/}']); (print -r -- 4 *(u['root]'])); )zsh"
                  R"zsh((print -r -- 5 *(e{'[[ $REPLY = a* ]] || x=a}b'})))zsh"));
  EXPECT_EQ(r.out, "1 ab\n"
                  "2 ab\n"
                  "3 ab c\n");
  EXPECT_EQ(r.err, "jfsh:1: unknown username 'root]'\n"
                  "jfsh:1: unknown file attribute: b\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round2KshZeroWordSearch) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt kshzerosubscript; s='a b c'; a=(p q r); print -r -- 1 )zsh"
                  R"zsh("[${s[(wr)z]}]" "[${s[(wR)z]}]" "[${s[(wi)z]}]" )zsh"
                  R"zsh("[${s[(wI)z]}]" "[${a[(r)z]}]" "[${a[(R)z]}]"; print -r -- 2 )zsh"
                  R"zsh("[${s[(wr)z,2]}]"; unsetopt kshzerosubscript; print -r -- 3 )zsh"
                  R"zsh("[${s[(wr)z]}]" "[${s[(wi)z]}]" "[${s[(wI)z]}]" )zsh"
                  R"zsh("[${s[(i)z]}]"; :)zsh");
  EXPECT_EQ(r.out, "1 [a] [a] [0] [0] [] [p]\n"
                  "2 [a ]\n"
                  "3 [] [0] [0] [6]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2PathsPastPathMax) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(/bin/sh -c 'x=$(printf "d%.0s" $(seq 200)); for i in 1 2 3 4 )zsh"
                  R"zsh(5 6 7; do mkdir $x$i; cd $x$i; done; : > target'; setopt )zsh"
                  R"zsh(extendedglob; a=(**/target); b=(**/target(.)); )zsh"
                  R"zsh(c=((*/)#target); print ${#a} ${#a[1]} ${#b} ${#c}; rm -rf d*)zsh"));
  EXPECT_EQ(r.out, "1 1420 1 1\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2TildeJoinInDoubleQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y); [[ y = "${(~j.|.)a}" ]] && print -n m || print -n n; )zsh"
                  R"zsh(a=('*' y); [[ zz = "${(~j.|.)a}" ]] && print -n m || print -n )zsh"
                  R"zsh(n; [[ '*' = "${(~j.|.)a}" ]] && print -n m || print -n n; )zsh"
                  R"zsh(x='a|b'; [[ b = "${(~j.|.)${(s.|.)x}}" ]] && print -n m || )zsh"
                  R"zsh(print -n n; case y in ("${(~j.|.)a}") print m;; (*) print n;; )zsh"
                  R"zsh(esac)zsh");
  EXPECT_EQ(r.out, "mnmmm\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2QuotedStarIsNoQualifier) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a; chmod +x a; print -r -- *(*); (print -r -- *(\*)); )zsh"
                  R"zsh((print -r -- *("*")))zsh"));
  EXPECT_EQ(r.out, "a\n");
  EXPECT_EQ(r.err, "jfsh:1: unknown file attribute: *\n"
                  "jfsh:1: unknown file attribute: *\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round2RecursiveDirsFromTop) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(mkdir -p a/b; touch a/b/x.c a/y.c z.c; print -r -- **/; print )zsh"
                  R"zsh(-r -- ***/; print -r -- **/b/)zsh"));
  EXPECT_EQ(r.out, "a/ a/b/\n"
                  "a/ a/b/\n"
                  "a/b/\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round2HashElementSubscripted) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(typeset -A h; h=(one buckle two show); a=(abc def); print -r )zsh"
                  R"zsh(-- "[${h[two][2,3]}]" "[${h[two][2]}]" "[${h[two][-1]}]" )zsh"
                  R"zsh("[${a[2][2,3]}]"; n='h[two]'; print -r -- ${${(P)n}[2,3]})zsh");
  EXPECT_EQ(r.out, "[ho] [h] [w] [ef]\n"
                  "ho\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round3CondVTextAfterSubscript) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(typeset -A assoc=(key val); a=(x y); s=abc; integer i=5; for )zsh"
                  R"zsh(v in "assoc[key][1]" "assoc[key][9]" "a[1][1]" "s[1][1]" )zsh"
                  R"zsh("assoc[key]" "a[1]" "a[3]" "a[-1]" "s[1]" "i[1]" "PWD[1]" )zsh"
                  R"zsh("assoc[nokey]" "nosuch[1]" "assoc[key]x"; do [[ -v $v ]]; )zsh"
                  R"zsh(print -n "$? "; done; print; (false; [[ -v a[1 ]] || print )zsh"
                  R"zsh(here); (false; [[ -v a[] ]]; print not reached); print rc $?)zsh");
  EXPECT_EQ(r.out, "1 1 1 1 0 0 1 0 1 1 1 1 1 1 \n"
                  "rc 0\n");
  EXPECT_EQ(r.err, "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round3IndirectOfNestedThenSubscript) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=a; a=(1 2); print -r -- 1 ${(P)${x}[2]}; n=a; a=(x y z); )zsh"
                  R"zsh(print -r -- 2 ${(P)${n}[2]} "${(P)${n}[@]}" ${(P)${n}[2,3]} )zsh"
                  R"zsh(${#${(P)${n}}} ${(PU)${n}[2]}; ary=(one two); typeset -A )zsh"
                  R"zsh(h=(key ary); print -r -- 3 ${(P)${h[key]}[2]} )zsh"
                  R"zsh(${(P)${:-h[key]}[2]}; s=hello; m=s; print -r -- 4 )zsh"
                  R"zsh(${(P)${m}[2]} ${(P)${m}[2,3]} ${(P)${:-a[2]}[1]}; typeset -A )zsh"
                  R"zsh(g=(k1 v1); m=g; print -r -- 5 "[${(P)${m}[k1]}]" )zsh"
                  R"zsh("[${(P)${m}[1]}]" "[${(P)${m}[(i)v*]}]\")zsh");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: unmatched \"\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round3WordSearchGivesOffsets) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s="a b c b"; print ${s[(wi)c]} ${s[(wi)b]} ${s[(wI)b]} )zsh"
                  R"zsh(${s[(wi)z]}; s="aa bb cc"; print ${s[(wi)cc]} ${s[(wI)b*]}; )zsh"
                  R"zsh(s="é  bb"; print ${s[(wi)bb]}; s="  a  b"; print ${s[(wi)a]} )zsh"
                  R"zsh(${s[(wi)b]}; s="a:b:c"; print ${s[(ws.:.i)c]} )zsh"
                  R"zsh(${s[(ws.:.I)b]}; s="a::b"; print ${s[(ws.:.i)b]} )zsh"
                  R"zsh(${s[(ws.:.i)]}; s=":a:b:"; print ${s[(ws.:.i)b]} )zsh"
                  R"zsh(${s[(ws.:.i)a]}; s="x b b"; print ${s[(wn.2.i)b]} )zsh"
                  R"zsh(${s[(wb.3.i)b]}; setopt ksharrays; print ${s[(wi)b]})zsh");
  EXPECT_EQ(r.out, "5 3 7 0\n"
                  "7 4\n"
                  "4\n"
                  "3 6\n"
                  "5 3\n"
                  "0 4\n"
                  "0 4\n"
                  "5 5\n"
                  "2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round3IndirectNameIsData) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y z); n='nosuch:-$(print X >&2)'; (print -r -- 1 )zsh"
                  R"zsh(${${(P)n}[1]}); n='nosuch:-"w"'; (print -r -- 2 )zsh"
                  R"zsh(${${(P)n}[1]}); n='a}x'; (print -r -- 3 ${${(P)n}[1]}end); )zsh"
                  R"zsh(n='a[1]}x'; (print -r -- 4 ${${(P)n}[2]}end); n='a/*/Q'; )zsh"
                  R"zsh((print -r -- 5 ${${(P)n}[1]}); n='a[2'; (print -r -- 6 )zsh"
                  R"zsh(${${(P)n}[1]}); n=a; (print -r -- 7 ${${(P)n}[2]:=q}); (print )zsh"
                  R"zsh(-r -- 8 ${${(P)n}[9]:=q}); (print -r -- 9 ${${(P)n}[9]::=q}); )zsh"
                  R"zsh(i=2; n='a[i]'; print -r -- 10 ${${(P)n}[1]}; n='a[ ]'; (print )zsh"
                  R"zsh(-r -- 11 "<${${(P)n}[1]}>"); n='a[]'; (print -r -- 12 )zsh"
                  R"zsh(${${(P)n}[1]}))zsh");
  EXPECT_EQ(r.out, "3 x y zend\n"
                  "4 xend\n"
                  "5 Q[1] Q[1] Q[1]\n"
                  "7 y\n"
                  "10 y\n"
                  "11 <>\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: $(print X >&2)[1]\n"
                  "jfsh:1: no matches found: \"w\"[1]\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: not an identifier: \n"
                  "jfsh:1: not an identifier: \n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round3EmptySubscripts) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y); i=; s=abc; (print -r -- 1 ${a[$i]}); (print -r -- 2 )zsh"
                  R"zsh(${s[$i]}); (print -r -- 3 ${a[$i,2]}); (print -r -- 4 ${a[ )zsh"
                  R"zsh(]}); (print -r -- 5 ${a[]}); (print -r -- 6 $a[]); (print -r )zsh"
                  R"zsh(-- 7 "$a[]"); typeset -A h=(k v); print -r -- 8 "<${h[$i]}>"; )zsh"
                  R"zsh((print -r -- 9 ${h[]}))zsh");
  EXPECT_EQ(r.out, "8 <>\n"
                  "9\n");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round3QuotedBracketInModeSpec) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a; chmod 644 a; (print -r -- 1 *(f[644\]])); (print -r )zsh"
                  R"zsh(-- 2 *(f[644"]"])); (print -r -- 3 *(f[644']'])); (print -r )zsh"
                  R"zsh(-- 4 *(f[u+r\],g+r])); print -r -- 5 *(f:644':':))zsh"));
  EXPECT_EQ(r.out, "5 a\n");
  EXPECT_EQ(r.err, "jfsh:1: invalid mode specification\n"
                  "jfsh:1: invalid mode specification\n"
                  "jfsh:1: invalid mode specification\n"
                  "jfsh:1: invalid mode specification\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round3QualifierCodeLineNumbers) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch a
print -r -- *(e:'print $LINENO':)
f() {
  print -r -- )zsh"
                  R"zsh(*(oe:'print $LINENO >&2':)
}
f
(print -r -- *(+nosuch)))zsh"));
  EXPECT_EQ(r.out, "2\n"
                  "a\n"
                  "a\n");
  EXPECT_EQ(r.err, "1\n"
                  "jfsh:7: command not found: nosuch\n"
                  "jfsh:7: no matches found: *(+nosuch)\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round3ApproxClosureStartErrors) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt extendedglob; mkdir -p sub; touch Abc sub/abc sub/xbc; )zsh"
                  R"zsh(print -r -- (#a1)**/xbc(N); print -r -- (#a1)***/xbc(N))zsh"));
  EXPECT_EQ(r.out, "Abc sub/abc sub/xbc\n"
                  "Abc sub/abc sub/xbc\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round4CondVBaseFirst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=abc; e=; integer n=5; float f=5; set -- p q; for v in 'u[' )zsh"
                  R"zsh('u[]' 'u[1' 'u[x' '1[' '1[]' '1[1' '3[' 's[@]' 's[*]' )zsh"
                  R"zsh('s[1,-1]' 's[0,-1]' 's[1,3]' 's[1]' 's[2,-1]' 'e[@]' 'n[@]' )zsh"
                  R"zsh('f[@]' 'n[1]' 's[@][1]' 's[1,-2]'; do [[ -v $v ]]; print -n )zsh"
                  R"zsh("$? "; done; print; (false; [[ -v e[] ]]; print not reached); )zsh"
                  R"zsh((test -v 's['; print not reached); print rc $?)zsh");
  EXPECT_EQ(r.out, "1 1 1 1 1 1 1 1 0 0 0 0 1 1 1 0 0 0 1 1 1 \n"
                  "rc 0\n");
  EXPECT_EQ(r.err, "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round4WordSearchEmptyAndIfsFields) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=; print ${s[(wi)x]} ${s[(wI)x]}; s=" "; print ${s[(wi)x]} )zsh"
                  R"zsh(${s[(wI)x]}; IFS=:; s="ab::cd"; print ${s[(wi)cd]} )zsh"
                  R"zsh(${s[(wI)cd]} ${s[(wi)ab]}; IFS=": "; s="ab :: cd"; print )zsh"
                  R"zsh(${s[(wi)cd]}; IFS=:; s="::ab::cd:"; print ${s[(wi)cd]} )zsh"
                  R"zsh(${s[(wI)cd]} ${s[(wi)ab]}; s=; print ${s[(ws.:.i)x]} )zsh"
                  R"zsh(${s[(ws.:.I)x]})zsh");
  EXPECT_EQ(r.out, "1 0\n"
                  "1 0\n"
                  "0 0 1\n"
                  "0\n"
                  "0 0 0\n"
                  "0 0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round4IndirectNameBracesAndQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=str; a=(x y z); typeset -A h=('"k"' v k w "'k'" q 'a\b' r )zsh"
                  R"zsh('a]b' t); n='s/t}'; (print -r -- 1 ${${(P)n}[2]}x); )zsh"
                  R"zsh(n='u:-q}'; (print -r -- 2 ${${(P)n}[2]}x); n='s/t/Q}'; (print )zsh"
                  R"zsh(-r -- 3 ${${(P)n}[2]}x); n='s/[(r)*]}[2]'; (print -r -- 4 )zsh"
                  R"zsh(${${(P)n}[2]:u}); n='s:u}'; (print -r -- 5 ${${(P)n}[2]}); )zsh"
                  R"zsh(n='a/[?"'; (print -r -- 6 ${${(P)n}[-1]}); n='a/["x]'; (print )zsh"
                  R"zsh(-r -- 7 ${${(P)n}[-1]}); n='h["k"]'; print -r -- 8 )zsh"
                  R"zsh(${${(P)n}[1]}; n="h['k']"; print -r -- 9 ${${(P)n}[1]}; )zsh"
                  R"zsh(n='h[a\b]'; print -r -- 10 ${${(P)n}[1]}; n='h[a\]b]'; print )zsh"
                  R"zsh(-r -- 11 ${${(P)n}[1]}; n='a}x'; print -r -- 13 )zsh"
                  R"zsh(${${(P)n}[1]}end)zsh");
  EXPECT_EQ(r.out, "1 strx\n"
                  "3 sQ}[2]rx\n"
                  "4 str\n"
                  "6 x y z\n"
                  "7 x y z\n"
                  "8 v\n"
                  "9 q\n"
                  "10 r\n"
                  "11 t\n"
                  "13 x y zend\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: q}[2]x\n"
                  "jfsh:1: unrecognized modifier\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round4IndirectNameNotAnIdentifier) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y z); typeset -A h=(k v); for n in 'é' '[k]' '[(r)*]' )zsh"
                  R"zsh($'a\xc3\xbf2[(r)*]' '[1]' 'é[1]x' '[k]x' '[2,3] ' 'ÿ}é'; do )zsh"
                  R"zsh((print -r -- "<${${(P)n}[1]}>"); done; n='[1]'; print -r -- )zsh"
                  R"zsh("<${${(P)n}[@]}>"; n=$'a\xff'; (print -r -- 1 ${${(P)n}[2]}); )zsh"
                  R"zsh(n=$'\xff'; (print -r -- 2 ${${(P)n}[1]:-D}); n='[['; (print )zsh"
                  R"zsh(-r -- 3 ${${(P)n}[1]}); n='[a'; (print -r -- 4 )zsh"
                  R"zsh(${${(P)n}[1]}); set -- p q; n='#}'; print -r -- 5 )zsh"
                  R"zsh(${${(P)n}[k]}x)zsh");
  EXPECT_EQ(r.out, "<>\n"
                  "<>\n"
                  "<>\n"
                  "<>\n"
                  "<>\n"
                  "<>\n"
                  "<>\n"
                  "5 2x\n");
  EXPECT_EQ(r.err, "jfsh:1: bad substitution\n"
                  "jfsh:1: bad substitution\n"
                  "jfsh:1: bad substitution\n"
                  "jfsh:1: bad substitution\n"
                  "jfsh:1: bad substitution\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round4TextAfterModifier) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=str; (print -r -- ${s:uq}); (print -r -- ${s:u:}); (print )zsh"
                  R"zsh(-r -- ${s:u::}); (print -r -- ${s:h2x}); a=(x y); (print -r )zsh"
                  R"zsh(-- ${a:ux}); print -r -- $s:uq)zsh");
  EXPECT_EQ(r.out, "STRq\n");
  EXPECT_EQ(r.err, "jfsh:1: unrecognized modifier\n"
                  "jfsh:1: unrecognized modifier\n"
                  "jfsh:1: unrecognized modifier `:'\n"
                  "jfsh:1: unrecognized modifier\n"
                  "jfsh:1: unrecognized modifier\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5IndirectIndexQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y z); s=str; typeset -A h=(k v '"k"' q); i=2; for n in )zsh"
                  R"zsh('a["1"]' 'a[1,"2"]' 'a["i"]' 's["2"]' 'a[(r)"y"]' 'a[(i)"y"]' )zsh"
                  R"zsh('h["k"]' 'a["1"][1]' 'h[k]["1"]'; do print -rn -- )zsh"
                  R"zsh("<${${(P)n}[1]}> "; done; print; n='a["k"]'; print -r -- )zsh"
                  R"zsh("<${${(P)n}[1][1]}>"; print end)zsh");
  EXPECT_EQ(r.out, "<x> <x> <y> <t> <> <4> <q> <x> <v> \n"
                  "<>\n"
                  "end\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5WordSearchPastLastWord) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s="ab cd ef"; print ${s[(wb:4:i)*]} ${s[(wb:9:i)zz]} )zsh"
                  R"zsh(${s[(wb:3:i)zz]} ${s[(wb:-1:i)zz]} ${s[(wb:0:i)zz]} )zsh"
                  R"zsh(${s[(wb:3:i)ef]}; s="ab  cd"; print ${s[(ws: :b:4:i)*]} )zsh"
                  R"zsh(${s[(ws: :b:3:i)*]}; s="a b"; print ${s[(ws..i)z]} )zsh"
                  R"zsh(${s[(ws::i)z]} ${s[(ws..i)a]} ${s[(ws..i)b]}; setopt )zsh"
                  R"zsh(ksharrays; s="ab cd"; print ${s[(wb:4:i)*]})zsh");
  EXPECT_EQ(r.out, "4 4 0 0 0 7\n"
                  "4 0\n"
                  "0 0 1 3\n"
                  "2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5CondVWholeValueBounds) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=abc; [[ -v s[1,-1] ]]; print -n "$? "; (setopt ksharrays; )zsh"
                  R"zsh([[ -v s[1,-1] ]]; print -n "$? "; [[ -v s[0,-1] ]]; print -n )zsh"
                  R"zsh("$? "); (emulate sh; test -v 's[1,-1]'; print -n "$? "); x=1; )zsh"
                  R"zsh([[ -v s[$x,-1] ]]; print "$? "; (false; [[ -v s[,-1] ]]; )zsh"
                  R"zsh(print not reached); print rc $?; (s=abc; [[ -v 's[ ,-1]' ]]; )zsh"
                  R"zsh(print not reached); (s=abc; [[ -v 's[1+,-1]' ]]; print not )zsh"
                  R"zsh(reached); (set --; [[ -v '@[]' ]]; print not reached); print )zsh"
                  R"zsh(rc $?)zsh");
  EXPECT_EQ(r.out, "0 1 0 1 0 \n"
                  "rc 1\n"
                  "rc 1\n");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: empty string\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: invalid subscript\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5MultibyteIfs) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(IFS=é; s=abécdéef; print ${s[(wi)cd]} ${s[(wI)ef]}; )zsh"
                  R"zsh(a=(${=s}); print -r -- ${#a} ${(j:,:)a}; IFS=": é"; s="a: é b )zsh"
                  R"zsh(é:c"; a=(${=s}); print -r -- ${#a} ${(j:,:)a}; IFS=é; set -- )zsh"
                  R"zsh(a b; print -r -- "$*"; IFS=$' \t\n'; s="a b  c"; a=(${=s}); )zsh"
                  R"zsh(print ${#a})zsh");
  EXPECT_EQ(r.out, "4 7\n"
                  "3 ab,cd,ef\n"
                  "5 a,,b,,c\n"
                  "a\xc3""\xa9""b\n"
                  "3\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5ColonPercentAndEmptySeparator) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=abc; print -r -- )zsh"
                  R"zsh("${s:%c}|${s:%%c}|${s:%}|${s:%:u}|${s[1]:%}|"; a=(x y); print )zsh"
                  R"zsh(-r -- "${a:%y}"; n='é[2]:%'; print -r -- "<${${(P)n}[1]}>"; )zsh"
                  R"zsh(s='ab cd'; print ${s[(ws..i)cd]} ${s[(ws::i)cd]} )zsh"
                  R"zsh(${s[(ws..i)c]} ${s[(ws..r)c]} ${s[(ws..I)d]}; s=; print )zsh"
                  R"zsh(${s[(ws..i)x]})zsh");
  EXPECT_EQ(r.out, "abc|abc|abc|abc|a|\n"
                  "x y\n"
                  "<>\n"
                  "0 0 4 c 5\n"
                  "0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round5IndirectBadIndexEndedByBrace) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y z); for n in 'a[a b]' 'a[ ]' 'a[1+]'; do (print -r -- )zsh"
                  R"zsh("<${${(P)n}[1]}>"; print after); done; n='a[a b]}'; (print -r )zsh"
                  R"zsh(-- "<${${(P)n}[@]}>"; print not reached); print rc $?)zsh");
  EXPECT_EQ(r.out, "<>\n"
                  "after\n"
                  "<>\n"
                  "after\n"
                  "<>\n"
                  "after\n"
                  "rc 1\n");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: operator expected at `b'\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: bad math expression: operator expected at `b'\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round6ColonPercentMatchesWhole) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=abc; a=(ab cb ab); print -r -- "[${s:%abc}] [${s:%*}] )zsh"
                  R"zsh([${s:%%a*}] [${s:%???}] [${s:%x}] [${s:%%}]"; print -r -- )zsh"
                  R"zsh("[${(M)s:%abc}] [${(N)s:%abc}] [${(M)s:#abc}] [${(N)s:#abc}] )zsh"
                  R"zsh([${(N)s:#x}] [${(B)s:#abc}] [${(E)s:#abc}]"; print -r -- )zsh"
                  R"zsh(${a:%ab} "|" ${(M)a:%ab} "|" ${(N)a:#ab} "|" ${(MN)a:#ab} "|" )zsh"
                  R"zsh(${(NR)a:#zz}; print -r -- "[${s:%${s}}]"; (print -r -- )zsh"
                  R"zsh("[${s:%[}]"); (print -r -- "[${s:%(}]"); (print -r -- )zsh"
                  R"zsh("[${s#(}]"); (print -r -- "[${s:#a(}]"); print -r -- )zsh"
                  R"zsh("[${s#(a)}]" "[${s#\(}]" "[${s#[(]}]"; (setopt nounset; unset )zsh"
                  R"zsh(s; print -r -- "[${s:%x}]"); print rc $?)zsh");
  EXPECT_EQ(r.out, "[] [] [] [] [abc] [abc]\n"
                  "[abc] [3] [abc] [3] [0] [1] [4]\n"
                  "cb | ab ab | 2 0 2 | ab 2  0 ab 2 | ab 0 cb 0 ab 0\n"
                  "[]\n"
                  "[bc] [abc] [abc]\n"
                  "rc 1\n");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: [\n"
                  "jfsh:1: bad pattern: (\n"
                  "jfsh:1: bad pattern: (\n"
                  "jfsh:1: bad pattern: a(\n"
                  "jfsh:1: s: parameter not set\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round6IfsWithoutMultibyte) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt nomultibyte; IFS=é; s=aébéc; a=($=s); print ${#a} )zsh"
                  R"zsh("${s[(w)2]}"; set -- a b; print -r -- "$*" | od -An -tx1 | )zsh"
                  R"zsh(tr -d ' \n'; print; )zsh"
                  R"zsh(setopt multibyte; a=($=s); print ${#a}; IFS=$'\351'; )zsh"
                  R"zsh(s=$'a\351b'; a=($=s); print ${#a}; IFS=$'x\351'; )zsh"
                  R"zsh(s=$'axb\351c'; a=($=s); print ${#a}; IFS='  '; s=' a  b '; )zsh"
                  R"zsh(a=($=s); print ${#a}; IFS=': :'; s='a : b'; a=($=s); print )zsh"
                  R"zsh(${#a})zsh");
  EXPECT_EQ(r.out, "1 a\xc3""\xa9""b\xc3""\xa9""c\n"
                  "61c3620a\n"
                  "3\n"
                  "1\n"
                  "2\n"
                  "5\n"
                  "2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round6ReadMultibyteIfs) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(IFS=é; print aébéc >f; read x y <f; print -r "<$x><$y>"; read )zsh"
                  R"zsh(-A a <f; print -r -- ${#a} "$a[@]"; IFS=éx; print aébxc >f; )zsh"
                  R"zsh(read -A a <f; print -r -- ${#a} "$a[@]"; IFS=é; print 'aé b' )zsh"
                  R"zsh(>f; read -e x y <f; print -r "<$x><$y>"; IFS='  '; print ' a  )zsh"
                  R"zsh(b ' > f; read -A a <f; print -r -- ${#a}; setopt nomultibyte; )zsh"
                  R"zsh(IFS=é; print aébéc >f; read x y <f; print -r "<$x><$y>" )zsh"));
  EXPECT_EQ(r.out, "<a><b\xc3""\xa9""c>\n"
                  "3 a b c\n"
                  "3 a b c\n"
                  "a\n"
                  " b\n"
                  "<a><b\xc3""\xa9""c>\n"
                  "5\n"
                  "<a\xc3""\xa9""b\xc3""\xa9""c><>\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round6SearchStartOutOfRange) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(for s in 'a b c' '' ' '; do for f in i I r R; do line="[$s] )zsh"
                  R"zsh($f:"; for n in -9 -4 -1 0 1 3 4 9; do eval )zsh"
                  R"zsh("line+=\"\${s[(wb:$n:$f)c]}|\""; done; print -r -- "$line"; )zsh"
                  R"zsh(done; done; IFS=é; s=aébéc; for f in i r; do line="[$s] $f:"; )zsh"
                  R"zsh(for n in -9 -1 1 3 4 9; do eval )zsh"
                  R"zsh("line+=\"\${s[(wb:$n:$f)c]}|\""; done; print -r -- "$line"; )zsh"
                  R"zsh(done; IFS=$' \t\n'; a=(a b c); s=abc; for f in i I r R; do )zsh"
                  R"zsh(line="arr $f:"; for n in -9 -4 -1 0 1 3 4 9; do eval )zsh"
                  R"zsh("line+=\"\${a[($f""b:$n:)c]}|\""; done; print -r -- "$line"; )zsh"
                  R"zsh(done; for f in i I r R; do line="chr $f:"; for n in -9 -4 -1 )zsh"
                  R"zsh(0 1 3 4 9; do eval "line+=\"\${s[($f""b:$n:)c]}|\""; done; )zsh"
                  R"zsh(print -r -- "$line"; done; setopt ksharrays; s='a b c'; print )zsh"
                  R"zsh(${a[(ib:3:)c]} ${s[(wb:3:i)c]} ${a[(ib:-9:)c]})zsh");
  EXPECT_EQ(r.out, "[a b c] i:0|0|5|5|5|5|4|4|\n"
                  "[a b c] I:0|0|5|0|0|5|0|0|\n"
                  "[a b c] r:||c|c|c|c| | |\n"
                  "[a b c] R:||c|||c|||\n"
                  "[] i:0|0|0|1|1|1|1|1|\n"
                  "[] I:0|0|0|0|0|0|0|0|\n"
                  "[] r:||||||||\n"
                  "[] R:||||||||\n"
                  "[ ] i:0|0|0|1|1|1|1|1|\n"
                  "[ ] I:0|0|0|0|0|0|0|0|\n"
                  "[ ] r:||| | | | | |\n"
                  "[ ] R:||||||||\n"
                  "[a\xc3""\xa9""b\xc3""\xa9""c] i:0|5|5|5|3|3|\n"
                  "[a\xc3""\xa9""b\xc3""\xa9""c] r:|c|c|c|b|b|\n"
                  "arr i:0|0|3|3|3|3|4|4|\n"
                  "arr I:0|0|3|0|0|3|0|0|\n"
                  "arr r:||c|c|c|c|||\n"
                  "arr R:||c|||c|||\n"
                  "chr i:4|4|3|3|3|3|4|4|\n"
                  "chr I:0|0|3|0|0|3|0|0|\n"
                  "chr r:||c|c|c|c|||\n"
                  "chr R:||c|||c|||\n"
                  "2 4 0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round6CondVSpecials) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(set -- a b; for v in '#[1]' '?[1]' '0[1]' '*[1]' '0[@]' )zsh"
                  R"zsh('#[@]' '!' '#' '-' '*' '@' '1[]'; do [[ -v $v ]]; print -n )zsh"
                  R"zsh("$v=$? "; done; print; for v in '*[]' '#[]' '0[]' '@[]' )zsh"
                  R"zsh('@[1+]' '#[1+]'; do (false; [[ -v $v ]]; print not reached); )zsh"
                  R"zsh(print -n "($?) "; done; print)zsh");
  EXPECT_EQ(r.out, "#[1]=1 ?[1]=1 0[1]=1 *[1]=0 0[@]=0 #[@]=0 !=0 #=0 *=0 @=1 "
                  "1[]=1 \n"
                  "(0) (0) (0) (1) (1) (1) \n");
  EXPECT_EQ(r.err, "jfsh:print:1: bad option: -=\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: invalid subscript\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n"
                  "jfsh:1: bad math expression: operand expected at end of "
                  "string\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round7IfsBlankDoubledInPlace) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(for ifs in ' : ' $' \t ' ' x  ' '   ' '    ' '  '; do )zsh"
                  R"zsh(IFS=$ifs; s=' a  b '; a=($=s); print -rn -- "${#a} "; done; )zsh"
                  R"zsh(print; IFS=$'\n:\n'; s=$'\na\n\nb\n'; a=($=s); print ${#a}; )zsh"
                  R"zsh(IFS='  '; s='a  b'; print ${(w)#s} ${(W)#s})zsh");
  EXPECT_EQ(r.out, "2 2 2 2 5 5 \n"
                  "2\n"
                  "3 3\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round7ReadBlankDoubledInPlace) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(for ifs in ' : ' '   ' '    '; do IFS=$ifs; print ' a  b ' > )zsh"
                  R"zsh(f; read -A a < f; print -rn -- "${#a} "; done; print)zsh"));
  EXPECT_EQ(r.out, "3 3 5 \n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round7IndexSearchBeforeFirstAssigns) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(x y x z x); a[(b:-6:i)x]=Q; print -r -- $a; a=(x y x z x); )zsh"
                  R"zsh(a[(b:-10:i)x]=Q; print -r -- $a; a=(x y x z x); )zsh"
                  R"zsh(a[(b:-5:i)x]=Q; print -r -- $a; a=(x y x z x); a[(b:9:i)x]=Q; )zsh"
                  R"zsh(print -r -- $a; a=(x y x z x); a[(b:-6:i)x]+=Q; print -r -- )zsh"
                  R"zsh($a; a=(x y x z x); a[(Ib:-9:)x]=Q; print -r -- $a)zsh");
  EXPECT_EQ(r.out, "Q x y x z x\n"
                  "Q x y x z x\n"
                  "Q y x z x\n"
                  "x y x z x Q\n"
                  "0Q x y x z x\n"
                  "Q x y x z x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round7MatchAndRestPieces) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=abc; a=(ab abc '' b); print -r -- "[${(MR)s:#ab}] )zsh"
                  R"zsh([${(MR)s:#abc}] [${(RM)s:%a*}]"; print -r -- ${(MR)a:%%ab})zsh");
  EXPECT_EQ(r.out, "[ abc] [abc ] [abc ]\n"
                  "ab   abc    b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round7UnbracedWordModifiers) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s="ab cd"; print -r -- "[$s:ws/a/A/]" "[$s:gs/b/B/]" )zsh"
                  R"zsh("[$s:s/a/b/:g&]" "[$s:&]" "[$s:x]" "[$s:z]"; t=/a/b/c; print )zsh"
                  R"zsh(-r -- "[$t:h2]" )zsh");
  EXPECT_EQ(r.out, "[Ab cd] [aB cd] [bb cd] [bb cd] [ab cd:x] [ab cd:z]\n"
                  "[/a/b2]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round8ReadMultibyteSeparatorAfterBlank) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(IFS='é '; print -r -- 'a é b c é ' | { read -A x; print -rl )zsh"
                  R"zsh(-- ${(@qq)x}; }; print -r 'a é b' | { read x y; print -r )zsh"
                  R"zsh("<$x><$y>"; }; print -r 'é a' | { read x y; print -r )zsh"
                  R"zsh("<$x><$y>"; }; print -r ' é a' | { read -A x; print -r -- )zsh"
                  R"zsh(${#x}; })zsh");
  EXPECT_EQ(r.out, "'a'\n"
                  "''\n"
                  "'b'\n"
                  "'c'\n"
                  "''\n"
                  "''\n"
                  "<a><\xc3""\xa9"" b>\n"
                  "<><a>\n"
                  "2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round8ArrayForScalarElement) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=''; (a[(r)q]=(P Q)); a=xyz; (a[(R)q]=(P Q)); (a[(k)k1]+=(P )zsh"
                  R"zsh(Q)); a=x; (a[1]=(P Q)); a=(x); (a[(R)q]=(P Q)); unset a; )zsh"
                  R"zsh(a[(r)q]=(P Q); print -r -- "[$a]" )zsh");
  EXPECT_EQ(r.out, "[P Q]\n");
  EXPECT_EQ(r.err, "jfsh:1: a: attempt to assign array value to non-array\n"
                  "jfsh:1: a: attempt to assign array value to non-array\n"
                  "jfsh:1: a: attempt to assign array value to non-array\n"
                  "jfsh:1: a: attempt to assign array value to non-array\n"
                  "jfsh:1: a: assignment to invalid subscript range\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round8NestedSplitInDoubleQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s=" a b "; a=("${(@)${=s}}"); print -n "$#a "; a=("${=s}"); )zsh"
                  R"zsh(print -n "$#a "; a=("${(@)=s}"); print -n "$#a "; s="   "; )zsh"
                  R"zsh(a=("${(@)${=s}}"); print -n "$#a "; s="a  b"; a=("${(@)${(s: )zsh"
                  R"zsh(:)s}}"); print -n "$#a "; IFS=:; s="a::b:"; )zsh"
                  R"zsh(a=("${(@)${=s}}"); print -n "$#a "; a=("${(@)${(s.:.)s}}"); )zsh"
                  R"zsh(print -n "$#a "; s=":a:"; a=("${(@)${=s}}"); print "$#a"; )zsh"
                  R"zsh(s=''; a=("${(@)${=s}}"); print -n "$#a "; IFS=; )zsh"
                  R"zsh(a=("${(@)${=s}}"); print -n "$#a "; unset IFS; s=$'  a  b  '; )zsh"
                  R"zsh(a=("${(@)${=s}}"); print "$#a"; IFS=$' \t\n'; s=" a "; )zsh"
                  R"zsh(a=("x${(@)${=s}}y"); print -r -- $#a "${a[@]}" )zsh");
  EXPECT_EQ(r.out, "2 4 4 0 2 4 2 3\n"
                  "1 1 4\n"
                  "1 xay\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round8WordSearchOffsets) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(s="alpha beta  gamma eta"; print ${s[(wi)eta]} ${s[(wI)a*]} )zsh"
                  R"zsh(${s[(wi)gamma]}; IFS=:; s="a::b:cc"; print ${s[(wi)cc]} )zsh"
                  R"zsh(${s[(wi)b]}; s="é:x"; print ${s[(wi)x]})zsh");
  EXPECT_EQ(r.out, "19 1 13\n"
                  "0 6\n"
                  "3\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round9NestedSplitKeepsTopLevelWords) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(f() { print -r -- $# "${(@qq)@}"; }; P=':a::b:'; )zsh"
                  R"zsh(a=("${(@)${(@s.:.)P}}"); print $#a; x=$'\na\n\nb\n'; f )zsh"
                  R"zsh("${(@)${(@f)x}}"; x=' a  b '; f "${(@)${(@)=x}}"; x=' a  b c )zsh"
                  R"zsh('; print -r -- "${(j.,.)${(@s. .)x}}" "${#${(@s. .)x}}"; )zsh"
                  R"zsh(x=':b:c'; print -r -- "<${${(@s.:.)x}[1]}>"; f )zsh"
                  R"zsh("${${(@s.:.)P}}"; x='::'; f "${(@)${(@s.:.)x}}"; x=':a::b:'; )zsh"
                  R"zsh(f "${(@)${(@s.b.)${(@s.:.)x}}}"; x=' a b '; f )zsh"
                  R"zsh("${(@)${(@e)=x}}"; x=' a  b '; f "${(@)${(q)=x}}"; f )zsh"
                  R"zsh("${(@)${(l:2::x:)=x}}"; f "${(@)${(o)=x}}"; x=':a::b:'; f )zsh"
                  R"zsh("${(@)${(@s.:.qq)x}}"; f "${(@)${(s.:.l:1::p:)x}}"; f )zsh"
                  R"zsh("${(@)${(s.:.qq)x}}"; f "${(s.:.qq)x}"; f )zsh"
                  R"zsh("${(s.:.l:1::p:)x}"; IFS=:; f "${(@)${=x}}"; x=' :a: :b: '; )zsh"
                  R"zsh(IFS=': '; f "${(@)${=x}}" )zsh");
  EXPECT_EQ(r.out, "5\n"
                  "5 '' 'a' '' 'b' ''\n"
                  "4 '' 'a' 'b' ''\n"
                  ",a,,b,c, 6\n"
                  "<>\n"
                  "1 ' a  b '\n"
                  "3 '' '' ''\n"
                  "6 '' 'a' '' '' '' ''\n"
                  "4 '' 'a' 'b' ''\n"
                  "4 ''\\'''\\''' 'a' 'b' ''\\'''\\'''\n"
                  "4 'xx' 'xa' 'xb' 'xx'\n"
                  "2 'a' 'b'\n"
                  "5 ''\\'''\\''' ''\\''a'\\''' ''\\'''\\''' ''\\''b'\\''' ''\\'''\\'''\n"
                  "5 'p' 'a' 'p' 'b' 'p'\n"
                  "5 ''\\'''\\''' ''\\''a'\\''' ''\\'''\\''' ''\\''b'\\''' ''\\'''\\'''\n"
                  "5 ''\\'''\\''' ''\\''a'\\''' ''\\'''\\''' ''\\''b'\\''' ''\\'''\\'''\n"
                  "5 'p' 'a' 'p' 'b' 'p'\n"
                  "5 '' 'a' '' 'b' ''\n"
                  "5 '' 'a' '' 'b' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round10EmptyBeforeReeval) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(f() { print -r -- $# "${(@qq)@}"; }; e=; x='a:$e:b'; )zsh"
                  R"zsh(a=("${(s.:.e)x}"); print -r -- ${#a} "${(@qq)a}"; )zsh"
                  R"zsh(x='a:$e:b:'; a=("${(s.:.e)x}"); print -r -- ${#a} )zsh"
                  R"zsh("${(@qq)a}"; x='a:${e}:b'; a=("${(@)${(s.:.e)x}}"); print )zsh"
                  R"zsh($#a; print -r -- "${${(s.:.e)x}}"; x=' a b '; f )zsh"
                  R"zsh("${(@)${(@e)=x}}" )zsh");
  EXPECT_EQ(r.out, "3 'a' '' 'b'\n"
                  "4 'a' '' 'b' ''\n"
                  "3\n"
                  "a  b\n"
                  "4 '' 'a' 'b' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round10NestedArrayEmptyElements) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(f() { print -r -- $# "${(@qq)@}"; }; a=('' a b ''); f )zsh"
                  R"zsh("${(@)${(s. .)${(@)a}}}"; f "${(@)${(s.:.)${(@)a}}}"; a=(a '' )zsh"
                  R"zsh(b); f "${(@)${(s. .)${(@)a}}}"; f "${(s. .)${(@)a}}"; f )zsh"
                  R"zsh("${(s. .)a}"; f "${(@)${(s. .)a}}"; a=(' a' 'b '); f )zsh"
                  R"zsh("${(@)${(s. .)${(@)a}}}"; x=' a b '; f "${(@)${(s. )zsh"
                  R"zsh(.)${(@)x}}}"; (unset IFS; f "${(@)${(s. .)${=x}}}"); IFS=:; )zsh"
                  R"zsh(a=('' a b ''); f "${(@)${(s.:.)${(@)a}}}" )zsh");
  EXPECT_EQ(r.out, "4 '' 'a' 'b' ''\n"
                  "1 ' a b '\n"
                  "3 'a' '' 'b'\n"
                  "3 'a' '' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "4 '' 'a' 'b' ''\n"
                  "4 '' 'a' 'b' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round11EmptyElementsReordered) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=('' a b ''); p )zsh"
                  R"zsh("${(@)${(s. .u)${(@)a}}}"; a=('' ''); p "${(@)${(s. )zsh"
                  R"zsh(.o)${(@)a}}}"; p "${(@)${(s. .n)${(@)a}}}"; p "${(@)${(s. )zsh"
                  R"zsh(.i)${(@)a}}}"; p "${(@)${(s. .O)${(@)a}}}"; p "${(@)${(s. )zsh"
                  R"zsh(.Oa)${(@)a}}}"; p "${(j.,.)${(s. .o)${(@)a}}}"; IFS=:; p )zsh"
                  R"zsh("${(j.,.)${(u)${(s. .o)${(ul:1:)a}}/a/}}" )zsh");
  EXPECT_EQ(r.out, "3 '' 'a' 'b'\n"
                  "2 '' ''\n"
                  "2 '' ''\n"
                  "2 '' ''\n"
                  "2 '' ''\n"
                  "2 '' ''\n"
                  "1 ','\n"
                  "1 ':'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round11EmptyElementsRewritten) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(a '' b); p )zsh"
                  R"zsh("${(@)${(s. .e)${(@)a}}}"; p "${(@)${(s. .V)${(@)a}}}"; p )zsh"
                  R"zsh("${(@)${(s. .Q)${(@)a}}}"; p "${(@)${(s. .%)${(@)a}}}"; p )zsh"
                  R"zsh("${(s. .e)${(@)a}}"; a=(a '' '' b); p "${(s. .Q)${(@)a}}"; )zsh"
                  R"zsh(a=(a '' b); p "${${(s. .qqq)${(s. .e)${(@)a%:}}}}" )zsh");
  EXPECT_EQ(r.out, "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "1 '\"a\" \"b\"'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round11EmptyElementsJoined) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=('' a b ''); p )zsh"
                  R"zsh("${(@)${(s. .j. .)${(@)a}}}"; p )zsh"
                  R"zsh("${(@)${(s.:.j.::.)${(@)a}}}"; a=('' ''); p )zsh"
                  R"zsh("${(@)${(s.:.j.:.)${(@)a}}}"; p "${(@)${(s.:.j.::.)${(@)a}}}" )zsh");
  EXPECT_EQ(r.out, "4 '' 'a' 'b' ''\n"
                  "4 '' 'a' 'b' ''\n"
                  "2 '' ''\n"
                  "2 '' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round11ArraySplitByIfsJoinsFirst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(' a ' 'b:c'); p )zsh"
                  R"zsh("${(@)=a}"; p "${(@)${(@)=a}}"; p "${(@)${(s. .)${(@)=a}}}"; )zsh"
                  R"zsh(a=(' a b ' 'c  d'); p "${(@)=a}"; a=('' ''); p "${(@)=a}"; )zsh"
                  R"zsh(IFS=:; a=('a:b' 'c'); p "${(@)=a}"; a=('a:b' 'c'); p )zsh"
                  R"zsh("${(@s.:.)a}" )zsh");
  EXPECT_EQ(r.out, "3 '' 'a' 'b:c'\n"
                  "3 '' 'a' 'b:c'\n"
                  "3 '' 'a' 'b:c'\n"
                  "5 '' 'a' 'b' 'c' 'd'\n"
                  "2 '' ''\n"
                  "3 'a' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round11QuotedSortedInDoubleQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(c b a); p "${(o)a}"; )zsh"
                  R"zsh(p "${(@o)a}"; p "${${(Oa)a}}"; p "${(o)${(@)a}}"; a=(c c a); )zsh"
                  R"zsh(p "${(u)a}"; p "${(@u)a}"; x="c b a"; p "${(os. .)x}"; a=(); )zsh"
                  R"zsh(p "${(q)a}"; p "${(@q)a}"; print -r -- X${(q)a}X )zsh"
                  R"zsh(X${(q)${=a}}X; b=(${(q)^a}); print ${#b}; x=; print -r -- )zsh"
                  R"zsh(X${(qs.:.)x}X X${(q)${=x}}X)zsh");
  EXPECT_EQ(r.out, "1 'c b a'\n"
                  "3 'a' 'b' 'c'\n"
                  "1 'c b a'\n"
                  "1 'c b a'\n"
                  "1 'c c a'\n"
                  "2 'c' 'a'\n"
                  "3 'a' 'b' 'c'\n"
                  "1 ''\\'''\\'''\n"
                  "0\n"
                  "X''X X''X\n"
                  "0\n"
                  "X''X X''X\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12QuotedEmptyArrayKeptApart) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; f() { set -- "${(q)@}"; )zsh"
                  R"zsh(print $#; }; f; f() { eval "print -r -- \$# ${(q)@}"; }; f; )zsh"
                  R"zsh(a=(); p "${(q)a[@]}"; p "${(qq)a[@]}"; p "${(qo)a[@]}"; p )zsh"
                  R"zsh("${(q)a[@]/x/y}"; a=(x); p "${(q)a[@]:#x}"; p ${(q)a[@]:#x}; )zsh"
                  R"zsh(f() { p "${(q)argv[@]}"; }; f; a=(); p ${(q)a[@]} ${(q)a}; )zsh"
                  R"zsh((setopt kshARRAYS; p "${(q)a[@]}" "${(q)a}"); typeset -A h; p )zsh"
                  R"zsh("${(q)h[@]}" "${(qk)h}" "${(q)h}" )zsh");
  EXPECT_EQ(r.out, "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "2 ''\\'''\\''' ''\\'''\\'''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12DoubleQuotedArrayJoinedFirst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(a b c); p "${(q)a}"; )zsh"
                  R"zsh(a=('a b' c); p "${(qq)a}"; a=('' ''); p "${(q)a}"; set -- 'a )zsh"
                  R"zsh(b' c; p "${(q)*}" "${(q)argv}"; a=(a b c); p "x${(q)a}y" )zsh"
                  R"zsh("${(q)${(@)a}}"; a=(c b a b); p "${(qo)a}"; a=(' a ' '' )zsh"
                  R"zsh('b:c'); IFS=': '; p "${=${(Cqo)a}}"; a=(x y); p "${(D)a}" )zsh"
                  R"zsh("${(j.:.q)a}" )zsh");
  EXPECT_EQ(r.out, "1 'a\\ b\\ c'\n"
                  "1 ''\\''a b c'\\'''\n"
                  "1 '\\ '\n"
                  "2 'a\\ b\\ c' 'a\\ b\\ c'\n"
                  "2 'xa\\ b\\ cy' 'a\\ b\\ c'\n"
                  "1 'c\\ b\\ a\\ b'\n"
                  "5 '\\' 'A\\' '' 'B' 'C'\n"
                  "2 'x:y' 'x:y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12EmptyIfsKeepsElements) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(a b c); IFS=; p )zsh"
                  R"zsh(${=a}; p "${=a}"; p "${(@)=a}"; a=('a b' '' 'c d'); p )zsh"
                  R"zsh("${=a}"; p ${=a}; p "${(@)=a}"; a=(a b c); p "${(s.b.)a}" )zsh");
  EXPECT_EQ(r.out, "3 'a' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "1 'abc'\n"
                  "3 'a b' '' 'c d'\n"
                  "2 'a b' 'c d'\n"
                  "1 'a bc d'\n"
                  "2 'a' 'c'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12DirAbbrQuotesAndUnquoteBackslash) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(HOME=/tmp/hh; x='a*b [c]'; print -r -- "${(D)x}"; x=''; print )zsh"
                  R"zsh(-r -- "<${(D)x}>"; x='/tmp/hh/a b*'; print -r -- "${(D)x}"; )zsh"
                  R"zsh(x='/tmp/hh'; print -r -- "${(D)x}"; a=('a b' 'c*'); print -r )zsh"
                  R"zsh(-- ${(D)a}; y='a\'; print -r -- "${(Q)y}"; y='a\\'; print -r )zsh"
                  R"zsh(-- "${(Q)y}"; y='\'; print -r -- "<${(Q)y}>"; y="a'b\\"; )zsh"
                  R"zsh(print -r -- "${(Q)y}" )zsh");
  EXPECT_EQ(r.out, "a\\*b\\ \\[c\\]\n"
                  "<>\n"
                  "~/a\\ b\\*\n"
                  "~\n"
                  "a\\ b c\\*\n"
                  "a\n"
                  "a\\\n"
                  "<>\n"
                  "a'b\\\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12SplitBeforeQuoting) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x=' a  b '; p ${(q)=x}; )zsh"
                  R"zsh(p ${(qq)=x}; p ${(D)=x}; p ${(q-)=x}; (setopt shwordsplit; p )zsh"
                  R"zsh(${(q)x}; p ${(D)x}); a=('a b' c); p ${(q)=a}; setopt )zsh"
                  R"zsh(shwordsplit rcexpandparam; b=(${(D)=${(s.:.V)x#:}/a/}); p )zsh"
                  R"zsh("${(@)b}" )zsh");
  EXPECT_EQ(r.out, "4 ''\\'''\\''' 'a' 'b' ''\\'''\\'''\n"
                  "4 ''\\'''\\''' ''\\''a'\\''' ''\\''b'\\''' ''\\'''\\'''\n"
                  "2 'a' 'b'\n"
                  "4 ''\\'''\\''' 'a' 'b' ''\\'''\\'''\n"
                  "4 ''\\'''\\''' 'a' 'b' ''\\'''\\'''\n"
                  "2 'a' 'b'\n"
                  "3 'a' 'b' 'c'\n"
                  "1 'b'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12QuoteAndUnquoteCountDown) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x='a b'; y="'a b'"; print -r -- "${(Qq)x}" ${(Qq)x} )zsh"
                  R"zsh("${(qqQ)x}" "${(Qqq)x}" "${(qQQ)y}" "${(QQq)y}" "${(qqQQ)y}" )zsh"
                  R"zsh("${(qqqQ)x}"; a=(a b); print -r -- "${${(oQq)a}}" "${(Qq)a}"; )zsh"
                  R"zsh(print -r -- "${(Qq-)x}" )zsh");
  EXPECT_EQ(r.out, "a b a b 'a b' 'a b' a b a b 'a b' \"a b\"\n"
                  "a b a b\n");
  EXPECT_EQ(r.err, "jfsh:1: error in flags near position 5 in '${(Qq-)x}\"'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round12SeparatorEmptyWordsUnderQuoting) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x=':b::c:'; IFS=:; p )zsh"
                  R"zsh(${(q)=x}; p ${(qq)=x}; p ${(qqq)=x}; p ${(q-)=x}; p )zsh"
                  R"zsh(${(q+)=x}; p ${(D)=x}; p ${(qe)=x}; p ${(qV)=x}; p )zsh"
                  R"zsh(${(qqe)=x}; p ${(De)=x}; p "${(q)=x}"; p "${(qe)=x}"; p )zsh"
                  R"zsh("${(qq)=x}"; p "${(e)=x}"; p "${(@e)=x}"; p ${(e)=x}; p )zsh"
                  R"zsh(${(Q)=x}; p ${=${(e)x}}; p ${(@)=${(Q)x}}; x='a: :b'; IFS=': )zsh"
                  R"zsh('; p ${(q)=x}; p ${(qe)=x}; x=' a :b'; p ${(q)=x}; x=':\$e:'; )zsh"
                  R"zsh(IFS=:; p ${(@)${(qe)=${x}}} )zsh");
  EXPECT_EQ(r.out, "5 '' 'b' '' 'c' ''\n"
                  "5 ''\\'''\\''' ''\\''b'\\''' ''\\'''\\''' ''\\''c'\\''' ''\\'''\\'''\n"
                  "5 '\"\"' '\"b\"' '\"\"' '\"c\"' '\"\"'\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "2 'b' 'c'\n"
                  "2 'b' 'c'\n"
                  "5 ''\\'''\\''' ''\\''b'\\''' ''\\'''\\''' ''\\''c'\\''' ''\\'''\\'''\n"
                  "2 'b' 'c'\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "4 '' 'b' 'c' ''\n"
                  "5 ''\\'''\\''' ''\\''b'\\''' ''\\'''\\''' ''\\''c'\\''' ''\\'''\\'''\n"
                  "4 '' 'b' 'c' ''\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "2 'b' 'c'\n"
                  "2 'b' 'c'\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "5 '' 'b' '' 'c' ''\n"
                  "3 'a' '' 'b'\n"
                  "2 'a' 'b'\n"
                  "3 ''\\'''\\''' 'a' 'b'\n"
                  "1 '\\$e'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round12EmptyIfsJoinsUnderAtFlag) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x=' a :: b '; IFS=; p )zsh"
                  R"zsh(${(@)=${(s.:.)x}}; p ${=${(s.:.)x}}; a=(a b c); set -- x y; p )zsh"
                  R"zsh(${(@)=a}; p ${=a}; p ${=a[@]}; p ${=@}; p ${(@)=a[@]}; p )zsh"
                  R"zsh(${(@)=a:#b}; p ${=a:#b}; (setopt shwordsplit; p ${a}; p )zsh"
                  R"zsh(${(@)a}; p $@) )zsh");
  EXPECT_EQ(r.out, "1 ' a  b '\n"
                  "2 ' a ' ' b '\n"
                  "1 'abc'\n"
                  "3 'a' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "2 'x' 'y'\n"
                  "1 'abc'\n"
                  "1 'ac'\n"
                  "2 'a' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "1 'abc'\n"
                  "2 'x' 'y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13ValueWordsSplitAtEveryIfsChar) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x='a b c'; p )zsh"
                  R"zsh(${=x:s/a/Q/}; p ${=x:gs/b/B/}; p ${=x:&}; (setopt )zsh"
                  R"zsh(shwordsplit; set -- ${x:gs/b/B/}; print $#; p ${x:s/a/Q/}); )zsh"
                  R"zsh(a=('a b' c); p ${(~j. .)=a}; p ${=${x:s/a/Q/}}; p ${=${(~j. )zsh"
                  R"zsh(.)a}}; p "${=x:s/a/Q/}"; p ${=x:-'a b' c}; setopt nonomatch; )zsh"
                  R"zsh(p ${~=x:s/a/\\*/} )zsh");
  EXPECT_EQ(r.out, "3 'Q' 'b' 'c'\n"
                  "3 'a' 'B' 'c'\n"
                  "3 'a' 'B' 'c'\n"
                  "3\n"
                  "3 'Q' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "3 'Q' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "3 'Q' 'b' 'c'\n"
                  "3 'a' 'b' 'c'\n"
                  "3 '\\*' 'b' 'c'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13SeparatorEmptyWordsKeepTheirPlace) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=': '; x=' a :: b '; )zsh"
                  R"zsh(p ${(D)=x}; p ${(q)=x}; p "${(@q)=x}"; p ${(qo)=x}; p )zsh"
                  R"zsh(${(Do)=x}; p ${(qa)=x}; p ${(qOa)=x}; p ${(qO)=x}; p )zsh"
                  R"zsh(${(qu)=x}; p ${(qou)=x}; x=':b::c:'; IFS=:; p ${(qo)=x}; p )zsh"
                  R"zsh(${(qu)=x}; p "${(@qo)=x}" )zsh");
  EXPECT_EQ(r.out, "3 'a' '' 'b'\n"
                  "5 ''\\'''\\''' 'a' '' 'b' ''\\'''\\'''\n"
                  "5 ''\\'''\\''' 'a' '' 'b' ''\\'''\\'''\n"
                  "5 ''\\'''\\''' ''\\'''\\''' 'a' 'b' ''\n"
                  "3 'a' 'b' ''\n"
                  "5 ''\\'''\\''' 'a' '' 'b' ''\\'''\\'''\n"
                  "5 ''\\'''\\''' 'b' '' 'a' ''\\'''\\'''\n"
                  "5 '' 'b' 'a' ''\\'''\\''' ''\\'''\\'''\n"
                  "4 ''\\'''\\''' 'a' '' 'b'\n"
                  "4 ''\\'''\\''' 'a' 'b' ''\n"
                  "5 'b' 'c' '' '' ''\n"
                  "3 '' 'b' 'c'\n"
                  "5 'b' 'c' '' '' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13QuoteFlagsAfterQPlus) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x='a b'; print -r -- )zsh"
                  R"zsh(${(q+qq)x} ${(q+qqq)x}; x="it's a"; print -r -- ${(q+q)x} )zsh"
                  R"zsh(${(q+qQ)x} ${(q+Q)x}; a=("it's" ''); p "${(@q+q)a}"; print -r )zsh"
                  R"zsh(-- ${(bQb)x} )zsh");
  EXPECT_EQ(r.out, "'a b' 'a b'\n"
                  "'it's a' 'it's a' it's a\n"
                  "2 ''\\''it'\\''s'\\''' ''\\'''\\'''\n");
  EXPECT_EQ(r.err, "jfsh:1: error in flags near position 6 in '${(bQb)x}'\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round13EmptyIfsElementIsRealWord) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=; a=('a b' '' 'c )zsh"
                  R"zsh(d'); p ${(q)=a}; p "${(e)=a}"; p "${(q)=a}"; p ${(D)=a} )zsh");
  EXPECT_EQ(r.out, "3 'a\\ b' ''\\'''\\''' 'c\\ d'\n"
                  "3 'a b' '' 'c d'\n"
                  "3 'a\\ b' ''\\'''\\''' 'c\\ d'\n"
                  "2 'a\\ b' 'c\\ d'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13NestedSplitDropsUnderRcExpand) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=('' ''); setopt )zsh"
                  R"zsh(rcexpandparam; p "${(u)${=a}}"; p )zsh"
                  R"zsh("${(@)${(u)${(j.:.)=${(s.:.)a}}}}"; p )zsh"
                  R"zsh("${(q)${(u)${(j.:.)=${(s.:.)a}}}}"; p "${(@)${=a}}"; p )zsh"
                  R"zsh("${(@)${(s. .)a}}"; a=(' a ' b); p "${(@)${=a}}"; p )zsh"
                  R"zsh("${(@)${(s. .)a}}"; a=('' ''); p "${(@)${^a}}"; p )zsh"
                  R"zsh("${(@)${^=a}}"; p "${(@)${(u)=a}}"; unsetopt rcexpandparam; p )zsh"
                  R"zsh("${(@)${(u)=a}}"; p "${(@)${^=a}}"; a=(' a ' b); p )zsh"
                  R"zsh("x${(@)${^=a}}y" )zsh");
  EXPECT_EQ(r.out, "1 ''\n"
                  "1 ''\n"
                  "1 ''\\'''\\'''\n"
                  "0\n"
                  "0\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n"
                  "1 ' '\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "2 'xa' 'by'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13EqSplitOfNestedArrayKeepsEmptyElements) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; for a in "('' '')" "('' )zsh"
                  R"zsh('' '')" "('' a)" "(a '' b)" "('' 'a b' '')" "(' ' a)" "('  ' )zsh"
                  R"zsh('')"; do eval "a=$a"; p "${(@)${=${(@)a}}}" ${(@)${=${(@)a}}} )zsh"
                  R"zsh("${(@)${(s. .)${(@)a}}}"; done; a=('' ''); p )zsh"
                  R"zsh("x${^${=^${(@)a}}}y" "${${=${(@)a}}}" "x${${=${(@)a}}}y" )zsh");
  EXPECT_EQ(r.out, "4 '' '' '' ''\n"
                  "6 '' '' '' '' '' ''\n"
                  "5 '' 'a' 'a' '' 'a'\n"
                  "8 'a' '' 'b' 'a' 'b' 'a' '' 'b'\n"
                  "10 '' 'a' 'b' '' 'a' 'b' '' 'a' 'b' ''\n"
                  "3 'a' 'a' 'a'\n"
                  "2 '' ''\n"
                  "3 'x y' ' ' 'x y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round13EmptyElementWordIsNulstring) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(':' '' ':'); p )zsh"
                  R"zsh("${=${(@)a}}"; p "${(q-)=${(@)a}}"; p "${(eq-)=${(@)a}}"; p )zsh"
                  R"zsh("${(@eq-)=${(@)a}}"; p "${(@q)=${(@)a}}"; p )zsh"
                  R"zsh("x${^${(eq-)=${(@)a}}}y"; p "${(@)${(e)=${(@)a}}}"; p )zsh"
                  R"zsh(${(q)=${(@)a}}; x=' x  x '; unset IFS; p "${(@)${(j.,.)=${(s. )zsh"
                  R"zsh(.U)${=x}}}}"; p "${(@)${(j. .)=${(s. .U)${=x}}}}"; x=''; )zsh"
                  R"zsh(IFS='é '; p "${(s.:.L)${(q-j.,.)=${(fiu)${(zi)x}}}}"; a=(''); )zsh"
                  R"zsh(p "${(@)${=${(@)a}}}" "${(q)=${(@)a}}" )zsh");
  EXPECT_EQ(r.out, "3 ':' '' ':'\n"
                  "3 ':' '' ':'\n"
                  "2 ':' ':'\n"
                  "3 ':' '' ':'\n"
                  "3 ':' '' ':'\n"
                  "1 'x: :y'\n"
                  "2 ':' ':'\n"
                  "2 ':' ':'\n"
                  "1 ',X,X,'\n"
                  "4 '' 'X' 'X' ''\n"
                  "1 ''\\'''\\'''\n"
                  "2 '' ''\\'''\\'''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round14ValueWordsSplitAsSpacesplit) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=:; x='a::b'; p )zsh"
                  R"zsh(${=x:s/a/A/}; p ${=x:gs/a/A/}; x=':a:b:'; p ${=x:s/a/A/}; )zsh"
                  R"zsh((setopt shwordsplit; x='/usr/bin::/bin'; for d in )zsh"
                  R"zsh(${x:gs/bin/sbin/}; do print -r -- "<$d>"; done); a=(a '' b); )zsh"
                  R"zsh(p ${(~j.:.)=a}; IFS=' :'; x='a : : b'; p ${=x:s/a/A/}; IFS=é; )zsh"
                  R"zsh(x='aèbéc'; p ${=x:s/a/A/} )zsh");
  EXPECT_EQ(r.out, "3 'A' '' 'b'\n"
                  "3 'A' '' 'b'\n"
                  "4 '' 'A' 'b' ''\n"
                  "</usr/sbin>\n"
                  "<>\n"
                  "</sbin>\n"
                  "3 'a' '' 'b'\n"
                  "3 'A' '' 'b'\n"
                  "2 'A\xc3""\xa8""b' 'c'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round14NulstringSortKeepsRealA1) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qqqq)@}"; }; IFS=,; )zsh"
                  R"zsh(line=$'b,\xa1,,a'; p "${(@u)=line}"; p "${(@o)=line}"; p )zsh"
                  R"zsh("${(@)${(o)=line}}"; p "${(@O)=line}"; p ${(o)=line}; IFS=:; )zsh"
                  R"zsh(y="b::a:"; p "${(@oQ)=y}"; p "${(@o%)=y}"; p "${(@uQ)=y}"; p )zsh"
                  R"zsh("${(@o)=y}"; p "${(@u)=y}" )zsh");
  EXPECT_EQ(r.out, "4 $'b' $'\\241' $'' $'a'\n"
                  "4 $'a' $'b' $'\\241' $''\n"
                  "4 $'a' $'b' $'\\241' $''\n"
                  "4 $'\\241' $'' $'b' $'a'\n"
                  "4 $'a' $'b' $'\\241' $''\n"
                  "4 $'' $'' $'a' $'b'\n"
                  "4 $'' $'' $'a' $'b'\n"
                  "3 $'b' $'' $'a'\n"
                  "4 $'a' $'b' $'' $''\n"
                  "3 $'b' $'' $'a'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round14QuotedEmptyEarlySplit) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; e=; b=(${(@q)=e}); p )zsh"
                  R"zsh("${b[@]}"; b=(x${(@qq)=e}y); p "${b[@]}"; (setopt )zsh"
                  R"zsh(rcexpandparam; b=(${(q)=e}); p "${b[@]}"); b=(${(q)^=e}); p )zsh"
                  R"zsh("${b[@]}"; (setopt shwordsplit rcexpandparam; x=''; )zsh"
                  R"zsh(b=(x${(q)x}); p "${b[@]}"); (set -- ''; setopt shwordsplit; )zsh"
                  R"zsh(b=(${(q)@}); p "${b[@]}"); a=(''); b=(${(q)=a[@]}); p )zsh"
                  R"zsh("${b[@]}"; a=(); p ${(q)^=a}; p ${(q)=a}; p ${(q)=${(@)a}}; p )zsh"
                  R"zsh(${(q)a[@]}; p ${(D)=e}; set -- '' ''; IFS=; p ${(q)=${*}}; p )zsh"
                  R"zsh(${(q)=a} )zsh");
  EXPECT_EQ(r.out, "1 ''\\'''\\'''\n"
                  "1 'x'\\'''\\''y'\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "1 'x'\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "1 ''\\'''\\'''\n"
                  "0\n"
                  "0\n"
                  "0\n"
                  "0\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round14UnquotedSplitBeforeSortAndPad) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; x='c b a b'; p ${(o)=x}; )zsh"
                  R"zsh(p ${(u)=x}; p ${(on)=x}; p ${(Oa)=x}; p ${(i)=x}; p )zsh"
                  R"zsh(${(l:3:)=x}; (setopt shwordsplit; p ${(u)x}; p ${(o)x}); )zsh"
                  R"zsh((setopt rcexpandparam; IFS=:; x='a::b'; p -D${(o)=x}); IFS=:; )zsh"
                  R"zsh(x=':b::a:'; p ${(o)=x}; p ${(l:2:)=x}; p ${(l:1:)=x}; p )zsh"
                  R"zsh(${(r:3::-:)=x}; a=(); (setopt shwordsplit; p )zsh"
                  R"zsh(${(@)${(l:3:j.:.)${(o)=a[2]}:h}}); set --; IFS=; (setopt )zsh"
                  R"zsh(rcexpandparam; b=(x${(D)=argv:#b}y); p "${b[@]}"; IFS=:; )zsh"
                  R"zsh(b=(x${(o)=argv}y); p "${b[@]}") )zsh");
  EXPECT_EQ(r.out, "4 'a' 'b' 'b' 'c'\n"
                  "3 'c' 'b' 'a'\n"
                  "4 'a' 'b' 'b' 'c'\n"
                  "4 'b' 'a' 'b' 'c'\n"
                  "4 'a' 'b' 'b' 'c'\n"
                  "4 '  c' '  b' '  a' '  b'\n"
                  "3 'c' 'b' 'a'\n"
                  "4 'a' 'b' 'b' 'c'\n"
                  "3 '-Da' '-Db' '-D'\n"
                  "5 'a' 'b' '' '' ''\n"
                  "5 ' ' ' b' ' ' ' a' ' '\n"
                  "5 '' 'b' '' 'a' ''\n"
                  "5 '--' 'b--' '--' 'a--' '--'\n"
                  "1 '  .'\n"
                  "0\n"
                  "1 'xy'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round14NestedFailingCharCodeGoesOn) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=':b::c:'; print -r -- "x${${(#)${x#?}}:h}y"; print -r -- )zsh"
                  R"zsh(x${${(#)${x#?}}:h}y; print -r -- "x${${(#)${x#?}}:-d}y"; )zsh"
                  R"zsh(print -r -- "x${#${(#)${x#?}}}y" )zsh");
  EXPECT_EQ(r.out, "x.y\n"
                  "x.y\n"
                  "xdy\n"
                  "x0y\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round15ValueWordsOfArrayJoinFirst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=:; a=(a '' c); p )zsh"
                  R"zsh(${=a:s/a/A/}; (setopt shwordsplit; p ${a:gs/a/A/}); a=('' a); )zsh"
                  R"zsh(p ${=a:s/a/A/}; a=(a '' c); p ${~=a:s/a/A/}; p )zsh"
                  R"zsh(${(q)=a:s/a/A/}; p ${(D)=a:s/a/A/}; p ${=a:gs/:/-/}; IFS=' '; )zsh"
                  R"zsh(a=('x y' '' z); p ${=a:s/x/X/} )zsh");
  EXPECT_EQ(r.out, "3 'A' '' 'c'\n"
                  "3 'A' '' 'c'\n"
                  "2 '' 'A'\n"
                  "3 'A' '' 'c'\n"
                  "3 'A' '' 'c'\n"
                  "3 'A' '' 'c'\n"
                  "3 'a' '' 'c'\n"
                  "3 'X' 'y' 'z'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round15PatternOperatorDropsSeparatorEmpties) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=:; x=':b::a:'; p )zsh"
                  R"zsh(${${(u)=x}%z}; p ${${(q)=x}//b/B}; p ${${(o)=x}#b}; a=(':' ' )zsh"
                  R"zsh('); p ${${(u)=a}//:/-}; P=/a/:/b::/a/:; for d in )zsh"
                  R"zsh(${${(u)=P}%/}; do print -r -- "<$d>"; done; p ${${(u)=x}:#b}; )zsh"
                  R"zsh(p ${${(u)=x}:h}; p ${${(u)=x}:s/b/B/}; p ${${(u)=x}}; p )zsh"
                  R"zsh("${(@)${(u)=x}%z}"; b=(y); p ${${(o)=x}:^b} )zsh");
  EXPECT_EQ(r.out, "2 'b' 'a'\n"
                  "2 'B' 'a'\n"
                  "1 'a'\n"
                  "1 ' '\n"
                  "</a>\n"
                  "</b>\n"
                  "1 'a'\n"
                  "3 '.' '.' '.'\n"
                  "3 '' 'B' 'a'\n"
                  "3 '' 'b' 'a'\n"
                  "3 '' 'b' 'a'\n"
                  "2 'a' 'y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round15SortAfterQuotingFlags) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=:; x='a-:a b'; print )zsh"
                  R"zsh(-r -- ${(oq)=x}; a=("'b'" a); print -r -- ${(oQ)a}; )zsh"
                  R"zsh(x="'b':a"; print -r -- ${(oQ)=x}; a=($'\xa1' b); print -r -- )zsh"
                  R"zsh(${(oV)a}; a=("''" "'b'" "''"); print -r -- ${(O)a}; a=('' b )zsh"
                  R"zsh(''); (setopt shwordsplit; p ${(Oqq)a[@]}; p ${(Ouqqq)a[@]}); )zsh"
                  R"zsh(a=(65 66 64); p ${(o#)a}; a=(b a b); p ${(uqq)a}; p )zsh"
                  R"zsh("${(@oqq)a}"; x=':b::a:'; p ${(qo)=x}; p ${(qqo)=x}; p )zsh"
                  R"zsh("${(@qo)=x}"; p ${(Do)=x}; p ${(oQ)=x}; p ${(Vo)=x} )zsh");
  EXPECT_EQ(r.out, "a- a\\ b\n"
                  "a b\n"
                  "a b\n"
                  "\\M-! b\n"
                  "'b' '' ''\n"
                  "3 ''\\'''\\''' ''\\'''\\''' ''\\''b'\\'''\n"
                  "2 '\"\"' '\"b\"'\n"
                  "3 '@' 'A' 'B'\n"
                  "2 ''\\''b'\\''' ''\\''a'\\'''\n"
                  "3 ''\\''a'\\''' ''\\''b'\\''' ''\\''b'\\'''\n"
                  "5 'a' 'b' '' '' ''\n"
                  "5 ''\\''a'\\''' ''\\''b'\\''' ''\\'''\\''' ''\\'''\\''' ''\\'''\\'''\n"
                  "5 'a' 'b' '' '' ''\n"
                  "5 'a' 'b' '' '' ''\n"
                  "2 'a' 'b'\n"
                  "2 'a' 'b'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round15AssignmentJoinsArrayFirst) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(set -- a 'b c'; x="${(q)@}"; print -r -- $x; x=${(q)@}; print )zsh"
                  R"zsh(-r -- $x; x="${(qq)@}"; print -r -- $x; f() { local )zsh"
                  R"zsh(x="${(q)@}"; print -r -- $x; typeset y="${(q)@}"; print -r -- )zsh"
                  R"zsh($y; }; f "$@"; x="pre ${(q)@} post"; print -r -- $x; set -- b )zsh"
                  R"zsh(a; x="${(o)@}"; print -r -- $x; set -- 'b c' a; x="${(qo)@}"; )zsh"
                  R"zsh(print -r -- $x; a=(a 'b c'); x="${(q)a[@]}"; print -r -- $x; )zsh"
                  R"zsh(x="${(@q)a}"; print -r -- $x; x="${(U)a[@]}"; print -r -- $x; )zsh"
                  R"zsh(x=${(q)a}; print -r -- $x; x=(${(q)a}); print -r -- $x; a=(c )zsh"
                  R"zsh('a b' c); x=${(@o)a}; print -r -- "$x"; x=${(@u)a}; print -r )zsh"
                  R"zsh(-- "$x"; x=${(o)=a}; print -r -- "$x"; y='c:a b'; )zsh"
                  R"zsh(x=${(os.:.)y}; print -r -- "$x"; x=${(oz)y}; print -r -- )zsh"
                  R"zsh("$x"; x=${(oj.:.)a}; print -r -- "$x"; set -- a 'b c'; )zsh"
                  R"zsh(cmd="print -rl -- ${(q)@}"; eval $cmd )zsh");
  EXPECT_EQ(r.out, "a\\ b\\ c\n"
                  "a\\ b\\ c\n"
                  "'a b c'\n"
                  "a\\ b\\ c\n"
                  "a\\ b\\ c\n"
                  "pre a\\ b\\ c post\n"
                  "b a\n"
                  "b\\ c\\ a\n"
                  "a\\ b\\ c\n"
                  "a b\\ c\n"
                  "A B C\n"
                  "a\\ b\\ c\n"
                  "a b\\ c\n"
                  "c a b c\n"
                  "c a b c\n"
                  "c a b c\n"
                  "c:a b\n"
                  "c:a b\n"
                  "c:a b:c\n"
                  "a b c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round16AssignmentJoinAfterOperators) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(bx 'b y'); v=${(q)a#b}; print -r -- "$v"; a=(c 'b x'); )zsh"
                  R"zsh(v=${(qq)a:-z}; print -r -- "$v"; v=${(l:4:)a#x}; print -r -- )zsh"
                  R"zsh("<$v>"; a=(/x/a /y/b); v=${(q)a:t}; print -r -- $v; a=(b a 'b )zsh"
                  R"zsh(c'); cat <<< ${(q+o)a[*]/b/X}; a=(65 66); x=${(#)a}; print -r )zsh"
                  R"zsh(-- "$x"; cat <<< ${(#)a}; [[ ${(#)a} == 'A B' ]] && print T )zsh"
                  R"zsh(|| print F; a=("a b" "" c); IFS=:; v=${(@l:3:)=a}; print -r )zsh"
                  R"zsh(-- "<$v>"; v=${(@)a}; print -r -- "<$v>"; v=${(@q)a}; print )zsh"
                  R"zsh(-r -- "<$v>"; v=${(@r:2:)a}; print -r -- "<$v>" )zsh");
  EXPECT_EQ(r.out, "x\\ \\ y\n"
                  "'c b x'\n"
                  "< b x>\n"
                  "a\\ b\n"
                  "'X a X c'\n"
                  "A B\n"
                  "A B\n"
                  "T\n"
                  "<::c>\n"
                  "<a b::c>\n"
                  "<a\\ b:'':c>\n"
                  "<a >\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round16AssignmentNojoin) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(IFS=; a=(10 '' 1); v=${(q)=a}; print -r -- "$v"; set -- 10 '' )zsh"
                  R"zsh(1; cat <<< ${(q)=@}; (unset IFS; a=(10 'b c' 1); v=${(qq)=a}; )zsh"
                  R"zsh(print -r -- "$v"); (setopt shwordsplit; IFS=; v=${(qq)a}; )zsh"
                  R"zsh(print -r -- "$v"); (IFS=; set --; v=${(q)=@}; print -r -- )zsh"
                  R"zsh("<$v>"); a=("a b" "" c); IFS=; setopt shwordsplit; )zsh"
                  R"zsh(v=${(l:3:)a}; print -r -- "<$v>"; v=${(l:3:i)^a:gs/b/B/}; )zsh"
                  R"zsh(print -r -- "<$v>"; v=${(qq)^a}; print -r -- "<$v>"; case )zsh"
                  R"zsh(${(l:3:i)^a:gs/b/B/} in (a*) print A;; ("") print E;; (*) )zsh"
                  R"zsh(print O;; esac )zsh");
  EXPECT_EQ(r.out, "10''1\n"
                  "10''1\n"
                  "'10' 'b c' '1'\n"
                  "'10''''1'\n"
                  "<>\n"
                  "< bc>\n"
                  "< Bc>\n"
                  "<'a b''''c'>\n"
                  "O\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round16UniqueBeforeSort) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; a=(x y x z y); print )zsh"
                  R"zsh(${(uOa)a}; print ${(Oau)a}; p "${(@uOa)a}"; p ${(uo)a}; p )zsh"
                  R"zsh(${(uO)a} )zsh");
  EXPECT_EQ(r.out, "z y x\n"
                  "z y x\n"
                  "3 'z' 'y' 'x'\n"
                  "3 'x' 'y' 'z'\n"
                  "3 'z' 'y' 'x'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round16CharCodePromptGlobOrder) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=97; print ${(U#)x}; x=32; print -r -- "<${(q#)x}>"; x=1+1; )zsh"
                  R"zsh(print -r -- ${(q#)x}; x='(65)'; print -r -- ${(q#)x}; )zsh"
                  R"zsh(a=('%(?.y.n)'); print -r -- ${(D%)a}; x='%(?.y.n)'; print -r )zsh"
                  R"zsh(-- ${(q%)x}; x='a\tb'; print -r -- "<${(Qg:e:)x}>" )zsh");
  EXPECT_EQ(r.out, "A\n"
                  "<\\ >\n"
                  "$'\\002'\n"
                  "A\n"
                  "y\n"
                  "y\n"
                  "<a\tb>\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round16ModifiersOnSeparatorEmpties) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; IFS=:; P=/a.x/:/b::/a/:; )zsh"
                  R"zsh(r=(${${(o)=P}:e}); p "${r[@]}"; r=(${${(u)=P}:t:e}); p )zsh"
                  R"zsh("${r[@]}"; r=(${${(q)=P}:Q}); p "${r[@]}"; x=':b::a:'; p )zsh"
                  R"zsh(${${(u)=x}:h}; p ${${(u)=x}:s/b/B/}; p ${${(u)=x}:t}; p )zsh"
                  R"zsh(${${(u)=x}:r}; p ${${(u)=x}:l}; p ${${(u)=x}:u}; p )zsh"
                  R"zsh(${${(u)=x}:q}; p ${${(u)=x}:gs/b/B/}; p ${${(u)=x}:h:h}; p )zsh"
                  R"zsh("${(@)${(u)=x}:e}" )zsh");
  EXPECT_EQ(r.out, "0\n"
                  "1 'x'\n"
                  "3 '/a.x/' '/b' '/a/'\n"
                  "3 '.' '.' '.'\n"
                  "3 '' 'B' 'a'\n"
                  "3 '' 'b' 'a'\n"
                  "3 '' 'b' 'a'\n"
                  "3 '' 'b' 'a'\n"
                  "3 '' 'B' 'A'\n"
                  "3 '' 'b' 'a'\n"
                  "3 '' 'B' 'a'\n"
                  "3 '.' '.' '.'\n"
                  "3 '' '' ''\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round17EvalKeepsNewlines) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; y=Y; x=$'a\nb $y'; print )zsh"
                  R"zsh(-rl -- ${(e)x}; x=$'line1\nline2 ${y}'; print -r -- ${(e)x}; )zsh"
                  R"zsh(a=($'a\n$y' $'q\n\nr'); print -rl -- ${(e)a}; x=$'a\nb $y'; p )zsh"
                  R"zsh(${(e)=x}; (setopt shwordsplit; p ${(e)x}); p ${(e)x:-z}; p )zsh"
                  R"zsh(${(e)${x}}; v=(${(e)x}); p "${v[@]}"; p "${(e)x}"; a=($'a $y' )zsh"
                  R"zsh(b); p ${(eF)a}; p ${(Fe)a:s/b/B/}; x=$'a\\\nb $y'; p ${(e)x}; )zsh"
                  R"zsh(p "${(e)x}"; x=$'a\n\n$y'; p ${(e)x}; p "${(e)x}" )zsh");
  EXPECT_EQ(r.out, "a\n"
                  "b Y\n"
                  "line1\n"
                  "line2 Y\n"
                  "a\n"
                  "Y\n"
                  "q\n"
                  "\n"
                  "r\n"
                  "3 'a' 'b' 'Y'\n"
                  "3 'a' 'b' 'Y'\n"
                  "1 'a\n"
                  "b Y'\n"
                  "1 'a\n"
                  "b Y'\n"
                  "1 'a\n"
                  "b Y'\n"
                  "1 'a\n"
                  "b Y'\n"
                  "1 'a Y\n"
                  "b'\n"
                  "1 'a Y\n"
                  "B'\n"
                  "1 'ab Y'\n"
                  "1 'ab Y'\n"
                  "1 'a\n"
                  "\n"
                  "Y'\n"
                  "1 'a\n"
                  "\n"
                  "Y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round17SubstReplacementKeepsNewlines) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(p() { print -r -- $# "${(@qq)@}"; }; y=Y; x=$'a\nb'; print )zsh"
                  R"zsh(-rl -- ${x:s/b/$y/}; r='$y'; print -rl -- ${x:s/b/$r/}; p )zsh"
                  R"zsh(${x:gs/b/$y/}; p "${x:s/b/$y/}"; x=$'a\nb\nb'; p )zsh"
                  R"zsh(${x:gs/b/$y/} )zsh");
  EXPECT_EQ(r.out, "a\n"
                  "Y\n"
                  "a\n"
                  "$y\n"
                  "1 'a\n"
                  "Y'\n"
                  "1 'a\n"
                  "$y'\n"
                  "1 'a\n"
                  "Y\n"
                  "Y'\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round17LastCaseFlagWins) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=aB; print ${(UL)x} ${(LU)x} ${(CL)x} ${(LC)x} ${(UC)x} )zsh"
                  R"zsh(${(CU)x} ${(ULC)x}; a=(x y x z y ''); print -r -- ${(u)a} )zsh"
                  R"zsh("${(@u)a}" )zsh");
  EXPECT_EQ(r.out, "ab AB ab Ab Ab AB Ab\n"
                  "x y z x y z \n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round18EvalUnbracedReferences) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(HOME=/tmp; typeset -A fg; fg=(red R blue B); t='$fg[red]text )zsh"
                  R"zsh($HOME:t'; print -r -- ${(e)t}; print -r -- "${(e)t}"; a=(p q )zsh"
                  R"zsh(r); x='$a[2]'; print -r -- ${(e)x}; x='$a[-1]x'; print -r -- )zsh"
                  R"zsh(${(e)x}; x='$a[(i)q]'; print -r -- ${(e)x}; i=3; x='$a[$i]'; )zsh"
                  R"zsh(print -r -- ${(e)x}; y=yy; x='$y:u'; print -r -- ${(e)x}; )zsh"
                  R"zsh(x='$+y'; print -r -- ${(e)x}; y='a b'; x='$=y'; print -rl -- )zsh"
                  R"zsh(${(e)x}; x='<$^a>'; print -r -- ${(e)x}; x='$#a $#y'; print )zsh"
                  R"zsh(-r -- ${(e)x}; x='$y:s/a/A/ z'; print -r -- ${(e)x}; x='$ y )zsh"
                  R"zsh($'; print -r -- ${(e)x}; (setopt ksharrays; x='$a[1]'; print )zsh"
                  R"zsh(-r -- ${(e)x}); x='a ${'; print -r -- ${(e)x}; print st=$? )zsh");
  EXPECT_EQ(r.out, "Rtext tmp\n"
                  "Rtext tmp\n"
                  "q\n"
                  "rx\n"
                  "2\n"
                  "r\n"
                  "YY\n"
                  "1\n"
                  "a\n"
                  "b\n"
                  "<p> <q> <r>\n"
                  "3 3\n"
                  "A b z\n"
                  "$ y $\n"
                  "p[1]\n");
  EXPECT_EQ(r.err, "jfsh:1: bad substitution\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round18SubstReplacementRescanWholeWord) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(y=yy; x=a; print -r -- x${x:s/a/$y/}; print -r -- )zsh"
                  R"zsh(${x:s/a/$y/}x; print -r -- ""${x:s/a/$y/}; print -r -- )zsh"
                  R"zsh(x${x:s/a/$((1+2))/}; print -r -- ${x:s/a/$y/}; print -r -- )zsh"
                  R"zsh("${x:s/a/$y/}"; v=${x:s/a/$y/}; print -r -- $v; )zsh"
                  R"zsh(v=x${x:s/a/$y/}; print -r -- $v; print -r -- )zsh"
                  R"zsh(${x:s/a/$y/}${x:s/a/$y/}; print -r -- x${${x:s/a/$y/}}; print )zsh"
                  R"zsh(-r -- x$x:s/a/$y/; a=(a b); print -r -- x${a:s/a/$y/}; print )zsh"
                  R"zsh(-r -- '['${x:s/a/$y/}']'; setopt magicequalsubst; )zsh"
                  R"zsh(x=$'#b\t[a]'; print -r -- x${x:s/a/`print -r MARKS >&2`/}x )zsh");
  EXPECT_EQ(r.out, "x$y\n"
                  "$yx\n"
                  "$y\n"
                  "x$((1+2))\n"
                  "yy\n"
                  "$y\n"
                  "yy\n"
                  "x$y\n"
                  "$y$y\n"
                  "xyy\n"
                  "x$y\n"
                  "xyy b\n"
                  "[$y]\n"
                  "x#b\t[`print -r MARKS >a2`]x\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round18SubstReplacementWords) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=a; for w in ${x:s/a/$(print -r "1 2")/}; do print -rn )zsh"
                  R"zsh("<$w>"; done; echo; a=(p q); x=z; for w in ${x:s/z/$a/}; do )zsh"
                  R"zsh(print -rn "<$w>"; done; echo; x=a; v=(${x:s/a/$(print "1 )zsh"
                  R"zsh(2")/}); print $#v )zsh");
  EXPECT_EQ(r.out, "<1><2>\n"
                  "<p><q>\n"
                  "2\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round19SubstRescanOnlyWhereZshDoes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt nonomatch; a=(abc); y=Y; print -r -- x${a:s/b/$y/}; )zsh"
                  R"zsh(set -- abc; print -r -- x${@:s/b/$y/}; print -r -- )zsh"
                  R"zsh(x${a:s/b/$(print -u2 -r T1)/}; print -r -- x$a:s/b/$(print )zsh"
                  R"zsh(-u2 -r M7)/; print -r -- ${a:s/b/$(print -u2 -r T3)/}x; print )zsh"
                  R"zsh(-r -- x${^a:s/b/$(print -u2 -r T4)/}; print -r -- )zsh"
                  R"zsh(x${*:s/b/$(print -u2 -r T6)/}; print -r -- )zsh"
                  R"zsh(x${a[1,1]:s/b/$(print -u2 -r T7)/}; a=(abc abc); print -r -- )zsh"
                  R"zsh(x${(u)a:s/b/$(print -u2 -r T8)/}; a=(abc); )zsh"
                  R"zsh(b=(x${a:s/b/$(print -u2 -r U1)/}); print -r -- $b; )zsh"
                  R"zsh(v=x${a:s/b/$(print -u2 -r U5)/}; print -r -- $v; [[ )zsh"
                  R"zsh(x${a:s/b/$(print -u2 -r U6)/} = q ]]; print $?; a=(abc b); )zsh"
                  R"zsh(v=x${a:s/b/$(print -u2 -r Z7)/}; print -r -- $v; print -r -- )zsh"
                  R"zsh(${(V)a:s/b/$(print -u2 -r Y6)/} )zsh");
  EXPECT_EQ(r.out, "xa$yc\n"
                  "xa$yc\n"
                  "xa$(print -u2 -r T1)c\n"
                  "xa$(print -u2 -r M7)c\n"
                  "a$(print -u2 -r T3)cx\n"
                  "xa$(print -u2 -r T4)c\n"
                  "xa$(print -u2 -r T6)c\n"
                  "xa$(print -u2 -r T7)c\n"
                  "xa$(print -u2 -r T8)c\n"
                  "xa$(print -u2 -r U1)c\n"
                  "xa$(print -u2 -r U5)c\n"
                  "1\n"
                  "xa$(print -u2 -r Z7)c $(print -u2 -r Z7)\n"
                  "a$(print -u2 -r Y6)c $(print -u2 -r Y6)\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round19SubstRescanStillRunsWhereZshDoes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(a=(abc b); print -r -- x${a:s/b/$(print -u2 -r X4)/}; print )zsh"
                  R"zsh(-r -- ${a:s/b/$(print -u2 -r X5)/}; x=abc; print -r -- )zsh"
                  R"zsh(${x:s/b/$(print -u2 -r X6)/} )zsh");
  EXPECT_EQ(r.out, "xac\n"
                  "ac\n"
                  "ac\n");
  EXPECT_EQ(r.err, "X4\n"
                  "X4\n"
                  "X5\n"
                  "X5\n"
                  "X6\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round19SubscriptOnSpecialParams) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt nonomatch; set -- abc b c; print -r -- $@[2]; print -r )zsh"
                  R"zsh(-- $*[2]; print -r -- $1[2]; print -r -- "$@[2]"; print -r -- )zsh"
                  R"zsh(x$@[2,3]y; print -r -- $#[1]; x='$@[2]'; print -r -- ${(e)x}; )zsh"
                  R"zsh(setopt ksharrays; print -r -- $@[2] )zsh");
  EXPECT_EQ(r.out, "b\n"
                  "b\n"
                  "abc[2]\n"
                  "b\n"
                  "xb cy\n"
                  "3\n"
                  "b\n"
                  "abc b c[2]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round19DirAbbrLeavesReplacementTokens) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; y=Y; print -r -- x${(D)x:s/b/$y/}; print -r -- )zsh"
                  R"zsh(x${(D)x:s/b/$y/:t}; print -r -- "x${(D)x:s/b/${y}/}"; print )zsh"
                  R"zsh(-r -- "${(D)x:s/b/${y}/:t}"; print -r -- x${(D)x:s/b/ $y/}; )zsh"
                  R"zsh(HOME=/tmp/hh; z=/tmp/hh/a*b; print -r -- x${(D)z:s/a/$y/}; )zsh"
                  R"zsh(a=(abc); b=(x${(D)a:s/b/`print -u2 -r F6`/}); print -rl -- $b )zsh");
  EXPECT_EQ(r.out, "xa$yc\n"
                  "xa$yc\n"
                  "xa${y}c\n"
                  "a${y}c\n"
                  "xa\\ $yc\n"
                  "x~/$y\\*b\n"
                  "xa`print -u2 -r F6`c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round20ReplacementCommandKeepsItsQuotes) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print -rl -- ${(e)x:s/b/$(print -r "a;print -u2 )zsh"
                  R"zsh(F1")/}; print -rl -- ${(e)x:s/b/`print -r "a;print -u2 )zsh"
                  R"zsh(F1"`/}; print -rl -- x${(e)x:s/b/$(print -r '$(print -u2 )zsh"
                  R"zsh(F1)')/}; (setopt promptsubst; print -P -- ${(D)x:s/b/`print )zsh"
                  R"zsh(-r 'a;print -u2 F1'`/}); (setopt nonomatch; print -rl -- )zsh"
                  R"zsh(x${x:s/b/$(print -r 'a;print -u2 F1')/}); print -rl -- )zsh"
                  R"zsh(${x:s/b/$(printf "q  z")/}; print -r -- 1x${x:s/b/`print )zsh"
                  R"zsh(T`/}; print -r -- 3x${x:s/b/$((1+2))/}; print -r -- )zsh"
                  R"zsh(6x${x:s/b/`print *`/}; print -r -- 4x${x:s/b/$(print T)/}; )zsh"
                  R"zsh(print st=$? )zsh");
  EXPECT_EQ(r.out, "aa;print\n"
                  "-u2\n"
                  "F1c\n"
                  "aa;print\n"
                  "-u2\n"
                  "F1c\n"
                  "xa$(print\n"
                  "-u2\n"
                  "F1)c\n"
                  "aa;print -u2 F1c\n"
                  "xa$(print -r 'a;print -u2 F1')c\n"
                  "aq\n"
                  "zc\n"
                  "1xa`print T`c\n"
                  "3xa$((1+2))c\n"
                  "6xa`print *`c\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: 4xa$(print T)c\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round20SplitReplacementGlobsAsZsh) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print -rl -- ${=x:s/b/\$(print -u2 F5)/}; print st=$?; )zsh"
                  R"zsh((setopt shwordsplit; print -rl -- ${x:s/b/\$(print -u2 )zsh"
                  R"zsh(F5)/}); print st=$?; print -rl -- ${(s. .)x:s/b/\$(print -u2 )zsh"
                  R"zsh(F5)/}; print st=$? )zsh");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: a$(print\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round20ReplacementInOneWordContexts) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; v=${x:s/b/$(printf "q  z")/}; print -r -- "$v"; [[ )zsh"
                  R"zsh(${x:s/b/$(printf "q  z")/} = "aq  zc" ]]; print $?; cat <<< )zsh"
                  R"zsh(${x:s/b/$(printf "q  z")/}; case ${x:s/b/$(printf "q  z")/} )zsh"
                  R"zsh(in "aq  zc") print yes;; *) print no;; esac; z='a$yc'; y=Y; )zsh"
                  R"zsh(print -r -- x${x:s/b/$y/}${(D)z} )zsh");
  EXPECT_EQ(r.out, "aq  zc\n"
                  "0\n"
                  "aq  zc\n"
                  "yes\n"
                  "xa$yca\\$yc\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round21SubstResultGlobsAsZsh) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab; p=a; print -rl -- ${p:s/a/a*/} ${p:s/a/q*/}(N); )zsh"
                  R"zsh(a=(${p:s/a/a?/}); print -rl -- $a; v=${p:s/a/a*/}; print -r )zsh"
                  R"zsh(-- $v; (setopt nullglob; print -rl -- ${p:s/a/q*/} end); )zsh"
                  R"zsh((setopt cshnullglob; print -rl -- ${p:s/a/q*/} ${p:s/a/a*/} )zsh"
                  R"zsh(end); (setopt nonomatch; print -rl -- ${p:s/a/q*/} end); )zsh"
                  R"zsh(print -rl -- ${p:s/a/q*/}; print st=$? )zsh"));
  EXPECT_EQ(r.out, "ab\n"
                  "ab\n"
                  "a*\n"
                  "end\n"
                  "ab\n"
                  "end\n"
                  "q*\n"
                  "end\n");
  EXPECT_EQ(r.err, "jfsh:1: no matches found: q*\n");
  EXPECT_EQ(r.rc, 1);
}

TEST(ExpansionM13Review, Round21UnquoteDropsReplacementTokens) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab; x=abc; print -rl -- ${x:s/c/$(print -u2 F1)/:Q}; )zsh"
                  R"zsh(v=${x:s/c/$(print -u2 F1)/:Q}; print -r -- $v; [[ -n )zsh"
                  R"zsh(${x:s/c/$(print -u2 F1)/:Q} ]]; print $?; a=(abc b); print )zsh"
                  R"zsh(-rl -- ${a:s/c/$(print -u2 F1)/:Q}; print -rl -- )zsh"
                  R"zsh(${x:s/c/$(print -u2 F1)/:Q:Q}; p=x; print -rl -- )zsh"
                  R"zsh(${p:s/x/a*/:Q}; print -rl -- ${p:s/x/*(e:'print -u2 F1':)/:Q} )zsh"));
  EXPECT_EQ(r.out, "ab$(print -u2 F1)\n"
                  "ab$(print -u2 F1)\n"
                  "0\n"
                  "ab$(print -u2 F1)\n"
                  "b\n"
                  "ab$(print -u2 F1)\n"
                  "a*\n"
                  "*(e:print -u2 F1:)\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round21FlagsDropReplacementTokens) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab; p=x; print -rl -- ${(e)p:s/x/a*/} ${(Q)p:s/x/a*/} )zsh"
                  R"zsh(${(%)p:s/x/a*/} ${(%%)p:s/x/a*/} ${(z)p:s/x/a*/} )zsh"
                  R"zsh(${(e)p:s/x/[a]b/}; print -rl -- ${(e)p:s/x/*(e:'print -u2 )zsh"
                  R"zsh(F1':)/} ${(Q)p:s/x/*(e:'print -u2 F1':)/} )zsh"
                  R"zsh(${(z)p:s/x/*(e:'print -u2 F1':)/}; print -rl -- )zsh"
                  R"zsh(${${p:s/x/a*/}:Q} ${(Q)${p:s/x/*(e:'print -u2 F1':)/}} )zsh"));
  EXPECT_EQ(r.out, "a*\n"
                  "a*\n"
                  "a*\n"
                  "a*\n"
                  "a*\n"
                  "[a]b\n"
                  "*(e:print -u2 F1:)\n"
                  "*(e:print -u2 F1:)\n"
                  "*(e:print -u2 F1:)\n"
                  "a*\n"
                  "*(e:print -u2 F1:)\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round21OuterOperatorsDropReplacementTokens) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab; p=x; print -rl -- ${${p:s/x/a*/}#z} )zsh"
                  R"zsh(${${p:s/x/*(e:'print -u2 F1':)/}/z/w}; x=abc; print -rl -- )zsh"
                  R"zsh(${${x:s/c/\$(print -u2 F1)/}#z}; print -rl -- )zsh"
                  R"zsh(${${p:s/x/a*/}%z} ${${p:s/x/a*/}//z/} ${${p:s/x/a*/}:#z}; )zsh"
                  R"zsh(print -rl -- ${${p:s/x/a*/}[1,-1]} ${${p:s/x/a*/}:-q}; )zsh"));
  EXPECT_EQ(r.out, "a*\n"
                  "*(e:print -u2 F1:)\n"
                  "ab$(print -u2 F1)\n"
                  "a*\n"
                  "a*\n"
                  "a*\n"
                  "ab\n"
                  "ab\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round22EvalOverSplitSubstResult) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(cmd='$HOME/bin foo'; HOME=/H; print -r -- )zsh"
                  R"zsh(${(e)${=cmd:s/foo/bar/}}; a=('$HOME/bin foo'); print -r -- )zsh"
                  R"zsh(${(e)${=a:s/foo/bar/}}; y='a $c'; c=Y; print -r -- )zsh"
                  R"zsh(${(e)${=y:s/a/W/}}; y='$a:c'; a=Q; print -r -- )zsh"
                  R"zsh(${(e)${(s.:.)y:s/c/d/}}; x='$b c'; b=X; print -r -- )zsh"
                  R"zsh(${(e)${=x:s/z:s/w/}}; (IFS=:; x='$y:b'; y=Y; print -r -- )zsh"
                  R"zsh("${(e)${(s.:.)x:s/b/W/}}"); y='a c'; b=X; z='$b'; print -r -- )zsh"
                  R"zsh(${(e)z:#${=y:s/a/\$b/}}; arr=('$b' '$b'); print -r -- )zsh"
                  R"zsh(${(e)arr[${#${=y:s/a/\$b/}}]}; print -r -- )zsh"
                  R"zsh(${(e)${${=y:s/a/\$b/}:+$z}} )zsh"));
  EXPECT_EQ(r.out, "/H/bin bar\n"
                  "/H/bin bar\n"
                  "W Y\n"
                  "Q d\n"
                  "X c\n"
                  "Y:W\n"
                  "X\n"
                  "X\n"
                  "X\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round22ModifierBitsNotSubstrings) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(touch ab; p=x; print -r -- ${p:s/x/a*/:s/:Q//}; x=abc; print )zsh"
                  R"zsh(-r -- ${x:s/b/q/:g&} )zsh"));
  EXPECT_EQ(r.out, "ab\n"
                  "aqc\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round22EvalOfNestedWordsUnderShWordSplit) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt shwordsplit; x='a:b c'; print -rl -- )zsh"
                  R"zsh(${(e@)${(f)x:s/b/$(print -u2 F2)/}}; print -rl -- )zsh"
                  R"zsh(${(e)${(f)x:s/b/$(print -r F2)/}}; )zsh"));
  EXPECT_EQ(r.out, "a:\n"
                  "c\n"
                  "a:F2\n"
                  "c\n");
  EXPECT_EQ(r.err, "F2\n");
  EXPECT_EQ(r.rc, 0);
}

// Where zsh's tokens are cut apart (its output is broken there), an outer
// (e) over a ${=…}-split :s result leaves the text as main does and runs
// nothing (no stderr marker).
TEST(ExpansionM13Review, Round22EvalOverCutSubstRunsNothing) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x=abc; print -rl -- "${(e):-${=x:s/b/\$(print -u2 F3)/}}" )zsh"
                  R"zsh("${(e):-x${=x:s/b/\$(print -u2 F3)/}}")zsh");
  // (The operand's words stay apart in double quotes.)
  EXPECT_EQ(r.out, "a$(print\n-u2\nF3)c\nxa$(print\n-u2\nF3)c\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round23EvalRunsAfterCutPiecesGo) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(x='$y b'; y=Y; print -rl -- ${(e)${=x:s/b/\$(echo q r)/}[1]}; )zsh"
                  R"zsh(print -rl -- ${(e)${=x:s/b/\$(echo q r)/}[1,1]}; print -rl -- )zsh"
                  R"zsh(${(e)${${=x:s/b/\$(echo q r)/}}[1]}; print -rl -- )zsh"
                  R"zsh(${(e)${${=x:s/b/\$(echo q r)/}}:#*\(*}; x=(a b); print -rl -- )zsh"
                  R"zsh(${(ej: :)${=x:s/b/\$((1 + 2))/:Q}}; x='a b'; print -rl -- )zsh"
                  R"zsh(${(ej: :)${=x:s/b/\$(echo hi there)/:Q}}; )zsh"));
  EXPECT_EQ(r.out, "Y\n"
                  "Y\n"
                  "Y\n"
                  "Y\n"
                  "q\n"
                  "r)\n"
                  "a 3\n"
                  "a hi\n"
                  "there\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// Where an (e) at this level or an outer one would run a substitution a
// :s replacement brought in and a split cut apart (zsh's tokens are broken
// there: "no matches found"), it leaves the text as main does and runs
// nothing (no stderr marker).
TEST(ExpansionM13Review, Round23EvalOverCutReplacementRunsNothing) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x='a b'; print -rl -- ${(e)=x:s/b/\$(print -u2 F) \$(echo q r)/}; )zsh"
                  R"zsh(print -rl -- ${(es: :)x:s/b/\$(print -u2 F) \$(echo q r)/}; )zsh"
                  R"zsh(print -rl -- ${(e)${=${x:s/b/\$(print -u2 F) \$(echo q r)/}}}; )zsh"
                  R"zsh(print -rl -- ${(e)${=${x:s/b/\`print -u2 F\` \$(echo q r)/}}}; )zsh"
                  R"zsh((setopt shwordsplit; print -rl -- )zsh"
                  R"zsh(${(e)${x:s/b/\$(print -u2 F) \$(echo q r)/}}); )zsh"
                  R"zsh(y='$HOME/bin b'; print -rl -- )zsh"
                  R"zsh("${(e)${(s: :)${y}:s/b/$(print -u2 F)/}}")zsh");
  EXPECT_EQ(r.out, "a\n$(print\n-u2\nF)\n$(echo\nq\nr)\n"
                   "a\n$(print\n-u2\nF)\n$(echo\nq\nr)\n"
                   "a\n$(print\n-u2\nF)\n$(echo\nq\nr)\n"
                   "a\n`print\n-u2\nF`\n$(echo\nq\nr)\n"
                   "a\n$(print\n-u2\nF)\n$(echo\nq\nr)\n"
                   "$HOME/$(print -u2 F)in b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round24UnquoteFlagsMakeReplacementRunnable) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(x='a b'; print -r -- "${(e)${(Q)${=x:s/a/\$(print -u2 )zsh"
                  R"zsh(FG)/}}}"; print -r -- "${(e)${${=x:s/a/\$(print -u2 )zsh"
                  R"zsh(FG)/}:Q}}"; setopt shwordsplit; x='a:b c'; print -rl -- )zsh"
                  R"zsh(${(e@)${(f)x:s/b/$(print -u2 F2)/}} )zsh"));
  EXPECT_EQ(r.out, " b\n"
                  " b\n"
                  "a:\n"
                  "c\n");
  EXPECT_EQ(r.err, "FG\n"
                  "FG\n"
                  "F2\n");
  EXPECT_EQ(r.rc, 0);
}

// Under SH_WORD_SPLIT an (e) over an escaped replacement's substitution
// that $IFS cuts apart, and an outer (e) over an inner one that left such
// text (an assignment, [[ ]], a here-string), run nothing (as main; zsh
// prints its broken pieces or nothing).
TEST(ExpansionM13Review, Round24EvalOverCutWordsRunsNothing) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt shwordsplit; x=ab; print -rl -- )zsh"
                  R"zsh(${(e)${(s.:.)x:s/b/\$(print -u2 F)/}}; )zsh"
                  R"zsh(x=$'a\nb'; print -rl -- ${(e)${(f)x:s/b/\$(print -u2 F)/}}; )zsh"
                  R"zsh(unsetopt shwordsplit; x='a b'; )zsh"
                  R"zsh(v=${(e)${(e)=x:s/a/\$(print -u2 F G)/}}; print -r -- $v; )zsh"
                  R"zsh([[ ${(e)${(e)=x:s/a/\$(print -u2 F G)/}} = q ]]; print $?; )zsh"
                  R"zsh(cat <<< ${(e)${(e)=x:s/a/\$(print -u2 F G)/}})zsh");
  EXPECT_EQ(r.out, "a$(print\n-u2\nF)\na\n$(print\n-u2\nF)\n$(print -u2 F G) b\n1\n"
                   "$(print -u2 F G) b\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round25EvalInOneWordContextsRuns) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(setopt shwordsplit; tpl='Today: DATE'; )zsh"
                  R"zsh(v=${(e)tpl:s/DATE/\$(echo 2026 12)/}; echo "$v"; f() { local )zsh"
                  R"zsh(v=${(e)tpl:s/DATE/\$(echo 2026 12)/}; echo "$v"; }; f; )zsh"
                  R"zsh(typeset w=${(e)tpl:s/DATE/\$(echo 2026 12)/}; echo "$w"; cat )zsh"
                  R"zsh(<<< ${(e)tpl:s/DATE/\$(echo 2026 12)/}; x=ab; [[ )zsh"
                  R"zsh(${(e)${x:s/b/\$(print -u2 F1)/}} = q ]]; print $?; case )zsh"
                  R"zsh(${(e)${x:s/b/\$(print -u2 F2)/}} in q) ;; esac; IFS=:; y=Y; )zsh"
                  R"zsh(v=${(e)${x:s/b/\${y:-x}/}}; print -r -- $v )zsh"));
  EXPECT_EQ(r.out, "Today: 2026 12\n"
                  "Today: 2026 12\n"
                  "Today: 2026 12\n"
                  "Today: 2026 12\n"
                  "1\n"
                  "aY\n");
  EXPECT_EQ(r.err, "F1\n"
                  "F2\n");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round25UnquotedZLexesEachElement) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(a=('$(print' 'F3)'); print -rl -- ${(z)a}; a=('echo "a b' 'c" )zsh"
                  R"zsh(d'); print -rl -- ${(z)a}; print -rl -- "${(z)a}"; print -rl )zsh"
                  R"zsh(-- "${(@z)a}"; )zsh"));
  EXPECT_EQ(r.out, "$(print\n"
                  "F3\n"
                  ")\n"
                  "echo\n"
                  "\"a b\n"
                  "c\" d\n"
                  "echo\n"
                  "\"a b c\"\n"
                  "d\n"
                  "echo\n"
                  "\"a b\n"
                  "c\" d\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// An (e) over an unquoted (z) of a split :s result: zsh lexes each piece,
// so the cut substitution stays broken and ends the words; nothing runs (no
// stderr).
TEST(ExpansionM13Review, Round25EvalOverZOfCutPiecesRunsNothing) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(x="a b c"; print -rl -- ${(e)${(z)${=x:gs/b/\$(print -u2 F3)/}}})zsh");
  EXPECT_EQ(r.out, "a\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round26ZOfMultiLineAssignment) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(printf 'plugins=(git\n  docker kubectl)\nsource x\n' > rc; )zsh"
                  R"zsh(for w in ${(z)${(f)"$(<rc)"}}; do print -rn -- "[$w]"; done; )zsh"
                  R"zsh(echo; l=(${(f)"$(printf 'x=(1 2\n3)')"}); w=(${(z)l}); print )zsh"
                  R"zsh($#w; s='x=(1 2'; print -rl -- ${(z)s}; a=('a\' 'b'); print )zsh"
                  R"zsh(-rl -- ${(z)a}; print -rl -- ${(z)${(f)"$(printf 'echo a \\\n )zsh"
                  R"zsh(b')"}}; s='a \'; print -rl -- ${(z)s}; s="a '' \\"; print -rl )zsh"
                  R"zsh(-- ${(z)s}; s='x=(1 \'; print -rl -- ${(z)s}; )zsh"
                  R"zsh(rc=$'plugins=(git \\\n docker)'; for l in "${(@f)rc}"; do )zsh"
                  R"zsh(print -rl -- ${(z)l}; done; for s in "echo 'a \\" 'echo $(a )zsh"
                  R"zsh(\' 'echo `a \' 'echo ${a \' 'echo a\\\' 'echo \\\' 'x=(1 )zsh"
                  R"zsh(2)\\\'; do print -r -- "[${(j:][:)${(z)s}}]"; done )zsh"));
  EXPECT_EQ(r.out, "[plugins=(][git][docker][kubectl][)][source][x]\n"
                  "5\n"
                  "x=(\n"
                  "1\n"
                  "2\n"
                  "a\\\n"
                  "b\n"
                  "echo\n"
                  "a\n"
                  "\\\n"
                  "b\n"
                  "a\n"
                  "\\\n"
                  "a\n"
                  "''\n"
                  "\\\n"
                  "x=(\n"
                  "1\n"
                  "\\\n"
                  "plugins=(\n"
                  "git\n"
                  "\\\n"
                  "docker\n"
                  ")\n"
                  "[echo]['a \\]\n"
                  "[echo][$(a \\]\n"
                  "[echo][`a \\]\n"
                  "[echo][${a \\]\n"
                  "[echo][a\\\\\\]\n"
                  "[echo][\\\\\\]\n"
                  "[x=(][1][2][)][\\\\\\]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

TEST(ExpansionM13Review, Round26ZWithSplitFlags) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(a=(b 'a c' '' B); IFS=,; print -rl -- ${(fz)a}; print -rl -- )zsh"
                  R"zsh(${(fz)=a:-z}; IFS=; print -rl -- ${(s:,:z)a}; A=(65 '' 97); )zsh"
                  R"zsh(print -rl -- ${(Uzf)A/a/X}; IFS=$' \t\n'; x=$'a b\nc d'; )zsh"
                  R"zsh(print -rl -- ${(fz)x}; print -rl -- ${(s: :z)x} )zsh"));
  EXPECT_EQ(r.out, "b,a\n"
                  "c,,B\n"
                  "b,a\n"
                  "c,,B\n"
                  "ba\n"
                  "cB\n"
                  "6597\n"
                  "a\n"
                  "b\n"
                  "c\n"
                  "d\n"
                  "a\n"
                  "b\n"
                  ";\n"
                  "c\n"
                  "d\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// Under SH_WORD_SPLIT in a word that stays one word, an (e) over a nested
// or operand value whose active :s replacement $IFS cuts runs nothing, and
// (Q) keeps the mark under SH_WORD_SPLIT unquoted (no stderr marker).
TEST(ExpansionM13Review, Round26ShWordSplitCutReplacementRunsNothing) {
  Utf8Ctype loc;
  Shell sh;
  auto r = sh.run(R"zsh(setopt shwordsplit; x=ab; )zsh"
                  R"zsh(v=${(e)${x:s/b/$(print -u2 F3)/}}; print -r -- $v; )zsh"
                  R"zsh(v=${(e)${:-${x:s/b/$(print -u2 F3)/}}}; print -r -- $v; )zsh"
                  R"zsh([[ ${(e)${:-${x:s/b/$(print -u2 F3)/}}} = q ]]; print $?; )zsh"
                  R"zsh(print -rl -- ${(e)${(Q)${(s.:.)x:s/b/\$(print -u2 F)/}}})zsh");
  EXPECT_EQ(r.out, "a$(print -u2 F3)\na$(print -u2 F3)\n1\na$(print\n-u2\nF)\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// (z) of an array assignment's elements as zsh's lexer gives them: `#` is
// a plain word, backslash-newline is dropped, `;` `|` `&` `<` `>` are words
// of their own, an unclosed quote runs to the end, and a `name=(` after a
// newline or an operator starts a nested array; a comment the lexer
// dropped from a word stays, `( )` is one word, a backslash-newline before
// a `name=(` keeps it an array, `;&` `;|` `&|` `&!` (written `&|`) and
// fi/coproc… keep command position, a trailing `\` after an operator
// (or a `(` that starts a command) is a word, and a word the lexer read
// past (`a[$#x]`) keeps its own text.
TEST(ExpansionM13Review, Round27ZArrayElementsAsTheLexer) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(z() { print -r -- "[${(j:][:)${(z)1}}]"; }; z $'plugins=(\n  )zsh"
                  R"zsh(git  # vcs\n  docker\n)'; z 'a=(b # in c)'; z $'x=(a \\\n )zsh"
                  R"zsh(b)'; z 'a=(1 "2 3'; z "a=(1 '2 3"; z 'a=(1;2'; z 'a=(1>2 3&&4 )zsh"
                  R"zsh(a<1-2>b x|y)'; z $'a=(b\nc=(d e) f)'; z 'a=(b c=(d e) f)'; z )zsh"
                  R"zsh('echo $(a # b)'; z 'local a=(1 # x)'; z 'g ( ) { if true; )zsh"
                  R"zsh(then a=(1 2'; z $'a=(1) \\\n  b=(2 3)'; z $'echo a && \\\n  )zsh"
                  R"zsh(x=(1 2)'; z $'\\\nx=(1 2)'; z 'x=(a ;& b ;| c &| d &! e f() )zsh"
                  R"zsh(g)'; z 'echo a &! x=(1)'; z 'echo a ;| x=(1)'; z 'fi x=(1)'; )zsh"
                  R"zsh(z 'coproc x=(1)'; z 'echo a;\'; z 'echo a>\'; z 'echo (\'; z )zsh"
                  R"zsh('(\'; z 'echo a &!\'; z $'typeset a[$#x] y\nunset a[$#a]; b'; )zsh"
                  R"zsh(z 'a[$#x] b'; z 'echo a[$#x] b'; z 'a[1]=(x y) b' )zsh"));
  EXPECT_EQ(r.out, "[plugins=(][;][git][#][vcs][;][docker][;][)]\n"
                  "[a=(][b][#][in][c][)]\n"
                  "[x=(][a][b][)]\n"
                  "[a=(][1][\"2 3]\n"
                  "[a=(][1]['2 3]\n"
                  "[a=(][1][;][2]\n"
                  "[a=(][1>][2][3][&&][4][a<1-2>b][x][|][y][)]\n"
                  "[a=(][b][;][c=(][d][e][)][f][)]\n"
                  "[a=(][b][c=(d e)][f][)]\n"
                  "[echo][$(a # b)]\n"
                  "[local][a=(1 # x)]\n"
                  "[g][( )][{][if][true][;][then][a=(][1][2]\n"
                  "[a=(][1][)][b=(][2][3][)]\n"
                  "[echo][a][&&][x=(][1][2][)]\n"
                  "[x=(][1][2][)]\n"
                  "[x=(][a][;&][b][;|][c][&|][d][&|][e][f][()][g][)]\n"
                  "[echo][a][&|][x=(][1][)]\n"
                  "[echo][a][;|][x=(][1][)]\n"
                  "[fi][x=(][1][)]\n"
                  "[coproc][x=(][1][)]\n"
                  "[echo][a][;][\\]\n"
                  "[echo][a][>][\\]\n"
                  "[echo][(\\]\n"
                  "[(][\\]\n"
                  "[echo][a][&|][\\]\n"
                  "[typeset][a[$#x]][y][;][unset][a[$#a]][;][b]\n"
                  "[a[$#x]][b]\n"
                  "[echo][a[$#x]][b]\n"
                  "[a[1]=(][x][y][)][b]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// (z) of `(( … ))` is one word as written, as zsh has it; after `for` it
// is `((`, each part with its `;`, and `))`; an unclosed one is the rest of
// the text, or `(` `(` when a `)` follows.
TEST(ExpansionM13Review, Round29ZArithmeticIsOneWord) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(z() { print -r -- "[${(j:][:)${(z)1}}]"; }; z 'if (( $#x > 1 )zsh"
                  R"zsh()); then echo; fi'; z '(($#x))'; z '(( 16#ff )) && y=(1 2)'; )zsh"
                  R"zsh(z '((  a  ))'; z 'while (( $#argv )); do shift; done'; z 'for )zsh"
                  R"zsh((( i=0; i<$#a; i++ )) do x; done'; z '(( a'; z '(( a )'; z )zsh"
                  R"zsh('((a);b)'; z $'(( a\nb ))' )zsh"));
  EXPECT_EQ(r.out, "[if][(( $#x > 1 ))][;][then][echo][;][fi]\n"
                  "[(($#x))]\n"
                  "[(( 16#ff ))][&&][y=(][1][2][)]\n"
                  "[((  a  ))]\n"
                  "[while][(( $#argv ))][;][do][shift][;][done]\n"
                  "[for][((][i=0;][i<$#a;][i++ ][))][do][x][;][done]\n"
                  "[(( a]\n"
                  "[(][(][a][)]\n"
                  "[(][(][a][)][;][b][)]\n"
                  "[(( a\n"
                  "b ))]\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

// An unclosed `((` is the rest of the text as one word, `(` `(` only when a
// `)` that is not `))` ends it; after a `for` that starts a command it is
// `((` and the parts, after `for` as an argument `((` and the words.  (Q)
// keeps a trailing backslash inside an unclosed `$(`, and a `''` that ends
// a longer word is no empty word before a trailing ` \`.
TEST(ExpansionM13Review, Round30ZUnclosedArithmeticAndQuotes) {
  Utf8Ctype loc;
  Shell sh;
  TempDir dir;
  auto r = sh.run(in(dir, R"zsh(z() { print -r -- "[${(j:][:)${(z)1}}]"; }; q() { print -r -- )zsh"
                  R"zsh("[${(Q)1}]"; }; z 'if (( $#a > $(wc -l) '; z '(( x = (1+2) * )zsh"
                  R"zsh(3'; z 'elif (( $cache[(I)$words[CURRENT-1]] ||'; z '(( a ) )zsh"
                  R"zsh(b'; z 'for ((;'; z 'for ((i=0; i<3'; z 'print for ((;;)) {'; )zsh"
                  R"zsh(z 'x; for ((;;)) do'; q '$(a \'; q 'x$(a \'; q '$((1 \'; q 'a )zsh"
                  R"zsh(\'; q '<(a \'; q "'\$(a' \\"; z 'echo a'"''"' \'; z "'x''' )zsh"
                  R"zsh(\\"; z "a '' '' \\"; s='$(a \'; print -rl -- ${(Qz)s} )zsh"));
  EXPECT_EQ(r.out, "[if][(( $#a > $(wc -l) ]\n"
                  "[(( x = (1+2) * 3]\n"
                  "[elif][(( $cache[(I)$words[CURRENT-1]] ||]\n"
                  "[(][(][a][)][b]\n"
                  "[for][((][;]\n"
                  "[for][((][i=0;][i<3]\n"
                  "[print][for][((][;;][)][)][{]\n"
                  "[x][;][for][((][;][;][))][do]\n"
                  "[$(a \\]\n"
                  "[x$(a \\]\n"
                  "[$((1 \\]\n"
                  "[a ]\n"
                  "[<(a ]\n"
                  "[$(a ]\n"
                  "[echo][a''][\\]\n"
                  "['x'''][\\]\n"
                  "[a][''][''][\\]\n"
                  "$(a \\\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.rc, 0);
}

}  // namespace jfsh::test
