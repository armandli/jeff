// Filename generation: glob_expand() is a port of zsh 5.9's zglob(),
// parsecomplist(), scanner(), insert(), the qualifier functions and
// gmatchcmp() (Src/glob.c): path components, (dir/)# closures, **/ and
// ***/, the qualifiers, and the matches in zsh's qsort order.  zsh's
// copyright and licence:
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

#include <jfsh/glob/glob.h>

#include <cassert>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <climits>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <utility>

#include <jfsh/core/aliases.h>
#include <jfsh/core/sort.h>
#include <jfsh/core/warn.h>
#include <jfsh/glob/pattern_syntax.h>

namespace jfsh {

str glob_unescape(strv s) {
  str out;
  out.reserve(s.size());
  for (s::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' and i + 1 < s.size()) ++i;
    out += s[i];
  }
  return out;
}

GlobPattern GlobPattern::compile(strv pat, GlobFlags flags) {
  GlobPattern g;
  g.raw   = str(pat);
  g.flags = flags;
  return g;
}

int collate(const str& a, const str& b, bool numeric) {
  if (int c = zstrcmp(a, b, numeric)) return c;
  return a.compare(b);
}

// ---------------------------------------------------------------------------
// Filename generation: zsh's zglob(), parsecomplist(), scanner() and
// insert() (glob.c), with its qualifier functions and gmatchcmp().
// ---------------------------------------------------------------------------
namespace {

// Sort keys and flags (zsh's GS_*).
constexpr int GS_NAME       = 1;
constexpr int GS_DEPTH      = 2;
constexpr int GS_EXEC       = 4;
constexpr int GS_SHIFT_BASE = 8;
constexpr int GS_SIZE       = GS_SHIFT_BASE;
constexpr int GS_ATIME      = GS_SHIFT_BASE << 1;
constexpr int GS_MTIME      = GS_SHIFT_BASE << 2;
constexpr int GS_CTIME      = GS_SHIFT_BASE << 3;
constexpr int GS_LINKS      = GS_SHIFT_BASE << 4;
constexpr int GS_SHIFT      = 5;
constexpr int GS__SIZE      = GS_SIZE << GS_SHIFT;
constexpr int GS__ATIME     = GS_ATIME << GS_SHIFT;
constexpr int GS__MTIME     = GS_MTIME << GS_SHIFT;
constexpr int GS__CTIME     = GS_CTIME << GS_SHIFT;
constexpr int GS__LINKS     = GS_LINKS << GS_SHIFT;
constexpr int GS_DESC       = GS_SHIFT_BASE << (2 * GS_SHIFT);
constexpr int GS_NONE       = GS_SHIFT_BASE << (2 * GS_SHIFT + 1);
constexpr int GS_NORMAL     = GS_SIZE | GS_ATIME | GS_MTIME | GS_CTIME | GS_LINKS;
constexpr int GS_LINKED     = GS_NORMAL << GS_SHIFT;
constexpr int MAX_SORTS     = 12;

// Units of L and of a m c (zsh's TT_*).
enum Units : s::uint8_t {
  TT_DAYS = 0, TT_HOURS, TT_MINS, TT_WEEKS, TT_MONTHS, TT_SECONDS,
  TT_BYTES = 0, TT_POSIX_BLOCKS, TT_KILOBYTES, TT_MEGABYTES, TT_GIGABYTES, TT_TERABYTES,
};

// One test of a qualifier list (zsh's struct qual).  kind 0 is an empty
// alternative, which passes.
struct Qual {
  char        kind  = 0;
  int         sense = 0;   // 1: negated (^), 2: of a symlink's target (-)
  int         range = 0;   // -1 less than, 1 more than, 0 equal
  int         amc   = 0;   // a m c: 0 1 2
  int         units = 0;
  s::int64_t  data  = 0;
  str         sdata;       // e and + code
};

using QualAlts = vec<vec<Qual>>;   // a file passes when one list does

struct SortSpec {
  int tp = 0;
  str exec;
};

// A pathname component (zsh's complist).
struct Seg {
  opt<CompiledPattern> pat;    // none: `pure` text, or any name (`any`)
  str  pure;
  int  closure = 0;            // (foo/)# 1, (foo/)## 2
  bool any     = false;        // `**`: every name (but dot files, as patterns)
  bool notdot  = false;        // PAT_NOGLD
  bool dot_ok  = false;        // the pattern may start with a literal `.`
  bool follow  = false;        // ***/
};

// The stat keys of a match that the sort needs (zsh's struct gmatch has
// them for the file and, `-`, its target); kept only when a sort uses them.
struct StatKeys {
  s::int64_t size = 0, atime = 0, mtime = 0, ctime = 0, links = 0;
  s::int64_t ansec = 0, mnsec = 0, cnsec = 0;
};

ShellError qual_error(str msg) { return ShellError{ErrorKind::BadPattern, s::move(msg)}; }

// The closing delimiter of a qualifier argument (zsh's get_strarg).
char end_char(char c) {
  switch (c) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '<': return '>';
    default:  return c;
  }
}

// The state of one glob (zsh's curglobdata).
struct Glob {
  const OptionState& opts;
  const GlobHooks*   hooks;
  bool               extended;   // EXTENDED_GLOB, or GLOB_EXTGLOB asked for it
  bool casepaths_nocase = false;  // CASE_PATHS with NO_CASE_GLOB
  bool nullglob = false, markdirs = false, listtypes = false, follow = false;
  bool noglobdots = false, numsort = false;
  bool have_inserts = false;
  int  gf_sorts = 0;
  vec<SortSpec> sorts{};
  vec<str> pre_words{}, post_words{};
  str  colonmod{};
  vec<bool> quoted{};            // per character of the list being read: quoted
  QualAlts quals{};
  s::int64_t shortcircuit = 0;
  s::int64_t first = 0, end = -1;
  vec<CompiledPattern> excludes{};

  str  pathbuf{};
  // The directory pathbuf[dirpos, …) is relative to: a path past
  // PATH_MAX is read from a directory opened on the way (zsh's lchdir
  // and pathbufcwd, without changing the shell's directory).
  s::size_t dirpos = 0;
  int  dirfd  = AT_FDCWD;
  int  errsfound = 0;            // the (#aN) errors the path made so far
  // The matches (zsh's matchbuf): names, and the stat keys the sorts use.
  vec<str>      matches{};
  vec<StatKeys> keys{}, linked{};
  vec<str> inserts{};
  opt<ShellError> error{};

  bool done() const {
    return error or (shortcircuit and static_cast<s::int64_t>(matches.size()) == shortcircuit);
  }

  Result<void> parse_quals(strv s);
  bool parse_complist(strv s, PatternFlags& flags, vec<Seg>& out);
  void ignore_case(Seg& seg, strv text, PatternFlags in) const;
  int  statfullpath(strv s, struct stat* st, bool l) const;
  // pathbuf from dirpos, "." for none.
  str  relpath(strv s = {}) const {
    str r = pathbuf.substr(dirpos) + str(s);
    return r.empty() ? "." : r;
  }
  bool rebase();
  bool test(const Qual& q, const str& name, const struct stat& st);
  void insert(const str& s, bool checked);
  void scanner(vec<Seg>& q, s::size_t qi);
};

// zsh's qgetnum: false (and "number expected") without a digit.
bool qgetnum(strv s, s::size_t& i, s::int64_t& v) {
  v = 0;
  if (i >= s.size() or not s::isdigit(static_cast<unsigned char>(s[i]))) return false;
  while (i < s.size() and s::isdigit(static_cast<unsigned char>(s[i]))) v = v * 10 + (s[i++] - '0');
  return true;
}

// zsh's qgetmodespec: the bits that must be set, and (<< 12) those that
// must be clear.  False on an invalid one.  A quoted `]` (`quoted`, per
// character of s) is no `]` token, so it ends no `[…]` spec.
bool qgetmodespec(strv s, s::size_t& i, s::int64_t& out, const vec<bool>& quoted) {
  s::int64_t yes = 0, no = 0, val, mask, t;
  auto at = [&](s::size_t k) -> char {
    if (k >= s.size()) return '\0';
    if (s[k] == ']' and k < quoted.size() and quoted[k]) return '\x01';
    return s[k];
  };
  char c = at(i), how, end;
  if (c == '=' or c == '+' or c == '-' or c == '?' or (c >= '0' and c <= '7')) {
    end = 0;
    c = 0;
  } else {
    end = end_char(c);
    ++i;
  }
  do {
    mask = 0;
    while (((c = at(i)) == 'u' or c == 'g' or c == 'o' or c == 'a') and end) {
      switch (c) {
        case 'o': mask |= 01007;
        break; case 'g': mask |= 02070;
        break; case 'u': mask |= 04700;
        break; case 'a': mask |= 07777;
        break; default: assert(false);   // should never get here
      }
      ++i;
    }
    how = c == '+' or c == '-' ? c : '=';
    if (c == '+' or c == '-' or c == '=') ++i;
    val = 0;
    if (mask) {
      while ((c = at(i++)) != ',' and c != end) {
        switch (c) {
          case 'x': val |= 00111;
          break; case 'w': val |= 00222;
          break; case 'r': val |= 00444;
          break; case 's': val |= 06000;
          break; case 't': val |= 01000;
          break; case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7':
            t = c - '0';
            val |= t | (t << 3) | (t << 6);

          break; default:
            return false;
        }
      }
      if (how == '=' or how == '+') {
        yes |= val & mask;
        val = ~val;
      }
      if (how == '=' or how == '-') no |= val & mask;
    } else if (not (end and c == end) and c != ',' and c) {
      t = 07777;
      while ((c = at(i)) == '?' or (c >= '0' and c <= '7')) {
        if (c == '?') {
          t = (t << 3) | 7;
          val <<= 3;
        } else {
          t <<= 3;
          val = (val << 3) | (c - '0');
        }
        ++i;
      }
      if (end and c != end and c != ',') return false;
      if (how == '=') {
        yes = (yes & ~t) | val;
        no = (no & ~t) | (~val & ~t);
      } else if (how == '+') {
        yes |= val;
      } else {
        no |= val;
      }
    } else {
      return false;
    }
  } while (end and c != end);
  out = (yes & 07777) | ((no & 07777) << 12);
  return true;
}

// Where a qualifier argument that opens at s[i] ends (zsh's get_strarg):
// npos without its closing delimiter.  zsh's `[` makes the end a `]`
// token, so one that was quoted (`quoted`, per character of s) is text.
s::size_t arg_end(strv s, s::size_t i, const vec<bool>& quoted) {
  char end = end_char(s[i]);
  for (s::size_t e = s.find(end, i + 1); e != strv::npos; e = s.find(end, e + 1))
    if (end != ']' or e >= quoted.size() or not quoted[e]) return e;
  return strv::npos;
}

// zsh's glob_exec_string: the code of e (delimited) or + (a name).
opt<str> exec_string(strv s, s::size_t& i, bool plus, const vec<bool>& quoted,
                     opt<ShellError>& err) {
  if (plus) {
    s::size_t b = i;
    while (i < s.size() and (s::isalnum(static_cast<unsigned char>(s[i])) or s[i] == '_')) ++i;
    if (i == b) {
      err = qual_error("missing identifier after `+'");
      return s::nullopt;
    }
    return str(s.substr(b, i - b));
  }
  if (i >= s.size()) {
    err = qual_error("missing end of string");
    return s::nullopt;
  }
  s::size_t e = arg_end(s, i, quoted);
  if (e == strv::npos) {
    err = qual_error("missing end of string");
    return s::nullopt;
  }
  str out(s.substr(i + 1, e - i - 1));
  i = e + 1;
  return out;
}

// zsh's checkglobqual: the `(` of a qualifier list ending `str`, and
// whether it is a `(#q…)` one; npos when there is none.  A `|` in it, or
// under EXTENDED_GLOB a `~`, makes it a group unless it is a (#q…) one.
s::size_t checkglobqual(strv str, bool nobareglob, bool extended, bool& hash_q) {
  hash_q = false;
  if (str.empty() or str.back() != ')') return strv::npos;
  auto escaped = [&](s::size_t k) {
    s::size_t n = 0;
    for (s::size_t j = k; j > 0 and str[j - 1] == '\\'; --j) ++n;
    return n % 2 == 1;
  };
  if (escaped(str.size() - 1)) return strv::npos;
  int paren = 0;
  s::size_t k = str.size() - 1;
  while (k-- > 0) {
    char c = str[k];
    if (escaped(k)) continue;
    if (c == '(' and paren == 0) break;
    if (c == ')') { ++paren; nobareglob = true; }
    else if (c == '|') nobareglob = true;
    else if (c == '~' and extended) nobareglob = true;
    else if (c == '(') --paren;
    if (k == 0) return strv::npos;
  }
  if (k == strv::npos or k >= str.size() or str[k] != '(') return strv::npos;
  if (extended and k + 1 < str.size() and str[k + 1] == '#') {
    if (k + 2 >= str.size() or str[k + 2] != 'q') return strv::npos;
    hash_q = true;
  } else if (nobareglob) {
    return strv::npos;
  }
  return k;
}

// The qualifier list `s` (the text inside its parentheses, (#q…)'s `#q`
// gone), merged into the qualifiers read so far, as zglob's loop does.
Result<void> Glob::parse_quals(strv s) {
  QualAlts newquals;
  int qualct = 0;
  int sense = 0;
  str newcolonmod;
  bool have_mod = false;
  s::size_t i = 0;
  auto fail = [&](str msg) -> Result<void> { return s::unexpected(qual_error(s::move(msg))); };
  while (i < s.size() and not have_mod) {
    Qual q;
    bool func = false;
    if (s[i] == ',') {
      ++i;
      sense = 0;
      if (qualct) {
        newquals.push_back({Qual{}});
        qualct = 0;
      }
      continue;
    }
    char c = s[i++];
    // zsh's `*` qualifier is its Star token: a quoted one is none.
    if (c == '*' and i - 1 < quoted.size() and quoted[i - 1])
      return fail("unknown file attribute: *");
    auto num = [&](s::int64_t& v) {
      if (not qgetnum(s, i, v)) {
        error = qual_error("number expected");
        v = 0;
      }
    };
    switch (c) {
      case ':':
        newcolonmod = str(s.substr(i - 1));
        have_mod = true;
        colonmod = newcolonmod + colonmod;

      break; case '^': sense ^= 1;
      break; case '-': sense ^= 2;
      break; case '@': case '=': case 'p': case '/': case '.': case '*':
      case 'R': case 'W': case 'X': case 'A': case 'I': case 'E':
      case 'r': case 'w': case 'x': case 's': case 'S': case 't': case 'F':
        q.kind = c;
        func = true;

      break; case '%':
        q.kind = '%';
        if (i < s.size() and (s[i] == 'b' or s[i] == 'c')) q.data = s[i++];
        func = true;

      break; case 'd':
        q.kind = 'd';
        num(q.data);
        func = true;

      break; case 'l':
        q.kind = 'l';
        q.amc = -1;
        if ((q.range = i < s.size() and s[i] == '+' ? 1 : i < s.size() and s[i] == '-' ? -1 : 0))
          ++i;
        num(q.data);
        func = true;

      break; case 'U': q.kind = 'u'; q.data = ::geteuid(); func = true;
      break; case 'G': q.kind = 'g'; q.data = ::getegid(); func = true;
      break; case 'u': case 'g': {
        q.kind = c;
        func = true;
        if (i < s.size() and s::isdigit(static_cast<unsigned char>(s[i]))) {
          num(q.data);
          break;
        }
        if (i >= s.size()) {
          error = qual_error(str("missing delimiter for '") + c + "' glob qualifier");
          break;
        }
        s::size_t close = arg_end(s, i, quoted);
        if (close == strv::npos) {
          error = qual_error(str("missing delimiter for '") + c + "' glob qualifier");
          break;
        }
        str name(s.substr(i + 1, close - i - 1));
        i = close + 1;
        if (c == 'u') {
          if (struct passwd* pw = ::getpwnam(name.c_str())) q.data = pw->pw_uid;
          else error = qual_error("unknown username '" + name + "'");
        } else {
          if (struct group* gr = ::getgrnam(name.c_str())) q.data = gr->gr_gid;
          else error = qual_error("unknown group");
        }
      }

      break; case 'f':
        q.kind = 'f';
        if (not qgetmodespec(s, i, q.data, quoted)) {
          error = qual_error("invalid mode specification");
          q.data = 0;
        }
        func = true;

      break; case 'M':
        if ((markdirs = not (sense & 1))) follow = sense & 2;

      break; case 'T':
        if ((listtypes = not (sense & 1))) follow = sense & 2;

      break; case 'N': nullglob = not (sense & 1);
      break; case 'D': noglobdots = sense & 1;
      break; case 'n': numsort = not (sense & 1);
      break; case 'Y': {
        shortcircuit = not (sense & 1);
        if (shortcircuit) {
          strv saved = s.substr(i);
          s::int64_t v = 0;
          num(v);
          if (v > INT32_MAX) return fail("value too big: Y" + str(saved));
          shortcircuit = v;
        }
      }

      break; case 'a': case 'm': case 'c': case 'L': {
        q.kind = c;
        func = true;
        if (c == 'L') {
          q.kind = 'L';
          q.amc = -1;
          q.units = TT_BYTES;
          char u = i < s.size() ? s[i] : '\0';
          if (u == 'p' or u == 'P') q.units = TT_POSIX_BLOCKS, ++i;
          else if (u == 'k' or u == 'K') q.units = TT_KILOBYTES, ++i;
          else if (u == 'm' or u == 'M') q.units = TT_MEGABYTES, ++i;
          else if (u == 'g' or u == 'G') q.units = TT_GIGABYTES, ++i;
          else if (u == 't' or u == 'T') q.units = TT_TERABYTES, ++i;
        } else {
          q.kind = 'T';   // qualtime
          q.amc = c == 'a' ? 0 : c == 'm' ? 1 : 2;
          q.units = TT_DAYS;
          char u = i < s.size() ? s[i] : '\0';
          if (u == 'h') q.units = TT_HOURS, ++i;
          else if (u == 'm') q.units = TT_MINS, ++i;
          else if (u == 'w') q.units = TT_WEEKS, ++i;
          else if (u == 'M') q.units = TT_MONTHS, ++i;
          else if (u == 's') q.units = TT_SECONDS, ++i;
          else if (u == 'd') ++i;
        }
        if ((q.range = i < s.size() and s[i] == '+' ? 1 : i < s.size() and s[i] == '-' ? -1 : 0))
          ++i;
        num(q.data);
      }

      break; case 'o': case 'O': {
        if (static_cast<int>(sorts.size()) == MAX_SORTS)
          return fail("too many glob sort specifiers");
        int t = 0;
        SortSpec spec;
        char k = i < s.size() ? s[i] : '\0';
        s::size_t send = i + 1;
        switch (k) {
          case 'n': t = GS_NAME;
          break; case 'L': t = GS_SIZE;
          break; case 'l': t = GS_LINKS;
          break; case 'a': t = GS_ATIME;
          break; case 'm': t = GS_MTIME;
          break; case 'c': t = GS_CTIME;
          break; case 'd': t = GS_DEPTH;
          break; case 'N': t = GS_NONE;
          break; case 'e': case '+': {
            t = GS_EXEC;
            opt<ShellError> err;
            auto code = exec_string(s, send, k == '+', quoted, err);
            if (not code) return s::unexpected(*err);
            spec.exec = s::move(*code);
          }

          break; default:
            return fail("unknown sort specifier");
        }
        if ((sense & 2) and (t & (GS_SIZE | GS_ATIME | GS_MTIME | GS_CTIME | GS_LINKS)))
          t <<= GS_SHIFT;
        if (t != GS_EXEC and (gf_sorts & t)) return fail("doubled sort specifier");
        gf_sorts |= t;
        spec.tp = t | (((sense & 1) ^ (c == 'O')) ? GS_DESC : 0);
        sorts.push_back(s::move(spec));
        i = send;
      }

      break; case '+': case 'e': {
        opt<ShellError> err;
        auto code = exec_string(s, i, c == '+', quoted, err);
        if (not code) {
          error = err;
        } else {
          q.kind = 'e';
          q.sdata = s::move(*code);
          func = true;
        }
      }

      break; case '[': {
        // zsh's getindex on a value with no parameter: [n] or [n,m],
        // arithmetic, counting from 1.
        // The `]` that closes it, past nested ones (`[$a[1],2]`).
        s::size_t close = i;
        for (int depth = 1; close < s.size(); ++close) {
          if (s[close] == '[') ++depth;
          else if (s[close] == ']' and --depth == 0) break;
        }
        if (close >= s.size() or close == i) return fail("invalid subscript");
        strv spec = s.substr(i, close - i);
        s::size_t comma = spec.find(',');
        auto eval = [&](strv e) -> Result<s::int64_t> {
          if (hooks and hooks->math) return hooks->math(e);
          return s::strtoll(str(e).c_str(), nullptr, 10);
        };
        auto lo = eval(spec.substr(0, comma));
        if (not lo) return s::unexpected(lo.error());
        s::int64_t start = *lo, endv = start;
        if (comma != strv::npos) {
          auto hi = eval(spec.substr(comma + 1));
          if (not hi) return s::unexpected(hi.error());
          endv = *hi;
        }
        if (start > 0) {
          --start;
        } else if (start == 0 and endv == 0) {
          if (opts.get(OPT_KSH_ZERO_SUBSCRIPT)) endv = 1;
          else start = -1;
        }
        first = start;
        end = endv;
        i = close + 1;
      }

      break; case 'P': {
        opt<ShellError> err;
        auto w = exec_string(s, i, false, quoted, err);
        if (w) (sense & 1 ? post_words : pre_words).push_back(s::move(*w));
        else error = err;
      }

      break; default:
        return fail(str("unknown file attribute: ") + c);
    }
    if (func) {
      q.sense = sense;
      if (newquals.empty()) newquals.emplace_back();
      auto& alt = newquals.back();
      if (alt.size() == 1 and alt[0].kind == 0) alt.clear();
      alt.push_back(s::move(q));
      ++qualct;
    }
    if (error) return s::unexpected(*error);
  }
  if (not quals.empty() and not newquals.empty()) {
    if (quals.size() > 1 or newquals.size() > 1) {
      QualAlts merged;
      for (const auto& n : newquals)
        for (const auto& o : quals) {
          merged.push_back(n);
          merged.back().insert(merged.back().end(), o.begin(), o.end());
        }
      quals = s::move(merged);
    } else {
      newquals[0].insert(newquals[0].end(), quals[0].begin(), quals[0].end());
      quals = s::move(newquals);
    }
  } else if (not newquals.empty()) {
    quals = s::move(newquals);
  }
  return {};
}

// The end of the path component starting at s[i]: the next `/` outside
// brackets.  npos when a `/` comes inside parentheses, which zsh's
// PAT_FILE compilation cannot close.
s::size_t segment_end(strv s, s::size_t i, bool sh_glob) {
  int depth = 0;
  for (; i < s.size(); ++i) {
    char c = s[i];
    if (c == '\\') { ++i; continue; }
    if (c == '[') {
      s::size_t e = pattern::bracket_end(s, i);
      if (e != strv::npos) { i = e - 1; continue; }
    }
    if (c == '(' and not sh_glob) ++depth;
    else if (c == ')' and depth > 0) --depth;
    else if (c == '/') return depth ? strv::npos : i;
  }
  return depth ? strv::npos : s.size();
}

// The pattern's components (zsh's parsecomplist).  False when it is bad.
bool Glob::parse_complist(strv s, PatternFlags& flags, vec<Seg>& out) {
  bool mb = opts.multibyte();
  bool sh_glob = opts.get(OPT_SHGLOB);
  if (s.size() >= 2 and s[0] == '*' and s[1] == '*') {
    bool shortglob = false;
    if ((s.size() > 2 and s[2] == '/') or (s.size() > 3 and s[2] == '*' and s[3] == '/')
        or (shortglob = opts.get(OPT_GLOBSTARSHORT))) {
      bool fol = s.size() > 2 and s[2] == '*';
      s::size_t skip = (shortglob ? 1u : 3u) + (fol ? 1u : 0u);
      Seg seg;
      seg.any     = true;
      seg.notdot  = noglobdots;
      seg.closure = 1;
      seg.follow  = fol;
      out.push_back(s::move(seg));
      if (not parse_complist(s.substr(s::min(skip, s.size())), flags, out)) return false;
      return true;
    }
  }
  // (dir/)# and (dir/)##.
  if (extended and not sh_glob and not s.empty() and s[0] == '(') {
    // The `)` closing it.
    int depth = 0;
    s::size_t k = 0;
    for (; k < s.size(); ++k) {
      if (s[k] == '\\') { ++k; continue; }
      if (s[k] == '(') ++depth;
      else if (s[k] == ')' and --depth == 0) break;
    }
    if (k < s.size() and k + 1 < s.size() and s[k + 1] == '#' and k >= 1 and s[k - 1] == '/'
        and (k < 2 or s[k - 2] != '\\')) {
      s::size_t e = segment_end(s.substr(1), 0, sh_glob);
      if (e == strv::npos or e + 1 != k - 1) return false;
      strv inner = s.substr(1, e);
      Seg seg;
      auto [pat, f] = CompiledPattern::compile_segment(inner, flags, extended, mb);
      if (pat.bad()) return false;
      seg.pat = s::move(pat);
      ignore_case(seg, inner, flags);
      flags = f;
      s::size_t rest = k + 2;
      int pd = 0;
      if (rest < s.size() and s[rest] == '#') { pd = 1; ++rest; }
      seg.notdot  = noglobdots;
      seg.closure = inner.empty() ? 0 : 1 + pd;
      if (inner.empty()) seg.pat.reset(), seg.pure = "";
      seg.dot_ok = seg.pat and seg.pat->leading_dot();
      out.push_back(s::move(seg));
      return parse_complist(s.substr(rest), flags, out);
    }
  }
  s::size_t e = segment_end(s, 0, sh_glob);
  if (e == strv::npos) return false;
  strv text = s.substr(0, e);
  Seg seg;
  seg.notdot = noglobdots;
  // A plain string with no flags in force is looked up as it is; so are
  // `.` and `..` (zsh's patcompile and P_PURESTR).
  bool plain_flags = not flags.nocase and not flags.lower and flags.approx == 0;
  str lit = glob_unescape(text);
  // (A `~` that starts it excludes: `*/~b`.)
  bool exclusion = extended and text.size() > 1 and text[0] == '~';
  if (not exclusion and not has_glob_chars(text, extended)
      and (plain_flags or lit == "." or lit == "..")) {
    seg.pure = s::move(lit);
  } else {
    PatternFlags in = flags;
    auto [pat, after] = CompiledPattern::compile_segment(text, in, extended, mb);
    if (pat.bad()) return false;
    seg.pat = s::move(pat);
    flags   = after;
    if (auto p = seg.pat->pure_text()) {
      seg.pure = s::move(*p);
      seg.pat.reset();
    } else {
      ignore_case(seg, text, in);
    }
  }
  seg.dot_ok = seg.pat and seg.pat->leading_dot();
  out.push_back(s::move(seg));
  if (e < s.size()) return parse_complist(s.substr(e + 1), flags, out);
  return true;
}

// Under CASE_PATHS and NO_CASE_GLOB, a component that is no plain string
// matches without case (zsh's patcompile ORs GF_IGNCASE into its own
// flags only, not those passed on): compiled again so from `in`.
void Glob::ignore_case(Seg& seg, strv text, PatternFlags in) const {
  if (not casepaths_nocase or in.nocase or (seg.pat and seg.pat->pure_text())) return;
  in.nocase = true;
  seg.pat = CompiledPattern::compile_segment(text, in, extended, opts.multibyte()).pattern;
}

// zsh's statfullpath: `s` appended to the path so far; with `st`, its
// stat (lstat with `l`); without, whether it exists (a dangling symlink
// counts with `l`).  "" is the path itself.  0 when found.
int Glob::statfullpath(strv s, struct stat* st, bool l) const {
  str buf = pathbuf.substr(dirpos) + str(s);
  bool dir_check = false;
  if (s.empty() and not pathbuf.empty()) {
    if (st) {
      buf += '.';
      l = false;
    } else {
      dir_check = true;
    }
  }
  // The directory read from itself (no path: none).
  if (buf.empty()) {
    if (pathbuf.empty()) return -1;
    buf = ".";
  }
  if (st) return ::fstatat(dirfd, buf.c_str(), st, l ? AT_SYMLINK_NOFOLLOW : 0);
  if (dir_check) {
    struct stat tmp{};
    if (::fstatat(dirfd, buf.c_str(), &tmp, 0)) return -1;
    return S_ISDIR(tmp.st_mode) ? 0 : -1;
  }
  if (::faccessat(dirfd, buf.c_str(), F_OK, 0) == 0) return 0;
  if (not l) return -1;
  char lbuf[1];
  if (::readlinkat(dirfd, buf.c_str(), lbuf, 1) >= 0) return 0;
  return -1;
}

// zsh's lchdir in scanner(): the directory pathbuf names becomes the one
// the rest of it is read from.  False when it cannot be opened.
bool Glob::rebase() {
  int fd = ::openat(dirfd, relpath().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return false;
  dirfd  = fd;
  dirpos = pathbuf.size();
  return true;
}

// zsh's file_type().
char file_type(mode_t m) {
  if (S_ISBLK(m)) return '#';
  if (S_ISCHR(m)) return '%';
  if (S_ISDIR(m)) return '/';
  if (S_ISFIFO(m)) return '|';
  if (S_ISLNK(m)) return '@';
  if (S_ISREG(m)) return (m & 0111) ? '*' : ' ';
  if (S_ISSOCK(m)) return '=';
  return '?';
}

// The qualifier functions of zsh's glob.c.
bool Glob::test(const Qual& q, const str& name, const struct stat& st) {
  mode_t m = st.st_mode;
  auto ranged = [&](s::int64_t v) {
    return q.range < 0 ? v < q.data : q.range > 0 ? v > q.data : v == q.data;
  };
  switch (q.kind) {
    case '@': return S_ISLNK(m);
    break; case '=': return S_ISSOCK(m);
    break; case 'p': return S_ISFIFO(m);
    break; case '/': return S_ISDIR(m);
    break; case '.': return S_ISREG(m);
    break; case '%':
      return q.data == 'b' ? S_ISBLK(m) : q.data == 'c' ? S_ISCHR(m) : S_ISBLK(m) or S_ISCHR(m);
    break; case '*': return S_ISREG(m) and (m & 0111);
    break; case 'R': return m & 0004;
    break; case 'W': return m & 0002;
    break; case 'X': return m & 0001;
    break; case 'A': return m & 0040;
    break; case 'I': return m & 0020;
    break; case 'E': return m & 0010;
    break; case 'r': return m & 0400;
    break; case 'w': return m & 0200;
    break; case 'x': return m & 0100;
    break; case 's': return m & 04000;
    break; case 'S': return m & 02000;
    break; case 't': return m & 01000;
    break; case 'd': return static_cast<s::int64_t>(st.st_dev) == q.data;
    break; case 'l': return ranged(static_cast<s::int64_t>(st.st_nlink));
    break; case 'u': return static_cast<s::int64_t>(st.st_uid) == q.data;
    break; case 'g': return static_cast<s::int64_t>(st.st_gid) == q.data;
    break; case 'f': {
      s::int64_t v = m & 07777, y = q.data & 07777, n = q.data >> 12;
      return (v & y) == y and not (v & n);
    }

    break; case 'F': {
      if (not S_ISDIR(m)) return false;
      if (st.st_nlink > 2) return true;
      DIR* d = ::opendir(name.c_str());
      if (not d) return false;
      bool any = false;
      while (auto* e = ::readdir(d)) {
        strv n(e->d_name);
        if (n != "." and n != "..") { any = true; break; }
      }
      ::closedir(d);
      return any;
    }

    break; case 'L': {
      s::int64_t v = static_cast<s::int64_t>(st.st_size);
      static constexpr s::int64_t unit[] = {1, 512, 1024, 1048576, 1073741824, 1099511627776};
      s::int64_t u = unit[q.units];
      if (u > 1) v = (v + u - 1) / u;
      return ranged(v);
    }

    break; case 'T': {
      s::time_t when = q.amc == 0 ? st.st_atime : q.amc == 1 ? st.st_mtime : st.st_ctime;
      s::int64_t diff = s::time(nullptr) - when;
      switch (q.units) {
        case TT_DAYS: diff /= 86400;
        break; case TT_HOURS: diff /= 3600;
        break; case TT_MINS: diff /= 60;
        break; case TT_WEEKS: diff /= 604800;
        break; case TT_MONTHS: diff /= 2592000;
        break; default: break;
      }
      return ranged(diff);
    }

    break; case 'e': {
      if (not hooks or not hooks->eval) return false;
      opt<vec<str>> ins;
      bool ok = hooks->eval(q.sdata, name, ins);
      if (ins) {
        inserts = s::move(*ins);
        have_inserts = true;
      }
      // An `exit` in the code ends the glob, and the command, at once.
      if (hooks->exiting and hooks->exiting()) error = ShellError{ErrorKind::BadPattern, ""};
      return ok;
    }

    break; default: return false;
  }
}

// zsh's insert(): the file `s` in the directory pathbuf names, if the
// qualifiers pass.
void Glob::insert(const str& s, bool checked) {
  struct stat buf{}, buf2{};
  str news = s;
  int statted = 0;
  inserts.clear();
  have_inserts = false;
  if (not excludes.empty()) {
    str full = pathbuf + s;
    for (const auto& ex : excludes)
      if (ex.matches(full)) return;
  }
  if (listtypes or markdirs) {
    if (statfullpath(s, &buf, true)) return;
    checked = true;
    statted = 1;
    mode_t mode = buf.st_mode;
    if (follow) {
      if (not S_ISLNK(mode) or statfullpath(s, &buf2, false)) buf2 = buf;
      statted |= 2;
      mode = buf2.st_mode;
    }
    if (listtypes or S_ISDIR(mode)) news += file_type(mode);
  }
  if (not quals.empty()) {
    if (not statted and statfullpath(s, &buf, true)) return;
    news = pathbuf + news;
    statted = 1;
    s::size_t alt = 0, k = 0;
    while (alt < quals.size() and k < quals[alt].size() and quals[alt][k].kind) {
      const Qual& q = quals[alt][k];
      if ((q.sense & 2) and not (statted & 2)) {
        if (not S_ISLNK(buf.st_mode) or statfullpath(s, &buf2, false)) buf2 = buf;
        statted |= 2;
      }
      const struct stat& bp = (q.sense & 2) ? buf2 : buf;
      if ((not test(q, news, bp) ^ q.sense) & 1) {
        if (++alt == quals.size()) return;
        k = 0;
        continue;
      }
      ++k;
    }
    if (error) return;
  } else if (not checked) {
    if (statfullpath(s, nullptr, true)) return;
    news = pathbuf + news;
  } else {
    news = pathbuf + news;
  }
  vec<str> names;
  if (have_inserts) names = s::move(inserts);
  else names.push_back(s::move(news));
  for (auto& name : names) {
    if (not colonmod.empty() and hooks and hooks->modify) {
      auto m = hooks->modify(colonmod, name);
      if (not m) {
        error = m.error();
        return;
      }
      name = s::move(*m);
    }
    if (not statted and (gf_sorts & GS_NORMAL)) {
      statfullpath(s, &buf, true);
      statted = 1;
    }
    if (not (statted & 2) and (gf_sorts & GS_LINKED)) {
      if (statted) {
        if (not S_ISLNK(buf.st_mode) or statfullpath(s, &buf2, false)) buf2 = buf;
      } else if (statfullpath(s, &buf2, false)) {
        statfullpath(s, &buf2, true);
      }
      statted |= 2;
    }
#ifdef __APPLE__
#define JFSH_NSEC(st, x) (st).st_##x##timespec.tv_nsec
#else
#define JFSH_NSEC(st, x) (st).st_##x##tim.tv_nsec
#endif
    auto stat_keys = [](const struct stat& b) {
      return StatKeys{static_cast<s::int64_t>(b.st_size), b.st_atime, b.st_mtime, b.st_ctime,
                      static_cast<s::int64_t>(b.st_nlink), JFSH_NSEC(b, a), JFSH_NSEC(b, m),
                      JFSH_NSEC(b, c)};
    };
#undef JFSH_NSEC
    if (gf_sorts & GS_NORMAL) keys.push_back((statted & 1) ? stat_keys(buf) : StatKeys{});
    if (gf_sorts & GS_LINKED) linked.push_back((statted & 2) ? stat_keys(buf2) : StatKeys{});
    matches.push_back(s::move(name));
  }
}

// Whether `name` in a directory passes component `seg` (zsh's pattry, with
// PAT_NOGLD: a leading `.` only as a literal one), with the path's (#aN)
// errors `errs` and the cap `force`: the errors in all, none for no match
// (see CompiledPattern::matches_file()).
opt<int> seg_matches(const Seg& seg, strv name, int errs, int force = -1) {
  if (seg.notdot and not name.empty() and name[0] == '.' and not seg.dot_ok) return s::nullopt;
  if (seg.any) return errs;
  return seg.pat->matches_file(name, errs, force);
}

// zsh's scanner(): matches component q[qi] in the directory pathbuf names.
void Glob::scanner(vec<Seg>& q, s::size_t qi) {
  if (qi >= q.size() or error) return;
  // The directory read from as this call starts, put back as it ends.
  struct Restore {
    ~Restore() {
      if (g.dirfd != fd) ::close(g.dirfd);
      g.dirfd  = fd;
      g.dirpos = pos;
    }
    Glob&     g;
    int       fd;
    s::size_t pos;
  } restore{*this, dirfd, dirpos};
  // The errors made before this component, as the call starts (the
  // closure's first call below may change errsfound).
  int errssofar = errsfound;
  Seg& seg = q[qi];
  int closure = seg.closure;
  if (closure) {
    if (seg.closure == 2) {
      seg.closure = 1;
    } else {
      scanner(q, qi + 1);
      if (done()) return;
    }
  }
  bool last = qi + 1 == q.size();
  if (not seg.pat and not seg.any) {
    const str& text = seg.pure;
    s::size_t l = text.size();
    if (l + (l == 0) + pathbuf.size() - dirpos >= PATH_MAX) {
      if (l >= PATH_MAX or not rebase()) return;
    }
    if (not last) {
      s::size_t oppos = pathbuf.size();
      bool add = true;
      if (seg.closure and not pathbuf.empty()) {
        if (text == ".") {
          add = false;
        } else if (text == "..") {
          struct stat sr{}, sc{};
          add = ::stat("/", &sr) or ::fstatat(dirfd, relpath().c_str(), &sc, 0)
             or sr.st_ino != sc.st_ino or sr.st_dev != sc.st_dev;
        }
      }
      if (add) {
        pathbuf += text;
        pathbuf += '/';
        if (not closure or not statfullpath("", nullptr, true)) {
          scanner(q, seg.closure ? qi : qi + 1);
          if (done()) return;
        }
        pathbuf.resize(oppos);
      }
    } else {
      insert(text, false);
    }
    return;
  }
  int lockfd = ::openat(dirfd, relpath().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (lockfd < 0) return;
  DIR* lock = ::fdopendir(lockfd);
  if (not lock) {
    ::close(lockfd);
    return;
  }
  bool rebased = false;   // zsh's pbcwdsav == pathbufcwd
  // The subdirectories to go on in, with the errors made to get there.
  vec<s::pair<str, int>> subdirs;
  while (auto* ent = ::readdir(lock)) {
    strv fn(ent->d_name);
    if (fn == "." or fn == "..") continue;
    if (error) break;
    auto errs = seg_matches(seg, fn, errssofar);
    if (not errs) continue;
    errsfound = *errs;
    if (not rebased and fn.size() + pathbuf.size() - dirpos >= PATH_MAX) {
      if (not rebase()) break;
      rebased = true;
    }
    if (not last) {
      // Errors made here may be more than the name needs ((ab)#(cb)# on
      // abcb), which would stop later components matching: as zsh, try
      // again allowing fewer while it still matches.
      if (errsfound > errssofar) {
        int force = errsfound - 1;
        while (force >= errssofar) {
          auto fewer = seg_matches(seg, fn, errssofar, force);
          if (not fewer) break;
          force = *fewer - 1;
        }
        errsfound = force + 1;
      }
      if (closure) {
        struct stat st{};
        if (statfullpath(fn, &st, not seg.follow)) {
          // As scanner(): other errors than a missing file are told.
          if (errno != ENOENT and errno != EINTR and errno != ENOTDIR) {
            str e = s::strerror(errno);
            if (not e.empty())
              e[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(e[0])));
            zwarn(e + ": " + str(fn));
          }
          continue;
        }
        if (not S_ISDIR(st.st_mode)) continue;
      }
      subdirs.emplace_back(fn, errsfound);
    } else {
      insert(str(fn), true);
      if (done()) {
        ::closedir(lock);
        return;
      }
    }
  }
  ::closedir(lock);
  s::size_t oppos = pathbuf.size();
  for (const auto& [fn, errs] : subdirs) {
    pathbuf += fn;
    pathbuf += '/';
    errsfound = errs;
    scanner(q, seg.closure ? qi : qi + 1);
    if (done()) return;
    pathbuf.resize(oppos);
  }
}

// What gmatchcmp() compares by, for ::qsort, which takes no context: the
// names and oe/o+ keys prepared once each.
struct SortData {
  const Glob&               g;
  ZstrcmpCache              names{};
  vec<vec<str>>             exec{};      // per GS_EXEC sort, a key per match
  vec<ZstrcmpCache>         exec_keys{};
};

thread_local const SortData* Sorting = nullptr;

int gmatchcmp(const void* pa, const void* pb) {
  s::size_t a = *static_cast<const s::size_t*>(pa);
  s::size_t b = *static_cast<const s::size_t*>(pb);
  const SortData& d = *Sorting;
  const Glob& g = d.g;
  s::size_t exec = 0;
  for (const auto& sp : g.sorts) {
    s::int64_t r = 0;
    switch (sp.tp & ~GS_DESC) {
      case GS_NAME:
        r = d.names.compare(b, a, g.numsort);
      break; case GS_DEPTH: {
        strv an = g.matches[a], bn = g.matches[b];
        s::size_t ai = 0, bi = 0;
        while (ai < an.size() and bi < bn.size() and an[ai] == bn[bi]) ++ai, ++bi;
        if ((ai == an.size() or bi == bn.size()) and ai > 0 and an[ai - 1] == '/') --ai, --bi;
        int slasha = 0, slashb = 0;
        if (ai < an.size())
          for (; ai + 1 < an.size(); ++ai)
            if (an[ai] == '/') { slasha = 1; break; }
        if (bi < bn.size())
          for (; bi + 1 < bn.size(); ++bi)
            if (bn[bi] == '/') { slashb = 1; break; }
        r = slasha - slashb;
      }
      break; case GS_EXEC:
        r = d.exec_keys[exec].compare(b, a, g.numsort);
        ++exec;
      break; case GS_SIZE:   r = g.keys[b].size - g.keys[a].size;
      break; case GS_ATIME:
        r = g.keys[a].atime - g.keys[b].atime;
        if (not r) r = g.keys[a].ansec - g.keys[b].ansec;
      break; case GS_MTIME:
        r = g.keys[a].mtime - g.keys[b].mtime;
        if (not r) r = g.keys[a].mnsec - g.keys[b].mnsec;
      break; case GS_CTIME:
        r = g.keys[a].ctime - g.keys[b].ctime;
        if (not r) r = g.keys[a].cnsec - g.keys[b].cnsec;
      break; case GS_LINKS:  r = g.keys[b].links - g.keys[a].links;
      break; case GS__SIZE:  r = g.linked[b].size - g.linked[a].size;
      break; case GS__ATIME:
        r = g.linked[a].atime - g.linked[b].atime;
        if (not r) r = g.linked[a].ansec - g.linked[b].ansec;
      break; case GS__MTIME:
        r = g.linked[a].mtime - g.linked[b].mtime;
        if (not r) r = g.linked[a].mnsec - g.linked[b].mnsec;
      break; case GS__CTIME:
        r = g.linked[a].ctime - g.linked[b].ctime;
        if (not r) r = g.linked[a].cnsec - g.linked[b].cnsec;
      break; case GS__LINKS: r = g.linked[b].links - g.linked[a].links;
      break; default:
        break;
    }
    if (r) return (sp.tp & GS_DESC) ? (r < 0 ? 1 : -1) : (r > 0 ? 1 : -1);
  }
  return 0;
}

}  // namespace

bool ends_in_hash_q(strv s) {
  bool hash_q = false;
  return checkglobqual(s, true, true, hash_q) != strv::npos and hash_q;
}

Result<vec<str>> glob_expand(
    const GlobPattern& pat,
    const OptionState& opts,
    const GlobHooks*   hooks)
{
  str raw = pat.raw;
  const str shown = pat.text.empty() ? glob_unescape(pat.raw) : pat.text;
  // A `?` right after a leading `%` is no wildcard, so job specs such as
  // `%?foo` need no quoting (zsh's haswilds).
  if (raw.starts_with("%?")) raw.insert(1, 1, '\\');
  bool extended = opts.extended_glob() or (pat.flags & GLOB_EXTGLOB);
  auto bad_pattern = [&]() -> Result<vec<str>> {
    if (not opts.get(OPT_BADPATTERN)) return vec<str>{shown};
    return s::unexpected(qual_error("bad pattern: " + shown));
  };
  // An unclosed `(` or `[` is a bad pattern, as in zsh (`echo a[b`,
  // `echo (b`); a `[` alone is the word `[`.  Under NO_BAD_PATTERN the
  // word stays as it is.  One in a qualifier list is the list's error
  // (`*([)`), so with one the check waits for the list to go.  Under SH_GLOB
  // a `(` is text but in a KSH_GLOB group.
  bool sh_glob = opts.get(OPT_SHGLOB), ksh_glob = opts.get(OPT_KSH_GLOB);
  auto unclosed = [&](strv r) {
    if (r == "[") return false;
    int parens = 0;
    for (s::size_t i = 0; i < r.size(); ++i) {
      char c = r[i];
      if (c == '\\') { ++i; continue; }
      if (c == '[') {
        s::size_t end = pattern::bracket_end(r, i);
        if (end == strv::npos) return true;
        i = end - 1;
      } else if (c == '(') {
        if (not sh_glob or parens > 0
            or (ksh_glob and i > 0 and strv("@*+?!").find(r[i - 1]) != strv::npos))
          ++parens;
      } else if (c == ')' and parens > 0) {
        --parens;
      }
    }
    return parens > 0;
  };
  bool deferred = false;
  if (unclosed(raw)) {
    bool hash_q = false;
    if (checkglobqual(raw, not opts.get(OPT_BAREGLOBQUAL), extended, hash_q) == strv::npos)
      return bad_pattern();
    deferred = true;
  }
  // A word with no wildcard is itself, its `~`s and all (zsh's haswilds);
  // under SH_GLOB a `(` is none.
  if (not deferred and not has_glob_chars(raw, extended))
    return vec<str>{raw == pat.raw ? shown : glob_unescape(raw)};

  Glob g{opts, hooks, extended};
  g.casepaths_nocase = not opts.get(OPT_CASEGLOB) and opts.get(OPT_CASEPATHS);
  g.nullglob   = opts.nullglob() or (pat.flags & GLOB_NULLGLOB);
  g.markdirs   = opts.get(OPT_MARKDIRS) or (pat.flags & GLOB_MARK);
  g.noglobdots = not opts.get(OPT_GLOBDOTS) and not (pat.flags & GLOB_DOTFILES);
  g.numsort    = opts.get(OPT_NUMERICGLOBSORT);

  // The qualifier lists at the end, from the right: with BARE_GLOB_QUAL
  // the last group, else (#q…) ones under EXTENDED_GLOB.
  bool nobareglob = not opts.get(OPT_BAREGLOBQUAL);
  while (not nobareglob or extended) {
    bool hash_q = false;
    s::size_t open = checkglobqual(raw, nobareglob, extended, hash_q);
    if (open == strv::npos) break;
    nobareglob = true;
    strv written = strv(raw).substr(open + 1 + (hash_q ? 2 : 0),
                                    raw.size() - open - 2 - (hash_q ? 2 : 0));
    str body;
    g.quoted.clear();
    for (s::size_t k = 0; k < written.size(); ++k) {
      bool q = written[k] == '\\' and k + 1 < written.size();
      if (q) ++k;
      body += written[k];
      g.quoted.push_back(q);
    }
    raw.resize(open);
    if (auto r = g.parse_quals(body); not r) return s::unexpected(r.error());
  }

  // `disable -p`'s characters are text.
  raw = apply_pattern_disables(raw, opts.get(OPT_KSH_GLOB), extended);
  if (deferred and unclosed(raw)) return bad_pattern();
  // Under EXTENDED_GLOB, `a~b` excludes paths matching `b`: the exclusion
  // applies to the whole path (zsh's P_EXCLUDP), so it is split off here.
  // (Not one that starts a component, `d/~b`: that is the empty pattern but
  // for `b`, which no file matches.)
  // Only at a `~` outside groups and brackets that something follows but
  // another `~`, `|` or `)` (zsh's patcompswitch).
  auto next_exclusion = [&](s::size_t i) {
    int depth = 0;
    for (; i < raw.size(); ++i) {
      char c = raw[i];
      if (c == '\\') { ++i; continue; }
      if (c == '[') {
        s::size_t e = pattern::bracket_end(raw, i);
        if (e != str::npos) i = e - 1;
        continue;
      }
      if (c == '(') ++depth;
      else if (c == ')' and depth > 0) --depth;
      else if (c == '~' and depth == 0 and i + 1 < raw.size()
               and strv("~|)").find(raw[i + 1]) == strv::npos)
        break;
    }
    return s::min(i, raw.size());
  };
  if (extended) {
    s::size_t first = next_exclusion(0);
    while (first < raw.size() and (first == 0 or raw[first - 1] == '/'))
      first = next_exclusion(first + 1);
    for (s::size_t s = first + 1, e; s <= raw.size(); s = e + 1) {
      e = next_exclusion(s);
      g.excludes.push_back(CompiledPattern::compile(strv(raw).substr(s, e - s),
                                                    not opts.get(OPT_CASEGLOB), true,
                                                    opts.multibyte()));
      if (g.excludes.back().bad()) return bad_pattern();
    }
    raw.resize(first);
  }

  // zsh's parsepat: globbing flags at the very start (patcompstart's
  // flags, NO_CASE_GLOB's (#i) among them), then the path.
  PatternFlags flags;
  flags.nocase = (not opts.get(OPT_CASEGLOB) and not opts.get(OPT_CASEPATHS))
              or (pat.flags & GLOB_NOCASE);
  strv rest = raw;
  bool ksh_at = opts.get(OPT_KSH_GLOB) and rest.starts_with("@(#");
  if (extended and (rest.starts_with("(#") or ksh_at)) {
    s::size_t close = rest.find(')');
    if (close == strv::npos) return bad_pattern();
    strv lead = rest.substr(ksh_at ? 1 : 0, close + 1 - (ksh_at ? 1 : 0));
    // (#s), (#e) and (#cN,M) are no flags here.
    if (lead != "(#s)" and lead != "(#e)" and not lead.starts_with("(#c")) {
      auto [f, after] = CompiledPattern::compile_segment(lead, flags, true, opts.multibyte());
      if (f.bad()) return bad_pattern();
      flags = after;
      rest.remove_prefix(close + 1);
    }
  }
  if (rest.starts_with('/')) {
    g.pathbuf = "/";
    rest.remove_prefix(1);
  }
  vec<Seg> segs;
  if (not g.parse_complist(rest, flags, segs)) return bad_pattern();

  if (g.sorts.empty()) {
    g.sorts.push_back({g.shortcircuit ? GS_NONE : GS_NAME, {}});
    g.gf_sorts = g.sorts[0].tp;
  }

  g.scanner(segs, 0);
  if (g.error) return s::unexpected(*g.error);

  auto& m = g.matches;
  bool matched = not m.empty();
  if (matched) {
    if (hooks and hooks->bad_csh_glob) *hooks->bad_csh_glob |= 2;
  } else if (not g.nullglob) {
    if (opts.get(OPT_CSHNULLGLOB)) {
      if (hooks and hooks->bad_csh_glob) *hooks->bad_csh_glob |= 1;
    } else if (opts.nomatch()) {
      return s::unexpected(ShellError{ErrorKind::Lasting,
          "no matches found: " + shown});
    } else {
      m.push_back(shown);
      if (g.gf_sorts & GS_NORMAL) g.keys.emplace_back();
      if (g.gf_sorts & GS_LINKED) g.linked.emplace_back();
    }
  }

  auto ct = static_cast<s::int64_t>(m.size());
  vec<s::size_t> order(m.size());
  for (s::size_t k = 0; k < order.size(); ++k) order[k] = k;
  bool unsorted = g.sorts[0].tp & GS_NONE;
  if (not unsorted) {
    SortData d{g};
    // The strings to sort by, from running oe/o+ code with $REPLY set.
    for (const auto& sp : g.sorts) {
      if (not (sp.tp & GS_EXEC)) continue;
      auto& keys = d.exec.emplace_back();
      keys.reserve(m.size());
      for (const auto& x : m) {
        opt<str> key = hooks and hooks->sort_key ? hooks->sort_key(sp.exec, x) : s::nullopt;
        keys.push_back(key ? s::move(*key) : x);
      }
    }
    for (const auto& keys : d.exec) {
      auto& cache = d.exec_keys.emplace_back();
      for (const auto& k : keys) cache.add(k);
    }
    if (g.gf_sorts & GS_NAME)
      for (const auto& x : m) d.names.add(x);
    const SortData* outer = s::exchange(Sorting, &d);
    // (An empty vector's data() may be null, which qsort must not be given.)
    if (not order.empty()) ::qsort(order.data(), order.size(), sizeof(s::size_t), gmatchcmp);
    Sorting = outer;
  }

  s::int64_t first = g.first, end = g.end;
  if (first < 0) {
    first += ct;
    if (first < 0) first = 0;
  }
  if (end < 0) end += ct + 1;
  else if (end > ct) end = ct;
  vec<str> out;
  auto put = [&](str name) {
    out.insert(out.end(), g.pre_words.begin(), g.pre_words.end());
    out.push_back(s::move(name));
    out.insert(out.end(), g.post_words.begin(), g.post_words.end());
  };
  if ((end -= first) > 0) {
    // zsh inserts each match after the same node, so its loops run the
    // other way.
    if (unsorted) {
      for (s::int64_t k = ct - first - end; k < ct - first; ++k)
        put(s::move(m[order[static_cast<s::size_t>(k)]]));
    } else {
      for (s::int64_t k = ct - first - 1; k >= ct - first - end; --k)
        put(s::move(m[order[static_cast<s::size_t>(k)]]));
    }
  } else if (not matched and not opts.nomatch() and ct == 1
             and not (hooks and hooks->bad_csh_glob and *hooks->bad_csh_glob)) {
    put(s::move(m[0]));
  }
  return out;
}

Result<vec<str>> expand_args(
    vec<str>           args,
    const OptionState& opts)
{
  vec<str> result;
  for (auto& arg : args) {
    auto expanded = glob_expand(GlobPattern::compile(arg), opts);
    if (not expanded) return s::unexpected(expanded.error());
    for (auto& m : *expanded) result.push_back(s::move(m));
  }
  return result;
}

}  // namespace jfsh

