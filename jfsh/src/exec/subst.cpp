// sh_file_expansion is derived from zsh 5.9's filesub, filesubstr and
// equalsubstr in Src/subst.c, and the CSH_NULL_GLOB rule from globlist;
// apply_modifiers from modify() (subst.c) and subst()/convamps() (hist.c),
// chabspath and chrealpath from hist.c, wordcount and the word subscripts
// from utils.c's wordcount/findword and params.c's getarg, the flag parser's
// errors and (#) from paramsubst and substevalchar, and ${a:^b} from
// paramsubst.  zsh's copyright and licence:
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

#include <jfsh/exec/subst.h>

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/sort.h>
#include <jfsh/core/stack.h>
#include <jfsh/core/utf8.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/glob/pattern_syntax.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>
#include <jfsh/modules/support.h>
#include <jfsh/parser/parser.h>

// TODO(subst/param): still missing from ${…}: the (g), (S), (B)/(E)/(N)
//   match-position flags, and subscript flags on the left of an
//   assignment (`a[(i)x]=y`).

namespace jfsh {

namespace {

constexpr strv DEFAULT_IFS = strv(" \t\n\0", 4);
constexpr strv PATTERN_CHARS = "*?[]()|<>^#~\\";
// Those a quoted character of a pattern is escaped from: also `-` and `!`,
// which are special inside `[…]`.
constexpr strv QUOTED_PATTERN_CHARS = "*?[]()|<>^#~\\-!";
// Those a backslash quotes in a search's text (zshtokenize).
constexpr strv TOKENIZED_CHARS = "\\<()|>^#~[]*?=-!";
// An operand's unquoted characters that stay zsh's tokens once its
// substitutions are done: no quoting or separator sees them as text.
// (Not `<` and `>`, but for a numeric glob's: is_token().)
constexpr strv TOKEN_CHARS = "*?[]()|^#~=";
// What a value's backslash is a token before (zsh's shtokenize makes it a
// Bnullkeep, which its quoting leaves bare: kept_backslash()).
constexpr strv KEPT_BACKSLASH_CHARS = "*?[]()|^#~=<>-!\\";
// What is no token under SH_GLOB.
constexpr strv SH_GLOB_TEXT = "()|<";
// Stands in for zsh's Nularg, a quoted empty word, where text is split.
constexpr char NUL_WORD = '\x01';
// The byte of zsh's Nularg, which some flags print.
constexpr char NULARG = '\xa1';

ShellError subst_error(str msg) {
  return ShellError{ErrorKind::BadSubstitution, s::move(msg)};
}

// Kept out of the scanner's frame, which recursion multiplies.
[[gnu::noinline]] static ShellError procsubst_here_error(strv text) {
  return ShellError{ErrorKind::ProcSubstNoJob,
                    "process substitution " + str(text) + " cannot be used here"};
}

// ASCII only, whatever the locale says of other bytes (zsh's typtab).
bool is_name_start(char c) noexcept {
  return (s::isalpha(static_cast<unsigned char>(c)) and static_cast<unsigned char>(c) < 0x80)
      or c == '_';
}
bool is_name_char(char c) noexcept {
  return (s::isalnum(static_cast<unsigned char>(c)) and static_cast<unsigned char>(c) < 0x80)
      or c == '_';
}
// The end of the name at w[j]: identifier characters (zsh's itype_end
// with IIDENT; with `wide` letters past ASCII too, see
// OptionState::wide_idents()) not starting with an ASCII digit; j when no
// name starts there.
s::size_t param_name_end(strv w, s::size_t j, bool wide) noexcept {
  if (j >= w.size() or s::isdigit(static_cast<unsigned char>(w[j]))) return j;
  return ident_end(w, j, wide);
}
bool is_special_param(char c) noexcept {
  return strv("?$!#-@*0").find(c) != strv::npos;
}

// Set when find_close() gave up because the stack ran low.
thread_local bool CloseTooDeep = false;

// The character that ends the arithmetic being expanded (`)` for `$((…))`,
// `]` for `$[…]`), 0 elsewhere: a backslash before it, or before a
// bracket in `$[…]`, goes, as zsh's dquote_parse makes it a Bnull.
thread_local char ArithEnd = 0;

// The error for a `${` that find_close() found unclosed.
ShellError unclosed_error() {
  bool deep = s::exchange(CloseTooDeep, false);
  return subst_error(deep ? "substitutions nested too deeply" : "bad substitution");
}

// Index of the `"` that ends the double-quoted text opened at w[q],
// skipping the substitutions inside it; npos when it is never closed.
s::size_t dquote_end(strv w, s::size_t q) {
  for (s::size_t i = q + 1; i < w.size(); ++i) {
    char ch = w[i];
    if (ch == '"') return i;
    if (ch == '\\') {
      ++i;
    } else if (ch == '`') {
      for (++i; i < w.size() and w[i] != '`'; ++i)
        if (w[i] == '\\') ++i;
      if (i >= w.size()) return strv::npos;
    } else if (ch == '$' and i + 1 < w.size() and w[i + 1] == '$') {
      ++i;   // (`$$(` opens nothing)
    } else if (ch == '$' and i + 1 < w.size() and (w[i + 1] == '(' or w[i + 1] == '{')) {
      // ${…} stays in the double quotes; $(…) starts afresh.
      auto e = find_close(w, i + 1, w[i + 1] == '{');
      if (e == strv::npos) return e;
      i = e;
    }
  }
  return strv::npos;
}

// Whether `w` leaves a `$(…)` or `$((…))` open, outside single quotes.
bool unclosed_command_subst(strv w) {
  for (s::size_t i = 0; i < w.size(); ++i) {
    if (w[i] == '\\') {
      ++i;
    } else if (w[i] == '\'') {
      i = w.find('\'', i + 1);
      if (i == strv::npos) return false;
    } else if (w[i] == '$' and i + 1 < w.size() and w[i + 1] == '(') {
      auto e = find_close(w, i + 1);
      if (e == strv::npos) return true;
      i = e;
    }
  }
  return false;
}

// An index subscript as zsh's getarg reads it in an assignment (parsestr:
// double-quoted text): a backslash before a bracket is no quote there, so
// it is doubled for Mode::Subscript, which takes it for one.  In a `${…}` or
// `$(…)` it stays as it is, that one's own (Scan::index_text).
str math_subscript(strv text) {
  str out;
  for (s::size_t k = 0; k < text.size(); ++k) {
    if (text[k] == '$' and k + 1 < text.size() and strv("({").find(text[k + 1]) != strv::npos) {
      s::size_t end = s::min(find_close(text, k + 1), text.size() - 1);
      out += text.substr(k, end - k);
      k = end;
    }
    if (text[k] == '\\' and k + 1 < text.size()) {
      if (strv("()[]{}").find(text[k + 1]) != strv::npos) out += '\\';
      out += text[k++];
    }
    out += text[k];
  }
  return out;
}

}  // namespace

// zsh's error for a modifier it doesn't know, `c` after a `:` (0 for
// none; `next` the character after it): it names a character its lexer
// left as it is, not one made a token (paramsubst's `!imeta(s[1])`):
// unquoted, pattern characters, `$`, quotes and a backslash; in double
// quotes `$`, backquotes and a backslash before `$ \ ` " }`; anywhere a
// byte zsh metafies (0x83-0xa2); none in text that was untokenized (a
// length that didn't parse).
[[gnu::noinline]] static ShellError modifier_error(char c, char next, bool dq,
                                                   bool untokenized = false) {
  auto u = static_cast<unsigned char>(c);
  bool token = u >= 0x83 and u <= 0xa2;
  if (not untokenized and not token) {
    if (dq) token = c == '$' or c == '`' or (c == '\\' and next != 0
                                             and strv("$\\`\"}").find(next) != strv::npos);
    else    token = strv("#-=?|*^~[]()$\"'\\`").find(c) != strv::npos;
  }
  if (c == 0 or token) return subst_error("unrecognized modifier");
  ShellError e = subst_error("unrecognized modifier `" + zerr_char(c) + "'");
  if (zerr_char_raw(c)) e.raw_tail = 1;
  return e;
}

// zsh's check_colon_subscript: where the expression that ${x:offset} (or
// its length) starts with in `s` ends, at a `:` or the end of `s`, read as
// parse_subscript reads it (dquote_parse): a `:` in ${…}, $(…), $[…] or
// `…` doesn't end it, one in parentheses does; a backslash quotes only
// `$ \ ` : }` and a newline.  npos when it doesn't parse (a `"` in ${…}
// never closed: `${\"}`): then the text is modifiers.
static s::size_t colon_subscript_end(strv s) {
  int braces = 0;
  for (s::size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == ':' and braces == 0) return i;
    if (c == '\\') {
      char n = i + 1 < s.size() ? s[i + 1] : 0;
      if (n != 0 and (strv("$\\`:\n").find(n) != strv::npos or (n == '}' and braces > 0))) ++i;
    } else if (c == '`') {
      for (++i; i < s.size() and s[i] != '`'; ++i)
        if (s[i] == '\\') ++i;
      if (i >= s.size()) return strv::npos;
    } else if (c == '$' and i + 1 < s.size() and (s[i + 1] == '(' or s[i + 1] == '[')) {
      s::size_t e = find_close(s, i + 1);
      if (e == strv::npos) return e;
      i = e;
    } else if (c == '$' and i + 1 < s.size() and s[i + 1] == '{') {
      ++braces;
      ++i;
    } else if (c == '}' and braces > 0) {
      --braces;
    } else if (c == '"' and braces > 0) {
      s::size_t e = dquote_end(s, i);
      if (e == strv::npos) return e;
      i = e;
    }
  }
  return s.size();
}

// Whether the text of a `$(…)` could hold a `)` that doesn't end it: a
// `case` word, a `#` starting one (a comment; not `$#` or `${#x}`), a
// here-document, or a word's `(` that a `;`, `&`, `<` or `>` leaves open
// (`$(echo a(; echo b)`; quotes aren't looked at).
static bool may_hide_close(strv t) noexcept {
  auto word_char = [&](s::size_t k) {
    return k < t.size() and (s::isalnum(static_cast<unsigned char>(t[k])) or t[k] == '_');
  };
  auto starts_word = [&](s::size_t k) {
    return k == 0 or strv(" \t\n;&|(").find(t[k - 1]) != strv::npos;
  };
  constexpr strv LOOK = "#c<>;&()";
  int group = 0;   // the parentheses open from a word's `(` on
  for (s::size_t k = t.find_first_of(LOOK); k != strv::npos; k = t.find_first_of(LOOK, k + 1)) {
    char c = t[k];
    if (c == '(') {
      if (group > 0 or (not starts_word(k) and strv("$<>=").find(t[k - 1]) == strv::npos)) ++group;
    } else if (c == ')') {
      if (group > 0) --group;
    } else if (group > 0 and c != '#' and c != 'c') {
      return true;
    }
    if (c != '#' and c != 'c' and c != '<') continue;
    if (t[k] == '#' ? starts_word(k)
        : t[k] == '<' ? k + 1 < t.size() and t[k + 1] == '<'
        : t.substr(k, 4) == "case" and starts_word(k) and not word_char(k + 4))
      return true;
  }
  return false;
}

// Reads a key as zsh's dquote_parse does: the quotes in its `${…}`, and the
// backslash of a `\"` in those, are set in `nulls`.  Returns what is left
// open, a `"` or a `{`, else 0.
static char key_nulls(strv t, vec<bool>& nulls) {
  nulls.assign(t.size(), false);
  str open;   // the `${` and `"` open, the outer ones first
  for (s::size_t i = 0; i < t.size(); ++i) {
    char c = t[i], n = i + 1 < t.size() ? t[i + 1] : 0, in = open.empty() ? '\0' : open.back();
    if (c == '\\') {
      // (Outside "…" the backslash is a character, and the `"` a quote.)
      if (n == '"' and in != '"') continue;
      nulls[i] = n == '"';
      ++i;
    } else if (c == '$' and (n == '(' or n == '[')) {
      i = s::min(find_close(t, i + 1), t.size());
    } else if (c == '`') {
      while (++i < t.size() and t[i] != '`')
        if (t[i] == '\\') ++i;
    } else if (c == '$' and n == '{') {
      open += '{';
      ++i;
    } else if (c == '}' and in == '{') {
      open.pop_back();
    } else if (c == '"' and in) {
      nulls[i] = true;
      if (in == '"') open.pop_back();
      else           open += '"';
    }
  }
  return open.empty() ? '\0' : open.back();
}

// (zsh's getarg: of those the ones before a bracket or a `"` go, but in a
// `[…]` of the key; the text is then read again.)
Result<str> requoted_key(strv key) {
  vec<bool> nulls;
  if (key_nulls(key, nulls)) return s::unexpected(subst_error("invalid subscript"));
  // (Of two together the second is a character by then: zsh's getindex.)
  for (s::size_t i = 0; i + 1 < key.size(); ++i)
    if (nulls[i]) nulls[++i] = false;
  str out;
  int depth = 0;
  for (s::size_t i = 0; i < key.size(); ++i) {
    char c = key[i], n = i + 1 < key.size() ? key[i + 1] : 0;
    bool bracket = n and strv("[](){}").find(n) != strv::npos;
    if (nulls[i]) {
      if (bracket ? depth > 0 : n != '"' or nulls[i + 1]) out += c;
      if (bracket) out += key[++i];
      continue;
    }
    out += c;
    if      (c == '\\' and n) out += key[++i];
    else if (c == '[')        ++depth;
    else if (c == ']')        --depth;
  }
  if (char open = key_nulls(out, nulls))
    return s::unexpected(subst_error(open == '"' ? "parse error" : "closing brace expected"));
  return out;
}

s::size_t math_text_end(strv w, s::size_t i, char endchar) {
  if (stack_low()) { CloseTooDeep = true; return strv::npos; }
  int pct = 0, brct = 0, bct = 0;
  bool tick = false;
  for (; i < w.size(); ++i) {
    char c = w[i];
    if (c == endchar and bct == 0 and pct == 0 and brct == 0 and not tick) return i;
    switch (c) {
      case '\\': {
        char n = i + 1 < w.size() ? w[i + 1] : 0;
        if (n == '\n' or n == '$' or n == '\\' or n == endchar or n == '`'
            or (n == '}' and not tick and bct > 0)
            or (endchar == ']' and n != 0 and strv("[](){}").find(n) != strv::npos))
          ++i;
        break;
      }
      case '$': {
        char n = not tick and i + 1 < w.size() ? w[i + 1] : 0;
        if (n == '(') {
          s::size_t e = find_close(w, i + 1);
          if (e == strv::npos) return e;
          i = e;
        } else if (n == '[') {
          s::size_t e = math_text_end(w, i + 2, ']');
          if (e == strv::npos) return e;
          i = e;
        } else if (n == '{') {
          ++bct;
          ++i;
        } else if (n == '$') {
          ++i;
        }
        break;
      }
      case '}':
        if (not tick and bct > 0) --bct;
        break;
      case '`':
        tick = not tick;
        break;
      case '(':
        if (bct == 0) ++pct;
        break;
      case ')':
        if (bct == 0 and pct-- == 0) return strv::npos;
        break;
      case '[':
        if (bct == 0) ++brct;
        break;
      case ']':
        if (bct == 0 and brct-- == 0) return strv::npos;
        break;
      case '"':
        if (not tick and bct > 0) {
          i = dquote_end(w, i);
          if (i == strv::npos) return i;
        }
        break;
      default:
        break;
    }
  }
  return strv::npos;
}

// For `$((` at w[open - 1]: the index of the second `)` of the `))` that
// ends it when it is arithmetic, as zsh's cmd_or_math decides (a `)` that
// ends its text followed by another); npos when it is a command
// substitution whose commands start with `(`.
// (The answers for the `$((`s nested in the word the outermost call looks
// at are kept while it runs: each is worked out once, not once for each
// level around it.)
namespace {
struct MathCloses {
  const char*                data;
  s::size_t                  size;
  umap<s::size_t, s::size_t> at;       // math_close's
  umap<s::size_t, s::size_t> closes;   // find_close's, for a `$((`
  int                        hides = -1;   // may_hide_close of all of it
};
}  // namespace
static thread_local MathCloses* MathClosesKnown = nullptr;

static s::size_t math_close(strv w, s::size_t open) {
  auto work = [&] {
    s::size_t e = math_text_end(w, open + 2, ')');
    return e != strv::npos and e + 1 < w.size() and w[e + 1] == ')' ? e + 1 : strv::npos;
  };
  MathCloses* known = MathClosesKnown;
  if (not known) {
    MathCloses mine{w.data(), w.size(), {}, {}, -1};
    MathClosesKnown = &mine;
    s::size_t e = work();
    MathClosesKnown = nullptr;
    return e;
  }
  if (known->data != w.data() or known->size != w.size()) return work();
  if (auto it = known->at.find(open); it != known->at.end()) return it->second;
  s::size_t e = work();
  if (not CloseTooDeep) known->at.emplace(open, e);
  return e;
}

// Index of the character that closes the bracket at w[open], skipping
// quoted text and nested substitutions; npos when it is never closed.
// `dq`: a ${…} in double quotes, where, as in zsh, a `{` inside does not
// pair with a `}` ("${x:-a{b\}c}") and a `'` is an ordinary character:
// "${y:-'}'}" ends at the first `}`.
static s::size_t count_close(strv w, s::size_t open, bool dq);

s::size_t find_close(strv w, s::size_t open, bool dq) {
  // Nesting past what the stack holds counts as never closed, and the
  // caller says why (unclosed_error()).
  if (stack_low()) { CloseTooDeep = true; return strv::npos; }
  // `$((`: arithmetic, or else commands that start with `(`, read as any
  // `$(…)` is (count_close).
  if (w[open] == '(' and open > 0 and w[open - 1] == '$' and open + 1 < w.size()
      and w[open + 1] == '(') {
    MathCloses* known = MathClosesKnown;
    if (not known) {
      MathCloses mine{w.data(), w.size(), {}, {}, -1};
      MathClosesKnown = &mine;
      s::size_t e = math_close(w, open);
      if (e == strv::npos and not CloseTooDeep) e = count_close(w, open, dq);
      MathClosesKnown = nullptr;
      return e;
    }
    if (known->data != w.data() or known->size != w.size()) {
      s::size_t e = math_close(w, open);
      return e == strv::npos and not CloseTooDeep ? count_close(w, open, dq) : e;
    }
    if (auto it = known->closes.find(open); it != known->closes.end()) return it->second;
    s::size_t e = math_close(w, open);
    if (e == strv::npos and not CloseTooDeep) e = count_close(w, open, dq);
    if (not CloseTooDeep) known->closes.emplace(open, e);
    return e;
  }
  return count_close(w, open, dq);
}

// find_close's reading of the text: brackets counted, quotes and nested
// substitutions skipped, a `$(…)` whose text may hide a `)` parsed.
static s::size_t count_close(strv w, s::size_t open, bool dq) {
  char o = w[open];
  if (o == '(' and open > 0 and strv("$<>=").find(w[open - 1]) != strv::npos)
    if (s::size_t e = aliased_close(w.substr(open + 1)); e != strv::npos) return open + 1 + e;
  char c = o == '(' ? ')' : o == '{' ? '}' : ']';
  bool singles = o != '[' and not (dq and o == '{');
  // Whether an `o` inside opens another.
  bool pairs = o != '{' or (not dq and OperandBraces == BraceText::TOKEN);
  int depth = 1;
  s::size_t i = open + 1;
  // (Something never closed in it leaves it unclosed, but for a parsed
  // `$(…)`, where the quote may be a comment's.)
  bool closed = false;
  for (; i < w.size(); ++i) {
    char ch = w[i];
    if (ch == '\\') { ++i; continue; }
    if (ch == '$' and i + 1 < w.size() and w[i + 1] == '\'' and singles) {
      // $'…', where `\'` doesn't end it.
      for (i += 2; i < w.size() and w[i] != '\''; ++i)
        if (w[i] == '\\') ++i;
      if (i >= w.size()) break;
      continue;
    }
    if (ch == '\'' and singles) {
      auto e = w.find('\'', i + 1);
      if (e == strv::npos) break;
      i = e;
    } else if (ch == '"' and o != '[') {
      // (A subscript's or `$[…]`'s `"` is a character, as zsh's
      // parse_subscript reads it: `$h["]"]` is $h["] and `"]`.)
      auto e = dquote_end(w, i);
      if (e == strv::npos) break;
      i = e;
    } else if (ch == '`') {
      for (++i; i < w.size() and w[i] != '`'; ++i)
        if (w[i] == '\\') ++i;
    } else if (dq and o == '{' and ch == '$' and i + 1 < w.size() and w[i + 1] == '$') {
      ++i;   // (`$$(` opens nothing)
    } else if (ch == '$' and i + 1 < w.size()
               and (w[i + 1] == '(' or w[i + 1] == '{')
               and (w[i + 1] != o or not pairs or o == '(')) {
      auto e = find_close(w, i + 1, w[i + 1] == '{' and dq and o == '{');
      if (e == strv::npos) break;
      i = e;
    } else if (ch == o and pairs) {
      ++depth;
    } else if (ch == c and --depth == 0) {
      closed = true;
      break;
    }
  }
  if (not closed and CloseTooDeep) return strv::npos;
  // A `$(…)` (or `<(…)`, `>(…)`, a word's `=(…)`) is parsed, as the lexer
  // read it, where its text could hold a `)` that doesn't end it (a case
  // pattern's, a comment's, a here-document's) or a `(` left open; one that
  // doesn't parse is read as it nests.
  if (o == '(' and open > 0 and open + 1 < w.size()
      and (w[open - 1] == '$' or (w[open + 1] != '('
                                  and (w[open - 1] == '<' or w[open - 1] == '>'
                                       or (open == 1 and w[0] == '='))))) {
    strv inner = w.substr(open + 1, closed ? i - open : strv::npos);
    // (Where none of the word could, no part of it can: looked at once.)
    MathCloses* known = MathClosesKnown;
    if (known and (known->data != w.data() or known->size != w.size())) known = nullptr;
    if (known and known->hides < 0) known->hides = may_hide_close(w);
    if (i >= w.size() or ((not known or known->hides) and may_hide_close(inner))) {
      if (s::size_t e = cmdsubst_close(w.substr(open + 1), WordsUncommented,
                                         OperandBraces == BraceText::IN_PROGRAM); e != strv::npos)
        return open + 1 + e;
    }
  }
  return closed ? i : strv::npos;
}

namespace {

// Whether zsh prints `c`, a character of several bytes, as an escape (its
// wcwidth9_nonprint).
bool non_printing(s::uint32_t c) {
  if (c < 0xa0) return true;
  if (c < 0x2000) return c == 0xad or c == 0x70f or (c >= 0x180b and c <= 0x180e);
  if (c < 0x2070)
    return (c >= 0x200b and c <= 0x200f) or (c >= 0x2028 and c <= 0x202e) or c >= 0x206a;
  return c == 0xfeff or (c >= 0xfff9 and c <= 0xfffb) or c == 0xfffe or c == 0xffff;
}

// The length of the character at s[i] when it prints as itself, or 0 for
// a control character or (under `mb`, a byte outside a valid UTF-8
// character; without it, any byte from 0x80), which zsh's quoting writes
// as an escape: that of `*size` bytes.
s::size_t printable_len(strv s, s::size_t i, bool mb, s::size_t* size = nullptr) {
  auto c = static_cast<unsigned char>(s[i]);
  if (size) *size = 1;
  if (c < 0x80) return c < 0x20 or c == 0x7f ? 0 : 1;
  if (not mb) return 0;
  s::size_t len = 1;
  auto wide = utf8_decode(s, i, len);
  if (size) *size = len;
  return len > 1 and not non_printing(static_cast<s::uint32_t>(wide)) ? len : 0;
}

// `c` inside $'…': a named escape, else three octal digits.
str dollar_escape(unsigned char c, bool nul_short) {
  switch (c) {
    case '\n': return "\\n";
    case '\t': return "\\t";
    case '\r': return "\\r";
    case '\a': return "\\a";
    case '\b': return "\\b";
    case '\f': return "\\f";
    case '\v': return "\\v";
    default: {
      if (c == 0 and nul_short) return "\\0";
      char buf[8];
      s::snprintf(buf, sizeof buf, "\\%03o", c);
      return buf;
    }
  }
}

// The history character the (q) flags quote (zsh's ispecial(bangchar)),
// or 0.  The quoting functions take it from their caller, which looks it
// up once for all its words.
char special_bang(BangChar b = bang_char()) { return b.special ? b.c : '\0'; }

// Where zsh's ispecial `~` and `=` need quoting: where the text begins, a
// `~` anywhere under EXTENDED_GLOB, and both after `=` or `:` under
// MAGIC_EQUAL_SUBST (zsh's quotestring).
struct EqTilde {
  explicit EqTilde(const OptionState& o)
      : tilde(o.extended_glob()), magic(o.get(OPT_MAGICEQUALSUBST)) {}

  bool special(char c, char prev) const noexcept {
    return (c == '~' or c == '=') and (prev == '\0' or (tilde and c == '~')
                                       or (magic and (prev == '=' or prev == ':')));
  }

  bool tilde, magic;
};

// (q) and :q: a backslash before each special character, and $'…' for
// each unprintable one.  `eq`: where a `~` or `=` is special.
str quote_backslash(strv s, bool mb, char bang, EqTilde eq) {
  // (A table: a search of the list per character cost more than the rest.)
  static constexpr auto SPECIAL = [] {
    s::array<bool, 256> t{};
    for (char c : strv(" \t\n'\"\\$`&|;<>()[]{}*?#^")) t[static_cast<unsigned char>(c)] = true;
    return t;
  }();
  str out;
  out.reserve(s.size());
  for (s::size_t i = 0, size = 1; i < s.size();) {
    if (s::size_t n = printable_len(s, i, mb, &size); n == 0) {
      out += "$'";
      for (; size > 0; --size) out += dollar_escape(static_cast<unsigned char>(s[i++]), true);
      out += '\'';
    } else {
      char c = s[i];
      if (n == 1 and (SPECIAL[static_cast<unsigned char>(c)]
                      or eq.special(c, i ? s[i - 1] : '\0') or (bang and c == bang)))
        out += '\\';
      out += s.substr(i, n);
      i += n;
    }
  }
  return out;
}

// (qq); under RC_QUOTES a quote is `''` (zsh's quotestring).
str quote_single(strv s, bool rc_quotes) {
  str out = "'";
  for (char c : s) {
    if (c == '\'') out += rc_quotes ? "''" : "'\\''";
    else           out += c;
  }
  return out + "'";
}

// (qqq).
str quote_double(strv s, char bang) {
  str out = "\"";
  for (char c : s) {
    if (strv("\"\\$`").find(c) != strv::npos or (bang and c == bang)) out += '\\';
    out += c;
  }
  return out + "\"";
}

// (qqqq): the history character escaped while BANGHIST is set.
str quote_dollar(strv s, bool mb, char bang) {
  str out = "$'";
  for (s::size_t i = 0; i < s.size();) {
    if (s::size_t n = printable_len(s, i, mb); n == 0) {
      out += dollar_escape(static_cast<unsigned char>(s[i]), true);
      ++i;
    } else {
      if (n == 1 and (s[i] == '\'' or s[i] == '\\' or (bang and s[i] == bang))) out += '\\';
      out += s.substr(i, n);
      i += n;
    }
  }
  return out + "'";
}

// Whether (q-) or (q+) must quote `s`.  (q+) also quotes `~` and `=`
// anywhere, (q-) only where `eq` says.
bool needs_quotes(strv s, bool plus, char bang, const EqTilde* eq = nullptr) {
  constexpr strv SPECIAL = " \t\n\"\\$`&|;<>()[]{}*?#^";
  for (s::size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '\0' or SPECIAL.find(c) != strv::npos or (bang and c == bang)) return true;
    if ((c == '~' or c == '=') and (plus or (eq and eq->special(c, i ? s[i - 1] : '\0'))))
      return true;
  }
  return false;
}

// (q-): quotes only where needed.  The text between single quotes goes in
// '…' when it needs it, and each single quote becomes \'.
str quote_minimal(strv s, char bang, EqTilde eq) {
  if (s.empty()) return "''";
  str out;
  for (s::size_t b = 0;;) {
    auto e = s.find('\'', b);
    strv part = s.substr(b, e == strv::npos ? strv::npos : e - b);
    if (needs_quotes(part, false, bang, &eq))
      out += "'" + str(part) + "'";
    else
      out += part;
    if (e == strv::npos) break;
    out += "\\'";
    b = e + 1;
  }
  return out;
}

// (q+): like (q-), but text with unprintable characters becomes one
// $'…' word with \C- and \M- for them, and text with a single quote has
// every other part quoted.
str quote_plus(strv s, bool mb, char bang, bool rc_quotes = false) {
  if (s.empty()) return "''";
  bool unprintable = false;
  for (s::size_t i = 0, n = 0; i < s.size() and not unprintable; i += n ? n : 1)
    unprintable = (n = printable_len(s, i, mb)) == 0;
  if (unprintable) {
    str out = "$'";
    for (s::size_t i = 0; i < s.size();) {
      s::size_t n = printable_len(s, i, mb);
      auto c = static_cast<unsigned char>(s[i]);
      if (s::size_t len = 1; n == 0 and c >= 0x80 and mb) {   // (zsh's wcs_nicechar)
        auto wide = static_cast<unsigned>(utf8_decode(s, i, len));
        if (len > 1) i += len - 1;
        if (len > 1 and wide >= 0x100) {
          ++i;
          char buf[12];
          s::snprintf(buf, sizeof buf, "\\u%04x", wide);
          out += buf;
          continue;
        }
        if (len > 1) c = static_cast<unsigned char>(wide);
      }
      if (n) {
        if (n == 1 and strv("'\\").find(s[i]) != strv::npos) out += '\\';
        out += s.substr(i, n);
        i += n;
        continue;
      }
      ++i;
      if (c == '\n' or c == '\t') { out += dollar_escape(c, true); continue; }
      if (c >= 0x80) { out += "\\M-"; c = static_cast<unsigned char>(c - 0x80); }
      if (c < 0x20)       { out += "\\C-"; out += static_cast<char>(c + 0x40); }
      else if (c == 0x7f) out += "\\C-?";
      else                out += static_cast<char>(c);
    }
    return out + "'";
  }
  if (s.find('\'') == strv::npos)
    return needs_quotes(s, true, bang) ? "'" + str(s) + "'" : str(s);
  // RC_QUOTES: one pair of quotes, a quote inside doubled (zsh's
  // quotedzputs).
  if (rc_quotes) {
    str out = "'";
    for (char c : s) out += c == '\'' ? str("''") : str(1, c);
    return out + "'";
  }
  str out;
  for (s::size_t b = 0;;) {
    auto e = s.find('\'', b);
    strv part = s.substr(b, e == strv::npos ? strv::npos : e - b);
    if (not part.empty()) out += "'" + str(part) + "'";
    if (e == strv::npos) break;
    out += "\\'";
    b = e + 1;
  }
  return out;
}

// (U), (L), (C), :u and :l: `how` is 'U', 'L' or 'C' (capitalize each
// word); under `mb` a UTF-8 character is mapped as one character.
str map_case(strv s, char how, bool mb) {
  str out;
  out.reserve(s.size());
  bool start = true;
  for (s::size_t i = 0; i < s.size();) {
    s::size_t len = 1;
    char32_t c = mb ? utf8_decode(s, i, len) : static_cast<unsigned char>(s[i]);
    bool up = how == 'U' or (how == 'C' and start);
    if (len == 1 and c < 0x80) {
      auto u = static_cast<unsigned char>(s[i]);
      out += static_cast<char>(up ? s::toupper(u) : s::tolower(u));
      start = not s::isalnum(u);
    } else if (len > 1) {
      auto w = static_cast<wint_t>(c);
      utf8_append(out, static_cast<char32_t>(up ? ::towupper(w) : ::towlower(w)));
      start = not ::iswalnum(w);
    } else {
      out += s[i];
      start = true;
    }
    i += len;
  }
  return out;
}

// `words` joined with `sep` between them.
str join_words(const vec<str>& words, strv sep) {
  str out;
  for (s::size_t k = 0; k < words.size(); ++k) {
    if (k) out += sep;
    out += words[k];
  }
  return out;
}

// A piece of text split on $IFS.  `keep` is false only for the empty
// pieces that leading or trailing IFS whitespace leaves: they glue the
// neighbouring text but vanish as words of their own.
struct IfsPiece {
  str       text;
  bool      keep = true;
  s::size_t at   = 0;   // where it starts in the text split
};

// The parts of `s` between occurrences of `sep`, empty ones included.
vec<str> split_on(strv s, strv sep) {
  vec<str> out;
  for (s::size_t b = 0;;) {
    auto e = s.find(sep, b);
    out.emplace_back(s.substr(b, e == strv::npos ? strv::npos : e - b));
    if (e == strv::npos) break;
    b = e + sep.size();
  }
  return out;
}

// Text as zsh's zerr() prints it: control characters as \t, \n or ^X.
str nice_text(strv s) {
  str out;
  for (char ch : s) {
    auto c = static_cast<unsigned char>(ch);
    if (c == '\n')                  out += "\\n";
    else if (c == '\t')             out += "\\t";
    else if (c < 0x20 or c == 0x7f) { out += '^'; out += static_cast<char>(c ^ 0x40); }
    else                            out += ch;
  }
  return out;
}

}  // namespace

s::size_t char_len_at(strv s, s::size_t k, bool mb) {
  if (static_cast<unsigned char>(s[k]) < 0x80 or not mb or MB_CUR_MAX == 1) return 1;
  s::size_t len = 1;
  (void)utf8_decode(s, k, len);
  return s::max<s::size_t>(len, 1);
}

bool ifs_char(strv s, s::size_t k, s::size_t len, strv ifs, bool mb) {
  // An ASCII character is one byte of $IFS (none of a multibyte one).
  if (len == 1 and static_cast<unsigned char>(s[k]) < 0x80) return ifs.find(s[k]) != strv::npos;
  // Otherwise only a whole valid character, as zsh's ifs_wide holds: none
  // without MULTIBYTE, and never an undecodable byte.
  if (not mb) return false;
  // A single-byte locale's characters are its bytes.
  if (MB_CUR_MAX == 1) return ifs.find(s[k]) != strv::npos;
  if (len == 1) return false;
  strv c = s.substr(k, len);
  for (s::size_t i = 0; i < ifs.size();) {
    s::size_t l = char_len_at(ifs, i, mb);
    if (l > 1 and ifs.substr(i, l) == c) return true;
    i += l;
  }
  return false;
}

// zsh's inittyptab: a blank is IFS whitespace unless every time $IFS has
// it, the next byte is the same blank (that pair skipped).
static bool blank_is_white(char c, strv ifs) {
  for (s::size_t i = 0; i < ifs.size(); ++i) {
    if (ifs[i] != c) continue;
    if (i + 1 < ifs.size() and ifs[i + 1] == c) ++i;
    else return true;
  }
  return false;
}

IfsWhite::IfsWhite(strv ifs)
    : space{blank_is_white(' ', ifs)},
      tab{blank_is_white('\t', ifs)},
      newline{blank_is_white('\n', ifs)} {}

namespace {

// zsh's spacesplit(): a run of IFS whitespace with at most one other IFS
// character in it is one separator, so two non-whitespace separators in a
// row, or one at either end, leave an empty piece that is kept.
vec<IfsPiece> ifs_pieces(strv s, strv ifs, bool mb) {
  s::size_t n = s.size();
  auto len_at  = [&](s::size_t k) { return char_len_at(s, k, mb); };
  auto is_sep  = [&](s::size_t k) { return ifs_char(s, k, len_at(k), ifs, mb); };
  IfsWhite white{ifs};
  auto is_ws   = [&](s::size_t k) { return white(s[k]); };
  auto is_hard = [&](s::size_t k) { return is_sep(k) and not is_ws(k); };
  vec<IfsPiece> out;
  s::size_t i = 0;
  auto skip_ws = [&] { while (i < n and is_ws(i)) ++i; };
  skip_ws();
  if (i < n and is_hard(i)) out.push_back({"", true, 0});
  else if (i != 0)          out.push_back({"", false, 0});
  s::size_t t = 0;
  while (i < n) {
    if (is_hard(i)) { i += len_at(i); skip_ws(); }
    t = i;
    while (i < n and not is_sep(i)) i += len_at(i);
    out.push_back({str(s.substr(t, i - t)), true, t});
    t = i;
    skip_ws();
  }
  if (t != i) out.push_back({"", false, i});
  return out;
}

// ---------------------------------------------------------------------------
// Fields: words under construction.  `lit[i]` marks text[i] as literal,
// i.e. quoted or produced by an expansion, so not pattern/brace/tilde syntax.
// ---------------------------------------------------------------------------
struct Field {
  str       text;
  vec<bool> lit;
  bool quoted   = false;   // had quotes, so it survives being empty
  bool empty_at = false;   // an empty "$@" landed here
  // An array, a command substitution or a split landed here unquoted,
  // and no scalar since (an operand's Value::no_word).
  bool array_landed = false;
  bool dropped  = false;   // ${^x} of an empty array: the word goes away
  bool brace_word = false;   // a brace expansion's (plain_brace_word)
  // Each active backslash is a token (put_tokens() or a quoting said which),
  // not a value's text, where the second of a pair is what the first quotes.
  bool settled  = false;
  // An (e) took the backslash of a `$` or a backquote in it (zsh's Bnull):
  // the token backslashes after that are text (zsh's remnulargs).
  bool escaped_dollar = false;
  // Where in `text` each quoted string began, so splitting an operand
  // keeps a quoted empty string as a word (`${=t:+a "" b}`).  Only the
  // scanner sets it; slices and joins leave it out.
  vec<s::size_t> qmarks;
  // ... and the first quote of any kind but $'…' (zsh's inull characters).
  s::size_t null_at = str::npos;
  // Where escape_bare() put a backslash: text, but none of the pattern
  // the word is (as_pattern(), has_unlit_glob()).  In order.
  vec<s::size_t> added;

  void put(char c, bool l) { text += c; lit.push_back(l); }
  void null_here() { null_at = s::min(null_at, text.size()); }
  // The text of an expansion: even where it may glob, its braces and
  // commas are never brace syntax, and under SH_GLOB (`sh_glob`) ( ) | and
  // < are no pattern characters (zsh's shtokenize), nor are its `$` and
  // backquotes ever code: an active one is what a :s replacement wrote.
  // Nor is a backslash before one of those then a token.
  void put(strv s, bool l, bool sh_glob = false, bool open_end = false) {
    s::size_t from = text.size();
    bool escaped = false;   // after a backslash that isn't itself
    for (s::size_t k = 0; k < s.size(); ++k) {
      char c = s[k];
      bool text_escape = sh_glob and c == '\\' and not escaped and k + 1 < s.size()
                     and SH_GLOB_TEXT.find(s[k + 1]) != strv::npos;
      put(c, l or c == '{' or c == '}' or c == ',' or c == '$' or c == '`' or text_escape
                or (sh_glob and SH_GLOB_TEXT.find(c) != strv::npos));
      escaped = c == '\\' and not escaped;
    }
    if (settled and not l) settle(from);
    else if (not l)        quote_pairs(from, sh_glob, open_end);
  }
  // Of the active backslashes from `from` on: what a token quotes is active
  // too, so that as_pattern() writes the pair as a quoted character, and any
  // other is text (`C:\dir`), one that ends the value too but where the
  // text after it is tokenized with it (`open_end`: a subscript's).
  void quote_pairs(s::size_t from, bool sh_glob, bool open_end = false);
  // The active backslashes from `from` on that are no tokens, and what one
  // that is quotes, as text: as the rest of a settled word.
  void settle(s::size_t from = 0, bool sh_glob = false);

  Field slice(s::size_t b, s::size_t e) const {
    Field f;
    f.text   = text.substr(b, e - b);
    f.lit    = vec<bool>(lit.begin() + static_cast<s::ptrdiff_t>(b),
                         lit.begin() + static_cast<s::ptrdiff_t>(e));
    f.quoted  = quoted;
    f.settled = settled;
    for (auto k = s::lower_bound(added.begin(), added.end(), b); k != added.end() and *k < e; ++k)
      f.added.push_back(*k - b);
    return f;
  }
  // The text without the backslashes in `added`.
  Field unescaped() const {
    Field f;
    s::size_t b = 0;
    for (s::size_t k : added) {
      f.append(*this, b, k);
      b = k + 1;
    }
    f.append(*this, b, text.size());
    f.added.clear();
    f.quoted  = quoted;
    f.settled = settled;
    return f;
  }
  void append(const Field& o) {
    if (settled != o.settled and not text.empty() and not o.text.empty()) {
      if (not settled) {
        settle();
      } else {
        Field f = o;
        f.settle();
        append(f);
        return;
      }
    }
    settled = settled or o.settled;
    append(o, 0, o.text.size());
  }
  // o.text[b, e), without a temporary slice.
  void append(const Field& o, s::size_t b, s::size_t e) {
    auto k = s::lower_bound(o.added.begin(), o.added.end(), b);
    for (; k != o.added.end() and *k < e; ++k) added.push_back(text.size() + *k - b);
    text.append(o.text, b, e - b);
    lit.insert(lit.end(), o.lit.begin() + static_cast<s::ptrdiff_t>(b),
               o.lit.begin() + static_cast<s::ptrdiff_t>(e));
  }
  // Without its characters `c`.
  void erase(char c) {
    s::size_t to = 0;
    for (s::size_t k = 0; k < text.size(); ++k) {
      if (text[k] == c) continue;
      text[to] = text[k];
      lit[to++] = lit[k];
    }
    text.resize(to);
    lit.resize(to);
  }
  // Whether a value's backslash before text[k] is a token.
  bool is_kept(s::size_t k, bool sh_glob) const {
    return k < text.size() and KEPT_BACKSLASH_CHARS.find(text[k]) != strv::npos
       and not (sh_glob and SH_GLOB_TEXT.find(text[k]) != strv::npos);
  }
  bool unlit(s::size_t i) const { return i < text.size() and not lit[i]; }

  // `s`, a value, as tokens for an outer ${…} (zsh's shtokenize): its
  // pattern characters active, and a backslash that is a token before one of
  // KEPT_BACKSLASH_CHARS; what follows it, and any other backslash, is text.
  // `was`: the same text, whose tokens stay tokens (a (q) left them bare).
  void put_tokens(strv s, bool sh_glob, const Field* was = nullptr);
  // The same of text already here, what is literal staying so.
  void tokens_only(bool sh_glob) {
    Field f;
    f.put_tokens(text, sh_glob);
    for (s::size_t k = 0; k < text.size(); ++k) lit[k] = lit[k] or f.lit[k];
  }

  // The text as a pattern: literal pattern characters get a backslash, and
  // a value's active backslash before one is a backslash (zsh's, the `\` of
  // `\|` under SH_GLOB), not the quote of ours.  In a `[…]` its token
  // backslash (see quote_pairs()) is a member too.
  str as_pattern() const {
    if (not added.empty()) return unescaped().as_pattern();
    str out;
    bool quotes = false;   // the character before is such a backslash
    s::size_t set = strv::npos;  // where a `[…]` open here has its first member
    for (s::size_t i = 0; i < text.size(); ++i) {
      if (lit[i] and QUOTED_PATTERN_CHARS.find(text[i]) != strv::npos)
        out += quotes ? "\\\\" : "\\";
      out += text[i];
      bool escaped = quotes;
      quotes = not quotes and not lit[i] and text[i] == '\\';
      if (lit[i] or escaped) continue;
      if (set == strv::npos) {
        bool negated = unlit(i + 1) and (text[i + 1] == '!' or text[i + 1] == '^');
        if (text[i] == '[') set = i + 1 + negated;
      } else if (text[i] == ']' and i > set) {
        set = strv::npos;
      } else if (text[i] == '[' and unlit(i + 1) and text[i + 1] == ':') {
        s::size_t e = text.find(':', i + 2);   // `[:alpha:]`, its `:]` not quoted
        if (e == str::npos or not unlit(e) or not unlit(e + 1) or text[e + 1] != ']') continue;
        out.append(text, i + 1, e + 1 - i);
        i = e + 1;
      } else if (quotes and i + 1 < text.size() and not lit[i + 1]) {
        out += "\\\\";   // (one there is a member too, zsh's Bnullkeep)
      }
    }
    return out;
  }
  bool has_unlit_glob() const {
    if (not added.empty()) return unescaped().has_unlit_glob();
    for (s::size_t i = 0; i < text.size(); ++i) {
      if (lit[i]) continue;
      if (text[i] == '\\') ++i;   // (what it quotes: see quote_pairs())
      else if (strv("*?[(<^#~|").find(text[i]) != strv::npos) return true;
    }
    return false;
  }
};

// Whether f.text[k] is a value's backslash that is a token (zsh's Bnullkeep
// once shtokenize has the text): active, before one of KEPT_BACKSLASH_CHARS,
// and not itself after such a one.
bool kept_backslash(const Field& f, s::size_t k) {
  if (f.text[k] != '\\' or f.lit[k]) return false;
  if (f.settled) return true;
  if (k + 1 >= f.text.size()
      or KEPT_BACKSLASH_CHARS.find(f.text[k + 1]) == strv::npos)
    return false;
  s::size_t b = k;
  while (b > 0 and f.text[b - 1] == '\\' and f.unlit(b - 1)) --b;
  return (k - b) % 2 == 0;
}

// Whether f.text[k] is in a numeric glob, `<1-9>`, all of it unquoted.
bool in_numeric_glob(const Field& f, s::size_t k) {
  auto digit = [](char c) { return c >= '0' and c <= '9'; };
  auto inner = [&](s::size_t q) {
    return f.unlit(q) and (digit(f.text[q]) or f.text[q] == '-');
  };
  if (f.lit[k] or (f.text[k] != '<' and f.text[k] != '>' and not inner(k))) return false;
  s::size_t b = k, dashes = 0;
  if (f.text[k] != '<') {
    while (b > 0 and inner(b - 1)) --b;
    if (b == 0 or not f.unlit(b - 1) or f.text[b - 1] != '<') return false;
    --b;
  }
  s::size_t e = b + 1;
  for (; inner(e); ++e) dashes += f.text[e] == '-';
  return dashes == 1 and f.unlit(e) and f.text[e] == '>';
}
// Whether f.text[k] is still a token of zsh's: an unquoted character of
// TOKEN_CHARS, the `<` or `>` of a numeric glob (any other of those is
// text: `<user@host>`), or the `!` of a `[!…]`.
bool is_token(const Field& f, s::size_t k) {
  if (f.lit[k]) return false;
  char c = f.text[k];
  if (c == '<' or c == '>') return in_numeric_glob(f, k);
  if (c == '!') return k > 0 and f.text[k - 1] == '[' and not f.lit[k - 1];
  return TOKEN_CHARS.find(c) != strv::npos;
}
bool has_token(strv s) { return s.find_first_of(TOKEN_CHARS) != strv::npos; }
// The byte zsh has for the token `c` (its Pound … Bang), which is what some
// quotings print of it.
char token_byte(char c) noexcept {
  switch (c) {
    case '#': return '\x84';
    case '^': return '\x86';
    case '*': return '\x87';
    case '(': return '\x88';
    case ')': return '\x8a';
    case '=': return '\x8d';
    case '|': return '\x8e';
    case '[': return '\x91';
    case ']': return '\x92';
    case '<': return '\x94';
    case '>': return '\x95';
    case '?': return '\x97';
    case '~': return '\x98';
    case '-': return '\x9b';
    case '!': return '\x9c';
    case '\\': return '\xa0';
    default: return c;
  }
}
// Whether zsh's quoting leaves it bare: such a token, a numeric glob's
// range, a value's `>` (one an operand wrote is text) or token backslash,
// but not what follows that (`${(q)${u:-$~x}}`), which it quotes.
bool stays_active(const Field& f, s::size_t k) {
  if (not f.settled and k > 0 and kept_backslash(f, k - 1)) return false;
  return is_token(f, k) or in_numeric_glob(f, k) or kept_backslash(f, k)
      or (f.text[k] == '>' and f.unlit(k));
}

// Whether f.text[k] is one of zsh's tokens, for a separator to match: what
// stays_active() but a range's digits and `-`, a value's `!`, and any other `-`.
bool sep_token(const Field& f, s::size_t k) {
  if (f.lit[k]) return false;
  char c = f.text[k];
  if (c == '-') return not in_numeric_glob(f, k);
  if (c == '!') return true;
  return not s::isdigit(static_cast<unsigned char>(c)) and stays_active(f, k);
}

void Field::settle(s::size_t from, bool sh_glob) {
  for (s::size_t k = from; k < text.size(); ++k) {
    if (text[k] != '\\' or lit[k]) continue;
    if (is_kept(k + 1, sh_glob)) lit[++k] = true;
    else                         lit[k] = true;
  }
  settled = true;
}

void Field::quote_pairs(s::size_t from, bool sh_glob, bool open_end) {
  for (s::size_t k = from; (k = text.find('\\', k)) != str::npos; ++k) {
    if (lit[k] or (open_end and k + 1 == text.size())) continue;
    if (is_kept(k + 1, sh_glob)) lit[++k] = false;
    else                         lit[k] = true;
  }
}

void Field::put_tokens(strv s, bool sh_glob, const Field* was) {
  s::size_t from = text.size();
  settled = false;
  put(s, false, sh_glob);
  settled = true;
  bool escaped = false;   // after a backslash that isn't itself
  for (s::size_t k = from; k < text.size(); ++k) {
    bool token = was and stays_active(*was, k - from);
    bool backslash = text[k] == '\\';
    if (escaped and (backslash or (not token and is_kept(k, sh_glob)))) {
      lit[k - 1] = false;
      lit[k] = not token;
      escaped = false;
      continue;
    }
    escaped = backslash;
    if (token) lit[k] = false;
    else if (backslash) lit[k] = true;
  }
}

// Where the `$(…)`, `${…}`, `$[…]` or `…` at s[k] ends, its last character:
// k where there is none, s.size() or more where it isn't closed.
s::size_t substitution_end(strv s, s::size_t k) {
  s::size_t e = k;
  if (s[k] == '$' and k + 1 < s.size() and strv("({[").find(s[k + 1]) != strv::npos)
    e = find_close(s, k + 1);
  else if (s[k] == '`')
    for (++e; e < s.size() and s[e] != '`'; ++e) e += s[e] == '\\';
  return e;
}

// Whether one of them isn't closed: zsh's (e) of that fails (its
// subst_parse_str), making no word and running nothing.  (Not a `${`, which
// the scan has as a `bad substitution`.)  The braces in a `$(…)` pair as the
// command's will, unless `ignore_braces`, the option now.
bool unclosed_substitution(const str& s, bool ignore_braces) {
  auto end_of = [&](s::size_t k) {
    bool command = s[k] == '$' and k + 1 < s.size() and s[k + 1] == '(';
    if (ignore_braces or not command) return substitution_end(s, k);
    auto braces = s::exchange(OperandBraces, BraceText::TOKEN);
    s::size_t e = substitution_end(s, k);
    OperandBraces = braces;
    return e;
  };
  for (s::size_t k = 0; k < s.size(); ++k) {
    if (s[k] == '\\') ++k;
    else if (s::size_t e = end_of(k); e < s.size()) k = e;
    else return s[k] == '`' or s[k + 1] != '{';
  }
  return false;
}

// `s` for an (e) that takes one of each two backslashes, where zsh's takes
// none: each pair twice, so that the (e) leaves the text as it was (`\\\|`
// stays `\\\|`, not `\\|`, a pipe to an `eval`).  Not the backslash of a `$` or
// a backquote, which goes, nor those in a substitution, which is run as it is.
str keep_escapes(const str& s) {
  str out;
  for (s::size_t k = 0; k < s.size();) {
    if (s[k] == '\\') {
      s::size_t e = s::min(s.find_first_not_of('\\', k), s.size());
      s::size_t pairs = (e - k) / 2;
      out.append(4 * pairs, '\\');
      k += 2 * pairs;
      if (k == e) continue;
      out += '\\';
      if (++k < s.size()) out += s[k++];
      continue;
    }
    s::size_t e = substitution_end(s, k);
    if (e >= s.size()) e = k;
    out.append(s, k, e - k + 1);
    k = e + 1;
  }
  return out;
}

// Which characters of an operand's word split it: its unquoted ones in
// $IFS, whole characters under MULTIBYTE, but none that is a token to zsh's
// lexer in a `${…}` (`text`: those there that its options leave as text).
struct FieldSeps {
  FieldSeps(const Field& word, strv seps, bool mb, strv text) : f{word} {
    ifs.reserve(seps.size());
    for (char c : seps)
      if (OPERAND_TOKENS.find(c) == strv::npos or text.find(c) != strv::npos) ifs += c;
    // What zsh's lexer made tokens separates nothing either: a comma in braces,
    // a numeric glob's brackets and a group's `!`.
    auto odd = [](char c) {
      return static_cast<unsigned char>(c) >= 0x80 or strv(",<>!").find(c) != strv::npos;
    };
    if (s::none_of(ifs.begin(), ifs.end(), odd)) return;
    mask.resize(f.text.size());
    for (s::size_t k = 0; k < f.text.size();) {
      s::size_t len = char_len_at(f.text, k, mb);
      if (not f.lit[k] and ifs_char(f.text, k, len, ifs, mb))
        for (s::size_t q = k; q < k + len; ++q) mask[q] = true;
      k += len;
    }
    int braces = 0, parens = 0;
    for (s::size_t k = 0; k < f.text.size(); ++k) {
      if (f.lit[k]) continue;
      char c = f.text[k];
      if (c == '{' or c == '}') braces += text.find(c) != strv::npos ? 0 : c == '{' ? 1 : -1;
      if (c == '(' or c == ')') parens += c == '(' ? 1 : -1;
      if (mask[k] and ((c == ',' and braces > 0)
                       or ((c == '<' or c == '>') and in_numeric_glob(f, k))
                       or (c == '!' and parens > 0 and k + 1 < f.text.size()
                           and f.text[k + 1] == '(' and not f.lit[k + 1])))
        mask[k] = false;
    }
  }
  bool operator()(s::size_t k) const {
    return mask.empty() ? not f.lit[k] and ifs.find(f.text[k]) != strv::npos : bool(mask[k]);
  }

  static constexpr strv OPERAND_TOKENS = "*?[]()|^#~={}";

  const Field& f;
  str          ifs;
  vec<bool>    mask;   // only with a multibyte separator
};

// A UTF-8 continuation byte: no character of its own.
constexpr bool continuation_byte(char c) noexcept {
  return (static_cast<unsigned char>(c) & 0xc0) == 0x80;
}

// A parameter's value while ${…} is being worked on.
struct Value {
  // Per element: an empty word a ${=x} separator made (zsh's nulstring),
  // a word even unquoted.  Kept only while it lines up with `arr`.
  vec<bool>  nul_elems;
  // One place for each of the text's characters (its elements one after
  // another; a multibyte one is one): '1' at a `~` or `=` the operand
  // wrote unquoted, '0' at another one, '.' elsewhere.
  str        token_mask;
  vec<str>   arr;
  str        scalar;
  // The words of a ${x:-word} operand with their quoting kept, so that
  // unquoted pattern characters in `word` still glob.  Only used while
  // the value's text is still exactly these words.
  vec<Field> words;
  bool       set   = false;
  bool       array = false;
  // (e), (V), (Q) or (%) worked on the value: a later ${=x} split's empty
  // words are not kept.
  bool       nul_gone = false;
  // In an assignment's value: the text is a ${x:-word} operand's whose
  // `~`, `=` and `:` are still zsh's tokens, so the assignment's own
  // filesub sees them (they go back into the word as active characters).
  bool       assign_tokens = false;
  // `words` were made from a value (:s's replacement, (~j)), not written
  // in an operand: a split cuts them at every $IFS character, their marks
  // only saying what globs.
  bool       words_from_value = false;
  // A :s that matched had a `$` or backquote in its replacement (here or
  // in a nested ${…} or operand): an (e) leaves an element with one of
  // its substitutions cut apart as text (zsh's tokens are broken there).
  bool       subst_code : 1 = false;
  bool       subst_esc : 1 = false;   // ... written escaped (no token)
  // Such a value's cut pieces were joined again in double quotes: an (e)
  // over it still leaves it as text (zsh's tokens stay broken).
  bool       subst_cut : 1 = false;
  // An operand that gave no word at all (an empty array, `${^x}` of
  // one), as opposed to one empty word (zsh's multsub isarr).
  bool       no_word : 1 = false;
  // Such an operand, split at once (operand_split()), began or ended with
  // an unquoted separator: it is cut from the text beside it (zsh's
  // MULTSUB_WS_AT_START and _AT_END).
  bool       ws_start : 1 = false;
  bool       ws_end : 1 = false;
  // A nested ${…}'s operand words: their quotes are gone, so a split cuts
  // them at any $IFS character.
  bool       unquoted_words : 1 = false;
  // One word of it is an array: an operand ending in a $(…), and, for an
  // outer ${…}, (A) with no assignment.
  bool       array_forced : 1 = false;
  // An array of one that is a scalar for an outer ${…} (param_rest's
  // `list`): what an (s), (f) or ${=x} found nothing to split in.
  bool       one_piece : 1 = false;
  // The scalar is a quoted empty word (zsh's Nularg, as nul_elems for an
  // array's): a word even unquoted, and a character to a length or padding.
  bool       nul_scalar : 1 = false;
  // The pieces (s), (f) or (z) made in double quotes without (@): an empty
  // one is no word of an operand's (zsh's isarr 2).
  bool       dq_pieces : 1 = false;
  // The one element of an (A) or (u) in double quotes: an empty one is no
  // word either.
  bool       lone_element : 1 = false;
  // A backslash quoting left tokens of `words` bare, as zsh's: where the
  // value goes into the word they are escaped (escape_bare()).
  bool       bare_tokens : 1 = false;
  // A (~j), (~l) or (~r) separator is in it, which zsh's quoting leaves bare
  // too, but an operand has as text.
  bool       live_sep : 1 = false;
  // The character of its text that stands for zsh's Nularg, 0 for none.  An
  // empty word is one alone (nul_elems, nul_scalar); of several joined each
  // is a character, to lengths, padding and quoting, until the word is done
  // or something untokenizes the text.  A byte no text of `v` has.
  char       nul_char = 0;

  vec<str> list() const {
    if (array) return arr;
    return {scalar};
  }
  bool words_current() const {
    if (words.empty()) return false;
    if (not array) return words.size() == 1 and words[0].text == scalar;
    if (arr.size() != words.size()) return false;
    for (s::size_t k = 0; k < arr.size(); ++k)
      if (arr[k] != words[k].text) return false;
    return true;
  }
  // The text is rebuilt: no tokens, also in the operand's words kept for
  // their pattern characters (they would make `~` active again) but for a
  // modifier (`words_too` false), which leaves zsh's.
  void drop_tokens(bool words_too = true) {
    assign_tokens = false;
    token_mask.clear();
    if (not words_too) return;
    for (auto& w : words)
      for (s::size_t k = 0; k < w.text.size(); ++k)
        if (strv("~=:").find(w.text[k]) != strv::npos) w.lit[k] = true;
  }
  // The same of the tokens zsh's quoting leaves bare but jfsh has as text
  // elsewhere, a value's backslash and `>`.
  void drop_bare_tokens() {
    bare_tokens = false;
    for (auto& w : words)
      for (s::size_t k = 0; k < w.text.size(); ++k)
        if (w.text[k] == '\\' or (w.text[k] == '>' and not in_numeric_glob(w, k)))
          w.lit[k] = true;
  }
  void make_scalar(str s) {
    array = false;
    scalar = s::move(s);
    arr.clear();
    nul_elems.clear();
    nul_scalar = false;
  }
  void make_array(vec<str> a) {
    array = true;
    arr = s::move(a);
    scalar.clear();
    nul_elems.clear();
    nul_scalar = no_word = false;   // (of an operand's empty scalar only)
  }
  // The elements joined, with their Nulargs.
  void join(strv sep) {
    bool one = arr.size() == 1 and nul_at(0);
    show_nuls(sep);
    make_scalar(join_words(arr, sep));
    nul_scalar = one;
  }
  // The empty words of several elements as characters, before `sep` joins
  // them (none where every byte is taken: they go).
  void show_nuls(strv sep) {
    if (arr.size() < 2 or not has_nul()) return;
    if (nul_char == 0) nul_char = free_byte(sep);
    if (nul_char == 0) return;
    bool marked = words_current();
    for (s::size_t k = 0; k < arr.size(); ++k) {
      if (not nul_at(k)) continue;
      arr[k] += nul_char;
      if (marked) words[k].put(nul_char, true);
    }
    nul_elems.clear();
  }
  // A byte in none of the elements, nor in `sep`: one UTF-8 hasn't.
  char free_byte(strv sep) const {
    for (int b = 0xff; b >= 0xf8; --b) {
      auto c = static_cast<char>(b);
      auto has = [c](strv t) { return t.find(c) != strv::npos; };
      if (not has(sep) and not has(scalar) and s::none_of(arr.begin(), arr.end(), has)) return c;
    }
    return 0;
  }
  // The word is done (zsh's remnulargs): the joined Nulargs go, and a text of
  // nothing else is one empty word.
  void hide_nuls() {
    if (nul_char == 0) return;
    char c = s::exchange(nul_char, 0);
    if (array) nul_elems.resize(arr.size());
    for (auto& w : words) w.erase(c);
    for (s::size_t k = 0; k < (array ? arr.size() : 1); ++k) {
      str& text = array ? arr[k] : scalar;
      if (s::erase(text, c) == 0 or not text.empty()) continue;
      if (array) nul_elems[k] = true;
      else       nul_scalar = true;
    }
  }
  // A scalar as an array of one.
  void one_element() {
    if (array) return;
    bool nul = has_nul();
    make_array({scalar});
    if (nul) nul_elems = {true};
  }
  // Only what array elements [b, e) are, or the one at b (`one`), as a
  // subscript or an offset takes them: their marks go with them.
  void take_elements(s::size_t b, s::size_t e, bool one) {
    bool marked = words_current(), nul = nul_elems.size() == arr.size();
    auto range = [&](auto& from) {
      auto at = from.begin();
      return s::remove_cvref_t<decltype(from)>(at + static_cast<s::ptrdiff_t>(b),
                                               at + static_cast<s::ptrdiff_t>(e));
    };
    vec<bool> nuls = nul ? range(nul_elems) : vec<bool>{};
    if (marked) words = range(words);
    else        words.clear();
    if (one) {
      bool was_nul = nul_at(b);
      make_scalar(s::move(arr[b]));
      nul_scalar = was_nul;
      return;
    }
    make_array(range(arr));
    nul_elems = s::move(nuls);
  }
  // Only bytes [b, e) of the scalar, their marks kept.
  void take_text(s::size_t b, s::size_t e) {
    bool nul = nul_scalar and b == 0 and e > 0;
    if (words_current()) {
      words[0] = words[0].slice(b, e);
      words[0].quoted = false;
    } else {
      words.clear();
    }
    make_scalar(scalar.substr(b, e - b));
    nul_scalar = nul;
  }
  bool nul_at(s::size_t k) const {
    return nul_elems.size() == arr.size() and nul_elems[k] and arr[k].empty();
  }
  // Some elements, or the scalar, are such an empty word.
  bool has_nul() const {
    if (not array) return nul_scalar and scalar.empty();
    return nul_elems.size() == arr.size()
       and s::find(nul_elems.begin(), nul_elems.end(), true) != nul_elems.end();
  }
  // Something works on the text: an empty word is empty (zsh's untokenize).
  void drop_nuls() {
    hide_nuls();
    nul_elems.clear();
    nul_scalar = false;
  }
};

// The (flags) of ${(flags)name}.
struct ParamFlags {
  struct Pad {
    str  width;                // arithmetic expression
    str  fill = " ";           // repeated to fill
    str  once;                 // put once next to the word
    bool on  = false;
    bool tok = false;          // read after (~)
  };
  str  z_opts;                 // (Z:opts:): c keeps comments, C strips them, n newlines as blanks
  str  join_sep, split_sep;
  // For # % / and :#: (I:n:) the nth match (see the m_ flags below).
  str  nth;
  opt<str> escapes_g;          // (g:opts:): getkeystring's escapes
  Pad  pad_l, pad_r;           // (l:n::fill::once:), (r:n::fill::once:)
  int  array_assign = 0;       // (A) count: ${(A)x::=…} makes an array, (AA) an association
  int  quote = 0;              // q count; -1 for (q-), -2 for (q+), -3 q after (q+)
  int  prompt  = 0;            // (%): prompt-escape expansion, (%%) with PROMPT_SUBST
  bool upper = false, lower = false, capitalize = false;
  bool at = false, keys = false, values = false;
  bool sort_asc = false, sort_desc = false, sort_nocase = false, sort_numeric = false;
  bool sort_signed = false;   // (-)
  bool sort_index  = false;   // (a): in array order
  bool unique = false, indirect = false, type = false, split_words = false;
  bool noref   = false;        // (!): a named reference itself, not what it refers to
  bool unquote = false, escapes = false;
  bool join = false, split = false;
  bool visible = false;        // (V): escape unprintables; empty elems as ''
  bool arith   = false;        // (#): each element's character code
  bool report_errors = false;  // (X)
  bool eglob = false;          // (*): EXTENDED_GLOB for its patterns
  bool tok_join = false, tok_split = false;   // (j), (s) read after (~)
  bool count_c = false;        // (c): length in characters (after flags)
  bool count_w = false;        // (w): ${#…} counts words
  bool as_name = false;        // read for (P): no padding or case mapping
  bool count_W = false;        // (W): and empty words too
  bool dirabbr = false;        // (D): abbreviate $HOME as ~ in result
  bool match_mode = false;     // (M): invert `:#pat` filter to keep matches
  bool reeval  = false;        // (e): parameter/command/arith re-expansion
  bool quote_pat = false;      // (b): backslash before pattern characters
  // For # % / and :#: (S) substrings, (B) (E) (N) the match's start, end
  // and length, (R) the rest.
  bool m_substr = false, m_begin = false, m_end = false, m_len = false, m_rest = false;
  // (e), (Q), (%), (g) and (z): zsh's tokens go (a :s result doesn't glob).
  bool untokenizes() const {
    return reeval or unquote or prompt or escapes_g or split_words;
  }
};

constexpr s::size_t NONE = static_cast<s::size_t>(-1);

// The delimiter of a flag's argument at f[k]: one character, a multibyte
// one whole in a multibyte locale (zsh's get_strarg).
strv delimiter_at(strv f, s::size_t k) {
  s::size_t len = 1;
  if (MB_CUR_MAX > 1 and static_cast<unsigned char>(f[k]) >= 0x80) (void)utf8_decode(f, k, len);
  return f.substr(k, len);
}

// Reads the delimited argument that starts at f[i + 1] (`:arg:`, `<arg>`,
// `(arg)`…), leaving `i` on (the last byte of) the closing delimiter.
opt<str> read_delimited(strv f, s::size_t& i) {
  if (i + 1 >= f.size()) return s::nullopt;
  if (strv mb = delimiter_at(f, i + 1); mb.size() > 1) {
    auto e = f.find(mb, i + 1 + mb.size());
    if (e == strv::npos) return s::nullopt;
    str arg(f.substr(i + 1 + mb.size(), e - i - 1 - mb.size()));
    i = e + mb.size() - 1;
    return arg;
  }
  char open = f[++i];
  char close = open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}'
             : open == '<' ? '>' : open;
  auto e = f.find(close, i + 1);
  if (e == strv::npos) return s::nullopt;
  str arg(f.substr(i + 1, e - i - 1));
  i = e;
  return arg;
}

// zsh's getkeystring for (g:…:): \a \n \b \t \v \f \r \e, \uXXXX and
// \UXXXXXXXX (one the locale has no character for sets `bad` and ends the
// text), octal (`\0NNN`, with `o` also `\NNN`) and `\xHH`; with `e`
// (GETKEY_EMACS) also \E, \M-x and \C-x; with `c` (GETKEY_CTRL) ^x.
enum GetKey : int { GETKEY_OCTAL_ESC = 1, GETKEY_EMACS = 2, GETKEY_CTRL = 4 };
str getkeystring(strv s, int how, bool& bad) {
  str t;
  bool meta = false, control = false;
  int meta_order = 0;   // zsh's meta: 1, or 2 when after a \C-
  for (s::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' and i + 1 < s.size()) {
      char c = s[++i];
      bool added = true;   // a pending \M- or \C- applies to what it gives
      switch (c) {
        case 'a': t += '\a';
        break; case 'n': t += '\n';
        break; case 'b': t += '\b';
        break; case 't': t += '\t';
        break; case 'v': t += '\v';
        break; case 'f': t += '\f';
        break; case 'r': t += '\r';
        break; case 'E':
          if (not (how & GETKEY_EMACS)) {
            t += '\\';
            --i;
            continue;
          }
          t += '\033';

        break; case 'e': t += '\033';
        break; case 'M':
          if (how & GETKEY_EMACS) {
            if (i + 1 < s.size() and s[i + 1] == '-') ++i;
            meta = true;
            meta_order = control ? 2 : 1;
          } else {
            t += '\\';
            --i;
          }
          added = false;
        break; case 'C':
          if (how & GETKEY_EMACS) {
            if (i + 1 < s.size() and s[i + 1] == '-') ++i;
            control = true;
          } else {
            t += '\\';
            --i;
          }
          added = false;
        break; case 'u': case 'U': {
          char32_t w = 0;
          for (int n = c == 'u' ? 4 : 8; n > 0 and i + 1 < s.size(); --n) {
            char d = s[i + 1];
            if (d >= '0' and d <= '9') w = w * 16 + static_cast<char32_t>(d - '0');
            else if ((d >= 'a' and d <= 'f') or (d >= 'A' and d <= 'F'))
              w = w * 16 + static_cast<char32_t>((d & 0x1f) + 9);
            else break;
            ++i;
          }
          if (not locale_append(t, w)) {
            // CHARSET_FAILED: the text ends here.
            bad = true;
            return t;
          }
          added = false;
        }

        break; default:
          if ((c >= '0' and c <= '7') or c == 'x') {
            if (not (how & GETKEY_OCTAL_ESC)) {
              if (c == '0') {
                ++i;
              } else if (c != 'x') {
                t += '\\';
                --i;
                continue;
              }
            }
            // At most three characters, as zsh's s[3] cut.
            s::size_t b = i < s.size() and s[i] == 'x' ? i + 1 : i;
            s::size_t lim = s::min(s.size(), i + 3);
            int base = i < s.size() and s[i] == 'x' ? 16 : 8;
            long v = 0;
            s::size_t k = b;
            for (; k < lim; ++k) {
              char d = s[k];
              int dv = d >= '0' and d <= '9' ? d - '0'
                     : base == 16 and d >= 'a' and d <= 'f' ? d - 'a' + 10
                     : base == 16 and d >= 'A' and d <= 'F' ? d - 'A' + 10 : -1;
              if (dv < 0 or dv >= base) break;
              v = v * base + dv;
            }
            t += static_cast<char>(v);
            i = k - 1;
          } else {
            if (not (how & GETKEY_EMACS) and c != '\\') t += '\\';
            t += c;
          }
      }
      if (not added) continue;
    } else if (s[i] == '^' and not control and (how & GETKEY_CTRL) and i + 1 < s.size()) {
      control = true;
      continue;
    } else {
      t += s[i];
    }
    if (meta and meta_order == 2) {
      t.back() = static_cast<char>(t.back() | 0x80);
      meta = false;
    }
    if (control) {
      t.back() = t.back() == '?' ? '\x7f' : static_cast<char>(t.back() & 0x9f);
      control = false;
    }
    if (meta) {
      t.back() = static_cast<char>(t.back() | 0x80);
      meta = false;
    }
  }
  return t;
}

// Where an unbraced reference that begins after a `$` at w[n] ends:
// $name, $name[sub] (not under KSH_ARRAYS), $1 ($10 but under
// KSH_ARRAYS), $?, $#name, $+name, $=name, $~name, $^name, and csh-style
// modifiers ($x:h, $x:s/a/b/; not under KSH_ARRAYS).  npos when there is
// none (a `$` as text).  `wide`: OptionState::wide_idents().
s::size_t unbraced_ref_end(strv w, s::size_t n, bool ksh_arrays, bool posix_identifiers,
                           bool wide) {
  s::size_t j = n;
  while (j < w.size() and (w[j] == '=' or w[j] == '~' or w[j] == '^')) ++j;
  if (j < w.size() and (w[j] == '#' or w[j] == '+') and param_name_end(w, j + 1, wide) > j + 1) {
    // $#name is a length, but under POSIX_IDENTIFIERS $# then `name`.
    if (w[j] == '+' or not posix_identifiers) ++j;
  } else if (j < w.size() and w[j] == '#' and j + 1 < w.size() and not posix_identifiers
             and (s::isdigit(static_cast<unsigned char>(w[j + 1]))
                  or strv("*@?$-").find(w[j + 1]) != strv::npos)) {
    // $#1, $#*, $#?: the length of those too (zsh's paramsubst).
    ++j;
  }
  if (s::size_t e = param_name_end(w, j, wide); e > j) {
    j = e;
    // Under KSH_ARRAYS a subscript needs the braces (zsh's getvalue).
    if (j < w.size() and w[j] == '[' and not ksh_arrays) {
      s::size_t close = find_close(w, j);
      if (close != strv::npos) j = close + 1;
    }
  } else if (j < w.size() and s::isdigit(static_cast<unsigned char>(w[j]))) {
    ++j;
    if (not ksh_arrays)
      while (j < w.size() and s::isdigit(static_cast<unsigned char>(w[j]))) ++j;
  } else if (j < w.size() and is_special_param(w[j])) {
    ++j;
    // $@[2], $*[1,2], $#[1] take a subscript too (not $1[2]).
    if (j < w.size() and w[j] == '[' and not ksh_arrays) {
      s::size_t close = find_close(w, j);
      if (close != strv::npos) j = close + 1;
    }
  } else {
    return strv::npos;
  }
  // The modifiers: the g, w and W:sep: prefixes, then the modifier.
  for (; not ksh_arrays;) {
    s::size_t k = j;
    if (k + 1 >= w.size() or w[k] != ':') break;
    s::size_t at = k + 1;
    bool bad = false;
    while (at < w.size() and (w[at] == 'g' or w[at] == 'w' or w[at] == 'W')) {
      if (w[at++] != 'W') continue;
      if (at >= w.size()) { bad = true; break; }
      s::size_t close = w.find(w[at], at + 1);
      if (close == strv::npos) { bad = true; break; }
      at = close + 1;
    }
    if (bad or at >= w.size()) break;
    char m = w[at];
    if (strv("htreulqQaAcP&").find(m) != strv::npos) {
      j = at + 1;
    } else if (m == 's') {
      s::size_t d = at + 1;
      if (d >= w.size()) break;
      char delim = w[d];
      s::size_t mid = w.find(delim, d + 1);
      if (mid == strv::npos) break;
      s::size_t end = w.find(delim, mid + 1);
      j = end == strv::npos ? w.size() : end + 1;
    } else {
      break;
    }
  }
  return j;
}

// (e)'s value as word text: its substitutions ($name, ${…}, $(…), $((…)),
// $[…], `…`) as written, everything else quoted, so that scanning it
// expands only those (zsh's parsestr tokenizes nothing else) and keeps
// quotes and blanks as text.  A backslash quotes `$`, a backquote or
// itself, as in double quotes.
// An unclosed `${` gives nothing: zsh fails the (e) with "bad
// substitution".
opt<str> reeval_word(strv t, bool ksh_arrays, bool posix_identifiers, bool wide) {
  str w;
  w.reserve(t.size() * 2);
  for (s::size_t i = 0; i < t.size();) {
    char c = t[i];
    // The value's own backslash and newline go, as in double quotes.
    if (c == '\\' and i + 1 < t.size() and t[i + 1] == '\n') {
      i += 2;
      continue;
    }
    if (c == '\\' and i + 1 < t.size() and strv("$`\\").find(t[i + 1]) != strv::npos) {
      w += '\\';
      w += t[i + 1];
      i += 2;
      continue;
    }
    if (c == '$' and i + 1 < t.size()) {
      char n = t[i + 1];
      s::size_t e = strv::npos;
      if (n == '{' or n == '(' or n == '[') {
        s::size_t close = find_close(t, i + 1);
        if (close == strv::npos and n == '{') return s::nullopt;
        if (close != strv::npos) e = close + 1;
      } else {
        // An unbraced reference as the scan reads it, subscripts and
        // modifiers included.
        e = unbraced_ref_end(t, i + 1, ksh_arrays, posix_identifiers, wide);
      }
      if (e != strv::npos) {
        w.append(t, i, e - i);
        i = e;
        continue;
      }
    }
    if (c == '`') {
      s::size_t e = t.find('`', i + 1);
      if (e != strv::npos) {
        w.append(t, i, e + 1 - i);
        i = e + 1;
        continue;
      }
    }
    auto u = static_cast<unsigned char>(c);
    if (c == '\n') w += "'\n'";   // (a backslash before it would join lines)
    else if (c == '$' or c == '`') w += "'", w += c, w += '\'';   // (none quoted it)
    else if (not (s::isalnum(u) or c == '_' or u >= 0x80)) w += '\\', w += c;
    else w += c;
    ++i;
  }
  return w;
}

// zsh's wordcount(): the words of `s` split on `sep`, or without one on
// $IFS (`ifs`); `mul` (the (W) flag) counts the empty words too.
s::int64_t wordcount(strv s, const str* sep, bool mul, strv ifs, bool mb) {
  auto clen = [&](s::size_t k) { return char_len_at(s, k, mb); };
  auto isep = [&](s::size_t k) { return ifs_char(s, k, clen(k), ifs, mb); };
  IfsWhite iwsep{ifs};
  s::size_t k = 0;
  s::int64_t r = 0;
  if (sep) {
    // findsep() with a separator: >0 when text came before it, -1 at the end.
    auto findsep = [&]() -> int {
      if (sep->empty()) {
        if (k < s.size()) { k += clen(k); return 1; }
        return -1;
      }
      for (int i = 0; k < s.size(); ++i) {
        if (s.substr(k).starts_with(*sep)) return i > 0;
        k += clen(k);
      }
      return -1;
    };
    r = 1;
    s::size_t sl = sep->size();
    for (int c; (c = findsep()) >= 0; k += sl)
      if ((c or mul) and (sl or k + sl < s.size())) ++r;
    return r;
  }
  auto skipwsep = [&] { while (k < s.size() and iwsep(s[k])) ++k; };
  s::size_t t = k;
  if (not mul) skipwsep();
  if ((k < s.size() and isep(k)) or (mul and t != k)) ++r;
  for (; k < s.size(); ++r) {
    if (isep(k)) {
      k += clen(k);
      if (not mul) skipwsep();
    }
    while (k < s.size() and not isep(k)) k += clen(k);
    t = k;
    if (not mul) skipwsep();
  }
  if (mul and t != k) ++r;
  return r;
}

// The characters of a scalar.  Under MULTIBYTE a UTF-8 character counts
// as one, so ${#x}, ${x:o:l}, ${x[i]}, (s::) and padding count characters.
struct Chars {
  Chars(strv text, bool mb) : s{text} {
    if (not mb or s::none_of(s.begin(), s.end(),
                             [](char c) { return static_cast<unsigned char>(c) >= 0x80; }))
      return;
    for (s::size_t i = 0; i < s.size();) {
      at.push_back(i);
      s::size_t len = 1;
      utf8_decode(s, i, len);
      i += len;
    }
    at.push_back(s.size());
  }
  s::size_t size() const { return at.empty() ? s.size() : at.size() - 1; }
  s::size_t pos(s::size_t k) const {
    return at.empty() ? s::min(k, s.size()) : at[s::min(k, size())];
  }
  // The character that starts at byte `off`.
  s::size_t index(s::size_t off) const {
    if (at.empty()) return off;
    return static_cast<s::size_t>(s::lower_bound(at.begin(), at.end(), off) - at.begin());
  }
  // `n` characters from character `b`.
  str sub(s::size_t b, s::size_t n) const {
    s::size_t p = pos(b), q = n >= size() ? s.size() : pos(b + n);
    return str(s.substr(p, q - p));
  }

  strv           s;
  vec<s::size_t> at;   // each character's offset, then s.size(); empty when
                       // every character is one byte
};

// The end of a scalar's range (bytes) given from the end of `text`: after
// the character there, or below 0.
s::int64_t scalar_range_end(strv text, s::int64_t end, bool mb) {
  end += static_cast<s::int64_t>(text.size());
  if (end < 0 or end >= static_cast<s::int64_t>(text.size())) return end;
  s::size_t len = 1;
  if (mb) utf8_decode(text, static_cast<s::size_t>(end), len);
  return end + static_cast<s::int64_t>(len);
}

// subscript_search over a scalar whose characters are `cs`, as zsh's
// getarg: a hit's 1-based position, else 0 or, searching forward, the
// count + 1.  (b:N:) starts at N (from the end when negative; KSH_ARRAYS
// changes nothing there): a start past the end going forward is the count
// + 1, one before the start is 0.  `words`: the elements are a scalar's
// words, where a miss is 0.
s::int64_t search_in(const SubscriptSearch& q, const vec<str>* arr, const Chars& cs, strv text,
                     const CompiledPattern& pat, bool words) {
  strv scalar = cs.s;
  s::int64_t n = static_cast<s::int64_t>(arr ? arr->size() : cs.size());
  // (k) and (K) are (r) and (R) on anything but an association.
  auto hit_at = [&](s::int64_t k) {   // k is 1-based
    if (q.none) return false;
    if (arr) {
      const str& e = (*arr)[static_cast<s::size_t>(k - 1)];
      return q.exact ? e == text : pat.matches(e);
    }
    // As zsh's getarg: each tail is a string of its own, so (#s) is
    // where it starts.
    strv rest = scalar.substr(cs.pos(static_cast<s::size_t>(k - 1)));
    if (q.exact) return rest.starts_with(text);
    return q.whole ? pat.matches(rest) : pat.match_prefix(rest, true) != strv::npos;
  };
  bool backward = q.backward();
  // No elements: an array's search gives 1 forward, 0 back; no characters
  // 0 (the words go on below).
  if (n == 0 and not words) return arr and not backward ? 1 : 0;
  s::int64_t beg = q.begin ? (*q.begin > 0 ? *q.begin - 1 : *q.begin) : 0;
  if (beg < 0) beg += n;
  s::int64_t miss = backward or words ? 0 : n + 1;
  if (arr) {
    if (backward and beg < 0) return 0;
    if (not backward and beg >= n) return n + 1;
    if (beg < 0 or beg >= n) return 0;
  }
  if (beg < 0 or beg >= n) return miss;
  // (A scalar's last character is followed by one more place, its end.)
  if (backward and not q.begin) beg = arr or words ? n - 1 : n;
  s::int64_t left = s::max<s::int64_t>(q.nth < 0 ? -q.nth : q.nth, 1);
  for (s::int64_t k = beg + 1; backward ? k >= 1 : k <= n; k += backward ? -1 : 1)
    if (hit_at(k) and --left == 0) return k;
  return miss;
}

// zsh's findword(): the [start, end) of each word of `s`, split on
// `sep` (empty words skipped, an empty `sep` making each character one)
// or on $IFS.
vec<s::pair<s::size_t, s::size_t>> find_words(strv s, const str* sep, strv is, bool mb,
                                               s::size_t limit = strv::npos) {
  vec<s::pair<s::size_t, s::size_t>> out;
  s::size_t k = 0;
  while (k < s.size() and out.size() < limit) {
    if (sep and sep->empty()) {
      s::size_t len = 1;
      if (mb) utf8_decode(s, k, len);
      out.emplace_back(k, k + s::max<s::size_t>(len, 1));
      k += s::max<s::size_t>(len, 1);
      continue;
    }
    if (sep) {
      while (k < s.size() and s.substr(k).starts_with(*sep)) k += sep->size();
      if (k >= s.size()) break;
      s::size_t e = s.find(*sep, k);
      if (e == strv::npos) e = s.size();
      out.emplace_back(k, e);
      k = e;
    } else {
      auto len_at = [&](s::size_t x) { return char_len_at(s, x, mb); };
      while (k < s.size() and ifs_char(s, k, len_at(k), is, mb)) k += len_at(k);
      if (k >= s.size()) break;
      s::size_t e = k;
      while (e < s.size() and not ifs_char(s, e, len_at(e), is, mb)) e += len_at(e);
      out.emplace_back(k, e);
      k = e;
    }
  }
  return out;
}

// The fields a (w) search looks at (zsh's sepsplit, empty ones kept): split
// on `sep`, or on $IFS.  `starts`: where each starts (bytes).
vec<str> word_fields(strv s, const str* sep, strv is, bool mb, vec<s::size_t>* starts = nullptr) {
  vec<str> out;
  if (not sep) {
    for (auto& p : ifs_pieces(s, is, mb)) {
      if (not p.keep) continue;
      if (starts) starts->push_back(p.at);
      out.push_back(s::move(p.text));
    }
  } else if (sep->empty()) {
    // (s::): each character a word (none: one empty).
    for (auto [b, e] : find_words(s, sep, is, mb)) out.emplace_back(s.substr(b, e - b));
    if (s.empty()) out.emplace_back();
  } else {
    for (s::size_t b = 0;;) {
      auto e = s.find(*sep, b);
      if (starts) starts->push_back(b);
      out.emplace_back(s.substr(b, e == strv::npos ? strv::npos : e - b));
      if (e == strv::npos) break;
      b = e + sep->size();
    }
  }
  return out;
}

// Pads (or truncates) `s` to `w` characters: on the left for (l), keeping
// the rightmost characters, on the right for (r), keeping the leftmost.
// `once` goes next to the word, `fill` repeats in the rest of the room.
str pad_word(const str& s, s::size_t w, const ParamFlags::Pad& p, bool left, bool mb) {
  Chars cs{s, mb};
  if (cs.size() >= w)
    return left ? cs.sub(cs.size() - w, w) : cs.sub(0, w);
  s::size_t room = w - cs.size();
  Chars co{p.once, mb};
  str once = co.size() > room
      ? (left ? co.sub(co.size() - room, room) : co.sub(0, room)) : p.once;
  s::size_t n = room - s::min(room, co.size());
  str fill = p.fill.empty() ? str(" ") : p.fill;
  s::size_t fc = Chars{fill, mb}.size();
  str rep;
  for (s::size_t have = 0; have < n; have += fc) rep += fill;
  Chars cr{rep, mb};
  rep = left ? cr.sub(cr.size() - n, n) : cr.sub(0, n);
  return left ? rep + once + s : s + once + rep;
}

// Arith is Heredoc text whose double quotes stay for the evaluator to
// skip, as in `$(( "$x" + 1 ))`; a single quote stays and it rejects it.
// Subscript is a subscript's text as zsh's parse_subscript reads it
// (dquote_parse to a `]`): quotes are characters, a backslash quotes only
// `$ \ ` [ ] ( ) { }` (and `"` in double quotes), and the text's own
// characters stay pattern characters (lit is false) for a search's pattern.
enum class Mode : int { Word, Scalar, Heredoc, Arith, Subscript };

// zsh's special parameters as ${(t)…} shows them in a fresh shell.
struct SpecialType {
  strv name, type;
  bool readonly = false, tied = false, hide = false;
};
constexpr SpecialType SPECIAL_TYPES[] = {
  {"!", "integer", true}, {"#", "integer", true}, {"$", "integer", true},
  {"?", "integer", true}, {"ARGC", "integer", true}, {"HISTCMD", "integer", true},
  {"LINENO", "integer", true}, {"PPID", "integer", true}, {"status", "integer", true},
  {"ZSH_SUBSHELL", "integer", true}, {"TTYIDLE", "integer", true},
  {"*", "array", true}, {"@", "array", true}, {"-", "scalar", true}, {"0", "scalar"},
  {"argv", "array"}, {"pipestatus", "array"}, {"watch", "array"},
  {"SECONDS", "integer"}, {"RANDOM", "integer"}, {"EUID", "integer"},
  {"EGID", "integer"}, {"UID", "integer"}, {"GID", "integer"},
  {"HISTSIZE", "integer"}, {"SAVEHIST", "integer"}, {"OPTIND", "integer"},
  {"COLUMNS", "integer"}, {"LINES", "integer"}, {"SHLVL", "integer"}, {"FUNCNEST", "integer"},
  {"USERNAME", "scalar"}, {"HOME", "scalar"}, {"IFS", "scalar"}, {"TERM", "scalar"},
  {"PROMPT", "scalar"}, {"PS1", "scalar"}, {"PS2", "scalar"}, {"PS3", "scalar"},
  {"PS4", "scalar"}, {"HISTCHARS", "scalar"}, {"histchars", "scalar"},
  {"OPTARG", "scalar"}, {"WORDCHARS", "scalar"}, {"NULLCMD", "scalar"},
  {"READNULLCMD", "scalar"}, {"WATCH", "scalar"}, {"_", "scalar"},
  {"PATH", "scalar", false, true}, {"FPATH", "scalar", false, true},
  {"CDPATH", "scalar", false, true}, {"MANPATH", "scalar", false, true},
  {"MODULE_PATH", "scalar", false, true}, {"PSVAR", "scalar", false, true},
  {"path", "array", false, true}, {"fpath", "array", false, true},
  {"cdpath", "array", false, true}, {"manpath", "array", false, true},
  {"module_path", "array", false, true}, {"psvar", "array", false, true},
  {"ZSH_EVAL_CONTEXT", "scalar", true, true}, {"zsh_eval_context", "array", true, true},
  {"funcstack", "array", true, false, true}, {"dirstack", "array", false, false, true},
};

Result<void> tilde_expand(Field& f, ExecContext& ctx);
Result<opt<Field>> equals_expand(const Field& f, Expander& ex, ExecContext& ctx);
Result<Field> file_expand(const Field& from, bool assign, Expander& ex, ExecContext& ctx,
                          bool typeset = false);
void brace_expand(Field f, bool ccl, bool mb, vec<Field>& out);

// The words of `w` as written: the spans between its unquoted blanks,
// outside quotes, `$(…)`, `${…}` and backquotes (multsub's split of an
// operand).
// `seps`: the characters that separate them; `dq`: the text is inside
// double quotes, where a `'` quotes nothing.
vec<s::pair<s::size_t, s::size_t>> written_words(strv w, strv seps = " \t\n", bool dq = false) {
  vec<s::pair<s::size_t, s::size_t>> out;
  s::size_t start = str::npos;
  int depth = 0;
  char quote = 0;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    bool blank = not quote and depth == 0 and seps.find(c) != strv::npos;
    if (blank) {
      if (start != str::npos) out.emplace_back(start, i);
      start = str::npos;
      continue;
    }
    if (start == str::npos) start = i;
    // (In double quotes a backslash quotes only `$`, `` ` ``, `"`, `\`.)
    bool escapes = i + 1 < w.size()
                   and (not dq or quote or strv("$`\"\\").find(w[i + 1]) != strv::npos);
    if (c == '\\' and quote != '\'' and escapes) {
      ++i;
    } else if (quote) {
      if (c == quote) quote = 0;
    } else if ((c == '\'' and not dq) or c == '"' or c == '`') {
      quote = c;
    } else if (c == '$' and i + 1 < w.size() and (w[i + 1] == '(' or w[i + 1] == '{')) {
      ++depth;
      ++i;
    } else if (depth > 0 and (c == '(' or (c == '{' and OperandBraces == BraceText::TOKEN))) {
      ++depth;
    } else if (depth > 0 and (c == ')' or c == '}')) {
      --depth;
    }
  }
  if (start != str::npos) out.emplace_back(start, w.size());
  return out;
}

// Which modifiers apply_modifiers() ran.
enum : s::uint8_t { MOD_SUBST = 1, MOD_UNQUOTE = 2, MOD_SUBST_CODE = 4, MOD_SUBST_ESC = 8 };

struct Scan {
  Expander& ex;
  Mode      mode;
  // With literal_bar: the unquoted `(` written and not yet closed.  It
  // sits in the padding after `mode`, so that a Scan, one on the stack per
  // nested substitution, does not grow.
  int       parens = 0;
  vec<Field> fields{1};
  // After ${^x}, fields[rc_from..] are the copies of the word, one per
  // element; text that follows goes onto every one of them.
  s::size_t rc_from = NONE;
  // The ${…} being expanded from its `{` to the end of the word, for
  // "error in flags" messages (a view of the word being scanned).
  strv flag_ctx;
  // How many fields there were as the current "…" opened, 0 for none.
  s::size_t dq_fields = 0;
  Field split_src;   // (see keep_split_marks())
  bool  split_src_value = false;   // ... its words_from_value
  s::uint8_t mods_applied = 0;    // apply_modifiers(): MOD_* of those run
  // Unquoted parameter values are pattern text, as in a subscript flag's
  // pattern: ${a[(r)$p]}.
  bool glob_values = false;
  // The operand of ${x#…} or ${x/…}: a `|` written there outside
  // parentheses is text, as zsh's lexer leaves it; one from $~var still
  // separates alternatives.
  bool literal_bar = false;
  // The (*) flag: the patterns of this ${…} are EXTENDED_GLOB's.
  bool eglob = false;
  // The ${…} being expanded is the inside of ${${(P)n}[…]}: its (P) gives
  // the name, with its other flags applied to it, for the outer one to
  // read (zsh's MULTSUB_PARAM_NAME).
  bool param_name = false;
  // The ${…} being expanded is nested in another in double quotes: zsh
  // splits it (${=x}, (s), (f)) as it would unquoted text.
  bool split_unquoted = false;
  // The ${…} the scan is at has text beside it, quotes included: what a :s
  // replacement wrote stays text there (zsh rescans a scalar only where it
  // is all of the text, but an array's words in any case).
  bool part_of_word : 1 = false;
  // (These one-bit fields are packed: one Scan per nested substitution.)
  bool subst_code_seen : 1 = false;   // a value spliced here had subst_code
  bool subst_cut_seen : 1 = false;    // ... or subst_cut
  bool subst_esc_seen : 1 = false;    // ... or subst_esc
  // The scan is of a quoted subject, `${"…"}`, where a (P) gives the outer
  // ${…} a name as it does without the quotes; and it has.
  bool names_asked : 1 = false;
  bool name_given : 1 = false;
  // The ${…} read last, one that failed too, had such a (P): what is around it
  // then has a name, if one of no text.
  bool names_param : 1 = false;
  // Scanning a word as written (not the inside of ${…}): an unquoted
  // `<(…)` / `>(…)`, or `=(…)` at its start, is a process substitution.
  bool top : 1 = false;
  // Inside a nested ${…}, the subject of another in this text (OwnLevel).
  bool in_nested : 1 = false;
  // A $(…), a $((…)) or an array landed last: an operand or a quoted
  // subject of one word is an array (zsh's LF_ARRAY, which each parameter
  // sets or clears: param_put).
  bool list_landed : 1 = false;
  // The (e) re-scan of a top-level word's expansion: with a `[key]=value`
  // pair its (s) keeps its empty words as the word's own (keep_empty).
  bool reeval_top : 1 = false;
  // The text is what an (e) expands, where `''` in a ${…} isn't read past.
  bool reeval_text : 1 = false;
  // The text is the operand of a ${…} in double quotes: there `\}` is an
  // escape too, and a `"` opens a nested double-quoted region instead of
  // ending the quotes, as in zsh.
  bool brace_dq : 1 = false;
  // The text is in a ${…} of arithmetic: the character that ends that
  // (ArithEnd), whose backslash goes in an operand there too.
  char arith_end = 0;
  // The text is an index's (math_subscript), where a backslash before a
  // bracket stays in an operand.
  bool index_text : 1 = false;
  // An operand of a word that stays one word: SH_WORD_SPLIT is off.
  bool no_shwordsplit : 1 = false;
  // A :s's replacement in a subscript, expanded again: its values are text
  // as in double quotes, GLOB_SUBST or not.
  bool no_globsubst : 1 = false;
  // The subscripts of the ${…} being expanded are in double quotes (zsh's
  // SCANPM_DQUOTED): a `\"` in them is a `"`.
  bool sub_dq : 1 = false;
  // An operand of ${=x:-…}: its expansions split even without SH_WORD_SPLIT.
  bool force_split : 1 = false;
  // The `=` operand of a result that will be split: no ${=…} splitting.
  bool no_eq_split : 1 = false;
  // An operand whose words split at their unquoted $IFS characters once
  // it is scanned: what its expansions left unsplit there ((s), (f), a
  // quoted value) is text, GLOB_SUBST or not (zsh's multsub splits the
  // text as written).
  bool seps_written : 1 = false;
  // The text is a pattern, never an `eval`'s: a quoted value's bare tokens
  // (Value::bare_tokens) quote there, as zsh's do.
  bool in_pattern : 1 = false;
  // An operand's words, whose bare tokens (Value::bare_tokens) its value
  // keeps, and whether one of its expansions had them.
  bool keeps_tokens : 1 = false;
  bool nested_operand : 1 = false;   // an operand's, in another
  bool bare_tokens_seen : 1 = false;
  bool live_sep_seen : 1 = false;   // (Value::live_sep)
  // In the double quotes being scanned: an (A) or (u) left one empty
  // element (Value::lone_element), and something else gave text or a word.
  bool dq_lone : 1 = false;
  bool dq_other : 1 = false;
  // A command line's assignment: a cut in double quotes makes another word.
  bool assign_words : 1 = false;
  // The text is nested in a subscript's: there a backslash quotes brackets,
  // parentheses and braces too, at any depth (zsh's dquote_parse).
  bool in_sub : 1 = false;
  // An (e)'s value under GLOB_SUBST or ${~…}: its own characters, which
  // reeval_word quotes, are pattern text (what its substitutions give is
  // GLOB_SUBST's say).
  bool raw_active : 1 = false;
  // The text is an assignment's value: its operands' `~` and `=cmd` come
  // after each `:` too (zsh's PREFORK_ASSIGN).
  bool in_assign : 1 = false;
  // A word of a typeset-like command (or MAGIC_EQUAL_SUBST's) under
  // KSH_TYPESET: past an `=` after its start, quoted or not, the rest is
  // expanded as one word (zsh's stringsubst with asssub, PREFORK_SINGLE).
  bool ksh_assign : 1 = false;

  // The text is one word to zsh's singsub, which takes the first where an
  // operand's end cuts it (`[[ "${=u:-a }" = a ]]`): first_word().
  bool singsub : 1 = false;

  // Reading the subscript failed as an invalid subscript (assigns_after).
  bool invalid_sub : 1 = false;
  // An assignment follows the subscript being read: a failed index's
  // arithmetic is held (Expander::held_index_error) and read as 0, as
  // zsh's getarg goes on under errflag (later ones then are 0
  // unevaluated).
  bool zero_math : 1 = false;

  Scan(Expander& e, Mode m) : ex{e}, mode{m} {}

  ExecContext& ctx() { return ex.ctx(); }
  OptionState& opts() { return ex.ctx().opts; }

  Field& cur() { return fields.back(); }
  // Of text cut by an operand's end, the word zsh's singsub takes.
  void first_word() {
    if (fields.size() > 1) fields.resize(1);
  }
  // Whether no `{…}` expands: it was read as text, or IGNORE_BRACES is on.
  bool ignore_braces() { return OperandBraces != BraceText::TOKEN or opts().get(OPT_IGNOREBRACES); }
  bool glob_subst() { return not no_globsubst and opts().get(OPT_GLOBSUBST); }
  // What is text though FieldSeps::OPERAND_TOKENS has it: ( ) | where SH_GLOB
  // was on as the program was parsed, { } where IGNORE_BRACES was.
  strv operand_text() {
    constexpr strv ALL = "{}()|";
    bool sh = ctx().prog_sh_glob, braces = ignore_braces();
    return ALL.substr(braces ? 0 : 2, (braces ? 2u : 0u) + (sh ? 3u : 0u));
  }
  // Whether a literal `c` of words GLOB_SUBST or ${~…} makes active stays
  // so, as Field::put leaves it in a value: braces and commas, and under
  // SH_GLOB ( ) | and <, but in a search's text (glob_values), which zsh's
  // getarg makes tokens of whatever SH_GLOB says.
  bool text_to_glob(char c) {
    return strv("{},").find(c) != strv::npos
        or (strv("()|<").find(c) != strv::npos and not glob_values and opts().get(OPT_SHGLOB));
  }
  // Whether what is nested in this text is in a subscript's.
  bool nested_in_sub() const noexcept { return in_sub or mode == Mode::Subscript; }
  template <typename T>
  void put(T x, bool lit) {
    auto put_in = [&](Field& f) {
      if constexpr (s::is_same_v<T, char>) f.put(x, lit);
      else f.put(strv(x), lit, not lit and not glob_values and opts().get(OPT_SHGLOB),
                 mode == Mode::Subscript);
    };
    if (rc_from == NONE) { put_in(cur()); return; }
    for (s::size_t k = rc_from; k < fields.size(); ++k) put_in(fields[k]);
  }
  // `w`, a value's word, as it lands, `active` all but text_to_glob()'s:
  // tokenized with the tokens it has (zsh's shtokenize).
  Field landed_word(const Field& w, bool active) {
    if (not w.added.empty()) {
      Field f = landed_word(w.unescaped(), active);
      Field out;
      s::size_t b = 0, n = 0;   // n: those before
      for (s::size_t k : w.added) {
        out.append(f, b, k - n);
        b = k - n++;
        out.added.push_back(out.text.size());
        out.put('\\', true);
      }
      out.append(f, b, f.text.size());
      return out;
    }
    bool sh_glob = not glob_values and opts().get(OPT_SHGLOB);
    Field f;
    if (not active) {
      f = w;
    } else {
      if (w.settled) f.put_tokens(w.text, sh_glob, &w);
      else           f.put(w.text, false);
      for (s::size_t c = 0; c < f.text.size(); ++c)
        if (text_to_glob(f.text[c])) f.lit[c] = w.lit[c];
      // (A :s replacement's code is that still.)
      for (s::size_t c = 0; c < w.text.size(); ++c) {
        if (not code_at(w, c)) continue;
        s::size_t e = code_end(w, c);
        f.lit[c] = false;
        for (; e != NONE and c < e; ++c) f.lit[c + 1] = w.lit[c + 1];
      }
    }
    f.quote_pairs(0, sh_glob, mode == Mode::Subscript);
    return f;
  }
  // The same of w.text[from, to), put in the word.
  void put_word(const Field& w, s::size_t from, s::size_t to, bool active) {
    if (not active and w.added.empty() and rc_from == NONE) {   // (with no copy)
      Field&    f  = cur();
      s::size_t at = f.text.size();
      f.append(w, from, to);
      f.quote_pairs(at, not glob_values and opts().get(OPT_SHGLOB), mode == Mode::Subscript);
      return;
    }
    Field f = landed_word(from == 0 and to == w.text.size() ? w : w.slice(from, to), active);
    if (rc_from == NONE) { cur().append(f, 0, f.text.size()); return; }
    for (s::size_t k = rc_from; k < fields.size(); ++k) fields[k].append(f, 0, f.text.size());
  }
  void mark_quoted() {
    cur().quoted = true;
    if (rc_from != NONE)
      for (s::size_t k = rc_from; k < fields.size(); ++k) fields[k].quoted = true;
  }
  void new_field(bool quoted) {
    rc_from = NONE;
    fields.emplace_back();
    fields.back().quoted = quoted;
  }
  // ${^x}: the word so far is copied once per element, each copy getting
  // that element; with no elements the word is removed.
  // With `words` (an operand's own words, one per part) each copy keeps
  // its word's quoting, so a quoted empty word stays.
  void rc_splice(const vec<str>& parts, bool lit, const vec<Field>* words = nullptr) {
    cur();
    s::size_t from = rc_from == NONE ? fields.size() - 1 : rc_from;
    vec<Field> base(s::make_move_iterator(fields.begin() + static_cast<s::ptrdiff_t>(from)),
                    s::make_move_iterator(fields.end()));
    fields.resize(from);
    rc_from = from;
    if (parts.empty()) {
      fields.emplace_back();
      fields.back().dropped = true;
      return;
    }
    for (auto& b : base)
      for (s::size_t k = 0; k < parts.size(); ++k) {
        fields.push_back(b);
        if (words) {
          const Field& wd = (*words)[k];
          fields.back().append(landed_word(wd, not lit), 0, wd.text.size());
          fields.back().quoted = fields.back().quoted or wd.quoted;
        } else {
          fields.back().put(strv(parts[k]), lit, opts().get(OPT_SHGLOB));
        }
      }
  }
  // First part continues the current word; each further part starts one.
  void splice(const vec<str>& parts, bool lit, bool quoted) {
    for (s::size_t k = 0; k < parts.size(); ++k) {
      if (k) new_field(quoted);
      put(parts[k], lit);
    }
  }

  str ifs() {
    auto p = ctx().params.lookup("IFS");
    if (p and p->get().is_set()) return p->get().scalar();
    return str(DEFAULT_IFS);
  }
  // (Not inlined: scan()'s frame is one per nested substitution.)
  [[gnu::noinline]] bool in_ifs(char c) { return ifs().find(c) != str::npos; }
  // $IFS's first character, which joins words (a multibyte one whole).
  str ifs_first() {
    str s = ifs();
    return s.empty() ? str{} : s.substr(0, char_len_at(s, 0, opts().get(OPT_MULTIBYTE)));
  }

  // Unquoted text split on $IFS: the first piece continues the current
  // word and each further piece starts one.  An empty piece between two
  // non-whitespace separators is a word of its own.
  // `nul_gone`: (e), (V), (Q) or (%) worked on the value, and the empty
  // words a separator makes go as any other (zsh's nulstring is gone).
  void splice_split(strv s, bool lit, bool nul_gone = false) {
    auto pieces = ifs_pieces(s, ifs(), opts().get(OPT_MULTIBYTE));
    for (s::size_t k = 0; k < pieces.size(); ++k) {
      if (k) new_field(false);
      if (pieces[k].keep and pieces[k].text.empty() and not nul_gone) mark_quoted();
      put(strv(pieces[k].text), lit);
    }
  }

  // -------------------------------------------------------------------------
  // The scanner proper.
  // -------------------------------------------------------------------------
  Result<void> scan(strv w, bool dq = false) {
    bool inner = false;   // in a nested "…" of a brace_dq operand
    // Where the current "…" opened, and what the field was then.
    s::size_t dq_open = strv::npos, dq_text = 0;
    bool dq_quoted = false;
    int open = 0, braces = 0;   // the unquoted `(` and `{` written and not yet closed
    // A `(`, `)` or `|` written in a `${…}` is text, a KSH_GLOB group's
    // too, where SH_GLOB was on when zsh's lexer read it (gettokstr): when
    // the command was parsed, not when it runs, but for the pattern of
    // ${x#…}, ${x/…} and ${x:#…}, which paramsubst lexes again
    // (parse_subst_string; see operand_pattern).  Those of a value are
    // tokens or not as SH_GLOB is when it lands (shtokenize).
    const bool sh_text = (keeps_tokens or literal_bar) and ctx().prog_sh_glob;
    for (s::size_t i = 0; i < w.size();) {
      char c = w[i];
      if (ksh_assign and mode == Mode::Word) {
        // (In single quotes or after a backslash too: zsh looks at the
        // characters, not the quoting.)
        s::size_t e = c == '\\' ? i + 2 : c == '\'' and not dq ? w.find('\'', i + 1) : i + 1;
        s::size_t eq = w.substr(0, e).find('=', i);
        if (eq != strv::npos and eq > 0) mode = Mode::Scalar;
      }
      if (mode == Mode::Heredoc or mode == Mode::Arith or mode == Mode::Subscript) {
        // In arithmetic a `"` is a character (zsh's dquote_parse), one the
        // math lexer skips; `\"` keeps its backslash.
        bool sub = mode == Mode::Subscript;
        bool end = mode == Mode::Arith and ArithEnd and i + 1 < w.size()
                   and (w[i + 1] == ArithEnd
                        or (ArithEnd == ']' and strv("[](){}").find(w[i + 1]) != strv::npos));
        if (c == '\\' and i + 1 < w.size()
            and (strv("$`\\\n").find(w[i + 1]) != strv::npos
                 or (dq and w[i + 1] == '"') or end
                 or (sub and strv("[](){}").find(w[i + 1]) != strv::npos))) {
          // (In a subscript a backslash it gives is one for a search's
          // pattern to read again, as zsh's getarg reads the text twice.)
          char e = w[i + 1];
          bool bracket = sub and strv("[](){}").find(e) != strv::npos;
          // (A search's stays before a bracket: (e) looks for it too.)
          if (bracket and glob_values) put('\\', false);
          if (e != '\n') put(e, not sub or (bracket and not glob_values));
          i += 2;
          continue;
        }
        if (c == '$' or c == '`') {
          // (A subscript's values are pattern text where glob_values says.
          // What is nested in arithmetic text is not that arithmetic's.)
          char outer = s::exchange(ArithEnd, 0);
          if (mode == Mode::Arith) arith_end = outer;
          auto r = substitution(w, i, true);
          ArithEnd = outer;
          if (not r) return cut(r);
          // After a failed autoload the rest of the word is dropped (zsh's
          // stringsubst stops at errflag).
          if (ctx().lookup_failing()) return {};
          continue;
        }
        put(c, not sub);
        ++i;
        continue;
      }
      if (not dq) {
        if (c == '\\') {
          if (i + 1 < w.size()) {
            char e = w[i + 1];
            if (raw_active and (e == '$' or e == '`')) cur().escaped_dollar = true;
            cur().null_here();
            if (e != '\n') put(e, not raw_active or (e == '\\' and cur().escaped_dollar));
            i += 2;
          } else {
            put('\\', true);
            ++i;
          }
          continue;
        }
        if (c == '\'') {
          // An unclosed one (from an operand read in double quotes, where
          // zsh's lexer did not take it as a quote) is a plain character.
          auto e = w.find('\'', i + 1);
          if (e == strv::npos) { put(c, true); ++i; continue; }
          mark_quoted();
          cur().qmarks.push_back(cur().text.size());
          cur().null_here();
          put(w.substr(i + 1, e - i - 1), true);
          i = e + 1;
          continue;
        }
        if (c == '"') {
          dq_open = i;
          dq_text = cur().text.size();
          dq_fields = fields.size();
          dq_quoted = cur().quoted;
          dq_lone = dq_other = false;
          mark_quoted();
          cur().qmarks.push_back(cur().text.size());
          cur().null_here();
          dq = true;
          ++i;
          continue;
        }
        if (c == '$' and i + 1 < w.size() and w[i + 1] == '\'') {
          if (auto r = dollar_quote(w, i); not r) return r;
          continue;
        }
      } else {
        if (c == '"' and brace_dq and not inner) {
          dq_open = i;
          dq_text = cur().text.size();
          dq_fields = fields.size();
          dq_quoted = cur().quoted;
          dq_lone = dq_other = false;
          inner = true;
          mark_quoted();
          ++i;
          continue;
        }
        if (c == '"') {
          // Quotes beside nothing but (A) or (u) values of one empty element
          // make no word (zsh's paramsubst takes them off): `"${(A)e}"`.
          if (dq_open != strv::npos and dq_lone and not dq_other and not dq_quoted
              and rc_from == NONE
              and fields.size() == dq_fields and cur().text.size() == dq_text
              and only_braces(w.substr(dq_open + 1, i - dq_open - 1))) {
            cur().quoted = false;
            if (not brace_dq and not cur().qmarks.empty()) cur().qmarks.pop_back();
          }
          dq_open = strv::npos;
          if (brace_dq) inner = false;
          else          dq = false;
          ++i;
          continue;
        }
        if (c == '\\' and i + 1 < w.size()
            and (strv("$`\"\\\n").find(w[i + 1]) != strv::npos
                 or (brace_dq and not inner and w[i + 1] == '}')
                 or (((in_sub and not index_text) or arith_end == ']') and not inner
                     and strv("[](){}").find(w[i + 1]) != strv::npos)
                 or (arith_end == ')' and not inner and w[i + 1] == ')'))) {
          if (w[i + 1] != '\n') put(w[i + 1], true);
          i += 2;
          continue;
        }
      }
      if (c == '$' or c == '`') {
        if (auto r = substitution(w, i, dq); not r) return cut(r);
        if (ctx().lookup_failing()) return {};   // the rest of the word goes
        continue;
      }
      // A numeric glob `<n-m>` is no process substitution's `>` (zsh's
      // lexer reads it whole: `N<->(N)`).
      if (not dq and c == '<') {
        s::size_t j = i + 1;
        while (j < w.size() and s::isdigit(static_cast<unsigned char>(w[j]))) ++j;
        if (j < w.size() and w[j] == '-') {
          ++j;
          while (j < w.size() and s::isdigit(static_cast<unsigned char>(w[j]))) ++j;
          if (j < w.size() and w[j] == '>') {
            for (; i <= j; ++i) put(w[i], false);
            continue;
          }
        }
      }
      if (top and not dq and i + 1 < w.size() and w[i + 1] == '('
          and (c == '<' or c == '>' or (c == '=' and i == 0))
          and ex.process_substitution()) {
        // The command runs to the matching `)`, past quotes and nested
        // substitutions; without one, this is text.
        if (s::size_t j = find_close(w, i + 1); j != strv::npos) {
          if (auto r = process_subst(w, i, j); not r) return r;
          continue;
        }
      }
      if (sh_text and not dq and (c == '(' or c == ')' or c == '|')) {
        put(c, not (seps_written and in_ifs(c)));   // (it may separate, as any character)
        ++i;
        continue;
      }
      if (not dq) {
        open += (c == '(') - (c == ')');
        braces += (c == '{') - (c == '}');
      }
      if (literal_bar and not dq) {
        // (A `)` with none open is no token to zsh's lexer, which counts
        // them in a bracket expression too: `(b|a[)]c)` closes at the first.)
        if (c == '(') ++parens;
        else if (c == ')' and parens > 0) --parens;
        else if ((c == '|' or c == ')') and parens == 0) {
          put(c, true);
          ++i;
          continue;
        }
      }
      // (Of what an operand writes `<`, `>` and `!` are text, `[!a]` too, but
      // a value's `>` and `!`, a numeric glob's, and the `!` of a KSH_GLOB
      // `!(…)` not starting a bracket are tokens to zsh.  Those in $IFS separate
      // the words of an operand to be split, but not in parentheses: multsub.)
      bool negates = c == '!' and not sh_text and opts().get(OPT_KSH_GLOB)
                 and i + 1 < w.size() and w[i + 1] == '('
                 and not (cur().text.ends_with('[') and cur().unlit(cur().text.size() - 1));
      bool text = keeps_tokens and not negates and (c == '<' or c == '>' or c == '!')
              and not (seps_written and open == 0 and in_ifs(c));
      // (Nor does any other character of $IFS there, nor a comma in an operand
      // in another, which is a token to zsh's lexer.  Its `-` are text: multsub.)
      if (seps_written and not dq and not negates
          and ((c == '-' and not in_ifs(c))
               or (open != 0 and in_ifs(c)
                   and strv(FieldSeps::OPERAND_TOKENS).find(c) == strv::npos)
               or (c == ',' and not ignore_braces()
                   and (braces <= 0 ? nested_operand : in_ifs(c) and brace_cut_off()))))
        text = true;
      put(c, dq or text);
      ++i;
    }
    return {};
  }

  // Whether no brace is open in this word: a value split since cut it off
  // from the one the text is in (`${=u:-{$w,3}}`).
  // (A `}` whose brace was cut off closes no later one: `}{$w,3}`.)
  [[gnu::noinline]] bool brace_cut_off() {
    const Field& f = cur();
    int open = 0;
    for (s::size_t k = 0; k < f.text.size(); ++k)
      if (not f.lit[k] and f.text[k] == '{') ++open;
      else if (not f.lit[k] and f.text[k] == '}' and open > 0) --open;
    return open == 0;
  }

  // (scan()'s rarer cases, out of line: scan's frame is one each nested
  // "${…}" costs.)
  // $'…' at w[i]; advances i past it.
  [[gnu::noinline]] Result<void> dollar_quote(strv w, s::size_t& i) {
    mark_quoted();
    cur().qmarks.push_back(cur().text.size());
    s::size_t e = i + 2;
    while (e < w.size() and w[e] != '\'') e += (w[e] == '\\') ? 2u : 1u;
    bool bad = false;
    put(c_escapes(w.substr(i + 2, s::min(e, w.size()) - i - 2),
                  opts().get(OPT_POSIXSTRINGS), &bad), true);
    if (bad) return s::unexpected(subst_error("character not in range"));
    i = e + 1;
    return {};
  }
  // <(…), >(…) or =(…) at w[i], closed at w[j]; advances i past it.
  [[gnu::noinline]] Result<void> process_subst(strv w, s::size_t& i, s::size_t j) {
    if (ex.process_substitution_no_job())
      return s::unexpected(procsubst_here_error(w.substr(i)));   // (to the word's end)
    auto prog = ex.exec().parse_procsubst(w.substr(i + 2, j - i - 2), false);
    if (not prog) return s::unexpected(subst_error("parse error in process substitution"));
    put(strv(ex.exec().procsubst(w[i], *prog)), true);
    i = j + 1;
    return {};
  }

  // `$…` or `` `…` `` at w[i]; advances i past it.
  // A substitution zsh's paramsubst gave up on without an error (its
  // noerrs, as (#) on bad arithmetic): the word ends there, as it is so far.
  Result<void> cut(Result<void> r) {
    if (r.error().kind != ErrorKind::BadSubstitution or not r.error().message.empty()) return r;
    fields.back().quoted = true;
    return {};
  }

  Result<void> substitution(strv w, s::size_t& i, bool dq) {
    if (w[i] == '`') return backquote(w, i, dq);
    s::size_t n = i + 1;
    if (n >= w.size()) { put('$', true); ++i; return {}; }
    char c = w[n];
    if (c == '(') {
      CloseTooDeep = false;
      // $((expr)) — but $( (subshell) ) and $((a) | b) are commands.
      if (n + 1 < w.size() and w[n + 1] == '(') {
        if (s::size_t m = math_close(w, n); m != strv::npos) {
          i = m + 1;
          return arithmetic(w.substr(n + 2, m - n - 3), dq, ')');
        }
      }
      s::size_t e = find_close(w, n);
      // Unclosed, `$(` is text; nested past the stack, an error.
      if (e == strv::npos and CloseTooDeep) return s::unexpected(unclosed_error());
      if (e == strv::npos) { put('$', true); ++i; return {}; }
      i = e + 1;
      return command_output(w.substr(n + 1, e - n - 1), dq);
    }
    if (c == '[') {
      s::size_t e = find_close(w, n);
      if (e == strv::npos) { put('$', true); ++i; return {}; }
      i = e + 1;
      return arithmetic(w.substr(n + 1, e - n - 1), dq, ']');
    }
    if (c == '{') {
      CloseTooDeep = false;
      s::size_t e = find_close(w, n, dq);
      if (e == strv::npos) return s::unexpected(unclosed_error());
      i = e + 1;
      flag_ctx = w.substr(n);
      part_of_word = n != 1 or e + 1 != w.size();
      return param(w.substr(n + 1, e - n - 1), dq);
    }
    return unbraced(w, i, dq);
  }

  // (substitution()'s other cases, out of line: its frame is one each
  // nested ${…} costs.)
  // `…` at w[i].
  [[gnu::noinline]] Result<void> backquote(strv w, s::size_t& i, bool dq) {
    str src;
    s::size_t j = i + 1;
    for (; j < w.size() and w[j] != '`'; ++j) {
      if (w[j] == '\\' and j + 1 < w.size()
          and (w[j + 1] == '`' or w[j + 1] == '\\' or w[j + 1] == '$'
               or (dq and w[j + 1] == '"'))) ++j;
      src += w[j];
    }
    i = j + 1;
    // Its text is parsed here, as zsh's getoutput does: an error in it
    // ends the expansion (`` `echo "a` ``).
    auto prog = ex.exec().parse_string(src, static_cast<int>(ctx().lineno),
                                       WordsUncommented);
    if (not prog) {
      ex.exec().report_parse_error(prog.error());
      return s::unexpected(subst_error("parse error in command substitution"));
    }
    return command_output(src, dq, *prog);
  }

  // $name and the like at w[i], unbraced.
  [[gnu::noinline]] Result<void> unbraced(strv w, s::size_t& i, bool dq) {
    s::size_t n = i + 1;
    // Unbraced: $name, $name[sub], $1, $?, $#name, $+name, $=name, $~name,
    // $^name, with csh-style modifiers.
    s::size_t j = unbraced_ref_end(w, n, opts().get(OPT_KSH_ARRAYS),
                                   opts().get(OPT_POSIXIDENTIFIERS), opts().wide_idents());
    if (j == strv::npos) {
      put('$', true);
      ++i;
      return {};
    }
    if (unfinished_subst(w, j)) return s::unexpected(subst_error("bad substitution"));
    // A name (or $@, $?, …) right before a `[` never closed: zsh's
    // getindex finds no subscript's end.
    if (j < w.size() and w[j] == '[' and not opts().get(OPT_KSH_ARRAYS)) {
      s::size_t k = n;
      while (k < j and strchr("=~^#+", w[k])) ++k;
      if (s::size_t e = param_name_end(w.substr(0, j), k, opts().wide_idents()); e > k) {
        k = e;
      } else if (k < j and is_special_param(w[k])) {
        ++k;
      }
      if (k == j and find_close(w, j) == strv::npos)
        return s::unexpected(subst_error("invalid subscript"));
    }
    s::size_t end = n + untaken_subscript(w.substr(n, j - n));
    str expr{w.substr(n, end - n)};
    part_of_word = n != 1 or j != w.size();
    i = j;
    if (end < j) {   // (The bounds are read, and their errors told.)
      s::size_t at = expr.find_first_not_of("=~^#+");
      s::size_t close = find_close(w, end);
      auto r = subscripted(strv(expr).substr(at == str::npos ? 0 : at),
                           w.substr(end + 1, close - end - 1));
      if (not r and r.error().message != "bad substitution") return s::unexpected(r.error());
    }
    if (auto r = param(expr, dq); not r or end == j) return r;
    put(remove_quotes(w.substr(end, j - end)), true);
    return {};
  }

  // Whether a :s with no second delimiter follows the unbraced reference
  // that ends at w[j], an error to zsh's modify().
  bool unfinished_subst(strv w, s::size_t j) {
    if (j >= w.size() or w[j] != ':' or opts().get(OPT_KSH_ARRAYS)) return false;
    s::size_t k = w.find_first_not_of("gw", j + 1);
    return k != strv::npos and w[k] == 's';
  }

  // Where a subscript with a comma after its second bound starts in the
  // unbraced reference `ref` (`s[1,2,3]`), or its length: zsh's getindex
  // takes none, and the word goes on with it as text.  (After an (i) or (I)
  // first bound it is an error, and an association's key has any comma.)
  s::size_t untaken_subscript(strv ref) {
    auto lb = ref.find('[');
    auto close = lb == strv::npos ? lb : find_close(ref, lb);
    if (close == strv::npos) return ref.size();
    strv sub = ref.substr(lb + 1, close - lb - 1);
    auto comma = subscript_comma_at(sub);
    if (comma == strv::npos or subscript_comma_at(sub.substr(comma + 1)) == strv::npos)
      return ref.size();
    s::size_t e = 0;
    if (auto f = bound_flags(sub, e); f and (f->kind == 'i' or f->kind == 'I')) return ref.size();
    auto name = ref.substr(0, lb);
    auto p = ctx().params.lookup(name.substr(s::min(name.find_first_not_of("=~^#+"), lb)));
    return p and p->get().is_hash() ? ref.size() : lb;
  }

  // `prog`: `src` parsed already (a backquote's).  Otherwise it is parsed
  // here, as zsh's getoutput does: one that doesn't parse ends the
  // expansion (`echo $(if)`), though the lexer read it whole.
  Result<void> command_output(strv src, bool dq, ProgRef prog = nullptr) {
    if (not prog) {
      auto parsed = ex.exec().parse_string(src, static_cast<int>(ctx().lineno),
                                           WordsUncommented);
      if (not parsed) {
        ex.exec().report_parse_error(parsed.error());
        return s::unexpected(subst_error("parse error in command substitution"));
      }
      prog = s::move(*parsed);
    }
    auto file = read_redirected(src, prog);
    if (not file) return s::unexpected(file.error());
    if (*file) return put_output(**file, dq);
    auto out = run_command(src, prog);
    if (not out) return s::unexpected(out.error());
    return put_output(*out, dq);
  }

  // The output of a command substitution, as its context takes it.
  // Marks the fields from the current one on as ones an unquoted array,
  // command substitution or split landed in (Field::array_landed), once
  // the value is put: zsh's multsub takes such an operand as a list of
  // words, none when they are all empty.
  struct Landed {
    Landed(Scan& s, bool on) : sc{s}, from{on ? s.fields.size() - 1 : NONE} {}
    ~Landed() {
      if (from == NONE) return;
      for (s::size_t k = from; k < sc.fields.size(); ++k) sc.fields[k].array_landed = true;
    }

    Scan&     sc;
    s::size_t from;
  };

  Result<void> put_output(str& out, bool dq) {
    if (dq or mode != Mode::Word) {
      if (brace_dq and out.empty()) mark_quoted();   // (as a parameter's)
      // (No output is a Nularg, text before an operand's cut.)
      if (dq and out.empty()) dq_fields = fields.size();
      put(out, true);
      return {};
    }
    Landed landed{*this, true};
    // The `=` operand of a result that is to be split (PREFORK_SINGLE)
    // isn't split here: `${x:=$(cmd)}` assigns the output as it is.
    if (no_eq_split) {
      put(out, not glob_subst());
      return {};
    }
    splice_split(out, not glob_subst());
    list_landed = true;
    return {};
  }

  // `$(<file)`: the file's text, read by the shell itself with no command
  // run (zsh's getoutput and simple_redir_name); nothing when `src` is
  // any other command.  An error opening the file is a warning, with
  // status 1, and the substitution is empty.  (Not inlined: its buffer
  // would be in the frame of each nested substitution.)
  [[gnu::noinline]] Result<opt<str>> read_redirected(strv src, const ProgRef& given) {
    // (What can't be it is run without a parse here: no `<` first.)
    s::size_t at = src.find_first_not_of(" \t\n");
    if (at != strv::npos and src[at] == '0') ++at;
    if (at >= src.size() or src[at] != '<' or at + 1 == src.size()
        or strv("<>(&").find(src[at + 1]) != strv::npos)
      return opt<str>{};
    ProgRef prog = given;
    if (not prog) {
      auto parsed = ex.exec().parse_string(src, static_cast<int>(ctx().lineno),
                                           WordsUncommented);
      if (not parsed) return opt<str>{};   // the subshell reports it
      prog = *parsed;
    }
    // A list, a sublist and a pipeline of one command, `<word` alone:
    // list* WC_END with one list.
    const auto& pc = prog->prog;
    if (pc.size() < 7 or wc_code(pc[0]) != WC_LIST or not (wc_list_flags(pc[0]) & WC_LIST_END)
        or wc_code(pc[1]) != WC_SUBLIST
        or (wc_sublist_flags(pc[1]) & ~WC_SUBLIST_SIMPLE) != WC_SUBLIST_END
        or wc_code(pc[2]) != WC_PIPE or wc_pipe_count(pc[2]) != 1
        or wc_code(pc[3]) != WC_REDIR or wc_redir_type(pc[3]) != REDIR_READ
        or wc_redir_varid(pc[3]) or (wc_redir_has_fd(pc[3]) and wc_redir_fd(pc[3]) != 0)
        or wc_code(pc[4]) != WC_STRING or wc_code(pc[5]) != WC_SIMPLE or wc_data(pc[5]) != 0)
      return opt<str>{};
    auto name = ex.scalar(prog->strs[wc_data(pc[4])]);
    if (not name) return s::unexpected(name.error());
    int fd = ::open(name->c_str(), O_RDONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) {
      zwarn(errno_text(errno) + ": " + *name);
      ctx().last_exit = 1;
      ex.note_subst_status(1);
      return opt<str>{str{}};
    }
    str out;
    char buf[4096];
    int err = 0;
    for (;;) {
      ssize_t r = ::read(fd, buf, sizeof buf);
      if (r < 0 and errno == EINTR) continue;
      if (r < 0) err = errno;
      if (r <= 0) break;
      out.append(buf, static_cast<s::size_t>(r));
    }
    ::close(fd);
    if (err) {
      zwarn("error when reading " + *name + ": " + errno_text(err));
      ctx().last_exit = 1;
    }
    ex.note_subst_status(err ? 1 : 0);
    while (not out.empty() and out.back() == '\n') out.pop_back();
    return opt<str>{s::move(out)};
  }

  // Runs `src` in a subshell and returns its output without trailing
  // newlines; $? becomes its status.
  Result<str> run_command(strv src, const ProgRef& prog = nullptr) {
    int pfd[2];
    if (::pipe(pfd) != 0)
      return s::unexpected(ShellError::from_errno(ErrorKind::ExecError, "pipe"));
    s::fflush(nullptr);
    pid_t pid = ::fork();
    if (pid < 0) {
      ::close(pfd[0]);
      ::close(pfd[1]);
      return s::unexpected(ShellError::from_errno(ErrorKind::ExecError, "fork"));
    }
    if (pid == 0) {
      ex.exec().enter_child(ChildKind::Subshell);
      ::close(pfd[0]);
      if (pfd[1] != 1) {
        ::dup2(pfd[1], 1);
        ::close(pfd[1]);
      }
      // Its lines go on from the line it is on, as zsh's parse_string
      // counts on from lineno.
      ctx().eval_context.emplace_back("cmdsubst");   // $ZSH_EVAL_CONTEXT
      ctx().cmdstack.push_back(static_cast<char>(CS_CMDSUBST));
      int line = static_cast<int>(ctx().lineno);
      ex.exec().exit_child(prog ? ex.exec().exec_parsed(*prog, true)
                                : ex.exec().exec_string(src, false, line, WordsUncommented, true));
    }
    ::close(pfd[1]);
    str out;
    char buf[4096];
    for (;;) {
      ssize_t r = ::read(pfd[0], buf, sizeof buf);
      if (r < 0 and errno == EINTR) continue;
      if (r <= 0) break;
      out.append(buf, static_cast<s::size_t>(r));
    }
    ::close(pfd[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 and errno == EINTR) {}
    int rc = WIFEXITED(status) ? WEXITSTATUS(status)
           : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
    // A signal that came meanwhile (`$(kill -USR1 $$)`) is handled now, in
    // the expansion, as zsh does: a TRAPxxx that fails makes it fail.
    ex.exec().drop_trap_signals();   // it waited for the child
    if (ctx().signals.has_pending()) {
      // A TRAPxxx that fails ends the line, and the substitution expands to
      // nothing; it keeps its own status (zsh's cmdoutval), which an
      // assignment replaces (exec_simple).
      bool was_aborting = ctx().aborting;
      ex.exec().handle_signals();
      if (ctx().aborting and (ctx().trap_status or not was_aborting)) out.clear();
      // (So does a trap that ended in an error in a try list, already told.)
      if (ctx().aborting and not was_aborting and not ctx().trap_status and not ctx().interrupt
          and not ctx().exiting)
        ctx().raise_lookup_error();
    }
    ctx().last_exit = rc;
    ex.note_subst_status(rc);
    while (not out.empty() and out.back() == '\n') out.pop_back();
    return out;
  }

  // `dq`: the text is read as if inside double quotes.
  // `one_word`: of text cut by an operand's end, the first word (singsub).
  Result<str> expand_scalar(strv text, Mode m = Mode::Heredoc, bool dq = false,
                            bool one_word = false) {
    // `$(( $(( … )) ))` and the like recurse through here: nesting that
    // would run the stack out fails instead.
    if (stack_low()) return s::unexpected(subst_error("substitutions nested too deeply"));
    return expand_scalar_at(text, m, dq, one_word);
  }

  Result<str> expand_scalar_at(strv text, Mode m, bool dq, bool one_word) {
    Scan sub{ex, m};
    sub.singsub = one_word;
    sub.brace_dq = dq;
    sub.in_sub = nested_in_sub();
    sub.index_text = index_text;
    if (dq) sub.arith_end = arith_end;   // (a replacement's)
    if (auto r = sub.scan(text, dq); not r) return s::unexpected(r.error());
    if (one_word) sub.first_word();
    str out;
    for (s::size_t k = 0; k < sub.fields.size(); ++k) {
      if (k) out += ' ';
      out += sub.fields[k].text;
    }
    return out;
  }

  // Quotes come off before the arithmetic, as in zsh: (( "5" > x )).
  // Without `expand` the text is already expanded.
  // `out`, when given, gets the format `[#base]` asked for.
  // `end`: the character that ends the text (ArithEnd), 0 for none.
  Result<MathNum> math(strv expr, MathOutput* out = nullptr, bool expand = true,
                       char end = 0) {
    // Text with nothing to expand (`i++`, `i < n`) is evaluated as it is.
    str expanded;
    if (expand and expr.find_first_of("\"\\$`") != strv::npos) {
      struct Arith {
        char saved;
        ~Arith() { ArithEnd = saved; }
      } arith{s::exchange(ArithEnd, end)};
      auto text = expand_scalar(expr, Mode::Arith);
      if (not text) return s::unexpected(text.error());
      // A failed autoload in it: nothing is evaluated (zsh's matheval does
      // nothing under errflag).
      if (ctx().lookup_failing()) return MathNum::of(s::int64_t{0});
      expanded = s::move(*text);
      expr = expanded;
    }
    MathOptions mo = math_options(ctx());
    mo.output = out;
    return math_eval(expr, ctx().params, mo, &ctx().modules.math_funcs());
  }

  Result<s::int64_t> arith(strv expr) {
    auto v = math(expr);
    if (not v) return s::unexpected(v.error());
    return v->as_int();
  }

  // A subscript index: as zsh's getindex, the expanded text is evaluated
  // only up to its first top-level comma (`i=2,3; ${a[$i]}` is ${a[2]}).
  Result<s::int64_t> index(strv expr) {
    if (zero_math and ex.held_index_error()) return 0;
    auto failed = [&](ShellError e) -> Result<s::int64_t> {
      if (not zero_math) return s::unexpected(s::move(e));
      ex.held_index_error() = s::make_unique<ShellError>(s::move(e));
      return 0;
    };
    // (An error expanding it, `${a[$((1+))]=y}`, is held too: zsh's
    // paramsubst goes on to the assignment, which tells it again.)
    if (stack_low()) return s::unexpected(subst_error("substitutions nested too deeply"));
    auto text = expand_scalar_at(expr, Mode::Arith, false, false);
    if (not text) return failed(s::move(text.error()));
    // An index is an expression (zsh's mathevalarg): none is an error.
    if (text->empty()) return failed(subst_error("bad math expression: empty string"));
    if (s::all_of(text->begin(), text->end(), [](char c) { return c == ' ' or c == '\t'; }))
      return failed(subst_error("bad math expression: operand expected at end of string"));
    MathOptions mo = math_options(ctx());
    mo.arg = true;
    auto v = math_eval(*text, ctx().params, mo, &ctx().modules.math_funcs());
    if (not v) return failed(s::move(v.error()));
    return v->as_int();
  }

  Result<void> arithmetic(strv expr, bool dq, char end) {
    // Under NO_EXEC it isn't evaluated (zsh's stringsubst).
    if (not opts().get(OPT_EXEC)) return {};
    MathOutput out;
    auto v = math(expr, &out, true, end);
    if (not v) return s::unexpected(v.error());
    put(format_math(*v, out, opts().get(OPT_CBASES), opts().get(OPT_OCTALZEROES)), true);
    if (not dq and mode == Mode::Word) list_landed = true;
    return {};
  }

  // -------------------------------------------------------------------------
  // Parameters.
  // -------------------------------------------------------------------------
  struct ParamResult {
    Value v;
    bool  keep_separate = false;   // "$@", "${a[@]}", "${(@)a}"
    bool  split         = false;
    // GLOB_SUBST (1) or ${~x} (2): only the flag makes a quoted part of
    // a ${x:-word} operand active (zsh's globsubst 2).
    s::uint8_t glob     = 0;
    bool  rc_expand     = false;   // ${^x}, RC_EXPAND_PARAM
    // Asked for a name (see `param_name`), the value is one: the outer
    // ${…} goes on as if it was written there.
    bool  param_name    = false;
    bool  indirect      = false;   // ${(P)…}'s value
  };
  // After this level's splits, an element holds a $(, ${ or backquote cut
  // apart from its end.
  [[gnu::noinline]] static bool has_cut_span(const Value& v, strv seps = "") {
    if (not v.array) return cuts_a_span(v.scalar, seps, true);
    return s::any_of(v.arr.begin(), v.arr.end(),
                     [&](const str& w) { return cuts_a_span(w, seps, true); });
  }
  static void clear_subst_marks(Value& v) { v.subst_code = v.subst_esc = v.subst_cut = false; }

  // Whether an (e) may expand `v` (zsh's tokens of a :s replacement's code
  // aren't cut apart in it); a skipped one marks `v` for an outer (e), one
  // that runs clears the marks.  Under SH_WORD_SPLIT zsh splits the words
  // at $IFS first: an escaped replacement's substitution an IFS character
  // would cut counts as cut too.
  // `single`: a nested ${…}'s unsplit value in a word that stays one word
  // (an assignment, [[ ]], case, a here-string), where zsh's nested split
  // under SH_WORD_SPLIT still cuts an active replacement's substitution (it
  // then fails), but not an escaped one's.
  [[gnu::noinline]] bool reeval_allowed(Value& v, bool dq, bool single) {
    bool sws = opts().get(OPT_SHWORDSPLIT);
    bool cut = v.subst_cut
            or (v.subst_code
                and (has_cut_span(v)
                     or (v.subst_esc and not dq and sws and has_cut_span(v, ifs()))
                     or (single and not v.subst_esc and sws and has_cut_span(v, ifs()))));
    if (cut) {
      v.subst_cut = true;
      return false;
    }
    clear_subst_marks(v);
    return true;
  }


  // A value joined again in double quotes keeps its cut pieces' mark.
  static void mark_cut_join(Value& v) {
    if (v.subst_code and has_cut_span(v)) v.subst_cut = true;
  }

  // `text` split at `seps` (each character one, or the string `sep`)
  // leaves a piece with an unclosed $(, ${ or backquote.
  static bool cuts_a_span(strv text, strv seps, bool chars) {
    vec<strv> pieces;
    for (s::size_t b = 0;;) {
      s::size_t e = chars ? text.find_first_of(seps, b) : text.find(seps, b);
      pieces.push_back(text.substr(b, e == strv::npos ? strv::npos : e - b));
      if (e == strv::npos) break;
      b = e + (chars ? 1 : s::max<s::size_t>(seps.size(), 1));
    }
    for (strv p : pieces) {
      int depth = 0;
      bool bq = false;
      for (s::size_t k = 0; k < p.size(); ++k) {
        if (p[k] == '\\') { ++k; continue; }
        if (p[k] == '`') bq = not bq;
        else if (p[k] == '$' and k + 1 < p.size() and (p[k + 1] == '(' or p[k + 1] == '{'))
          ++depth, ++k;
        else if (depth and (p[k] == '(' or p[k] == '{')) ++depth;
        else if (depth and (p[k] == ')' or p[k] == '}')) --depth;
      }
      if (depth > 0 or bq) return true;
    }
    return false;
  }

  // A :s result about to be split: its marks, so that the pieces glob as
  // the whole word would (zsh's tokens survive the split).
  [[gnu::noinline]] void keep_split_marks(const Value& v) {
    split_src = {};
    split_src_value = v.words_from_value;
    // (An operand's word too: `${(s: :)${u:-a*}}` globs.)
    if (not v.array and v.words.size() == 1 and v.words_current()) {
      split_src = v.words[0];
    } else if (v.array and v.words_current()) {
      // An operand's words, joined as the split joins them (`${(o)${u:-x
      // a*}}` under SH_WORD_SPLIT).
      str sep = ifs_first();
      for (s::size_t k = 0; k < v.words.size(); ++k) {
        if (k) split_src.put(sep, true);
        split_src.append(v.words[k]);
      }
    }
  }
  // `starts`: where in the text each piece began, or not one for each.
  [[gnu::noinline]] void split_marks_to_words(Value& v, const vec<s::size_t>& starts) {
    if (split_src.text.empty()) return;
    vec<Field> words;
    s::size_t at = 0;
    for (s::size_t k = 0; k < v.arr.size(); ++k) {
      const str& piece = v.arr[k];
      s::size_t p = starts.size() == v.arr.size() ? starts[k] : split_src.text.find(piece, at);
      if (p == str::npos) return;
      words.push_back(split_src.slice(p, p + piece.size()));
      if (piece.empty()) words.back().quoted = false;   // (no quotes made it)
      at = p + piece.size();
    }
    split_src = {};
    v.words = s::move(words);
    v.words_from_value = split_src_value;
  }

  // Whether $IFS splits `text` into more than one piece: any character of
  // it there does.
  [[gnu::noinline]] bool splits_up(strv text) {
    str seps = ifs();
    bool mb = opts().get(OPT_MULTIBYTE);
    auto high = [](char c) { return static_cast<unsigned char>(c) >= 0x80; };
    if (s::none_of(seps.begin(), seps.end(), high)) return text.find_first_of(seps) != strv::npos;
    for (s::size_t k = 0, len = 0; k < text.size(); k += len) {
      len = char_len_at(text, k, mb);
      if (ifs_char(text, k, len, seps, mb)) return true;
    }
    return false;
  }
  // Whether `v` is one element once split (`split`: by $IFS).
  [[gnu::noinline]] bool one_element(const Value& v, bool split) {
    if (v.array) return v.arr.size() == 1;
    return not split or ifs_split(v.scalar, ifs(), opts().get(OPT_MULTIBYTE)).size() <= 1;
  }

  // A scalar assignment's array joined (zsh's ssub); out of line, as the
  // helpers below, since each nested ${…} costs param_value_at()'s frame.
  [[gnu::noinline]] void assignment_join(Value& v, ParamResult& res) {
    if (v.words_current()) {
      ParamFlags fl;
      fl.join_sep = ifs_first();
      join_value(v, fl);   // (its tokens stay)
    } else {
      v.join(ifs_first());
    }
    res.keep_separate = false;
  }
  [[gnu::noinline]] bool ifs_unset_or_empty() {
    auto ip = ctx().params.lookup("IFS");
    return not ip or not ip->get().is_set() or ip->get().scalar().empty();
  }

  // (X)'s messages about what a value leaves open.
  inline static const str PARSE_ERROR = "parse error in parameter value";
  inline static const str NO_BRACE    = "closing brace expected";
  inline static const str UNMATCHED   = "unmatched ";

  // Whether zsh forgets `e`, an error of a nested ${…} or $(…), as a subscript
  // or the offset of `:1` follows (`rest`): parsing that clears its errflag
  // (parse_subscript), so only the message is left, and what follows is of
  // nothing.  Not a `${x:?…}`'s, nor an interrupt.  (`unset`: the
  // outer ${…} then isn't set, as after a (P)'s or a name's own index, which
  // ends the line under NO_UNSET before an offset is read.)  A `:?` right
  // after it (or `?`, with `asks`) finds nothing and ends the shell as ever.
  bool error_cleared(const ShellError& e, strv rest, bool unset = false, bool asks = false) {
    if ((rest.starts_with(":?") or (asks and rest.starts_with('?'))) and can_forget(e)
        and opts().get(OPT_EXEC)) {
      end_shell();
      return false;
    }
    bool parsed = rest.starts_with('[') ? not rest.starts_with("[]")
                : not (unset and not opts().get(OPT_UNSET)) and offset_follows(rest);
    return parsed and tell_forgotten(e);
  }
  // Whether `rest` is the `:1` of `${x:1}`, neither an operator nor a modifier
  // (zsh's check_colon_subscript).
  static bool offset_follows(strv rest) {
    return rest.size() > 1 and rest[0] == ':'
       and not s::isalpha(static_cast<unsigned char>(rest[1]))
       and strv("&:-+=?#|*^/}").find(rest[1]) == strv::npos;
  }
  // `${x:?…}` ends the shell.  One that isn't interactive exits at once, as
  // zsh's does: `always` blocks don't run.  (zsh's zexit: in a function its
  // EXIT trap runs, the shell's doesn't.)
  void end_shell() {
    ctx().hard_error = true;
    ctx().hard_only  = false;
    if (not opts().interactive()) ex.exec().exit_at_once(1);
  }
  // Whether `e` is an error paramsubst goes on after.
  bool can_forget(const ShellError& e) {
    // (zsh globs once the word is done: no glob's failure is forgotten.)
    return not ctx().hard_error and e.kind != ErrorKind::SignalInterrupt
       and e.kind != ErrorKind::Lasting and not stack_low();
  }
  // Tells `e`, an error zsh then forgets; false for one that it doesn't.
  bool tell_forgotten(const ShellError& e) {
    if (not can_forget(e)) return false;
    if (not e.message.empty()) zwarn(e);
    return true;
  }

  // A nested ${…} zsh gave up on without a message (its noerrs, as (#)
  // on bad arithmetic): the outer one goes on with an empty value; only
  // at the top does the word end there (cut()).  So it does after any other
  // error where a subscript follows (error_cleared).  After a (P)'s the outer
  // one is of no name, so not set: NO_UNSET still ends the line.  (A `?` is
  // then read as that name; it asks for the value an outer (P) finds none for.)
  [[gnu::noinline]] void nested_or_empty(Result<ParamResult>& r, strv rest, bool named) {
    if (r) return;
    bool quiet = r.error().kind == ErrorKind::BadSubstitution and r.error().message.empty();
    if (not quiet and not error_cleared(r.error(), rest, named or names_param,
                                        named and not names_param))
      return;
    r = ParamResult{};
    r->v.set = true;
    r->param_name = names_param;
  }

  str option_letters() { return opts().letters(); }

  // KSH_ARRAYS: a hash named without a subscript is one value, whatever
  // its (k) and (v) say: under ksh emulation the one for the key `0`, else
  // the first in the hash's order (zsh's getstrvalue; jfsh's order is by
  // key, zsh's its hash table's).
  void ksh_hash_value(strv name, Value& v) {
    if (not opts().get(OPT_KSH_ARRAYS)) return;
    auto p = ctx().params.lookup(name);
    if (not p or not p->get().is_set() or not p->get().is_hash()) return;
    const auto& h = p->get().hash_ref();
    str value;
    if (opts().emulation() == OptionState::Emulation::KSH) {
      if (auto it = h.find("0"); it != h.end()) value = it->second;
    } else if (auto entries = sorted_entries(h); not entries.empty()) {
      value = entries.front()->second;
    }
    v.make_scalar(s::move(value));
  }

  // Whether `name` is the array of the positional parameters.
  bool is_positional_array(strv name) {
    return name == "@" or name == "*" or (name == "argv" and ctx().zsh_params);
  }

  Value get_param(strv name, const ParamFlags& fl) {
    Value v;
    auto scalar = [&](str s) { v.set = true; v.make_scalar(s::move(s)); };
    auto& c = ctx();
    if (name == "?") { scalar(s::to_string(c.last_exit)); return v; }
    if (name == "$") { scalar(s::to_string(c.shell_pid)); return v; }
    if (name == "!") { scalar(s::to_string(c.last_bg_pid < 0 ? 0 : c.last_bg_pid)); return v; }
    bool zsh_params = c.zsh_params;
    if (name == "#" or (name == "ARGC" and zsh_params)) {
      scalar(s::to_string(c.positional.size()));
      return v;
    }
    if (name == "-") { scalar(option_letters()); return v; }
    // ($0 through its parameter: a local that hides it, typeset -h.)
    if (name == "0") {
      auto p = c.params.lookup(name);
      scalar(p ? p->get().scalar() : c.arg0);
      return v;
    }
    if (is_positional_array(name)) {
      // (`unset argv` leaves $argv unset, and empty, until it is
      // assigned; $@ goes on.)
      auto argv = name == "argv" ? c.params.lookup_raw(name) : s::nullopt;
      if (argv and not argv->get().is_set()) return v;
      v.set = true;
      v.make_array(c.positional);
      return v;
    }
    if (not name.empty() and s::isdigit(static_cast<unsigned char>(name[0]))) {
      s::size_t n = s::strtoul(str(name).c_str(), nullptr, 10);
      // ($00 is $0.)
      if (n == 0) scalar(c.arg0);
      else if (n <= c.positional.size()) scalar(c.positional[n - 1]);
      return v;
    }
    auto p = c.params.lookup(name);
    // A named reference to one of the shell's own ($?, $1, $argv …), not
    // in the table, reads that.
    if (not p) {
      if (auto r = c.params.lookup_ref(name); r and r->get().is_nameref()) {
        auto t = c.params.assign_target(name);
        if (not t.param and not t.name.empty() and t.name != name) return get_param(t.name, fl);
      }
      return v;
    }
    if (not p->get().is_set()) return v;
    const Param& param = p->get();
    v.set = true;
    if (param.is_hash()) {
      vec<str> out;
      for (auto* kv : sorted_entries(param.hash_ref())) {
        if (fl.keys) out.push_back(kv->first);
        if (fl.values or not fl.keys) out.push_back(kv->second);
      }
      v.make_array(s::move(out));
    } else if (param.is_array()) {
      v.make_array(param.array());
    } else {
      // typeset -L/-R/-Z pad the value a substitution gives, then -u
      // and -l map its case (zsh's getstrvalue with VALFLAG_SUBST); the
      // name ${(P)n} reads is the value as it is.
      bool cbases = opts().get(OPT_CBASES);
      str value = param.scalar(cbases, opts().get(OPT_OCTALZEROES));
      if (not fl.as_name) {
        value = padded_value(param, s::move(value), opts().multibyte(), cbases);
        if (param.flags & (PM_UPPER | PM_LOWER))
          value = map_case(value, (param.flags & PM_UPPER) ? 'U' : 'L', opts().multibyte());
      }
      v.make_scalar(s::move(value));
    }
    return v;
  }

  str type_of(strv name) {
    // A positional parameter, set or not, is an element of $argv.
    if (not name.empty() and name[0] >= '1' and name[0] <= '9') return "array-special";
    auto p = ctx().params.lookup(name);
    // (One TYPESET_TO_UNSET left unset has its type.)
    bool set = p and (p->get().is_set() or p->get().is_defaulted());
    const SpecialType* sp = nullptr;
    for (const auto& e : SPECIAL_TYPES) if (e.name == name) { sp = &e; break; }
    // An `sh` or `ksh` doesn't have zsh's own (see ExecContext::zsh_params).
    static constexpr strv ZSH_ONLY[] = {
      "ARGC", "argv", "status", "pipestatus", "HISTCHARS", "PROMPT", "MANPATH", "manpath",
      "path", "fpath", "cdpath", "module_path", "psvar", "zsh_eval_context",
    };
    if (sp and not ctx().zsh_params
        and s::find(s::begin(ZSH_ONLY), s::end(ZSH_ONLY), name) != s::end(ZSH_ONLY))
      sp = nullptr;
    // The positional and status parameters are always set.
    bool always = sp and (name.size() == 1
                          or (ctx().zsh_params and (name == "ARGC" or name == "argv"
                                                    or name == "status" or name == "pipestatus")));
    if (not set and not always) return {};
    // A function's local made plain (with -h, or anew by a change of
    // type: `local -h SECONDS; SECONDS=(1)`) is a parameter like any other.
    if (sp and set and p->get().scope > 0
        and not (p->get().flags & (PM_SPECIAL | PM_ZSH_SPECIAL))) {
      const Param& lp = p->get();
      strv type = lp.is_hash() ? "association" : lp.is_array() ? "array"
                : lp.is_integer() ? "integer" : lp.is_float() ? "float" : "scalar";
      if ((lp.flags & PM_HIDE) or not strv(sp->type).starts_with(type)) sp = nullptr;
    }
    if (not sp) return param_type_text(p->get());
    const Param* param = set ? &p->get() : nullptr;
    str t(sp->type);
    // $SECONDS made `typeset -F` (or -E) counts as a float.
    if (param and param->is_float() and t == "integer") t = "float";
    if (param and param->flags & PM_LOCAL)                  t += "-local";
    if (sp->readonly or (param and param->is_readonly()))   t += "-readonly";
    if (sp->tied and ctx().zsh_params)                      t += "-tied";   // (sh: untied)
    if (param and param->is_exported())                     t += "-export";
    if (sp->hide)                                           t += "-hide-hideval";
    t += "-special";
    return t;
  }

  // An operand's words split at their unquoted characters in `sep`, as
  // zsh's multsub splits them (PREFORK_SHWORDSPLIT): each piece keeps its
  // marks, so `a*` still globs; a quoted empty string is a word.
  // One word is a scalar (zsh's multsub: one node, no array).
  [[gnu::noinline]] void split_operand_words(Value& v) {
    str sep = ifs();
    bool mb = opts().get(OPT_MULTIBYTE);
    auto quoted_at = [](const Field& f, s::size_t q) {
      return s::find(f.qmarks.begin(), f.qmarks.end(), q) != f.qmarks.end();
    };
    auto any_sep = [&](const Field& f) {
      FieldSeps is_sep{f, sep, mb, operand_text()};
      for (s::size_t k = 0; k < f.text.size(); ++k)
        if (is_sep(k)) return true;
      return false;
    };
    // (Its expansions' values were split when it was scanned.)
    if (s::none_of(v.words.begin(), v.words.end(), any_sep)) return;
    vec<Field> words;
    for (const auto& wd : v.words) {
      FieldSeps is_sep{wd, sep, mb, operand_text()};
      auto quoted_in = [&](s::size_t b, s::size_t e) {
        return wd.quoted and s::any_of(wd.qmarks.begin(), wd.qmarks.end(),
                                       [&](s::size_t q) { return q >= b and q <= e; });
      };
      s::size_t n = wd.text.size(), b = 0;
      if (&wd == &v.words.front() and n > 0 and is_sep(0)
          and strv(" \t\n").find(wd.text[0]) != strv::npos and not quoted_at(wd, 0))
        v.ws_start = true;
      if (&wd == &v.words.back() and n > 0 and is_sep(n - 1) and not quoted_at(wd, n))
        v.ws_end = true;
      bool any = false;
      for (s::size_t k = 0; k <= n; ++k) {
        if (k < n and not is_sep(k)) continue;
        if (bool quoted = quoted_in(b, k); k > b or quoted) {
          words.push_back(wd.slice(b, k));
          words.back().quoted = quoted;
          any = true;
        }
        b = k + 1;
      }
      if (not any and wd.quoted) words.push_back(wd.slice(0, 0));
    }
    if (words.empty() and v.ws_start) v.ws_end = false;   // (one cut)
    set_words(v, s::move(words));
  }
  // The quoted empty words of an operand that is an array are zsh's Nularg:
  // they sort last, aren't quoted, and pad as a character.
  static void mark_nul_words(Value& v) {
    if (not v.array or v.words_from_value) return;
    auto nul = [](const Field& w) { return w.quoted and w.text.empty(); };
    if (s::none_of(v.words.begin(), v.words.end(), nul)) return;
    v.nul_elems.clear();
    for (const auto& w : v.words) v.nul_elems.push_back(nul(w));
  }
  // `words`, with their marks, as `v`'s value: one, or none, is a scalar.
  static void set_words(Value& v, vec<Field> words) {
    if (words.empty() or (words.size() == 1 and not v.array_forced)) {
      v.make_scalar(words.empty() ? str{} : words[0].text);
    } else {
      vec<str> arr;
      for (const auto& w : words) arr.push_back(w.text);
      v.make_array(s::move(arr));
    }
    v.words = s::move(words);
  }

  // An empty word an operand's braces made, `{a,,b}`, is one its flags
  // see, but goes in the end (zsh's prefork).
  static void plain_brace_word(Field& w) {
    if (w.brace_word and w.text.empty()) w.quoted = false;
  }

  // Under (P) zsh's multsub gives the operand's words joined.
  [[gnu::noinline]] void join_operand(Value& v) {
    if (not v.array) return;
    ParamFlags fl;
    fl.join_sep = ifs_first();
    v.nul_elems.clear();
    join_value(v, fl);
  }

  // A ${x:-word} operand that is to be split (${=x:-…}, SH_WORD_SPLIT)
  // is split into its words at once, as zsh's multsub does
  // (PREFORK_SHWORDSPLIT; spbreak is 0 then), where flags or a length
  // work on them: `${#u:-x a*}` is 2, `${(q)u:-x\ a*}` one word.  (Else
  // the split waits for the word: put_split_words().)
  [[gnu::noinline]] Result<void> operand_split(Value& v, bool dq, bool& split, bool length,
                                               const ParamFlags& fl) {
    if (dq or not (split or v.array)) return {};
    bool works = length or fl.indirect or fl.quote or fl.quote_pat or fl.dirabbr or fl.join or fl.split
              or fl.split_words or fl.upper or fl.lower or fl.capitalize or fl.unquote
              or fl.reeval or fl.prompt or fl.escapes_g or fl.visible or fl.arith or fl.pad_l.on
              or fl.pad_r.on or fl.sort_asc or fl.sort_desc or fl.sort_nocase or fl.sort_numeric
              or fl.sort_signed or fl.sort_index or fl.unique;
    // (In a word that stays one word nothing splits them later.)
    if (mode != Mode::Word and split) works = true;
    if (not works or not operand_words(v)) return {};
    if (split) {
      split_operand_words(v);
      split = false;
      auto expanded = prefork_words(v.words, true);
      if (not expanded) return s::unexpected(expanded.error());
      if (*expanded) {
        for (auto& w : v.words) plain_brace_word(w);
        set_words(v, s::move(v.words));
      }
    }
    if (not length) mark_nul_words(v);
    return {};
  }

  // Words whose quotes are gone split as their text: joined with $IFS's
  // first character, then at any in it; each piece keeps its marks.
  [[gnu::noinline]] void split_unquoted_words(Value& v) {
    Field joined;
    str sep = ifs_first();
    for (s::size_t k = 0; k < v.words.size(); ++k) {
      if (k) joined.put(sep, true);
      joined.append(v.words[k]);
      if (v.array and v.nul_at(k)) joined.put(NUL_WORD, true);
    }
    bool nuls = not v.nul_elems.empty();
    auto pieces = ifs_pieces(joined.text, ifs(), opts().get(OPT_MULTIBYTE));
    vec<Field> words;
    for (const auto& p : pieces)
      if (p.keep) {
        bool nul = nuls and p.text == strv(&NUL_WORD, 1);
        words.push_back(joined.slice(p.at, p.at + (nul ? 0 : p.text.size())));
        words.back().quoted = nul;
      }
    v.array_forced = v.array_forced or pieces.size() > 1;
    vec<bool> is_nul;
    if (nuls)
      for (const auto& w : words) is_nul.push_back(w.quoted);
    set_words(v, s::move(words));
    if (v.array) v.nul_elems = s::move(is_nul);
  }

  // The value of a nested ${…}: one that ${=x} (or SH_WORD_SPLIT) splits
  // is split here, before the outer level's subscripts and flags.  It is
  // moved out of `r`.
  [[gnu::noinline]] Result<Value> nested_value(ParamResult& r, bool dq) {
    Value v = s::move(r.v);
    // (By a level further in, or a :s's active `|` under SH_GLOB, which the
    // split is to keep.)
    bool unquoted = v.unquoted_words
                 or (v.words_from_value and r.split and opts().get(OPT_SHGLOB));
    v.ws_start = v.ws_end = false;
    if (v.one_piece) v.make_scalar(str(v.arr[0]));
    v.one_piece = false;
    if (dq and v.no_word and not v.array and v.scalar.empty()) {
      // In double quotes an operand of no words is an array of an empty one.
      v.make_array({str{}});
      v.nul_elems = {true};
      return v;
    }
    if (v.no_word and (v.array ? v.arr.empty() and not dq : v.scalar.empty())) {
      // Unquoted, one of none: what the outer ${…} does then, a subscript, a
      // `:+` or a modifier, is what it does to any.
      v.make_array({});
      v.unquoted_words = v.array_forced = false;
      return v;
    }
    if (v.array_forced and not dq and not v.array and v.scalar.empty() and not v.has_nul()) {
      // So is an array of one empty word, which zsh's prefork drops.
      v.make_array({});
      v.unquoted_words = v.array_forced = false;
      return v;
    }
    if (v.words_current()) {
      if (r.split and not dq and v.set) {
        if (unquoted) {
          split_unquoted_words(v);
        } else if (not v.words_from_value) {
          // An operand's words split where they are unquoted, keeping their
          // marks (`${(o)${u:-"x y" a*}}` under SH_WORD_SPLIT).
          split_operand_words(v);
          v.ws_start = v.ws_end = false;
          auto expanded = prefork_words(v.words, true);
          if (not expanded) return s::unexpected(expanded.error());
          if (*expanded) set_words(v, s::move(v.words));
        }
      }
      // Only what is a token is left of their quoting: an empty word among
      // several is zsh's Nularg, kept as a word until something works on
      // it, one alone nothing; and a later split cuts them at any $IFS character.
      if (v.array_forced) v.one_element();
      v.array_forced = false;
      for (auto& w : v.words) plain_brace_word(w);
      if (not unquoted or r.split) mark_nul_words(v);
      for (auto& w : v.words) {
        w.quoted = false;
        w.qmarks.clear();
      }
      v.unquoted_words = true;
      if (unquoted or not v.words_from_value) return v;
    }
    v.unquoted_words = false;
    bool forced = v.array_forced;
    if (forced and (dq or not r.split)) v.one_element();
    v.array_forced = false;
    if (not r.split or dq or not v.set) return v;
    // With $IFS set and empty an array's elements stay apart (zsh's nojoin),
    // but for ${(@)^…}'s, which zsh joins.
    if (v.array and ifs().empty() and not (r.keep_separate and r.rc_expand)) return v;
    str text = v.scalar;
    if (v.array) {
      str sep = ifs_first();
      text.clear();
      for (s::size_t k = 0; k < v.arr.size(); ++k) text += (k ? sep : str{}) + v.arr[k];
    }
    // A split of nothing is one empty scalar (zsh's sepsplit of ""), but
    // for an empty array with $IFS empty (zsh's nojoin).
    if (text.empty() and (not v.array or not v.arr.empty() or not ifs().empty())) {
      v.make_scalar({});
      v.no_word = false;
      return v;
    }
    if (v.has_nul()) {
      marks_of_elements(v, true);
      split_unquoted_words(v);
      v.words.clear();
      v.unquoted_words = v.array_forced = false;
      return v;
    }
    v.make_array(ifs_split(text, ifs(), opts().get(OPT_MULTIBYTE)));
    // The empty pieces a separator that isn't blank leaves are words (zsh's
    // spacesplit gives them as nulstring): `IFS=,; x=a,,b; ${#${=x}}` is 3.
    if (s::any_of(v.arr.begin(), v.arr.end(), [](const str& w) { return w.empty(); }))
      for (const auto& w : v.arr) v.nul_elems.push_back(w.empty());
    // (One piece is a scalar, but for (A); a blank beside it is another.)
    if (v.arr.size() == 1 and not forced
        and ifs_pieces(text, ifs(), opts().get(OPT_MULTIBYTE)).size() == 1)
      v.make_scalar(str(v.arr[0]));
    return v;
  }

  // The `)` that ends the flags opened at t[open]: as zsh's flag parser,
  // the delimited arguments of (j) (s) (l) (r) are skipped whole, so a
  // quote or parenthesis in one is just text: ${(s:):)x}, "${(j:':)a}".
  // (Not inlined: its frame would be in each nested ${…}'s.)
  [[gnu::noinline]] static s::size_t flags_end(strv t, s::size_t open) {
    auto skip_arg = [&](s::size_t k) -> s::size_t {   // k at the opening delimiter
      if (k >= t.size()) return strv::npos;
      if (strv mb = delimiter_at(t, k); mb.size() > 1) {
        auto e = t.find(mb, k + mb.size());
        return e == strv::npos ? e : e + mb.size() - 1;
      }
      char o = t[k];
      char c = o == '(' ? ')' : o == '[' ? ']' : o == '{' ? '}' : o == '<' ? '>' : o;
      auto e = t.find(c, k + 1);
      return e;
    };
    for (s::size_t k = open + 1; k < t.size(); ++k) {
      char c = t[k];
      if (c == ')') return k;
      if (c == 'j' or c == 's' or c == 'Z') {
        k = skip_arg(k + 1);
        if (k == strv::npos) return k;
      } else if (c == 'l' or c == 'r') {
        // A width, then optional fill and once arguments with the same
        // delimiter.
        if (k + 1 >= t.size()) return strv::npos;
        strv o = delimiter_at(t, k + 1);
        k = skip_arg(k + 1);
        for (int more = 0; more < 2 and k != strv::npos and t.substr(k + 1).starts_with(o); ++more)
          k = skip_arg(k + 1);
        if (k == strv::npos) return k;
      }
    }
    return strv::npos;
  }

  // zsh's "error in flags": the position counts from the `$` of the
  // substitution, whose text (and the rest of the word after it) is
  // flag_ctx.
  ShellError flag_error(s::size_t pos) const {
    return subst_error("error in flags near position " + s::to_string(pos) + " in '$"
                       + str(flag_ctx) + "'");
  }

  // `f` is the text inside the flags' parentheses; `base` the position of
  // its first character, for messages.
  Result<ParamFlags> parse_flags(strv f, s::size_t base) {
    ParamFlags fl;
    bool tok_arg = false;   // (~): the arguments after it are patterns
    int  quotemod = 0;
    for (s::size_t i = 0; i < f.size(); ++i) {
      char c = f[i];
      s::size_t at = i;   // where an error is reported
      // zsh's get_strarg: the delimited argument starting at f[i + 1],
      // `(…)` `[…]` `{…}` `<…>` or between two of one character.
      auto delimited = [&]() -> Result<str> {
        at = i + 1;
        auto a = read_delimited(f, i);
        if (not a) return s::unexpected(flag_error(base + at));
        return *a;
      };
      // (l:n::fill::once:): the optional arguments repeat the delimiter.
      auto padding = [&](ParamFlags::Pad& p) -> Result<void> {
        strv open = i + 1 < f.size() ? delimiter_at(f, i + 1) : strv{};
        auto w = delimited();
        if (not w) return s::unexpected(w.error());
        p.on = true;
        p.width = *w;
        for (str* arg : {&p.fill, &p.once}) {
          if (not f.substr(i + 1).starts_with(open)) break;
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          *arg = *a;
        }
        p.tok = tok_arg;
        return {};
      };
      switch (c) {
        // The last case flag wins (zsh's casmod).
        case 'U': fl.upper = true, fl.lower = fl.capitalize = false;
        break; case 'L': fl.lower = true, fl.upper = fl.capitalize = false;
        break; case 'C': fl.capitalize = true, fl.upper = fl.lower = false;
        break; case '@': fl.at = true;
        break; case 'k': fl.keys = true;
        break; case 'v': fl.values = true;
        break; case 'o': fl.sort_asc = true;
        break; case 'O': fl.sort_desc = true;
        break; case 'i': fl.sort_nocase = true;
        break; case 'n': fl.sort_numeric = true;
        break; case '-': fl.sort_signed = true;
        break; case 'a': fl.sort_index = true;
        break; case 'u': fl.unique = true;
        break; case 'P': fl.indirect = true;
        break; case '!': fl.noref = true;
        break; case 't': fl.type = true;
        break; case 'z': fl.split_words = true;
        break; case 'Q': --quotemod;
        break; case 'p': fl.escapes = true;
        break; case 'q':
          // As zsh: no q after (b) or (q-), no q- or q+ after another q.
          if (fl.quote_pat or fl.quote == -1 or fl.quote == 4)
            return s::unexpected(flag_error(base + i));
          if (i + 1 < f.size() and (f[i + 1] == '-' or f[i + 1] == '+')) {
            if (quotemod) return s::unexpected(flag_error(base + i));
            fl.quote = f[++i] == '-' ? -1 : -2;
            quotemod = 1;
          } else {
            // A q after (q+) goes past zsh's quoting types: the text in
            // single quotes as it is.
            fl.quote = fl.quote <= -2 ? -3 : fl.quote + 1;
            ++quotemod;
          }
        break; case '~': tok_arg = not tok_arg;
        break; case '*': fl.eglob = true;
        break; case 'b':
          if (quotemod or fl.quote or fl.quote_pat) return s::unexpected(flag_error(base + i));
          quotemod = 1;
          fl.quote_pat = true;
        break; case 'S': fl.m_substr = true;
        break; case 'B': fl.m_begin = true;
        break; case 'E': fl.m_end = true;
        break; case 'N': fl.m_len = true;
        break; case 'R': fl.m_rest = true;
        break; case 'm':   // widths are counted in bytes
        break; case 'X': fl.report_errors = true;
        break; case 'I': {
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          fl.nth = *a;
        }
        break; case 'g': {
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          if (auto bad = a->find_first_not_of("eoc"); bad != str::npos)
            return s::unexpected(flag_error(base + i - a->size() + bad));
          fl.escapes_g = *a;
        }
        break; case 'M': fl.match_mode = true;
        break; case 'V': fl.visible = true;
        break; case '#': fl.arith = true;
        break; case 'c': fl.count_c = true;
        break; case 'w': fl.count_w = true;
        break; case 'W': fl.count_W = true;
        break; case 'D': fl.dirabbr = true;
        break; case '%': ++fl.prompt;
        break; case 'e': fl.reeval = true;
        break; case 'l':
          if (auto r = padding(fl.pad_l); not r) return s::unexpected(r.error());
        break; case 'r':
          if (auto r = padding(fl.pad_r); not r) return s::unexpected(r.error());
        break; case 'f': fl.split = true; fl.split_sep = "\n";
        break; case '0': fl.split = true; fl.split_sep = str(1, '\0');
        break; case 'A': ++fl.array_assign;
        break; case 'Z': {
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          if (auto bad = a->find_first_not_of("cCn"); bad != str::npos)
            return s::unexpected(flag_error(base + i - a->size() + bad));
          // zsh splits nothing with an empty option list.
          fl.split_words = not a->empty();
          fl.z_opts = *a;
        }
        break; case 'F': fl.join = true; fl.join_sep = "\n";
        break; case 'j': {
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          fl.join = true;
          fl.join_sep = *a;
        }
        break; case 's': {
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          fl.split = true;
          fl.split_sep = *a;
        }
        break; case '_': {
          // Reserved: only an empty argument.
          auto a = delimited();
          if (not a) return s::unexpected(a.error());
          if (not a->empty()) return s::unexpected(flag_error(base + at + 1));
        }
        break; default:
          return s::unexpected(flag_error(base + i));
      }
      // (~j.|.): the separator read after (~) is tokenized (zsh's
      // untok_and_escape with tok_arg): a pattern where the joined value
      // is one, a separator that pattern characters never split on.
      if (tok_arg and c == 'j') fl.tok_join = true;
      if (tok_arg and c == 's') fl.tok_split = true;
    }
    if (fl.escapes) {
      // zsh's untok_and_escape: an argument that is `$name` is the
      // parameter's value, any other has print's escapes.  (Its iident
      // takes no byte past ASCII, wide identifiers or not.)
      bool bad = false;
      auto arg = [&](const str& a) -> str {
        if (a.size() > 1 and a[0] == '$'
            and ident_end(a, 1, false) == a.size()) {
          // (One that isn't set leaves the text.)
          auto p = ctx().params.lookup(strv(a).substr(1));
          if (p and p->get().is_set()) return p->get().scalar();
        }
        return c_escapes(a, false, &bad);
      };
      fl.join_sep  = arg(fl.join_sep);
      fl.split_sep = arg(fl.split_sep);
      for (auto* p : {&fl.pad_l, &fl.pad_r}) {
        p->fill = arg(p->fill);
        p->once = arg(p->once);
      }
      if (bad) return s::unexpected(subst_error("character not in range"));
    }
    // zsh counts (q) and (b) up and (Q) down: what is left says which
    // applies, and (Qq) is neither.
    if (quotemod <= 0) {
      fl.quote = 0;
      fl.quote_pat = false;
    }
    fl.unquote = quotemod < 0;
    return fl;
  }

  // Index of the end of the nested substitution that starts at t[i].
  // `dq`: in double quotes, where a `{` in an inner ${…} doesn't pair
  // ("${${:-%F{1\}}+}", powerlevel10k's prompt).
  static s::size_t nested_end(strv t, s::size_t i, bool dq) {
    if (t[i] == '"') {
      auto e = dquote_end(t, i);
      return e == strv::npos ? t.size() : e + 1;
    }
    // t[i] == '$'
    if (i + 1 < t.size() and (t[i + 1] == '{' or t[i + 1] == '(')) {
      auto e = find_close(t, i + 1, dq and t[i + 1] == '{');
      return e == strv::npos ? t.size() : e + 1;
    }
    s::size_t j = i + 1;
    if (j < t.size() and (is_special_param(t[j]) or s::isdigit(static_cast<unsigned char>(t[j]))))
      return j + 1;
    while (j < t.size() and is_name_char(t[j])) ++j;
    return j;
  }

  // `=(…)` at the start of an operand (or a replacement) is a process
  // substitution, as zsh's stringsubst does on multsub's word: up to the
  // first `)` the lexer made a token, not one quoted or escaped.  Its
  // quotes and backslashes are tokens there, which quote nothing once the
  // text is parsed (`=(echo 'a  b')` gives `a b`): they are dropped.
  // `written` gets the file's name, quoted, in its place.
  Result<void> equals_procsubst(str& written) {
    if (not written.starts_with("=(") or not ex.process_substitution()) return {};
    str cmd;
    s::size_t j = 2;
    for (char quote = 0; j < written.size() and (quote or written[j] != ')'); ++j) {
      char c = written[j];
      bool escape = c == '\\' and quote != '\'' and j + 1 < written.size();
      if (c == quote) quote = 0;
      else if (not quote and (c == '\'' or c == '"')) quote = c;
      else cmd += escape ? written[++j] : c;
    }
    if (j >= written.size()) return s::unexpected(subst_error("unterminated `=(...)'"));
    if (ex.process_substitution_no_job())
      return s::unexpected(procsubst_here_error(strv(written).substr(0, j + 1)));
    auto prog = ex.exec().parse_procsubst(cmd, false);
    if (not prog) return s::unexpected(subst_error("parse error in process substitution"));
    written = quote_single(ex.exec().procsubst('=', *prog), false) + written.substr(j + 1);
    return {};
  }

  // zsh's prefork of an operand's words: braces, then `~` and `=cmd` at the
  // start of each.  Whether there were any to do.
  [[gnu::noinline]] Result<bool> prefork_words(vec<Field>& words, bool braces) {
    // Only a field with an unquoted `{`, or `~` or `=` that can start a
    // word, needs it.
    auto unlit_at = [](const Field& f, char c) {
      for (s::size_t k = 0; k < f.text.size(); ++k)
        if (f.text[k] == c and f.unlit(k)) return true;
      return false;
    };
    auto may_expand = [&](const Field& f) {
      return unlit_at(f, '{') or (f.unlit(0) and (f.text[0] == '~' or f.text[0] == '='))
          or (in_assign and unlit_at(f, ':'));
    };
    if (s::none_of(words.begin(), words.end(), may_expand)) return false;
    vec<Field> expanded;
    braces = braces and not ignore_braces();
    for (auto& f : words) {
      if (f.dropped or not braces) expanded.push_back(s::move(f));
      else brace_expand(s::move(f), opts().get(OPT_BRACECCL), opts().multibyte(), expanded);
    }
    // multsub has no PREFORK_ASSIGN: just the start of each word.
    bool sh_file = opts().get(OPT_SHFILEEXPANSION);
    for (auto& f : expanded) {
      if (f.dropped or sh_file or f.text.empty()) continue;
      auto r = file_expand(f, false, ex, ctx());
      if (not r) return s::unexpected(r.error());
      f = s::move(*r);
    }
    words = s::move(expanded);
    return true;
  }

  // Sets `sub` up for (a piece of) an operand of this scan's.
  void as_operand(Scan& sub, bool dq, bool assign) {
    sub.brace_dq = dq;
    sub.in_sub = nested_in_sub();
    sub.arith_end = arith_end;
    sub.index_text = index_text;
    // There SH_WORD_SPLIT does not split a plain $x; ${=x} still does.
    sub.no_shwordsplit = no_shwordsplit or mode != Mode::Word or assign;
    sub.no_globsubst = no_globsubst;
    sub.in_assign = in_assign;
  }

  // Expands an operand of ${x:-word} etc.  Several words make an array.
  // `split`: the substitution splits its result (${=x:-…}); `assign`:
  // the operand of `=`, whose value is assigned as one string.
  // `no_eq`: no ${=…} splitting inside (the `=` operand of a split result).
  // `words_out`, when given, gets the words with their quoting, as
  // `words` has them in a word.
  Result<Value> operand(strv word, bool dq, bool split = false, bool assign = false,
                        bool no_eq = false, vec<Field>* words_out = nullptr) {
    // zsh expands the operand as words (multsub) even in a word that stays
    // one word: `y=${z:-${(s:,:)x}}` splits, and the words are joined later.
    Scan sub{ex, Mode::Word};
    as_operand(sub, dq, assign);
    if (dq and split) return dq_split_operand(word, assign);
    // ${=x:-$v}: the operand's expansions split as for SH_WORD_SPLIT.
    sub.force_split = force_split or split;
    // Only at the operand's own level: deeper operands split as usual.
    sub.no_eq_split = no_eq;
    // SH_FILE_EXPANSION: its `~` and `=cmd` are expanded as written, as
    // zsh's prefork does for multsub's words: each word, when the operand
    // is to be split (PREFORK_SPLIT), else the whole.
    str written(word);
    bool splits = sub.force_split or (opts().get(OPT_SHWORDSPLIT) and not sub.no_shwordsplit);
    sub.seps_written = splits;
    sub.keeps_tokens = not dq;
    sub.nested_operand = keeps_tokens;
    if (opts().get(OPT_SHFILEEXPANSION) and not dq) {
      vec<s::pair<s::size_t, s::size_t>> spans{{0, written.size()}};
      if (splits) spans = written_words(written);
      str done;
      s::size_t from = 0;
      for (auto [b, e] : spans) {
        done += written.substr(from, b - from);   // the blanks between
        auto r = ex.sh_file_expansion(written.substr(b, e - b), false);
        if (not r) return s::unexpected(r.error());
        done += *r;
        from = e;
      }
      written = done + written.substr(from);
    }
    if (not dq)
      if (auto r = equals_procsubst(written); not r) return s::unexpected(r.error());
    if (auto r = sub.scan(written, dq); not r) return s::unexpected(r.error());
    // Then prefork's braces (not for the `=` operand of a result that is
    // split: PREFORK_SINGLE) and its `~` and `=cmd`, also in a word that
    // stays one word (`y=${x:-~}`).  An operand that is split into words
    // (PREFORK_SPLIT) has them once it is split: in operand_split(), or as
    // the words of the word it is in.
    if (not dq and not splits)
      if (auto r = prefork_words(sub.fields, not (assign and no_eq)); not r)
        return s::unexpected(r.error());
    Value v;
    v.set = true;
    v.subst_code = sub.subst_code_seen;
    v.subst_cut = sub.subst_cut_seen;
    v.subst_esc = sub.subst_esc_seen;
    vec<str> out;
    vec<Field> words;
    out.reserve(sub.fields.size());
    words.reserve(sub.fields.size());
    v.no_word = true;
    for (auto& f : sub.fields) {
      bool none = f.dropped
               or (f.text.empty() and (f.empty_at or (f.array_landed and not f.quoted)));
      if (not none) v.no_word = false;
      if (f.dropped or (f.text.empty() and (not f.quoted or f.empty_at))) {
        // (An empty one an array landed in stays among `words_out`: it
        // splits into nothing, but makes the operand a list.)
        if (words_out and not f.dropped and f.array_landed) words.push_back(s::move(f));
        continue;
      }
      out.push_back(f.text);
      words.push_back(s::move(f));
      plain_brace_word(words.back());
    }
    v.array_forced = sub.list_landed and not words.empty()
                 and not (words.back().text.empty() and words.back().empty_at);
    // (Now, before a join or a cut puts a value's backslash elsewhere.)
    // (After a quoted string its token backslashes are text: remnulargs.)
    if (not dq)
      for (auto& w : words) {
        if (not w.settled) w.settle(0, opts().get(OPT_SHGLOB));
        for (s::size_t k = w.null_at; (k = w.text.find('\\', k)) != str::npos; ++k)
          w.lit[k] = true;
      }
    v.bare_tokens = sub.bare_tokens_seen;
    v.live_sep = sub.live_sep_seen;
    auto nul = [](const Field& f) { return f.quoted and f.text.empty(); };
    if (out.empty() or (out.size() == 1 and not v.array_forced)) {
      v.make_scalar(out.empty() ? "" : out[0]);
      v.nul_scalar = not words.empty() and nul(words.back());
    } else {
      v.make_array(s::move(out));
      if (dq and s::any_of(words.begin(), words.end(), nul))
        for (const auto& w : words) v.nul_elems.push_back(nul(w));
    }
    // Its `~` and `=` as written (none from an expansion or quoted) stay
    // tokens for an assignment's filesub (not those of `=`'s operand, whose
    // value is assigned and read back).
    if (in_assign and not dq and not assign and not opts().get(OPT_SHFILEEXPANSION)) {
      bool any = false;
      str mask;
      for (const auto& f : words.empty() ? sub.fields : words) {
        if (f.dropped or (f.text.empty() and not f.quoted)) continue;
        for (s::size_t k = 0; k < f.text.size(); ++k) {
          if (continuation_byte(f.text[k])) continue;   // a character each
          bool token_char = f.text[k] == '~' or f.text[k] == '=';
          bool active = token_char and not f.lit[k];
          mask += active ? '1' : token_char ? '0' : '.';
          any = any or active;
        }
      }
      v.assign_tokens = any;
      if (any) v.token_mask = s::move(mask);
    }
    if (words_out) {
      *words_out = s::move(words);
    } else if ((not dq and (mode == Mode::Word or mode == Mode::Scalar))
               or any_code(words)) {
      v.words = s::move(words);
      v.words_from_value = false;
      // (Brace expansion leaves a `{` as text, in quotes too: `${` names
      // nothing then.)
      if (dq and not ignore_braces())
        for (auto& w : v.words)
          for (s::size_t k = 0; k < w.text.size(); ++k)
            if (w.text[k] == '{') w.lit[k] = true;
    }
    return v;
  }

  // The words of an operand's `fields` split at their characters in `sep`
  // that aren't quoted; a quoted empty string between them is a word.
  static vec<str> unquoted_split(const vec<Field>& fields, strv sep) {
    vec<str> out;
    for (const auto& f : fields) {
      auto quoted_in = [&](s::size_t b, s::size_t e) {
        return s::any_of(f.qmarks.begin(), f.qmarks.end(),
                         [&](s::size_t q) { return q >= b and q <= e; });
      };
      s::size_t b = 0, n = f.text.size();
      for (s::size_t k = 0; k <= n; ++k) {
        if (k < n and (f.lit[k] or sep.find(f.text[k]) == strv::npos)) continue;
        if (k > b or quoted_in(b, k) or (n == 0 and f.quoted))
          out.emplace_back(f.text.substr(b, k - b));
        b = k + 1;
      }
    }
    return out;
  }

  // ${=x:-…} in double quotes: zsh's multsub splits the operand as
  // written at $IFS (outside quotes and substitutions), and each piece is
  // one word of double-quoted text; blanks at the start, and separators at
  // the end, leave an empty word there (MULTSUB_WS_AT_START/END).  (Nothing
  // quoted splits again, so force_split and no_eq_split have no part in it.)
  Result<Value> dq_split_operand(strv word, bool assign) {
    str seps = ifs();
    auto spans = written_words(word, seps, true);
    vec<str>  out;
    vec<bool> nuls;
    bool list = false;   // (one word is a scalar but for a list's)
    for (auto [b, e] : spans) {
      Scan sub{ex, Mode::Word};
      as_operand(sub, true, assign);
      if (auto r = sub.scan(word.substr(b, e - b), true); not r) return s::unexpected(r.error());
      for (auto& f : sub.fields) {   // (a `"${a[@]}"`'s words are its own)
        if (f.text.empty() and (not f.quoted or f.empty_at)) continue;
        nuls.push_back(f.text.empty());
        out.push_back(s::move(f.text));
      }
      list = sub.list_landed;
    }
    nuls.resize(out.size() + out.empty());
    if (out.empty()) out.emplace_back();
    Value v;
    v.set = true;
    if (out.size() == 1 and not list) {
      v.make_scalar(s::move(out[0]));
      v.nul_scalar = nuls[0];
    } else {
      v.make_array(s::move(out));
      v.nul_elems = s::move(nuls);
    }
    v.ws_start = not word.empty() and strv(" \t\n").find(word[0]) != strv::npos
             and seps.find(word[0]) != str::npos;
    IfsWhite white{seps};
    auto shown = [&](char c) { return not white(c); };
    v.ws_end = spans.empty() ? s::any_of(word.begin(), word.end(), shown)
                             : spans.back().second < word.size();
    return v;
  }

  // The operand of ${x#pat} ${x/pat/…} ${x:#pat}: its pattern characters
  // work in double quotes too, as in zsh, so `dq` is passed as false.
  Result<CompiledPattern> operand_pattern(strv word, bool dq) {
    Scan sub{ex, Mode::Scalar};
    sub.literal_bar = sub.singsub = sub.in_pattern = true;
    bool outer = s::exchange(ctx().prog_sh_glob, opts().get(OPT_SHGLOB));   // (lexed now)
    auto scanned = sub.scan(word, dq);
    ctx().prog_sh_glob = outer;
    if (not scanned) return s::unexpected(scanned.error());
    sub.first_word();
    Field all = s::move(sub.fields[0]);
    for (s::size_t k = 1; k < sub.fields.size(); ++k) {
      all.put(' ', true);
      all.append(sub.fields[k]);
    }
    // A `~` at its start is expanded (zsh's singsub): `${PWD#~/}`; under
    // SH_FILE_EXPANSION one written there, not a value's.
    if (all.unlit(0) and all.text[0] == '~'
        and (word.starts_with('~') or not opts().get(OPT_SHFILEEXPANSION))) {
      auto r = file_expand(all, false, ex, ctx());
      if (not r) return s::unexpected(r.error());
      all = s::move(*r);
    }
    str pat = all.as_pattern();
    auto bad = [&] {   // (as written, a value's backslashes too)
      return s::unexpected(ShellError{ErrorKind::BadPattern, "bad pattern: " + all.text});
    };
    auto cp = CompiledPattern::compile(pat, false, opts().extended_glob() or eglob,
                                       opts().multibyte());
    if (cp.bad()) return bad();
    return cp;
  }

  // `name[key]` where `name` has a get_elem handler and `key` is not @
  // or *: the element's value, with `i` moved past the subscript.  Null
  // when the handlers don't apply.
  opt<Result<Value>> element_view(strv name, strv t, s::size_t& i) {
    if (i >= t.size() or t[i] != '[') return s::nullopt;
    auto failures = ctx().params.lookup_failures;
    auto p = ctx().params.lookup_noget(name);
    // An autoloaded parameter this lookup found undefined, subscripted:
    // the message, and the word goes on empty (zsh's getindex clears
    // errflag).
    if (ctx().params.lookup_failures != failures) (void)ctx().take_lookup_error();
    if (not p or not p->get().handlers or not p->get().handlers->get_elem)
      return s::nullopt;
    s::size_t e = find_close(t, i);
    if (e == strv::npos) return s::nullopt;
    strv sub = t.substr(i + 1, e - i - 1);
    // Subscript flags ((I)pat, (r)pat …) search the whole table.
    if (sub == "@" or sub == "*" or is_subscript_flags(sub)) return s::nullopt;
    auto key = subscript_key(sub);
    if (not key) return Result<Value>(s::unexpected(key.error()));
    auto got = p->get().handlers->get_elem(*key);
    Value v;
    v.make_scalar(got.value_or(""));
    v.set = got.has_value();
    i = e + 1;
    return Result<Value>(s::move(v));
  }

  // Where the name a (P) value gives ends in it: an identifier, digits, or
  // one special parameter's character.
  static s::size_t indirect_name_end(strv ref, bool wide) {
    s::size_t j = param_name_end(ref, 0, wide);
    if (j == 0 and not ref.empty()) {
      if (s::isdigit(static_cast<unsigned char>(ref[0])))
        while (j < ref.size() and s::isdigit(static_cast<unsigned char>(ref[j]))) ++j;
      else if (is_special_param(ref[0]))
        j = 1;
    }
    return j;
  }

  // The parameter that `ref`, the value of a (P) substitution, names; an
  // invalid name is unset.  A subscript in it is evaluated as arithmetic
  // or a key, but one that would expand anything (`a[$(cmd)]`) is not
  // taken, unlike in zsh, so a value never runs a command.
  Result<Value> indirect(strv ref, const ParamFlags& fl, str& name, ParamResult& res) {
    s::size_t j = indirect_name_end(ref, opts().wide_idents());
    name = str(ref.substr(0, j));
    if (zero_math and not assignable(name, fl.array_assign)) zero_math = false;
    Value v;
    if (j == 0) return v;
    for (s::size_t k = j; k < ref.size(); ++k)
      if (ref[k] == '$' or ref[k] == '`') return v;
    if (fl.type and j == ref.size()) {
      v.make_scalar(type_of(name));
      v.set = not v.scalar.empty();
      return v;
    }
    bool subscripted = false;   // element_view read the subscript
    if (auto ev = element_view(name, ref, j)) {
      if (not *ev) return s::unexpected(ev->error());
      v = s::move(**ev);
      subscripted = true;
    } else if (auto el = element_in_place(name, fl.keys and not fl.values, ref, j)) {
      if (not *el) return s::unexpected(el->error());
      v = s::move(**el);
      subscripted = true;
    } else {
      v = get_param(name, fl);
    }
    if (name == "@") res.keep_separate = true;
    if (j == ref.size()) ksh_hash_value(name, v);
    // KSH_ARRAYS: an array named without a subscript is its first element,
    // also with other text after the name (`a*`, `a:`).
    if ((j == ref.size() or ref[j] != '[') and opts().get(OPT_KSH_ARRAYS) and v.array
        and name != "@" and name != "*") {
      // (An empty one's is unset: zsh's VALFLAG_EMPTY.)
      bool none = v.arr.empty();
      str first = none ? str{} : v.arr[0];
      v.make_scalar(s::move(first));
      if (none) v.set = false;
    }
    // One subscript, as zsh's fetchvalue reads; text after it is left
    // alone (`h!x`, `a[2][1]`, or `hä` with no wide identifiers).  One
    // never closed, or empty (`a[]`, which zsh's parse_subscript takes for
    // none), is an invalid subscript, of a parameter that is set.
    if (not subscripted and j < ref.size() and ref[j] == '[') {
      s::size_t e = find_close(ref, j);
      if (e == strv::npos or e == j + 1) {
        if (not v.set) return Value{};
        invalid_sub = true;
        return s::unexpected(subst_error("invalid subscript"));
      }
      bool all = false;
      if (auto r = apply_subscript(v, ref.substr(j + 1, e - j - 1), name, all, fl.keys, fl.values);
          not r)
        return s::unexpected(r.error());
      if (all) res.keep_separate = true;
    }
    return v;
  }

  // An external 1-based (zsh) or 0-based (KSH_ARRAYS) subscript as a
  // 1-based internal index.  Below any first slot comes back as 0 or less
  // so the callers can still clamp uniformly.
  s::int64_t norm_index(s::int64_t i, s::int64_t n) {
    if (opts().get(OPT_KSH_ARRAYS)) {
      if (i < 0) i += n;
      return i + 1;
    }
    if (i == 0 and opts().get(OPT_KSH_ZERO_SUBSCRIPT)) return 1;
    return i < 0 ? n + i + 1 : i;
  }

  // (k) without (v) on an array's index `i` (zsh's getindex, an inverse
  // subscript): the index itself, a negative one counted from the end.
  static s::int64_t key_index(s::int64_t i, s::int64_t n) noexcept {
    return i < 0 ? n + i + 1 : i;
  }

  // The first error of a subscript's numbers (read_bound).
  using BoundError = opt<ShellError>;

  // ${a[i]} or ${h[key]} on an ordinary array or association: the one
  // element, read in place rather than from a copy of the whole value.
  // Null when the subscript is not a single index or key.  `key_only`: (k)
  // without (v).  (Inlined for its use on every `$x`, though indirect() has
  // another.)
  [[gnu::always_inline]]
  opt<Result<Value>> element_in_place(strv name, bool key_only, strv t, s::size_t i,
                                      BoundError* left = nullptr) {
    if (i >= t.size() or t[i] != '[') return s::nullopt;
    auto p = ctx().params.lookup(name);
    if (not p or not p->get().is_set() or not (p->get().is_array() or p->get().is_hash()))
      return s::nullopt;
    bool hash = p->get().is_hash();
    s::size_t e = find_close(t, i);
    if (e == strv::npos) return s::nullopt;
    strv sub = t.substr(i + 1, e - i - 1);
    if (sub.empty() or sub == "@" or sub == "*" or sub[0] == '(' or not parens_pair(sub))
      return s::nullopt;
    if (not hash and subscript_comma_at(sub) != strv::npos) return s::nullopt;
    Value v;
    if (hash) {
      auto key = subscript_key(sub);
      if (not key) return Result<Value>(s::unexpected(key.error()));
      // Expanding the key may have changed the table: look again.
      auto q = ctx().params.lookup(name);
      if (not q or not q->get().is_hash()) return Result<Value>(s::move(v));
      const auto& h = q->get().hash_ref();
      if (auto it = h.find(*key); it != h.end()) {
        v.set = true;
        v.make_scalar(key_only ? *key : it->second);
      }
      return Result<Value>(s::move(v));
    }
    auto idx = index(sub);
    if (not idx) {
      if (not left) return Result<Value>(s::unexpected(idx.error()));
      *left = s::move(idx.error());
      idx = 0;
    }
    auto q = ctx().params.lookup(name);
    if (not q or not q->get().is_array()) return Result<Value>(s::move(v));
    const auto& arr = q->get().array_ref();
    s::int64_t n = static_cast<s::int64_t>(arr.size());
    if (key_only) {
      v.set = true;
      v.make_scalar(s::to_string(key_index(*idx, n)));
      return Result<Value>(s::move(v));
    }
    s::int64_t a = norm_index(*idx, n);
    if (a >= 1 and a <= n) {
      v.set = true;
      v.make_scalar(arr[static_cast<s::size_t>(a - 1)]);
    } else if (*idx == 0 and a == 0 and n == 0 and not opts().get(OPT_KSH_ARRAYS)) {
      below_none(v);
    }
    return Result<Value>(s::move(v));
  }

  // The place before the first element of an array that has none, `[0]` or
  // what a search from the end gives: unset, but an empty element to a length
  // (zsh's getarrvalue: nular).
  static void below_none(Value& v) {
    v.make_array({str{}});
    v.set = false;
  }

  // `keys`: (k), so an association's subscript gives the key; `values`
  // (v) with it, the key and the value.
  vec<s::pair<s::size_t, s::size_t>> find_words(strv s, const str* sep,
                                                 s::size_t limit = strv::npos) {
    return jfsh::find_words(s, sep, ifs(), opts().multibyte(), limit);
  }

  // A subscript's flags, `(…)` without the parentheses, as zsh's getarg
  // reads them.
  struct SubscriptFlags {
    explicit SubscriptFlags(strv flags) {
      bool escapes = false;
      for (s::size_t k = 0; k < flags.size() and valid; ++k) {
        char c = flags[k];
        if (strv("rRiIkK").find(c) != strv::npos) {
          kind = c;
        } else if (c == 'e') {
          exact = true;
        } else if (c == 'w') {
          words = true;
        } else if (c == 'f') {
          words = true;
          sep = "\n";
        } else if (c == 'p') {
          escapes = true;
        } else if (c == 'n' or c == 'b' or c == 's') {
          auto a = read_delimited(flags, k);
          if (not a) valid = false;
          else if (c != 's') (c == 'n' ? nth : begin) = s::move(*a);
          else sep = escapes ? unescape_sep(*a, &bad_sep) : s::move(*a);
        } else {
          valid = false;
        }
      }
    }
    const str* separator() const noexcept { return sep ? &*sep : nullptr; }

    opt<str> sep;             // (s:sep:)'s, or (f)'s newline
    opt<str> nth, begin;      // (n:nth:), (b:begin:), as written
    char     kind    = 0;     // the search: the last of r R i I k K
    bool     exact   = false;
    bool     words   = false;
    bool     valid   = true;   // else the subscript has none (zsh's flagerr)
    bool     bad_sep = false;
  };

  // What a subscript's bounds are read with: an error, after which numbers are
  // 0 unread, as zsh's getarg goes on under errflag, until a text comes that is
  // one zsh parses (parsed_bound): that forgets it, once told.  (Under zero_math
  // an index's is held instead: held_index_error.)
  //
  // The value is that of the numbers read as 0, which counts where zsh forgets
  // the error after it (error_cleared): a caller that may gives `left` for it.
  static Result<void> bounds_read(BoundError& error, BoundError* left) {
    if (not error) return {};
    if (not left) return s::unexpected(s::move(*error));
    *left = s::move(error);
    return {};
  }
  bool bound_failed(const BoundError& error) {
    return error.has_value() or (zero_math and ex.held_index_error());
  }
  void forget_error(BoundError& error, strv expr) {
    if (not bound_failed(error) or not parsed_bound(expr)) return;
    auto& held = ex.held_index_error();
    if (not tell_forgotten(held ? *held : *error)) return;
    held.reset();
    error.reset();
  }

  // (n:…:)'s or (b:…:)'s number: its text as written, a `$` in it $$ (zsh's
  // getarg evaluates it unexpanded).
  s::int64_t flag_number(const str& e, BoundError& error) {
    if (bound_failed(error)) return 0;
    // (None is an error, as zsh's mathevalarg has it.)
    bool blank = e.find_first_not_of(" \t\n") == str::npos;
    auto n = not blank ? math(e, nullptr, false)
           : Result<MathNum>(s::unexpected(subst_error(
                 e.empty() ? "bad math expression: empty string"
                           : "bad math expression: operand expected at end of string")));
    if (n) return n->as_int();
    if (zero_math) ex.held_index_error() = s::make_unique<ShellError>(s::move(n.error()));
    else           error = s::move(n.error());
    return 0;
  }
  // Those of flags that search for nothing, which zsh's getarg reads too.
  void unused_numbers(const SubscriptFlags& f, BoundError& error) {
    if (f.nth) (void)flag_number(*f.nth, error);
    if (f.begin) (void)flag_number(*f.begin, error);
  }
  // An index: index(), 0 for an error.
  s::int64_t bound_index(strv expr, BoundError& error) {
    if (bound_failed(error)) return 0;
    auto n = index(expr);
    if (n) return *n;
    error = s::move(n.error());
    return 0;
  }

  // A bound's text after its flags `f`, null for none.  `scalar`: of a text's
  // characters, whose search finds nothing under an error.
  SubscriptBound read_bound(strv expr, const SubscriptFlags* f, BoundError& error, bool scalar) {
    SubscriptBound b;
    if (f) {
      if (f->bad_sep and not bound_failed(error)) error = subst_error("character not in range");
      b.sep   = f->sep;
      b.words = f->words;
      b.find  = f->kind != 0;
      if (b.find) {
        b.search.kind  = f->kind;
        b.search.exact = f->exact;
      }
      // (Read without a search too.)
      if (f->nth) b.search.nth = flag_number(*f->nth, error);
      if (f->begin) b.search.begin = flag_number(*f->begin, error);
    }
    forget_error(error, expr);
    if (not b.find) {
      b.index = bound_index(expr, error);
      return b;
    }
    if (auto sp = subscript_pattern(expr); sp) b.text = s::move(f->exact ? sp->first : sp->second);
    else if (not bound_failed(error))          error = s::move(sp.error());
    b.search.none = scalar and not b.words and bound_failed(error);
    return b;
  }

  // The flags at the start of a range's second bound, if it has any.
  static opt<SubscriptFlags> bound_flags(strv text, s::size_t& flags_end) {
    if (not text.starts_with('(')) return s::nullopt;
    auto e = find_close(text, 0);
    if (e == strv::npos) return s::nullopt;
    SubscriptFlags f{text.substr(1, e - 1)};
    if (not f.valid) return s::nullopt;
    flags_end = e + 1;
    return f;
  }

  // The elements of `v` as a search sees them: an empty word a quoted list
  // has is one character (zsh's Nularg), and a nested value's tokens are not
  // the characters they stand for, in a copy made in `marked`.
  static const vec<str>& with_nuls(const Value& v, vec<str>& marked) {
    bool tokens = v.words_current();
    if (not v.has_nul() and not tokens) return v.arr;
    marked = tokens ? token_list(v) : v.arr;
    for (s::size_t k = 0; k < marked.size(); ++k)
      if (v.nul_at(k)) marked[k] = NUL_WORD;
    return marked;
  }

  // Each of `v`'s words as token_text() has it.
  static vec<str> token_list(const Value& v) {
    vec<str> out;
    for (const auto& w : v.words)
      out.push_back(token_text(w, not v.words_from_value));
    return out;
  }

  // A subscript with a search or a word's number for a bound of a range, or
  // for a scalar's place (`${s[(w)2]}`, `${s[(i)x]}`), as zsh's getindex:
  // `lo_flags` are the first bound's, `sub` what follows them.
  Result<void> bound_subscript(Value& v, strv sub, const SubscriptFlags* lo_flags, strv name,
                               BoundError* left, BoundError error = {}) {
    s::size_t comma = subscript_comma_at(sub);
    // (An array has no words to count: a flag without a search changes nothing.)
    SubscriptBound lo = read_bound(sub.substr(0, comma), lo_flags, error, not v.array);
    opt<SubscriptBound> hi;
    if (comma != strv::npos) {
      strv text = sub.substr(comma + 1);
      s::size_t e = 0;
      auto flags = bound_flags(text, e);
      text.remove_prefix(e);
      // (After another comma zsh's getindex takes no subscript.)
      s::size_t end = subscript_comma_at(text);
      hi = read_bound(text.substr(0, end), flags ? &*flags : nullptr, error, not v.array);
      if (end != strv::npos and not error) return s::unexpected(subst_error("bad substitution"));
    }
    if (auto r = bounds_read(error, left); not r) return r;
    if (not v.set) return {};
    vec<str> marked;
    bool nul = not v.array and v.has_nul();   // (a Nularg is a character)
    // typeset -u, -l, -L, -R and -Z change what a parameter's value reads
    // as, not what a search goes through (zsh's getarg).
    strv text = v.scalar;
    if (not name.empty() and not v.array)
      if (auto p = ctx().params.lookup(name);
          p and (p->get().flags & (PM_UPPER | PM_LOWER | PM_PADDED)))
        if (auto* held = s::get_if<str>(&p->get().value)) text = *held;
    if (not v.array and v.words_current()) {
      marked = token_list(v);
      text   = marked.front();
    }
    auto range = subscript_range(v.array ? &with_nuls(v, marked) : nullptr,
                                 nul ? strv(&NUL_WORD, 1) : text, lo,
                                 hi ? &*hi : nullptr, opts(),
                                 opts().extended_glob() or eglob,
                                 ifs());
    if (range.index) {
      v.make_scalar(s::to_string(range.start));
      return {};
    }
    // (Of a value, not a parameter's, an empty one is set.)
    if (range.empty) {
      if (v.array) v.make_array({});
      else         v.make_scalar("");
      if (not name.empty()) v.set = false;
      return {};
    }
    auto n = static_cast<s::int64_t>(v.array ? v.arr.size() : v.scalar.size());
    s::int64_t b = range.start, e = range.end;
    if (v.array) {   // (zsh's getarrvalue)
      if (b < 0) b += n;
      if (e < 0) e += n + 1;
      if (e <= b) {
        v.make_array({});
      } else if (b < 0 or b >= n) {
        if (b < 0 or e - b > 1) v.make_array({str{}});
        else                    v.make_array({});
      } else {
        v.take_elements(static_cast<s::size_t>(b), static_cast<s::size_t>(s::min(e, n)), false);
      }
      return {};
    }
    if (nul) {
      if (b < 0) ++b;
      if (e < 0) e += 2;
      if (b >= 1 or e <= b) v.take_text(0, 0);
      return {};
    }
    auto [from, to] = scalar_range_span(v.scalar, range, opts().multibyte());
    v.take_text(from, to);
    return {};
  }

  // `no_flags`: `sub` had its flags taken off, whose numbers left `error`.
  Result<void> apply_subscript(Value& v, strv sub, strv name,
                               bool& all, bool keys = false, bool values = false,
                               BoundError* left = nullptr, bool no_flags = false,
                               BoundError error = {}) {
    // A subscript whose parentheses don't pair, quoted or not, is none
    // zsh's parse_subscript reads (`${a[(]}`, `${a[")"]}`).
    if (not parens_pair(sub)) return s::unexpected(subst_error("invalid subscript"));
    // (Once flags were read a `*` is no longer the whole array: getindex
    // looks for it before them.)
    if ((sub == "@" or sub == "*") and not no_flags) {
      all = sub == "@";
      return {};   // (a scalar stays one: `${#x[@]}` counts characters)
    }
    // A top-level comma makes a range, whose bounds may be searches.
    s::size_t comma = subscript_comma_at(sub);
    if (not no_flags and not sub.empty() and sub[0] == '(') {
      auto e = find_close(sub, 0);
      if (e == strv::npos) return s::unexpected(subst_error("bad subscript"));
      SubscriptFlags f{sub.substr(1, e - 1)};
      if (comma == strv::npos or not f.valid or (f.words and not f.kind))
        return subscript_flags(v, f, sub.substr(e + 1), name, left, keys, values, sub);
    }
    // Associative arrays are indexed by key.
    if (auto p = ctx().params.lookup(name); p and p->get().is_hash()) {
      // A search making a range (`h[(i)c,(i)d]`) is no key: set and empty,
      // as any search of an association (zsh's getindex).
      if (not no_flags and not sub.empty() and sub[0] == '(') {
        auto e = find_close(sub, 0);
        if (e != strv::npos and SubscriptFlags{sub.substr(1, e - 1)}.kind) {
          v.set = true;
          v.make_scalar("");
          return {};
        }
      }
      forget_error(error, sub);
      if (auto r = bounds_read(error, left); not r) return r;
      auto key = subscript_key(sub);
      if (not key) return s::unexpected(key.error());
      auto q = ctx().params.lookup(name);
      static const umap<str, str> NO_HASH;
      const auto& h = q and q->get().is_hash() ? q->get().hash_ref() : NO_HASH;
      auto it = h.find(*key);
      if (it == h.end()) { v.set = false; v.make_scalar(""); }
      else               v.make_scalar(keys ? it->first : it->second);
      return {};
    }
    // One with a bound that is a search (`a[1,(i)--]` ends at the first
    // `--`), or a scalar's that is a word.
    if (comma != strv::npos) {
      s::size_t lo_len = 0, hi_len = 0;
      auto lo_flags = no_flags ? s::nullopt : bound_flags(sub, lo_len);
      auto hi_flags = bound_flags(sub.substr(comma + 1), hi_len);
      // An (i)/(I) search, an index already, can't start a range.
      if (lo_flags and (lo_flags->kind == 'i' or lo_flags->kind == 'I')) {
        invalid_sub = true;
        return s::unexpected(subst_error("invalid subscript"));
      }
      // Nor can (k) of an array, which gives an index too: its second
      // bound is never read.
      if (v.array and keys and not values and not name.empty()) {
        // (The first one's index is the value left.)
        zero_math = false;
        auto r = apply_subscript(v, sub.substr(0, comma), name, all, keys, values, left, no_flags,
                                 s::move(error));
        if (not r or (left and *left)) return r;
        error = subst_error("invalid subscript");
        return bounds_read(error, left);
      }
      auto counts = [&](const opt<SubscriptFlags>& f) {
        return f and (f->kind or (f->words and not v.array));
      };
      if (counts(lo_flags) or counts(hi_flags))
        return bound_subscript(v, sub.substr(lo_len), lo_flags ? &*lo_flags : nullptr, name,
                               left, s::move(error));
    }
    // (Other flags change nothing, but their numbers are read.)
    auto bound = [&](strv text) {
      s::size_t flags_len = 0;
      if (not no_flags or text.data() != sub.data())
        if (auto f = bound_flags(text, flags_len)) unused_numbers(*f, error);
      text.remove_prefix(flags_len);
      forget_error(error, text);
      return bound_index(text, error);
    };
    s::int64_t lo = bound(sub.substr(0, comma));
    opt<s::int64_t> hi;
    if (comma != strv::npos) {
      strv text = sub.substr(comma + 1);
      auto extra = subscript_comma_at(text);
      hi = bound(text.substr(0, extra));
      // (After another comma zsh's getindex takes no subscript, which goes
      // unsaid after an index's error.)
      if (extra != strv::npos and not bound_failed(error))
        return s::unexpected(subst_error("bad substitution"));
    }
    if (auto r = bounds_read(error, left); not r) return r;
    bool ksh  = opts().get(OPT_KSH_ARRAYS);
    // (KSH_ZERO_SUBSCRIPT counts an end of 0 only where the start is 0 too.)
    if (not ksh and lo == 0 and hi and *hi == 0 and opts().get(OPT_KSH_ZERO_SUBSCRIPT))
      hi = 1;
    auto norm = [&](s::int64_t i, s::int64_t n) { return norm_index(i, n); };
    auto norm_end = [&](s::int64_t n) { return *hi == 0 and not ksh ? 0 : norm(*hi, n); };
    // `[0]` or `[0,0]` of a parameter selects nothing, unset (zsh's
    // getindex flags it VALFLAG_EMPTY), unless KSH_ARRAYS or
    // KSH_ZERO_SUBSCRIPT count it; a later subscript's is set.
    if (lo == 0 and (not hi or *hi == 0) and not ksh and not name.empty()
        and not opts().get(OPT_KSH_ZERO_SUBSCRIPT)
        and not (v.array and keys and not values)) {
      if (v.array and v.arr.empty()) {
        below_none(v);
        return {};
      }
      if (v.array and hi) v.make_array({});
      else                v.make_scalar("");
      // ($1's is set, as $1 is: zsh has it for a place of an array.)
      if (name[0] < '1' or name[0] > '9') v.set = false;
      return {};
    }
    if (v.array) {
      s::int64_t n = static_cast<s::int64_t>(v.arr.size());
      // (k) alone on an array parameter: the index (zsh's getindex).
      if (keys and not values and not name.empty()) {
        v.set = true;
        v.make_scalar(s::to_string(key_index(lo, n)));
        return {};
      }
      s::int64_t a = norm(lo, n);
      if (not hi) {
        auto at = static_cast<s::size_t>(a - 1);
        if (a >= 1 and a <= n) {
          v.take_elements(at, at + 1, true);
        } else if (lo == 0 and a == 0 and not ksh and (n == 0 or name.empty())) {
          // (A later subscript's is an array still, of none, and as set as it was.)
          bool set = v.set and name.empty();
          if (n == 0 or not v.set) below_none(v);
          else                     v.make_array({});
          v.set = set;
        } else {
          v.make_scalar("");
          v.set = false;
        }
        return {};
      }
      // A range starting before the array, or past its end and more than
      // one long, is one empty element (zsh's getarrvalue: nular).
      if (ksh or lo != 0 or *hi != 0) {
        s::int64_t start = not ksh and lo == 0 ? 0 : a - 1, end = norm_end(n);
        if (end > start and (start < 0 or (start >= n and end - start - 1 >= 1))) {
          v.make_array({str{}});
          return {};
        }
      }
      s::int64_t b = s::min(norm_end(n), n);
      // A start before the first element selects nothing, unlike on a
      // scalar, where it is clamped.
      if (a < 1 and (lo < 0 or ksh)) b = 0;
      a = s::max<s::int64_t>(a, 1);
      s::int64_t from = s::min(a - 1, n);
      v.take_elements(static_cast<s::size_t>(from), static_cast<s::size_t>(s::max(from, b)), false);
      return {};
    }
    Chars cs{v.scalar, opts().multibyte()};
    s::int64_t n = static_cast<s::int64_t>(cs.size());
    // (A Nularg is a character.)
    if (v.has_nul()) n = 1;
    s::int64_t a = norm(lo, n);
    s::int64_t b = hi ? norm_end(n) : a;
    a = s::max<s::int64_t>(a, 1);
    b = s::min(b, n);
    if (a > b) {
      v.take_text(0, 0);
    } else if (not v.has_nul()) {
      s::size_t from = cs.pos(static_cast<s::size_t>(a - 1));
      v.take_text(from, cs.pos(static_cast<s::size_t>(b)));
    }
    return {};
  }

  // ${a[(flags)expr]}: (r)/(R) the first/last element matching the
  // pattern `expr`, (i)/(I) its index; (e) compares exactly; (n:N:) takes
  // the Nth match, (b:N:) starts the search at N.  On an association (r)
  // and (R) search the values, (i) and (I) the keys, and (k)/(K) use the
  // keys as patterns against `expr`.  (w) and (s:sep:) index the words of
  // a scalar.
  // `keys`: the (k) flag, under which an association's (r) and (R) give
  // the keys of the values they find.
  // A key: the subscript's text expanded, which in double quotes first
  // loses the backslash of each `\"`, nested substitutions' too (zsh's
  // getarg removes the Bnulls parse_subscript made before expanding it).
  Result<str> subscript_key(strv sub) {
    if (not sub_dq or sub.find("\\\"") == strv::npos) {
      if (not quotes_in_braces(sub)) return expand_scalar(sub, Mode::Subscript);
      auto key = requoted_key(sub);
      return key ? expand_scalar(*key, Mode::Subscript) : s::move(key);
    }
    str t;
    for (s::size_t k = 0; k < sub.size(); ++k) {
      if (sub[k] == '\\' and k + 1 < sub.size() and sub[++k] != '"') t += '\\';
      t += sub[k];
    }
    return expand_scalar(t, Mode::Subscript);
  }

  // A search subscript's text, and the pattern it is: parameter values in
  // it are pattern characters unless quoted, unlike in ${x#$p}.  As zsh's
  // getarg tokenizes the text (zshtokenize), a backslash left in it quotes
  // a pattern character after it and is itself one otherwise: `\*` is
  // `*`, `\"` a backslash and `"`.  The text of (e) has the backslashes.
  // `keys`: of an association's (k) and (K), which match the text without
  // one before a bracket.
  Result<s::pair<str, str>> subscript_pattern(strv expr, bool keys = false) {
    Scan sub{ex, Mode::Subscript};
    sub.glob_values = not keys;
    sub.in_pattern = true;
    if (auto r = sub.scan(expr); not r) return s::unexpected(r.error());
    str text, pat_text;
    for (s::size_t k = 0; k < sub.fields.size(); ++k) {
      if (k) { text += ' '; pat_text += ' '; }
      const Field& f = sub.fields[k];
      text += f.text;
      for (s::size_t c = 0; c < f.text.size(); ++c) {
        char ch = f.text[c];
        if (f.lit[c]) {
          if (ch == '\\' or QUOTED_PATTERN_CHARS.find(ch) != strv::npos) pat_text += '\\';
        } else if (ch == '\\') {
          bool quotes = c + 1 < f.text.size() and not f.lit[c + 1]
                        and TOKENIZED_CHARS.find(f.text[c + 1]) != strv::npos;
          pat_text += '\\';
          if (quotes) ch = f.text[++c];
        }
        pat_text += ch;
      }
    }
    return s::pair{s::move(text), s::move(pat_text)};
  }

  // ${a[(flags)expr]}: `whole` is the subscript with its flags.
  Result<void> subscript_flags(Value& v, const SubscriptFlags& f, strv expr, strv name,
                               BoundError* left,
                               bool want_keys = false, bool want_values = false, strv whole = {}) {
    bool all = false;
    // The whole subscript, flags and all, is then an ordinary one.
    if (not f.valid)
      return apply_subscript(v, whole, name, all, want_keys, want_values, left, true);
    if (f.bad_sep) return s::unexpected(subst_error("character not in range"));
    char kind = f.kind;
    bool exact = f.exact;
    // Without a search the flags (but w, s and f on a scalar) change
    // nothing: an ordinary subscript.
    if (not kind) {
      if (f.words and not v.array) return bound_subscript(v, expr, &f, name, left);
      BoundError error;
      unused_numbers(f, error);
      return apply_subscript(v, expr, name, all, want_keys, want_values, left, true,
                             s::move(error));
    }
    // A parameter that isn't set finds nothing, not even an index (zsh's
    // getvalue gives no value to search).
    // (One an empty name gave is an empty text, whose numbers are read.)
    if (not v.set) {
      BoundError unset;
      if (name.empty()) {
        unused_numbers(f, unset);
        forget_error(unset, expr);
      }
      return bounds_read(unset, left);
    }
    auto hash = name.empty() ? s::nullopt : ctx().params.lookup(name);
    bool is_hash = hash and hash->get().is_hash();
    if (not is_hash and not v.array) return bound_subscript(v, expr, &f, name, left);
    BoundError error;
    s::int64_t nth = f.nth ? flag_number(*f.nth, error) : 1;
    opt<s::int64_t> begin;
    if (f.begin) begin = flag_number(*f.begin, error);
    forget_error(error, expr);
    if (auto r = bounds_read(error, left); not r) return r;
    bool keys_match = is_hash and (kind == 'k' or kind == 'K');
    auto sp = subscript_pattern(expr, keys_match);
    if (not sp) return s::unexpected(sp.error());
    auto& [text, pat_text] = *sp;
    bool extended = opts().extended_glob() or eglob;
    SearchPattern search = exact ? SearchPattern{pat_text}
                                 : search_pattern(pat_text, false, opts(), extended);
    auto pat = CompiledPattern::compile(search.text, false, extended, opts().multibyte());
    auto test = [&](const str& s) { return exact ? s == text : pat.matches(s); };

    // Associations.
    if (is_hash) {
      // (Looked up again: a math function above may have unset it, or made
      // it another type.)
      hash = ctx().params.lookup(name);
      if (not hash or not hash->get().is_hash()) {
        v.make_scalar("");
        return {};
      }
      const auto& h = hash->get().hash_ref();
      vec<const str*> keys;
      for (auto& [key, _] : h) keys.push_back(&key);
      s::sort(keys.begin(), keys.end(), [](const str* a, const str* b) { return *a < *b; });
      vec<str> out;
      for (const str* key : keys) {
        const str& val = h.at(*key);
        // (Each key a pattern, (e) or not.)
        bool hit = keys_match
            ? CompiledPattern::compile(*key, false, extended, opts().multibyte()).matches(text)
            : test(kind == 'i' or kind == 'I' ? *key : val);
        if (not hit) continue;
        // (i) and (I) give the key, unless (v) asks for the value too or
        // instead (zsh's getarg).
        if (kind == 'i' or kind == 'I') {
          if (want_keys or not want_values) out.push_back(*key);
          if (want_values) out.push_back(val);
        } else {
          if (want_keys) out.push_back(*key);
          if (want_values or not want_keys) out.push_back(val);
        }
      }
      // A search of an association is set whether it finds anything or
      // not (zsh's fetchvalue leaves the association itself as the
      // value): `${+h[(r)x]}` is 1, `${h[(r)x]-d}` empty.
      v.set = true;
      if (kind == 'R' or kind == 'I' or kind == 'K') {
        v.make_array(s::move(out));
      } else if (want_keys and want_values and out.size() >= 2) {
        // (kv) with (r): the first hit's key and value.
        v.make_array({out[0], out[1]});
      } else {
        v.make_scalar(out.empty() ? str{} : out.front());
      }
      return {};
    }

    // An array's elements.
    bool ksh = opts().get(OPT_KSH_ARRAYS);
    s::int64_t n = static_cast<s::int64_t>(v.arr.size());
    // (k) without (v): (r) and (R) give the index, as (i) and (I) do
    // (zsh's getarg with SCANPM_WANTKEYS).
    if (want_keys and not want_values and (kind == 'r' or kind == 'R'))
      kind = kind == 'r' ? 'i' : 'I';
    SubscriptSearch q{.nth = nth, .begin = begin, .kind = kind, .exact = exact,
                      .none = search.none};
    vec<str> marked;
    s::int64_t found = search_in(q, &with_nuls(v, marked), Chars{{}, false}, text, pat, false);
    if (kind == 'i' or kind == 'I') {
      if (ksh and found >= 1) --found;
      v.set = true;
      v.make_scalar(s::to_string(found));
      return {};
    }
    // 0, which KSH_ZERO_SUBSCRIPT reads as the first element (zsh's
    // getindex).
    if (found == 0 and n > 0 and opts().get(OPT_KSH_ZERO_SUBSCRIPT) and not ksh) found = 1;
    v.set = found >= 1 and found <= n;
    if (v.set) v.take_elements(static_cast<s::size_t>(found - 1), static_cast<s::size_t>(found),
                               true);
    else if (found == 0 and n == 0 and (ksh or not opts().get(OPT_KSH_ZERO_SUBSCRIPT)))
      below_none(v);
    else       v.make_scalar("");
    return {};
  }

  // :h and :t, with an optional count: `n` leading or trailing path
  // components.  Trailing slashes are ignored.
  static str path_head(const str& s, s::size_t n) {
    s::size_t e = s.size();
    while (e > 0 and s[e - 1] == '/') --e;
    if (n == 0) {
      if (e == 0) return s.empty() ? "." : "/";
      auto sl = s.rfind('/', e - 1);
      if (sl == str::npos) return ".";
      while (sl > 0 and s[sl - 1] == '/') --sl;
      return sl == 0 ? "/" : s.substr(0, sl);
    }
    if (e == 0) return s.empty() ? s : "/";
    s::size_t i = 0, count = 0;
    if (s[0] == '/') { i = 1; count = 1; }
    while (count < n and i < s.size()) {
      while (i < s.size() and s[i] == '/') ++i;
      if (i == s.size()) break;
      while (i < s.size() and s[i] != '/') ++i;
      ++count;
    }
    if (count < n or s.find_first_not_of('/', i) == str::npos) return s;
    return s.substr(0, i);
  }
  static str path_tail(const str& s, s::size_t n) {
    s::size_t e = s.size();
    while (e > 0 and s[e - 1] == '/') --e;
    if (e == 0) return {};
    s::size_t b = e;
    for (s::size_t k = 0; k < s::max<s::size_t>(n, 1); ++k) {
      if (k) {
        while (b > 0 and s[b - 1] == '/') --b;
        if (b == 0) return s.substr(0, e);
      }
      auto sl = s.rfind('/', b - 1);
      if (sl == str::npos) return s.substr(0, e);
      b = sl + 1;
    }
    return s.substr(b, e - b);
  }

  str modify(str s, char m, s::size_t count, bool mb) {
    switch (m) {
      case 'h': return path_head(s, count);
      case 't': return path_tail(s, count);
      case 'r': {
        auto dot = s.rfind('.');
        auto slash = s.rfind('/');
        if (dot == str::npos or (slash != str::npos and dot < slash)) return s;
        return s.substr(0, dot);
      }
      case 'e': {
        auto dot = s.rfind('.');
        auto slash = s.rfind('/');
        if (dot == str::npos or (slash != str::npos and dot < slash)) return {};
        return s.substr(dot + 1);
      }
      case 'u': return map_case(s, 'U', mb);
      case 'l': return map_case(s, 'L', mb);
      case 'q': return quote_backslash(s, mb, special_bang(), EqTilde{opts()});
      case 'Q': {
        // (Only a `${` left open doesn't keep it from being read.)
        char q = unclosed_quote(s);
        return q != 0 and q != '{' ? s : unquote_text(s);
      }
      case 'a': case 'A': case 'P': {
        if (s.empty() or s[0] != '/') {
          char buf[PATH_MAX];
          if (::getcwd(buf, sizeof buf)) s = str(buf) + "/" + s;
        }
        if (m == 'A' or m == 'P') {
          char buf[PATH_MAX];
          if (::realpath(s.c_str(), buf)) return buf;
        }
        // Lexically remove `.` and `..` components.
        vec<str> parts;
        s::size_t k = 0;
        while (k <= s.size()) {
          auto e = s.find('/', k);
          if (e == str::npos) e = s.size();
          str part = s.substr(k, e - k);
          if (part == "..") { if (not parts.empty()) parts.pop_back(); }
          else if (not part.empty() and part != ".") parts.push_back(part);
          k = e + 1;
        }
        str out;
        for (auto& p : parts) out += "/" + p;
        return out.empty() ? "/" : out;
      }
      default: return s;
    }
  }

  // One side of :s with its quoting resolved (zsh's hsubl and hsubr): quotes
  // go (in `dq` a `'` is none), what a backslash escapes is text, and
  // `active` is what is a token to zsh's lexer, or any other unquoted
  // character.  On the right a backslash before `&` or `\` is kept, for
  // convamps.
  struct SubstText {
    str       text;
    vec<bool> active;
    void push(char c, bool a) { text += c; active.push_back(a); }
  };
  static SubstText subst_side(strv raw, bool right, bool dq) {
    SubstText out;
    side_text(raw, right, dq, false, out);
    return out;
  }
  // Part of it.  `math`: arithmetic's text, where a `"` is a character.
  static void side_text(strv raw, bool right, bool dq, bool math, SubstText& out) {
    char q = dq ? '"' : 0;
    // A backslash escapes what follows, quoted or not, in a `$(…)` too (zsh's
    // modify() makes any one a Bnull).
    auto escaped = [&](strv t, s::size_t& k) {
      if (t[k] != '\\' or k + 1 >= t.size()) return false;
      char n = t[++k];
      if (right and (n == '&' or n == '\\')) out.push('\\', false);
      out.push(n, false);
      return true;
    };
    for (s::size_t k = 0; k < raw.size(); ++k) {
      if (escaped(raw, k)) continue;
      char c = raw[k];
      if (q == '\'') {
        if (c == '\'') q = 0;
        else out.push(c, false);
        continue;
      }
      // The `$` and brackets, or the backquotes, of a substitution are
      // tokens.  A command's text has none, its quotes kept; arithmetic's
      // and that of a ${…} in double quotes have those of the ones in it.
      char n = c == '$' and k + 1 < raw.size() ? raw[k + 1] : '\0';
      s::size_t e = strv::npos, b = k + 2;
      if (n == '(' or n == '[' or (n == '{' and q == '"')) {
        e = find_close(raw, k + 1, n == '{');
      } else if (c == '`') {
        b = k + 1;
        for (s::size_t j = b; j < raw.size(); ++j) {
          if (raw[j] == '\\') { ++j; continue; }
          if (raw[j] == '`') { e = j; break; }
        }
      }
      if (e != strv::npos) {
        strv body = raw.substr(b, e - b);
        for (; k < b; ++k) out.push(raw[k], true);
        if (n == '{') side_text(body, right, true, false, out);
        else if (n == '[' or (n == '(' and math_close(raw, b - 1) == e))
          side_text(body, right, true, true, out);
        else
          for (s::size_t j = 0; j < body.size(); ++j)
            if (not escaped(body, j)) out.push(body[j], false);
        out.push(raw[e], true);
        k = e;
        continue;
      }
      // (One not closed, which zsh doesn't parse, never runs a value.)
      if (c == '`' or n == '(' or n == '[' or (n == '{' and q)) {
        out.push(c, false);
        continue;
      }
      if (c == '"' and not math) {
        if (not dq) q = q ? 0 : '"';
        continue;
      }
      if (c == '\'' and not q) { q = '\''; continue; }
      // (`<` and `>` are only in a numeric glob.)
      if (c == '<' and not q) {
        s::size_t j = raw.find_first_not_of("0123456789", k + 1);
        if (j != strv::npos and raw[j] == '-') j = raw.find_first_not_of("0123456789", j + 1);
        else                                   j = strv::npos;
        if (j != strv::npos and raw[j] == '>')
          for (; k < j; ++k) out.push(raw[k], true);
        out.push(raw[k], raw[k] == '>');
        continue;
      }
      // (Arithmetic's brackets, too: a :s that cut one would leave a command.)
      out.push(c, (not q and c != '>') or c == '$' or c == '`'
                  or (math and (c == '(' or c == ')')));
      if (c == '$' and n == '$' and q) out.push(raw[++k], false);   // (no token in quotes)
    }
  }

  // Whether `w` has a `$` or backquote a :s replacement wrote in the script
  // (no other is ever active: Field::put), which is expanded once the flags
  // of the ${…} are done with the text (expand_late()).
  static bool has_code(const Field& w) {
    for (s::size_t k = 0; k < w.text.size(); ++k)
      if (code_at(w, k)) return true;
    return false;
  }
  static bool code_at(const Field& w, s::size_t k) {
    return w.unlit(k) and (w.text[k] == '$' or w.text[k] == '`');
  }
  static bool any_code(const vec<Field>& words) {
    return s::any_of(words.begin(), words.end(), [](const Field& w) { return has_code(w); });
  }
  static bool has_code(const Value& v) {
    return any_code(v.words) and v.words_current();
  }
  // Where the substitution at w.text[k], for which code_at() holds, ends: its
  // closing bracket or backquote, by the tokens alone as in zsh, NONE where a
  // split or padding cut that off; k for a `$` with no bracket.
  static s::size_t code_end(const Field& w, s::size_t k) {
    s::size_t at = strv("({[").find(w.unlit(k + 1) ? w.text[k + 1] : ' ');
    char open = '\0', close = '`';
    if (w.text[k] == '$') {
      if (at == strv::npos) return k;
      open = "({["[at];
      close = ")}]"[at];
    }
    int depth = open ? 0 : 1;
    for (s::size_t e = k + 1; e < w.text.size(); ++e) {
      if (w.lit[e]) continue;
      if (w.text[e] == close and --depth == 0) return e;
      if (w.text[e] == open) ++depth;
    }
    return NONE;
  }
  // Whether it is arithmetic, `$((…))`, or that as (b) quoted it.
  static bool is_math(const Field& w, s::size_t k) {
    return w.text.compare(k, 3, "$((") == 0
        or (w.text.compare(k, 4, "$(\\(") == 0 and w.unlit(k + 3));
  }

  // zsh's convamps: `&` is the left side, `\x` is x.
  static SubstText convamps(const SubstText& out, strv in) {
    SubstText r;
    for (s::size_t k = 0; k < out.text.size(); ++k) {
      char c = out.text[k];
      if (c == '\\' and k + 1 < out.text.size()) {
        r.push(out.text[++k], false);
      } else if (c == '&') {
        for (char ch : in) r.push(ch, false);
      } else {
        r.push(c, out.active[k]);
      }
    }
    return r;
  }

  // zsh's chabspath (:a): absolute, with `.` and `..` removed as text.
  // `from`, when given, gets where in `s` each character of the result was,
  // -1 for those of the directory.
  static str chabspath(str s, vec<s::ptrdiff_t>* from = nullptr) {
    if (from) from->clear();
    if (s.empty()) return s;
    s::ptrdiff_t before = 0;
    if (s[0] != '/') {
      char buf[PATH_MAX];
      if (::getcwd(buf, sizeof buf)) {
        str here(buf);
        s::size_t n = s.size();
        s = (here.back() == '/' ? here : here + "/") + s;
        before = static_cast<s::ptrdiff_t>(s.size() - n);
      }
    }
    str d;
    auto keep = [&](s::size_t c) {
      d += s[c];
      if (not from) return;
      from->resize(d.size(), -1);
      from->back() = s::max<s::ptrdiff_t>(static_cast<s::ptrdiff_t>(c) - before, -1);
    };
    s::size_t c = 0;
    for (;;) {
      if (c < s.size() and s[c] == '/') {
        keep(c++);
        while (c < s.size() and s[c] == '/') ++c;
      } else if (c >= s.size()) {
        while (d.size() > 1 and d.back() == '/') d.pop_back();
        break;
      } else if (s.compare(c, 2, "..") == 0 and (c + 2 == s.size() or s[c + 2] == '/')) {
        if (c == 0 or d.empty()) {
          d += "..";
          c += 2;
        } else if (d.size() > 2 and d.compare(d.size() - 3, 3, "../") == 0) {
          d += "..";
          c += 2;
        } else if (d.size() > 1) {
          s::size_t e = d.size() - 1;
          while (e > 1 and d[e - 1] != '/') --e;
          if (d[e - 1] != '/') --e;
          d.resize(e);
          if (from) from->resize(e);
          c += 2;
          if (c < s.size() and s[c] == '/') ++c;
        } else {
          c += 2;
        }
      } else if (s[c] == '.' and (c + 1 == s.size() or s[c + 1] == '/')) {
        while (++c < s.size() and s[c] == '/') {}
      } else {
        while (c < s.size() and s[c] != '/') keep(c++);
      }
    }
    if (from) from->resize(d.size(), -1);
    return d;
  }

  // zsh's chrealpath: :A is :a then this, :P this alone on an absolute
  // path.  The longest leading part realpath() resolves, then the rest.
  static str chrealpath(str s, char mode) {
    if (s.empty()) return s;
    if (mode == 'A') s = chabspath(s);
    if (s[0] != '/') return s;
    s::size_t cut = s.size();
    for (;;) {
      char buf[PATH_MAX];
      str head = s.substr(0, cut);
      if (::realpath(head.empty() ? "/" : head.c_str(), buf)) {
        str real(buf);
        str rest = s.substr(cut);
        if (real == "/" and not rest.empty()) return rest;
        return real + rest;
      }
      if (errno == EINVAL or errno == ENOMEM) return s;
      if (cut == 0) return s;
      s::size_t sl = s.rfind('/', cut - 1);
      if (sl == str::npos) return s;
      cut = sl;
    }
  }

  // :h :t :r :e :u :l :q :Q :a :A :c :P, :s/l/r/ and :& (zsh's modify()):
  // chained, each with the prefixes g (every match), w and W:sep: (word
  // by word), f (until nothing changes) and F:n: (n times).  `mods`
  // starts at the first colon.  Unquoted (not `dq`), the active
  // characters a :s replacement brings stay active: its pattern
  // characters glob and its `$` and backquotes are expanded in the
  // result, as zsh's tokens are.
  Result<void> apply_modifiers(Value& v, strv mods, bool dq = false, bool rescan = true) {
    auto& c = ctx();
    bool mb = opts().multibyte();
    // Until a :s brings in active characters the modifiers work on `v`
    // itself; from then on on `marked`.
    vec<SubstText> marked;
    bool tracking = false;
    while (mods.size() >= 2 and mods[0] == ':') {
      strv group = mods;
      mods.remove_prefix(1);
      bool gbal = false, wall = false;
      s::int64_t rec = 1;
      opt<str> sep;
      char m = 0;
      s::size_t count = 0;
      while (not m and not mods.empty()) {
        char ch = mods[0];
        if (strv("aAcreluqQP").find(ch) != strv::npos) {
          m = ch;
        } else if (ch == 'h' or ch == 't') {
          m = ch;
          while (mods.size() > 1 and s::isdigit(static_cast<unsigned char>(mods[1]))) {
            count = s::min<s::size_t>(count * 10 + static_cast<s::size_t>(mods[1] - '0'), 1u << 20);
            mods.remove_prefix(1);
          }
        } else if (ch == 's') {
          m = 's';
          if (mods.size() < 2) return s::unexpected(subst_error("bad substitution"));
          s::size_t dlen = 1;
          if (mb) utf8_decode(mods, 1, dlen);
          strv del = mods.substr(1, s::max<s::size_t>(dlen, 1));
          auto find_del = [&](s::size_t from) {
            for (s::size_t k = from; k < mods.size();) {
              if (mods[k] == '\\' and k + 1 < mods.size()) { k += 2; continue; }
              if (mods.substr(k).starts_with(del)) return k;
              ++k;
            }
            return strv::npos;
          };
          s::size_t l0 = 1 + del.size();
          s::size_t l1 = find_del(l0);
          if (l1 == strv::npos) return s::unexpected(subst_error("bad substitution"));
          s::size_t r0 = l1 + del.size();
          s::size_t r1 = find_del(r0);
          strv left = mods.substr(l0, l1 - l0);
          strv right = mods.substr(r0, (r1 == strv::npos ? mods.size() : r1) - r0);
          auto l = subst_side(left, false, dq);
          if (not l.text.empty() or not left.empty()) {
            if (not l.text.empty()) c.hsubl = l.text;
          }
          if (not c.hsubl) return s::unexpected(subst_error("no previous substitution"));
          // Under HIST_SUBST_PATTERN the left side is a pattern: its
          // active characters stay so.
          if (not l.text.empty() and opts().get(OPT_HISTSUBSTPATTERN)) {
            // zsh parses the text again (parse_subst_string), so what
            // was quoted is pattern syntax too: `\*` is a star.  (A `|`
            // outside parentheses is text, as in ${x/…}.)
            str pat;
            int depth = 0;
            for (char lc : l.text) {
              if (lc == '(') ++depth;
              else if (lc == ')' and depth > 0) --depth;
              if (lc == '|' and depth == 0) pat += '\\';
              pat += lc;
            }
            c.hsubl = pat;
          }
          auto r = subst_side(right, true, dq);
          c.hsubr = s::move(r.text);
          c.hsubr_active = s::move(r.active);
          // The final delimiter is optional.
          mods.remove_prefix(r1 == strv::npos ? mods.size() - 1 : r1 + del.size() - 1);
        } else if (ch == '&') {
          m = 's';
        } else if (ch == 'g') {
          gbal = true;
          mods.remove_prefix(1);
          continue;
        } else if (ch == 'w') {
          wall = true;
          mods.remove_prefix(1);
          continue;
        } else if (ch == 'W') {
          wall = true;
          s::size_t i = 0;
          auto a = read_delimited(mods, i);
          sep = a.value_or(str{});
          mods.remove_prefix(a ? i + 1 : mods.size());
          continue;
        } else if (ch == 'f') {
          rec = -1;
          mods.remove_prefix(1);
          continue;
        } else if (ch == 'F') {
          s::size_t i = 0;
          auto a = read_delimited(mods, i);
          // (No `:expr:` after it: zsh's get_intarg fails, and so does
          // the modifier.)
          if (not a)
            return s::unexpected(rescan ? modifier_error('F', 0, dq)
                                        : subst_error("bad substitution"));
          auto n = arith(*a);
          if (not n) return s::unexpected(n.error());
          rec = *n < 0 ? -*n : *n;
          mods.remove_prefix(i + 1);
          continue;
        } else {
          break;
        }
      }
      if (not m) {
        // zsh's modify() stops at what it doesn't know; the caller
        // reports it.
        mods = group;
        break;
      }
      mods_applied |= m == 's' ? MOD_SUBST : m == 'Q' ? MOD_UNQUOTE : 0;
      // (:Q removes zsh's tokens: a replacement's code before it is text.)
      // (Not under SH_WORD_SPLIT unquoted, where zsh's tokens stay cut.)
      if (m == 'Q' and (dq or not opts().get(OPT_SHWORDSPLIT))) {
        mods_applied &= static_cast<s::uint8_t>(~(MOD_SUBST_CODE | MOD_SUBST_ESC));
        clear_subst_marks(v);
      }
      mods.remove_prefix(1);
      // A :s on one string: the text with each character's activity
      // (`act`: what the text's own had, which what stays keeps).
      auto subst_one = [&](const str& in_s, SubstText& outv, auto act) -> Result<bool> {
        if (not c.hsubl or not c.hsubr) return false;
        if (opts().get(OPT_HISTSUBSTPATTERN)) {
          // As ${x/…}: anchored by a leading # or %, the longest match,
          // the replacement expanded for each match.
          str pat = *c.hsubl;
          char anchor = 0;
          if (not pat.empty() and pat[0] == '#') { anchor = '#'; pat.erase(0, 1); }
          if (not pat.empty() and pat[0] == '%') { anchor = anchor ? 'B' : '%'; pat.erase(0, 1); }
          auto pr = operand_pattern(pat, false);
          if (not pr) return s::unexpected(pr.error());
          const CompiledPattern& cp = *pr;
          str repl;
          Field right;
          right.text = *c.hsubr;
          right.lit = c.hsubr_active;
          right.lit.flip();
          for (s::size_t k = 0; k < right.text.size(); ++k) {
            s::size_t e = code_at(right, k) ? code_end(right, k) : k;
            if (e != NONE and e > k) {   // (as written)
              repl.append(right.text, k, e - k + 1);
              k = e;
              continue;
            }
            char ch = right.text[k];
            if (right.lit[k] and strv("$`\\\"'").find(ch) != strv::npos) repl += '\\';
            repl += ch;
          }
          Result<str> r = (cp.backrefs() or cp.sets_match())
              ? replace_each(in_s, cp, repl, dq, gbal, anchor == 'B' ? 'w' : anchor, false, 1)
              : [&]() -> Result<str> {
                  auto rp = replacement(repl, dq);
                  if (not rp) return s::unexpected(rp.error());
                  return replace(in_s, cp, *rp, gbal, anchor == 'B' ? 'w' : anchor, mb);
                }();
          if (not r) return s::unexpected(r.error());
          outv = {};
          for (char ch : *r) outv.push(ch, false);
          return true;
        }
        str in = *c.hsubl;
        bool g = gbal;
        if (in.empty()) { in = in_s; g = false; }
        SubstText rep = convamps({*c.hsubr, c.hsubr_active}, in);
        if (opts().get(OPT_SHWORDSPLIT) and not dq and not no_shwordsplit
            and (keeps_tokens or in_nested))
          drop_cut_code(rep);
        // (A token is no character of the text searched for: `${${u:-a*}:s/
        // */b/}` changes nothing.)
        auto find_in = [&](s::size_t from) {
          s::size_t at = in_s.find(in, from);
          for (; at != str::npos; at = in_s.find(in, at + 1)) {
            s::size_t k = at;
            while (k < at + in.size()
                   and not (act(k) and strv("*?[]()|<>^#~=-!$`\\").find(in_s[k]) != strv::npos))
              ++k;
            if (k == at + in.size()) break;
          }
          return at;
        };
        s::size_t at = find_in(0);
        if (at == str::npos) return false;
        outv = {};
        s::size_t from = 0;
        do {
          for (s::size_t k = from; k < at; ++k) outv.push(in_s[k], act(k));
          outv.text += rep.text;
          outv.active.insert(outv.active.end(), rep.active.begin(), rep.active.end());
          from = at + in.size();
        } while (g and not in.empty() and (at = find_in(from)) != str::npos);
        for (s::size_t k = from; k < in_s.size(); ++k) outv.push(in_s[k], act(k));
        return true;
      };
      // A plain modifier on plain text (no :s has brought in active
      // characters): directly.
      auto plain_one = [&](const str& x) -> str {
        if (m == 'c') return ex.exec().find_command(x).value_or(x);
        if (m == 'a') return chabspath(x);
        if (m == 'A') return chrealpath(x, 'A');
        if (m == 'P') {
          str y = x;
          if (y.empty() or y[0] != '/') {
            char buf[PATH_MAX];
            if (::getcwd(buf, sizeof buf)) {
              str here(buf);
              y = (here.back() == '/' ? here : here + "/") + y;
            }
          }
          return chrealpath(y, 'P');
        }
        auto change = [&](const str& t) { return modify(t, m, count, mb); };
        if (m == 'Q' and v.nul_char != 0) return without_nuls(x, v.nul_char, change);
        return m == 'q' ? around_nuls(x, v.nul_char, change) : change(x);
      };
      if (m == 'q' or m == 'Q') v.bare_tokens = m == 'q';
      if (not tracking and m != 's' and not wall and rec == 1) {
        if (v.words_current()) modify_words(v, m, plain_one);
        else                   each(v, plain_one);
        continue;
      }
      // Each element (or the scalar) with which of its characters are
      // active: those a :s brought in.
      if (not tracking) {
        // (An operand's tokens are active already: `${${u:-a*}:s/a/b/}`.)
        bool words = v.words_current();
        for (s::size_t e = 0; e < (v.array ? v.arr.size() : 1); ++e) {
          marked.emplace_back();
          auto& x = marked.back();
          x.text = s::move(v.array ? v.arr[e] : v.scalar);
          x.active.assign(x.text.size(), false);
          for (s::size_t k = 0; words and k < x.text.size(); ++k)
            x.active[k] = v.words_from_value ? v.words[e].unlit(k)
                        : stays_active(v.words[e], k) or code_at(v.words[e], k)
                              or ((x.text[k] == '-' or x.text[k] == '!') and v.words[e].unlit(k));
        }
        tracking = true;
      }
      for (s::size_t e = 0; e < marked.size(); ++e) {
        SubstText cur = s::move(marked[e]);
        // `act`: x's active marks.  Another modifier keeps those of the
        // characters it keeps (kept_from).
        auto one = [&](const str& x, const vec<bool>& marks, s::size_t at,
                       SubstText& outv) -> Result<void> {
          auto act = [&](s::size_t q) { return bool(marks[at + q]); };
          outv = {};
          if (m == 's') {
            auto r = subst_one(x, outv, act);
            if (not r) return s::unexpected(r.error());
            if (*r and c.hsubr and c.hsubr->find_first_of("$`") != str::npos) {
              mods_applied |= MOD_SUBST_CODE;
              // (An escaped one is no token: SH_WORD_SPLIT cuts it apart.)
              for (s::size_t q = 0; q < c.hsubr->size() and q < c.hsubr_active.size(); ++q)
                if (((*c.hsubr)[q] == '$' or (*c.hsubr)[q] == '`') and not c.hsubr_active[q])
                  mods_applied |= MOD_SUBST_ESC;
            }
            if (not *r) for (s::size_t q = 0; q < x.size(); ++q) outv.push(x[q], act(q));
            return {};
          }
          if (m == 'q') {
            // zsh's quotestring leaves the active characters (tokens)
            // alone: they still glob (quote_word).
            Field w;
            w.settled = true;
            for (s::size_t q = 0; q < x.size(); ++q) w.put(x[q], not act(q));
            Field f = quote_word(w, plain_one);
            for (s::size_t q = 0; q < f.text.size(); ++q) outv.push(f.text[q], not f.lit[q]);
            return {};
          }
          str y = plain_one(x);
          // (:Q removes the tokens, as (Q) does.)
          if (m == 'Q') {
            for (char ch : y) outv.push(ch, false);
            return {};
          }
          auto from = kept_from(m, x, y);
          for (s::size_t q = 0; q < y.size(); ++q) {
            auto k = static_cast<s::ptrdiff_t>(q) + from.value_or(0);
            outv.push(y[q], from and k >= 0 and act(static_cast<s::size_t>(k)));
          }
          return {};
        };
        for (s::int64_t round = 0; rec < 0 or round < rec; ++round) {
          SubstText next;
          if (wall) {
            // zsh's findword: words split on `sep`, or on $IFS.
            const str& t = cur.text;
            str is = ifs();
            bool ifs_mb = opts().get(OPT_MULTIBYTE);
            auto clen = [&](s::size_t x) { return char_len_at(t, x, ifs_mb); };
            auto isep = [&](s::size_t x) { return ifs_char(t, x, clen(x), is, ifs_mb); };
            s::size_t k = 0, t0 = 0;
            for (;;) {
              if (k >= t.size()) break;
              s::size_t wb, we;
              if (sep) {
                if (sep->empty()) {
                  wb = k;
                  we = k + 1;
                } else {
                  wb = k;
                  s::size_t f = t.find(*sep, k);
                  while (f == k) { k += sep->size(); wb = k; f = t.find(*sep, k); }
                  if (k >= t.size()) break;
                  we = f == str::npos ? t.size() : f;
                }
              } else {
                while (k < t.size() and isep(k)) k += clen(k);
                if (k >= t.size()) break;
                wb = k;
                we = k;
                while (we < t.size() and not isep(we)) we += clen(we);
              }
              for (s::size_t q = t0; q < wb; ++q) next.push(t[q], cur.active[q]);
              SubstText w;
              if (auto r = one(t.substr(wb, we - wb), cur.active, wb, w); not r) return r;
              next.text += w.text;
              next.active.insert(next.active.end(), w.active.begin(), w.active.end());
              k = t0 = we;
            }
            for (s::size_t q = t0; q < t.size(); ++q) next.push(t[q], cur.active[q]);
          } else {
            if (auto r = one(cur.text, cur.active, 0, next); not r) return r;
          }
          bool same = next.text == cur.text;
          cur = s::move(next);
          if (rec < 0 and same) break;
        }
        marked[e] = s::move(cur);
      }
    }
    // A glob qualifier's modifiers (not `rescan`) stop where modify()
    // does, at an empty or unknown one, with nothing said (zglob ignores
    // the rest); in ${…} the rest is the caller's error, before a :s
    // replacement is expanded.
    if (not mods.empty() and rescan) {
      // (Text after a modifier, or a `:` with none, names nothing.)
      bool named = mods[0] == ':' and mods.size() >= 2;
      return s::unexpected(modifier_error(named ? mods[1] : 0,
                                          named and mods.size() >= 3 ? mods[2] : 0, dq));
    }
    if (tracking) {
      // (The active characters are zsh's tokens: pattern characters glob, and
      // code is expanded once the flags are done, expand_late().)
      vec<Field> words;
      vec<str> texts;
      bool any_active = false;
      for (auto& x : marked) {
        Field f;
        f.settled = true;
        f.lit = s::move(x.active);
        any_active = any_active or s::find(f.lit.begin(), f.lit.end(), true) != f.lit.end();
        f.lit.flip();
        f.text = s::move(x.text);
        texts.push_back(f.text);
        words.push_back(s::move(f));
      }
      if (v.array) v.make_array(s::move(texts));
      else v.make_scalar(s::move(texts[0]));
      if (any_active) {
        v.words = s::move(words);
        v.words_from_value = true;
      }
    }
    return {};
  }

  // SH_WORD_SPLIT splits an operand and a nested ${…} at $IFS, in a :s
  // replacement's code too: what it cuts is text, for a :q that follows as
  // well.  (zsh runs the first piece of a `$(…)`.)
  [[gnu::noinline]] void drop_cut_code(SubstText& rep) {
    Field w;
    w.text = rep.text;
    w.lit = rep.active;
    w.lit.flip();
    str seps = ifs();
    for (s::size_t k = 0; k < w.text.size(); ++k) {
      if (not code_at(w, k)) continue;
      s::size_t e = code_end(w, k);
      if (e == NONE) return;
      if (strv(w.text).substr(k, e - k).find_first_of(seps) != strv::npos) rep.active[k] = false;
      k = e;
    }
  }

  // What the :s replacements in `v`'s words wrote in the script is expanded
  // here, as zsh's stringsubst scans the word again once paramsubst is done
  // with it: with the tokens there are now, whatever the flags put around
  // them, and nothing else.  Each `$` or backquote is expanded on its own, so
  // that no value next to it is ever read as more code than zsh reads.
  // `one_word`: the word stays one word (an assignment, [[ ]], case).
  // `globs`: under GLOB_SUBST or `~`.
  [[gnu::noinline]] Result<void> expand_late(Value& v, bool dq, bool one_word, bool globs) {
    vec<Field> words;
    for (auto& w : v.words) {
      if (not has_code(w)) {
        words.push_back(s::move(w));
        continue;
      }
      Scan sub{ex, one_word ? Mode::Scalar : Mode::Word};
      sub.no_globsubst = dq;
      sub.no_shwordsplit = no_shwordsplit;
      sub.force_split = force_split;
      if (auto r = sub.late_word(w, dq, globs); not r) return s::unexpected(r.error());
      for (auto& f : sub.fields) words.push_back(s::move(f));
    }
    vec<str> out;
    for (const auto& w : words) out.push_back(w.text);
    if (out.size() == 1 and not v.array) v.make_scalar(s::move(out[0]));
    else v.make_array(s::move(out));
    v.words = s::move(words);
    v.words_from_value = true;
    return {};
  }
  // One of them.
  Result<void> late_word(const Field& w, bool dq, bool globs) {
    s::size_t n = w.text.size();
    for (s::size_t k = 0; k < n;) {
      if (not code_at(w, k)) {
        put(w.text[k], w.lit[k] or w.text[k] == '\\');
        ++k;
        continue;
      }
      s::size_t e = code_end(w, k);
      if (e == NONE) {
        if (w.text[k] == '`')
          return s::unexpected(subst_error("failed to find end of command substitution"));
        if (w.text[k + 1] == '{') return s::unexpected(subst_error("bad substitution"));
        if (w.text[k + 1] == '[') return s::unexpected(subst_error("closing bracket missing"));
        if (is_math(w, k))
          return s::unexpected(subst_error("failed to find end of math substitution"));
        // (zsh runs all that is left as a command: text here.)
        put(w.text.substr(k), true);
        return {};
      }
      str code;
      if (e == k) {
        auto r = late_name(w, k, globs, code);
        if (not r) return s::unexpected(r.error());
        e = *r;
      } else {
        // (zsh's command ends at the token: one whose text closes it before
        // that is no command.)
        code = code_text(w, k, e, dq);
        if (code.starts_with("$(") and find_close(code, 1) != code.size() - 1)
          return s::unexpected(subst_error("parse error in command substitution"));
        if (code.starts_with("$(\\(") and is_math(w, k))   // (quote_bodies)
          return s::unexpected(subst_error("bad math expression: ')' expected"));
        ++e;
      }
      if (code.empty()) {
        // (`${` whose brace is a value's names nothing, which isn't set.)
        if (k + 1 == n or w.text[k + 1] != '{') put('$', true);
        else if (not opts().get(OPT_UNSET))
          return s::unexpected(subst_error(": parameter not set"));
      } else {
        s::size_t i = k > 0 or e < n;   // (something before it: part_of_word)
        if (i) code.insert(0, 1, ' ');
        if (auto r = substitution(code, i, dq); not r) return cut(r);
        if (ctx().lookup_failing()) return {};
        put(strv(code).substr(i), true);
      }
      k = e;
    }
    return {};
  }
  // The `$name` at w.text[k] as source, in `code` (nothing where a `$` is
  // text); returns where it ends.  zsh's paramsubst reads on past the tokens:
  // the name, a subscript, whose text it reads as written in the script, and
  // modifiers, whose text it takes as it is; with `globs` a backslash there
  // before a pattern character is a token (shtokenize), and stays.
  Result<s::size_t> late_name(const Field& w, s::size_t k, bool globs, str& code) {
    strv t = w.text;
    bool ksh = opts().get(OPT_KSH_ARRAYS), posix = opts().get(OPT_POSIXIDENTIFIERS);
    bool wide = opts().wide_idents();
    s::size_t end = unbraced_ref_end(t, k + 1, ksh, posix, wide);
    if (end == strv::npos) return k + 1;
    auto digit = [&](s::size_t q) {
      return q < t.size() and s::isdigit(static_cast<unsigned char>(t[q]));
    };
    s::size_t j = unbraced_ref_end(t, k + 1, true, posix, wide);
    while (j < end and digit(j)) ++j;
    if (not ksh and j < t.size() and t[j] == '[') {
      if (end > j)
        j = find_close(t, j) + 1;
      else if (not digit(t.find_first_not_of("=~^#+", k + 1)))
        return s::unexpected(subst_error("invalid subscript"));
    }
    code = str(t.substr(k, j - k));
    auto arg = [&](s::size_t to) {   // text of a modifier's, up to t[to]
      s::size_t after = j;   // where a backslash can be a token
      auto token = [&](s::size_t q) {
        bool is = globs and q >= after and q + 1 < to and w.lit[q] and t[q] == '\\'
              and KEPT_BACKSLASH_CHARS.find(t[q + 1]) != strv::npos;
        if (is) after = q + 2;
        return is;
      };
      while (j < to) {
        if (token(j)) {
          code += "\\\\";
          ++j;
          continue;
        }
        s::size_t e = code_at(w, j) ? code_end(w, j) : j;
        if (w.lit[j] and t[j] == '\\' and j + 1 < to) (void)token(e = j + 1);   // (it quotes that)
        else if (w.lit[j] and strv("$`\"'\\").find(t[j]) != strv::npos) code += '\\';
        if (e == NONE or e >= to) e = j;
        code += t.substr(j, e + 1 - j);
        j = e + 1;
      }
    };
    while (j < end) {
      s::size_t was = code.size(), start = j;
      bool text = false;
      auto delimited = [&](int parts) {   // ... each ended by the character here
        char d = t[j], as = d;
        text = d == '\\';
        // (One that would be read as a quote or a `$`: another in its place.
        // The text it ends is all there is to look in; with every byte there,
        // it is not read, as a backslash isn't.)
        if (strv("$`\"'").find(d) != strv::npos) {
          strv in = t.substr(j + 1, end - j - 1);
          for (as = '\1'; as and (strv("$`\"'\\").find(as) != strv::npos
                                 or in.find(as) != strv::npos);)
            ++as;
          text = as == '\0';
        }
        code += as;
        for (++j; not text and parts > 0 and j < end; --parts) {
          arg(s::min(t.find(d, j), end));
          if (j < end) code += as, ++j;
        }
      };
      code += t[j++];
      while (not text and strv("gwW").find(t[j]) != strv::npos) {
        code += t[j++];
        if (t[j - 1] == 'W') delimited(1);
      }
      if (not text) code += t[j++];
      if (not text and code.back() == 's') delimited(2);
      if (text) {   // (such a delimiter is not read)
        code.resize(was);
        return start;
      }
    }
    if (unfinished_subst(t, end)) return s::unexpected(subst_error("bad substitution"));
    return end;
  }
  // Whether `${name…}`'s text after the `${` has a pattern (`%`, `#`, `/`,
  // `:#`) after the name.
  static bool pattern_op(strv t) {
    s::size_t k = 0;
    if (t.starts_with('(')) k = find_close(t, 0) + 1;   // (0 with none)
    while (k < t.size() and strv("^=~").find(t[k]) != strv::npos) ++k;
    s::size_t from = k;
    while (k < t.size() and is_name_char(t[k])) ++k;
    if (k == from) ++k;
    if (k < t.size() and t[k] == '[')
      if (s::size_t end = find_close(t, k); end != strv::npos) k = end + 1;
    if (k >= t.size()) return false;
    return strv("#%/").find(t[k]) != strv::npos or t.substr(k).starts_with(":#");
  }
  // Where the flags and the name's first character end of the `${…}` whose
  // text starts at t[k]: there zsh's paramsubst reads a quoted character as
  // it does an active one (`${v:s/$/${&}/}` is the process's id).
  static s::size_t brace_head(strv t, s::size_t k) {
    if (t[k] == '(') {
      s::size_t e = find_close(t, k);
      if (e == strv::npos or t.substr(k, e - k).find_first_of("$`\"'\\") != strv::npos) return k;
      k = e + 1;
    }
    k = s::min(t.find_first_not_of("^=~", k), t.size());
    if (k + 1 < t.size() and t[k] == '#' and t[k + 1] != '}') ++k;
    if (k + 1 >= t.size() or strv("`\"'\\{}").find(t[k]) != strv::npos) return k;
    return t[k] != '$' or strv("}[:").find(t[k + 1]) != strv::npos ? k + 1 : k;
  }
  // The substitution w.text[k, e] as source: what was quoted in a ${…} is
  // again, a `$` or backquote in arithmetic too, and a command's text is as it
  // is.
  static str code_text(const Field& w, s::size_t k, s::size_t e, bool dq) {
    bool brace = w.text[k + 1] == '{', tick = w.text[k] == '`';
    bool math = w.text[k + 1] == '[' or w.text.compare(k, 3, "$((") == 0;
    // (A pattern's text is tokenized again: its `*` there, a value's too, is
    // active.)
    strv quoted = tick        ? "\\`"
                : math        ? "$`"
                : not brace ? ""
                : dq        ? "$`\"\\}"
                : pattern_op(strv(w.text).substr(k + 2, e - k - 2))
                            ? "$`'\" {}\\\t"
                            : "*?[]()|<>^#~=-$`'\" {}\\\t";
    s::size_t head = brace ? brace_head(w.text, k + 2) : 0;
    str out;
    for (s::size_t q = k; q <= e; ++q) {
      if ((brace or math) and q > k and code_at(w, q)) {
        s::size_t end = code_end(w, q);
        if (end != NONE and end > q and end < e) {
          out += code_text(w, q, end, dq or math);
          q = end;
          continue;
        }
      }
      char c = w.text[q];
      if (w.lit[q] and c == '\n' and brace and not dq) {
        out += "'\n'";
        continue;
      }
      if (w.lit[q] and q >= head and quoted.find(c) != strv::npos) out += '\\';
      out += c;
    }
    return out;
  }

  // Whether `v`'s text is still an operand's words as written (their
  // unquoted characters zsh's tokens), not words made from a value.
  static bool operand_words(const Value& v) {
    return not v.words_from_value and v.words_current();
  }
  // Quoting (:q, (q), (b), (D)) of words with marks (an operand's, a
  // :s's): zsh's quotestring leaves the tokens, the active pattern
  // characters, as they are, so they still glob (`${(q)u:-a*}`).  `fn`
  // quotes one text.  Whether the words were kept.
  // (Out of line, as modify_words: not in param_rest()'s frame.)
  template <typename F>
  [[gnu::noinline]] static bool quote_words(Value& v, F fn) {
    if (not v.words_current()) return false;
    vec<Field> words;
    for (const auto& w : v.words) words.push_back(quote_word(w, fn));
    set_texts(v, s::move(words));
    return true;
  }
  // One of them: each token goes through `fn` as a stand-in that quoting
  // leaves alone, a letter (or `Zkk…`, which can't overlap itself) that is
  // nowhere else in the text, nor in the result ((D) puts a directory's
  // name there).  So is a :s replacement's `$`, or the whole of its
  // substitution, but that (q+) sees the text in it (`bodies`).
  template <typename F>
  static Field quote_word(const Field& w, F fn, bool bodies = false) {
    vec<s::size_t> tokens, ends;
    for (s::size_t k = 0; k < w.text.size(); ++k) {
      s::size_t e = k;
      bool code = code_at(w, k);
      // (Of one a split cut, only the `$`, or `${`, which is an error then.)
      if (code and bodies) e = k;
      else if (code and (e = code_end(w, k)) == NONE)
        e = w.unlit(k + 1) and w.text[k + 1] == '{' ? k + 1 : k;
      bool brace = bodies and w.unlit(k) and (w.text[k] == '{' or w.text[k] == '}');
      if (not code and not brace and not stays_active(w, k)) continue;
      tokens.push_back(k);
      if (code) k = e;
      ends.push_back(k + 1);
    }
    constexpr strv LETTERS = "GHIJKLMNOPRSTVWYZ";
    for (s::size_t n = 0;; ++n) {
      str mark = n < LETTERS.size() ? str(1, LETTERS[n])
                                    : "Z" + str(n - LETTERS.size() + 1, 'k');
      if (not tokens.empty() and w.text.find(mark) != str::npos) continue;
      str masked;
      s::size_t from = 0;
      for (s::size_t n_at = 0; s::size_t k : tokens) {
        masked.append(w.text, from, k - from);
        masked += mark;
        from = ends[n_at++];
      }
      masked.append(w.text, from);
      str y = fn(masked);
      Field f;
      f.settled = true;
      s::size_t found = 0, at = 0;
      for (s::size_t k : tokens) {
        s::size_t e = y.find(mark, at);
        if (e == str::npos) break;
        for (; at < e; ++at) f.put(y[at], true);
        f.append(w, k, ends[found]);
        at += mark.size();
        ++found;
      }
      if (not tokens.empty() and (found < tokens.size() or y.find(mark, at) != str::npos))
        continue;
      for (; at < y.size(); ++at) f.put(y[at], true);
      f.quoted = w.quoted;
      return f;
    }
  }
  // Whether w.text[k] is a token zsh's quoting leaves bare but jfsh has as
  // text elsewhere: a value's backslash or `>`.
  static bool bare_token(const Field& w, s::size_t k) {
    return w.unlit(k) and stays_active(w, k)
       and (w.text[k] == '\\' or (w.text[k] == '>' and not in_numeric_glob(w, k)));
  }
  // One of them that (q-) or (q+) puts quotes around: such tokens are tokens
  // in the quotes still.
  template <typename F>
  static Field quote_around(const Field& w, F fn, bool bodies) {
    Field plain = w;
    for (s::size_t k = 0; k < w.text.size(); ++k) {
      if (not bare_token(w, k)) continue;
      plain.lit[k] = true;
      // (What a backslash quotes too.)
      if (w.text[k] == '\\' and k + 1 < w.text.size()) plain.lit[k + 1] = true;
    }
    Field f = quote_word(plain, fn, bodies);
    strv t = f.text;
    if (has_code(w) or t.starts_with("$'")) return f;   // (all of it text)
    for (s::size_t k = 0, at = 0; k < w.text.size() and at < t.size();) {
      strv rest = t.substr(at);
      s::size_t len = 1;   // of what it wrote for w.text[k]
      if (w.text[k] == '\'') len = rest.starts_with("\\'") or rest.starts_with("''") ? 2
                                : rest.starts_with("'\\''") ? 4 : 0;
      else if (rest[0] != w.text[k]) len = 0;
      if (len == 0) {   // (a quote around it)
        ++at;
        continue;
      }
      if (bare_token(w, k)) f.lit[at] = false;
      at += len;
      ++k;
    }
    return f;
  }
  // The tokens zsh's quoting leaves bare in the words of `v` (bare_tokens),
  // as text in the word it goes into: a `>`, or a character after a value's
  // backslash that is syntax to an `eval` (not one that only globs), with no
  // backslash of its own (an even run before it) gets one (Field::added),
  // where zsh would leave it as code.
  [[gnu::noinline]] static void escape_bare(Value& v) {
    v.bare_tokens = false;
    if (not v.words_current()) return;
    vec<Field> words;
    for (const auto& w : v.words) {
      Field f;
      f.quoted  = w.quoted;
      f.settled = w.settled;
      for (s::size_t k = 0; k < w.text.size();) {
        s::size_t e = k;
        bool token = false;   // the run of backslashes at k has one
        for (; e < w.text.size() and w.text[e] == '\\'; ++e) token = token or kept_backslash(w, e);
        f.append(w, k, e);
        if (e == w.text.size()) break;
        char c = w.text[e];
        bool live = c == '>' and w.unlit(e) and not in_numeric_glob(w, e);
        bool code = live or (token and strv(" \t\n;&|<>()$`\"'{}").find(c) != strv::npos);
        if (code and (e - k) % 2 == 0) {
          f.added.push_back(f.text.size());
          f.put('\\', true);
        }
        f.put(c, w.lit[e] or live);
        k = e + 1;
      }
      words.push_back(s::move(f));
    }
    set_texts(v, s::move(words));
  }
  // The tokens among `v`'s words, where zsh goes on with the text they are
  // in as plain characters: their bytes.  `quoted`: only in the words (q+)
  // put quotes around (in `$'…*'` they are text).
  [[gnu::noinline]] static void token_texts(Value& v, bool dq, bool quoted = false) {
    for (s::size_t e = 0; e < v.words.size(); ++e) {
      Field& w = v.words[e];
      if (quoted and w.text.starts_with("$'")) w.lit.assign(w.lit.size(), true);
      if (quoted and not w.text.starts_with('\'')) continue;
      str bytes = token_text(w, not v.words_from_value, dq);
      w.text = bytes;
      w.lit.assign(w.text.size(), true);
      (v.array ? v.arr[e] : v.scalar) = s::move(bytes);
    }
  }
  // `w`'s text with zsh's byte for each of its tokens, `dash`: a `-` too.
  // (In double quotes a `$` or backquote is zsh's Qstring or Qtick.)
  static str token_text(const Field& w, bool dash, bool dq = false) {
    str out = w.text;
    for (s::size_t k = 0; k < out.size(); ++k) {
      bool dash_token = dash and w.text[k] == '-' and not w.lit[k] and not in_numeric_glob(w, k);
      if (dash_token or bare_token(w, k) or is_token(w, k)) out[k] = token_byte(w.text[k]);
      // (A :s replacement's, not expanded yet.)
      else if (code_at(w, k)) {
        // (A `$[` has the plain token there too.)
        bool in_dq = dq and w.text[k + 1] != '[';
        out[k] = w.text[k] == '$' ? (in_dq ? '\x8c' : '\x85') : (in_dq ? '\x99' : '\x93');
      } else if (w.settled and w.unlit(k) and w.text[k] == '{') out[k] = '\x8f';
      else if (w.settled and w.unlit(k) and w.text[k] == '}') out[k] = '\x90';
    }
    for (s::size_t k = 0; k < out.size(); ++k)   // (and of a `$((…))`)
      if (code_at(w, k) and is_math(w, k))
        if (s::size_t e = code_end(w, k); e != NONE) {
          // (Of its parentheses only the outer ones are tokens.)
          for (s::size_t q = k + 2; q < e; ++q)
            if (w.text[q] == '(' or w.text[q] == ')') out[q] = w.text[q];
          out[k + 1] = '\x89', out[e] = '\x8b';
        }
    return out;
  }
  // The words of `v` as zsh sorts them, with the bytes of their tokens.
  [[gnu::noinline]] static vec<str> token_keys(const Value& v) {
    vec<str> keys;
    for (const auto& w : v.words)
      keys.push_back(token_text(w, not v.words_from_value));
    return keys;
  }
  // `words`' texts, as many as `v` has, as its value.
  static void set_texts(Value& v, vec<Field> words) {
    if (v.array)
      for (s::size_t k = 0; k < words.size(); ++k) v.arr[k] = words[k].text;
    else
      v.scalar = words[0].text;
    v.words = s::move(words);
  }

  // (l:n:) and (r:n:) on words with marks: the text keeps its end or its
  // start (its first half its end and its second its start, for both), and
  // its marks there.  A (~l)'s or (~r)'s padding is active.
  template <typename F>
  [[gnu::noinline]] void pad_words(Value& v, opt<s::size_t> wl, opt<s::size_t> wr,
                                   const ParamFlags& fl, F pad) {
    bool sh_glob = opts().get(OPT_SHGLOB), mb = opts().multibyte();
    vec<Field> words;
    for (const auto& w : v.words) {
      str y = pad(w.text, words.size());
      // `nl` of the text's bytes are padded on the left, to `yl`.
      s::size_t nx = w.text.size(), ny = y.size(), nl = wl ? nx : 0, yl = wl ? ny : 0;
      if (wl and wr) {
        Chars cs{w.text, mb};
        str half = cs.sub(0, cs.size() / 2);
        nl = half.size();
        yl = pad_word(half, *wl, fl.pad_l, true, mb).size();
      }
      Field f;
      f.quoted  = w.quoted;
      f.settled = w.settled;
      for (s::size_t q = 0; q < ny; ++q) {
        bool        left = q < yl;
        s::size_t   k = not left ? nl + (q - yl) : q + nl >= yl ? q + nl - yl : nx;
        if (k < nx) f.put(y[q], w.lit[k]);
        else        f.put(strv(y).substr(q, 1), not (left ? fl.pad_l : fl.pad_r).tok, sh_glob);
      }
      words.push_back(s::move(f));
    }
    set_texts(v, s::move(words));
  }

  // Where the characters of `y`, what the modifier `m` made of `x`, were
  // in `x`: y[q] was x[q + result], for the ones that gives a place there;
  // none when it made new text.
  static opt<s::ptrdiff_t> kept_from(char m, const str& x, const str& y) {
    auto nx = static_cast<s::ptrdiff_t>(x.size()), ny = static_cast<s::ptrdiff_t>(y.size());
    switch (m) {
      case 'u': case 'l':   // the same places
        if (nx == ny) return 0;
      break; case 'h': case 'r':   // a prefix
        if (x.starts_with(y)) return 0;
      break; case 't': case 'e': {   // a suffix, before :t's trailing slashes
        s::size_t end = x.size();
        if (m == 't') while (end > 1 and x[end - 1] == '/') --end;
        if (strv(x).substr(0, end).ends_with(y)) return static_cast<s::ptrdiff_t>(end) - ny;
      }
      break; case 'a': case 'c':   // a directory before it
        if (y == x or (y.ends_with(x) and y[y.size() - x.size() - 1] == '/')) return nx - ny;
      break; default: break;
    }
    return s::nullopt;
  }
  // A modifier on words with marks, which stay with the characters it
  // keeps (kept_from); :q quotes around them (quote_words).  :Q leaves
  // text.
  template <typename F>
  [[gnu::noinline]] static void modify_words(Value& v, char m, F fn) {
    if (m == 'q' and quote_words(v, fn)) return;
    if (m == 'Q') {
      each(v, fn);
      v.words.clear();
      return;
    }
    if (m == 'A' or m == 'P') {
      // (Text from here on: zsh prints its tokens' bytes.  Not a `-`'s,
      // where zsh spoils the name, `${${1:-my-dir}:A}`.)
      for (s::size_t e = 0; e < v.words.size(); ++e)
        (v.array ? v.arr[e] : v.scalar) = token_text(v.words[e], false);
      each(v, fn);
      v.words.clear();
      return;
    }
    for (s::size_t e = 0; e < v.words.size(); ++e) {
      Field& w = v.words[e];
      if (m == 'a') {
        vec<s::ptrdiff_t> at;
        str y = chabspath(w.text, &at);
        vec<bool> lit(y.size());
        for (s::size_t q = 0; q < y.size(); ++q)
          lit[q] = at[q] < 0 or w.lit[static_cast<s::size_t>(at[q])];
        w.lit = s::move(lit);
        w.qmarks.clear();
        (v.array ? v.arr[e] : v.scalar) = y;
        w.text = s::move(y);
        continue;
      }
      str y = fn(w.text);
      auto from = kept_from(m, w.text, y);
      auto n = static_cast<s::ptrdiff_t>(y.size());
      if (not from) {
        w.lit.assign(y.size(), true);
      } else {
        s::ptrdiff_t before = s::max<s::ptrdiff_t>(-*from, 0);
        w.lit.erase(w.lit.begin() + *from + n, w.lit.end());
        w.lit.erase(w.lit.begin(), w.lit.begin() + *from + before);
        w.lit.insert(w.lit.begin(), static_cast<s::size_t>(before), true);
      }
      w.qmarks.clear();
      (v.array ? v.arr[e] : v.scalar) = y;
      w.text = s::move(y);
    }
  }

  template <typename F>
  static void each(Value& v, F fn) {
    if (v.array) for (auto& e : v.arr) e = fn(e);
    else         v.scalar = fn(v.scalar);
  }

  // (q), (qq), (qqq), (qqqq), (q-), (q+) or (b) of `v`'s elements, whose
  // tokens stay as zsh's quotestring leaves them.  (q), (q-) and (q+) leave a
  // separator's empty word empty (zsh quotes its nulstring as it is).
  [[gnu::noinline]] Result<void> quote_value(Value& v, const ParamFlags& fl, bool dq) {
    BangChar bc = bang_char();
    auto quote = [&](const str& s) {
      return around_nuls(s, v.nul_char, [&](const str& x) { return quote_text(x, fl, bc); });
    };
    if (fl.quote >= 4) {
      if (v.words_current()) token_texts(v, dq);
      // (zsh's QT_DOLLARS skips the first, and prints the others' bytes.)
      each(v, [&](const str& s) {
        bool skip = v.nul_char != 0 and s.starts_with(v.nul_char);
        return quote_text(nul_bytes(s.substr(skip), v.nul_char), fl, bc);
      });
      v.nul_char = 0;
      v.drop_nuls();
      return {};
    }
    bool raw = fl.quote == -3, around = fl.quote == -1 or fl.quote == -2;
    bool skip_nul = fl.quote < 2 and not raw;
    if (skip_nul and not v.array and v.has_nul()) return {};
    bool words = not raw and v.words_current(), bare = fl.quote == 1 or fl.quote_pat;
    vec<s::size_t> in_quotes;   // the words (q-) or (q+) put quotes in
    // (Those of a :s replacement's active `$(…)` are its own.)
    auto has_quotes = [](const Field& f) {
      const str& t = f.text;
      for (s::size_t k = 0; k < t.size(); ++k)
        if (t[k] == '\'' and f.lit[k] and (k == 0 or t[k - 1] != '\\')) return true;
      return false;
    };
    for (s::size_t k = 0; k < (v.array ? v.arr.size() : 1); ++k) {
      if (skip_nul and not raw and v.array and v.nul_at(k)) continue;
      str& text = v.array ? v.arr[k] : v.scalar;
      if (not words) {
        text = quote(text);
        continue;
      }
      if (fl.quote_pat and has_code(v.words[k]))
        if (auto r = quote_bodies(v.words[k], quote, dq); not r) return r;
      Field f = quote_word(v.words[k], quote, fl.quote == -2);
      if (around and has_quotes(f)) {
        f = quote_around(v.words[k], quote, fl.quote == -2);
        in_quotes.push_back(k);
      } else if (around) {
        for (s::size_t c = 0; not bare and c < f.text.size(); ++c) bare = bare_token(f, c);
      }
      v.words[k] = s::move(f);
      text = v.words[k].text;
    }
    v.bare_tokens = words and bare;
    // (escape_bare() is for the other words: here the quotes do.)
    for (s::size_t k : in_quotes)
      for (s::size_t c = 0; bare and fl.quote == -1 and c < v.words[k].text.size(); ++c)
        if (bare_token(v.words[k], c)) v.words[k].lit[c] = true;
    // (Where (q+) put quotes the tokens are text: zsh prints their bytes.)
    if (words and fl.quote == -2) token_texts(v, dq, true);
    if (fl.quote == -2 and v.nul_char != 0) {
      v.words.clear();
      each(v, [&](const str& s) { return s.starts_with('\'') ? nul_bytes(s, v.nul_char) : s; });
    }
    return {};
  }
  // `s` quoted by `fn`, but for its characters `nul` (Value::nul_char), which
  // stay: `fn` sees a letter there that is nowhere else in `s`.
  template <typename F>
  static str around_nuls(const str& s, char nul, F fn) {
    if (nul == 0 or s.find(nul) == str::npos) return fn(s);
    for (char mark : strv("GHIJKLMNOPRSTVWYZghijklmopqswyz")) {
      if (s.find(mark) != str::npos) continue;
      str x = s;
      s::replace(x.begin(), x.end(), nul, mark);
      x = fn(x);
      s::replace(x.begin(), x.end(), mark, nul);
      return x;
    }
    str x = s;
    s::erase(x, nul);
    return fn(x);
  }
  // `s` without them through `fn`, which removes quotes: of two or more and
  // nothing else zsh's lexer makes a blank (parse_subst_string).
  template <typename F>
  static str without_nuls(const str& s, char nul, F fn) {
    if (nul == 0 or s.find(nul) == str::npos) return fn(s);
    str x = s;
    s::erase(x, nul);
    return x.empty() ? str(" ") : fn(x);
  }
  // `s` with zsh's byte for each `nul`, where it prints them.
  static str nul_bytes(str s, char nul) {
    if (nul != 0) s::replace(s.begin(), s.end(), nul, NULARG);
    return s;
  }
  // (b) puts its backslashes in the code of a :s replacement too, where the
  // text is no token: in a command (`$(print a|cat)` prints `a|cat`) and in
  // arithmetic, whose inner `)` it breaks (late_word's error).  That of a
  // ${…} is tokens, but in double quotes, a subscript or an offset, where any
  // backslash breaks it.
  template <typename F>
  Result<void> quote_bodies(Field& w, F quote, bool dq) {
    Field out;
    out.quoted  = w.quoted;
    out.settled = w.settled;
    s::size_t from = 0;
    for (s::size_t k = 0; k < w.text.size(); ++k) {
      s::size_t e = code_at(w, k) ? code_end(w, k) : k;
      if (e == NONE or e == k) continue;
      s::size_t b = k + (w.text[k] == '$' ? 2 : 1);
      bool math = w.text.compare(k, 3, "$((") == 0 and w.unlit(k + 2);
      str body = quote(w.text.substr(b, e - b));
      if (w.text[b - 1] != '{') {
        out.append(w, from, b);
        for (char c : body) out.put(c, true);
        if (math) out.lit[out.lit.size() - body.size() + 1] = out.lit.back() = false;
        from = e;
      } else if (dq) {
        out.append(w, from, b);
        for (from = b; from < e; ++from) {
          if (PATTERN_CHARS.find(w.text[from]) != strv::npos) out.put('\\', true);
          out.append(w, from, from + 1);
        }
      } else if ((mode == Mode::Subscript or mode == Mode::Arith) and body.size() != e - b) {
        return s::unexpected(subst_error("bad substitution"));
      }
      k = e;
    }
    out.append(w, from, w.text.size());
    w = s::move(out);
    return {};
  }
  // `s` with its quotes removed.  A backslash with nothing after it goes
  // (zsh's parse_subst_string), but not inside an unclosed `$(` (`$(a \`).
  static str unquote_text(strv s) {
    s::size_t trailing = 0;
    while (trailing < s.size() and s[s.size() - 1 - trailing] == '\\') ++trailing;
    if (trailing % 2 and not unclosed_command_subst(s)) s.remove_suffix(1);
    return remove_quotes(s, true);
  }
  // (Q): the quotes of `v`'s text removed.  A quote that is never closed
  // leaves the word as it is (zsh's parse_subst_string fails); with (X)
  // that is the error.
  [[gnu::noinline]] static Result<void> unquote_value(Value& v, const ParamFlags& fl) {
    opt<ShellError> err;
    if (v.nul_char != 0) v.words.clear();
    each(v, [&](const str& x) {
      return without_nuls(x, v.nul_char, [&](const str& s) -> str {
        if (err) return s;
        if (char q = unclosed_quote(s); q != 0 and (q != '{' or fl.report_errors)) {
          if (fl.report_errors)
            err = subst_error(q == '(' ? PARSE_ERROR : q == '{' ? NO_BRACE : UNMATCHED + q);
          return s;
        }
        return unquote_text(s);
      });
    });
    if (err) return s::unexpected(*err);
    return {};
  }

  // One text as quote_value() quotes it.
  str quote_text(const str& s, const ParamFlags& fl, BangChar bc) {
    if (fl.quote_pat) {
      str out;
      for (char c : s) {
        if (PATTERN_CHARS.find(c) != strv::npos) out += '\\';
        out += c;
      }
      return out;
    }
    bool mb = opts().multibyte(), rc = opts().get(OPT_RCQUOTES);
    char bang = special_bang(bc);
    switch (fl.quote) {
      case -3: return "'" + s + "'";
      case -1: return quote_minimal(s, bang, EqTilde{opts()});
      case -2: return quote_plus(s, mb, bang, rc);
      case 1:  return s.empty() ? str("''") : quote_backslash(s, mb, bang, EqTilde{opts()});
      case 2:  return quote_single(s, rc);
      case 3:  return quote_double(s, bang);
      default: return quote_dollar(s, mb, bc.c);
    }
  }

  // Expander::subscripted.
  Result<opt<vec<str>>> subscripted(strv name, strv sub) {
    Value v;
    // A special association's key alone, not the whole table ($commands).
    str written = str(name) + "[" + str(sub) + "]";
    s::size_t at = name.size();
    if (auto ev = element_view(name, written, at)) {
      if (not *ev) return s::unexpected(ev->error());
      v = s::move(**ev);
    } else {
      v = get_param(name, ParamFlags{});
      bool all = false;
      if (auto r = apply_subscript(v, sub, name, all); not r) return s::unexpected(r.error());
    }
    if (not v.set) return s::nullopt;
    if (v.array) return s::move(v.arr);
    return vec<str>{s::move(v.scalar)};
  }

  // Where the subscripts from t[i] on end (what follows is the operator).
  static s::size_t subscripts_end(strv t, s::size_t i, int most = INT_MAX) {
    for (; most > 0 and i < t.size() and t[i] == '['; --most) {
      s::size_t e = find_close(t, i);
      if (e == strv::npos) break;
      i = e + 1;
    }
    return i;
  }

  // zsh's paramsubst goes on after an error fetching a subscripted value
  // (errflag is set, but nothing checks it before the operator).  A failed
  // index's arithmetic is read as 0 (zero_math), and the value that gives
  // decides as for any other: `=` assigns when it is unset, `:=` when
  // unset or empty, `::=` always.  An invalid subscript (an (i) search
  // starting a range, a (P) name never closed or empty) leaves a value
  // only `::=` assigns over.  The assignment then tells its own error
  // (`${a[1+]::=y}` says it twice).
  bool assigns_after(strv op) const noexcept {
    return op.starts_with("::=") and invalid_sub;
  }
  // ${+name…}: with an operator the value is the name's, as without the
  // `+` (`${+b=y}` assigns and is `y`); else the 1 or 0 (zsh's chkset),
  // which a `:` that starts no operator (a modifier, an offset) works on.
  // Whether that is the result (`after`, what follows the name, is empty).
  [[gnu::noinline]] static bool plus_value(strv after, Value& v) {
    bool word_op = not after.empty()
               and (strv("-+=?#%/").find(after[0]) != strv::npos
                    or (after[0] == ':' and after.size() > 1
                        and strv("-+=?:#/|*^").find(after[1]) != strv::npos));
    if (word_op) return false;
    bool set = v.set;
    v = Value{};
    v.set = true;
    v.make_scalar(set ? "1" : "0");
    return after.empty();
  }
  // A word as written, as a value; `first`: up to the first blank (IFS
  // whitespace) after its start's.
  Value written_value(strv word, bool first) {
    if (first) {
      str seps;
      for (char c : ifs())
        if (c == ' ' or c == '\t' or c == '\n') seps += c;
      s::size_t b = word.find_first_not_of(seps);
      if (b != strv::npos) word = word.substr(0, word.find_first_of(seps, b));
    }
    Value v;
    v.set = true;
    v.make_scalar(str(word));
    return v;
  }
  // Whether `op` is one of the assignments, or `?`, which zsh's
  // paramsubst also goes on to after an error fetching the value
  // (zero_math).
  static bool assign_op(strv op) noexcept {
    return op.starts_with('=') or op.starts_with(":=") or op.starts_with("::=")
        or op.starts_with('?') or op.starts_with(":?");
  }
  // An assignment through `[sub]` as written: its flags kept, the rest
  // expanded, as in `name[sub]=word` (zsh's assignsparam).
  Result<Assignment> written_subscript(strv bracketed, strv name, bool array = false) {
    strv inside = bracketed.substr(1, bracketed.size() - 2);
    // (A read-only parameter's subscript isn't expanded again, but for an
    // array's value: `array`.)
    if (auto p = ctx().params.lookup_raw(name); p and not array and p->get().is_readonly())
      return s::unexpected(subst_error("read-only variable: " + p->get().name));
    Assignment as;
    s::size_t flags_len = note_written_subscript(as, inside);
    // (An index's backslash before a bracket stays: math_subscript.)
    auto p = ctx().params.lookup(name);
    bool math = not (p and p->get().is_hash()) and inside.find('\\') != strv::npos;
    bool outer = index_text;
    index_text = math;
    auto key = math ? expand_scalar(math_subscript(inside.substr(flags_len)), Mode::Subscript)
                    : subscript_key(inside.substr(flags_len));
    index_text = outer;
    if (not key) return s::unexpected(key.error());
    as.subscript = str(inside.substr(0, flags_len)) + s::move(*key);
    return as;
  }

  // Whether `name` is one an assignment can take after a fetch error:
  // not a special parameter or a positional one; under (A) not a scalar
  // (zero_math).
  bool assignable(strv name, bool array_assign) {
    if (name.empty() or is_special_param(name[0])
        or s::isdigit(static_cast<unsigned char>(name[0])))
      return false;
    auto p = ctx().params.lookup(name);
    if (not p or not p->get().is_set()) return true;
    if (array_assign) return p->get().is_array();
    return true;
  }
  // zero_math ends: whether an index's error was held, which is told.
  bool take_math_error() {
    zero_math = false;
    auto& held = ex.held_index_error();
    if (not held) return false;
    zwarn(*held);
    held.reset();
    return true;
  }
  // zero_math and its held error are cleared on every way out.
  struct ZeroMathScope {
    Scan& sc;
    ~ZeroMathScope() {
      sc.zero_math = false;
      sc.ex.held_index_error().reset();
    }
  };

  // An assignment's failure zsh only warns of (a named reference's): its
  // message, and the expansion goes on.
  static Result<void> warned(Result<void> r) {
    if (r or r.error().kind != ErrorKind::Warning) return r;
    if (not r.error().message.empty()) zwarn(r.error());
    return {};
  }

  // ${(A)name=…}: `name` becomes an array, or (hash) an association of
  // the words taken as key/value pairs.
  Result<void> assign_array(const str& name, vec<str> words, bool hash) {
    auto& params = ctx().params;
    // (A): as an assignment `name=(…)`, through a named reference; an
    // association takes the words as key/value pairs (zsh's setaparam).
    if (not hash) {
      if (refuses_array(ctx(), name))
        return s::unexpected(subst_error(name + ": attempt to assign array value to non-array"));
      return warned(params.set_array(name, s::move(words)));
    }
    // (AA): what a named reference stands for (a -u one that finds nothing
    // fails quietly).  A parameter of another type is made an association
    // anew (zsh's sethparam and resetparam), before the words are counted:
    // not a special one (that first), nor a read-only one, nor one a local
    // hides; a placeholder reference too; one side of a tie (typeset -T)
    // unties, the other side going.
    optref<Param> p;
    str target = name;
    if (auto ref = params.lookup_ref(name); ref and ref->get().is_nameref()) {
      auto t = params.assign_target(name);
      if (t.lost) return {};
      target = t.name;
      if (t.param) p = *t.param;
    } else {
      p = params.lookup(name);
    }
    if (p and not p->get().is_hash()) {
      const Param& q = p->get();
      // An unset one: a scalar (RPS1 at the start) is zsh's setaparam on a
      // scalar special; an array ($path after `unset path`) takes the words.
      if (zsh_special_param(&q, q.name)) {
        if (q.is_set())
          return s::unexpected(subst_error(q.name + ": can't change type of a special parameter"));
        if (q.is_array() or (q.handlers and q.handlers->set_array))
          return warned(params.set_array(target, s::move(words)));
        return s::unexpected(subst_error(q.name + ": attempt to assign array value to non-array"));
      }
    } else if (not p and zsh_special(target)) {
      // One jfsh doesn't keep that zsh always has set; or one unset.
      return s::unexpected(subst_error(
          target + (zsh_special_not_kept(target) ? ": can't change type of a special parameter"
                        : ": attempt to assign array value to non-array")));
    }
    if (p and p->get().is_readonly())
      return s::unexpected(subst_error("read-only variable: " + p->get().name));
    if (p and not p->get().is_hash() and p->get().is_set()) {
      Param& q = p->get();
      auto seen = params.lookup_ref(q.name);
      if (not seen or &seen->get() != &q)
        return s::unexpected(subst_error("can't change type of hidden variable: " + q.name));
      if (q.flags & PM_TIED)
        if (auto r = params.untie(q); not r) return s::unexpected(subst_error(r.error().message));
      q.flags = PM_HASH | (q.flags & PM_LOCAL);
      q.base  = 0;
      q.width = 0;
      q.handlers.reset();
      q.set(umap<str, str>{});
    }
    if (not p) {
      if (auto r = warned(params.set_array(target, {})); not r) return r;
      p = params.lookup(target);
      if (not p) return {};
      p->get().set(umap<str, str>{});
    }
    if (words.size() % 2)
      return s::unexpected(subst_error("bad set of key/value pairs for associative array"));
    umap<str, str> h;
    for (s::size_t k = 0; k + 1 < words.size(); k += 2) h[words[k]] = words[k + 1];
    p->get().set(s::move(h));
    return {};
  }

  // (I:expr:): which match, 1 without.
  Result<s::int64_t> nth_match(const ParamFlags& fl) {
    if (fl.nth.empty()) return 1;
    return arith(fl.nth);
  }

  // How zsh's igetmatch looks for a match: its SUB_END (at the end),
  // SUB_LONG, SUB_SUBSTR (anywhere: (S), and ${x/…}) and SUB_GLOBAL flags.
  struct MatchHow {
    bool end = false, longest = false, substr = false, global = false;
  };
  // A match of s[b, e), `b_char` characters into s.
  using HitFn = func<Result<void>(s::size_t b, s::size_t e, s::size_t b_char,
                                  const PatternMatch& pm)>;

  // zsh's igetmatch: finds the match of `pat` in `s` that ${x#pat},
  // ${x%pat} and ${x/pat/…} take (with `global` each one, left to right)
  // and calls `hit` for it.  `nth` is (I:n:).  Matches are tried at
  // character starts only.  False when there is none.  Its quirks are
  // kept: (S) finds an empty match at the end first and reports it at the
  // start (${(SB)x#(#e)} is 1), after it has looked for a shortest match
  // (#e) fails, and in (S)% and % some searches keep the (#s) and the
  // character index of another start.
  static Result<bool> find_match(const str& s, const CompiledPattern& pat, MatchHow how,
                                 s::int64_t nth, bool mb, const HitFn& hit) {
    if (not pat.approximate()) {
      PrefixSearch search;
      return scan_match(s, pat, how, nth, mb, hit, search);
    }
    // With (#aN) a backtracker that gave up anywhere leaves the answer
    // unknown: no match, the calls after it skipped, and `hit` called only
    // once the scan is done.
    struct Hit {
      s::size_t    b, e, k;
      PatternMatch pm;
    };
    vec<Hit> hits;
    PrefixSearch search;
    auto r = scan_match(s, pat, how, nth, mb,
                        [&](s::size_t b, s::size_t e, s::size_t k,
                            const PatternMatch& pm) -> Result<void> {
                          hits.push_back({b, e, k, pm});
                          return {};
                        },
                        search);
    if (search.lost) return false;
    if (not r) return r;
    for (const auto& h : hits)
      if (auto x = hit(h.b, h.e, h.k, h.pm); not x) return s::unexpected(x.error());
    return r;
  }

  // find_match()'s search; `search` is shared by its calls: (#e) off after
  // a shortest search, and whether the backtracker gave up.
  static Result<bool> scan_match(const str& s, const CompiledPattern& pat, MatchHow how,
                                 s::int64_t nth, bool mb, const HitFn& hit,
                                 PrefixSearch& search) {
    Chars cs{s, mb};
    s::size_t size = s.size(), chars = cs.size();
    s::int64_t n = s::max<s::int64_t>(nth, 1);
    PatternMatch pm;
    // Whether the last from() found a shorter match than the first one.
    bool shorter = false;
    // The length of the match from character k: the end zsh's search
    // reaches first, or the shortest, which zsh looks for with (#e) off
    // and (#s) as `notstart` says.
    auto from = [&](s::size_t k, bool notstart = false) {
      s::size_t b = cs.pos(k);
      shorter = false;
      search.notstart = false;
      // With the same flags as the search for the end zsh's reaches first,
      // the shortest one exists where that does and ends no later: without
      // groups to take from the first, it answers alone.
      auto cut_search = [&] {
        PrefixSearch cut = search;
        cut.notstart = notstart;
        cut.notend   = true;
        return cut;
      };
      if (not how.longest and search.notend and not notstart and not pat.backrefs()
          and pat.ordered_ends()) {
        PrefixSearch cut = cut_search();
        return pat.match_prefix(s, b, false, &pm, &cut);
      }
      s::size_t len = pat.match_prefix(s, b, true, &pm, &search);
      if (len == str::npos or how.longest or len == 0) return len;
      PatternMatch shortest;
      PrefixSearch cut = cut_search();
      cut.below = b + len;
      s::size_t min = pat.match_prefix(s, b, false, &shortest, &cut);
      search.notend  = true;
      search.gave_up = cut.gave_up;
      search.lost    = cut.lost;
      if (min == str::npos or min >= len) return len;
      pm = s::move(shortest);
      shorter = true;
      return min;
    };
    // The first start from byte b before `until`, or with `last` the last,
    // from which there is a match (to the end with `whole`), npos when none.
    auto first_start = [&](s::size_t b, s::size_t until, bool whole, bool last) {
      return pat.find_start(s, b, until, whole, last, search, whole ? &pm : nullptr);
    };
    auto empty_at_end = [&] {
      search.notstart = false;
      return pat.match_prefix(s, size, true, &pm, &search) == 0;
    };
    auto found = [&](s::size_t b, s::size_t e, s::size_t k) -> Result<bool> {
      if (search.lost) return false;
      if (auto r = hit(b, e, k, pm); not r) return s::unexpected(r.error());
      return true;
    };
    auto whole = [&](s::size_t b, PatternMatch* info) {
      return pat.matches(s, b, size, info, search);
    };
    if (not how.end and not how.substr) {
      s::size_t len = from(0);
      if (len == str::npos) return false;
      return found(0, len, 0);
    }
    if (not how.substr) {
      // Anchored at the end: the shortest is from the last start that
      // matches, the longest from the first.
      if (not how.longest) {
        // zsh gives its tries at the end the byte length as the index.
        if (whole(size, &pm) and --n == 0) return found(size, size, size);
        if (s::size_t b = first_start(0, size, true, true); b != str::npos)
          return found(b, size, cs.index(b));
        // zsh tries the empty match at the end again with the (#s) of the
        // last start, so on one character (#s) matches there.
        bool at_start = chars <= 1;
        if (search.lost) return false;
        if (at_start ? pat.matches(strv(s).substr(size), &pm) : whole(size, &pm))
          return found(size, size, chars);
        return false;
      }
      s::size_t b = first_start(0, size + 1, true, false);
      if (b == str::npos) return false;
      return found(b, size, cs.index(b));
    }
    if (how.end) {
      // (S)% and (S)%%: the nth start from the end that has a match, or
      // with fewer the last one.
      if (empty_at_end() and --n == 0) return found(size, size, size);
      opt<s::size_t> last, nth_last;
      s::int64_t count = 0;
      for (s::size_t until = size; not search.lost;) {
        s::size_t b = first_start(0, until, false, true);
        if (b == str::npos) break;
        s::size_t k = cs.index(b);
        if (not last) last = k;
        if (++count == n) {
          nth_last = k;
          break;
        }
        until = b;
      }
      if (last) {
        // zsh's shortest search here keeps the (#s) and the character
        // index of the last start it tried: the match, when a second pass
        // found the nth, else the end.
        s::size_t k = nth_last.value_or(*last);
        bool second = n > 1 and nth_last;
        s::size_t len = from(k, (second ? k : chars - 1) != 0);
        return found(cs.pos(k), cs.pos(k) + len, shorter and not second ? chars : k);
      }
      if (how.longest and empty_at_end() and --n == 0) return found(size, size, size);
      return false;
    }
    if (not how.longest and not how.global and empty_at_end() and --n == 0)
      return found(0, 0, 0);
    bool any = false, matched = false;
    s::size_t k = 0;
    do {
      matched = false;
      for (int missed = 0; k <= chars and not search.lost;) {
        s::size_t len = from(k);
        if (len != str::npos) {
          missed = 0;
          s::size_t b = cs.pos(k), mpos = b + len;
          if (--n == 0 or (n <= 0 and how.global)) {
            if (auto r = found(b, mpos, k); not r) return r;
            any = true;
            // After an empty match the character there is kept.
            if (len == 0 and k < chars) mpos = cs.pos(k + 1);
          }
          if (not how.global) {
            if (n > 0) {
              ++k;
              continue;
            }
            return true;
          }
          matched = true;
          if (k == chars) break;
          while (k < chars and cs.pos(k) < mpos) ++k;
          break;
        }
        if (k == chars) break;
        // After a few starts without a match (each a short run, mostly),
        // the next one with a match is found at once.
        if (++missed < 8) {
          ++k;
          continue;
        }
        s::size_t b = first_start(cs.pos(k + 1), size + 1, false, false);
        if (b == str::npos) break;
        k = cs.index(b);
      }
    } while (matched and k < chars and not search.lost);
    if (search.lost) return false;
    if (how.longest and not how.global and empty_at_end() and --n == 0) return found(0, 0, 0);
    return any;
  }

  // zsh's getmatch for ${x#pat} ${x##pat} ${x%pat} ${x%%pat}: the match,
  // anchored at the start (or, for `end`, the end) or with (S) anywhere;
  // then what the flags ask for: (M) the match, (R) the rest (the
  // default), (B) (E) (N) its start, end and length.  No match is an
  // empty one at the start.  (B) (E) (N) count characters.  `hit`, when
  // given, is called for the match.
  static str get_match(const str& s, const CompiledPattern& pat, bool end, bool longest,
                       const ParamFlags& fl, s::int64_t nth, bool multibyte,
                       const HitFn* hit = nullptr) {
    Chars cs{s, multibyte};
    s::size_t n = cs.size(), mb = 0, me = 0;
    MatchHow how;
    how.end     = end;
    how.longest = longest;
    how.substr  = fl.m_substr;
    (void)find_match(s, pat, how, nth, multibyte,
                     [&](s::size_t b, s::size_t e, s::size_t b_char,
                         const PatternMatch& pm) -> Result<void> {
                       mb = b;
                       me = e;
                       if (hit) return (*hit)(b, e, b_char, pm);
                       return {};
                     });
    // As zsh's get_match_ret, the parts asked for are separated by a
    // space even when empty.
    str out;
    bool any = false;
    auto part = [&](strv t) {
      if (any) out += ' ';
      out += t;
      any = true;
    };
    bool rest = fl.m_rest or not (fl.match_mode or fl.m_begin or fl.m_end or fl.m_len);
    if (fl.match_mode) part(strv(s).substr(mb, me - mb));
    if (rest) part(s.substr(0, mb) + s.substr(me));
    // The character a byte offset falls in.
    auto char_at = [&](s::size_t off) {
      s::size_t k = 0;
      while (k < n and cs.pos(k + 1) <= off) ++k;
      return off >= s.size() ? n : k;
    };
    if (fl.m_begin) part(s::to_string(char_at(mb) + 1));
    if (fl.m_end) part(s::to_string(char_at(me) + 1));
    if (fl.m_len) part(s::to_string(char_at(me) - char_at(mb)));
    return out;
  }

  // The replacement for a match of s[b, b + len), `b_char` characters into
  // s, whose backreferences are in the PatternMatch.
  using ReplaceFn = func<Result<str>(s::size_t, s::size_t, s::size_t, const PatternMatch&)>;

  // zsh's igetmatch for ${x/pat/r}: `anchor` is 'w' (the whole value),
  // '#' (the start), '%' (the end) or 0 (anywhere); `shortest` is (S),
  // `nth` (I:n:) skips the matches before it.
  static Result<str> substitute(const str& s, const CompiledPattern& pat, bool global,
                                char anchor, bool shortest, s::int64_t nth, bool mb,
                                const ReplaceFn& repl) {
    if (anchor == 'w') {
      PatternMatch pm;
      if (not pat.matches(s, &pm)) return s;
      return repl(0, s.size(), 0, pm);
    }
    MatchHow how;
    how.longest = not shortest;
    how.global  = global;
    how.end     = anchor == '%';
    how.substr  = anchor == 0;
    str out;
    s::size_t done = 0;
    auto r = find_match(s, pat, how, nth, mb,
                        [&](s::size_t b, s::size_t e, s::size_t b_char,
                            const PatternMatch& pm) -> Result<void> {
                          auto t = repl(b, e - b, b_char, pm);
                          if (not t) return s::unexpected(t.error());
                          out.append(s, done, b - done);
                          out += *t;
                          done = e;
                          return {};
                        });
    if (not r) return s::unexpected(r.error());
    if (not *r) return s;
    out.append(s, done);
    return out;
  }

  // The replacement text of ${x/pat/repl}, expanded.  In double quotes it
  // is read as double-quoted text (the pattern is not, so `"${x#*/}"`
  // still matches); unquoted, a leading `~` expands: ${x/b/~} gives a$HOME…
  Result<str> replacement(strv text, bool dq) {
    if (dq) return expand_scalar(text, Mode::Scalar, dq, true);
    Scan sub{ex, Mode::Scalar};
    sub.singsub = true;
    str written;
    if (text.starts_with("=(")) {
      written = text;
      if (auto r = equals_procsubst(written); not r) return s::unexpected(r.error());
      text = written;
    }
    if (auto r = sub.scan(text); not r) return s::unexpected(r.error());
    sub.first_word();
    Field all;
    for (s::size_t k = 0; k < sub.fields.size(); ++k) {
      if (k) all.put(' ', true);
      all.append(sub.fields[k]);
    }
    if (auto r = tilde_expand(all, ctx()); not r) return s::unexpected(r.error());
    return s::move(all.text);
  }

  // substitute() for a pattern with (#b) or (#m): $match … are set to
  // each match before `repl_text` is expanded for it.
  Result<str> replace_each(const str& s, const CompiledPattern& pat, strv repl_text, bool dq,
                           bool global, char anchor, bool shortest, s::int64_t nth) {
    bool ksh = opts().get(OPT_KSH_ARRAYS);
    return substitute(s, pat, global, anchor, shortest, nth, opts().multibyte(),
                      [&](s::size_t b, s::size_t len, s::size_t b_char,
                          const PatternMatch& pm) -> Result<str> {
                        set_match_params(ctx().params, pat, s, b, len, pm, ksh, b_char);
                        return replacement(repl_text, dq);
                      });
  }

  // substitute() with a fixed replacement.
  static str replace(const str& s, const CompiledPattern& pat,
                     const str& repl, bool global, char anchor, bool mb,
                     bool shortest = false, s::int64_t nth = 1) {
    auto r = substitute(s, pat, global, anchor, shortest, nth, mb,
                        [&](s::size_t, s::size_t, s::size_t, const PatternMatch&) -> Result<str> {
                          return repl;
                        });
    return r ? *r : s;
  }

  // Whether `t` is nothing but ${…} expansions one after another.
  static bool only_braces(strv t) {
    s::size_t k = 0;
    while (k + 1 < t.size() and t[k] == '$' and t[k + 1] == '{') {
      s::size_t e = find_close(t, k + 1);
      if (e == strv::npos) return false;
      k = e + 1;
    }
    return k == t.size() and not t.empty();
  }

  // ${…}: `t` is the text between the braces.
  Result<void> param(strv t, bool dq) {
    s::size_t from_field = fields.size() - 1, from_char = fields.back().text.size();
    str mask;
    auto r = param_put(t, dq, mask);
    if (r and not mask.empty()) reactivate(from_field, from_char, mask);
    return r;
  }

  // An operand's tokens (see Value) are active again in the word: the
  // characters appended since fields[from_field][from_char] are its text,
  // its elements one after another; an `~` or `=` stays where it was (case
  // flags keep the number of characters, not always of bytes).  Text laid
  // out otherwise (joined) gets all its `~` and `=` back only when all of
  // the operand's were tokens.
  [[gnu::noinline]] void reactivate(s::size_t from_field, s::size_t from_char, const str& mask) {
    vec<s::pair<s::size_t, s::size_t>> at;   // (field, char) of each one
    for (s::size_t k = from_field; k < fields.size(); ++k)
      for (s::size_t c = k == from_field ? from_char : 0; c < fields[k].text.size(); ++c)
        if (not continuation_byte(fields[k].text[c])) at.emplace_back(k, c);
    bool aligned = at.size() == mask.size();
    if (not aligned and mask.find('0') != str::npos) return;
    for (s::size_t i = 0; i < at.size(); ++i) {
      auto [k, c] = at[i];
      char ch = fields[k].text[c];
      if ((ch == '~' or ch == '=') and (not aligned or mask[i] == '1')) fields[k].lit[c] = false;
    }
  }

  // `v`'s elements as words, for a split that has to tell its Nulargs.
  [[gnu::noinline]] void marks_of_elements(Value& v, bool lit) {
    v.words.clear();
    for (s::size_t k = 0; k < v.arr.size(); ++k) {
      v.words.emplace_back();
      v.words.back().put(strv(v.arr[k]), lit, opts().get(OPT_SHGLOB));
      v.words.back().quoted = v.nul_at(k);
    }
    v.unquoted_words = true;
  }

  // The words of an operand, split (out of param_put, whose frame each
  // nested ${…} pays).
  [[gnu::noinline]] void put_split_words(const Value& v, s::uint8_t glob) {
    // ${=x:-word}, or SH_WORD_SPLIT: the operand's words split at their
    // unquoted IFS characters (an expansion's value was split when the
    // operand was scanned); each piece keeps its quoting and pattern
    // characters, so `a\ b` stays one word and `a*` still globs.
    str sep = ifs();
    bool first = true;
    if (v.words_from_value or v.unquoted_words) {
      // Words made from a value split as the value would: joined with
      // $IFS's first character, then zsh's spacesplit; the marks only
      // say what globs.
      // With $IFS empty an array's words stay apart (zsh's nojoin).
      if (v.array and sep.empty()) {
        for (s::size_t k = 0; k < v.words.size(); ++k) {
          if (k) new_field(false);
          if (v.nul_at(k)) mark_quoted();
          put_word(v.words[k], 0, v.words[k].text.size(), glob == 2);
        }
        return;
      }
      Field joined;
      for (s::size_t k = 0; k < v.words.size(); ++k) {
        if (k) joined.put(ifs_first(), true);
        joined.append(v.words[k], 0, v.words[k].text.size());
        // (A quoted empty word is text to zsh's split, its Nularg.)
        if (v.array and v.nul_at(k)) joined.put(NUL_WORD, true);
      }
      bool nuls = not v.nul_elems.empty();
      for (auto& p : ifs_pieces(joined.text, sep, opts().get(OPT_MULTIBYTE))) {
        if (not first) new_field(false);
        first = false;
        if (p.keep and p.text.empty() and not v.nul_gone) mark_quoted();
        if (nuls and p.text == strv(&NUL_WORD, 1)) {
          mark_quoted();
          continue;
        }
        put_word(joined, p.at, p.at + p.text.size(), glob == 2);
      }
      return;
    }
    bool mb = opts().get(OPT_MULTIBYTE);
    for (auto& wd : v.words) {
      s::size_t n = wd.text.size(), k = 0;
      FieldSeps is_sep{wd, sep, mb, operand_text()};
      auto emit = [&](s::size_t from, s::size_t to, bool quoted) {
        if (not first) new_field(quoted);
        if (quoted) mark_quoted();
        put_word(wd, from, to, glob == 2);
        first = false;
      };
      // A quoted string that began at q belongs to the piece [from, to]
      // around it; one inside a run of separators is an empty word.
      auto quoted_in = [&](s::size_t from, s::size_t to) {
        return s::any_of(wd.qmarks.begin(), wd.qmarks.end(),
                         [&](s::size_t q) { return q >= from and q <= to; });
      };
      // IFS whitespace at the operand's start, or separators at its end,
      // cut it from the text beside it: `x${:- foo }y` is three words
      // (zsh's MULTSUB_WS_AT_START and _AT_END).  Not where a quoted
      // empty string is: that one stays with the text (`x${:-"" a}`).
      auto qmark_at = [&](s::size_t q) {
        return s::find(wd.qmarks.begin(), wd.qmarks.end(), q) != wd.qmarks.end();
      };
      if (first and n > 0 and is_sep(0) and strv(" \t\n").find(wd.text[0]) != strv::npos
          and not qmark_at(0))
        emit(0, 0, false);
      bool any = false;
      while (k < n or (not any and k == n)) {
        s::size_t run = k;
        while (k < n and is_sep(k)) ++k;
        // Empty quoted words inside the separators [run, k).
        s::size_t last = str::npos;
        for (s::size_t q : wd.qmarks)
          if (q != last and (q > run or (q == run and run == 0))
              and (q < k or (q == k and k == n))) {
            emit(q, q, true);
            any = true;
            last = q;
          }
        if (k >= n) break;
        s::size_t e = k;
        while (e < n and not is_sep(e)) ++e;
        emit(k, e, wd.quoted and quoted_in(k, e));
        any = true;
        k = e;
      }
      if (not any and wd.quoted) {   // a quoted empty word stays
        emit(0, 0, true);
      }
      if (&wd == &v.words.back() and n > 0 and is_sep(n - 1) and not qmark_at(n))
        new_field(false);
    }
  }

  Result<void> param_put(strv t, bool dq, str& mask) {
    // After a failed autoload the rest of the word's substitutions give
    // nothing (zsh's paramsubst returns at errflag).
    if (ctx().lookup_failing()) return {};
    // At the top of the `=` operand of a result that is to be split, zsh
    // (PREFORK_SINGLE) also skips (s) and (f).
    param_name = names_asked;
    names_param = false;
    auto r = param_value(t, dq, mode != Mode::Word or no_eq_split);
    param_name = false;
    if (r ? r->param_name : names_param) name_given = true;
    if (not r) return s::unexpected(r.error());
    const Value& v = r->v;
    if (dq) {
      bool lone = v.lone_element and not v.has_nul()
              and (v.array ? v.arr.size() == 1 and v.arr[0].empty() : v.scalar.empty());
      if (lone) dq_lone = true;
      else      dq_other = true;
    }
    // (SH_WORD_SPLIT splits nothing in double quotes.)
    bool list = v.array_forced or (dq and v.no_word and v.scalar.empty())
             or (v.array and not v.one_piece and (dq ? r->keep_separate : not r->split));
    // (A split to come makes one too, where it leaves several pieces: only
    // an operand or a quoted subject asks.)
    if (r->split and not dq and not top and not v.words_current())
      list = splits_up(v.array ? join_words(v.arr, ifs_first()) : v.scalar);
    // A cut at the start or end of an operand.  (Quoted text of an assignment
    // gets a separator there; a subscript's, nothing.)
    auto cut = [&](bool at_start) {
      if (mode == Mode::Word) new_field(dq and not brace_dq);
      // (A command line's assignment: words of an array, Expander::scalar.)
      else if (assign_words and dq) new_field(true);
      else if (not dq or singsub) new_field(at_start);   // (zsh has no word at the end of the text)
      else if (mode != Mode::Subscript) put(ifs_first(), true);
    };
    bool ws_end = v.ws_end;
    // (Nothing before it in a word that stays one, nothing to cut; nor in a
    // word that began in these quotes, `"${=u:-a }${=u:- b}"`.)
    bool at_cut = dq and cur().text.empty() and fields.size() != dq_fields;
    if (v.ws_start and not at_cut
        and ((dq and not singsub) or mode == Mode::Word or fields.size() > 1
             or not cur().text.empty() or cur().quoted))
      cut(true);
    // (Out of the frame: see value_seps_text.)
    if (seps_written and not dq and r->glob != 0 and not r->rc_expand) {
      value_seps_text(*r, mask);
    } else {
      put_value(*r, dq, mask);
    }
    list_landed = list;
    if (ws_end) cut(false);
    return {};
  }

  // put_value() of an operand's value that GLOB_SUBST or ${~…} makes active,
  // where the operand is split later (seps_written): its $IFS characters
  // stay text, as no pattern needs them.
  [[gnu::noinline]] void value_seps_text(ParamResult& r, str& mask) {
    s::size_t f0 = fields.size() - 1, c0 = cur().text.size();
    put_value(r, false, mask);
    str sep = ifs();
    bool mb = opts().get(OPT_MULTIBYTE);
    for (s::size_t f = f0; f < fields.size(); ++f) {
      Field& fd = fields[f];
      for (s::size_t k = f == f0 ? c0 : 0; k < fd.text.size();) {
        s::size_t len = char_len_at(fd.text, k, mb);
        if (not fd.lit[k] and TOKEN_CHARS.find(fd.text[k]) == strv::npos
            and ifs_char(fd.text, k, len, sep, mb))
          for (s::size_t q = k; q < k + len; ++q) fd.lit[q] = true;
        k += len;
      }
    }
  }

  // The one word of `v` where a :s replacement's code in it was not expanded.
  // In an operand's text, or a quoted subject's, it is for the ${…} that text
  // is in to expand; in a word it is text, but for the brackets of a `$(…)` or
  // `$[…]`, which glob in double quotes too, as zsh's tokens do.  In an
  // expression its `$` is zsh's token still, an error there.  False where the
  // value goes in as any other.
  [[gnu::noinline]] bool put_code(Value& v, bool dq, bool glob) {
    bool kept = keeps_tokens or brace_dq;
    if (not kept)
      for (auto& w : v.words)
        for (s::size_t k = 0; k < w.text.size(); ++k) {
          if (not code_at(w, k)) continue;
          if (mode == Mode::Arith) {
            w.text[k] = '\x85';
            w.lit[k] = true;
            continue;
          }
          s::size_t e = is_math(w, k) ? code_end(w, k) : k;
          if (e == NONE) e = w.text.size() - 1;
          for (; k <= e; ++k) w.lit[k] = true;
          --k;
        }
    if (not kept and not dq and mode != Mode::Arith) return false;
    for (s::size_t k = 0; k < v.words.size(); ++k) {
      if (k) new_field(dq);
      put_word(v.words[k], 0, v.words[k].text.size(), glob and not dq);
    }
    return true;
  }

  // param_put()'s value laid out in the fields (out of line: param_put's
  // frame is one each nested ${…} costs).
  [[gnu::noinline]] void put_value(ParamResult& r, bool dq, str& mask) {
    auto& [v, keep_separate, split, glob, rc_expand, named, indirect] = r;
    (void)indirect;
    if (v.live_sep) live_sep_seen = true;
    if (v.bare_tokens and keeps_tokens) bare_tokens_seen = true;
    else if (v.bare_tokens and not in_pattern) escape_bare(v);
    if (v.subst_code) subst_code_seen = true;
    if (v.subst_esc) subst_esc_seen = true;
    if (v.subst_cut) subst_cut_seen = true;
    (void)named;
    if (v.assign_tokens and not dq) mask = v.token_mask;
    if (has_code(v) and put_code(v, dq, glob != 0)) return;
    if (mode != Mode::Word) {
      // Only a pattern (`case`, `[[ = ]]`) looks at what is literal: there
      // ${~x} and GLOB_SUBST make the value's characters active.
      bool literal = not glob_values and (dq or not glob);
      if (not v.array and v.words_current()) {
        // The characters a (~j) separator made active stay so, in double
        // quotes too.
        put_word(v.words[0], 0, v.words[0].text.size(), not literal);
        return;
      }
      if (v.array) {
        put(join_words(v.arr, ifs_first()), literal);
      } else {
        put(v.scalar, literal);
      }
      return;
    }
    if (dq) {
      if (v.array and keep_separate and rc_expand) {
        // (A split's empty pieces go from an operand's words, as below.)
        bool pieces = brace_dq and v.dq_pieces;
        if (pieces) marks_of_elements(v, true);
        rc_splice(v.arr, true, pieces ? &v.words : nullptr);
        if (not pieces) mark_quoted();
      } else if (v.array and keep_separate) {
        if (v.arr.empty()) cur().empty_at = true;
        // (An empty one is a word of an operand's, as below; a split's piece
        // only where a separator made it.)
        bool pieces = brace_dq and v.dq_pieces;
        for (s::size_t k = 0; k < v.arr.size(); ++k) {
          bool word = not (pieces or v.lone_element) or v.nul_at(k);
          if (k) new_field(word);
          else if (brace_dq and word and v.arr[0].empty()) mark_quoted();
          put(v.arr[k], true);
        }
      } else {
        // (An empty one in an operand's word is its Nularg.)
        if (brace_dq and not v.array and v.scalar.empty() and not v.lone_element) mark_quoted();
        put(v.array ? join_words(v.arr, ifs_first()) : v.scalar, true);
      }
      return;
    }
    bool lit = not glob;
    // GLOB_SUBST makes all the text active at the end (zsh's shtokenize),
    // a nested operand's quoted characters too, and what a :s left (an
    // operand of this level's own turned it off).
    if (glob == 1) glob = 2;
    // A split of nothing (an empty scalar, or an array joined to one) is
    // one empty scalar, as zsh's sepsplit of "" clears isarr: an (A)
    // operand's empty word (`${=x}`, `$f` under SH_WORD_SPLIT).
    // (With $IFS empty an empty array isn't joined: zsh's nojoin.)
    if (split
        and (v.array ? (v.arr.size() == 1 and v.arr[0].empty())
                           or (v.arr.empty() and not ifs().empty())
                     : v.scalar.empty())
        and (v.unquoted_words or not v.words_current())) {
      split = false;
      v.make_scalar({});
      v.words.clear();
      v.no_word = false;
    }
    // An array or a split value marks the fields it lands in, and so does
    // an operand's value that was no word (`${s:-$e}`).
    Landed landed{*this, v.array or split or v.no_word};
    // ${x:-word}: the operand's own words, so `*` in `word` still globs.
    // ${^z:=…} under SH_WORD_SPLIT, ${^=v}: a scalar value that splits
    // into words makes their product (an operand's own words, and a value
    // with no words, stay as before).
    if (rc_expand and not v.array and split and not v.words_current()) {
      // Every piece, the empty ones that leading or trailing IFS
      // whitespace leaves included, as zsh keeps them under ${^…}.
      vec<str> parts;
      for (auto& p : ifs_pieces(v.scalar, ifs(), opts().get(OPT_MULTIBYTE)))
        parts.push_back(s::move(p.text));
      if (not parts.empty()) {
        rc_splice(parts, lit);
        return;
      }
    }
    rc_expand = rc_expand and v.array;
    // A :s result's marks count only in a word as written: inside an
    // operand it is text (as in main; an outer split there cuts zsh's
    // tokens apart where jfsh would not).
    if (v.words_from_value and not top) v.words.clear();
    if (not rc_expand and split and v.words_current()) {
      put_split_words(v, glob);
      return;
    }
    if (not rc_expand and v.words_current()) {
      if (v.words.size() > fields.size()) fields.reserve(fields.size() + v.words.size());
      for (s::size_t k = 0; k < v.words.size(); ++k) {
        if (k) new_field(v.words[k].quoted);
        if (v.words[k].quoted or (v.array ? v.nul_at(k) : v.has_nul())) mark_quoted();
        // ${~x:-word} makes the word's characters pattern syntax; its
        // braces and commas stay as written.
        put_word(v.words[k], 0, v.words[k].text.size(), glob == 2);
      }
      return;
    }
    // zsh joins the elements, then splits the result; with $IFS set and
    // empty it keeps them apart (paramsubst's nojoin).
    if (v.array and split and not rc_expand and not ifs().empty()) {
      if (v.has_nul()) {
        marks_of_elements(v, lit);
        put_split_words(v, glob);
        return;
      }
      splice_split(join_words(v.arr, ifs_first()), lit, v.nul_gone);
      return;
    }
    if (v.array and no_eq_split) {
      // Inside the `=` operand of a result that is to be split (zsh's
      // PREFORK_SINGLE) an array is its elements joined, empty ones
      // included, with no ${^…} product.
      put(strv(join_words(v.arr, ifs_first())), lit);
      return;
    }
    if (v.array) {
      // Empty elements stay: one glued to text is part of a word, and an
      // empty word on its own goes away later.
      vec<str> parts = v.arr;
      if (split) {
        str sep = ifs();
        vec<str> words;
        for (auto& e : parts)
          for (auto& w : ifs_split(e, sep, opts().get(OPT_MULTIBYTE))) words.push_back(w);
        parts = s::move(words);
      }
      if (rc_expand) {
        bool marked = not split and (v.words_current() or v.has_nul());
        if (marked and not v.words_current()) marks_of_elements(v, lit);
        for (s::size_t k = 0; marked and k < v.arr.size(); ++k)
          if (v.nul_at(k)) v.words[k].quoted = true;
        rc_splice(parts, lit, marked ? &v.words : nullptr);
      } else if (not split and v.nul_elems.size() == parts.size()) {
        for (s::size_t k = 0; k < parts.size(); ++k) {
          if (k) new_field(false);
          if (v.nul_at(k)) mark_quoted();
          put(parts[k], lit);
        }
      } else {
        splice(parts, lit, false);
      }
      return;
    }
    if (split) {
      splice_split(v.scalar, lit, v.nul_gone);
    } else {
      if (not v.no_word) cur().array_landed = false;
      if (v.has_nul()) mark_quoted();
      put(v.scalar, lit);
    }
  }
  // `single`: the outermost ${…} of a word that stays one word (an
  // assignment, a here-string, a pattern), where zsh does no splitting.
  // Where the name and its subscripts end in `ref`, a (P) name's text:
  // there the operators, if any, begin.  `wide`: OptionState::wide_idents().
  static s::size_t name_part_end(strv ref, bool wide) {
    s::size_t op = 0;
    if (not ref.empty() and is_special_param(ref[0])
        and not s::isdigit(static_cast<unsigned char>(ref[0])))
      op = 1;
    else
      op = ident_end(ref, 0, wide);
    while (op < ref.size() and ref[op] == '[') {
      s::size_t close = find_close(ref, op);
      if (close == strv::npos) break;
      op = close + 1;
    }
    return op;
  }

  // Whether a subscript of the name in `ref` holds a `$` or backquote:
  // code that a value would run.
  static bool code_in_subscript(strv ref, bool wide) {
    strv name = ref.substr(0, name_part_end(ref, wide));
    return name.find_first_of("$`") != strv::npos;
  }

  // The text ${${(P)n}…} goes on with for n's value, as zsh's paramsubst
  // reads it after the name.  The value is data, not code (zsh's is
  // untokenized): in its subscripts quotes are text, as in any subscript,
  // and so are backslashes (`h["k"]` is the key `"k"`), but for a `\]`,
  // which zsh's getindex skips; after them its `$`, backquotes, quotes,
  // backslashes and `}` are text too, and its pattern characters stay
  // active.  (A `$` or backquote in a subscript never gets here:
  // code_in_subscript().)
  // `op`: where the name and its subscripts end in `ref`.
  static str name_as_text(strv ref, s::size_t op) {
    str out;
    for (s::size_t k = 0; k < ref.size(); ++k) {
      char c = ref[k];
      bool in_name = k < op;
      if (in_name and c == '\\' and k + 1 < op and ref[k + 1] == ']') {
        out += "\\]";
        ++k;
        continue;
      }
      if (c == '\\' or (not in_name and strv("'\"$`}").find(c) != strv::npos)) out += '\\';
      out += c;
    }
    return out;
  }

  // ${${(P)n}…}: the text the outer ${…} goes on with for the name `ref`
  // gave, in `rebuilt` (and `t`, which then views it); `name_end` and
  // `absent` as param_value_at() keeps them.  True when there is a name
  // to read (else nothing is set).  Kept out of param_value_at(), whose
  // frame each nested ${…} costs.
  [[gnu::noinline]] Result<bool> read_name(strv ref, strv& t, s::size_t i, s::size_t e,
                                           str& rebuilt, s::size_t& name_end,
                                           bool& absent_name) {
    // No name: nothing is set (zsh's fetchvalue finds none).  A `$` or
    // backquote in a subscript there would run code from a value: none
    // is set, as with ${(P)n} (indirect()).
    bool wide = opts().wide_idents();
    if (not ref.empty() and not code_in_subscript(ref, wide)) {
      // zsh's fetchvalue reads a name, a number or a special there.
      // Without wide identifiers one with a letter past ASCII is none
      // at all (the value starts with `[`): `absent`, its subscripts
      // read to no value.
      s::size_t k = 0;
      bool absent = false;
      if (is_special_param(ref[0]) and not s::isdigit(static_cast<unsigned char>(ref[0]))) {
        k = 1;
      } else {
        while (k < ref.size()) {
          auto c = static_cast<unsigned char>(ref[k]);
          if (c < 0x80 or wide) {
            s::size_t end = ident_end(ref, k, wide);
            if (end > k) {
              k = end;
              continue;
            }
            if (c < 0x80) break;
          }
          s::size_t len = 1;
          char32_t w = utf8_decode(ref, k, len);
          if (len < 2 or not ::iswalnum(static_cast<wint_t>(w)))
            return s::unexpected(subst_error("bad substitution"));
          absent = true;
          k += len;
        }
        absent = absent or k == 0;
      }
      strv outer_rest = t.substr(e);
      s::size_t op = k;
      if (absent) {
        auto skip_subscripts = [](strv x, s::size_t& j) {
          while (j < x.size() and x[j] == '[') {
            s::size_t close = find_close(x, j);
            if (close == strv::npos) return false;
            j = close + 1;
          }
          return true;
        };
        if (not skip_subscripts(ref, op))
          return s::unexpected(subst_error("invalid subscript"));
        if (op == ref.size()) {
          s::size_t j = 0;
          if (not skip_subscripts(outer_rest, j))
            return s::unexpected(subst_error("invalid subscript"));
          outer_rest.remove_prefix(j);
        }
        absent_name = true;
      } else {
        op = name_part_end(ref, wide);
      }
      // A `}` where an operator would be read, after the name and
      // its subscripts, ends the substitution, the rest and all
      // (zsh's paramsubst stops there); elsewhere it is text.
      bool ended = op < ref.size() and ref[op] == '}';
      strv kept = absent ? strv(ref).substr(op) : strv(ref);
      if (ended) kept = absent ? strv{} : strv(ref).substr(0, op);
      str text = name_as_text(kept, absent ? 0 : op);
      name_end = i + text.size();
      rebuilt = str(t.substr(0, i)) + text + str(ended ? strv{} : outer_rest);
      t = rebuilt;
      return true;
    }
    return false;
  }

  // (j): the array `v` joined; with (~j) its words marked, only the
  // separator's characters active, as any value's (not ( ) | < under
  // SH_GLOB), nor with `literal_sep`.  (Out of param_value_at(), whose
  // frame each nested ${…} costs, as the helpers below.)
  [[gnu::noinline]] void join_value(Value& v, const ParamFlags& fl, bool literal_sep = false) {
    str joined;
    Field marked;
    bool nul = v.arr.size() == 1 and v.nul_at(0);
    v.show_nuls(fl.join_sep);
    // An operand's words joined keep their marks (`${(j:,:)u:-a* b?}`
    // globs `a*,b?`).
    bool words = v.words_current();
    for (s::size_t k = 0; k < v.arr.size(); ++k) {
      if (k) {
        joined += fl.join_sep;
        if (fl.tok_join or words)
          marked.put(strv(fl.join_sep), not fl.tok_join or literal_sep,
                     opts().get(OPT_SHGLOB));
      }
      joined += v.arr[k];
      if (words)            marked.append(v.words[k]);
      else if (fl.tok_join) marked.put(v.arr[k], true);
    }
    bool from_value = v.words_from_value;
    bool several = v.arr.size() > 1;
    v.ws_start = v.ws_end = false;   // (zsh's ms_flags = 0)
    // One quoted empty word is still a word.
    marked.quoted = words and v.words.size() == 1 and (v.words[0].quoted or nul);
    v.array_forced = false;
    v.make_scalar(joined);
    v.nul_scalar = nul;
    if (fl.tok_join and not literal_sep and several and has_token(fl.join_sep))
      v.live_sep = true;
    if (fl.tok_join or words) {
      v.words = {s::move(marked)};
      v.words_from_value = from_value or not words;
    } else {
      v.words.clear();
    }
  }

  // (U), (L), (C) on `v`.  Words with their characters marked ((~j)'s
  // separators) are mapped too, keeping the marks where the bytes keep
  // their places.
  [[gnu::noinline]] void map_value_case(Value& v, const ParamFlags& fl) {
    char how = fl.upper ? 'U' : fl.lower ? 'L' : 'C';
    bool mb = opts().multibyte();
    bool marked = v.words_current();
    each(v, [&](const str& s) { return map_case(s, how, mb); });
    if (not marked) return;
    for (auto& w : v.words) {
      str mapped = map_case(w.text, how, mb);
      if (mapped.size() != w.text.size()) {
        v.words.clear();
        return;
      }
      w.text = s::move(mapped);
    }
  }

  // ${(P)${…}[k]}: `v`, the inner value, becomes the parameter it names
  // (`label` that name).  The subscript then goes with the value, not the
  // parameter: an association's is one of its values as an array's (zsh
  // fetches it with no subscript).  Kept out of param_value_at(), whose
  // frame each nested ${…} costs.
  [[gnu::noinline]] Result<void> deref_nested(Value& v, const ParamFlags& fl, ParamResult& res,
                                              str& label) {
    str ref = v.array ? (v.arr.empty() ? str{} : v.arr[0]) : v.scalar;
    str name;
    auto r = indirect(ref, fl, name, res);
    if (not r) return s::unexpected(r.error());
    v = s::move(*r);
    label = s::move(ref);
    return {};
  }

  Result<ParamResult> param_value(strv t, bool dq, bool single = false) {
    // Nested ${…} past what the stack holds fails instead of crashing.
    if (stack_low()) return too_deep();
    return param_value_at(t, dq, single);
  }
  // (Out of line, so that the error is not in the frames of param_value's
  // callers, where it is inlined.)
  [[gnu::noinline, gnu::cold]] static Result<ParamResult> too_deep() {
    return s::unexpected(subst_error("substitutions nested too deeply"));
  }

  // What param_value_at() has read of a ${…} (its flags, prefix
  // operators and subject) for param_rest() to go on with.
  struct ParamHead {
    ParamFlags fl;
    Value      v;
    str        rebuilt;               // ${${(P)n}[k]} read as ${name[k]}
    str        inner_name;            // the name an inner (P) gave
    s::size_t  i        = 0;          // how far the text is read
    s::size_t  name_end = 0;          // … where n's value ends in it
    s::uint8_t glob     = 0;          // see ParamResult
    bool name_mode      = false;      // asked for a name (param_name)
    bool nested_split   = false;      // (split_unquoted)
    bool partial        = false;      // (part_of_word)
    bool length         = false;      // ${#x}
    bool plus           = false;      // ${+x}
    bool eq_split       = false;
    bool eq_given       = false;      // ${=x}: splits even in double quotes
    bool rc_expand      = false;
    bool nested         = false;      // the subject is a nested ${…}, $(…) or "…"
    bool subject_nested = false;      // the value is a nested ${…}'s
    bool subject_glob   = false;      // … whose text GLOB_SUBST made active
    bool absent_name    = false;      // the inner (P) named no parameter jfsh can have
    bool empty_list     = false;      // a (P) dropped for a list of no words
    bool no_name        = false;      // of no name (an inner (P) gave none): not set
  };

  // The (flags) at t[i] into `fl`, `i` past them.  Out of line, so that
  // the ParamFlags result is not in param_value_at()'s frame.
  [[gnu::noinline]] Result<void> read_flags(strv t, s::size_t& i, ParamFlags& fl) {
    auto e = flags_end(t, i);
    if (e == strv::npos) {
      // Unclosed: zsh's parser stops where the flags go wrong.
      auto f = parse_flags(t.substr(i + 1), i + 4);
      return s::unexpected(f ? subst_error("bad substitution") : f.error());
    }
    auto f = parse_flags(t.substr(i + 1, e - i - 1), i + 4);
    if (not f) return s::unexpected(f.error());
    fl = s::move(*f);
    i = e + 1;
    return {};
  }

  // The scanner's state while a nested ${…} is expanded: a word's, whatever
  // it is in.
  struct OwnLevel {
    explicit OwnLevel(Scan& s)
      : sc{s}, mode{s.mode}, no_split{s.no_shwordsplit}, force{s.force_split},
        no_eq{s.no_eq_split}, nested{s.in_nested} {
      sc.in_nested = true;
      if (mode == Mode::Scalar) sc.mode = Mode::Word;
      sc.no_shwordsplit = sc.force_split = sc.no_eq_split = false;
    }
    void restore() noexcept {
      sc.mode = mode;
      sc.no_shwordsplit = no_split;
      sc.force_split = force;
      sc.no_eq_split = no_eq;
      sc.in_nested = nested;
    }

    Scan& sc;
    Mode  mode;
    bool  no_split, force, no_eq, nested;
  };

  // param_value_at()'s subject ${…} at t[h.i, e).
  [[gnu::noinline]] Result<void> brace_subject(strv& t, s::size_t e, bool dq, ParamHead& h) {
    strv inner = t.substr(h.i, e - h.i);
    strv outer = flag_ctx;
    flag_ctx = inner.substr(1);
    // ${${(P)n}[k]}: the inner (P) gives a name, which the subscript
    // goes with; so does the outer (k) (`${(k)${(P)n}}` gives the
    // named association's keys, _subscript's), and what follows works on
    // the parameter named: `${${(P):-x}:t}`.  (An outer (P) that is asked
    // for no name itself takes the value.)
    param_name = not h.fl.indirect or h.name_mode or (e < t.size() and t[e] == '[') or h.fl.keys;
    split_unquoted = dq;
    // Nested it is no longer the one word of an assignment, [[ ]] or case,
    // nor an operand's own level: it splits as an argument's (zsh's multsub
    // with PREFORK_SUBEXP alone).
    OwnLevel level{*this};
    names_param = false;
    auto r = param_value(inner.substr(2, inner.size() - 3), dq);
    level.restore();
    nested_or_empty(r, t.substr(e), h.fl.indirect);
    param_name = split_unquoted = false;
    flag_ctx = outer;
    if (not r) return s::unexpected(r.error());
    return brace_value(*r, t, e, dq, h);
  }

  // The value of brace_subject()'s ${…}, `r`, as the outer one's.
  [[gnu::noinline]] Result<void> brace_value(ParamResult& r, strv& t, s::size_t e, bool dq,
                                             ParamHead& h) {
    Value& v = h.v;
    // In double quotes a list of no words, `${o[@]}` with o empty, is an
    // empty array, and no name for a (P) (zsh's multsub returning 1 clears
    // aspar): `"${${(P)${o[@]}:^n}}"` zips the empty array.
    if (dq and h.fl.indirect and r.keep_separate and r.v.array and r.v.arr.empty()
        and not r.param_name) {
      h.fl.indirect = false;
      h.empty_list = true;   // (not joined: zsh's isarr -1)
    }
    auto value = nested_value(r, dq);
    if (not value) return s::unexpected(value.error());
    v = s::move(*value);
    h.subject_nested = true;
    h.subject_glob = r.glob != 0;
    if (r.param_name)
      if (auto named = named_subject(t, e, dq, h); not named) return named;
    // An unset parameter's is an empty one, set (zsh's multsub), but for a
    // (P)'s, whose name the outer one reads again.
    if (not r.param_name and not r.indirect) v.set = true;
    // An (A)'s one empty element in double quotes is no word: an empty array.
    if (v.lone_element and not v.has_nul()
        and (v.array ? v.arr.size() == 1 and v.arr[0].empty() : v.scalar.empty()))
      v.make_array({});
    // Any other list's empty elements there are words of their own to what
    // works on them (each a Nularg: `"${(A)${a[@]}}"` of one is a word).
    else if (dq and v.array and r.keep_separate and not v.has_nul()) {
      v.nul_elems.clear();
      for (const auto& w : v.arr) v.nul_elems.push_back(w.empty());
    }
    // (One empty word alone is taken off: zsh's multsub.)
    v.nul_scalar = v.dq_pieces = v.lone_element = false;
    // Unquoted, the inner result's empty elements go, as when it is
    // a word list: ${#${a}}.
    if (not dq and v.array) {
      if (v.nul_elems.size() != v.arr.size() and v.words_current()) {
        // (An operand's words go with them.)
        s::erase_if(v.words, [](const Field& w) { return w.text.empty(); });
        s::erase_if(v.arr, [](const str& w) { return w.empty(); });
      } else if (v.nul_elems.size() != v.arr.size()) {
        s::erase_if(v.arr, [](const str& w) { return w.empty(); });
      } else {
        vec<str> kept;
        vec<bool> nuls;
        for (s::size_t k = 0; k < v.arr.size(); ++k) {
          if (v.arr[k].empty() and not v.nul_at(k)) continue;
          nuls.push_back(v.nul_at(k));
          kept.push_back(s::move(v.arr[k]));
        }
        v.arr = s::move(kept);
        v.nul_elems = s::move(nuls);
      }
    }
    // What GLOB_SUBST or ${~…} made active in the inner value is tokens
    // here, as an operand's (zsh's shtokenize): quoting leaves them.
    if (h.subject_glob and not dq and not r.param_name and not v.subst_code)
      return value_tokens(v);
    return {};
  }
  // The subject's value, h.v, is the name of the parameter the outer ${…}
  // goes on with: an inner (P)'s (see `param_name`).
  [[gnu::noinline]] Result<void> named_subject(strv& t, s::size_t e, bool dq, ParamHead& h) {
    Value& v = h.v;
    if (not dq and not v.has_nul()) s::erase_if(v.arr, [](const str& w) { return w.empty(); });
    if (v.array and v.arr.size() > 1)
      return s::unexpected(subst_error("parameter name reference used with array"));
    str ref = v.array ? (v.arr.empty() ? str{} : v.arr[0]) : v.scalar;
    v = Value{};
    // (A name of no text: zsh reads on, `${${(P)e}-d}` as `${-d}`.)
    if (ref.empty() and e < t.size() and strv("-#?").find(t[e]) != strv::npos) ref = t[e++];
    auto rb = read_name(ref, t, h.i, e, h.rebuilt, h.name_end, h.absent_name);
    if (not rb) return s::unexpected(rb.error());
    if (*rb) {
      h.nested = false;
      h.inner_name = s::move(ref);
    } else {
      h.no_name = ref.empty();   // (not one with code in it, which isn't read)
    }
    return {};
  }
  // Whether `name[…]`, of no such character or key, is set to an inner (P):
  // zsh fetches its value without asking for VALFLAG_EMPTY, so that
  // `${(P)h[none]+s}` names s and `${${(P)h[none]}:-d}` is d under NO_UNSET
  // too.  (Not an array's, whose places past its end
  // are unset there too.)
  [[gnu::noinline]] bool no_element_set(strv name, strv subs) {
    if (subs.empty()) return false;
    if (subs.starts_with("[("))
      if (auto e = find_close(subs, 1);
          e != strv::npos and SubscriptFlags{subs.substr(2, e - 2)}.kind)
        return false;
    auto p = ctx().params.lookup(name);
    return p and p->get().is_set() and not p->get().is_array();
  }
  // `v`'s text as words, its pattern characters active, and its `~` and
  // `=cmd` expanded (zsh's multsub does that at this level).
  [[gnu::noinline]] Result<void> value_tokens(Value& v) {
    bool sh_glob = opts().get(OPT_SHGLOB);
    // (Under SH_GLOB what a :s's replacement or an operand wrote is active
    // already, but after a backslash, as in put_tokens().)
    vec<Field> was;
    // (Quoted, tokens stay tokens, in quotes too.)
    bool marked = v.words_current()
              and (v.bare_tokens or s::any_of(v.words.begin(), v.words.end(),
                                              [](const Field& f) { return f.settled; }));
    if ((sh_glob or marked) and v.words_current()) was = s::move(v.words);
    v.words.clear();
    for (s::size_t k = 0; k < (v.array ? v.arr.size() : 1); ++k) {
      v.words.emplace_back();
      Field& f = v.words.back();
      f.put_tokens(v.array ? v.arr[k] : v.scalar, sh_glob, marked ? &was[k] : nullptr);
      // (But for a backslash: put_tokens() has said which are tokens.)
      for (s::size_t c = 0; sh_glob and not was.empty() and c < f.text.size(); ++c)
        if (f.text[c] != '\\' and stays_active(was[k], c)
            and (c == 0 or f.text[c - 1] != '\\'))
          f.lit[c] = false;
    }
    v.words_from_value = false;
    v.unquoted_words = true;
    auto expanded = prefork_words(v.words, false);
    if (not expanded) return s::unexpected(expanded.error());
    if (*expanded) set_texts(v, s::move(v.words));
    return {};
  }

  // Whether the quotes at t[i] open on a `${` or `$(` that nests (`"$x"`
  // doesn't, as `$x` alone) and close right after it.
  static bool quoted_nest(strv t, s::size_t i) {
    if (t.substr(i).starts_with("\"\""))   // no name, as `${}` and `${:-x}`
      return i + 2 == t.size() or not is_name_char(t[i + 2]);
    if (t[i] != '"' or i + 2 >= t.size() or t[i + 1] != '$'
        or (t[i + 2] != '{' and t[i + 2] != '('))
      return false;
    s::size_t close = find_close(t, i + 2);
    return close != strv::npos and close + 1 < t.size() and t[close + 1] == '"';
  }

  // param_value_at()'s subject "…": ${~"${(@s.:.)x}"} is the words of
  // the quoted string, kept apart where (@) keeps them.
  [[gnu::noinline]] Result<void> quoted_subject(strv& t, s::size_t e, bool dq, ParamHead& h) {
    strv inner = t.substr(h.i, e - h.i);
    // (zsh takes the quotes off first: the text is an operand's in double
    // quotes.)
    inner.remove_prefix(1);
    if (inner.ends_with('"')) inner.remove_suffix(1);
    Scan sub{ex, Mode::Word};
    sub.brace_dq = true;
    sub.names_asked = not h.fl.indirect or h.name_mode or (e < t.size() and t[e] == '[')
                   or h.fl.keys;
    if (auto r = sub.scan(inner, true); not r) {
      // (In a subscript zsh has such a string as a bad substitution.)
      if (mode == Mode::Subscript
          or not error_cleared(r.error(), t.substr(e), h.fl.indirect or sub.name_given,
                               h.fl.indirect and not sub.name_given))
        return r;
      h.v.set = true;
      return sub.name_given ? named_subject(t, e, dq, h) : Result<void>{};
    }
    quoted_words(sub.fields, sub.list_landed, h.v);
    if (sub.name_given) return named_subject(t, e, dq, h);
    return {};
  }
  [[gnu::noinline]] static void quoted_words(const vec<Field>& fields, bool list, Value& v) {
    // An empty element is zsh's Nularg: a word until an operator or a flag
    // works on its text.  (A lone empty string's is taken off.)
    vec<str>  words;
    vec<bool> nuls;
    // (Its code, but for a list's, is the outer ${…}'s to expand.)
    if (fields.size() == 1 and has_code(fields[0])) {
      v.words = fields;
      v.words_from_value = true;
    }
    for (auto& f : fields) {
      if (f.dropped or (f.text.empty() and (f.empty_at or not f.quoted))) continue;
      nuls.push_back(f.text.empty());
      words.push_back(f.text);
    }
    v.set = true;
    if (words.size() < 2 and not list) {
      v.make_scalar(words.empty() ? str{} : s::move(words[0]));
      return;
    }
    v.make_array(s::move(words));
    v.nul_elems = s::move(nuls);
  }

  // param_value_at()'s subject $(…) or $((…)).
  [[gnu::noinline]] Result<void> command_subject(strv inner, bool dq, Value& v) {
    auto s = expand_scalar(inner, Mode::Scalar);
    if (not s) return s::unexpected(s.error());
    v.set = true;
    // ${(o)$(cmd)}: unquoted, the output is split into words.
    if (not dq and inner.starts_with("$("))
      v.make_array(ifs_split(*s, ifs(), opts().get(OPT_MULTIBYTE)));
    else
      v.make_scalar(*s);
    return {};
  }

  // Each nested ${…} costs this frame (the subject is read here), so what
  // follows the subject is param_rest()'s, out of line.
  Result<ParamResult> param_value_at(strv t, bool dq, bool single) {
    ParamHead h;
    auto& fl = h.fl;
    auto& v = h.v;
    auto& i = h.i;
    auto& nested = h.nested;
    sub_dq = dq;
    // Asked for a name; nested ${…} inside give values again.
    h.name_mode = s::exchange(param_name, false);
    h.nested_split = s::exchange(split_unquoted, false);
    h.partial = part_of_word;
    part_of_word = false;
    // Under ksh emulation a leading `!` is (k) (zsh's paramsubst).
    if (t.size() > 1 and t[0] == '!' and opts().emulation() == OptionState::Emulation::KSH) {
      fl.keys = true;
      i = 1;
    } else if (i < t.size() and t[i] == '(') {
      if (auto r = read_flags(t, i, fl); not r) return s::unexpected(r.error());
    }
    struct AtEnd {
      ~AtEnd() {
        sc.eglob = eglob;
        sc.names_param = h.name_mode and h.fl.indirect;
      }
      Scan&      sc;
      ParamHead& h;
      bool       eglob;
    } at_end{*this, h, eglob};
    if (fl.eglob) eglob = true;
    // (!): the name's named reference is read and assigned itself.
    opt<ParamTable::NoRefs> no_refs;
    if (fl.noref) no_refs.emplace(ctx().params);
    auto& eq_split = h.eq_split;
    auto& eq_given = h.eq_given;
    auto& glob = h.glob;
    auto& rc_expand = h.rc_expand;
    eq_split = (opts().get(OPT_SHWORDSPLIT) and not no_shwordsplit) or force_split;
    glob = glob_subst() ? 1 : 0;
    rc_expand = opts().get(OPT_RCEXPANDPARAM);
    // Prefix operators: ${=x} ${==x} ${~x} ${~~x} ${^x} ${^^x} ${+x} ${#x}.
    // (The first three may end it: "${^}" is no name, unset.)
    while (i < t.size()) {
      char c = t[i], n = i + 1 < t.size() ? t[i + 1] : '\0';
      if (n == '\0' and c != '=' and c != '~' and c != '^') break;
      if (n == c and (c == '"' or (c == '\'' and not dq and not reeval_text))
          and (i + 2 == t.size() or t[i + 2] != '[')) {
        // (Quotes around nothing: zsh reads on past them, but `${""[1]}` is an
        // element of an empty text, quoted_nest().)
        i += 2;
      } else if (c == '=' or c == '~') {
        bool twice = n == c;
        if (c == '=') eq_split = eq_given = not twice;
        else          glob = twice ? 0 : 2;
        i += twice ? 2 : 1;
      } else if (c == '^') {
        rc_expand = n != '^';
        i += n == '^' ? 2 : 1;
      } else if (c == '+') {
        // zsh's paramsubst: ${+…} takes a name (or a number), or under
        // (P) a nested ${…} or $(…).
        bool ident = ident_end(t, i + 1, opts().wide_idents()) > i + 1;
        bool sub   = fl.indirect and n == '$' and i + 2 < t.size()
                  and (t[i + 2] == '{' or t[i + 2] == '(');
        if (not ident and not sub) return s::unexpected(subst_error("bad substitution"));
        h.plus = true;
        ++i;
      } else if (c == '#'
                 and (param_name_end(t, i + 1, opts().wide_idents()) > i + 1
                      or s::isdigit(static_cast<unsigned char>(n))
                      or strv("*@?$-").find(n) != strv::npos
                      // ${##} is the length of $#, ${##x} $# less a prefix
                      // x; ${#:-x} a length, ${#:+x} $# with :+ (zsh's
                      // Me And My Squiggle).
                      or (n == '#' and i + 2 == t.size())
                      or (n == ':' and i + 2 < t.size() and t[i + 2] == '-'))) {
        h.length = true;
        ++i;
      } else {
        break;
      }
    }

    if (i + 1 == t.size() and t[i] == '+') return s::unexpected(subst_error("bad substitution"));
    if (no_eq_split) eq_split = eq_given = false;

    // The subject: a name, a special parameter, or a nested substitution.
    // Only `${`, `$(` and `$((` nest (zsh's paramsubst): `${$x}` is $$
    // followed by `x`, a bad substitution.
    if (i + 1 < t.size()
        and ((t[i] == '$' and (t[i + 1] == '{' or t[i + 1] == '(')) or quoted_nest(t, i))) {
      nested = true;
      s::size_t e = nested_end(t, i, dq);
      strv inner = t.substr(i, e - i);
      // (Each kind out of line: only its own locals are on the stack while
      // the inner text is expanded.)
      bool braces = inner.size() > 2 and inner[0] == '$' and inner[1] == '{';
      bool command = not braces and inner[0] != '"';
      auto r = braces ? brace_subject(t, e, dq, h)
             : command ? command_subject(inner, dq, v)
                       : quoted_subject(t, e, dq, h);
      if (not r and command and error_cleared(r.error(), t.substr(e))) {
        v.set = true;
        r = {};
      }
      if (not r) return s::unexpected(r.error());
      if (nested) i = e;
      // ${(P)${…}} and ${(tP)${…}} are resolved once the subscripts are
      // applied, by indirect() below.
    }
    return param_rest(t, dq, single, h);
  }

  // KSH_ARRAYS: the array `v` as its first element, unset when it has none.
  static void ksh_first(Value& v) {
    bool none = v.arr.empty();
    str first = none ? str{} : v.arr[0];
    v.make_scalar(s::move(first));
    if (none) v.set = false;
  }

  // param_value_at() after the subject: subscripts, operators, modifiers
  // and flags.  (Not on the stack while a nested subject is expanded.)
  [[gnu::noinline]] Result<ParamResult> param_rest(strv t, bool dq, bool single, ParamHead& h) {
    auto& fl = h.fl;
    auto& v = h.v;
    auto& rebuilt = h.rebuilt;
    auto& i = h.i;
    auto& glob = h.glob;
    auto& eq_split = h.eq_split;
    auto& eq_given = h.eq_given;
    auto& rc_expand = h.rc_expand;
    auto& nested = h.nested;
    bool name_mode = h.name_mode, nested_split = h.nested_split, partial = h.partial;
    bool length = h.length, plus = h.plus, subject_nested = h.subject_nested;
    bool subject_glob = h.subject_glob;
    bool absent_name = h.absent_name;
    s::size_t name_end = h.name_end;
    ParamResult res;
    res.keep_separate = h.empty_list;
    str name;
    bool subscripted = false;   // the first subscript is applied already
    bool fetch_told = false;    // an error fetching it, told (assigns_after)
    bool unset_name = false;    // (P) of an unset name
    char name_more = 0;         // ... what was read on from it
    bool names_target = false;  // an inner (P) assigns to the name its value is
    bool lone = false;          // (A)'s or (u)'s one element
    // Whether an assignment operator (or `?`) follows the subscripts that
    // start at t[k]: where they end is found once, and only with an `=`
    // or `?` in `t`.
    s::size_t ops_at = strv::npos;
    bool maybe_assign = t.find('=') != strv::npos or t.find('?') != strv::npos;
    auto assigns_next = [&](s::size_t k) {
      if (not maybe_assign) return false;
      if (ops_at == strv::npos) ops_at = subscripts_end(t, k);
      return assign_op(t.substr(ops_at));
    };
    // Whether that comes right after the subscript at t[k]: another subscript
    // would forget a bad index of this one.
    auto assigns_here = [&](s::size_t k) {
      return assigns_next(k) and subscripts_end(t, k, 1) == ops_at;
    };
    // Whether `rest` has subscripts zsh applies to the value of the name (P)
    // found, not to the name as here: a bad index then ends the line, or the
    // shell where a `?` comes after them.
    auto misread = [&](const Value& found, strv rest, ShellError& e) {
      if (not fl.indirect or nested or not rest.starts_with('[')
          or not found.set or (found.array ? found.arr.empty() : found.scalar.empty()))
        return false;
      strv op = rest.substr(subscripts_end(rest, 0));
      if (can_forget(e) and (op.starts_with('?') or op.starts_with(":?"))) end_shell();
      e.kind = ErrorKind::Lasting;
      return true;
    };
    // Whether it is `?`, which still ends the shell after a bad index.
    auto asks = [&](s::size_t k) {
      return assigns_here(k)
         and t.substr(ops_at).starts_with(t[ops_at] == ':' ? ":?" : "?");
    };
    if (not nested) {
      s::size_t s = i;
      if (absent_name) {
        // What follows the name it gave must be an operator.
        if (i < t.size() and strv(":-+=?#%/").find(t[i]) == strv::npos)
          return s::unexpected(subst_error("bad substitution"));
      } else if (s::size_t e = param_name_end(t, i, opts().wide_idents()); e > i) {
        i = e;
      } else if (i < t.size() and s::isdigit(static_cast<unsigned char>(t[i]))) {
        while (i < t.size() and s::isdigit(static_cast<unsigned char>(t[i]))) ++i;
      } else if (i < t.size() and is_special_param(t[i])) {
        ++i;
      } else if (i < t.size() and strv(":-+=?#%/").find(t[i]) == strv::npos) {
        return s::unexpected(subst_error("bad substitution"));
      }
      // No name at all, as in ${:-word}: an unset parameter.
      name = str(t.substr(s, i - s));
      // `[]` in an inner (P)'s name is none, as in double quotes.
      if (not rebuilt.empty() and i < name_end and t.substr(i).starts_with("[]"))
        return s::unexpected(subst_error("invalid subscript"));
      invalid_sub = false;
      ZeroMathScope zero_scope{*this};
      zero_math = i < t.size() and t[i] == '['
                  and (asks(i) or (rebuilt.empty() and not fl.indirect and not fl.type
                                   and assigns_here(i) and assignable(name, fl.array_assign)));
      if (fl.indirect) {
        ParamFlags as_name;
        as_name.as_name = true;
        v = get_param(name, as_name);
        // An unset name gives none: zsh reads on for one (its second
        // fetchvalue), which takes a `-`, `#` or `?` after it ($-, $#, $?;
        // the value stays unset), and works on the name itself.  (Not for a
        // name another (P) inside gave.)
        unset_name = not v.set and not fl.type and (rebuilt.empty() or not name_mode)
                 and (i >= t.size() or t[i] != '[') and not name.empty()
                 and ident_end(name, 0, opts().wide_idents()) == name.size()
                 and not s::isdigit(static_cast<unsigned char>(name[0]));
        if (unset_name) {
          v = Value{};
          if (i < t.size() and strv("-#?").find(t[i]) != strv::npos) name_more = t[i++];
        }
      } else if (fl.type) {
        // (zsh reads one digit here.)
        if (name.size() > 1 and s::isdigit(static_cast<unsigned char>(name[0])))
          return s::unexpected(subst_error("bad substitution"));
        v.make_scalar(type_of(name));
        v.set = not v.scalar.empty();   // (none of an unset one: `${(t)x-none}`)
      } else if (i < t.size() and t[i] == '[' and not opts().get(OPT_EXEC)) {
        // Under NO_EXEC a subscript is evaluated to nothing (zsh's
        // getindex and getarg): no math, no flags.
        v = Value{};
      } else if (auto ev = element_view(name, t, i)) {
        // A special association with per-key handlers ($mapfile, …):
        // `${h[key]}` reads that key only, not the whole table.
        if (not *ev) return s::unexpected(ev->error());
        v = s::move(**ev);
      } else if (BoundError left; auto el = element_in_place(
                     name, fl.keys and not fl.values and not fl.indirect, t, i, &left)) {
        // (A key's error leaves nothing, a bad index 0.)
        if (not *el) left = el->error();
        v = *el ? s::move(**el) : Value{};
        if (left) {
          strv rest = t.substr(subscripts_end(t, i, 1));
          if (misread(v, rest, *left) or not error_cleared(*left, rest, not v.set, not v.set))
            return s::unexpected(s::move(*left));
        }
        subscripted = true;
      } else {
        v = get_param(name, fl);
      }
      if (take_math_error()) fetch_told = true;
      if (name == "@") res.keep_separate = true;
    }

    // An inner (P)'s name with an unclosed subscript.
    if (not rebuilt.empty()) {
      s::size_t k = i;
      while (k < t.size() and t[k] == '[') {
        s::size_t close = find_close(t, k);
        if (close == strv::npos) return s::unexpected(subst_error("invalid subscript"));
        k = close + 1;
      }
    }
    // The parameter as error messages name it: `a[5]: parameter not set`.
    str label = name;
    if (name_more) label += name_more;
    // ${(P)${…}[k]}: the parameter the inner value names, then its
    // subscript (zsh fetches the name before the subscripts).
    bool deref_first = false;
    if (nested and fl.indirect and not name_mode and i < t.size() and t[i] == '[') {
      if (auto r = deref_nested(v, fl, res, label); not r) return s::unexpected(r.error());
      name.clear();
      nested = false;
      deref_first = true;
    }
    // (Not (t)'s type.)
    if (not nested and not fl.indirect and not fl.type and (i >= t.size() or t[i] != '['))
      ksh_hash_value(name, v);
    // KSH_ARRAYS: an array named without a subscript is its first element.
    // (Not under (A): zsh fetches it as if to assign.)
    if (opts().get(OPT_KSH_ARRAYS) and not nested and v.array and not fl.indirect
        and not fl.array_assign
        and name != "@" and name != "*" and (i >= t.size() or t[i] != '[')) {
      ksh_first(v);
    }
    // A name the inner (P) gave is none zsh's messages show.
    bool unnamed = not rebuilt.empty();
    // Subscripts, possibly several: ${a[2][1]}.
    s::size_t subscripts = i;
    while (i < t.size() and t[i] == '[') {
      CloseTooDeep = false;
      s::size_t e = find_close(t, i);
      // One never closed: zsh's getindex finds no end (`${a[1,}`).
      if (e == strv::npos)
        return s::unexpected(CloseTooDeep ? unclosed_error() : subst_error("invalid subscript"));
      // In double quotes `[]` is none (zsh's getindex); else it is an
      // empty index or key.
      if (e == i + 1 and dq) return s::unexpected(subst_error("invalid subscript"));
      label += t.substr(i, e - i + 1);
      if (not opts().get(OPT_EXEC)) {   // (as above)
        v = Value{};
        i = e + 1;
        continue;
      }
      if (subscripted) {   // done in place already
        subscripted = false;
        i = e + 1;
        continue;
      }
      bool all = false;
      invalid_sub = false;
      // The first subscript of a name assigned to (not a (P) name's, a
      // special's or one under (A)).  A later one's value too
      // (`${a[2][1+]:=y}` goes on to the assignment, whose name then has
      // two), but not on an array for `=`: zsh's [0] there is set.
      bool assigned = not fl.indirect and not fl.type and not nested and not unnamed
                      and assigns_next(i)
                      and assignable(name, fl.array_assign);
      ZeroMathScope zero_scope{*this};
      zero_math = asks(i)
               or (assigned and e + 1 == ops_at
                   and not (i != subscripts and v.array and t[ops_at] == '='));
      assigned = assigned and i == subscripts;
      strv sub = t.substr(i + 1, e - i - 1);
      // Under (P) a (k) or (v) is the named parameter's (zsh fetches it
      // with them), not the subscript's: `${(Pv)h[(i)g*]}` is $git.
      bool own = not nested and not fl.indirect;
      // ((t)'s text is no parameter: `${(t)h[1]}` is its first character.)
      BoundError left;
      bool was_array = v.array;
      auto r = apply_subscript(v, sub, nested or fl.type or i != subscripts ? "" : name, all,
                               fl.keys and own, fl.values and own, &left);
      if (r and take_math_error()) fetch_told = true;
      if (not r) {
        if (assigned and assigns_after(t.substr(ops_at))) {
          zwarn(r.error());
          fetch_told = true;
        } else if (invalid_sub or not parens_pair(sub)) {
          // (Where parentheses don't pair zsh reads nothing after it.)
          return s::unexpected(r.error());
        } else {
          left = s::move(r.error());
        }
        v = Value{};
      }
      if (left) {
        bool unset = h.no_name or (not nested and not v.set);
        // (A `?` finds a value: only the line ends.)
        strv rest = t.substr(e + 1);
        bool finds = v.set and (v.array or not v.scalar.empty())
                     and (rest.starts_with('?') or rest.starts_with(":?"));
        if (finds or misread(v, rest, *left)
            or not error_cleared(*left, rest, unset, unset))
          return s::unexpected(s::move(*left));
      }
      // (Of an array, the nested value too: vunset in zsh's paramsubst.)
      if (nested and was_array and not v.array and not v.set) h.no_name = true;
      if (h.no_name) v = Value{};
      else if (nested) v.set = true;   // (as the nested value itself)
      if (all) res.keep_separate = true;
      i = e + 1;
    }
    // (But where this one has a (P) too, and no subscript.)
    if (unnamed or h.no_name) label = fl.indirect and i == subscripts ? h.inner_name : str{};
    if (fl.indirect and name_mode) {
      // The value is the name the outer ${…} reads (KSH_ARRAYS: an array
      // named alone its first element's).
      if (opts().get(OPT_KSH_ARRAYS) and not nested and v.array and i == subscripts
          and name != "@" and name != "*") {
        ksh_first(v);
        if (fl.keys or fl.values) v.set = true;   // (a list, if of no words)
      }
      if (nested and v.array) v.join(ifs_first());   // (zsh's multsub without its array)
      res.param_name = true;
      if (not v.set and not nested
          and no_element_set(name, t.substr(subscripts, i - subscripts)))
        v.set = true;
      // An assignment goes to the parameter the value names (zsh's idbeg),
      // and gives the outer one its value: `u=r; ${${(P)u::=x}}` sets r.
      strv more = t.substr(i);
      if (not unset_name and v.set
          and (more.starts_with('=') or more.starts_with(":=") or more.starts_with("::="))) {
        // (With another (P) inside it goes to the one that names.)
        str joined = v.array ? join_words(v.arr, ifs_first()) : str{};   // (getstrvalue)
        strv ref = not nested and h.subject_nested ? strv(h.inner_name)
                 : v.array ? strv(joined) : strv(v.scalar);
        name = str(ref.substr(0, indirect_name_end(ref, opts().wide_idents())));
        label = str(ref);
        names_target = true;
      }
    } else if (fl.indirect and not deref_first and not unset_name) {
      // (P): the value so far names the parameter, perhaps with a
      // subscript (`a[2]`).
      str ref = v.array ? (v.arr.empty() ? str{} : v.arr[0]) : v.scalar;
      invalid_sub = false;
      ZeroMathScope zero_scope{*this};
      // (indirect() turns it off for a name no assignment takes.)
      zero_math = assign_op(t.substr(i));
      auto r = indirect(ref, fl, name, res);
      if (r and take_math_error()) fetch_told = true;
      if (not r and (name.empty() or not assigns_after(t.substr(i))))
        return s::unexpected(r.error());
      if (not r) {
        zwarn(r.error());
        fetch_told = true;
        r = Value{};
      }
      v = s::move(*r);
      if (not ref.empty()) label = ref;
      nested = false;
    }
    // (${=…} with $IFS empty or unset keeps the elements apart: zsh's nojoin.)
    if (fl.at or (dq and eq_given and eq_split and v.array and ifs_unset_or_empty()))
      res.keep_separate = true;

    if (plus and plus_value(t.substr(i), v)) {
      res.v = s::move(v);
      return res;
    }

    // After (P), an assignment goes to the parameter the value names, with
    // the subscript in that name (`n='h[k]'; ${(P)n::=v}`, the label is the
    // name), not the one that picked the value out (`${(P)opts[-r]::=v}`).
    // (An unset name's character read on is no name either way: `b1#`.)
    strv subscript_text = fl.indirect and not deref_first
                              and (not res.param_name or name_more != 0 or names_target)
                              and not name.empty() and label.starts_with(name)
                          ? strv(label).substr(name.size())
                          : t.substr(subscripts, i - subscripts);
    strv op = t.substr(i);
    bool special = not name.empty() and (is_special_param(name[0])
                    or s::isdigit(static_cast<unsigned char>(name[0])));
    // NO_UNSET: special parameters are always set, except positional
    // parameters past the last.
    bool nounset_error = not v.set and not opts().get(OPT_UNSET) and (not nested or h.no_name);

    // Double-quoted joining happens before the operators.  `tokens`: in a
    // subscript a (~j) separator stays active after it, for a (q), (b) or :q
    // to leave (zsh joins with its tokens; a pattern's operator drops them).
    auto join_dq = [&](bool tokens = false) {
      if (dq and v.array and not res.keep_separate and not length) {
        mark_cut_join(v);
        if (tokens and fl.join and fl.tok_join and nested_in_sub()) join_value(v, fl);
        else v.join(fl.join ? fl.join_sep : ifs_first());
      }
    };

    bool from_operand = false;   // the value is that of ${x:-word} and the like
    bool operand_one  = false;   // ... an array of one, in double quotes too
    bool assigned_words = false;   // the words ${(A)=x::=…} split are assigned
    // (A) with no assignment, and (u) leaving one word of several, make an
    // array of one element, which zsh puts in the word as it is: GLOB_SUBST
    // (even forced) doesn't tokenize it (paramsubst's single element case).
    bool forced_array = fl.array_assign;
    bool unique_one = false;
    // A failed autoload of the name: no operator or modifier runs (zsh's
    // paramsubst returns at errflag), so `${x:?msg}` adds no message.
    if (ctx().lookup_failing()) {
      // `${x?…}` still exits a non-interactive zsh with 1 (its exit(1) comes
      // after the zerr that errflag silences).
      if (op.find('?') != strv::npos) ctx().last_exit = 1;
      op = {};
    }
    if (not op.empty()) {
      // The operators and modifiers, out of line: their locals would
      // otherwise be in this frame, which each nested ${…} costs; those
      // with a word (whose ${…} nest through here) apart from the rest.
      bool colon = op[0] == ':';
      strv rest = colon ? op.substr(1) : op;
      // ${x::=word} assigns unconditionally.
      bool force_assign = colon and rest.starts_with(":=");
      if (force_assign) rest.remove_prefix(1);
      char o = rest.empty() ? 0 : rest[0];
      // In double quotes (without (@)) an array is null when its joined
      // value is: ("") is, ("" "") is not unless IFS is empty.
      bool null = not v.set or (v.array ? v.arr.empty() : v.scalar.empty());
      if (v.set and v.array and dq and not res.keep_separate and not null)
        null = s::all_of(v.arr.begin(), v.arr.end(), [](const str& e) { return e.empty(); })
           and (v.arr.size() == 1 or (ifs_first().empty() and not v.has_nul()));
      bool empty_test = colon ? null : not v.set;
      // Any other operation rebuilds the text (a nested value's tokens go).
      // (Not the words' under a modifier or an offset.)
      if (o != '-' and o != '+')
        v.drop_tokens(not colon or strv("=?#|*^").find(o) != strv::npos);
      // A pattern's removal or substitution leaves none active at all: an
      // operand's words (`${${u:-a*}#x}`) are its text (zsh's are
      // untokenized).
      if (o == '#' or o == '%' or o == '/') {
        v.words.clear();
      }
      if (o == '-' or o == '=' or o == '?' or o == '+') {
        auto with_word = [&]() __attribute__((noinline)) -> Result<void> {
            strv word = rest.substr(1);
            // A result not split (${==x:-$y}) has no SH_WORD_SPLIT in its
            // operand either (zsh's PREFORK_NOSHWORDSPLIT).
            // Not where a (P) is to come: zsh's PREFORK_SPLIT is only for
            // `!aspar`, and nothing splits after the operand (spbreak = 0).
            bool name_pending = fl.indirect and not name_mode;
            bool operand_splits = eq_given and eq_split and not name_pending;
            // (Its expansions still split, as for SH_WORD_SPLIT.)
            struct ForceSplit {
              Scan& sc;
              bool  was;
              ~ForceSplit() { sc.force_split = was; }
            } force_restore{*this, force_split};
            if (name_pending and eq_given and eq_split) force_split = true;
            bool outer_no_sws = no_shwordsplit;
            // (Nor where the word stays one word, but for ${=…}: zsh's spbreak.)
            bool splits_now = eq_split and (eq_given or mode == Mode::Word);
            if (not splits_now and (o == '-' or o == '+')) no_shwordsplit = true;
            struct Restore {
              Scan& sc;
              bool  was;
              ~Restore() { sc.no_shwordsplit = was; }
            } restore{*this, outer_no_sws};
            switch (o) {
              case '-':
                if (empty_test) {
                  auto w = operand(word, dq, operand_splits);
                  if (not w) return s::unexpected(w.error());
                  v = *w;
                  from_operand = true;
                  // The operand's words keep their own tokens: GLOB_SUBST
                  // no longer applies, unless forced by ${~…} (zsh's
                  // multsub, then `globsubst = 0`).
                  if (glob == 1) glob = 0;
                  // (An array in double quotes was joined before this.)
                  if (dq and (v.array or (eq_given and eq_split))) res.keep_separate = true;
                  bool sp = splits_now and not name_pending;
                  if (auto r = operand_split(v, dq, sp, length, fl); not r) return r;
                  if (not sp) eq_split = false;
                  if (fl.indirect and not name_mode) join_operand(v);
                }
              break; case '+':
                if (empty_test) { v.set = true; v.make_scalar(""); }
                else {
                  auto w = operand(word, dq, operand_splits);
                  if (not w) return s::unexpected(w.error());
                  v = *w;
                  from_operand = true;
                  if (glob == 1) glob = 0;   // (as for `-`)
                  if (dq and (v.array or (eq_given and eq_split))) res.keep_separate = true;
                  bool sp = splits_now and not name_pending;
                  if (auto r = operand_split(v, dq, sp, length, fl); not r) return r;
                  if (not sp) eq_split = false;
                  if (fl.indirect and not name_mode) join_operand(v);
                }
              break; case '=':
                // An inner (P)'s name may not be assigned to (zsh's "not an
                // identifier", the name used up).
                if ((empty_test or force_assign) and unnamed and not names_target)
                  return s::unexpected(subst_error("not an identifier: "));
                // No assignment after an error told fetching the value:
                // the line still ends.
                if (not empty_test and not force_assign and fetch_told)
                  return s::unexpected(ShellError{ErrorKind::ExecError, {}});
                if (empty_test or force_assign) {
                  // Out of line: its locals are not paid by each ${x:-${…}}.
                  auto assign = [&]() __attribute__((noinline)) -> Result<void> {
                    // (An inner (P)'s nested subject names the parameter:
                    // names_target.)
                    bool own_name = not nested or names_target;
                    if (own_name and name.empty())
                      return s::unexpected(subst_error("not an identifier: "));
                    // $0 and the positional parameters are set (as by `0=x`,
                    // `1=x`); the shell's other specials can't be.
                    bool digits = not name.empty()
                                  and s::all_of(name.begin(), name.end(), [](char c) {
                                        return s::isdigit(static_cast<unsigned char>(c)) != 0;
                                      });
                    if (not own_name or (special and not digits))
                      return s::unexpected(subst_error("not an identifier: "
                                                       + (own_name ? str(name) : str{})));
                    // A name with more than one subscript, or text after it
                    // (`a[2][2]`, a (P) name's `h!x`, read as $h), is no
                    // name to assign to: zsh's isident takes the whole.
                    // An empty one is none (parse_subscript); after an error
                    // fetching the value it goes unsaid.
                    if (not subscript_text.empty()) {
                      s::size_t e = subscript_text[0] == '[' ? find_close(subscript_text, 0)
                                                             : strv::npos;
                      if (e == 1 and subscript_text.size() == 2 and fetch_told)
                        return s::unexpected(ShellError{ErrorKind::ExecError, {}});
                      if (e == strv::npos or e == 1 or e + 1 != subscript_text.size())
                        return s::unexpected(subst_error("not an identifier: " + str(name)
                                                         + str(subscript_text)));
                    }
                    // When the result will be split (${=…}, or SH_WORD_SPLIT where
                    // words are made), zsh assigns the operand with no ${=…},
                    // SH_WORD_SPLIT, (s) or (f) splitting at its own top level
                    // (multsub with PREFORK_SINGLE); one level deeper they apply.
                    // With (A) its words are split instead.
                    bool will_split = eq_split and (eq_given or mode == Mode::Word);
                    // With (A) as for ${=x:-word} (PREFORK_SPLIT): the words
                    // split where unquoted, `${(A)=a=$x "b c"}` (in double
                    // quotes the operand as written, dq_split_operand).
                    bool split_words = eq_split and (not dq or eq_given) and fl.array_assign;
                    vec<Field> quoted;
                    // After an error fetching the value it is the word as
                    // written: zsh's multsub does nothing under errflag
                    // (to be split, its first piece, cut off at the first
                    // blank as multsub left it).
                    auto w = fetch_told ? Result<Value>(written_value(word, split_words))
                                        : operand(word, dq, split_words, true,
                                                  will_split and not fl.array_assign,
                                                  split_words and not dq ? &quoted : nullptr);
                    if (not w) return s::unexpected(w.error());
                    if (split_words and not dq and not fetch_told) {
                      w->make_array(unquoted_split(quoted, ifs()));
                      // No words from one field that no array or split
                      // landed in is one empty word (zsh's multsub: one
                      // node, no LF_ARRAY): `${(A)=d::=}`, `${(A)=d::=$s}`.
                      if (w->arr.empty() and quoted.size() <= 1 and not w->no_word
                          and s::none_of(quoted.begin(), quoted.end(),
                                         [](const Field& f) { return f.array_landed; })) {
                        w->make_scalar({});
                        w->no_word = false;
                      }
                    }
                    // (Those words are the result: zsh's spbreak = 0.)
                    if (split_words) eq_split = false;
                    if (split_words) assigned_words = true;
                    // Under NO_EXEC nothing is assigned (zsh's assignsparam).
                    if (not opts().get(OPT_EXEC)) {
                      v = *w;
                      return {};
                    }
                    // (zsh's setsparam, setaparam, sethparam.)
                    ctx().params.check_warn(name, fl.array_assign >= 2 ? "associative array"
                                                  : fl.array_assign ? "array" : "scalar",
                                            subscript_text.empty());
                    Result<void> r;
                    if (fl.array_assign) {
                      // (A): the words become an array; (AA): an association's
                      // key/value pairs.  An empty operand that is no array
                      // is one empty word, but none for (AA) (zsh's arrasg).
                      vec<str> words = w->array ? w->arr
                                     : w->scalar.empty() and (fl.array_assign >= 2 or w->no_word)
                                       ? vec<str>{} : vec<str>{w->scalar};
                      // (s:sep:) and (f) split the words before they are assigned.
                      if (fl.split and not fl.split_sep.empty()) {
                        vec<str> parts;
                        for (auto& wd : words)
                          for (auto& part : split_on(wd, fl.split_sep))
                            if (not part.empty()) parts.push_back(s::move(part));
                        words = s::move(parts);
                      }
                      if (digits and fl.array_assign >= 2) {
                        return s::unexpected(subst_error(
                            str(name) + ": can't change type of a special parameter"));
                      } else if (digits) {
                        // $0 takes no array; a positional parameter the words
                        // joined (zsh's setaparam on argn).
                        Assignment as;
                        bool zero = s::strtoul(str(name).c_str(), nullptr, 10) == 0;
                        as.name = zero ? str("0") : str(name);
                        as.array = zero;
                        if (zero) as.elements = words;
                        else      as.value = join_words(words, ifs_first());
                        r = ex.exec().assign_expanded(as);
                      } else if (not subscript_text.empty() and fl.array_assign == 1) {
                        // `${(A)a[2]::=w}`: the words go into that element
                        // or slice, as `a[2]=(w)` (zsh's setaparam on the
                        // name with its subscript).
                        auto sub = written_subscript(subscript_text, name, true);
                        if (not sub) return s::unexpected(sub.error());
                        Assignment& as = *sub;
                        as.name = name;
                        as.array = true;
                        as.elements = words;
                        r = ex.exec().assign_expanded(as);
                      } else {
                        r = assign_array(name, words, fl.array_assign >= 2);
                      }
                      if (fl.array_assign >= 2) {
                        vec<str> values;
                        for (s::size_t k = 1; k < words.size(); k += 2) values.push_back(words[k]);
                        words = s::move(values);
                      }
                      w->set = true;
                      w->make_array(s::move(words));
                      // ${=…} with $IFS empty or unset keeps them apart in
                      // double quotes too (zsh's nojoin).
                      if (dq and split_words and ifs_unset_or_empty() and not single)
                        res.keep_separate = true;
                    } else {
                      // zsh assigns, and goes on with, the words joined as one
                      // string; only that result is split by SH_WORD_SPLIT.
                      if (w->array) w->make_scalar(join_words(w->arr, ifs_first()));
                      w->words.clear();   // the result is a plain value now
                      w->drop_nuls();
                      if (not subscript_text.empty()) {
                        // ${h[key]:=word}: that element.
                        auto sub = written_subscript(subscript_text, name);
                        if (not sub) return s::unexpected(sub.error());
                        Assignment& as = *sub;
                        as.name = name;
                        as.value = w->scalar;
                        r = ex.exec().assign_expanded(as);
                      } else {
                        // As `name=word`: a number takes it as arithmetic
                        // ($0 and the positional parameters too).
                        Assignment as;
                        as.name = name;
                        as.value = w->scalar;
                        r = ex.exec().assign_expanded(as);
                      }
                    }
                    r = warned(s::move(r));
                    if (not r) return s::unexpected(r.error());
                    // The error told fetching the value still ends the line.
                    if (fetch_told) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
                    v = *w;
                    // The value assigned, a scalar, is one word.
                    if (not v.array) v.no_word = false;
                    return {};
                  };
                  if (auto r = assign(); not r) return s::unexpected(r.error());
                  forced_array = false;   // (zsh's arrasg = 0)
                }
              break; default:  // '?'
                // (Under NO_EXEC no error: zsh's paramsubst.)
                if (empty_test and opts().get(OPT_EXEC)) {
                  // zsh 5.9 prints the word as written: no expansion, no
                  // quote removal (`${x:?'boom'}` says `x: 'boom'`).
                  str msg = word.empty() ? str("parameter not set") : nice_text(word);
                  // (After an error fetching the value, unsaid: zsh's
                  // errflag silences its zerr, not the exit.)
                  if (fetch_told) msg.clear();
                  end_shell();
                  if (fetch_told) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
                  return s::unexpected(subst_error(label + ": " + msg));
                }
                if (fetch_told) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
            }
            operand_one = from_operand and v.array and v.arr.size() == 1;
            join_dq(true);
          return {};
        };
        if (auto r = with_word(); not r) return s::unexpected(r.error());
      } else {
        auto others = [&]() __attribute__((noinline)) -> Result<void> {
          // ${x:offset} and ${x:offset:length}, 0-based: after the colon
          // anything but a letter, `&`, an operator's character or nothing
          // (zsh's check_colon_subscript).  Modifiers may follow
          // (`${x:1:h}`); a length that isn't one (`${x:0:h}`) is one.
          // In double quotes an array is cut first, then joined.
          opt<vec<str>> dq_cut;   // that cut, when modifiers follow it
          // (zsh's ialpha: ASCII letters, whatever the locale says.)
          auto letter = [](char ch) {
            return static_cast<unsigned char>(ch) < 0x80
               and s::isalpha(static_cast<unsigned char>(ch));
          };
          if (colon and o != 0 and o != '&' and not letter(o)
              and strv("#%/^|*").find(o) == strv::npos) {
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            s::size_t c1 = o == ':' ? 0 : colon_subscript_end(rest);
            if (c1 == strv::npos) {
              ShellError e = subst_error("unrecognized modifier `" + zerr_char(o) + "'");
              if (zerr_char_raw(o)) e.raw_tail = 1;
              return s::unexpected(s::move(e));
            }
            Result<s::int64_t> off = s::int64_t{0};
            if (c1 > 0) off = arith(rest.substr(0, c1));
            if (not off) return s::unexpected(off.error());
            opt<s::int64_t> len;
            s::size_t mods = c1;   // where modifiers start, at their `:`
            // A length that didn't parse is zsh's untokenized text then.
            bool untokenized = false;
            if (c1 < rest.size()) {
              strv after = rest.substr(c1 + 1);
              char a = after.empty() ? 0 : after[0];
              bool none = a == 0 or a == '&' or letter(a);
              s::size_t c2 = none ? strv::npos : a == ':' ? 0 : colon_subscript_end(after);
              untokenized = not none and c2 == strv::npos;
              if (c2 != strv::npos) {
                Result<s::int64_t> l = s::int64_t{0};
                if (c2 > 0) l = arith(after.substr(0, c2));
                if (not l) return s::unexpected(l.error());
                len = *l;
                mods = c1 + 1 + c2;
              }
            }
            // [b, e) of n items.  n + x cannot overflow for n >= 0 and x < 0,
            // and b + len is only formed when it stays below n.
            s::int64_t b = 0, e = 0;
            int zero = 0;   // $0 was put in front of an offset above it
            auto cut = [&](s::int64_t n) -> Result<void> {
              b = *off < 0 ? s::max<s::int64_t>(0, n + *off) : s::min(*off, n);
              if (not len)       e = n;
              else if (*len < 0) e = n + *len;
              else               e = *len >= n - b ? n : b + *len;
              if (e < b) {
                if (len and *len < 0)
                  return s::unexpected(subst_error("substring expression: " + s::to_string(e - zero)
                      + " < " + s::to_string((*off < 0 ? b : *off) - zero)));
                e = b;
              }
              return {};
            };
            // The positional parameters count $0 as offset 0, as in zsh (and
            // bash), but not after a second subscript or from the end.
            if (v.array and not nested and is_positional_array(name)
                and subscripts_end(t, subscripts, 1) == i) {
              auto n = static_cast<s::int64_t>(v.arr.size());
              zero = *off > 0;
              if (*off < 0) *off = s::max<s::int64_t>(0, n + *off);
              else v.arr.insert(v.arr.begin(), get_param("0", ParamFlags{}).scalar);
            }
            if (v.array) {
              if (auto r = cut(static_cast<s::int64_t>(v.arr.size())); not r)
                return s::unexpected(r.error());
              // zsh's quoted_array_with_offset: in double quotes the cut
              // is joined, and modifiers after it act on the whole value
              // joined, the result of which is dropped.
              if (mods < rest.size() and dq and not res.keep_separate and not length)
                dq_cut.emplace(v.arr.begin() + b, v.arr.begin() + e);
              else
                v.take_elements(static_cast<s::size_t>(b), static_cast<s::size_t>(e), false);
            } else {
              Chars cs{v.scalar, opts().multibyte()};
              bool nul = v.has_nul();   // (a character)
              if (auto r = cut(nul ? 1 : static_cast<s::int64_t>(cs.size())); not r)
                return s::unexpected(r.error());
              if (nul and e > b) {
                // (It stays.)
              } else {
                v.take_text(cs.pos(static_cast<s::size_t>(b)), cs.pos(static_cast<s::size_t>(e)));
              }
            }
            if (mods >= rest.size()) {
              join_dq(true);
              return {};
            }
            // Only modifiers may follow (zsh's modify, then its error, which
            // names a character the lexer left as it is, not a token).
            op = rest.substr(mods);
            rest = op.substr(1);
            o = rest.empty() ? 0 : rest[0];
            if (o != 0 and strv("htreulqQaAcPs&gwWfF").find(o) == strv::npos) {
              return s::unexpected(
                  modifier_error(o, rest.size() > 1 ? rest[1] : 0, dq, untokenized));
            }
          }
          // A pattern operator makes a separator's empty words plain empty
          // ones (zsh matches on their text), which go unquoted.
          // So do a :s result's tokens (zsh matches on an untokenized copy;
          // the result doesn't glob).
          if (o == '#' or o == '%' or o == '/') {
            v.drop_nuls();
            v.drop_bare_tokens();
          }
          if ((o == '#' or o == '%' or o == '/' or (colon and o == '^')) and v.words_from_value)
            v.words.clear();
          if (colon and (o == '#' or o == '%')) {
            // ${x:#pat} (and ${x:%pat}, ${x:%%pat}: zsh's colon makes any of
            // them SUB_ALL): drop array elements matching pat (scalar→empty
            // if it matches); ${(M)x:#pat}: keep matches instead.  The
            // pattern operand is read with `dq=false` so glob characters
            // stay active even when the whole substitution is in a
            // double-quoted context.
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            join_dq();
            // A doubled operator (zsh's SUB_LONG) changes nothing here:
            // ${x:##pat} is ${x:#pat}.
            strv word = rest.substr(rest.size() > 1 and rest[1] == o ? 2 : 1);
            auto pat = operand_pattern(word, /*dq=*/false);
            if (not pat) return s::unexpected(pat.error());
            bool refs = pat->backrefs() or pat->sets_match();
            auto matches = [&](const str& s) {
              PatternMatch pm;
              bool m = pat->matches(s, &pm);
              if (m and refs)
                set_match_params(ctx().params, *pat, s, 0, s.size(), pm,
                                 opts().get(OPT_KSH_ARRAYS), 0);
              return m;
            };
            if (fl.m_begin or fl.m_end or fl.m_len or (fl.match_mode and fl.m_rest)) {
              // With (B), (E), (N), or (M) and (R) together, every element
              // stays, as what zsh's get_match_ret makes of the whole match
              // (one of length 0 at the start when there is none): (M) the
              // matched text, (R) the rest, then the start, end and length.
              bool mb = opts().multibyte();
              each(v, [&](const str& s) {
                bool m = matches(s);
                s::size_t len = m ? Chars{s, mb}.size() : 0;
                vec<str> parts;
                if (fl.match_mode) parts.push_back(m ? s : str{});
                if (fl.m_rest) parts.push_back(m ? str{} : s);
                if (fl.m_begin) parts.push_back("1");
                if (fl.m_end) parts.push_back(s::to_string(len + 1));
                if (fl.m_len) parts.push_back(s::to_string(len));
                str out;
                for (s::size_t k = 0; k < parts.size(); ++k) out += (k ? " " : "") + parts[k];
                return out;
              });
            } else if (v.array) {
              vec<str> out;
              for (auto& e : v.arr) if (matches(e) == fl.match_mode) out.push_back(e);
              v.make_array(s::move(out));
            } else {
              if (matches(v.scalar) != fl.match_mode) v.make_scalar("");
            }
          } else if (colon and o == '^') {
            // ${a:^b}: a and the array b zipped, as long as the shorter;
            // ${a:^^b} as the longer, the shorter one repeating (zsh's paramsubst).
            bool shortest = not (rest.size() > 1 and rest[1] == '^');
            str zname(rest.substr(shortest ? 1 : 2));
            if (ident_end(zname, 0, opts().wide_idents()) != zname.size())
              return s::unexpected(subst_error("not an identifier: " + zname));
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            if (v.set) {
              auto p = ctx().params.lookup(zname);
              opt<vec<str>> zip;
              if (p and p->get().is_set())
                zip = p->get().is_array() ? p->get().array() : vec<str>{p->get().scalar()};
              // In double quotes the value was joined already, and the
              // result stays words of their own.
              join_dq(true);
              bool joined = dq and not (v.array and res.keep_separate);
              if (dq) res.keep_separate = true;
              // (An operand of no words is an array of none.)
              vec<str> a = v.no_word and not v.array and not dq ? vec<str>{} : v.list();
              vec<bool> nuls = v.has_nul() and v.array ? v.nul_elems : vec<bool>{};
              // (An operand's words keep their tokens beside the other's text.)
              vec<Field> words = v.words_current() ? s::move(v.words) : vec<Field>{};
              if (zip) {
                s::size_t alen = a.size(), zlen = zip->size();
                s::size_t outlen = (shortest != (alen > zlen)) ? alen : zlen;
                if (not shortest and (alen == 0 or zlen == 0)) {
                  if (zlen) a = *zip;
                } else {
                  vec<str>  out;
                  vec<bool> out_nuls;
                  vec<Field> out_words;
                  for (s::size_t k = 0; k < outlen; ++k) {
                    out.push_back(a[k % alen]);
                    out.push_back((*zip)[k % zlen]);
                    if (not nuls.empty()) {
                      out_nuls.push_back(nuls[k % alen]);
                      out_nuls.push_back(false);
                    }
                    if (words.empty()) continue;
                    out_words.push_back(words[k % alen]);
                    out_words.emplace_back();
                    out_words.back().put(strv((*zip)[k % zlen]), true);
                  }
                  a = s::move(out);
                  nuls = s::move(out_nuls);
                  words = s::move(out_words);
                }
              } else if (not opts().get(OPT_UNSET)) {
                return s::unexpected(subst_error(zname + ": parameter not set"));
              }
              // (Zipped with nothing a joined value or a scalar is one empty word.)
              // (Not an (A)'s or a ${^…}'s.)
              if (joined and a.empty() and not fl.array_assign and not rc_expand and not length)
                a.emplace_back();
              v.make_array(s::move(a));
              v.nul_elems = s::move(nuls);
              v.words = s::move(words);
            } else {
              v.set = true;
              v.make_scalar("");
            }
          } else if (colon and (o == '|' or o == '*')) {
            // ${a:|b}: the elements of a not in array b; ${a:*b}: those in it
            // (zsh's paramsubst).  b must be an array: with none, :* gives
            // nothing and :| the value.  In double quotes (no (@)) the value
            // is joined first.
            str bname(rest.substr(1));
            if (ident_end(bname, 0, opts().wide_idents()) != bname.size())
              return s::unexpected(subst_error("not an identifier: " + bname));
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            join_dq(true);
            bool intersect = o == '*';
            auto p = ctx().params.lookup(bname);
            if (p and p->get().is_set() and p->get().is_array()) {
              v.drop_nuls();
              uset<str> other;
              for (auto& e : p->get().array()) other.insert(e);
              if (v.array) {
                vec<str> out;
                for (auto& e : v.arr)
                  if (other.contains(e) == intersect) out.push_back(e);
                v.make_array(s::move(out));
              } else if (v.set and other.contains(v.scalar) != intersect) {
                v.make_scalar("");
              }
            } else if (intersect and v.set) {
              if (v.array) v.make_array({});
              else v.make_scalar("");
            }
          } else if (not colon and (o == '#' or o == '%')) {
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            join_dq();
            bool longest = rest.size() > 1 and rest[1] == o;
            auto pat = operand_pattern(rest.substr(longest ? 2 : 1), false);
            if (not pat) return s::unexpected(pat.error());
            auto nth = nth_match(fl);
            if (not nth) return s::unexpected(nth.error());
            bool mb = opts().multibyte();
            // (#b) and (#m) set $match and $MATCH to the match.
            bool refs = pat->backrefs() or pat->sets_match();
            each(v, [&](const str& s) {
              HitFn set_refs = [&](s::size_t b, s::size_t e, s::size_t b_char,
                                   const PatternMatch& pm) -> Result<void> {
                set_match_params(ctx().params, *pat, s, b, e - b, pm, opts().get(OPT_KSH_ARRAYS),
                                 b_char);
                return {};
              };
              return get_match(s, *pat, o == '%', longest, fl, *nth, mb,
                               refs ? &set_refs : nullptr);
            });
          } else if (o == '/') {
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            join_dq();
            strv body = rest.substr(1);
            bool global = false;
            char anchor = colon ? 'w' : 0;
            if (not colon and not body.empty() and body[0] == '/') {
              global = true;
              body.remove_prefix(1);
            }
            // `#` or `%` anchors, after `//` too (${y//#/Z} is Zabc, as zsh).
            if (not body.empty() and (body[0] == '#' or body[0] == '%')) {
              anchor = body[0];
              body.remove_prefix(1);
              // `#%`: both ends, the whole value.
              if (anchor == '#' and not body.empty() and body[0] == '%') {
                anchor = 'w';
                body.remove_prefix(1);
              }
            }
            s::size_t slash = strv::npos;
            for (s::size_t k = 0; k < body.size(); ++k) {
              if (body[k] == '\\') { ++k; continue; }
              if (body[k] == '/') { slash = k; break; }
            }
            auto pat = operand_pattern(body.substr(0, slash), false);
            if (not pat) return s::unexpected(pat.error());
            auto nth = nth_match(fl);
            if (not nth) return s::unexpected(nth.error());
            strv repl_text = slash != strv::npos ? body.substr(slash + 1) : strv{};
            if (pat->backrefs() or pat->sets_match()) {
              // (#b) and (#m): the replacement is expanded for each match, with
              // $match and $MATCH set to it.
              opt<ShellError> err;
              each(v, [&](const str& s) {
                if (err) return s;
                auto r = replace_each(s, *pat, repl_text, dq, global, anchor, fl.m_substr, *nth);
                if (not r) {
                  err = r.error();
                  return s;
                }
                return *r;
              });
              if (err) return s::unexpected(*err);
            } else {
              str repl;
              if (slash != strv::npos) {
                auto r = replacement(repl_text, dq);
                if (not r) return s::unexpected(r.error());
                repl = s::move(*r);
              }
              bool mb = opts().multibyte();
              each(v, [&](const str& s) {
                return replace(s, *pat, repl, global, anchor, mb, fl.m_substr, *nth);
              });
            }
          } else if (colon and o == 0) {
            return s::unexpected(subst_error("unrecognized modifier"));
          } else if (colon and strv("htreulqQaAcPs&gwWfF").find(o) != strv::npos) {
            if (nounset_error)
              return s::unexpected(subst_error(label + ": parameter not set"));
            join_dq(true);
            // :h :t :r :e :u :l :q :Q :a :A :c :P modifiers, chained (`:t:r`),
            // plus :s/pat/repl/ (and :gs/pat/repl/ for global), the
            // history-style substitution modifier (M13 Phase 13a), and :& for
            // "repeat the last :s".
            // A separator's empty word goes through as a stand-in byte (zsh's
            // Nularg): one left alone stays such a word; :e, :Q and the like
            // make it a plain one.
            auto nuls = v.nul_elems;
            bool nul_scalar = not v.array and v.has_nul();
            if (nul_scalar) {
              bool words = v.words_current();
              v.scalar = "\x01";
              if (words) v.words[0].put('\x01', true);
            }
            bool stand_in = v.array and nuls.size() == v.arr.size();
            if (stand_in) {
              bool words = v.words_current();
              for (s::size_t k = 0; k < v.arr.size(); ++k) {
                if (not v.nul_at(k)) continue;
                v.arr[k] = "\x01";
                if (words) v.words[k].put('\x01', true);
              }
            }
            mods_applied = 0;
            auto r = apply_modifiers(v, op, dq);
            // (:Q removes a nested :s result's tokens.)
            if (r and v.words_from_value and (mods_applied & MOD_UNQUOTE) and not has_code(v))
              v.words.clear();
            // (See Value::subst_code.)
            if (r and (mods_applied & MOD_SUBST_CODE)) v.subst_code = true;
            if (r and (mods_applied & MOD_SUBST_ESC)) v.subst_esc = true;
            if (not r) return s::unexpected(r.error());
            if (nul_scalar) {
              bool kept = not v.array and (v.scalar == "\x01" or v.scalar == "$'\\001'")
                      and not (mods_applied & MOD_UNQUOTE);
              if (kept) v.scalar.clear();
              s::erase(v.scalar, '\x01');
              v.words.clear();
              v.nul_scalar = kept;
            }
            if (stand_in and v.array and nuls.size() == v.arr.size()) {
              bool words = v.words.size() == v.arr.size();
              // (:q leaves zsh's Nularg alone; :Q removes it.)
              bool unquoted = op.find(":Q") != strv::npos;
              for (s::size_t k = 0; k < v.arr.size(); ++k) {
                if (not nuls[k]) continue;
                if (v.arr[k] == "$'\\001'") v.arr[k] = "\x01";
                nuls[k] = v.arr[k] == "\x01" and not unquoted;
                s::erase(v.arr[k], '\x01');
                if (not words) continue;
                auto& w = v.words[k];
                for (s::size_t c = w.text.size(); c-- > 0;)
                  if (w.text[c] == '\x01') {
                    w.text.erase(c, 1);
                    w.lit.erase(w.lit.begin() + static_cast<s::ptrdiff_t>(c));
                  }
              }
              v.nul_elems = s::move(nuls);
            }
          } else if (colon and letter(o)) {
            return s::unexpected(
                subst_error("unrecognized modifier `" + str(1, o) + "'"));
          } else {
            return s::unexpected(subst_error("bad substitution"));
          }
          if (dq_cut) {
            v.make_array(s::move(*dq_cut));
            v.words.clear();
            join_dq(true);
          }
          return {};
        };
        if (auto r = others(); not r) return s::unexpected(r.error());
      }
    } else {
      if (nounset_error)
        return s::unexpected(subst_error(label + ": parameter not set"));
      // In double quotes an array without (@), [@] or $@ is joined as it
      // is fetched (zsh's paramsubst, `qt && !getlen && isarr > 0`), so
      // (q), (D), (V) and the like see one word; (j) and a split below
      // join it themselves.
      if (not (fl.join or fl.split or (eq_split and eq_given))) join_dq();
    }

    // (#) — each element evaluated as arithmetic, and the character with
    // that code (zsh's substevalchar): above 127 under MULTIBYTE the
    // UTF-8 character, else the byte.  An error ends the command without
    // a message (zsh's noerrs), unless (X).
    if (fl.arith) {
      v.ws_start = v.ws_end = false;
      // (Out of line: each nested ${…} costs this function's frame.)
      auto codes = [&]() __attribute__((noinline)) -> Result<void> {
        opt<ShellError> err;
        each(v, [&](const str& s) -> str {
          if (err) return s;
          auto r = math_eval(s, ctx().params, math_options(ctx()),
                             &ctx().modules.math_funcs());
          if (not r) {
            err = fl.report_errors ? r.error() : ShellError{ErrorKind::BadSubstitution, ""};
            return s;
          }
          s::int64_t n = r->as_int();
          str out;
          if (opts().multibyte() and n > 127)
            utf8_append(out, static_cast<char32_t>(n & 0xffffffff));
          else out += static_cast<char>(n);
          return out;
        });
        if (err) return s::unexpected(*err);
        return {};
      };
      if (auto r = codes(); not r) return s::unexpected(r.error());
    }

    if (length) {
      bool mb = opts().multibyte();
      s::size_t n = v.array ? v.arr.size() : v.has_nul() ? 1 : Chars{v.scalar, mb}.size();
      // (c) counts characters, an array's elements with a separator's
      // length between them; (w) and (W) count words, an array's
      // element by element (zsh's getlen 2, 3 and 4).
      if (fl.count_c and v.array) {
        s::size_t sl = fl.join ? Chars{fl.join_sep, mb}.size() : 1;
        n = 0;
        for (s::size_t k = 0; k < v.arr.size(); ++k)
          n += (k ? sl : 0) + (v.nul_at(k) ? 1 : Chars{v.arr[k], mb}.size());
      } else if (fl.count_w or fl.count_W) {
        const str* sep = fl.split ? &fl.split_sep : nullptr;
        str is = ifs();
        s::int64_t words = 0;
        bool ifs_mb = opts().get(OPT_MULTIBYTE);
        if (v.array)
          for (const auto& e : v.arr) words += wordcount(e, sep, fl.count_W, is, ifs_mb);
        else
          words = wordcount(v.scalar, sep, fl.count_W, is, ifs_mb);
        n = static_cast<s::size_t>(words);
      }
      v.set = true;
      v.make_scalar(s::to_string(n));
      v.ws_start = v.ws_end = v.array_forced = v.no_word = false;
      v.drop_tokens();
      v.words.clear();
      // The flags then work on the number: `${(l:4:)#x}`.
      if (t[0] != '(' and not eq_split) {
        res.v = s::move(v);
        return res;
      }
      from_operand = operand_one = false;
    }

    // In a scalar assignment's value (zsh's ssub) an array is joined now,
    // after the operators and (#), unless (@) keeps it apart or (j) joins
    // it below; ${=x} and SH_WORD_SPLIT with $IFS empty or unset keep the
    // elements apart (nojoin), for (z) also where an operand was split
    // already, which (q) then quotes one by one.  Nothing is split, sorted
    // or made unique there.
    if (single and v.array and not fl.at and not fl.join
        and not ((eq_split or (eq_given and fl.split_words)) and ifs_unset_or_empty())) {
      if (v.arr.size() > 1) v.ws_start = v.ws_end = false;   // (zsh's ms_flags = 0)
      assignment_join(v, res);
    }

    if (fl.join and v.array) {
      // (An operand's in double quotes, where zsh stops with `no matches
      // found`, is left as text: `eval` would run the next element.  Not in a
      // subscript, where zsh has it active.)
      join_value(v, fl, dq and from_operand
                            and not nested_in_sub());
    }
    // Splitting (rule 11 of zsh's list).  An array is joined first unless
    // (@) keeps its elements apart.  In double quotes the pieces stay
    // separate words; there, as zsh does, empty pieces of (s)/(f) between
    // the first and the last go away unless (@) is given.
    // An operand's value in double quotes is not split by `=` (zsh splits
    // only its unquoted text; jfsh, like the base, splits none of it).
    bool dq_eq_split = dq and eq_split and eq_given and not from_operand;
    char split_made = 0;   // 's' by (s), (f) or (z), '=' by ${=x}
    bool split_empty_array = v.array and v.arr.empty();   // what a split here split
    bool reorders = fl.sort_asc or fl.sort_desc or fl.sort_nocase or fl.sort_numeric
                 or fl.sort_signed or fl.sort_index or fl.unique;
    bool middle_empties = false;   // dq (s): drop the empty middle words last
    bool late_empties = false;     // unquoted (s): drop the empty words last
    vec<bool> null_pieces;   // ${=x}'s: which words IFS whitespace left
    s::size_t split_count = 0;   // the words the split made, before (u)
    vec<bool> kept_empties;  // (s)'s: empty words an empty element made
    vec<bool> empty_pre_e;   // which words were empty before (e) expanded them
    // Unquoted, ${=x} (or SH_WORD_SPLIT) splits before the words are
    // sorted, made unique, padded, quoted with (q) and (D) or lexed by (z) (a
    // newline in the value is no `;` then), every piece
    // kept until then (an empty one quoted is `''`).
    bool early_eq_split = not dq and eq_split
                      and (fl.quote or fl.dirabbr or fl.visible or fl.prompt or fl.unquote
                           or fl.escapes_g
                           or fl.upper or fl.lower or fl.capitalize or fl.split_words or reorders
                           or fl.pad_l.on or fl.pad_r.on or has_code(v) or v.nul_char != 0
                           // ((e) of a nested ${…}'s words works on them as
                           // they are: the inner one split them.)
                           or (fl.reeval and not (subject_nested and v.array)));
    // Whether one word here is an array for an outer ${…} (zsh's LF_ARRAY):
    // as the value was, but a join, (s), (f), ${=x}, SH_WORD_SPLIT and an
    // assignment leave only two or more pieces one; (z) makes several one
    // and takes nothing back; (A) always does.  (An operand's $IFS split is
    // done: zsh's spbreak is 0.)
    // (An operand of no words is one, in double quotes too at its level.)
    bool list = operand_one or (v.no_word and (from_operand or not dq))
             or (v.array and not (dq and not res.keep_separate));
    if (single or fl.join or fl.split
        or ((dq ? eq_given : eq_split) and not from_operand and not assigned_words))
      list = v.array and v.arr.size() > 1;
    if ((fl.split or dq_eq_split or early_eq_split) and not single) {
      // Several words (s) or (f) joins first: the cut at the operand's ends
      // goes (zsh's ms_flags = 0), with (@) too.  (One alone isn't joined.)
      bool several = v.array and v.arr.size() > 1;
      if (several and fl.split) v.ws_start = v.ws_end = false;
      // An array is joined first, for ${=x} even with (@) (zsh splits the
      // words joined with $IFS's first character); (s) with (@) splits
      // each element.
      // With $IFS set and empty a ${=x} split keeps the elements apart
      // (zsh's nojoin), but for (@).
      bool eq_only = not fl.split;
      bool nojoin = eq_only and not fl.at and ifs().empty();
      bool of_array = v.array;
      bool joins = v.array and not nojoin and (not fl.at or eq_only);
      if (joins) v.show_nuls(ifs_first());
      keep_split_marks(v);
      if (joins) {
        if (several) v.ws_start = v.ws_end = false;
        v.join(ifs_first());
      }
      vec<str> out;
      vec<bool> nuls;          // early_eq_split's separator-made empties
      // A Nularg alone between separators is one still, a word (but not one
      // the whole value is: zsh's sepsplit).
      auto take_nul = [&](str& piece) {
        if (v.nul_char == 0 or piece.size() != 1 or piece[0] != v.nul_char) return false;
        piece.clear();
        kept_empties.resize(out.size() + 1);
        kept_empties.back() = true;
        return true;
      };
      auto put_piece = [&](str piece, bool nul) {
        nul = take_nul(piece) or nul;
        out.push_back(s::move(piece));
        if (not nul) return;
        nuls.resize(out.size());
        nuls.back() = true;
      };
      bool split_nuls = v.array and v.arr.size() > 1 and v.has_nul();
      s::size_t elem = NONE;
      // A separator matches where its characters are tokens as the value's
      // are (zsh's sepsplit compares the bytes): `${(s:*:)${~x}}` finds no
      // `*` that is a pattern character, `${(~s:*:)${~x}}`, whose separator
      // shtokenize had, only those.  (A `!` matches either way: the marks
      // don't say whether the operand wrote it, zsh's text, or a value.)
      Field sep_marks;
      if (fl.tok_split)
        sep_marks.put_tokens(fl.split_sep, not glob_values and opts().get(OPT_SHGLOB));
      else
        for (char c : fl.split_sep) sep_marks.put(c, true);
      const Field* w = nullptr;   // the current element's marks
      vec<s::size_t> starts;      // of the pieces of one that is split_src
      auto find_sep = [&](const str& s, s::size_t from) {
        auto same = [&](s::size_t e) {
          for (s::size_t q = 0; q < fl.split_sep.size(); ++q)
            if (sep_token(sep_marks, q)
                != (w and sep_token(*w, e + q)))
              return false;
          return true;
        };
        auto e = s.find(fl.split_sep, from);
        while (e != str::npos and not same(e)) e = s.find(fl.split_sep, e + 1);
        return e;
      };
      for (auto& s : v.list()) {
        ++elem;
        bool placed = fl.split and split_src.text == s;
        if (fl.split)
          w = split_src.text == s ? &split_src
            : v.words_current() and elem < v.words.size() and v.words[elem].text == s
            ? &v.words[elem] : nullptr;
        if (not fl.split) {
          auto pieces = ifs_pieces(s, ifs(), opts().get(OPT_MULTIBYTE));
          // An element kept apart is a word, empty or not (a real one,
          // not a separator's).
          bool whole_empty = nojoin and pieces.empty();
          if (whole_empty) pieces.push_back({"", true, 0});
          for (auto& p : pieces) {
            bool nul = take_nul(p.text);
            // (In double quotes the element's word is zsh's nulstring.)
            bool sep_empty = p.keep and p.text.empty() and not whole_empty;
            nuls.push_back(nul or ((early_eq_split or dq) and sep_empty));
            out.push_back(s::move(p.text));
            null_pieces.push_back(not p.keep);
          }
          continue;
        }
        if (fl.split_sep.empty()) {
          Chars cs{s, opts().multibyte()};
          for (s::size_t k = 0; k < cs.size(); ++k) put_piece(cs.sub(k, 1), false);
          continue;
        }
        for (s::size_t b = 0;;) {
          auto e = find_sep(s, b);
          bool empty = e == b or (e == str::npos and b == s.size());
          put_piece(s.substr(b, e == str::npos ? str::npos : e - b),
                    split_nuls and empty and v.nul_at(elem));
          if (placed) starts.push_back(b);
          if (e == str::npos) break;
          b = e + fl.split_sep.size();
        }
      }
      if (not nuls.empty()) nuls.resize(out.size());
      s::size_t made = out.size();   // the pieces, empty ones too
      list = made > 1;
      // (With a `[key]=value` pair in an array value the top level's stay:
      // zsh's prefork removes them, but not then.)
      // Nor do those of a word's own split go here: they keep its ends apart
      // (`x='a,'; ${(s:,:)x}y`), and an empty word goes later.
      bool keep_empties = (ex.keep_empty() or (fl.split and mode == Mode::Word and not in_nested))
                      and (top or reeval_top);
      // Those a (q) quotes or padding fills are words like any other: the
      // ones still empty go after that.
      late_empties = not dq and not early_eq_split and not keep_empties and fl.split
                 and made > 1 and (fl.quote or fl.pad_l.on or fl.pad_r.on);
      if (not dq and not early_eq_split and not keep_empties and not late_empties) {
        if (starts.size() == out.size()) {
          s::size_t to = 0;
          for (s::size_t k = 0; k < out.size(); ++k)
            if (not out[k].empty() or (k < nuls.size() and nuls[k])) starts[to++] = starts[k];
          starts.resize(to);
        }
        if (s::find(nuls.begin(), nuls.end(), true) == nuls.end()) {
          s::erase_if(out, [](const str& p) { return p.empty(); });
        } else {
          s::size_t to = 0;
          for (s::size_t k = 0; k < out.size(); ++k) {
            if (out[k].empty() and not nuls[k]) continue;
            nuls[to] = nuls[k];
            if (to != k) out[to] = s::move(out[k]);
            ++to;
          }
          out.resize(to);
          nuls.resize(to);
        }
      } else if (dq and fl.split and not fl.at and not rc_expand and out.size() > 2
                 and not (ex.keep_empty() and (top or reeval_top))) {
        // Those still empty in the end, sorted, quoted and padded (zsh's paramsubst
        // drops them last).
        middle_empties = true;
      }
      // So does (q) of an early split that made no words (zsh quotes the
      // empty value it split; with $IFS empty nothing was joined).
      // A split of nothing (one piece or none: an empty scalar, or an
      // array joined to one) that left no word is one empty scalar (zsh's
      // sepsplit of ""): one empty word for an (A) operand, `x${^${(s:,:)e}}` is
      // `x`.
      // In double quotes too, where the one empty piece stays so far
      // (`"${#${(s:,:)x}}"` is 0, `"${(@)${(s:,:)e}:-q}"` is q).
      bool dq_none = dq and fl.split and made == 1 and out.size() == 1
                 and out[0].empty();
      bool none_made = (out.empty() or dq_none) and made <= 1 and not early_eq_split and not nojoin;
      if ((dq or (early_eq_split and fl.quote and not nojoin)) and out.empty()
          and not none_made and not (dq and nojoin and of_array))
        out.emplace_back();
      if (early_eq_split and out.empty() and not fl.quote and not (of_array and nojoin)) {
        // Nothing to sort or pad: the empty value (an array joined) stays,
        // to split as late as before (nested, an outer ${…} still sees
        // its empty word).
        v.make_scalar({});
        if (fl.pad_l.on or fl.pad_r.on) eq_split = false;   // (its blanks stay)
      } else if (none_made) {
        v.make_scalar({});
        eq_split = false;
      } else {
        split_made = fl.split ? 's' : '=';
        split_count = out.size();
        v.make_array(s::move(out));
        v.words.clear();   // (an operand's or :s's words are split now)
        split_marks_to_words(v, starts);
        if (nuls.size() == v.arr.size()) v.nul_elems = s::move(nuls);
        eq_split = false;
        v.dq_pieces = dq and not fl.at;
        if (dq) res.keep_separate = true;
      }
    }
    // (z) lexes what is left of each word, or of the value, once the flags
    // above it in zsh's list are done (paramsubst's shsplit), also where the
    // word stays one word.
    auto lex = [&]() __attribute__((noinline)) {
      v.drop_nuls();
      vec<str> out;
      for (const auto& s : v.list()) z_words(s, fl.z_opts, out, &opts());
      eq_split = false;
      v.words.clear();
      kept_empties.clear();
      null_pieces.clear();
      middle_empties = late_empties = false;
      list = list or out.size() > 1;
      if (out.empty()) {
        // (In double quotes of an array kept apart, one empty word.)
        // (Unquoted, an array's is one empty text here and no word to an
        // outer ${…}, zsh's LF_ARRAY.  One element under
        // SH_WORD_SPLIT with $IFS empty is a text, its nojoin.)
        if (dq and v.array and res.keep_separate) {
          v.make_array({str{}});
        } else {
          v.no_word = v.array and not dq
                  and not (v.arr.size() == 1 and opts().get(OPT_SHWORDSPLIT)
                           and ifs().empty());
          v.make_scalar({});
        }
        return;
      }
      split_made = 's';
      split_count = out.size();
      v.make_array(s::move(out));
      v.dq_pieces = dq and not fl.at;
      if (dq) res.keep_separate = true;
    };
    // (Where a (~j), (~l) or (~r) separator that zsh's (q) leaves as a token
    // is an operand's text, `${(zq)u-${(~j:|:)a}}`, before it is quoted.)
    auto separator_text = [&] {
      if (not from_operand or not v.live_sep) return false;
      if (not v.words_current()) return true;
      for (const auto& w : v.words)
        for (s::size_t k = 0; k < w.text.size(); ++k)
          if (w.lit[k] and TOKEN_CHARS.find(w.text[k]) != strv::npos) return true;
      return false;
    };
    bool lexed = fl.split_words and separator_text();
    if (lexed) lex();
    if (fl.upper or fl.lower or fl.capitalize) map_value_case(v, fl);
    if (fl.escapes_g or fl.prompt) {
      // (g) and (%) (out of line, as the operators).
      auto escapes = [&]() __attribute__((noinline)) {
        if (fl.escapes_g) {   // (zsh's getkeystring takes a Nularg for a byte)
          if (v.nul_char != 0) each(v, [&](const str& s) { return nul_bytes(s, v.nul_char); });
          v.nul_char = 0;
          for (s::size_t k = 0; k < (v.array ? v.arr.size() : 1); ++k)
            if (v.array ? v.nul_at(k) : v.has_nul()) (v.array ? v.arr[k] : v.scalar) = NULARG;
        }
        v.hide_nuls();
        if (fl.escapes_g) {
          int how = (fl.escapes_g->find('o') != str::npos ? GETKEY_OCTAL_ESC : 0)
                  | (fl.escapes_g->find('e') != str::npos ? GETKEY_EMACS : 0)
                  | (fl.escapes_g->find('c') != str::npos ? GETKEY_CTRL : 0);
          bool bad = false;
          each(v, [how, &bad](const str& s) { return getkeystring(s, how, bad); });
          if (bad) return false;
        }
        // (%) — prompt escapes, as `print -P` expands them; one (%) with
        // PROMPT_PERCENT on and PROMPT_SUBST and PROMPT_BANG off, (%%) with the
        // options as they are (zsh's presc).
        if (fl.prompt) {
          auto& o = ctx().opts;
          bool sub = o.get(OPT_PROMPTSUBST), bang = o.get(OPT_PROMPTBANG),
               pct = o.get(OPT_PROMPTPERCENT);
          if (fl.prompt < 2) {
            o.assign(OPT_PROMPTPERCENT, true);
            o.assign(OPT_PROMPTSUBST, false);
            o.assign(OPT_PROMPTBANG, false);
          }
          each(v, [&](const str& s) { return ex.exec().expand_prompt(s); });
          o.assign(OPT_PROMPTSUBST, sub);
          o.assign(OPT_PROMPTBANG, bang);
          o.assign(OPT_PROMPTPERCENT, pct);
        }
        return true;
      };
      if (not escapes()) return s::unexpected(subst_error("character not in range"));
      v.words.clear();   // (text from here on)
    }

    if (fl.unquote) {
      if (auto r = unquote_value(v, fl); not r) return s::unexpected(r.error());
      if (v.words_from_value or fl.dirabbr) v.words.clear();   // (text, for a (D))
    }
    bool mb = opts().multibyte();
    // An empty word quotes as '' so that it survives being read back.
    // Quoted, an empty array that is not kept apart ((@), [@], $@) is one
    // empty word (zsh's quoting of its scalar form), but not under ${^…}
    // or when an empty array was split here.
    // (An early ${=x} split settled it above.)
    // (One of no words, `x${^${u:-$o}}y`, under ${^…}: none.  Joined or split
    // it is one empty text, as in a word that stays one word, and so is a
    // (P)'s, whose operand zsh takes as a scalar.)
    if (fl.join or fl.split or fl.indirect) v.no_word = false;
    if (rc_expand and not single and (not dq or fl.quote or fl.quote_pat or fl.dirabbr)
        and v.no_word and not v.array and v.scalar.empty()) {
      v.make_array({});
      v.no_word = not dq;   // (still so to an outer ${…})
      res.keep_separate = true;
    }
    if (fl.quote and v.array and v.arr.empty() and not res.keep_separate and not rc_expand
        and not (split_made and split_empty_array) and not (early_eq_split and split_made))
      v.make_array({str{}});
    // (An empty word (%) made plain is quoted as any.)
    if (fl.prompt and (fl.quote or fl.quote_pat)) v.drop_nuls();
    if (fl.quote or fl.quote_pat)
      if (auto r = quote_value(v, fl, dq); not r) return s::unexpected(r.error());

    // (D): $HOME as `~`, a named directory as `~name`, and the rest quoted
    // with backslashes (zsh's substnamedir and quotestring).
    if (fl.dirabbr) {
      char bang = special_bang(bang_char());
      EqTilde eq{opts()};
      str home;
      if (auto p = ctx().params.lookup("HOME"); p and p->get().is_set())
        home = p->get().scalar();
      const NamedDirs& named = ctx().params.named_dirs();
      auto quote = [&](strv s) {
        return around_nuls(str(s), v.nul_char,
                           [&](const str& x) { return quote_backslash(x, mb, bang, eq); });
      };
      auto abbreviated = [&](const str& s) -> str {
        auto pre = named.find_prefix(s, home);
        return pre ? pre->tilde + quote(strv(s).substr(pre->len)) : quote(s);
      };
      // (A separator's empty word stays empty, as (q) leaves it.)
      bool words = v.words_current();
      for (s::size_t k = 0; k < (v.array ? v.arr.size() : 1); ++k) {
        if (v.array ? v.nul_at(k) : v.has_nul()) continue;
        str& text = v.array ? v.arr[k] : v.scalar;
        if (words) v.words[k] = quote_word(v.words[k], abbreviated);
        text = words ? v.words[k].text : abbreviated(text);
      }
      v.bare_tokens = words;
    }

    // (V) — make non-printables visible, as zsh's nicedup.
    if (fl.visible) {
      v.hide_nuls();   // (which are empty: zsh's untokenize)
      each(v, [](const str& s) { return nice_format(s); });
      v.words.clear();   // (zsh doesn't glob what (V) made)
    }
    if (fl.split_words and not lexed) lex();
    // Nor after (Q), (e), (%), (g) or (z): a :s result's tokens go.
    if (v.words_from_value and fl.untokenizes()) v.words.clear();
    // (Q), (%), (g) and (z) make a replacement's code plain text (zsh's
    // tokens go): nothing is cut apart any more.
    // (For an outer (e); this one's own runs before them, zsh's tokens
    // still broken.)
    // (Not under SH_WORD_SPLIT unquoted, where zsh's tokens stay cut.)
    if ((fl.unquote or fl.prompt or fl.escapes_g or fl.split_words) and not fl.reeval
        and (dq or not opts().get(OPT_SHWORDSPLIT)))
      clear_subst_marks(v);

    // Sorting, as zsh's strmetasort, and (u): after the quoting, (D), (V),
    // (#) and (%), before (e) and padding (zsh's order); (i), (n) and (-)
    // alone sort ascending too.  Not in a scalar assignment's value (zsh's
    // ssub), even with (@).
    bool sortable = v.array and not single;
    // A separator's empty word sorts as zsh's nulstring, its Nularg byte,
    // inside the quotes (qq) and up put around it (unless (Q), (%) or (V)
    // made it a plain empty one first); its flag follows it, and (u)
    // tells it from a real word.
    bool nul_sorted = sortable and reorders and v.nul_elems.size() == v.arr.size()
                  and s::find(v.nul_elems.begin(), v.nul_elems.end(), true) != v.nul_elems.end();
    bool nul_plain = fl.unquote or fl.prompt or fl.visible;
    auto sort_key = [&](s::size_t k) -> str {
      if (not nul_sorted or nul_plain or not v.nul_elems[k]) return v.arr[k];
      str key = v.arr[k];
      key.insert(key.empty() ? 0 : key.size() - 1, "\xa1");
      return key;
    };
    // An operand's words go with their elements, so that their pattern
    // characters still glob reordered (`${(os: :)${u:-x a*}}`).
    bool words_follow = sortable and reorders and v.words_current();
    auto permute = [&](const vec<s::size_t>& order) __attribute__((noinline)) {
      vec<str> arr;
      vec<bool> nuls;
      vec<Field> words;
      for (s::size_t k : order) {
        arr.push_back(s::move(v.arr[k]));
        if (nul_sorted) nuls.push_back(v.nul_elems[k]);
        if (words_follow) words.push_back(s::move(v.words[k]));
      }
      v.arr = s::move(arr);
      if (nul_sorted) v.nul_elems = s::move(nuls);
      if (words_follow) v.words = s::move(words);
    };
    // (u) first, then the order (zsh uniques before it sorts).
    if (sortable and fl.unique) {
      unique_one = v.arr.size() > 1;
      vec<s::size_t> keep;
      if (nul_sorted and not nul_plain) {
        uset<str> seen;
        for (s::size_t k = 0; k < v.arr.size(); ++k)
          if (seen.insert((v.nul_elems[k] ? "1" : "0") + v.arr[k]).second) keep.push_back(k);
      } else {
        uset<strv> seen;
        for (s::size_t k = 0; k < v.arr.size(); ++k)
          if (seen.insert(v.arr[k]).second) keep.push_back(k);
      }
      permute(keep);
      unique_one = unique_one and v.arr.size() == 1;
    }
    if (sortable and fl.sort_index) {
      if (fl.sort_desc) {
        s::reverse(v.arr.begin(), v.arr.end());
        if (nul_sorted) s::reverse(v.nul_elems.begin(), v.nul_elems.end());
        if (words_follow) s::reverse(v.words.begin(), v.words.end());
      }
    } else if (sortable and (fl.sort_asc or fl.sort_desc or fl.sort_nocase or fl.sort_numeric
                            or fl.sort_signed)) {
      int how = (fl.sort_desc ? SORTIT_BACKWARDS : 0) | (fl.sort_nocase ? SORTIT_IGNORING_CASE : 0)
              | (fl.sort_numeric ? SORTIT_NUMERICALLY : 0)
              | (fl.sort_signed ? SORTIT_NUMERICALLY_SIGNED : 0);
      if (nul_sorted) {
        vec<str> keys;
        for (s::size_t k = 0; k < v.arr.size(); ++k) keys.push_back(sort_key(k));
        permute(strmetasort_order(keys, how));
      } else if (words_follow) {
        permute(strmetasort_order(token_keys(v), how));
      } else {
        strmetasort(v.arr, how);
      }
    }
    // The one element of such an array goes into the word as it is, without
    // the padding or an (e) (zsh's paramsubst).
    lone = (unique_one or (forced_array and (not v.array or v.arr.size() <= 1))) and not rc_expand;
    if (lone) {
      fl.reeval = fl.pad_l.on = fl.pad_r.on = false;
      v.lone_element = dq;
    }
    // In double quotes a split result is joined again unless (@) is given.
    if (dq and v.array and not res.keep_separate) {
      mark_cut_join(v);
      v.join(ifs_first());
    }
    // So is a scalar assignment's array that nojoin or (@) kept apart (zsh
    // pads the joined value).
    if (single and v.array and not fl.join) assignment_join(v, res);

    // (l:n:) and (r:n:) — padding, after double-quoted joining.  With both
    // the word is split in the middle and each half padded on its side.
    if (fl.pad_l.on or fl.pad_r.on) {
      for (const auto* p : {&fl.pad_l, &fl.pad_r})
        if (p->tok and has_token(p->fill + p->once)) v.live_sep = true;
      // As zsh's get_intarg: a negative width counts as positive, and 0
      // pads nothing.
      auto width = [&](const ParamFlags::Pad& p) -> Result<s::size_t> {
        auto n = arith(p.width);
        if (not n) return s::unexpected(n.error());
        return static_cast<s::size_t>(*n < 0 ? -*n : *n);
      };
      opt<s::size_t> wl, wr;
      if (fl.pad_l.on) {
        auto w = width(fl.pad_l);
        if (not w) return s::unexpected(w.error());
        if (*w) wl = *w;
      }
      if (fl.pad_r.on) {
        auto w = width(fl.pad_r);
        if (not w) return s::unexpected(w.error());
        if (*w) wr = *w;
      }
      auto pad = [&](const str& s) {
        if (wl and wr) {
          Chars cs{s, mb};
          s::size_t half = cs.size() / 2;
          return pad_word(cs.sub(0, half), *wl, fl.pad_l, true, mb)
               + pad_word(cs.sub(half, cs.size()), *wr, fl.pad_r, false, mb);
        }
        return wl ? pad_word(s, *wl, fl.pad_l, true, mb) : pad_word(s, *wr, fl.pad_r, false, mb);
      };
      if (wl or wr) {
        // (No elements are one empty scalar by now, as for (q) above.)
        if (v.array and v.arr.empty() and not res.keep_separate and not rc_expand
            and not (split_made and split_empty_array))
          v.make_array({str{}});
        // A separator's empty word counts as one character, zsh's Nularg,
        // which goes again after (a stand-in byte here).
        auto pad_nul = [&] {
          str padded = pad("\x01");
          auto at = wl ? padded.rfind('\x01') : padded.find('\x01');
          if (at != str::npos) padded.erase(at, 1);
          return padded;
        };
        // (A (~l)'s or (~r)'s padding keeps its tokens apart from the text.)
        if (v.live_sep and not v.words_current() and not fl.reeval) {
          if (v.array) {
            marks_of_elements(v, dq or glob == 0);
          } else {
            v.words.assign(1, Field{});
            v.words[0].put(strv(v.scalar), dq or glob == 0, opts().get(OPT_SHGLOB));
          }
          v.words_from_value = v.unquoted_words = true;
        }
        if (nul_plain) v.nul_scalar = false;
        bool nul = not v.array and v.has_nul();
        if (nul and not (v.live_sep and v.words_current())) {
          v.make_scalar(pad_nul());
          v.words.clear();
        } else {
          auto pad_one = [&](const str& s, s::size_t k) {
            return nul or (v.array and v.nul_at(k) and not nul_plain) ? pad_nul() : pad(s);
          };
          if (v.words_current())
            pad_words(v, wl, wr, fl, pad_one);
          else if (not v.array)
            each(v, pad);
          else
            for (s::size_t k = 0; k < v.arr.size(); ++k) v.arr[k] = pad_one(v.arr[k], k);
        }
      }
    }

    // (e) — parameter, command and arithmetic expansion of the value, padded
    // by now, with quotes left as they are.
    // Unquoted, zsh scans the result again in the word (paramsubst's
    // `*str = getdata(n)`), so a substitution's output splits into words
    // there while the rest of the text stays as it is.
    // The words are values then: (~) and (=) still glob and split them.
    auto substitutes = [](const str& e) {
      return e.find('$') != str::npos or e.find('`') != str::npos;
    };
    // An (e) over split :s pieces with substitutions in them leaves them as
    // text (zsh's tokens are cut apart there; main leaves them too).
    // (Where the word stays one word nothing splits at $IFS.)
    // (`single` there: a nested ${…}'s or an operand's unsplit value in a
    // word that stays one word.)
    if (fl.reeval
        and not reeval_allowed(v, dq or single,
                               single and not dq and (subject_nested or from_operand)
                                   and not v.array))
      fl.reeval = false;
    // Where GLOB_SUBST or ${~…} makes a nested value or an operand zsh's
    // tokens, unquoted (not an operand under GLOB_SUBST alone), they are
    // made of what its (e) left, a backslash before another a token too: no
    // backslash goes (keep_escapes).  Elsewhere the (e) takes one of each two.
    opt<ValueText> value;
    if (fl.reeval) {
      value.emplace();
      v.hide_nuls();
      if (not v.array) ex.exec().note_aliases_in(v.scalar);
      else for (const auto& w : v.arr) ex.exec().note_aliases_in(w);
    }
    if (fl.reeval and glob != 0 and not dq) each(v, keep_escapes);
    // zsh drops empty split words by what they were before (e).
    if (fl.reeval and v.array)
      for (const auto& w : v.arr) empty_pre_e.push_back(w.empty());
    // The parentheses of a command left as text there are zsh's tokens: a
    // glob, that matches nothing.
    auto left_as_text = [&](const str& e) -> Result<str> {
      if (e.find("$(") == str::npos) return e;
      if (opts().get(OPT_NULLGLOB)) return str{};
      return s::unexpected(ShellError{ErrorKind::Lasting, "no matches found: " + e});
    };
    bool reeval_marks = false;   // ... and v.words says what of it is tokens
    vec<str> reeval_list = fl.reeval and not dq and mode == Mode::Word ? v.list() : vec<str>{};
    if (s::any_of(reeval_list.begin(), reeval_list.end(), substitutes)) {
      vec<str> out;
      vec<Field> marks;   // under GLOB_SUBST or ${~…}: which text is tokens
      // (Out of line: each nested ${…} costs this function's frame.)
      auto rescan = [&]() __attribute__((noinline)) -> Result<void> {
        // One of several words (of $IFS's split, say) with a `$(` or a
        // backquote not closed in it ends them (zsh's subst_parse_str
        // fails), and those before it stay text: nothing has run by then.
        auto open = s::find_if(reeval_list.begin(), reeval_list.end(), [&](const str& e) {
          return unclosed_substitution(e, opts().get(OPT_IGNOREBRACES))
              or (v.array and (e.find('`') != str::npos or e.find("$(") != str::npos)
                  and cuts_a_span(e, {}, true));
        });
        if (open != reeval_list.end()) {
          for (auto e = reeval_list.begin(); e != open; ++e) {
            auto text = left_as_text(*e);
            if (not text) return s::unexpected(text.error());
            out.push_back(*text);
            if (glob == 0) continue;
            marks.emplace_back().put(*text, false, opts().get(OPT_SHGLOB));
          }
          return {};
        }
        for (const auto& e : reeval_list) {
          Scan sub{ex, Mode::Word};
          sub.reeval_top = top or reeval_top;
          sub.reeval_text = true;
          sub.raw_active = glob != 0;
          auto word = reeval_word(e, opts().get(OPT_KSH_ARRAYS), opts().get(OPT_POSIXIDENTIFIERS),
                                  opts().wide_idents());
          if (not word) return s::unexpected(subst_error("bad substitution"));
          if (auto r = sub.scan(*word); not r) return s::unexpected(r.error());
          for (auto& f : sub.fields) {
            out.push_back(f.text);
            if (glob == 0) continue;
            f.tokens_only(opts().get(OPT_SHGLOB));
            f.quoted = false;
            marks.push_back(s::move(f));
          }
        }
        return {};
      };
      if (auto r = rescan(); not r) return s::unexpected(r.error());
      if (out.size() <= 1 and not v.array) v.make_scalar(out.empty() ? str{} : out[0]);
      else v.make_array(out);
      res.keep_separate = true;
      if (glob != 0) {
        v.words = s::move(marks);
        v.words_from_value = false;
        v.unquoted_words = reeval_marks = true;
        glob = 0;
      }
    } else if (fl.reeval) {
      opt<ShellError> err;
      bool failed = false;
      auto texts = v.list();   // (as above)
      auto unclosed = [&](const str& s) {
        return unclosed_substitution(s, opts().get(OPT_IGNOREBRACES));
      };
      bool open = s::any_of(texts.begin(), texts.end(), unclosed);
      each(v, [&](const str& s) {
        failed = failed or unclosed(s);
        if (failed) return str{};
        auto r = err ? Result<str>(s) : open ? left_as_text(s) : expand_scalar(s, Mode::Heredoc);
        if (not r) { err = r.error(); return s; }
        return *r;
      });
      if (err) return s::unexpected(*err);
    }
    value.reset();

    v.hide_nuls();
    // (e), (V), (Q) and (%) rewrite an empty element's word: zsh then
    // drops it as any other.
    if (fl.reeval or fl.visible or fl.unquote or fl.prompt) {
      kept_empties.clear();
      // In double quotes, without (@), a separator's empty words in the
      // middle go then too.
      // (Nested, those at the ends too; the copies of ${^…} hold the quotes.)
      if (dq and split_made and not fl.at and v.array
          and (nested_split ? v.arr.size() > 1 : not rc_expand and v.arr.size() > 2)) {
        vec<str> kept;
        for (s::size_t k = 0; k < v.arr.size(); ++k) {
          bool edge = not nested_split and (k == 0 or k + 1 == v.arr.size());
          if (edge or not v.nul_at(k)) kept.push_back(s::move(v.arr[k]));
        }
        v.arr = s::move(kept);
      }
      v.drop_nuls();
    }
    // (This level's flags only: an outer ${=…} makes its own.)
    v.nul_gone = fl.reeval or fl.visible or fl.unquote or fl.prompt;
    // Reordered, as many empty words stay as empty elements made.
    auto quota = static_cast<s::size_t>(s::count(kept_empties.begin(), kept_empties.end(), true));
    // A word empty now and before (e), and not one an empty element made.
    auto droppable = [&](s::size_t k) {
      if (not v.arr[k].empty()) return false;
      if (empty_pre_e.size() == v.arr.size() and not empty_pre_e[k]) return false;
      if (reorders) {
        if (quota == 0) return true;
        --quota;
        return false;
      }
      return k >= kept_empties.size() or not kept_empties[k];
    };
    auto drop_words = [&](bool middle_only) {
      vec<str> kept;
      vec<Field> words;
      bool marked = has_code(v);
      for (s::size_t k = 0; k < v.arr.size(); ++k) {
        bool edge = k == 0 or k + 1 == v.arr.size();
        if (not (middle_only and edge) and droppable(k)) continue;
        kept.push_back(s::move(v.arr[k]));
        if (marked) words.push_back(s::move(v.words[k]));
      }
      if (marked) v.words = s::move(words);
      v.arr = s::move(kept);
    };
    // The nested drop takes in the middle one (one pass: the per-word
    // marks follow the words).
    // (Under ${^…} and RC_EXPAND_PARAM too.)
    bool nested_drop = nested_split and split_made == 's' and not fl.at
                   and v.array and v.arr.size() > 1;
    if (nested_drop or (late_empties and v.array))
      drop_words(false);
    else if (middle_empties and v.array and v.arr.size() > 2)
      drop_words(true);
    // Nested in another ${…} in double quotes, without (@), a split's
    // empty words go once the words are final, as unquoted (zsh's
    // multsub): any (s) or (f) left, and those IFS whitespace left for
    // ${=x} (not with $IFS unset; a separator's stay).  A single word stays.
    if (nested_split and split_made and not fl.at and v.array
        and s::max(v.arr.size(), split_count) > 1) {
      if (split_made == 's') {
        // (above)
      } else if (ctx().params.lookup("IFS").has_value()) {
        vec<str> kept;
        if (not reorders and null_pieces.size() == v.arr.size()) {
          for (s::size_t k = 0; k < v.arr.size(); ++k)
            if (not null_pieces[k] or not v.arr[k].empty()) kept.push_back(s::move(v.arr[k]));
        } else {
          // Reordered: as many empty words go as whitespace left.
          auto n = static_cast<s::size_t>(s::count(null_pieces.begin(), null_pieces.end(), true));
          for (auto& w : v.arr) {
            if (w.empty() and n > 0) { --n; continue; }
            kept.push_back(s::move(w));
          }
        }
        v.arr = s::move(kept);
      }
    }
    // (e), (V), (Q) and (%) rebuild it too.
    if ((fl.reeval or fl.visible or fl.unquote or fl.prompt) and not reeval_marks) v.drop_tokens();
    // (e), (Q), (%), (g) and (z) untokenize an operand's words too:
    // `${(Q)u:-a*}` and `${(e)u:-a*}` are `a*`.
    if (fl.untokenizes() and not v.words_from_value and not reeval_marks) v.words.clear();
    if (fl.untokenizes() or fl.visible) v.bare_tokens = false;
    // What a :s replacement wrote is expanded now where zsh scans the text
    // again: a value that is all of the word's text, or the words of an array.
    // One element of (A) or (u) is not, but by an outer ${…} it is the value
    // of, nor a word with text beside it (put_value() settles that).
    if (has_code(v) and not lone and (not partial or (v.array and v.arr.size() > 1))) {
      if (auto r = expand_late(v, dq, single or mode != Mode::Word, glob != 0); not r)
        return s::unexpected(r.error());
      // (${=x} split it early; one piece is no array for an outer ${…}.)
      if (split_made == '=' and not list and v.array and v.arr.size() == 1) {
        v.array = false;
        v.scalar = s::move(v.arr[0]);
        v.arr.clear();
      }
      list = list or (v.array and v.arr.size() > 1);
    }
    // With $IFS set and empty, (@) still joins an array that is to be
    // split (it is only nojoin's ${=x} that keeps the elements apart).
    if (eq_split and fl.at and not dq and not rc_expand and v.array and ifs().empty())
      v.join({});
    // (A nested ${…}'s text GLOB_SUBST made active is zsh's tokens already.)
    if ((forced_array or unique_one) and not rc_expand and not dq and not subject_glob
        and one_element(v, eq_split))
      glob = 0;
    // (A :s's code stays a word: an (e) asks whether a split cut it.)
    list = forced_array or (list and not single);
    res.indirect = fl.indirect;
    // In double quotes an operand of no words is an empty one, unless
    // something made the value a scalar; under ${^…} it stays none, but
    // after a (z) or a (P), whose value is a new one (`"${(z)^u:-${a[@]}}"`
    // is one empty word with $a empty).
    if (dq and v.no_word and not list) {
      v.no_word = false;
    } else if (dq and v.no_word and rc_expand and not v.array and v.scalar.empty()) {
      if (not fl.split_words and not fl.indirect) {
        v.make_array({});
        res.keep_separate = true;
      }
      v.no_word = false;
    }
    v.one_piece = not list and not v.subst_code and v.array and v.arr.size() == 1;
    v.array_forced = list and (forced_array or not v.array);
    res.v     = s::move(v);
    res.split = eq_split;
    res.glob  = glob;
    res.rc_expand = rc_expand;
    return res;
  }

  // (z): the shell words of `s`, a newline being `;`.  An array
  // assignment in command position comes apart as zsh's lexer gives it:
  // `y=(`, its elements, `)`.
  // (z) and (Z:opts:).  With c or C a `#` that starts a word starts a
  // comment running to the end of its line, quotes in it included: c keeps
  // it as one word, C drops it.  With n a newline is a blank, not `;`.
  // `lex_opts`: the options the lexer reads (CSH_JUNKIE_QUOTES, …).
  static void z_words(strv s, strv opts, vec<str>& out, const OptionState* lex_opts) {
    // RC_QUOTES would have the lexer rewrite `''` in '…' (rc_quote); (z)
    // gives the words as written, and `'a''b'` is one word either way.
    opt<OptionState> no_rc;
    if (lex_opts and lex_opts->get(OPT_RCQUOTES)) {
      no_rc = *lex_opts;
      no_rc->unset(OPT_RCQUOTES);
      lex_opts = &*no_rc;
    }
    bool keep = opts.find('c') != strv::npos, drop = opts.find('C') != strv::npos;
    bool blank = opts.find('n') != strv::npos;
    if (not keep and not drop) {
      shell_words(s, out, lex_opts, blank, false);
      return;
    }
    // Find the comments: outside quotes and substitutions, at the start
    // of a word (after an unescaped blank).
    s::size_t from = 0;
    bool sq = false, dq = false, word_start = true;
    for (s::size_t k = 0; k < s.size(); ++k) {
      char c = s[k];
      bool start = word_start;
      word_start = false;
      if (sq) { if (c == '\'') sq = false; continue; }
      if (c == '\\') { ++k; continue; }
      if (dq) { if (c == '"') dq = false; continue; }
      if (c == '$' and k + 1 < s.size() and s[k + 1] == '\'') {
        // $'…', where `\'` doesn't end it.
        for (k += 2; k < s.size() and s[k] != '\''; ++k)
          if (s[k] == '\\') ++k;
        continue;
      }
      if (c == '\'') { sq = true; continue; }
      if (c == '"') { dq = true; continue; }
      if (c == '`') {
        for (++k; k < s.size() and s[k] != '`'; ++k)
          if (s[k] == '\\') ++k;
        continue;
      }
      if ((c == '$' or c == '<' or c == '>') and k + 1 < s.size()
          and (s[k + 1] == '(' or (c == '$' and (s[k + 1] == '{' or s[k + 1] == '[')))) {
        auto e = find_close(s, k + 1);
        k = e == strv::npos ? s.size() : e;
        continue;
      }
      if (strv(" \t\n;|&").find(c) != strv::npos) { word_start = true; continue; }
      if (c != '#' or not start) continue;
      auto e = s.find('\n', k);
      if (e == strv::npos) e = s.size();
      shell_words(s.substr(from, k - from), out, lex_opts, blank, true);
      if (keep) out.emplace_back(s.substr(k, e - k));
      from = k = e;   // the newline itself goes with the code after
      if (k >= s.size()) break;
      --k;
    }
    if (from < s.size()) {
      shell_words(s.substr(from), out, lex_opts, blank, true);
    }
  }

  // With `newline_blank` ((Z:n:)) a newline is no `;`, though a command
  // still starts after it (zsh's LEXFLAGS_NEWLINE); with `comments`
  // ((Z:c:), (Z:C:)) a $(…)'s commands have them.
  static void shell_words(strv s, vec<str>& out, const OptionState* lex_opts,
                          bool newline_blank, bool comments) {
    StringInputSource in{str(s)};
    bool command = true;   // the next word starts a simple command
    strv last;             // the text the last word was lexed from
    bool paren_command = false;   // the last `(` started a command
    for (s::size_t from = 0; from < s.size();) {
      auto at = shell_words_at(in, s, from, command, out, lex_opts, newline_blank, comments);
      if (at.last.data()) {
        last = at.last;
        paren_command = at.paren_command;
      }
      from = at.next;
      command = at.command;
    }
    // A backslash at the very end stays (zsh's bufferwords): on the last
    // word, or a word of its own after a blank.
    s::size_t bs = 0;
    while (bs < s.size() and s[s.size() - 1 - bs] == '\\') ++bs;
    if (bs % 2 == 0 or out.empty()) {
      if (bs % 2 == 1) out.push_back("\\");
      return;
    }
    bool at_end = last.data() + last.size() == s.data() + s.size();
    if (at_end and last.size() < bs and last.find_first_not_of('\\') == strv::npos) {
      // The lexer gave the word before the empty one only part of the run
      // (`\\\`): it gets the rest.
      out.pop_back();
      if (not out.empty() and out.back().ends_with('\\')) last = s.substr(s.size() - bs - 1);
      else { out.push_back(str(bs, '\\')); return; }
    }
    if (at_end and (last.size() > bs or (not out.back().empty() and out.back().back() == '\\'))) {
      // The last word was lexed from them: give it back the ones the
      // lexer dropped (`a\\\`, `"a \`), none when it kept them all
      // (`$(a \`, `x=(1 \`).
      s::size_t kept = 0;
      strv w = out.back();
      while (kept < w.size() and w[w.size() - 1 - kept] == '\\') ++kept;
      if (kept < bs) out.back().append(bs - kept, '\\');
      return;
    }
    char prev = s.size() == bs ? ' ' : s[s.size() - 1 - bs];
    bool alone = strv(" \t\n)").find(prev) != strv::npos;
    if (strv(";|&<>(").find(prev) != strv::npos
        or s.substr(0, s.size() - bs).ends_with("&!")) {
      // After an operator the lexer's empty word goes and the backslash
      // is a word (`echo a;\`); after a `(` that starts no command it
      // joins it (`echo (\`).
      if (out.back().empty() or out.back() == "''") out.pop_back();
      if (prev == '(' and not paren_command and not out.empty() and out.back() == "(")
        out.back() += '\\';
      else out.push_back("\\");
      return;
    }
    // (The lexer gives a lone trailing backslash as an empty word.)
    strv before = s.substr(0, s.size() - bs);
    while (not before.empty() and strv(" \t\n").find(before.back()) != strv::npos)
      before.remove_suffix(1);
    // (A `''` that is a whole word, not the end of one: `a'' \`.)
    bool written = before.ends_with("''")
               and (before.size() == 2
                    or strv(" \t\n;|&(").find(before[before.size() - 3]) != strv::npos);
    bool extra = alone and out.back() == "''"
             and (not written or (out.size() >= 2 and out[out.size() - 2] == "''"));
    if (out.back().empty() or extra) out.pop_back();
    if (alone or out.empty() or out.back() == ";") out.push_back("\\");
    else if (out.back().back() != '\\') out.back() += '\\';
  }

  // Where shell_words_at() stopped: the text the last word was lexed from
  // (none when there was no word), where to go on, whether that is in
  // command position, and whether the last `(` was.
  struct ZWordsAt {
    strv      last;
    s::size_t next = 0;
    bool      command = false;
    bool      paren_command = false;
  };

  // shell_words() of s (which `in` holds) from `from`, up to the end of the
  // first `name=(…)` in command position, whose `name=(`, elements and `)`
  // come apart as zsh's lexer gives them, or up to the `(( … ))` that starts
  // there (arith_words()).
  static ZWordsAt shell_words_at(StringInputSource& in, strv s, s::size_t from, bool command,
                                 vec<str>& out, const OptionState* lex_opts,
                                 bool newline_blank, bool comments) {
    in.seek(from);
    Lexer lex{in};
    lex.set_options(lex_opts);
    lex.push_state(comments ? static_cast<LexFlags>(LEX_ACTIVE | LEX_SKIPCOMMENTS) : LEX_ACTIVE);
    strv last;
    bool paren_command = false;
    ForAt for_at = FOR_NONE;
    // In a `[[ … ]]`, and the word before; `repeat` starting a command,
    // its count to come.
    bool cond = false, repeat = false;
    // A redirection before the command's words (or a `for`), then its
    // target (its name): the command is still to come (`> x (a)` gives `(` `a` `)`).
    bool redir_target = false;
    str cond_prev;
    for (;;) {
      s::size_t p0 = lex.pos();
      // After a command's first word a `(` starts a pattern's group, one
      // word with it (zsh's lexer out of command position): not the `((`
      // after a `for`, not after `repeat` or its count, and in a condition
      // after any word (`-n (a)`, `a == (b)`), not where an expression
      // starts (after `[[`, `!`, `(`, `&&`, `||`).
      bool argparen = not command and for_at == FOR_NONE and not repeat
                  and (not cond
                       or not (cond_prev == "[[" or cond_prev == "!" or cond_prev == "("
                               or cond_prev == "&&" or cond_prev == "||"));
      if (argparen) lex.push_state(static_cast<LexFlags>(lex.state() | LEX_ARGPAREN));
      auto tok = lex.next_token();
      if (argparen) lex.pop_state();
      if (tok.is_eof()) return {last, s.size(), command, paren_command};
      strv raw = s.substr(p0, lex.pos() - p0);
      for (;;) {
        if (raw.starts_with(' ') or raw.starts_with('\t')) raw.remove_prefix(1);
        else if (raw.starts_with("\\\n")) raw.remove_prefix(2);
        else break;
      }
      strv prev = s::exchange(last, raw);
      if (tok.is_newline()) {
        if (not newline_blank) out.push_back(";");
        command = true;
        continue;
      }
      // In command position (not a redirection's target) a word's `{` is a
      // token of its own (zsh's gettokstr: `{fd}>x` is `{` `fd` `}` `>`
      // `x`); the rest is lexed again.
      if (command and not redir_target and raw.size() > 1 and raw[0] == '{'
          and not (lex_opts and lex_opts->get(OPT_IGNOREBRACES))) {
        out.emplace_back("{");
        auto at = static_cast<s::size_t>(raw.data() - s.data());
        return {s.substr(at, 1), at + 1, true, paren_command};
      }
      if (tok.type == TokType::TK_DLPAREN) return arith_words(lex, s, raw, for_at, out);
      const str& w = tok.text;
      // `()` is one word, `( )` two (zsh's INOUTPAR).
      if (w == ")" and prev == "(" and not out.empty() and out.back() == "("
          and prev.data() + 1 == raw.data()) {
        out.back() = "()";
        last = {prev.data(), 2};
        continue;
      }
      s::size_t k = param_name_end(w, 0, lex.wide_idents());
      if (k > 0 and k < w.size() and w[k] == '[') {
        auto e = find_close(w, k);
        k = e == strv::npos ? 0 : e + 1;
      }
      if (k < w.size() and w[k] == '+') ++k;
      bool assign = k > 0 and k < w.size() and w[k] == '=';
      bool array = command and assign and w.compare(k, 2, "=(") == 0
               and raw.substr(0, k + 2) == strv(w).substr(0, k + 2);
      bool sep = w == ";" or w == "|" or w == "||" or w == "&&" or w == "&" or w == "|&"
              or w == ";;" or w == ";&" or w == ";|" or w == "&|" or w == "&!" or w == "("
              or w == "{";
      // A reserved word or precommand that a command follows keeps
      // command position.
      bool starts = w == "if" or w == "then" or w == "else" or w == "elif" or w == "do"
                 or w == "while" or w == "until" or w == "!" or w == "time" or w == "fi"
                 or w == "done" or w == "esac" or w == "}" or w == "coproc"
                 or w == "nocorrect" or w == "function" or w == "end";
      if (w == "(") paren_command = command;
      for_at = w != "for" ? FOR_NONE : command ? FOR_COMMAND : FOR_WORD;
      // (A command starts after the `]]` too: `[[ a ]] (c)`.)
      bool cond_end = cond and w == "]]";
      if (command and w == "[[") cond = true;
      else if (cond_end) cond = false;
      cond_prev = w;
      // (After `repeat N` a command starts.)
      bool count = s::exchange(repeat, command and w == "repeat");
      // (So does one after a loop's name, as after a redirection's target.)
      bool target = s::exchange(redir_target,
                                command and (w == "for" or w == "foreach" or w == "select"
                                             or (tok.type == TokType::TK_REDIR
                                                 and w.find('(') == str::npos)));
      // (A redirection there leaves the name's place: `for >x (a b)`.)
      command = sep or count or cond_end
             or (command and not (target and redir_target)
                 and (assign or starts or target or redir_target));
      // (z) has no comments: one the lexer dropped from a word (`$(a # b)`,
      // `local a=(1 # x)`) stays.
      if (not array and raw.find("$(") != strv::npos
          and not substs_parse(raw, lex_opts, comments)) {
        // From the error on, the rest is one word.
        auto at = static_cast<s::size_t>(raw.data() - s.data());
        out.emplace_back(s.substr(at));
        return {s.substr(at), s.size(), command};
      }
      if (not array) {
        if (w == "&!") {
          out.emplace_back("&|");   // as zsh writes it
        } else if (auto e = w.find('}'); tok.type == TokType::TK_REDIR and w.starts_with('{')
                                          and e != str::npos and e + 1 < w.size()
                                          and w.find('(', e) == str::npos) {
          // `{fd}>`: zsh's lexer gives the word and the operator; its
          // parser makes the pair the redirection.
          out.emplace_back(w.substr(0, e + 1));
          out.emplace_back(w.substr(e + 1));
        } else {
          out.emplace_back(raw.find('#') != strv::npos and raw != w ? str(raw) : w);
        }
        continue;
      }
      out.push_back(w.substr(0, k + 2));
      auto at = static_cast<s::size_t>(raw.data() - s.data());
      s::size_t end = array_words(s, at + k + 2, out, lex_opts, comments);
      return {s.substr(at, end - at), end, command};
    }
  }

  // Whether each $(…) of the word `w` parses: zsh's lexer parses one's
  // commands as it reads it (skipcomm), and (z) stops splitting at one
  // that doesn't (`echo $(|||) bar` gives `echo` and `$(|||) bar`).  In
  // "…" a `'` is a character; comments only with (Z:c:) or (Z:C:).
  static bool substs_parse(strv w, const OptionState* lex_opts, bool comments) {
    bool dq = false;
    for (s::size_t k = 0; k + 1 < w.size(); ++k) {
      char c = w[k];
      if (c == '\\') {
        ++k;
      } else if (c == '"') {
        dq = not dq;
      } else if (c == '`') {
        // (Nothing in backquotes is parsed then, in "…" too.)
        for (++k; k < w.size() and w[k] != '`'; ++k)
          if (w[k] == '\\') ++k;
      } else if (c == '\'' and not dq) {
        auto e = w.find('\'', k + 1);
        if (e == strv::npos) return true;
        k = e;
      } else if (c == '$' and w[k + 1] == '\'' and not dq) {
        // $'…', where `\'` doesn't end it.
        for (k += 2; k < w.size() and w[k] != '\''; ++k)
          if (w[k] == '\\') ++k;
      } else if (c == '$' and w[k + 1] == '(' and (k + 2 >= w.size() or w[k + 2] != '(')) {
        auto e = find_close(w, k + 1);
        if (e == strv::npos) return true;
        strv body = w.substr(k + 2, e - k - 2);
        StringInputSource in{str(body)};
        Lexer lex{in};
        lex.set_options(lex_opts);
        if (comments) lex.push_state(LEX_SKIPCOMMENTS);
        Parser parser{lex};
        // (Input that ends too early is no error: `$(if)`.)
        if (not parser.parse() and not parser.incomplete() and not lex.incomplete()) return false;
        if (not substs_parse(body, lex_opts, comments)) return false;
        k = e;
      }
    }
    return true;
  }

  // What the word before a `((` was: `for` starting a command, `for` as
  // an argument, or neither.
  enum ForAt : s::uint8_t { FOR_NONE, FOR_COMMAND, FOR_WORD };

  // After a `((` token whose text is `raw`: `(( … ))` as one word, as zsh
  // has it; after a `for` that starts a command, `((`, each part with its
  // `;`, and `))`; after `for` as an argument, `((` and the words after it.
  // An unclosed one is the rest of the text, or `(` `(` when a `)` that is
  // not `))` ends it (`(( a ) b`).
  static ZWordsAt arith_words(Lexer& lex, strv s, strv raw, ForAt for_at, vec<str>& out) {
    auto at = static_cast<s::size_t>(raw.data() - s.data());
    s::size_t inner = lex.pos();
    if (for_at == FOR_WORD) {
      out.emplace_back("((");
      return {raw, inner, false};
    }
    // The three expressions, as zsh's lexer reads them: the first two each
    // up to a `;` outside parentheses (a backslash quotes the next
    // character, a quote is a character; a `$(…)` is read whole), the
    // third the rest.
    auto parts = [&](strv text) {
      out.emplace_back("((");
      for (int k = 0; k < 3; ++k) {
        while (not text.empty() and strv(" \t\n").find(text[0]) != strv::npos)
          text.remove_prefix(1);
        if (text.empty()) break;
        s::size_t n = text.size();
        int depth = 0;
        for (s::size_t j = 0; k < 2 and j < text.size(); ++j) {
          char c = text[j];
          if (c == '\\') {
            ++j;
          } else if (c == '$' and j + 2 < text.size() and text[j + 1] == '('
                     and text[j + 2] != '(') {
            s::size_t e = cmdsubst_close(text.substr(j + 2), WordsUncommented,
                                           OperandBraces == BraceText::IN_PROGRAM);
            if (e != strv::npos) j += 2 + e;
            else ++depth;
          } else if (c == '(') {
            ++depth;
          } else if (c == ')') {
            --depth;
          } else if (c == ';' and depth <= 0) {
            n = j + 1;
            break;
          }
        }
        out.emplace_back(text.substr(0, n));
        text.remove_prefix(n);
      }
    };
    if (not lex.read_arith()) {
      int depth = 0;
      for (s::size_t i = inner; i < s.size(); ++i) {
        if (s[i] == '(') {
          ++depth;
        } else if (s[i] == ')' and depth > 0) {
          --depth;
        } else if (s[i] == ')' and (i + 1 == s.size() or s[i + 1] != ')')) {
          out.insert(out.end(), {"(", "("});
          return {s.substr(at, 2), inner, false};
        }
      }
      if (for_at == FOR_COMMAND) parts(s.substr(inner));
      else out.emplace_back(s.substr(at));
      return {s.substr(at), s.size(), false};
    }
    s::size_t end = lex.pos();
    strv word = s.substr(at, end - at);
    if (for_at == FOR_NONE) {
      // (A command starts after the arithmetic command.)
      out.emplace_back(word);
      return {word, end, true};
    }
    parts(s.substr(inner, end - 2 - inner));
    out.emplace_back("))");
    return {word, end, true};
  }

  // The elements of the `name=(…)` whose text starts at s[i], and its `)`,
  // for (z), as zsh's lexer gives them: words split at blanks, at newlines
  // (`;`) and at the `;` `|` `&` `<` `>` operators, outside quotes,
  // substitutions and parentheses (but `;`, `&`, `<` and `>` in those too,
  // which they leave open).  A `#` is a plain character, a
  // backslash-newline is dropped, and an unclosed quote or substitution
  // runs to the end, as does an element from a `$(…)` that doesn't parse
  // on (`a=(1 $(|||) 2) b` gives `a=(`, `1` and `$(|||) 2) b`).  Returns
  // where the `)` ends (the end of s if none).
  static s::size_t array_words(strv s, s::size_t i, vec<str>& out,
                               const OptionState* lex_opts, bool comments) {
    str cur;
    int depth = 0;
    bool command = false;   // after a newline or an operator
    auto flush = [&] {
      if (not cur.empty()) {
        // An assignment keeps command position, any other word ends it.
        auto eq = cur.find('=');
        command = command and eq != str::npos and assign_open(strv(cur).substr(0, eq + 1));
        out.push_back(s::move(cur));
      }
      cur.clear();
    };
    for (; i < s.size(); ++i) {
      char c = s[i];
      char n = i + 1 < s.size() ? s[i + 1] : '\0';
      if (c == '\\' and n == '\n') { ++i; continue; }
      s::size_t e = strv::npos;
      bool quoted = true;
      if (c == '\\' and i + 1 < s.size()) e = i + 1;
      else if (c == '\'') e = s.find('\'', i + 1);
      else if (c == '"') e = dquote_end(s, i);
      else if (c == '`' or (c == '$' and n == '\'')) {
        for (e = i + 1 + (c == '$'); e < s.size() and s[e] != (c == '$' ? '\'' : '`'); ++e)
          if (s[e] == '\\') ++e;
        if (e >= s.size()) e = strv::npos;
      } else if (c == '$' and strv("({[").find(n) != strv::npos and n != '\0') {
        e = find_close(s, i + 1);
        if (n == '(' and not substs_parse(s.substr(i, e == strv::npos ? e : e - i + 1),
                                          lex_opts, comments)) {
          cur += s.substr(i);
          flush();
          return s.size();
        }
      } else {
        quoted = false;
      }
      if (quoted) {
        if (e == strv::npos) e = s.size() - 1;
        cur += s.substr(i, e - i + 1);
        i = e;
        continue;
      }
      if (c == '<' or c == '>') {
        s::size_t to = c == '<' ? numeric_range_end(s, i) : strv::npos;
        if (n == '(') to = find_close(s, i + 1);
        if (to != strv::npos) {
          cur += s.substr(i, to - i + 1);
          i = to;
          continue;
        }
      }
      if (c == ';' or c == '&' or c == '<' or c == '>') depth = 0;
      if (depth == 0) {
        if (c == ')') { flush(); out.push_back(")"); return i + 1; }
        if (c == ' ' or c == '\t' or c == '\n') {
          flush();
          if (c == '\n') { out.push_back(";"); command = true; }
          continue;
        }
        if (strv(";|&<>").find(c) != strv::npos) {
          // An operator is a word of its own; a file descriptor's digits
          // go with a redirection (`1>`).
          bool fd = (c == '<' or c == '>') and not cur.empty()
                and cur.find_first_not_of("0123456789") == str::npos;
          if (not fd) flush();
          strv two = s.substr(i, 2);
          bool pair = two == ";;" or two == "||" or two == "&&" or two == "|&" or two == ">>"
                   or two == "<<" or two == ">&" or two == "<&" or two == "&>" or two == ">|"
                   or two == ";&" or two == ";|" or two == "&|" or two == "&!";
          cur += two == "&!" ? "&|" : s.substr(i, pair ? 2 : 1);   // `&!` as zsh writes it
          i += pair ? 1 : 0;
          flush();
          command = not fd;
          continue;
        }
      }
      if (c == '(' and n == ')' and depth == 0) {
        // `()` is a word of its own (`f()` is `f` `()`).
        flush();
        out.push_back("()");
        ++i;
        continue;
      }
      if (c == '(' and depth == 0 and command and assign_open(cur)) {
        // After a newline or an operator a `name=(` starts an array of its
        // own (`a=(b\nc=(d e) f)`); elsewhere it is a word with parentheses.
        cur += c;
        flush();
        i = array_words(s, i + 1, out, lex_opts, comments) - 1;
        continue;
      }
      if (c == '(') ++depth;
      else if (c == ')') --depth;
      cur += c;
    }
    flush();
    return s.size();
  }

  // Whether `w` is `name=` or `name+=`, which a `(` makes an array's start.
  static bool assign_open(strv w) {
    if (w.ends_with("+=")) w.remove_suffix(2);
    else if (w.ends_with('=')) w.remove_suffix(1);
    else return false;
    if (w.empty() or not is_name_start(w[0])) return false;
    for (char c : w) if (not is_name_char(c)) return false;
    return true;
  }

  // Index of the `>` that ends a numeric glob `<lo-hi>` at s[i], else npos.
  static s::size_t numeric_range_end(strv s, s::size_t i) {
    s::size_t k = i + 1;
    while (k < s.size() and s::isdigit(static_cast<unsigned char>(s[k]))) ++k;
    if (k >= s.size() or s[k] != '-') return strv::npos;
    for (++k; k < s.size() and s::isdigit(static_cast<unsigned char>(s[k])); ++k) {}
    return k < s.size() and s[k] == '>' ? k : strv::npos;
  }
};

// ---------------------------------------------------------------------------
// Brace expansion.
// ---------------------------------------------------------------------------

// zsh's BRACE_CCL set: the characters of `{…}`, `x-y` adding a range.
vec<char> brace_ccl(strv t) {
  bool in[256] = {};
  int last = -1;
  for (s::size_t k = 0; k < t.size(); ++k) {
    int c = static_cast<unsigned char>(t[k]);
    int next = k + 1 < t.size() ? static_cast<unsigned char>(t[k + 1]) : -1;
    if (c == '-' and last >= 0 and next >= 0 and last <= next) {
      while (last < next) in[last++] = true;
      last = -1;
    } else {
      in[last = c] = true;
    }
  }
  vec<char> out;
  for (int c = 0; c < 256; ++c) if (in[c]) out.push_back(static_cast<char>(c));
  return out;
}

// Brace expansion follows zsh's hasbraces() and xpandbraces() (glob.c).
// An active brace or comma is one written unquoted in the script (Field::put
// keeps those of a value literal); has_braces() makes literal the ones
// that cannot take part in an expansion, as zsh untokenizes them.
struct BraceScan {
  struct CharRange { char32_t from, to; };
  struct Number { s::int64_t value; s::size_t end; };

  // Scans field.text up to `end`, the end of the range being expanded.
  BraceScan(Field& field, s::size_t end) : f{field}, n{end} {}

  bool tok(s::size_t k, char c) const { return k < n and f.text[k] == c and not f.lit[k]; }
  bool digit(s::size_t k) const {
    return k < n and s::isdigit(static_cast<unsigned char>(f.text[k]));
  }
  bool dots(s::size_t k) const { return k + 1 < n and f.text[k] == '.' and f.text[k + 1] == '.'; }
  void literal(s::size_t k) { f.lit[k] = true; }

  // zsh's bracechardots(): `{x..y}` with single characters, at f.text[p].
  opt<CharRange> char_dots(s::size_t p, bool mb) const {
    s::size_t q = p + 1;
    auto take = [&](char32_t& c) {
      if (q >= n or tok(q, '{')) return false;
      s::size_t len = 1;
      c = mb ? utf8_decode(f.text, q, len) : static_cast<unsigned char>(f.text[q]);
      q += len;
      return not (mb and c >= 0x80 and len == 1);   // no character: WEOF
    };
    char32_t a = 0, b = 0;
    if (not take(a) or not dots(q)) return s::nullopt;
    q += 2;
    if (not take(b) or not tok(q, '}')) return s::nullopt;
    return CharRange{a, b};
  }

  // zsh's hasbraces() from f.text[from]: whether an expansion is left.
  bool has_braces(s::size_t from, bool ccl, bool mb) {
    if (ccl) {
      int bc = 0;
      for (s::size_t k = from; k < n; ++k) {
        if (tok(k, '{')) {
          if (bc == 0 and tok(k + 1, '}')) { literal(k); literal(k + 1); ++k; }
          else ++bc;
        } else if (tok(k, '}')) {
          if (bc == 0) literal(k);
          else if (--bc == 0) return true;
        }
      }
      return false;
    }
    constexpr s::size_t NO = static_cast<s::size_t>(-1);
    s::size_t lbr = NO, mbr = NO, comma = NO, i = from;
    // zsh's loop always ends; the bound only guards against a slip here.
    for (s::size_t steps = 0; steps < 64 * (n + 1) * (n + 1) + 1024; ++steps) {
      if (i >= n) {
        if (lbr != NO) literal(lbr);
        if (mbr == NO and comma == NO) return false;
        i = comma != NO ? comma : n + 1;
        if (mbr != NO and mbr < i) i = mbr;
        lbr = mbr = comma = NO;
        continue;
      }
      s::size_t p = i++;
      if (tok(p, '{')) {
        if (lbr == NO) {
          if (char_dots(p, mb)) return true;
          lbr = p;
          // {n..m} and {n..m..s}, digits in at least one end.
          if (i < n and f.text[i] == '-') ++i;
          while (digit(i)) ++i;
          for (int part = 0; part < 2 and dots(i); ++part) {
            i += 2;
            if (i < n and f.text[i] == '-') ++i;
            while (digit(i)) ++i;
            if (tok(i, '}') and (digit(lbr + 1) or digit(i - 1))) return true;
          }
        } else {
          s::size_t k = p;
          int level = 1;
          while (++k < n and level)
            if (tok(k, '{')) ++level;
            else if (tok(k, '}')) --level;
          if (level) {   // never closed: neither is a brace
            literal(lbr);
            literal(p);
            i = comma != NO ? comma : k;
            if (mbr != NO and mbr < i) i = mbr;
            lbr = mbr = comma = NO;
          } else {
            i = k;
            if (mbr == NO) mbr = p;
          }
        }
      } else if (tok(p, '}')) {
        if (lbr == NO) {
          literal(p);
        } else if (comma != NO) {
          return true;
        } else {
          literal(lbr);
          literal(p);
          if (mbr != NO) i = mbr;
          mbr = lbr = NO;
        }
      } else if (tok(p, ',')) {
        if (lbr == NO) literal(p);
        else if (comma == NO) comma = p;
      }
    }
    return false;
  }

  // zsh's zstrtol() for a sequence: an optional sign and digits,
  // saturating; the end is where the digits stop.
  Number number(s::size_t k) const {
    bool neg = k < n and f.text[k] == '-';
    if (k < n and (f.text[k] == '-' or f.text[k] == '+')) ++k;
    // Saturating at INT64_MAX, or at INT64_MIN for a negative number.
    s::uint64_t limit = static_cast<s::uint64_t>(INT64_MAX) + (neg ? 1 : 0);
    s::uint64_t v = 0;
    for (; digit(k); ++k) {
      auto d = static_cast<s::uint64_t>(f.text[k] - '0');
      v = v > (limit - d) / 10 ? limit : v * 10 + d;
    }
    if (neg) return {static_cast<s::int64_t>(0 - v), k};
    return {static_cast<s::int64_t>(v), k};
  }

  // The words of `{n..m}`/`{n..m..s}` opened at g and closed at c, as
  // xpandbraces makes them, or nothing when the text is not one.
  opt<vec<str>> sequence(s::size_t g, s::size_t c, int dotdot) const {
    auto [rstart, d1] = number(g + 1);
    if (d1 == g + 1 or not dots(d1)) return s::nullopt;
    auto [rend, p] = number(d1 + 2);
    if (p == d1 + 2) return s::nullopt;
    s::int64_t rincr = 1;
    s::size_t wid1 = d1 - g - 1, wid2 = c - d1 - 2, wid3 = 0, d2 = s::size_t(-1);
    if (p != c) {
      wid2 = p - d1 - 2;
      d2 = p;
      if (dotdot != 2 or not dots(p)) return s::nullopt;
      auto [inc, e] = number(p + 2);
      // zsh keeps the step in an int (so {1..10..4294967298} steps by 2
      // there); a full int64 step cannot turn a huge range into billions
      // of words.
      rincr = inc;
      wid3 = e - d2 - 2;
      if (e != c or rincr == 0) return s::nullopt;
    }
    auto zero_at = [&](s::size_t k) {
      return k < n and (f.text[k] == '0' or (f.text[k] == '-' and k + 1 < n and f.text[k + 1] == '0'));
    };
    int minw = static_cast<int>(zero_at(g + 1) ? wid1 : zero_at(d1 + 2) ? wid2
                                : d2 != s::size_t(-1) and zero_at(d2 + 2) ? wid3 : 0);
    bool rev = false;
    if (rincr < 0) { rincr = rincr == INT64_MIN ? INT64_MAX : -rincr; rev = not rev; }
    using U = s::uint64_t;
    auto step = static_cast<U>(rincr);
    if (rstart > rend) {
      s::swap(rstart, rend);
      rev = not rev;
    } else if (rincr > 1) {
      rend = static_cast<s::int64_t>(static_cast<U>(rend)
                                     - (static_cast<U>(rend) - static_cast<U>(rstart)) % step);
    }
    vec<str> out;
    char buf[32];
    for (s::int64_t v = rend;;) {
      s::snprintf(buf, sizeof buf, "%0*lld", minw, static_cast<long long>(v));
      out.emplace_back(buf);
      if (static_cast<U>(v) - static_cast<U>(rstart) < step) break;
      v = static_cast<s::int64_t>(static_cast<U>(v) - step);
    }
    // Made highest first; zsh lists them lowest first unless reversed.
    if (not rev) s::reverse(out.begin(), out.end());
    return out;
  }

  Field&    f;
  s::size_t n;
};

// The words f.text[lo, hi) expands to: xpandbraces on the first
// expansion has_braces() finds, then on the rest.  The groups of a word
// are expanded left to right as one product, the first varying slowest,
// which is zsh's order; only an expansion's own alternatives recurse.
void brace_range(Field& f, s::size_t lo, s::size_t hi, bool ccl, bool mb,
                 vec<Field>& out)
{
  struct Group {
    s::size_t size() const { return alts.empty() ? words.size() : alts.size(); }

    s::size_t  open, close;
    vec<Field> alts;    // alternatives, each expanded
    vec<str>   words;   // or the words of a sequence or BRACE_CCL set
  };
  // The scan marks literal braces in `f` itself: the ranges recursed on
  // are disjoint, and each is scanned only after the text before it, as
  // zsh scans each new word.
  BraceScan bs{f, hi};
  vec<Group> groups;
  for (s::size_t pos = lo; pos < hi and bs.has_braces(pos, ccl, mb);) {
    s::size_t g = pos;
    while (not bs.tok(g, '{')) ++g;
    // Match the brace, counting the commas and `..` at its top.
    int bc = 0, comma = 0, dotdot = 0;
    s::size_t c = g;
    for (; c < hi; ++c) {
      if (bs.tok(c, '{')) {
        ++bc;
      } else if (bs.tok(c, '}')) {
        if (--bc == 0) break;
      } else if (bc == 1) {
        if (bs.tok(c, ',')) ++comma;
        else if (bs.dots(c)) { ++dotdot; ++c; }
      }
    }
    if (c >= hi) break;
    // A group that is the whole range puts its words straight into `out`,
    // so deep nesting moves words up instead of copying them per level.
    bool whole = groups.empty() and g == lo and c + 1 == hi;
    Group grp{g, c, {}, {}};
    strv inner = strv(f.text).substr(g + 1, c - g - 1);
    bool done = false;
    if (not comma and dotdot) {
      if (auto r = bs.char_dots(g, mb)) {
        // Each character as zsh's wcs_nicechar shows it: a control
        // character is `^X` (`\n`, `\t`, `^?`), one that doesn't print
        // `\uXXXX`, as xpandbraces makes them.
        for (char32_t k = r->from;;) {
          str ch;
          if (mb) utf8_append(ch, k);
          else    ch = str(1, static_cast<char>(k));
          grp.words.push_back(nice_format(ch));
          if (k == r->to) break;
          if (r->from <= r->to) ++k;
          else                  --k;
        }
        done = true;
      } else if (auto seq = bs.sequence(g, c, dotdot)) {
        grp.words = s::move(*seq);
        done = true;
      }
    }
    if (not done and not comma and ccl) {
      for (char ch : brace_ccl(inner)) grp.words.emplace_back(1, ch);
      done = not grp.words.empty();
    }
    if (not done) {
      // Comma alternatives, or the text alone (`{1..3..}` gives `1..3..`).
      vec<Field>& into = whole ? out : grp.alts;
      s::size_t first = into.size();
      s::size_t st = g + 1;
      int cnt = 0;
      for (s::size_t k = g + 1; k <= c; ++k) {
        if (k < c and bs.tok(k, '{')) ++cnt;
        else if (k < c and bs.tok(k, '}')) --cnt;
        else if (k == c or (cnt == 0 and bs.tok(k, ','))) {
          // Nesting that would run the stack out stays as it is.
          if (not stack_low()) {
            brace_range(f, st, k, ccl, mb, into);
          } else {
            into.push_back(f.slice(st, k));
          }
          st = k + 1;
        }
      }
      if (whole) {
        for (s::size_t k = first; k < out.size(); ++k) out[k].quoted = out[k].brace_word = true;
        return;
      }
    }
    groups.push_back(s::move(grp));
    pos = c + 1;
  }
  if (groups.empty()) {
    out.push_back(lo == 0 and hi == f.text.size() ? f : f.slice(lo, hi));
    return;
  }

  // Every combination, as an odometer whose last group turns fastest.
  vec<s::size_t> at(groups.size(), 0);
  for (;;) {
    Field w;
    s::size_t pos = lo;
    for (s::size_t k = 0; k < groups.size(); ++k) {
      const Group& g = groups[k];
      w.append(f, pos, g.open);
      if (g.alts.empty()) w.put(strv(g.words[at[k]]), true);
      else                w.append(g.alts[at[k]]);
      pos = g.close + 1;
    }
    w.append(f, pos, hi);
    w.quoted = w.brace_word = true;   // a word of a brace expansion stays when empty
    out.push_back(s::move(w));
    s::size_t k = groups.size();
    while (k > 0 and ++at[k - 1] == groups[k - 1].size()) at[--k] = 0;
    if (k == 0) break;
  }
}

void brace_expand(Field w, bool ccl, bool mb, vec<Field>& out) {
  // zsh's lexer makes a `}` a brace only while more `{` than `}` came
  // before it; any other `}` is plain text.
  int  open = 0;
  bool any  = false;
  for (s::size_t k = 0; k < w.text.size(); ++k) {
    if (w.lit[k]) continue;
    if (w.text[k] == '{') ++open, any = true;
    else if (w.text[k] == '}' and open-- == 0) { open = 0; w.lit[k] = true; }
  }
  if (not any) {   // (most words)
    out.push_back(s::move(w));
    return;
  }
  brace_range(w, 0, w.text.size(), ccl, mb, out);
}

// Where the bracket expressions of a pattern's text end.
struct BracketEnds {
  explicit BracketEnds(strv t) : text{t}, last_class{t.rfind(":]")} {}

  // As pattern::bracket_end.  After a `[` that nothing closes a later one can
  // only end at a `:]` (`[[:alpha:]`), so the text isn't read again past the
  // last of those.
  s::size_t operator()(s::size_t k) {
    if (unclosed and (last_class == strv::npos or k > last_class)) return strv::npos;
    s::size_t e = pattern::bracket_end(text, k);
    unclosed = unclosed or e == strv::npos;
    return e;
  }

  strv      text;
  s::size_t last_class;
  bool      unclosed = false;
};

// search_pattern() under SH_GLOB: its active `(` and `<` characters, but a
// KSH_GLOB group's, and a `)` that closes no group but where a piece starts
// (an alternative, or what follows a bracket expression, `*`, `?`, a group,
// and with `extended` a `#` or `^`), where zsh's patcomppiece ends the
// pattern and patcompile fails (unopened_paren finds it).
str sh_glob_pattern(strv text, bool ksh_glob, bool extended) {
  str out;
  BracketEnds bracket_end{text};
  int groups = 0;            // KSH_GLOB groups open
  bool piece_start = true;   // a piece of the pattern ended, or none was read
  for (s::size_t k = 0; k < text.size(); ++k) {
    char c = text[k];
    bool at_start = s::exchange(piece_start, false);
    if (c == '\\' and k + 1 < text.size()) {
      out += c;
      out += text[++k];
      continue;
    }
    if (c == '[') {   // (a bracket expression as it is)
      if (s::size_t e = bracket_end(k); e != strv::npos) {
        out.append(text.substr(k, e - k));
        k = e - 1;
        piece_start = true;
        continue;
      }
    }
    bool group = c == '(' and ksh_glob and k > 0 and strv("*?+!@").find(text[k - 1]) != strv::npos;
    if (group) ++groups;
    bool text_close = c == ')' and groups == 0 and not at_start;
    piece_start = group or c == '|' or c == '*' or c == '?' or (c == ')' and groups > 0)
               or (extended and (c == '#' or c == '^'));
    if (c == ')' and groups > 0) --groups;
    if ((c == '(' and not group) or c == '<' or text_close) out += '\\';
    out += c;
  }
  return out;
}

// Whether the pattern text has a `)` that closes nothing: `x|)x`.
bool unopened_paren(strv text) {
  BracketEnds bracket_end{text};
  int depth = 0;
  for (s::size_t k = 0; k < text.size(); ++k) {
    char c = text[k];
    if (c == '\\') ++k;
    else if (c == '[') {
      if (s::size_t e = bracket_end(k); e != strv::npos) k = e - 1;
    }
    else if (c == '(') ++depth;
    else if (c == ')' and depth-- == 0) return true;
  }
  return false;
}

// Whether the pattern text has an alternative, an exclusion or a `^` at its
// top level, outside parentheses.
bool top_level_alternative(strv text) {
  BracketEnds bracket_end{text};
  int depth = 0;
  for (s::size_t k = 0; k < text.size(); ++k) {
    char c = text[k];
    if (c == '\\') ++k;
    else if (c == '[') {
      if (s::size_t e = bracket_end(k); e != strv::npos) k = e - 1;
    }
    else if (c == '(') ++depth;
    else if (c == ')') --depth;
    else if ((c == '|' or c == '~' or c == '^') and depth == 0) return true;
  }
  return false;
}

}  // namespace

bool unclosed_group(strv text) {
  BracketEnds bracket_end{text};
  int depth = 0;
  for (s::size_t k = 0; k < text.size(); ++k) {
    char c = text[k];
    if (c == '\\') ++k;
    else if (c == '[') {
      if (s::size_t e = bracket_end(k); e != strv::npos) k = e - 1;
    }
    else if (c == '(') ++depth;
    else if (c == ')' and depth > 0) --depth;
  }
  return depth > 0;
}

SearchPattern search_pattern(strv text, bool scalar, const OptionState& opts, bool extended) {
  SearchPattern sp{opts.get(OPT_SHGLOB)
                       ? sh_glob_pattern(text, opts.get(OPT_KSH_GLOB), extended) : str(text)};
  sp.none = unopened_paren(sp.text) or unclosed_group(sp.text);
  sp.whole = scalar and top_level_alternative(sp.text);
  s::size_t l = sp.text.size();
  bool star = l > 0 and sp.text[l - 1] == '*' and not (l > 1 and sp.text[l - 2] == '\\');
  if (sp.whole and not star) sp.text += '*';
  return sp;
}

s::int64_t subscript_search(const SubscriptSearch& q, const vec<str>* arr, strv scalar,
                            strv text, const CompiledPattern& pat, bool multibyte) {
  return search_in(q, arr, Chars{arr ? strv{} : scalar, multibyte}, text, pat, false);
}

s::int64_t subscript_search_end(const SubscriptSearch& q, strv scalar, strv text,
                                const OptionState& opts, bool extended) {
  Chars cs{scalar, opts.multibyte()};
  s::int64_t n = static_cast<s::int64_t>(cs.size());
  if (n == 0) return 0;
  bool backward = q.backward();
  s::int64_t beg = q.begin ? (*q.begin > 0 ? *q.begin - 1 : *q.begin) : 0;
  if (beg < 0) beg += n;
  s::int64_t miss = backward ? 0 : n + 1;
  if (beg < 0 or beg >= n) return miss;
  if (backward and not q.begin) beg = n;
  // (The `*` comes first: under KSH_GLOB `(a|b)` is then `*(a|b)`.)
  str starred = text.starts_with('*') ? str(text) : "*" + str(text);
  SearchPattern search = search_pattern(starred, false, opts, extended);
  if (not q.exact and (search.none or text.starts_with(')'))) return miss;
  auto pat = CompiledPattern::compile(search.text, false, extended, opts.multibyte());
  // Each start is a string of its own, for (#e) and [[:INCOMPLETE:]] too;
  // (INVALID, which a character cut short there isn't); without them the
  // ends of all that match are found in one run.
  bool at_once = not q.exact and pat.ordered_ends() and starred.find("(#e") == str::npos
             and starred.find("[:IN") == str::npos;
  vec<s::size_t> ends = at_once ? pat.prefix_ends(scalar) : vec<s::size_t>{};
  auto hit_at = [&](s::size_t end) {
    if (at_once) return s::binary_search(ends.begin(), ends.end(), end);
    strv start = scalar.substr(0, end);
    return q.exact ? start.ends_with(text) : pat.matches(start);
  };
  s::int64_t left = s::max<s::int64_t>(q.nth < 0 ? -q.nth : q.nth, 1);
  for (s::int64_t k = beg; backward ? k >= 0 : k <= n; k += backward ? -1 : 1)
    if (hit_at(cs.pos(static_cast<s::size_t>(k))) and --left == 0) return k;
  return miss;
}

namespace {

// Where a bound is, as zsh's getarg returns it: of an array the element,
// from 1; of a scalar the bytes up to the character's or word's end (the
// first bound's: `prev` before it starts).
struct BoundAt {
  s::int64_t at = 0;
  s::int64_t prev = 1, next = 1;   // the character's length, and the next one's
  s::int64_t word_end = 0;         // where the word a first bound is ends
};

struct BoundReader {
  BoundReader(const vec<str>* words, strv scalar, const OptionState& options, bool extglob,
              strv separators)
      : arr{words}, cs{words ? strv{} : scalar, options.multibyte()}, opts{options},
        extended{extglob}, ifs{separators} {}

  BoundAt read(const SubscriptBound& b, bool second) const {
    if (b.find) return b.words and not arr ? find_word(b, second) : find(b, second);
    s::int64_t n = b.index;
    if (opts.get(OPT_KSH_ARRAYS) and n >= 0 and n < s::numeric_limits<s::int64_t>::max()) ++n;
    if (arr) return {.at = n};
    return b.words ? word(b, n, second) : character(n);
  }

  // The first or second bound's search.
  BoundAt find(const SubscriptBound& b, bool second) const {
    strv scalar = cs.s;
    // (A pattern that can match nothing: SubscriptSearch::none.)
    if (b.search.none)
      return {.at = b.search.backward() or scalar.empty() ? 0 : bytes() + 1};
    if (second and not arr) {
      s::int64_t end = subscript_search_end(b.search, scalar, b.text, opts, extended);
      if (end > static_cast<s::int64_t>(cs.size())) return {.at = bytes() + 1};
      return {.at = byte(end)};
    }
    s::int64_t k = search(b, arr);
    if (arr) return {.at = k};
    if (k < 1) return {};
    if (k > static_cast<s::int64_t>(cs.size())) return {.at = bytes() + 1};
    return {.at = byte(k), .prev = byte(k) - byte(k - 1), .next = next_length(k)};
  }

  s::int64_t search(const SubscriptBound& b, const vec<str>* in) const {
    SearchPattern pattern = b.search.exact ? SearchPattern{b.text}
                                           : search_pattern(b.text, not in, opts, extended);
    SubscriptSearch q = b.search;
    q.none  = pattern.none;
    q.whole = pattern.whole;
    auto pat = CompiledPattern::compile(pattern.text, false, extended, opts.multibyte());
    return search_in(q, in, cs, b.text, pat, false);
  }

  // A search among the scalar's words.
  BoundAt find_word(const SubscriptBound& b, bool second) const {
    const str* sep = b.sep ? &*b.sep : nullptr;
    auto fields = word_fields(cs.s, sep, ifs, opts.multibyte());
    auto n = static_cast<s::int64_t>(fields.size());
    s::int64_t beg = b.search.begin.value_or(0);
    beg = beg < 0 ? beg + n : s::max<s::int64_t>(beg - 1, 0);
    bool back = b.search.backward();
    if (b.search.begin and back and beg < 0) return {};
    if (not back and beg >= n) return {.at = n + 1};
    s::int64_t k = 0;
    // (A start past the last word going back, or before the first going
    // forward, looks at no word, but isn't a miss.)
    if ((back and not b.search.begin and n > 0) or (beg >= 0 and beg < n)) {
      k = search(b, &fields);
      if (k < 1 or k > n) return {};
    }
    // The word found again among those that aren't empty (findword), as
    // long as the field; a second bound ends before the word after it.
    if (second) ++k;
    if (k < 1) return {.at = second ? -1 : 0};
    auto spans = find_words(cs.s, sep, ifs, opts.multibyte(), static_cast<s::size_t>(k));
    if (static_cast<s::size_t>(k) > spans.size()) return {.at = second ? -1 : 0};
    auto start = static_cast<s::int64_t>(spans.back().first);
    if (second) return {.at = start - 1};
    auto len = static_cast<s::int64_t>(fields[static_cast<s::size_t>(k - 1)].size());
    return {.at = start + 1, .word_end = start + len};
  }

  // The scalar's word `n`: one past the last is the last.
  BoundAt word(const SubscriptBound& b, s::int64_t n, bool second) const {
    const str* sep = b.sep ? &*b.sep : nullptr;
    s::int64_t count = wordcount(cs.s, sep, false, ifs, opts.multibyte());
    if (n < 0) n += count + 1;
    n = s::min(s::max<s::int64_t>(n, 1), count);
    if (cs.s.empty() or n < 1) return {};
    auto spans = find_words(cs.s, sep, ifs, opts.multibyte(), static_cast<s::size_t>(n));
    if (static_cast<s::size_t>(n) > spans.size()) {
      if (not sep or sep->empty()) return {};
      // (After the last separator findword finds an empty one.)
      spans.emplace_back(cs.s.size(), cs.s.size());
    }
    auto [start, end] = spans.back();
    if (second) return {.at = static_cast<s::int64_t>(end)};
    return {.at = static_cast<s::int64_t>(start) + 1, .word_end = static_cast<s::int64_t>(end)};
  }

  // The scalar's character `n`.
  BoundAt character(s::int64_t n) const {
    auto count = static_cast<s::int64_t>(cs.size());
    if (n > count) return {.at = bytes() + (n - count)};
    if (n > 0) return {.at = byte(n), .prev = byte(n) - byte(n - 1), .next = next_length(n)};
    if (n == 0) return {.prev = 0, .next = next_length(0)};
    if (n + count < 0) return {.at = n - bytes()};
    s::int64_t k = n + count;
    return {.at = byte(k) - bytes(), .prev = k ? byte(k) - byte(k - 1) : 1,
            .next = next_length(k)};
  }

  s::int64_t bytes() const { return static_cast<s::int64_t>(cs.s.size()); }
  s::int64_t byte(s::int64_t k) const {
    return static_cast<s::int64_t>(cs.pos(static_cast<s::size_t>(k)));
  }
  // The length of the character after `k` of them (1 at the end).
  s::int64_t next_length(s::int64_t k) const {
    return s::max<s::int64_t>(byte(k + 1) - byte(k), 1);
  }

  const vec<str>*    arr;
  Chars              cs;
  const OptionState& opts;
  bool               extended;
  strv               ifs;
};

}  // namespace

str tokenized_search(strv text) {
  str out;
  for (s::size_t k = 0; k < text.size(); ++k) {
    out += text[k];
    if (text[k] != '\\') continue;
    if (k + 1 < text.size() and TOKENIZED_CHARS.find(text[k + 1]) != strv::npos) out += text[++k];
    else                                                                        out += '\\';
  }
  return out;
}

bool escaped_bracket(strv sub, s::size_t k) noexcept {
  return sub[k] == '\\' and k + 1 < sub.size()
     and strv("()[]{}").find(sub[k + 1]) != strv::npos;
}

s::size_t subscript_comma_at(strv sub) noexcept {
  int depth = 0;
  for (s::size_t k = 0; k < sub.size(); ++k) {
    if (escaped_bracket(sub, k)) ++k;
    else if (sub[k] == '(' or sub[k] == '[') ++depth;
    else if ((sub[k] == ')' or sub[k] == ']') and depth > 0) --depth;
    else if (sub[k] == ',' and depth == 0) return k;
  }
  return strv::npos;
}

SubscriptRange subscript_range(const vec<str>* arr, strv scalar, const SubscriptBound& lo,
                               const SubscriptBound* hi, const OptionState& opts, bool extended,
                               strv ifs) {
  BoundReader reader{arr, scalar, opts, extended, ifs};
  BoundAt first = reader.read(lo, false);
  SubscriptRange range{.start = first.at};
  // An (i) or (I) alone is an index; as a range's second bound it is an end
  // like any other.
  if (not hi and lo.find and (lo.search.kind == 'i' or lo.search.kind == 'I')) {
    if (not arr and first.at > 0)
      range.start = static_cast<s::int64_t>(
          reader.cs.index(static_cast<s::size_t>(first.at - first.prev))) + 1;
    if (range.start > 0 and opts.get(OPT_KSH_ARRAYS)) --range.start;
    range.end = range.start + 1;
    range.index = true;
    return range;
  }
  range.end = hi ? reader.read(*hi, true).at : first.word_end ? first.word_end : first.at;
  if (range.start > 0) {
    range.start -= first.prev;
  } else if (range.start == 0 and range.end == 0) {
    if (opts.get(OPT_KSH_ZERO_SUBSCRIPT)) {
      range.end = first.next;
    } else {
      range.start = -1;
      range.empty = true;
    }
  }
  return range;
}

s::pair<s::size_t, s::size_t> scalar_range_span(strv scalar, SubscriptRange range, bool mb) {
  auto n = static_cast<s::int64_t>(scalar.size());
  s::int64_t b = range.start, e = range.end;
  if (b < 0) b = s::max<s::int64_t>(b + n, 0);
  if (e < 0) e = scalar_range_end(scalar, e, mb);
  b = s::min(b, n);
  e = s::clamp(e, b, n);
  return {static_cast<s::size_t>(b), static_cast<s::size_t>(e)};
}

str assign_scalar_range(strv scalar, SubscriptRange range, strv value, bool append,
                        const OptionState& opts) {
  // (An index counts characters.)
  bool mb = opts.multibyte();
  Chars cs{scalar, range.index and mb};
  auto n = static_cast<s::int64_t>(cs.size());
  s::int64_t start = range.start, end = range.end;
  if (append) {
    if (start == 0 and end == -1) start = n;
    else start = end = end > 0 ? end : n + end + 1;
  }
  if (range.index and not opts.get(OPT_KSH_ARRAYS)) { --start; --end; }
  if (start < 0) start += n;
  if (end < 0) end = range.index ? end + n + (end + n >= 0) : scalar_range_end(scalar, end, mb);
  s::size_t b = cs.pos(static_cast<s::size_t>(s::clamp<s::int64_t>(start, 0, n)));
  s::size_t e = cs.pos(static_cast<s::size_t>(s::clamp<s::int64_t>(end, 0, n)));
  // (A reversed range's end is before its start: what lies between is there
  // twice, `x=abcd; x[3,1]=X` gives abXbcd.)
  str out{scalar.substr(0, b)};
  out += value;
  out += scalar.substr(e);
  return out;
}

// ---------------------------------------------------------------------------
// Public helpers.
// ---------------------------------------------------------------------------

// The quote a word leaves open, or 0 (as remove_quotes reads it): a backquote
// too, `(` for a `$(`, `$((` or `$[` and `{` for a `${`.
char unclosed_quote(strv w) {
  char q = 0;
  bool brace = false;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (q == '\'') {
      if (c == '\'') q = 0;
    } else if (c == '\\' and i + 1 < w.size()) {
      ++i;
    } else if (c == '`' or (c == '$' and i + 1 < w.size()
                            and (w[i + 1] == '(' or w[i + 1] == '['))) {
      i = substitution_end(w, i);
      if (i >= w.size()) return q ? q : c == '`' ? c : '(';
    } else if (c == '$' and i + 1 < w.size() and w[i + 1] == '{'
               and substitution_end(w, i) >= w.size()) {
      if (q) return q;
      brace = true;   // (its quotes are read on)
    } else if (q == '"') {
      if (c == '"') q = 0;
    } else if (c == '$' and i + 1 < w.size() and w[i + 1] == '\'') {
      s::size_t e = i + 2;
      while (e < w.size() and w[e] != '\'') e += (w[e] == '\\') ? 2u : 1u;
      if (e >= w.size()) return '\'';
      i = e;
    } else if (c == '\'' or c == '"') {
      q = c;
    }
  }
  return q ? q : brace ? '{' : 0;
}

str remove_quotes(strv w, bool keep_substs) {
  constexpr strv DQUOTE_ESCAPES = "$`\"\\\n";
  enum class Quote : int { None, Single, Double } q = Quote::None;
  str out;
  out.reserve(w.size());
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    bool escape = c == '\\' and i + 1 < w.size()
        and (q == Quote::None
             or (q == Quote::Double
                 and DQUOTE_ESCAPES.find(w[i + 1]) != strv::npos));
    if (q == Quote::Single) {
      if (c == '\'') q = Quote::None;
      else           out += c;
    } else if (keep_substs and not escape
               and (c == '`' or (c == '$' and i + 1 < w.size()
                                 and (w[i + 1] == '(' or w[i + 1] == '[')))
               and substitution_end(w, i) < w.size()) {
      // (In a backquoted one the lexer takes the backslash of an inner one's.)
      s::size_t e = substitution_end(w, i);
      for (; i <= e; ++i) {
        if (c == '`' and w[i] == '\\' and i < e
            and (w[i + 1] == '`' or w[i + 1] == '\\' or w[i + 1] == '$'
                 or (q == Quote::Double and w[i + 1] == '"')))
          ++i;
        out += w[i];
      }
      i = e;
    } else if (escape) {
      if (w[i + 1] != '\n') out += w[i + 1];
      ++i;
    } else if (q == Quote::Double) {
      if (c == '"') q = Quote::None;
      else          out += c;
    } else if (c == '$' and i + 1 < w.size() and w[i + 1] == '\'') {
      s::size_t e = i + 2;
      while (e < w.size() and w[e] != '\'') e += (w[e] == '\\') ? 2u : 1u;
      out += c_escapes(w.substr(i + 2, s::min(e, w.size()) - i - 2));
      i = e;
    } else if (c == '\'') {
      q = Quote::Single;
    } else if (c == '"') {
      q = Quote::Double;
    } else {
      out += c;
    }
  }
  return out;
}

vec<str> ifs_split(strv s, strv ifs, bool multibyte) {
  vec<str> out;
  for (auto& p : ifs_pieces(s, ifs, multibyte))
    if (p.keep) out.push_back(s::move(p.text));
  return out;
}

bool zsh_special(strv name) noexcept {
  // (A module's, which a local may hide — $funcstack, $dirstack — isn't.)
  for (const auto& e : SPECIAL_TYPES)
    if (e.name == name) return not e.hide;
  // zsh's others (params.c's special_params, zle's): those ${(t)…} shows
  // no differently.
  static constexpr strv MORE[] = {
    "ERRNO", "FUNCNEST", "KEYBOARD_HACK", "LANG", "LC_ALL", "LC_COLLATE", "LC_CTYPE",
    "LC_MESSAGES", "LC_NUMERIC", "LC_TIME", "TERMINFO", "TERMINFO_DIRS", "TRY_BLOCK_ERROR",
    "TRY_BLOCK_INTERRUPT", "SPROMPT", "prompt", "PROMPT2", "PROMPT3", "PROMPT4", "FIGNORE",
    "fignore", "MAILPATH", "mailpath", "POSTEDIT", "ZLE_RPROMPT_INDENT", "RPS1", "RPS2",
  };
  return s::find(s::begin(MORE), s::end(MORE), name) != s::end(MORE);
}

strv zsh_special_type(strv name) noexcept {
  if (not zsh_special(name)) return {};
  for (const auto& e : SPECIAL_TYPES)
    if (e.name == name) return e.type;
  for (strv n : {"ERRNO", "FUNCNEST", "ZLE_RPROMPT_INDENT", "TRY_BLOCK_ERROR",
                 "TRY_BLOCK_INTERRUPT"})
    if (name == n) return "integer";
  return name == "fignore" or name == "mailpath" ? "array" : "scalar";
}

bool zsh_special_not_kept(strv name) noexcept {
  static constexpr strv NAMES[] = {
    "WORDCHARS", "WATCH", "watch", "KEYBOARD_HACK",
  };
  return s::find(s::begin(NAMES), s::end(NAMES), name) != s::end(NAMES);
}

bool zsh_special_param(const Param* p, strv name) noexcept {
  if (p and (p->flags & PM_SPECIAL)) return true;
  if (p and p->scope > 0) return p->flags & PM_ZSH_SPECIAL;
  return zsh_special(name);
}

bool zsh_special_local(const Param* outer, strv name, s::uint32_t on, s::uint32_t off) noexcept {
  return zsh_special_param(outer, name) and not (on & PM_HIDE)
     and not (outer and (outer->flags & PM_HIDE & ~off));
}

bool zsh_special_unset_at_start(strv name) noexcept {
  static constexpr strv NAMES[] = {
    "LANG", "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MESSAGES", "LC_NUMERIC", "LC_TIME", "TERM",
    "TERMINFO", "TERMINFO_DIRS", "POSTEDIT", "ERRNO", "ZLE_RPROMPT_INDENT", "RPS1", "RPS2",
    "RPROMPT", "RPROMPT2",
  };
  return s::find(s::begin(NAMES), s::end(NAMES), name) != s::end(NAMES);
}

str real_path(str path) { return Scan::chrealpath(s::move(path), 'P'); }

opt<str> named_dir(const str& name, ExecContext& ctx) {
  auto& named = ctx.params.named_dirs();
  if (auto dir = named.dir(name)) return dir;
  // The last two become named directories in an interactive shell.
  bool keep = ctx.opts.interactive();
  // (A named reference is none, nor is what it refers to.)
  auto raw = ctx.params.lookup_ref(name);
  auto var = raw and raw->get().is_nameref() ? optref<Param>{} : ctx.params.lookup(name);
  if (var and var->get().is_set() and var->get().is_scalar()
      and var->get().scalar().starts_with('/')) {
    str dir = var->get().scalar();
    if (keep) {
      var->get().flags |= PM_NAMEDDIR;
      named.add_user_dir(name, &dir, false, true);
    }
    return dir;
  }
  auto* pw = ::getpwnam(name.c_str());
  if (not pw) return s::nullopt;
  // Under CHASE_LINKS a user's home is its real path (zsh's xsymlink).
  str dir = ctx.opts.get(OPT_CHASELINKS) and pw->pw_dir[0] == '/'
          ? Scan::chrealpath(pw->pw_dir, 'P') : str(pw->pw_dir);
  if (keep) named.add_user_dir(name, &dir, true, true);
  return dir;
}

// ---------------------------------------------------------------------------
// Expander.
// ---------------------------------------------------------------------------
namespace {

// Where the name of the `~` at text[p] ends: at a `/` (or, with
// `colon`, a `:`), but `~[name]` runs to the first active `]` after it,
// which may come past a `/` (zsh's filesubstr).
s::size_t tilde_end(const Field& f, s::size_t p, bool colon) {
  if (p + 2 < f.text.size() and f.text[p + 1] == '[' and f.unlit(p + 1))
    for (s::size_t k = p + 2; k < f.text.size(); ++k)
      if (f.text[k] == ']' and f.unlit(k)) return k + 1;
  // (An unquoted `(` ends it too, a glob qualifier's: zsh's isend.)
  s::size_t end = p + 1;
  while (end < f.text.size() and f.text[end] != '/' and not (colon and f.text[end] == ':')
         and not (f.text[end] == '(' and f.unlit(end)))
    ++end;
  return end;
}

// `~`, `~+`, `~-`, `~user` at text[p] (unquoted); `end` bounds the name,
// which may be quoted or come from an expansion (`~"root"`, `~$user`), as
// in zsh.
Result<void> tilde_at(Field& f, s::size_t p, s::size_t end, ExecContext& ctx) {
  str name = f.text.substr(p + 1, end - p - 1);
  auto param = [&](const char* n) -> opt<str> {
    auto v = ctx.params.lookup(n);
    if (v and v->get().is_set()) return v->get().scalar();
    return s::nullopt;
  };
  opt<str> dir;
  if (name.empty()) {
    dir = param("HOME").value_or("");   // zsh: empty when HOME is unset
  } else if (name == "+") {
    // The shell's own directories (zsh's pwd and oldpwd), not $PWD and
    // $OLDPWD.
    dir = ctx.params.pwd();
  } else if (name == "-") {
    dir = ctx.oldpwd.empty() ? ctx.params.pwd() : ctx.oldpwd;
  } else if (auto digits = strv(name).substr(name[0] == '+' or name[0] == '-' ? 1 : 0);
             not digits.empty() and (digits.size() < name.size() or name.size() < 3)
             and s::all_of(digits.begin(), digits.end(), [](char d) {
               return s::isdigit(static_cast<unsigned char>(d)); })) {
    // ~N (up to two digits), ~+N, ~-N: entries of the directory stack, the
    // shell's directory being entry 0, ~-N counting from the end
    // (PUSHD_MINUS swaps + and -), as zsh's dstackent.
    s::size_t n = s::strtoul(str(digits).c_str(), nullptr, 10);
    s::size_t size = ctx.dirstack.size() + 1;
    if (n >= size) {
      if (not ctx.opts.nomatch()) return {};
      return s::unexpected(subst_error("not enough directory stack entries."));
    }
    if (name[0] == (ctx.opts.get(OPT_PUSHDMINUS) ? '+' : '-')) n = size - 1 - n;
    dir = n == 0 ? ctx.params.pwd() : ctx.dirstack[n - 1];
  } else if (name.size() >= 2 and name[0] == '[' and name.back() == ']' and f.unlit(p + 1)
             and f.unlit(end - 1)) {
    // `~[name]`: zsh_directory_name's `n` (its first word).
    str inner = name.substr(1, name.size() - 2);
    if (auto r = ctx.params.named_dirs().dynamic ? ctx.params.named_dirs().dynamic("n", inner)
                                                  : opt<vec<str>>{};
        r and not r->empty())
      dir = (*r)[0];
    if (not dir) {
      if (not ctx.opts.nomatch() or not ctx.opts.get(OPT_EXEC)) return {};
      return s::unexpected(subst_error("no directory expansion: ~[" + inner + "]"));
    }
  } else {
    for (char c : name)
      if (not is_name_char(c) and c != '-' and c != '.') return {};
    dir = named_dir(name, ctx);
    if (not dir) {
      // Without NOMATCH (or under NO_EXEC) the word is left as it is
      // (zsh's filesubstr).
      if (not ctx.opts.nomatch() or not ctx.opts.get(OPT_EXEC)) return {};
      return s::unexpected(subst_error("no such user or named directory: " + name));
    }
  }
  if (not dir) return {};
  Field out = f.slice(0, p);
  out.quoted = f.quoted;
  out.put(*dir, true);
  out.append(f.slice(end, f.text.size()));
  f = s::move(out);
  return {};
}

// `=cmd` at `at` (the start of a field) becomes the command's path, up
// to the end or, in an assignment, the next `:` (zsh's equalsubstr).  Only
// the `=` must be unquoted: the name may be quoted or come from an
// expansion (`=$x`), as in zsh.  The field with it done (or, without
// NOMATCH, the `=cmd` made literal); nullopt when there is none (a field
// that has one at the start is then final: no globbing).
Result<opt<Field>> equals_at(const Field& f, s::size_t at, bool assign, Expander& ex,
                             ExecContext& ctx) {
  if (not ctx.opts.get(OPT_EQUALS) or at + 1 >= f.text.size() or f.text[at] != '='
      or not f.unlit(at) or (f.text[at + 1] == '(' and f.unlit(at + 1)))
    return opt<Field>{};
  s::size_t end = at + 1;
  while (end < f.text.size() and not (assign and f.text[end] == ':')) ++end;
  str name = f.text.substr(at + 1, end - at - 1);
  auto path = ex.equals_path(name);
  // Without NOMATCH the word stays (zsh's equalsubstr).
  if (not path and ctx.opts.nomatch()) return s::unexpected(subst_error(name + " not found"));
  Field out = f.slice(0, at);
  out.quoted = f.quoted;
  if (path) out.put(strv(*path), true);
  else      out.put(strv(f.text).substr(at, end - at), true);
  out.append(f, end, f.text.size());
  return opt<Field>{s::move(out)};
}

Result<opt<Field>> equals_expand(const Field& f, Expander& ex, ExecContext& ctx) {
  return equals_at(f, 0, false, ex, ctx);
}

// The first active `=` after the start (zsh's strchr(name + 1, Equals)).
s::size_t first_equals(const Field& f) {
  for (s::size_t k = 1; k < f.text.size(); ++k)
    if (f.unlit(k) and f.text[k] == '=') return k;
  return str::npos;
}

// zsh's filesub for a scalar's text (singsub, an assignment): `~` and
// `=cmd` at the start and, in an assignment (PREFORK_ASSIGN), after each
// `:`.  `typeset` (PREFORK_TYPESET, a MAGIC_EQUAL_SUBST word): after the
// first `=` and the `:`s past it, none without one.  Left to right, the
// first error ending it, as zsh's.
Result<Field> file_expand(const Field& from, bool assign, Expander& ex, ExecContext& ctx,
                          bool typeset) {
  Field f = from;
  if (ctx.lookup_failing()) return f;   // none under errflag (a failed autoload)
  bool colon_end = assign or typeset;
  // The `~` or `=cmd` at p done: the position after what it gave.
  bool literal_start = false;
  auto at = [&](s::size_t p) -> Result<s::size_t> {
    if (p >= f.text.size() or not f.unlit(p)) return p;
    s::size_t before = f.text.size();
    s::size_t end    = p + 1;
    if (f.text[p] == '~') {
      end = tilde_end(f, p, colon_end);
      if (auto r = tilde_at(f, p, end, ctx); not r) return s::unexpected(r.error());
    } else if (f.text[p] == '=') {
      while (end < f.text.size() and not (colon_end and f.text[end] == ':')) ++end;
      auto r = equals_at(f, p, colon_end, ex, ctx);
      if (not r) return s::unexpected(r.error());
      if (not *r) return p;
      // One that stays (NO_NOMATCH) is made literal last: its `=`s are
      // still looked for.
      if ((*r)->text == f.text) {
        if (p == 0) literal_start = true;
        else        f = s::move(**r);
        return end;
      }
      f = s::move(**r);
    } else {
      return p;
    }
    return end + f.text.size() - before;
  };
  auto done = [&]() -> Result<Field> {
    if (literal_start) {
      auto r = equals_at(f, 0, colon_end, ex, ctx);
      if (not r) return s::unexpected(r.error());
      if (*r) f = s::move(**r);
    }
    return f;
  };
  if (auto r = at(0); not r) return s::unexpected(r.error());
  if (not colon_end) return done();
  s::size_t k = 0;
  if (typeset) {
    s::size_t eq = first_equals(f);
    if (eq == str::npos) return done();
    if (auto r = at(eq + 1); not r) return s::unexpected(r.error());
    k = eq + 1;
  }
  // Each `:` (any, quoted or from an expansion, as zsh's strchr; only the
  // `~` or `=` after it must be active), also in what one gave.
  for (; k + 1 < f.text.size(); ++k)
    if (f.text[k] == ':')
      if (auto r = at(k + 1); not r) return s::unexpected(r.error());
  return done();
}

// Tilde expansion at the start of the word.
Result<void> tilde_expand(Field& f, ExecContext& ctx) {
  if (ctx.lookup_failing()) return {};   // none under errflag (a failed autoload)
  if (f.text.empty() or f.text[0] != '~' or not f.unlit(0)) return {};
  return tilde_at(f, 0, tilde_end(f, 0, false), ctx);
}

}  // namespace

// words_into's first pass on one word: its substitutions, as fields.
// `magic` is MAGIC_EQUAL_SUBST's for it (typeset_words).
static Result<vec<Field>> scan_word(Expander& ex, const str& written, bool assign,
                                    bool magic) {
  auto& opts = ex.ctx().opts;
  str w = written;
  if (opts.get(OPT_SHFILEEXPANSION)) {
    // (An array element's after each `:`, never MAGIC_EQUAL_SUBST's.)
    auto r = ex.sh_file_expansion(w, not assign and magic, assign);
    if (not r) return s::unexpected(r.error());
    w = s::move(*r);
  }
  Scan scan{ex, Mode::Word};
  scan.top = true;
  scan.in_assign = assign;
  scan.ksh_assign = not assign and opts.get(OPT_KSH_TYPESET) and magic;
  if (auto r = scan.scan(w); not r) return s::unexpected(r.error());
  return s::move(scan.fields);
}

// Whether word `w` may glob or do `~` or `=`: a pattern character
// outside quotes and substitutions (a `$a[1]`'s or a `${…}`'s brackets
// are none, but for KSH_ARRAYS' `$a[1]`), a `${…}` that may
// (brace_may_glob), or with GLOB_SUBST any substitution.  When unsure it
// says yes: words_into then only takes its slower way.
static bool may_glob(strv w, bool glob_subst, bool ksh_arrays) noexcept;

// The pair of the bracket, brace or parenthesis that opens at w[k]:
// escapes and quotes skipped (a subscript's quotes are characters), npos
// when it is never closed.  (find_close's reading, cheaper: no `$(…)`
// parsed.)
static s::size_t skip_close(strv w, s::size_t k) noexcept {
  char open = w[k], close = open == '{' ? '}' : open == '(' ? ')' : ']';
  for (int depth = 0; k < w.size(); ++k) {
    char c = w[k];
    if (c == '\\') {
      ++k;
    } else if (c == '"' and open != '[') {
      k = dquote_end(w, k);
      if (k == strv::npos) return k;
    } else if (c == '\'' and open != '[') {
      k = w.find('\'', k + 1);
      if (k == strv::npos) return k;
    } else if (c == open and (open != '{' or depth == 0 or OperandBraces == BraceText::TOKEN
                              or w[k - 1] == '$')) {
      ++depth;
    } else if (c == close and --depth == 0) {
      return k;
    }
  }
  return strv::npos;
}

// What brace_may_glob read of a `${…}`: the index of its `}` (npos when
// it is never closed), and whether it may glob.
struct BraceGlob {
  s::size_t close = strv::npos;
  bool      glob  = false;
};

// Reads the `${…}` whose text starts at w[k], just past its `${`.  It may
// glob with a `~` before its name (`${~p}`, `${^~p}`, `${(j: :)~p}`), an
// operand of `-`, `+`, `=` or `?` that may (`${u:-a*}`), modifiers whose
// text may (a `:s` replacement's, `${x:s/1/a*/}`), or a nested one that
// may (`${${u:-a*}}`).  A name and its subscripts are read once.
static BraceGlob brace_may_glob(strv w, s::size_t k, bool ksh_arrays) noexcept {
  BraceGlob r;
  s::size_t open = k - 1, n = w.size();
  if (k < n and w[k] == '(') {
    k = skip_close(w, k);
    if (k == strv::npos) return r;
    ++k;
  }
  for (; k < n and strv("^=~#+").find(w[k]) != strv::npos; ++k)
    if (w[k] == '~') r.glob = true;
  if (k + 1 < n and w[k] == '$' and w[k + 1] == '{') {
    BraceGlob inner = brace_may_glob(w, k + 2, ksh_arrays);
    if (inner.close == strv::npos) return r;
    r.glob = r.glob or inner.glob;
    k = inner.close + 1;
  } else if (k + 1 < n and w[k] == '$' and w[k + 1] == '(') {
    k = skip_close(w, k + 1);
    if (k == strv::npos) return r;
    ++k;
  } else if (k < n and (s::isalnum(static_cast<unsigned char>(w[k])) or w[k] == '_')) {
    while (k < n and (s::isalnum(static_cast<unsigned char>(w[k])) or w[k] == '_')) ++k;
  } else if (k < n and w[k] != '}') {
    ++k;   // a special parameter's character
  }
  while (k < n and w[k] == '[') {
    k = skip_close(w, k);
    if (k == strv::npos) return r;
    ++k;
  }
  if (k < n and w[k] == '}') {
    r.close = k;
    return r;
  }
  // An operator or modifiers: they run to the `}` (the braces read again).
  s::size_t e = skip_close(w, open);
  if (e == strv::npos) return r;
  r.close = e;
  bool colon = k < e and w[k] == ':';
  if (colon) ++k;
  if (colon and k < e and (s::isalpha(static_cast<unsigned char>(w[k])) or w[k] == '&')) {
    if (may_glob(w.substr(k, e - k), false, ksh_arrays)) r.glob = true;
    return r;
  }
  if (k < e and w[k] == ':') ++k;   // `::=`
  if (k < e and strv("-+=?").find(w[k]) != strv::npos
      and may_glob(w.substr(k + 1, e - k - 1), false, ksh_arrays))
    r.glob = true;
  return r;
}

static bool may_glob(strv w, bool glob_subst, bool ksh_arrays) noexcept {
  // (A table, not find_first_of: words_into asks this of most words.)
  static constexpr auto active = [] {
    s::array<bool, 256> t{};
    for (char c : strv("*?[<(~=#^")) t[static_cast<unsigned char>(c)] = true;
    return t;
  }();
  bool any = false;
  for (char c : w)
    if (active[static_cast<unsigned char>(c)] or (glob_subst and (c == '$' or c == '`'))) {
      any = true;
      break;
    }
  if (not any) return false;
  for (s::size_t k = 0; k < w.size();) {
    char c = w[k];
    switch (c) {
      case '\\':
        k += 2;
        continue;

      break; case '\'':
        k = w.find(c, k + 1);
        if (k == strv::npos) return false;
        ++k;
        continue;

      break; case '"':
        if (glob_subst) return true;
        k = dquote_end(w, k);
        if (k == strv::npos) return false;
        ++k;
        continue;

      break; case '$': {
        if (glob_subst) return true;
        char n = k + 1 < w.size() ? w[k + 1] : '\0';
        if (n == '\'') {   // $'…', where `\'` doesn't end it
          for (k += 2; k < w.size() and w[k] != '\''; ++k)
            if (w[k] == '\\') ++k;
          ++k;
          continue;
        }
        if (n == '{') {
          BraceGlob b = brace_may_glob(w, k + 2, ksh_arrays);
          if (b.close == strv::npos or b.glob) return true;
          k = b.close + 1;
          continue;
        }
        if (n == '(' or n == '[') {
          s::size_t e = skip_close(w, k + 1);
          if (e == strv::npos) return true;
          k = e + 1;
          continue;
        }
        ++k;
        while (k < w.size() and (s::isalnum(static_cast<unsigned char>(w[k])) or w[k] == '_'))
          ++k;
        if (k < w.size() and w[k] == '[' and not ksh_arrays) {
          // (A subscript's quotes are characters to its end: its brackets
          // counted, escapes skipped.)
          for (int depth = 0; k < w.size(); ++k) {
            if (w[k] == '\\') ++k;
            else if (w[k] == '[') ++depth;
            else if (w[k] == ']' and --depth == 0) break;
          }
          if (k >= w.size()) return true;
          ++k;
        }
        continue;
      }

      break; case '`':
        for (++k; k < w.size() and w[k] != '`'; ++k)
          if (w[k] == '\\') ++k;
        ++k;
        continue;

      break; case '*': case '?': case '[': case '<': case '(': case '=': case '#': case '^':
      case '~':
        return true;

      break; default:
        break;
    }
    ++k;
  }
  return false;
}

// Whether words_into must substitute every word before the others' `~`,
// `=` and globbing: a word before the last one that substitutes, or that
// may do `~` or `=` (whose errors come before any globbing), may glob or
// do `~` or `=`.
// (`anywhere`: an assignment's or MAGIC_EQUAL_SUBST's, whose `~` and `=`
// need not start the word.)
static bool scan_ahead(s::span<const str> words, bool glob_subst, bool ksh_arrays,
                       bool anywhere) noexcept {
  auto files = [&](const str& w) {
    return w.find_first_of("$`(") != str::npos or w.starts_with('~') or w.starts_with('=')
        or (anywhere and w.find_first_of("~=") != str::npos);
  };
  s::size_t last = words.size();
  while (last > 0 and not files(words[last - 1])) --last;
  for (s::size_t k = 0; k + 1 < last; ++k)
    if (may_glob(words[k], glob_subst, ksh_arrays)) return true;
  return false;
}

Result<void> Expander::words_into(s::span<const str> words, vec<str>& out, bool assign,
                                  vec<bool>* tokens) {
  auto& opts = mCtx.opts;
  // CSH_NULL_GLOB: patterns that match nothing are dropped, but when none
  // of the list's matched anything that is an error (zsh's globlist).
  int  bad_csh_glob = 0;
  int* outer_csh    = s::exchange(mGlobHooks.bad_csh_glob, mCshList ? &*mCshList : &bad_csh_glob);
  struct Restore {
    ~Restore() { hooks.bad_csh_glob = outer; }

    GlobHooks& hooks;
    int*       outer;
  } restore{mGlobHooks, outer_csh};
  bool sh_file = opts.get(OPT_SHFILEEXPANSION);
  // Every word's substitutions first, then each one's braces, `~`, `=`
  // and globbing, as zsh's prefork and globlist: a bad substitution after
  // a pattern that matches nothing is the error (`print * ${x@}`), and a
  // command substitution runs before any word is globbed.  (Only when
  // that can matter: otherwise word by word.)
  bool magic_words = mTypesetWords.value_or(opts.get(OPT_MAGICEQUALSUBST));
  // A glob's error waits for the later words' `~` and `=`, whose errors
  // come first (zsh's prefork does them all before globlist); their own
  // globs are not tried then.
  uptr<ShellError> glob_error;
  // One word's fields after its braces.
  auto braces = [&](vec<Field>& word_fields) {
    vec<Field> fields;
    for (auto& f : word_fields) {
      if (f.dropped) continue;
      if (OperandBraces != BraceText::TOKEN or opts.get(OPT_IGNOREBRACES))
        fields.push_back(s::move(f));
      else brace_expand(s::move(f), opts.get(OPT_BRACECCL), opts.multibyte(), fields);
    }
    word_fields = s::move(fields);
  };
  // A field's `~` and `=`, in place (an `=cmd`'s path is all literal, so
  // not globbed).
  auto files = [&](Field& f) -> Result<void> {
    // After a failed autoload the word is left as it is: zsh's prefork
    // does no ~, = or glob expansion under errflag.
    if (f.text.empty() or mCtx.lookup_failing()) return {};
    bool magic = mTypesetWords.value_or(opts.get(OPT_MAGICEQUALSUBST));
    if (sh_file) {
      // done before the parameters
    } else if (assign or magic) {
      // An array assignment's elements (never MAGIC_EQUAL_SUBST's): zsh's
      // filesub with PREFORK_ASSIGN, `~` and `=cmd` also after each `:`;
      // a command word under MAGIC_EQUAL_SUBST: PREFORK_TYPESET, after
      // its first `=` instead (and its start ends at a `:`).
      auto r = file_expand(f, true, *this, mCtx, not assign);
      if (not r) return s::unexpected(r.error());
      f = s::move(*r);
    } else if (f.text[0] == '~') {
      if (auto r = tilde_expand(f, mCtx); not r) return s::unexpected(r.error());
    } else if (f.text[0] == '=') {
      auto eq = equals_expand(f, *this, mCtx);
      if (not eq) return s::unexpected(eq.error());
      if (*eq) {
        f = s::move(**eq);
        f.lit.assign(f.text.size(), true);
      }
    }
    // (A `~` with no $HOME is still a word, empty.)
    if (f.text.empty()) f.quoted = true;
    return {};
  };
  // Then its globbing, into `out`; `kept_token` for the word's `tokens`.
  auto emit = [&](Field& f, bool& kept_token) {
    if (f.text.empty()) {
      if ((f.quoted and not f.empty_at) or mKeepEmpty) out.emplace_back();
      return;
    }
    if (mCtx.lookup_failing()) {
      out.push_back(s::move(f.text));
      return;
    }
    if (tokens and not kept_token) {
      for (s::size_t k = 0; k < f.text.size() and not kept_token; ++k)
        kept_token = f.text[k] == '-' and f.unlit(k);
      kept_token = kept_token or f.has_unlit_glob();
    }
    if (glob_error) {
      mGlobNotLast = true;
      mLastGlob = {out.size(), s::move(f.text)};
      return;
    }
    if (mHoldGlobs and f.has_unlit_glob()) {
      bool star = f.text.ends_with('*') and f.unlit(f.text.size() - 1);
      mHeld.push_back({out.size(), f.as_pattern(),
                       opts.nomatch() ? f.unescaped().text : s::move(f.text), star});
      return;
    }
    // (Under NO_EXEC nothing is globbed: zsh's globlist.)
    if (opts.get(OPT_GLOB) and opts.get(OPT_EXEC) and f.has_unlit_glob()) {
      auto gp = GlobPattern::compile(f.as_pattern());
      // (The word for the error, else what stays of one that has none.)
      gp.text = opts.nomatch() ? f.unescaped().text : f.text;
      auto matches = glob_expand(gp, opts, &glob_hooks());
      if (not matches) {
        mLastGlob  = {out.size(), s::move(f.text)};
        mGlobNotLast = false;
        glob_error = s::make_unique<ShellError>(s::move(matches.error()));
        return;
      }
      if (matches->empty()) mGlobRemoved = true;
      for (auto& m : *matches) out.push_back(s::move(m));
      // (Not the command's name, globbed before $_ is set.)
      if (not tokens) mLastGlob = {out.size(), s::move(f.text)};
      return;
    }
    out.push_back(s::move(f.text));
  };
  if (scan_ahead(words, opts.get(OPT_GLOBSUBST), opts.get(OPT_KSH_ARRAYS),
                 assign or magic_words)) {
    // Every word's substitutions, then every word's braces, `~` and `=` (a
    // glob qualifier's command doesn't run when a later one fails), then
    // the globbing.
    vec<vec<Field>> scanned;
    scanned.reserve(words.size());
    for (const auto& written : words) {
      auto r = scan_word(*this, written, assign, magic_words);
      if (not r) return s::unexpected(r.error());
      scanned.push_back(s::move(*r));
    }
    for (auto& word_fields : scanned) {
      braces(word_fields);
      for (auto& f : word_fields)
        if (auto r = files(f); not r) return r;
    }
    for (auto& word_fields : scanned) {
      bool kept_token = false;
      for (auto& f : word_fields) emit(f, kept_token);
      if (tokens) tokens->resize(out.size(), kept_token);
    }
  } else {
    for (const auto& written : words) {
      str w = written;
      if (sh_file) {
        auto r = sh_file_expansion(w, not assign and magic_words, assign);
        if (not r) return s::unexpected(r.error());
        w = s::move(*r);
      }
      Scan scan{*this, Mode::Word};
      scan.top = true;
      scan.in_assign = assign;
      scan.ksh_assign = not assign and opts.get(OPT_KSH_TYPESET) and magic_words;
      if (auto r = scan.scan(w); not r) return s::unexpected(r.error());
      braces(scan.fields);
      bool kept_token = false;
      for (auto& f : scan.fields) {
        if (auto r = files(f); not r) return r;
        emit(f, kept_token);
      }
      if (tokens) tokens->resize(out.size(), kept_token);
    }
  }
  if (glob_error) {
    mGlobFailed = true;
    return s::unexpected(s::move(*glob_error));
  }
  if (bad_csh_glob == 1) {
    mGlobFailed = true;
    return s::unexpected(ShellError{ErrorKind::Lasting, "no match"});
  }
  return {};
}

bool Expander::rm_star_ask() {
  for (s::size_t k = mHeldDone; k < mHeld.size(); ++k) {
    const str& w = mHeld[k].text;
    if (not mHeld[k].star or (w.size() > 1 and w[w.size() - 2] != '/')) continue;
    str dir = w.size() == 2 ? str("/") : w.size() > 2 ? w.substr(0, w.size() - 2) : str{};
    if (not mExec.check_rm_all(dir)) return false;
  }
  return true;
}

bool Expander::held_runs_code() const noexcept {
  for (s::size_t k = mHeldDone; k < mHeld.size(); ++k) {
    // (The lists at the end; what is taken for one may be a group.)
    strv p = mHeld[k].pattern;
    if (not p.ends_with(')')) continue;
    if (p.find_first_of("e+[", p.find('(')) != strv::npos) return true;
  }
  return false;
}

Result<void> Expander::glob_held(vec<str>& out, bool one, bool literal) {
  if (mHeldDone >= mHeld.size()) return {};
  int  bad_csh_glob = 0;
  int* outer_csh    = s::exchange(mGlobHooks.bad_csh_glob, mCshList ? &*mCshList : &bad_csh_glob);
  struct Restore {
    ~Restore() { hooks.bad_csh_glob = outer; }

    GlobHooks& hooks;
    int*       outer;
  } restore{mGlobHooks, outer_csh};
  bool globbing = not literal and mCtx.opts.get(OPT_GLOB) and mCtx.opts.get(OPT_EXEC);
  // In order: the words after the first one kept wait in `rest`, to go back
  // between the matches.
  s::size_t from = mHeld[mHeldDone].at;
  vec<str>  rest(s::make_move_iterator(out.begin() + static_cast<s::ptrdiff_t>(from)),
                 s::make_move_iterator(out.end()));
  out.resize(from);
  s::size_t taken = 0;
  s::size_t end   = one ? mHeldDone + 1 : mHeld.size();
  for (; mHeldDone < end; ++mHeldDone) {
    HeldGlob& h = mHeld[mHeldDone];
    for (; from + taken < h.at; ++taken) out.push_back(s::move(rest[taken]));
    if (not globbing) {
      out.push_back(s::move(h.text));
      continue;
    }
    auto gp = GlobPattern::compile(h.pattern);
    gp.text = s::move(h.text);
    auto matches = glob_expand(gp, mCtx.opts, &glob_hooks());
    if (not matches) {
      mGlobFailed  = true;
      mGlobNotLast = taken < rest.size() or mHeldDone + 1 < mHeld.size();
      return s::unexpected(s::move(matches.error()));
    }
    for (auto& m : *matches) out.push_back(s::move(m));
  }
  // Those still kept move with what came before them.
  if (one) {
    s::size_t was = from + taken, now = out.size();
    for (s::size_t k = mHeldDone; k < mHeld.size(); ++k) mHeld[k].at = mHeld[k].at - was + now;
  }
  for (; taken < rest.size(); ++taken) out.push_back(s::move(rest[taken]));
  return {};
}

str Expander::last_word(const vec<str>& out) const {
  if (mHeldDone < mHeld.size() and mHeld.back().at == out.size()) return mHeld.back().text;
  if (mLastGlob.at == out.size() and not mLastGlob.text.empty()) return mLastGlob.text;
  return out.empty() ? str{} : out.back();
}

Result<void> Expander::csh_list_end() {
  int bad = mCshList.value_or(0);
  mCshList.reset();
  if (bad == 1) return s::unexpected(ShellError{ErrorKind::Lasting, "no match"});
  return {};
}

// SH_FILE_EXPANSION: zsh's filesub on the word as written, before its
// parameters and braces (prefork): a `~` or `=cmd` that starts it and, with
// `assign` (MAGIC_EQUAL_SUBST), one after its first `=` and after each `:`
// past that.  A `~` ends at `/`, `(` or (`assign`) `:`, and stays as it is
// unless a user name or a stack entry is all that follows; `=cmd` runs to
// the end (or `(`, or `:`), its name looked up as written, quotes and all,
// and is an error under NOMATCH when there is no such command.  What is
// expanded is quoted into the word, which is returned.
Result<str> Expander::sh_file_expansion(const str& w, bool assign, bool value) {
  // The positions of the unquoted `~`, `=`, `:` the word has: zsh's
  // tokens, so also those in a `${…}`, never those of a `$(…)` or `…`
  // (whose text stays as written).
  vec<bool> unquoted(w.size(), false);
  // The `)` closing the `$(` whose `(` is at i (quotes and nested parens
  // within it skipped), or the end.
  auto close_paren = [&](s::size_t i) {
    s::size_t depth = 0;
    char      q     = 0;
    for (; i < w.size(); ++i) {
      char c = w[i];
      if (q == '\'') { if (c == '\'') q = 0; continue; }
      if (c == '\\') { ++i; continue; }
      if (q == '"') { if (c == '"') q = 0; continue; }
      if (c == '\'' or c == '"') q = c;
      else if (c == '(') ++depth;
      else if (c == ')' and --depth == 0) return i;
    }
    return w.size();
  };
  for (s::size_t i = 0, q = 0; i < w.size(); ++i) {
    char c = w[i];
    if ((q == 0 or q == 2) and c == '$' and i + 1 < w.size() and w[i + 1] == '(') {
      i = close_paren(i + 1);
      continue;
    }
    if ((q == 0 or q == 2) and c == '`') {
      for (++i; i < w.size() and w[i] != '`'; ++i)
        if (w[i] == '\\') ++i;
      continue;
    }
    if (q == 0 and c == '\\') { ++i; continue; }
    if (q == 0 and c == '$' and i + 1 < w.size() and w[i + 1] == '\'') { q = 3; ++i; continue; }
    if (q == 3) { if (c == '\\') ++i; else if (c == '\'') q = 0; continue; }
    if (q == 0 and c == '\'') { q = 1; continue; }
    if (q == 1) { if (c == '\'') q = 0; continue; }
    if (c == '"') { q = q == 2 ? 0 : 2; continue; }
    if (q == 2) { if (c == '\\') ++i; continue; }
    unquoted[i] = true;
  }
  // The `~` or `=cmd` at p: the end of what it names and its expansion,
  // or nothing.
  struct At {
    s::size_t end;
    str       expanded;
  };
  auto expand_at = [&](s::size_t p) -> Result<opt<At>> {
    if (p >= w.size() or not unquoted[p] or (w[p] != '~' and w[p] != '=')) return s::nullopt;
    auto stop = [&](s::size_t k, bool slash) {
      return k >= w.size() or (slash and w[k] == '/') or (unquoted[k] and w[k] == '(')
          or ((assign or value) and w[k] == ':');
    };
    s::size_t end = p + 1;
    if (w[p] == '~') {
      if (end < w.size() and w[end] == '=') return s::nullopt;
      while (not stop(end, true)) ++end;
      for (s::size_t k = p + 1; k < end; ++k)
        if (not unquoted[k] or (not s::isalnum(static_cast<unsigned char>(w[k]))
                                and strv("_-.+").find(w[k]) == strv::npos))
          return s::nullopt;
      Field f;
      f.put(strv(w).substr(p, end - p), false);
      if (auto r = tilde_at(f, 0, end - p, mCtx); not r) return s::unexpected(r.error());
      if (f.text == w.substr(p, end - p)) return s::nullopt;
      return At{end, s::move(f.text)};
    }
    if (not mCtx.opts.get(OPT_EQUALS) or end >= w.size() or (unquoted[end] and w[end] == '('))
      return s::nullopt;
    while (not stop(end, false)) ++end;
    str  name = w.substr(p + 1, end - p - 1);
    auto path = equals_path(name);
    if (not path) {
      if (mCtx.opts.nomatch()) return s::unexpected(subst_error(name + " not found"));
      return s::nullopt;
    }
    return At{end, s::move(*path)};
  };
  // The start first (its error before any other), then, past what it
  // named, after each `:` (zsh's strchr, any `:`) and, with `assign`, after
  // the first `=` and the `:`s past it.
  auto first = expand_at(0);
  if (not first) return s::unexpected(first.error());
  s::size_t      from = *first ? (*first)->end : 0;
  vec<s::size_t> starts;
  if (value) {
    for (s::size_t i = from; i < w.size(); ++i)
      if (w[i] == ':') starts.push_back(i + 1);
  } else if (assign) {
    s::size_t eq = str::npos;
    for (s::size_t i = s::max<s::size_t>(from, 1); i < w.size(); ++i)
      if (unquoted[i] and w[i] == '=') { eq = i; break; }
    if (eq != str::npos) {
      starts.push_back(eq + 1);
      for (s::size_t i = eq + 1; i < w.size(); ++i)
        if (w[i] == ':') starts.push_back(i + 1);
    }
  }
  // (Nothing for an empty one, so a word that is only that goes as an
  // empty expansion does: `~` with $HOME never set.)
  auto quoted = [](const str& text) {
    if (text.empty()) return str{};
    str q = "'";
    for (char c : text) q += c == '\'' ? str("'\\''") : str(1, c);
    return q + "'";
  };
  // Left to right, the first error ending it, as zsh's filesub; then put
  // in from the right, so the positions to the left stay as they are.
  vec<s::pair<s::size_t, At>> done;
  for (s::size_t p : starts) {
    auto r = expand_at(p);
    if (not r) return s::unexpected(r.error());
    if (*r) done.emplace_back(p, s::move(**r));
  }
  str out = w;
  for (auto it = done.rbegin(); it != done.rend(); ++it)
    out = out.substr(0, it->first) + quoted(it->second.expanded) + out.substr(it->second.end);
  if (*first) out = quoted((*first)->expanded) + out.substr((*first)->end);
  return out;
}

// The command `=name` stands for (zsh's findcmd): one with a slash must be
// an executable file.
opt<str> Expander::equals_path(const str& name) {
  auto path = mExec.find_command(name);
  if (not path) return s::nullopt;
  struct stat st{};
  if (name.find('/') != str::npos
      and (::stat(path->c_str(), &st) != 0 or not S_ISREG(st.st_mode)
           or ::access(path->c_str(), X_OK) != 0))
    return s::nullopt;
  return *path;
}

const GlobHooks& Expander::glob_hooks() {
  if (mGlobHooks.eval) return mGlobHooks;
  // e:code: and +func run with $REPLY set to the file; $reply, or $REPLY,
  // names what to use instead (zsh's qualsheval).  $? is left as it was.
  mGlobHooks.eval = [this](strv code, const str& file, opt<vec<str>>& inserts) -> bool {
    auto& params = mCtx.params;
    (void)params.unset("reply");
    (void)params.set_scalar("REPLY", file);
    int  last     = mCtx.last_exit;
    bool aborting = mCtx.aborting;
    EvalContextScope context{mCtx, "globqual"};
    // Its line numbers are the glob's (zsh's execstring keeps lineno).
    // (After an `exit` there that only gave the status, nothing: zsh's
    // retflag.)
    bool exiting  = mCtx.exiting;
    int  rc       = exiting ? last : mExec.exec_string_same_line(code);
    if (mCtx.exiting and not mCtx.exit_now and not exiting) rc = 0;   // (`exit`'s)
    bool ok       = rc == 0 and not (mCtx.aborting and not aborting);
    inserts.reset();
    auto reply = params.lookup("reply");
    if (reply and reply->get().is_set() and reply->get().is_array()) {
      inserts = reply->get().array();
    } else if (reply and reply->get().is_set() and reply->get().is_hash()) {
      inserts.emplace();
      for (auto& [k, v] : reply->get().hash()) inserts->push_back(v);
    } else if (reply and reply->get().is_set()) {
      inserts = vec<str>{reply->get().scalar()};
    } else if (auto r = params.lookup("REPLY"); r and r->get().is_set()) {
      inserts = vec<str>{r->get().scalar()};
    }
    // An `exit` there ends the shell: the glob stops (exiting()).
    if (not mCtx.exit_now) mCtx.aborting = aborting;
    mCtx.last_exit = last;
    return ok;
  };
  mGlobHooks.exiting = [this] { return mCtx.exit_now; };
  // oe:code: and o+func: $REPLY after running with it set to the name
  // (zsh's GS_EXEC sorting).
  mGlobHooks.sort_key = [this](strv code, const str& name) -> opt<str> {
    auto& params = mCtx.params;
    (void)params.set_scalar("REPLY", name);
    int  last     = mCtx.last_exit;
    bool aborting = mCtx.aborting;
    EvalContextScope context{mCtx, "globsort"};
    (void)mExec.exec_string_same_line(code);
    opt<str> out;
    if (not (mCtx.aborting and not aborting))
      if (auto r = params.lookup("REPLY"); r and r->get().is_set()) out = r->get().scalar();
    mCtx.aborting  = aborting;
    mCtx.last_exit = last;
    return out;
  };
  mGlobHooks.math = [this](strv expr) -> Result<s::int64_t> {
    // (zsh finds a subscript's end first, expanding nothing.)
    if (not parens_pair(expr))
      return s::unexpected(ShellError{ErrorKind::ExecError, "invalid subscript"});
    Scan scan{*this, Mode::Scalar};
    return scan.index(expr);
  };
  mGlobHooks.modify = [this](strv mods, const str& file) -> Result<str> {
    Scan scan{*this, Mode::Scalar};
    Value v;
    v.set = true;
    v.make_scalar(file);
    if (auto r = scan.apply_modifiers(v, mods, false, false); not r)
      return s::unexpected(r.error());
    return v.scalar;
  };
  return mGlobHooks;
}

Result<str> Expander::scalar(strv word, bool assignment, bool glob_assign) {
  // Plain text (a number, a name) has nothing to expand.
  mGlobAssign.reset();
  mAssignWords.reset();
  // (A command line's assignment makes words of what an operand's end cuts
  // in double quotes, an array; the rest are zsh's singsub.)
  bool command_line = glob_assign;
  glob_assign = glob_assign and assignment and mCtx.opts.get(OPT_GLOBASSIGN);
  if (word.find_first_of(glob_assign ? "$`\\'\"~<>(=*?[^#|" : "$`\\'\"~<>(=") == strv::npos)
    return str(word);
  // SH_FILE_EXPANSION: `~` and `=cmd` as written, before the parameters
  // (none in what they give, GLOB_SUBST's tokens neither).
  bool sh_file = mCtx.opts.get(OPT_SHFILEEXPANSION);
  str written(word);
  if (sh_file) {
    auto r = sh_file_expansion(written, false, assignment);
    if (not r) return s::unexpected(r.error());
    written = s::move(*r);
  }
  Scan scan{*this, Mode::Scalar};
  scan.top = true;
  scan.in_assign = assignment;
  scan.singsub = not command_line;
  scan.assign_words = command_line and assignment;
  if (auto r = scan.scan(written); not r) return s::unexpected(r.error());
  if (not command_line) scan.first_word();
  // (An operand's cut at the end of the word leaves nothing after it.)
  if (scan.fields.size() > 1 and scan.fields.back().text.empty() and not scan.fields.back().quoted)
    scan.fields.pop_back();
  if (scan.assign_words and scan.fields.size() > 1) {
    vec<str> words;
    for (auto& f : scan.fields) {
      if (sh_file) {
        words.push_back(s::move(f.text));
        continue;
      }
      auto done = file_expand(f, assignment, *this, mCtx);
      if (not done) return s::unexpected(done.error());
      words.push_back(s::move(done->text));
    }
    mAssignWords = s::move(words);
    return str{};
  }
  Field all;
  for (s::size_t k = 0; k < scan.fields.size(); ++k) {
    if (k) all.put(' ', true);
    all.append(scan.fields[k]);
  }
  if (sh_file) return s::move(all.text);
  auto done = file_expand(all, assignment, *this, mCtx);
  if (not done) return s::unexpected(done.error());
  // GLOB_ASSIGN: a value with unquoted wildcards is globbed (zsh's
  // addvars); glob_assign() then holds the matches.
  if (glob_assign and mCtx.opts.get(OPT_GLOB) and done->has_unlit_glob()) {
    auto gp = GlobPattern::compile(done->as_pattern());
    gp.text = mCtx.opts.nomatch() ? done->unescaped().text : done->text;
    auto m = glob_expand(gp, mCtx.opts, &glob_hooks());
    if (not m) return s::unexpected(m.error());
    mGlobAssign = s::move(*m);
    return mGlobAssign->size() == 1 ? (*mGlobAssign)[0] : str{};
  }
  return s::move(done->text);
}

Result<vec<str>> Expander::array_elements(strv src, vec<KeyedWord>* keyed) {
  StringInputSource in{str(src)};
  Lexer lex{in};
  // Elements are arguments: `(` starts a glob group word, a=( (a|b)1 ).
  // (Comments went as the array was read; a `#` left is a word's.)
  lex.push_state(static_cast<LexFlags>(LEX_ARGPAREN | LEX_STORED));
  lex.set_no_comments(WordsUncommented);
  // (Of the options only this one is the parser's still to know: `a}` one word.)
  if (OperandBraces == BraceText::IN_PROGRAM) lex.set_options(&braces_ignored());
  vec<str> raw;
  for (;;) {
    auto tok = lex.next_token();
    if (tok.is_eof()) break;
    // zsh's par_nl_wordlist: a newline or `;` separates the words, `!`
    // and `{` are words of their own, and so is a `}` the parser let through.
    if (tok.is_newline() or tok.type == TokType::TK_SEMI) continue;
    if (tok.type == TokType::TK_BANG or tok.type == TokType::TK_LBRACE
        or tok.type == TokType::TK_RBRACE)
      tok.type = TokType::TK_WORD;
    // `(<(cmd))`: a process substitution as an element.
    bool procsubst = tok.type == TokType::TK_REDIR and tok.text.size() > 2
                 and tok.text[1] == '(' and tok.text.back() == ')';
    if (tok.type != TokType::TK_WORD and tok.type < TokType::TK_IF and not procsubst)
      return s::unexpected(ShellError{ErrorKind::ParseError,
          "parse error near `" + tok.text + "'"});
    raw.push_back(s::move(tok.text));
  }
  // `[key]=value`: an unquoted `[` first, and `=` or `+=` after the first
  // unquoted `]` (the key's end and the value's start, or npos).
  auto key_end = [](strv w) -> s::size_t {
    if (w.empty() or w[0] != '[') return strv::npos;
    for (s::size_t i = 1; i < w.size(); ++i) {
      char c = w[i];
      if (c == '\\') {
        ++i;
      } else if (c == '\'' or c == '"') {
        bool dollar = c == '\'' and i > 0 and w[i - 1] == '$';
        while (++i < w.size() and w[i] != c)
          if (w[i] == '\\' and (c == '"' or dollar)) ++i;
      } else if (c == ']') {
        return w.substr(i + 1).starts_with('=') or w.substr(i + 1).starts_with("+=") ? i
                                                                                   : strv::npos;
      }
    }
    return strv::npos;
  };
  if (not keyed or s::none_of(raw.begin(), raw.end(),
                              [&](const str& w) { return key_end(w) != strv::npos; }))
    return words(raw, true);
  vec<str> out;
  // CSH_NULL_GLOB's "no match" is for the whole list (zsh's globlist).
  auto outer_csh = mCshList;
  csh_list_begin();
  struct Restore {
    ~Restore() { ex.mCshList = outer; }
    Expander& ex;
    opt<int>  outer;
  } restore{*this, outer_csh};
  for (const auto& w : raw) {
    s::size_t end = key_end(w);
    if (end == strv::npos) {
      // (No empty element dropped, an array's either.)
      // A word that gave none is an empty one, but a glob that matched
      // nothing goes.
      bool keep = s::exchange(mKeepEmpty, true);
      mGlobRemoved = false;
      s::size_t before = out.size();
      auto e = words_into(s::span<const str>(&w, 1), out, true);
      mKeepEmpty = keep;
      if (not e) return s::unexpected(e.error());
      if (out.size() == before and not mGlobRemoved) out.emplace_back();
      continue;
    }
    bool plus = w[end + 1] == '+';
    auto key = scalar(strv(w).substr(1, end - 1));
    if (not key) return s::unexpected(key.error());
    auto value = scalar(strv(w).substr(end + (plus ? 3 : 2)));
    if (not value) return s::unexpected(value.error());
    keyed->push_back({static_cast<s::uint32_t>(out.size()), plus});
    out.push_back(s::move(*key));
    out.push_back(s::move(*value));
  }
  if (auto r = csh_list_end(); not r) return s::unexpected(r.error());
  return out;
}

// Whether a backquote of a here-document's text is never closed (zsh's
// parsestr: a parse error, and none of it is run).
static bool open_backquote(strv t) {
  bool open = false;
  for (s::size_t i = t.find('`') == strv::npos ? t.size() : 0; i < t.size(); ++i) {
    if (t[i] == '\\') ++i;
    else if (t[i] == '`') open = not open;
    else if (not open and t.substr(i, 2) == "$(") i = s::min(find_close(t, i + 1), t.size());
  }
  return open;
}

Result<str> Expander::heredoc(strv body) {
  if (open_backquote(body)) return s::unexpected(subst_error("parse error"));
  ValueText text;
  Scan scan{*this, Mode::Heredoc};
  scan.singsub = true;
  if (auto r = scan.scan(body); not r) return s::unexpected(r.error());
  scan.first_word();
  str out;
  for (s::size_t k = 0; k < scan.fields.size(); ++k) {
    if (k) out += ' ';
    out += scan.fields[k].text;
  }
  return out;
}

Result<str> Expander::subscript(strv text, bool math, bool word) {
  if (text.find_first_of(word ? "$`\\'\"" : "$`\\") == strv::npos) return str(text);
  Scan scan{*this, Mode::Heredoc};
  if (word) return scan.expand_scalar(text, Mode::Scalar);
  scan.index_text = math;
  if (math) return scan.expand_scalar(math_subscript(text), Mode::Subscript);
  return scan.expand_scalar(text, Mode::Subscript);
}

Result<opt<vec<str>>> Expander::subscripted(strv name, strv sub) {
  Scan scan{*this, Mode::Heredoc};
  return scan.subscripted(name, sub);
}

Result<s::int64_t> Expander::arith(strv expr) {
  Scan scan{*this, Mode::Heredoc};
  return scan.arith(expr);
}

Result<MathNum> Expander::math(strv expr, char end) {
  Scan scan{*this, Mode::Heredoc};
  return scan.math(expr, nullptr, true, end);
}

Result<MathNum> Expander::eval_math(strv text) {
  Scan scan{*this, Mode::Heredoc};
  return scan.math(text, nullptr, false);
}

// A case or [[ = ]] pattern: zsh's singsub, whose prefork does `~` and
// `=cmd` at its start (filesub; under SH_FILE_EXPANSION on it as written).
Result<str> Expander::pattern(strv word, strv group_rest, bool filesub) {
  bool sh_file = mCtx.opts.get(OPT_SHFILEEXPANSION);
  str written(word);
  if (not filesub) {
    Scan scan{*this, Mode::Scalar};
    scan.top = mPatternProcSubst;
    scan.singsub = scan.in_pattern = true;
    if (auto r = scan.scan(written); not r) return s::unexpected(r.error());
    scan.first_word();
    str out;
    for (s::size_t k = 0; k < scan.fields.size(); ++k) {
      if (k) out += ' ';
      out += scan.fields[k].as_pattern();
    }
    return out;
  }
  if (not group_rest.empty()) {
    // The first of a group's alternatives: what follows it is `|…`, so a
    // `~` expands only before a `/`, and `=cmd` names `cmd|…`.
    Scan scan{*this, Mode::Scalar};
    scan.singsub = scan.in_pattern = true;
    if (auto r = scan.scan(written); not r) return s::unexpected(r.error());
    scan.first_word();
    Field all;
    for (s::size_t k = 0; k < scan.fields.size(); ++k) {
      if (k) all.put(' ', true);
      all.append(scan.fields[k]);
    }
    if (all.unlit(0) and all.text[0] == '~' and all.text.find('/') != str::npos) {
      if (auto r = tilde_expand(all, mCtx); not r) return s::unexpected(r.error());
    } else if (all.unlit(0) and all.text[0] == '=' and mCtx.opts.get(OPT_EQUALS)
               and not (all.text.size() > 1 and all.text[1] == '(')
               and mCtx.opts.nomatch()) {
      return s::unexpected(subst_error(all.text.substr(1) + "|" + str(group_rest) + " not found"));
    }
    return all.as_pattern();
  }
  if (sh_file) {
    auto r = sh_file_expansion(written, false);
    if (not r) return s::unexpected(r.error());
    written = s::move(*r);
  }
  Scan scan{*this, Mode::Scalar};
  scan.top = mPatternProcSubst;
  scan.singsub = scan.in_pattern = true;
  if (auto r = scan.scan(written); not r) return s::unexpected(r.error());
  scan.first_word();
  Field all;
  for (s::size_t k = 0; k < scan.fields.size(); ++k) {
    if (k) all.put(' ', true);
    all.append(scan.fields[k]);
  }
  if (not sh_file and not all.text.empty()) {
    auto r = file_expand(all, false, *this, mCtx);
    if (not r) return s::unexpected(r.error());
    all = s::move(*r);
  }
  return all.as_pattern();
}

}  // namespace jfsh
