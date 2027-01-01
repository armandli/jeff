#include <jfsh/editor/editor.h>

// The display: the prompt, the buffer and RPROMPT, then any message or
// completion list below them, laid out in rows of cells (zsh's video
// buffer).  Rows are broken by the editor, not left to the terminal's
// auto-margin, so where the cursor ends up is always known; a row that
// fills the width exactly is followed by a fresh one (B26).  A line
// taller than the terminal shows in a window around the cursor, as zsh's
// does.  Each refresh writes only the cells that changed since the last
// (inserting or deleting characters when a row's text just moved), so a
// key in a long line costs a few bytes; the first draw, and any after the
// width changed, writes it all from the prompt's first row (B27).

#include <cstdio>
#include <cwctype>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <iterator>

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

// The SGR sequence that puts the attributes `text`'s SGR sequences leave
// on back after a reset: what zsh restores after RPROMPT (the main
// prompt's attributes, its pmpt_attr), as the buffer is drawn with them.
str sgr_state_after(strv text) {
  // Intensity, italic, underline, blink, reverse, conceal, strike, fg, bg.
  str on[9];
  for (s::size_t i = text.find("\x1b["); i != strv::npos; i = text.find("\x1b[", i + 1)) {
    s::size_t j = i + 2;
    while (j < text.size() and (s::isdigit(static_cast<unsigned char>(text[j])) or text[j] == ';'
                                or text[j] == ':'))
      ++j;
    if (j >= text.size() or text[j] != 'm') continue;
    vec<str> ps;
    strv body = text.substr(i + 2, j - i - 2);
    for (s::size_t a = 0;;) {
      s::size_t b = body.find(';', a);
      ps.emplace_back(body.substr(a, b == strv::npos ? strv::npos : b - a));
      if (b == strv::npos) break;
      a = b + 1;
    }
    for (s::size_t k = 0; k < ps.size(); ++k) {
      int n = ps[k].empty() ? 0 : s::atoi(ps[k].c_str());
      if (n == 0) {
        for (auto& o : on) o.clear();
      } else if (n == 1 or n == 2) {
        on[0] = ps[k];
      } else if (n >= 3 and n <= 9 and n != 6) {
        on[n == 3 ? 1 : n == 4 ? 2 : n == 5 ? 3 : n == 7 ? 4 : n == 8 ? 5 : 6] = ps[k];
      } else if (n == 22) {
        on[0].clear();
      } else if (n >= 23 and n <= 29 and n != 26) {
        on[n == 23 ? 1 : n == 24 ? 2 : n == 25 ? 3 : n == 27 ? 4 : n == 28 ? 5 : 6].clear();
      } else if ((n >= 30 and n <= 37) or (n >= 90 and n <= 97)) {
        on[7] = ps[k];
      } else if ((n >= 40 and n <= 47) or (n >= 100 and n <= 107)) {
        on[8] = ps[k];
      } else if (n == 38 or n == 48) {
        str& slot = on[n == 38 ? 7 : 8];
        s::size_t more = k + 1 < ps.size() and ps[k + 1] == "5" ? 2
                       : k + 1 < ps.size() and ps[k + 1] == "2" ? 4 : 0;
        slot = ps[k];
        for (s::size_t m = 1; m <= more and k + m < ps.size(); ++m) slot += ";" + ps[k + m];
        k += more;
      } else if (n == 39) {
        on[7].clear();
      } else if (n == 49) {
        on[8].clear();
      }
    }
  }
  str codes;
  for (const auto& o : on)
    if (not o.empty()) codes += ";" + o;
  return "\x1b[0" + codes + "m";
}

// Lays text out in rows of `cols` columns, a cell for each character.
struct Layout {
  explicit Layout(int width) : cols(width) {}

  int row() const noexcept { return static_cast<int>(rows.size()) - 1; }
  void newline() {
    rows.emplace_back();
    col = 0;
  }
  // A character `width` wide goes on the next row when it doesn't fit.
  void make_room(int width) {
    if (col + width > cols and col > 0) newline();
  }
  void put(ScreenCell cell) {
    make_room(cell.width);
    col += cell.width;
    rows.back().push_back(s::move(cell));
    if (col >= cols) newline();
  }
  void put(strv bytes, int width, zattr atr, s::uint8_t off = 0) {
    put(ScreenCell{str(bytes), atr, static_cast<s::uint16_t>(width), false, false, off});
  }
  void put_opaque(strv bytes, int width) {
    put(ScreenCell{str(bytes), 0, static_cast<s::uint16_t>(width), true, false});
  }
  void zero_width(strv bytes) {
    if (not bytes.empty()) rows.back().push_back(ScreenCell{str(bytes), 0, 0, true, false});
  }
  // %G: columns the terminal moved over for text written as zero width.
  void glitch(int n) {
    if (n <= 0) return;
    col += n;
    rows.back().push_back(ScreenCell{{}, 0, static_cast<s::uint16_t>(n), true, false});
    if (col >= cols) newline();
  }

  vec<ScreenRow> rows = vec<ScreenRow>(1);
  int cols;
  int col = 0;
};

int row_width(const ScreenRow& row) {
  int w = 0;
  for (const auto& c : row) w += c.width;
  return w;
}

// Appends a prompt (expanded, with zero-width markers) to the layout.
void lay_out_prompt(Layout& lay, strv p) {
  for (s::size_t i = 0; i < p.size();) {
    char c = p[i];
    if (c == PROMPT_ZW_START) {
      auto end = p.find(PROMPT_ZW_END, i);
      if (end == strv::npos) end = p.size();
      // (%G inside: the text written, then the columns it takes.)
      strv zw = p.substr(i + 1, end - i - 1);
      int glitches = static_cast<int>(s::count(zw.begin(), zw.end(), PROMPT_GLITCH));
      str text;
      s::remove_copy(zw.begin(), zw.end(), s::back_inserter(text), PROMPT_GLITCH);
      lay.zero_width(text);
      lay.glitch(glitches);
      i = end + 1;
      continue;
    }
    if (c == PROMPT_GLITCH) {
      lay.glitch(1);
      ++i;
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
    int w = ch < 0x20 ? 0 : char_width(ch);
    if (w > 0) lay.put_opaque(p.substr(i, len), w);
    else       lay.zero_width(p.substr(i, len));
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

// (A line can start inside a code: one with a newline, as `ec=…\n`.)
str listing_text(strv rows, bool codes_only) {
  str out;
  bool code = rows.find(LISTING_CODE_OFF) < rows.find(LISTING_CODE_ON);
  for (s::size_t i = 0; i < rows.size(); code = not code) {
    strv mark = code ? LISTING_CODE_OFF : LISTING_CODE_ON;
    s::size_t e = rows.find(mark, i);
    if (code or not codes_only) out += rows.substr(i, e == strv::npos ? strv::npos : e - i);
    if (e == strv::npos) break;
    i = e + mark.size();
  }
  return out;
}

str Editor::tc(strv cap, int n) {
  // zsh's tcmultout: up and left one at a time while that is shorter than
  // the counted move (xterm's cuu1 `\e[A` and cub1 `^H` against the eight
  // characters of cuu and cub); right always counted (tc_rightcurs).
  if ((cap == "up" or cap == "le") and n > 0 and (cap == "up" ? 3 : 1) * n < 8) {
    str out;
    for (int i = 0; i < n; ++i) out += tc(cap);
    return out;
  }
  if (not mZle.tc_function or not mZle.hooks.call_function) {
    if (cap == "up") return n < 0 ? str("\x1b[A") : "\x1b[" + s::to_string(n) + "A";
    if (cap == "nd") return "\x1b[" + s::to_string(s::max(n, 1)) + "C";
    if (cap == "le") return n < 0 ? str("\b") : "\x1b[" + s::to_string(n) + "D";
    if (cap == "cd") return "\x1b[J";
    if (cap == "cl") return "\x1b[H\x1b[2J";
    if (cap == "ce") return "\x1b[K";
    if (cap == "ic") return "\x1b[" + s::to_string(n) + "@";
    if (cap == "dc") return "\x1b[" + s::to_string(n) + "P";
    return {};
  }
  // The capability with a count (UP, RI, LE, IC, DC): tcout_via_func
  // passes the name and the count, and what the function leaves in $REPLY
  // goes out instead.
  vec<str> args;
  if (n > 1 or (cap == "nd" and n > 0)) {
    strv many = cap == "up"   ? "UP"
                : cap == "nd" ? "RI"
                : cap == "le" ? "LE"
                : cap == "ic" ? "IC"
                              : "DC";
    args = {str(many), s::to_string(n)};
  } else {
    args = {str(cap)};
  }
  if (mZle.hooks.call_function(*mZle.tc_function, args).status < 0) return {};
  return mZle.param("REPLY");
}

// The display laid out: its rows from the prompt's first, where the cursor
// goes and the line's last row.
struct Editor::Display {
  vec<ScreenRow> rows;
  int cur_row = 0, cur_col = 0;
  int end_row = 0;
  int scrolls = 0;   // zsh's numscrolls
};

Editor::Display Editor::lay_out(int cols) {
  Layout lay(cols);
  lay_out_prompt(lay, mPromptText);
  const int prompt_row = lay.row();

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
  // What a highlight turns on is turned off again after its last
  // character, or the line's (zsh's base_atr_off).
  vec<zattr> attrs(t.size(), hl.deflt);
  vec<s::uint8_t> offs(t.size(), 0);
  auto paint = [&](s::size_t from, s::size_t to, zattr atr) {
    to = s::min(to, attrs.size());
    bool colour = atr & (TXTFGCOLOUR | TXTBGCOLOUR);
    for (s::size_t i = from; i < to; ++i)
      attrs[i] = colour ? (attrs[i] & ~TXT_ATTR_ON_VALUES_MASK) | atr : attrs[i] | atr;
    if (to > from) offs[prev_char(t, to)] |= static_cast<s::uint8_t>(atr & TXT_ATTR_ON_MASK);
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
  auto mark_cursor = [&](s::size_t i, int width) {
    if (i != cursor) return;
    lay.make_room(width);
    cur_row = lay.row();
    cur_col = lay.col;
  };
  for (s::size_t i = 0; i < t.size();) {
    zattr atr = attrs[i];
    s::uint8_t off = offs[i];
    s::size_t len;
    char32_t c = utf8_decode(t, i, len);
    if (c == '\n') {
      mark_cursor(i, 0);
      lay.newline();
    } else if (c == '\t') {
      // A tab: blanks to the next multiple of 8 columns, or the next row
      // when that is the margin or past it (zsh's zrefresh).
      mark_cursor(i, 1);
      if ((lay.col | 7) + 1 >= cols) lay.newline();
      else for (int n = 8 - lay.col % 8; n > 0; --n) lay.put(" ", 1, atr, n == 1 ? off : 0);
    } else if (c < 0x20 or c == 0x7f) {
      // A special character: zle_highlight's special, whose colours win.
      zattr sp = hl.special & (TXTFGCOLOUR | TXTBGCOLOUR)
               ? hl.special | (atr & ~TXT_ATTR_COLOUR_ON_MASK) : hl.special | atr;
      mark_cursor(i, 2);
      lay.make_room(2);
      lay.put("^", 1, sp);
      // (Everything off after it: zsh's all_atr_off.)
      lay.put(str(1, static_cast<char>(c == 0x7f ? '?' : (c | 0x40))), 1, sp,
              static_cast<s::uint8_t>(sp & TXT_ATTR_ON_MASK));
    } else {
      int w = char_width(c);
      if (w == 0 and lay.col == 0) w = 1;   // a stray combining mark
      mark_cursor(i, w);
      if (w == 0 and not lay.rows.back().empty()) {
        // A combining mark: part of the character before it.
        lay.rows.back().back().text.append(t, i, len);
        lay.rows.back().back().off |= off;
      } else {
        lay.put(strv(t).substr(i, len), w, atr, off);
      }
    }
    i += len;
  }
  if (cur_row < 0) {
    cur_row = lay.row();
    cur_col = lay.col;
  }
  int end_row = lay.row(), end_col = lay.col;

  // Below the line: the message (made printable where it was made),
  // wrapped as zsh's showmsg does, then the listing, each line cut to the
  // width.
  const bool final_draw = mFinalDraw;
  vec<ScreenRow> below;
  auto add_lines = [&](strv text, bool wrap) {
    for (s::size_t at = 0; at <= text.size();) {
      auto nl = text.find('\n', at);
      strv line = text.substr(at, nl == strv::npos ? strv::npos : nl - at);
      at = nl == strv::npos ? text.size() + 1 : nl + 1;
      for (;;) {
        int w = 0;
        s::size_t cut = 0;
        bool more = false;
        // The rest of a colour code begun on the line before.
        if (s::size_t off = line.find(LISTING_CODE_OFF); off < line.find(LISTING_CODE_ON))
          cut = off + LISTING_CODE_OFF.size();
        for (s::size_t i = cut; i < line.size();) {
          if (line.substr(i).starts_with(LISTING_CODE_ON)) {   // a colour code
            s::size_t e = line.find(LISTING_CODE_OFF, i);
            i = cut = e == strv::npos ? line.size() : e + LISTING_CODE_OFF.size();
            continue;
          }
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
          // (listlist's lines may fill the row.)
          if (w + cw > (wrap or mListingOnce ? cols : cols - 1)) {
            more = wrap;
            break;
          }
          w += cw;
          i += len;
          cut = i;
        }
        // A line cut short keeps its colour codes (the end code after the
        // text).
        str row_text = listing_text(line.substr(0, cut));
        if (not more) row_text += listing_text(line.substr(cut), true);
        if (not row_text.empty()) row_text += "\x1b[0m";
        ScreenRow row;
        if (not row_text.empty() or w > 0)
          row.push_back(ScreenCell{s::move(row_text), 0, static_cast<s::uint16_t>(w), true, false});
        below.push_back(s::move(row));
        if (not more or cut == 0) break;
        line.remove_prefix(cut);
      }
    }
  };
  if (not final_draw) {
    if (not mMessage.empty()) add_lines(mMessage, true);
    if (not mListing.empty()) add_lines(mListing, false);
  }

  // zsh's nextline and scrollwindow: the rows from the prompt's last one
  // to the line's last one show in a window as high as the terminal.  Past
  // its last row the window scrolls half its height at a time while the
  // cursor is still to come (or on its last row); once the cursor is
  // shown, the rest is left out.  The scrolls of the last refresh are
  // made again, so the window doesn't jump about.
  Display d;
  const int winh = s::max(2, terminal_height() - static_cast<int>(below.size()));
  const int n = end_row - prompt_row + 1;
  const int cw = cur_row - prompt_row;
  int top = 0, last = n - 1;
  bool more_end = false;
  if (n > winh) {
    int ln = 0, canscroll = 0;
    for (int i = 0; i + 1 < n; ++i) {
      if (ln != winh - 1) {
        ++ln;
        continue;
      }
      int nvln = cw <= i ? cw - top : -1;
      if (canscroll == 0) {
        if (nvln != -1 and nvln != winh - 1
            and (d.scrolls != mNumScrolls - 1 or nvln <= winh / 2)) {
          last     = i;
          more_end = true;
          break;
        }
        ++d.scrolls;
        canscroll = winh / 2;
      }
      --canscroll;
      ++top;
    }
    last = s::min(last, top + winh - 1);
  }
  d.rows.assign(s::make_move_iterator(lay.rows.begin()),
                s::make_move_iterator(lay.rows.begin() + prompt_row));
  for (int i = top; i <= last; ++i)
    d.rows.push_back(s::move(lay.rows[static_cast<s::size_t>(prompt_row + i)]));
  if (top > 0) {
    // ">...." where the window's first row was, after the prompt (which
    // stays on the screen).
    ScreenRow first;
    for (auto& c : lay.rows[static_cast<s::size_t>(prompt_row)]) {
      if (not c.opaque) break;
      first.push_back(s::move(c));
    }
    for (char c : strv(">....")) first.push_back(ScreenCell{str(1, c), 0, 1, false, false});
    d.rows[static_cast<s::size_t>(prompt_row)] = s::move(first);
  }
  if (more_end) {
    // " <.... " at the end of the window's last row: more text past it.
    ScreenRow& row = d.rows.back();
    int w = 0;
    s::size_t keep = 0;
    while (keep < row.size() and w + row[keep].width <= cols - 7) w += row[keep++].width;
    row.resize(keep);
    for (; w < cols - 7; ++w) row.push_back(ScreenCell{" ", 0, 1, false, false});
    for (char c : strv(" <.... ")) row.push_back(ScreenCell{str(1, c), 0, 1, false, false});
  }
  d.cur_row = prompt_row + cw - top;
  d.cur_col = cur_col;
  d.end_row = prompt_row + last - top;
  if (last != n - 1) end_col = row_width(d.rows.back());

  // RPROMPT on the prompt's last row, when what is on that row leaves room
  // for it (zsh's put_rpmpt: not with the window scrolled, not when it has
  // a tab or more than one line).
  if (not mRPromptText.empty() and not (final_draw and mOpts.get(OPT_TRANSIENTRPROMPT))
      and top == 0 and mRPromptText.find_first_of("\n\t") == str::npos) {
    int rw = PromptRenderer::visual_width(mRPromptText);
    int at = cols - rw - 1;
    ScreenRow& row = d.rows[static_cast<s::size_t>(prompt_row)];
    int w = row_width(row);
    if (w < at) {
      // (Blanks a column each, so a key typed before them changes one.)
      for (; w < at; ++w) row.push_back(ScreenCell{" ", 0, 1, false, true});
      row.push_back(ScreenCell{mRPromptCell, 0, static_cast<s::uint16_t>(rw), true, false});
      if (d.end_row == prompt_row) end_col = at + rw;
    }
  }
  if (final_draw) {
    d.cur_row = d.end_row;
    d.cur_col = end_col;
  }
  for (auto& row : below) d.rows.push_back(s::move(row));
  return d;
}

// Writes cells and moves the cursor about the rows drawn, from where it
// is: zsh's moveto and refreshline, without its costs.
struct Editor::ScreenWriter {
  ScreenWriter(Editor& e, int width) : ed(e), cols(width) {}

  void move_to(int r, int c) {
    bool from_start = wrapped;
    if (r < row) {
      out += ed.tc("up", row - r);
    } else if (r > row) {
      // (Down a row with a newline, which scrolls when it is the
      // terminal's last: rows below the old ones are new.)
      out.append(static_cast<s::size_t>(r - row), '\n');
      from_start = true;
    }
    row = r;
    if (from_start or (c == 0 and col != 0)) {
      out += '\r';
      if (c > 0) out += ed.tc("nd", c);
    } else if (c < col) {
      // (zsh's singmoveto: left from where it is, but to the row's start
      // with a return.)
      out += ed.tc("le", col - c);
    } else if (c > col) {
      out += ed.tc("nd", c - col);
    }
    col     = c;
    wrapped = false;
  }
  void set_attr(zattr a) {
    out += attr_sgr(atr, a, ed.mZle.colour_codes);
    atr = a;
  }
  // `fresh`: on a cleared row, where blanks needn't be written.
  void put(const ScreenCell& c, bool fresh) {
    set_attr(c.opaque ? 0 : c.atr);
    if (c.gap and fresh) out += ed.tc("nd", c.width);
    else                 out += c.text;
    if (c.off and not c.opaque) {
      out += attr_off_sgr(c.off, ed.mZle.colour_codes);
      atr = attr_after_off(atr, c.off);
    }
    col += c.width;
    if (col >= cols) {
      col     = cols;
      wrapped = true;
    }
  }
  void put(const ScreenRow& cells, s::size_t from, s::size_t to, bool fresh) {
    to = s::min(to, cells.size());
    for (s::size_t i = from; i < to; ++i) {
      if (fresh and cells[i].gap) {
        // A run of blanks on a cleared row: moved over at once.
        int n = 0;
        for (; i < to and cells[i].gap; ++i) n += cells[i].width;
        --i;
        set_attr(0);
        out += ed.tc("nd", n);
        col += n;
        continue;
      }
      put(cells[i], fresh);
    }
    set_attr(0);
  }
  void clear_eol() {
    if (wrapped) return;
    out += ed.tc("ce");
  }

  // Row `r` from `old` to `now` (zsh's refreshline): from the first cell
  // that differs, written over, or with characters inserted or deleted
  // before what stays when that is cheaper (a key typed in the middle of
  // a long line).
  void update(int r, const ScreenRow& old, const ScreenRow& now) {
    s::size_t f = 0;
    while (f < old.size() and f < now.size() and old[f] == now[f]) ++f;
    if (f == old.size() and f == now.size()) return;
    // The prompt's cells: their attributes come from escapes before them.
    if (f < now.size() and now[f].opaque) f = 0;
    int fcol = 0;
    for (s::size_t i = 0; i < f; ++i) fcol += now[i].width;
    const int old_w = row_width(old), now_w = row_width(now);

    // Written over: up to the last cell that differs, when the two end in
    // the same column (else to the end, clearing what is left).
    s::size_t l = now.size();
    if (old_w == now_w) {
      s::size_t a = old.size(), b = now.size();
      while (a > f and b > f and old[a - 1] == now[b - 1]) {
        --a;
        --b;
      }
      l = b;
    }
    auto cost = [](const ScreenRow& cells, s::size_t from, s::size_t to) {
      s::size_t n = 0;
      for (s::size_t i = from; i < to and i < cells.size(); ++i) n += cells[i].text.size() + 1;
      return n;
    };
    s::size_t plain = cost(now, f, l);

    // Inserted (k cells at f, what was there moving right) or deleted (k
    // cells at f, what follows moving left).
    auto plain_cells = [](const ScreenRow& cells, s::size_t from) {
      for (s::size_t i = from; i < cells.size(); ++i)
        if (cells[i].opaque or cells[i].gap) return false;
      return true;
    };
    s::size_t best = plain, best_k = 0;
    bool insert = false;
    if (f < now.size() and f < old.size() and plain > 16 and plain_cells(now, f)
        and plain_cells(old, f)) {
      const s::size_t kmax = s::min<s::size_t>(64, s::max(now.size(), old.size()) - f);
      for (s::size_t k = 1; k <= kmax; ++k) {
        // Insert: now[f+k+j] == old[f+j].
        if (f + k <= now.size()) {
          s::size_t m = s::min(now.size() - f - k, old.size() - f), j = 0;
          while (j < m and now[f + k + j] == old[f + j]) ++j;
          if (j == m and m > 0) {
            s::size_t c = 8 + cost(now, f, f + k) + cost(now, f + k + m, now.size());
            if (c < best) { best = c; best_k = k; insert = true; }
          }
        }
        // Delete: now[f+j] == old[f+k+j].
        if (f + k <= old.size()) {
          s::size_t m = s::min(now.size() - f, old.size() - f - k), j = 0;
          while (j < m and now[f + j] == old[f + k + j]) ++j;
          if (j == m and m > 0) {
            s::size_t c = 8 + cost(now, f + m, now.size());
            if (c < best) { best = c; best_k = k; insert = false; }
          }
        }
      }
    }
    move_to(r, fcol);
    if (best_k == 0) {
      put(now, f, l, false);
      if (l == now.size() and now_w < old_w) clear_eol();
      return;
    }
    if (insert) {
      int w = 0;
      for (s::size_t i = f; i < f + best_k; ++i) w += now[i].width;
      out += ed.tc("ic", w);
      put(now, f, f + best_k, false);
      // What moved right ends where the old row did, w further on: the
      // rest of the new row after it, or a clear when that is shorter.
      s::size_t m = s::min(now.size() - f - best_k, old.size() - f);
      s::size_t rest = f + best_k + m;
      int rest_col = fcol;
      for (s::size_t i = f; i < rest; ++i) rest_col += now[i].width;
      if (rest < now.size()) {
        move_to(r, rest_col);
        put(now, rest, now.size(), false);
      } else if (old_w + w > now_w and now_w < cols) {
        move_to(r, now_w);
        clear_eol();
      }
      return;
    }
    int w = 0;
    for (s::size_t i = f; i < f + best_k; ++i) w += old[i].width;
    out += ed.tc("dc", w);
    // The terminal's blanks after what moved left: the rest of the new row
    // after it.
    s::size_t m = s::min(now.size() - f, old.size() - f - best_k);
    s::size_t rest = f + m;
    if (rest < now.size()) {
      int rest_col = fcol;
      for (s::size_t i = f; i < rest; ++i) rest_col += now[i].width;
      move_to(r, rest_col);
      put(now, rest, now.size(), false);
    } else if (old_w - w > now_w) {
      move_to(r, now_w);
      clear_eol();
    }
  }

  Editor& ed;
  str     out;
  zattr   atr = 0;
  int     cols;
  int     row = 0, col = 0;
  // The last column was written: the cursor waits there to wrap, so a
  // move goes from the row's start.
  bool    wrapped = false;
};

void Editor::refresh() {
  assist_refresh();
  int cols  = s::max(terminal_width(), 2);
  int lines = terminal_height();
  Display d = lay_out(cols);
  ScreenWriter w(*this, cols);
  if (not mDrawn or mResetNeeded or cols != mCols or lines != mLines) {
    mResetNeeded = false;
    // All of it, from the prompt's first row (zsh's resetneeded after a
    // SIGWINCH): up the rows drawn, no further than the screen's top.
    // (A terminal that reflowed the rows at a new width has them
    // elsewhere; going up further would clear output on one that didn't,
    // and zsh too counts the rows as drawn.)
    // (Else the cursor is where the prompt starts: zleread's PROMPT_CR
    // or trashzle put it there.)  Then the attributes off and the rest of
    // the screen cleared, as zsh's zrefresh with resetneeded.
    if (mDrawn) {
      int up = s::min(mCursorRow, lines - 1);
      if (up > 0) w.out += tc("up", up);
      w.out += "\r";
    }
    w.out += "\x1b[0m\x1b[27m\x1b[24m" + tc("cd");
    for (s::size_t r = 0; r < d.rows.size(); ++r) {
      if (r > 0) {
        w.out += "\r\n";
        w.row     = static_cast<int>(r);
        w.col     = 0;
        w.wrapped = false;
      }
      w.put(d.rows[r], 0, d.rows[r].size(), true);
    }
  } else {
    // Only the cells that changed.
    w.row = mCursorRow;
    w.col = mCursorCol;
    for (s::size_t r = 0; r < d.rows.size(); ++r) {
      if (r < mScreen.size()) {
        w.update(static_cast<int>(r), mScreen[r], d.rows[r]);
        continue;
      }
      // A row not drawn before: what is there (a listing left below the
      // line) is cleared after it.
      w.move_to(static_cast<int>(r), 0);
      w.put(d.rows[r], 0, d.rows[r].size(), false);
      w.clear_eol();
    }
    if (mScreen.size() > d.rows.size()) {
      // Rows no longer used: cleared to the screen's end, or one by one
      // when a listing was left below them (zsh clears only the rows it
      // used).
      if (mListingLeft) {
        for (s::size_t r = d.rows.size(); r < mScreen.size(); ++r) {
          w.move_to(static_cast<int>(r), 0);
          w.clear_eol();
        }
      } else {
        w.move_to(static_cast<int>(d.rows.size()), 0);
        w.out += tc("cd");
      }
    }
  }
  w.move_to(d.cur_row, d.cur_col);
  mScreen     = s::move(d.rows);
  if (mListingOnce and not mListing.empty()) {
    // zsh's listlist (list-expand): the listing is written below the line
    // and left there; it isn't drawn again, nor cleared, by later
    // refreshes, only written over.
    auto rows = static_cast<s::size_t>(1 + s::count(mListing.begin(), mListing.end(), '\n'));
    mScreen.resize(mScreen.size() - s::min(rows, mScreen.size()));
    mListing.clear();
    mListingLeft = true;
  }
  mListingOnce = false;
  if (not mListing.empty() and not mFinalDraw) mListingShown = true;
  mCursorRow  = d.cur_row;
  mCursorCol  = d.cur_col;
  mEndRow     = d.end_row;
  mNumScrolls = d.scrolls;
  mCols       = cols;
  mLines      = lines;
  mDrawn      = true;
  mTrashed    = false;
  if (not w.out.empty()) write_out(w.out);
}

void Editor::finish_display() {
  mMessage.clear();
  mFinalDraw = true;
  refresh();
  mFinalDraw = false;
  mListing.clear();
  // (A listing left below the line goes: zsh's trashzle with clearflag.)
  write_out(s::exchange(mListingLeft, false) ? "\r\n" + tc("cd") : str("\r\n"));
  mDrawn     = false;
  mCursorRow = 0;
}

// RPROMPT's cell: its text, then the attributes the main prompt left,
// which the buffer is drawn with (zsh's put_rpmpt resets to its
// pmpt_attr).  Made once for each expansion of the prompts.
void Editor::rprompt_cell_text() {
  mRPromptCell = PromptRenderer::strip_markers(mRPromptText)
               + sgr_state_after(PromptRenderer::strip_markers(mPromptText));
}

// zsh's trashzle: the line stays on the screen; the cursor goes to the
// start of the row below it, and what was below (a message, a listing)
// goes.
void Editor::trash() {
  if (not mDrawn) return;
  str seq = "\r";
  for (int row = mCursorRow; row <= mEndRow; ++row) seq += '\n';
  // (Cleared only when something is drawn there, as zsh's trashzle clears
  // only with clearflag, a list kept below the line.)
  if (static_cast<int>(mScreen.size()) > mEndRow + 1 or mListingLeft) seq += tc("cd");
  write_out(seq);
  mListingLeft = false;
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
