// Output builtins: echo, print and printf.

// The escape handling (unescape) is derived from zsh 5.9's getkeystring
// (Src/utils.c) and %q (backslash_quote) from its quotestring and
// addunprintable.  zsh's copyright and licence:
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

#include <cctype>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/locale.h>
#include <jfsh/core/utf8.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/history/history.h>

namespace jfsh {

namespace {

int hex_value(char c) {
  if (c >= '0' and c <= '9') return c - '0';
  if (c >= 'a' and c <= 'f') return c - 'a' + 10;
  if (c >= 'A' and c <= 'F') return c - 'A' + 10;
  return -1;
}

// How a builtin reads backslash escapes: zsh's getkeystring flags.
enum EscFlags : unsigned {
  ESC_OCTAL = 1,   // GETKEY_OCTAL_ESC: \NNN (and \0NN) without a leading 0
  ESC_C     = 2,   // GETKEY_BACKSLASH_C: \c ends the output
  ESC_EMACS = 4,   // GETKEY_EMACS: \E, \M-, \C-; other escapes drop the `\`
  // GETKEY_PRINTF_PERCENT: a `%` from an octal or hex escape is doubled
  // (a printf format's literal one).
  ESC_PERCENT = 8,
};
constexpr unsigned ESC_ECHO       = ESC_C;
constexpr unsigned ESC_PRINT      = ESC_OCTAL | ESC_C | ESC_EMACS;
constexpr unsigned ESC_PRINTF_FMT = ESC_OCTAL | ESC_C;
constexpr unsigned ESC_PRINTF_ARG = ESC_C;

// Interprets backslash escapes as zsh's getkeystring does for `how`.
// `\c` sets `stop`: nothing more is output.  A \u or \U the locale has
// no character for sets `*bad` and ends the text there (CHARSET_FAILED).
str unescape(strv s, unsigned how, bool& stop, bool* bad = nullptr) {
  str  out;
  bool emacs = how & ESC_EMACS;
  int  meta = 0;
  bool control = false;
  for (s::size_t i = 0; i < s.size(); ++i) {
    s::size_t before = out.size();
    if (s[i] != '\\' or i + 1 >= s.size()) {
      out += s[i];
    } else {
      char e = s[++i];
      switch (e) {
        case 'a': out += '\a'; break;
        case 'n': out += '\n'; break;
        case 'b': out += '\b'; break;
        case 't': out += '\t'; break;
        case 'v': out += '\v'; break;
        case 'f': out += '\f'; break;
        case 'r': out += '\r'; break;
        case 'e': out += '\033'; break;
        case 'E':
          if (emacs) out += '\033';
          else { out += '\\'; --i; continue; }
          break;
        case 'M': case 'C':
          if (not emacs) { out += '\\'; --i; continue; }
          if (i + 1 < s.size() and s[i + 1] == '-') ++i;
          if (e == 'M') meta = 1 + control;   // the order of \C- and \M- counts
          else          control = true;
          continue;
        case 'c':
          if (how & ESC_C) {
            stop = true;
            return out;
          }
          out += '\\';
          out += e;
          break;
        case 'u': case 'U': {
          s::uint32_t v = 0;
          for (int n = e == 'u' ? 4 : 8; n > 0 and i + 1 < s.size() and hex_value(s[i + 1]) >= 0;
               --n)
            v = v * 16 + static_cast<s::uint32_t>(hex_value(s[++i]));
          if (not locale_append(out, v)) {
            if (bad) *bad = true;
            return out;
          }
          break;
        }
        default:
          if ((e >= '0' and e <= '7') or e == 'x') {
            // Without ESC_OCTAL only \0NNN is octal; \NNN stays as it is.
            s::size_t at = i;
            if (not (how & ESC_OCTAL)) {
              if (e == '0') ++at;
              else if (e != 'x') { out += '\\'; --i; continue; }
            }
            // zstrtol on at most three characters (`xHH` or `NNN`).
            bool hex = at < s.size() and s[at] == 'x';
            s::size_t k = at + (hex ? 1 : 0), lim = s::min(s.size(), at + 3);
            int v = 0;
            for (; k < lim; ++k) {
              int d = hex ? hex_value(s[k]) : (s[k] >= '0' and s[k] <= '7') ? s[k] - '0' : -1;
              if (d < 0) break;
              v = v * (hex ? 16 : 8) + d;
            }
            out += static_cast<char>(v & 0xff);
            if ((how & ESC_PERCENT) and out.back() == '%') out += '%';
            i = k - 1;
          } else {
            if (not emacs and e != '\\') out += '\\';
            out += e;
          }
      }
    }
    if (out.size() == before) continue;
    char& c = out.back();
    if (meta == 2) {
      c = static_cast<char>(c | 0x80);
      meta = 0;
    }
    if (control) {
      c = c == '?' ? '\x7f' : static_cast<char>(c & 0x9f);
      control = false;
    }
    if (meta) {
      c = static_cast<char>(c | 0x80);
      meta = 0;
    }
  }
  return out;
}

// zsh's zerr for a \u or \U the locale has no character for: the
// command goes on, and the line ends after it, the status kept.
void charset_failed(ExecContext& ctx) {
  zwarn("character not in range");
  ctx.raise_lookup_error();
}

bool write_all(int fd, strv data) {
  s::fflush(stdout);
  while (not data.empty()) {
    ssize_t n = ::write(fd, data.data(), data.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    data.remove_prefix(static_cast<s::size_t>(n));
  }
  return true;
}

// Written straight to the fd, after what stdio holds, so that a failure
// is reported with this write's own errno (not an error a failed flush
// left on stdout), and nothing stays buffered to come out later.  What
// stdout didn't take is also the executor's to tell of after the builtin
// (ExecContext::stdout_error); a closed stdout (`>&-`) isn't the builtin's
// error at all (bin_print's CLOSE_CLEANLY).
int emit(strv cmd, int fd, strv data, ExecContext& ctx) {
  s::clearerr(stdout);
  if (write_all(fd, data)) {
    if (fd == STDOUT_FILENO) ctx.stdout_error = {};
    return 0;
  }
  if (fd == STDOUT_FILENO) {
    int err = errno;
    ctx.note_stdout_error(err);
    errno = err;
    if (err == EBADF) return 0;
  }
  // strerror() lowercased, as zsh's %e prints it.
  str text = s::strerror(errno);
  if (text.size() > 1 and not s::isupper(static_cast<unsigned char>(text[1])))
    text[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(text[0])));
  return builtin_error(cmd, "write error: " + text);
}

// ---- printf -----------------------------------------------------------------

// zsh's addunprintable: the bytes of a character that can't be shown,
// as $'…' escapes.
void add_unprintable(str& out, strv bytes, strv rest) {
  for (s::size_t k = 0; k < bytes.size(); ++k) {
    auto c = static_cast<unsigned char>(bytes[k]);
    char next = k + 1 < bytes.size() ? bytes[k + 1] : rest.empty() ? '\0' : rest[0];
    switch (c) {
      case '\0':
        out += "\\0";
        if (next >= '0' and next <= '7') out += "00";
        break;
      case '\a': out += "\\a"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\v': out += "\\v"; break;
      default: {
        char buf[8];
        s::snprintf(buf, sizeof buf, "\\%03o", c);
        out += buf;
      }
    }
  }
}

// `%q`: zsh's quotestring with QT_BACKSLASH_SHOWNULL.  A backslash before
// each special character (`=` and `~` only first, or after `=`/`:` under
// MAGIC_EQUAL_SUBST, `~` under EXTENDED_GLOB), a newline as $'\n', and an
// unprintable character as $'\NNN'.
str backslash_quote(strv s, const OptionState& opts) {
  if (s.empty()) return "''";
  str out;
  for (s::size_t i = 0; i < s.size();) {
    char c = s[i];
    bool special = strv("#$^*()=|{}[]`<>?~;&\n\t \\'\"").find(c) != strv::npos
               and ((c != '=' and c != '~') or i == 0
                    or (opts.get(OPT_MAGICEQUALSUBST) and (s[i - 1] == '=' or s[i - 1] == ':'))
                    or (c == '~' and opts.get(OPT_EXTENDEDGLOB)));
    if (special and c == '\n') {
      out += "$'\\n'";
      ++i;
      continue;
    }
    s::size_t len;
    char32_t cc = utf8_decode(s, i, len);
    bool printable = not (len == 1 and cc >= 0x80) and printable_char(cc);
    if (printable) {
      if (special) out += '\\';
      out += s.substr(i, len);
    } else {
      out += "$'";
      add_unprintable(out, s.substr(i, len), s.substr(i + len));
      out += '\'';
    }
    i += len;
  }
  return out;
}

// zsh's zstrtoul_underscore: an unsigned constant, `0x`, `0b` (and under
// OCTAL_ZEROES `0`) giving the base, with `_` anywhere among the digits.
opt<unsigned long long> unsigned_constant(strv s, bool octal_zeroes) {
  s::size_t i = 0;
  if (i < s.size() and s[i] == '+') ++i;
  unsigned base = 10;
  if (i < s.size() and s[i] == '0') {
    ++i;
    char b = i < s.size() ? s[i] : '\0';
    if (b == 'x' or b == 'X')      base = 16, ++i;
    else if (b == 'b' or b == 'B') base = 2, ++i;
    else if (octal_zeroes)         base = 8;
  }
  unsigned long long calc = 0;
  for (; i < s.size(); ++i) {
    char c = s[i];
    if (c == '_') continue;
    int d = hex_value(c);
    if (d < 0 or static_cast<unsigned>(d) >= base) break;
    unsigned long long next = calc * base + static_cast<unsigned>(d);
    if (next < calc) return s::nullopt;
    calc = next;
  }
  if (i < s.size()) return s::nullopt;
  return calc;
}

// zsh's LC_NUMERIC in force for this thread while it lives (read each
// time: a math function an argument calls may assign it).
struct NumericLocale {
  NumericLocale() {
    if (locale_t loc = numeric_locale()) mOld = ::uselocale(loc);
  }
  ~NumericLocale() {
    if (mOld) ::uselocale(mOld);
  }
  NumericLocale(const NumericLocale&) = delete;
  NumericLocale& operator=(const NumericLocale&) = delete;

private:
  locale_t mOld = nullptr;
};

// A number read from a printf format, and where reading stopped.
struct FormatNumber {
  unsigned long value;
  s::size_t     next;
};

// The printf engine, ported from bin_print's printf-style output: the
// format (its escapes read already) runs over the arguments, and again
// while any are left.  `%N$` takes argument N of those its pass started
// at, `*` and `*N$` a width or precision; a pass after a `%N$` starts
// past the highest argument used.
struct Printf {
  strv            cmd;
  const vec<str>& args;
  ExecContext&    ctx;
  str&            out;
  s::size_t       out_base;   // where this printf's output starts in out
  int             rc = 0;
  bool            bad = false;   // a \u or \U not in the locale's set

  s::size_t count() const noexcept { return out.size() - out_base; }

  // zsh's mathevali or matheval: an error is the shell's (zerr), the
  // value 0 and the status 1.
  MathNum math(const str& a) {
    auto v = math_eval(a, ctx.params, math_options(ctx), &ctx.modules.math_funcs());
    if (not v) {
      zwarn(v.error());
      rc = 1;
      return MathNum::of(s::int64_t{0});
    }
    return *v;
  }

  // C's printf with `spec` (a `*` width, and a `.*` precision when `prec`
  // is one); a conversion it refuses prints nothing.
  // (In zsh's LC_NUMERIC: the radix and `'`'s grouping are the locale's.)
  template <typename T>
  void put(const str& spec, int width, int prec, T v) {
    NumericLocale in;
    auto print = [&](char* buf, s::size_t size) {
      return prec >= 0 ? s::snprintf(buf, size, spec.c_str(), width, prec, v)
                       : s::snprintf(buf, size, spec.c_str(), width, v);
    };
    // (Most fit a small buffer: one call.)
    char small[64];
    int n = print(small, sizeof small);
    if (n <= 0) return;
    if (static_cast<s::size_t>(n) < sizeof small) {
      out.append(small, static_cast<s::size_t>(n));
      return;
    }
    s::size_t at = out.size();
    out.resize(at + static_cast<s::size_t>(n) + 1);
    print(out.data() + at, static_cast<s::size_t>(n) + 1);
    out.resize(at + static_cast<s::size_t>(n));
  }

  // %n's setiparam: a new name becomes an integer, an existing one is
  // assigned the number.
  void set_count(const str& name, s::int64_t v) {
    bool exists = ctx.params.lookup(name).has_value();
    if (not ctx.executor->assign_var(name, s::to_string(v), true) or exists) return;
    if (auto p = ctx.params.lookup(name)) p->get().set(v);
  }

  // Runs `fmt` (`trunc`: it ended at a \c, so it runs once, as without
  // `reuse`).  `splits` gets where each pass after the first starts in the
  // output (print -v into an array).
  // False when an error stopped it.
  bool run(const str& fmt, bool trunc, bool reuse, vec<s::size_t>* splits) {
    s::size_t flen = fmt.size();
    // (zsh reads the format as a C string: a NUL after a `%` ends it.)
    auto ch = [&](s::size_t k) { return k < fmt.size() ? fmt[k] : '\0'; };
    auto digit = [&](s::size_t k) { return s::isdigit(static_cast<unsigned char>(ch(k))) != 0; };
    // The number at k as zsh's strtoul(…, 0) reads it (`010` is octal).
    auto number_at = [&](s::size_t k) {
      char* end = nullptr;
      unsigned long n = s::strtoul(fmt.c_str() + k, &end, 0);
      return FormatNumber{n, static_cast<s::size_t>(end - fmt.c_str())};
    };
    s::size_t first = 0, argp = 0, maxarg = 0, argc = args.size();
    // `N$` at k: N, `next` past the `$`; nullopt without one.
    auto arg_number = [&](s::size_t k) -> opt<FormatNumber> {
      FormatNumber n = number_at(k);
      if (ch(n.next) != '$') return s::nullopt;
      return FormatNumber{n.value, n.next + 1};
    };
    auto in_range = [&](unsigned long n) {
      if (n == 0 or n > argc) {
        builtin_error(cmd, s::to_string(n) + ": argument specifier out of range");
        rc = 1;
        return false;
      }
      maxarg = s::max<s::size_t>(maxarg, n);
      return true;
    };
    do {
      s::size_t rcount = count();
      if (argp > 0 and splits) splits->push_back(count());
      if (maxarg) {
        first += maxarg;
        argc -= maxarg;
        maxarg = 0;
      }
      for (s::size_t c = 0; c < flen; ++c) {
        if (fmt[c] != '%') {
          out += fmt[c];
          continue;
        }
        s::size_t start = c++;
        if (ch(c) == '%') {
          out += '%';
          continue;
        }
        int type = 0, prec = -1, width = 0;
        const str* curarg = nullptr;
        if (ch(c) >= '1' and ch(c) <= '9') {
          if (auto n = arg_number(c)) {
            if (not in_range(n->value)) return false;
            curarg = &args[first + n->value - 1];
            c = n->next;
          }
        }
        // One of each flag (zsh's spec has room for no more).
        str spec = "%";
        for (char f = ch(c); f and strv("'0+- #").find(f) != strv::npos; f = ch(++c))
          if (spec.find(f) == str::npos) spec += f;
        // After a `*`, `N$` or nothing: a width or precision from argument
        // N or the next one (`none` without one), after which arguments
        // are taken from there; nullopt for N out of range.
        auto star = [&](int none) -> opt<int> {
          if (digit(c))
            if (auto n = arg_number(c)) {
              if (not in_range(n->value)) return s::nullopt;
              argp = first + n->value - 1;
              c = n->next;
            }
          if (argp >= args.size()) return none;
          return static_cast<int>(math(args[argp++]).as_int());
        };
        if (digit(c)) {
          FormatNumber n = number_at(c);
          width = static_cast<int>(n.value);
          c = n.next;
        } else if (ch(c) == '*') {
          ++c;
          auto v = star(width);
          if (not v) return false;
          width = *v;
        }
        spec += '*';
        if (ch(c) == '.') {
          ++c;
          if (ch(c) == '*') {
            ++c;
            auto v = star(prec);
            if (not v) return false;
            prec = *v;
          } else if (digit(c)) {
            FormatNumber n = number_at(c);
            prec = static_cast<int>(n.value);
            c = n.next;
          } else {
            prec = 0;
          }
          if (prec >= 0) spec += ".*";
        }
        // A size modifier means nothing.
        if (ch(c) == 'l' or ch(c) == 'L' or ch(c) == 'h') ++c;
        if (not curarg and argp < args.size()) curarg = &args[argp++];
        char conv = ch(c);
        int first_byte = curarg and not curarg->empty() ? (*curarg)[0] : '\0';
        switch (conv) {
          case 'c':
            spec += 'c';
            put(spec, width, prec, first_byte);

          break; case 's': case 'b':
            if (curarg) {
              bool stop = false;
              str b = conv == 'b' ? unescape(*curarg, ESC_PRINTF_ARG, stop, &bad) : *curarg;
              put_string(b, width, prec, spec.find('-') != str::npos);
              // A \c in %b's argument ends the format after it.
              if (stop) {
                flen = c + 1;
                trunc = true;
              }
            } else if (width) {
              out.append(static_cast<s::size_t>(s::abs(width)), ' ');
            }

          break; case 'q': {
            // (No argument: nothing, not `''`.)
            str q = curarg ? backslash_quote(*curarg, ctx.opts) : str{};
            spec += 's';
            put(spec, width, prec, q.c_str());
          }

          break; case 'd': case 'i':                               type = 1;
          break; case 'e': case 'E': case 'f': case 'g': case 'G': type = 2;
          break; case 'o': case 'u': case 'x': case 'X':           type = 3;

          break; case 'n':
            if (curarg) set_count(*curarg, static_cast<s::int64_t>(count() - rcount));

          break; default: {
            // The directive up to the bad character (a NUL ends it).
            str d(fmt.substr(start, c - start + (conv ? 1 : 0)));
            d.resize(s::min(d.size(), d.find('\0')));
            builtin_error(cmd, d + ": invalid directive");
            rc = 1;
            return false;
          }
        }
        if (type) put_number(type, conv, spec, width, prec, curarg);
        if (maxarg and argp - first > maxarg) maxarg = argp - first;
      }
      if (maxarg) argp = first + maxarg;
    } while (argp < args.size() and argp != first and not trunc and reuse);
    return true;
  }

  // %s and %b: the width and precision count characters (zsh's mbrlen),
  // and from an invalid one on each byte is one.
  void put_string(strv b, int width, int prec, bool left) {
    s::size_t bytes = b.size(), chars = 0;
    bool mb = ctx.opts.multibyte();
    for (s::size_t at = 0; at < b.size(); ++chars) {
      if (static_cast<long>(chars) == prec) {
        bytes = at;
        break;
      }
      s::size_t len = 1;
      if (mb) {
        utf8_decode(b, at, len);
        if (len == 1 and static_cast<unsigned char>(b[at]) >= 0x80) {
          chars += b.size() - at;
          break;
        }
      }
      at += len;
    }
    long w = width > 0 and left ? -width : width;
    long n = static_cast<long>(chars);
    if (w > 0 and n < w) out.append(static_cast<s::size_t>(w - n), ' ');
    out.append(b.substr(0, bytes));
    if (w < 0 and n < -w) out.append(static_cast<s::size_t>(-w - n), ' ');
  }

  // %d and %i (type 1), the floating-point conversions (2) and the
  // unsigned ones (3).
  void put_number(int type, char conv, str spec, int width, int prec, const str* arg) {
    if (arg and not arg->empty() and ((*arg)[0] == '\'' or (*arg)[0] == '"')) {
      // A quote: the code of the character after it, as an int.
      long cc = 0;
      if (arg->size() > 1) {
        s::size_t len = 1;
        cc = ctx.opts.multibyte() ? static_cast<long>(utf8_decode(*arg, 1, len))
                                  : static_cast<unsigned char>((*arg)[1]);
      }
      spec += conv;
      if (type == 2) put(spec, width, prec, static_cast<double>(cc));
      else           put(spec, width, prec, static_cast<int>(cc));
      return;
    }
    if (type == 2) {
      // A floating-point constant as strtod reads it (`inf`, `NaN`), else
      // an expression; Inf and NaN in one form, without the width.
      double d = 0;
      if (arg) {
        char* end = nullptr;
        bool constant;
        {
          NumericLocale in;
          d = s::strtod(arg->c_str(), &end);
          constant = *end == '\0';
        }
        if (not constant) d = math(*arg).as_float();
      }
      if (s::isnan(d))      out += "nan";
      else if (s::isinf(d)) out += d < 0 ? "-inf" : "inf";
      else                  put(spec + conv, width, prec, d);
      return;
    }
    spec += "ll";
    spec += conv;
    if (type == 1) {
      put(spec, width, prec, static_cast<long long>(arg ? math(*arg).as_int() : 0));
      return;
    }
    unsigned long long u = 0;
    if (arg) {
      auto v = unsigned_constant(*arg, ctx.opts.get(OPT_OCTALZEROES));
      u = v ? *v : static_cast<unsigned long long>(math(*arg).as_int());
    }
    put(spec, width, prec, u);
  }
};

// Runs printf's format over `args` into `out` (see Printf): its status,
// and whether it stopped at an error, which keeps print -v, -s and -z from
// storing the output.  The format's escapes are read first (a \c ends it,
// and it runs once); an octal or hex escape making a `%` makes a literal
// one.
struct PrintfResult {
  int  rc      = 0;
  bool stopped = false;
};
PrintfResult do_printf(strv cmd, strv fmt, const vec<str>& args, ExecContext& ctx, str& out,
                       bool reuse = true, vec<s::size_t>* splits = nullptr) {
  bool trunc = false, bad = false;
  str f = unescape(fmt, ESC_PRINTF_FMT | ESC_PERCENT, trunc, &bad);
  Printf p{cmd, args, ctx, out, out.size()};
  bool done = p.run(f, trunc, reuse, splits);
  if (bad or p.bad) charset_failed(ctx);
  return {p.rc, not done};
}

// printf's output for -v: into an array `name` (one element a pass of
// the format, at `splits`), else as a scalar.  A name that isn't one ends
// the command line, the status kept, as zsh's setsparam.
void assign_output(ExecContext& ctx, const str& name, str out, const vec<s::size_t>& splits) {
  if (splits.empty()) {
    (void)ctx.executor->assign_var(name, s::move(out), true);
    return;
  }
  vec<str> elems;
  s::size_t at = 0;
  for (s::size_t end : splits) {
    elems.push_back(out.substr(at, end - at));
    at = end;
  }
  elems.push_back(out.substr(at));
  (void)ctx.executor->assign_array_var(name, s::move(elems), true);
}

// Whether -v's `name` is an array now (zsh's visarr).
bool names_array(ExecContext& ctx, const str& name) {
  auto p = ctx.params.lookup(name);
  return p and p->get().is_array();
}

// ---- print columns ------------------------------------------------------------

str columns(const vec<str>& items, s::size_t ncols, bool across, s::size_t width_limit) {
  if (items.empty()) return {};
  s::size_t w = 0;
  for (const auto& i : items) w = s::max(w, i.size());
  w += 2;
  // As many columns as fit (-c), at most one per item; -C N keeps N.
  if (ncols == 0) ncols = s::clamp<s::size_t>(width_limit / w, 1, items.size());
  s::size_t nrows = (items.size() + ncols - 1) / ncols;
  str out;
  for (s::size_t r = 0; r < nrows; ++r) {
    str line;
    for (s::size_t c = 0; c < ncols; ++c) {
      s::size_t k = across ? r * ncols + c : c * nrows + r;
      if (k >= items.size()) break;
      line += items[k];
      // Across, every column but the last is padded, as in zsh.
      bool last = c + 1 == ncols or (not across and (c + 1) * nrows + r >= items.size());
      if (not last) line += str(w - items[k].size(), ' ');
    }
    out += line + '\n';
  }
  return out;
}

// With `mb` a character takes the columns it is wide (zsh's zexpandtabs
// under MULTIBYTE); a byte that starts none takes one.
str expand_tabs(strv s, s::size_t tab, bool all, bool mb) {
  str out;
  s::size_t col = 0;
  bool leading = true;
  for (s::size_t k = 0; k < s.size();) {
    char c = s[k];
    if (c == '\t' and (all or leading)) {
      s::size_t n = tab - col % tab;
      out += str(n, ' ');
      col += n;
      ++k;
      continue;
    }
    if (c != '\t' and c != ' ') leading = false;
    s::size_t len = 1;
    if (c == '\n') {
      col = 0;
      leading = true;
    } else if (mb and static_cast<unsigned char>(c) >= 0x80) {
      char32_t wc = utf8_decode(s, k, len);
      col += len > 1 ? static_cast<s::size_t>(s::max(char_width(wc), 0)) : 1;
    } else {
      ++col;
    }
    out += s.substr(k, len);
    k += len;
  }
  return out;
}

}  // namespace

str unescape_sep(strv s, bool* bad) {
  bool stop = false;
  return unescape(s, ESC_OCTAL | ESC_EMACS, stop, bad);
}

// echo [-neE] [arg …]: escapes are interpreted unless -E or BSD_ECHO
// (then only with -e).  Only words made of those letters are options.
int builtin_echo(vec<str>& args, ExecContext& ctx) {
  bool newline = true;
  bool e = false, E = false;
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    strv a = args[i];
    // `-` alone ends the options and is dropped, as zsh's execbuiltin.
    if (a == "-") { ++i; break; }
    if (a.size() < 2 or a[0] != '-' or a.find_first_not_of("neE", 1) != strv::npos) break;
    for (char c : a.substr(1)) {
      if (c == 'n') newline = false;
      else if (c == 'e') e = true;
      else E = true;
    }
  }
  // As bin_print: -e wins over -E and BSD_ECHO.
  bool escapes = e or not (E or ctx.opts.get(OPT_BSDECHO));
  str out;
  bool stop = false, bad = false;
  for (s::size_t k = i; k < args.size() and not stop; ++k) {
    if (k > i) out += ' ';
    out += escapes ? unescape(args[k], ESC_ECHO, stop, &bad) : args[k];
  }
  if (bad) charset_failed(ctx);
  if (newline and not stop) out += '\n';
  return emit(args[0], STDOUT_FILENO, out, ctx);
}

// print [-abcDilmnNoOPrRsSz] [-C cols] [-f fmt] [-u fd] [-v var] [-xX tab]
//       [arg …]
int builtin_print(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  OptParse o;
  // -R: BSD echo style, where only -n and -e may follow.
  if (args.size() > 1 and args[1].starts_with("-R")) {
    o.flags.push_back({'R', true, {}});
    o.flags.push_back({'r', true, {}});
    s::size_t i = 1;
    for (char c : strv(args[1]).substr(2)) {
      if (c == 'n' or c == 'e') o.flags.push_back({c, true, {}});
    }
    ++i;
    while (i < args.size() and args[i].size() > 1 and args[i][0] == '-'
           and args[i].find_first_not_of("ne", 1) == str::npos) {
      for (char c : strv(args[i]).substr(1)) o.flags.push_back({c, true, {}});
      ++i;
    }
    o.next = i;
  } else if (not parse_options(args, "abcDilmnNoOpPrsSz-", "CfuvxX", o)) {
    return 1;
  }
  vec<str> words(args.begin() + static_cast<s::ptrdiff_t>(o.next), args.end());
  // Where the output goes: one place only (zsh's bin_print).
  bool to_text = o.has('z') or o.has('s') or o.has('S');
  if (static_cast<int>(o.has('z')) + o.has('s') + o.has('S') + (o.arg('v') != nullptr) > 1)
    return builtin_error(cmd, "only one of -s, -S, -v, or -z allowed");
  if (to_text and (o.has('c') or o.arg('C')))
    return builtin_error(cmd, "-c or -C not allowed with -s, -S, or -z");
  if ((to_text or o.arg('v')) and (o.has('p') or o.arg('u')))
    return builtin_error(cmd, "-p or -u not allowed with -s, -S, -v, or -z");
  // -p (and `-u p`) write to the coprocess.
  int fd = STDOUT_FILENO;
  if (o.has('p') or (o.arg('u') and *o.arg('u') == "p")) {
    if (ctx.coproc_out < 0) return builtin_error(cmd, "-p: no coprocess");
    fd = ctx.coproc_out;
  } else if (auto* u = o.arg('u')) {
    char* end = nullptr;
    long n = s::strtol(u->c_str(), &end, 10);
    if (u->empty() or *end != '\0' or n < 0) return builtin_error(cmd, "number expected after -u: " + *u);
    fd = static_cast<int>(n);
    // (An end of the shell's signal pipe is no fd of the user's.)
    if (::fcntl(fd, F_GETFD) < 0 or ctx.signals.is_self_pipe(fd))
      return builtin_error(cmd, "bad file number: " + *u);
  }
  s::size_t cols = 0;
  if (auto* c = o.arg('C')) {
    char* end = nullptr;
    long n = s::strtol(c->c_str(), &end, 10);
    if (c->empty() or *end != '\0') return builtin_error(cmd, "number expected after -C: " + *c);
    if (n <= 0) return builtin_error(cmd, "invalid number of columns: " + *c);
    cols = static_cast<s::size_t>(n);
  }
  // A -v name that isn't one ends the command line, print's status 0, as
  // zsh's setsparam.
  auto assign = [&](const str& name, str value) {
    (void)ctx.executor->assign_var(name, s::move(value), true);
    return 0;
  };
  // -m: the first argument a pattern the others must match.
  if (o.has('m')) {
    if (words.empty()) return builtin_error(cmd, "no pattern specified");
    auto pat = CompiledPattern::compile(words[0]);
    if (pat.bad()) return builtin_error(cmd, "bad pattern: " + words[0]);
    vec<str> kept;
    for (s::size_t k = 1; k < words.size(); ++k)
      if (pat.matches(words[k])) kept.push_back(words[k]);
    words = s::move(kept);
  }
  const str* fmt = o.arg('f');
  // With a format and no arguments left, nothing (bin_print).
  if (fmt and o.has('m') and words.empty()) return 0;
  // -e wins over -r and -R, as in bin_print; a format's arguments keep
  // their escapes.
  bool raw = fmt or (o.has('r') and not o.has('e'));
  bool stop = false, bad = false;
  for (s::size_t k = 0; k < words.size(); ++k) {
    str& w = words[k];
    if (not raw) w = unescape(w, ESC_PRINT, stop, &bad);
    if (o.has('P')) w = ctx.executor->expand_prompt(w);
    if (o.has('D')) w = tilde_abbrev(ctx.params, w);
    // `\c` ends the output, the words after it too.
    if (stop) {
      words.resize(k + 1);
      break;
    }
  }
  if (bad) charset_failed(ctx);
  if (fmt and words.empty() and (o.has('o') or o.has('O'))) return 0;
  if (o.has('o') or o.has('O')) {
    bool fold = o.has('i');
    auto less = [fold](const str& a, const str& b) {
      if (not fold) return a < b;
      return s::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
          [](char x, char y) { return s::tolower(static_cast<unsigned char>(x))
                                    < s::tolower(static_cast<unsigned char>(y)); });
    };
    s::stable_sort(words.begin(), words.end(), less);
    if (o.has('O')) s::reverse(words.begin(), words.end());
  }
  if (fmt) {
    // -r: the format once.
    str out;
    vec<s::size_t> splits;
    const str* var = o.arg('v');
    bool to_array = var and names_array(ctx, *var);
    auto r = do_printf(cmd, *fmt, words, ctx, out, not o.has('r'), to_array ? &splits : nullptr);
    // (-S takes no format: the output goes out, as in zsh.)
    if (o.has('z') or o.has('s') or var) {
      if (r.stopped) return r.rc;
      if (var) assign_output(ctx, *var, s::move(out), splits);
      else if (o.has('z')) { if (ctx.zle) ctx.zle->buffer_stack.push_back(s::move(out)); }
      else if (ctx.history) ctx.history->add(out);
      return r.rc;
    }
    int wrc = emit(cmd, fd, out, ctx);
    return r.rc ? r.rc : wrc;
  }
  // -s/-S: onto the history list instead of output.
  if (o.has('s') or o.has('S')) {
    str line;
    for (s::size_t k = 0; k < words.size(); ++k) line += (k ? " " : "") + words[k];
    if (ctx.history) ctx.history->add(line);
    return 0;
  }
  // -z: onto the editor's buffer stack, for the next line edited (or
  // read -z), the words joined by blanks.
  if (o.has('z')) {
    str line;
    for (s::size_t k = 0; k < words.size(); ++k) line += (k ? " " : "") + words[k];
    if (ctx.zle) ctx.zle->buffer_stack.push_back(s::move(line));
    return 0;
  }
  str out;
  if (o.has('c') or o.arg('C')) {
    // The terminal's width; without one (no $COLUMNS), one column.
    s::size_t width = 0;
    if (auto p = ctx.params.lookup("COLUMNS"); p and p->get().is_set())
      width = static_cast<s::size_t>(s::max(0L, s::strtol(p->get().scalar().c_str(), nullptr, 10)));
    out = columns(words, cols, o.has('a'), width);
  } else {
    char sep = o.has('N') ? '\0' : o.has('l') ? '\n' : ' ';
    for (s::size_t k = 0; k < words.size(); ++k) {
      if (k) out += sep;
      out += words[k];
    }
    // As bin_print: no terminator after \c, -n, or -v without -l.
    if (not (o.has('n') or stop or (o.arg('v') and not o.has('l'))))
      out += o.has('N') ? '\0' : '\n';
  }
  for (char x : {'x', 'X'})
    if (auto* t = o.arg(x)) {
      char* end = nullptr;
      long n = s::strtol(t->c_str(), &end, 10);
      if (t->empty() or *end != '\0' or n <= 0)
        return builtin_error(cmd, "positive integer expected after -x: " + *t);
      out = expand_tabs(out, static_cast<s::size_t>(n), x == 'X', ctx.opts.multibyte());
    }
  if (auto* v = o.arg('v')) return assign(*v, s::move(out));
  return emit(cmd, fd, out, ctx);
}

// printf [-v var] format [arg …]
int builtin_printf(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  s::size_t i = 1;
  opt<str> var;
  if (i < args.size() and args[i] == "-v") {
    if (i + 1 >= args.size()) return builtin_error(cmd, "argument expected: -v");
    var = args[i + 1];
    i += 2;
  }
  if (i < args.size() and args[i] == "--") ++i;
  if (i >= args.size()) return builtin_error(cmd, "not enough arguments");
  str out;
  vec<s::size_t> splits;
  bool to_array = var and names_array(ctx, *var);
  vec<str> rest(args.begin() + static_cast<s::ptrdiff_t>(i + 1), args.end());
  auto r = do_printf(cmd, args[i], rest, ctx, out, true, to_array ? &splits : nullptr);
  if (var) {
    if (not r.stopped) assign_output(ctx, *var, s::move(out), splits);
    return r.rc;
  }
  int wrc = emit(cmd, STDOUT_FILENO, out, ctx);
  return r.rc ? r.rc : wrc;
}

int builtin_pushln(vec<str>& args, ExecContext& ctx) {
  vec<str> as_print{args[0], "-nz", "--"};
  // (A first `--` goes, as execbuiltin drops it for a builtin without
  // options.)
  auto from = args.begin() + (args.size() > 1 and args[1] == "--" ? 2 : 1);
  as_print.insert(as_print.end(), from, args.end());
  return builtin_print(as_print, ctx);
}

}  // namespace jfsh
