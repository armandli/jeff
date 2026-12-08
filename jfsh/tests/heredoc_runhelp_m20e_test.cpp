// M20 phase 20e: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt) in Z03run-help and A04redirect, checked against zsh 5.9
// (`zsh -f`): functions named after the precommand modifiers, here-document
// delimiters and line continuation, `which -x N`, input MULTIOS, writes to
// a closed stdout, CONTINUE_ON_ERROR, assignments in front of `exec` under
// POSIX_BUILTINS and here-documents under a restrictive umask.

#include <cstdio>
#include <sys/wait.h>

#include <string>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;
namespace sf = s::filesystem;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// `jfsh -f -o CONTINUE_ON_ERROR` reading `script` on its standard input,
// stderr merged, in a process group of its own killed after 10 seconds;
// `rc` gets its exit status.
str run_stdin(const str& script, int& rc) {
  TempDir d;
  sf::path in = d.file("in", script, sf::perms::owner_read);
  str cmd = "perl -e 'setpgrp; $SIG{ALRM} = sub { kill 9, -$$ }; alarm 10; "
            "exit(system(@ARGV) >> 8)' "
          + str(JFSH_BINARY) + " --norouter -f -o CONTINUE_ON_ERROR 2>&1 < " + in.string();
  rc = -1;
  s::FILE* p = ::popen(cmd.c_str(), "r");
  if (not p) return {};
  str out;
  char buf[256];
  while (s::fgets(buf, sizeof buf, p)) out += buf;
  int st = ::pclose(p);
  if (WIFEXITED(st)) rc = WEXITSTATUS(st);
  return out;
}

// A function takes a precommand modifier's name (zsh's execcmd_exec finds
// the modifiers in the builtin table, after the functions), but after
// `builtin` or `command`; a disabled modifier is a command's name.
// (run-help's tests define `builtin`.)
TEST(PrecommandsM20e, FunctionsTakeModifierNames) {
  expect("builtin() { print FN:$@; }\n"
         "builtin echo hi\n"
         "command() { print C:$@; }\n"
         "command -v ls\n"
         "exec() { print E:$@; }\n"
         "exec >/dev/null\n"
         "noglob exec echo x\n"
         "unfunction builtin command exec\n"
         "noglob() { print -r -- N:\"$@\"; }\n"
         "noglob echo /bin/s[h]\n"
         "builtin noglob echo /bin/s[h]\n"
         "unfunction noglob\n"
         "f() { print F; }\n"
         "builtin() { print B:$@; }\n"
         "builtin f\n"
         "unfunction builtin\n"
         "disable noglob\n"
         "(noglob echo hi) 2>/dev/null; print $?\n"
         "enable noglob\n"
         "noglob() { print -r -- M:\"$@\"; }\n"
         "(exec -a builtin noglob echo /bin/s[h])\n"
         "builtin builtin noglob echo /bin/s[h]\n",
         "FN:echo hi\nC:-v ls\nE:echo x\nN:echo /bin/sh\n/bin/s[h]\nB:f\n127\n"
         "M:echo /bin/sh\n/bin/s[h]\n");
}

// The delimiter has its quotes removed and $'…' decoded, nothing expanded
// (zsh's quotesubst in gethere); `<<-` strips its tabs too.
TEST(HeredocM20e, DelimiterQuoting) {
  expect("cat <<-$'E\\x4eD'\n\t$x\n\tEND\n"
         "cat <<$'$x'\"\\\\y\"z\nbody\n$x\\yz\n",
         "$x\nbody\n");
}

// With an unquoted delimiter a backslash-newline joins the lines, the
// second keeping its tabs under `<<-`, and an escaped backslash doesn't;
// `functions` shows the body so joined.
TEST(HeredocM20e, LineContinuation) {
  expect("foo=bar\n"
         "f() {\ncat <<-H\n\t$foo\\\n\t$foo\n\ta\\\\\n\tb\\\\\\\n\tc\n\tH\n"
         "cat <<\"Q\"\na\\\nQ\n}\n"
         "f; functions f",
         "bar\tbar\na\\\nb\\\tc\na\\\n"
         "f () {\n\tcat <<H\n$foo\t$foo\na\\\\\nb\\\\\tc\nH\n\tcat <<\"Q\"\na\\\nQ\n}\n");
}

// Two here-documents to one command: both read (input MULTIOS), and the
// function text shows both bodies after the line; `which -x N` (and
// whence's, functions') indents by N spaces, 0 not at all.
TEST(HeredocM20e, TwoInALineAndIndentation) {
  expect("f() {\n  cat <<-x <<-y\n\tone\n\tx\n\ttwo\n\ty\n}\n"
         "f\nwhich -x2 f\nwhence -x 0 -c f\nfunctions -x3 f\n"
         "print -r -- $functions[f]\n"
         "g() { if true; then print; fi }\nwhich -x1 g\n"
         "which -x 3z g; print $?\n"
         "functions -x '' g; functions -x -1 g\n"
         "autoload -U h; which -x2 h; whence -x0 -c h",
         "one\ntwo\n"
         "f () {\n  cat <<x <<y\none\nx\ntwo\ny\n}\n"
         "f () {\ncat <<x <<y\none\nx\ntwo\ny\n}\n"
         "f () {\n   cat <<x <<y\none\nx\ntwo\ny\n}\n"
         "\tcat <<x <<y\none\nx\ntwo\ny\n"
         "g () {\n if true\n then\n  print\n fi\n}\n1\n"
         "g () {\nif true\nthen\nprint\nfi\n}\ng () {\nif true\nthen\nprint\nfi\n}\n"
         "h () {\n  # undefined\n  builtin autoload -XU\n}\n"
         "h () {\n# undefined\nbuiltin autoload -XU\n}\n",
         "jfsh:which:15: number expected after -x\n");
  // (`type` takes no -x.)
  Shell sh;
  auto r = sh.run_script("type -x 2 true");
  EXPECT_EQ(r.err, "jfsh:type:1: bad option: -x\n");
  EXPECT_EQ(r.rc, 1);
}

// Under MULTIOS the inputs to one fd are read one after the other (zsh's
// closemn's cat), a pipeline stage's pipe first; a target that globs to
// several comes after the other redirections (xpandredir appends them);
// an input and an output to one fd are "file mode mismatch".
TEST(RedirM20e, InputMultios) {
  TempDir d;
  d.file("in1", "one\n", sf::perms::owner_read);
  d.file("in2", "two\n", sf::perms::owner_read);
  expect("(cd " + d.path.string() + "\n"
         "cat <in1 <in2\n"
         "cat <in* <<<three\n"
         "print zero | cat <in1\n"
         "print zero | { cat <in2 }\n"
         "read a <in1 <in2; print $a\n"
         "cat <in1 0>/dev/null; print rc $?\n"
         "setopt nomultios; cat <in1 <in2)",
         "one\ntwo\nthree\none\ntwo\nzero\none\ntwo\none\nrc 1\ntwo\n",
         "jfsh:7: file mode mismatch on fd 0\n");
}

// print, echo and printf to a closed stdout: status 0 (bin_print's
// CLOSE_CLEANLY), and after each builtin that doesn't redirect fd 1 a
// warning while fd 1 is still closed (a builtin forked for itself, as a
// job or a pipeline stage, has no fd 1 of its own); what other builtins
// leave in stdio counts too.
TEST(RedirM20e, ClosedStdout) {
  expect("{ echo foo; } >&-; true; print -u2 a $?\n"
         "exec 9>&1; { print foo; exec 1>&9; true; } >&-; print -u2 bar\n"
         "f() { echo foo; }; f >&-; true\n"
         "(exec >&-; pwd; true)\n"
         "print foo >&- &; wait\n"
         "print foo >&- | true\n"
         "true | print foo >&-\n"
         "(print foo >&-; true)\n",
         "",
         "jfsh:1: write error: bad file descriptor\na 0\n"
         "jfsh:2: write error: bad file descriptor\nbar\n"
         "f: write error: bad file descriptor\n"
         "jfsh:4: write error: bad file descriptor\n"
         "jfsh:4: write error: bad file descriptor\n"
         "jfsh:5: write error: bad file descriptor\n"
         "jfsh:6: write error: bad file descriptor\n");
  expect("print foo >&-; print $?\n"
         "echo foo >&-; printf foo >&-; print $?\n"
         "(exec >&-; print foo; true; print -u2 rc $?)\n"
         "(exec >&-; echo foo; echo $? >&2; true)\n"
         "(exec >&-; print foo; exec >&2; print three)\n"
         "print -u1 foo >&- 2>/dev/null; print $?",
         "0\n0\n1\n",
         "jfsh:3: write error: bad file descriptor\n"
         "jfsh:3: write error: bad file descriptor\n"
         "rc 0\n"
         "jfsh:3: write error: bad file descriptor\n"
         "jfsh:4: write error: bad file descriptor\n"
         "0\n"
         "jfsh:5: write error: bad file descriptor\n"
         "three\n");
}

// The temp file of a here-document or here-string is made readable
// whatever the umask (zsh's gettempfile sets 0177).
TEST(RedirM20e, HereDocumentsUnderAnyUmask) {
  expect("(umask 0777\ncat <<'  HERE'\nlook\n  HERE\ncat <<<\"str\")", "look\nstr\n");
}

// Assignments in front of `exec` with redirections last only for it, but
// under POSIX_BUILTINS they stay (zsh's nullexec without save_params).
TEST(RedirM20e, ExecAssignmentsUnderPosixBuiltins) {
  expect("(x=1; x=2 exec 2>/dev/null; print x=$x)\n"
         "(setopt posixbuiltins; x=1; x=$(print y) exec 2>/dev/null; print x=$x)",
         "x=1\nx=y\n");
}

// CONTINUE_ON_ERROR: an error in a script ends its command line only, as
// zsh's main loop goes on; `${x?}` still ends it.  A failed assignment in
// front of a special builtin under POSIX_BUILTINS exits all the same,
// without the EXIT trap or zshexit (zsh's exit(1)).
TEST(ContinueOnErrorM20e, ScriptGoesOn) {
  expect("setopt continueonerror\n"
         "readonly foo\n"
         "foo=bar echo output; print same\n"
         "print next $?\n"
         "foo=bar set x\n"
         "print set\n",
         "next 1\nset\n",
         "jfsh:3: read-only variable: foo\njfsh:5: read-only variable: foo\n", 0);
  expect("setopt continueonerror\nprint ${x?bad}\nprint after\n", "", "jfsh:2: x: bad\n", 1);
  expect("setopt continueonerror posixbuiltins\n"
         "trap 'print T' EXIT\n"
         "readonly foo\n"
         "foo=bar set x\n"
         "print after\n",
         "", "jfsh:4: read-only variable: foo\n", 1);
  // Without it, the script ends at the first.
  expect("readonly foo\nfoo=bar echo output\nprint after\n", "",
         "jfsh:2: read-only variable: foo\n", 1);
  // (A04 tests 59 and 61.)
  int rc = 0;
  EXPECT_EQ(run_stdin("\nreadonly foo\nfoo=bar set output\necho output", rc),
            "jfsh: read-only variable: foo\noutput\n");
  EXPECT_EQ(rc, 0);
  EXPECT_EQ(run_stdin("trap 'print T' EXIT; zshexit() { print Z; }\n"
                      "setopt posixbuiltins\nreadonly foo\nfoo=bar set x\nprint after\n", rc),
            "jfsh: read-only variable: foo\n");
  EXPECT_EQ(rc, 1);
  // A sourced file ends at its error.
  TempDir d;
  sf::path f = d.file("f", "readonly foo\nfoo=bar set x\nprint in\n", sf::perms::owner_read);
  EXPECT_EQ(run_stdin(". " + f.string() + "\nprint after\n", rc),
            f.string() + ":2: read-only variable: foo\nafter\n");
  EXPECT_EQ(rc, 0);
}

}  // namespace
}  // namespace jfsh
