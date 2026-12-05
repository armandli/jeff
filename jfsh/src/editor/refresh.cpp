#include <jfsh/editor/editor.h>

// The display: the prompt, the buffer and RPROMPT, then any message or
// completion list below them.  Every refresh draws it all again from the
// prompt's first row (cursor up, \e[J, the text, cursor back): simple, and
// right for prompts and buffers over several lines (B26).  Rows are broken
// by the editor, not left to the terminal's auto-margin, so where the
// cursor ends up is always known; a row that fills the width exactly is
// followed by a fresh one.  The width is read again on every refresh, so
// a SIGWINCH just means drawing again (B27).

#include <cstdio>
#include <cwctype>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/utf8.h>

namespace jfsh {

int Editor::terminal_width() const noexcept {
  struct winsize ws{};
  if (::ioctl(mOut, TIOCGWINSZ, &ws) == 0 and ws.ws_col > 0) return ws.ws_col;
  str c = mZle.param("COLUMNS");
  int n = c.empty() ? 0 : s::atoi(c.c_str());
  return n > 0 ? n : 80;
}

int Editor::terminal_height() const noexcept {
  struct winsize ws{};
  if (::ioctl(mOut, TIOCGWINSZ, &ws) == 0 and ws.ws_row > 0) return ws.ws_row;
  str l = mZle.param("LINES");
  int n = l.empty() ? 0 : s::atoi(l.c_str());
  return n > 0 ? n : 24;
}

namespace {

// zsh's nicechar_sel for one byte: `\M-` for the high bit, `^X` for a
// control character, `\t` and `\n`.
str nice_byte(unsigned char c) {
  str out;
  auto printable = [](unsigned char b) { return b >= 0x20 and b < 0x7f; };
  if (not printable(c) and (c & 0x80)) {
    out += "\\M-";
    c &= 0x7f;
  }
  if (printable(c))   out += static_cast<char>(c);
  else if (c == 0x7f) out += "^?";
  else if (c == '\n') out += "\\n";
  else if (c == '\t') out += "\\t";
  else                out += {'^', static_cast<char>(c + 0x40)};
  return out;
}

// Lays text out in rows of `cols` columns.
struct Layout {
  int cols;
  int row = 0, col = 0;
  str out;

  void newline() {
    out += "\r\n";
    ++row;
    col = 0;
  }
  void put(strv bytes, int width) {
    if (col + width > cols and col > 0) newline();
    out += bytes;
    col += width;
    if (col >= cols) newline();
  }
  void zero_width(strv bytes) { out += bytes; }
};

// Appends a prompt (expanded, with zero-width markers) to the layout.
void lay_out_prompt(Layout& lay, strv p) {
  for (s::size_t i = 0; i < p.size();) {
    char c = p[i];
    if (c == PROMPT_ZW_START) {
      auto end = p.find(PROMPT_ZW_END, i);
      if (end == strv::npos) end = p.size();
      lay.zero_width(p.substr(i + 1, end - i - 1));
      i = end + 1;
      continue;
    }
    if (c == '\x1b') {   // a raw escape sequence: no width
      s::size_t j = i + 1;
      if (j < p.size() and p[j] == '[') {
        ++j;
        while (j < p.size() and not (p[j] >= 0x40 and p[j] <= 0x7e)) ++j;
      }
      if (j < p.size()) ++j;
      lay.zero_width(p.substr(i, j - i));
      i = j;
      continue;
    }
    if (c == '\n') {
      lay.newline();
      ++i;
      continue;
    }
    if (c == '\r' or c == '\a') { ++i; continue; }
    s::size_t len;
    char32_t ch = utf8_decode(p, i, len);
    lay.put(p.substr(i, len), ch < 0x20 ? 0 : char_width(ch));
    i += len;
  }
}

// zsh's zle_set_highlight: what $zle_highlight asks for the buffer
// (default), special characters and the four highlights zsh keeps before
// $region_highlight's: the region, the isearch match, a completion's
// auto-removable suffix and the last yank or paste.
struct ZleHighlight {
  zattr deflt   = 0;
  zattr special = TXTSTANDOUT;
  zattr region  = TXTSTANDOUT;
  zattr isearch = TXTUNDERLINE;
  zattr suffix  = TXTBOLDFACE;
  zattr paste   = TXTSTANDOUT;
};

// (And, as zsh's allocate_colour_buffer, the codes colours are written
// with.)
ZleHighlight zle_highlight(const ParamTable* params, ColourCodes& codes) {
  ZleHighlight h;
  auto p = params ? params->lookup("zle_highlight") : s::nullopt;
  if (not p or not p->get().is_set() or not p->get().is_array()) return h;
  codes.update(p->get().array());
  h.special = h.region = h.isearch = h.suffix = h.paste = 0;
  bool special = false, region = false, isearch = false, suffix = false, paste = false;
  auto value = [](strv entry, s::size_t skip) { return match_highlight(entry.substr(skip)).atr; };
  for (const auto& e : p->get().array()) {
    strv v = e;
    if (v == "none") {
      h.special = h.deflt = 0;
      special = region = isearch = suffix = paste = true;
    } else if (v.starts_with("default:")) {
      h.deflt = value(v, 8);
    } else if (v.starts_with("special:")) {
      h.special = value(v, 8);
      special   = true;
    } else if (v.starts_with("region:")) {
      h.region = value(v, 7);
      region   = true;
    } else if (v.starts_with("isearch:")) {
      h.isearch = value(v, 8);
      isearch   = true;
    } else if (v.starts_with("suffix:")) {
      h.suffix = value(v, 7);
      suffix   = true;
    } else if (v.starts_with("paste:")) {
      h.paste = value(v, 6);
      paste   = true;
    }
  }
  if (not special) h.special = TXTSTANDOUT;
  if (not region)  h.region  = TXTSTANDOUT;
  if (not isearch) h.isearch = TXTUNDERLINE;
  if (not suffix)  h.suffix  = TXTBOLDFACE;
  if (not paste)   h.paste   = TXTSTANDOUT;
  return h;
}

}  // namespace

str Editor::tc(strv cap, int n) {
  if (not mZle.tc_function or not mZle.hooks.call_function) {
    if (cap == "up") return "\x1b[" + s::to_string(n) + "A";
    if (cap == "nd") return "\x1b[" + s::to_string(n) + "C";
    if (cap == "cd") return "\x1b[J";
    if (cap == "cl") return "\x1b[H\x1b[2J";
    return {};
  }
  // zsh's tcmultout: a move of several uses the capability with a count
  // (UP, RI); tcout_via_func passes the name and the count, and what the
  // function leaves in $REPLY goes out instead.
  vec<str> args;
  if (n > 1) {
    args = {cap == "up" ? str("UP") : str("RI"), s::to_string(n)};
  } else {
    args = {str(cap)};
  }
  if (mZle.hooks.call_function(*mZle.tc_function, args).status < 0) return {};
  return mZle.param("REPLY");
}

void Editor::refresh() {
  int cols = s::max(terminal_width(), 2);
  str seq;
  if (mDrawn) {
    if (mCursorRow > 0) seq += tc("up", mCursorRow);
  }
  seq += "\r" + tc("cd");
  mCols = cols;

  Layout lay{cols, 0, 0, {}};
  lay_out_prompt(lay, mPromptText);
  int prompt_row = lay.row;

  // The buffer between $PREDISPLAY and $POSTDISPLAY (zsh's tmpline); tabs
  // as blanks, other control characters as ^X, each character with the
  // attributes the highlights covering it give.
  int cur_row = -1, cur_col = 0;
  s::size_t region_from = 0, region_to = 0;
  if (mRegionActive and mMark) {
    region_from = s::min(*mMark, mBuf.cursor);
    region_to   = s::max(*mMark, mBuf.cursor);
    if (mLocalKeymap and region_to < mBuf.text.size()) region_to = next_char(mBuf.text, region_to);
    if (mRegionLines) {
      region_from = line_start(region_from);
      region_to   = line_end(region_to);
    }
  }
  const s::size_t pre = mPredisplay.size();
  str joined;
  const str& t = mPredisplay.empty() and mPostdisplay.empty()
               ? mBuf.text : (joined = mPredisplay + mBuf.text + mPostdisplay);
  const s::size_t cursor = pre + mBuf.cursor;
  region_from += pre;
  region_to   += pre;
  ZleHighlight hl = zle_highlight(mZle.params, mZle.colour_codes);
  // zrefresh: the highlights in order, a later one's colours replacing
  // all an earlier one gave, its other attributes adding to them.  Each
  // is painted over the bytes it covers once.
  vec<zattr> attrs(t.size(), hl.deflt);
  auto paint = [&attrs](s::size_t from, s::size_t to, zattr atr) {
    to = s::min(to, attrs.size());
    bool colour = atr & (TXTFGCOLOUR | TXTBGCOLOUR);
    for (s::size_t i = from; i < to; ++i)
      attrs[i] = colour ? (attrs[i] & ~TXT_ATTR_ON_VALUES_MASK) | atr : attrs[i] | atr;
  };
  if (region_to > region_from) paint(region_from, region_to, hl.region);
  if (mIsearchMatch) paint(pre + mIsearchMatch->first, pre + mIsearchMatch->second, hl.isearch);
  if (mAutoSuffix and mAutoSuffix->len > 0 and mAutoSuffix->end <= mBuf.text.size())
    paint(pre + mAutoSuffix->end - mAutoSuffix->len, pre + mAutoSuffix->end, hl.suffix);
  if (mLastWasYank and mYankB < mYankE) paint(pre + mYankB, pre + mYankE, hl.paste);
  if (not mRegionHighlights.empty()) {
    // $region_highlight counts characters: where each starts.  A `P`
    // entry counts from the start of $PREDISPLAY, others from the
    // buffer's.
    vec<s::size_t> at;
    int pre_chars = 0;
    for (s::size_t i = 0; i < t.size(); i = next_char(t, i)) {
      if (i < pre) ++pre_chars;
      at.push_back(i);
    }
    at.push_back(t.size());
    int last = static_cast<int>(at.size()) - 1;
    auto byte = [&at, last](int n) { return at[static_cast<s::size_t>(s::clamp(n, 0, last))]; };
    // (start <= position < end, as zrefresh tests it: a start before the
    // line counts from its first character.)
    for (const auto& rh : mRegionHighlights) {
      int off = rh.predisplay ? 0 : pre_chars;
      int from = rh.start + off, to = rh.end + off;
      if (to > s::max(from, 0)) paint(byte(from), byte(to), rh.atr);
    }
  }
  zattr shown = 0;
  auto show_attr = [&](zattr atr) {
    str sgr = attr_sgr(shown, atr, mZle.colour_codes);
    if (not sgr.empty()) lay.zero_width(sgr);
    shown = atr;
  };
  for (s::size_t i = 0; i < t.size();) {
    zattr atr = attrs[i];
    if (i == cursor) {
      if (lay.col >= cols) lay.newline();
      cur_row = lay.row;
      cur_col = lay.col;
    }
    s::size_t len;
    char32_t c = utf8_decode(t, i, len);
    if (c == '\n') {
      show_attr(0);
      lay.newline();
    } else if (c == '\t') {
      // A tab: blanks to the next multiple of 8 columns (zsh's zrefresh).
      show_attr(atr);
      for (int n = 8 - lay.col % 8; n > 0; --n) lay.put(" ", 1);
    } else if (c < 0x20 or c == 0x7f) {
      // A special character: zle_highlight's special, whose colours win.
      show_attr(hl.special & (TXTFGCOLOUR | TXTBGCOLOUR)
                  ? hl.special | (atr & ~TXT_ATTR_COLOUR_ON_MASK) : hl.special | atr);
      char caret[3] = {'^', static_cast<char>(c == 0x7f ? '?' : (c | 0x40)), 0};
      lay.put(caret, 2);
    } else {
      show_attr(atr);
      int w = char_width(c);
      if (w == 0 and lay.col == 0) w = 1;   // a stray combining mark
      lay.put(strv(t).substr(i, len), w);
    }
    i += len;
  }
  show_attr(0);
  if (cur_row < 0) {
    cur_row = lay.row;
    cur_col = lay.col;
  }
  int end_row = lay.row, end_col = lay.col;
  mEndRow = end_row;

  // RPROMPT on the prompt's last row, when the line fits beside it.
  bool final_draw = mFinalDraw;
  if (not mRPromptText.empty() and not (final_draw and mOpts.get(OPT_TRANSIENTRPROMPT))) {
    int rw = PromptRenderer::visual_width(mRPromptText);
    int at = cols - rw - 1;
    if (end_row == prompt_row and end_col < at and mRPromptText.find('\n') == str::npos) {
      lay.out += tc("nd", at - end_col);
      lay.out += PromptRenderer::strip_markers(mRPromptText);
      end_col = at + rw;
    }
  }
  if (final_draw) {
    cur_row = end_row;
    cur_col = end_col;
  }

  // Below the line: the message (made printable where it was made), then
  // the listing, cut to the width.
  str below = mMessage;
  if (not mListing.empty() and not final_draw) {
    if (not below.empty()) below += '\n';
    below += mListing;
  }
  if (not below.empty() and not final_draw) {
    s::size_t at = 0;
    while (at <= below.size()) {
      auto nl = below.find('\n', at);
      strv line = strv(below).substr(at, nl == str::npos ? str::npos : nl - at);
      at = nl == str::npos ? below.size() + 1 : nl + 1;
      lay.newline();
      int w = 0;
      s::size_t cut = 0;
      for (s::size_t i = 0; i < line.size();) {
        if (line[i] == '\x1b') {   // escape sequences in a listing take no room
          s::size_t j = i + 1;
          if (j < line.size() and line[j] == '[') {
            ++j;
            while (j < line.size() and not (line[j] >= 0x40 and line[j] <= 0x7e)) ++j;
          }
          i = cut = s::min(j + 1, line.size());
          continue;
        }
        s::size_t len;
        int cw = char_width(utf8_decode(line, i, len));
        if (w + cw > cols - 1) break;
        w += cw;
        i += len;
        cut = i;
      }
      lay.out += line.substr(0, cut);
      lay.out += "\x1b[0m";
      lay.col = w;
      end_row = lay.row;
      end_col = lay.col;
    }
  }

  seq += lay.out;
  // From the end of what was written back to the cursor.
  if (end_row > cur_row) seq += tc("up", end_row - cur_row);
  seq += "\r";
  if (cur_col > 0) seq += tc("nd", cur_col);
  mCursorRow = cur_row;
  mDrawn     = true;
  mTrashed   = false;
  write_out(seq);
}

void Editor::finish_display() {
  mMessage.clear();
  mFinalDraw = true;
  refresh();
  mFinalDraw = false;
  mListing.clear();
  write_out("\r\n");
  mDrawn     = false;
  mCursorRow = 0;
}

// zsh's trashzle: the line stays on the screen; the cursor goes to the
// start of the row below it, and what was below (a message, a listing)
// goes.
void Editor::trash() {
  if (not mDrawn) return;
  str seq = "\r";
  for (int row = mCursorRow; row <= mEndRow; ++row) seq += '\n';
  seq += tc("cd");
  write_out(seq);
  mDrawn     = false;
  mTrashed   = true;
  mCursorRow = 0;
}


// showmsg: each character through wcs_nicechar, a newline kept as one.
str Editor::nice_message(strv msg) {
  str out;
  for (s::size_t i = 0, len = 1; i < msg.size(); i += len) {
    char32_t c = utf8_decode(msg, i, len);
    auto byte = static_cast<unsigned char>(msg[i]);
    if (c == '\n') {
      out += '\n';
    } else if (len == 1 and byte >= 0x80) {
      out += nice_byte(byte);   // no character: MB_INVALID
    } else if (s::iswprint(static_cast<wint_t>(c))) {
      out.append(msg.substr(i, len));
    } else if (c < 0x100) {
      out += nice_byte(static_cast<unsigned char>(c));
    } else {
      char code[16];
      s::snprintf(code, sizeof code, c >= 0x10000 ? "\\U%.8x" : "\\u%.4x",
                  static_cast<unsigned>(c));
      out += code;
    }
  }
  return out;
}

// The status line (zle_refresh.c): a control character, newline too, as
// `^` and the character 64 on (`?` for DEL and the like).
str Editor::status_text(strv text) {
  str out;
  for (s::size_t i = 0, len = 1; i < text.size(); i += len) {
    char32_t c = utf8_decode(text, i, len);
    auto byte = static_cast<unsigned char>(text[i]);
    if (len == 1 and byte >= 0x80) {
      out += nice_byte(byte);
    } else if (c < 0x20 or c == 0x7f or (c >= 0x80 and c < 0xa0)) {
      out += '^';
      utf8_append(out, (c & ~char32_t{0x80}) > 31 ? char32_t{'?'} : (c | char32_t{'@'}));
    } else {
      out.append(text.substr(i, len));
    }
  }
  return out;
}

}  // namespace jfsh
