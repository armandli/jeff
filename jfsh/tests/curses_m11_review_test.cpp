// M11 review: zsh/curses (`zcurses` and its parameters) against zsh 5.9's
// Src/Modules/curses.c.  The expected values are zsh's.  The screen is
// set up on the fixture's captured stdout (not a terminal) with
// TERM=xterm; input comes from a file.  The curses state is
// process-wide, so each test unloads the module at the end.

#include <fstream>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh::test {

#ifdef JFSH_HAVE_CURSES

namespace {

constexpr const char* kInit = "TERM=xterm; zmodload zsh/curses; zcurses init\n";

// The last line of `out` after curses' own output (which `zcurses end`
// ends with `ESC >`, no newline): what a test prints at the end.
str last_line(const str& out) {
  str s = out;
  if (not s.empty() and s.back() == '\n') s.pop_back();
  auto cut = s.rfind('\n');
  s = cut == str::npos ? s : s.substr(cut + 1);
  cut = s.rfind("\033>");
  return cut == str::npos ? s : s.substr(cut + 2);
}

}  // namespace

TEST(CursesM11Review, ParametersAreReadonlySpecials) {
  Shell sh;
  auto r = sh.run(
      "zmodload zsh/curses\n"
      "print ${(t)zcurses_windows} ${(t)zcurses_keycodes} ${(t)ZCURSES_COLORS}\n"
      "print $#zcurses_windows $ZCURSES_COLORS $ZCURSES_COLOR_PAIRS\n"
      "print $zcurses_attrs / $zcurses_colors\n"
      "print $#zcurses_keycodes $zcurses_keycodes[1,4] $zcurses_keycodes[-3,-1]\n"
      "zcurses_attrs=(x)");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.out,
            "array-readonly-hide-hideval-special array-readonly-hide-hideval-special"
            " integer-readonly-hide-hideval-special\n"
            "0 0 0\n"
            "blink bold dim reverse standout underline / black red green yellow blue"
            " magenta cyan white default\n"
            "92 BREAK SRESET RESET DOWN MOUSE RESIZE EVENT\n");
  EXPECT_EQ(r.err, "jfsh:6: read-only variable: zcurses_attrs\n");
  EXPECT_EQ(sh.run("typeset -p ZCURSES_COLORS zcurses_windows").out,
            "typeset -ir ZCURSES_COLORS\ntypeset -ar zcurses_windows\n");
  EXPECT_EQ(sh.run("zmodload -u zsh/curses; print ${+zcurses_windows} ${+ZCURSES_COLORS}").out,
            "0 0\n");
}

TEST(CursesM11Review, SubcommandArgumentChecks) {
  Shell sh;
  auto r = sh.run(
      "zmodload zsh/curses\n"
      "zcurses; print $?; zcurses foo; print $?; zcurses addwin; print $?\n"
      "zcurses init a; print $?; zcurses move w 1 1 1; print $?\n"
      "zcurses addwin w 1 1 0 0; print $?; zcurses mouse; print $?\n"
      "zcurses end; print $?");
  EXPECT_EQ(r.out, "1\n1\n1\n1\n1\n1\n1\n0\n");
  EXPECT_EQ(r.err,
            "jfsh:zcurses:2: not enough arguments\n"
            "jfsh:zcurses:2: unknown subcommand: foo\n"
            "jfsh:zcurses:2: too few arguments for subcommand: addwin\n"
            "jfsh:zcurses:3: too many arguments for subcommand: init\n"
            "jfsh:zcurses:3: too many arguments for subcommand: move\n"
            "jfsh:zcurses:4: command `addwin' can't be used before `zcurses init'\n"
            "jfsh:zcurses:4: command `mouse' can't be used before `zcurses init'\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, WindowsInCreationOrderAndEndKeepsStdscr) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses addwin zz 1 1 0 0; zcurses addwin aa 1 1 0 0\n"
      "a=($zcurses_windows)\n"
      "zcurses end\n"
      "b=($zcurses_windows)\n"
      "zcurses addwin mm 1 1 0 0; c=$?\n"
      "zcurses delwin zz; zcurses delwin stdscr; d=$?\n"
      "zcurses init; e=$?\n"
      "zcurses end; print -r -- $a / $b / $c / $d / $e / $zcurses_windows");
  EXPECT_EQ(last_line(r.out), "stdscr zz aa / stdscr zz aa / 0 / 1 / 0 / stdscr aa mm");
  EXPECT_EQ(r.err, "jfsh:zcurses:7: window `stdscr' can't be deleted\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, BadWindowNamesEndTheLine) {
  Shell sh;
  auto r = sh.run(str(kInit) + "zcurses addwin w 2 2 0 0; zcurses addwin w 2 2 0 0; print reached");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(r.out.find("reached"), str::npos);
  EXPECT_EQ(r.err, "jfsh:zcurses:2: window already defined: w\n");
  r = sh.run("zcurses addwin '' 1 1 0 0; print reached");
  EXPECT_EQ(r.out.find("reached"), str::npos);
  EXPECT_EQ(r.err, "jfsh:zcurses:1: window name invalid: \n");
  // An unknown parent is only a warning, and names the new window.
  r = sh.run("zcurses addwin s 1 1 0 0 nope; print -n $?; zcurses delwin nope; print $?");
  EXPECT_EQ(last_line(r.out), "11");
  EXPECT_EQ(r.err, "jfsh:zcurses:1: window undefined: s\njfsh:zcurses:1: window undefined: nope\n");
  sh.run("zcurses end; zmodload -u zsh/curses");
}

TEST(CursesM11Review, SubwindowsUseScreenCoordinates) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses addwin p 5 20 2 2; zcurses addwin c 2 5 3 4 p\n"
      "zcurses position c pc\n"
      "zcurses delwin p; d1=$?; zcurses delwin c; zcurses delwin p; d2=$?\n"
      "zcurses end; print -r -- $pc / $d1 $d2 / $zcurses_windows");
  EXPECT_EQ(last_line(r.out), "0 0 3 4 2 5 / 1 0 / stdscr");
  EXPECT_EQ(r.err, "jfsh:zcurses:4: window `p' has subwindows, delete those first\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, ColourPairsAndQuerychar) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses addwin w 2 10 0 0\n"
      // The first pair named after init is made afresh, even
      // default/default, which leaves pair 0 without a name.
      "zcurses attr w default/default; zcurses querychar w q1\n"
      "zcurses attr w red/blue; zcurses string w a; zcurses move w 0 0; zcurses querychar w q2\n"
      "zcurses attr w 3/4; zcurses move w 1 0; zcurses string w Z; zcurses move w 1 0\n"
      "zcurses querychar w\n"
      "zcurses attr w foo/bar; a1=$?; zcurses attr w 300/1; a2=$?; zcurses attr w nope; a3=$?\n"
      "zcurses end; print -r -- \"$q1 / $q2 / $reply / $a1 $a2 $a3\"");
  EXPECT_EQ(last_line(r.out), "  0 / a red/blue / Z 3/4 / 1 1 1");
  EXPECT_EQ(r.err,
            "jfsh:zcurses:7: foreground color `foo' not known\n"
            "jfsh:zcurses:7: background color `bar' not known\n"
            "jfsh:zcurses:7: attribute `nope' not known\n");
  r = sh.run("zcurses querychar w 1x; print reached");
  EXPECT_EQ(r.out.find("reached"), str::npos);
  EXPECT_EQ(r.err, "jfsh:1: not an identifier: 1x\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, BgSetsColourAndCharacter) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses addwin w 2 10 0 0\n"
      "zcurses bg w red/blue @x; b1=$?; zcurses move w 1 3; zcurses querychar w q\n"
      "zcurses bg w nope red/green; b2=$?\n"
      "zcurses end; print -r -- $b1 $b2 / $q");
  EXPECT_EQ(last_line(r.out), "0 1 / x red/blue");
  EXPECT_EQ(r.err, "jfsh:zcurses:4: attribute `nope' not known\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, ScrollTimeoutClearAndResizeArguments) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses addwin w 3 10 0 0\n"
      // Scrolling by a count works with scrolling off.
      "zcurses scroll w 1; s1=$?; zcurses scroll w -1; s2=$?; zcurses scroll w on; s3=$?\n"
      "zcurses scroll w 2x; s4=$?; zcurses timeout w x; t1=$?; zcurses timeout w ''; t2=$?\n"
      "zcurses clear w foo; c1=$?; zcurses clear w eol; c2=$?\n"
      "zcurses resize 0 0; r1=$?; zcurses resize 8 30 bad; r2=$?\n"
      "zcurses position stdscr p\n"
      "zcurses end; print -r -- $s1 $s2 $s3 $s4 / $t1 $t2 / $c1 $c2 / $r1 $r2 / $p");
  EXPECT_EQ(last_line(r.out), "0 0 0 1 / 1 0 / 1 0 / 0 0 / 0 0 0 0 8 30");
  EXPECT_EQ(r.err,
            "jfsh:zcurses:4: scroll requires `on', `off' or integer: 2x\n"
            "jfsh:zcurses:4: timeout requires an integer: x\n"
            "jfsh:zcurses:5: `clear' expects `redraw', `eol' or `bot'\n"
            "jfsh:zcurses:6: `resize' expects `endwin', `nosave' or `endwin_nosave' for "
            "third argument, if given\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, MouseSubcommand) {
  Shell sh;
  auto r = sh.run(str(kInit) +
      "zcurses mouse motion -motion +motion; m1=$?\n"
      // zsh 5.9 refuses every delay (it tests the wrong pointer).
      "zcurses mouse delay 5; m2=$?\n"
      "zcurses end; print $m1 $m2");
  EXPECT_EQ(last_line(r.out), "0 1");
  EXPECT_EQ(r.err, "jfsh:zcurses:3: mouse delay requires an integer argument\n");
  sh.run("zmodload -u zsh/curses");
}

TEST(CursesM11Review, InputReportsCharactersKeysAndMouse) {
  Shell sh;
  auto dir = sf::temp_directory_path() / ("jfsh_curses_" + s::to_string(::getpid()));
  sf::create_directories(dir);
  {
    s::ofstream keys(dir / "keys", s::ios::binary);
    keys << "a\033OPb\033[M !!\033OAz";
  }
  // (Not xterm, whose mouse reports a newer ncurses takes in another form.)
  auto r = sh.run("TERM=screen; zmodload zsh/curses; zcurses init\n{\n"
      "  zcurses input stdscr c1 k1 m1; zcurses input stdscr c2 k2 m2\n"
      "  zcurses input stdscr c3 k3 m3; zcurses input stdscr c4 k4 m4\n"
      // A named key leaves the mouse array alone.
      "  m5=(keep); zcurses input stdscr c5 k5 m5\n"
      "  zcurses input stdscr; zcurses input stdscr c7; e=$?\n"
      "} <" + (dir / "keys").string() + "\n"
      "zcurses end\n"
      "print -r -- \"[$c1|$k1|$m1|${(t)m1}] [$c2|$k2|$m2] [$c3|$k3|$m3] [$c4|$k4|$m4]"
      " [$c5|$k5|$m5] [$REPLY] $e\"");
  EXPECT_EQ(last_line(r.out),
            "[a|||array] [|F1|] [b||] [|MOUSE|0 0 0 0 PRESSED1] [|UP|keep] [z] 1");
  sh.run("zmodload -u zsh/curses");
  sf::remove_all(dir);
}

#endif  // JFSH_HAVE_CURSES

}  // namespace jfsh::test
