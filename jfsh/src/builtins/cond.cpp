// The `test` / `[` builtin in this file is derived from zsh 5.9's bin_test
// and testlex (Src/builtin.c), par_cond_2 and its helpers (Src/parse.c) and
// evalcond (Src/cond.c).  zsh's copyright and licence:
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

#include <jfsh/builtins/cond.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <regex.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/stack.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/subst.h>

// The conditions of `[[ … ]]` and `test`.  The `[[ ]]` grammar is parsed by
// Parser::par_cond and evaluated by Executor::exec_cond, which call the
// primitives here; `test` / `[` is builtin_test at the end of this file.

namespace jfsh {

bool cond_is_unary(strv op) noexcept {
  return op.size() == 2 and op[0] == '-'
     and strv{"abcdefghknoprstuvwxzLOGSN"}.find(op[1]) != strv::npos;
}

bool cond_is_numeric(strv op) noexcept {
  return op == "-eq" or op == "-ne" or op == "-lt" or op == "-le" or op == "-gt" or op == "-ge";
}

int cond_numeric(strv op, const MathNum& l, const MathNum& r) noexcept {
  // Operator by operator, so NaN is unequal to everything.
  auto test = [&](auto x, auto y) {
    return op == "-eq" ? x == y : op == "-ne" ? x != y
         : op == "-lt" ? x <  y : op == "-le" ? x <= y
         : op == "-gt" ? x >  y : x >= y;
  };
  bool t = l.is_float or r.is_float ? test(l.as_float(), r.as_float()) : test(l.i, r.i);
  return t ? 0 : 1;
}

static int status(bool b) noexcept { return b ? 0 : 1; }

// `/dev/fd/N` naming an end of the shell's signal pipe: no file to the
// user, as to zsh, which has no such pipe.
static bool hidden_fd_path(strv path) noexcept {
  constexpr strv dir = "/dev/fd/";
  if (not path.starts_with(dir) or path.size() == dir.size() or path.size() > dir.size() + 9)
    return false;
  int fd = 0;
  for (char c : path.substr(dir.size())) {
    if (c < '0' or c > '9') return false;
    fd = fd * 10 + (c - '0');
  }
  return Signals.is_self_pipe(fd);
}

// The first top-level comma of a subscript, or npos.
static s::size_t subscript_comma(strv sub) {
  int depth = 0;
  for (s::size_t k = 0; k < sub.size(); ++k) {
    if (sub[k] == '(' or sub[k] == '[') ++depth;
    else if ((sub[k] == ')' or sub[k] == ']') and depth > 0) --depth;
    else if (sub[k] == ',' and depth == 0) return k;
  }
  return strv::npos;
}

// zsh's mathevalarg's options.
static MathOptions arg_options(ExecContext& ctx) {
  MathOptions mo = math_options(ctx);
  mo.arg = true;
  return mo;
}

// A bound of a subscript, expanded, then arithmetic; none when it is no
// expression: told (zsh's mathevalarg).
static opt<s::int64_t> subscript_bound(Expander& ex, ExecContext& ctx, strv text) {
  // (Expanded as a subscript is: quotes stay for the arithmetic.)
  auto r = ex.subscript(text);
  str msg;
  if (not r) {
    msg = r.error().message;
  } else if (s::all_of(r->begin(), r->end(), [](char c) { return c == ' ' or c == '\t'; })) {
    msg = r->empty() ? "bad math expression: empty string"
                     : "bad math expression: operand expected at end of string";
  } else if (auto v = math_eval(*r, ctx.params, arg_options(ctx), &ctx.modules.math_funcs())) {
    return v->as_int();
  } else {
    msg = v.error().message;
  }
  zwarn(msg);
  return s::nullopt;
}

// Whether the subscript `sub` of a scalar covers its whole value, as
// zsh's getindex leaves it (start 0, end -1): `@`, `*`, or a range from 1
// (without KSH_ARRAYS) or 0 to -1.  None when a bound is no expression:
// told (zsh's mathevalarg), and the line ends.
static opt<bool> whole_value(Executor& exec, ExecContext& ctx, strv sub) {
  if (sub == "@" or sub == "*") return true;
  s::size_t comma = subscript_comma(sub);
  if (sub.empty() or sub[0] == '(') return false;
  Expander ex{exec, ctx};
  // One index is a slice, but still evaluated (a bad one is an error).
  auto b = subscript_bound(ex, ctx, sub.substr(0, comma));
  if (not b) return s::nullopt;
  if (comma == strv::npos) return false;
  auto e = subscript_bound(ex, ctx, sub.substr(comma + 1));
  if (not e) return s::nullopt;
  bool first = *b == 0 or (*b == 1 and not ctx.opts.get(OPT_KSH_ARRAYS));
  return first and *e == -1;
}

// The search flag (r R i I) of a subscript's flags `(…)`, and the
// subscript with r and R made i and I, which give an index; 0 for none.
// Arguments (`n:2:`, `b:2:`, `s:x:`) are skipped.
static char search_flag(strv sub, str* as_index) {
  if (sub.empty() or sub[0] != '(') return 0;
  char kind = 0;
  str out(sub);
  for (s::size_t k = 1; k < sub.size() and sub[k] != ')'; ++k) {
    char c = sub[k];
    if ((c == 'n' or c == 'b' or c == 's') and k + 1 < sub.size()) {
      auto close = sub.find(sub[k + 1], k + 2);
      if (close == strv::npos) return 0;
      k = close;
    } else if (c == 'r' or c == 'R' or c == 'i' or c == 'I') {
      if (not kind) kind = c;
      out[k] = c == 'r' ? 'i' : c == 'R' ? 'I' : c;
    }
  }
  if (as_index) *as_index = s::move(out);
  return kind;
}

// The subscript `sub` of an association with its search flag made the
// one that finds every match (r R i I k K: R, I, K), for zsh's issetvar,
// whose test on such a value is that its end (getvaluearr's count of
// matches + 1) is past 1; none when the subscript has no search.
static opt<str> hash_search_all(strv sub) {
  if (sub.empty() or sub[0] != '(') return s::nullopt;
  bool found = false;
  str out(sub);
  for (s::size_t k = 1; k < sub.size() and sub[k] != ')'; ++k) {
    char c = sub[k];
    if ((c == 'n' or c == 'b' or c == 's') and k + 1 < sub.size()) {
      auto close = sub.find(sub[k + 1], k + 2);
      if (close == strv::npos) return s::nullopt;
      k = close;
    } else if (strv("rRiIkK").find(c) != strv::npos) {
      found = true;
      out[k] = static_cast<char>(c & ~0x20);
    }
  }
  if (not found) return s::nullopt;
  return out;
}

// `-v name[sub]` on an array, as zsh's issetvar reads the value getindex
// leaves: true when the slice's end (a count from either end) is within
// the array.  `[@]` is false (an extracted value whose end is -1), `[*]`
// true; a search with (i) or (I) ends one past the index it gives (so
// `a[(i)x]` is false at the last element too), one with (r) or (R) ends at
// it.  0 or 1, 2 for a bad subscript (told), -1 for one left to ${+…}.
static int array_slice_set(Executor& exec, ExecContext& ctx, strv name, strv sub,
                           s::size_t size) {
  if (sub == "@") return 1;
  if (sub == "*") return 0;
  bool ksh = ctx.opts.get(OPT_KSH_ARRAYS);
  auto n = static_cast<s::int64_t>(size);
  Expander ex{exec, ctx};
  s::int64_t start = 0, end = 0;
  s::size_t comma = subscript_comma(sub);
  auto within = [&] {
    if (start == 0 and end == 0) {
      if (not ctx.opts.get(OPT_KSH_ZERO_SUBSCRIPT)) return 1;
      end = 1;
    }
    return status(end != 0 and n >= (end < 0 ? -end : end));
  };
  // A range with flags on a bound: the places getindex finds.  A search on
  // either makes it an extracted value, whose end issetvar takes for a count.
  auto ranged = [&] {
    auto e = subscript_element(ctx, name, sub, false);
    if (e.error) {
      zwarn(*e.error);
      return 2;
    }
    start = e.range.start;
    end = e.range.end;
    strv hi = sub.substr(comma + 1);
    bool search = search_flag(sub, nullptr) or search_flag(hi, nullptr);
    return search ? status(end > 1) : within();
  };
  if (sub[0] == '(') {
    str as_index;
    char kind = search_flag(sub, &as_index);
    if (comma != strv::npos) return ranged();
    if (not kind) return -1;
    // The index counted from 1, 0 or one past the end for none, as zsh's
    // getarg gives it (KSH_ARRAYS set aside meanwhile).
    ctx.opts.unset(OPT_KSH_ARRAYS);
    auto r = ex.subscripted(name, as_index);
    ctx.opts.assign(OPT_KSH_ARRAYS, ksh);
    if (not r) {
      zwarn(r.error());
      return 2;
    }
    s::int64_t idx = *r and not (*r)->empty() ? s::strtoll((*r)->front().c_str(), nullptr, 10)
                                               : 0;
    // (i) and (I) end one past the start, which KSH_ARRAYS moves down one.
    if (kind == 'i' or kind == 'I') return status(n >= (ksh and idx > 0 ? idx : idx + 1));
    start = idx > 0 ? idx - 1 : idx;
    end = idx;
  } else {
    if (comma != strv::npos and sub.substr(comma + 1).starts_with('(')) return ranged();
    auto b = subscript_bound(ex, ctx, sub.substr(0, comma));
    if (not b) return 2;
    end = *b;
    if (comma != strv::npos) {
      // (After another comma zsh's getindex takes no subscript.)
      strv hi = sub.substr(comma + 1);
      s::size_t more = subscript_comma(hi);
      auto e = subscript_bound(ex, ctx, hi.substr(0, more));
      if (not e) return 2;
      if (more != strv::npos) return 1;
      end = *e;
    }
    // KSH_ARRAYS counts from 0 (zsh's getarg adds one).
    if (ksh and *b >= 0) start = *b;
    else start = *b > 0 ? *b - 1 : *b;
    if (ksh and end >= 0) ++end;
  }
  return within();
}

// `who` is "test: " or "[: " for those builtins (zsh's zwarnnam), empty
// for `[[ ]]` (zwarn).
static void complain(strv who, strv msg) {
  if (who.ends_with(": ")) zwarnnam(who.substr(0, who.size() - 2), msg);
  else zwarn(msg);
}

int cond_unary(strv op, const str& arg, ExecContext& ctx,
               strv who) {
  char c = op.size() == 2 and op[0] == '-' ? op[1] : 0;
  switch (c) {
    case 'n': return status(not arg.empty());
    case 'z': return status(arg.empty());
    case 'o': {
      // zsh's optison: one character is an option letter.
      bool negated = false;
      opt<OptIndex> index;
      if (arg.size() == 1) {
        if (auto l = ctx.opts.letter(arg[0])) {
          index = l->index;
          negated = l->negated;
        }
      } else if (auto info = OptionState::find(arg, &negated)) {
        index = info->get().index;
      }
      if (not index) {
        if (ctx.opts.get(OPT_POSIXBUILTINS)) return 1;
        complain(who, "no such option: " + arg);
        return 3;
      }
      return status(ctx.opts.get(*index) != negated);
    }
    case 'v': {
      // `name[sub]` asks for an element, as ${+name[sub]} does, and a
      // number for a positional parameter.
      bool digits = not arg.empty() and s::all_of(arg.begin(), arg.end(), [](char d) {
        return d >= '0' and d <= '9';
      });
      // zsh's issetvar: getvalue reads the name, then its subscript.
      if (auto open = arg.find('['); open != str::npos) {
        // No set parameter there (a positional one can take no
        // subscript): false, the subscript not read.
        str base = arg.substr(0, open);
        // The special parameters are always set ($0 is one, $1 … are
        // positional); $@ and $* are the positional ones as an array.
        bool special = base.size() == 1 and strv("#?0$-!@*").find(base[0]) != strv::npos;
        bool positional = not special and not base.empty()
                      and s::all_of(base.begin(), base.end(), [](char d) {
                            return d >= '0' and d <= '9';
                          });
        bool all_args = base == "@" or base == "*";
        auto p = positional or special ? s::nullopt : ctx.params.lookup(base);
        if (not special and (not p or not p->get().is_set())) return 1;
        s::size_t close = find_close(arg, open);
        if (close == strv::npos or close == open + 1
            or not parens_pair(strv(arg).substr(open + 1, close - open - 1))) {
          // zsh's zerr there: the line ends, the status 0 (1 for $@, whose
          // getvalue fails before).
          zwarn("invalid subscript");
          ctx.aborting = ctx.abort_line = true;
          return base == "@" ? 1 : 0;
        }
        // Text after the subscript is none.
        if (close + 1 < arg.size()) return 1;
        // A scalar's subscript is the variable only when it covers the
        // whole value (zsh's slice test: start 0, end -1).
        if ((special and not all_args)
            or (p and not p->get().is_array() and not p->get().is_hash())) {
          if (not ctx.executor) return 1;
          auto whole = whole_value(*ctx.executor, ctx, strv(arg).substr(open + 1,
                                                                        close - open - 1));
          if (not whole) {
            // A bad bound: the line ends, the status 1.
            ctx.aborting = ctx.abort_line = true;
            return 1;
          }
          return status(*whole);
        }
        strv sub = strv(arg).substr(open + 1, close - open - 1);
        if (p and p->get().is_array() and ctx.executor) {
          const Param& a = p->get();
          s::size_t n = a.handlers ? a.array().size() : a.array_ref().size();
          int r = array_slice_set(*ctx.executor, ctx, base, sub, n);
          if (r == 2) ctx.aborting = ctx.abort_line = true;
          if (r >= 0) return r == 2 ? 1 : r;
        } else if (p and p->get().is_hash()) {
          if (sub == "@") return 1;   // as on an array
          // A search: true when it finds anything (`${+…}` is always 1).
          if (auto all = ctx.executor ? hash_search_all(sub) : s::nullopt) {
            Expander ex{*ctx.executor, ctx};
            auto r = ex.subscripted(base, *all);
            if (not r) {
              zwarn(r.error());
              ctx.aborting = ctx.abort_line = true;
              return 1;
            }
            return status(*r and not (*r)->empty());
          }
        }
      }
      if ((digits or arg.find('[') != str::npos) and ctx.executor) {
        Expander ex{*ctx.executor, ctx};
        // The subscript as it is, not text made of it (a `}` or `"` in a
        // pattern); the subscript runs to the end, as checked above.
        Result<bool> set = false;
        if (auto open = arg.find('['); open != str::npos) {
          auto r = ex.subscripted(strv(arg).substr(0, open),
                                  strv(arg).substr(open + 1, arg.size() - open - 2));
          if (r) set = r->has_value();
          else   set = s::unexpected(r.error());
        } else {
          auto r = ex.scalar("${" + arg + "+1}");
          if (r) set = *r == "1";
          else   set = s::unexpected(r.error());
        }
        if (not set) {
          // A bad subscript ($@'s math): told, and the line ends, status 1.
          zwarn(set.error());
          ctx.aborting = ctx.abort_line = true;
          return 1;
        }
        return status(*set);
      }
      // The specials are set; zsh's issetvar finds no $@ alone.
      if (arg.size() == 1 and strv("#?0$-!*").find(arg[0]) != strv::npos) return 0;
      auto p = ctx.params.lookup(arg);
      // (KSH_ARRAYS: an empty array's first element is unset; an association
      // named alone is never set, zsh's issetvar taking it for a slice.)
      if (ctx.opts.get(OPT_KSH_ARRAYS) and p) {
        const Param& a = p->get();
        if (a.is_array() and (a.handlers ? a.array().empty() : a.array_ref().empty())) return 1;
        if (a.is_hash()) return 1;
      }
      return status(p and p->get().is_set());
    }
    case 't': {
      // The descriptor is an arithmetic expression (zsh's mathevali: a
      // bad one ends the line, the value read before it still tested).
      s::int64_t n = math_eval_told(arg, ctx);
      return status(n >= 0 and n <= INT32_MAX and ::isatty(static_cast<int>(n)));
    }
    case 'r': case 'w': case 'x': case 'h': case 'L':
      if (hidden_fd_path(arg)) return 1;
      if (c == 'r') return status(::access(arg.c_str(), R_OK) == 0);
      if (c == 'w') return status(::access(arg.c_str(), W_OK) == 0);
      if (c == 'x') return status(::access(arg.c_str(), X_OK) == 0);
      {
        struct stat st;
        return status(::lstat(arg.c_str(), &st) == 0 and S_ISLNK(st.st_mode));
      }
    case 0:

      break; default: {
      if (not cond_is_unary(op)) break;
      struct stat st;
      if (hidden_fd_path(arg) or ::stat(arg.c_str(), &st) != 0) return 1;
      switch (c) {
        case 'a': case 'e': return 0;
        case 'b': return status(S_ISBLK(st.st_mode));
        case 'c': return status(S_ISCHR(st.st_mode));
        case 'd': return status(S_ISDIR(st.st_mode));
        case 'f': return status(S_ISREG(st.st_mode));
        case 'p': return status(S_ISFIFO(st.st_mode));
        case 'S': return status(S_ISSOCK(st.st_mode));
        case 'g': return status(st.st_mode & S_ISGID);
        case 'u': return status(st.st_mode & S_ISUID);
        case 'k': return status(st.st_mode & S_ISVTX);
        case 's': return status(st.st_size > 0);
        case 'O': return status(st.st_uid == ::geteuid());
        case 'G': return status(st.st_gid == ::getegid());
        case 'N': return status(st.st_atime <= st.st_mtime);
        default:  break;
      }
    }
  }
  complain(who, "unknown condition: " + str(op));
  return 2;
}

// Modification time in nanoseconds.
static s::int64_t mtime_ns(const struct stat& st) noexcept {
#ifdef __APPLE__
  return st.st_mtimespec.tv_sec * s::int64_t{1'000'000'000} + st.st_mtimespec.tv_nsec;
#else
  return st.st_mtim.tv_sec * s::int64_t{1'000'000'000} + st.st_mtim.tv_nsec;
#endif
}

int cond_file_binary(strv op, const str& l, const str& r) {
  struct stat a, b;
  if (hidden_fd_path(l) or hidden_fd_path(r)) return 1;
  if (::stat(l.c_str(), &a) != 0 or ::stat(r.c_str(), &b) != 0) return 1;
  if (op == "-nt") return status(mtime_ns(a) > mtime_ns(b));
  if (op == "-ot") return status(mtime_ns(a) < mtime_ns(b));
  return status(a.st_dev == b.st_dev and a.st_ino == b.st_ino);
}

// Characters (UTF-8 sequences) in the first n bytes of s.
static s::int64_t char_count(strv s, regoff_t n) noexcept {
  s::int64_t chars = 0;
  for (regoff_t i = 0; i < n; ++i)
    if ((static_cast<unsigned char>(s[static_cast<s::size_t>(i)]) & 0xC0) != 0x80) ++chars;
  return chars;
}

int cond_regex(const str& l, const str& re, ExecContext& ctx,
               strv who) {
  regex_t rx;
  if (int e = ::regcomp(&rx, re.c_str(), REG_EXTENDED); e != 0) {
    char buf[256];
    ::regerror(e, &rx, buf, sizeof buf);
    complain(who, str("failed to compile regex: ") + buf);
    return 1;
  }
  vec<regmatch_t> m(rx.re_nsub + 1);
  int rc = ::regexec(&rx, l.c_str(), m.size(), m.data(), 0);
  ::regfree(&rx);
  if (rc != 0) return 1;
  auto set_int = [&](const char* name, s::int64_t v) {
    if (auto r = ctx.params.set_scalar(name, {}); not r) {
      ctx.assign_failed(r.error(), true);
      return;
    }
    if (auto q = ctx.params.lookup(name)) q->get().set(v);
  };
  auto text = [&](const regmatch_t& r) {
    return l.substr(static_cast<s::size_t>(r.rm_so), static_cast<s::size_t>(r.rm_eo - r.rm_so));
  };
  (void)ctx.params.set_scalar("MATCH", text(m[0]));
  set_int("MBEGIN", char_count(l, m[0].rm_so) + 1);
  set_int("MEND", char_count(l, m[0].rm_eo));
  vec<str> match, mbegin, mend;
  for (s::size_t i = 1; i < m.size(); ++i) {
    bool used = m[i].rm_so >= 0;
    match.push_back(used ? text(m[i]) : str{});
    mbegin.push_back(used ? s::to_string(char_count(l, m[i].rm_so) + 1) : "-1");
    mend.push_back(used ? s::to_string(char_count(l, m[i].rm_eo)) : "-1");
  }
  (void)ctx.params.set_array("match", s::move(match));
  (void)ctx.params.set_array("mbegin", s::move(mbegin));
  (void)ctx.params.set_array("mend", s::move(mend));
  return 0;
}

// ---------------------------------------------------------------------------
// test / [
// ---------------------------------------------------------------------------
namespace {

// zsh's test lexes each argument as a token: -o, -a, !, ( and ) are
// operators, anything else a string.  Null is the end, LexErr reading
// past it (or a syntax error).
enum class TestTok : s::uint8_t { Null, LexErr, String, Or, And, Bang, InPar, OutPar };

// A condition after parsing: `||` or `&&` of the nodes in `items`, or a
// test whose operator and operands are the words in `items`.
struct TestNode {
  enum class Kind : s::uint8_t { Or, And, Unary, Binary, Mod };
  vec<s::uint32_t> items;
  Kind             kind;
  bool             negate = false;   // under an odd number of `!`
};

// zsh's get_cond_num: the infix conditions that take two operands.
bool is_cond_num(strv w) noexcept {
  return w == "-nt" or w == "-ot" or w == "-ef" or cond_is_numeric(w);
}

bool dash(strv w) noexcept { return w.size() > 1 and w[0] == '-'; }

// zsh's zstrtol: decimal, with blanks and a sign in front only.
opt<s::int64_t> test_integer(const str& w) {
  auto r = zstrtol(w, 0, 10);
  if (r.end != w.size()) return s::nullopt;
  return r.value;
}

// zsh's bin_test, with par_cond and par_cond_2 in their testlex mode: the
// whole argument list is parsed (syntax errors come before anything is
// tested), then evaluated.  `-o option` (two arguments) and `a < b` / `a >
// b` follow POSIX 2024, where zsh 5.9 rejects them.
struct Test {
  Test(const vec<str>& args, ExecContext& c, str name) : a(args), ctx(c), who(s::move(name)) {}

  void lex();
  // zsh's YYERROR and COND_ERROR; -1 for the caller to pass up.
  int syntax_error() {
    tok = TestTok::LexErr;
    return -1;
  }
  int cond_fail(strv msg);
  int add(TestNode::Kind kind, s::initializer_list<strv> args);
  int two(strv x, strv b);
  int three(strv l, strv op, strv r);
  int primary();
  int chain(TestNode::Kind kind);
  int expr() { return chain(TestNode::Kind::Or); }
  strv word(const TestNode& n, s::size_t k) const { return words[n.items[k]]; }
  int binary(strv op, const str& l, const str& r);
  int eval(const TestNode& n);

  const vec<str>& a;
  ExecContext&    ctx;
  str             who;
  vec<TestNode>   nodes;
  vec<strv>       words;       // the operators and operands of the tests
  s::size_t       next = 0;    // zsh's testargs: the argument after tok
  s::size_t       cur  = 0;    // zsh's curtestarg: tok's argument
  const str*      tokstr = nullptr;
  TestTok         tok = TestTok::Null;
  bool            cond_error = false;   // a message is out already
};

void Test::lex() {
  if (tok == TestTok::LexErr) return;
  cur = next;
  if (next >= a.size()) {
    tokstr = nullptr;
    tok = tok == TestTok::Null ? TestTok::LexErr : TestTok::Null;
    return;
  }
  tokstr = &a[next++];
  const str& w = *tokstr;
  tok = w == "-o" ? TestTok::Or : w == "-a" ? TestTok::And : w == "!" ? TestTok::Bang
      : w == "(" ? TestTok::InPar : w == ")" ? TestTok::OutPar : TestTok::String;
}

int Test::cond_fail(strv msg) {
  zwarn(msg);
  cond_error = true;
  return syntax_error();
}

int Test::add(TestNode::Kind kind, s::initializer_list<strv> args) {
  TestNode n{{}, kind};
  for (strv w : args) {
    n.items.push_back(static_cast<s::uint32_t>(words.size()));
    words.push_back(w);
  }
  nodes.push_back(s::move(n));
  return static_cast<int>(nodes.size() - 1);
}

// par_cond_double: `-x b`.
int Test::two(strv x, strv b) {
  if (not dash(x)) return cond_fail("parse error: condition expected: " + str(x));
  if (x.size() == 2 and strv{"abcdefgknoprstuvwxzhLONGS"}.find(x[1]) != strv::npos)
    return add(TestNode::Kind::Unary, {x, b});
  return add(TestNode::Kind::Mod, {x, b});
}

// par_cond_triple: `l op r`, or `-x b c`.
int Test::three(strv l, strv op, strv r) {
  if (op == "=" or op == "==" or op == "!=" or op == "=~" or op == "<" or op == ">"
      or dash(op))
    return add(TestNode::Kind::Binary, {op, l, r});
  if (dash(l)) return add(TestNode::Kind::Mod, {l, op, r});
  return cond_fail("condition expected: " + str(op));
}

int Test::primary() {
  bool negate = false;
  auto done = [&](int n) {
    if (n >= 0 and negate) nodes[static_cast<s::size_t>(n)].negate ^= true;
    return n;
  };
  for (;;) {
    if (stack_low()) return cond_fail(who + "condition nested too deeply");
    s::size_t left = a.size() - next + 1;   // tok and the arguments after it
    if (tok == TestTok::Null) return done(two("-n", ""));
    if (left == 1) {
      strv s1 = *tokstr;
      lex();
      // ksh: `[ -t ]` means `[ -t 1 ]`.
      if (not ctx.opts.get(OPT_POSIXBUILTINS) and s1 == "-t") return done(two(s1, "1"));
      return done(two("-n", s1));
    }
    if (left == 2 and tok == TestTok::Or) {
      lex();
      strv name = *tokstr;
      lex();
      return done(add(TestNode::Kind::Unary, {"-o", name}));
    }
    if (left > 2) {
      strv w = a[next];
      if (w == "=" or w == "==" or w == "!=" or w == "<" or w == ">"
          or (dash(w) and is_cond_num(w))) {
        strv s1 = *tokstr;
        lex();
        strv s2 = *tokstr;
        lex();
        strv s3 = *tokstr;
        lex();
        return done(three(s1, s2, s3));
      }
    }
    // `! -a …` and `! -o …` take the `!` as a string.
    if (tok == TestTok::Bang and not (left > 2 and (a[next] == "-a" or a[next] == "-o"))) {
      lex();
      negate = not negate;
      continue;
    }
    break;
  }
  if (tok == TestTok::InPar) {
    lex();
    int r = expr();
    if (r < 0) return r;
    if (tok != TestTok::OutPar) return syntax_error();
    lex();
    return done(r);
  }
  s::size_t left = a.size() - next + 1;
  if (tok != TestTok::String) {
    if (not tokstr or tok == TestTok::LexErr) return syntax_error();
    strv s1 = *tokstr;
    lex();
    return done(two("-n", s1));
  }
  strv s1 = *tokstr;
  bool dble = s1.size() == 2 and s1[0] == '-'
          and strv{"abcdefghknoprstuvwxzLONGS"}.find(s1[1]) != strv::npos;
  lex();
  // `test -z` and then a token: the token is a string.
  if (left == 2 and tok != TestTok::String and tokstr and not s1.empty() and s1[0] == '-')
    tok = TestTok::String;
  if (tok != TestTok::String) {
    if (tok == TestTok::LexErr) return syntax_error();
    return done(two("-n", s1));
  }
  strv s2 = *tokstr;
  lex();
  if (tok != TestTok::String or dble) return done(two(s1, s2));
  strv s3 = *tokstr;
  lex();
  if (tok != TestTok::String) return done(three(s1, s2, s3));
  if (not dash(s1)) return cond_fail("condition expected: " + str(s1));
  int n = add(TestNode::Kind::Mod, {s1, s2, s3});
  while (tok == TestTok::String) {
    nodes.back().items.push_back(static_cast<s::uint32_t>(words.size()));
    words.push_back(*tokstr);
    lex();
  }
  return done(n);
}

// par_cond_1 and par_cond: `-a` binds tighter than `-o`; a chain is one
// node, read in a loop.
int Test::chain(TestNode::Kind kind) {
  TestTok sep = kind == TestNode::Kind::Or ? TestTok::Or : TestTok::And;
  auto operand = [&] {
    return kind == TestNode::Kind::Or ? chain(TestNode::Kind::And) : primary();
  };
  int first = operand();
  if (first < 0 or tok != sep) return first;
  vec<s::uint32_t> kids{static_cast<s::uint32_t>(first)};
  while (tok == sep) {
    lex();
    int k = operand();
    if (k < 0) return k;
    kids.push_back(static_cast<s::uint32_t>(k));
  }
  nodes.push_back({s::move(kids), kind});
  return static_cast<int>(nodes.size() - 1);
}

int Test::binary(strv op, const str& l, const str& r) {
  if (op == "=" or op == "==") return status(l == r);
  if (op == "!=") return status(l != r);
  if (op == "<")  return status(l < r);
  if (op == ">")  return status(l > r);
  if (op == "=~") return cond_regex(l, r, ctx, who);
  if (cond_is_numeric(op)) {
    auto x = test_integer(l);
    if (not x) {
      complain(who, "integer expression expected: " + l);
      return 2;
    }
    auto y = test_integer(r);
    if (not y) {
      complain(who, "integer expression expected: " + r);
      return 2;
    }
    return cond_numeric(op, MathNum::of(*x), MathNum::of(*y));
  }
  if (op == "-nt" or op == "-ot" or op == "-ef") return cond_file_binary(op, l, r);
  complain(who, "unknown condition: " + str(op));
  return 2;
}

// zsh's evalcond: `||` and `&&` stop at an error (2); `!` leaves one.
int Test::eval(const TestNode& n) {
  if (stack_low()) {
    complain(who, "condition nested too deeply");
    return 2;
  }
  int r = 0;
  switch (n.kind) {
    case TestNode::Kind::Or: case TestNode::Kind::And: {
      int go_on = n.kind == TestNode::Kind::Or ? 1 : 0;
      for (auto k : n.items)
        if ((r = eval(nodes[k])) != go_on) break;
    }

    break; case TestNode::Kind::Unary:
      r = cond_unary(word(n, 0), str(word(n, 1)), ctx, who);

    break; case TestNode::Kind::Binary:
      r = binary(word(n, 0), str(word(n, 1)), str(word(n, 2)));

    break; default:
      complain(who, "unknown condition: " + str(word(n, 0)));
      r = 2;
  }
  return n.negate and r < 2 ? 1 - r : r;
}

// zsh's is_cond_binary_op, for bin_test's `( a op b )` check.
bool test_binary_op(strv w) noexcept {
  return w == "=" or w == "==" or w == "!=" or w == "<" or w == ">" or w == "=~"
      or (w.size() > 1 and w[0] == '-' and is_cond_num(w));
}

}  // namespace

int builtin_test(vec<str>& args, ExecContext& ctx) {
  str who = args[0] + ": ";
  vec<str> operands(args.begin() + 1, args.end());
  if (args[0] == "[") {
    if (operands.empty() or operands.back() != "]") {
      complain(who, "']' expected");
      return 2;
    }
    operands.pop_back();
  }
  if (operands.empty()) return 1;
  // XSI's extensions: `( … )` around two or three arguments (unless the
  // three are a comparison), and `!` in front of three.
  bool sense = false;
  s::size_t n = operands.size();
  if (n == 3 or n == 4) {
    if (operands.front() == "(" and operands.back() == ")"
        and (n != 3 or not test_binary_op(operands[1]))) {
      operands.pop_back();
      operands.erase(operands.begin());
    }
    if (n == 4 and operands.front() == "!") {
      sense = true;
      operands.erase(operands.begin());
    }
  }
  Test t{operands, ctx, who};
  t.lex();
  int root = t.expr();
  if (t.cond_error) return 2;
  if (root < 0 or t.tok == TestTok::LexErr) {
    complain(who, t.tokstr ? "parse error" : "argument expected");
    return 2;
  }
  if (t.cur < operands.size()) {
    complain(who, "too many arguments");
    return 2;
  }
  int r = t.eval(t.nodes[static_cast<s::size_t>(root)]);
  return r < 2 and sense ? 1 - r : r;
}

}  // namespace jfsh
