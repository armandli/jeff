#ifndef JFSH_EDITOR_HIGHLIGHT_H
#define JFSH_EDITOR_HIGHLIGHT_H
// jfsh/editor/highlight.h — text attributes for the line editor's display:
// $zle_highlight and $region_highlight.
//
// Mirrors zsh's zattr (zsh.h) and match_highlight / output_highlight
// (prompt.c): an attribute is a set of TXT* bits with the foreground and
// background colours packed above them, so highlights merge as zsh's
// zrefresh merges them.

#include <cstdint>

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

using zattr = s::uint64_t;

constexpr zattr TXTBOLDFACE        = 0x0001;
constexpr zattr TXTSTANDOUT        = 0x0002;
constexpr zattr TXTUNDERLINE       = 0x0004;
constexpr zattr TXTFGCOLOUR        = 0x0008;
constexpr zattr TXTBGCOLOUR        = 0x0010;
constexpr zattr TXT_ATTR_ON_MASK   = 0x001f;
constexpr zattr TXTNOFGCOLOUR      = 0x0100;   // fg=default
constexpr zattr TXTNOBGCOLOUR      = 0x0200;   // bg=default
constexpr zattr TXT_ERROR          = 0x0800;
constexpr zattr TXT_ATTR_FG_24BIT  = 0x4000;
constexpr zattr TXT_ATTR_BG_24BIT  = 0x8000;
constexpr int   TXT_ATTR_FG_COL_SHIFT = 16;
constexpr int   TXT_ATTR_BG_COL_SHIFT = 40;
constexpr zattr TXT_ATTR_FG_COL_MASK  = 0x0000'00ff'ffff'0000;
constexpr zattr TXT_ATTR_BG_COL_MASK  = 0xffff'ff00'0000'0000;
// The bits a colour entry replaces when regions overlap
// (TXT_ATTR_ON_VALUES_MASK).
constexpr zattr TXT_ATTR_ON_VALUES_MASK =
  TXT_ATTR_ON_MASK | TXT_ATTR_FG_COL_MASK | TXT_ATTR_BG_COL_MASK
  | TXT_ATTR_FG_24BIT | TXT_ATTR_BG_24BIT;
constexpr zattr TXT_ATTR_COLOUR_ON_MASK =
  TXTFGCOLOUR | TXTBGCOLOUR | TXT_ATTR_FG_COL_MASK | TXT_ATTR_BG_COL_MASK
  | TXT_ATTR_FG_24BIT | TXT_ATTR_BG_24BIT;

// zsh's get_color_attr hook, which zsh/nearcolor adds: the palette colour
// a `#rrggbb` highlight is read as, or -1 when the terminal has neither 256
// nor 88 colours (the colour is then an error).  Unset, it is 24-bit.
inline func<int(unsigned r, unsigned g, unsigned b)> NearestColour;

// What match_highlight read: the attributes, and the text after them.
struct MatchedHighlight {
  zattr atr;
  strv  rest;
};

// zsh's match_highlight: reads `fg=…`, `bg=…`, `bold`, `standout`,
// `underline` and `none`, comma-separated, from the start of `spec`, up
// to the first character it doesn't take (a blank ends the list).
MatchedHighlight match_highlight(strv spec);
// zsh's output_highlight: `fg=red,bold` and the like, `none` for nothing.
str   output_highlight(zattr atr);

// What a colour is written with (zsh's fg_bg_sequences): the start, the
// colour's number or `def` to reset it, the end.  $zle_highlight's
// fg_start_code: and the like change them, for good.
struct ColourCodes {
  // zsh's allocate_colour_buffer: the *_code: entries of $zle_highlight,
  // each in bindkey's notation.
  void update(const vec<str>& zle_highlight);
  bool custom(bool fg) const;

  str fg_start = "\x1b[3", fg_def = "9", fg_end = "m";
  str bg_start = "\x1b[4", bg_def = "9", bg_end = "m";
};

// What palette colour `colour` (0-255; -1 the default) is written with
// through `codes`: start, the number or the default code, end.
str   colour_code(const ColourCodes& codes, int colour, bool fg);

// The SGR sequences that change the terminal from attributes `from` to
// `to` (only the TXT_ATTR_ON_VALUES_MASK part of each counts), colours
// through `codes`.
str   attr_sgr(zattr from, zattr to, const ColourCodes& codes);
// The end of a highlight after a character (zsh's settextattributes with
// TXT_ATTR_OFF_MASK bits): the sequences that turn the `off` attributes
// (TXT_ATTR_ON_MASK bits) off, and what is on after them, from `atr`.
// Bold has none of its own: all go.
str   attr_off_sgr(zattr off, const ColourCodes& codes);
zattr attr_after_off(zattr atr, zattr off);

// One entry of $region_highlight: `[P]start end spec [memo=tag]`, in
// characters of the buffer.
struct RegionHighlight {
  static RegionHighlight parse(strv text);
  str format() const;

  opt<str> memo;
  zattr    atr        = 0;
  int      start      = -1;
  int      end        = -1;
  bool     predisplay = false;   // the `P` flag
};

}  // namespace jfsh

#endif  // JFSH_EDITOR_HIGHLIGHT_H
