// M20 phase 20n: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in C01arith and A05execution, checked against zsh 5.9 (`zsh
// -f`): `$((…))` read as arithmetic or else as commands (cmd_or_math),
// infinity and NaN in parameters, `-2` an argument, POSIX_IDENTIFIERS'
// scalars, `#!` interpreters looked for along $PATH, `wait` for jobs
// that aren't there, `repeat`'s count, and leftovers of 20m's review (an
// error in the EXIT trap under -t and in functions).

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

// C01 #59, #62: `$((` is arithmetic when a `)` that ends its text (outside
// parentheses, brackets, `${…}` and backquotes, a quote a character) is
// followed by another; otherwise it is a command substitution whose
// commands start with `(` (zsh's cmd_or_math), however its parentheses
// count: a case pattern's `)` among them.  Also in double quotes, `${…}`,
// a function's text and (z).  From 20l's Left list: `$(( ##" ))` is 34.
TEST(ArithExecutionM20n, ArithmeticOrCommandSubstitution) {
  expect("echo $(( ##\" )) $(( #\\' )) \"$(( ##\" ))\"\n"
         "echo $((echo zq_a) | tr a b)\n"
         "echo $((echo x); (echo y))\n"
         "echo \"x$((echo one); (echo two))y\"\n"
         "a=(1 2 3)\n"
         "echo $(( a[2] + ${#a} )) $(( $[1+2] * 2 )) $(( ${a[1]} + \"3\" )) $(( `echo 4` + 1 ))\n"
         "echo $((case foo in foo) echo yes;; esac)) ${x:-$((case b in b) echo inb;; esac))}\n"
         "echo $(echo $((case b in b) echo nest;; esac)))\n"
         "f() { echo $((case z in z) echo fn;; esac)) $((2*3)); }\n"
         "f\nfunctions f\n"
         "echo $(( 1 + \\\n2 ))\n"
         "echo $((case foo in\nbar)\necho not this\n;;\nfoo)\necho yes, this one\n;;\nesac)\n"
         "print after case in subshell)\n"
         "echo $((case foo in\nfoo)\nprint Worked OK\n;;\nesac))\n"
         "print -r -- ${(z):-'$((case a in a) b;; esac)) x'}\n",
         "34 39 34\nzq_b\nx y\nxone\ntwoy\n5 6 4 5\nyes inb\nnest\nfn 6\n"
         "f () {\n\techo $((case z in z) echo fn;; esac)) $((2*3))\n}\n3\n"
         "yes, this one after case in subshell\nWorked OK\n$((case a in a) b;; esac)) x\n");
  // A `)` closing no bracket makes it commands too; one that doesn't parse
  // is the line's parse error.
  expect("echo $(( 1 ] ))\necho after\n", "\nafter\n", "jfsh:1: command not found: 1\n");
  expect("echo $(( a[ ) ))\necho after\n", "", "jfsh:1: parse error near `)'\n", 1);
  // A backslash before the end character (or a bracket in `$[…]`) goes,
  // as zsh's Bnull.
  expect("echo $(( \\) ))\n", "", "jfsh:1: bad math expression: operand expected at `) '\n", 1);
  expect("echo $[ #\\] ]\n", "", "jfsh:1: bad math expression: illegal character: ]\n", 1);
  expect("echo $[ #\\) ]\n", "", "jfsh:1: bad math expression: unexpected ')'\n", 1);
  expect("echo $(( #\\\\ )) ${a:-$(( #\\} ))}\n", "32 125\n");
  // Nested `$((…) )` that are commands are read and expanded once each
  // level, not once for each level around them.
  str nested = "echo a";
  for (int k = 0; k < 60; ++k) nested = "echo $((" + nested + ") )";
  expect(nested + "\n", "a\n");
  // Reading ahead, a nested `$((` that is commands is read on as commands
  // from where its text stands: a `)` that stopped it may be quoted.
  expect("echo $(( $(echo $((echo \"a)\"; echo 3) | tail -1)) ))\n"
         "echo $(( $(echo $((echo 'a)'; echo 4) | tail -1)) ))\n"
         "eval 'echo $(( $(echo $((echo \"a)\"; echo 5) | tail -1)) ))'\n"
         "echo $(( $(echo $((echo `echo \")\"`; echo 6) | tail -1)) ))\n"
         "echo $(( $(echo $((echo a # it)s\necho 7) | tail -1)) ))\n"
         "echo $(( $(echo $((echo ${x:-\")\"}; echo 8) | tail -1)) ))\n"
         "echo $(( $(echo $((echo $')'; echo 9) | tail -1)) ))\n",
         "3\n4\n5\n6\n7\n8\n9\n");
  expect("echo $(( $(echo $((echo \"a)\") ) | tr -d a) + 2 ))\n", "",
         "jfsh:1: bad math expression: operand expected at `) + 2 '\n", 1);
  // What a math function runs is not the arithmetic around it.
  expect("zq_g() { let \"zq_z = #\\\\)\"; print -r -- \"in $zq_z\" }\nfunctions -M zq_g 0 0\n"
         "print -r -- $(( zq_g() ))\nlet \"zq_z = #\\\\)\"; print -r -- \"out $zq_z\"\n",
         "in 41\n41\nout 41\n");
}

// C01 #51: an infinite or NaN value in a parameter reads as zsh's
// convfloat writes it as a string.
TEST(ArithExecutionM20n, InfinityAndNaNInParameters) {
  expect("a='Inf'\n(( b = 1e500 )); (( c = -1e500 )); (( d = 0.0/0 ))\n"
         "print $b $c $d $(( b )) $(( a ))\nfloat f=1e500; print $f ${(t)b}\n",
         "Inf -Inf NaN Inf Inf\nInf float\n");
  // Listings print them as convfloat's fprintf does: `inf`, `nan`.
  expect("typeset -F f=1e500; typeset -E e=-1e500; float g; ((g=0./0)); typeset -p f e g\n"
         "set | grep -E '^(e|f|g)='; export f; export -p f\n"
         "a=($f); typeset -p a; print ${(qq)f}\n",
         "typeset -F f=inf\ntypeset -E e=-inf\ntypeset -E g=nan\ne=-inf\nf=inf\ng=nan\n"
         "export -F f=inf\ntypeset -a a=( Inf )\n'Inf'\n");
}

// C01 #69, A07 #1: a word like `-2` is no options but an argument, for
// any builtin (zsh's execbuiltin without BINF_KEEPNUM).
TEST(ArithExecutionM20n, NegativeNumbersAreArguments) {
  expect("print -20 -x\nprint $(( -2#101-16#f ))\n"
         "fn3() { return $1; print Error }\nfn() { fn3 $1; }\nfn -1; print $?\n",
         "-20 -x\n-20\n-1\n");
  // vared reads a parameter's name from the front of the word, as zsh's
  // fetchvalue (`-1` is $- and more); jobs, wait (digits and minuses a
  // pid) and popd (an entry named looked for first) take `-1` as zsh does.
  expect("vared -1; echo $?\nvared -- -x; a=1; vared a-b; vared 12x\n"
         "jobs -1; echo $?\nwait -1; echo $?\nwait 1-2; echo $?\n"
         "(popd -1; echo $?)\n(popd -0; echo $?)\n(popd; echo $?)\n",
         "1\n127\n127\n127\n1\n0\n1\n",
         "jfsh:vared:1: not an identifier: `-1'\njfsh:vared:2: not an identifier: `-x'\n"
         "jfsh:vared:2: not an identifier: `a-b'\njfsh:vared:2: not an identifier: `12x'\n"
         "jfsh:jobs:3: job not found: -1\njfsh:wait:4: pid -1 is not a child of this shell\n"
         "jfsh:wait:5: pid 1 is not a child of this shell\n"
         "jfsh:popd:6: no such entry in dir stack\njfsh:popd:8: directory stack empty\n");
  // A name with a subscript is left to the lookup (zsh edits the element;
  // without a terminal, `can't access terminal`).
  expect("a=(1 2); vared 'a[1]'\n", "", "jfsh:vared:1: no such variable: a[1]\n", 1);
}

// C01 #67: under POSIX_IDENTIFIERS a parameter arithmetic makes is a
// scalar, in the format `[#base]` gives (zsh's setnparam).
TEST(ArithExecutionM20n, PosixIdentifiersMakeScalars) {
  expect("unset n; (( n = 3 )); print ${(t)n}\nsetopt posix_identifiers\n"
         "unset n; (( n = 3 )); (( f = 1.5 )); (( [#16] h = 255 )); (( q = 1e500 ))\n"
         "print ${(t)n} $n ${(t)f} $f ${(t)h} $h $q\n",
         "integer\nscalar 3 scalar 1.5 scalar 16#FF Inf\n");
}

// A05 #4, #5: a `#!` interpreter without a slash that the system can't
// find is looked for along $PATH, the rest of the line after its first
// space one argument (zsh's zexecve); one not found, a directory, or a
// line with no newline says so.
TEST(ArithExecutionM20n, ShebangInterpreterAlongThePath) {
  TempDir t;
  auto exe = test::sf::perms::owner_all;
  test::sf::create_symlink("/bin/sh", t.path / "zq_sh");
  test::sf::create_directory(t.path / "zq_dir");
  t.file("zq_t1", "#!zq_sh\necho slashless \"$@\"\n", exe);
  t.file("zq_t2", "#!echo foo  bar \necho x\n", exe);
  t.file("zq_t3", "#!zq_nonesuch\necho x\n", exe);
  t.file("zq_t5", "#!zq_nonl", exe);
  t.file("zq_t6", "#!  echo\tfoo\n", exe);
  t.file("zq_t7", "#!zq_dir\n", exe);
  str p = t.path.string();
  // A #! line with no newline is the kernel's to judge, and zsh says what
  // execve did: macOS's runs nothing (ENOEXEC), Linux's looks for the
  // interpreter (ENOENT).
#if defined(__APPLE__)
  str nonl_rc = "126", nonl_err = "exec format error";
#else
  str nonl_rc = "127", nonl_err = "no such file or directory";
#endif
  expect("P=" + p + "\nPATH=$P:/bin zq_t1 a b; echo $?\nPATH=/bin:$P zq_t2 a; echo $?\n"
         "PATH=$P:/bin zq_t3; echo $?\nPATH=$P zq_t5; echo $?\nPATH=$P:/bin zq_t6 q; echo $?\n"
         "PATH=$P zq_t7; echo $?\n(PATH=$P:/bin; exec zq_t2 e); echo $?\n",
         "slashless a b\n0\nfoo  bar " + p + "/zq_t2 a\n0\n127\n" + nonl_rc + "\n127\n127\nfoo"
             "  bar " + p + "/zq_t2 e\n0\n",
         "jfsh:4: " + p + "/zq_t3: bad interpreter: zq_nonesuch: no such file or directory\n"
         "jfsh:5: " + p + "/zq_t5: bad interpreter: zq_nonl: " + nonl_err + "\n"
         "jfsh:6: " + p + "/zq_t6: bad interpreter: echo\\tfoo: no such file or directory\n"
         "jfsh:7: " + p + "/zq_t7: bad interpreter: zq_dir: no such file or directory\n");
  // An interpreter the system can't run (a script itself: ENOEXEC) is run
  // as named, a relative one from the current directory; one the system
  // doesn't find there is looked for along $PATH (`bin/…` under /bin).
  test::sf::create_directory(t.path / "bin");
  t.file("bin/zq_interp", "#!/bin/sh\necho \"[$1][$2][$3]\"\n", exe);
  t.file("zq_s1", "#!" + p + "/bin/zq_interp a1\necho x\n", exe);
  t.file("zq_s2", "#!bin/zq_interp\necho x\n", exe);
  expect("(cd " + p + "; ./zq_s1 a; echo $?; ./zq_s2 b; echo $?\n"
         "cd bin; PATH=/usr/bin:/bin ../zq_s2 c; echo $?)\n",
         "[a1][./zq_s1][a]\n0\n[./zq_s2][b][]\n0\n127\n",
         "jfsh:2: ../zq_s2: bad interpreter: bin/zq_interp: no such file or directory\n");
}

// A05 #33, #34: the current or previous job's number may be left on a
// slot a running pipeline holds, as zsh's curjob is (`%%: no such job`);
// a function call or `{ … }` gives up its slot as it starts, a simple
// sublist takes none, and a command waited for without a job moves the
// marks off its slot.  In a subshell job 1 is its own, in use, until a
// `wait` has waited for it.
TEST(ArithExecutionM20n, WaitForJobsThatArentThere) {
  // (Each in a shell of its own, its job table as at its start; what it
  // writes in order, stderr with stdout.)
  TempDir t;
  auto run = [&](strv name, strv script, strv out) {
    auto file = t.file(name, script, test::sf::perms::owner_all);
    expect(str(JFSH_BINARY) + " --norouter -f " + file.string() + " 2>&1\n", out);
  };
  run("zq_w1",
      "f() { sleep 0.2 & sleep 0.6 }; f\n"
      "g() { wait %%; echo a $?; wait %+; echo b $?; wait %-; echo c $?; wait %1; echo d $? }\n"
      "g; (setopt posixbuiltins; g); (g)\n",
      "g:wait: %%: no such job\na 127\ng:wait: %+: no such job\nb 127\n"
      "g:wait: no previous job\nc 127\ng:wait: %1: no such job\nd 127\n"
      "a 0\nb 127\nc 127\nd 127\n"
      "g:wait: no current job\na 127\ng:wait: no current job\nb 127\n"
      "g:wait: no previous job\nc 127\nd 0\n");
  run("zq_w2",
      "run() { eval \"$1\"; }\nrun 'sleep 0.2 & sleep 0.6'\n"
      "run 'wait %%; echo a $?; wait %-; echo c $?'\n"
      "w() { wait %%; echo w $?; wait %-; echo x $?; }; c1() { w; }; c1\n"
      "run '(setopt posix_builtins; wait %%; echo h $?; wait %+; echo i $?; wait %1; echo j $?)'\n"
      "/usr/bin/true\nw\n",
      "(eval):wait:1: %%: no such job\na 127\n(eval):wait:1: %-: no such job\nc 127\n"
      "w:wait: %%: no such job\nw 127\nw:wait: no previous job\nx 127\n"
      "h 0\ni 127\nj 127\n"
      "w:wait: no current job\nw 127\nw:wait: no previous job\nx 127\n");
  str file = t.path.string() + "/zq_w3";
  run("zq_w3",
      "(wait %1; echo a $?; wait %1; echo b $?; jobs %1; echo c $?)\n"
      "(jobs %1; echo d $?; kill -0 %1; echo e $?; wait %1; echo f $?; kill -0 %1; echo g $?)\n",
      "a 0\n" + file + ":wait:1: %1: no such job\nb 127\n" + file + ":jobs:1: %1: no such job\n"
      "c 127\nd 0\ne 0\nf 0\n" + file + ":kill:2: %1: no such job\ng 1\n");
  // A command a subshell runs itself (a pipeline's stage, a simple command
  // put in the background) is in job 1, which `%1` doesn't name there.
  file = t.path.string() + "/zq_w4";
  run("zq_w4",
      "jobs %1 | cat; echo $pipestatus\njobs %1 & wait\nsleep 0.2 & jobs %+ | cat; wait\n"
      "( jobs %1; echo $? ) | cat\n{ jobs %1; echo $?; } & wait\n"
      "wait %1 | cat; echo $pipestatus\n",
      file + ":jobs:1: %1: no such job\n127 0\n" + file + ":jobs:2: %1: no such job\n" + file
          + ":jobs:3: no current job\n0\n0\n" + file + ":wait:6: %1: no such job\n127 0\n");
  // A substitution in a command put in the background is in the
  // subshell's job 1 too, which `%1` names there.
  run("zq_w5", "typeset x=$(jobs %1; echo $? >&2) & wait\n", "0\n");
}

// A05 #36: repeat's count is its word expanded as one, quotes removed,
// then arithmetic (zsh's execrepeat: singsub, then mathevali).
TEST(ArithExecutionM20n, RepeatCountIsAWordFirst) {
  expect("(exit 3); repeat \"$?\" echo x\n(exit 2); repeat '?' echo y\n"
         "x=3; repeat x+1 echo w\nrepeat 1/0 echo p\necho not reached\n",
         "x\nx\nx\ny\ny\nw\nw\nw\nw\n", "jfsh:4: division by zero\n", 1);
}

// From 20m's review: a function's EXIT trap that an error stops makes the
// function's status 1, which ERR_EXIT and ERR_RETURN act on, and `||`.
TEST(ArithExecutionM20n, ErrorInAFunctionsExitTrap) {
  expect("set -e\nf() { trap \"echo \\$((1/0))\" EXIT; return 0; }\nf\necho no\n", "",
         "jfsh:3: division by zero\n", 1);
  expect("f() { trap \"echo \\$((1/0))\" EXIT; return 0; }\nf || echo or $?\n"
         "f && echo and; echo st $?\n",
         "or 1\nst 1\n", "jfsh:2: division by zero\njfsh:3: division by zero\n");
  expect("setopt errreturn\nf() { trap \"echo \\$((1/0))\" EXIT; return 0; }\n"
         "g() { f; echo no-g; }\ng; echo after $?\n",
         "", "g: division by zero\n", 1);
}

}  // namespace
}  // namespace jfsh
