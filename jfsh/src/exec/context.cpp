// Special parameters: the ones whose value the shell computes when they are
// read, as zsh's params.c does with its getfn/setfn pairs.

#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <sys/auxv.h>
#endif

#include <algorithm>
#include <chrono>
#include <memory>
#include <tuple>

#include <jfsh/builtins/math.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/history/history.h>
#include <jfsh/modules/support.h>

namespace jfsh {

void ExecContext::assign_failed(const ShellError& e, bool line) {
  if (not e.message.empty()) zwarn(e);
  if (e.kind == ErrorKind::Warning) return;
  aborting = true;
  abort_line = abort_line or line;
}

// The file name the shell was run by (the path given to exec, not argv[0]:
// `exec -a sh zsh` is still run as zsh), empty when unknown.
static str executable_name() {
  str path;
#if defined(__APPLE__)
  char buf[PATH_MAX];
  s::uint32_t size = sizeof buf;
  if (::_NSGetExecutablePath(buf, &size) == 0) path = buf;
#elif defined(__linux__)
  if (auto p = reinterpret_cast<const char*>(::getauxval(AT_EXECFN))) path = p;
#endif
  return path.substr(path.rfind('/') == str::npos ? 0 : path.rfind('/') + 1);
}

// fd 1's file, or -1s when it is closed.
static s::pair<s::int64_t, s::int64_t> stdout_file() {
  struct stat st{};
  if (::fstat(STDOUT_FILENO, &st) != 0) return {-1, -1};
  return {static_cast<s::int64_t>(st.st_dev), static_cast<s::int64_t>(st.st_ino)};
}

void ExecContext::note_stdout_error(int err) {
  auto [dev, ino] = stdout_file();
  stdout_error = {err, dev, ino};
}

bool ExecContext::stdout_still_failing() const {
  if (not stdout_error.err) return false;
  auto [dev, ino] = stdout_file();
  return dev == stdout_error.dev and ino == stdout_error.ino;
}

AliasTable default_aliases() {
  AliasTable t;
  t.set("run-help", AliasDef{"man", false});
  t.set("which-command", AliasDef{"whence", false});
  return t;
}

namespace {

namespace chr = s::chrono;

// The getter and setter of a special parameter.
struct Handlers {
  func<str()>          get_scalar{};
  func<void(str)>      set_scalar{};
  func<vec<str>()>     get_array{};
  func<void(vec<str>)> set_array{};
  func<double()>       get_float{};
  func<void()>         unset_fn{};
};

// Adds `name` with `flags` and the given handlers.  A value the environment
// gave it goes through its setter, and keeps it exported, unless `import`
// is false (zsh's PM_DONTIMPORT) or it is read-only.  An integer is shown
// in base 10 (`typeset -i10`), as zsh's specials are.  Unset, it stays
// special (zsh's specials aren't PM_REMOVABLE): it reads as unset until
// assigned, which goes through its setter.
void special(ParamTable& params, str name, ParamValue initial, s::uint32_t flags,
             Handlers h, bool import = true) {
  opt<str> env;
  if (auto p = params.lookup(name); p and p->get().is_exported() and p->get().is_set())
    env = p->get().scalar();
  str key = name;
  Param& p   = params.assign(s::move(name), s::move(initial), flags | PM_SPECIAL);
  if (flags & PM_INTEGER) p.base = 10;
  p.handlers = s::make_unique<ParamHandlers>();
  p.handlers->get_scalar = s::move(h.get_scalar);
  p.handlers->set_scalar = s::move(h.set_scalar);
  p.handlers->get_array  = s::move(h.get_array);
  p.handlers->set_array  = s::move(h.set_array);
  p.handlers->get_float  = s::move(h.get_float);
  p.handlers->unset_fn   = s::move(h.unset_fn);
  if (not p.handlers->unset_fn)
    p.handlers->unset_fn = [&params, key] {
      if (auto q = params.lookup_raw(key)) q->get().flags |= PM_UNSET;
    };
  if (env and import and not (flags & PM_READONLY) and p.handlers->set_scalar) {
    p.handlers->set_scalar(flags & PM_INTEGER ? s::to_string(zstrtol(*env, 0, 0).value)
                                              : s::move(*env));
    p.flags |= PM_EXPORTED;
  }
}

s::int64_t to_int(const str& v) {
  return static_cast<s::int64_t>(s::strtoll(v.c_str(), nullptr, 10));
}

// The clock $SECONDS counts from, as zsh's shtimer: whole seconds and
// nanoseconds.  The seconds wrap (unsigned) as zsh's C arithmetic does, so
// SECONDS=9223372036854775807 reads back.
struct SecondsTimer {
  s::uint64_t sec  = 0;
  s::int64_t  nsec = 0;

  static SecondsTimer now() {
    auto ns = chr::duration_cast<chr::nanoseconds>(
        chr::steady_clock::now().time_since_epoch()).count();
    return {static_cast<s::uint64_t>(ns / 1'000'000'000), ns % 1'000'000'000};
  }
  // zsh's intsecondsgetfn: the whole seconds since, rounded down.
  s::int64_t whole() const {
    SecondsTimer t = now();
    return static_cast<s::int64_t>(t.sec - sec) - (t.nsec < nsec ? 1 : 0);
  }
  // floatsecondsgetfn.
  double real() const {
    SecondsTimer t = now();
    return static_cast<double>(static_cast<s::int64_t>(t.sec - sec))
         + static_cast<double>(t.nsec - nsec) / 1e9;
  }
  // intsecondssetfn / floatsecondssetfn: `x` seconds ago.
  void set(s::int64_t x) {
    *this = now();
    sec -= static_cast<s::uint64_t>(x);
  }
  void set(double x) {
    SecondsTimer t = now();
    // (A value past the 64-bit range is held at its end, where C's cast
    // would be undefined.)
    x = s::isnan(x) ? 0.0 : s::clamp(x, -9.2e18, 9.2e18);
    auto whole_x = static_cast<s::int64_t>(x);
    sec  = t.sec - static_cast<s::uint64_t>(whole_x);
    nsec = t.nsec - static_cast<s::int64_t>((x - static_cast<double>(whole_x)) * 1e9);
    if (nsec < 0) {
      nsec += 1'000'000'000;
      --sec;
    } else if (nsec >= 1'000'000'000) {
      nsec -= 1'000'000'000;
      ++sec;
    }
  }
};

}  // namespace

FuncFrame::FuncFrame(ExecContext& c, str name, Frame::Kind kind, str file, s::uint32_t fline)
    : ctx(c) {
  const Frame* prev = ctx.funcstack.empty() ? nullptr : &ctx.funcstack.back();
  str caller = prev ? prev->name : ctx.arg0;
  // A file sourced at the top is called from the file being read, else
  // from the shell, named as zsh names itself (zsh's source()).
  if (kind == Frame::Source and not prev)
    caller = ctx.source_name.empty() ? shell_name() : ctx.source_name;
  if (kind == Frame::Eval) {
    // As zsh's bin_eval: an eval is like a function written in where it is.
    if (not prev or prev->kind == Frame::Source) {
      fline = ctx.lineno;
      file  = caller;
    } else {
      fline = prev->fline + ctx.lineno - (prev->kind == Frame::Eval ? 1 : 0);
      file  = prev->file;
    }
  }
  ctx.funcstack.push_back({s::move(name), caller + ":" + s::to_string(ctx.lineno), s::move(file),
                           ctx.lineno, fline, kind});
}

void install_special_params(ExecContext& ctx) {
  ParamTable& params = ctx.params;

  // zsh's strsetfn and adduserdir: in an interactive shell a parameter
  // found as `~name` (or any under AUTO_NAME_DIRS) keeps its named
  // directory in step; a non-interactive one keeps no such entries.
  params.opts = &ctx.opts;
  // zsh's check_warn_pm: a global made in a function (not in a subshell
  // forked in it) or a parameter of an enclosing scope set, named by the
  // innermost function.
  params.warn_hook = [&ctx](strv name, const char* kind, bool created) {
    if (created and ctx.func_depth <= ctx.fork_func_depth) return;
    for (auto f = ctx.funcstack.rbegin(); f != ctx.funcstack.rend(); ++f) {
      if (f->kind != ExecContext::Frame::Function) continue;
      zwarnf(created ? "%s parameter %.*s created globally in function %s"
                     : "%s parameter %.*s set in enclosing scope in function %s",
             kind, static_cast<int>(name.size()), name.data(), f->name.c_str());
      return;
    }
  };
  params.named_dir_hook = [&ctx](Param& p, const str* value) {
    if (p.flags & PM_SPECIAL) return;
    bool autonamedirs = ctx.opts.get(OPT_AUTONAMEDIRS);
    if (not ctx.opts.interactive() or not ((p.flags & PM_NAMEDDIR) or autonamedirs)) return;
    p.flags |= PM_NAMEDDIR;
    ctx.params.named_dirs().add_user_dir(p.name, value, false, autonamedirs);
  };
  // zsh's subst_string_by_hook: zsh_directory_name, then each function of
  // $zsh_directory_name_functions, until one returns 0 with $reply an
  // array; $? stays as it was (doshfunc's noreturnval).
  params.named_dirs().dynamic = [&ctx](strv how, strv arg) -> opt<vec<str>> {
    auto run = [&](const str& fn) -> opt<vec<str>> {
      auto it = ctx.functions.find(fn);
      if (it == ctx.functions.end() and ctx.autoloads.contains(fn) and ctx.executor
          and ctx.executor->load_autoload(fn))
        it = ctx.functions.find(fn);
      if (it == ctx.functions.end() or not ctx.executor) return s::nullopt;
      ProgRef  body = it->second;
      vec<str> args{fn, str(how), str(arg)};
      int      last_exit  = ctx.last_exit;
      vec<int> pipestatus = ctx.pipestatus;
      int rc = ctx.executor->call_function(body, args);
      ctx.last_exit  = last_exit;
      ctx.pipestatus = s::move(pipestatus);
      auto reply = ctx.params.lookup("reply");
      if (rc != 0 or not reply or not reply->get().is_set() or not reply->get().is_array())
        return s::nullopt;
      return reply->get().array();
    };
    if (auto r = run("zsh_directory_name")) return r;
    auto hooks = ctx.params.lookup("zsh_directory_name_functions");
    if (not hooks or not hooks->get().is_array()) return s::nullopt;
    for (const auto& fn : hooks->get().array())   // (a copy: the function may change it)
      if (auto r = run(fn)) return r;
    return s::nullopt;
  };

  // $SECONDS: seconds since the shell started; assigning sets the count.
  // `typeset -F SECONDS` makes it count fractions of a second.
  auto timer = s::make_shared<SecondsTimer>(SecondsTimer::now());
  special(params, "SECONDS", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [timer] { return s::to_string(timer->whole()); },
    .set_scalar = [timer](str v) {
      if (v.find_first_of(".eEnN") != str::npos) timer->set(s::strtod(v.c_str(), nullptr));
      else                                       timer->set(to_int(v));
    },
    .get_float  = [timer] { return timer->real(); },
  });
  // `local SECONDS` puts the clock back when it ends, not the value, so
  // the count goes on as if the local never was (zsh's setrawseconds).
  // The clocks the locals hid, innermost last: a local keeps its index.
  {
    auto saved = s::make_shared<vec<SecondsTimer>>();
    auto& h = *params.lookup_raw("SECONDS")->get().handlers;
    h.get_raw = [timer, saved] {
      saved->push_back(*timer);
      return ParamValue{static_cast<s::int64_t>(saved->size() - 1)};
    };
    h.set_raw = [timer, saved](const ParamValue& v) {
      auto* i = s::get_if<s::int64_t>(&v);
      if (not i or *i < 0 or static_cast<s::size_t>(*i) >= saved->size()) return;
      *timer = (*saved)[static_cast<s::size_t>(*i)];
      saved->resize(static_cast<s::size_t>(*i));
    };
  }

  // $RANDOM: 0 … 32767; assigning seeds the sequence, so it repeats.  The
  // C library's rand() as zsh's, so a seed gives zsh's numbers, seeded at
  // start from the time (zsh's setupvals).
  {
    auto now = chr::duration_cast<chr::microseconds>(
        chr::system_clock::now().time_since_epoch()).count();
    ::srand(static_cast<unsigned>(now / 1'000'000 + now % 1'000'000));
  }
  special(params, "RANDOM", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [] { return s::to_string(::rand() & 0x7fff); },
    .set_scalar = [](str v) { ::srand(static_cast<unsigned>(to_int(v))); },
  });

  // $0, a special scalar as zsh's argzero: typeset shows and sets it, a
  // local hides it for the function, unset leaves it.
  special(params, "0", str{}, PM_SCALAR, {
    .get_scalar = [&ctx] { return ctx.arg0; },
    .set_scalar = [&ctx](str v) { ctx.arg0 = s::move(v); },
    .unset_fn   = [] {},
  }, /*import=*/false);

  // Read-only, as in zsh (also for `local LINENO`).
  special(params, "LINENO", s::int64_t{0}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] { return s::to_string(ctx.lineno); },
  });

  // $TRY_BLOCK_ERROR / $TRY_BLOCK_INTERRUPT: set for an `always` block;
  // clearing TRY_BLOCK_ERROR there cancels the error (Executor::exec_always).
  special(params, "TRY_BLOCK_ERROR", s::int64_t{-1}, PM_INTEGER, {
    .get_scalar = [&ctx] { return s::to_string(ctx.try_error); },
    .set_scalar = [&ctx](str v) { ctx.try_error = to_int(v); },
  }, /*import=*/false);
  special(params, "TRY_BLOCK_INTERRUPT", s::int64_t{-1}, PM_INTEGER, {
    .get_scalar = [&ctx] { return s::to_string(ctx.try_interrupt); },
    .set_scalar = [&ctx](str v) { ctx.try_interrupt = to_int(v); },
  }, /*import=*/false);

  // $HISTCMD: the history number of the command being run; 0 without
  // history.
  special(params, "HISTCMD", s::int64_t{0}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] {
      return s::to_string(ctx.history ? ctx.history->last_num() : 0u);
    },
  });

  // $HISTSIZE (at least 1) and $SAVEHIST (at least 0), 30 and 0 to start
  // with, as zsh's histsizesetfn and savehistsizesetfn keep them.
  for (auto [name, initial, least] : {s::tuple{"HISTSIZE", 30, 1}, s::tuple{"SAVEHIST", 0, 0}}) {
    auto value = s::make_shared<s::int64_t>(initial);
    special(params, name, s::int64_t{initial}, PM_INTEGER, {
      .get_scalar = [value] { return s::to_string(*value); },
      .set_scalar = [value, least](str v) { *value = s::max<s::int64_t>(to_int(v), least); },
    });
  }

  // zsh's other integers: text assigned to one is evaluated.  One from the
  // environment is only a number (zsh's createparamtable).  ($COLUMNS and
  // $LINES are 0 until a terminal gives them, which the code that lays
  // out for them takes as no size.)
  struct Integer { const char* name; s::int64_t value; s::uint32_t flags; };
  for (auto [name, value, flags] : {
         Integer{"COLUMNS", 0, PM_SPECIAL}, Integer{"LINES", 0, PM_SPECIAL},
         Integer{"FUNCNEST", DEFAULT_FUNC_NEST, PM_SPECIAL},
         Integer{"KEYTIMEOUT", 40, 0}, Integer{"LISTMAX", 100, 0}}) {
    opt<str> env;
    if (auto p = params.lookup(name); p and p->get().is_exported() and p->get().is_set())
      env = p->get().scalar();
    if (env) value = zstrtol(*env, 0, 0).value;
    Param& p = params.assign(name, value, PM_INTEGER | flags | (env ? +PM_EXPORTED : 0));
    if (flags) p.base = 10;
    // (No special of zsh's core: its children get the text until it is
    // assigned.)
    else if (env) params.pin_env(name, *env);
  }

  if (ctx.zsh_params) special(params, "status", s::int64_t{0}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] { return s::to_string(ctx.last_exit); },
  });

  if (ctx.zsh_params) special(params, "ARGC", s::int64_t{0}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] { return s::to_string(ctx.positional.size()); },
  });

  if (ctx.zsh_params) special(params, "pipestatus", vec<str>{}, PM_ARRAY, {
    .get_array = [&ctx] {
      vec<str> out;
      for (int rc : ctx.pipestatus) out.push_back(s::to_string(rc));
      return out;
    },
    .set_array = [&ctx](vec<str> v) {
      ctx.pipestatus.clear();
      for (const auto& e : v) ctx.pipestatus.push_back(static_cast<int>(to_int(e)));
    },
  });

  // $ZSH_SUBSHELL: how many subshells deep the code runs, one more in
  // each forked child (zsh's entersubsh).
  special(params, "ZSH_SUBSHELL", s::int64_t{0}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] { return s::to_string(ctx.zsh_subshell); },
  }, /*import=*/false);
  // $TTYIDLE: seconds since the shell's terminal was last read from (its
  // access time), -1 without one (zsh's ttyidlegetfn).
  special(params, "TTYIDLE", s::int64_t{-1}, PM_INTEGER | PM_READONLY, {
    .get_scalar = [&ctx] {
      struct stat st{};
      int fd = ctx.signals.tty_fd();
      if (fd < 0 or ::fstat(fd, &st) != 0) return str("-1");
      return s::to_string(static_cast<s::int64_t>(s::time(nullptr) - st.st_atime));
    },
  }, /*import=*/false);

  // $PPID is the shell's parent when it started, also in subshells.
  params.assign("PPID", static_cast<s::int64_t>(::getppid()),
                PM_INTEGER | PM_READONLY | PM_SPECIAL | PM_RO_BY_DESIGN);

  // $signals: the signal names by number from 0 (EXIT), then ZERR and
  // DEBUG after the last that has one (Linux's real-time ones don't).
  {
    vec<str> names{"EXIT"};
    for (int sig = 1; sig < SignalTable::zsh_number(SIGZERR); ++sig)
      names.emplace_back(SignalTable::sig_to_name(sig));
    names.emplace_back("ZERR");
    names.emplace_back("DEBUG");
    // A plain array in zsh (`signals=(…)` and `unset signals` work).
    params.assign("signals", s::move(names), PM_ARRAY);
  }

  // $_: the last word of the command before (not taken from the
  // environment).
  special(params, "_", str{}, PM_SCALAR, {
    .get_scalar = [&ctx] { return ctx.underscore; },
    .set_scalar = [&ctx](str v) { ctx.underscore = s::move(v); },
  }, /*import=*/false);

  // $ZSH_EVAL_CONTEXT (and in zsh's emulation its tied $zsh_eval_context):
  // read-only, what runs the code being run.
  special(params, "ZSH_EVAL_CONTEXT", str{}, PM_SCALAR | PM_READONLY, {
    .get_scalar = [&ctx] {
      str out;
      for (strv c : ctx.eval_context) {
        if (not out.empty()) out += ':';
        out += c;
      }
      return out;
    },
  }, /*import=*/false);
  if (ctx.zsh_params) {
    special(params, "zsh_eval_context", vec<str>{}, PM_ARRAY | PM_READONLY, {
      .get_array = [&ctx] { return vec<str>(ctx.eval_context.begin(), ctx.eval_context.end()); },
    }, /*import=*/false);
    params.tie_names("ZSH_EVAL_CONTEXT", "zsh_eval_context");
  }

  // $argv is the positional parameters.
  // (Unset, it empties them too.)
  if (ctx.zsh_params) special(params, "argv", vec<str>{}, PM_ARRAY, {
    .get_array = [&ctx] { return ctx.positional; },
    .set_array = [&ctx](vec<str> v) { ctx.positional = s::move(v); },
    .unset_fn  = [&ctx] {
      ctx.positional.clear();
      if (auto q = ctx.params.lookup_raw("argv")) q->get().flags |= PM_UNSET;
    },
  });

  special(params, "OPTIND", s::int64_t{1}, PM_INTEGER, {
    .get_scalar = [&ctx] { return s::to_string(ctx.optind); },
    .set_scalar = [&ctx](str v) { ctx.optind = to_int(v); },
  }, /*import=*/false);
  special(params, "OPTARG", str{}, PM_SCALAR, {
    .get_scalar = [&ctx] { return ctx.optarg; },
    .set_scalar = [&ctx](str v) { ctx.optarg = s::move(v); },
  });

  // Who and where: read when used, as zsh's are.  Assigning one changes
  // the process's ID; a failure is zsh's zerr (the line ends).  None is
  // taken from the environment (PM_DONTIMPORT), nor exported.
  // Unset, one stays special: an assignment still calls its setter.
  auto id_setter = [&ctx](int (*set)(id_t), const char* what, const char* name) {
    return [&ctx, set, what, name](str v) {
      if (set(static_cast<id_t>(s::strtoll(v.c_str(), nullptr, 10))) == 0) {
        if (auto p = ctx.params.lookup_raw(name)) p->get().flags &= ~PM_UNSET;
        return;
      }
      zwarnf("failed to change %s: %s", what, errno_text(errno).c_str());
      // As a failed autoload's zerr: the command fails with 1, and `(( ))`
      // takes the error back (status 2) and goes on.
      ++ctx.params.lookup_failures;
      ctx.raise_lookup_error();
    };
  };
  auto set_uid  = [](id_t id) { return ::setuid(static_cast<uid_t>(id)); };
  auto set_euid = [](id_t id) { return ::seteuid(static_cast<uid_t>(id)); };
  auto set_gid  = [](id_t id) { return ::setgid(static_cast<gid_t>(id)); };
  auto set_egid = [](id_t id) { return ::setegid(static_cast<gid_t>(id)); };
  special(params, "UID", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [] { return s::to_string(::getuid()); },
    .set_scalar = id_setter(set_uid, "user ID", "UID"),
  }, /*import=*/false);
  params.lookup_raw("UID")->get().handlers->unset_fn = [&params] {
    if (auto p = params.lookup_raw("UID")) p->get().flags |= PM_UNSET;
  };
  special(params, "EUID", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [] { return s::to_string(::geteuid()); },
    .set_scalar = id_setter(set_euid, "effective user ID", "EUID"),
  }, /*import=*/false);
  params.lookup_raw("EUID")->get().handlers->unset_fn = [&params] {
    if (auto p = params.lookup_raw("EUID")) p->get().flags |= PM_UNSET;
  };
  special(params, "GID", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [] { return s::to_string(::getgid()); },
    .set_scalar = id_setter(set_gid, "group ID", "GID"),
  }, /*import=*/false);
  params.lookup_raw("GID")->get().handlers->unset_fn = [&params] {
    if (auto p = params.lookup_raw("GID")) p->get().flags |= PM_UNSET;
  };
  special(params, "EGID", s::int64_t{0}, PM_INTEGER, {
    .get_scalar = [] { return s::to_string(::getegid()); },
    .set_scalar = id_setter(set_egid, "effective group ID", "EGID"),
  }, /*import=*/false);
  params.lookup_raw("EGID")->get().handlers->unset_fn = [&params] {
    if (auto p = params.lookup_raw("EGID")) p->get().flags |= PM_UNSET;
  };
  // Assigning a user's name becomes that user (zsh's usernamesetfn: its
  // groups, then its group and user IDs); a failure is only told.
  special(params, "USERNAME", str{}, PM_SCALAR, {
    .get_scalar = [] {
      struct passwd* pw = ::getpwuid(::getuid());
      return pw and pw->pw_name ? str(pw->pw_name) : str{};
    },
    .set_scalar = [](str v) {
      struct passwd* pw = v.empty() ? nullptr : ::getpwnam(v.c_str());
      if (not pw or pw->pw_uid == ::getuid()) return;
      // (What initgroups returns zsh doesn't look at.)
      (void)init_groups(v.c_str(), pw->pw_gid);
      if (::setgid(pw->pw_gid) != 0)
        zwarnf("failed to change group ID: %s", errno_text(errno).c_str());
      else if (::setuid(pw->pw_uid) != 0)
        zwarnf("failed to change user ID: %s", errno_text(errno).c_str());
    },
  }, /*import=*/false);
  // $LOGNAME, when the environment has none, as zsh sets it: the login
  // name, else the user's name (a slow getpwuid, which the first saves).
  if (auto l = params.lookup("LOGNAME"); not l or not l->get().is_set()) {
    const char* login = ::getlogin();
    str name = login ? str(login) : str{};
    if (name.empty())
      if (struct passwd* pw = ::getpwuid(::getuid()); pw and pw->pw_name) name = pw->pw_name;
    params.assign("LOGNAME", s::move(name), PM_SCALAR | PM_EXPORTED);
  }
  // The version of zsh whose behaviour jfsh follows, for the functions
  // that check it (compinit, is-at-least).
  params.assign("ZSH_VERSION", str("5.9"));
  params.assign("ZSH_PATCHLEVEL", str("zsh-5.9-0-g73d3173"));
  {
    str name = ctx.arg0.substr(ctx.arg0.rfind('/') == str::npos ? 0 : ctx.arg0.rfind('/') + 1);
    if (not name.empty() and name[0] == '-') name.erase(0, 1);
    params.assign("ZSH_NAME", name.empty() ? str("jfsh") : name);
    // Run as zsh, by either name, it calls itself zsh, as zsh always
    // does (its scriptname for -c).
    set_shell_name(name == "zsh" or executable_name() == "zsh" ? "zsh" : name);
  }
  char host[256] = {};
  if (::gethostname(host, sizeof host - 1) == 0) params.assign("HOST", str(host));
  // $TTY: zsh's ttystrname from init_io, the terminal standard input
  // names, else standard output's when it is read-write, else /dev/tty's;
  // empty without one.  (powerlevel10k's instant prompt stats it.)
  {
    auto rdwr = [](int fd) { return (::fcntl(fd, F_GETFL, 0) & O_ACCMODE) == O_RDWR; };
    str tty;
    if (::isatty(STDIN_FILENO)) {
      const char* name = ::ttyname(STDIN_FILENO);
      tty = name ? str(name) : str("/dev/tty");
    } else if (::isatty(STDOUT_FILENO) and rdwr(STDOUT_FILENO)) {
      const char* name = ::ttyname(STDOUT_FILENO);
      tty = name ? str(name) : str("/dev/tty");
    } else if (int fd = ::open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC); fd >= 0) {
      const char* name = ::ttyname(fd);
      tty = name ? str(name) : str("/dev/tty");
      ::close(fd);
    }
    params.assign("TTY", s::move(tty));
  }
  // $OSTYPE and friends from uname, in the form configure gives zsh
  // (`darwin26.0`, `linux-gnu`).
  struct utsname u{};
  if (::uname(&u) == 0) {
    str sys = u.sysname;
    for (char& c : sys) c = static_cast<char>(s::tolower(static_cast<unsigned char>(c)));
    str rel = u.release;
    if (auto dot = rel.find('.'); dot != str::npos) rel = rel.substr(0, rel.find('.', dot + 1));
    str ostype = sys == "linux" ? str("linux-gnu") : sys + rel;
    if (not params.lookup("OSTYPE"))   params.assign("OSTYPE", ostype);
    if (not params.lookup("MACHTYPE")) params.assign("MACHTYPE", str(u.machine));
    if (not params.lookup("CPUTYPE"))  params.assign("CPUTYPE", str(u.machine));
    // (As zsh's config.guess has it: `pc' is the x86 one's.)
    strv cpu = u.machine;
    if (not params.lookup("VENDOR"))
      params.assign("VENDOR", str(sys == "darwin" ? "apple"
                                  : cpu == "x86_64" or cpu == "i686" ? "pc" : "unknown"));
  }

  // The prompts as zsh's setupvals starts them (the environment's win):
  // none for a shell that isn't interactive; sh's and ksh's `$ ` (`# `
  // for root); else zsh's own.  xtrace's prefix, PS4, likewise; unset,
  // a prompt is empty.
  auto emu = ctx.opts.emulation();
  bool sh_like = emu == OptionState::Emulation::SH or emu == OptionState::Emulation::KSH;
  str ps1 = "%m%# ", ps2 = "%_> ";
  if (not ctx.opts.get(OPT_INTERACTIVE)) ps1 = ps2 = "";
  else if (sh_like) ps1 = ::geteuid() == 0 ? "# " : "$ ", ps2 = "> ";
  if (not params.lookup("PS1")) params.assign("PS1", ps1);
  if (not params.lookup("PS2")) params.assign("PS2", ps2);
  // (Under PRIVILEGED $PS4 isn't taken from the environment either:
  // zsh's PM_DONTIMPORT_SUID.)
  if (not params.lookup("PS4") or ctx.opts.get(OPT_PRIVILEGED))
    params.assign("PS4", str(sh_like ? "+ " : "+%N:%i> "), PM_SCALAR);
  // $IFS isn't taken from the environment: zsh's has a NUL too, sh's and
  // ksh's not (setupvals).
  params.assign("IFS", sh_like ? str(" \t\n") : str(" \t\n\0", 4), PM_SCALAR);
  // select's prompt and the spelling correction's, as zsh's setupvals.
  if (not params.lookup("PS3"))     params.assign("PS3", str("?# "));
  if (not params.lookup("SPROMPT"))
    params.assign("SPROMPT", shell_name() + ": correct '%R' to '%r' [nyae]? ");
  // zsh's prompt strings are special parameters ($parameters says so);
  // the right prompts exist from the start, unset.
  for (const char* name : {"RPS1", "RPS2"})
    if (not params.lookup(name)) params.assign(name, str{}, PM_SCALAR | PM_UNSET);
  for (const char* name : {"PS1", "PS2", "PS3", "PS4", "SPROMPT", "RPS1", "RPS2"})
    if (auto p = params.lookup(name)) p->get().flags |= PM_SPECIAL;
  // $PROMPT, $PROMPT2, … are other names for $PS1, $PS2, … (all but the
  // right prompts' only in zsh's emulation).
  static constexpr s::pair<const char*, const char*> PROMPT_NAMES[] = {
    {"RPROMPT", "RPS1"}, {"RPROMPT2", "RPS2"}, {"PROMPT", "PS1"}, {"prompt", "PS1"},
    {"PROMPT2", "PS2"}, {"PROMPT3", "PS3"}, {"PROMPT4", "PS4"},
  };
  for (s::size_t k = 0; k < (ctx.zsh_params ? s::size(PROMPT_NAMES) : 2); ++k) {
    auto [alias, name] = PROMPT_NAMES[k];
    str target = name;
    // The names share one string (zsh's IPDEF7), each with its own unset
    // flag: writing through PROMPT leaves an unset PS1 unset.  (The other
    // names' environment entries: ParamTable::share_string.)
    auto write = [&params, target](str v) {
      auto p = params.lookup(target);
      if (not p) {
        params.assign(target, s::move(v), PM_SCALAR | PM_SPECIAL).flags |= PM_UNSET;
        return;
      }
      p->get().value = s::move(v);
    };
    special(params, alias, str{}, PM_SCALAR, {
      .get_scalar = [&params, target] {
        auto p = params.lookup(target);
        return p ? p->get().scalar() : str{};
      },
      .set_scalar = [&params, write, alias](str v) {
        write(s::move(v));
        if (auto p = params.lookup(alias)) p->get().flags &= ~PM_UNSET;
      },
    });
    // Set as the string is at the start (RPROMPT, like RPS1, is unset).
    // (A value the environment gave the name has set it.)
    auto t = params.lookup(target);
    auto self = params.lookup(alias);
    if ((not t or not t->get().is_set()) and not (self->get().flags & PM_EXPORTED))
      self->get().flags |= PM_UNSET;
    // Unsetting it empties the string, and only this name is unset; a
    // name already unset is left alone.
    params.lookup(alias)->get().handlers->unset_fn = [&params, write, alias] {
      auto p = params.lookup(alias);
      if (not p or not p->get().is_set()) return;
      write(str{});
      p->get().flags |= PM_UNSET;
    };
  }
  if (ctx.zsh_params) {
    params.share_string({"PS1", "PROMPT", "prompt"}, "PS1");
    params.share_string({"PS2", "PROMPT2"}, "PS2");
    params.share_string({"PS3", "PROMPT3"}, "PS3");
    params.share_string({"PS4", "PROMPT4"}, "PS4");
  }
  params.share_string({"RPS1", "RPROMPT"}, "RPS1");
  params.share_string({"RPS2", "RPROMPT2"}, "RPS2");
  // The history characters, under either name (zsh's histchars and
  // HISTCHARS): one value, kept in histchars' own, each name with its own
  // unset flag.  Setting takes at most three ASCII characters (else a
  // warning and no change); unsetting brings back the defaults.  Neither
  // is taken from the environment (zsh's PM_DONTIMPORT).
  {
    str initial = "!^#";
    auto store = [&params](str v) {
      for (char c : v)
        if (static_cast<unsigned char>(c) >= 0x80) {
          zwarn("HISTCHARS can only contain ASCII characters");
          return;
        }
      params.note_histchars();
      if (auto q = params.lookup("histchars")) q->get().value = v.substr(0, 3);
    };
    auto value = [&params] {
      auto q = params.lookup("histchars");
      return q ? q->get().scalar() : str("!^#");
    };
    for (const char* name : {"histchars", "HISTCHARS"}) {
      if (not ctx.zsh_params and name == strv("HISTCHARS")) continue;
      str self = name;
      special(params, self, str(name == strv("histchars") ? initial : str{}), PM_SCALAR, {
        .get_scalar = value,
        .set_scalar = [&params, store, self](str v) {
          store(s::move(v));
          if (auto q = params.lookup(self)) q->get().flags &= ~PM_UNSET;
        },
      }, false);
      // (Only a set one: zsh's unsetparam_pm skips an unset parameter.)
      params.lookup(self)->get().handlers->unset_fn = [&params, self] {
        if (auto q = params.lookup(self); q and not q->get().is_set()) return;
        params.note_histchars();
        if (auto q = params.lookup("histchars")) q->get().value = str("!^#");
        if (auto q = params.lookup(self)) q->get().flags |= PM_UNSET;
      };
    }
    store(initial);
    // (Each name's environment entry changes only when it is assigned.)
    if (ctx.zsh_params) params.share_string({"histchars", "HISTCHARS"}, "histchars");
  }
  // What a command of nothing but redirections runs, and where `=(…)`
  // puts its files, as zsh starts them.
  if (not params.lookup("NULLCMD"))     params.assign("NULLCMD", str("cat"));
  if (not params.lookup("READNULLCMD")) params.assign("READNULLCMD", str("more"));
  if (not params.lookup("TMPPREFIX"))   params.assign("TMPPREFIX", str("/tmp/zsh"));
  // What `time` prints (zsh's DEFAULT_TIMEFMT).
  if (not params.lookup("TIMEFMT"))
    params.assign("TIMEFMT", str("%J  %U user %S system %P cpu %*E total"));
}

}  // namespace jfsh
