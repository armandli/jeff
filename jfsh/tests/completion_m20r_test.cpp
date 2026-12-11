// M20 phase 20r: the completion class of 20a's skip list, as zsh 5.9's
// Y01completion and Y02compmatch expect it (jfsh/tests/ztst/skip.txt): a
// brace expansion's character range written as zsh's wcs_nicechar shows
// each character (`^@`, `\n`), the history character quoted by typeset
// and the (q) flags in a shell started interactive on its stdin, list
// colour codes that take no room in a listing line, and a completion that
// moved the cursor into the string it put in starting the next one from
// that string's end (zsh's fromcomp FC_INWORD).  Expected values from zsh
// 5.9 (`zsh -f`, and an interactive zsh driven through zpty as Test/comptest
// does).

#include <string>

#include <editor_rig.h>
#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>

namespace jfsh {
namespace {

using test::Rig;
using test::Shell;
using test::Utf8Ctype;

void expect(Shell& sh, strv script, strv out) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, "") << script;
}

// `{x..y}` with characters: each as zsh's xpandbraces writes it, through
// wcs_nicechar, the text untokenized (no glob under EXTENDED_GLOB).  A
// byte that starts no character is no range.
TEST(CompletionM20r, BraceCharacterRangeShowsControls) {
  Utf8Ctype utf8;
  Shell sh;
  expect(sh, "a=({$'\\0'..$'\\C-c'}); print -r -- $a ${#a[1]}", "^@ ^A ^B ^C 2\n");
  expect(sh, "print -r -- {$'\\t'..$'\\n'} x{$'\\e'..$'\\e'}y {$'\\C-?'..$'\\C-?'} {a..c}",
         "\\t \\n x^[y ^? a b c\n");
  expect(sh, "setopt extendedglob; print -r -- {$'\\C-a'..$'\\C-b'}", "^A ^B\n");
  expect(sh, "typeset -A h=( {$'\\0'..$'\\C-c'} ); typeset -p h",
         "typeset -A h=( ['^@']='^A' ['^B']='^C' )\n");
  expect(sh, "print -r -- {$'\\u009f'..$'\\u00a1'}", "\\M-^_   ¡\n");
  expect(sh, "print -r -- {$'\\x7e'..$'\\x81'}", "{~..\x81}\n");
  // Y01's parameters: typeset sorts an association by its keys.
  expect(sh,
         "typeset -a bar=({$'\\0'..$'\\C-?'}); typeset -A bat=( \"$bar[@]\" )\n"
         "f() { typeset -m bat }; f | cut -c1-60",
         "bat=( [' ']=! ['\"']='#' ['$']=% ['&']=\\' ['(']=')' ['*']=+ [\n");
}

// A prefix assignment to both names of the history characters leaves
// the outer value (and a function's local) as it was.
TEST(CompletionM20r, HistoryCharactersBackAfterAPrefixAssignment) {
  Shell sh;
  expect(sh,
         "HISTCHARS=@ histchars='#' :; print -r -- $histchars\n"
         "HISTCHARS=@ histchars='#' print -r -- $histchars\n"
         "print -r -- $histchars $HISTCHARS\n"
         "f() { local histchars=%; HISTCHARS=@ histchars='#' :; print -r -- $histchars }; f\n"
         "histchars='#' HISTCHARS=@ :; print -r -- $histchars",
         "!^#\n!^#\n!^# !^#\n%\n!^#\n");
  // The prefix copies are plain: a read-only $histchars doesn't stop
  // `HISTCHARS=…`, and each name is exported with its own value.
  expect(sh, "(readonly histchars; HISTCHARS=@ :; print -r -- C $? $histchars)", "C 0 !^#\n");
  expect(sh, "HISTCHARS=@ histchars=% env | grep -i '^histchars=' | sort",
         "HISTCHARS=@\nhistchars=%\n");
}

// zsh's typtab: in a shell started interactive, reading its commands from
// stdin, with BANGHIST set, the history character is special, and
// quotedzputs (typeset -p) and the (q) flags quote it; (qqqq) escapes it
// whenever BANGHIST is set.
TEST(CompletionM20r, HistoryCharacterQuotedWhenInteractive) {
  Shell sh;
  str script =
      "x='a!b'; print -r -- ${(q)x} ${(qq)x} ${(qqq)x} ${(qqqq)x} ${(q-)x} ${(q+)x}\n"
      "typeset -p x; y=('!' 'a b!'); typeset -p y\n"
      "x='a@b'; histchars='@^#'; print -r -- ${(q)x} ${(qqq)x} ${(q-)x}; typeset -p x\n"
      "histchars='!^#'; unsetopt banghist; x='a!b'\n"
      "print -r -- ${(q)x} ${(qqq)x} ${(q-)x} ${(q+)x} ${(qqqq)x}; typeset -p x\n";
  expect(sh, script,
         "a!b 'a!b' \"a!b\" $'a\\!b' a!b a!b\n"
         "typeset x=a!b\n"
         "typeset -a y=( ! 'a b!' )\n"
         "a@b \"a@b\" a@b\n"
         "typeset x=a@b\n"
         "a!b \"a!b\" a!b a!b $'a!b'\n"
         "typeset x=a!b\n");
  Shell in;
  in.opts.assign(OPT_INTERACTIVE, true);
  in.opts.assign(OPT_SHINSTDIN, true);
  expect(in, script,
         "a\\!b 'a!b' \"a\\!b\" $'a\\!b' 'a!b' 'a!b'\n"
         "typeset x='a!b'\n"
         "typeset -a y=( '!' 'a b!' )\n"
         "a\\@b \"a\\@b\" 'a@b'\n"
         "typeset x='a@b'\n"
         "a!b \"a!b\" a!b a!b $'a!b'\n"
         "typeset x=a!b\n");
  expect(in,
         "setopt banghist; x='a!b'; print -r -- $(typeset -p x)\n"
         "f() { print -r -- ${(q)x} }; f",
         "typeset x='a!b'\na\\!b\n");
  // A prefix assignment's history character is the command's alone; one
  // assigned in the command or a local's too, and the outer value comes
  // back.  (Through `in`: the hook reads the last shell made.)
  expect(in,
         "setopt banghist; x='a!b@#'; g() { print -r -- ${(qqqq)x} $histchars }\n"
         "histchars=@ g; g; h() { local histchars=%; histchars='#' g; g }; h; g\n"
         "k() { histchars=%; g }; histchars=@ k; g",
         "$'a!b\\@#' @\n$'a\\!b@#' !^#\n$'a!b@\\#' #\n$'a!b@#' %\n$'a\\!b@#' !^#\n"
         "$'a!b@#' %\n$'a\\!b@#' !^#\n");
  // A hidden local isn't the special: the character is the one below.
  expect(in,
         "S='!@%#x'; f() { local -h histchars=@; print -r -- ${(q)S} }; f\n"
         "g() { local histchars=@; f }; g; histchars=% f",
         "\\!@%\\#x\n!\\@%\\#x\n!@\\%\\#x\n");
  // The value is the special's for both names, whatever histchars' own
  // unset flag; a hidden global stays special, its locals don't.
  expect(in,
         "S='!@%#x'; unset histchars; HISTCHARS=@; print -r -- ${(q)S}; histchars='!^#'\n"
         "histchars=Q; typeset -h histchars; S='!Q%#xZ'; print -r -- ${(q)S}\n"
         "f() { local histchars=Z; print -r -- ${(q)S} }; f\n"
         "histchars='!^#'; typeset +h histchars; print -r -- ${(q)S}",
         "!\\@%\\#x\n!\\Q%\\#xZ\n!\\Q%\\#xZ\n\\!Q%\\#xZ\n");
  // However the table orders the prefix copies, the character is the
  // outer one after them.
  str many;
  for (int i = 0; i < 40; ++i) many += "v" + s::to_string(i) + "=1 ";
  expect(in, "histchars='#' " + many + "HISTCHARS=@ :; print -r -- $histchars ${(q):-'!a#@'}",
         "!^# \\!a\\#@\n");
  // Unsetting HISTCHARS once more leaves the value alone.
  expect(in,
         "unset HISTCHARS; histchars=@; unset HISTCHARS; print -r -- $histchars\n"
         "histchars='!^#'",
         "@\n");
  // A local $histchars goes with its function; unset, the defaults.
  expect(in,
         "x='a!b@'; f() { local histchars='@'; print -r -- ${(q)x} }; f; print -r -- ${(q)x}\n"
         "histchars='@^#'; unset histchars; print -r -- ${(q)x}",
         "a!b\\@\na\\!b@\na\\!b@\n");
}

// A completion widget on ^X<key> running `fn`, in 80 columns.
struct LRig : Rig {
  LRig() : Rig(80) {}
  void widget(strv key, strv style, strv fn) {
    str name = "w" + str(key);
    sh.run("zle -C " + name + " " + str(style) + " " + str(fn) + "; bindkey '^X" + str(key)
           + "' " + name);
  }
};

const str CX = "\x18";

// zsh/complist's colour codes are written apart from the text: they take
// no room, so a line as wide as the screen but one keeps them and its
// end code.  (jfsh cuts a line wider than that where zsh wraps it; the
// cut line keeps its end code.)
TEST(CompletionM20r, ListingColourCodesTakeNoRoom) {
  LRig t;
  t.sh.run("zmodload zsh/complist; ZLS_COLORS='no=<NO>:lc=<LC>:rc=<RC>:ec=<EC>'\n"
           "f() { local d=( \"${(l:75::a:)}x\" \"${(l:90::b:)}y\" ); compadd -l -d d p q }");
  t.widget("e", "list-choices", "f");
  t.type("x " + CX + "e");
  EXPECT_NE(t.raw.find("<LC><NO><RC>" + str(75, 'a') + "x<EC>"), str::npos) << t.raw;
  EXPECT_NE(t.raw.find("<LC><NO><RC>" + str(79, 'b') + "<EC>"), str::npos) << t.raw;
  t.send("\r");
  t.finish();
}

// An ambiguous completion run at the word's end that leaves the cursor
// inside what it put in: the next completion, with nothing between them
// but completions, starts from that string's end (Y02: `tst aB` Tab Tab,
// `tst 2` Tab Tab); a move in between keeps the cursor where it is.
TEST(CompletionM20r, NextCompletionStartsAtTheInsertedEnd) {
  LRig t;
  t.sh.run("setopt completeinword\n"
           "zle -C cw complete-word f; bindkey '^I' cw\n"
           "dump() { buf=\"${LBUFFER}|${RBUFFER}\" }; zle -N dump; bindkey '^X^D' dump\n"
           "R() { got+=\"[$PREFIX:$SUFFIX u=$compstate[unambiguous]"
           " c=$compstate[unambiguous_cursor] i=$compstate[insert_positions]]\" }\n"
           "f() { compadd -M 'm:{a-zA-Z}={A-Za-z}' ABC Abc abc; R }\n"
           "g() { compadd -M 'r:|[A-Z0-9]=** r:|=*' LikeTHIS FooHoo 5foo123 5bar234; R }");
  auto run = [&](const str& keys) {
    t.sh.run("got=");
    t.start();
    t.send(keys + CX + "\x04");
    t.settle();
    t.send("\x03");
    t.finish();
    return t.sh.run("print -rn -- \"$buf $got\"").out;
  };
  EXPECT_EQ(run("echo aB\t\t"),
            "echo a|BC [aB: u=aBC c=2 i=6:8][aBC: u=aBC c=2 i=6:8]");
  EXPECT_EQ(run("echo aB\t\x06\x02\t"),
            "echo a|BC [aB: u=aBC c=2 i=6:8][a:BC u= c=1 i=5]");
  t.sh.run("f() { g }");
  EXPECT_EQ(run("echo 2\t\t"),
            "echo 5|23 [2: u=523 c=2 i=6:8][523: u=523 c=2 i=6:8]");
}

}  // namespace
}  // namespace jfsh
