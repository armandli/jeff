// The login watch, $WATCHFMT formatting and the log builtin in this file are
// derived from zsh 5.9's Src/Modules/watch.c.  zsh's copyright and licence:
//
// Copyright (c) 1992-1997 Paul Falstad
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Paul Falstad or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Paul Falstad and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Paul Falstad and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Paul Falstad and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/watch.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <pwd.h>
#include <sys/stat.h>
#include <utmpx.h>

#include <algorithm>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/modules/support.h>
#include <jfsh/prompt/prompt.h>

// zsh/watch: login/logout reports and `log`, as zsh's dowatch, watchlog,
// watchlog2 and bin_log, from the utmpx database.  The check runs from
// ExecContext::hooks.before_prompt (zsh's prepromptfn), at most every
// $LOGCHECK seconds, and only when the utmpx file has changed.

namespace jfsh {

namespace {

constexpr const char* DEFAULT_WATCHFMT = "%n has %a %l from %m.";
constexpr char BEGIN3 = '(';
constexpr char END3   = ')';

struct Login {
  str       name;
  str       line;
  str       host;
  s::time_t time = 0;
};

// zsh's ucmp: by login time, then by line.
int ucmp(const Login& u, const Login& v) {
  if (u.time == v.time) return u.line.compare(v.line);
  return u.time < v.time ? -1 : 1;
}

struct WatchState {
  opt<vec<Login>> wtab;   // the logins at the last check
  s::time_t lastutmpcheck = 0;
  s::time_t lastwatch     = 0;
  // $watch and $WATCH share it, as zsh's `watch` variable.
  vec<str>  watch;
};

WatchState& ws() {
  static WatchState st;
  return st;
}

// readwtab: the user processes, in ucmp order.
vec<Login> readwtab() {
  vec<Login> v;
  ::setutxent();
  while (struct utmpx* u = ::getutxent()) {
    if (u->ut_type != USER_PROCESS) continue;
    Login l;
    l.name = str(u->ut_user, ::strnlen(u->ut_user, sizeof u->ut_user));
    l.line = str(u->ut_line, ::strnlen(u->ut_line, sizeof u->ut_line));
    l.host = str(u->ut_host, ::strnlen(u->ut_host, sizeof u->ut_host));
    l.time = u->ut_tv.tv_sec;
    v.push_back(s::move(l));
  }
  ::endutxent();
  s::stable_sort(v.begin(), v.end(), [](const Login& a, const Login& b) { return ucmp(a, b) < 0; });
  return v;
}

const char* utmp_file() {
#ifdef _PATH_UTMPX
  return _PATH_UTMPX;
#else
  return "/var/run/utmp";
#endif
}

struct Printer {
  str      out;
  bool     term = false;   // the terminal is set up (an interactive shell)
  void put(char c) { out += c; }
};

const char* watchlog2(bool inout, const Login& u, const char* fmt, bool prnt, int fini,
                      Printer& pr);

// %(x.true.false): x is a, l, n, m or M; an unknown one prints neither.
const char* watch3ary(bool inout, const Login& u, const char* fmt, bool prnt, Printer& pr) {
  bool truth = true;
  switch (*fmt++) {
  case 'n':
    truth = not u.name.empty();

  break; case 'a':
    truth = inout;

  break; case 'l':
    truth = u.line.starts_with("tty") ? u.line.size() > 3 : not u.line.empty();

  break; case 'm': case 'M':
    truth = not u.host.empty();

  break; default:
    prnt = false;
  }
  int sep = static_cast<unsigned char>(*fmt);
  if (*fmt) ++fmt;
  fmt = watchlog2(inout, u, fmt, truth and prnt, sep, pr);
  return watchlog2(inout, u, fmt, not truth and prnt, END3, pr);
}

// One login (inout) or logout as $WATCHFMT gives it, up to `fini`.
const char* watchlog2(bool inout, const Login& u, const char* fmt, bool prnt, int fini,
                      Printer& pr) {
  while (*fmt) {
    if (*fmt == '\\') {
      if (*++fmt) {
        if (prnt) pr.put(*fmt);
        ++fmt;
      } else if (fini) {
        return fmt;
      } else {
        break;
      }
    } else if (static_cast<unsigned char>(*fmt) == fini) {
      return ++fmt;
    } else if (*fmt != '%') {
      if (prnt) pr.put(*fmt);
      ++fmt;
    } else if (*++fmt == BEGIN3) {
      fmt = watch3ary(inout, u, ++fmt, prnt, pr);
    } else if (not prnt) {
      if (*fmt) ++fmt;
    } else {
      const char* fm2 = fmt;
      if (*fmt) ++fmt;
      switch (*fm2) {
      case 'n':
        pr.out += u.name;

      break; case 'a':
        pr.out += inout ? "logged on" : "logged off";

      break; case 'l':
        pr.out += u.line.starts_with("tty") ? u.line.substr(3) : u.line;

      break; case 'm':
        // The host up to its first dot that isn't before a digit.
        for (s::size_t i = 0; i < u.host.size(); ++i) {
          char c = u.host[i];
          bool digit_next = i + 1 < u.host.size()
                            and s::isdigit(static_cast<unsigned char>(u.host[i + 1]));
          if (c == '.' and not digit_next) break;
          pr.put(c);
        }

      break; case 'M':
        pr.out += u.host;

      break; case 'T': case 't': case '@': case 'W': case 'w': case 'D': {
        str tfmt = *fm2 == 'T' ? "%K:%M" : *fm2 == 'w' ? "%a %f" : *fm2 == 'W' ? "%m/%d/%y"
                 : *fm2 == 'D' ? "%y-%m-%d" : "%l:%M%p";
        if (*fm2 == 'D' and fm2[1] == '{') {
          str custom;
          const char* ss = fm2 + 2;
          for (int n = 79; n-- and *ss and *ss != '}'; ++ss)
            custom += (*ss == '\\' and ss[1]) ? *++ss : *ss;
          if (*ss == '}') {
            fmt = ss + 1;
            tfmt = s::move(custom);
          }
        }
        // A logout's time is now (zsh searches wtmp, which macOS and
        // modern Linux leave out of utmpx).
        s::time_t when = inout ? u.time : s::time(nullptr);
        struct tm tm{};
        ::localtime_r(&when, &tm);
        // (Into 40 bytes, as zsh's; what it wrote of a time that
        // doesn't fit.)
        str buf = ztrftime(tfmt, tm, 0, 40).text;
        pr.out += (not buf.empty() and buf[0] == ' ') ? buf.substr(1) : buf;
      }

      break; case '%':
        pr.put('%');

      // Colours as set_colour_attribute sends them raw; an unknown one
      // sends nothing.
      break; case 'F': case 'K':
        if (*fmt == '{') {
          const char* end = ++fmt;
          while (*end and *end != '}') ++end;
          if (auto seq = prompt_color(strv(fmt, static_cast<s::size_t>(end - fmt)), *fm2 == 'F'))
            pr.out += *seq;
          fmt = *end ? end + 1 : end;
        }

      break; case 'f':
        pr.out += "\x1b[39m";

      break; case 'k':
        pr.out += "\x1b[49m";

      // tsetcap: sent once the shell has set up the terminal (an
      // interactive one), as jfsh's prompt sends them; otherwise nothing.
      break; case 'S': case 's': case 'B': case 'b': case 'U': case 'u':
        if (pr.term) {
          strv caps = "SsBbUu";
          constexpr const char* SGR[] = {"\x1b[7m", "\x1b[27m", "\x1b[1m",
                                         "\x1b[0m", "\x1b[4m", "\x1b[24m"};
          pr.out += SGR[caps.find(*fm2)];
        }

      break; default:
        pr.put('%');
        if (*fm2) pr.put(*fm2);
      }
    }
  }
  if (prnt) pr.put('\n');
  return fmt;
}

// watchlog_match: a pattern, or failing that the text it starts with.
bool watchlog_match(const str& test, const str& actual) {
  auto pat = CompiledPattern::compile(test);
  if (pat.matches(actual)) return true;
  return actual.compare(0, test.size(), test) == 0;
}

str username() {
  if (struct passwd* pw = ::getpwuid(::getuid())) return pw->pw_name;
  return {};
}

// watchlog: `all`, `notme`, or user@host%line entries, each part a
// pattern and any part left out.
void watchlog(bool inout, const Login& u, const vec<str>& w, const str& fmt, Printer& pr) {
  if (u.name.empty()) return;
  if (not w.empty() and w[0] == "all") {
    (void)watchlog2(inout, u, fmt.c_str(), true, 0, pr);
    return;
  }
  if (not w.empty() and w[0] == "notme" and u.name != username()) {
    (void)watchlog2(inout, u, fmt.c_str(), true, 0, pr);
    return;
  }
  for (const auto& entry : w) {
    bool bad = false;
    s::size_t v = 0;
    if (not entry.empty() and entry[0] != '@' and entry[0] != '%') {
      s::size_t vv = entry.find_first_of("@%");
      if (vv == str::npos) vv = entry.size();
      if (not watchlog_match(entry.substr(0, vv), u.name)) bad = true;
      v = vv;
    }
    while (v < entry.size()) {
      char c = entry[v];
      if (c != '%' and c != '@') break;
      s::size_t vv = entry.find(c == '%' ? '@' : '%', v + 1);
      if (vv == str::npos) vv = entry.size();
      if (not watchlog_match(entry.substr(v + 1, vv - v - 1), c == '%' ? u.line : u.host))
        bad = true;
      v = vv;
    }
    if (not bad) {
      (void)watchlog2(inout, u, fmt.c_str(), true, 0, pr);
      return;
    }
  }
}

// dowatch: the logins since the last check, logouts and logins in time
// order.
void dowatch(ExecContext& ctx) {
  auto& st = ws();
  if (not st.wtab) st.wtab = readwtab();
  struct stat sb{};
  if (::stat(utmp_file(), &sb) == -1 or sb.st_mtime <= st.lastutmpcheck) return;
  st.lastutmpcheck = sb.st_mtime;
  vec<Login> utab = readwtab();
  str fmt = DEFAULT_WATCHFMT;
  if (auto p = ctx.params.lookup("WATCHFMT"); p and p->get().is_set()) fmt = p->get().scalar();
  Printer pr;
  pr.term = ctx.opts.get(OPT_INTERACTIVE);
  const vec<Login>& wtab = *st.wtab;
  s::size_t ui = 0, wi = 0;
  while (ui < utab.size() or wi < wtab.size()) {
    if (ui == utab.size() or (wi < wtab.size() and ucmp(utab[ui], wtab[wi]) > 0))
      watchlog(false, wtab[wi++], st.watch, fmt, pr);
    else if (wi == wtab.size() or ucmp(utab[ui], wtab[wi]) < 0)
      watchlog(true, utab[ui++], st.watch, fmt, pr);
    else
      ++ui, ++wi;
  }
  s::fputs(pr.out.c_str(), stdout);
  st.wtab = s::move(utab);
  s::fflush(stdout);
  st.lastwatch = s::time(nullptr);
}

// checksched: before a prompt, once $LOGCHECK seconds have gone by.
void checksched(ExecContext& ctx) {
  s::int64_t every = 0;
  if (auto p = ctx.params.lookup("LOGCHECK"); p and p->get().is_set())
    every = s::strtoll(p->get().scalar().c_str(), nullptr, 10);
  if (static_cast<s::int64_t>(s::difftime(s::time(nullptr), ws().lastwatch)) > every)
    dowatch(ctx);
}

// log: every login $watch asks about, as if each had just happened.
int bin_log(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  if (zsh_options(args, nullptr, 0, 0, ops) < 0) return 1;
  auto& st = ws();
  st.wtab = vec<Login>{};
  st.lastutmpcheck = 0;
  dowatch(ctx);
  return 0;
}

vec<str> split_colons(const str& text) {
  vec<str> out;
  if (text.empty()) return out;
  s::size_t from = 0;
  for (;;) {
    auto c = text.find(':', from);
    out.push_back(text.substr(from, c == str::npos ? str::npos : c - from));
    if (c == str::npos) break;
    from = c + 1;
  }
  return out;
}

}  // namespace

void register_watch_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/watch", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    ws() = WatchState{};
    // $watch and $WATCH: one list, as an array and as a colon-separated
    // scalar (zsh's vararray and colonarr over its `watch`).
    Param& a = ctx.params.assign("watch", vec<str>{}, PM_ARRAY | PM_SPECIAL);
    a.handlers = s::make_unique<ParamHandlers>();
    a.handlers->get_array = [] { return ws().watch; };
    a.handlers->set_array = [](vec<str> v) { ws().watch = s::move(v); };
    Param& w = ctx.params.assign("WATCH", str{}, PM_SCALAR | PM_SPECIAL);
    w.handlers = s::make_unique<ParamHandlers>();
    w.handlers->get_scalar = [] {
      str t;
      const auto& list = ws().watch;
      for (s::size_t i = 0; i < list.size(); ++i) t += (i ? ":" : "") + list[i];
      return t;
    };
    w.handlers->set_scalar = [](str v) { ws().watch = split_colons(v); };
    out.params.emplace_back("watch");
    out.params.emplace_back("WATCH");
    // Set only when they aren't, so setting them doesn't load the module.
    if (not ctx.params.lookup("WATCHFMT"))
      (void)ctx.params.set_scalar("WATCHFMT", DEFAULT_WATCHFMT);
    if (not ctx.params.lookup("LOGCHECK")) (void)set_iparam(ctx, "LOGCHECK", 60);
    ctx.hooks.before_prompt.emplace_back("zsh/watch", [ctxp] { checksched(*ctxp); });
    out.builtins.push_back(BuiltinDef{"log", bin_log, BINF_NONE});
    out.on_unload = [ctxp] { ctxp->hooks.remove("zsh/watch"); };
  });
}

}  // namespace jfsh
