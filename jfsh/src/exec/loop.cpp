// run_sh_startup_files and the sh/ksh rules of zdotdir are derived from
// zsh 5.9's run_init_scripts and sourcehome in Src/init.c.  zsh's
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

// What the shell does around the commands it reads: startup and logout
// files, and the hooks run before each prompt and each command line.

#include <jfsh/exec/loop.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#elif defined(__linux__)
#include <sys/auxv.h>
#endif

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/subst.h>
#include <jfsh/parser/parser.h>

namespace jfsh {

namespace {

str param(ExecContext& ctx, strv name) {
  auto p = ctx.params.lookup(name);
  return (p and p->get().is_set()) ? p->get().scalar() : str{};
}

// The directory of the user's startup files: $ZDOTDIR when it is set (even
// to nothing), else $HOME, else the home directory in the password file
// (zsh's sourcehome and its `home`).  Under sh and ksh emulation it is
// $HOME alone.
opt<str> zdotdir(ExecContext& ctx) {
  auto emu = ctx.opts.emulation();
  bool sh_like = emu == OptionState::Emulation::SH or emu == OptionState::Emulation::KSH;
  for (strv name : {strv("ZDOTDIR"), strv("HOME")}) {
    if (sh_like and name == "ZDOTDIR") continue;
    if (auto p = ctx.params.lookup(name); p and p->get().is_set()) return p->get().scalar();
  }
  if (sh_like) return s::nullopt;
  if (struct passwd* pw = ::getpwuid(::getuid()); pw and pw->pw_dir) return str(pw->pw_dir);
  return s::nullopt;
}

// Sources `path` when it can be read, or when there is a `path.zwc`
// (zsh's source() tries try_source_file first): a missing startup file is
// no error.  Returns false once the shell is exiting.
bool source_if_exists(Executor& ex, const str& path) {
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) {
    if (::stat((path + ".zwc").c_str(), &st) != 0) return true;
  } else if (S_ISDIR(st.st_mode)) {
    return true;
  }
  ex.source_file(path, {}, path, /*startup=*/true);
  return not ex.context().exiting;
}

struct Startup {
  Executor&            ex;
  const StartupConfig& cfg;
  // `exit` in a logout file ends that file only; its status is the shell's.
  bool                 logout = false;

  ExecContext& ctx() { return ex.context(); }
  bool rcs()         { return ctx().opts.get(OPT_RCS); }
  // False when the file exited the shell.
  bool read(const str& path) {
    bool going_on = source_if_exists(ex, path);
    if (not logout) return going_on;
    ctx().exiting = false;
    return true;
  }

  // zsh's system directory: /etc/zsh (Debian and others) when there is
  // one, else /etc (macOS, the BSDs, zsh's default build).
  str zsh_dir() {
    if (not cfg.zsh_sysconfdir.empty()) return cfg.zsh_sysconfdir;
    struct stat st{};
    return ::stat("/etc/zsh", &st) == 0 and S_ISDIR(st.st_mode) ? "/etc/zsh" : "/etc";
  }
  // zshenv and jfshenv: read even with NO_RCS (or PRIVILEGED), as zsh
  // reads /etc/zshenv.
  bool env() {
    if (cfg.zsh_compat and not read(zsh_dir() + "/zshenv")) return false;
    return read(cfg.sysconfdir + "/jfshenv");
  }
  bool system(strv name, strv zsh_name) {
    auto global = [&] { return rcs() and ctx().opts.get(OPT_GLOBALRCS); };
    if (cfg.zsh_compat and global() and not read(zsh_dir() + "/" + str(zsh_name))) return false;
    if (not global()) return true;
    return read(cfg.sysconfdir + "/" + str(name));
  }
  // The user's own files: not under PRIVILEGED (zsh's run_init_scripts).
  bool user(strv name, strv zsh_name) {
    auto mine = [&] { return rcs() and not ctx().opts.get(OPT_PRIVILEGED); };
    if (cfg.zsh_compat and mine())
      if (auto dir = zdotdir(ctx()); dir and not read(*dir + "/" + str(zsh_name))) return false;
    if (not mine()) return true;
    if (auto dir = zdotdir(ctx())) return read(*dir + "/" + str(name));
    return true;
  }
};

// The functions a hook calls: `name` itself, then those in ${name}_functions.
vec<str> hook_functions(ExecContext& ctx, strv name) {
  vec<str> out;
  out.emplace_back(name);
  if (auto p = ctx.params.lookup(str(name) + "_functions"); p and p->get().is_set())
    for (auto& f : p->get().is_array() ? p->get().array() : vec<str>{p->get().scalar()})
      if (not f.empty()) out.push_back(s::move(f));
  return out;
}

// Keeps $? and $pipestatus across a hook.
struct KeepStatus {
  ExecContext& ctx;
  int          rc;
  vec<int>     pipestatus;
  explicit KeepStatus(ExecContext& c) : ctx(c), rc(c.last_exit), pipestatus(c.pipestatus) {}
  ~KeepStatus() {
    ctx.last_exit  = rc;
    ctx.pipestatus = s::move(pipestatus);
  }
};

// zsh's ispwd: `path` is absolute, names the current directory, and has no
// `.` or `..` element.
bool is_pwd(const str& path) {
  if (path.empty() or path[0] != '/') return false;
  struct stat here{}, there{};
  if (::stat(".", &here) != 0 or ::stat(path.c_str(), &there) != 0) return false;
  if (here.st_dev != there.st_dev or here.st_ino != there.st_ino) return false;
  for (s::size_t i = 0; i < path.size();) {
    s::size_t end = path.find('/', i);
    if (end == str::npos) end = path.size();
    strv elem = strv(path).substr(i, end - i);
    if (elem == "." or elem == "..") return false;
    i = end + 1;
  }
  return true;
}

constexpr s::pair<strv, strv> TIED_SPECIALS[] = {
  {"PATH", "path"}, {"FPATH", "fpath"}, {"CDPATH", "cdpath"}, {"MANPATH", "manpath"},
  {"MAILPATH", "mailpath"}, {"FIGNORE", "fignore"}, {"PSVAR", "psvar"},
  {"MODULE_PATH", "module_path"},
};

s::int64_t int_param(ExecContext& ctx, strv name, s::int64_t def) {
  auto p = ctx.params.lookup(name);
  if (not p or not p->get().is_set()) return def;
  const Param& q = p->get();
  if (q.is_integer()) return q.integer();
  str v = q.scalar();
  if (v.empty()) return def;
  return static_cast<s::int64_t>(s::strtoll(v.c_str(), nullptr, 10));
}

// zsh's checkmailpath: each `file` or `file?message` of `entries`.  New
// mail is a file written since it was last read and since the last check;
// a directory's files are checked in turn.  The message is expanded with $_
// set to the file.
void check_mail_files(Executor& ex, const vec<str>& entries) {
  ExecContext& ctx = ex.context();
  for (const auto& entry : entries) {
    auto q = entry.find('?');
    str file = entry.substr(0, q);
    if (file.empty()) {
      zwarnf("empty MAILPATH component: %s", entry.c_str());
      continue;
    }
    struct stat st{};
    if (::stat(file.c_str(), &st) != 0) {
      if (errno != ENOENT) zwarnf("%s: %s", s::strerror(errno), file.c_str());
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      vec<str> inside;
      if (DIR* dir = ::opendir(file.c_str())) {
        while (struct dirent* d = ::readdir(dir)) {
          strv name = d->d_name;
          if (name == "." or name == "..") continue;
          inside.push_back(file + "/" + str(name) + (q != str::npos ? entry.substr(q) : str{}));
        }
        ::closedir(dir);
      }
      check_mail_files(ex, inside);
      continue;
    }
    if (st.st_size != 0 and st.st_atime <= st.st_mtime and st.st_mtime >= ctx.loop.last_mailcheck) {
      if (q == str::npos) {
        s::fputs("You have new mail.\n", stderr);
      } else {
        str saved = s::exchange(ctx.underscore, file);
        Expander expander{ex, ctx};
        expander.no_process_substitution();
        if (auto m = expander.scalar(entry.substr(q + 1))) s::fprintf(stderr, "%s\n", m->c_str());
        ctx.underscore = s::move(saved);
      }
    }
    if (ctx.opts.get(OPT_MAILWARNING) and st.st_atime > st.st_mtime
        and st.st_atime > ctx.loop.last_mailcheck and st.st_size != 0)
      s::fprintf(stderr, "The mail in %s has been read.\n", file.c_str());
  }
}

// The program this process runs, as the kernel has it: no symlink on the
// way there, and nothing of argv[0], which is the caller's to choose and
// may be `-jfsh`.  Empty when it can't tell (no /proc), and when the
// process has rights its user hasn't (set-uid, set-gid, file capabilities):
// that user could have linked the program under a prefix of their own.
str program_path() {
  // (issetugid() is false for a set-gid program of one of the user's groups.)
  if (::geteuid() != ::getuid() or ::getegid() != ::getgid()) return {};
  char buf[PATH_MAX];
#if defined(__APPLE__)
  if (::issetugid()) return {};
  int len = ::proc_pidpath(::getpid(), buf, sizeof buf);
#elif defined(__linux__)
  if (::getauxval(AT_SECURE)) return {};
  ssize_t len = ::readlink("/proc/self/exe", buf, sizeof buf);
#else
  int len = 0;
#endif
  return len > 0 ? str(buf, static_cast<s::size_t>(len)) : str{};
}

// An install directory of the build's: under the prefix unless absolute.
str below(strv prefix, strv dir) {
  return dir.starts_with('/') ? str(dir) : str(prefix) + "/" + str(dir);
}

// Where jfsh is installed: PREFIX of the PREFIX/bin/jfsh running when the
// function library is there with it, else the one configured.  Sets
// `build_tree` when it runs from its build tree instead (so do the tests).
str install_prefix(bool& build_tree) {
  constexpr strv BUILD = JFSH_BUILD_DIR, BIN = "/bin";
  str path = program_path();
  path.resize(path.empty() ? 0 : path.rfind('/'));
  if (path.ends_with(BIN)) {
    str prefix = path.substr(0, path.size() - BIN.size());
    struct stat st{};
    if (::stat(below(prefix, JFSH_FUNCTIONS_DIR).c_str(), &st) == 0) return prefix;
  }
  build_tree = path.starts_with(BUILD)
           and (path.size() == BUILD.size() or path[BUILD.size()] == '/');
  return JFSH_PREFIX;
}

}  // namespace

void init_shell_params(ExecContext& ctx) {
  auto& params = ctx.params;
  auto exported = [&](str name, str value) {
    params.assign(s::move(name), s::move(value), PM_SCALAR | PM_EXPORTED);
  };
  // $SHLVL is an integer, shown in base 10 as zsh's special is; unset,
  // it stays (`unset SHLVL; SHLVL=2` exports it again).
  str lvl = param(ctx, "SHLVL");
  Param& shlvl = params.assign("SHLVL",
      s::int64_t{(lvl.empty() ? 0 : s::strtoll(lvl.c_str(), nullptr, 10)) + 1},
      PM_INTEGER | PM_EXPORTED | PM_SPECIAL);
  shlvl.base = 10;

  // The shell's own directory (ParamTable::pwd, which $PWD is set from)
  // keeps the path the user took (through symlinks): the home
  // directory, else the environment's $PWD, when it names this directory
  // (zsh's ispwd); else the real path.  $OLDPWD starts the same, whatever
  // the environment says.  (zsh takes the home directory from the password
  // file; $HOME, which is that as a rule, saves a slow getpwuid here.)
  str pwd;
  str home = param(ctx, "HOME");
  // In zsh's emulation $HOME is always set, from the password file when
  // the environment has none (exported, as zsh's addenv); an `sh` takes it
  // from the environment only (createparamtable).
  if (auto h = params.lookup("HOME"); ctx.zsh_params and (not h or not h->get().is_set())) {
    struct passwd* pw = ::getpwuid(::getuid());
    home = pw and pw->pw_dir ? str(pw->pw_dir) : str("/");
    params.assign("HOME", home, PM_SCALAR | PM_EXPORTED);
  } else if (not h or not h->get().is_set()) {
    params.no_home();   // cd alone: `HOME not set`
  }
  if (home.empty() and ctx.zsh_params)
    if (struct passwd* pw = ::getpwuid(::getuid()); pw and pw->pw_dir) home = pw->pw_dir;
  if (is_pwd(home)) {
    pwd = s::move(home);
  } else if (str env = param(ctx, "PWD"); is_pwd(env)) {
    pwd = s::move(env);
  } else {
    char buf[PATH_MAX];
    pwd = ::getcwd(buf, sizeof buf) ? str(buf) : str(".");
  }
  exported("PWD", pwd);
  exported("OLDPWD", pwd);
  ctx.oldpwd = pwd;
  params.set_pwd(s::move(pwd));
  // Mail is new when written after the shell started.
  ctx.loop.last_mailcheck = s::time(nullptr);
  if (auto m = params.lookup("MAILCHECK"); not m or not m->get().is_set())
    params.assign("MAILCHECK", s::int64_t{60}, PM_INTEGER);

  // zsh's tied specials; an environment value goes into the array, except
  // for $MODULE_PATH (zsh's PM_DONTIMPORT), which starts as jfsh's module
  // directory.
  for (auto [scalar, array] : TIED_SPECIALS) {
    auto p = params.lookup(scalar);
    bool set = p and p->get().is_set() and scalar != "MODULE_PATH";
    str text = set ? p->get().scalar() : str{};
    s::uint32_t flags = set ? p->get().flags & PM_EXPORTED : 0;
    // An `sh` or `ksh` has the scalars alone, set even when empty (and no
    // $MANPATH).
    if (not ctx.zsh_params) {
      if (scalar == "MANPATH") continue;
      params.assign(str(scalar), s::move(text), PM_SCALAR | PM_SPECIAL | flags);
      continue;
    }
    params.assign(str(array), vec<str>{}, PM_ARRAY | PM_SPECIAL);
    Param& sp = params.assign(str(scalar), str{}, PM_SCALAR | PM_SPECIAL | flags);
    params.tie(sp, str(array), ':');
    if (set) sp.handlers->set_scalar(text);
  }
  auto set_list = [&](str array, str scalar, vec<str> dirs) {
    if (ctx.zsh_params) {
      (void)params.set_array(array, s::move(dirs));
      return;
    }
    str text;
    for (const auto& d : dirs) text += (text.empty() ? "" : ":") + d;
    (void)params.set_scalar(scalar, s::move(text));
  };
  bool build_tree = false;
  str prefix = install_prefix(build_tree);
  if (*JFSH_MODULE_DIR) set_list("module_path", "MODULE_PATH", {below(prefix, JFSH_MODULE_DIR)});
  if (param(ctx, "FPATH").empty()) {
    vec<str> fpath;
    if (*JFSH_SITE_FUNCTIONS_DIR) fpath.push_back(below(prefix, JFSH_SITE_FUNCTIONS_DIR));
    if (build_tree)               fpath.emplace_back(JFSH_SOURCE_FUNCTIONS_DIR);
    else if (*JFSH_FUNCTIONS_DIR) fpath.push_back(below(prefix, JFSH_FUNCTIONS_DIR));
    set_list("fpath", "FPATH", s::move(fpath));
  }
}

// zsh's run_init_scripts under sh or ksh emulation: a login shell reads
// SYSCONFDIR/profile and ~/.profile, an interactive one the file $ENV
// names (expanded, quietly); a privileged one SYSCONFDIR/suid_profile
// instead of the user's.  NO_RCS doesn't stop them.  True when $ENV
// failed to expand: that error is still pending (zsh's noerrs hides only
// its message).
bool run_sh_startup_files(Executor& ex, const StartupConfig& cfg) {
  auto& ctx = ex.context();
  auto& o   = ctx.opts;
  if (o.login() and not source_if_exists(ex, cfg.sysconfdir + "/profile")) return false;
  if (o.get(OPT_PRIVILEGED)) {
    source_if_exists(ex, cfg.sysconfdir + "/suid_profile");
    return false;
  }
  if (o.login())
    if (auto home = zdotdir(ctx); home and not source_if_exists(ex, *home + "/.profile"))
      return false;
  if (not o.interactive()) return false;
  auto env = ctx.params.lookup("ENV");
  if (not env or not env->get().is_set()) return false;
  Expander expander{ex, ctx};
  auto file = expander.heredoc(env->get().scalar());   // zsh's parsestr and singsub
  ctx.aborting = false;
  if (not file) return true;
  source_if_exists(ex, *file);
  return false;
}

bool run_startup_files(Executor& ex, const StartupConfig& cfg) {
  Startup st{ex, cfg};
  auto& ctx = ex.context();
  auto& o   = ctx.opts;
  ctx.in_startup = true;
  auto emu = o.emulation();
  if (emu == OptionState::Emulation::SH or emu == OptionState::Emulation::KSH) {
    bool failed = run_sh_startup_files(ex, cfg);
    ctx.in_startup = false;
    return failed;
  }
  [&] {
    if (not st.env()) return;
    if (not st.user(".jfshenv", ".zshenv")) return;
    if (o.login()) {
      if (not st.system("jfsh_profile", "zprofile")) return;
      if (not st.user(".jfsh_profile", ".zprofile")) return;
    }
    if (o.interactive()) {
      if (not st.system("jfshrc", "zshrc")) return;
      if (not st.user(".jfshrc", ".zshrc")) return;
    }
    if (o.login()) {
      if (not st.system("jfsh_login", "zlogin")) return;
      st.user(".jfsh_login", ".zlogin");
    }
  }();
  ctx.in_startup = false;
  return false;
}

void run_logout_files(Executor& ex, const StartupConfig& cfg) {
  ExecContext& ctx = ex.context();
  // zsh's zexit: only an interactive login shell with RCS reads them.
  if (not ctx.opts.login() or not ctx.opts.interactive() or not ctx.opts.get(OPT_RCS)) return;
  Startup st{ex, cfg, true};
  ctx.exiting = false;
  st.user(".jfsh_logout", ".zlogout");
  st.system("jfsh_logout", "zlogout");
}

namespace {

// What a hook's functions did: whether any ran, and the first status that
// isn't 0 (zsh's callhookfunc and its retval).
struct HookResult {
  int  status = 0;
  bool ran    = false;
};

HookResult call_hooks(Executor& ex, strv name, const vec<str>& args) {
  ExecContext& ctx = ex.context();
  KeepStatus keep{ctx};
  HookResult r;
  for (const auto& fn : hook_functions(ctx, name)) {
    auto it = ctx.functions.find(fn);
    if (it == ctx.functions.end() and ctx.autoloads.count(fn) and ex.load_autoload(fn))
      it = ctx.functions.find(fn);
    if (it == ctx.functions.end()) continue;
    ProgRef body = it->second;   // the hook may redefine itself
    vec<str> argv{fn};
    argv.insert(argv.end(), args.begin(), args.end());
    int rc = ex.call_function(body, argv);
    // Each function starts with the status the hook did (doshfunc's
    // noreturnval): powerlevel10k's _p9k_precmd reads $? after
    // _p9k_do_nothing.
    ctx.last_exit  = keep.rc;
    ctx.pipestatus = keep.pipestatus;
    if (r.status == 0) r.status = rc;
    r.ran = true;
    if (ctx.exiting) break;
  }
  return r;
}

}  // namespace

bool run_hook(Executor& ex, strv name, const vec<str>& args) {
  return call_hooks(ex, name, args).ran;
}

int add_history_hook(Executor& ex, const str& line) {
  // zsh's hend: callhookfunc with the line read (its newline too); an
  // error in a hook doesn't stop the line (a hard one, `${x?}`, does:
  // ctx.hard_error is left for the caller).
  ExecContext& ctx = ex.context();
  bool aborting = ctx.aborting;
  int status = call_hooks(ex, "zshaddhistory", {line}).status;
  ctx.aborting = aborting or ctx.hard_error;
  return status;
}

void before_prompt(Executor& ex, s::time_t now) {
  // zsh's preprompt: precmd, periodic, the mail check, then the sched
  // events and the modules' hooks; an error stops it.
  ExecContext& ctx = ex.context();
  auto stop = [&] { return ctx.exiting or ctx.aborting; };
  run_hook(ex, "precmd");
  if (stop()) return;
  // periodic: when $PERIOD seconds have passed since it last ran.
  if (s::int64_t period = int_param(ctx, "PERIOD", 0); period != 0
      and now - ctx.loop.last_periodic > period) {
    if (run_hook(ex, "periodic")) ctx.loop.last_periodic = now;
    if (stop()) return;
  }
  if (s::int64_t every = int_param(ctx, "MAILCHECK", 0); every != 0
      and now - ctx.loop.last_mailcheck > every)
    check_mail(ex, now);
  run_sched(ex, now);
  if (ctx.exiting) return;
  for (const auto& [_, hook] : ctx.hooks.before_prompt) hook();
}

void before_exec(Executor& ex, const str& line, const CompiledProgram& prog) {
  run_hook(ex, "preexec", {line, job_text(prog), program_text(prog)});
}

void run_sched(Executor& ex, s::time_t now, const func<void(const SchedEvent&)>& before) {
  ExecContext& ctx = ex.context();
  KeepStatus keep{ctx};
  auto& events = ctx.loop.sched;
  while (not events.empty() and events.front().when <= now and not ctx.exiting) {
    SchedEvent e = s::move(events.front());
    events.erase(events.begin());
    if (before) before(e);
    str& cmd = e.cmd;
    if (ctx.opts.get(OPT_VERBOSE)) s::fprintf(stderr, "%s\n", cmd.c_str());
    EvalContextScope context{ctx, "sched"};
    ex.exec_string(cmd);
    ctx.aborting = false;
    ctx.end_trap_abort();
  }
}

void check_mail(Executor& ex, s::time_t now) {
  ExecContext& ctx = ex.context();
  // $mailpath when its first entry isn't empty, else $MAIL.
  vec<str> entries;
  entries = colon_list(ctx.params, "mailpath", "MAILPATH");
  if (entries.empty() or entries.front().empty()) {
    entries.clear();
    if (str mail = param(ctx, "MAIL"); not mail.empty()) entries.push_back(s::move(mail));
  }
  check_mail_files(ex, entries);
  ctx.loop.last_mailcheck = now;
  s::fflush(stderr);
}

HistOptions history_options(const ExecContext& ctx) {
  auto param = [&](strv name) {
    auto p = ctx.params.lookup(name);
    return (p and p->get().is_set()) ? p->get().scalar() : str{};
  };
  const OptionState& o = ctx.opts;
  HistOptions h;
  // zsh's defaults when they are unset: 30 and 0.
  str size = param("HISTSIZE");
  h.histsize = size.empty() ? 30
             : static_cast<int>(s::clamp(s::strtol(size.c_str(), nullptr, 10), 1L, 1L << 30));
  str save = param("SAVEHIST");
  h.savehist = save.empty() ? 0
             : static_cast<int>(s::clamp(s::strtol(save.c_str(), nullptr, 10), 0L, 1L << 30));
  h.histfile      = param("HISTFILE");
  h.append        = o.get(OPT_APPENDHISTORY);
  h.inc_append    = o.get(OPT_INCAPPENDHISTORY) or o.get(OPT_INCAPPENDHISTORYTIME);
  h.share         = o.get(OPT_SHAREHISTORY);
  h.extended      = o.get(OPT_EXTENDEDHISTORY) or h.share;
  h.extended_set  = o.get(OPT_EXTENDEDHISTORY);
  h.ignore_dups   = o.get(OPT_HISTIGNOREDUPS);
  h.ignore_all    = o.get(OPT_HISTIGNOREALLDUPS);
  h.ignore_space  = o.get(OPT_HISTIGNORESPACE);
  h.no_store      = o.get(OPT_HISTNOSTORE);
  h.no_functions  = o.get(OPT_HISTNOFUNCTIONS);
  h.reduce_blanks = o.get(OPT_HISTREDUCEBLANKS);
  h.save_no_dups  = o.get(OPT_HISTSAVENODUPS);
  h.find_no_dups  = o.get(OPT_HISTFINDNODUPS);
  h.verify        = o.get(OPT_HISTVERIFY);
  h.bang          = o.get(OPT_BANGHIST);
  h.csh_junkie    = o.get(OPT_CSHJUNKIEHISTORY);
  h.expire_dups_first = o.get(OPT_HISTEXPIREDUPSFIRST);
  h.lex_words     = o.get(OPT_HISTLEXWORDS);
  h.save_by_copy  = o.get(OPT_HISTSAVEBYCOPY);
  h.comments      = o.get(OPT_INTERACTIVECOMMENTS);
  h.fcntl_lock    = true;
  // zsh's histcharssetfn: set (even empty) they are the characters, at
  // most 3, a missing one none; unset, the defaults.
  if (auto p = ctx.params.lookup("histchars")) h.histchars = p->get().scalar().substr(0, 3);
  return h;
}

}  // namespace jfsh
