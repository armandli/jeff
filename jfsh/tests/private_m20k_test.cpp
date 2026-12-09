// M20 phase 20k: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in V10private, checked against zsh 5.9 (`zsh -f` with
// zsh/param/private loaded): `local -P` while the module is loaded, a
// private parameter keeping its type as a special does, `private -h`
// hiding a special, an exported private staying in the environment of the
// functions it is hidden from, and `typeset name[key]` with no value.
// Review round 1: the environment's last writer, a bare `+`, type changes
// by typeset, -h making a plain local of any type, `local -m` while the
// module is loaded, digits among the options, WARN_CREATE_GLOBAL at the
// top level and arithmetic on a private array.

#include <string>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// With the module loaded `local -P` (or +P) is `private` (the module takes
// `local` over, as zsh's setup_ does): hidden from the functions called,
// `typeset` at the top level.  Its options are private's: no -g or -T (-T,
// ±, is bin_private's own message; -n is taken, as jfsh's named
// references are zsh master's).  Unloaded, -P is a bad option again.
TEST(PrivateM20k, LocalMinusPIsPrivate) {
  expect("zmodload zsh/param/private\n"
         "outer() { local -P x=in; inner; print $x ${(t)x} }\n"
         "inner() { print in=$+x }\n"
         "outer\n"
         "local -P y=1; print $y ${(t)y}\n"
         "() { local -Pa a=(1 2) b; print $a ${(t)a} ${(t)b} }\n"
         "() { local +P x=1; () { print $+x }; print ${(t)x} }\n"
         "() { local -Pg z=1 }; print r=$?\n"
         "() { local -PT Z z }; print r=$?\n"
         "() { private +T Z z }; print r=$?\n"
         "zmodload -u zsh/param/private\n"
         "() { local -P w=1 }; print r=$?\n",
         "in=0\nin scalar-local-hide-special\n1 scalar\n"
         "1 2 array-local-hide-special array-local-hide-special\n"
         "0\nscalar-local-hide-special\n"
         "r=1\nr=1\nr=1\nr=1\n",
         "(anon):local: bad option: -g\n(anon): bad option: -T\n(anon): bad option: -T\n"
         "(anon):local: bad option: -P\n");
}

// A private parameter is special (zsh's makeprivate): an assignment can't
// change its type.  An array takes a scalar as its one element.
TEST(PrivateM20k, PrivateKeepsItsType) {
  expect("zmodload zsh/param/private\n"
         "(() { private a; a=(x y); print not reached })\n"
         "(() { private -i n; n=(1 2) })\n"
         "(() { private a; a+=(x) })\n"
         "(() { private a; : ${(A)a::=x y} })\n"
         "(() { private a; a[1,2]=(x y) })\n"
         "(() { private -A h; h=x })\n"
         "() { private -a b; b=x; print $b ${(t)b} }\n"
         "() { private -A h; h=(k v); print ${(kv)h} ${(t)h} }\n"
         "(() { private a; typeset -a a=(x y) })\n"
         "(() { private a; local -a a=(x y) })\n"
         "print end\n",
         "x array-local-hide-special\nk v association-local-hide-special\nend\n",
         "(anon): a: attempt to assign array value to non-array\n"
         "(anon): n: attempt to assign array value to non-array\n"
         "(anon): a: attempt to assign array value to non-array\n"
         "(anon): a: attempt to assign array value to non-array\n"
         "(anon): a: attempt to assign array value to non-array\n"
         "(anon): h: attempt to set slice of associative array\n"
         "(anon):typeset: a: can't assign array value to non-array special\n"
         "(anon):local: a: can't assign array value to non-array special\n");
}

// An element can't be private (the message is private's); `typeset
// name[key]` with no value sets the element empty (zsh's assignsparam of
// ""), as `private` at the top level does.
TEST(PrivateM20k, ElementsAreNotPrivate) {
  expect("zmodload zsh/param/private\n"
         "typeset -A h=(top level)\n"
         "setopt noglob\n"
         "(() { private h[top] })\n"
         "(() { local -P x[1]=2 })\n"
         "typeset h[top]; print r=$? ${(qkv)h}\n"
         "private h[new]; print r=$? ${(oqkv)h}\n"
         "typeset -a a=(q); typeset a[1]; print r=$? $#a \"$a\"\n",
         "r=0 top ''\nr=0 '' '' new top\nr=0 1 \n",
         "(anon):private: h[top]: can't create local array elements\n"
         "(anon):private: x[1]: can't create local array elements\n");
}

// -h makes a plain private of a special's name (a tied one too); without
// it, or over a local of this function, the scope can't change.  ${(t)}
// of a local -h made plain is its own type.
TEST(PrivateM20k, PrivateMayHideASpecial) {
  expect("zmodload zsh/param/private; path=(/bin /usr/bin)\n"
         "() { private -h path; print X$path ${(t)path}; () { print $#path } }\n"
         "() { private -h PATH; print X$PATH }\n"
         "() { private -h SECONDS; print X$SECONDS ${(t)SECONDS}; SECONDS=x; print $SECONDS }\n"
         "() { local -h -P RANDOM; print X$RANDOM ${(t)RANDOM} }\n"
         "() { local -h SECONDS RANDOM PS1; print ${(t)SECONDS} ${(t)RANDOM} ${(t)PS1} }\n"
         "() { private SECONDS }; print r=$?\n"
         "() { local -h PATH; private PATH }; print r=$?\n",
         "X scalar-local-hide-special\n2\nX\nX scalar-local-hide-special\nx\n"
         "X scalar-local-hide-special\nscalar-local-hide scalar-local-hide scalar-local-hide\n"
         "r=1\nr=1\n",
         "(anon):private: can't change scope of existing param: SECONDS\n"
         "(anon):private: can't change scope of existing param: PATH\n");
}

// An exported private stays in the environment while it lives, also for
// the functions it is hidden from (zsh keeps its environ entry); a local
// further in decides there.  Arrays aren't exported.
TEST(PrivateM20k, ExportedPrivateIsInTheEnvironment) {
  expect("zmodload zsh/param/private\n"
         "export G=glob\n"
         "inner() { print in=$+G; /bin/sh -c 'echo \"sh G=$G\"' }\n"
         "() { private -x G=whaat; inner; () { inner } }\n"
         "() { private G=whaat; inner }\n"
         "() { private -x G=whaat; () { local G=deep; inner } }\n"
         "() { private -x G=whaat; () { local -x G=deep; inner }; inner }\n"
         "() { private H=whaat; export H; inner2() { /bin/sh -c 'echo \"sh H=$H\"' }; inner2 }\n"
         "() { local -Pax A=(x y); /bin/sh -c 'echo \"sh A=$A\"' }\n",
         "in=1\nsh G=whaat\nin=1\nsh G=whaat\nin=1\nsh G=\nin=1\nsh G=\n"
         "in=1\nsh G=deep\nin=1\nsh G=whaat\nsh H=whaat\nsh A=\n");
}

// zsh keeps one environment entry per name, the last written: an outer
// parameter assigned in a function a private is hidden from goes in it,
// and stays when the private is seen again.  What a prefix assignment hid
// is assigned back when the command is done (zsh's restore_params).  (A hidden exported private
// with an outer one written makes zsh 5.9 abort at the scope's end.)
TEST(PrivateM20k, EnvironmentHasTheLastWrite) {
  expect("zmodload zsh/param/private\n"
         "export G=glob\n"
         "e() { /bin/sh -c 'echo \"sh G=${G-unset}\"' }\n"
         "() { private G=whaat; () { G=mod; e }; e }; e\n"
         "export G=glob\n"
         "() { private G=whaat; () { export G=newg; e }; e }; e\n"
         "export G=glob\n"
         "() { private -x G=whaat; () { G=mod }; G=again; e }; e\n"
         "export G=glob\n"
         "() { private -x G=whaat; () { local G=loc; e }; e }; e\n"
         "() { private -x G=whaat; () { typeset +x G; e }; e }; e\n"
         "export G=glob\n"
         "() { private G=pv; () { G=pre :; e }; e }\n"
         "() { private -x G=pv; () { G=pre builtin true; e }; e }\n"
         "() { private -x G=pv; () { G=pre e; e }; e }\n"
         "() { private -x G=pv; () { G=pre eval e; e }; e }\n"
         "() { private G=pv; () { G=pre e }; e }\n",
         "sh G=mod\nsh G=mod\nsh G=mod\nsh G=newg\nsh G=newg\nsh G=newg\n"
         "sh G=again\nsh G=mod\nsh G=unset\nsh G=whaat\nsh G=glob\n"
         "sh G=whaat\nsh G=whaat\nsh G=unset\n"
         "sh G=glob\nsh G=glob\nsh G=glob\nsh G=glob\nsh G=pre\nsh G=glob\nsh G=glob\n"
         "sh G=pre\nsh G=glob\nsh G=glob\nsh G=pre\nsh G=glob\n");
}

// A bare `+` stays an argument: `private +` lists names only, and with
// names typeset goes on with them (a type for a parameter not of this
// scope makes a local).
TEST(PrivateM20k, BarePlusStays) {
  expect("zmodload zsh/param/private\n"
         "w1=3\n"
         "typeset -A G=(a b)\n"
         "outer() {\n"
         "  local -PA h=(in function); local x=1\n"
         "  private zzq=1; private + | grep -c '='; private + | grep -cx w1\n"
         "  local -P + | grep -cx w1\n"
         "  private -A + h; print r=$? ${(t)h}\n"
         "  private -A + x; print r=$? ${(t)x}\n"
         "  private -a + G; print r=$? ${(t)G}\n"
         "  private + nosuch; print r=$? ${(t)nosuch}\n"
         "}\n"
         "outer\n"
         "print ${(t)G}\n",
         "0\n1\n1\nr=0 association-local-hide-special\nr=0 association-local\n"
         "r=0 array-local\nr=0 scalar-local\nassociation\n");
}

// typeset can't change a private's type (any type: it is special), but
// may name the one it has.  A new local -h makes plain takes any type, a
// value of an array too.
TEST(PrivateM20k, TypesOfPrivatesAndPlainLocals) {
  expect("zmodload zsh/param/private\n"
         "(() { private -i n; typeset -F n })\n"
         "(() { private a; typeset -i a })\n"
         "() { private -a a; typeset -a a; print r=$? ${(t)a} }\n"
         "(() { private -a a; typeset -A a })\n"
         "() { private -A h; typeset -A h; print r=$? ${(t)h} }\n"
         "(() { private -F f; typeset -i f })\n"
         "() { private -i f; typeset -i f; print r=$? ${(t)f} }\n"
         "() { private -a h; typeset -a + h; print r=$? ${(t)h} }\n"
         "() { private -h -A path; print ${(t)path} }\n"
         "() { private -h -a PS1=(a b); print $PS1 ${(t)PS1} }\n"
         "() { local -h -i PS1; print ${(t)PS1} }\n"
         "() { local -h -a SECONDS=(1 2); print $SECONDS ${(t)SECONDS} }\n"
         "() { typeset -h -a PS1=(a b); print ${(t)PS1} }\n"
         "(() { local PS1; local -h -i PS1 })\n",
         "r=0 array-local-hide-special\nr=0 association-local-hide-special\n"
         "r=0 integer-local-hide-special\nr=0 array-local-hide-special\n"
         "association-local-hide-special\na b array-local-hide-special\n"
         "integer-local-hide\n1 2 array-local-hide\narray-local-hide\n",
         "(anon):typeset: n: can't change type of a special parameter\n"
         "(anon):typeset: a: can't change type of a special parameter\n"
         "(anon):typeset: a: can't change type of a special parameter\n"
         "(anon):typeset: f: can't change type of a special parameter\n"
         "(anon):local: PS1: can't change type of a special parameter\n", 1);
}

// While the module is loaded `local` takes private's options: -m makes
// locals of the parameters matched (`private -m` doesn't, under
// GLOBAL_EXPORT).  A digit after a letter taking no number is a bad
// option, a number that isn't one a bad value, named as typed.  At the top
// level private warns under WARN_CREATE_GLOBAL.
TEST(PrivateM20k, PrivatesOptions) {
  expect("zmodload zsh/param/private\n"
         "w1=3\n"
         "() { local -m w1; print r=$? ${(t)w1} }\n"
         "() { local -mx w1; print r=$? ${(t)w1} }\n"
         "() { local -m '['; print r=$? }\n"
         "() { private -m w1; print r=$? ${(t)w1} }\n"
         "() { local -L3P w=abcdef; print $w }; print r=$?\n"
         "() { local -P3 w=1; print $w }; print r=$?\n"
         "() { local -i3P w=1; print $w }; print r=$?\n"
         "setopt warncreateglobal\n"
         "private x=1; print r=$?\n"
         "local -P y=1; print r=$?\n",
         "r=0 scalar-local\nr=0 scalar-local-export\nr=1\nw1=3\nr=0 scalar\n"
         "\nr=0\n\nr=0\n\nr=0\nr=0\nr=0\n",
         "(anon):local: bad pattern : [\n(anon):local: bad width value: 3P\n"
         "(anon):local: bad option: -3\n(anon):local: bad base value: 3P\n"
         "jfsh:private:11: invalid local scope, using globals\n"
         "jfsh:local:12: invalid local scope, using globals\n");
}

// Arithmetic gives a private array its value as its one element and
// leaves a private association as it is (they are special).
TEST(PrivateM20k, ArithmeticKeepsAPrivatesType) {
  expect("zmodload zsh/param/private\n"
         "() { private -a a=(1 2); (( a = 3 )); print $a ${(t)a} }\n"
         "() { private -A h=(k v); (( h = 3 )); print r=$? ${(kv)h} ${(t)h} }\n"
         "() { local -a a=(1 2); (( a = 3 )); print $a ${(t)a} }\n",
         "3 array-local-hide-special\nr=0 k v association-local-hide-special\n"
         "3 integer-local\n");
}

// Review round 2: a private's type can't be taken away (+i, +a; +E of a
// -F one leaves a float).  private's -p takes no number, nor does
// `local`'s while the module is loaded.  The last of -h and +h counts (as
// for every letter: `-u +u -l` is lower case), and a plain local made
// anew by a change of type loses -h.
TEST(PrivateM20k, TypeTakenAwayAndLastSign) {
  expect("zmodload zsh/param/private\n"
         "(() { private -i a=3; typeset +i a })\n"
         "(() { private -a a; typeset +a a })\n"
         "() { private -F f; typeset +E f; print r=$? ${(t)f} }\n"
         "() { private -p3 x }; print r=$?\n"
         "() { local -p1 nosuch }; print r=$?\n"
         "() { local +h -h -a SECONDS=(1 2); print $SECONDS ${(t)SECONDS} }\n"
         "() { local +h -h -i PS1=3; print $PS1 ${(t)PS1} }\n"
         "() { local -h SECONDS; local -a SECONDS=(1 2); print ${(t)SECONDS} }\n"
         "() { local -h SECONDS; SECONDS=(1 2); print $SECONDS ${(t)SECONDS} }\n"
         "() { local -h x; x=(a); print ${(t)x} }\n"
         "() { local -h -a x; x=b; print ${(t)x} }\n"
         "() { local -h x; typeset -i x; print ${(t)x} }\n"
         "() { local -u +u -l y=AbC; print $y ${(t)y} }\n",
         "r=0 float-local-hide-special\nr=1\nr=1\n1 2 array-local-hide\n"
         "3 integer-local-hide\narray-local\n1 2 array-local\narray-local\n"
         "scalar-local\ninteger-local\nabc scalar-local-lower\n",
         "(anon):typeset: a: can't change type of a special parameter\n"
         "(anon):typeset: a: can't change type of a special parameter\n"
         "(anon):private: bad option: -3\n(anon):local: bad option: -1\n");
}

}  // namespace
}  // namespace jfsh
