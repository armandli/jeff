// M20 phase 20p: zsh/db/gdbm as zsh 5.9's V11db_gdbm expects it
// (jfsh/tests/ztst/skip.txt): the database kept in the very file named,
// `+=` storing each pair, a tie made where a local was staying local and
// going with its scope or an unset, the read-only `$zgdbm_tied`, and a
// forked shell's store seen by the parent.  Then the items 20o's review
// left: a word added to an array's range, `+=` through a numeric
// parameter's whole range, and `-v` on a subscript whose parentheses
// don't pair (checked against zsh 5.9, `zsh -f`).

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

// A scratch directory with `d` set to it, or nothing when the shell was
// built without a database library (ztie says so).
struct DbDir {
  TempDir td;
  bool    available = false;

  DbDir() {
    Shell sh;
    auto r = sh.run_script("zmodload zsh/db/gdbm; ztie -d db/gdbm -f '" + db("zq_probe")
                           + "' zq_p && zuntie zq_p");
    available = r.rc == 0;
  }
  str db(strv name) const { return (td.path / str(name)).string(); }
  str script(strv body) const { return "zmodload zsh/db/gdbm\nd='" + td.path.string() + "'\n"
                                       + str(body); }
};

#define NEED_DB(dir)                                                     \
  if (not (dir).available) GTEST_SKIP() << "built without a database library"

// V11 #15: a read-only tie of a file that isn't there fails, and a
// writer's tie makes the very file named (no `.db` beside it).
TEST(GdbmM20p, DatabaseIsTheFileNamed) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("ztie -r -d db/gdbm -f $d/zq_db zq_r 2>/dev/null; echo $?\n"
                    "ztie -d db/gdbm -f $d/zq_db zq_w; zq_w[k]=v; zuntie zq_w\n"
                    "print -r -- $d/zq_db*(:t)\n"
                    "ztie -r -d db/gdbm -f $d/zq_db zq_r; echo $zq_r[k]; zuntie -u zq_r\n"
                    "(cd $d; ztie -d db/gdbm -f zq_db zq_w; cd /; zq_w[j]=w; echo $zq_w[k])\n"
                    "ztie -r -d db/gdbm -f $d/zq_db zq_r; echo $zq_r[j]; zuntie -u zq_r\n"),
         "1\nzq_db\nv\nv\nw\n");
}

// V11 #16: `+=( k v … )` stores each pair, what the database has staying;
// `=( … )` replaces it, an odd count refused.
TEST(GdbmM20p, AppendStoresEachPair) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("ztie -d db/gdbm -f $d/zq_db zq_h\n"
                    "zq_h+=( a b ); zq_h+=( c d ); echo $zq_h[a] $zq_h[c]\n"
                    "print -r -- ${(okv)zq_h}\n"
                    "zq_h=( x y ); print -r -- ${(kv)zq_h}\n"
                    "(zq_h=( z )); echo $?; print -r -- ${(kv)zq_h}\n"
                    "zq_h=(); echo ${#zq_h}\n"
                    "zuntie zq_h\n"),
         "b d\na b c d\nx y\n1\nx y\n0\n",
         "jfsh:7: bad set of key/value pairs for associative array\n");
}

// V11 #19, #20: a tie made where a local is stays local
// (association-local-special) and is untied with the local's scope, the
// outer parameter back; one made in a function without a local is global.
TEST(GdbmM20p, LocalTieGoesWithItsScope) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("ztie -d db/gdbm -f $d/zq_db zq_w; zq_w[a]=b; zuntie zq_w\n"
                    "local -a zq_t=( fromarray )\n"
                    "() {\n"
                    "  local -a zq_t\n"
                    "  ztie -d db/gdbm -f $d/zq_db zq_t\n"
                    "  echo ${(t)zq_t} $zq_t[a] $zgdbm_tied\n"
                    "}\n"
                    "echo $zq_t[1] ${(t)zq_t} ${#zgdbm_tied}\n"
                    "f() { ztie -d db/gdbm -f $d/zq_db zq_g; }; f\n"
                    "echo ${(t)zq_g} $zq_g[a] $zgdbm_tied\n"
                    "unset zq_g; echo ${+zq_g} ${#zgdbm_tied}\n"),
         "association-local-special b zq_t\nfromarray array 0\n"
         "association-special b zq_g\n0 0\n");
}

// V11 #21, #22: $zgdbm_tied lists the tied names, oldest first; it is a
// read-only array (zsh's ROARRPARAMDEF, not special).
TEST(GdbmM20p, ZgdbmTiedIsAReadOnlyArray) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("echo $zgdbm_tied ${#zgdbm_tied} ${(t)zgdbm_tied}\n"
                    "ztie -d db/gdbm -f $d/zq_db zq_a\n"
                    // (A second file: GDBM's writer holds its file's lock.)
                    "ztie -d db/gdbm -f $d/zq_db2 zq_b; zuntie zq_b\n"
                    "ztie -r -d db/gdbm -f $d/zq_db2 zq_b\n"
                    "typeset -p zgdbm_tied\n"
                    "zuntie zq_a; echo $zgdbm_tied\n"
                    "(unset zgdbm_tied); echo $?\n"
                    "(zuntie zq_b; echo not-reached); echo $?\n"
                    "zuntie -u zq_b; echo $? ${#zgdbm_tied}\n"),
         "0 array-readonly\ntypeset -ar zgdbm_tied=( zq_a zq_b )\nzq_b\n1\n1\n0 0\n",
         "jfsh:9: read-only variable: zgdbm_tied\njfsh:10: read-only variable: zq_b\n");
}

// V11 #29: a store made in a forked shell (a pipeline's, a subshell's) is
// in the file when it ends, and the parent's later stores keep it.
TEST(GdbmM20p, ForkedStoreIsSeen) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("ztie -d db/gdbm -f $d/zq_db zq_d\n"
                    "fun() { while read line; do echo $line; done }\n"
                    "eval 'zq_d[testkey]=value1' | fun\n"
                    "echo $zq_d[testkey]\n"
                    "for i in {1..200}; do zq_d[p$i]=$i; done\n"
                    "(for i in {1..200}; do zq_d[c$i]=$i; done)\n"
                    "for i in {201..400}; do zq_d[p$i]=$i; done\n"
                    "zuntie zq_d\n"
                    "ztie -r -d db/gdbm -f $d/zq_db zq_d\n"
                    "echo ${#zq_d} $zq_d[c200] $zq_d[p400]\n"
                    "zuntie -u zq_d\n"),
#ifdef JFSH_HAVE_GDBM
         // (A handle GDBM keeps open undoes what the child stored, in zsh too.)
         "value1\n401 400\n");
#else
         "value1\n601 200 400\n");
#endif
}

// A background job storing while the shell reads: each operation holds
// the file's lock (shared to read, exclusive to write) and a read opens
// it read-only, so no store is lost and no read sees a torn one.
TEST(GdbmM20p, BackgroundWriterWhileReading) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("ztie -d db/gdbm -f $d/zq_db zq_h\n"
                    "zq_h[seed]=1\n"
                    "( for i in {1..1000}; do zq_h[c$i]=$i; done ) &\n"
                    "for i in {1..2000}; do : $zq_h[seed]; done\n"
                    "wait; echo ${#zq_h} $zq_h[c1000]\n"
                    "zq_h=( a b ); echo ${(kv)zq_h}\n"),
#ifdef JFSH_HAVE_GDBM
         "1\na b\n");   // (the shell's handle has the file as it was, in zsh too)
#else
         "1001 1000\na b\n");
#endif
}

// A private parameter tied stays private: a function it calls doesn't
// see it, and it goes with its scope.  (zsh 5.9 unchecked: no gdbm.)
TEST(GdbmM20p, PrivateTieStaysPrivate) {
  DbDir dir;
  NEED_DB(dir);
  expect(dir.script("zmodload zsh/param/private\n"
                    "f() { private zq_p=1; ztie -d db/gdbm -f $d/zq_db zq_p; zq_p[a]=1; g; }\n"
                    "g() { echo g:${(t)zq_p}; }\n"
                    "f; echo top:${+zq_p}:$#zgdbm_tied\n"
                    "f() { private zq_q=2; g2; }; g2() { echo g2:${+zq_q}; }; f\n"),
         "g:\ntop:0:0\ng2:0\n");
}

// 20o's review: a word added to a range of an array goes by the range's
// end alone (zsh's assignsparam with ASSPM_AUGMENT): the element before
// an end N > 0, else the one N counts from the end, or none in front; a
// range that is the whole array (start 0, end -1) takes a new element
// (under KSH_ARRAYS, the word goes onto element 0).
TEST(GdbmM20p, WordAddedToAnArrayRange) {
  expect("for s in 3,1 4,1 1,0 2,1 5,2 2,3 -1,-3 -1 -5 1,-1 0,-1 3,-6 -5,0 1,6; do\n"
         "  a=(a b c d); eval \"a[$s]+=x\"; print -r -- \"$s: ${(j:|:)a[@]}\"\n"
         "done\nsetopt ksharrays\n"
         "for s in 1,-5 2,0 0,-1 1,-1 2,-4 -1; do\n"
         "  a=(a b c d); eval \"a[$s]+=x\"; print -r -- \"k$s: ${(j:|:)a[@]}\"\n"
         "done\n",
         "3,1: ax|b|c|d\n4,1: ax|b|c|d\n1,0: ax|a|b|c|d\n2,1: ax|b|c|d\n5,2: a|bx|c|d\n"
         "2,3: a|b|cx|d\n-1,-3: a|bx|c|d\n-1: a|b|c|dx\n-5: x|a|b|c|d\n1,-1: a|b|c|d|x\n"
         "0,-1: a|b|c|d|x\n3,-6: x|a|b|c|d\n-5,0: ax|a|b|c|d\n1,6: a|b|c|d||x\n"
         "k1,-5: x|a|b|c|d\nk2,0: ax|b|c|d\nk0,-1: ax|b|c|d\nk1,-1: a|b|c|dx\n"
         "k2,-4: ax|b|c|d\nk-1: a|b|c|dx\n");
}

// 20o's review: `+=` on a number adds through a range that is its whole
// value (`j[1,-1]`, `j[0,-1]`; KSH_ARRAYS `j[0,-1]`); any other is a
// slice, refused.
TEST(GdbmM20p, NumberAddedThroughItsWholeRange) {
  expect("integer j=5; j[1,-1]+=1; j[0,-1]+=2; echo $j\n"
         "float f=1.5; f[1,-1]+=1; echo $f\n"
         "(j[1,2]+=1); (j[2,-1]+=1); (j[1]+=1); echo $j\n"
         "setopt ksharrays; j[0,-1]+=1; echo $j; (j[1,-1]+=1)\n"
         "unsetopt ksharrays\n"
         "integer i=1 j=5; j[i++,-1]+=1; echo i=$i j=$j\n"
         "integer i=0 j=5; j[i++,-1]+=1; echo i=$i j=$j\n"
         "integer i=0 j=5; (j[i++,i++]+=1); j[2,0]=7; echo i=$i j=$j\n",
         "8\n2.500000000e+00\n8\n9\ni=2 j=6\ni=1 j=6\ni=0 j=7\n",
         "jfsh:3: attempt to add to slice of a numeric variable\n"
         "jfsh:3: attempt to add to slice of a numeric variable\n"
         "jfsh:3: attempt to add to slice of a numeric variable\n"
         "jfsh:4: attempt to add to slice of a numeric variable\n"
         "jfsh:8: attempt to add to slice of a numeric variable\n");
}

// 20o's review: `-v` on a subscript whose parentheses don't pair is an
// invalid subscript (zsh's parse_subscript): the line ends, status 0.
TEST(GdbmM20p, VWithUnpairedParenthesesIsInvalid) {
  expect("a=(x y)\n"
         "( [[ -v a[(i)\\(] ]]; echo not-reached ); echo $?\n"
         "( [[ -v a[\\(] ]] ); echo $?\n"
         "[[ -v a[(r)y] ]]; echo $?\n",
         "0\n0\n0\n",
         "jfsh:2: invalid subscript\njfsh:3: invalid subscript\n");
}

}  // namespace
}  // namespace jfsh
