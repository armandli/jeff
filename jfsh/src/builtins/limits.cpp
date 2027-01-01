// Resource builtins: ulimit, umask and times.

// ulimit and umask are derived from zsh 5.9's bin_ulimit
// (Src/Builtins/rlimits.c) and bin_umask (Src/builtin.c).  zsh's copyright
// and licence:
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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

namespace jfsh {

namespace {

// How `limit` reads and shows a resource's value (zsh's ZLIMTYPE_*).
enum class LimitType : char { MEMORY, NUMBER, TIME, MICROSECONDS };

struct Limit {
  s::uint64_t unit;
  const char* label;   // as `ulimit -a` prints it
  const char* name;    // as `limit` prints it
  int         resource;
  char        letter;
  LimitType   type;
};

// zsh's order and wording.
const Limit LIMITS[] = {
  {1,    "-t: cpu time (seconds)",      "cputime",      RLIMIT_CPU,   't', LimitType::TIME},
  {512,  "-f: file size (blocks)",      "filesize",     RLIMIT_FSIZE, 'f', LimitType::MEMORY},
  {1024, "-d: data seg size (kbytes)",  "datasize",     RLIMIT_DATA,  'd', LimitType::MEMORY},
  {1024, "-s: stack size (kbytes)",     "stacksize",    RLIMIT_STACK, 's', LimitType::MEMORY},
  {512,  "-c: core file size (blocks)", "coredumpsize", RLIMIT_CORE,  'c', LimitType::MEMORY},
#ifdef RLIMIT_RSS
  {1024, "-m: resident set size (kbytes)", "resident",  RLIMIT_RSS,   'm', LimitType::MEMORY},
#endif
#ifdef RLIMIT_NPROC
  {1,    "-u: processes",               "maxproc",      RLIMIT_NPROC, 'u', LimitType::NUMBER},
#endif
  {1,    "-n: file descriptors",        "descriptors",  RLIMIT_NOFILE, 'n', LimitType::NUMBER},
#ifdef RLIMIT_MEMLOCK
  {1024, "-l: locked-in-memory size (kbytes)", "memorylocked", RLIMIT_MEMLOCK, 'l',
   LimitType::MEMORY},
#endif
  {1024, "-v: address space (kbytes)",  "addressspace", RLIMIT_AS,    'v', LimitType::MEMORY},
#ifdef RLIMIT_LOCKS
  {1,    "-x: file locks",              "maxfilelocks", RLIMIT_LOCKS, 'x', LimitType::NUMBER},
#endif
#ifdef RLIMIT_SIGPENDING
  {1,    "-i: pending signals",         "sigpending",   RLIMIT_SIGPENDING, 'i', LimitType::NUMBER},
#endif
#ifdef RLIMIT_MSGQUEUE
  {1,    "-q: bytes in POSIX msg queues", "msgqueue",   RLIMIT_MSGQUEUE, 'q', LimitType::NUMBER},
#endif
#ifdef RLIMIT_NICE
  {1,    "-e: max nice",                "nice",         RLIMIT_NICE,  'e', LimitType::NUMBER},
#endif
#ifdef RLIMIT_RTPRIO
  {1,    "-r: max rt priority",         "rt_priority",  RLIMIT_RTPRIO, 'r', LimitType::NUMBER},
#endif
#ifdef RLIMIT_RTTIME
  {1,    "-N 15: rt cpu time (microseconds)", "rt_time", RLIMIT_RTTIME, 'N',
   LimitType::MICROSECONDS},
#endif
};

// The limits this system has, by resource number as zsh's `ulimit -a`
// lists them; one that is another's alias (RLIMIT_RSS is RLIMIT_AS on
// macOS) is left out, as zsh's RLIMIT_RSS_IS_AS.
vec<const Limit*> system_limits() {
  vec<const Limit*> out;
  for (const auto& l : LIMITS) {
#if defined(RLIMIT_RSS)
    if (l.letter == 'm' and RLIMIT_RSS == RLIMIT_AS) continue;
#endif
    out.push_back(&l);
  }
  s::stable_sort(out.begin(), out.end(),
                 [](const Limit* a, const Limit* b) { return a->resource < b->resource; });
  return out;
}

const Limit* find_limit(char c) {
  for (const Limit* l : system_limits())
    if (l->letter == c) return l;
  return nullptr;
}

const Limit* find_resource(int res) {
  for (const Limit* l : system_limits())
    if (l->resource == res) return l;
  return nullptr;
}

str limit_text(rlim_t v, s::uint64_t unit) {
  if (v == RLIM_INFINITY) return "unlimited";
  return s::to_string(static_cast<s::uint64_t>(v) / unit);
}

// The limit the shell's commands get (zsh's limits[]): one `limit` set
// without -s, else the shell's own (current_limits[]).
struct rlimit table_limit(ExecContext& ctx, int res) {
  struct rlimit rl{};
  if (auto it = ctx.child_limits.find(res); it != ctx.child_limits.end()) {
    rl.rlim_cur = static_cast<rlim_t>(it->second.first);
    rl.rlim_max = static_cast<rlim_t>(it->second.second);
  } else {
    (void)::getrlimit(res, &rl);
  }
  return rl;
}

void set_table_limit(ExecContext& ctx, int res, const struct rlimit& rl) {
  struct rlimit now{};
  if (::getrlimit(res, &now) == 0 and now.rlim_cur == rl.rlim_cur and now.rlim_max == rl.rlim_max)
    ctx.child_limits.erase(res);
  else
    ctx.child_limits[res] = {static_cast<s::uint64_t>(rl.rlim_cur),
                             static_cast<s::uint64_t>(rl.rlim_max)};
}

// zsh's zsetlimit: the shell takes the table's limit; on failure the
// table goes back to the shell's.
bool apply_limit(ExecContext& ctx, int res, strv cmd) {
  auto it = ctx.child_limits.find(res);
  if (it == ctx.child_limits.end()) return true;
  struct rlimit rl{static_cast<rlim_t>(it->second.first), static_cast<rlim_t>(it->second.second)};
  ctx.child_limits.erase(it);
  if (::setrlimit(res, &rl) == 0) return true;
  if (not cmd.empty())
    zwarnnam(cmd, "setrlimit failed: " + errno_text(errno));
  return false;
}

// zsh's setlimits: every limit of the table; the count that failed.
int apply_limits(ExecContext& ctx, strv cmd) {
  vec<int> pending;
  for (const auto& [res, _] : ctx.child_limits) pending.push_back(res);
  int failed = 0;
  for (int res : pending)
    if (not apply_limit(ctx, res, cmd)) ++failed;
  return failed;
}

// A resource as `limit` names it (zsh's resinfo[]): a number is the
// resource itself, else a name it starts, only one.  `res` is -1 for no
// such resource, -2 for more than one; `limit` is null for a number with
// no entry.
struct NamedLimit {
  const Limit* limit = nullptr;
  int          res   = -1;
};

NamedLimit limit_named(strv name) {
  if (not name.empty() and s::isdigit(static_cast<unsigned char>(name[0]))) {
    int res = static_cast<int>(s::strtol(str(name).c_str(), nullptr, 10));
    return {find_resource(res), res};
  }
  NamedLimit found;
  for (const Limit* l : system_limits()) {
    if (strv(l->name).substr(0, name.size()) != name) continue;
    if (found.limit) return {nullptr, -2};
    found = {l, l->resource};
  }
  return found;
}

// zsh's printrlim with showlimitvalue's units.
void show_limit(int res, rlim_t v) {
  const Limit* l = find_resource(res);
  if (l) s::printf("%-16s", l->name);
  else   s::printf("%-16d", res);
  auto n = static_cast<unsigned long long>(v);
  if (v == RLIM_INFINITY)                            s::printf("unlimited\n");
  else if (not l or l->type == LimitType::NUMBER)    s::printf("%llu\n", n);
  else if (l->type == LimitType::TIME)
    s::printf("%d:%02d:%02d\n", static_cast<int>(n / 3600), static_cast<int>(n / 60 % 60),
              static_cast<int>(n % 60));
  else if (l->type == LimitType::MICROSECONDS)       s::printf("%lluus\n", n);
  else if (n >= 1024 * 1024)                         s::printf("%lluMB\n", n / (1024 * 1024));
  else                                               s::printf("%llukB\n", n / 1024);
}

// The cannot-read message for a resource the system doesn't have.
bool readable(strv cmd, int res) {
  struct rlimit rl{};
  if (::getrlimit(res, &rl) == 0) return true;
  zwarnnam(cmd, "can't read limit: " + errno_text(errno));
  return false;
}

int show_limits(ExecContext& ctx, strv cmd, bool hard, int res) {
  auto one = [&](int r) {
    struct rlimit rl = table_limit(ctx, r);
    show_limit(r, hard ? rl.rlim_max : rl.rlim_cur);
  };
  if (res >= 0) {
    if (not find_resource(res) and not readable(cmd, res)) return 1;
    one(res);
    return 0;
  }
#ifdef RLIM_NLIMITS
  for (int r = 0; r < RLIM_NLIMITS; ++r) one(r);
#else
  for (const Limit* l : system_limits()) one(l->resource);
#endif
  return 0;
}

// zsh's zstrtorlimt: "unlimited", or the digits at the start, with what
// follows them.
struct LimitNumber {
  rlim_t value;
  strv   rest;
};

LimitNumber limit_number(strv text) {
  if (text == "unlimited") return {RLIM_INFINITY, {}};
  rlim_t v = 0;
  s::size_t i = 0;
  for (; i < text.size() and s::isdigit(static_cast<unsigned char>(text[i])); ++i)
    v = v * 10 + static_cast<rlim_t>(text[i] - '0');
  return {v, text.substr(i)};
}

// -h and -s, as zsh's option parsing for limit and unlimit: where the
// arguments start (after a `-` or `--` too; a digit after the `-` makes it
// one, as in execbuiltin); nothing after a bad option.
struct LimitOptions {
  s::size_t next = 1;
  bool      hard = false;
  bool      set  = false;
};

opt<LimitOptions> limit_options(const vec<str>& args) {
  LimitOptions o;
  for (; o.next < args.size(); ++o.next) {
    const str& a = args[o.next];
    if (a[0] != '-' or s::isdigit(static_cast<unsigned char>(a[1]))) break;
    strv letters = strv(a).substr(a[1] == '-' ? 2 : 1);
    if (letters.empty()) {
      ++o.next;
      break;
    }
    for (char c : letters) {
      if (c == 'h') {
        o.hard = true;
      } else if (c == 's') {
        o.set = true;
      } else {
        zwarnnamf(args[0].c_str(), "bad option: -%c", c);
        return s::nullopt;
      }
    }
  }
  return o;
}

void no_resource(strv cmd, int res, const str& name) {
  zwarnnam(cmd, (res == -2 ? "ambiguous resource specification: " : "no such resource: ") + name);
}

}  // namespace

void apply_child_limits(ExecContext& ctx) { (void)apply_limits(ctx, {}); }

// limit [-hs] [resource [limit]] …: the limits of the commands the shell
// starts; -s sets the shell's own too (and alone, to the ones set
// before), -h the hard ones.  Shown as zsh's showlimits.  As zsh's
// bin_limit and do_limit.
int builtin_limit(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  auto o = limit_options(args);
  if (not o) return 1;
  s::size_t i = o->next;
  bool hard = o->hard;
  if (o->set and i == args.size()) return apply_limits(ctx, {});
  if (i == args.size()) return show_limits(ctx, cmd, hard, -1);
  int ret = 0;
  while (i < args.size()) {
    auto [l, res] = limit_named(args[i]);
    if (res < 0) {
      no_resource(cmd, res, args[i]);
      return 1;
    }
    if (++i == args.size()) return show_limits(ctx, cmd, hard, res);
    strv text = args[i++];
    auto [val, rest] = limit_number(text);
    LimitType type = l ? l->type : LimitType::NUMBER;
    bool scaled = true;
    if (type == LimitType::TIME) {
      if (rest == "h" or rest == "H")      val *= 3600;
      else if (rest == "m" or rest == "M") val *= 60;
      // (What follows the minutes isn't looked at, as in zsh.)
      else if (not rest.empty() and rest[0] == ':')
        val = val * 60 + limit_number(rest.substr(1)).value;
      else
        scaled = rest.empty();
    } else if (type == LimitType::NUMBER or type == LimitType::MICROSECONDS) {
      if (rest.size() == text.size()) {
        zwarnnam(cmd, "limit must be a number");
        return 1;
      }
      // (What follows the digits isn't looked at, as in zsh.)
    } else if (rest.empty() or rest == "k" or rest == "K") {
      if (val != RLIM_INFINITY) val *= 1024;
    } else if (rest == "M" or rest == "m") {
      val *= 1024 * 1024;
    } else if (rest == "G" or rest == "g") {
      val *= 1024 * 1024 * 1024;
    } else {
      scaled = false;
    }
    if (not scaled) {
      zwarnnam(cmd, "unknown scaling factor: " + str(rest));
      return 1;
    }
    // A resource with no entry is set only with -s (zsh's do_limit).
    if (not l and not readable(cmd, res)) {
      ++ret;
      continue;
    }
    if (not l and not o->set) {
      zwarnnam(cmd, "warning: unrecognised limit " + s::to_string(res) + ", use -s to set");
      ++ret;
      continue;
    }
    struct rlimit now{};
    (void)::getrlimit(res, &now);
    struct rlimit rl = table_limit(ctx, res);
    if (hard) {
      if (val > now.rlim_max and ::geteuid() != 0) {
        zwarnnam(cmd, "can't raise hard limits");
        ++ret;
        continue;
      }
      rl.rlim_max = val;
      if (val < rl.rlim_cur) rl.rlim_cur = val;
      set_table_limit(ctx, res, rl);
      continue;
    }
    if (val > rl.rlim_max) {
      zwarnnam(cmd, "limit exceeds hard limit");
      ++ret;
      continue;
    }
    rl.rlim_cur = val;
    set_table_limit(ctx, res, rl);
    if (o->set and not apply_limit(ctx, res, cmd)) ++ret;
  }
  return ret;
}

// unlimit [-hs] [resource …]: the soft limits up to the hard ones, or with
// -h the hard ones removed (only by root); -s for the shell too.  As
// zsh's bin_unlimit and do_unlimit.
int builtin_unlimit(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  auto o = limit_options(args);
  if (not o) return 1;
  bool root = ::geteuid() == 0;
  auto lift = [&](int res) {
    struct rlimit now{};
    (void)::getrlimit(res, &now);
    struct rlimit rl = table_limit(ctx, res);
    if (o->hard) {
      if (not root and now.rlim_max != RLIM_INFINITY) return false;
      rl.rlim_max = RLIM_INFINITY;
    } else {
      rl.rlim_cur = rl.rlim_max;
    }
    set_table_limit(ctx, res, rl);
    return true;
  };
  int ret = 0;
  if (o->next == args.size()) {
    for (const Limit* l : system_limits())
      if (not lift(l->resource)) ++ret;
    if (o->set) ret += apply_limits(ctx, cmd);
    if (ret) zwarnnam(cmd, "can't remove hard limits");
    return ret;
  }
  for (s::size_t i = o->next; i < args.size(); ++i) {
    int res = limit_named(args[i]).res;
    if (res < 0) {
      no_resource(cmd, res, args[i]);
      return 1;
    }
    if (not lift(res)) {
      zwarnnam(cmd, "can't remove hard limits");
      ++ret;
    } else if (o->set and not apply_limit(ctx, res, cmd)) {
      ++ret;
    }
  }
  return ret;
}

// ulimit [-HSa] [-tfdscmunlvxiqer [limit]] [-N n [limit]] …: shows or sets
// resource limits, soft ones unless -H (-HS: both).  With no resource,
// -f.  As zsh's bin_ulimit.
int builtin_ulimit(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  bool hard = false, soft = false, all = false;
  struct Request {
    const Limit* limit;
    opt<str>     value;
  };
  vec<Request> reqs;
  for (s::size_t i = 1; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "-") return builtin_error(cmd, "missing option letter");
    if (a.size() > 1 and a[0] == '-') {
      for (s::size_t k = 1; k < a.size(); ++k) {
        char c = a[k];
        if (c == 'H') { hard = true; continue; }
        if (c == 'S') { soft = true; continue; }
        if (c == 'a') {
          if (not reqs.empty()) return builtin_error(cmd, "no limits allowed with -a");
          all = true;
          continue;
        }
        const Limit* l = nullptr;
        if (c == 'N') {
          // -N takes the resource's number, attached or in the next word.
          str number = a.substr(k + 1);
          if (number.empty()) {
            if (i + 1 >= args.size()) return builtin_error(cmd, "number required after -N");
            number = args[++i];
          }
          char* end = nullptr;
          long n = s::strtol(number.c_str(), &end, 10);
          if (number.empty() or *end != '\0')
            return builtin_error(cmd, "invalid number: " + number);
          l = find_resource(static_cast<int>(n));
          if (not l) return builtin_error(cmd, "bad option: -N " + number);
          k = a.size();
        } else if (not (l = find_limit(c))) {
          zwarnnamf("ulimit", "bad option: -%c", c);
          return 1;
        }
        if (all) return builtin_error(cmd, "no limits allowed with -a");
        reqs.push_back({l, s::nullopt});
      }
      continue;
    }
    if (all) return builtin_error(cmd, "no arguments allowed after -a");
    if (reqs.empty() or reqs.back().value) reqs.push_back({find_limit('f'), s::nullopt});
    reqs.back().value = a;
  }
  if (all) {
    for (const Limit* l : system_limits()) {
      struct rlimit rl = table_limit(ctx, l->resource);
      s::printf("%-36s%s\n", l->label,
                limit_text(hard ? rl.rlim_max : rl.rlim_cur, l->unit).c_str());
    }
    return 0;
  }
  if (reqs.empty()) reqs.push_back({find_limit('f'), s::nullopt});
  // The ones to show are shown once each, after the ones set, in
  // resource order (zsh's resmask); with a label when more were named.
  bool labelled = s::count_if(reqs.begin(), reqs.end(), [](const Request& r) {
                    return not r.value;
                  }) > 1;
  vec<const Limit*> shown;
  int rc = 0;
  for (const auto& r : reqs) {
    // (What `limit` set for the shell's commands is the start: zsh's
    // limits[].)
    struct rlimit rl = table_limit(ctx, r.limit->resource);
    if (not r.value) {
      if (s::find(shown.begin(), shown.end(), r.limit) == shown.end()) shown.push_back(r.limit);
      continue;
    }
    // "unlimited", "hard" (the hard limit) or a number; zsh has no "soft".
    rlim_t v;
    if (*r.value == "unlimited") {
      v = RLIM_INFINITY;
    } else if (*r.value == "hard") {
      v = rl.rlim_max;
    } else {
      char* end = nullptr;
      errno = 0;
      unsigned long long n = s::strtoull(r.value->c_str(), &end, 10);
      if (r.value->empty() or *end != '\0' or errno)
        return builtin_error(cmd, "invalid number: " + *r.value);
      v = static_cast<rlim_t>(n * r.limit->unit);
    }
    bool set_hard = hard;
    bool set_soft = soft or not hard;
    if (set_soft and not set_hard and rl.rlim_max != RLIM_INFINITY
        and (v == RLIM_INFINITY or v > rl.rlim_max)) {
      builtin_error(cmd, "value exceeds hard limit");
      rc = 1;
      continue;
    }
    if (set_hard) rl.rlim_max = v;
    if (set_soft) rl.rlim_cur = v;
    // A hard limit below the soft one takes the soft one down with it.
    if (set_hard and not set_soft and v != RLIM_INFINITY
        and (rl.rlim_cur == RLIM_INFINITY or rl.rlim_cur > v))
      rl.rlim_cur = v;
    ctx.child_limits.erase(r.limit->resource);
    if (::setrlimit(r.limit->resource, &rl) != 0) {
      builtin_error(cmd, errno == EPERM ? str("can't raise hard limits") : str(s::strerror(errno)));
      rc = 1;
    }
  }
  s::sort(shown.begin(), shown.end(),
          [](const Limit* a, const Limit* b) { return a->resource < b->resource; });
  for (const Limit* l : shown) {
    struct rlimit rl = table_limit(ctx, l->resource);
    str v = limit_text(hard ? rl.rlim_max : rl.rlim_cur, l->unit);
    if (labelled) s::printf("%-36s%s\n", l->label, v.c_str());
    else          s::printf("%s\n", v.c_str());
  }
  return rc;
}

// umask [-S] [mask]: an octal mask or a symbolic one; -S shows it
// symbolically.  As zsh's bin_umask.
int builtin_umask(vec<str>& args, ExecContext& ctx) {
  (void)ctx;
  strv cmd = args[0];
  OptParse o;
  if (not parse_options(args, "S", "", o)) return 1;
  if (args.size() > o.next + 1) return builtin_error(cmd, "too many arguments");
  mode_t um = ::umask(0777);
  ::umask(um);
  if (o.next >= args.size()) {
    if (o.has('S')) {
      str out;
      for (const char* who = "ugo"; *who; ++who) {
        out += *who;
        out += '=';
        for (const char* what = "rwx"; *what; ++what) {
          if (not (um & 0400)) out += *what;
          um = static_cast<mode_t>(um << 1);
        }
        out += who[1] ? ',' : '\n';
      }
      s::fputs(out.c_str(), stdout);
    } else {
      s::printf("%s%03o\n", (um & 0700) ? "0" : "", static_cast<unsigned>(um));
    }
    return 0;
  }
  const str& spec = args[o.next];
  if (not spec.empty() and s::isdigit(static_cast<unsigned char>(spec[0]))) {
    // An octal number (zstrtol: as many octal digits as there are).
    char* end = nullptr;
    unsigned long v = s::strtoul(spec.c_str(), &end, 8);
    if (*end) return builtin_error(cmd, "bad umask");
    um = static_cast<mode_t>(v);
  } else {
    // u, g, o or a (all by default), an operator, and rwx; clauses
    // separated by commas.
    s::size_t i = 0;
    for (;;) {
      mode_t who = 0;
      for (; i < spec.size() and strv("ugoa").find(spec[i]) != strv::npos; ++i)
        who |= spec[i] == 'u' ? 0700u : spec[i] == 'g' ? 0070u : spec[i] == 'o' ? 0007u : 0777u;
      if (not who) who = 0777;
      char op = i < spec.size() ? spec[i] : '\0';
      if (op != '+' and op != '-' and op != '=') {
        if (op) return builtin_error(cmd, str("bad symbolic mode operator: ") + op);
        return builtin_error(cmd, "bad umask");
      }
      mode_t mask = 0;
      for (++i; i < spec.size() and spec[i] != ','; ++i) {
        char c = spec[i];
        if      (c == 'r') mask |= 0444 & who;
        else if (c == 'w') mask |= 0222 & who;
        else if (c == 'x') mask |= 0111 & who;
        else return builtin_error(cmd, str("bad symbolic mode permission: ") + c);
      }
      if      (op == '+') um &= static_cast<mode_t>(~mask);
      else if (op == '-') um |= mask;
      else                um = static_cast<mode_t>((um | who) & ~mask);
      if (i < spec.size() and spec[i] == ',') ++i;
      else break;
    }
  }
  ::umask(um);
  return 0;
}

namespace {

str minutes_seconds(const struct timeval& tv) {
  double secs = static_cast<double>(tv.tv_sec) + static_cast<double>(tv.tv_usec) / 1e6;
  long m = static_cast<long>(secs / 60);
  char buf[64];
  s::snprintf(buf, sizeof buf, "%ldm%.2fs", m, secs - static_cast<double>(m) * 60);
  return buf;
}

}  // namespace

// times: the user and system time of the shell, then of its children.
int builtin_times(vec<str>& args, ExecContext& ctx) {
  (void)ctx;
  if (args.size() > 1) return builtin_error(args[0], "too many arguments");
  struct rusage self{}, children{};
  ::getrusage(RUSAGE_SELF, &self);
  ::getrusage(RUSAGE_CHILDREN, &children);
  s::printf("%s %s\n%s %s\n", minutes_seconds(self.ru_utime).c_str(),
            minutes_seconds(self.ru_stime).c_str(), minutes_seconds(children.ru_utime).c_str(),
            minutes_seconds(children.ru_stime).c_str());
  return 0;
}

}  // namespace jfsh
