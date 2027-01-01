// M20 phase 20d: an interactive jfsh in a zpty, as zsh's Test/ files that
// drive one (W02jobs, W03jobparameters, X04zlehighlight) find it, checked
// against zsh 5.9: the line read without ZLE under `+Z`, the shell's name
// as invoked, `jobs -d`, the display's attribute codes, region_highlight's
// ends, zsh/nearcolor in highlights and the widget's own specials.  The
// vi-mode and completion fixes are in editor_test.cpp and
// completion_test.cpp (…M20d).

#include <cstdio>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <pty_rig.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>
#include <jfsh/router/router.h>

namespace jfsh {
namespace {

using test::Pty;
using test::TempDir;
namespace sf = s::filesystem;

// The output of `cmd` (a shell command line), stderr included.
str run(const str& cmd) {
  s::FILE* p = ::popen((cmd + " 2>&1 </dev/null").c_str(), "r");
  if (not p) return {};
  str o;
  char buf[256];
  while (s::fgets(buf, sizeof buf, p)) o += buf;
  ::pclose(p);
  return o;
}

// A $ZDOTDIR with `rc` as its .jfshrc.
struct Rc {
  TempDir dir;
  explicit Rc(strv rc) {
    dir.file(".jfshrc", rc, sf::perms::owner_read | sf::perms::owner_write);
  }
  str path() const { return dir.path.string(); }
};

// Where zsh writes its name, the literal `zsh` (a message at the top of an
// interactive shell or a -c string, a job's status line), jfsh writes
// `zsh` when run as zsh, as the ztst runner does, else `jfsh`.
TEST(NameM20d, ZshWhenRunAsZsh) {
  TempDir d;
  sf::create_symlink(JFSH_BINARY, d.path / "zsh");
  sf::create_symlink(JFSH_BINARY, d.path / "sh");
  str zsh = (d.path / "zsh").string() + " --norouter -f -c ";
  EXPECT_EQ(run(zsh + "'nosuchcmd_m20d; print $ZSH_NAME'"),
            "zsh:1: command not found: nosuchcmd_m20d\nzsh\n");
  EXPECT_EQ(run((d.path / "sh").string() + " --norouter -c 'nosuchcmd_m20d'"),
            "jfsh:1: command not found: nosuchcmd_m20d\n");
  EXPECT_EQ(run(str(JFSH_BINARY) + " --norouter -f -c 'nosuchcmd_m20d'"),
            "jfsh:1: command not found: nosuchcmd_m20d\n");
}

// jobs -d: the directory each job was started in, after its line (zsh's
// printjob with lng & 4).
TEST(JobsM20d, Directory) {
  EXPECT_EQ(run(str(JFSH_BINARY) + " --norouter -f -c "
                "'cd /usr; sleep 0.3 & cd /; jobs -d; sleep 0.3 & jobs -d %2; wait'"),
            "[1]  + running    sleep 0.3\n(pwd : /usr)\n"
            "[2]  + running    sleep 0.3\n(pwd : /)\n");
}

// Without ZLE (`+Z`) the line is read from the terminal as it is set,
// as zsh's shingetline: nothing is drawn (no bracketed paste), `stty
// -echo` lasts, and a job's notice comes as it ends, while the shell waits
// for the line (NOTIFY).
TEST(InteractiveM20d, NoZleReadsTheTerminal) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("stty -echo; print one");
  ASSERT_TRUE(sh.expect("\none\r\n")) << sh.out;   // (not the echo)
  sh.line("print two");
  ASSERT_TRUE(sh.expect("two\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("print two"), str::npos) << sh.out;
  sh.line("sleep 0.2 &");
  EXPECT_TRUE(sh.expect("+ done")) << sh.out;
  EXPECT_EQ(sh.out.find("\x1b[?2004h"), str::npos) << sh.out;
}

// The display drawn afresh starts with the attributes off and the rest of
// the screen cleared (zsh's zrefresh with resetneeded); a message from a
// widget goes below the line without clearing what isn't there (zsh's
// trashzle clears only with a list kept below it).
TEST(InteractiveM20d, ResetAndTrash) {
  Rc rc("w() { : ${nosuchvar_m20d?boom} }\nzle -N w; bindkey '^T' w\n");
  Pty sh(rc.path());
  ASSERT_TRUE(sh.expect("\x1b[0m\x1b[27m\x1b[24m\x1b[J% ")) << sh.out;
  sh.send("\x14");
  ASSERT_TRUE(sh.expect("boom")) << sh.out;
  str before = sh.out.substr(0, sh.out.rfind("boom"));
  auto nl = before.rfind("\r\n");
  ASSERT_NE(nl, str::npos) << sh.out;
  EXPECT_EQ(before.find("\x1b[J", nl), str::npos) << sh.out;
}

// A highlight's attributes are turned off after its last character (zsh's
// TXT_ATTR_OFF bits), so the one under it comes back; with zsh/nearcolor
// a #rrggbb highlight is the nearest palette colour.
TEST(InteractiveM20d, RegionHighlightEnds) {
  Rc rc("TERM=xterm-256color\n"
        "zle_highlight=( fg_start_code:'CDE|3' fg_end_code:'|' )\n"
        "w() { BUFFER=true; region_highlight+=( '0 4 fg=green' '1 2 fg=red' ) }\n"
        "n() { BUFFER=true; region_highlight+=( '0 4 fg=#00cc00' '1 2 fg=#cc0000' ) }\n"
        "zle -N w; bindkey '^T' w; zle -N n; bindkey '^N' n\n");
  Pty sh(rc.path());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("\x14");
  EXPECT_TRUE(sh.expect("CDE|32|tCDE|31|rCDE|39|CDE|32|ueCDE|39|")) << sh.out;
  sh.send("\x03");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("zmodload zsh/nearcolor");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("\x0e");
  EXPECT_TRUE(sh.expect("CDE|340|tCDE|3160|rCDE|39|CDE|340|ueCDE|39|")) << sh.out;
}

// The widget's specials are its own (zsh's makezleparams at locallevel
// + 1): `typeset -p` there shows no -g.  A memo ends at a NUL.
TEST(InteractiveM20d, WidgetSpecialsAndMemos) {
  Rc rc("w() { region_highlight=( \"0 4 fg=green memo=some\"$'\\0'\"plugin\" )\n"
        "  typeset -p region_highlight }\n"
        "zle -N w; bindkey '^T' w\n");
  Pty sh(rc.path());
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("\x14");
  EXPECT_TRUE(sh.expect("typeset -a region_highlight=( '0 4 fg=green memo=some' )"))
      << sh.out;
}

// IGNORE_EOF without ZLE: an EOF at the terminal is zsh's message, the
// shell going on (zsh's loop: zerrnam, no bell).
TEST(InteractiveM20d, IgnoreEofWithoutZle) {
  Pty sh("/nonexistent/jfsh-test-zdotdir", "+Z");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.line("setopt ignoreeof");
  ASSERT_TRUE(sh.expect("% ")) << sh.out;
  sh.send("\x04");
  EXPECT_TRUE(sh.expect("jfsh: use 'exit' to exit.\r\n")) << sh.out;
  sh.line("print still");
  EXPECT_TRUE(sh.expect("still\r\n")) << sh.out;
  EXPECT_EQ(sh.out.find("\aj"), str::npos) << sh.out;
}

// Interactive input that isn't a terminal: IGNORE_EOF counts each EOF,
// the message for all but the tenth, which exits (zsh's loop, noexitct).
TEST(InteractiveM20d, IgnoreEofCountsWithoutATerminal) {
  TempDir d;
  sf::path in = d.file("in", "setopt ignoreeof\nprint x\n", sf::perms::owner_read);
  str out = run("sh -c '" + str(JFSH_BINARY) + " --norouter -f -i < " + in.string() + "'");
  s::size_t n = 0;
  for (s::size_t at = 0; (at = out.find("use 'exit' to exit.", at)) != str::npos; ++at) ++n;
  EXPECT_EQ(n, 9u) << out;
  EXPECT_NE(out.find("x\n"), str::npos) << out;
}

// ^L with a list below the line (ALWAYS_LAST_PROMPT) draws it again (zsh's
// resetvideo: showinglist back to -2), unless a widget other than a
// completion or display-only one ran since (zsh's invalidatelist: typing
// `x`, ^B).
TEST(InteractiveM20d, ClearScreenRedrawsTheList) {
  TempDir d;
  for (const char* f : {"fa1", "fa2", "fb"}) d.file(f, "", sf::perms::owner_read);
  Rc rc("cd " + d.path.string() + "\n");
  for (strv between : {"", "x", "\x02"}) {
    Pty sh(rc.path());
    ASSERT_TRUE(sh.expect("% ")) << sh.out;
    sh.send("ls f\t");
    ASSERT_TRUE(sh.expect("fa1  fa2  fb")) << sh.out;
    sh.send(between);
    sh.send("\x0c");
    ASSERT_TRUE(sh.expect("\x1b[2J")) << sh.out;
    if (between.empty()) {
      EXPECT_TRUE(sh.expect("fa1  fa2  fb")) << sh.out;
    } else {
      sh.pump(std::chrono::milliseconds(400));
      EXPECT_EQ(sh.tail().find("fa1  fa2  fb"), str::npos) << sh.out;
    }
  }
}

// The heuristic router runs a line with a NUL: system() can't be given it
// (it took the command up to the NUL, a quote unclosed, and sent the line
// to the agent).
TEST(RouterM20d, NulRuns) {
  HeuristicRouter r;
  EXPECT_EQ(r.classify(strv("a\0b", 3)).verdict, RouterVerdict::Run);
}

}  // namespace
}  // namespace jfsh
