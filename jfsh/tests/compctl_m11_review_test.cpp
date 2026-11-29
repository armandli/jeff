// Tests for the M11 review of zsh/compctl: compctl's parsing, listing and
// errors, and completion through it (+ alternatives, -x conditions, -T,
// pattern compctls, compcall), with expected values from zsh 5.9.

#include <fstream>

#include <gtest/gtest.h>

#include <shell_fixture.h>

#include <jfsh/editor/completion.h>
#include <jfsh/editor/zle.h>
#include <jfsh/history/history.h>

namespace jfsh::test {

namespace {

Run compctl(Shell& sh, const str& src) { return sh.run("zmodload zsh/compctl\n" + src); }

// The words completion offers at the end of `line`.
vec<str> words(Shell& sh, strv line) {
  vec<str> v;
  for (const auto& m : sh.ctx.zle->completion->complete(line, line.size()).matches)
    v.push_back(m.word);
  return v;
}

}  // namespace

TEST(CompctlM11Review, DefaultListing) {
  Shell sh;
  auto r = compctl(sh, "compctl; compctl -L");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "COMMAND -c -tn\n"
            "DEFAULT -f -tn\n"
            "FIRST\n"
            "compctl -C -c -tn\n"
            "compctl -D -f -tn\n"
            "compctl -T\n");
}

TEST(CompctlM11Review, FlagsListedInZshOrder) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -g '*.c' -K func -F -o -v -a -A -B -e -b -u -j -z -E -d -n -p -s 'x y' "
      "-l '' -h '' -W /tmp -H 10 pat cc; compctl -L cc\n"
      "compctl -f -/ ls; compctl -L ls\n"
      "compctl -k hosts -S : -P @ -X expl -M 'm:{a-z}={A-Z}' ssh; compctl -L ssh\n"
      "compctl -NOZImwqUnRG a; compctl -L a\n"
      "compctl -J grp -V grp2 b; compctl -12 c; compctl -Y '%d' d; compctl -L b c d\n"
      "compctl -H 0 '*' e; compctl -tx f; compctl -k \"a'b\" g; compctl -L e f g");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "compctl -aovbAFpEjzBuden -K func -g '*.c' -s 'x y' -l '' -h '' -W /tmp -H 10 pat cc\n"
            "compctl -f/ ls\n"
            "compctl -M 'm:{a-z}={A-Z}' -k hosts -X expl -P @ -S : ssh\n"
            "compctl -aqINOZUnmw a\n"
            "compctl -V grp2 b\n"
            "compctl -2 c\n"
            "compctl - -Y %d d\n"
            "compctl -H 0 '' e\n"
            "compctl -tx f\n"
            "compctl -k 'a'\\''b' g\n");
}

TEST(CompctlM11Review, ListingOrderAndPatterns) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -f ls cat; compctl -c 'a*' 'b?'; compctl -k x zz; compctl -L; compctl\n"
      "compctl + 'a*'; compctl -L 'b?'");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "compctl -c 'b?'\n"
            "compctl -c 'a*'\n"
            "compctl -f cat\n"
            "compctl -f ls\n"
            "compctl -k x zz\n"
            "compctl -C -c -tn\n"
            "compctl -D -f -tn\n"
            "compctl -T\n"
            "'b?' -c\n"
            "'a*' -c\n"
            "cat -f\n"
            "ls -f\n"
            "zz -k x\n"
            "COMMAND -c -tn\n"
            "DEFAULT -f -tn\n"
            "FIRST\n"
            "compctl -c 'b?'\n");
}

TEST(CompctlM11Review, ListingByFlag) {
  Shell sh;
  auto r = compctl(sh, "compctl -f ls; compctl -c cat; compctl -f; compctl -L -c; compctl -Q");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "ls -f\n"
            "DEFAULT -f -tn\n"
            "compctl -c cat\n"
            "compctl -C -c -tn\n");
}

TEST(CompctlM11Review, Alternatives) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -f + -c ls; compctl -f + -c + -k a l2; compctl -f + - l3; compctl -L ls l2 l3\n"
      "compctl ls; compctl -L ls");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "compctl -f + -c ls\n"
            "compctl -f + -c + -k a l2\n"
            "compctl -f + l3\n"
            "compctl ls\n");
  r = compctl(sh, "compctl -f + -- ls");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.err, "jfsh:compctl:2: bad option: --\n");
}

TEST(CompctlM11Review, ExtendedConditions) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -x 's[-] p[2,3]' -k '(a b)' - 'c[-1,-f], C[1,x*] w[0,a]' -f - "
      "'n[1,=] N[-1,x] m[2,3] r[a,b] R[x*,y]' -g '*' -- foo; compctl -L foo; compctl | head -1\n"
      "compctl -x 'S[it'\\''s]' -k a -- f2; compctl -x 'p[1][3,4]' -k a -- f3\n"
      "compctl -x 's[-]p[1]' -k a -- f4; compctl -x 'p[a]' -k a -- f5\n"
      "compctl -f -x 's[-]' -k a + -c -- + -c f6; compctl -x 's[-]' -k a -tn -- f7\n"
      "compctl -x 's[-]' -k a - -- f8; compctl -L f2 f3 f4 f5 f6 f7 f8");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "compctl -x 's[-] p[2,3]' -k '(a b)' - 'c[-1,-f] , C[1,x*] w[0,a]' -f - "
            "'n[1,=] N[-1,x] m[2,3] r[a,b] R[x*,y]' -g '*' -- foo\n"
            "foo -x 's[-] p[2,3]' -k '(a b)' - 'c[-1,-f] , C[1,x*] w[0,a]' -f - "
            "'n[1,=] N[-1,x] m[2,3] r[a,b] R[x*,y]' -g '*'\n"
            "compctl -x 'S[it'\\''s]' -k a -- f2\n"
            "compctl -x 'p[1,1][3,4]' -k a -- f3\n"
            "compctl -x 's[-] p[1,1]' -k a -- f4\n"
            "compctl -x 'p[0,0]' -k a -- f5\n"
            "compctl -f -x 's[-]' -k a + -c -- + -c f6\n"
            "compctl -x 's[-]' -tn -k a -- f7\n"
            "compctl -x 's[-]' -k a -- f8\n");
}

TEST(CompctlM11Review, SpecialCompctls) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -C -k foo; compctl -D -g '*.x' + -f; compctl -T -x 'p[1]' -c --\n"
      "compctl -L; compctl");
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(r.out,
            "compctl -C -k foo\n"
            "compctl -D -g '*.x' + -f\n"
            "compctl -T -x 'p[1,1]' -c --\n"
            "COMMAND -k foo\n"
            "DEFAULT -g '*.x' + -f\n"
            "FIRST -x 'p[1,1]' -c\n");
  r = compctl(sh, "compctl -C -f ls; echo $?; compctl -L -C");
  EXPECT_EQ(r.err, "jfsh:compctl:2: extraneous commands ignored\n");
  EXPECT_EQ(r.out, "0\ncompctl -C -f\n");
}

TEST(CompctlM11Review, GlobalMatchers) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -M 'm:{a-z}={A-Z}' 'r:|.=*'; echo $?; compctl -L -M; compctl -M x; echo $?\n"
      "compctl | tail -1");
  EXPECT_EQ(r.err, "jfsh:compctl:2: missing `:'\n");
  EXPECT_EQ(r.out,
            "1\n"
            "compctl -M 'm:{a-z}={A-Z}' 'r:|.=*'\n"
            "1\n"
            "MATCH 'm:{a-z}={A-Z}' 'r:|.=*'\n");
}

TEST(CompctlM11Review, Errors) {
  Shell sh;
  struct Case {
    const char* src;
    const char* err;
  };
  const Case cases[] = {
      {"compctl -T -x", "condition expected after -x"},
      {"compctl -L ls", "no compctl defined for ls"},
      {"compctl -tz a", "invalid retry specification character `z'"},
      {"compctl -tnn a", "too many retry specification characters: `n'"},
      {"compctl -t", "retry specification expected after -t"},
      {"compctl -k", "variable name expected after -k"},
      {"compctl -H 5", "missing pattern after -5"},
      {"compctl -C -D -f", "can't set -D, -T, and -C simultaneously"},
      {"compctl -f + -C ls", "misplaced command completion (-C) flag"},
      {"compctl -x 's[-]' -L -- ls", "illegal use of -L flag"},
      {"compctl -x 's[-]' -k a foo", "missing command names"},
      {"compctl -x 'z[-]' -k a -- foo", "unknown condition code: z"},
      {"compctl -x 's-' -k a -- foo", "expected condition after condition code: s"},
      {"compctl -x 's[-' -k a -- foo", "error after condition code: ["},
      {"compctl -x 'c[1]' -k a -- foo", "error in condition"},
      {"compctl -x 's[-]' -x 'p[1]' -k a -- foo", "recursive extended completion not allowed"},
      {"compctl -M 'q:a=b' x", "unknown match specification character `q'"},
      {"compctl -f -- ls", "bad option: --"},
  };
  for (const auto& c : cases) {
    auto r = compctl(sh, c.src);
    EXPECT_EQ(r.rc, 1) << c.src;
    EXPECT_EQ(r.err, "jfsh:compctl:2: " + str(c.err) + "\n") << c.src;
  }
  // `compctl + name' of nothing is quiet; -y without its argument only warns.
  auto r = compctl(sh, "compctl + ls; echo $?; compctl -y > /dev/null; echo $?");
  EXPECT_EQ(r.out, "0\n0\n");
  EXPECT_EQ(r.err, "jfsh:compctl:2: function/variable expected after -y\n");
}

TEST(CompctlM11Review, CompcallOutsideCompletion) {
  Shell sh;
  auto r = compctl(sh, "compcall");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.err, "jfsh:compcall:2: can only be called from completion function\n");
  r = compctl(sh, "compcall -x");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.err, "jfsh:compcall:2: bad option: -x\n");
}

TEST(CompctlM11Review, CompletionAlternativesAndConditions) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -k '(alpha beta)' foo\n"
      "compctl -x 's[-]' -k '(xyz)' - 'p[2]' -k '(two)' -- bar\n"
      "compctl -k '(nomatch)' + -k '(qqq)' baz\n"
      "compctl -x 'S[--]' -k '(--long)' - 'n[1,=]' -k '(val)' -- opt\n"
      "compctl -x 'c[-1,-o]' -k '(out)' - 'C[-1,-[ab]]' -k '(ab)' - 'w[1,sub]' -k '(subarg)'"
      " -- w1\n"
      "compctl -x 'r[-e,;]' -k '(cmdarg)' -- rr\n"
      "compctl -x 'm[3,3]' -k '(three)' -- mm\n"
      "compctl -x 'N[-1,=]' -k '(nval)' -- nn\n"
      "compctl -x 'p[1]' -k '(first)' - 'p[2,-1]' -k '(rest)' -- pq\n"
      "compctl -x 'R[-*,--]' -k '(inrange)' -- rp\n"
      "compctl -k '(one)' -tn + -k '(onetwo)' t1\n"
      "compctl -k '(one)' -t+ + -k '(onetwo)' t2");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "foo al"), (vec<str>{"alpha"}));
  EXPECT_EQ(words(sh, "bar -"), (vec<str>{"-xyz"}));
  EXPECT_EQ(words(sh, "bar a "), (vec<str>{"two"}));
  EXPECT_EQ(words(sh, "bar zz"), (vec<str>{}));
  EXPECT_EQ(words(sh, "baz q"), (vec<str>{"qqq"}));
  EXPECT_EQ(words(sh, "opt --l"), (vec<str>{"--long"}));
  EXPECT_EQ(words(sh, "opt a=v"), (vec<str>{"a=val"}));
  EXPECT_EQ(words(sh, "w1 -o o"), (vec<str>{"out"}));
  EXPECT_EQ(words(sh, "w1 -a a"), (vec<str>{"ab"}));
  EXPECT_EQ(words(sh, "w1 sub s"), (vec<str>{"subarg"}));
  EXPECT_EQ(words(sh, "w1 x s"), (vec<str>{}));
  EXPECT_EQ(words(sh, "rr -e c"), (vec<str>{"cmdarg"}));
  EXPECT_EQ(words(sh, "rr c"), (vec<str>{}));
  EXPECT_EQ(words(sh, "mm a t"), (vec<str>{"three"}));
  EXPECT_EQ(words(sh, "mm t"), (vec<str>{}));
  EXPECT_EQ(words(sh, "nn a=b=n"), (vec<str>{"a=b=nval"}));
  EXPECT_EQ(words(sh, "pq f"), (vec<str>{"first"}));
  EXPECT_EQ(words(sh, "pq a b r"), (vec<str>{"rest"}));
  EXPECT_EQ(words(sh, "rp -a -- i"), (vec<str>{"inrange"}));
  EXPECT_EQ(words(sh, "t1 on"), (vec<str>{"one"}));
  EXPECT_EQ(words(sh, "t2 on"), (vec<str>{"one", "onetwo"}));
}

TEST(CompctlM11Review, CompletionFirstAndPatterns) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -T -k '(first)'\n"
      "compctl -k '(own)' t3\n"
      "compctl -k '(pat)' 'pq*'\n"
      "compctl -k '(own)' pqr");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "t3 f"), (vec<str>{"first"}));
  EXPECT_EQ(words(sh, "t3 o"), (vec<str>{"own"}));
  EXPECT_EQ(words(sh, "pqr p"), (vec<str>{"pat"}));
  // -tn: no going on to the command's own compctl.
  r = compctl(sh, "compctl -T -k '(first)' -tn");
  EXPECT_EQ(words(sh, "t3 o"), (vec<str>{}));
}

TEST(CompctlM11Review, CompletionParametersAndSuffix) {
  Shell sh;
  auto r = compctl(sh,
      "myvar_zz=1; typeset -a myarr_zz; typeset -A myhash_zz; typeset -i myint_zz\n"
      "export myenv_zz=1\n"
      "compctl -A a1; compctl -I i1; compctl -E e1; compctl -N n1; compctl -p p1\n"
      "compctl -k '(alpha)' -P @ -S : pp");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "a1 my"), (vec<str>{"myarr_zz"}));
  EXPECT_EQ(words(sh, "i1 my"), (vec<str>{"myint_zz"}));
  EXPECT_EQ(words(sh, "e1 my"), (vec<str>{"myenv_zz"}));
  EXPECT_EQ(words(sh, "n1 my"), (vec<str>{}));   // zsh's -N finds nothing
  EXPECT_EQ(words(sh, "p1 myen"), (vec<str>{}));
  EXPECT_EQ(words(sh, "pp @a"), (vec<str>{"@alpha:"}));
}

TEST(CompctlM11Review, CompletionFilesWithDirectory) {
  TempDir td;
  sf::create_directory(td.path / "sub");
  for (const char* f : {"a.c", "x.h", "sub/f1"}) s::ofstream(td.path / f) << "";
  str dir = td.path.string();
  Shell sh;
  auto r = compctl(sh, "compctl -g '*.h *.c' c2; compctl -W " + dir + "/sub -f wd\n"
                       "dl=(" + dir + "/sub .); compctl -W dl -f wd2");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "c2 " + dir + "/x"), (vec<str>{"x.h"}));
  EXPECT_EQ(words(sh, "c2 " + dir + "/"), (vec<str>{"a.c", "x.h"}));
  EXPECT_EQ(words(sh, "wd f"), (vec<str>{"f1"}));
  EXPECT_EQ(words(sh, "wd2 f"), (vec<str>{"f1"}));
}

TEST(CompctlM11Review, CompletionCommandKinds) {
  Shell sh;
  auto r = compctl(sh,
      "compctl -m mc; compctl -w wc; compctl -d -B dbc; compctl -de -B debc\n"
      "disable printf; fzz() {}; fzy() {}; disable -f fzy; compctl -F fc; compctl -dF dfc");
  ASSERT_EQ(r.rc, 0) << r.err;
  // -m: external commands only (ls, not the print builtin).
  auto m = words(sh, "mc ls");
  EXPECT_NE(s::find(m.begin(), m.end(), "ls"), m.end());
  m = words(sh, "mc print");
  EXPECT_EQ(s::find(m.begin(), m.end(), "print"), m.end());
  EXPECT_EQ(words(sh, "wc fore"), (vec<str>{"foreach"}));
  EXPECT_EQ(words(sh, "wc repe"), (vec<str>{"repeat"}));
  EXPECT_EQ(words(sh, "dbc pr"), (vec<str>{"printf"}));
  auto de = words(sh, "debc printf");
  EXPECT_NE(s::find(de.begin(), de.end(), "printf"), de.end());
  EXPECT_EQ(words(sh, "fc fz"), (vec<str>{"fzz"}));
  EXPECT_EQ(words(sh, "dfc fz"), (vec<str>{"fzy"}));
}

TEST(CompctlM11Review, CompletionJobs) {
  Shell sh;
  auto r = compctl(sh, "sleep 101 &\ncompctl -j jc; compctl -r rc; compctl -z zc");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "jc sl"), (vec<str>{"sleep 101"}));
  EXPECT_EQ(words(sh, "rc sl"), (vec<str>{"sleep 101"}));
  EXPECT_EQ(words(sh, "zc sl"), (vec<str>{}));
  (void)sh.run("kill %1; wait");
}

TEST(CompctlM11Review, CompletionHistoryWords) {
  Shell sh;
  HistoryManager hist{HistOptions{}};
  hist.add(": hword1 $skip hword2 x");
  hist.add(": other hword3");
  sh.ctx.history = &hist;
  auto r = compctl(sh, "compctl -H 0 '' hc; compctl -H 1 '' h1");
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(words(sh, "hc hword"), (vec<str>{"hword1", "hword2", "hword3"}));
  EXPECT_EQ(words(sh, "hc oth"), (vec<str>{"other"}));
  EXPECT_EQ(words(sh, "hc $sk"), (vec<str>{}));
  EXPECT_EQ(words(sh, "h1 hword"), (vec<str>{"hword3"}));
  sh.ctx.history = nullptr;
}

TEST(CompctlM11Review, Compcall) {
  Shell sh;
  auto r = compctl(sh,
      "_f() { compcall }; _g() { compcall -T }\n"
      "compctl -T -k '(tfirst)'; compctl -k '(viacall)' cc9");
  ASSERT_EQ(r.rc, 0) << r.err;
  auto& eng = *sh.ctx.zle->completion;
  auto via = [&](strv line, const str& fn) {
    vec<str> v;
    for (const auto& m : eng.complete_with(line, line.size(), fn, {}).matches) v.push_back(m.word);
    return v;
  };
  EXPECT_EQ(via("cc9 v", "_f"), (vec<str>{"viacall"}));
  EXPECT_EQ(via("cc9 t", "_f"), (vec<str>{}));
  EXPECT_EQ(via("cc9 t", "_g"), (vec<str>{"tfirst"}));
}

}  // namespace jfsh::test
