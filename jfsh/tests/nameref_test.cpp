// M19 phase 19c: named references (`typeset -n`), as zsh 5.10 has them
// (zsh 5.9 has none: `bad option: -n`).  The cases and the expected output
// are those of zsh's Test/K01nameref.ztst, which runs each test in a
// function (ztst() here), so `typeset` makes locals that go with it, under
// TYPESET_TO_UNSET as K01 sets it (since 19d): a placeholder (`typeset -n
// ref`) is unset, shown as `ref`.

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
using test::TempDir;

// Runs `body` in a function of its own, in a new shell, as K01's
// ZTST_execchunk does, after its %prep's `setopt TYPESET_TO_UNSET`.
test::Run ztst(strv body) {
  Shell sh;
  return sh.run("setopt TYPESET_TO_UNSET\nztst() {\n" + str(body) + "\n}\nztst");
}

// `src` fed to `PS1= PS2= jfsh -fis`, as K01 runs its interactive cases:
// standard output and error together.
str interactive(strv src) {
  TempDir dir;
  auto file = dir.path / "in";
  std::ofstream{file} << src;
  str cmd = "PS1= PS2= " + str(JFSH_BINARY) + " --norouter -fis < '" + file.string() + "' 2>&1";
  std::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {};
  str o;
  char buf[256];
  while (std::fgets(buf, sizeof buf, p)) o += buf;
  ::pclose(p);
  return o;
}

void expect(strv body, strv out, strv err = "", int rc = 0) {
  auto r = ztst(body);
  EXPECT_EQ(r.out, out) << body;
  EXPECT_EQ(r.err, err) << body;
  EXPECT_EQ(r.rc, rc) << body;
}

// Without TYPESET_TO_UNSET (K01 sets it) a placeholder is set, its name
// empty: `ref=''`, ${+ref} 1.
TEST(NamerefM19c, PlaceholdersWithoutTypesetToUnset) {
  auto plain = [](strv body) {
    Shell sh;
    return sh.run("ztst() {\n" + str(body) + "\n}\nztst");
  };
  auto r = plain("typeset -n ptr\ntypeset -n\ntypeset -p ptr\nprint ${+ptr} \"[${(!)ptr-unset}]\"\n"
                 "typeset -n ptr1\ntypeset -n ptr2=ptr1\ntypeset -n");
  EXPECT_EQ(r.out, "ptr=''\ntypeset -n ptr=''\n1 []\nptr=''\nptr1=''\nptr2=ptr1\n");
  EXPECT_EQ(r.err, "");
  r = plain("typeset -n ptr=var\ntypeset -t ptr\ntypeset -p ptr var\n"
            "test-unset() { typeset -n ref1 ref2=ref1; unset ref1; typeset -p ref1 ref2 }\n"
            "test-unset");
  EXPECT_EQ(r.out, "typeset -n ptr=var\ntypeset -t var=''\ntypeset -n ref1=''\n"
                   "typeset -n ref2=ref1\n");
  EXPECT_EQ(r.err, "");
}

// K01's first tests: declaring, listing (`typeset -n` lists the
// references), placeholders, -p, converting with -n and +n, a local that
// hides a reference, -t on a placeholder and through a reference.
TEST(NamerefM19c, DeclareListAndConvert) {
  expect("typeset -n ptr\ntypeset -n", "ptr\n");
  expect("typeset -n ptr=\ntypeset -n", "ptr=''\n");
  expect("typeset -n ptr\nptr=var\ntypeset -n", "ptr=var\n");
  expect("unset ptr\ntypeset -n ptr\ntypeset -n ptr=var\ntypeset -n", "ptr=var\n");
  expect("typeset -n ptr1\ntypeset -n ptr2=ptr1\ntypeset -n", "ptr1\nptr2=ptr1\n");
  expect("typeset ptr=var\ntypeset -n ptr\ntypeset -n", "ptr=var\n");
  expect("typeset -n ptr=var\ntypeset +n ptr\ntypeset -p ptr", "typeset ptr=var\n");
  expect("typeset -n ptr=gvar\n() {\n  local ptr\n  typeset -p ptr\n}\ntypeset -p ptr",
         "typeset ptr\ntypeset -n ptr=gvar\n");
  expect("typeset -n ptr\ntypeset -p ptr\ntypeset -t ptr\ntypeset -p ptr",
         "typeset -n ptr\ntypeset -n ptr\n",
         "ztst:typeset:3: ptr: can't change type of a named reference\n");
  // (TYPESET_TO_UNSET leaves it unset.)
  expect("typeset -n ptr=var\ntypeset -t ptr\ntypeset -p ptr var",
         "typeset -n ptr=var\ntypeset -t var\n");
  expect("typeset -n ptr[1]=var", "",
         "ztst:typeset:1: ptr[1]: reference variable cannot be an array\n", 1);
  // A bare `typeset` names them (zsh's pmtypes), -u and -r included.
  expect("typeset -n a=x\ntypeset -rn b=y\ntypeset -un c=z\ntypeset -p a b c\n"
         "typeset +m '[abc]'",
         "typeset -n a=x\ntypeset -rn b=y\ntypeset -un c=z\n"
         "local nameref a\nlocal readonly nameref b\nlocal uppercase nameref c\n");
}

// Expansion reads the parameter referred to: subscripts, flags, arrays
// and associations; ${(t)ref} its type (`nameref` for a placeholder,
// nothing for a name not defined); (P) on a reference and of one.
TEST(NamerefM19c, Expansion) {
  expect("typeset var=value\ntypeset -n ptr=var\nprint $ptr\nprint $ptr[2,4]\nprint ${ptr}\n"
         "print ${(U)ptr}\nprint ${ptr[2,5][1,3]}\nprint ${(U)ptr[2,5][1,3]}",
         "value\nalu\nvalue\nVALUE\nalu\nALU\n");
  expect("typeset var=(val1 val2)\ntypeset -n ptr=var\nprint $ptr\nprint $ptr[2]\n"
         "print ${(O)ptr}\nprint ${(U)ptr[2]}\nprint ${ptr[2][2,4]}\nprint ${(U)ptr[2][2,4]}",
         "val1 val2\nval2\nval2 val1\nVAL2\nal2\nAL2\n");
  expect("typeset -A var=(key1 val1 key2 val2)\ntypeset -n ptr=var\nprint $ptr\n"
         "print $ptr[key2]\nprint ${(kv)ptr}\nprint ${(U)ptr[key2]}\nprint ${ptr[key2][2,4]}",
         "val1 val2\nval2\nkey1 val1 key2 val2\nVAL2\nal2\n");
  expect("ary=(one two three four)\ntypeset -n ptr=ary\nprint -r ${(j.:.)ptr//o/0}",
         "0ne:tw0:three:f0ur\n");
  expect("var=value\ntypeset -n ptr=var\nmyscalar=ptr\necho ${(P)myscalar}", "value\n");
  expect("var=value\nmyscalar=var\ntypeset -n ptr=myscalar\necho ${(P)ptr}", "value\n");
  expect("typeset ptr2=var2\ntypeset var2=GLOBAL\n() {\n  typeset -n ptr1=ptr2\n"
         "  typeset ptr2=var1\n  typeset var1=VAR1\n  typeset var2=VAR2\n"
         "  print -r -- ${(P)ptr1}\n}",
         "VAR2\n");
  expect("typeset x=1\ntypeset -n r=x p\ntypeset -n q=nosuch\n"
         "print ${(t)r} ${(t)p} \"[${(t)q}]\"",
         "scalar-local nameref-local []\n");
  // $parameters names the reference, then what it refers to.
  expect("zmodload zsh/parameter\ntypeset x=1\ntypeset -n r=x p\n"
         "print $parameters[r] $parameters[p]",
         "nameref-local-scalar-local\n");
  // A reference made before a local hides the special it refers to.
  expect("zmodload zsh/parameter\n() {\n  typeset -n myself=parameters\n"
         "  local -h parameters\n  print -r -- $myself[myself]\n}",
         "nameref-local-association-readonly-hide-hideval-special\n");
  // Arithmetic, read, print -v and += go through it.
  expect("typeset -n r=x\nx=1\n(( r += 5 ))\necho $x $(( r * 2 ))\nread r <<< hello\n"
         "echo $x\nprint -v r printed\nr+=more\necho $x",
         "6 12\nhello\nprintedmore\n");
}

// Assignment and typeset through a reference: scalars, elements, arrays,
// slices and associations; a name not defined is made global by an
// assignment, local by typeset.
TEST(NamerefM19c, AssignAndTypesetThroughAReference) {
  expect("typeset var=value\ntypeset -n ptr=var\nptr=newvalue\ntypeset -p var\nptr[3]=xt\n"
         "typeset -p var\ntypeset ptr=newvalue\ntypeset -p var\ntypeset ptr[3]=xt\n"
         "typeset -p var",
         "typeset var=newvalue\ntypeset var=nextvalue\ntypeset var=newvalue\n"
         "typeset var=nextvalue\n");
  expect("typeset var=(val1 val2)\ntypeset -n ptr=var\nptr=(new1 new2 new3 new4 new5)\n"
         "typeset -p var\nptr[3]=new6\ntypeset -p var\nptr[2,4]=(new7 new8)\ntypeset -p var\n"
         "typeset ptr=(new1 new2 new3 new4 new5)\ntypeset -p var\ntypeset ptr[3]=new6\n"
         "typeset -p var\ntypeset ptr[2,4]=(new7 new8)\ntypeset -p var",
         "typeset -a var=( new1 new2 new3 new4 new5 )\n"
         "typeset -a var=( new1 new2 new6 new4 new5 )\n"
         "typeset -a var=( new1 new7 new8 new5 )\n"
         "typeset -a var=( new1 new2 new3 new4 new5 )\n"
         "typeset -a var=( new1 new2 new6 new4 new5 )\n"
         "typeset -a var=( new1 new7 new8 new5 )\n");
  expect("typeset -A var=(key1 val1)\ntypeset -n ptr=var\nptr=(key2 val2 key3 val3)\n"
         "typeset -p var\nptr[key3]=VAL3\nptr[key4]=val4\ntypeset -p var\n"
         "typeset ptr=(key2 val2 key3 val3)\ntypeset -p var\ntypeset ptr[key3]=VAL3\n"
         "typeset ptr[key4]=val4\ntypeset -p var",
         "typeset -A var=( [key2]=val2 [key3]=val3 )\n"
         "typeset -A var=( [key2]=val2 [key3]=VAL3 [key4]=val4 )\n"
         "typeset -A var=( [key2]=val2 [key3]=val3 )\n"
         "typeset -A var=( [key2]=val2 [key3]=VAL3 [key4]=val4 )\n");
  expect("() {\n  unset var\n  typeset -n ptr=var\n  ptr=value\n  typeset -p var\n  unset var\n"
         "  typeset ptr=value\n  typeset -p var\n}\ntypeset -p var",
         "typeset -g var=value\ntypeset var=value\n",
         "ztst:typeset:10: no such variable: var\n", 1);
  expect("() {\n  unset var\n  typeset -n ptr=var\n  ptr=(val1 val2)\n  typeset -p var\n"
         "  unset var\n  typeset ptr=(val1 val2)\n  typeset -p var\n}\ntypeset -p var",
         "typeset -g -a var=( val1 val2 )\ntypeset -a var=( val1 val2 )\n",
         "ztst:typeset:10: no such variable: var\n", 1);
}

// Chains of references, and those that would refer to themselves.
TEST(NamerefM19c, ChainsAndSelfReferences) {
  expect("unset var\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\ntypeset var=value\n"
         "typeset -p ptr1 ptr2 var\nprint $ptr1",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset var=value\nvalue\n");
  expect("typeset var\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\ntypeset ptr1=newvalue\n"
         "typeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset var=newvalue\n");
  expect("typeset -n ptr2=var\ntypeset -n ptr1=ptr2\ntypeset ptr1=newvalue\n"
         "typeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset var=newvalue\n");
  expect("unset var\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\ntypeset var=value\n"
         "ptr1=newvalue\ntypeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset var=newvalue\n");
  expect("typeset -a var\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\ntypeset ptr1=(val1 val2)\n"
         "typeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset -a var=( val1 val2 )\n");
  expect("unset var\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\nptr1=(val1 val2)\n"
         "typeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\ntypeset -g -a var=( val1 val2 )\n");
  expect("typeset -n ptr1=ptr2\ntypeset -n ptr2=ptr1", "",
         "ztst:2: ptr1: invalid self reference\n", 1);
  expect("unset -n ptr1\ntypeset -gn ptr1\ntypeset -p ptr1\nptr1=ptr1",
         "typeset -g -n ptr1\n", "ztst:4: ptr1: invalid self reference\n", 1);
  expect("typeset -n ptr1=ptr2\ntypeset -n ptr2=ptr3\ntypeset -n ptr3=ptr1", "",
         "ztst:3: ptr1: invalid self reference\n", 1);
  expect("typeset -n ptr1 ptr2\nptr1=ptr2\nptr2=ptr1", "",
         "ztst:3: ptr1: invalid self reference\n", 1);
  // A name found in an outer scope isn't the reference itself.
  expect("typeset ptr1=not-a-ref\n() {\n  typeset -n ptr1=ptr1\n  () {\n"
         "    typeset -n ptr1=ptr1\n    echo $ptr1\n  }\n}",
         "not-a-ref\n");
  expect("typeset -n ptr1\ntypeset -n ptr2=ptr1\n() {\n  typeset ptr2=no-a-ref\n"
         "  typeset -n ptr1=ptr2\n}", "");
  expect("typeset ptr2=foo\n() {\n  typeset -n ptr1=ptr2\n  typeset -n ptr2=ptr1\n}", "");
  expect("typeset ptr1=foo\n() {\n  typeset -n ptr1\n  typeset -n ptr2=ptr1\n  ptr1=ptr2\n"
         "  echo ptr1=$ptr1\n}",
         "", "(anon):3: ptr2: invalid self reference\n", 1);
  expect("typeset var=foo\ntypeset -n ref=var\n() {\n  typeset -n ref\n  ref=\"\"\n"
         "  ref=ref\n  echo $ref\n}",
         "foo\n");
  expect("typeset -n ref1\n() {\n  typeset -n ref2=ref3\n  ref1=ref2\n"
         "  typeset -nu ref3=ref1\n}",
         "", "(anon):3: ref1: invalid self reference\n", 1);
  expect("typeset -n ref1\ntypeset -n ref2=ref1\n() {\n  typeset -n ref3=ref2\n"
         "  typeset ref2=foo\n  ref1=ref3\n}",
         "", "(anon):3: ref3: invalid self reference\n", 1);
  // Bound again as the scope ends, the reference refers to itself: the
  // error ends the line.
  expect("typeset -n ref1\ntypeset -n ref2=ref1;\n() {\n  typeset ref2=foo\n  ref1=ref2\n"
         "  echo reached\n}\necho NOT REACHED",
         "reached\n", "(anon):3: ref2: invalid self reference\n", 1);
}

// Names a reference may refer to (zsh's valid_refname): no subscript, no
// `@ * #`; with -u no positional parameter, $argv or $ARGC.
TEST(NamerefM19c, ReferentNames) {
  expect("unset -n ptr1\ntypeset -n ptr1='not[2]good'", "",
         "ztst:2: invalid variable name: not[2]good\n", 1);
  // (An error ends the line.)
  for (strv name : {"foo", "foo@", "foo[1]", "1oo", "?x", "-x", "!!"}) {
    bool ok = name == "foo";
    expect("typeset -n -- ref='" + str(name) + "' 2>/dev/null; echo $?", ok ? "0\n" : "", "",
           ok ? 0 : 1);
  }
  auto r = ztst("edgelocal() ( local -n x=$1; typeset -p x; print -r $x )\n"
                "edgeupper() ( local -nu x=$1; typeset -p x; print -r $x )\n"
                "for edge in argv ARGC \\@ \\* \\# 0 00 2 02 \\! \\? _\ndo\n"
                "  edgelocal $edge foo\n  edgeupper $edge foo\ndone");
  EXPECT_EQ(r.out,
            "typeset -n x=argv\nargv foo\ntypeset -n x=ARGC\n2\n"
            "typeset -n x=0\nedgelocal\ntypeset -n x=00\nedgelocal\n"
            "typeset -n x=2\nfoo\ntypeset -n x=02\nfoo\n"
            "typeset -n x=!\n0\ntypeset -un x=!\n0\n"
            "typeset -n x='?'\n0\ntypeset -un x='?'\n0\n"
            "typeset -n x=_\nx\ntypeset -un x=_\nx\n");
  EXPECT_EQ(r.err,
            "edgeupper: invalid variable name: argv\nedgeupper: invalid variable name: ARGC\n"
            "edgelocal: invalid variable name: @\nedgeupper: invalid variable name: @\n"
            "edgelocal: invalid variable name: *\nedgeupper: invalid variable name: *\n"
            "edgelocal: invalid variable name: #\nedgeupper: invalid variable name: #\n"
            "edgeupper: invalid variable name: 0\nedgeupper: invalid variable name: 00\n"
            "edgeupper: invalid variable name: 2\nedgeupper: invalid variable name: 02\n");
}

// References to positional parameters: read, assigned, unset (which takes
// it out of $@, $0 staying), no array value.
TEST(NamerefM19c, PositionalParameters) {
  Shell sh;
  auto r = sh.run(
      "tst() {\n"
      "  typeset -n ref0=0 ref00=00 ref2=2 ref02=02\n"
      "  echo ${(q)0} ${(q)*} - $ref0 - $ref00 - $ref2 - $ref02\n"
      "  ref0=TST\n  ref2=BBB\n"
      "  echo ${(q)0} ${(q)*} - $ref0 - $ref00 - $ref2 - $ref02\n"
      "  ref00=Tst\n  ref02=Bbb\n"
      "  echo ${(q)0} ${(q)*} - $ref0 - $ref00 - $ref2 - $ref02\n"
      "  unset ref0\n  unset ref2\n"
      "  echo ${(q)0} ${(q)*} - $ref0 - $ref00 - $ref2 - $ref02\n"
      "  ref0=tst\n  ref2=bbb\n"
      "  echo ${(q)0} ${(q)*} - $ref0 - $ref00 - $ref2 - $ref02\n"
      "  { ref0=(TST TST) } always { TRY_BLOCK_ERROR=0 }\n"
      "  { ref2=(BBB BBB) } always { TRY_BLOCK_ERROR=0 }\n"
      "  typeset -n ref5=5\n  ref5=zzz\n  echo ${(q)0} ${(q)*}\n"
      "  unset ref2\n  echo ${(q)0} ${(q)*}\n"
      "  unset ref2\n  echo ${(q)0} ${(q)*}\n"
      "}\n"
      "tst aaa bbb ccc");
  EXPECT_EQ(r.out,
            "tst aaa bbb ccc - tst - tst - bbb - bbb\n"
            "TST aaa BBB ccc - TST - TST - BBB - BBB\n"
            "Tst aaa Bbb ccc - Tst - Tst - Bbb - Bbb\n"
            "Tst aaa ccc - Tst - Tst - ccc - ccc\n"
            "tst aaa bbb - tst - tst - bbb - bbb\n"
            "tst aaa bbb '' '' zzz\n"
            "tst aaa '' '' zzz\n"
            "tst aaa '' zzz\n");
  EXPECT_EQ(r.err, "tst:15: 0: attempt to assign array value to non-array\n"
                   "tst:16: 2: attempt to assign array value to non-array\n");
}

// Scopes: a reference finds its name in the scope it was bound to (a
// local made after it doesn't hide that), a local of the same name hides
// a reference, -u looks in the caller only, and a reference to a local
// of a function that returns is bound again (K01's up-reference tests).
TEST(NamerefM19c, Scopes) {
  expect("unset -n ptr\nunset gval\ntypeset -n ptr=gval\ngval=global\n"
         "() { local gval=local; print $ptr; typeset -p ptr gval }",
         "global\ntypeset -g -n ptr=gval\ntypeset gval=local\n");
  expect("unset gval\ntypeset -n ptr1=gval\ntypeset gval\n"
         "() { typeset gval=local; ptr1=global }\ntypeset -p ptr1 gval",
         "typeset -n ptr1=gval\ntypeset gval=global\n");
  expect("typeset gval=global\n() {\n  typeset -n ptr=gval\n  local gval=local\n  print $ptr\n}\n"
         "typeset -p ptr gval",
         "global\ntypeset gval=global\n", "ztst:typeset:7: no such variable: ptr\n", 1);
  expect("typeset -n ptr=gval\n() {\n  local lval=local\n  typeset -n ptr=lval\n  ptr=LOCAL\n"
         "  typeset -p lval gval ptr\n}\ntypeset -p ptr",
         "typeset lval=LOCAL\ntypeset -n ptr=lval\ntypeset -n ptr=gval\n",
         "(anon):typeset:4: no such variable: gval\n");
  expect("typeset -A var=(myself outside)\n() {\n  typeset -n myself=var\n  local -h var\n"
         "  print -r -- $myself[myself]\n}",
         "outside\n");
  expect("() {\n  typeset notdef\n  unset notdef\n  () {\n    typeset -n ptr=notdef\n"
         "    ptr=(DEFINED)\n  }\n  typeset -p notdef\n}",
         "typeset -a notdef=( DEFINED )\n");
  expect("() {\n  typeset -n ptr1=ptr2\n  typeset -n ptr2\n  typeset -p ptr1 ptr2\n"
         "  typeset val=LOCAL\n  () {\n    ptr1=val\n    typeset -n\n"
         "    printf \"%s=%s\\n\" ptr1 \"$ptr1\" ptr2 \"$ptr2\"\n  }\n  typeset -p ptr1 ptr2\n}\n"
         "typeset -p ptr2",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2\nptr1=ptr2\nptr2=val\nptr1=LOCAL\nptr2=LOCAL\n"
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=val\n",
         "ztst:typeset:13: no such variable: ptr2\n", 1);
  // -u: the caller's parameter; with none there the assignment fails
  // without a message.
  expect("() {\n  () {\n    local var\n    typeset -nu ptr1=var\n"
         "    ptr1=outer && print -u2 assignment expected to fail\n"
         "    typeset -n ptr2=var\n    ptr2=inner\n    typeset -n\n"
         "    printf \"%s=%s\\n\" ptr1 \"$ptr1\" ptr2 \"$ptr2\"\n  }\n  typeset -p var\n}\n"
         "typeset -p var",
         "ptr1=var\nptr2=var\nptr1=\nptr2=inner\n",
         "(anon):typeset:10: no such variable: var\nztst:typeset:13: no such variable: var\n", 1);
  expect("typeset var\n() {\n  () {\n    local var\n    typeset -nu ptr1=var\n"
         "    ptr1=outer || print -u2 assignment expected to succeed\n"
         "    typeset -n ptr2=var\n    ptr2=inner\n    typeset -n\n"
         "    printf \"%s=%s\\n\" ptr1 \"$ptr1\" ptr2 \"$ptr2\"\n  }\n  typeset -p var\n}\n"
         "typeset -p var",
         "ptr1=var\nptr2=var\nptr1=outer\nptr2=inner\ntypeset -g var=outer\ntypeset var=outer\n");
  for (strv outer : {"local -a foo=(outer)", "local foo=outer"})
    expect("(\n inner() { local -n var=\"${1:?}\"; var=(alpha beta gamma); }\n"
           " outer() { " + str(outer) + "; inner foo; typeset -p foo; }\n"
           " foo=3 ; { outer foo } always { typeset -p foo }\n)",
           "typeset -a foo=( alpha beta gamma )\ntypeset -g foo=3\n");
  expect("(\n inner() { local -n var=\"${1:?}\"; unset var; var=(alpha beta gamma); }\n"
         " outer() { local foo=outer; inner foo; typeset -p foo; }\n"
         " foo=3 ; { outer foo } always { typeset -p foo }\n)",
         "typeset -a foo=( alpha beta gamma )\ntypeset -g foo=3\n");
  expect("(\n inner() { local \"${1:?}\"; local -nu var=\"$1\"; var=(alpha beta gamma); }\n"
         " outer() { local -a foo=(outer); inner foo; typeset -p foo; }\n"
         " foo=3 ; { outer foo } always { typeset -p foo }\n)",
         "typeset -a foo=( alpha beta gamma )\ntypeset -g foo=3\n");
  expect("() {\n  () {\n    local -nu upref=$1\n    local var=at_upref\n    print -- $upref\n"
         "  } var\n}",
         "\n");
  // The manual's examples.
  expect("caller=OUTER\nfunc() {\n  print before local: $caller\n  typeset -n outer=$1\n"
         "  local caller=INNER\n  print by reference: $outer\n  outer=RESULT\n}\n"
         "func caller\nprint after func: $caller",
         "before local: OUTER\nby reference: OUTER\nafter func: RESULT\n");
  expect("caller=OUTER\nfunc() {\n  print before local: $caller\n  local caller=INNER\n"
         "  print after local: $caller\n  typeset -n -u outer=$1\n"
         "  print by reference: $outer\n  outer=RESULT\n}\n"
         "func caller\nprint after func: $caller",
         "before local: OUTER\nafter local: INNER\nby reference: OUTER\nafter func: RESULT\n");
}

// K01's local references pointing at a global one of the same name, and
// hiding one.
TEST(NamerefM19c, LocalAndGlobalReferences) {
  expect("unset -n ref\nunset var\ntypeset -n ref=var\ntypeset var=GLOBAL\n"
         "() {\n typeset -n ref=$1\n print -r $ref\n ref=RESET\n typeset -p ref var\n} ref\n"
         "typeset -p ref var",
         "GLOBAL\ntypeset -n ref=ref\ntypeset -g var=RESET\ntypeset -n ref=var\n"
         "typeset var=RESET\n");
  expect("unset -n ref\nunset var\ntypeset -n ref=var\n"
         "() {\n typeset -n ref=$1\n print -r $ref\n ref=RESET\n typeset -p ref var\n} ref\n"
         "typeset -p ref var",
         "\ntypeset -n ref=ref\ntypeset -g var=RESET\ntypeset -n ref=var\n"
         "typeset -g var=RESET\n");
  expect("unset -n ref\nunset var1\ntypeset -n ref=var1\n"
         "() {\n  typeset -n ref=var2\n  ref=RESET\n  typeset -p ref var2\n}\n"
         "typeset -p ref var2",
         "typeset -n ref=var2\ntypeset -g var2=RESET\ntypeset -n ref=var1\n"
         "typeset -g var2=RESET\n");
  expect("unset -n ref\ntypeset -n ref=GLOBAL\n() {\n  typeset -gn ref=RESET\n}\n"
         "typeset -p ref",
         "typeset -n ref=RESET\n");
  expect("bar=xx\ntypeset -n foo=bar\n() {\n  typeset -n foo; foo=zz\n"
         "  foo=zz || print -u2 foo: assignment failed\n  typeset -p bar zz\n}\nunset zz\n"
         "() { typeset -n foo; foo=zz; local zz; foo=zz; typeset -p bar zz }",
         "typeset -g bar=xx\ntypeset -g zz=zz\ntypeset -g bar=xx\ntypeset zz=zz\n");
  expect("unset var1 var2\ntypeset -n ref1=var1\n() {\n  typeset -n ref2=ref1\n"
         "  typeset -n ref1=var2\n  typeset -i ref2=42\n  typeset -p ref1 ref2 var1 var2\n}",
         "typeset -n ref1=var2\ntypeset -n ref2=ref1\ntypeset -i var1=42\n",
         "(anon):typeset:4: no such variable: var2\n", 1);
  expect("() {\n  typeset var1=var1\n  typeset var2=var2\n  typeset -n ref1=var1\n"
         "  echo \"ref1=$ref1\";\n  () {\n    typeset -n ref1=var2\n    typeset -n ref2=ref1\n"
         "    echo \"ref1=$ref1\";\n    echo \"ref2=$ref2\";\n  }\n}",
         "ref1=var1\nref1=var2\nref2=var2\n");
  expect("() {\n  typeset var1=var1\n  typeset -n ref1=var1\n  echo ref1=$ref1;\n  () {\n"
         "    typeset var2=var2\n    typeset -n ref1\n    typeset -n ref2=ref1\n"
         "    ref1=var2\n    echo ref1=$ref1;\n    echo ref2=$ref2;\n  }\n}",
         "ref1=var1\nref1=var2\nref2=var2\n");
}

// K01's functions e…k: references declared in g, given their names at
// different depths, with and without -u, read in the functions g calls.
TEST(NamerefM19c, AssignmentAtADifferentScope) {
  str prep =
      "function e() { local s=$0 a=($0); f \"$@\"; }\n"
      "function f() { local s=$0 a=($0); g \"$@\"; }\n"
      "function g() {\n"
      "  if (($2)); then local -n $1 rs ra;\n"
      "  else local -n $1 rs=s ra=a; fi;\n"
      "  if (($2 == 1)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:1: rs=$rs - ra=$ra\";\n"
      "  local s=$0 a=($0);\n"
      "  if (($2 == 2)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:2: rs=$rs - ra=$ra\";\n"
      "  h \"$@\";\n"
      "  echo \"$0:3: rs=$rs - ra=$ra\";\n"
      "}\n"
      "function h() {\n"
      "  if (($2 == 3)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:1: rs=$rs - ra=$ra\";\n"
      "  local s=$0 a=($0);\n"
      "  if (($2 == 4)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:2: rs=$rs - ra=$ra\";\n"
      "  i \"$@\";\n"
      "  echo \"$0:3: rs=$rs - ra=$ra\";\n"
      "  k \"$@\"\n"
      "}\n"
      "function i() {\n"
      "  if (($2 == 5)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:1: rs=$rs - ra=$ra\";\n"
      "  local s=$0 a=($0);\n"
      "  if (($2 == 6)); then rs=s; ra=a; fi;\n"
      "  echo \"$0:2: rs=$rs - ra=$ra\";\n"
      "  j \"$@\";\n"
      "  echo \"$0:3: rs=$rs - ra=$ra\";\n"
      "  k \"$@\";\n"
      "}\n"
      "function j() { echo \"$0:1: rs=$rs - ra=$ra\"; local s=$0 a=($0); "
      "echo \"$0:2: rs=$rs - ra=$ra\"; }\n"
      "functions -c j k\n"
      "local s=T a=(T);\n";
  // The lines g:1 … g:3, each line's value given: the first `none` empty,
  // then `v` (and from line `inner` on `v2`, from `outer` on `v3`).
  auto lines = [](int none, strv v, int inner = 15, strv v2 = {}, int outer = 15,
                  strv v3 = {}) {
    strv where[] = {"g:1", "g:2", "h:1", "h:2", "i:1", "i:2", "j:1", "j:2", "i:3",
                    "k:1", "k:2", "h:3", "k:1", "k:2", "g:3"};
    str out;
    for (int n = 0; n < 15; ++n) {
      strv x = n < none ? strv{} : n >= outer ? v3 : n >= inner ? v2 : v;
      out += str(where[n]) + ": rs=" + str(x) + " - ra=" + str(x) + "\n";
    }
    return out;
  };
  expect(prep + "e -u 0", lines(0, "f"));
  expect(prep + "e '' 0", lines(0, "f"));
  expect(prep + "e -u 2", lines(1, "f"));
  expect(prep + "e -u 6", lines(5, "f"));
  expect(prep + "e '' 6", lines(5, "i", 11, "h", 14, "g"));
}

// References bound to a local of a function called later are bound again
// when it returns, to what their names find then (K01's "Transitive
// references", "rebound nameref", "hidden reference", "multiple nested
// scopes").
TEST(NamerefM19c, BoundAgainWhenAScopeEnds) {
  expect("function f1() {\n"
         "  typeset var=$0;\n"
         "  typeset -n ref1 ref2; typeset -n ref3=ref2;\n"
         "  function f2() {\n"
         "    typeset ref2=XX;\n"
         "    function f3() {\n"
         "      typeset var=$0;\n"
         "      function f4() {\n"
         "        typeset var=$0;\n"
         "        ref1=var;\n"
         "        ref3=var;\n"
         "        echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "      }\n"
         "      f4;\n"
         "      echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "      function g4() {\n"
         "        typeset var=$0;\n"
         "        function g5() {\n"
         "          typeset var=$0;\n"
         "          echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "        }\n"
         "        g5;\n"
         "        echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "      }\n"
         "      g4;\n"
         "      echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "    }\n"
         "    f3;\n"
         "    echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "  }\n"
         "  f2;\n"
         "  echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "  function h2() {\n"
         "    typeset var=$0;\n"
         "    function h3() {\n"
         "      typeset var=$0;\n"
         "      echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "    }\n"
         "    h3;\n"
         "    echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "  }\n"
         "  h2;\n"
         "  echo \"$0: ref1=$ref1 ref2=$ref2 ref3=$ref3\";\n"
         "}\n"
         "f1",
         "f4: ref1=f4 ref2=XX ref3=f4\nf3: ref1=f3 ref2=XX ref3=f3\n"
         "g5: ref1=f3 ref2=XX ref3=f3\ng4: ref1=f3 ref2=XX ref3=f3\n"
         "f3: ref1=f3 ref2=XX ref3=f3\nf2: ref1=f1 ref2=XX ref3=f1\n"
         "f1: ref1=f1 ref2=f1 ref3=f1\nh3: ref1=f1 ref2=f1 ref3=f1\n"
         "h2: ref1=f1 ref2=f1 ref3=f1\nf1: ref1=f1 ref2=f1 ref3=f1\n");
  expect("() {\n  typeset -n ref1 ref2\n  local var=l1\n  () {\n    () {\n      local var=l3\n"
         "      ref1=var\n      echo A1: ref1=$ref1 ref2=$ref2\n    }\n    ref2=var\n"
         "    echo A2: ref1=$ref1 ref2=$ref2\n    () {\n      local var=l3\n"
         "      echo A3: ref1=$ref1 ref2=$ref2\n    }\n    echo A4: ref1=$ref1 ref2=$ref2\n"
         "    local var=l2\n    echo A5: ref1=$ref1 ref2=$ref2\n  }\n"
         "  echo A6: ref1=$ref1 ref2=$ref2\n}\n"
         "() {\n  typeset -n ref1 ref2\n  () {\n    () {\n      local var=l3\n      ref1=var\n"
         "      echo B1: ref1=$ref1 ref2=$ref2\n    }\n    ref2=var\n"
         "    echo B2: ref1=$ref1 ref2=$ref2\n    () {\n      () {\n        local var=l4\n"
         "        echo B3: ref1=$ref1 ref2=$ref2\n      }\n      local var=l3\n"
         "      echo B4: ref1=$ref1 ref2=$ref2\n    }\n    local var=l2\n"
         "    echo B5: ref1=$ref1 ref2=$ref2\n    () {\n      () {\n        local var=l4\n"
         "        echo B6: ref1=$ref1 ref2=$ref2\n      }\n      local var=l3\n"
         "      echo B7: ref1=$ref1 ref2=$ref2\n    }\n    echo B8: ref1=$ref1 ref2=$ref2\n"
         "  }\n  local var=l1\n  echo B9: ref1=$ref1 ref2=$ref2\n}",
         "A1: ref1=l3 ref2=\nA2: ref1=l1 ref2=l1\nA3: ref1=l1 ref2=l1\nA4: ref1=l1 ref2=l1\n"
         "A5: ref1=l1 ref2=l1\nA6: ref1=l1 ref2=l1\nB1: ref1=l3 ref2=\nB2: ref1= ref2=\n"
         "B3: ref1=l4 ref2=l4\nB4: ref1=l3 ref2=l3\nB5: ref1=l2 ref2=l2\nB6: ref1=l2 ref2=l2\n"
         "B7: ref1=l2 ref2=l2\nB8: ref1=l2 ref2=l2\nB9: ref1=l1 ref2=l1\n");
  expect("typeset -n ref1\ntypeset -n ref2\ntypeset -n ref3=ref2\ntypeset var=aaa\n() {\n"
         "  typeset -i ref2=123\n  typeset var=bbb\n  () {\n    typeset var=ccc\n"
         "    ref1=var\n    ref3=var\n    echo A:ref1=$ref1 ref2=$ref2 ref3=$ref3\n  }\n"
         "  echo B:ref1=$ref1 ref2=$ref2 ref3=$ref3\n  () {\n    typeset var=ddd\n"
         "    echo C:ref1=$ref1 ref2=$ref2 ref3=$ref3\n  }\n"
         "  echo D:ref1=$ref1 ref2=$ref2 ref3=$ref3\n}\n"
         "echo E:ref1=$ref1 ref2=$ref2 ref3=$ref3\n() {\n  typeset var=eee\n"
         "  echo F:ref1=$ref1 ref2=$ref2 ref3=$ref3\n}\necho G:ref1=$ref1 ref2=$ref2 ref3=$ref3",
         "A:ref1=ccc ref2=123 ref3=ccc\nB:ref1=bbb ref2=123 ref3=bbb\n"
         "C:ref1=bbb ref2=123 ref3=bbb\nD:ref1=bbb ref2=123 ref3=bbb\n"
         "E:ref1=aaa ref2=aaa ref3=aaa\nF:ref1=aaa ref2=aaa ref3=aaa\n"
         "G:ref1=aaa ref2=aaa ref3=aaa\n");
  expect("typeset ref\ntypeset var1=var1@scope1\ntypeset var2=var2@scope1\n() {\n"
         "  typeset var1=var1@scope2\n  typeset var2=var2@scope2\n"
         "  typeset -g -n ref=var1; echo A:$ref\n  typeset -g -n ref=var2; echo B:$ref\n"
         "  () {\n    typeset var1=var1@scope3\n    typeset -g -n ref=var1; echo C:$ref\n"
         "    () {\n      typeset var1=var1@scope4\n      typeset var2=var2@scope4\n"
         "      typeset -g -n ref=var1; echo D:$ref\n      typeset -g -n ref=var2; echo E:$ref\n"
         "    }\n    echo F:$ref\n  }\n  echo G:$ref\n  unset -n ref\n  echo H:$ref\n}\n"
         "echo I:$ref",
         "A:var1@scope2\nB:var2@scope2\nC:var1@scope3\nD:var1@scope4\nE:var2@scope4\n"
         "F:var2@scope2\nG:var2@scope2\nH:\nI:\n");
  expect("typeset ref\n() {\n  typeset var=var\n  typeset -g -n ref=var; echo A:$ref\n"
         "  unset -n ref\n  typeset -g -i16 ref=255; echo B:$ref\n}\necho C:$ref",
         "A:var\nB:16#FF\nC:16#FF\n");
}

// `for` loop variables that are references refer to each value in turn.
TEST(NamerefM19c, ForLoops) {
  expect("unset -n ref\nunset one\ntypeset -n ref\ntypeset one=ONE\n"
         "for ref in one ref two; do print -r $ref; done",
         "ONE\n", "ztst:5: ref: invalid self reference\n", 1);
  expect("unset -n ref\nunset one\ntypeset -n ref\n() {\n typeset one=ONE\n"
         " for ref in one ref two; do print -r ${(t)ref}; done\n}",
         "scalar-local\n", "(anon):2: ref: invalid self reference\n", 1);
  expect("unset -n ref\nunset one var\ntypeset -n ref=var\n() {\n typeset one=ONE\n"
         " typeset -n ref=ref\n for ref in one ref two; do\n  typeset -p ref\n  print -r $ref\n"
         " done\n typeset -p ref\n}\ntypeset -p ref",
         "typeset -n ref=one\nONE\ntypeset -n ref=ref\n\ntypeset -n ref=two\n\n"
         "typeset -n ref=two\ntypeset -n ref=var\n");
  expect("unset -n ref\nunset one\ntypeset -n ref\n() {\n setopt localoptions warn_nested_var\n"
         " typeset one=ONE\n for ref in one two; do print -r ${(t)ref}; done\n"
         " typeset -n ref\n for ref in one two; do print -r ${(t)ref}; done\n}",
         "scalar-local\n\nscalar-local\n\n",
         "(anon):3: reference ref in enclosing scope set to local variable one\n");
  expect("typeset -n ref=var\n{\n  for ref in valid1 inv@lid valid2; do typeset -p ref; done\n"
         "} always { TRY_BLOCK_ERROR=0 }\ntypeset -nr ref=var\n{\n"
         "  for ref in valid3 valid4; do typeset -p ref; done\n} always { TRY_BLOCK_ERROR=0 }",
         "typeset -n ref=valid1\n",
         "ztst:3: invalid variable name: inv@lid\nztst:7: read-only reference: ref\n", 1);
  expect("unset -n ref\ntypeset -n ref\n() {\n  setopt localoptions warn_nested_var\n"
         "  typeset inner\n  ref=inner\n}\ntypeset -p ref",
         "typeset -n ref=inner\n",
         "(anon):3: reference ref in enclosing scope set to local variable inner\n");
}

// unset: what the reference stands for (nothing for a placeholder or a
// name not defined; a hidden parameter where it is), elements of it;
// `unset -n` the reference itself; read-only ones.
TEST(NamerefM19c, Unset) {
  expect("typeset var=value\ntypeset -n ptr=var\nunset \"ptr[3]\"\ntypeset -p var\n"
         "unset \"ptr[2,3]\"\ntypeset -p var\nunset ptr\ntypeset -p var\n"
         "typeset var=(val1 val2 val3 val4 val5)\nunset \"ptr[3]\"\ntypeset -p var\n"
         "unset \"ptr[2,4]\"\ntypeset -p var\nunset ptr\ntypeset -p var\n"
         "typeset -A var=(key1 val1 key2 val2)\nunset \"ptr[key2]\"\ntypeset -p var\n"
         "unset ptr\ntypeset -p var",
         "typeset var=vaue\ntypeset var=ve\ntypeset -a var=( val1 val2 '' val4 val5 )\n"
         "typeset -a var=( val1 '' val5 )\ntypeset -A var=( [key1]=val1 )\n");
  expect("typeset var=value\ntypeset -n ptr=var\nunset -n ptr\ntypeset -p var ptr",
         "typeset var=value\n");
  expect("typeset var=value\ntypeset -n ptr2=var\ntypeset -n ptr1=ptr2\nunset ptr1\n"
         "typeset -p ptr1 ptr2 var",
         "typeset -n ptr1=ptr2\ntypeset -n ptr2=var\n");
  str fn = "test-unset() {\n  typeset var0=foo\n  typeset -n ref1=var0 ref2=ref1\n"
           "  typeset cmd=(unset $@); echo \"#\" $cmd; $cmd\n  typeset -p var0 ref1 ref2\n}\n";
  expect(fn + "test-unset -n ref1\ntest-unset -n ref2\ntest-unset -n -m ref1\n"
         "test-unset -n -m ref2",
         "# unset -n ref1\ntypeset var0=foo\ntypeset -n ref2=ref1\n"
         "# unset -n ref2\ntypeset var0=foo\ntypeset -n ref1=var0\n"
         "# unset -n -m ref1\ntypeset var0=foo\ntypeset -n ref2=ref1\n"
         "# unset -n -m ref2\ntypeset var0=foo\ntypeset -n ref1=var0\n");
  expect(fn + "test-unset ref1\ntest-unset ref2\ntest-unset -m ref1\ntest-unset -m ref2",
         "# unset ref1\ntypeset -n ref1=var0\ntypeset -n ref2=ref1\n"
         "# unset ref2\ntypeset -n ref1=var0\ntypeset -n ref2=ref1\n"
         "# unset -m ref1\ntypeset -n ref1=var0\ntypeset -n ref2=ref1\n"
         "# unset -m ref2\ntypeset -n ref1=var0\ntypeset -n ref2=ref1\n");
  expect("test-unset() {\n  typeset var0=12345\n  typeset -n ref1=var0 ref2=ref1\n"
         "  typeset cmd=(unset $@); echo \"#\" $cmd; $cmd\n  typeset -p var0\n}\n"
         "test-unset ref1\"[3]\"\ntest-unset ref2\"[3]\"\ntest-unset -n ref1\"[3]\"\n"
         "test-unset -n ref2\"[3]\"",
         "# unset ref1[3]\ntypeset var0=1245\n# unset ref2[3]\ntypeset var0=1245\n"
         "# unset -n ref1[3]\ntypeset var0=1245\n# unset -n ref2[3]\ntypeset var0=1245\n");
  expect("test-unset() {\n  typeset -r var=foo\n  typeset -n ref=var\n"
         "  typeset cmd=(unset $@); echo \"#\" $cmd; { $cmd 2>&1 } always { TRY_BLOCK_ERROR=0 }\n"
         "  typeset -p var\n}\n"
         "test-unset var\ntest-unset ref\ntest-unset -m ref\ntest-unset ref\"[2]\"\n"
         "test-unset -n ref\"[2]\"",
         "# unset var\ntest-unset:3: read-only variable: var\ntypeset -r var=foo\n"
         "# unset ref\ntest-unset:3: read-only variable: var\ntypeset -r var=foo\n"
         "# unset -m ref\ntest-unset:3: read-only variable: var\ntypeset -r var=foo\n"
         "# unset ref[2]\ntest-unset:3: read-only variable: var\ntypeset -r var=foo\n"
         "# unset -n ref[2]\ntest-unset:3: read-only variable: var\ntypeset -r var=foo\n");
  expect("test-unset() {\n  typeset -n ref1 ref2=ref1\n"
         "  typeset cmd=(unset $@); echo \"#\" $cmd; $cmd\n  typeset -p ref1 ref2\n}\n"
         "test-unset ref1\ntest-unset -m ref2",
         "# unset ref1\ntypeset -n ref1\ntypeset -n ref2=ref1\n"
         "# unset -m ref2\ntypeset -n ref1\ntypeset -n ref2=ref1\n");
  expect("test-unset() {\n  typeset -n ref1=undefined ref2=ref1\n"
         "  typeset cmd=(unset $@); echo \"#\" $cmd; $cmd\n  typeset -p ref1 ref2\n}\n"
         "test-unset ref1\ntest-unset -m ref2",
         "# unset ref1\ntypeset -n ref1=undefined\ntypeset -n ref2=ref1\n"
         "# unset -m ref2\ntypeset -n ref1=undefined\ntypeset -n ref2=ref1\n");
  expect("test-unset() {\n  typeset -n refg1=g1 refl1=l1\n  () {\n"
         "    typeset -g g1=glb1 g2=glb2\n    typeset    l1=lcl1 l2=lcl2\n    () {\n"
         "      typeset -n refg2=g2 refl2=l2\n"
         "      typeset cmd=(unset $@ refg1 refg2 refl1 refl2); echo \"#\" $cmd; $cmd\n"
         "    } $@\n    typeset -p g1 g2 l1 l2 2>&1\n  } $@\n  unset g1 g2\n}\n"
         "test-unset\ntest-unset -m",
         "# unset refg1 refg2 refl1 refl2\n(anon):typeset:7: no such variable: g1\n"
         "(anon):typeset:7: no such variable: g2\n"
         "# unset -m refg1 refg2 refl1 refl2\n(anon):typeset:7: no such variable: g1\n"
         "(anon):typeset:7: no such variable: g2\n");
  expect("test-unset() {\n  typeset -g g=glb\n  typeset    l=lcl\n  typeset -n refg=g refl=l\n"
         "  () {\n    typeset g=hide-g\n    typeset l=hide-l\n"
         "    typeset cmd=(unset $@ refg refl); echo \"#\" $cmd; $cmd\n"
         "    echo \"# inner scope\"\n    typeset -p g l 2>&1\n  } $@\n  echo \"# outer scope\"\n"
         "  typeset -p g l 2>&1\n  unset g\n}\ntest-unset",
         "# unset refg refl\n# inner scope\ntypeset g=hide-g\ntypeset l=hide-l\n"
         "# outer scope\ntest-unset:typeset:12: no such variable: g\n");
}

// Type changes through references: by assignment (not of a parameter a
// local hides), by plain typeset.
TEST(NamerefM19c, TypeChanges) {
  expect("typeset -A -g VAR0=(aa AA)\ntypeset -n -g REF0=VAR0\ntypeset -A -g var0=(aa AA)\n"
         "typeset -A var1=(aa AA)\n() {\n  typeset -A var2=(aa AA)\n"
         "  typeset -n ref0=var0 ref1=var1 ref2=var2\n"
         "  REF0=foo; ref0=foo; ref1=foo; ref2=foo;\n  typeset -pm VAR0 var\\?\n"
         "  REF0=(aa AA); ref0=(aa AA); ref1=(aa AA); ref2=(aa AA);\n  typeset -pm VAR0 var\\?\n"
         "  REF0=(zz ZZ); ref0=(zz ZZ); ref1=(zz ZZ); ref2=(zz ZZ);\n  typeset -pm VAR0 var\\?\n"
         "}",
         "typeset -g VAR0=foo\ntypeset -g var0=foo\ntypeset -g var1=foo\ntypeset var2=foo\n"
         "typeset -g -a VAR0=( aa AA )\ntypeset -g -a var0=( aa AA )\n"
         "typeset -g -a var1=( aa AA )\ntypeset -a var2=( aa AA )\n"
         "typeset -g -a VAR0=( zz ZZ )\ntypeset -g -a var0=( zz ZZ )\n"
         "typeset -g -a var1=( zz ZZ )\ntypeset -a var2=( zz ZZ )\n");
  expect("typeset -A -g ass0=(aa AA)\ntypeset -A ass1=(aa AA)\ntypeset -a -g arr0=(aa AA)\n"
         "typeset -a arr1=(aa AA)\ntypeset -g str0=foo\ntypeset str1=foo\n() {\n"
         "  typeset -n Ass0=ass0 Ass1=ass1 Arr0=arr0 Arr1=arr1 Str0=str0 Str1=str1\n"
         "  typeset ass0 ass1 arr0 arr1 str0 str1\n"
         "  { Ass0=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "  { Ass1=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "  { Arr0=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "  { Arr1=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "  { Str0=(x) } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "  { Str1=(x) } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "}\ntypeset -p ass0 ass1 arr0 arr1 str0 str1",
         "1\n1\n1\n1\n1\n1\ntypeset -g -A ass0=( [aa]=AA )\ntypeset -A ass1=( [aa]=AA )\n"
         "typeset -g -a arr0=( aa AA )\ntypeset -a arr1=( aa AA )\ntypeset -g str0=foo\n"
         "typeset str1=foo\n",
         "(anon):3: can't change type of hidden variable: ass0\n"
         "(anon):4: can't change type of hidden variable: ass1\n"
         "(anon):5: can't change type of hidden variable: arr0\n"
         "(anon):6: can't change type of hidden variable: arr1\n"
         "(anon):7: can't change type of hidden variable: str0\n"
         "(anon):8: can't change type of hidden variable: str1\n");
  expect("typeset -A ass=(aa AA)\ntypeset -a arr=(aa AA)\ntypeset -i int=42\ntypeset str=foo\n"
         "typeset -n Ass=ass Arr=arr Int=int Str=str\n"
         "{ typeset Ass=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "{ typeset Arr=foo } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "{ typeset Int=(aa AA) } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "{ typeset Str=(aa AA) } always { TRY_BLOCK_ERROR=0 }; echo $?\n"
         "typeset -p ass arr int str",
         "1\n1\n0\n0\ntypeset -A ass=( [aa]=AA )\ntypeset -a arr=( aa AA )\n"
         "typeset -a int=( aa AA )\ntypeset -a str=( aa AA )\n",
         "ztst:typeset:6: ass: inconsistent type for assignment\n"
         "ztst:typeset:7: arr: inconsistent type for assignment\n");
  // K01's "type changes via typed typeset to references" (all of it
  // since 19d: +i, +a and +A make a scalar anew).
  expect("typeset var\ntypeset -n ref=var\n"
         "unset var; typeset    var=fubar; typeset    ref=barfu; typeset -p var\n"
         "unset var; typeset -i var=12345; typeset +i ref=barfu; typeset -p var\n"
         "unset var; typeset -a var=(a A); typeset +a ref=barfu; typeset -p var\n"
         "unset var; typeset -A var=(a A); typeset +A ref=barfu; typeset -p var\n"
         "unset var; typeset    var=fubar; typeset -i ref=56789; typeset -p var\n"
         "unset var; typeset -i var=12345; typeset -i ref=56789; typeset -p var\n"
         "unset var; typeset -a var=(a A); typeset -i ref=56789; typeset -p var\n"
         "unset var; typeset -A var=(a A); typeset -i ref=56789; typeset -p var\n"
         "unset var; typeset    var=fubar; typeset -a ref=(z Z); typeset -p var\n"
         "unset var; typeset -i var=12345; typeset -a ref=(z Z); typeset -p var\n"
         "unset var; typeset -a var=(a A); typeset -a ref=(z Z); typeset -p var\n"
         "unset var; typeset -A var=(a A); typeset -a ref=(z Z); typeset -p var\n"
         "unset var; typeset    var=fubar; typeset -A ref=(z Z); typeset -p var\n"
         "unset var; typeset -i var=12345; typeset -A ref=(z Z); typeset -p var\n"
         "unset var; typeset -a var=(a A); typeset -A ref=(z Z); typeset -p var\n"
         "unset var; typeset -A var=(a A); typeset -A ref=(z Z); typeset -p var",
         "typeset var=barfu\ntypeset var=barfu\ntypeset var=barfu\ntypeset var=barfu\n"
         "typeset -i var=56789\ntypeset -i var=56789\ntypeset -i var=56789\n"
         "typeset -i var=56789\n"
         "typeset -a var=( z Z )\ntypeset -a var=( z Z )\ntypeset -a var=( z Z )\n"
         "typeset -a var=( z Z )\n"
         "typeset -A var=( [z]=Z )\ntypeset -A var=( [z]=Z )\ntypeset -A var=( [z]=Z )\n"
         "typeset -A var=( [z]=Z )\n");
}

// K01's test-setting-ref: assignment and typeset of a placeholder, an
// unset reference and one to a name not defined, global or local, directly
// or through another reference.
TEST(NamerefM19c, SettingNotFullyDefinedReferences) {
  str prep =
      "test-setting-ref() {\n"
      "  local K G N;\n"
      "  for K in i s d; do\n"
      "    for G in -g \"\"; do\n"
      "      for N in 0 1; do\n"
      "        test-setting-ref-aux $1\n"
      "      done\n"
      "    done\n"
      "  done\n"
      "  unset -n ref0 ref1 var\n"
      "}\n"
      "test-setting-ref-aux() {\n"
      "  unset -n ref0 ref1 var\n"
      "  ((N < 1)) || typeset $G -n ref1=ref0\n"
      "  local kind print\n"
      "  case $K in\n"
      "    i) kind=\"uninitialized reference\"     ; check=ref0; typeset $G -n ref0;;\n"
      "    s) kind=\"unset reference\"             ; check=ref0; typeset $G -n ref0; "
      "unset -n ref0;;\n"
      "    d) kind=\"reference to not-yet-defined\"; check=var ; typeset $G -n ref0=var;;\n"
      "  esac\n"
      "  echo \"# $K:$kind - ${${G:-local}/-g/global} - ref$N\"\n"
      "  { eval ${(e)1}; typeset -p $check } always { TRY_BLOCK_ERROR=0 } 2>&1\n"
      "}\n";
  auto run = [&](strv code) { return ztst(prep + "test-setting-ref '" + str(code) + "'").out; };
  // The lines for one K: global ref0, global ref1, local ref0, local ref1.
  auto four = [](strv k, strv kind, strv a, strv b, strv c, strv d) {
    str out;
    strv where[] = {"global - ref0", "global - ref1", "local - ref0", "local - ref1"};
    strv shown[] = {a, b, c, d};
    for (int n = 0; n < 4; ++n)
      out += "# " + str(k) + ":" + str(kind) + " - " + str(where[n]) + "\n" + str(shown[n]);
    return out;
  };
  strv I = "uninitialized reference", S = "unset reference", D = "reference to not-yet-defined";
  EXPECT_EQ(run("ref$N=str"),
            four("i", I, "typeset -g -n ref0=str\n", "typeset -g -n ref0=str\n",
                 "typeset -n ref0=str\n", "typeset -n ref0=str\n")
          + four("s", S, "typeset -g ref0=str\n", "typeset -g ref0=str\n",
                 "typeset ref0=str\n", "typeset ref0=str\n")
          + four("d", D, "typeset -g var=str\n", "typeset -g var=str\n",
                 "typeset -g var=str\n", "typeset -g var=str\n"));
  EXPECT_EQ(run("ref$N=( foo bar )"),
            four("i", I,
                 "(eval):1: ref0: can't change type of a named reference\ntypeset -g -n ref0\n",
                 "(eval):1: ref1: can't change type of a named reference\ntypeset -g -n ref0\n",
                 "(eval):1: ref0: can't change type of a named reference\ntypeset -n ref0\n",
                 "(eval):1: ref1: can't change type of a named reference\ntypeset -n ref0\n")
          + four("s", S, "typeset -g -a ref0=( foo bar )\n", "typeset -g -a ref0=( foo bar )\n",
                 "typeset -a ref0=( foo bar )\n", "typeset -a ref0=( foo bar )\n")
          + four("d", D, "typeset -g -a var=( foo bar )\n", "typeset -g -a var=( foo bar )\n",
                 "typeset -g -a var=( foo bar )\n", "typeset -g -a var=( foo bar )\n"));
  EXPECT_EQ(run("typeset $G ref$N=str"),
            four("i", I, "typeset -g -n ref0=str\n", "typeset -g -n ref0=str\n",
                 "typeset -n ref0=str\n", "typeset -n ref0=str\n")
          + four("s", S, "typeset -g ref0=str\n", "typeset -g ref0=str\n",
                 "typeset ref0=str\n", "typeset ref0=str\n")
          + four("d", D, "typeset -g var=str\n", "typeset -g var=str\n",
                 "typeset var=str\n", "typeset var=str\n"));
  str no_type = "(eval):typeset:1: ref0: can't change type of a named reference\n";
  EXPECT_EQ(run("typeset $G -a ref$N=( foo bar )"),
            four("i", I, no_type + "typeset -g -n ref0\n", no_type + "typeset -g -n ref0\n",
                 no_type + "typeset -n ref0\n", no_type + "typeset -n ref0\n")
          + four("s", S, "typeset -g -a ref0=( foo bar )\n", "typeset -g -a ref0=( foo bar )\n",
                 "typeset -a ref0=( foo bar )\n", "typeset -a ref0=( foo bar )\n")
          + four("d", D, "typeset -g -a var=( foo bar )\n", "typeset -g -a var=( foo bar )\n",
                 "typeset -a var=( foo bar )\n", "typeset -a var=( foo bar )\n"));
  EXPECT_EQ(ztst(prep + "typeset i42=42\ntest-setting-ref 'typeset $G -i ref$N=i42'").out,
            four("i", I, no_type + "typeset -g -n ref0\n", no_type + "typeset -g -n ref0\n",
                 no_type + "typeset -n ref0\n", no_type + "typeset -n ref0\n")
          + four("s", S, "typeset -g -i ref0=42\n", "typeset -g -i ref0=42\n",
                 "typeset -i ref0=42\n", "typeset -i ref0=42\n")
          + four("d", D, "typeset -g -i var=42\n", "typeset -g -i var=42\n",
                 "typeset -i var=42\n", "typeset -i var=42\n"));
}

// Options with -n: -r, -u, -h and -H only (the others named, in zsh's
// order); -m refused; read-only references; not exported under
// ALL_EXPORT; `+n`.
TEST(NamerefM19c, Options) {
  expect("typeset -nm foo=bar", "", "ztst:typeset:1: -m not allowed with -n\n", 1);
  expect("typeset -nariu ref=var", "",
         "ztst:typeset:1: -a not allowed with -n\nztst:typeset:1: -i not allowed with -n\n", 1);
  expect("typeset -hn ref_h\ntypeset -Hn ref_H\ntypeset -p ref_h ref_H",
         "typeset -n ref_h\ntypeset -n ref_H\n");
  expect("unset -n ref\ntypeset -rn ref=RO\ntypeset -p ref\n"
         "(typeset -n ref=RW 2>&1 && typeset -p ref)\nprint status: $? expected: 1\n"
         "typeset +r -n ref\ntypeset -p ref\ntypeset -r +n ref\ntypeset -p ref\n"
         "(typeset -rn ref 2>&1 && typeset -p ref)\nprint status: $? expected: 0\n"
         "typeset +r -n ref=RW\ntypeset -p ref\ntypeset -r -n ref=RX\ntypeset -p ref\n"
         "typeset +rn ref=RW\ntypeset -p ref",
         "typeset -rn ref=RO\nztst:typeset:4: ref: read-only reference\n"
         "status: 1 expected: 1\ntypeset -n ref=RO\ntypeset -r ref=RO\ntypeset -rn ref=RO\n"
         "status: 0 expected: 0\ntypeset -n ref=RW\ntypeset -rn ref=RX\ntypeset ref=RW\n");
  expect("typeset -n ref1\nsetopt allexport\nref1=var\ntypeset -n ref2\nunsetopt allexport\n"
         "typeset -p ref1 ref2",
         "typeset -n ref1=var\ntypeset -n ref2\n");
  // `local -n`, `declare -n`; export, readonly, integer and float have no -n.
  expect("local -n a=x\ndeclare -n b=y\ntypeset -p a b", "typeset -n a=x\ntypeset -n b=y\n");
  for (strv cmd : {"export", "readonly", "integer", "float"})
    expect(str(cmd) + " -n r=x", "", "ztst:" + str(cmd) + ":1: bad option: -n\n", 1);
}

// The (!) flag reads and assigns the reference itself.
TEST(NamerefM19c, BangFlag) {
  expect("typeset -n r1 r2=\ntypeset var=aaa\ntypeset -n r3=var\n"
         "print -- \"[${(!)r1}] [${(!)r3}] [$r3] ${(!)+r1} ${(!)+nosuch}\"",
         "[] [var] [aaa] 0 0\n");
  auto r = ztst("show() { printf \"%-13s: %-3s - %-3s\\n\" \"$@\" }\n"
                "typeset var=aaa\ntypeset -n refN=\"\" refS=var\n"
                "show '${refX}'       ${(q!)refN}       ${(q!)refS}\n"
                "show '${refX+1}'     ${(q!)refN+1}     ${(q!)refS+1}\n"
                "show '${refX:+1}'    ${(q!)refN:+1}    ${(q!)refS:+1}\n"
                "show '${refX-bbb}'   ${(q!)refN-bbb}   ${(q!)refS-bbb}\n"
                "show '${refX:-ccc}'  ${(q!)refN:-ccc}  ${(q!)refS:-ccc}\n"
                "show '${refX:=ccc}'  ${(q!)refN:=ccc}  ${(q!)refS:=ccc}\n"
                "show '${refX}'       ${(q!)refN}       ${(q!)refS}\n"
                "show '${refX::=ddd}' ${(q!)refN::=ddd} ${(q!)refS::=ddd}\n"
                "show '${refX}'       ${(q!)refN}       ${(q!)refS}\n"
                "show '${var}'        ${var}");
  EXPECT_EQ(r.out,
            "${refX}      : ''  - var\n"
            "${refX+1}    : 1   - 1  \n"
            "${refX:+1}   : ''  - 1  \n"
            "${refX-bbb}  : ''  - var\n"
            "${refX:-ccc} : ccc - var\n"
            "${refX:=ccc} : ccc - var\n"
            "${refX}      : ccc - var\n"
            "${refX::=ddd}: ddd - ddd\n"
            "${refX}      : ddd - ddd\n"
            "${var}       : aaa -    \n");
  EXPECT_EQ(r.err, "");
}

// A prefix assignment through a reference sets what it refers to for the
// command, and puts it back.
TEST(NamerefM19c, PrefixAssignment) {
  expect("x=1\ntypeset -n r=x\nf() { echo in:$x }\nr=2 f\necho out:$x\n"
         "r=3 env | grep '^x='\necho $x",
         "in:2\nout:1\nx=3\n1\n");
}

// A special parameter can't become a reference, nor be hidden by a local
// one but with -h (zsh's typeset_single), also those jfsh keeps as plain
// globals ($IFS).  (zsh 5.9's typeset -p shows no -h; zsh 5.10's does.)
TEST(NamerefM19c, SpecialParameters) {
  Shell sh;
  auto r = sh.run("mp=/nonexist; f() { local -n PATH=mp; echo rc $?; }; f; echo not reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "f:local: PATH: can't change type of a special parameter\n");
  EXPECT_EQ(sh.run("f() { local -hn PATH=mp; echo rc $?; typeset -p PATH; }; f").out,
            "rc 0\ntypeset -n PATH=mp\n");
  r = sh.run("typeset -n IFS=x; echo not reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:typeset:1: IFS: can't change type of a special parameter\n");
  r = sh.run("f() { local -n SECONDS=x; }; f; echo not reached");
  EXPECT_EQ(r.err, "f:local: SECONDS: can't change type of a special parameter\n");
  // A local of one is special too (but made with -h); a module's that a
  // local may hide isn't; nor are zsh's others missing ($LANG).
  r = sh.run("f() { local IFS=:; local -n IFS=y; }; f; echo not reached");
  EXPECT_EQ(r.err, "f:local: IFS: can't change type of a special parameter\n");
  EXPECT_EQ(sh.run("f() { local -h IFS; local -n IFS=y; echo st $?; }; f").out, "st 0\n");
  EXPECT_EQ(sh.run("f() { local -n dirstack=x; echo st $?; }; f; : $dirstack; f").out,
            "st 0\nst 0\n");
  r = sh.run("typeset -n LANG=x; echo not reached");
  EXPECT_EQ(r.err, "jfsh:typeset:1: LANG: can't change type of a special parameter\n");
}

// What fails through a reference with zsh's zwarn, or silently (an array
// for a placeholder, a -u reference with nothing below), doesn't end the
// line, in builtins and expansions too; a later error still does.
TEST(NamerefM19c, FailuresThatGoOn) {
  Shell sh;
  auto r = sh.run("typeset -n r; read -A r <<< 'a b'; echo read $?; set -A r a b; echo set $?\n"
                  ": ${(A)r::=a b}; echo subst $?; print -v r hi; echo print $?; typeset -p r");
  EXPECT_EQ(r.out, "read 0\nset 0\nsubst 0\nprint 0\ntypeset -n r=hi\n");
  EXPECT_EQ(r.err, "jfsh:1: r: can't change type of a named reference\n"
                   "jfsh:1: r: can't change type of a named reference\n"
                   "jfsh:2: r: can't change type of a named reference\n");
  r = sh.run("f() {\n  local nothere=L; local -nu r=nothere\n  read r <<< x; echo read $?\n"
             "  read -A r <<< 'a b'; echo read-A $?\n  set -A r a b; echo set $?\n"
             "  print -v r hi; echo print $?\n  : ${r::=v}; echo subst $?\n"
             "  typeset r=5; echo typeset $?\n}\nf; echo top");
  EXPECT_EQ(r.out, "read 1\nread-A 0\nset 0\nprint 0\nsubst 0\ntypeset 1\ntop\n");
  EXPECT_EQ(r.err, "");
  // ${(AA)…::=…}: a -u reference that finds nothing, a placeholder (made
  // an association anew).
  r = sh.run("f() { local nothere=L; local -nu r=nothere; : ${(AA)=r::=k v}; echo st $?; }; f\n"
             "typeset -n p; : ${(AA)=p::=k v}; typeset -p p");
  EXPECT_EQ(r.out, "st 0\ntypeset -A p=( [k]=v )\n");
  EXPECT_EQ(r.err, "");
  // (AA) and (A) through references: what a local hides keeps its type,
  // a hidden association takes (A)'s words as pairs, a hidden placeholder
  // can't become one, nor a read-only parameter.
  struct Case {
    strv src, out, err;
  };
  for (const Case& c : {
         Case{"str0=foo; () { typeset -n S=str0; typeset str0; : ${(AA)=S::=k v}; }\n"
              "typeset -p str0",
              "", "(anon): can't change type of hidden variable: str0\n"},
         Case{"arr0=(a b); () { typeset -n S=arr0; typeset arr0; : ${(AA)=S::=k v}; }",
              "", "(anon): can't change type of hidden variable: arr0\n"},
         Case{"typeset -A h=(k v); () { typeset -n r=h; typeset h; : ${(A)=r::=a b}\n"
              "echo st $?; typeset -p h; }; typeset -p h",
              "st 0\ntypeset h=''\ntypeset -A h=( [a]=b )\n", ""},
         Case{"typeset -n ph; typeset -n s=ph; () { typeset ph=x; : ${(AA)=s::=k v}; }",
              "", "(anon): can't change type of hidden variable: ph\n"},
         Case{"readonly y=1; typeset -n ry=y; : ${(AA)=ry::=k v}; echo not reached",
              "", "jfsh:1: read-only variable: y\n"},
       }) {
    Shell one;
    auto got = one.run(c.src);
    EXPECT_EQ(got.out, c.out) << c.src;
    EXPECT_EQ(got.err, c.err) << c.src;
  }
  // Alone, the status is 1 after such a failure, or a later command
  // substitution's (zsh's cmdoutval).
  r = sh.run("typeset -n t; x=$(exit 3) t=(a); echo st $?; t=(a) x=$(true); echo st $?\n"
             "t=(a); echo st $?");
  EXPECT_EQ(r.out, "st 3\nst 0\nst 1\n");
  // In front of a command, which runs.
  r = sh.run("typeset -n w; w=(a) echo hi; echo st $?; f() { echo f; }; w=(a) f; echo st $?\n"
             "w=(a) /bin/echo ext; echo st $?\n(w=(a) exec /bin/echo exec)");
  EXPECT_EQ(r.out, "hi\nst 0\nf\nst 0\next\nst 0\nexec\n");
  EXPECT_EQ(r.err, "jfsh:1: w: can't change type of a named reference\n"
                   "jfsh:1: w: can't change type of a named reference\n"
                   "jfsh:2: w: can't change type of a named reference\n"
                   "jfsh:3: w: can't change type of a named reference\n");
  // zutil's builtins.
  r = sh.run("typeset -n z; zparseopts -a z a; echo st $?; zparseopts -A z a; echo st $?\n"
             "typeset -n reply; zstyle :a s x y; zstyle -a :a s reply; echo st $?");
  EXPECT_EQ(r.out, "st 0\nst 0\nst 0\n");
  EXPECT_EQ(r.err, "jfsh:1: z: can't change type of a named reference\n"
                   "jfsh:1: z: can't change type of a named reference\n"
                   "jfsh:2: reply: can't change type of a named reference\n");
  r = sh.run("readonly ro=1; typeset -n q; q=(a) ro=2; echo not reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: q: can't change type of a named reference\n"
                   "jfsh:1: read-only variable: ro\n");
}

// K01's interactive cases: a local hiding a global reference to $PS3, a
// string made a reference to it, and named directories (`~ref` is none,
// a reference is never one, what it refers to may be).
TEST(NamerefM19c, InteractiveCases) {
  EXPECT_EQ(interactive("typeset -n p=PS3\n() {\n typeset -p p\n local p\n typeset -p p\n"
                        " p=xx\n typeset -p p\n}\n"),
            "typeset -g -n p=PS3\ntypeset p=''\ntypeset p=xx\n");
  EXPECT_EQ(interactive("() {\n  typeset p=PS3\n  typeset -n p\n  p=zz\n}\ntypeset -p PS3\n"),
            "typeset PS3=zz\n");
  // (Each named directory and its path, by name.)
  EXPECT_EQ(interactive("show() { local k; print -rn nameddirs=; "
                        "for k in ${(ko)nameddirs}; do print -rn \" $k $nameddirs[$k]\"; done; "
                        "print }\n"
                        "typeset v1=/1 v2\ntypeset -n r1=v1 r2\n"
                        "{ echo \"~v1:\" ~v1 } 2>&1\n{ echo \"~r1:\" ~r1 } 2>&1\nshow\n"
                        "r1=/A\nshow\nhash -d v2=/2 r2=/R\nshow\nsetopt autonamedirs\nv2=V2\n"
                        "show\nr2=v2\nshow\nr2=/B\nshow\n"),
            "~v1: /1\njfsh: no such user or named directory: r1\n"
            "nameddirs= v1 /1\nnameddirs= v1 /A\nnameddirs= r2 /R v1 /A v2 /2\n"
            "nameddirs= r2 /R v1 /A\nnameddirs= r2 /R v1 /A\nnameddirs= r2 /R v1 /A v2 /B\n");
}

// zsh 5.9 behaviour of plain parameters K01's cases needed (checked with
// `zsh -f -c`): `typeset +r` with a value, a slice given an array value
// by typeset, unsetting a scalar's characters and an array's range (not
// element 0), the line going on after a read-only one's, a read-only
// association's key, `$00`.
TEST(NamerefM19c, PlainParametersTheCasesNeeded) {
  Shell sh;
  auto r = sh.run("typeset -r x=1; typeset +r x=2; echo $x\n"
                  "var=(new1 new2 new3 new4 new5); typeset var[2,4]=(new7 new8); typeset -p var\n"
                  "g() { local -a v=(1 2 3); typeset v[2]=(a b); typeset -p v; }; g\n"
                  "x=value; unset 'x[3]'; echo $x; unset 'x[2,3]'; echo $x\n"
                  "a=(1 2 3 4 5); unset 'a[2,4]'; typeset -p a; unset 'a[9]'; typeset -p a\n"
                  "unset 'a[-1]'; typeset -p a\n"
                  "h() { echo \"[$00] [$01] [$001]\"; }; h p q\n"
                  "readonly r=abc; unset 'r[1]'; echo rc=$?\n"
                  "typeset -i i[2]=(x); echo not reached");
  EXPECT_EQ(r.out, "2\ntypeset -a var=( new1 new7 new8 new5 )\ntypeset -a v=( 1 a b 3 )\n"
                   "vaue\nve\ntypeset -a a=( 1 '' 5 )\ntypeset -a a=( 1 '' 5 )\n"
                   "typeset -a a=( 1 '' '' )\n[h] [p] [p]\nrc=1\n");
  EXPECT_EQ(r.err, "jfsh:8: read-only variable: r\n"
                   "jfsh:typeset:9: i[2]: inconsistent type for assignment\n");
  EXPECT_EQ(sh.run("f() { var=(1 2 3); typeset var[2,4]=(a b); echo not reached; }; f").err,
            "f:typeset: var[2,4]: can't create local array elements\n");
  // ${(A)h::=…} of an association takes the words as pairs; (AA) makes a
  // plain parameter (of this scope, or an unset one) an association, not
  // a special one.
  r = sh.run("typeset -A h=(k v); : ${(A)=h::=a b}; typeset -p h\n"
             "f() { local x=1; : ${(AA)=x::=k v}; typeset -p x; }; f\n"
             ": ${(AA)=IFS::=k v}; echo not reached");
  EXPECT_EQ(r.out, "typeset -A h=( [a]=b )\ntypeset -A x=( [k]=v )\n");
  EXPECT_EQ(r.err, "jfsh:3: IFS: can't change type of a special parameter\n");
  // Element 0, and a read-only association's key (which goes).
  sh.run("unset h");
  r = sh.run("a=(1 2); unset 'a[0]'; echo rc $?; unset 'a[foo]'; echo rc $?; typeset -p a\n"
             "x=abc; unset 'x[0]'; echo rc $?\n"
             "typeset -A h; h=(k v j w); readonly h; unset 'h[k]'; echo rc $?; typeset -p h");
  EXPECT_EQ(r.out, "rc 1\nrc 1\ntypeset -a a=( 1 2 )\nrc 1\nrc 0\ntypeset -Ar h=( [j]=w )\n");
  EXPECT_EQ(r.err, "jfsh:1: a: assignment to invalid subscript range\n"
                   "jfsh:1: a: assignment to invalid subscript range\n"
                   "jfsh:2: x: assignment to invalid subscript range\n");
}

}  // namespace
}  // namespace jfsh
