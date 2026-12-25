// The line editor (M9), in process, through the pty rig in editor_rig.h.
// Key bindings and behaviour follow zsh 5.9's (`zsh -f`).

#include <chrono>
#include <string>
#include <string_view>

#include <editor_rig.h>
#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>
#include <jfsh/editor/completion.h>
#include <jfsh/editor/editor.h>
#include <jfsh/editor/syntax.h>

namespace jfsh {
namespace {

using namespace s::chrono_literals;
using namespace s::string_literals;
using test::Rig;
using test::Shell;
using test::TempDir;

// ---- Emacs mode -------------------------------------------------------------------

TEST(Editor, InsertAndMove) {
  Rig t;
  EXPECT_EQ(t.line("abc\x02\x02X\r"), "aXbc");
  EXPECT_EQ(t.line("abc\x01X\x05Y\r"), "XabcY");
  EXPECT_EQ(t.line("abc\x1b[D\x1b[DX\x1b[CY\r"), "aXbYc");
  EXPECT_EQ(t.line("abc\x1b[H<\x1b[F>\x1b[1~^\r"), "^<abc>");
  EXPECT_EQ(t.line("abc\x01\x1b[3~\r"), "bc");
  // forward-word stops at the start of the next word (zsh, not emacs).
  EXPECT_EQ(t.line("one two three\x01\x1b" "fX\x1b" "bY\r"), "one YXtwo three");
}

TEST(Editor, Killing) {
  Rig t;
  EXPECT_EQ(t.line("one two\x17\r"), "one ");
  EXPECT_EQ(t.line("one two three\x01\x1b" "d\r"), " two three");
  EXPECT_EQ(t.line("hello world\x01\x1b" "f\x0b\x05 \x19\r"), "hello  world");
  EXPECT_EQ(t.line("abc def\x15\r"), "");
  // Kills in a row join up; yank-pop walks the ring.
  EXPECT_EQ(t.line("one two\x17\x17\x19\r"), "one two");
  EXPECT_EQ(t.line("aaa bbb\x17x\x01\x0b\x19\x1by\r"), "bbb");
  EXPECT_EQ(t.line("abc\x08\x7f\r"), "a");
}

// zsh/deltochar (M11): delete-to-char kills through the character read,
// zap-to-char up to it; a numeric argument picks the nth, a negative one
// looks backwards.
TEST(Editor, DeltocharWidgets) {
  Rig t;
  ASSERT_EQ(t.sh.run("zmodload zsh/deltochar; bindkey '^Xd' delete-to-char; bindkey '^Xz' zap-to-char").rc, 0);
  EXPECT_EQ(t.line("one,two,three\x01\x18" "d,\r"), "two,three");
  EXPECT_EQ(t.line("one,two,three\x01\x18" "z,\r"), ",two,three");
  EXPECT_EQ(t.line("one,two,three\x01\x1b" "2\x18" "d,\r"), "three");
  EXPECT_EQ(t.line("one,two,three\x1b-\x18" "d,\r"), "one,two");
  EXPECT_EQ(t.line("one,two,three\x1b-\x18" "z,\r"), "one,two,");
  // No such character: the line stays.
  EXPECT_EQ(t.line("abc\x01\x18" "dq\r"), "abc");
  // Killed text can be yanked back.
  EXPECT_EQ(t.line("ab-cd\x01\x18" "d-\x05\x19\r"), "cdab-");
  EXPECT_EQ(t.sh.run("zmodload -u zsh/deltochar").rc, 0);
  EXPECT_FALSE(t.sh.ctx.zle->is_widget("zap-to-char"));
}

TEST(Editor, TransposeAndCase) {
  Rig t;
  EXPECT_EQ(t.line("ab\x14\r"), "ba");
  EXPECT_EQ(t.line("abc\x02\x14\r"), "acb");
  EXPECT_EQ(t.line("one two\x1bt\r"), "two one");
  EXPECT_EQ(t.line("hello WORLD\x01\x1b" "c\x1b" "l\r"), "Hello world");
  EXPECT_EQ(t.line("hello world\x01\x1bu\r"), "HELLO world");
}

TEST(Editor, UndoAndNumericArguments) {
  Rig t;
  EXPECT_EQ(t.line("abc\x1f\r"), "ab");        // each key typed is a step (zsh 5.9)
  EXPECT_EQ(t.line("abc def\x17\x1f\r"), "abc def");
  EXPECT_EQ(t.line("ab\x18u\r"), "a");         // ^Xu
  EXPECT_EQ(t.line("\x1b" "3x\r"), "xxx");
  EXPECT_EQ(t.line("abcdef\x1b" "3\x08\r"), "abc");
  EXPECT_EQ(t.line("a b c\x1b" "2\x17\r"), "a ");
}

TEST(Editor, MarkAndRegion) {
  Rig t;
  EXPECT_EQ(t.line("abc def\x01\x1b" "f\x00\x05\x1bw\x19\r"s), "abc defdef");
  EXPECT_EQ(t.line("abc\x00\x01\x18\x18X\r"s), "abcX");
  EXPECT_EQ(t.line("it's\x1b'\r"), "'it'\\''s'");
}

TEST(Editor, QuotedInsertAndPaste) {
  Rig t;
  EXPECT_EQ(t.line("a\x16\x01" "b\r"), "a\x01" "b");
  // A bracketed paste goes in as text, newlines and all.
  EXPECT_EQ(t.line("\x1b[200~echo a\rls\x1b[201~\r"), "echo a\nls");
  // Unknown escape sequences don't come out as text.
  EXPECT_EQ(t.line("a\x1b[1;5Cb\r"), "ab");
}

TEST(Editor, EofAndInterrupt) {
  Rig t;
  EXPECT_EQ(t.line("\x04"), s::nullopt);
  EXPECT_EQ(t.line("ab\x01\x04\r"), "b");      // not on an empty line: delete-char
  EXPECT_EQ(t.line("abc\x03"), "");
  EXPECT_TRUE(t.ed->interrupted());
  EXPECT_FALSE(t.ed->eof_ignored());
  // IGNORE_EOF: the read ends all the same and says so; the shell counts
  // the ignored EOFs (zsh's zleread).
  t.sh.opts.set(OPT_IGNOREEOF);
  EXPECT_EQ(t.line("\x04"), s::nullopt);
  EXPECT_TRUE(t.ed->eof_ignored());
  EXPECT_EQ(t.line("x\r"), "x");
  EXPECT_FALSE(t.ed->eof_ignored());
}

// ---- History ------------------------------------------------------------------

TEST(Editor, HistoryNavigation) {
  Rig t;
  t.hist.add("first");
  t.hist.add("second");
  EXPECT_EQ(t.line("\x1b[A\r"), "second");
  EXPECT_EQ(t.line("\x10\x10\r"), "first");
  EXPECT_EQ(t.line("typed\x1b[A\x1b[B\r"), "typed");
  // An edited history line keeps its edit while moving about.
  EXPECT_EQ(t.line("\x10X\x10\x0e\r"), "secondX");
  EXPECT_EQ(t.line("\x1b<\r"), "first");
  EXPECT_EQ(t.line("x\x1b<\x1b>\r"), "x");
}

TEST(Editor, IncrementalSearch) {
  Rig t;
  for (const char* h : {"git status", "ls -l", "git commit"}) t.hist.add(h);
  EXPECT_EQ(t.line("\x12git\r"), "git commit");
  EXPECT_EQ(t.line("\x12git\x12\r"), "git status");
  EXPECT_EQ(t.line("\x12gi\x7f\x7fls\r"), "ls -l");
  EXPECT_EQ(t.line("keep\x12ls\x07\r"), "keep");          // ^G: back where it was
  EXPECT_EQ(t.line("\x12stat\x05 -s\r"), "git status -s");  // another key ends it
  t.type("\x12zzz");
  EXPECT_EQ(t.screen.row(1), "failing bck-i-search: zzz_");
  t.send("\x07\r");
  t.finish();
}

TEST(Editor, HistorySearchAndLastWord) {
  Rig t;
  for (const char* h : {"git status", "echo foo bar", "git commit -m x"}) t.hist.add(h);
  EXPECT_EQ(t.line("git\x1bp\r"), "git commit -m x");
  EXPECT_EQ(t.line("git\x1bp\x1bp\r"), "git status");
  EXPECT_EQ(t.line("ls \x1b.\r"), "ls x");
  EXPECT_EQ(t.line("ls \x1b.\x1b.\r"), "ls bar");
  EXPECT_EQ(t.line("ls \x1b" "2\x1b.\r"), "ls -m");
  EXPECT_EQ(t.line("cp a \x1b\x1f\r"), "cp a a ");   // zsh copies up to the cursor
}

TEST(Editor, BufferStack) {
  Rig t;
  EXPECT_EQ(t.line("first\x1bq\r"), "");
  EXPECT_EQ(t.line("\r"), "first");            // push-line: back at the next prompt
  EXPECT_EQ(t.line("again\x1b" "a"), "again");   // accept-and-hold
  EXPECT_EQ(t.line("\r"), "again");
  EXPECT_EQ(t.line("x\x1bqy\x1bg\r"), "yx");    // get-line
}

TEST(Editor, ExpandHistoryWidget) {
  Rig t;
  t.hist.add("echo hello");
  EXPECT_EQ(t.line("x !!\x1b!\r"), "x echo hello");
}

// ---- The display ---------------------------------------------------------------

TEST(Display, PromptAndCursor) {
  Rig t;
  t.type("abc\x02");
  EXPECT_EQ(t.screen.row(0), "> abc");
  EXPECT_EQ(t.screen.cursor(), s::make_pair(0, 4));
  t.send("\r");
  EXPECT_EQ(t.finish(), "abc");
}

TEST(Display, B25Utf8AndWideCharacters) {
  Rig t;
  EXPECT_EQ(t.line("aé€😀\x02\x7f\r"), "aé😀");
  EXPECT_EQ(t.line("e\xcc\x81x\x02\x02Y\r"), "Ye\xcc\x81x");   // e + combining acute is one
  t.type("日本語\x02");
  EXPECT_EQ(t.screen.row(0), "> 日本語");
  EXPECT_EQ(t.screen.cursor(), s::make_pair(0, 6));
  t.send("\r");
  t.finish();
}

TEST(Display, B26LongLinesWrap) {
  Rig t(20);
  str text(30, 'x');
  t.type(text);
  EXPECT_EQ(t.screen.row(0), "> " + str(18, 'x'));
  EXPECT_EQ(t.screen.row(1), str(12, 'x'));
  EXPECT_EQ(t.screen.cursor(), s::make_pair(1, 12));
  t.send("\x01");
  t.settle();
  EXPECT_EQ(t.screen.cursor(), s::make_pair(0, 2));
  // Deleting back to one line leaves no stale second row.
  t.send("\x05" + str(15, '\x7f'));
  t.settle();
  EXPECT_EQ(t.screen.row(0), "> " + str(15, 'x'));
  EXPECT_EQ(t.screen.row(1), "");
  t.send("\r");
  EXPECT_EQ(t.finish(), str(15, 'x'));
}

TEST(Display, ExactlyFullRowMovesTheCursorDown) {
  Rig t(10);
  t.type("12345678");   // "> " + 8 fills the row
  EXPECT_EQ(t.screen.row(0), "> 12345678");
  EXPECT_EQ(t.screen.cursor(), s::make_pair(1, 0));
  t.send("\r");
  t.finish();
}

TEST(Display, MultiLinePromptAndBuffer) {
  Rig t;
  t.sh.params.set_scalar("PS1", "top line\n%% ");
  t.type("one\x16\x0atwo");   // a literal newline in the buffer
  EXPECT_EQ(t.screen.row(0), "top line");
  EXPECT_EQ(t.screen.row(1), "% one");
  EXPECT_EQ(t.screen.row(2), "two");
  t.send("\x10");   // up-line: on the buffer's first line
  t.settle();
  EXPECT_EQ(t.screen.cursor(), s::make_pair(1, 5));
  t.send("\r");
  EXPECT_EQ(t.finish(), "one\ntwo");
}

TEST(Display, RightPrompt) {
  Rig t(40);
  t.sh.params.set_scalar("RPROMPT", "[%B<R>%b]");
  t.type("ls");
  str row = t.screen.row(0);
  // ZLE_RPROMPT_INDENT: one column is left free at the right.
  EXPECT_EQ(row, "> ls" + str(30, ' ') + "[<R>]");
  EXPECT_EQ(t.screen.cursor(), s::make_pair(0, 4));
  // No room: it goes.
  t.send(str(34, 'x'));
  t.settle();
  EXPECT_EQ(t.screen.row(0).find("[<R>]"), str::npos);
  t.send("\r");
  t.finish();
}

TEST(Display, PromptSpMarksAnUnfinishedLine) {
  Rig t(20);
  t.type("x");
  // The mark, then spaces to the margin and back.
  EXPECT_NE(t.raw.find("%" "\x1b[27m"), str::npos) << t.raw;
  EXPECT_EQ(t.screen.row(0), "> x");
  t.send("\r");
  t.finish();
}

// ---- Keymaps, bindkey, zle -----------------------------------------------------------

TEST(Bindkey, ListingMatchesZsh) {
  Shell sh;
  EXPECT_EQ(sh.run("bindkey -M emacs '^A'").out, "\"^A\" beginning-of-line\n");
  EXPECT_EQ(sh.run("bindkey -M emacs | head -4").out,
            "\"^@\" set-mark-command\n\"^A\" beginning-of-line\n\"^B\" backward-char\n"
            "\"^D\" delete-char-or-list\n");
  EXPECT_EQ(sh.run("bindkey -M viins | head -2").out,
            "\"^A\"-\"^C\" self-insert\n\"^D\" list-choices\n");
  EXPECT_EQ(sh.run("bindkey -M emacs | grep -e ' self-insert$' -e '^\"\\^\\[\\[C'").out,
            "\"^[[C\" forward-char\n\" \"-\"~\" self-insert\n\"\\M-^@\"-\"\\M-^?\" self-insert\n");
  EXPECT_EQ(sh.run("bindkey -M vicmd | grep -e '^\"\\\\\\$' -e '^\"\\\\^'").out,
            "\"\\$\" vi-end-of-line\n\"\\^\" vi-first-non-blank\n");
  EXPECT_EQ(sh.run("bindkey -l").out,
            ".safe\ncommand\nemacs\nisearch\nmain\nvicmd\nviins\nviopp\nvisual\n");
  EXPECT_EQ(sh.run("bindkey -M emacs -L '^A'").out, "bindkey -M emacs \"^A\" beginning-of-line\n");
}

TEST(Bindkey, BindUnbindAndMacros) {
  Shell sh;
  sh.run("bindkey -e");
  EXPECT_EQ(sh.run("bindkey -s '^Xa' hello; bindkey '^Xa'").out, "\"^Xa\" \"hello\"\n");
  EXPECT_EQ(sh.run("bindkey -L | grep -- 'bindkey -s'").out, "bindkey -s \"^Xa\" \"hello\"\n");
  EXPECT_EQ(sh.run("bindkey '\\eq' kill-line; bindkey '^[q'").out, "\"^[q\" kill-line\n");
  EXPECT_EQ(sh.run("bindkey -r '^A'; bindkey '^A'").out, "\"^A\" undefined-key\n");
  EXPECT_EQ(sh.run("bindkey -R 'a-c' beep; bindkey | grep beep").out, "\"a\"-\"c\" beep\n");
  EXPECT_EQ(sh.run("bindkey -v; bindkey -lL main").out, "bindkey -A viins main\n");
  EXPECT_EQ(sh.run("bindkey -N mine emacs; bindkey -M mine '^E'").out, "\"^E\" end-of-line\n");
  EXPECT_EQ(sh.run("bindkey -M nosuch").err, "jfsh:bindkey:1: no such keymap `nosuch'\n");
  sh.run("bindkey -d");
  EXPECT_EQ(sh.run("bindkey -M emacs '^A'").out, "\"^A\" beginning-of-line\n");
}

TEST(Bindkey, EveryDefaultBindingNamesAWidget) {
  Zle zle;
  for (const auto& [name, km] : zle.keymaps)
    for (const auto& [seq, b] : km->bindings)
      if (not b.is_macro) EXPECT_TRUE(zle.is_widget(b.widget)) << name << " " << format_key(seq) << " " << b.widget;
}

TEST(Bindkey, KeyNotation) {
  EXPECT_EQ(parse_key_notation("^A\\e\\M-x\\C-b^?\\n\\033\\x41"), "\x01\x1b\xf8\x02\x7f\n\x1b" "A");
  // zsh's printbind: bindztrdup in dquotedztrdup's quotes.
  EXPECT_EQ(format_key("\x01\x1b[A\x7f \"$\\"), "\"^A^[[A^? \\\"\\$\\\\\\\\\"");
}

TEST(Bindkey, MacrosAndCustomBindingsDriveTheEditor) {
  Rig t;
  t.sh.run("bindkey -s '^Xh' 'hello '; bindkey '^Xk' kill-buffer");
  EXPECT_EQ(t.line("\x18hworld\r"), "hello world");
  EXPECT_EQ(t.line("junk\x18k" "ok\r"), "ok");
}

TEST(Zle, UserWidgets) {
  Rig t;
  t.sh.run("wrap() { BUFFER=\"[$BUFFER]\"; CURSOR=1 }; zle -N wrap; bindkey '^Xw' wrap");
  EXPECT_EQ(t.line("abc\x18wX\r"), "[Xabc]");
  t.sh.run("lr() { LBUFFER+=L; RBUFFER=R$RBUFFER }; zle -N lr; bindkey '^Xl' lr");
  EXPECT_EQ(t.line("ab\x02\x18l\r"), "aLRb");
  // A widget can run other widgets; their changes show at once.
  t.sh.run("eol() { zle end-of-line; LBUFFER+=\"<$WIDGET:$KEYS>\" }; zle -N eol; bindkey '^Xe' eol");
  EXPECT_EQ(t.line("ab\x01\x18" "e\r"), "ab<eol:\x18" "e>");
  // zle -N can rebind a builtin name; .name is still the builtin.
  t.sh.run("self-insert() { LBUFFER+=\"${KEYS}${KEYS}\" }; zle -N self-insert");
  EXPECT_EQ(t.line("ab\r"), "aabb");
  t.sh.run("zle -D self-insert");
  EXPECT_EQ(t.line("ab\r"), "ab");
  t.sh.run("num() { BUFFER=${NUMERIC:-none} }; zle -N num; bindkey '^Xn' num");
  EXPECT_EQ(t.line("\x1b" "5\x18n\r"), "5");
}

TEST(Zle, Builtin) {
  Shell sh;
  EXPECT_EQ(sh.run("zle -N foo; zle -N bar baz; zle -l").out, "bar (baz)\nfoo\n");
  EXPECT_EQ(sh.run("zle -lL").out, "zle -N bar baz\nzle -N foo\n");
  // An alias of a builtin widget is a builtin one: only -a lists it.
  EXPECT_EQ(sh.run("zle -A beginning-of-line bol; zle -l bol || zle -la bol && echo yes").out,
            "yes\n");
  EXPECT_EQ(sh.run("zle -D foo bar bol; zle -l").out, "");
  EXPECT_EQ(sh.run("zle -l -a | grep -c '^vi-'").out.empty(), false);
  auto r = sh.run("zle beginning-of-line");
  EXPECT_EQ(r.err, "jfsh:zle:1: widgets can only be called when ZLE is active\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("vared nosuch").err, "jfsh:vared:1: no such variable: nosuch\n");
}

// ---- vi mode -----------------------------------------------------------------------

struct ViRig : Rig {
  ViRig() {
    sh.ctx.zle->select_main(true);
    // Esc alone needn't wait long for the rest of an escape sequence.
    sh.params.set_scalar("KEYTIMEOUT", "1");
  }
};

TEST(ViMode, MotionsAndOperators) {
  ViRig t;
  EXPECT_EQ(t.line("one two three\x1b" "0dw\r"), "two three");
  EXPECT_EQ(t.line("one two\x1b" "0cwONE\x1b\r"), "ONE two");
  EXPECT_EQ(t.line("one two\x1b" "dd\r"), "");
  EXPECT_EQ(t.line("abc\x1b" "0xp\r"), "bac");
  EXPECT_EQ(t.line("a.b.c\x1b" "0f.;x\r"), "a.bc");
  EXPECT_EQ(t.line("a.b.c\x1b" "0dt.\r"), ".b.c");
  EXPECT_EQ(t.line("abc\x1b" "0IX\x1b" "AY\x1b\r"), "XabcY");
  EXPECT_EQ(t.line("one two three\x1b" "0wD\r"), "one ");
  EXPECT_EQ(t.line("one two three\x1b" "0wC2\x1b\r"), "one 2");
  EXPECT_EQ(t.line("a b c d\x1b" "02dw\r"), "c d");
  EXPECT_EQ(t.line("a b c d\x1b" "0d2w\r"), "c d");
  EXPECT_EQ(t.line("hello\x1b" "0d$\r"), "");
  EXPECT_EQ(t.line("abc def\x1b" "bd0\r"), "def");
  EXPECT_EQ(t.line("foo.bar baz\x1b" "0dW\r"), "baz");
  EXPECT_EQ(t.line("abcd\x1b" "hhrx\r"), "axcd");
  EXPECT_EQ(t.line("abc\x1b" "0~~\r"), "ABc");
  EXPECT_EQ(t.line("abc def\x1b" "0gUiw\r"), "ABC def");
}

TEST(ViMode, TextObjectsAndVisual) {
  ViRig t;
  EXPECT_EQ(t.line("foo bar\x1b" "0ciwX\x1b\r"), "X bar");
  EXPECT_EQ(t.line("foo bar baz\x1b" "0wdaw\r"), "foo baz");
  EXPECT_EQ(t.line("echo \"abc\" x\x1b" "0f\"di\"\r"), "echo \"\" x");
  EXPECT_EQ(t.line("f(a, (b)) z\x1b" "0fada(\r"), "f z");
  EXPECT_EQ(t.line("f(a, (b)) z\x1b" "0f,ci(Q\x1b\r"), "f(Q) z");
  EXPECT_EQ(t.line("hello world\x1b" "0vlld\r"), "lo world");
  EXPECT_EQ(t.line("hello world\x1b" "0viwU\r"), "HELLO world");
  EXPECT_EQ(t.line("hello world\x1b" "0wvey0P\r"), "worldhello world");
}

TEST(ViMode, UndoRepeatRegisters) {
  ViRig t;
  EXPECT_EQ(t.line("abc\x1b" "0xu\r"), "abc");
  EXPECT_EQ(t.line("abc\x1b" "0xu\x12\r"), "bc");
  EXPECT_EQ(t.line("a b c\x1b" "0x.\r"), "b c");
  EXPECT_EQ(t.line("one two three\x1b" "0dw.\r"), "three");
  EXPECT_EQ(t.line("x y\x1b" "0ciwab\x1b" "w.\r"), "ab ab");
  // `.` repeats the latest change, an append here.
  EXPECT_EQ(t.line("x\x1b" "A y\x1b" "0.\r"), "x y y");
  EXPECT_EQ(t.line("one two\x1b" "0\"ayw$\"ap\r"), "one twoone ");
  EXPECT_EQ(t.line("abc\x1b" "0yl$p\r"), "abca");
  // The whole insert is one undo step.
  EXPECT_EQ(t.line("abc\x1b" "adef\x1bu\r"), "abc");
}

TEST(ViMode, HistoryAndModes) {
  ViRig t;
  t.hist.add("older");
  t.hist.add("newer");
  EXPECT_EQ(t.line("\x1bk\r"), "newer");
  EXPECT_EQ(t.line("\x1bkk\r"), "older");
  EXPECT_EQ(t.line("\x1b/old\r\r"), "older");
  EXPECT_EQ(t.line("x\x1b" "ccnew\r"), "new");
  // Esc steps back onto the last character.
  EXPECT_EQ(t.line("ab\x1bX\r"), "b");
  t.type("abc\x1b");
  EXPECT_EQ(t.screen.cursor(), s::make_pair(0, 4));
  t.send("\r");
  t.finish();
}

// ---- Completion ------------------------------------------------------------------------

// Wide: the scratch directory's path is long.
struct CompRig : Rig {
  TempDir dir;
  str d;
  CompRig() : Rig(240) {
    d = dir.path.string();
    auto rw = s::filesystem::perms::owner_read | s::filesystem::perms::owner_write;
    dir.file("alpha.txt", "", rw);
    dir.file("alpine.c", "", rw);
    dir.file("beta", "", rw | s::filesystem::perms::owner_exec);
    dir.file("my file", "", rw);
    dir.file(".hidden", "", rw);
    s::filesystem::create_directory(dir.path / "alps");
  }
};

TEST(Completion, B28CompletesTheWordAtTheCursor) {
  CompRig t;
  EXPECT_EQ(t.line("cat " + t.d + "/be\t\r"), "cat " + t.d + "/beta");
  EXPECT_EQ(t.line("cat " + t.d + "/my\t\r"), "cat " + t.d + "/my\\ file");
  EXPECT_EQ(t.line("cat '" + t.d + "/my\t\r"), "cat '" + t.d + "/my file'");
  EXPECT_EQ(t.line("cd " + t.d + "/al\t\r"), "cd " + t.d + "/alps");
  EXPECT_EQ(t.line("cat " + t.d + "/.h\t\r"), "cat " + t.d + "/.hidden");
  // In the middle of the line: the word under the cursor.
  EXPECT_EQ(t.line("cat " + t.d + "/be | wc\x02\x02\x02\x02\x02\t\r"),
            "cat " + t.d + "/beta | wc");
}

TEST(Completion, AmbiguousListsThenMenus) {
  CompRig t;
  t.type("cat " + t.d + "/al\t");
  EXPECT_EQ(t.screen.row(0), "> cat " + t.d + "/alp");
  t.send("\t");   // nothing more to add: the list
  t.settle();
  EXPECT_EQ(t.screen.row(1), "alpha.txt  alpine.c   alps/");
  t.send("\t");   // and then the menu
  t.settle();
  EXPECT_EQ(t.screen.row(0), "> cat " + t.d + "/alpha.txt");
  t.send("\t");
  t.settle();
  EXPECT_EQ(t.screen.row(0), "> cat " + t.d + "/alpine.c");
  t.send("\x1b[Z");   // shift-tab: back
  t.settle();
  EXPECT_EQ(t.screen.row(0), "> cat " + t.d + "/alpha.txt");
  t.send("\r");
  EXPECT_EQ(t.finish(), "cat " + t.d + "/alpha.txt");
}

TEST(Completion, CommandsParametersUsers) {
  CompRig t;
  t.sh.run("jfsh_cmd_one() {}; alias jfsh_alias_x=ls");
  EXPECT_EQ(t.line("jfsh_cmd_o\t\r"), "jfsh_cmd_one");
  EXPECT_EQ(t.line("jfsh_alias_\t\r"), "jfsh_alias_x");
  EXPECT_EQ(t.line("ls; jfsh_cmd\t\r"), "ls; jfsh_cmd_one");
  EXPECT_EQ(t.line("x=1 jfsh_cmd\t\r"), "x=1 jfsh_cmd_one");
  EXPECT_EQ(t.line(t.d + "/be\t\r"), t.d + "/beta");   // ./script style: executables
  t.sh.params.set_scalar("JFSH_TEST_VAR", "1");
  EXPECT_EQ(t.line("echo $JFSH_TEST_V\t\r"), "echo $JFSH_TEST_VAR");
  EXPECT_EQ(t.line("echo ${JFSH_TEST_V\t\r"), "echo ${JFSH_TEST_VAR}");
  EXPECT_EQ(t.line("echo '$JFSH_TEST_V\t\r"), "echo '$JFSH_TEST_V");
  EXPECT_EQ(t.line("cat < " + t.d + "/be\t\r"), "cat < " + t.d + "/beta");
}

TEST(Completion, CompdefFunctions) {
  CompRig t;
  t.sh.run("_mycmd() { compadd foo bar baz }; compdef _mycmd mycmd");
  EXPECT_EQ(t.line("mycmd f\t\r"), "mycmd foo");
  EXPECT_EQ(t.line("mycmd b\t\r"), "mycmd ba");
  t.sh.run("_wc() { compadd -S = -- \"w$CURRENT\" \"${words[2]}x\" }; compdef _wc wcmd");
  EXPECT_EQ(t.line("wcmd a w\t\r"), "wcmd a w3=");
  t.sh.run("_onlydirs() { _directories }; compdef _onlydirs od");
  EXPECT_EQ(t.line("od " + t.d + "/al\t\r"), "od " + t.d + "/alps");
  t.sh.run("_c() { _files -g '*.c' }; compdef _c cc1");
  EXPECT_EQ(t.line("cc1 " + t.d + "/alpi\t\r"), "cc1 " + t.d + "/alpine.c");
  EXPECT_EQ(t.sh.run("compdef").out, "cc1 _c\nmycmd _mycmd\nod _onlydirs\nwcmd _wc\n");
  EXPECT_EQ(t.sh.run("compadd x").err,
            "jfsh:compadd:1: can only be called from completion function\n");
}

TEST(CompletionEngine, Context) {
  Shell sh;
  CompletionEngine& e = *sh.ctx.zle->completion;
  auto c = e.build_context("ls -l 'my fi", 12);
  EXPECT_EQ(c.command, "ls");
  EXPECT_EQ(c.prefix, "my fi");
  EXPECT_EQ(c.quote, '\'');
  EXPECT_EQ(c.current_arg, 2);
  EXPECT_FALSE(c.command_position);
  c = e.build_context("echo a | gr", 11);
  EXPECT_TRUE(c.command_position);
  c = e.build_context("sort > ou", 9);
  EXPECT_TRUE(c.redirection);
  c = e.build_context("if tr", 5);
  EXPECT_TRUE(c.command_position);
  c = e.build_context("echo $(ca", 9);
  EXPECT_TRUE(c.command_position);
  c = e.build_context("echo ab\\ cd ef", 9);
  EXPECT_EQ(c.prefix, "ab ");
  EXPECT_EQ(c.suffix, "cd");
  EXPECT_EQ(CompletionEngine::quote_word("a b$c*", 0), "a\\ b\\$c\\*");
  EXPECT_EQ(CompletionEngine::quote_word("it's", '\''), "it'\\''s");
  EXPECT_EQ(CompletionEngine::quote_word("~x#", 0), "\\~x\\#");
}

TEST(CompletionEngine, B52CommandsAreExecutableAndUnique) {
  Shell sh;
  TempDir a, b;
  auto rwx = s::filesystem::perms::owner_all;
  auto rw  = s::filesystem::perms::owner_read | s::filesystem::perms::owner_write;
  a.file("jfsh_tool", "", rwx);
  b.file("jfsh_tool", "", rwx);
  a.file("jfsh_tool_noexec", "", rw);
  sh.params.set_scalar("PATH", a.path.string() + ":" + b.path.string());
  auto r = sh.ctx.zle->completion->complete("jfsh_to", 7);
  ASSERT_EQ(r.matches.size(), 1u);
  EXPECT_EQ(r.matches[0].word, "jfsh_tool");
}

// ---- M9 review: the widgets as zsh 5.9's ------------------------------------
//
// Expected values from zsh -f -i in a pty (scratchpad m9/p_tv.py).

TEST(EditorM9Review, NegativeCountsRunTheOtherWay) {
  Rig t;
  EXPECT_EQ(t.line("abc\x01\x1b-\x02X\r"), "aXbc");
  EXPECT_EQ(t.line("echo foo bar\x1b-\x1b" "d\r"), "echo foo ");
  EXPECT_EQ(t.line("echo foo bar\x02\x02\x02\x1b-\x0b\r"), "bar");
  // self-insert with a negative count inserts after the cursor.
  EXPECT_EQ(t.line("ab\x01\x1b-xY\r"), "Yxab");
  EXPECT_EQ(t.line("a\x1bxuniversal-argument\r3x\r"), "axxx");
  EXPECT_EQ(t.line("a\x1bxuniversal-argument\rx\r"), "axxxx");
}

TEST(EditorM9Review, UndoIsPerWidget) {
  Rig t;
  EXPECT_EQ(t.line("abc\x1f\r"), "ab");
  EXPECT_EQ(t.line("echo abc\x01\x1b" "d\x05 x\x1f\x1f\r"), " abc");
  // Each step is what changed, so a long line typed costs little.
  str many(300, 'x');
  EXPECT_EQ(t.line(many + "\x1f\x1f\r"), str(298, 'x'));
}

TEST(EditorM9Review, TransposeCopyAndDelete) {
  Rig t;
  EXPECT_EQ(t.line("abc\x01\x14\r"), "bac");
  EXPECT_EQ(t.line("a b c\x1b" "2\x1b\x1f\r"), "a b cb ");
  EXPECT_EQ(t.line("cp a \x1b\x1f\r"), "cp a a ");
  // delete-word doesn't go to the kill ring.
  EXPECT_EQ(t.line("echo foo bar\x01\x1bxdelete-word\r\x19\r"), " foo bar");
  EXPECT_EQ(t.line("abc\x1bxgosmacs-transpose-chars\r\r"), "acb");
}

TEST(EditorM9Review, KillRingAsZsh) {
  Rig t;
  EXPECT_EQ(t.line("one two three\x01\x1b" "d\x06\x1b" "d\x06\x1b" "d\x05\x19\x1by\x1by\r"),
            "  one");
}

TEST(EditorM9Review, MessagesAndNamedCommands) {
  Rig t;
  t.type("echo foo\x01\x06\x18=");
  EXPECT_EQ(t.screen.row(1), "Char: c (0143, 99, 0x63)  point 2 of 9(12%)  column 1");
  t.send("\x03");
  t.finish();
  t.type("echo foo\x18=");
  EXPECT_EQ(t.screen.row(1), "EOF  point 9 of 9(100%)  column 8");
  t.send("\x03");
  t.finish();
  // execute-named-cmd completes the name.
  EXPECT_EQ(t.line("abc\x1bxbackward-ch\t\rX\r"), "abXc");
  t.sh.run("k() { zle -M \"$KEYMAP\" }; zle -N k; bindkey '^Xk' k");
  t.type("\x18k");
  EXPECT_EQ(t.screen.row(1), "main");
  t.send("\x03");
  t.finish();
}

TEST(EditorM9Review, TabsShowAsBlanks) {
  Rig t;
  t.type("echo \x16\tx");
  EXPECT_EQ(t.screen.row(0), "> echo  x");
  t.send("\x03");
  t.finish();
}

TEST(EditorM9Review, ViInsertStopsWhereTheInsertBegan) {
  ViRig t;
  EXPECT_EQ(t.line("echo foo bar\x1b" "a\x17\r"), "echo foo bar");
  EXPECT_EQ(t.line("echo foo bar\x1b" "A baz\x15\r"), "echo foo bar");
}

TEST(EditorM9Review, ViRegistersLinesAndIndent) {
  ViRig t;
  // "1 is the last deletion, "2 the one before, "0 the last yank.
  EXPECT_EQ(t.line("one two three\x1b" "0dwdw\"2p\r"), "tone hree");
  EXPECT_EQ(t.line("one two three\x1b" "0dwdw\"1p\r"), "ttwo hree");
  EXPECT_EQ(t.line("one two three\x1b" "0ywdw\"0P\r"), "one two three");
  EXPECT_EQ(t.line("echo a\x16\necho b\x1bkVd\r"), "echo b");
  // Indenting needs lines: within a line it does nothing.
  EXPECT_EQ(t.line("echo a b\x1b" "0w>w\r"), "echo a b");
  EXPECT_EQ(t.line("echo a\x16\necho b\x1bk>j\r"), "\techo a\n\techo b");
  EXPECT_EQ(t.line("echo a b\x1b" "03$x\r"), "cho a b");
}

TEST(EditorM9Review, BindkeyAsBinBindkey) {
  Shell sh;
  // printbind: bindztrdup inside dquotedztrdup's quotes.
  EXPECT_EQ(sh.run("bindkey '\\\\' backward-char; bindkey -L '\\\\'; bindkey '^\\\\'").out,
            "bindkey \"\\\\\\\\\" backward-char\n\"^\\\\\\\\\" undefined-key\n");
  Shell fresh;
  EXPECT_EQ(fresh.run("bindkey -M viins | grep '\"~\"'").out, "\"^\\\\\\\\\"-\"~\" self-insert\n");
  EXPECT_EQ(fresh.run("bindkey -LM vicmd | grep -e ' \"a\" ' -e '\"gUU\"'").out,
            "bindkey -a \"a\" vi-add-next\nbindkey -s -a \"gUU\" \"gUgU\"\n");
  EXPECT_EQ(fresh.run("bindkey -LM emacs | grep -e '^bindkey -R'").out,
            "bindkey -R -M emacs \" \"-\"~\" self-insert\n"
            "bindkey -R -M emacs \"\\M-^@\"-\"\\M-^?\" self-insert\n");
  EXPECT_EQ(sh.run("bindkey -lL | head -2").out, "bindkey -N command\nbindkey -N emacs\n");
  EXPECT_EQ(sh.run("bindkey -M .safe '^A'").out, "\"^A\" .self-insert\n");
  EXPECT_EQ(sh.run("bindkey -M .safe x y").err, "jfsh:bindkey: keymap `.safe' is protected\n");
  EXPECT_EQ(sh.run("bindkey -e -v").err, "jfsh:bindkey: incompatible keymap selection options\n");
  EXPECT_EQ(sh.run("bindkey -rR 'a-c'; bindkey a").out, "\"a\" undefined-key\n");
  EXPECT_EQ(sh.run("bindkey a b c").err, "jfsh:bindkey: even number of arguments required\n");
  EXPECT_EQ(sh.run("bindkey -M command").out,
            "\"^G\" send-break\n\"^J\" accept-line\n\"^M\" accept-line\n");
}

TEST(EditorM9Review, ZleAsBinZle) {
  Shell sh;
  EXPECT_EQ(sh.run("zle -A forward-char fc2; zle -l fc2").rc, 1);   // a builtin one
  EXPECT_EQ(sh.run("zle -D forward-char; zle -la | grep -c '^forward-char$'").out, "0\n");
  EXPECT_EQ(sh.run("zle -la .forward-char").rc, 0);
  auto r = sh.run("zle -M hi");
  EXPECT_EQ(r.err, "jfsh:zle:1: can only be called from widget function\n");
  EXPECT_EQ(r.rc, 1);
  EXPECT_EQ(sh.run("zle -N").err, "jfsh:zle:1: not enough arguments for -N\n");
  EXPECT_EQ(sh.run("zle -R").rc, 1);
  EXPECT_EQ(sh.run("zle").rc, 1);
  EXPECT_EQ(sh.run("zle -N .f g; zle -l").out, ".f (g)\n");
}

// ---- M9 review, round 1 ------------------------------------------------------
//
// Expected values from zsh -f -i in a pty (scratchpad m9rv1/p/r*.py and
// m9rv1/p2_*.py).

// zleread's viinsert_init: with main as viins, what is typed before the
// first Esc is one undo step, at every prompt.
TEST(EditorM9Review, ViUndoAtAFreshPrompt) {
  ViRig t;
  EXPECT_EQ(t.line("abc\x1bu\r"), "");
  EXPECT_EQ(t.line("abc\x1buAqq\x1bu\r"), "");
  EXPECT_EQ(t.line("日本é\x1bu\r"), "");
  EXPECT_EQ(t.line("echo \"a\x16\nb\"\x1bu\r"), "");
}

// Undo knows the history line each change was made in (zsh's ch->hist):
// moving between lines is no change, and text a read starts with is one.
TEST(EditorM9Review, UndoFollowsHistoryLines) {
  Rig t;
  t.hist.add("echo one");
  EXPECT_EQ(t.line("\x10Z\x0e\x10\x1f\r"), "echo one");
  EXPECT_EQ(t.line("abc\x10\x1f\x1f\r"), "ab");
  t.pending = s::async(s::launch::async, [&t] { return t.ed->edit("abc", "", ""); });
  t.send("\x1f\x1f\x1fZ\r");
  EXPECT_EQ(t.finish(), "Z");
}

// zsh's upline/downline: counts, and the column a run of moves keeps to.
TEST(EditorM9Review, LineMovesTakeCountsAndKeepTheColumn) {
  Rig t;
  EXPECT_EQ(t.line("echo \"a\x16\nb\x16\nc\"\x1b<\x1b" "2\x0eX\r"), "echo \"a\nb\nXc\"");
  EXPECT_EQ(t.line("echo \"ab\x16\ncdef\x16\ng\x16\nhijk\"\x1b<\x06\x06\x06\x0e\x0e\x0eX\r"),
            "echo \"ab\ncdef\ng\nhijXk\"");
  t.hist.add("echo one");
  t.hist.add("echo two");
  EXPECT_EQ(t.line("echo \"a\x16\nb\"\x1b" "3\x10X\r"), "echo oneX");
}

// copy-prev-shell-word takes the word bufferwords finds at the cursor.
TEST(EditorM9Review, CopyPrevShellWordAsBufferwords) {
  Rig t;
  t.sh.run("bindkey '^T' copy-prev-shell-word");
  EXPECT_EQ(t.line("echo \"a b\" \x14\r"), "echo \"a b\" \"a b\"");
  EXPECT_EQ(t.line("echo a\x01\x14\r"), "echoecho a");
  EXPECT_EQ(t.line("echo abc def\x01\x1b" "f\x1b" "f\x1b" "b\x14\r"), "echo echoabc def");
  EXPECT_EQ(t.line("echo a b c\x1b" "3\x14\r"), "echo a b cecho");
  EXPECT_EQ(t.line("echo a; ls \x14\r"), "echo a; ls ls");
}

// The other widgets the review found wrong.
TEST(EditorM9Review, WidgetsAsZshHasThem) {
  Rig t;
  t.sh.run("bindkey '^T' argument-base");
  EXPECT_EQ(t.line("\x1b" "1\x1b" "6\x14\x1b" "1\x1b" "0x\r"), str(16, 'x'));
  t.sh.run("bindkey '^T' vi-caps-lock-panic");
  t.type("ab\x14");
  EXPECT_EQ(t.screen.row(1), "press a lowercase key to continue");
  t.send("QÉa");
  t.send("c\r");
  EXPECT_EQ(t.finish(), "abc");
  t.sh.run("bindkey '^T' describe-key-briefly");
  t.type("\x14\x01");
  EXPECT_EQ(t.screen.row(1), "\"^A\" is beginning-of-line");
  t.send("\x03");
  t.finish();
  // A character that inserts itself is read whole (getrestchar) and
  // nothing goes into the line.
  t.type("\x14日");
  EXPECT_EQ(t.screen.row(1), "\"\\M-f\\M-^W\\M-%\" is self-insert");
  t.send("\r");
  EXPECT_EQ(t.finish(), "");
  t.type("\x14é");
  EXPECT_EQ(t.screen.row(1), "\"\\M-C\\M-)\" is self-insert");
  t.send("\r");
  EXPECT_EQ(t.finish(), "");
  t.sh.run("bindkey '^T' where-is");
  t.type("\x14" "forward-char\r");
  EXPECT_EQ(t.screen.row(1), "forward-char is on \"^F\" \"^[OC\" \"^[[C\"");
  t.send("\x03");
  t.finish();
  // accept-and-infer-next-history: the entry after the one like the line.
  t.hist.add("echo one");
  t.hist.add("echo two");
  t.sh.run("bindkey '^T' accept-and-infer-next-history");
  EXPECT_EQ(t.line("\x10\x10\x14"), "echo one");
  EXPECT_EQ(t.line("\r"), "echo two");
  // Tab with only blanks before it on its line inserts itself (usetab).
  EXPECT_EQ(t.line("\tx\r"), "\tx");
  EXPECT_EQ(t.line("echo \"a\x16\n\tb\"\r"), "echo \"a\n\tb\"");
}

// The cut buffer, kill ring and vi registers are the shell's, not one
// editor's (vared shares them); $killring shows the ring, newest first.
TEST(EditorM9Review, KillRingIsGlobal) {
  Rig t;
  EXPECT_EQ(t.line("abc def\x17\r"), "abc ");
  t.ed = s::make_unique<Editor>(t.sh.opts, t.hist, t.prompt, *t.sh.ctx.zle);
  t.ed->set_io(t.slave, t.slave);
  EXPECT_EQ(t.line("\x19\r"), "def");
  t.sh.run("w(){ BUFFER=\"${(j:,:)killring}|$CUTBUFFER|${#killring}\" }; zle -N w; "
           "bindkey '^T' w");
  EXPECT_EQ(t.line("echo a1 a2\x17\x02\x17\x14\r"), "a2,def,,,,,,|a1|8");
  t.sh.run("w(){ killring=(k1 k2); CUTBUFFER=c0 }; zle -N w");
  EXPECT_EQ(t.line("\x14\x19\x1by\x1by\r"), "k2");
  // unset killring empties the ring and unsets the name (stdunsetfn).
  t.sh.run("w(){ unset killring; BUFFER=\"[${(t)killring}] ${#killring}\" }; zle -N w");
  EXPECT_EQ(t.line("\x14\r"), "[] 0");
}

// $WIDGET is the key's widget (zsh's bindk); `zle name` changes it only
// for a builtin widget or with -w, and -f nolast keeps $LASTWIDGET.
// $LASTWIDGET goes on from the last line.
TEST(EditorM9Review, WidgetAndLastWidget) {
  Rig t;
  t.sh.run("inr(){ X=$WIDGET }; out(){ zle inr; BUFFER=\"[$WIDGET|$X]\" }; "
           "zle -N inr; zle -N out; bindkey '^T' out");
  EXPECT_EQ(t.line("\x14\r"), "[out|out]");
  t.sh.run("out(){ zle inr -w; BUFFER=\"[$WIDGET|$X]\" }");
  EXPECT_EQ(t.line("\x14\r"), "[out|inr]");
  t.sh.run("out(){ zle inr -f nolast; BUFFER=\"[$WIDGET|$LASTWIDGET]\" }");
  EXPECT_EQ(t.line("ab\x14\r"), "[out|self-insert]");
  t.sh.run("out(){ BUFFER=\"[$LASTWIDGET]\" }");
  EXPECT_EQ(t.line("\x14\r"), "[accept-line]");
  // A key that ends an isearch runs after it (zsh pushes it back).
  t.hist.add("echo abc");
  t.sh.run("out(){ BUFFER=\"[$WIDGET|$LASTWIDGET]\" }");
  EXPECT_EQ(t.line("\x12" "abc\x14\r"), "[out|history-incremental-search-backward]");
}

// The key that ends an isearch is read again after it (ungetkeycmd), so
// its widget runs from the main loop: $LASTWIDGET is the search's caller
// and then the key's widget; the search's keys are read in the main
// keymap with the isearch keymap over it.
TEST(EditorM9Review, IsearchEndsByPushingItsKeyBack) {
  Rig t;
  t.hist.add("echo abc");
  t.sh.run("out(){ BUFFER=\"[$WIDGET|$LASTWIDGET|$CURSOR|$KEYMAP|$BUFFER]\" }; zle -N out; "
           "bindkey '^Y' out");
  EXPECT_EQ(t.line("\x12" "ab\x02\x19\r"), "[out|backward-char|4|main|echo abc]");
  EXPECT_EQ(t.line("\x12" "ab\x06\x19\r"), "[out|forward-char|6|main|echo abc]");
  // A numeric argument goes to the search, not to the key after it.
  EXPECT_EQ(t.line("\x1b" "2\x12" "ab\x02\x19\r"), "[out|backward-char|4|main|echo abc]");
  // A string binding's keys go on into the search.
  t.sh.run("bindkey -s '^T' c");
  EXPECT_EQ(t.line("\x12" "ab\x14\x19\r"),
            "[out|history-incremental-search-backward|5|main|echo abc]");
  // An unbound key runs undefined-key.
  t.sh.run("bindkey -r '^V'");
  EXPECT_EQ(t.line("\x12" "ab\x16\x19\r"), "[out|undefined-key|5|main|echo abc]");
  // Started from a user widget, the search leaves that one as lbindk.
  t.sh.run("my(){ zle .history-incremental-search-backward }; zle -N my; bindkey '^R' my");
  EXPECT_EQ(t.line("\x12" "ab\x19\r"), "[out|my|5|main|echo abc]");
  t.sh.run("bindkey '^R' history-incremental-search-backward");
  // A lower-case letter matches either case, unless a count is given.
  t.hist.add("echo ABC");
  EXPECT_EQ(t.line("\x12" "ab\x19\r"),
            "[out|history-incremental-search-backward|5|main|echo ABC]");
  EXPECT_EQ(t.line("\x1b" "2\x12" "ab\x19\r"),
            "[out|history-incremental-search-backward|5|main|echo abc]");
  // vi: Esc in the search switches the keymap it reads with; the keymap
  // the search began in comes back after it.
  t.sh.run("bindkey -v; bindkey -M viins '^Y' out; bindkey -M vicmd '^Y' out; "
           "bindkey -M viins '^R' history-incremental-search-backward");
  EXPECT_EQ(t.line("\x12" "ab\x1b\x19\r"),
            "[out|history-incremental-search-backward|5|main|echo ABC]");
  t.sh.run("bindkey -e");
  // accept-and-hold leaves the cursor where it was for the next line.
  t.sh.run("bindkey '^Y' out");
  EXPECT_EQ(t.line("echo abc\x02\x02\x1b" "a"), "echo abc");
  EXPECT_EQ(t.line("\x19\r"), "[out|accept-and-hold|6|main|echo abc]");
  // execute-named-cmd: the widget named is the key's.
  EXPECT_EQ(t.line("abc\x1bxbackward-char\r\x19\r"), "[out|backward-char|2|main|abc]");
}

// doisearch's other branches: a paste and a quoted key go into the
// search, the vi repeats search again (the first way, or the other), the
// pattern widgets repeat as the plain ones do; a line the same as the one
// a step starts on is passed over.
TEST(EditorM9Review, IsearchPasteQuotedAndRepeats) {
  Rig t;
  for (const char* l : {"echo xab", "echo abc", "echo abd"}) t.hist.add(l);
  t.sh.run("out(){ BUFFER=\"[$LASTWIDGET|$BUFFER|$CURSOR]\" }; zle -N out; bindkey '^Y' out");
  const str isearch = "history-incremental-search-backward";
  EXPECT_EQ(t.line("\x12\x1b[200~bc\x1b[201~\x19\r"), "[" + isearch + "|echo abc|6]");
  EXPECT_EQ(t.line("\x12\x1b[200~abc\x1b[201~\x08\x19\r"), "[" + isearch + "||0]");
  EXPECT_EQ(t.line("\x12" "a\x16" "b\x19\r"), "[" + isearch + "|echo abd|5]");
  t.sh.run("bindkey '^T' history-incremental-pattern-search-backward");
  EXPECT_EQ(t.line("\x12" "ab\x14\x19\r"), "[" + isearch + "|echo abc|5]");
  // The other way starts from the match, and a forward match leaves the
  // cursor at its end.
  t.sh.run("bindkey '^T' history-incremental-pattern-search-forward");
  EXPECT_EQ(t.line("\x12" "ab\x12\x14\x19\r"), "[" + isearch + "|echo abc|7]");
  t.sh.run("bindkey -v; bindkey -M viins '^Y' out; bindkey -M vicmd '^Y' out; "
           "bindkey -M viins '^R' " + isearch);
  EXPECT_EQ(t.line("\x12" "ab\x1bn\x19\r"), "[" + isearch + "|echo abc|5]");
  EXPECT_EQ(t.line("\x12" "ab\x12\x12\x1bN\x19\r"), "[" + isearch + "|echo abc|7]");
  t.sh.run("bindkey -e; bindkey '^Y' out");
  Rig d;
  for (const char* l : {"echo xab", "echo ab", "echo ab"}) d.hist.add(l);
  d.sh.run("out(){ BUFFER=\"[$BUFFER|$CURSOR]\" }; zle -N out; bindkey '^Y' out");
  EXPECT_EQ(d.line("\x12" "ab\x12\x19\r"), "[echo xab|6]");
}

// A character typed into the search goes in whole (getrestchar,
// getfullchar), so a backspace takes off a whole character; the search's
// text is drawn on the status line, its control characters as ^X.
TEST(EditorM9Review, IsearchWholeCharacters) {
  Rig t;
  for (const char* l : {"echo aéb", "echo 日本語"}) t.hist.add(l);
  t.sh.run("out(){ BUFFER=\"[$BUFFER|$CURSOR]\" }; zle -N out; bindkey '^Y' out");
  EXPECT_EQ(t.line("\x12本語\x08\x19\r"), "[echo 日本語|6]");
  EXPECT_EQ(t.line("\x12本\x08\x19\r"), "[|0]");
  EXPECT_EQ(t.line("\x12本語\x08\x08\x19\r"), "[|0]");
  EXPECT_EQ(t.line("\x12x本\x08\x19\r"), "[|0]");
  EXPECT_EQ(t.line("\x12" "a\x16é\x19\r"), "[echo aéb|5]");
  t.type("\x12本語\x08");
  EXPECT_EQ(t.screen.row(1), "bck-i-search: 本_");
  t.send("\x07\r");
  t.finish();
  t.type("\x12" "a\x16\x0a");
  EXPECT_EQ(t.screen.row(1), "failing bck-i-search: a^J_");
  t.send("\x07\r");
  t.finish();
  t.type("\x12" "a\x16\x09");
  EXPECT_EQ(t.screen.row(1), "failing bck-i-search: a^I_");
  t.send("\x07\r");
  t.finish();
  t.type("abc\x1bx\x16\x01");
  EXPECT_EQ(t.screen.row(0), "> abc");
  EXPECT_EQ(t.screen.row(1), "execute: ^A_");
  t.send("\x07\r");
  t.finish();
  t.sh.run("bindkey -v; bindkey -M viins '^Y' out; "
           "bindkey -M viins '^R' history-incremental-search-backward");
  EXPECT_EQ(t.line("\x12本語\x08\x19\r"), "[echo 日本語|6]");
}

// zle -M is drawn as showmsg draws it (nicechar: `\t`, `^X`, `\M-…` for a
// byte that is no character, newlines kept).
TEST(EditorM9Review, MessageAsShowmsg) {
  Rig t;
  auto shown = [&](const char* msg) {
    t.sh.run(str("m(){ zle -M $'") + msg + "' }; zle -N m; bindkey '^T' m");
    t.type("\x14");
    str rows = t.screen.row(1) + "|" + t.screen.row(2);
    t.send("\r");
    t.finish();
    return rows;
  };
  EXPECT_EQ(shown("a\\tb"), "a\\tb|");
  EXPECT_EQ(shown("a\\nb"), "a|b");
  EXPECT_EQ(shown("a\\x01b\\x7fc"), "a^Ab^?c|");
  EXPECT_EQ(shown("a\\x80b\\xffc"), "a\\M-^@b\\M-^?c|");
  {
    // (\u in a UTF-8 locale; in C it is "character not in range".)
    test::Utf8Ctype utf8;
    EXPECT_EQ(shown("a\\u0085b"), "a\\M-^Eb|");
  }
}

// zsh's exchangepointandmark: a mark never set is 0, a count of 0 only
// activates the region, a negative one swaps without it; undefined-key
// fails.
TEST(EditorM9Review, ExchangePointAndMarkAndUndefinedKey) {
  Rig t;
  t.sh.run("out(){ BUFFER=\"[$BUFFER|$CURSOR|$MARK|$REGION_ACTIVE]\" }; zle -N out; "
           "bindkey '^Y' out");
  EXPECT_EQ(t.line("abc\x18\x18\x19\r"), "[abc|0|3|1]");
  EXPECT_EQ(t.line("abc\x18\x18\x18\x18\x19\r"), "[abc|3|0|1]");
  EXPECT_EQ(t.line("abc\x1b" "0\x18\x18\x19\r"), "[abc|3|0|1]");
  EXPECT_EQ(t.line("abc\x1b-\x18\x18\x19\r"), "[abc|0|3|0]");
  t.sh.run("u(){ zle undefined-key; BUFFER=\"rc=$?\" }; zle -N u; bindkey '^T' u; "
           "v(){ zle beep; BUFFER=\"rc=$?\" }; zle -N v; bindkey '^V' v");
  EXPECT_EQ(t.line("\x14\r"), "rc=1");
  EXPECT_EQ(t.line("\x16\r"), "rc=0");
  // An edit ends an active region (spaceinline, foredel); a move doesn't,
  // nor a user widget's own assignment.
  EXPECT_EQ(t.line("abc\x1b" "0\x18\x18" "d\x19\r"), "[abcd|4|0|0]");
  EXPECT_EQ(t.line("abc\x1b" "0\x18\x18\x08\x19\r"), "[ab|2|0|0]");
  EXPECT_EQ(t.line("abc\x1b" "0\x18\x18\x02\x19\r"), "[abc|2|0|1]");
  // A rewrite in place (no spaceinline, no shiftchars) keeps it.
  auto marked = [](const char* before, const char* after) {
    return str(before) + '\0' + after;
  };
  t.sh.run("bindkey '^T' transpose-chars");
  EXPECT_EQ(t.line(marked("abcd\x02", "\x14\x19\r")), "[abdc|4|3|1]");
  EXPECT_EQ(t.line(marked("abc def\x01", "\x1bu\x19\r")), "[ABC def|3|0|1]");
  EXPECT_EQ(t.line(marked("abc def\x01", "\x1b" "c\x19\r")), "[Abc def|3|0|1]");
  EXPECT_EQ(t.line(marked("ab cd\x01", "\x1b" "f\x1bt\x19\r")), "[cd ab|5|0|1]");
  EXPECT_EQ(t.line(marked("abc", "\x1b'\x19\r")), "['abc'|5|3|1]");
  t.sh.run("bindkey '^O' overwrite-mode");
  EXPECT_EQ(t.line(marked("abcd\x01", "\x0fxy\x19\r")), "[xycd|2|0|1]");
  t.sh.run("bindkey '^O' accept-line-and-down-history");
  t.sh.run("w(){ BUFFER+=x; REGION_ACTIVE=1 }; zle -N w; bindkey '^T' w");
  EXPECT_EQ(t.line("abc\x14\x19\r"), "[abcx|3|0|1]");
  t.sh.run("w(){ REGION_ACTIVE=1; zle self-insert }; zle -N w");
  EXPECT_EQ(t.line("abc\x14\x19\r"), "[abc\x14|4|0|0]");
  // $MARK counts characters, as $CURSOR, within the buffer.
  t.sh.run("w(){ MARK=-1 }; zle -N w");
  EXPECT_EQ(t.line("abc\x14\x19\r"), "[abc|3|0|0]");
  t.sh.run("w(){ MARK=100 }; zle -N w");
  EXPECT_EQ(t.line("abc\x14\x19\r"), "[abc|3|3|0]");
  t.sh.run("w(){ MARK=2 }; zle -N w");
  EXPECT_EQ(t.line("日本語\x14\x18\x18\x19\r"), "[日本語|2|3|1]");
  // (^@, set-mark-command, is a NUL: the keys can't be one C string.)
  EXPECT_EQ(t.line(str("日本語\x01\x06") + '\0' + "\x05\x18\x18\x19\r"), "[日本語|1|3|1]");
  // One bell for a key with no widget, and none for a widget's own
  // `zle undefined-key` when the widget itself succeeds (handlefeep).
  t.sh.run("bindkey -r '^V'; w(){ zle undefined-key; zle -M x }; zle -N w");
  t.line("x\x16\r");
  EXPECT_EQ(s::count(t.raw.begin(), t.raw.end(), '\a'), 1);
  t.line("x\x14\r");
  EXPECT_EQ(s::count(t.raw.begin(), t.raw.end(), '\a'), 0);
  t.sh.run("w(){ zle undefined-key }");
  t.line("x\x14\r");
  EXPECT_EQ(s::count(t.raw.begin(), t.raw.end(), '\a'), 1);
}

// zsh's invicmdmode tests the keymap's name: under vared -M vicmd (the
// name main) the cursor may sit on a newline or past the end.
TEST(EditorM9Review, VicmdModeIsTheName) {
  Rig t;
  t.sh.ctx.zle->link("vicmd", "main");
  t.pending = s::async(s::launch::async, [&t] { return t.ed->edit("ab\ncd", "", ""); });
  t.send("kD\r");
  EXPECT_EQ(t.finish(), "ab\ncd");
  t.pending = s::async(s::launch::async, [&t] { return t.ed->edit("ab\ncd", "", ""); });
  t.send("kkx\r");
  EXPECT_EQ(t.finish(), "ab\ncd");
  t.sh.ctx.zle->link("emacs", "main");
}

// vi: "1p.. puts "1, "2, … one after the other; dd in an empty buffer
// stores nothing.
TEST(EditorM9Review, ViRepeatStepsNumberedRegisters) {
  ViRig t;
  EXPECT_EQ(t.line("echo abc def ghi x\x1b" "0dwdw\"1p..\r"), "dabc echo ef ghi x");
  ViRig empty;
  EXPECT_EQ(empty.line("\x1b" "ddp\r"), "");
  // `.` after `.` repeats the same put again (the change is the put's
  // keys, not the `.`).
  ViRig put;
  str once = *put.line("abc def\x1b" "0\"ayw$\"ap\r");
  str yanked = once.substr(7);
  EXPECT_FALSE(yanked.empty());
  EXPECT_EQ(put.line("abc def\x1b" "0\"ayw$\"ap..\r"), "abc def" + yanked + yanked + yanked);
  // After `.` $LASTWIDGET is the widget it repeated.
  ViRig dot;
  dot.sh.run("b(){ BUFFER=\"[$WIDGET|$LASTWIDGET]\" }; zle -N b; bindkey -M vicmd '^T' b");
  EXPECT_EQ(dot.line("abc\x1b" "0x.\x14\r"), "[b|vi-delete-char]");
}

// ---- M16: hooks, highlighting, zle -F and zle -T ------------------------------------
// Expected values from zsh 5.9 driven on a pty (`zsh -f -i`).

// The hook widgets, each logging what it sees to $hooklog.
constexpr strv HOOK_LOGGERS = R"(
lg() { hooklog+=("$1($argv[2,-1]) W=$WIDGET LW=$LASTWIDGET KM=$KEYMAP B=$BUFFER C=$CURSOR") }
for h in zle-line-init zle-line-finish zle-keymap-select zle-isearch-exit \
         zle-isearch-update zle-history-line-set; do
  eval "$h() { lg $h \"\$@\" }"
  zle -N $h
done
)";

str take_hook_log(Shell& sh) { return sh.run("print -rl -- $hooklog; hooklog=()").out; }

TEST(EditorM16, HooksFireWithTheirParameters) {
  Rig t;
  t.hist.add("echo one");
  t.hist.add("echo two");
  ASSERT_EQ(t.sh.run_script(HOOK_LOGGERS).rc, 0);
  t.line("\r");
  take_hook_log(t.sh);
  // An isearch: an update before each key is read, the history line set
  // as it moves, back to the line it began on at ^G, then the exit.
  EXPECT_EQ(t.line("\x12" "on\x07\r"), "");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-line-init KM=main B= C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=echo two C=8\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=echo two C=7\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=echo one C=8\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=echo one C=5\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B= C=0\n"
            "zle-isearch-exit() W=zle-isearch-exit LW=zle-history-line-set KM=main B= C=0\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B= C=0\n");
  EXPECT_EQ(t.line("\x10\x0e" "ab\r"), "ab");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-line-init KM=main B=echo two C=8\n"
            "zle-history-line-set() W=zle-history-line-set LW=up-line-or-history KM=main B= C=0\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B=ab C=2\n");
  // ^C ends the line without zle-line-finish.
  t.line("x\x03");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n");
}

// doisearch sets the line with zle_setline on every match, the line it
// is on too: zle-history-line-set runs each time, the cursor at the end.
TEST(EditorM16, IsearchSetsTheLineOnEachMatch) {
  Rig t;
  t.hist.add(": abc");
  ASSERT_EQ(t.sh.run_script(HOOK_LOGGERS).rc, 0);
  t.line("\r");
  take_hook_log(t.sh);
  EXPECT_EQ(t.line("\x12" "ab\x07\r"), "");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-line-init KM=main B= C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=: abc C=5\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=: abc C=2\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=: abc C=5\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=: abc C=2\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B= C=0\n"
            "zle-isearch-exit() W=zle-isearch-exit LW=zle-history-line-set KM=main B= C=0\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B= C=0\n");
  EXPECT_EQ(t.line("xyz\x12" "yz\x07\r"), "xyz");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-isearch-update() W=zle-isearch-update LW=self-insert KM=main B=xyz C=3\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=xyz C=3\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=xyz C=1\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=xyz C=3\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=xyz C=1\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=xyz C=3\n"
            "zle-isearch-exit() W=zle-isearch-exit LW=zle-history-line-set KM=main B=xyz C=3\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B=xyz C=3\n");
  t.hist.add("echo ab");
  EXPECT_EQ(t.line("ab\x12" "a\x07\r"), "ab");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-isearch-update() W=zle-isearch-update LW=self-insert KM=main B=ab C=2\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=ab C=2\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=ab C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=ab C=2\n"
            "zle-isearch-exit() W=zle-isearch-exit LW=zle-history-line-set KM=main B=ab C=2\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B=ab C=2\n");
}

// `zle -M` in zle-isearch-update shows below the search's status line,
// and stays when the search ends; zle-isearch-exit can clear it.
TEST(EditorM16, IsearchHookMessages) {
  Rig t;
  t.hist.add("echo ab");
  t.sh.run("zle-isearch-update() { zle -M \"Line $HISTNO\" }; zle -N zle-isearch-update");
  t.type_until("\x12" "a", "Line 1");
  EXPECT_EQ(t.screen.row(0), "> echo ab");
  EXPECT_EQ(t.screen.row(1), "bck-i-search: a_");
  EXPECT_EQ(t.screen.row(2), "Line 1");
  t.type("\x07");
  EXPECT_EQ(t.screen.row(0), ">");
  EXPECT_EQ(t.screen.row(1), "Line 1");
  t.send("\r");
  t.finish();
  t.sh.run("zle-isearch-exit() { zle -M \"\" }; zle -N zle-isearch-exit");
  t.type("\x12" "a\x07");
  EXPECT_EQ(t.screen.row(0), ">");
  EXPECT_EQ(t.screen.row(1), "");
  t.send("\r");
  t.finish();
}

// zle-keymap-select: $KEYMAP is the new keymap, the old one is $1; it runs
// before vi-cmd-mode moves the cursor back, and not for the keymap a read
// starts with.  A history line set in vicmd puts the cursor on its last
// character.
TEST(EditorM16, KeymapSelectHook) {
  ViRig t;
  t.hist.add("echo one");
  ASSERT_EQ(t.sh.run_script(HOOK_LOGGERS).rc, 0);
  t.line("\r");
  take_hook_log(t.sh);
  EXPECT_EQ(t.line("ab\x1b" "ki\r"), "echo one");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=zle-line-finish KM=main B= C=0\n"
            "zle-keymap-select(main) W=zle-keymap-select LW=self-insert KM=vicmd B=ab C=2\n"
            "zle-history-line-set() W=zle-history-line-set LW=vi-cmd-mode KM=vicmd B=echo one C=7\n"
            "zle-keymap-select(vicmd) W=zle-keymap-select LW=up-line-or-history KM=main B=echo one C=7\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=main B=echo one C=7\n");
  // zle -K in zle-line-init runs it too; the next read starts in main
  // again without it.
  t.sh.run("zle-line-init() { zle -K vicmd }");
  EXPECT_EQ(t.line("x\r"), "");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-keymap-select(main) W=zle-keymap-select LW=zle-line-finish KM=vicmd B= C=0\n"
            "zle-line-finish() W=zle-line-finish LW=accept-line KM=vicmd B= C=0\n");
}

// zle-line-pre-redraw after zle-line-init when the line isn't empty and
// after each key's widget, $1 its own name and $LASTWIDGET left alone;
// what zle-line-init and zle-line-finish do to the buffer counts; an
// error in a hook leaves the line alone, send-break in one ends it.
TEST(EditorM16, LineHooksChangeTheLine) {
  Rig t;
  t.sh.run("zle-line-pre-redraw() { hooklog+=(\"$1:$WIDGET:$LASTWIDGET:$BUFFER\") }; "
           "zle-line-init() { BUFFER=pre }; zle-line-finish() { BUFFER=\"[$BUFFER]\" }; "
           "zle -N zle-line-pre-redraw; zle -N zle-line-init; zle -N zle-line-finish");
  // (Assigning $BUFFER leaves the cursor where it was, at 0.)
  EXPECT_EQ(t.line("x\r"), "[xpre]");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-pre-redraw:zle-line-pre-redraw:zle-line-init:pre\n"
            "zle-line-pre-redraw:zle-line-pre-redraw:self-insert:xpre\n"
            "zle-line-pre-redraw:zle-line-pre-redraw:accept-line:xpre\n");
  t.sh.run("zle -D zle-line-pre-redraw zle-line-finish; "
           "zle-line-init() { : ${nosuch_param?boom}; BUFFER=notreached }");
  EXPECT_EQ(t.line("ok\r"), "ok");
  EXPECT_FALSE(t.ed->interrupted());
  t.sh.run("zle -D zle-line-init; zle-line-finish() { [[ $BUFFER == brk ]] && zle send-break }; "
           "zle -N zle-line-finish");
  EXPECT_EQ(t.line("brk\r"), "");
  EXPECT_TRUE(t.ed->interrupted());
  EXPECT_EQ(t.line("ok\r"), "ok");
}

// $region_highlight as zsh's set_region_highlight reads it and
// get_region_highlight writes it; it lasts until the line is done and
// can't be set in a completion widget.
TEST(EditorM16, RegionHighlightEntries) {
  Rig t;
  t.sh.run(R"(set-rh() {
    region_highlight=("0 3 fg=red,bold" "P1 2 bg=4,underline memo=foo,bar"
      " 2  5   standout  memo=x y" "1 2 fg=#f00,bg=default" "x y bold"
      "3 4 bold,none,underline" "3 4 fg=300,bold" "3 4 bold,foo" "3 4 fg=re,bold"
      "3 4 fg=grn" "3 4 underline,bold,standout" "5 6 boldx" "5 6 fg=red bold"
      "-1 9 fg=#123")
  }
  show-rh() { BUFFER="${(j:|:)region_highlight}" }
  more-rh() { region_highlight[1]=(); region_highlight+=("7 8 standout") }
  count-rh() { BUFFER="${#region_highlight}:${(t)region_highlight}" }
  comp-rh() { hooklog+=(before); region_highlight=("0 1 bold") 2>/dev/null; hooklog+=(after) }
  zle -N set-rh; zle -N show-rh; zle -N more-rh; zle -N count-rh
  zle -C comp-rh complete-word comp-rh
  bindkey '^Xs' set-rh; bindkey '^Xp' show-rh; bindkey '^Xm' more-rh; bindkey '^Xc' count-rh
  bindkey '^Xx' comp-rh)");
  EXPECT_EQ(t.line("\x18s\x18p\r"),
            "0 3 fg=red,bold|P1 2 bg=blue,underline memo=foo|2 5 standout memo=x|"
            "1 2 fg=#ff0000|-1 -1 none|3 4 underline|3 4 bold|3 4 bold|3 4 fg=red,bold|"
            "3 4 none|3 4 bold,standout,underline|5 6 none|5 6 fg=red|-1 9 fg=#112233");
  EXPECT_EQ(t.line("\x18s\x18m\x18m\x18p\r"),
            "2 5 standout memo=x|1 2 fg=#ff0000|-1 -1 none|3 4 underline|3 4 bold|3 4 bold|"
            "3 4 fg=red,bold|3 4 none|3 4 bold,standout,underline|5 6 none|5 6 fg=red|"
            "-1 9 fg=#112233|7 8 standout|7 8 standout");
  EXPECT_EQ(t.line("\x18" "c\r"), "0:array-local-special");
  t.sh.run("count-rh() { region_highlight=(\"0 1 bold\"); unset region_highlight; "
           "BUFFER=\"${#region_highlight}:${(t)region_highlight}\" }");
  EXPECT_EQ(t.line("\x18" "c\r"), "0:");
  EXPECT_EQ(t.line("\x18x\r"), "");
  // (The read-only assignment's error ends the function.)
  EXPECT_EQ(take_hook_log(t.sh), "before\n");
}

// The display: $region_highlight's entries in order, a later colour
// replacing what came before, other attributes adding up; zle_highlight
// for the buffer, special characters and the region; the defaults for
// a yank and an isearch match.
TEST(EditorM16, RegionHighlightColorsTheLine) {
  Rig t;
  t.sh.run("hl() { region_highlight=(\"1 3 fg=red,bold\" \"2 4 underline\" \"0 1 bg=blue\" "
           "\"4 5 fg=green\" \"3 5 standout,fg=1\") }; zle -N hl; bindkey '^T' hl");
  t.type("abcdef\x14");
  // (Only what changed is written: not the `f`.  What a highlight turned
  // on goes after its last character, as zsh's TXT_ATTR_OFF bits: bold
  // and red after `c`, the underline after `d`.  These bytes are jfsh's:
  // zsh's zwcputc writes every attribute again on each change
  // (`\e[1m\e[4m\e[31mc`, `\e[24m\e[7m\e[31md`); see "Left after 20d" in
  // TODO.md.  The screen is the same.)
  EXPECT_NE(t.raw.find("\x1b[44ma\x1b[49m\x1b[1m\x1b[31mb\x1b[4mc\x1b[0m\x1b[39m"
                       "\x1b[7m\x1b[31md\x1b[24me\x1b[27m\x1b[39m"),
            str::npos) << t.raw;
  t.send("\r");
  EXPECT_EQ(t.finish(), "abcdef");
  // The next line starts without them.
  t.type("abc");
  EXPECT_EQ(t.raw.find("\x1b[44m"), str::npos) << t.raw;
  t.send("\r");
  t.finish();

  t.sh.run("zle_highlight=(default:fg=green special:underline region:bg=red,bold)");
  t.type("a\x16\x01" "bc\x00\x02\x02"s);
  EXPECT_NE(t.raw.find("\x1b[32ma\x1b[39m\x1b[4m\x1b[32m^A\x1b[24m\x1b[39m"), str::npos) << t.raw;
  EXPECT_NE(t.raw.find("\x1b[1m\x1b[41mb\x1b[0m"), str::npos) << t.raw;
  t.send("\r");
  t.finish();
  t.sh.run("zle_highlight=(none)");
  t.type("a\x16\x01" "bc\x00\x02\x02"s);
  EXPECT_NE(t.raw.find("a^Abc\b\b"), str::npos) << t.raw;
  t.send("\r");
  t.finish();

  t.sh.run("unset zle_highlight");
  t.type("abc\x17\x19");
  EXPECT_NE(t.raw.find("\x1b[7mabc\x1b[27m"), str::npos) << t.raw;
  t.send("\r");
  t.finish();
  t.hist.add("echo abc");
  t.type("\x12" "ab");
  EXPECT_NE(t.raw.find("echo \x1b[4ma\x1b[24mbc"), str::npos) << t.raw;
  // (The `a` again: it is no longer the highlight's last character.  jfsh's
  // bytes; zsh's are `\e[4ma\e[4mb\e[24m`, as above.)
  EXPECT_NE(t.raw.find("\x1b[4mab\x1b[24m"), str::npos) << t.raw;
  t.send("\x07\r");
  t.finish();
}

// zle -F: a handler is called between keys when its descriptor is
// readable, a widget (-w) as a hook with the descriptor as $1.
TEST(EditorM16, FdHandlersRunBetweenKeys) {
  Rig t;
  int w[2], f[2];
  ASSERT_EQ(::pipe(w), 0);
  ASSERT_EQ(::pipe(f), 0);
  t.sh.run("wh() { local line; read -r line <&$1; BUFFER+=\"<$WIDGET:$1:$line>\"; zle -F $1; "
           "zle -R }; zle -N wh; zle -F -w " + s::to_string(w[0]) + " wh");
  t.sh.run("fh() { local line; read -r line <&$1; hooklog+=(\"$*:$line:${+BUFFER}\"); zle -F $1 }; "
           "zle -F " + s::to_string(f[0]) + " fh");
  t.type("x");
  ASSERT_EQ(::write(w[1], "data\n", 5), 5);
  t.type_until("", "data");
  ASSERT_EQ(::write(f[1], "more\n", 5), 5);
  t.settle();
  t.send("\r");
  EXPECT_EQ(t.finish(), "x<wh:" + s::to_string(w[0]) + ":data>");
  EXPECT_EQ(take_hook_log(t.sh), s::to_string(f[0]) + ":more:0\n");
  EXPECT_EQ(t.sh.run("zle -F").out, "");
  for (int fd : {w[0], w[1], f[0], f[1]}) ::close(fd);
}

TEST(EditorM16, ZleFAndTAsZsh) {
  Shell sh;
  auto r = sh.run("h(){}; zle -F 5 h; zle -F -w 7 h2; zle -F; echo --; zle -FL 5; echo $?; "
                  "zle -FL 9; echo $?; zle -F 5 g; zle -F; zle -F 5; zle -F; zle -F 5; echo $?; "
                  "zle -F x h; echo $?; zle -F -1 h; echo $?; zle -FL 5 h; echo $?; "
                  "zle -F 1 2 3; echo $?; zle -F \"\" q; zle -F 0; zle -F 7");
  EXPECT_EQ(r.out,
            "zle -F 5 h\nzle -F -w 7 h2\n--\nzle -F 5 h\n0\n1\n"
            "zle -F 5 g\nzle -F -w 7 h2\nzle -F -w 7 h2\n1\n1\n1\n1\n1\n");
  EXPECT_NE(r.err.find("No handler installed for fd 5"), str::npos) << r.err;
  EXPECT_NE(r.err.find("Bad file descriptor number for -F: x"), str::npos) << r.err;
  EXPECT_NE(r.err.find("Bad file descriptor number for -F: -1"), str::npos) << r.err;
  EXPECT_NE(r.err.find("too many arguments for -FL"), str::npos) << r.err;
  EXPECT_NE(r.err.find("too many arguments for -F"), str::npos) << r.err;
  r = sh.run("zle -T; echo $?; zle -T tc f; zle -TL; zle -T tc 'a b'; zle -TL tc; echo $?; "
             "zle -TL xx; echo $?; zle -TL tc x; echo $?; zle -T xx f; echo $?; "
             "zle -Tr xx; echo $?; zle -TL; echo end");
  EXPECT_EQ(r.out, "1\nzle -T tc f\nzle -T tc 'a b'\n0\n1\n1\n1\n0\nend\n");
  EXPECT_NE(r.err.find("too few arguments for option -T"), str::npos) << r.err;
  EXPECT_NE(r.err.find("-T: no such transformation 'xx'"), str::npos) << r.err;
  EXPECT_NE(r.err.find("too many arguments for option -T"), str::npos) << r.err;
}

// zle -T tc: the cursor moves and clears go through the function, its
// $REPLY written instead.
TEST(EditorM16, TcTransformation) {
  Rig t;
  t.sh.run("tcf() { REPLY=\"<$1${2:+:$2}>\" }; zle -T tc tcf");
  t.type("ab\x01\x06");
  // (PROMPT_CR's return, then zrefresh's attributes off, which tsetcap
  // writes untransformed, and the clear.)
  EXPECT_NE(t.raw.find("\r\x1b[0m\x1b[27m\x1b[24m<cd>> "), str::npos) << t.raw;
  EXPECT_NE(t.raw.find("ab<le><le><RI:1>"), str::npos) << t.raw;
  t.send("\r");
  t.finish();
  t.sh.run("zle -Tr tc");
  t.type("ab");
  EXPECT_EQ(t.raw.find("<cd>"), str::npos) << t.raw;
  t.send("\r");
  t.finish();
}

// ---- M16b: the hook-related parameters, vared -i / -f ------------------------------
// Expected values from zsh 5.9 driven on a pty (`zsh -f -i`).

// $YANK_*, $SUFFIX_*, $ZLE_STATE and $KEYS_QUEUED_COUNT, in characters;
// $YANK_ACTIVE is the last widget's (1 a yank or paste, 2 a put after).
TEST(EditorM16b, YankSuffixStateAndQueueParameters) {
  Rig t;
  t.sh.run("show() { hooklog+=(\"Y=$YANK_START,$YANK_END,$YANK_ACTIVE "
           "S=$SUFFIX_START,$SUFFIX_END,$SUFFIX_ACTIVE ST=$ZLE_STATE Q=$KEYS_QUEUED_COUNT\") }; "
           "zle -N show; bindkey '^T' show; bindkey '^O' overwrite-mode; "
           "qq() { zle -U abc; show }; zle -N qq; bindkey '^Xq' qq; bindkey -s '^P' 'xy^T'; "
           "puta() { zle vi-put-after; zle -f yank }; zle -N puta; bindkey '^Xp' puta");
  t.line("\x14" "h\xc3\xa9llo\x15\x14" "echo \x19\x14\x1by\x14" "x\x14\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "Y=0,0,0 S=0,0,0 ST=globalhistory insert Q=0\n"
            "Y=0,0,0 S=0,0,0 ST=globalhistory insert Q=0\n"
            "Y=5,10,1 S=10,10,0 ST=globalhistory insert Q=0\n"
            "Y=5,10,0 S=10,10,0 ST=globalhistory insert Q=0\n"
            "Y=5,10,0 S=11,11,0 ST=globalhistory insert Q=0\n");
  t.line("\x0f\x14\x0f\x18q\x15\x10\x15\x18q\x14\x15" "ab\x17\x19\x14"
         "\x1b[200~cd\x1b[201~\x14\x18p\x14\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "Y=0,0,0 S=0,0,0 ST=globalhistory overwrite Q=0\n"
            "Y=0,0,0 S=0,0,0 ST=globalhistory insert Q=3\n"
            "Y=0,0,0 S=2,2,0 ST=globalhistory insert Q=0\n"
            "Y=0,0,0 S=0,0,0 ST=globalhistory insert Q=3\n"
            "Y=0,0,0 S=3,3,0 ST=globalhistory insert Q=0\n"
            "Y=0,2,1 S=2,2,0 ST=globalhistory insert Q=0\n"
            "Y=2,4,1 S=4,4,0 ST=globalhistory insert Q=0\n"
            "Y=4,6,2 S=6,6,0 ST=globalhistory insert Q=0\n");
  // An auto-removable suffix before the cursor: a directory's slash, and
  // compadd -q -S's (counted in characters).
  t.sh.run("cf() { compadd -q -S $'\\xc3\\xa9\\xc3\\xa9' foo }; zle -C cw complete-word cf; "
           "bindkey '^Xc' cw");
  t.line("ls /us\t\x14\x15" "echo \x18" "c\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "Y=0,0,0 S=7,8,1 ST=globalhistory insert Q=0\n"
            "Y=0,0,0 S=8,10,2 ST=globalhistory insert Q=0\n");
  // $YANK_START and $YANK_END can be set; they start at 0 each line.
  t.sh.run("sy() { YANK_START=1; YANK_END=3; hooklog+=(\"$YANK_START,$YANK_END,$YANK_ACTIVE\") }; "
           "zle -N sy; bindkey '^Xy' sy");
  t.line("abcd\x18y\x14\r");
  EXPECT_EQ(take_hook_log(t.sh), "1,3,0\nY=1,3,0 S=4,4,0 ST=globalhistory insert Q=0\n");
  t.line("\x14\r");
  EXPECT_EQ(take_hook_log(t.sh), "Y=0,0,0 S=0,0,0 ST=globalhistory insert Q=0\n");
}

// $ISEARCHMATCH_START and _END stay after the search (from line to line);
// $ISEARCHMATCH_ACTIVE is 1 while a match shows, zle-isearch-exit too.
TEST(EditorM16b, IsearchMatchParameters) {
  Rig t;
  t.hist.add("echo abc");
  t.hist.add("echo xyz");
  t.sh.run("lgi() { hooklog+=(\"$WIDGET I=$ISEARCHMATCH_START,$ISEARCHMATCH_END,"
           "$ISEARCHMATCH_ACTIVE B=$BUFFER Q=$KEYS_QUEUED_COUNT\") }; "
           "zle -N zle-isearch-update lgi; zle -N zle-isearch-exit lgi; zle -N show lgi; "
           "bindkey '^T' show");
  t.line("\x12" "ab\x07\x14\x12" "ab\x05\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-isearch-update I=0,0,0 B= Q=0\n"
            "zle-isearch-update I=5,6,1 B=echo abc Q=0\n"
            "zle-isearch-update I=5,7,1 B=echo abc Q=0\n"
            "zle-isearch-exit I=5,7,1 B= Q=0\n"
            "show I=5,7,0 B= Q=0\n"
            "zle-isearch-update I=5,7,0 B= Q=0\n"
            "zle-isearch-update I=5,6,1 B=echo abc Q=0\n"
            "zle-isearch-update I=5,7,1 B=echo abc Q=0\n"
            "zle-isearch-exit I=5,7,1 B=echo abc Q=1\n"
            "show I=5,7,0 B=echo abc Q=0\n");
  t.line("\x14\r");
  EXPECT_EQ(take_hook_log(t.sh), "show I=5,7,0 B= Q=0\n");
}

// $PREDISPLAY and $POSTDISPLAY are drawn around the buffer and go with
// the line; `P` entries of $region_highlight count from $PREDISPLAY's
// start, others from the buffer's.
TEST(EditorM16b, PreAndPostDisplay) {
  Rig t;
  t.sh.run("pp() { PREDISPLAY='pre:'; POSTDISPLAY=' post'; "
           "region_highlight=('P0 3 fg=red' '1 2 bold' '0 7 underline'); "
           "hooklog+=(\"[$PREDISPLAY][$POSTDISPLAY]\") }; zle -N pp; bindkey '^T' pp; "
           "show() { hooklog+=(\"[$PREDISPLAY][$POSTDISPLAY]\") }; zle -N show; "
           "bindkey '^Xs' show");
  t.type("abc\x14");
  EXPECT_EQ(t.screen.row(0), "> pre:abc post");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 9}));
  EXPECT_NE(t.raw.find("\x1b[31mpre\x1b[39m:\x1b[4ma\x1b[1mb\x1b[0m\x1b[4mc pos\x1b[24mt"),
            str::npos) << t.raw;
  t.type("\x02");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 8}));
  t.send("\r");
  EXPECT_EQ(t.finish(), "abc");
  t.line("\x18s\r");
  EXPECT_EQ(take_hook_log(t.sh), "[pre:][ post]\n[][]\n");
  // Read-only in a completion widget.
  t.sh.run("cw() { PREDISPLAY=x 2>/dev/null; hooklog+=(notreached) }; zle -C cw complete-word cw; "
           "bindkey '^Xc' cw");
  t.line("\x18" "c\r");
  EXPECT_EQ(take_hook_log(t.sh), "\n");
}

// A line given up (^C, send-break, an error in a widget) is kept in
// $ZLE_LINE_ABORTED, vared's in $ZLE_VARED_ABORTED.
TEST(EditorM16b, AbortedLineParameters) {
  Rig t;
  t.sh.run("er() { BUFFER=errline; : ${nosuch_param?boom} }; zle -N er; bindkey '^Xe' er");
  t.line("abc\x03");
  EXPECT_EQ(t.sh.run("echo \"$ZLE_LINE_ABORTED\"").out, "abc\n");
  t.line("def\x07");
  EXPECT_EQ(t.sh.run("echo \"$ZLE_LINE_ABORTED\"").out, "def\n");
  t.line("ghi\r");
  EXPECT_EQ(t.sh.run("echo \"$ZLE_LINE_ABORTED\"").out, "def\n");
  t.line("\x18" "e");
  EXPECT_EQ(t.sh.run("echo \"$ZLE_LINE_ABORTED\"").out, "errline\n");
  t.pending = s::async(s::launch::async, [&t] { return t.ed->edit("1", "", ""); });
  t.send("zz\x07");
  EXPECT_EQ(t.finish(), "");
  EXPECT_EQ(t.sh.run("echo \"$ZLE_LINE_ABORTED|$ZLE_VARED_ABORTED\"").out, "errline|1zz\n");
}

// Bracketed paste is turned on and off with $zle_bracketed_paste's two
// strings, if it is an array of two.
TEST(EditorM16b, BracketedPasteSequences) {
  Rig t;
  t.sh.run("zle_bracketed_paste=($'\\e[?2004h' $'\\e[?2004l')");
  t.line("ab\r");
  EXPECT_NE(t.raw.find("\x1b[?2004h"), str::npos) << t.raw;
  EXPECT_NE(t.raw.find("\x1b[?2004l"), str::npos) << t.raw;
  t.sh.run("zle_bracketed_paste=('<on>' '<off>')");
  t.line("ab\r");
  EXPECT_LT(t.raw.find("<on>"), t.raw.find("<off>")) << t.raw;
  EXPECT_NE(t.raw.find("<off>"), str::npos) << t.raw;
  t.sh.run("zle_bracketed_paste=(one)");
  t.line("ab\r");
  EXPECT_EQ(t.raw.find("one"), str::npos) << t.raw;
  t.sh.run("unset zle_bracketed_paste");
  t.line("ab\r");
  EXPECT_EQ(t.raw.find("\x1b[?2004"), str::npos) << t.raw;
}

// zsh/zle's boot sets $zle_bracketed_paste, also when a builtin of it
// autoloads it.
TEST(EditorM16b, ZleBootSetsBracketedPaste) {
  Shell sh;
  EXPECT_EQ(sh.run("echo \"[${(t)zle_bracketed_paste}]\"; bindkey >/dev/null; "
                   "echo \"[${(t)zle_bracketed_paste}]\" ${(V)zle_bracketed_paste}").out,
            "[]\n[array] ^[[?2004h ^[[?2004l\n");
}

// A paste goes into the cut buffer, the old one to the kill ring, and
// yank-pop replaces it as it would a yank.
TEST(EditorM16b, YankPopAfterBracketedPaste) {
  Rig t;
  t.sh.run("show() { hooklog+=(\"$CUTBUFFER|${(j:,:)killring[1,2]}\") }; zle -N show; "
           "bindkey '^T' show");
  EXPECT_EQ(t.line("foo\x17x \x1b[200~bar\x1b[201~\x1by\x14\x19\r"), "x foobar");
  EXPECT_EQ(take_hook_log(t.sh), "bar|foo,\n");
  // (Not after another widget.)
  EXPECT_EQ(t.line("x \x1b[200~bar\x1b[201~\x14\x1by\r"), "x bar");
}

// ^C in an isearch ends only the search: the line goes back to where it
// began, without zle-isearch-exit or zle-history-line-set, and the
// editing goes on.
TEST(EditorM16b, InterruptInIsearchEndsTheSearch) {
  Rig t;
  t.hist.add("echo ab");
  ASSERT_EQ(t.sh.run_script(HOOK_LOGGERS).rc, 0);
  t.sh.run("show() { lg show }; zle -N show; bindkey '^T' show; zle -D zle-line-finish");
  t.line("\r");
  take_hook_log(t.sh);
  EXPECT_EQ(t.line("xy\x12" "ech\x03\x14" "cd\r"), "xycd");
  EXPECT_FALSE(t.ed->interrupted());
  EXPECT_EQ(take_hook_log(t.sh),
            "zle-line-init() W=zle-line-init LW=accept-line KM=main B= C=0\n"
            "zle-isearch-update() W=zle-isearch-update LW=self-insert KM=main B=xy C=2\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=echo ab C=7\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=echo ab C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=echo ab C=7\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=echo ab C=0\n"
            "zle-history-line-set() W=zle-history-line-set LW=zle-isearch-update KM=main B=echo ab C=7\n"
            "zle-isearch-update() W=zle-isearch-update LW=zle-history-line-set KM=main B=echo ab C=0\n"
            "show() W=show LW=history-incremental-search-backward KM=main B=xy C=2\n");
  EXPECT_EQ(t.sh.run("echo ${+ZLE_LINE_ABORTED}").out, "0\n");
  // A ^C after it ends the line as usual.
  t.line("ab\x12" "a\x03\x03");
  EXPECT_TRUE(t.ed->interrupted());
}

// What zle-line-init does to the line is part of the first key's undo
// step; an undo as the first key takes it away on its own.
TEST(EditorM16b, UndoTakesZleLineInitWithTheFirstKey) {
  Rig t;
  t.sh.run("show() { hooklog+=(\"$BUFFER:$CURSOR\") }; zle -N show; bindkey '^T' show; "
           "zle-line-init() { [[ -z $BUFFER ]] && BUFFER=init && CURSOR=2 }; zle -N zle-line-init; "
           "bindkey '^Xu' undo");
  t.line("\x14" "x\x14\x18u\x14\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), "init:2\ninxit:3\ninit:2\n:0\n");
  t.line("x\x18u\x14\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), ":0\n:0\n");
  t.line("\x1b[Dx\x18u\x14\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), "init:1\n:0\n");
  t.line("\x18u\x14" "ab\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), ":0\na:1\n");
  // A first key that goes to another history line leaves the change as
  // a step of the line it left.
  t.hist.add("echo");
  t.line("\x10\x0e\x14\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), "init:4\n:0\n");
  t.line("\x10\x18u\x14\x0e\x14\x18u\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh), "init:2\ninit:2\n:0\n");
}

// zle -F: an error in a handler function ends the handlers' turn, and the
// descriptors wait for the next key (zsh's errtry).
TEST(EditorM16b, FdHandlerErrorEndsTheTurn) {
  Rig t;
  int a[2], b[2];
  ASSERT_EQ(::pipe(a), 0);
  ASSERT_EQ(::pipe(b), 0);
  ASSERT_EQ(::write(a[1], "a\n", 2), 2);
  ASSERT_EQ(::write(b[1], "b\n", 2), 2);
  t.sh.run("h1() { hooklog+=(h1); (( ${#hooklog} >= 2 )) && zle -F $1; : ${nosuch_param?boom} }; "
           "h2() { local l; read -r l <&$1; hooklog+=(h2:$l); zle -F $1 }; "
           "zle -F " + s::to_string(a[0]) + " h1; zle -F " + s::to_string(b[0]) + " h2");
  t.type("");
  EXPECT_EQ(t.sh.run("print -rl -- $hooklog").out, "h1\n");
  t.type("x");
  EXPECT_EQ(t.sh.run("print -rl -- $hooklog").out, "h1\nh1\n");
  t.type("y");
  t.send("\r");
  EXPECT_EQ(t.finish(), "xy");
  EXPECT_EQ(take_hook_log(t.sh), "h1\nh1\nh2:b\n");
  for (int fd : {a[0], a[1], b[0], b[1]}) ::close(fd);
}

// $zle_highlight's fg_start_code: and the like: colours are written with
// them (a 24-bit one with the standard sequences), and they stay.
TEST(EditorM16b, ColourCodesFromZleHighlight) {
  Rig t;
  t.sh.run("zle_highlight=('fg_start_code:\\e[9' 'fg_end_code:m!' 'fg_default_code:7' "
           "'bg_start_code:\\e[10' 'bg_default_code:^X'); "
           "hl() { region_highlight=('0 2 fg=red' '2 4 bg=blue' '4 5 fg=#ff0000') }; "
           "zle -N hl; bindkey '^T' hl");
  t.line("abcdef\x14\r");
  EXPECT_NE(t.raw.find("\x1b[91m!ab\x1b[97m!\x1b[104mcd\x1b[10\x18m"
                       "\x1b[38;2;255;0;0me\x1b[97m!"), str::npos) << t.raw;
  t.sh.run("zle_highlight=()");
  t.line("abcdef\x14\r");
  EXPECT_NE(t.raw.find("\x1b[91m!ab\x1b[97m!\x1b[104mcd"), str::npos) << t.raw;
}

// vared -i / -f: the widgets run in place of zle-line-init and
// zle-line-finish (one that doesn't exist runs nothing).  vared in a
// widget is refused, as in zsh 5.9.
TEST(EditorM16b, VaredInitAndFinishWidgets) {
  Rig t;
  t.sh.run("myinit() { hooklog+=(\"init $WIDGET $BUFFER\"); BUFFER+=I }; zle -N myinit; "
           "myfin() { hooklog+=(\"fin $WIDGET $LASTWIDGET $BUFFER\"); BUFFER+=F }; zle -N myfin; "
           "zle-line-init() { hooklog+=(zli) }; zle -N zle-line-init; "
           "zle-line-finish() { hooklog+=(zlf) }; zle -N zle-line-finish");
  t.pending = s::async(s::launch::async,
                       [&t] { return t.ed->edit("v", "", "", "myinit", "myfin"); });
  t.send("z\r");
  EXPECT_EQ(t.finish(), "vzIF");
  EXPECT_EQ(take_hook_log(t.sh), "init myinit v\nfin myfin accept-line vzI\n");
  t.pending = s::async(s::launch::async,
                       [&t] { return t.ed->edit("v", "", "", "nosuch", "myfin"); });
  t.send("\r");
  EXPECT_EQ(t.finish(), "vF");
  EXPECT_EQ(take_hook_log(t.sh), "fin myfin accept-line v\n");
  t.sh.run("x=v; vw() { hooklog+=(\"$(vared x 2>&1)\" $?) }; zle -N vw; bindkey '^T' vw");
  t.line("\x14\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "zli\nvw:vared: ZLE cannot be used recursively (yet)\n1\nzlf\n");
}

// ---- M16c: widgets, $region_highlight following edits, local history -------------
// Expected values from zsh 5.9 driven on a pty (`zsh -f -i`).

// Text inserted or deleted before them moves $region_highlight's entries
// and the mark (zsh's spaceinline, shiftchars): a `P` entry counts from
// $PREDISPLAY's start; one in deleted text goes to where it was.
TEST(EditorM16c, RegionHighlightAndMarkFollowEdits) {
  Rig t;
  t.sh.run("setrh() { PREDISPLAY=PP; region_highlight=('0 7 bold' '2 4 fg=red' '5 5 bold' "
           "'P0 3 underline' 'P3 6 bold' '6 9 bold') }; zle -N setrh; bindkey '^T' setrh; "
           "show() { hooklog+=(\"$BUFFER $CURSOR $MARK ${(j:|:)region_highlight}\") }; "
           "zle -N show; bindkey '^O' show");
  t.line("abcdefghij\x14\x01\x06\x06\x06X\x0f\x06\x06\x08\x0f\x04\x04\x04\x0f" "b\x0f"
         "\x05\x00\x01Z\x0f\x1f\x0f\x15\x0f\x19\x0f\r"s);
  EXPECT_EQ(take_hook_log(t.sh),
            "abcXdefghij 4 0 0 8 bold|2 5 fg=red|6 6 bold|P0 3 underline|P3 7 bold|7 10 bold\n"
            "abcXdfghij 5 0 0 7 bold|2 5 fg=red|5 5 bold|P0 3 underline|P3 7 bold|6 9 bold\n"
            "abcXdij 5 0 0 5 bold|2 5 fg=red|5 5 bold|P0 3 underline|P3 7 bold|5 6 bold\n"
            "abcXdbij 6 0 0 6 bold|2 6 fg=red|6 6 bold|P0 3 underline|P3 8 bold|6 7 bold\n"
            "ZabcXdbij 1 9 1 7 bold|3 7 fg=red|7 7 bold|P0 4 underline|P4 9 bold|7 8 bold\n"
            "abcXdbij 0 8 0 6 bold|2 6 fg=red|6 6 bold|P0 3 underline|P3 8 bold|6 7 bold\n"
            " 0 0 0 0 bold|0 0 fg=red|0 0 bold|P0 0 underline|P0 0 bold|0 0 bold\n"
            "abcXdbij 8 0 8 8 bold|8 8 fg=red|8 8 bold|P0 0 underline|P0 0 bold|8 8 bold\n");
}

// The prompt's %F, %K, %f and %k are written with $zle_highlight's
// *_code: entries as zsh's set_colour_attribute writes them: the
// standard sequence while the codes are still zsh's own, the entries
// read when a default or 24-bit colour is written; they stay after.
TEST(EditorM16c, PromptColoursUseZleHighlightCodes) {
  Shell sh;
  auto r = sh.run("zle_highlight=('fg_start_code:\\e[9' 'fg_default_code:7' 'fg_end_code:Z' "
                  "'bg_start_code:<'); "
                  "print -P '%F{red}a%f%K{blue}b%k%F{196}c%F{#ff0000}d%F{default}e'; "
                  "zle_highlight=(); print -P '%F{red}a%f'");
  EXPECT_EQ(r.out, "\x1b[31ma\x1b[97Z<4mb<9m\x1b[9196Zc\x1b[38;2;255;0;0md\x1b[97Ze\n"
                   "\x1b[91Za\x1b[97Z\n");
}

// set-local-history: $ZLE_STATE says `localhistory` and the history
// widgets pass over the lines SHARE_HISTORY read from other shells; a
// numeric argument turns it on (not 0) or off.  It stays from line to
// line.
TEST(EditorM16c, SetLocalHistory) {
  Rig t;
  TempDir dir;
  auto file = dir.file("hist", ": 1:0;echo foreign\n", s::filesystem::perms::owner_all);
  t.hist.add("echo local1");
  t.hist.add(" print -r -- \": 1:0;echo foreign\" >> $HISTFILE");
  ASSERT_TRUE(t.hist.sync(file.string()).has_value());
  t.hist.add("echo local2");
  t.sh.run("show() { hooklog+=(\"[$BUFFER] $ZLE_STATE\") }; zle -N show; bindkey '^T' show; "
           "bindkey '^O' set-local-history");
  t.line("\x10\x14\x10\x14\x10\x14\x10\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "[echo local2] globalhistory insert\n"
            "[echo foreign] globalhistory insert\n"
            "[ print -r -- \": 1:0;echo foreign\" >> $HISTFILE] globalhistory insert\n"
            "[echo local1] globalhistory insert\n");
  t.line("\x0f\x10\x14\x10\x14\x10\x14\x0e\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "[echo local2] insert localhistory\n"
            "[ print -r -- \": 1:0;echo foreign\" >> $HISTFILE] insert localhistory\n"
            "[echo local1] insert localhistory\n"
            "[ print -r -- \": 1:0;echo foreign\" >> $HISTFILE] insert localhistory\n");
  t.line("\x12" "echo\x14\x12\x14\x12\x14\x15\r");
  t.line("\x0f\x12" "echo\x14\x12\x14\x12\x14\x15\r");
  t.line("\x0f\x1bp\x14\x15\r");
  EXPECT_EQ(take_hook_log(t.sh),
            "[echo local2] insert localhistory\n"
            "[echo local2] insert localhistory\n"
            "[echo local2] insert localhistory\n"
            "[echo local2] globalhistory insert\n"
            "[echo local2] globalhistory insert\n"
            "[echo local2] globalhistory insert\n"
            "[echo local2] insert localhistory\n");
  // A numeric argument turns it on (not 0) or off.
  Rig n;
  n.sh.run("show() { hooklog+=(\"$ZLE_STATE\") }; zle -N show; bindkey '^T' show; "
           "bindkey '^O' set-local-history");
  n.line("\x14\x1b" "1\x0f\x14\x1b" "1\x0f\x14\x1b" "0\x0f\x14\x0f\r");
  n.line("\x14\r");
  EXPECT_EQ(take_hook_log(n.sh),
            "globalhistory insert\ninsert localhistory\ninsert localhistory\n"
            "globalhistory insert\ninsert localhistory\n");
}

// OVERSTRIKE: a line starts in overwrite mode; in vi mode so does vicmd,
// while vi-insert and the operators insert (zsh's insmode).
TEST(EditorM16c, OverstrikeStartsInOverwriteMode) {
  Rig t;
  t.sh.run("setopt overstrike; show() { hooklog+=(\"$ZLE_STATE $BUFFER\") }; zle -N show; "
           "bindkey '^T' show");
  EXPECT_EQ(t.line("\x14" "abc\x01xy\x14\x18\x0f\x14\r"), "xyc");
  EXPECT_EQ(take_hook_log(t.sh),
            "globalhistory overwrite \nglobalhistory overwrite xyc\nglobalhistory insert xyc\n");
  ViRig v;
  v.sh.run("setopt overstrike; show() { hooklog+=(\"$ZLE_STATE $BUFFER\") }; zle -N show; "
           "bindkey -M viins '^T' show; bindkey -M vicmd '^T' show");
  EXPECT_EQ(v.line("\x14" "abc\x1b" "0\x14iXY\x14\x1b\x14" "dw\x14RZ\x14\x1b\x14" "rQ\x14\r"),
            "Q");
  EXPECT_EQ(take_hook_log(v.sh),
            "globalhistory overwrite \n"
            "globalhistory overwrite abc\n"
            "globalhistory insert XYabc\n"
            "globalhistory overwrite XYabc\n"
            "globalhistory insert X\n"
            "globalhistory overwrite Z\n"
            "globalhistory overwrite Z\n"
            "globalhistory insert Q\n");
}

// User widgets, hooks and zle -F handlers leave $? as it was (zsh's
// doshfunc with noreturnval).
TEST(EditorM16c, WidgetsKeepTheStatus) {
  Rig t;
  t.sh.run("zle-line-init() { false }; zle -N zle-line-init; w() { true }; zle -N w; "
           "bindkey '^T' w");
  t.sh.run("false | true | false");
  t.line("\x14\r");
  EXPECT_EQ(t.sh.run("echo $? $pipestatus").out, "1 1 0 1\n");
  t.sh.run("true");
  t.sh.run("zle-line-init() { true }; w() { false }");
  t.line("\x14\r");
  EXPECT_EQ(t.sh.run("echo $?").out, "0\n");
  // A completion function, the zle -T function, a zle -F handler.
  t.sh.run("zle -D zle-line-init; cf() { compadd foo; return 9 }; "
           "zle -C cw complete-word cf; bindkey '^Xc' cw");
  t.sh.run("false | true | (exit 3)");
  EXPECT_EQ(t.line("echo \x18" "c\r").value_or("").substr(0, 8), "echo foo");
  EXPECT_EQ(t.sh.run("echo $? $pipestatus").out, "3 1 0 3\n");
  t.sh.run("tcf() { REPLY=\"$1\"; hooklog+=(tc); return 4 }; zle -T tc tcf");
  t.sh.run("false | (exit 5)");
  EXPECT_EQ(t.line("ab\r"), "ab");
  EXPECT_EQ(t.sh.run("echo $? $pipestatus").out, "5 1 5\n");
  EXPECT_NE(take_hook_log(t.sh), "\n");
  t.sh.run("zle -Tr tc");
  int p[2];
  ASSERT_EQ(::pipe(p), 0);
  ASSERT_EQ(::write(p[1], "x\n", 2), 2);
  t.sh.run("h() { local l; read -r l <&$1; hooklog+=(h:$l); zle -F $1; false }; "
           "zle -F " + s::to_string(p[0]) + " h");
  t.sh.run("(exit 6)");
  t.type("");
  t.type("z");
  t.send("\r");
  EXPECT_EQ(t.finish(), "z");
  EXPECT_EQ(t.sh.run("echo $? $pipestatus").out, "6 6\n");
  EXPECT_EQ(take_hook_log(t.sh), "h:x\n");
  ::close(p[0]);
  ::close(p[1]);
}

// Files for expand-word, list-expand and spell-word.
struct WordRig : Rig {
  TempDir dir;
  test::InDir in{dir.path};
  explicit WordRig(int cols = 80) : Rig(cols) {
    auto rw = s::filesystem::perms::owner_read | s::filesystem::perms::owner_write;
    for (strv f : {"Makefile", "README.md", "alpha.txt", "alpha2.txt"}) dir.file(f, "", rw);
    s::filesystem::create_directory(dir.path / "subdir");
    sh.params.set_scalar("HOME", dir.path.string());
  }
};

// expand-word (^X*): the word's expansion, whatever it is (globs with
// NULL_GLOB); nothing to expand, a beep.
TEST(EditorM16c, ExpandWord) {
  WordRig t;
  str home = t.dir.path.string();
  EXPECT_EQ(t.line("echo al*\x18*\r"), "echo alpha.txt alpha2.txt ");
  EXPECT_EQ(t.line("echo al*.txt foo\x02\x02\x02\x02\x18*X\r"),
            "echo alpha.txt alpha2.txt X foo");
  EXPECT_EQ(t.line("echo $HOME\x18*\r"), "echo " + home);
  EXPECT_EQ(t.line("echo \"$HOME\"\x18*\r"), "echo " + home);
  EXPECT_EQ(t.line("echo $(echo a b)\x18*\r"), "echo a b ");
  EXPECT_EQ(t.line("echo {a,b}c\x18*\r"), "echo ac bc ");
  EXPECT_EQ(t.line("echo $[1+2]\x18*\r"), "echo 3");
  EXPECT_EQ(t.line("x=al*\x18*\r"), "x=alpha.txt alpha2.txt ");
  EXPECT_EQ(t.line("ls ~\x18*\r"), "ls " + home);
  for (strv w : {"echo foo", "echo zz*", "echo 'a b'", "echo $nosuch", "echo a\\ b"}) {
    t.raw.clear();
    EXPECT_EQ(t.line(str(w) + "\x18*\r"), w);
    EXPECT_NE(t.raw.find('\a'), str::npos) << w;
  }
}

// Under SH_GLOB the groups of a word's default are text, as where the
// program is parsed with it.
TEST(EditorM16c, ExpandWordOfADefaultUnderShGlob) {
  WordRig t;
  t.dir.file("ab", "", s::filesystem::perms::owner_read);
  t.dir.file("a1", "", s::filesystem::perms::owner_read);
  t.sh.run("emulate ksh");
  EXPECT_EQ(t.line("echo ${s:-@(ab|a1)}\x18*\r"), "echo @\\(ab\\|a1\\)");
}

// list-expand (^Xg): the expansion listed below the line, which stays.
TEST(EditorM16c, ListExpand) {
  WordRig t;
  t.type("echo al* foo\x02\x02\x02\x02\x18g");
  EXPECT_EQ(t.screen.row(0), "> echo al* foo");
  EXPECT_EQ(t.screen.row(1), "alpha.txt   alpha2.txt");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 10}));
  t.send("\r");
  EXPECT_EQ(t.finish(), "echo al* foo");
}

// spell-word (Esc-s): zsh's spckword on the word at the cursor, its
// quotes gone, the cursor after it: commands, functions, aliases and
// reserved words in command position, parameters after `$`, files
// (directory by directory) elsewhere; $CORRECT_IGNORE and
// $CORRECT_IGNORE_FILE leave names out.
TEST(EditorM16c, SpellWord) {
  WordRig t;
  t.sh.run("alias myalias=ls; myfunc() { :; }; _foo() { :; }; show() { hooklog+=($CURSOR) }; "
           "zle -N show; bindkey '^T' show");
  EXPECT_EQ(t.line("ehco\x1bs\r"), "echo");
  EXPECT_EQ(t.line("whiel\x1bs\r"), "while");
  EXPECT_EQ(t.line("myalais\x1bs\r"), "myalias");
  EXPECT_EQ(t.line("myfnuc\x1bs\r"), "myfunc");
  EXPECT_EQ(t.line("echo Makfile foo\x02\x02\x02\x02\x1bs\x14\r"), "echo Makefile foo");
  EXPECT_EQ(t.line("echo 'Makfile'\x1bs\x14\r"), "echo Makefile");
  EXPECT_EQ(t.line("echo READEM.md\x1bs\r"), "echo README.md");
  EXPECT_EQ(t.line("cd subdri\x1bs\r"), "cd subdir");
  EXPECT_EQ(t.line("echo ~/subdri/\x1bs\r"), "echo ~/subdir/");
  EXPECT_EQ(t.line("echo $HOME/subdri\x1bs\r"), "echo $HOME/subdir");
  EXPECT_EQ(t.line("echo $HOEM\x1bs\r"), "echo $HOME");
  EXPECT_EQ(t.line("ls /usr/bni\x1bs\r"), "ls /usr/bin");
  // Unchanged (a beep), but the quotes go all the same.
  EXPECT_EQ(t.line("echo 'hello'\x1bs\x14\r"), "echo hello");
  for (strv w : {"x", "echo -lal", "%ehco", "echo ${HOEM}", "echo $HOEM/subdri", "if"})
    EXPECT_EQ(t.line(str(w) + "\x1bs\r"), w);
  EXPECT_EQ(take_hook_log(t.sh), "13\n13\n10\n");
  t.sh.run("CORRECT_IGNORE='_*'; CORRECT_IGNORE_FILE='alpha*'");
  EXPECT_EQ(t.line("_fo\x1bs\r"), "_fo");
  EXPECT_EQ(t.line("echo alpah.txt\x1bs\r"), "echo alpah.txt");
}

// Vi `.`: a count given replaces the change's (for good), and a repeated
// operator takes it whatever its motion's; zsh's getvirange keeps
// mult1 * tmult as the change's count, so `3dw` is repeated as `9dw`.
// The insert a line starts with is a change too (`o` on an empty line),
// and a yank is one.
TEST(EditorM16c, ViRepeatWithItsOwnCount) {
  ViRig t;
  str az = "a b c d e f g h i j k l m n o p q r s t u v w x y z";
  EXPECT_EQ(t.line(az + "\x1b" "03dw.\r"), "m n o p q r s t u v w x y z");
  EXPECT_EQ(t.line(az + "\x1b" "02dw..\r"), "k l m n o p q r s t u v w x y z");
  EXPECT_EQ(t.line(az + "\x1b" "0d3w.\r"), "g h i j k l m n o p q r s t u v w x y z");
  EXPECT_EQ(t.line(az + "\x1b" "02d3w.\r"), "m n o p q r s t u v w x y z");
  EXPECT_EQ(t.line(az + "\x1b" "0d2w3..\r"), "i j k l m n o p q r s t u v w x y z");
  EXPECT_EQ(t.line("a b c d e f g h\x1b" "02dw3.\r"), "f g h");
  EXPECT_EQ(t.line("abcdefghijkl\x1b" "02x3..\r"), "ijkl");
  EXPECT_EQ(t.line("a b c d e f\x1b" "0cwZ\x1bw2.\r"), "Z Z d e f");
  // 2dd on one line fails: nothing to repeat but the line's insert.
  EXPECT_EQ(t.line("abc def\x1b" "02dd.\r"), "abc def\nabc def");
  EXPECT_EQ(t.line("abc\x1b" "03.\r"), "abc\nabc");
  EXPECT_EQ(t.line("aaaa bbbb\x1b" "0yw3.\r"), "aaaa bbbb");
  // A change in visual mode is the change `.` repeats (its keys, from the
  // operator on).
  str ah = "ab cd ef gh ij kl mn op";
  EXPECT_EQ(t.line(ah + "\x1b" "0vedw.\r"), " cd ef gh ij kl mn op");
  EXPECT_EQ(t.line(ah + "\x1b" "0vecQ\x1bw.\r"), "Q cd ef gh ij kl mn op");
  EXPECT_EQ(t.line(ah + "\x1b" "0ve~w.\r"), "AB Cd ef gh ij kl mn op");
  EXPECT_EQ(t.line(ah + "\x1b" "0veyw.\r"), ah);
  EXPECT_EQ(t.line("ab cd ef\x1b" "0vlld.\r"), "cd ef");
  // (On the line left empty, `.`'s operator runs its motion: the return.)
  EXPECT_EQ(t.line("ab\x1b" "0Vd.\r"), "");
  // zle-line-init going to vicmd: the line's opening insert is still
  // recorded, so no command is a change and `.` fails, until an insert
  // ends (then all those keys are the change, as in zsh).
  t.sh.run("zle-line-init() { BUFFER=abcdef; CURSOR=0; zle -K vicmd }; zle -N zle-line-init");
  EXPECT_EQ(t.line("dw.\r"), "");
  EXPECT_EQ(t.line("x\x1b.\r"), "bcdef");
  EXPECT_EQ(t.line("x.\r"), "bcdef");
  EXPECT_EQ(t.line("xiZ\x1b.\r"), "Zbcdef\nxiZ");
  t.sh.run("zle -D zle-line-init");
}

// aa / ia (select-a-shell-word, select-in-shell-word): the shell word at
// the cursor as the lexer reads it; `ia` without the blanks before it or
// the quotes (or $( ), ${ }, $' ') around it.
TEST(EditorM16c, ShellWordTextObjects) {
  ViRig t;
  EXPECT_EQ(t.line("echo 'a b' c\x1b" "0wwdaa\r"), "echo c");
  EXPECT_EQ(t.line("echo 'a b' c\x1b" "0wwdia\r"), "echo '' c");
  EXPECT_EQ(t.line("echo $(ls -l) x\x1b" "07ldaa\r"), "echo x");
  EXPECT_EQ(t.line("echo $(ls -l) x\x1b" "07ldia\r"), "echo $() x");
  EXPECT_EQ(t.line("echo a;b|c\x1b" "05ldaa\r"), "echo;b|c");
  EXPECT_EQ(t.line("echo a;b|c\x1b" "07ldaa\r"), "echo ab|c");
  EXPECT_EQ(t.line("echo \"x y\"z w\x1b" "07ldaa\r"), "echo w");
  EXPECT_EQ(t.line("echo  foo   bar\x1b" "05ldaa\r"), "echo   bar");
  EXPECT_EQ(t.line("echo  foo   bar\x1b" "05ldia\r"), "echo     bar");
  EXPECT_EQ(t.line("echo foo   \x1b$daa\r"), "echo foo   ");
  EXPECT_EQ(t.line("echo a\\ b c\x1b" "06ldaa\r"), "echo c");
  EXPECT_EQ(t.line("echo ${x:-a b} c\x1b" "08lcaaZ\x1b\r"), "echoZ c");
  EXPECT_EQ(t.line("a b c d\x1b" "04ld2aa\r"), "a d");
  EXPECT_EQ(t.line("echo (a|b) c\x1b" "07ldaa\r"), "echo c");
  EXPECT_EQ(t.line("x=1 (a|b) c\x1b" "06ldaa\r"), "x=1 (|b) c");
  EXPECT_EQ(t.line("echo `ls` c\x1b" "07lvaad\r"), "echo c");
  EXPECT_EQ(t.line("echo `ls` c\x1b" "07lviad\r"), "echo `` c");
  EXPECT_EQ(t.line("a b\x1b" "03daa\r"), "a b");
  // An array assignment's `name=(` is a word; after its `)` a `(` is a
  // group.  A `$(` not closed is a lexer error: no word.
  EXPECT_EQ(t.line("a=(1 2) b\x1b" "03ldaa\r"), "1 2) b");
  EXPECT_EQ(t.line("x=(a) y=(b) c\x1b" "09ldaa\r"), "x=(a) c");
  EXPECT_EQ(t.line("echo $(ls a\x1b" "daa\r"), "echo $(ls a");
  EXPECT_EQ(t.line("echo ${a\x1b" "daa\r"), "echo");
  // In emacs mode the region is the word.
  Rig e;
  e.sh.run("show() { hooklog+=(\"$CURSOR $MARK $REGION_ACTIVE\") }; zle -N show; "
           "bindkey '^T' show; bindkey '^Xa' select-a-shell-word; "
           "bindkey '^Xi' select-in-shell-word");
  EXPECT_EQ(e.line("echo foo bar\x02\x02\x18" "a\x14\r"), "echo foo bar");
  EXPECT_EQ(e.line("echo \"a b\" bar\x01\x06\x06\x06\x06\x06\x06\x06\x18i\x17\r"),
            "echo \"a \" bar");
  EXPECT_EQ(take_hook_log(e.sh), "12 8 1\n");
}

// zsh/zle's boot failing to set a read-only $zle_bracketed_paste is an
// error that ends the command line; a builtin it autoloads for doesn't
// run.
TEST(EditorM16c, ZleBootReadOnlyBracketedPaste) {
  Shell sh;
  auto r = sh.run("typeset -r zle_bracketed_paste=x; zmodload zsh/zle; echo $?; echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_NE(r.err.find("read-only variable: zle_bracketed_paste"), str::npos) << r.err;
  Shell sh2;
  r = sh2.run("typeset -r zle_bracketed_paste=x; bindkey -l >/dev/null; echo $?");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 1);
}


// ---- M16d: rendering, 16c's leftovers ---------------------------------------------

// The letters a-z over and over: a long line whose rows can be told apart.
str letters(s::size_t n) {
  str t;
  for (s::size_t i = 0; i < n; ++i) t += static_cast<char>('a' + i % 26);
  return t;
}

// Only what changed is written: a key in the middle of a long line costs
// a few bytes a row (characters inserted or deleted where the rest just
// moves), not the rest of the line.
TEST(EditorM16d, LongLineEditsWriteOnlyTheChanges) {
  Rig t(80, 24);
  str text = letters(1500);
  t.type(text + "\x01\x1b" "7\x1b" "5\x1b" "0\x06");
  auto check = [&](const str& now) {
    str line = "> " + now;
    for (int r = 0; r * 80 < static_cast<int>(line.size()); ++r)
      EXPECT_EQ(t.screen.row(r), line.substr(static_cast<s::size_t>(r) * 80, 80)) << r;
  };
  t.raw.clear();
  t.type("Q");
  str now = text;
  now.insert(750, "Q");
  check(now);
  EXPECT_LT(t.raw.size(), 300u) << t.raw.size();
  t.raw.clear();
  t.type("\x7f");   // deleted again
  check(text);
  EXPECT_LT(t.raw.size(), 300u) << t.raw.size();
  t.raw.clear();
  t.type("\x14");   // transposed: two characters
  now = text;
  s::swap(now[749], now[750]);
  check(now);
  EXPECT_LT(t.raw.size(), 40u) << t.raw.size();
  t.raw.clear();
  t.type("\x05");   // to the end: the cursor moves, nothing is written
  EXPECT_LT(t.raw.size(), 32u) << t.raw;
  t.send("\r");
  EXPECT_EQ(t.finish(), now);
}

// Wide characters move by their columns: inserted and deleted as two.
TEST(EditorM16d, WideCharactersEditedInPlace) {
  Rig t(30, 10);
  str wide;
  for (int i = 0; i < 20; ++i) wide += i % 2 ? "日" : "本";
  t.type(wide + "\x01\x06\x06\x06");
  t.type("x");
  // (Row 0: the prompt, 3 wide characters, the x and 10 more, the next
  // not fitting in the last column; row 1 the other 7.)
  EXPECT_EQ(t.screen.row(0), "> " + wide.substr(0, 9) + "x" + wide.substr(9, 30));
  EXPECT_EQ(t.screen.row(1), wide.substr(39));
  t.type("\x7f\x7f");
  EXPECT_EQ(t.screen.row(0), "> " + wide.substr(0, 6) + wide.substr(9, 36));
  EXPECT_EQ(t.screen.row(1), wide.substr(45));
  t.send("\r");
  EXPECT_EQ(t.finish(), wide.substr(0, 6) + wide.substr(9));
}

// A line taller than the terminal shows in a window around the cursor,
// with `>....` above and ` <....` below for what is left out (zsh's
// scrollwindow; the rows zsh 5.9 shows on an 8 x 40 terminal).
TEST(EditorM16d, LongLineShowsInAWindow) {
  Rig t(40, 8);
  str text = letters(500);
  t.type(text);
  EXPECT_EQ(t.screen.row(0), "> >....");
  for (int r = 1; r < 8; ++r)
    EXPECT_EQ(t.screen.row(r), text.substr(static_cast<s::size_t>(40 * (r + 5) - 2), 40)) << r;
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{7, 22}));
  t.type("\x01");
  EXPECT_EQ(t.screen.row(0), "> " + text.substr(0, 38));
  for (int r = 1; r < 7; ++r)
    EXPECT_EQ(t.screen.row(r), text.substr(static_cast<s::size_t>(40 * r - 2), 40)) << r;
  EXPECT_EQ(t.screen.row(7), text.substr(278, 33) + " <....");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 2}));
  t.send("\r");
  EXPECT_EQ(t.finish(), text);
}

// After the width changed, all is drawn again from the prompt's first row,
// up the rows as drawn (zsh's count: on a terminal that reflowed them a
// copy of the prompt may stay above, but no earlier output is cleared on
// one that didn't).
TEST(EditorM16d, WidthChangeRedrawsFromThePromptsFirstRow) {
  Rig t(60, 10);
  t.sh.params.set_scalar("PS1", "a-rather-long-first-line-of-the-prompt\n> ");
  t.type("abc");
  struct winsize ws{};
  ws.ws_row = 10;
  ws.ws_col = 25;
  ::ioctl(t.slave, TIOCSWINSZ, &ws);
  t.raw.clear();
  t.type("d");
  EXPECT_EQ(t.raw.find("\x1b[A\r\x1b[0m\x1b[27m\x1b[24m\x1b[J"), 0u) << t.raw;
  auto row1 = t.raw.find("a-rather-long-first-line-\r");
  EXPECT_NE(row1, str::npos) << t.raw;
  EXPECT_NE(t.raw.find("\nof-the-prompt\r", row1), str::npos) << t.raw;
  t.send("\r");
  EXPECT_EQ(t.finish(), "abcd");
}

// After the height changed, all is drawn again (zsh's resetneeded), up no
// further than the screen's top: the window is laid out for the new
// height, as zsh shows it.
TEST(EditorM16d, HeightChangeRedrawsTheWindow) {
  Rig t(20, 10);
  str text = letters(150);
  t.type(text);
  struct winsize ws{};
  ws.ws_row = 5;
  ws.ws_col = 20;
  ::ioctl(t.slave, TIOCSWINSZ, &ws);
  t.raw.clear();
  t.type("Q");
  EXPECT_EQ(t.raw.find("\x1b[4A\r\x1b[0m\x1b[27m\x1b[24m\x1b[J"), 0u) << t.raw;
  t.type("\x01");
  // (The rig's screen keeps its 10 rows: the redraw starts on row 3.)
  text += "Q";
  EXPECT_EQ(t.screen.row(3), "> " + text.substr(0, 18));
  for (int r = 1; r < 4; ++r)
    EXPECT_EQ(t.screen.row(3 + r), text.substr(static_cast<s::size_t>(20 * r - 2), 20)) << r;
  EXPECT_EQ(t.screen.row(7), text.substr(78, 13) + " <....");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{3, 2}));
  t.send("\r");
  EXPECT_EQ(t.finish(), text);
}

// With RPROMPT, a key typed changes one blank before it: one byte or so.
TEST(EditorM16d, RightPromptCostsLittlePerKey) {
  Rig t(30, 10);
  t.sh.params.set_scalar("RPROMPT", "<rp>");
  t.type("");
  t.raw.clear();
  t.type("abcdefghijklmnopqrstu");
  EXPECT_EQ(t.screen.row(0), "> abcdefghijklmnopqrstu  <rp>");
  EXPECT_LT(t.raw.size(), 50u) << t.raw;
  t.send("\r");
  EXPECT_EQ(t.finish(), "abcdefghijklmnopqrstu");
}

// A tab that reaches the margin goes to the next row, with no blanks
// (zsh's zrefresh).
TEST(EditorM16d, TabAtTheMarginWraps) {
  Rig t(20, 10);
  t.type("a\x16\tXX\x16\tb\x16\tc\x16\x01" "d");
  EXPECT_EQ(t.screen.row(0), "> a     XX      b");
  EXPECT_EQ(t.screen.row(1), "c^Ad");
  t.send("\r");
  EXPECT_EQ(t.finish(), "a\tXX\tb\tc\x01" "d");
}

// zle -M: a message wider than the terminal wraps (zsh's showmsg).
TEST(EditorM16d, LongMessageWraps) {
  Rig t(20, 10);
  t.sh.run("m() { zle -M 0123456789012345678901234567890123456789abcdef }; zle -N m; "
           "bindkey '^T' m");
  t.type("ab\x14");
  EXPECT_EQ(t.screen.row(1), "01234567890123456789");
  EXPECT_EQ(t.screen.row(2), "01234567890123456789");
  EXPECT_EQ(t.screen.row(3), "abcdef");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 4}));
  t.send("\r");
  EXPECT_EQ(t.finish(), "ab");
}

// %G: a column of width for what %{…%} writes (zsh's Nularg); %N{ is
// %{%NG.
TEST(EditorM16d, PromptGlitch) {
  Shell sh;
  PromptRenderer p{sh.params, sh.opts};
  str e = p.expand("%{XY%2G%}> ");
  EXPECT_EQ(PromptRenderer::visual_width(e), 4);
  EXPECT_EQ(PromptRenderer::strip_markers(e), "XY> ");
  EXPECT_EQ(PromptRenderer::visual_width(p.expand("a%Gb")), 3);
  EXPECT_EQ(PromptRenderer::strip_markers(p.expand("a%Gb")), "ab");
  EXPECT_EQ(PromptRenderer::visual_width(p.expand("%3{abc%}x")), 4);
  EXPECT_EQ(p.render("%{X%G%}y"), "Xy");
  Rig t;
  t.sh.params.set_scalar("PS1", "%{XY%2G%}> ");
  t.type("ab\x01");
  EXPECT_EQ(t.screen.row(0), "XY> ab");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 4}));
  t.send("\r");
  EXPECT_EQ(t.finish(), "ab");
}

// 16c review: an operator on an empty line runs its motion all the same
// (zsh's getvirange), so a return accepts the line; `a+=(` is an array
// assignment's word too.
TEST(EditorM16d, ViOperatorOnAnEmptyLine) {
  ViRig t;
  EXPECT_EQ(t.line("ab\x1b" "dd" "d\r"), "");
  EXPECT_EQ(t.line("ab cd ef\x1b" "0Vd.\r"), "");
  EXPECT_EQ(t.line("a+=(1 2) b\x1b" "0daa\r"), "1 2) b");
  EXPECT_EQ(t.line("x+=(1) y\x1b" "0wwdaa\r"), "1) y");
  // A motion that went to another history line or changed the line is
  // none: both are put back (zsh's getvirange).  (zsh 5.9 puts back its
  // lastline, which can be the line before: `d^P` there gives `q: hist`.)
  t.hist.add(": hist");
  EXPECT_EQ(t.line("\x1b" "dGiq\r"), "q");
  EXPECT_EQ(t.line("\x1b" "d\x10iq\r"), "q");
  EXPECT_EQ(t.line("ab cd\x1b" "0dGiq\r"), "qab cd");
}

// Visual `r` replaces the region's characters (zsh's vireplacechars); a
// return replaces them all with one newline; with too few characters no
// key is read.
TEST(EditorM16d, ViReplaceChars) {
  ViRig t;
  EXPECT_EQ(t.line("abc def\x1b" "0verZ\r"), "ZZZ def");
  EXPECT_EQ(t.line("abc def\x1b" "0verZiY\r"), "ZZYZ def");
  EXPECT_EQ(t.line("abc def\x1b" "0Vrx\r"), "xxxxxxx");
  EXPECT_EQ(t.line("abcdef\x1b" "03r\riX\r"), "\nXdef");
  EXPECT_EQ(t.line("abcdef\x1b" "0r\riX\r"), "\nXbcdef");
  EXPECT_EQ(t.line("abc\x1b" "$3rXiY\r"), "aYc");
}

// With zle-line-init going to vicmd (no vi-cmd-mode), each command is an
// undo step of its own (zsh merges an insert's changes only there).
// (`cwQ<Esc>w.` gives zsh 5.9 an empty line, from getvirange comparing
// against a stale lastline: not copied.)
TEST(EditorM16d, UndoAfterAHookSelectsVicmd) {
  ViRig t;
  t.sh.run("zle-line-init() { BUFFER=abcdef; CURSOR=0; zle -K vicmd }; zle -N zle-line-init");
  EXPECT_EQ(t.line("xxu\r"), "bcdef");
  EXPECT_EQ(t.line("xu\r"), "");
  EXPECT_EQ(t.line("xxuu\r"), "");
  EXPECT_EQ(t.line("xiZ\x1bu\r"), "bcdef");
  EXPECT_EQ(t.line("xiZ\x1bxuu\r"), "bcdef");
  t.sh.run("zle -D zle-line-init");
  EXPECT_EQ(t.line("abc\x1bxiZY\x1bxuu\r"), "ab");
  EXPECT_EQ(t.line("abc def\x1b" "0cwXY\x1buu\r"), "");
}

// `aa` / `ia` in `for ((…))` (zsh's lexer: `((`, each part with its `;`,
// the last with `))`), and a newline that ends the range is left out
// (getvirange).
TEST(EditorM16d, ShellWordsInForAndAcrossNewlines) {
  ViRig t;
  str f = "for ((i=0;i<3;i++)) do x; done\x1b";
  EXPECT_EQ(t.line(f + "0wdaa\r"), "fori=0;i<3;i++)) do x; done");
  EXPECT_EQ(t.line(f + "0wwwdaa\r"), "for ((i<3;i++)) do x; done");
  EXPECT_EQ(t.line(f + "0f<daa\r"), "for ((i=0;i++)) do x; done");
  EXPECT_EQ(t.line(f + "0f+daa\r"), "for ((i=0;i<3; do x; done");
  EXPECT_EQ(t.line(f + "0f;dia\r"), "for ((i<3;i++)) do x; done");
  EXPECT_EQ(t.line(f + "0fddaa\r"), "for ((i=0;i<3;i++)) x; done");
  EXPECT_EQ(t.line("for (( i = 0 ; i < 3 ; i++ )) do x; done\x1b" "0f<daa\r"),
            "for (( i = 0 ; i++ )) do x; done");
  EXPECT_EQ(t.line("echo a\x16\nb c\x1b" "0daa\r"), "echo a\nb c");
  EXPECT_EQ(t.line("echo a\x16\nb c\x1b" "0wdaa\r"), "echo a\nb");
  EXPECT_EQ(t.line("echo a;\x16\nb\x1b" "0daa\r"), "echo a;\nb");
  EXPECT_EQ(t.line("echo a\x16\nbb c\x1b" "0ldaa\r"), "echo a\n c");
}

// History references are expanded before completion and expansion
// (zsh's docomplete calls doexpandhist), the cursor staying with its
// text; expand-history fails when nothing changed.
TEST(EditorM16d, HistoryExpandedBeforeCompletion) {
  WordRig t;
  t.hist.add("echo foo");
  EXPECT_EQ(t.line("echo !!\t\r"), "echo echo foo");
  EXPECT_EQ(t.line("echo !!:1x\x18*\r"), "echo foox");
  EXPECT_EQ(t.line("echo !$\x18gZ\r"), "echo fooZ");
  EXPECT_EQ(t.line("echo !-1 zz\x02\x02\x02\x1bsQ\r"), "echo echo fooQ zz");
  EXPECT_EQ(t.line("echo !! \x01\x06\x06\x18*Q\r"), "ecQho echo foo ");
  EXPECT_EQ(t.line("echo !-1 zz\x02\x02\x02\x1b!Q\r"), "echo echo fooQ zz");
  // In a reference: back by what the length changed, not before it.
  t.hist.add("echo one two");
  str in = "echo !!:1 x\x01\x06\x06\x06\x06\x06";
  EXPECT_EQ(t.line(in + "\x06\x1b!Q\r"), "echo Qone x");
  EXPECT_EQ(t.line(in + "\x06\x06\x06\x1b!Q\r"), "echo onQe x");
  EXPECT_EQ(t.line("echo !-1:2 x\x01\x06\x06\x06\x06\x06\x06\x06\x06\x06\x1b!Q\r"),
            "echo twQo x");
  t.sh.run("w() { zle expand-history; hooklog+=($?) }; zle -N w; bindkey '^T' w");
  EXPECT_EQ(t.line("echo bar\x14\r"), "echo bar");
  EXPECT_EQ(t.line("echo !!\x14\r"), "echo echo one two");
  EXPECT_EQ(take_hook_log(t.sh), "1\n0\n");
}

// list-expand's listing (zsh's listlist) is written once below the line
// and left there: not drawn again (after ^L), nor cleared but by text
// written over it; accepting the line clears it.
TEST(EditorM16d, ListExpandListingIsLeftOnTheScreen) {
  WordRig t;
  t.type("echo al*\x18g");
  EXPECT_EQ(t.screen.row(1), "alpha.txt   alpha2.txt");
  t.type("\x0c");
  EXPECT_EQ(t.screen.row(0), "> echo al*");
  EXPECT_EQ(t.screen.row(1), "");
  t.type("\x18g" "x");
  EXPECT_EQ(t.screen.row(1), "alpha.txt   alpha2.txt");
  EXPECT_EQ(t.screen.row(0), "> echo al*x");
  t.send("\r");
  EXPECT_EQ(t.finish(), "echo al*x");
  EXPECT_EQ(t.screen.row(1), "");
}

// A row the line used and gave back is cleared, the rows of a listing
// left below it stay (zsh clears only the rows it used).
TEST(EditorM16d, ListExpandRowsBelowAShrunkLineStay) {
  WordRig t(20);
  t.type("echo *\x18g");
  EXPECT_EQ(t.screen.row(1), "Makefile");
  EXPECT_EQ(t.screen.row(2), "README.md");
  t.type("xxxxxxxxxxxxxx");
  EXPECT_EQ(t.screen.row(1), "xx");
  t.type("\x7f\x7f\x7f\x7f");
  EXPECT_EQ(t.screen.row(1), "");
  EXPECT_EQ(t.screen.row(2), "README.md");
  t.send("\r");
  EXPECT_EQ(t.finish(), "echo *xxxxxxxxxx");
}

// insert-last-word goes on to the line before while the word it put is
// still just before the cursor, whatever ran in between.
TEST(EditorM16d, InsertLastWordAfterOtherWidgets) {
  Rig t;
  t.hist.add(": a b");
  t.hist.add(": c d");
  EXPECT_EQ(t.line("\x1b.\x02\x06\x1b.\r"), "b");
  EXPECT_EQ(t.line("zz \x1b.\x01\x05\x1b.\r"), "zz b");
  EXPECT_EQ(t.line("\x1b.x\x7f\x1b.\r"), "b");
  EXPECT_EQ(t.line("\x1b.\x01\x1b.\r"), "dd");
}

// A completion widget's status is its function's when that isn't 0
// (zsh's completecall), else the completion's.
TEST(EditorM16d, CompletionWidgetStatusIsTheFunctions) {
  Rig t;
  t.sh.run("f1() { compadd foo; return 1 }; f2() { compadd foo }; f3() { return 1 }; "
           "zle -C c1 complete-word f1; zle -C c2 complete-word f2; "
           "zle -C c3 complete-word f3; "
           "w() { zle c1; hooklog+=($?); zle c2; hooklog+=($?); zle c3; hooklog+=($?) }; "
           "zle -N w; bindkey '^T' w");
  EXPECT_EQ(t.line("echo \x14\r"), "echo foo foo");
  EXPECT_EQ(take_hook_log(t.sh), "1\n0\n1\n");
  // Any status, and a user widget's too.
  t.sh.run("f4() { return 3 }; f5() { compadd bar; return 2 }; u3() { return 3 }; "
           "zle -C c4 complete-word f4; zle -C c5 complete-word f5; zle -N u3; "
           "w() { zle c4; hooklog+=($?); zle c5; hooklog+=($?); zle u3; hooklog+=($?) }");
  EXPECT_EQ(t.line("echo \x14\r"), "echo bar");
  EXPECT_EQ(take_hook_log(t.sh), "3\n2\n3\n");
}

// The mark starts at the line's start (zsh's zleread), so the region
// widgets work before one is set.
TEST(EditorM16d, MarkStartsAtTheLinesStart) {
  Rig t;
  EXPECT_EQ(t.line("xyc\x02\x1b\"\r"), "'xy'c");
  EXPECT_EQ(t.line("abc\x02\x18\x18x\r"), "xabc");
  EXPECT_EQ(t.line("abc def\x02\x02\x1bw\x05\x19\r"), "abc defabc d");
}

// ---- M16e: 16d's leftovers, syntax highlighting, autosuggestions ------------

// The cursor goes left with backspaces while they are shorter than the
// counted move (zsh's tcmultout: up to 7), to the row's start with a
// return; right always counted.
TEST(EditorM16e, CursorMovesLeftAsZshDoes) {
  Rig t;
  t.type("aaaaaaa bbbbbbb cccccc dddddddd");
  t.raw.clear();
  t.type("\x1b" "b");
  EXPECT_EQ(t.raw, "\x1b[8D");
  t.raw.clear();
  t.type("\x1b" "b");
  EXPECT_EQ(t.raw, "\b\b\b\b\b\b\b");
  t.raw.clear();
  t.type("\x1b" "b");
  EXPECT_EQ(t.raw, "\x1b[8D");
  t.raw.clear();
  t.type("\x1b" "f");
  EXPECT_EQ(t.raw, "\x1b[8C");
  t.raw.clear();
  t.type("\x02");
  EXPECT_EQ(t.raw, "\b");
  t.send("\r");
  EXPECT_EQ(t.finish(), "aaaaaaa bbbbbbb cccccc dddddddd");
  // Up one row is `\e[A`, as zsh's cuu1.
  t.type("a\x16\nb\x16\nc");
  t.raw.clear();
  t.type("\x10");
  EXPECT_EQ(t.raw, "\x1b[A");
  t.send("\r");
  t.finish();
}

// list-expand's columns are zsh's listlist's: (width + 2) / (longest + 2),
// the last needing no blanks after it.
TEST(EditorM16e, ListExpandFitsZshsColumns) {
  Rig t(20);
  t.type("echo {aaaaaaaaa,bbbbbbbbb,ccccccccc}\x18g");
  EXPECT_EQ(t.screen.row(2), "aaaaaaaaa  ccccccccc");
  EXPECT_EQ(t.screen.row(3), "bbbbbbbbb");
  t.send("\r");
  t.finish();
}

// zsh's do_ambiguous: under LIST_BEEP, matches left ambiguous fail
// (status 1, the bell), unless LIST_AMBIGUOUS took the prefix that went
// in; a menu started fails too.
TEST(EditorM16e, AmbiguousCompletionFails) {
  WordRig t;
  t.sh.run("w() { zle complete-word; hooklog+=($?) }; zle -N w; bindkey '^T' w");
  EXPECT_EQ(t.line("ls al\x14\x14\r"), "ls alpha");
  EXPECT_EQ(take_hook_log(t.sh), "0\n1\n");
  EXPECT_EQ(t.line("ls READ\x14\r"), "ls README.md");
  EXPECT_EQ(take_hook_log(t.sh), "0\n");
  t.type("ls al\t\t");
  EXPECT_NE(t.raw.find('\a'), str::npos) << t.raw;
  t.send("\r");
  t.finish();
  t.sh.run("unsetopt listbeep");
  EXPECT_EQ(t.line("ls al\x14\x14\r"), "ls alpha");
  EXPECT_EQ(take_hook_log(t.sh), "0\n0\n");
  t.sh.run("setopt listbeep menucomplete");
  EXPECT_EQ(t.line("ls al\x14\r"), "ls alpha.txt");
  EXPECT_EQ(take_hook_log(t.sh), "1\n");
}

namespace {

// The shell's answers for the highlighter, without a shell.
SyntaxEnv test_env(const OptionState* opts) {
  SyntaxEnv env;
  env.command_kind = [](const str& w) {
    return w == "echo" or w == "cd" ? Syn::Builtin
         : w == "ls" or w == "grep" ? Syn::Command
         : w == "noglob"            ? Syn::Precommand
                                    : Syn::UnknownToken;
  };
  env.global_alias = [](const str& w) { return w == "G"; };
  env.path_kind = [](const str& w, bool) { return w == "/tmp" ? Syn::Path : Syn::Default; };
  env.opts = opts;
  return env;
}

str spans_text(strv text, const vec<SynSpan>& spans) {
  str out;
  for (const auto& sp : spans)
    out += str(syn_key(sp.kind)) + ":" + str(text.substr(sp.start, sp.end - sp.start)) + "\n";
  return out;
}

}  // namespace

// The highlighter's kinds, zsh-syntax-highlighting's main highlighter's.
TEST(EditorM16e, SyntaxKinds) {
  OptionState opts;
  SyntaxEnv env = test_env(&opts);
  SyntaxHighlighter h;
  auto kinds = [&](strv text) {
    h.reset();
    return spans_text(text, h.highlight(text, env));
  };
  EXPECT_EQ(kinds("echo 'a' \"b $x \\\" `c`\" $'d\\n' | nosuch -v --long /tmp G"),
            "builtin:echo\n"
            "single-quoted-argument:'a'\n"
            "double-quoted-argument:\"b $x \\\" `c`\"\n"
            "dollar-double-quoted-argument:$x\n"
            "back-double-quoted-argument:\\\"\n"
            "back-quoted-argument:`c`\n"
            "back-quoted-argument-delimiter:`\n"
            "back-quoted-argument-delimiter:`\n"
            "dollar-quoted-argument:$'d\\n'\n"
            "back-dollar-quoted-argument:\\n\n"
            "commandseparator:|\n"
            "unknown-token:nosuch\n"
            "single-hyphen-option:-v\n"
            "double-hyphen-option:--long\n"
            "path:/tmp\n"
            "global-alias:G\n");
  EXPECT_EQ(kinds("if x=1 ls *.c; then noglob grep a >out; fi"),
            "reserved-word:if\n"
            "assign:x=1\n"
            "command:ls\n"
            "globbing:*.c\n"
            "commandseparator:;\n"
            "reserved-word:then\n"
            "precommand:noglob\n"
            "command:grep\n"
            "redirection:>\n"
            "commandseparator:;\n"
            "reserved-word:fi\n");
  EXPECT_EQ(kinds("echo $(ls 'x') <(grep y) $((1+2)) !!; [[ -n a ]] && f() { ls }"),
            "builtin:echo\n"
            "command-substitution-delimiter:$(\n"
            "command:ls\n"
            "single-quoted-argument:'x'\n"
            "command-substitution-delimiter:)\n"
            "process-substitution-delimiter:<(\n"
            "command:grep\n"
            "process-substitution-delimiter:)\n"
            "arithmetic-expansion:$((1+2))\n"
            "history-expansion:!!\n"
            "commandseparator:;\n"
            "reserved-word:[[\n"
            "single-hyphen-option:-n\n"
            "reserved-word:]]\n"
            "commandseparator:&&\n"
            "function:f\n"
            "reserved-word:(\n"
            "reserved-word:)\n"
            "reserved-word:{\n"
            "command:ls\n"
            "reserved-word:}\n");
  EXPECT_EQ(kinds("for i in a b; do echo \"x"),
            "reserved-word:for\n"
            "reserved-word:in\n"
            "commandseparator:;\n"
            "reserved-word:do\n"
            "builtin:echo\n"
            "double-quoted-argument-unclosed:\"x\n");
  EXPECT_EQ(kinds("for ((i=0;i<3;i++)) echo $i"),
            "reserved-word:for\nreserved-word:((\nreserved-word:))\nbuiltin:echo\n");
  EXPECT_EQ(kinds("for (( i = 0; i < 3; i++ )) do echo $i; done"),
            "reserved-word:for\n"
            "reserved-word:((\n"
            "reserved-word:))\n"
            "reserved-word:do\n"
            "builtin:echo\n"
            "commandseparator:;\n"
            "reserved-word:done\n");
  // `for x (…) cmd`, `foreach`; a case arm's pattern in parentheses and
  // its `|`.
  EXPECT_EQ(kinds("for i (a b) echo $i"),
            "reserved-word:for\nreserved-word:(\nreserved-word:)\nbuiltin:echo\n");
  EXPECT_EQ(kinds("for i ( a ) echo"),
            "reserved-word:for\nreserved-word:(\nreserved-word:)\nbuiltin:echo\n");
  EXPECT_EQ(kinds("foreach x (a) echo; end"),
            "reserved-word:foreach\nreserved-word:(\nreserved-word:)\nbuiltin:echo\n"
            "commandseparator:;\nreserved-word:end\n");
  EXPECT_EQ(kinds("for i (a); do ls; done"),
            "reserved-word:for\nreserved-word:(\nreserved-word:)\ncommandseparator:;\n"
            "reserved-word:do\ncommand:ls\ncommandseparator:;\nreserved-word:done\n");
  EXPECT_EQ(kinds("case $x in (a|b) ls;; esac"),
            "reserved-word:case\nreserved-word:in\nreserved-word:(\nreserved-word:)\n"
            "command:ls\ncommandseparator:;;\nreserved-word:esac\n");
  EXPECT_EQ(kinds("case $x in (a) echo;; (b) ls;; esac"),
            "reserved-word:case\nreserved-word:in\nreserved-word:(\nreserved-word:)\n"
            "builtin:echo\ncommandseparator:;;\nreserved-word:(\nreserved-word:)\n"
            "command:ls\ncommandseparator:;;\nreserved-word:esac\n");
  EXPECT_EQ(kinds("case $x in a|b) ls;; esac"),
            "reserved-word:case\nreserved-word:in\nreserved-word:)\ncommand:ls\n"
            "commandseparator:;;\nreserved-word:esac\n");
  EXPECT_EQ(kinds("echo a # b"), "builtin:echo\n");
  opts.set(OPT_INTERACTIVECOMMENTS);
  EXPECT_EQ(kinds("echo a # b\nls"), "builtin:echo\ncomment:# b\ncommand:ls\n");
}

// Read again only from the command the change is in, the spans the same as
// reading the whole line: across inserts and deletes in the middle, and
// quotes opened and closed.
TEST(EditorM16e, SyntaxStaysRightAcrossEdits) {
  OptionState opts;
  SyntaxEnv env = test_env(&opts);
  str line;
  for (int i = 0; i < 40; ++i) line += "echo 'a b' \"$x\" | grep -v c; ls /tmp && nosuch x; ";
  SyntaxHighlighter inc;
  inc.highlight(line, env);
  auto check = [&](const str& text) {
    SyntaxHighlighter full;
    EXPECT_EQ(spans_text(text, inc.highlight(text, env)),
              spans_text(text, full.highlight(text, env)));
  };
  str t = line;
  // A key in the middle: read from the command it is in.
  s::size_t mid = t.size() / 2;
  t.insert(mid, "x");
  check(t);
  EXPECT_GT(inc.last_scan_from(), mid - 60);
  EXPECT_LE(inc.last_scan_from(), mid);
  EXPECT_GT(inc.last_scan_end(), mid);
  EXPECT_LT(inc.last_scan_end(), mid + 60);
  // An open quote colours the rest; closing it puts it back.
  t.insert(mid, "'");
  check(t);
  EXPECT_EQ(inc.spans().back().kind, Syn::SingleQuotedArgumentUnclosed);
  t.insert(mid + 5, "'");
  check(t);
  t.erase(mid + 5, 1);
  check(t);
  t.erase(mid, 2);
  check(t);
  EXPECT_EQ(t, line);
  // A separator typed or deleted (`;` becoming `;;`), a word changed into
  // a reserved one, at the start and the end.
  for (auto [at, text] : {s::pair<s::size_t, strv>{t.find(';'), ";"}, {0, "if "},
                          {t.size(), "ec"}, {t.size(), "ho \"x"}, {5, "$("}})
    {
      t.insert(at, text);
      check(t);
    }
  while (not t.empty()) {
    t.erase(t.size() / 3, s::min<s::size_t>(7, t.size()));
    check(t);
  }
  // Pieces that change how the rest reads, typed and deleted here and
  // there (a fixed sequence).
  t = line.substr(0, 600);
  inc.highlight(t, env);
  const strv pieces[] = {"'", "\"", ";", "|", "(", ")", "\n", "<<E\n", "E\n", "$(", "`",
                         "[[ ", " ]]", "if ", "for i in ", "do ", "#", "\\", "{ ", "} "};
  unsigned seed = 12345;
  for (int i = 0; i < 300; ++i) {
    seed = seed * 1103515245 + 12345;
    s::size_t at = (seed >> 8) % (t.size() + 1);
    if (i % 3 == 2 and t.size() > 10) {
      t.erase(at, s::min<s::size_t>((seed >> 4) % 4 + 1, t.size() - at));
    } else {
      t.insert(at, pieces[(seed >> 16) % (sizeof pieces / sizeof pieces[0])]);
    }
    check(t);
  }
  opts.set(OPT_INTERACTIVECOMMENTS);
  for (int i = 0; i < 100; ++i) {
    seed = seed * 1103515245 + 12345;
    s::size_t at = (seed >> 8) % (t.size() + 1);
    t.insert(at, pieces[(seed >> 16) % (sizeof pieces / sizeof pieces[0])]);
    inc.reset();
    inc.highlight(t, env);
    t.erase(at, 1);
    check(t);
  }
}

// Off by default: no entries in $region_highlight, nothing suggested.
TEST(EditorM16e, OffByDefault) {
  Rig t;
  t.hist.add("echo hello");
  t.sh.run("w() { hooklog+=(\"${#region_highlight}:$POSTDISPLAY\") }; zle -N w; "
           "bindkey '^T' w");
  EXPECT_EQ(t.line("echo h\x14\r"), "echo h");
  EXPECT_EQ(take_hook_log(t.sh), "0:\n");
  EXPECT_EQ(t.screen.row(0), "> echo h");
  EXPECT_EQ(t.sh.run("zle -la autosuggest-accept").rc, 1);
}

// jfsh/highlight: $region_highlight entries tagged memo=jfsh-highlight,
// before the others, kept right as the line changes; the user's entries
// and hooks are left alone.
TEST(EditorM16e, HighlightThroughRegionHighlight) {
  Rig t;
  ASSERT_EQ(t.sh.run("zmodload jfsh/highlight").rc, 0);
  t.sh.run("w() { hooklog+=(\"${(j:|:)region_highlight}\") }; zle -N w; bindkey '^T' w");
  EXPECT_EQ(t.line("echo 'a'\x14\r"),
            "echo 'a'");
  EXPECT_EQ(take_hook_log(t.sh),
            "0 4 fg=green memo=jfsh-highlight|5 8 fg=yellow memo=jfsh-highlight\n");
  // An edit in the middle: the quote opened takes the rest, then closed.
  EXPECT_EQ(t.line("echo a -b\x02\x02\x02\x02'\x14\x06'\x14\x01\x04\x14\r"), "cho 'a' -b");
  EXPECT_EQ(take_hook_log(t.sh),
            "0 4 fg=green memo=jfsh-highlight|5 10 fg=yellow memo=jfsh-highlight\n"
            "0 4 fg=green memo=jfsh-highlight|5 8 fg=yellow memo=jfsh-highlight\n"
            "0 3 fg=red,bold memo=jfsh-highlight|4 7 fg=yellow memo=jfsh-highlight\n");
  // The user's styles; a hook's entries after ours (moving with the text
  // typed after them, as zsh's do).
  t.sh.run("ZSH_HIGHLIGHT_STYLES[builtin]=bold; ZSH_HIGHLIGHT_STYLES[single-quoted-argument]=none; "
           "zle-line-pre-redraw() { (( added++ )) || region_highlight+=('0 1 underline') }; "
           "zle -N zle-line-pre-redraw");
  EXPECT_EQ(t.line("echo 'a'\x14\r"), "echo 'a'");
  EXPECT_EQ(take_hook_log(t.sh), "0 4 bold memo=jfsh-highlight|0 8 underline\n");
  t.sh.run("unfunction zle-line-pre-redraw; zle -D zle-line-pre-redraw");
  // Multibyte: characters, not bytes.
  EXPECT_EQ(t.line("echo é 'x'\x14\r"), "echo é 'x'");
  EXPECT_EQ(take_hook_log(t.sh), "0 4 bold memo=jfsh-highlight\n");
  t.sh.run("ZSH_HIGHLIGHT_STYLES[single-quoted-argument]=fg=yellow");
  EXPECT_EQ(t.line("echo é 'x'\x14\r"), "echo é 'x'");
  EXPECT_EQ(take_hook_log(t.sh),
            "0 4 bold memo=jfsh-highlight|7 10 fg=yellow memo=jfsh-highlight\n");
  // Unloaded: the entries go.
  ASSERT_EQ(t.sh.run("zmodload -u jfsh/highlight").rc, 0);
  EXPECT_EQ(t.line("echo 'a'\x14\r"), "echo 'a'");
  EXPECT_EQ(take_hook_log(t.sh), "\n");
}

// A continuation line is read after the lines before it ($PREBUFFER): an
// open quote goes on.
TEST(EditorM16e, HighlightContinuationLine) {
  Rig t;
  ASSERT_EQ(t.sh.run("zmodload jfsh/highlight").rc, 0);
  t.sh.run("w() { hooklog+=(\"${(j:|:)region_highlight}\") }; zle -N w; bindkey '^T' w");
  t.ed->set_prebuffer("echo 'a\n");
  t.start(true);
  t.send("b' -c\x14\r");
  EXPECT_EQ(t.finish(), "b' -c");
  t.ed->set_prebuffer({});
  EXPECT_EQ(take_hook_log(t.sh), "0 2 fg=yellow memo=jfsh-highlight\n");
}

// jfsh/autosuggest: the newest history line starting with the buffer,
// after it in $POSTDISPLAY (fg=8); forward-char or end-of-line at the end
// takes it, forward-word part of it; nothing of it is left after Enter.
TEST(EditorM16e, AutosuggestFromHistory) {
  Rig t;
  t.hist.add("git status --short");
  t.hist.add("git commit -m x");
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest").rc, 0);
  t.sh.run("w() { hooklog+=(\"${(j:|:)region_highlight}\") }; zle -N w; "
           "bindkey '^T' w; bindkey '^X^T' autosuggest-fetch");
  t.type("git");
  EXPECT_EQ(t.screen.row(0), "> git commit -m x");
  EXPECT_EQ(t.ed->suggestion(), " commit -m x");
  EXPECT_EQ(t.screen.cursor(), (s::pair<int, int>{0, 5}));
  t.type(" s");
  EXPECT_EQ(t.screen.row(0), "> git status --short");
  // Typed as it goes: the rest stays.
  t.type("t");
  EXPECT_EQ(t.ed->suggestion(), "atus --short");
  // Enter: the line as typed, the suggestion gone from the screen.
  t.send("\r");
  EXPECT_EQ(t.finish(), "git st");
  EXPECT_EQ(t.screen.row(0), "> git st");
  // Accepting it.
  EXPECT_EQ(t.line("git s\x06\r"), "git status --short");
  EXPECT_EQ(t.line("git s\x05\r"), "git status --short");
  // Not in the middle of the line.
  EXPECT_EQ(t.line("git s\x02\x05\r"), "git s");
  // forward-word: up to the end of the word moved over.
  EXPECT_EQ(t.line("git c\x1b" "f\r"), "git commit ");
  t.type("git c\x1b" "f");
  EXPECT_EQ(t.ed->suggestion(), "-m x");
  // The suggestion's entry: after the buffer, fg=8.
  t.type("\x18\x14\x14");
  t.send("\r");
  EXPECT_EQ(t.finish(), "git commit ");
  EXPECT_EQ(take_hook_log(t.sh), "11 15 fg=8 memo=jfsh-autosuggest\n");
  // Undo takes back what was accepted.
  EXPECT_EQ(t.line("git s\x05\x1f\r"), "git s");
  // up-line-or-history clears it; an empty buffer has none.
  t.type("git");
  t.type("\x10");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("\x15");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\r");
  t.finish();
  // History unchanged by it.
  EXPECT_EQ(t.hist.entries().back().text, "git commit -m x");
}

// $ZSH_AUTOSUGGEST_STRATEGY in order; $ZSH_AUTOSUGGEST_BUFFER_MAX_SIZE;
// the widget lists; autosuggest-disable and -enable.
TEST(EditorM16e, AutosuggestStrategiesAndSettings) {
  WordRig t;
  t.hist.add("ls Makefile");
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest").rc, 0);
  t.type("ls REA");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\r");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_STRATEGY=(history completion)");
  t.type("ls REA");
  EXPECT_EQ(t.ed->suggestion(), "DME.md");
  t.type("\x15ls M");
  EXPECT_EQ(t.ed->suggestion(), "akefile");
  t.send("\r");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_STRATEGY=(completion history)");
  t.type("ls al");
  EXPECT_EQ(t.ed->suggestion(), "pha.txt");
  t.send("\r");
  t.finish();
  // (Typing along a suggestion keeps it whatever the size, as
  // zsh-autosuggestions'.)
  t.sh.run("ZSH_AUTOSUGGEST_STRATEGY=(history); ZSH_AUTOSUGGEST_BUFFER_MAX_SIZE=3");
  t.type("ls MQ\x7f");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\r");
  t.finish();
  t.sh.run("unset ZSH_AUTOSUGGEST_BUFFER_MAX_SIZE; ZSH_AUTOSUGGEST_ACCEPT_WIDGETS=(end-of-line)");
  EXPECT_EQ(t.line("ls M\x06\r"), "ls M");
  EXPECT_EQ(t.line("ls M\x05\r"), "ls Makefile");
  t.sh.run("bindkey '^X^D' autosuggest-disable; bindkey '^X^E' autosuggest-enable");
  t.type("ls M\x18\x04");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("a");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("\x18\x05");
  EXPECT_EQ(t.ed->suggestion(), "kefile");
  t.send("\r");
  t.finish();
  // A $POSTDISPLAY a widget set stays.
  t.sh.run("w() { POSTDISPLAY=' mine' }; zle -N w; bindkey '^T' w");
  t.type("ls M\x14");
  EXPECT_EQ(t.screen.row(0), "> ls M mine");
  t.type("x");
  EXPECT_EQ(t.screen.row(0), "> ls Mx mine");
  t.send("\r");
  EXPECT_EQ(t.finish(), "ls Mx");
  EXPECT_EQ(t.sh.run("zle -la autosuggest-accept").rc, 0);
  ASSERT_EQ(t.sh.run("zmodload -u jfsh/autosuggest").rc, 0);
  EXPECT_EQ(t.sh.run("zle -la autosuggest-accept").rc, 1);
  t.type("ls M");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\r");
  t.finish();
}

// Edits the incremental reading once got wrong (the review's fuzzing):
// a `((` read as subshells decides on text after a command start in it,
// and `name ()` names only the word just before it.
TEST(EditorM16e, SyntaxIncrementalMatchesFullRead) {
  OptionState opts;
  SyntaxEnv env = test_env(&opts);
  for (auto [before, after] : {s::pair<strv, strv>{"((cd /tmp; ls) | wc)", "((cd /tmp; ls | wc)"},
                               {"((;o) ", "((;o() "},
                               {"s;}()", ";}()"},
                               {"a;))", "a;)()"},
                               {"=(\\\\)((\nh[<) ", "=(\\\\)((\nh[<)  "}}) {
    SyntaxHighlighter inc, full;
    inc.highlight(before, env);
    EXPECT_EQ(spans_text(after, inc.highlight(after, env)),
              spans_text(after, full.highlight(after, env)))
        << before << " -> " << after;
  }
  SyntaxHighlighter h;
  str kinds = spans_text("ls; ) f()", h.highlight("ls; ) f()", env));
  EXPECT_EQ(kinds.find("function:"), str::npos) << kinds;
  EXPECT_EQ(spans_text("f() { ls }", h.highlight("f() { ls }", env)).substr(0, 11), "function:f\n");
}

// vicmd: accepting with the cursor on the last character, a partial
// accept by a vi motion (zsh-autosuggestions counts the character under
// the cursor in).
TEST(EditorM16e, AutosuggestInViCmd) {
  Rig t;
  t.hist.add("echo hello world");
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest; bindkey -v").rc, 0);
  t.type("ec");
  t.type("\x1b");
  t.type("e");
  EXPECT_EQ(t.ed->buffer().text, "echo");
  EXPECT_EQ(t.ed->buffer().cursor, 3u);
  EXPECT_EQ(t.ed->suggestion(), " hello world");
  t.type("l");
  EXPECT_EQ(t.ed->buffer().text, "echo hello world");
  EXPECT_EQ(t.ed->buffer().cursor, 15u);
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\r");
  EXPECT_EQ(t.finish(), "echo hello world");
  t.type("ec");
  t.type("\x1b");
  t.type("$");
  EXPECT_EQ(t.ed->buffer().text, "echo hello world");
  t.send("\r");
  EXPECT_EQ(t.finish(), "echo hello world");
  t.sh.run("bindkey -e");
}

// match_prev_cmd: the line that came after the last command run; the
// ignore patterns.
TEST(EditorM16e, AutosuggestMatchPrevCmdAndIgnore) {
  Rig t;
  for (strv h : {"cd a", "ls one", "cd b", "ls two", "cd a"}) t.hist.add(str(h));
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest").rc, 0);
  t.type("ls");
  EXPECT_EQ(t.ed->suggestion(), " two");
  t.send("\x03");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_STRATEGY=(match_prev_cmd)");
  t.type("ls");
  EXPECT_EQ(t.ed->suggestion(), " one");
  t.send("\x03");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_STRATEGY=(history); ZSH_AUTOSUGGEST_HISTORY_IGNORE='ls t*'");
  t.type("ls");
  EXPECT_EQ(t.ed->suggestion(), " one");
  t.send("\x03");
  t.finish();
}

TEST(EditorM16e, AutosuggestCompletionIgnore) {
  WordRig t;
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest; ZSH_AUTOSUGGEST_STRATEGY=(completion)").rc, 0);
  t.type("ls REA");
  EXPECT_EQ(t.ed->suggestion(), "DME.md");
  t.send("\x03");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_COMPLETION_IGNORE='ls *'");
  t.type("ls REA");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.send("\x03");
  t.finish();
}

// The execute and ignore lists; the autosuggest-* widgets.
TEST(EditorM16e, AutosuggestWidgetLists) {
  Rig t;
  t.hist.add("git status --short");
  t.hist.add("git commit -m x");
  ASSERT_EQ(t.sh.run("zmodload jfsh/autosuggest").rc, 0);
  // A widget left alone keeps the suggestion though the line changed.
  t.type("git s\x7f");
  EXPECT_EQ(t.ed->suggestion(), "commit -m x");
  t.send("\x03");
  t.finish();
  t.sh.run("ZSH_AUTOSUGGEST_IGNORE_WIDGETS+=(backward-delete-char)");
  t.type("git s\x7f");
  EXPECT_EQ(t.ed->suggestion(), "tatus --short");
  t.send("\x03");
  t.finish();
  // An execute widget takes it and runs.
  t.sh.run("ZSH_AUTOSUGGEST_CLEAR_WIDGETS=(); ZSH_AUTOSUGGEST_EXECUTE_WIDGETS=(accept-line)");
  EXPECT_EQ(t.line("git c\r"), "git commit -m x");
  t.sh.run("bindkey '^Xa' autosuggest-accept; bindkey '^Xc' autosuggest-clear; "
           "bindkey '^Xt' autosuggest-toggle; bindkey '^Xe' autosuggest-execute");
  EXPECT_EQ(t.line("git s\x18" "a\x01X\r"), "Xgit status --short");
  EXPECT_EQ(t.line("git s\x18" "e"), "git status --short");
  t.type("git s\x18" "c");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("\x7f" "s");
  EXPECT_EQ(t.ed->suggestion(), "tatus --short");
  t.type("\x18t");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("t");
  EXPECT_EQ(t.ed->suggestion(), "");
  t.type("\x18t");
  EXPECT_EQ(t.ed->suggestion(), "atus --short");
  // (accept-line still executes the suggestion.)
  t.send("\r");
  EXPECT_EQ(t.finish(), "git status --short");
}

// ---- M20d: vi mode as zsh's X02zlevi has it --------------------------------------
// (Expected values from zsh 5.9 running X02zlevi.ztst; where a test looks
// at the cursor, an `i` insert shows where it was.)

// zsh's vi word motions: a newline is a word character of its own class,
// so an empty line is a word (zle_word.c's wordclass).
TEST(ViModeM20d, WordMotionsStopAtEmptyLines) {
  ViRig t;
  const str text = " --ww  ww--\x1bo\x1boww\x1bo\x1bo--\x1bo\x1bo  ww\x1b";
  str back;
  for (char c = 'a'; c <= 'k'; ++c) back += str("bi") + c + "\x1b";
  EXPECT_EQ(t.line(text + back + "\r"), "k j--iww  hwwg--\nf\neww\nd\nc--\nb\n  aww");
  str ends = "gei";
  for (char c : str("a=bcd=ef=g")) ends += str(1, c) + "\x1bgei";
  ends.resize(ends.size() - 3);
  EXPECT_EQ(t.line(text + ends + "\r"), "g -=-wfw  wew-=-\nd\nwcw\nb\n-=-\na\n  ww");
  str fwd;
  for (char c : str("=ab=cde=fg")) fwd += str("wi") + c + "\x1b";
  EXPECT_EQ(t.line("  ww\x1bO\x1bO--\x1bO\x1bOww\x1bO\x1bO --ww  ww--\x1b" "0" + fwd + "\r"),
            " =--aww  bww=--\nc\ndww\ne\n=--\nf\n  gww");
}

// aw and iw as zsh's selectword: blanks on either side, counts, and in
// visual mode the next object each time.
TEST(ViModeM20d, WordObjects) {
  ViRig t;
  EXPECT_EQ(t.line("    ----word    ----    word    word----    ----\x1b"
                   "42|daw30|daw22|daw14|daw2|daw\r"),
            "word");
  EXPECT_EQ(t.line("    word----word    word----word    word    \x1b"
                   "38|daw30|daw22|daw14|daw6|daw\r"),
            "    --------");
  EXPECT_EQ(t.line("- word word\x1b" "4|2daw\r"), "-");
  EXPECT_EQ(t.line("----    word    word----\x1b" "0lvlawmaawmbawmcawvrd`ara`brb`crc\r"),
            "----   aword   bworc---d");
}

// J with a count joins that many lines, the next line's blanks (a tab
// too) going.
TEST(ViModeM20d, JoinWithACount) {
  ViRig t;
  EXPECT_EQ(t.line(" four\x1bO\x16\tthree\x1bO  two\x1bOone\x1b" "3J\r"),
            "one two three\n four");
}

// A line-wise yank leaves the cursor in the column its range started at
// (zsh's lastcol), then forgets it; a line-wise delete forgets it too.
TEST(ViModeM20d, LineYanksKeepTheColumn) {
  ViRig t;
  EXPECT_EQ(t.line("short\x1boand longer\x1bykiX\x1b\r"), "shorXt\nand longer");
  EXPECT_EQ(t.line("one\x1botwo\x1bkyjiX\x1b\r"), "onXe\ntwo");
  EXPECT_EQ(t.line("long\x1bo  s\x1bolong\x1bkjy-kiX\x1b\r"), "loXng\n  s\nlong");
  EXPECT_EQ(t.line("long\x1bos\x1bklljykiX\x1b\r"), "loXng\ns");
  EXPECT_EQ(t.line("long\x1bolong\x1bo  s\x1bolong\x1bkjd-kiX\x1b\r"), "Xlong\nlong");
}

// v and V after an operator take its range character-wise or line-wise.
TEST(ViModeM20d, ForcedMotions) {
  ViRig t;
  EXPECT_EQ(t.line("keepnot\x1bo  unwanted\x1bkhhcvj \x1b\r"), "keep wanted");
  EXPECT_EQ(t.line("}\x1bOkeep{del\x1b" "F{dvj\r"), "keep\n}");
  EXPECT_EQ(t.line("keep\x1bOdel\x1b" "dVh\r"), "keep");
  EXPECT_EQ(t.line("one two three\x1b" "FwdVawaX\x1b\r"), "X");
}

// `` and '' go back to where the last jump to a mark came from.
TEST(ViModeM20d, BackToThePreviousMark) {
  ViRig t;
  EXPECT_EQ(t.line("one two\x1b" "bmt3|`tx``iZ\x1b\r"), "onZe wo");
}

// In a vi insert each change is a step for undo until the insert ends
// (zsh's mergeundo); split-undo ends one there.
TEST(ViModeM20d, UndoInAnInsert) {
  ViRig t;
  t.sh.run("bindkey -M viins '^_' undo; bindkey -M viins '^Gu' split-undo");
  EXPECT_EQ(t.line("undoc\x1f" "e\r"), "undoe");
  EXPECT_EQ(t.line("one\x07utwo\x1bu\r"), "one");
}

// A put from the black hole register is a change that puts nothing: `.`
// repeats it.  C in visual mode changes the selection's whole lines.
// `cia` in command position takes a `{` alone (zsh's lexer, incmdpos).
TEST(ViModeM20d, PutsVisualChangeAndShellWords) {
  ViRig t;
  EXPECT_EQ(t.line("foo\x1b" "ddabar\x1b\"_p..\r"), "bar");
  EXPECT_EQ(t.line("four\x1bOthree\x1bOtwo\x1bOone\x1bvjjhCnew\x1b\r"), "new\nfour");
  str keys = "{ls `echo x`  $((3+4)) \"a b\" $'\\t\\n' ${d%/}\x1b";
  for (char c = '6'; c >= '1'; --c) keys += str("cia") + c + "\x1b" "BB";
  EXPECT_EQ(t.line(keys + "\r"), "1ls `2`  $(3) \"4\" $'5' ${6}");
}

}  // namespace
}  // namespace jfsh
