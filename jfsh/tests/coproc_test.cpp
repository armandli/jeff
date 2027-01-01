// M19 phase 19a: coprocesses (`coproc`, `print -p`, `read -p`, `-u p`,
// `>&p`, `<&p`), checked against zsh 5.9 (`zsh -f -c`).  zsh has one
// coprocess at a time: a new one closes the pipes of the one before.
// Every test ends its coprocess (the end of its input, `kill`, or a
// command that exits), so nothing outlives it; nothing waits on a timer.

#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

// Each command runs in a shell of its own, so `%1` is its coprocess.
test::Run run(strv src) {
  Shell sh;
  return sh.run(src);
}

str out(strv src) { return run(src).out; }

// The coprocess's input and output, a command at a time.
TEST(CoprocM19a, PrintAndReadThroughTheCoprocess) {
  EXPECT_EQ(out("coproc cat; print -p hi; read -p l; echo \"got $l\"; kill %1"),
            "got hi\n");
  EXPECT_EQ(out("coproc cat; print -p a b c; print -p -n d; print -p; read -p x; "
                "echo \"[$x]\"; read -p y; echo \"[$y]\"; kill %1"),
            "[a b c]\n[d]\n");
  // `-u p` is -p; `>&p` and `<&p` are the coprocess too, `p` also from
  // an expansion.
  EXPECT_EQ(out("coproc cat; echo hi >&p; read l <&p; echo $l; x=p; echo yo >&$x; "
                "read -u p l; echo $l; print -u p again; read -p l; echo $l"),
            "hi\nyo\nagain\n");
  EXPECT_EQ(out("coproc cat; exec 8>&p 9<&p; echo hi >&8; read l <&9; echo $l; "
                "exec 8>&- 9<&-"),
            "hi\n");
  EXPECT_EQ(out("coproc echo hi; exec {a}<&p; read l <&$a; echo $l; exec {a}<&-"), "hi\n");
  // read's other forms read it too.
  EXPECT_EQ(out("coproc echo abc; read -k 2 -p k; echo $k; read -p l; echo l=$l"),
            "ab\nl=c\n");
  EXPECT_EQ(out("coproc echo a b c; read -A -p arr; echo $#arr; read -p z; echo rc=$?"),
            "3\nrc=1\n");
  EXPECT_EQ(out("coproc cat; print -p x; read -q -p k; echo rc=$? k=$k; read -p l; "
                "echo l=$l; kill %1"),
            "rc=1 k=n\nl=\n");
  auto r = run("coproc cat; print -p -z x; echo rc=$?; print -s -p x; echo rc=$?; kill %1");
  EXPECT_EQ(r.out, "rc=1\nrc=1\n");
  EXPECT_EQ(r.err, "jfsh:print:1: -p or -u not allowed with -s, -S, -v, or -z\n"
                   "jfsh:print:1: -p or -u not allowed with -s, -S, -v, or -z\n");
}

// The coprocess's command: a compound command, a function's, a pipeline
// (`jobs` names it without `coproc`), one of a && chain; `time coproc` and
// `coproc time` both time it.
TEST(CoprocM19a, WhatACoprocessRuns) {
  EXPECT_EQ(out("coproc { while read l; do echo \"<$l>\"; [[ $l == q ]] && break; done }; "
                "print -p b; read -p y; echo y=$y; print -p q; read -p y; echo y=$y; wait"),
            "y=<b>\ny=<q>\n");
  EXPECT_EQ(out("coproc (read l; echo \"($l)\"); print -p hello; read -p z; echo z=$z; wait"),
            "z=(hello)\n");
  EXPECT_EQ(out("coproc if true; then echo in; fi; read -p x; echo $x"), "in\n");
  EXPECT_EQ(out("f() { coproc echo inf; }; f; read -p x; echo $x"), "inf\n");
  EXPECT_EQ(out("coproc echo a && echo b; read -p x; echo $x"), "b\na\n");
  EXPECT_EQ(out("coproc echo a || echo b; read -p x; echo $x"), "a\n");
  EXPECT_EQ(out("true && coproc echo hi; read -p x; echo $x"), "hi\n");
  EXPECT_EQ(out("time coproc echo hi; read -p x; echo $x"), "hi\n");
  EXPECT_EQ(out("coproc time echo hi; read -p x; echo $x"), "hi\n");
  EXPECT_EQ(out("coproc cat | while read l; do echo \"[$l]\"; done; jobs; print -p qq; "
                "read -p w; echo w=$w; kill %1"),
            "[1]  + running    cat | \n"
            "       running    while read l; do; echo \"[$l]\"; done\n"
            "w=[qq]\n");
  // `&` changes nothing, and `&|` doesn't disown it (zsh's coproc makes it
  // Z_ASYNC).
  EXPECT_EQ(out("coproc echo a & read -p x; echo $x"), "a\n");
  EXPECT_EQ(out("coproc cat &| jobs; print -p x; read -p y; echo $y; kill %1"),
            "[1]  + running    cat\nx\n");
}

// `coproc` is a reserved word before a sublist, instead of `!`; alone it
// runs nothing (the coprocess there is stays).  Function text shows it
// as written.
TEST(CoprocM19a, ParsingAndText) {
  EXPECT_EQ(out("f() { time coproc cat; coproc time cat; coproc a && b; coproc { x; }; "
                "coproc; time coproc; coproc ( y ) }; which f"),
            "f () {\n\ttime coproc cat\n\tcoproc time cat\n\tcoproc a && b\n\tcoproc {\n"
            "\t\tx\n\t}\n\tcoproc\n\ttime coproc\n\tcoproc (\n\t\ty\n\t)\n}\n");
  for (auto [src, near] : {s::pair{"coproc ! cat", "!"}, {"! coproc cat", "coproc"},
                           {"a | coproc b", "coproc"}, {"x=1 coproc echo hi", "coproc"}}) {
    auto r = run(src);
    EXPECT_EQ(r.err, "jfsh:1: parse error near `" + str(near) + "'\n") << src;
    EXPECT_EQ(r.rc, 1) << src;
  }
  EXPECT_EQ(out("echo coproc"), "coproc\n");
  EXPECT_EQ(out("coproc; echo rc=$?; false; coproc; echo rc=$?; false; time coproc; "
                "echo rc=$?; coproc && echo b"),
            "rc=0\nrc=0\nrc=0\nb\n");
  EXPECT_EQ(out("coproc cat; coproc; time coproc; print -p x; read -p y; echo $y; kill %1"),
            "x\n");
  EXPECT_EQ(out("coproc\necho x"), "x\n");
}

// Status 0 and $! for the coprocess, which `wait` and `kill` know as a
// job; at the end of its output read closes its pipes, after which there
// is none.
TEST(CoprocM19a, StatusJobsAndTheEnd) {
  EXPECT_EQ(out("coproc false; echo $?"), "0\n");
  EXPECT_EQ(out("coproc exit 3; wait $!; echo $?"), "3\n");
  EXPECT_EQ(out("coproc cat; print -p x; read -p y; echo $y; jobs; kill %1; wait; "
                "echo rc=$?"),
            "x\n[1]  + running    cat\nrc=0\n");
  auto r = run("coproc echo a; wait; read -p x; echo $x; read -p y; echo rc=$? y=$y; "
                 "read -p y; echo rc=$?");
  EXPECT_EQ(r.out, "a\nrc=1 y=\nrc=1\n");
  EXPECT_EQ(r.err, "jfsh:read:1: -p: no coprocess\n");
  // A new coprocess closes the old one's pipes.
  EXPECT_EQ(out("coproc echo a; coproc echo b; read -p x; echo $x"), "b\n");
}

// read's -t with the coprocess; -p beats -u, otherwise the last -u counts
// (`-u p` among them).
TEST(CoprocM19a, ReadOptions) {
  EXPECT_EQ(out("coproc sleep 1; read -t 0.1 -p x; echo rc=$? x=$x; kill %1"), "rc=1 x=\n");
  EXPECT_EQ(out("coproc echo hi; read -t 1 -p x; echo rc=$? x=$x"), "rc=0 x=hi\n");
  EXPECT_EQ(out("coproc echo hi; read -u p -u 0 x; echo x=$x"), "x=\n");
  EXPECT_EQ(out("coproc echo hi; read -u 0 -u p x; echo x=$x"), "x=hi\n");
  EXPECT_EQ(out("coproc echo hi; read -p -u zz x; echo x=$x"), "x=hi\n");
  auto r = run("read -u x y; echo $?; read -u p -u 0 x; echo $?");
  EXPECT_EQ(r.out, "1\n1\n");
  EXPECT_EQ(r.err, "jfsh:read:1: number expected after -u: x\n");
  EXPECT_EQ(out("coproc cat; print -u p -u 1 x; print -p -u 1 y; read -p l; echo l=$l; kill %1"),
            "x\nl=y\n");
}

// Before `&` a && / || chain runs in the shell and only its last pipeline
// in the background (zsh's execlist), so a coprocess anywhere in it is the
// shell's; `time coproc` there is a timed job forked whole; `! cmd &`
// drops the `!`.
TEST(CoprocM19a, InTheBackground) {
  EXPECT_EQ(out("true && coproc echo hi & read -p y; echo y=$y"), "y=hi\n");
  EXPECT_EQ(out("coproc echo a && echo b & wait $!; read -p y; echo y=$y"), "b\ny=a\n");
  EXPECT_EQ(out("false || coproc cat & print -p z; read -p y; echo y=$y; kill %1"), "y=z\n");
  EXPECT_EQ(out("coproc cat && sleep 0.3 & jobs; kill %1 %2"),
            "[1]  - running    cat\n[2]  + running    sleep 0.3\n");
  auto r = run("time coproc echo hi & wait; read -p y; echo y=$y");
  EXPECT_EQ(r.out, "y=\n");
  EXPECT_EQ(r.err, "jfsh:read:1: -p: no coprocess\n");
  EXPECT_EQ(out("x=1; x=2 && true & wait; echo x=$x"), "x=2\n");
  EXPECT_EQ(out("false && echo x & echo rc=$?"), "rc=1\n");
  EXPECT_EQ(out("true && ! false & echo rc=$?; wait $!; echo w=$?"), "rc=0\nw=1\n");
  EXPECT_EQ(out("! true & wait $!; echo w=$?"), "w=0\n");
  EXPECT_EQ(out("true && sleep 0.1 | cat & jobs; wait"),
            "[1]  + running    sleep 0.1 | \n       running    cat\n");
  EXPECT_EQ(out("true && sleep 0.1 &| jobs"), "");
  // (The job ends once it has started the coprocess, and `jobs` may come too
  // late to see it: in zsh on Linux too, but on macOS only in jfsh.  See
  // TODO.md, "Left after 20rr".)
  if (str job = out("time coproc sleep 0.3 & jobs; kill %1"); not job.empty()) {
    EXPECT_EQ(job, "[1]  + running    time coproc sleep 0.3\n");
  }
  // The earlier elements run in the shell, which waits for them.
  EXPECT_EQ(out("( cd / && true & wait; pwd )"), "/\n");
  EXPECT_EQ(out("f() { x=3 }; f && true & echo x=$x"), "x=3\n");
  // ERR_EXIT, ZERR and ERR_RETURN see the background job's status only
  // through `wait`.
  EXPECT_EQ(out("set -e; false && true & echo after1"), "after1\n");
  auto e = run("set -e; true && false & wait $!; echo after2");
  EXPECT_EQ(e.out, "");
  EXPECT_EQ(e.rc, 1);
  EXPECT_EQ(out("TRAPZERR() { echo zerr }; true && false & wait $!; echo r=$?"), "zerr\nr=1\n");
  EXPECT_EQ(out("TRAPZERR() { echo zerr }; false && true & echo r=$?"), "r=1\n");
  EXPECT_EQ(out("setopt errreturn; f() { false && true & echo inf }; f; echo out"),
            "inf\nout\n");
  // A last element skipped starts no job: $! and `wait` are as before.
  EXPECT_EQ(out("sleep 0.1 & p=$!; false && true & [[ $! == $p ]] && echo same; wait $!; "
                "echo w=$?"),
            "same\nw=0\n");
}

// Without a coprocess (zsh's messages).
TEST(CoprocM19a, NoCoprocess) {
  auto r = run("read -p x; echo rc=$?; print -p x; echo rc=$?; read -u p x; echo rc=$?; "
                 "print -u p x; echo rc=$?; echo x >&p; echo rc=$?; cat <&p; echo rc=$?");
  EXPECT_EQ(r.out, "rc=1\nrc=1\nrc=1\nrc=1\nrc=1\nrc=1\n");
  EXPECT_EQ(r.err, "jfsh:read:1: -p: no coprocess\njfsh:print:1: -p: no coprocess\n"
                   "jfsh:read:1: -p: no coprocess\njfsh:print:1: -p: no coprocess\n"
                   "jfsh:1: coprocess: bad file descriptor\n"
                   "jfsh:1: coprocess: bad file descriptor\n");
}

// The shell's children that stay shells keep the coprocess (a subshell, a
// command substitution, a background job); commands it runs don't get its
// pipes.
TEST(CoprocM19a, ChildrenAndCommands) {
  EXPECT_EQ(out("coproc cat; print -p hi; (read -p l; echo sub=$l); print -p two; "
                "echo $(read -p l; echo cs=$l); print -p three; "
                "{ read -p l; echo bg=$l; } & wait $!; kill %1"),
            "sub=hi\ncs=two\nbg=three\n");
  EXPECT_EQ(out("n=$(/bin/ls /dev/fd | wc -l); coproc cat; m=$(/bin/ls /dev/fd | wc -l); "
                "(( n == m )) && echo same; kill %1"),
            "same\n");
}

}  // namespace
}  // namespace jfsh
