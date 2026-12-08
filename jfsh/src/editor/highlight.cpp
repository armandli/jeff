// match_highlight, output_highlight and the parsing of $region_highlight in
// this file are derived from zsh 5.9's Src/prompt.c and Src/Zle/zle_refresh.c.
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

#include <jfsh/editor/highlight.h>

#include <cstdio>
#include <cstdlib>

#include <jfsh/core/aliases.h>
#include <jfsh/editor/zle.h>

namespace jfsh {

namespace {

constexpr strv ANSI_COLOURS[] = {
  "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white", "default"};

struct Highlight {
  strv  name;
  zattr on, off;
};

constexpr Highlight HIGHLIGHTS[] = {
  {"none", 0, TXT_ATTR_ON_MASK},
  {"bold", TXTBOLDFACE, 0},
  {"standout", TXTSTANDOUT, 0},
  {"underline", TXTUNDERLINE, 0},
};

bool is_blank(char c) { return c == ' ' or c == '\t' or c == '\n'; }
bool is_alpha(char c) { return (c >= 'a' and c <= 'z') or (c >= 'A' and c <= 'Z'); }
bool is_xdigit(char c) {
  return (c >= '0' and c <= '9') or (c >= 'a' and c <= 'f') or (c >= 'A' and c <= 'F');
}

struct ReadLong {
  long value;
  strv rest;
};

// zsh's zstrtol in base 10: blanks, a sign, the digits; `rest` is what
// follows them.
ReadLong read_long(strv text) {
  while (not text.empty() and is_blank(text[0])) text.remove_prefix(1);
  bool neg = false;
  if (not text.empty() and (text[0] == '-' or text[0] == '+')) {
    neg = text[0] == '-';
    text.remove_prefix(1);
  }
  long n = 0;
  while (not text.empty() and text[0] >= '0' and text[0] <= '9') {
    n = n * 10 + (text[0] - '0');
    text.remove_prefix(1);
  }
  return {neg ? -n : n, text};
}

// zsh's match_colour: a name (or the start of one), 0-255 or #rgb /
// #rrggbb.  TXT_ERROR for none; `rest` is after what was read (where it
// began for a bad #colour).
MatchedHighlight match_colour(strv spec, bool fg) {
  int   shift = fg ? TXT_ATTR_FG_COL_SHIFT : TXT_ATTR_BG_COL_SHIFT;
  zattr on    = fg ? TXTFGCOLOUR : TXTBGCOLOUR;
  if (spec.size() >= 2 and spec[0] == '#' and is_xdigit(spec[1])) {
    s::size_t n = 1;
    while (n < spec.size() and is_xdigit(spec[n])) ++n;
    if (n != 4 and n != 7) return {TXT_ERROR, spec};
    unsigned long col = s::strtoul(str(spec.substr(1, n - 1)).c_str(), nullptr, 16);
    zattr rgb = col;
    if (n == 4) {
      zattr r = (col >> 8) & 0xf, g = (col >> 4) & 0xf, b = col & 0xf;
      rgb = (r << 20 | r << 16) | (g << 12 | g << 8) | (b << 4 | b);
    }
    if (NearestColour) {
      int c = NearestColour(static_cast<unsigned>(rgb >> 16 & 0xff),
                             static_cast<unsigned>(rgb >> 8 & 0xff),
                             static_cast<unsigned>(rgb & 0xff));
      if (c < 0) return {TXT_ERROR, spec.substr(n)};
      return {on | static_cast<zattr>(c) << shift, spec.substr(n)};
    }
    return {on | (fg ? TXT_ATTR_FG_24BIT : TXT_ATTR_BG_24BIT) | rgb << shift, spec.substr(n)};
  }
  if (not spec.empty() and is_alpha(spec[0])) {
    s::size_t len = 0;
    while (len < spec.size() and is_alpha(spec[len])) ++len;
    strv name = spec.substr(0, len);
    strv rest = spec.substr(len);
    // An abbreviation names the first colour it starts.
    s::size_t i = 0;
    while (i < s::size(ANSI_COLOURS) and not ANSI_COLOURS[i].starts_with(name)) ++i;
    if (i == s::size(ANSI_COLOURS)) return {TXT_ERROR, rest};
    if (i == 8) return {fg ? TXTNOFGCOLOUR : TXTNOBGCOLOUR, rest};
    return {on | zattr{i} << shift, rest};
  }
  auto [n, rest] = read_long(spec);
  // (zsh also refuses a colour the terminal's terminfo doesn't have.)
  if (n < 0 or n >= 256) return {TXT_ERROR, rest};
  return {on | static_cast<zattr>(n) << shift, rest};
}

str output_colour(zattr colour, bool fg, bool truecol) {
  str out = fg ? "fg=" : "bg=";
  if (truecol) {
    char buf[8];
    s::snprintf(buf, sizeof buf, "#%02x%02x%02x", static_cast<unsigned>(colour >> 16 & 0xff),
                static_cast<unsigned>(colour >> 8 & 0xff), static_cast<unsigned>(colour & 0xff));
    out += buf;
  } else if (colour > 7) {
    out += s::to_string(colour);
  } else {
    out += ANSI_COLOURS[colour];
  }
  return out;
}

zattr fg_colour(zattr atr) { return (atr & TXT_ATTR_FG_COL_MASK) >> TXT_ATTR_FG_COL_SHIFT; }
zattr bg_colour(zattr atr) { return (atr & TXT_ATTR_BG_COL_MASK) >> TXT_ATTR_BG_COL_SHIFT; }

// The sequence that sets a colour (zsh's set_colour_attribute): a 24-bit
// one always with the standard sequences; others with the ANSI ones, or
// with the codes $zle_highlight gave: start, the number, end.
str colour_sgr(zattr atr, bool fg, const ColourCodes& codes) {
  zattr colour = fg ? fg_colour(atr) : bg_colour(atr);
  int   base   = fg ? 30 : 40;
  if (atr & (fg ? TXT_ATTR_FG_24BIT : TXT_ATTR_BG_24BIT)) {
    char buf[32];
    s::snprintf(buf, sizeof buf, "\x1b[%d;2;%u;%u;%um", base + 8,
                static_cast<unsigned>(colour >> 16 & 0xff),
                static_cast<unsigned>(colour >> 8 & 0xff), static_cast<unsigned>(colour & 0xff));
    return buf;
  }
  if (codes.custom(fg))
    return (fg ? codes.fg_start : codes.bg_start) + s::to_string(colour)
         + (fg ? codes.fg_end : codes.bg_end);
  if (colour > 7) return "\x1b[" + s::to_string(base + 8) + ";5;" + s::to_string(colour) + "m";
  return "\x1b[" + s::to_string(base + static_cast<int>(colour)) + "m";
}

// The sequence that puts the default colour back.
str colour_reset(bool fg, const ColourCodes& codes) {
  if (fg) return codes.fg_start + codes.fg_def + codes.fg_end;
  return codes.bg_start + codes.bg_def + codes.bg_end;
}

}  // namespace

MatchedHighlight match_highlight(strv spec) {
  zattr on = 0;
  bool found = true;
  while (found and not spec.empty()) {
    found = false;
    if (spec.starts_with("fg=") or spec.starts_with("bg=")) {
      bool fg = spec[0] == 'f';
      auto [atr, rest] = match_colour(spec.substr(3), fg);
      spec = rest;
      if (not spec.empty() and spec[0] == ',') spec.remove_prefix(1);
      else if (not spec.empty() and spec[0] != ' ') break;
      found = true;
      // An unknown colour is skipped; the attributes after it still count.
      if (atr != TXT_ERROR) on |= atr;
    } else {
      for (const auto& hl : HIGHLIGHTS) {
        if (not spec.starts_with(hl.name)) continue;
        strv rest = spec.substr(hl.name.size());
        if (not rest.empty() and rest[0] == ',') rest.remove_prefix(1);
        else if (not rest.empty() and rest[0] != ' ') break;
        on |= hl.on;
        on &= ~hl.off;
        spec  = rest;
        found = true;
      }
    }
  }
  return {on, spec};
}

str output_highlight(zattr atr) {
  str out;
  auto add = [&out](strv part) {
    if (not out.empty()) out += ',';
    out += part;
  };
  if (atr & TXTFGCOLOUR) add(output_colour(fg_colour(atr), true, atr & TXT_ATTR_FG_24BIT));
  if (atr & TXTBGCOLOUR) add(output_colour(bg_colour(atr), false, atr & TXT_ATTR_BG_24BIT));
  for (const auto& hl : HIGHLIGHTS)
    if (hl.on & atr) add(hl.name);
  return out.empty() ? str("none") : out;
}

// Bold has no sequence of its own to end it: all attributes go (zsh's
// TCALLATTRSOFF) and the ones still wanted come back.
str attr_sgr(zattr from, zattr to, const ColourCodes& codes) {
  constexpr zattr fg_bits = TXTFGCOLOUR | TXT_ATTR_FG_COL_MASK | TXT_ATTR_FG_24BIT;
  constexpr zattr bg_bits = TXTBGCOLOUR | TXT_ATTR_BG_COL_MASK | TXT_ATTR_BG_24BIT;
  from &= TXT_ATTR_ON_VALUES_MASK;
  to   &= TXT_ATTR_ON_VALUES_MASK;
  if (from == to) return {};
  str out;
  if ((from & TXTBOLDFACE) and not (to & TXTBOLDFACE)) {
    out  = "\x1b[0m";
    from = 0;
  }
  if ((from & TXTSTANDOUT) and not (to & TXTSTANDOUT))   out += "\x1b[27m";
  if ((from & TXTUNDERLINE) and not (to & TXTUNDERLINE)) out += "\x1b[24m";
  if ((from & TXTFGCOLOUR) and not (to & TXTFGCOLOUR))   out += colour_reset(true, codes);
  if ((from & TXTBGCOLOUR) and not (to & TXTBGCOLOUR))   out += colour_reset(false, codes);
  if ((to & TXTBOLDFACE) and not (from & TXTBOLDFACE))   out += "\x1b[1m";
  if ((to & TXTSTANDOUT) and not (from & TXTSTANDOUT))   out += "\x1b[7m";
  if ((to & TXTUNDERLINE) and not (from & TXTUNDERLINE)) out += "\x1b[4m";
  if ((to & TXTFGCOLOUR) and (from & fg_bits) != (to & fg_bits))
    out += colour_sgr(to, true, codes);
  if ((to & TXTBGCOLOUR) and (from & bg_bits) != (to & bg_bits))
    out += colour_sgr(to, false, codes);
  return out;
}

str attr_off_sgr(zattr off, const ColourCodes& codes) {
  str out;
  if (off & TXTBOLDFACE)  out += "\x1b[0m";
  if (off & TXTSTANDOUT)  out += "\x1b[27m";
  if (off & TXTUNDERLINE) out += "\x1b[24m";
  if (off & TXTFGCOLOUR)  out += colour_reset(true, codes);
  if (off & TXTBGCOLOUR)  out += colour_reset(false, codes);
  return out;
}

zattr attr_after_off(zattr atr, zattr off) {
  if (off & TXTBOLDFACE) return 0;
  if (off & TXTFGCOLOUR) atr &= ~(TXTFGCOLOUR | TXT_ATTR_FG_COL_MASK | TXT_ATTR_FG_24BIT);
  if (off & TXTBGCOLOUR) atr &= ~(TXTBGCOLOUR | TXT_ATTR_BG_COL_MASK | TXT_ATTR_BG_24BIT);
  return atr & ~(off & (TXTSTANDOUT | TXTUNDERLINE));
}

str colour_code(const ColourCodes& codes, int colour, bool fg) {
  if (colour < 0) return colour_reset(fg, codes);
  return (fg ? codes.fg_start : codes.bg_start) + s::to_string(colour)
       + (fg ? codes.fg_end : codes.bg_end);
}

void ColourCodes::update(const vec<str>& zle_highlight) {
  struct Code {
    strv prefix;
    str ColourCodes::* field;
  };
  static constexpr Code CODES[] = {
    {"fg_start_code:", &ColourCodes::fg_start}, {"fg_default_code:", &ColourCodes::fg_def},
    {"fg_end_code:", &ColourCodes::fg_end},     {"bg_start_code:", &ColourCodes::bg_start},
    {"bg_default_code:", &ColourCodes::bg_def}, {"bg_end_code:", &ColourCodes::bg_end}};
  for (strv e : zle_highlight)
    for (const auto& c : CODES)
      if (e.starts_with(c.prefix)) this->*c.field = parse_key_notation(e.substr(c.prefix.size()));
}

// zsh compares with its standard sequences: the default code is the same
// `9` for both.
bool ColourCodes::custom(bool fg) const {
  return fg ? fg_start != "\x1b[3" or fg_def != "9" or fg_end != "m"
            : bg_start != "\x1b[4" or bg_def != "9" or bg_end != "m";
}

// zsh's set_region_highlight for one element.
RegionHighlight RegionHighlight::parse(strv text) {
  RegionHighlight rh;
  if (not text.empty() and text[0] == 'P') {
    rh.predisplay = true;
    text.remove_prefix(1);
  }
  while (not text.empty() and is_blank(text[0])) text.remove_prefix(1);
  // A field with nothing read is -1.
  auto field = [&text] {
    auto [n, rest] = read_long(text);
    int value = rest.size() == text.size() ? -1 : static_cast<int>(n);
    text = rest;
    while (not text.empty() and is_blank(text[0])) text.remove_prefix(1);
    return value;
  };
  rh.start = field();
  rh.end   = field();
  auto [atr, rest] = match_highlight(text);
  rh.atr = atr;
  text   = rest;
  while (not text.empty() and is_blank(text[0])) text.remove_prefix(1);
  // The memo ends at a comma or a blank, for fields that may come after
  // (or at a NUL, where zsh's C string does).
  if (text.starts_with("memo=")) {
    text.remove_prefix(5);
    s::size_t n = 0;
    while (n < text.size() and text[n] != ',' and text[n] != '\0' and not is_blank(text[n])) ++n;
    rh.memo = str(text.substr(0, n));
  }
  return rh;
}

str RegionHighlight::format() const {
  str out = (predisplay ? "P" : "") + s::to_string(start) + " " + s::to_string(end) + " "
          + output_highlight(atr);
  if (memo) out += " memo=" + *memo;
  return out;
}

}  // namespace jfsh
