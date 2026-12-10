#ifndef JFSH_CORE_UTF8_H
#define JFSH_CORE_UTF8_H
// jfsh/core/utf8.h — UTF-8 text as the line editor and the prompt see it:
// code points, character boundaries and display widths.
//
// Bytes that don't form valid UTF-8 are taken one at a time, each one
// column wide (shown as is), so any byte string can be edited.

#include <cstddef>
#include <cstdint>

#include <string_view>

#include <jfsh/core/aliases.h>

namespace jfsh {

// Decodes the code point at `pos`; `len` gets the number of bytes it
// takes (1 for an invalid byte, which decodes as itself).
char32_t utf8_decode(strv s, s::size_t pos, s::size_t& len) noexcept;

// The end of the identifier characters from `k` (zsh's itype_end with
// IIDENT): ASCII letters, digits and `_`, and with `wide` letters and
// digits past ASCII (OptionState::wide_idents()).
s::size_t ident_end(strv s, s::size_t k, bool wide) noexcept;

// Whether `s` is the start of a UTF-8 character cut off by its end
// (mbrtowc()'s incomplete character, zsh's [[:INCOMPLETE:]]), as opposed
// to bytes that start none.
bool utf8_incomplete(strv s) noexcept;

// Appends `c` encoded as UTF-8.
void utf8_append(str& out, char32_t c);

// Appends code point `c` in the locale's character set, as zsh's
// getkeystring writes \u and \U: as UTF-8 in a UTF-8 locale (past
// U+1FFFFF in the old five and six byte forms), else through iconv() from
// UCS-4 (zsh's way on macOS).  False when the locale has no such
// character (zsh's "character not in range"), with nothing added.
bool locale_append(str& out, s::uint32_t c);

// Decodes the body of $'…' (and the (p) flag's separators): C escapes,
// with zsh's \C-x (control) and \M-x (meta) applying to the next
// character.  With `nul_ends` (POSIX_STRINGS) a NUL ends it, but for one
// written \u or \U (zsh's getkeystring).  A \u or \U the locale has no
// character for sets `*bad`, and the rest is left as written; without
// `bad` nothing is added for it.
str c_escapes(strv s, bool nul_ends = false, bool* bad = nullptr);

// Columns `c` takes: 2 for wide (East Asian) characters, 0 for combining
// marks and other zero-width characters, 1 otherwise.  wcwidth() decides
// when the locale knows the character; otherwise a built-in table does.
int char_width(char32_t c) noexcept;

// Columns `s` takes, with control characters shown as ^X (2 columns).
int text_width(strv s) noexcept;

// The start of the character after the one at `pos`, combining marks
// that follow it included (so a base character and its marks move as
// one); s.size() at the end.
s::size_t next_char(strv s, s::size_t pos) noexcept;

// The start of the character before `pos`, moving over any combining
// marks to their base character; 0 at the start.
s::size_t prev_char(strv s, s::size_t pos) noexcept;

// Number of characters (as next_char counts them) in `s`.
s::size_t char_count(strv s) noexcept;

// Code points (each decoded as utf8_decode does, combining marks on their
// own, as zsh's subscripts count them) in `s`, and the byte offset of the
// `n`th one (0-based; s.size() past the end).
s::size_t code_point_count(strv s) noexcept;
s::size_t code_point_offset(strv s, s::size_t n) noexcept;

}  // namespace jfsh

#endif  // JFSH_CORE_UTF8_H
