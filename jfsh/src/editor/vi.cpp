// The vi widgets in this file ported in the M9 review (vi-end-of-line,
// vi-backward-delete-char, vi-kill-line, vi-backward-kill-word,
// put-replace-selection, vi-repeat-change's registers and the up/down line
// moves) are derived from zsh 5.9's Src/Zle/zle_vi.c, zle_move.c and
// zle_hist.c.
// zsh's copyright and licence:
//
// The Z Shell is copyright (c) 1992-2017 Paul Falstad, Richard Coleman,
// Zoltán Hidvégi, Andrew Main, Peter Stephenson, Sven Wischnowsky, and
// others.  All rights reserved.  Individual authors, whether or not
// specifically named, retain copyright in all changes; in what follows, they
// are referred to as `the Zsh Development Group'.  This is for convenience
// only and this body has no legal status.  The Z shell is distributed under
// the following licence; any provisions made in individual files take
// precedence.
//
// Permission is hereby granted, without written agreement and without
// licence or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall the Zsh Development Group be liable to any party for
// direct, indirect, special, incidental, or consequential damages arising out
// of the use of this software and its documentation, even if the Zsh
// Development Group have been advised of the possibility of such damage.
//
// The Zsh Development Group specifically disclaim any warranties, including,
// but not limited to, the implied warranties of merchantability and fitness
// for a particular purpose.  The software provided hereunder is on an "as is"
// basis, and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

#include <jfsh/editor/editor.h>

// Vi mode: the vicmd widgets (motions, operators, text objects, registers,
// counts, undo/redo, history), visual mode and the viins extras.  Mirrors
// zsh's zle_vi.c and the vi parts of zle_move.c, zle_word.c and
// zle_hist.c.  An operator (d c y gu gU g~ > <) reads the next key
// sequence through the viopp and vicmd keymaps: the same operator again
// works on whole lines, a motion on the text it moves over, a text object
// (iw aw i" a( …) on the text it selects.  In visual mode the operators
// act on the region at once.

#include <cwctype>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/utf8.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>

namespace jfsh {

namespace {

char32_t char_at(strv s, s::size_t pos) {
  s::size_t len;
  return pos < s.size() ? utf8_decode(s, pos, len) : 0;
}

bool blank(char32_t c) { return c == ' ' or c == '\t' or c == '\n'; }

// vi's word classes: word characters, other non-blanks, blanks.
int vi_class(char32_t c, bool big) {
  if (blank(c)) return 0;
  if (big) return 1;
  if (c == '_' or (c < 0x80 and s::isalnum(static_cast<int>(c))) or (c >= 0x80 and s::iswalnum(static_cast<wint_t>(c))) or c > 0xff)
    return 1;
  return 2;
}

}  // namespace

// zsh's invicmdmode: the keymap selected by the name vicmd (main linked
// to vicmd, as under vared -M vicmd, isn't).
bool Editor::in_vicmd() const { return mKeymapName == "vicmd"; }

void Editor::vi_clamp_cursor() {
  if (mBuf.cursor > mBuf.text.size()) mBuf.cursor = mBuf.text.size();
  s::size_t start = line_start(mBuf.cursor);
  if (mBuf.cursor > start and mBuf.cursor == line_end(mBuf.cursor))
    mBuf.cursor = prev_char(mBuf.text, mBuf.cursor);
}

// zsh's startvitext(1): insert mode, whatever OVERSTRIKE says (vi-replace
// asks for overwrite after); the changes up to vi-cmd-mode are one undo
// step (vistartchange).
void Editor::vi_enter_insert() {
  mBuf.overwrite = false;
  select_keymap("main");
  mViInsBegin = mBuf.cursor;
  mUndoGroup  = 1;
}

str Editor::vi_read_char() {
  int c = read_byte(-1);
  if (c < 0 or c == 0x1b or c == 0x03) return {};
  str ch(1, static_cast<char>(c));
  unsigned char lead = static_cast<unsigned char>(c);
  s::size_t need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
  while (ch.size() < need) {
    int more = read_byte(50);
    if (more < 0) break;
    ch += static_cast<char>(more);
  }
  return ch;
}

// ---- Entering insert mode ----------------------------------------------------

bool Editor::w_vi_insert() {
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_add_next() {
  if (mBuf.cursor < line_end(mBuf.cursor)) mBuf.cursor = next_char(mBuf.text, mBuf.cursor);
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_add_eol() {
  mBuf.cursor = line_end(mBuf.cursor);
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_insert_bol() {
  w_vi_first_non_blank();
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_open_line_below() {
  mBuf.cursor = line_end(mBuf.cursor);
  mBuf.insert("\n");
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_open_line_above() {
  mBuf.cursor = line_start(mBuf.cursor);
  mBuf.insert_at(mBuf.cursor, "\n");
  vi_enter_insert();
  return true;
}

bool Editor::w_vi_replace() {
  vi_enter_insert();
  mBuf.overwrite = true;
  return true;
}

// ---- Motions -----------------------------------------------------------------

bool Editor::w_vi_forward_char() {
  s::size_t end = line_end(mBuf.cursor);
  // In vicmd the cursor stays on the line's last character, unless the
  // motion is an operator's (`dl` there deletes it).
  s::size_t limit = (in_vicmd() and not mViOperating and end > line_start(mBuf.cursor))
                  ? prev_char(mBuf.text, end) : end;
  if (mBuf.cursor >= limit) return false;
  for (int n = count(); n > 0 and mBuf.cursor < limit; --n)
    mBuf.cursor = next_char(mBuf.text, mBuf.cursor);
  return true;
}

bool Editor::w_vi_backward_char() {
  s::size_t start = line_start(mBuf.cursor);
  if (mBuf.cursor <= start) return false;
  for (int n = count(); n > 0 and mBuf.cursor > start; --n)
    mBuf.cursor = prev_char(mBuf.text, mBuf.cursor);
  return true;
}

// zsh's vi word motions (zle_word.c), each `count()` times.  Their word
// classes are zsh's wordclass: 0 a blank (a newline isn't one), 1 a
// letter, digit or _, 2 punctuation, 3 the rest (a newline, so an empty
// line is a word of its own); the end of the buffer reads as class 3.
// The blank words' blanks are any white space (inblank).
namespace {

int word_class(char32_t c) {
  if (c == ' ' or c == '\t') return 0;
  if (c == '_' or (c < 0x80 ? s::isalnum(static_cast<int>(c)) != 0
                            : s::iswalnum(static_cast<wint_t>(c)) != 0))
    return 1;
  if (c != 0 and (c < 0x80 ? s::ispunct(static_cast<int>(c)) != 0
                           : s::iswpunct(static_cast<wint_t>(c)) != 0))
    return 2;
  return 3;
}

bool any_blank(char32_t c) {
  return c == ' ' or c == '\t' or c == '\n' or c == '\v' or c == '\f' or c == '\r';
}

}  // namespace

bool Editor::w_vi_forward_word() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor, len = t.size();
  for (int n = count(); n > 0; --n) {
    int cc = word_class(char_at(t, cs));
    while (cs != len and word_class(char_at(t, cs)) == cc) cs = next_char(t, cs);
    // `cw`: the word (or the blanks) only (zsh's wordflag).
    if (mViWordFlag and n == 1) break;
    int nl = char_at(t, cs) == '\n';
    while (cs != len and nl < 2 and any_blank(char_at(t, cs))) {
      cs = next_char(t, cs);
      nl += char_at(t, cs) == '\n';
    }
  }
  bool moved = cs != mBuf.cursor;
  mBuf.cursor = cs;
  return moved;
}

bool Editor::w_vi_forward_blank_word() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor, len = t.size();
  for (int n = count(); n > 0; --n) {
    while (cs != len and not any_blank(char_at(t, cs))) cs = next_char(t, cs);
    if (mViWordFlag and n == 1) break;
    int nl = char_at(t, cs) == '\n';
    while (cs != len and nl < 2 and any_blank(char_at(t, cs))) {
      cs = next_char(t, cs);
      nl += char_at(t, cs) == '\n';
    }
  }
  bool moved = cs != mBuf.cursor;
  mBuf.cursor = cs;
  return moved;
}

bool Editor::w_vi_forward_word_end() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor, len = t.size();
  for (int n = count(); n > 0; --n) {
    while (cs != len) {
      s::size_t pos = next_char(t, cs);
      if (not any_blank(char_at(t, pos))) break;
      cs = pos;
    }
    if (cs != len) {
      s::size_t pos = next_char(t, cs);
      int cc = word_class(char_at(t, pos));
      for (;;) {
        cs = pos;
        if (cs == len) break;
        pos = next_char(t, pos);
        if (word_class(char_at(t, pos)) != cc) break;
      }
    }
  }
  mBuf.cursor = cs;
  return true;
}

bool Editor::w_vi_forward_blank_word_end() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor, len = t.size();
  for (int n = count(); n > 0; --n) {
    while (cs != len) {
      s::size_t pos = next_char(t, cs);
      if (not any_blank(char_at(t, pos))) break;
      cs = pos;
    }
    while (cs != len) {
      s::size_t pos = next_char(t, cs);
      if (any_blank(char_at(t, pos))) break;
      cs = pos;
    }
  }
  mBuf.cursor = cs;
  return true;
}

bool Editor::w_vi_backward_word() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor;
  for (int n = count(); n > 0; --n) {
    int nl = 0;
    while (cs) {
      cs = prev_char(t, cs);
      if (not any_blank(char_at(t, cs))) break;
      nl += t[cs] == '\n';
      if (nl == 2) {
        cs = next_char(t, cs);
        break;
      }
    }
    if (cs) {
      s::size_t pos = cs;
      int cc = word_class(char_at(t, pos));
      for (;;) {
        cs = pos;
        if (cs == 0) break;
        pos = prev_char(t, pos);
        if (word_class(char_at(t, pos)) != cc or any_blank(char_at(t, pos))) break;
      }
    }
  }
  bool moved = cs != mBuf.cursor;
  mBuf.cursor = cs;
  return moved;
}

bool Editor::w_vi_backward_blank_word() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor;
  for (int n = count(); n > 0; --n) {
    int nl = 0;
    while (cs) {
      s::size_t pos = prev_char(t, cs);
      if (not any_blank(char_at(t, pos))) break;
      nl += t[pos] == '\n';
      if (nl == 2) break;
      cs = pos;
    }
    while (cs) {
      s::size_t pos = prev_char(t, cs);
      if (any_blank(char_at(t, pos))) break;
      cs = pos;
    }
  }
  bool moved = cs != mBuf.cursor;
  mBuf.cursor = cs;
  return moved;
}

bool Editor::w_vi_backward_word_end() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor;
  for (int n = count(); n > 0 and cs > 1; --n) {
    int cc = word_class(char_at(t, cs));
    cs = prev_char(t, cs);
    while (cs and word_class(char_at(t, cs)) == cc and word_class(char_at(t, cs)) != 0)
      cs = prev_char(t, cs);
    while (cs and word_class(char_at(t, cs)) == 0) cs = prev_char(t, cs);
  }
  mBuf.cursor = cs;
  return true;
}

bool Editor::w_vi_backward_blank_word_end() {
  strv t = mBuf.text;
  s::size_t cs = mBuf.cursor;
  for (int n = count(); n > 0; --n) {
    while (cs and not any_blank(char_at(t, cs))) cs = prev_char(t, cs);
    while (cs and any_blank(char_at(t, cs))) cs = prev_char(t, cs);
  }
  mBuf.cursor = cs;
  return true;
}

bool Editor::w_vi_beginning_of_line() {
  mBuf.cursor = line_start(mBuf.cursor);
  return true;
}

// zsh's viendofline: the end of the count-th line from here; with fewer
// lines than that the cursor stays and the widget fails.
bool Editor::w_vi_end_of_line() {
  s::size_t oldcs = mBuf.cursor;
  int n = count();
  if (n < 1) return false;
  s::size_t cs = mBuf.cursor;
  while (n-- > 0) {
    if (cs > mBuf.text.size()) {
      mBuf.cursor = oldcs;
      return false;
    }
    cs = line_end(cs) + 1;
  }
  s::size_t end = cs - 1;
  mBuf.cursor = end;
  if (not mViOperating and in_vicmd() and end > line_start(end)) mBuf.cursor = prev_char(mBuf.text, end);
  return true;
}

bool Editor::w_vi_first_non_blank() {
  s::size_t p = line_start(mBuf.cursor), end = line_end(mBuf.cursor);
  while (p < end and (mBuf.text[p] == ' ' or mBuf.text[p] == '\t')) ++p;
  mBuf.cursor = p;
  return true;
}

bool Editor::w_vi_digit_or_beginning_of_line() {
  if (mTMultSet) return w_digit_argument();
  return w_vi_beginning_of_line();
}

bool Editor::vi_find(char32_t c, int dir, bool skip, int n, bool repeat) {
  strv t = mBuf.text;
  s::size_t start = line_start(mBuf.cursor), end = line_end(mBuf.cursor);
  s::size_t pos = mBuf.cursor;
  s::size_t found = pos;
  for (int k = 0; k < n; ++k) {
    s::size_t p = found;
    // A repeated t/T must not find the character it stopped next to.
    if (repeat and skip and k == 0 and dir > 0 and next_char(t, p) < end and char_at(t, next_char(t, p)) == c) p = next_char(t, p);
    if (repeat and skip and k == 0 and dir < 0 and p > start and char_at(t, prev_char(t, p)) == c) p = prev_char(t, p);
    bool hit = false;
    if (dir > 0) {
      for (p = next_char(t, p); p < end; p = next_char(t, p))
        if (char_at(t, p) == c) { hit = true; break; }
    } else {
      while (p > start) {
        p = prev_char(t, p);
        if (char_at(t, p) == c) { hit = true; break; }
      }
    }
    if (not hit) return false;
    found = p;
  }
  if (skip) found = dir > 0 ? prev_char(t, found) : next_char(t, found);
  mBuf.cursor = found;
  return true;
}

namespace {
char32_t decode_first(const str& ch) {
  s::size_t len;
  return ch.empty() ? 0 : utf8_decode(ch, 0, len);
}
}  // namespace

bool Editor::w_vi_find_prev_char() {
  str ch = vi_read_char();
  if (ch.empty()) return false;
  mViFindChar = decode_first(ch);
  mViFindDir  = -1;
  mViFindSkip = false;
  return vi_find(mViFindChar, -1, false, count());
}

bool Editor::w_vi_find_next_char_skip() {
  str ch = vi_read_char();
  if (ch.empty()) return false;
  mViFindChar = decode_first(ch);
  mViFindDir  = 1;
  mViFindSkip = true;
  return vi_find(mViFindChar, 1, true, count());
}

bool Editor::w_vi_find_prev_char_skip() {
  str ch = vi_read_char();
  if (ch.empty()) return false;
  mViFindChar = decode_first(ch);
  mViFindDir  = -1;
  mViFindSkip = true;
  return vi_find(mViFindChar, -1, true, count());
}

bool Editor::w_vi_repeat_find() {
  if (not mViFindDir) return false;
  return vi_find(mViFindChar, mViFindDir, mViFindSkip, count(), true);
}

bool Editor::w_vi_rev_repeat_find() {
  if (not mViFindDir) return false;
  return vi_find(mViFindChar, -mViFindDir, mViFindSkip, count(), true);
}

// ---- Operators ---------------------------------------------------------------

namespace {

bool is_inclusive_motion(strv w) {
  static const uset<str> inclusive = {
    "vi-forward-word-end", "vi-forward-blank-word-end", "vi-find-next-char",
    "vi-find-next-char-skip", "vi-end-of-line", "vi-match-bracket", "vi-repeat-find",
    "vi-rev-repeat-find", "vi-backward-word-end", "vi-backward-blank-word-end"};
  return inclusive.contains(str(w));
}

// A change's keys as `.` keeps them: the register and count typed first
// (in either order), and the rest.
struct ViKeys {
  str  count;
  str  rest;
  char reg = 0;
};

ViKeys split_vi_keys(strv keys) {
  ViKeys k;
  s::size_t p = 0;
  for (; p < keys.size(); ++p) {
    char c = keys[p];
    if ((c >= '1' and c <= '9') or (c == '0' and not k.count.empty())) {
      k.count += c;
    } else if (c == '"' and p + 1 < keys.size()) {
      k.reg = keys[++p];
    } else {
      break;
    }
  }
  k.rest = keys.substr(p);
  return k;
}

str join_vi_keys(const ViKeys& k) {
  return (k.reg ? str{'"', k.reg} : str{}) + k.count + k.rest;
}

bool is_line_motion(strv w) {
  static const uset<str> lines = {
    "up-line-or-history", "down-line-or-history", "vi-up-line-or-history",
    "vi-down-line-or-history", "up-line", "down-line", "up-history", "down-history",
    "vi-goto-mark-line", "beginning-of-buffer-or-history", "vi-fetch-history"};
  return lines.contains(str(w));
}

}  // namespace

bool Editor::vi_operator(ViOp op) {
  mBuf.overwrite = false;   // startvichange(1)
  // Visual mode: the region, at once.
  if (mRegionActive and mLocalKeymap and mMark) {
    s::size_t from = s::min(*mMark, mBuf.cursor), to = s::max(*mMark, mBuf.cursor);
    // Indenting works on whole lines in visual mode too.
    bool lines = mRegionLines or op == ViOp::Indent or op == ViOp::Unindent;
    if (lines) {   // visual-line mode: the whole lines
      from = line_start(from);
      to   = line_end(to);
    } else if (to < mBuf.text.size()) {
      to = next_char(mBuf.text, to);
    }
    mRegionActive = false;
    mRegionLines  = false;
    mLocalKeymap.reset();
    vi_apply(op, from, to, lines);
    return true;
  }
  int n1 = count();
  // zsh's zmod.tmult as the operator found it: the count typed before it,
  // 1 without one.
  int tmult = mTMult;
  str self = mZle.resolve_widget(mWidget);
  auto saved_local = mLocalKeymap;
  mLocalKeymap = mZle.keymap("viopp");
  auto saved_keymap = mKeymap;
  mKeymap = mZle.keymap("vicmd");
  // The motion, possibly after a count of its own (d2w).
  const KeyBinding* b = nullptr;
  str seq;
  str w;
  opt<int> n2;
  // v or V before the motion: its range taken character-wise or line-wise
  // (zsh's visualmode and visuallinemode under virangeflag: MOD_CHAR,
  // MOD_LINE).
  char force = 0;
  for (;;) {
    seq = read_binding(b);
    if (not b or b->is_macro) break;
    w = mZle.resolve_widget(b->widget);
    if (w == "digit-argument" or (w == "vi-digit-or-beginning-of-line" and n2)) {
      char d = seq.back();
      n2 = (n2 ? *n2 * 10 : 0) + (d - '0');
      continue;
    }
    if (w == "visual-mode" or w == "visual-line-mode") {
      force = w == "visual-mode" ? 'v' : 'V';
      continue;
    }
    break;
  }
  mLocalKeymap = saved_local;
  mKeymap = saved_keymap;
  if (not b or b->is_macro or w.empty() or w == "vi-cmd-mode" or w == "beep") return false;
  int n = n1 * (n2 ? *n2 : 1);
  if (mViReplaying) {
    // A repeat's count is the change's (or the one `.` was given): the
    // motion's own goes (zsh's getvirange with viinrepeat).
    n = n1;
  } else if (mViRecord and not mViOpenInsert) {
    // getvirange keeps mult1 * tmult as the change's count, tmult being
    // the motion's count or else still the operator's: `3dw` is repeated
    // as `9dw`, `d2w` as `2dw`.
    ViKeys k = split_vi_keys(mViRecording);
    k.count  = s::to_string(n1 * (n2 ? *n2 : tmult));
    mViRecording = join_vi_keys(k);
  }

  // j and k as motions cover lines, without going through the history.
  bool line_motion = force != 'v'
                  and (w == "down-line-or-history" or w == "vi-down-line-or-history"
                       or w == "down-line" or w == "up-line-or-history"
                       or w == "vi-up-line-or-history" or w == "up-line");
  // zsh's getvirange: a motion that changed the line or went to another
  // history line is no motion; both are put back.
  const int hist1 = mHistIndex;
  const str line1 = mBuf.text;
  const s::size_t start = mBuf.cursor;
  auto changed = [&] {
    if (mHistIndex == hist1 and mBuf.text == line1) return false;
    mHistIndex  = hist1;
    mBuf.text   = line1;
    mBuf.cursor = start;
    return true;
  };
  // No range at all in an empty buffer (dd stores nothing, cc stays in
  // vicmd), but a motion other than the operator again runs first, so a
  // \r accepts the line.
  if (mBuf.text.empty()) {
    if (w != self and not line_motion) {
      mViOperating = true;
      mArg  = n;
      mKeys = seq;
      dispatch(w);
      mViOperating = false;
      mViObject.reset();
      changed();
    }
    return false;
  }
  // The operator twice (dd, cc, yy, gUU …): whole lines.
  if (w == self) {
    s::size_t from = line_start(start), to = from;
    for (int k = 0; k < n; ++k) {
      to = line_end(to);
      if (k + 1 < n) {
        // zsh's dovilinerange: fewer lines than the count is no range.
        if (to >= mBuf.text.size()) return false;
        ++to;
      }
    }
    int col = vi_column(start);
    vi_apply(op, from, to, true);
    vi_line_range_done(op, col);
    return true;
  }
  if (line_motion) {
    bool down = w.find("down") != str::npos;
    // (Where the move would go: a yank keeps the column the range starts
    // in.)
    s::size_t moved_to = start;
    if (not down) {
      int col = mLastCol;
      mArg = n;
      (void)up_line(n);
      moved_to = mBuf.cursor;
      mBuf.cursor = start;
      mLastCol = col;
    }
    s::size_t from = line_start(start), to = line_end(start);
    for (int k = 0; k < n; ++k) {
      if (down) {
        if (to >= mBuf.text.size()) return false;
        to = line_end(to + 1);
      } else {
        if (from == 0) return false;
        from = line_start(from - 1);
      }
    }
    int col = vi_column(s::min(start, moved_to));
    vi_apply(op, from, to, true);
    vi_line_range_done(op, col);
    return true;
  }

  mViObject.reset();
  mViObjectLines = false;
  mViOperating   = true;
  mArg  = n;
  mKeys = seq;
  // `cw` changes the word (or the blanks) it is on, as zsh's vichange
  // runs the motion with wordflag.
  str motion = w;
  mViWordFlag = op == ViOp::Change;
  bool moved = dispatch(w);
  mViWordFlag = false;
  if (not moved) {
    mViOperating = false;
    changed();
    mBuf.cursor = start;
    return false;
  }
  mViOperating = false;
  if (changed()) {
    mViObject.reset();
    return false;
  }
  s::size_t from, to;
  bool lines = false;
  s::size_t range_start = s::min(start, mBuf.cursor);
  if (mViObject) {
    from  = mViObject->first;
    to    = mViObject->second;
    lines = mViObjectLines;
    mViObject.reset();
  } else {
    s::size_t end = mBuf.cursor;
    from = s::min(start, end);
    to   = s::max(start, end);
    if (is_inclusive_motion(motion) and to < mBuf.text.size() and mBuf.text[to] != '\n')
      to = next_char(mBuf.text, to);
    lines = is_line_motion(motion);
  }
  if (force) lines = force == 'V';
  if (lines) {
    from = line_start(from);
    to   = line_end(to);
  }
  // zsh's getvirange: a character-wise range leaves out a newline it ends
  // with (`daa` just after a newline deletes nothing).
  if (not lines and to > from and mBuf.text[to - 1] == '\n') --to;
  // zsh's viindent / viunindent: a motion within a line does nothing.
  if ((op == ViOp::Indent or op == ViOp::Unindent) and not lines) {
    mBuf.cursor = start;
    return false;
  }
  int col = vi_column(range_start);
  vi_apply(op, from, to, lines);
  if (lines) vi_line_range_done(op, col);
  return true;
}

// The column (in characters) of `pos` in its line.
int Editor::vi_column(s::size_t pos) const {
  pos = s::min(pos, mBuf.text.size());
  s::size_t ls = line_start(pos);
  return static_cast<int>(char_count(strv(mBuf.text).substr(ls, pos - ls)));
}

// After a line-wise range: zsh's getvirange keeps the column it started
// in, `col`, as lastcol (the next line move's); viyank takes the cursor
// back to it (from the range's first line, where it is), no further than
// the line's last character, and forgets it, as videlete does.
void Editor::vi_line_range_done(ViOp op, int col) {
  if (op != ViOp::Yank) {
    mLastCol = op == ViOp::Delete ? -1 : col;
    return;
  }
  const str& t = mBuf.text;
  s::size_t ls = line_start(mBuf.cursor), x = line_end(ls);
  s::size_t pos = ls;
  for (int i = 0; i < col and pos < x; ++i) pos = next_char(t, pos);
  if (pos >= x) {
    pos = x;
    if (pos > ls and in_vicmd()) pos = prev_char(t, pos);
  }
  mBuf.cursor = pos;
  mLastCol = -1;
}

void Editor::vi_apply(ViOp op, s::size_t from, s::size_t to, bool linewise) {
  to = s::min(to, mBuf.text.size());
  str& t = mBuf.text;
  switch (op) {
    case ViOp::Yank:
      cut_text(strv(t).substr(from, to - from), CUT_YANK, linewise);
      mBuf.cursor = from;
      break;
    case ViOp::Delete: {
      cut_text(strv(t).substr(from, to - from), 0, linewise);
      s::size_t a = from, b = to;
      if (linewise) {   // the line break goes too
        if (b < t.size()) ++b;
        else if (a > 0) --a;
      }
      mBuf.erase(a, b - a);
      mBuf.cursor = s::min(a, t.size());
      if (linewise) {
        if (mBuf.cursor > 0 and mBuf.cursor >= t.size()) mBuf.cursor = line_start(mBuf.cursor);
        w_vi_first_non_blank();
      }
      break;
    }
    case ViOp::Change:
      cut_text(strv(t).substr(from, to - from), 0, linewise);
      mBuf.erase(from, to - from);
      mBuf.cursor = from;
      vi_enter_insert();
      break;
    case ViOp::Upper: case ViOp::Lower: case ViOp::Swap: {
      str out;
      for (s::size_t i = from; i < to;) {
        s::size_t len;
        char32_t c = utf8_decode(t, i, len);
        wint_t wc = static_cast<wint_t>(c);
        if (op == ViOp::Upper)      c = static_cast<char32_t>(s::towupper(wc));
        else if (op == ViOp::Lower) c = static_cast<char32_t>(s::towlower(wc));
        else c = static_cast<char32_t>(s::iswupper(wc) ? s::towlower(wc) : s::towupper(wc));
        utf8_append(out, c);
        i += len;
      }
      t.replace(from, to - from, out);
      mBuf.cursor = from;
      break;
    }
    case ViOp::Indent: case ViOp::Unindent: {
      s::size_t p = line_start(from);
      for (;;) {
        if (op == ViOp::Indent) {
          if (p < t.size() and t[p] != '\n') {
            mBuf.insert_at(p, "\t");
            to += 1;
          }
        } else if (p < t.size() and t[p] == '\t') {
          mBuf.erase(p, 1);
          to -= 1;
        }
        s::size_t e = line_end(p);
        if (e >= to or e >= t.size()) break;
        p = e + 1;
      }
      mBuf.cursor = line_start(from);
      w_vi_first_non_blank();
      break;
    }
  }
  if (in_vicmd()) vi_clamp_cursor();
}

bool Editor::w_vi_delete()        { return vi_operator(ViOp::Delete); }
bool Editor::w_vi_change()        { return vi_operator(ViOp::Change); }
bool Editor::w_vi_yank()          { return vi_operator(ViOp::Yank); }
bool Editor::w_vi_up_case()       { return vi_operator(ViOp::Upper); }
bool Editor::w_vi_down_case()     { return vi_operator(ViOp::Lower); }
bool Editor::w_vi_oper_swap_case(){ return vi_operator(ViOp::Swap); }
bool Editor::w_vi_indent()        { return vi_operator(ViOp::Indent); }
bool Editor::w_vi_unindent()      { return vi_operator(ViOp::Unindent); }

bool Editor::w_vi_delete_char() {
  s::size_t end = line_end(mBuf.cursor);
  if (mBuf.cursor >= end) return false;
  s::size_t to = mBuf.cursor;
  for (int n = count(); n > 0 and to < end; --n) to = next_char(mBuf.text, to);
  vi_apply(ViOp::Delete, mBuf.cursor, to, false);
  return true;
}

// zsh's vibackwarddeletechar: not past the line's start, nor in insert
// mode past where the insert began.
bool Editor::w_vi_backward_delete_char() {
  int n = count();
  if (n < 0) {
    opt<int> saved = mArg;
    mArg = -n;
    bool ok = w_vi_delete_char();
    mArg = saved;
    return ok;
  }
  s::size_t bol = line_start(mBuf.cursor);
  if (not in_vicmd()) {
    if (mViInsBegin > mBuf.cursor) return false;
    s::size_t avail = char_count(strv(mBuf.text).substr(mViInsBegin, mBuf.cursor - mViInsBegin));
    if (avail < static_cast<s::size_t>(n)) return false;
  }
  if (mBuf.cursor == bol) return false;
  s::size_t from = mBuf.cursor;
  for (int k = n; k > 0 and from > bol; --k) from = prev_char(mBuf.text, from);
  back_kill(mBuf.cursor - from, CUT_FRONT);
  return true;
}

bool Editor::w_vi_kill_eol() {
  s::size_t end = line_end(mBuf.cursor);
  if (mBuf.cursor >= end) return false;
  vi_apply(ViOp::Delete, mBuf.cursor, end, false);
  return true;
}

// zsh's vichangeeol: to the end of the line, or in visual mode the
// selection's whole lines.
bool Editor::w_vi_change_eol() {
  if (mRegionActive and mMark) {
    s::size_t a = line_start(s::min(*mMark, mBuf.cursor));
    s::size_t b = line_end(s::max(*mMark, mBuf.cursor));
    mRegionActive = false;
    mRegionLines  = false;
    mLocalKeymap.reset();
    vi_apply(ViOp::Change, a, b, false);
    return true;
  }
  vi_apply(ViOp::Change, mBuf.cursor, line_end(mBuf.cursor), false);
  return true;
}

bool Editor::w_vi_change_whole_line() {
  s::size_t from = line_start(mBuf.cursor);
  vi_apply(ViOp::Change, from, line_end(mBuf.cursor), true);
  return true;
}

bool Editor::w_vi_substitute() {
  s::size_t end = line_end(mBuf.cursor), to = mBuf.cursor;
  for (int n = count(); n > 0 and to < end; --n) to = next_char(mBuf.text, to);
  vi_apply(ViOp::Change, mBuf.cursor, to, false);
  return true;
}

bool Editor::w_vi_yank_whole_line() {
  s::size_t from = line_start(mBuf.cursor), to = from;
  for (int n = count(); n > 0; --n) {
    to = line_end(to);
    if (n > 1 and to < mBuf.text.size()) ++to;
  }
  s::size_t keep = mBuf.cursor;
  vi_apply(ViOp::Yank, from, to, true);
  mBuf.cursor = keep;
  return true;
}

bool Editor::w_vi_put_after() {
  int n = count();
  if (n < 0) return false;
  if (mViRegister == '_') {
    mViRegister = 0;
    return true;
  }
  const CutBuffer* b = put_buffer(&mYankFrom);
  if (not b) {
    mYankFrom = -2;
    return false;
  }
  CutBuffer buf = *b;
  mKct = -1;
  mYankCs = mBuf.cursor;
  paste_buffer(buf, n, 1);
  return true;
}

bool Editor::w_vi_put_before() {
  int n = count();
  if (n < 0) return false;
  if (mViRegister == '_') {
    mViRegister = 0;
    return true;
  }
  const CutBuffer* b = put_buffer(&mYankFrom);
  if (not b) {
    mYankFrom = -2;
    return false;
  }
  CutBuffer buf = *b;
  mKct = -1;
  mYankCs = mBuf.cursor;
  paste_buffer(buf, n, 0);
  return true;
}

// zsh's putreplaceselection: the region goes (as kill-region would cut
// it) and the buffer comes in its place.
bool Editor::w_put_replace_selection() {
  int n = count();
  if (n < 0 or mViRegister == '_' or not (mRegionActive and mMark)) {
    mViRegister = 0;
    return false;
  }
  const CutBuffer* b = put_buffer();
  if (not b) return false;
  CutBuffer prev = *b;
  int pos = 2;
  if (mRegionLines and prev.lines)
    pos = line_end(s::max(*mMark, mBuf.cursor)) == mBuf.text.size() ? 1 : 0;
  mLocalKeymap.reset();
  w_kill_region();
  paste_buffer(prev, n, pos);
  return true;
}

// zsh's vireplacechars: the count's characters on the line, or in visual
// mode the region's (newlines too), each replaced by the key read; a
// return replaces them all by one newline.  When there aren't that many
// no key is read (but in a repeat).
bool Editor::w_vi_replace_chars() {
  mBuf.overwrite = false;   // startvichange(1)
  const str& t = mBuf.text;
  s::size_t from = mBuf.cursor, to = mBuf.cursor;
  int chars = 0;
  bool fail = false;
  if (mRegionActive and mLocalKeymap and mMark) {
    from = s::min(*mMark, mBuf.cursor);
    to   = s::max(*mMark, mBuf.cursor);
    if (mRegionLines) {
      from = line_start(from);
      to   = line_end(to);
    } else if (to < t.size()) {
      to = next_char(t, to);
    }
    for (s::size_t i = from; i < to; i = next_char(t, i)) ++chars;
    mRegionActive = false;
    mRegionLines  = false;
    mLocalKeymap.reset();
  } else {
    for (int k = count(); k > 0; --k) {
      if (to >= t.size() or t[to] == '\n') {
        fail = true;
        break;
      }
      ++chars;
      to = next_char(t, to);
    }
  }
  if (fail or to == from) {
    if (mViReplaying) vi_read_char();
    return false;
  }
  str ch = vi_read_char();
  if (ch.empty()) return false;
  if (ch == "\r" or ch == "\n") {
    mBuf.replace(from, to - from, "\n");
    mBuf.cursor = from + 1;
    return true;
  }
  str rep;
  for (int k = 0; k < chars; ++k) rep += ch;
  mBuf.replace(from, to - from, rep);
  mBuf.cursor = prev_char(t, from + rep.size());
  return true;
}

bool Editor::w_vi_swap_case() {
  s::size_t end = line_end(mBuf.cursor);
  if (mBuf.cursor >= end) return false;
  s::size_t to = mBuf.cursor;
  for (int n = count(); n > 0 and to < end; --n) to = next_char(mBuf.text, to);
  vi_apply(ViOp::Swap, mBuf.cursor, to, false);
  mBuf.cursor = s::min(to, end);
  if (in_vicmd()) vi_clamp_cursor();
  return true;
}

bool Editor::w_vi_set_buffer() {
  str ch = vi_read_char();
  if (ch.size() != 1) return false;
  char r = ch[0];
  if (not (s::isalnum(static_cast<unsigned char>(r)) or r == '"' or r == '_')) return false;
  mViRegister = r;
  mArgSet = true;   // a prefix: a count before the register carries on
  return true;
}

// zsh's visetmark and vigotomark: marks a to z; ` and ' name where the
// cursor was before the last jump to a mark (vimarkcs[26]).
bool Editor::w_vi_set_mark() {
  str ch = vi_read_char();
  if (ch.size() != 1 or ch[0] < 'a' or ch[0] > 'z') return false;
  mViMarks[ch[0]] = mBuf.cursor;
  return true;
}

bool Editor::w_vi_goto_mark() {
  str ch = vi_read_char();
  if (ch.size() != 1) return false;
  char m = ch[0] == '\'' ? '`' : ch[0];
  if (m != '`' and (m < 'a' or m > 'z')) return false;
  auto it = mViMarks.find(m);
  if (it == mViMarks.end()) return false;
  s::size_t old = mBuf.cursor;
  mBuf.cursor = s::min(it->second, mBuf.text.size());
  mViMarks['`'] = old;
  return true;
}

bool Editor::w_vi_goto_mark_line() {
  if (not w_vi_goto_mark()) return false;
  return w_vi_first_non_blank();
}

// ---- Insert-mode extras --------------------------------------------------------

// zsh's vikillline: back to where the insert began, without the kill ring.
bool Editor::w_vi_kill_line() {
  if (mViInsBegin > mBuf.cursor) return false;
  mBuf.erase(mViInsBegin, mBuf.cursor - mViInsBegin);
  mBuf.cursor = mViInsBegin;
  return true;
}

// zsh's vibackwardkillword: words back, but not past where the insert
// began or the line's start.
bool Editor::w_vi_backward_kill_word() {
  strv t = mBuf.text;
  s::size_t x = mBuf.cursor, lim = s::max(mViInsBegin, line_start(mBuf.cursor));
  int n = count();
  if (n < 0) return false;
  while (n-- > 0) {
    while (x > lim) {
      s::size_t pos = prev_char(t, x);
      if (not blank(char_at(t, pos))) break;
      x = pos;
    }
    if (x > lim) {
      s::size_t pos = prev_char(t, x);
      int cc = vi_class(char_at(t, pos), false);
      for (;;) {
        x = pos;
        if (x <= lim) break;
        pos = prev_char(t, x);
        if (vi_class(char_at(t, pos), false) != cc) break;
      }
    }
  }
  back_kill(mBuf.cursor - x, CUT_FRONT);
  return true;
}

bool Editor::w_vi_quoted_insert() { return w_quoted_insert(); }

// ---- History -----------------------------------------------------------------

// zsh's viuplineorhistory: the line move, then the first non-blank
// (whether the move worked or not).
bool Editor::w_vi_up_line_or_history() {
  int col = mLastCol;
  (void)w_up_line_or_history();
  mLastCol = col;
  return w_vi_first_non_blank();
}

bool Editor::w_vi_down_line_or_history() {
  int col = mLastCol;
  (void)w_down_line_or_history();
  mLastCol = col;
  return w_vi_first_non_blank();
}

bool Editor::w_vi_fetch_history() {
  const auto& e = mHist.entries();
  if (not mArg) {
    set_history_line(static_cast<int>(e.size()));
  } else {
    int idx = -1;
    for (s::size_t i = 0; i < e.size(); ++i)
      if (static_cast<int>(e[i].num) == *mArg) idx = static_cast<int>(i);
    if (idx < 0) return false;
    set_history_line(idx);
  }
  mBuf.cursor = 0;
  return true;
}

bool Editor::vi_history_search(int dir, bool ask) {
  if (ask) {
    // getvisrchstr reads the search in the main keymap, and selects the
    // one it found after (zle-keymap-select runs both times).
    str keymap = mKeymapName;
    select_keymap("main");
    auto pat = minibuffer(dir < 0 ? "/" : "?");
    select_keymap(keymap);
    if (not pat) return false;
    if (not pat->empty()) mViSearch = *pat;
    mViSearchDir = dir;
  }
  if (mViSearch.empty()) return false;
  const auto& e = mHist.entries();
  int size = static_cast<int>(e.size());
  for (int i = mHistIndex + dir; i >= 0 and i < size; i += dir) {
    if (skip_history(i)) continue;
    if (e[static_cast<s::size_t>(i)].text.find(mViSearch) != str::npos
        and e[static_cast<s::size_t>(i)].text != mBuf.text) {
      set_history_line(i);   // the cursor at the end, as zle_setline leaves it
      return true;
    }
  }
  return false;
}

bool Editor::w_vi_history_search_backward() { return vi_history_search(-1, true); }
bool Editor::w_vi_history_search_forward()  { return vi_history_search(1, true); }
bool Editor::w_vi_repeat_search()     { return vi_history_search(mViSearchDir, false); }
bool Editor::w_vi_rev_repeat_search() { return vi_history_search(-mViSearchDir, false); }

// ---- Repeating, visual mode ------------------------------------------------------

bool Editor::w_vi_repeat_change() {
  if (mViLastChange.empty() or mViReplaying or mViOpenInsert) return false;
  // zsh's virepeatchange keeps a change's count and register apart from
  // its keys (lastvichg.mod): split them off the recorded keys.  A count
  // given to `.` replaces the change's, a register too (both stay with
  // it); else a change from "1 to "8 goes on to the next register, so
  // "1p.. puts the deletions one after the other.
  ViKeys k = split_vi_keys(mViLastChange);
  if (mArg) k.count = s::to_string(*mArg);
  if (mViRegister)                        k.reg = mViRegister;
  else if (k.reg >= '1' and k.reg <= '8') ++k.reg;
  mViLastChange = join_vi_keys(k);
  // A put reads its count before the change's comes back (viputafter
  // takes zmult first, and `.` has ended its own): it puts once.
  str keys = mViLastChange;
  if (not k.rest.empty() and (k.rest[0] == 'p' or k.rest[0] == 'P')) {
    k.count.clear();
    keys = join_vi_keys(k);
  }
  mArg.reset();
  mTMult      = 1;
  mTMultSet   = false;
  mViRegister = 0;
  str saved = s::move(mPending);
  mPending = s::move(keys);
  mViReplaying = true;
  bool saved_record = mViRecord;
  mViRecord = false;
  while (not mPending.empty() and not mDone) {
    const KeyBinding* b = nullptr;
    str seq = read_binding(b);
    if (seq.empty()) break;
    mKeys = seq;
    if (b and b->is_macro) push_input(b->macro);
    else if (b) {
      mWidget = b->widget;
      run_widget(b->widget);
    }
  }
  mViReplaying = false;
  mViRecord = saved_record;
  mPending = s::move(saved) + mPending;
  return true;
}

bool Editor::w_visual_mode() {
  if (mRegionActive and mLocalKeymap and not mRegionLines) return w_deactivate_region();
  mMark = mBuf.cursor;
  mRegionActive = true;
  mRegionLines  = false;
  mLocalKeymap  = mZle.keymap("visual");
  return true;
}

bool Editor::w_visual_line_mode() {
  if (mRegionActive and mLocalKeymap and mRegionLines) {
    mRegionLines = false;
    return w_deactivate_region();
  }
  mMark = mBuf.cursor;
  mRegionActive = true;
  mRegionLines  = true;
  mLocalKeymap  = mZle.keymap("visual");
  return true;
}

// ---- Text objects --------------------------------------------------------------

namespace {
// Sets the selection a text object found: for an operator, the text it
// works on; in visual mode, the region.
}  // namespace

// zsh's selectword (textobjects.c): aw, iw, aW, iW.  The selection runs
// from the mark to the cursor; in visual mode with a selection already
// made, each one goes on from it (or back, the cursor before the mark).
bool Editor::vi_select_word(bool all, bool big) {
  strv t = mBuf.text;
  const s::size_t len = t.size();
  auto viclass = [&](s::size_t p) {
    char32_t c = char_at(t, p);
    return big ? (c == ' ' or c == '\t' ? 0 : 1) : word_class(c);
  };
  auto nl = [&](s::size_t p) { return p < len and t[p] == '\n'; };
  auto inc = [&](s::size_t p) { return p < len ? next_char(t, p) : p; };
  auto dec = [&](s::size_t p) { return p > 0 ? prev_char(t, p) : p; };
  int n = count();
  s::size_t cs = mBuf.cursor;
  int sclass = viclass(cs);
  bool doblanks = all and sclass;
  bool extend = not mViOperating and mRegionActive and mMark and *mMark != cs;
  s::size_t mark = extend ? *mMark : cs;
  if (not extend) {
    // Back to the first character of the class, not past the line's
    // start, and on over the characters of the class.
    while (mark) {
      s::size_t pos = dec(mark);
      if (nl(pos) or viclass(pos) != sclass) break;
      mark = pos;
    }
    while (cs < len) {
      cs = inc(cs);
      s::size_t pos = cs;
      // (A single newline in blanks is taken in.)
      if (all and not sclass and nl(pos)) pos = inc(pos);
      if (nl(pos) or viclass(pos) != sclass) break;
    }
    if (all) {
      // From or to blanks: on over the next run as well.
      int nclass = viclass(cs);
      if (not nclass or not sclass) {
        while (cs < len) {
          cs = inc(cs);
          if (nl(cs) or viclass(cs) != nclass) break;
        }
        if (n < 2) doblanks = false;
      }
    }
  } else {
    // A selection made already: one character on, so the next object is
    // taken.
    if (cs > mark) {
      if (cs < len) cs = inc(cs);
    } else if (cs) {
      cs = dec(cs);
    }
    if (cs < mark) {
      // The cursor before the mark: back over objects.
      while (n-- > 0) {
        s::size_t pos = cs;
        if (all and (not viclass(pos) or nl(pos))) {
          all = false;
          while (pos) {
            pos = dec(pos);
            if (nl(pos)) break;
            cs = pos;
            if (viclass(pos)) break;
          }
        } else if (cs and nl(cs)) {
          pos = dec(pos);
          if (not nl(pos)) cs = pos;
        }
        pos = cs;
        sclass = viclass(cs);
        while (not nl(pos) and viclass(pos) == sclass) {
          cs = pos;
          if (not pos) break;
          pos = dec(pos);
        }
        if (all and cs) {
          pos = dec(cs);
          if (not viclass(pos)) {
            while (pos) {
              pos = dec(pos);
              if (nl(pos) or viclass(pos)) break;
              cs = pos;
            }
          }
        }
      }
      mBuf.cursor = cs;
      mRegionLines = false;
      return true;
    }
    ++n;
    doblanks = false;
  }
  mRegionLines = false;   // (character-wise)

  // A count: further runs of one class each (and blanks with `a`).
  while (--n > 0) {
    if (nl(cs)) cs = inc(cs);
    sclass = viclass(cs);
    while (cs < len) {
      cs = inc(cs);
      if (nl(cs) or viclass(cs) != sclass) break;
    }
    if (all) {
      if (nl(cs)) cs = inc(cs);
      if (not sclass or not viclass(cs)) {
        sclass = viclass(cs);
        if (n == 1 and not sclass) doblanks = false;
        while (cs < len) {
          cs = inc(cs);
          if (nl(cs) or viclass(cs) != sclass) break;
        }
      }
    }
  }
  // No blanks taken at either end: those before it go (not a line's
  // indentation).
  if (doblanks) {
    s::size_t pos = mark;
    while (pos) {
      pos = dec(pos);
      if (nl(pos)) break;
      if (word_class(char_at(t, pos)) != 0) {
        mark = inc(pos);
        break;
      }
    }
  }
  if (mViOperating) {
    if (cs == mark) return false;
    mViObject = s::make_pair(s::min(mark, cs), s::max(mark, cs));
    mViObjectLines = false;
    return true;
  }
  // Visual mode takes in the cursor's character; elsewhere the region
  // doesn't, and is made active.
  if (not in_vicmd()) mRegionActive = true;
  else if (cs and cs > mark) cs = dec(cs);
  mMark = mark;
  mBuf.cursor = cs;
  return true;
}

bool Editor::vi_select_quoted(bool around) {
  strv t = mBuf.text;
  char q = mKeys.empty() ? '"' : mKeys.back();
  s::size_t ls = line_start(mBuf.cursor), le = line_end(mBuf.cursor);
  vec<s::size_t> quotes;
  for (s::size_t i = ls; i < le; ++i) {
    if (t[i] == '\\') { ++i; continue; }
    if (t[i] == q) quotes.push_back(i);
  }
  s::size_t open = str::npos, close = str::npos;
  for (s::size_t k = 0; k + 1 < quotes.size(); k += 2) {
    if (mBuf.cursor >= quotes[k] and mBuf.cursor <= quotes[k + 1]) {
      open = quotes[k];
      close = quotes[k + 1];
      break;
    }
  }
  if (open == str::npos) {   // the next quoted string on the line
    for (s::size_t k = 0; k + 1 < quotes.size(); k += 2)
      if (quotes[k] > mBuf.cursor) { open = quotes[k]; close = quotes[k + 1]; break; }
  }
  if (open == str::npos) return false;
  s::size_t from = around ? open : open + 1, to = around ? close + 1 : close;
  if (mViOperating) {
    mViObject = s::make_pair(from, to);
  } else {
    mMark = from;
    mBuf.cursor = to > from ? to - 1 : from;
    mRegionActive = true;
  }
  return true;
}

bool Editor::vi_select_bracketed(bool around) {
  strv t = mBuf.text;
  char k = mKeys.empty() ? '(' : mKeys.back();
  char open, close;
  switch (k) {
    case '(': case ')': case 'b': open = '('; close = ')'; break;
    case '[': case ']':           open = '['; close = ']'; break;
    case '{': case '}': case 'B': open = '{'; close = '}'; break;
    default:                      open = '<'; close = '>'; break;
  }
  s::size_t pos = s::min(mBuf.cursor, t.empty() ? 0 : t.size() - 1);
  // The innermost pair around the cursor.
  s::size_t from = str::npos;
  int depth = 0;
  for (s::size_t i = pos + 1; i-- > 0;) {
    if (t[i] == close and i != pos) ++depth;
    else if (t[i] == open) {
      if (depth == 0) { from = i; break; }
      --depth;
    }
  }
  if (from == str::npos) return false;
  s::size_t to = str::npos;
  depth = 0;
  for (s::size_t i = from + 1; i < t.size(); ++i) {
    if (t[i] == open) ++depth;
    else if (t[i] == close) {
      if (depth == 0) { to = i; break; }
      --depth;
    }
  }
  if (to == str::npos) return false;
  s::size_t a = around ? from : from + 1, b = around ? to + 1 : to;
  if (mViOperating) {
    mViObject = s::make_pair(a, b);
  } else {
    mMark = a;
    mBuf.cursor = b > a ? b - 1 : a;
    mRegionActive = true;
  }
  return true;
}

bool Editor::w_select_in_word()        { return vi_select_word(false, false); }
bool Editor::w_select_a_word()         { return vi_select_word(true, false); }
bool Editor::w_select_in_blank_word()  { return vi_select_word(false, true); }
bool Editor::w_select_a_blank_word()   { return vi_select_word(true, true); }
// zsh's selectargument: the shell word at the cursor (count words, the
// last ending there) as the lexer reads the line, so a quoted string,
// `$(…)` or `;` is one; `a` takes the blanks before it.  `in` leaves
// those out, and the quotes of a "…", '…' or `…` word, or the $'…', $(…)
// or ${…} around one.
bool Editor::vi_select_shell_word(bool in) {
  int n = count();
  const str& t = mBuf.text;
  if (n < 1 or 2 * static_cast<s::size_t>(n) > char_count(t) + 1) return false;
  // Where each of the last `n` words starts (its blanks before it
  // included), going round; the words up to the one past the character
  // before the cursor.
  vec<s::size_t> starts(static_cast<s::size_t>(n), 0);
  s::size_t wcur = 0, wend = 0;
  s::size_t cs = mBuf.cursor ? mBuf.cursor - 1 : 0;
  StringInputSource input{t};
  opt<Lexer> lex{s::in_place, input};
  // After a command's first word a `(` starts a pattern's group, as for
  // zsh's lexer out of command position (incmdpos); an assignment or a
  // redirection's target leaves it there.
  bool argpos = false, target = false, array = false;
  for (;;) {
    starts[wcur] = wend;
    wcur = (wcur + 1) % starts.size();
    s::size_t at = lex->pos();
    if (argpos) lex->push_state(static_cast<LexFlags>(lex->state() | LEX_ARGPAREN));
    auto tok = lex->next_token();
    if (argpos) lex->pop_state();
    if (tok.is_eof() or tok.type == TokType::TK_LEXERR) break;
    s::size_t end = s::min(lex->pos(), t.size());
    // (A `$(` not closed, outside quotes, is zsh's lexer error; a quote,
    // `${` or backquote not closed takes the rest of the line.)
    if (lex->incomplete()) {
      strv raw = strv(t).substr(at, end - at);
      s::size_t sub = raw.find("$(");
      if (sub != strv::npos and raw.substr(0, sub).find_first_of("'\"") == strv::npos) break;
    }
    wend = end;
    // In command position a `{` is a word of its own (zsh's gettokstr
    // with incmdpos, without IGNORE_BRACES): `{ls` is `{` and `ls`.
    if (not argpos and not target and tok.is_word() and tok.text.size() > 1
        and tok.text[0] == '{' and not mOpts.get(OPT_IGNOREBRACES)) {
      s::size_t b = at;
      while (b < t.size() and (t[b] == ' ' or t[b] == '\t')) ++b;
      if (b < t.size() and t[b] == '{') {
        wend = b + 1;
        input.seek(wend);
        lex.emplace(input);
        if (wend > cs) break;
        continue;
      }
    }
    if (tok.type == TokType::TK_REDIR) {
      target = true;
    } else if (tok.is_word()) {
      const str& w = tok.text;
      s::size_t k = 0;
      while (k < w.size() and (s::isalnum(static_cast<unsigned char>(w[k])) or w[k] == '_')) ++k;
      // (`name=` or `name+=`.)
      s::size_t eq = k < w.size() and w[k] == '+' ? k + 1 : k;
      bool assign = k > 0 and eq < w.size() and w[eq] == '=';
      if (not argpos and not target and assign and w.compare(eq, 2, "=(") == 0) {
        // An array assignment: `name=(` (or `name+=(`) is a word of its
        // own (zsh's ENVARRAY), its elements are words after it.
        while (at < t.size() and (t[at] == ' ' or t[at] == '\t')) ++at;
        if (t.compare(at, eq + 2, w, 0, eq + 2) == 0) {
          wend = at + eq + 2;
          input.seek(wend);
          lex.emplace(input);
          array = true;
        }
      }
      if (not s::exchange(target, false) and not assign) argpos = true;
    } else {
      // (What follows an array assignment's `)` isn't in command
      // position for zsh's lexer.)
      argpos = array and tok.type == TokType::TK_RPAREN;
      target = array = false;
    }
    if (wend > cs) break;
    if (tok.type == TokType::TK_FOR) {
      // `for ((…))`: zsh's lexer gives the `((`, then the arithmetic up to
      // and with each `;`, the last part with the `))`.
      s::size_t p = wend;
      while (p < t.size() and (t[p] == ' ' or t[p] == '\t')) ++p;
      if (t.compare(p, 2, "((") != 0) continue;
      vec<s::size_t> ends{p + 2};
      int depth = 0;
      for (s::size_t q = p + 2; q < t.size(); ++q) {
        if (t[q] == '(') {
          ++depth;
        } else if (t[q] == ')') {
          if (depth == 0 and q + 1 < t.size() and t[q + 1] == ')') {
            ends.push_back(q + 2);
            break;
          }
          if (depth > 0) --depth;
        } else if (t[q] == ';' and depth == 0) {
          ends.push_back(q + 1);
        }
      }
      bool past = false;
      for (s::size_t e : ends) {
        starts[wcur] = wend;
        wcur = (wcur + 1) % starts.size();
        wend = e;
        if ((past = wend > cs)) break;
      }
      if (past) break;
      input.seek(wend);
      lex.emplace(input);
      argpos = false;
    }
  }
  s::size_t from = starts[wcur], to = wend;
  if (in) {
    while (from < to and (t[from] == ' ' or t[from] == '\t')) ++from;
    // A matching pair of quotes (after a `$`, brackets) goes too.
    s::size_t start = from;
    strv opens = "`'\"", closes = opens;
    if (start < t.size() and t[start] == '$') {
      opens  = "'({";
      closes = "')}";
      ++start;
    }
    s::size_t k = start < t.size() ? opens.find(t[start]) : strv::npos;
    if (k != strv::npos and to > 0 and t[to - 1] == closes[k]) {
      --to;
      from = start + 1;
    }
  }
  if (mViOperating) {
    mViObject = s::make_pair(from, s::max(from, to));
    mViObjectLines = false;
    return true;
  }
  mMark = from;
  if (not in_vicmd()) {
    mRegionActive = true;
    mBuf.cursor   = to;
  } else {
    // (Visual mode: the cursor on the last character.)
    mBuf.cursor = to > 0 ? prev_char(t, to) : 0;
  }
  return true;
}

bool Editor::w_select_in_shell_word()  { return vi_select_shell_word(true); }
bool Editor::w_select_a_shell_word()   { return vi_select_shell_word(false); }
bool Editor::w_select_in_quoted()      { return vi_select_quoted(false); }
bool Editor::w_select_a_quoted()       { return vi_select_quoted(true); }
bool Editor::w_select_in_bracketed()   { return vi_select_bracketed(false); }
bool Editor::w_select_a_bracketed()    { return vi_select_bracketed(true); }

}  // namespace jfsh
