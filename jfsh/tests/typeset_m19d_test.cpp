// M19 phase 19d: the typeset and parameter leftovers of 19c, checked
// against zsh 5.9 (`zsh -f -c`): TYPESET_TO_UNSET, `functions -c`,
// `name=([key]=value …)`, types taken away by typeset (+i, +F, +E, +a,
// +A), $0 as a parameter, `unset ARGC`, ${(AA)…::=…} on a tie and its
// errors' order, (k) on an array's subscript; and, from zsh master's
// sources (zsh 5.9 has no named references), a reference reaching a
// private parameter.

#include <cstdio>

#include <fstream>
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

// `script` run by the jfsh binary (`-f`): standard output and error.
str binary(strv script) {
  test::TempDir dir;
  auto file = dir.path / "script";
  std::ofstream{file} << script << '\n';
  str cmd = str(JFSH_BINARY) + " --norouter -f '" + file.string() + "' 2>&1 </dev/null";
  std::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {};
  str o;
  char buf[256];
  while (std::fgets(buf, sizeof buf, p)) o += buf;
  ::pclose(p);
  return o;
}

// TYPESET_TO_UNSET: what typeset makes (or makes again) with no value is
// declared but unset: `typeset -p` and listings show its type and name,
// ${(t)…} its type, $parameters nothing; a value of any kind sets it.
TEST(TypesetM19d, TypesetToUnset) {
  str on = "setopt typesettounset\n";
  expect(on + "typeset x; echo ${+x} ${x-unset}; typeset -p x", "0 unset\ntypeset x\n");
  expect(on + "typeset -i x; echo ${+x} \"[$x]\"; typeset -p x; x+=1; echo $x",
         "0 []\ntypeset -i x\n1\n");
  expect(on + "typeset -i x; x=3+4; typeset -p x", "typeset -i x=7\n");
  expect(on + "typeset -a x; typeset -p x; x+=(a); typeset -p x",
         "typeset -a x\ntypeset -a x=( a )\n");
  expect(on + "typeset -A h; typeset -p h; h[k]=v; typeset -p h",
         "typeset -A h\ntypeset -A h=( [k]=v )\n");
  expect(on + "typeset -F x; typeset -p x; typeset -Z3 n; typeset -p n; typeset -i 16 b; "
              "typeset -p b",
         "typeset -F x\ntypeset -Z3 n\ntypeset -i16 b\n");
  expect(on + "typeset x=; echo ${+x}; x=1; typeset x; echo ${+x}", "1\nx=1\n1\n");
  // Declared again: still unset, nothing shown.
  expect(on + "typeset x; typeset x; echo ${+x}", "0\n");
  expect(on + "typeset -x x; env | grep '^x='; echo ${+x}", "0\n");
  expect(on + "readonly x; echo ${+x}; typeset -p x", "0\ntypeset -r x\n");
  expect(on + "typeset -t x; typeset -p x; typeset +m x; typeset -m x; typeset -t",
         "typeset -t x\ntagged x\nx\n");
  expect(on + "typeset -i x; echo ${(t)x}; typeset -a y; echo ${(t)y}; "
              "f() { local z; echo ${(t)z} \"[${parameters[z]}]\" }; f",
         "integer\narray\nscalar-local []\n");
  expect(on + "f() { local x; echo ${+x}; typeset -p x; local | grep -x 'local x' }; x=glob; f",
         "0\ntypeset x\nlocal x\n");
  expect(on + "typeset -T X x; echo ${+X} ${+x}; typeset -p X x",
         "0 0\ntypeset -T X x\ntypeset -aT X x\n");
  // A type change to or from an array or association keeps no value.
  expect(on + "a=(1 2); typeset -i a; echo ${+a}; typeset -p a; x=abc; typeset -i x; "
              "typeset -p x",
         "0\ntypeset -i a\ntypeset -i x=0\n");
  // A named reference's placeholder is unset too.
  expect(on + "typeset -n r; typeset -p r; echo ${+r} ${(!)r-unset}; typeset -n",
         "typeset -n r\n0 unset\nr\n");
  // An association left so takes pairs (review 1).
  expect(on + "f() { local -A h; h=([k]=v); typeset -p h }; f; typeset -A g; g+=([k]=v); "
              "typeset -p g",
         "typeset -A h=( [k]=v )\ntypeset -A g=( [k]=v )\n");
  expect(on + "typeset -A h; h=([k]=v x)", "",
         "jfsh:2: bad [key]=value syntax for associative array\n", 1);
  // Declared again it is made anew: its type and attributes go (review 1).
  expect(on + "typeset -a a; typeset a; typeset -p a; echo ${(t)a}; typeset -i b; typeset b; "
              "typeset -p b; typeset -i c; typeset -x c; typeset -p c; typeset -i d; typeset -r d; "
              "typeset -p d; typeset -i 16 e; typeset -Z4 e; typeset -p e",
         "typeset a\nscalar\ntypeset b\nexport c\ntypeset -r d\ntypeset -Z4 e\n");
  expect(on + "readonly x; typeset x=1; typeset -p x\n"
              "f() { local -i b; typeset b; typeset -p b }; f",
         "typeset x=1\ntypeset b\n");
  // `set` lists it, its name alone (review 1).
  expect(on + "typeset x; set | grep '^x'; set + | grep '^x'", "x\nx\n");
  // zsh's specials (jfsh keeps some as plain parameters) are never left
  // unset: a local is set, empty (review 2).
  expect(on + "f() { local IFS; x='a b'; a=($=x); echo $#a; typeset -p IFS }; f",
         "1\ntypeset IFS=''\n");
  expect(on + "f() { local PS3; local -a path; local WORDCHARS PS4; local -x LANG; "
              "echo ${+PS3} ${+path} ${+WORDCHARS} ${+PS4} ${+LANG}\n"
              "local -h IFS; echo ${+IFS} }; f",
         "1 1 1 1 1\n0\n");
  // RPS1 and RPS2 are zsh's specials too (review 3).
  expect(on + "f() { local RPS1 RPS2 RPROMPT; echo ${+RPS1} ${+RPS2} ${+RPROMPT}; "
              "typeset -p RPS1 RPS2 }; f",
         "1 1 1\ntypeset RPS1=''\ntypeset RPS2=''\n");
  // One unset outside a new local stays unset, as without the option
  // (review 3).
  expect(on + "typeset LC_ALL TERM LANG; echo ${+LC_ALL} ${+TERM} ${+LANG}; "
              "f() { local LANG; echo ${+LANG}; typeset -g LC_CTYPE; echo ${+LC_CTYPE} }; f",
         "0 0 0\n1\n0\n");
  expect("typeset POSTEDIT ERRNO TERMINFO; echo ${+POSTEDIT} ${+ERRNO} ${+TERMINFO}; LANG=C; "
         "typeset LANG; echo ${+LANG}",
         "0 0 0\nLANG=C\n1\n");
  // Not those zsh always has set, which jfsh leaves out (review 4).
  expect("typeset -g COLUMNS LINES WORDCHARS FUNCNEST; "
         "echo ${+COLUMNS} ${+LINES} ${+WORDCHARS} ${+FUNCNEST}; typeset -i L=1; "
         "typeset -i LINES; echo ${+LINES}",
         "1 1 1 1\n1\n");
  // An element of one unset is a character, as zsh's scalar (review 4).
  expect("typeset LANG; LANG[2]=x; echo \"[$LANG]\"; LC_ALL[1,2]=ab; echo $LC_ALL", "[x]\nab\n");
  // One the user unset stays so too (review 4).
  expect("unset IFS; typeset IFS; echo ${+IFS}; setopt typesettounset; unset PS4; typeset PS4; "
         "echo ${+PS4}",
         "0\n0\n");
  // It takes no array (review 4).
  expect("LANG=(a b)", "", "jfsh:1: LANG: attempt to assign array value to non-array\n", 1);
  expect("unset IFS; : ${(A)=IFS::=a b}", "",
         "jfsh:1: IFS: attempt to assign array value to non-array\n", 1);
  expect("typeset -a LANG=(a)", "",
         "jfsh:typeset:1: LANG: can't assign array value to non-array special\n", 1);
  expect("f() { local -h LANG; LANG=(a b); echo $LANG }; f", "a b\n");
  // Nor does it change type (review 4).
  expect("typeset -i LANG", "", "jfsh:typeset:1: LANG: can't change type of a special parameter\n",
         1);
  expect("typeset -a ZLE_RPROMPT_INDENT", "",
         "jfsh:typeset:1: ZLE_RPROMPT_INDENT: can't change type of a special parameter\n", 1);
  expect("f() { local -i LANG }; f", "",
         "f:local: LANG: can't change type of a special parameter\n", 1);
  expect("typeset -T LC_ALL lc", "",
         "jfsh:typeset:1: LC_ALL: can't change type of a special parameter\n", 1);
  expect("typeset -T X LANG", "",
         "jfsh:typeset:1: LANG: can't change type of a special parameter\n", 1);
  expect("typeset -i ERRNO; echo ${+ERRNO}; f() { local -h -i LANG; echo ok }; f", "0\nok\n");
  // A local -h makes in a function can be tied; at top level -h doesn't
  // help, nor for a type or an array (review 5).
  expect("f() { typeset -hT LANG lang=(a b); echo $? $LANG; local -hT LC_ALL lc=(x y)\n"
         "echo $LC_ALL; typeset -hT foo TERM; TERM=(p q); echo $foo }; f",
         "0 a:b\nx:y\np:q\n");
  expect("f() { local -h LANG; typeset -T LANG lang=(c d); echo $? $LANG }; f", "0 c:d\n");
  expect("typeset -hT LANG lang", "",
         "jfsh:typeset:1: LANG: can't change type of a special parameter\n", 1);
  expect("typeset -h LANG; LANG=(a b)", "",
         "jfsh:1: LANG: attempt to assign array value to non-array\n", 1);
  expect("typeset -hi LANG=3", "",
         "jfsh:typeset:1: LANG: can't change type of a special parameter\n", 1);
  // A function's new local is special only over a special that isn't
  // hidden, made without -h (zsh's newspecial); it stays so whatever +h
  // does (review 6).
  str lang = "typeset -h LANG\n";
  expect(lang + "f() { local LANG=(a b); echo $? $LANG; local -i LANG=3; echo $LANG }; f",
         "0 a b\n3\n");
  expect(lang + "f() { local -T LANG lang=(a b); echo $? $LANG }; f; "
                "g() { local LANG; LANG=(c d); echo $LANG }; g",
         "0 a:b\nc d\n");
  expect("f() { local -h LANG; g }; g() { local LANG=(a b); echo $LANG; h }; "
         "h() { local LANG; LANG=(x y); typeset -T LANG lang=(p q); echo $LANG }; f",
         "a b\np:q\n");
  expect("f() { typeset -gh LANG; typeset -T LANG lang=(a b); echo $? $LANG; "
         "typeset -i LC_ALL=3 }; f",
         "0 a:b\n", "f:typeset: LC_ALL: can't change type of a special parameter\n", 1);
  expect("f() { local -h LANG; local +h LANG=(a b); echo $? $LANG; g }; "
         "g() { local +h LANG=(c); echo $LANG; local +h -T LANG lang; echo ok }; f",
         "0 a b\nc\nok\n");
  expect("f() { local LANG; local +h LANG=(a b) }; f", "",
         "f:local: LANG: can't assign array value to non-array special\n", 1);
  expect("f() { local LANG; LANG=(a b) }; f", "",
         "f: LANG: attempt to assign array value to non-array\n", 1);
  expect("typeset -h IFS; : ${(AA)=IFS::=a b}", "",
         "jfsh:1: IFS: can't change type of a special parameter\n", 1);
  // -h on a tie of plain names, with -U (review 6).
  expect("f() { typeset -hT FOO foo=(a b); typeset -p FOO foo; foo+=(c); echo $FOO }; f; "
         "echo ${+FOO} ${+foo}; g() { typeset -hUT FOO foo=(a b a); typeset -p FOO foo; "
         "foo+=(b c); echo $FOO }; g",
         "typeset -T FOO foo=( a b )\ntypeset -aT FOO foo=( a b )\na:b:c\n0 0\n"
         "typeset -UT FOO foo=( a b )\ntypeset -aUT FOO foo=( a b )\na:b:c\n");
  // An element or `+=` goes by its type, its value empty or 0 (review 2).
  expect(on + "typeset s; s[1]=x; typeset -p s; typeset t; t[2,3]=xy; typeset -p t; "
              "typeset -i n; n[2]=5; typeset -p n",
         "typeset s=x\ntypeset t=xy\ntypeset -i n=5\n");
  expect(on + "typeset s; s+=(a); typeset -p s; typeset -i n; n+=(a); typeset -p n",
         "typeset -a s=( '' a )\ntypeset -a n=( 0 a )\n");
  // Off, as before.
  expect("typeset x; echo ${+x}; typeset -p x", "1\ntypeset x=''\n");
}

// functions -c OLD NEW: a copy of the function (loaded first when it is
// marked for autoloading), zsh 5.9's.
TEST(TypesetM19d, FunctionsCopy) {
  expect("f() { echo hi $0 }; functions -c f g; g; functions g; f",
         "hi g\ng () {\n\techo hi $0\n}\nhi f\n");
  expect("f() { echo one }; functions -c f g; f() { echo two }; g; f", "one\ntwo\n");
  expect("functions -c f", "", "jfsh:functions:1: -c: requires two arguments\n", 1);
  expect("f() { :; }; functions -c f g h", "",
         "jfsh:functions:1: -c: requires two arguments\n", 1);
  expect("functions -c nosuch g", "", "jfsh:functions:1: no such function: nosuch\n", 1);
  expect("f() { :; }; functions -c -m f g", "", "jfsh:functions:1: invalid option(s)\n", 1);
  expect("f() { :; }; functions -c f g; functions -c f g; echo $?", "0\n");
  expect("autoload nosuchfn; functions -c nosuchfn g; echo $?", "1\n",
         "jfsh:1: nosuchfn: function definition file not found\n");
  // +c is -c (zsh's OPT_ISSET).
  expect("f() { echo hi }; functions +c f g; echo $?; g", "0\nhi\n");
  // A file that is just the definition gives its body; a body-only file
  // is the body (review 1).
  test::TempDir dir;
  auto rw = s::filesystem::perms::owner_read | s::filesystem::perms::owner_write;
  dir.file("afn2", "afn2() { echo inner2 }\n", rw);
  dir.file("afn3", "echo body3 $0\n", rw);
  expect("fpath=(" + dir.path.string() + ")\nautoload afn2 afn3\nfunctions -c afn2 g\ng\n"
         "functions g\nafn2\nfunctions -c afn3 h\nh\nafn3",
         "inner2\ng () {\n\techo inner2\n}\ninner2\nbody3 h\nbody3 afn3\n");
}

// zsh 5.5's `name=([key]=value …)`: an association takes each pair (all
// must be pairs), `[key]+=value` adding to the key's value; any other
// parameter becomes an array with each value at its index, the other
// words after it, the elements left out empty.  The key and the value are
// single words: no splitting, braces or globbing.
TEST(TypesetM19d, KeyValueAssignment) {
  expect("typeset -A h=([k]=v [j]=w); typeset -p h; h=([a]=1); typeset -p h",
         "typeset -A h=( [j]=w [k]=v )\ntypeset -A h=( [a]=1 )\n");
  expect("typeset -A h=([k]=v); h+=([j]=w [k]=z); typeset -p h",
         "typeset -A h=( [j]=w [k]=z )\n");
  expect("typeset -A h=([a]=1 [a]+=2); h+=([a]+=3); typeset -p h", "typeset -A h=( [a]=123 )\n");
  expect("typeset -A h; h=([k]=v x y)", "",
         "jfsh:1: bad [key]=value syntax for associative array\n", 1);
  expect("a=([2]=x); typeset -p a; a=(1 2 3); a=([2]=x [5]=y); typeset -p a",
         "typeset -a a=( '' x )\ntypeset -a a=( '' x '' '' y )\n");
  expect("a=(1 2 3); a+=([2]=x [5]=y); typeset -p a", "typeset -a a=( 1 x 3 '' y )\n");
  expect("a=([2]=x [1]+=y z); typeset -p a; a=(x [2]=y); typeset -p a",
         "typeset -a a=( y z )\ntypeset -a a=( x y )\n");
  expect("s=abc; s+=([2]=x); typeset -p s; typeset -i n=3; n=([2]=x); typeset -p n",
         "typeset -a s=( abc x )\ntypeset -a n=( '' x )\n");
  expect("i=3; a=([i]=x [1+1]=y); typeset -p a", "typeset -a a=( '' y x )\n");
  expect("a=([0]=x)", "", "jfsh:1: bad subscript for direct array assignment: 0\n", 1);
  expect("a=([k]=x)", "", "jfsh:1: bad subscript for direct array assignment: k\n", 1);
  expect("setopt ksharrays; a=([0]=x [2]=y); typeset -p a", "typeset -a a=( x '' y )\n");
  expect("k=K; typeset -A h; h=([$k]=$(echo a b) [x]=* [\"a b\"]={a,b} ['c]d']=)\n"
         "print -rl -- \"$h[K]\" \"$h[x]\" \"$h[a b]\" \"[$h[c\\]d]]\" ${#h}",
         "a b\n*\n{a,b}\n[]\n4\n");
  // With a pair no empty element is dropped, an array's either (review 1).
  expect("a=($empty [2]=x $empty); typeset -p a", "typeset -a a=( '' x '' )\n");
  expect("a=([2]=x); a=([3]=y $a); typeset -p a", "typeset -a a=( '' '' y '' x )\n");
  // (s) and (f) keep their empty words too; a glob that matched nothing
  // gives none (review 2).
  expect("a=([1]=q ${(s.:.)${:-a::b}} \"${(s.:.)${:-a:::b}}\" x); typeset -p a",
         "typeset -a a=( q a '' b a '' '' b x )\n");
  // (e)'s re-scan keeps them too (review 3).
  expect("a=([1]=q ${(e):-'${(s.:.)${:-a::b}}'} x); typeset -p a",
         "typeset -a a=( q a '' b x )\n");
  expect("a=([1]=q *.nomatch(N) x); typeset -p a; setopt nullglob; b=([1]=q *.nomatch x); "
         "typeset -p b",
         "typeset -a a=( q x )\ntypeset -a b=( q x )\n");
  // An index too large (zsh 5.9 crashes; review 1).
  expect("a=([10000000000000]=x)", "", "jfsh:1: array too large\n", 1);
  expect("a=([2**40]=x)", "", "jfsh:1: array too large\n", 1);
  // An element or a slice takes the elements the pairs make; with `+=`
  // made over the whole array, and replacing it (review 1).
  expect("a=([2]=x); a[3]=([4]=y); typeset -p a; b=(1 2 3); b[2,3]=([1]=x); typeset -p b",
         "typeset -a a=( '' x '' '' '' y )\ntypeset -a b=( 1 x )\n");
  expect("a=(1 2 3); a[2]+=([2]=x); typeset -p a; b=(1 2 3); b[1,2]+=([1]=x); typeset -p b",
         "typeset -a a=( 1 1 x 3 3 )\ntypeset -a b=( x 2 3 3 )\n");
  expect("typeset -a a=([2]=x) b=([1]=y); typeset -p a b; f() { local -A h=([k]=v); "
         "typeset -p h }; f",
         "typeset -a a=( '' x )\ntypeset -a b=( y )\ntypeset -A h=( [k]=v )\n");
  expect("typeset -T FOO foo; foo=([2]=b); echo $FOO", ":b\n");
  // CSH_NULL_GLOB's "no match" is for the whole list (review 3).
  {
    test::TempDir dir;
    test::InDir in{dir.path};
    dir.file("m1", "", s::filesystem::perms::owner_read | s::filesystem::perms::owner_write);
    expect("setopt cshnullglob; a=([1]=q *.nomatch m* x); typeset -p a; b=([1]=q *.nomatch x)",
           "typeset -a a=( q m1 x )\n", "jfsh:1: no match\n", 1);
  }
  // Not a pair: an unquoted `[` first and `]=` after the first `]`.
  expect("a=([1]=x [3])", "", "jfsh:1: no matches found: [3]\n", 1);
  expect("typeset -A h; h=(\"[k]=v\")", "",
         "jfsh:1: bad set of key/value pairs for associative array\n", 1);
}

// (k) without (v) on an array's subscript is the index itself (zsh's
// getindex), a range `invalid subscript`: also ksh's ${!a[…]}.
TEST(TypesetM19d, KeysOfAnArraySubscript) {
  expect("a=(x y z); echo ${(k)a[2]} ${(k)a[-1]} ${(k)a[5]} \"[${(k)a[-5]}]\" ${(k)a[(r)y]}",
         "2 3 5 [-1] 2\n");
  expect("a=(x y z); echo ${(k)a[1,2]}", "", "jfsh:1: invalid subscript\n", 1);
  expect("emulate ksh -c 'a=(x y z); echo ${!a[0]} ${!a[-1]} ${!a[@]}'", "0 3 x y z\n");
  expect("emulate ksh -c 'a=(x y z); echo ${!a[1,2]}'", "", "jfsh:1: invalid subscript\n", 1);
  expect("a=(x y z); echo ${(k)${a}[2]} ${(kv)a[1,2]}; typeset -A h=([a]=1); echo ${(k)h[a]}",
         "y x y\na\n");
}

// Taking its type away makes a parameter anew (zsh's typeset_single): a
// scalar, with the value of a number when none is given, read-only and
// exported kept; a special's type stays.
TEST(TypesetM19d, TypeTakenAway) {
  expect("typeset -i v=3; typeset +i v=x; typeset -p v; typeset -i w=3; typeset +i w; "
         "typeset -p w",
         "typeset v=x\ntypeset w=3\n");
  expect("typeset -F v=3; typeset +F v=x; typeset -E w=3; typeset +E w=y; typeset -p v w",
         "typeset v=x\ntypeset w=y\n");
  expect("typeset -F v=3; typeset +F v; typeset -p v; typeset -E w=3; typeset +F w; "
         "typeset -p w",
         "typeset v=3.0000000000\ntypeset -E w=3.000000000e+00\n");
  expect("typeset -a a=(1 2); typeset +a a=x; typeset -A h=(k v); typeset +A h=y; "
         "typeset -p a h",
         "typeset a=x\ntypeset h=y\n");
  expect("typeset -iL5 v=3; typeset +i v; typeset -i16 w=255; typeset +i w; typeset -p v w",
         "typeset v=3\ntypeset w='16#FF'\n");
  expect("typeset -ri v=3; typeset +i v=x; typeset -p v; typeset -xi w=3; typeset +i w=y; "
         "typeset -p w; typeset -ra a=(1); typeset +a a=z; typeset -p a",
         "typeset -r v=x\nexport w=y\ntypeset -r a=z\n");
  expect("f() { typeset -i v=2; typeset +i v=x; typeset -p v }; f", "typeset v=x\n");
  expect("typeset -i v=2; f() { typeset -g +i v=x; typeset -p v }; f; typeset -p v",
         "typeset -g v=x\ntypeset v=x\n");
  expect("typeset -T X x=(a b); typeset +a x=q; typeset -p x", "typeset x=q\n");
  // A number takes an array value (review 1).
  expect("typeset -i x=5; typeset +i x=(1 2); echo $?; typeset -p x; typeset -F y=1; "
         "typeset +F y=(1 2); typeset -p y; typeset -ri z=1; typeset +i z=(1 2); typeset -p z",
         "0\ntypeset -a x=( 1 2 )\ntypeset -a y=( 1 2 )\ntypeset -ar z=( 1 2 )\n");
  expect("typeset -a a=(1); typeset +a a=(x y); echo $?", "",
         "jfsh:typeset:1: a: inconsistent type for assignment\n", 1);
  expect("typeset +i RANDOM", "",
         "jfsh:typeset:1: RANDOM: can't change type of a special parameter\n", 1);
  // ${n::=…} on a number is arithmetic, as `n=…` (review 2).
  expect("typeset -i n; : ${n::=3+1}; typeset -p n\n"
         "setopt typesettounset; typeset -i m; echo ${m:=2*3}; typeset -p m",
         "typeset -i n=4\n2*3\ntypeset -i m=6\n");
  // +a leaves an association, +A an array (review 2).
  expect("typeset -A h=(k v); typeset +a h; typeset -a a=(k v); typeset +A a; typeset -p h a",
         "typeset -A h=( [k]=v )\ntypeset -a a=( k v )\n");
  // No type of its own taken away: as before.
  expect("typeset -i n=3; typeset +a n=x; typeset -p n; s=abc; typeset +i s=x; typeset -p s",
         "typeset -i n=0\ntypeset s=x\n");
}

// $0 is a parameter (zsh's argzero): typeset shows and sets it, a local
// hides it for the function, it can be made read-only; unset leaves it.
// `unset ARGC` is zsh's read-only error.
TEST(TypesetM19d, ZeroAndArgc) {
  expect("0=x; typeset -p -- 0; typeset -- 0=y; echo $0; typeset -- 0", "typeset 0=x\ny\n0=y\n");
  expect("0=x; f() { typeset -p -- 0; local 0=q; echo $0; 0=r; echo $0 }; f; echo $0",
         "typeset -g 0=f\nq\nr\nx\n");
  expect("0=x; f() { local 0; echo \"[$0]\" }; f; unset 0; echo $0 ${(t)0}",
         "[]\nx scalar-special\n");
  expect("0=x; typeset -r -- 0; 0=y; echo no", "", "jfsh:1: read-only variable: 0\n", 1);
  expect("0=x; typeset -m 0; typeset +m 0; typeset | grep '^0='", "0=x\n0\n0=x\n");
  expect("typeset -i -- 0", "", "jfsh:typeset:1: 0: can't change type of a special parameter\n",
         1);
  // ${0::=…} sets it, ${1::=…} a positional parameter (review 1).
  expect("0=x; : ${0::=new}; echo $0; f() { : ${0::=in}; echo $0 }; f; echo $0; set a; "
         ": ${1::=b} ${3:=c}; echo $# $1 $3",
         "new\nin\nnew\n3 b c\n");
  expect(": ${(A)0::=a b}", "", "jfsh:1: 0: attempt to assign array value to non-array\n", 1);
  // (A) of a positional parameter: the words joined; (AA) is refused
  // (review 2).
  expect("set -- p q; : ${(A)1::=a b}; echo $# \"$@\"; set -- p; : ${(A)3::=c d}; echo $# $3",
         "2 a b q\n3 c d\n");
  expect("set -- p q; : ${(AA)1::=k v}", "",
         "jfsh:1: 1: can't change type of a special parameter\n", 1);
  expect(": ${?::=3}", "", "jfsh:1: not an identifier: ?\n", 1);
  expect("unset ARGC; echo no", "", "jfsh:1: read-only variable: ARGC\n", 1);
  expect("f() { unset ARGC; echo no }; f; echo $?", "", "f: read-only variable: ARGC\n", 1);
  expect("typeset -n r=ARGC; unset r; echo no", "", "jfsh:1: read-only variable: ARGC\n", 1);
  expect("emulate sh -c 'unset ARGC'", "", "jfsh:1: read-only variable: ARGC\n", 1);
}

// ${(AA)name::=…} makes the parameter an association anew: one side of a
// tie unties (the other side goes); a special is refused first, then a
// read-only parameter, and only then an odd number of words (the
// parameter is an empty association by then).
TEST(TypesetM19d, AssociationAssignmentInExpansion) {
  expect("x=1; typeset -T X x; : ${(AA)=x::=k v}; X=a:b; typeset -p x X",
         "typeset -A x=( [k]=v )\ntypeset X=a:b\n");
  expect("x=1; typeset -T X x; : ${(AA)=X::=k v}; x=(a b); typeset -p x X",
         "typeset -a x=( a b )\ntypeset -A X=( [k]=v )\n");
  expect(": ${(AA)=IFS::=a}", "", "jfsh:1: IFS: can't change type of a special parameter\n", 1);
  // An unset one (RPS1 at the start) takes no array (review 3).
  expect(": ${(AA)=RPS1::=a b}", "", "jfsh:1: RPS1: attempt to assign array value to non-array\n",
         1);
  // An unset array special takes the words; one zsh has always set but
  // jfsh doesn't keep is refused (review 4).
  // (The binary: the fixture's shell has no $cdpath.)
  EXPECT_EQ(binary("unset cdpath; : ${(AA)=cdpath::=a b}; echo $? \"$cdpath|$CDPATH\""),
            "0 a b|a:b\n");
  expect(": ${(AA)=watch::=a b}", "", "jfsh:1: watch: can't change type of a special parameter\n",
         1);
  expect("unset IFS; : ${(AA)=IFS::=a b}", "",
         "jfsh:1: IFS: attempt to assign array value to non-array\n", 1);
  expect(": ${(AA)=status::=a b}", "",
         "jfsh:1: status: can't change type of a special parameter\n", 1);
  expect("readonly x=1; : ${(AA)=x::=a}", "", "jfsh:1: read-only variable: x\n", 1);
  expect("typeset -T X x; readonly X; : ${(AA)=x::=a}", "", "jfsh:1: read-only variable: X\n",
         1);
  // A local tie unties in its own scope: the global stays (review 1).
  expect("x=glob; f() { local -T X x=(a b); : ${(AA)=X::=k v}; typeset -p X }; f; typeset -p x; "
         "typeset -p X",
         "typeset -A X=( [k]=v )\ntypeset x=glob\n", "jfsh:typeset:1: no such variable: X\n", 1);
  // The other side is the tie's, not a local hiding it, for unset too
  // (review 2).
  expect("typeset -T X x=(a b); f() { local x=3; unset X; typeset -p x }; f; typeset -p X; "
         "typeset -p x",
         "typeset x=3\n",
         "jfsh:typeset:1: no such variable: X\njfsh:typeset:1: no such variable: x\n", 1);
  expect("typeset -T X x=(a b); f() { local x=3; : ${(AA)=X::=k v} }; f; typeset -p X; "
         "typeset -p x",
         "typeset -A X=( [k]=v )\n", "jfsh:typeset:1: no such variable: x\n", 1);
  expect("f() { typeset -T X x=(a b); g; typeset -p X x }; "
         "g() { local x=1; : ${(AA)=X::=k v}; typeset -p X x }; f",
         "typeset -g -A X=( [k]=v )\ntypeset x=1\ntypeset -A X=( [k]=v )\n");
  expect("X=glob; f() { local -T X x=(a b); : ${(AA)=x::=k v}; typeset -p x }; f; typeset -p X",
         "typeset -A x=( [k]=v )\ntypeset X=glob\n");
  expect("x=1; eval ': ${(AA)=x::=a}'; typeset -p x; typeset -A h=(a b); "
         "eval ': ${(AA)=h::=a}'; typeset -p h",
         "typeset -A x=( )\ntypeset -A h=( [a]=b )\n",
         "(eval):1: bad set of key/value pairs for associative array\n"
         "(eval):1: bad set of key/value pairs for associative array\n");
}

// A named reference that reaches a private parameter of another scope
// (zsh master's V10private.ztst; createparam's PM_RO_BY_DESIGN path): the
// reference can't be modified, or the private one, unset, is read-only.
// Under TYPESET_TO_UNSET a private one left unset takes a value.
TEST(TypesetM19d, PrivateReferences) {
  str prep = "zmodload zsh/param/private\nsetopt typesettounset\n";
  auto ref = [&](strv decl) {
    return prep + "() {\n  typeset val=LOCAL\n  typeset -n ptr1=ptr2\n  " + str(decl)
         + "\n  () {\n    ptr1=val\n    echo NOT REACHED\n  }\n}";
  };
  expect(ref("private -n ptr2"), "", "(anon):1: read-only variable: ptr2\n", 1);
  for (strv decl : {"private -n ptr2=", "private -n ptr2=val", "private -n ptr2=foo"})
    expect(ref(decl), "", "(anon):1: ptr1: can't modify read-only parameter\n", 1);
  expect(prep + "() {\n  private -n ptr2\n  typeset -n ptr1=ptr2\n  ptr1=val\n  ptr1=foo\n"
                "  typeset -p ptr1 val\n}",
         "typeset -n ptr1=ptr2\ntypeset -g val=foo\n");
  expect(prep + "() { private x; echo ${+x}; x=1; echo $x }", "0\n1\n");
  // An unset one blocks a plain name as before (zsh 5.9).
  expect("zmodload zsh/param/private\n() { private x=1; unset x; x=2 }", "",
         "(anon): x: can't change parameter attribute\n", 1);
}

// `typeset ref` with no attribute shows what the reference stands for
// when that is of this scope; a caller's parameter it makes a local of
// (zsh master's typeset_single, from the sources).
TEST(TypesetM19d, PlainTypesetOfAReference) {
  expect("x=1; typeset -n r=x; typeset r", "x=1\n");
  expect("x=1; f() { typeset -n q=x; typeset q; typeset -p x; local y=2; typeset -n p=y; "
         "typeset p }; f; typeset -p x",
         "typeset x=''\ny=2\ntypeset x=1\n");
  expect("setopt typesettounset; typeset -n ph; typeset ph", "ph\n");
}

}  // namespace
}  // namespace jfsh
