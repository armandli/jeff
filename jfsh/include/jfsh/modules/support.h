#ifndef JFSH_MODULES_SUPPORT_H
#define JFSH_MODULES_SUPPORT_H
// jfsh/modules/support.h — small helpers shared by the M11 modules.

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <jfsh/core/aliases.h>
#include <jfsh/core/param.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>

namespace jfsh {

// zsh's `jfsh:cmd:1: msg` (warn.h) on stderr; returns 1 for `return mod_error(…)`.
inline int mod_error(strv cmd, strv msg) {
  zwarnnam(cmd, msg);
  return 1;
}

// Removes a parameter a module installed (readonly or not), for the
// module's on_unload.
inline void drop_module_param(ParamTable& params, strv name) {
  if (auto p = params.lookup_raw(name)) {
    p->get().flags &= ~PM_READONLY;
    (void)params.unset(name);
  }
}

// A parameter's scalar value, or `def` when it is unset.
inline str param_or(ParamTable& params, strv name, str def = {}) {
  auto p = params.lookup(name);
  return (p and p->get().is_set()) ? p->get().scalar() : def;
}

// zsh's %e in a message: strerror(err), its first letter lower case unless
// it is about I/O (EIO), "interrupt" for EINTR.
inline str errno_text(int err) {
  if (err == EINTR) return "interrupt";
  str msg = s::strerror(err);
  if (err != EIO and not msg.empty())
    msg[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(msg[0])));
  return msg;
}

// zsh's isident: a positional parameter's number, or an identifier (bytes
// past ASCII count as letters), either with a `[subscript]` after it.
inline bool zsh_isident(strv s) {
  if (s.empty()) return false;
  auto digit = [](char c) { return c >= '0' and c <= '9'; };
  s::size_t i = 0;
  if (digit(s[0])) {
    while (i < s.size() and digit(s[i])) ++i;
  } else {
    auto ident = [&](char c) {
      return digit(c) or (c >= 'a' and c <= 'z') or (c >= 'A' and c <= 'Z') or c == '_'
          or static_cast<unsigned char>(c) >= 0x80;
    };
    while (i < s.size() and ident(s[i])) ++i;
  }
  if (i == s.size()) return i > 0;
  return i > 0 and s[i] == '[' and s.back() == ']' and s.size() > i + 2;
}

// zsh's setiparam: `name` is assigned as for `name=v`, an integer when it
// is new.  A failure is reported (and ends the command line).
inline bool set_iparam(ExecContext& ctx, const str& name, s::int64_t v) {
  bool fresh = not ctx.params.lookup_raw(name);
  if (not ctx.executor->assign_var(name, s::to_string(v))) return false;
  if (fresh)
    if (auto p = ctx.params.lookup_raw(name)) p->get().set(v);
  return true;
}

// zsh's setiparam_no_convert: `name` is assigned the number as text, so a
// new one is a scalar (the fd zpty, ztcp and zsocket put in $REPLY).
inline bool set_iparam_no_convert(ExecContext& ctx, const str& name, s::int64_t v) {
  return ctx.executor->assign_var(name, s::to_string(v), true);
}

// zsh's setaparam: `name` becomes an array of `value`.  A failure is
// reported as zsh's zerr does, and ends the command line.
inline bool set_aparam(ExecContext& ctx, const str& name, vec<str> value) {
  if (auto r = ctx.params.set_array(name, s::move(value)); not r) {
    ctx.assign_failed(r.error(), true);
    return false;
  }
  return true;
}

// zsh's sethparam: `name` becomes an association of the key/value pairs
// (an existing parameter of another type is replaced).
inline bool set_hparam(ExecContext& ctx, const str& name, vec<str> pairs) {
  // A caller's private parameter: zsh's createparam refuses it.
  if (ctx.params.private_blocks(name)) {
    zwarnf("%s: can't change parameter attribute", name.c_str());
    ctx.aborting = ctx.abort_line = true;
    return false;
  }
  auto p = ctx.params.lookup(name);
  if (not p or not p->get().is_hash()) {
    if (p and p->get().is_readonly()) {
      zwarnf("read-only variable: %s", name.c_str());
      ctx.aborting = ctx.abort_line = true;
      return false;
    }
    (void)ctx.params.unset(name);
    // Made where an assignment makes it: global, unless a local exists.
    if (not set_aparam(ctx, name, {})) return false;
    if (auto q = ctx.params.lookup(name)) q->get().set(umap<str, str>{});
  }
  return set_aparam(ctx, name, s::move(pairs));
}

// dup2(from, to) for an fd the user named: an end of the shell's signal
// pipe there (below 10 under a low open-file limit) moves out of the way
// first.
inline int dup_onto(int from, int to) {
  Signals.vacate(to);
  return ::dup2(from, to);
}

// An fd the user named for reading or writing: one no open fd has (so the
// call fails with EBADF, as zsh's on a closed fd) for an end of the
// shell's signal pipe, which zsh doesn't have.
inline int user_fd(int fd) { return Signals.is_self_pipe(fd) ? INT_MAX : fd; }

// zsh's movefd: the descriptor moved to 10 or above.
inline int movefd(int fd) {
  if (fd < 0 or fd >= 10) return fd;
  int nfd = ::fcntl(fd, F_DUPFD, 10);
  ::close(fd);
  return nfd;
}

// The descriptors modules opened for the user (zsh's addmodulefd with
// FDT_EXTERNAL: zsocket's, ztcp's), with the file each was open on, so a
// number the user closed and reused no longer counts.
inline umap<int, s::pair<dev_t, ino_t>>& module_fds() {
  static umap<int, s::pair<dev_t, ino_t>> fds;
  return fds;
}

inline void note_module_fd(int fd) {
  struct stat st{};
  if (fd >= 0 and ::fstat(fd, &st) == 0) module_fds()[fd] = {st.st_dev, st.st_ino};
}

inline void forget_module_fd(int fd) { module_fds().erase(fd); }

// zsh's `fdtable[fd] != FDT_UNUSED` for a descriptor a module is asked to
// use (zsocket -d, ztcp -d): standard input, output and error, the
// shell's own above 9, and those modules opened, while they are open.
inline bool fd_in_use_by_shell(int fd) {
  struct stat st{};
  if (fd < 0 or ::fstat(fd, &st) != 0) return false;
  if (fd <= 2 or fd >= 10) return true;
  auto it = module_fds().find(fd);
  return it != module_fds().end() and it->second == s::pair{st.st_dev, st.st_ino};
}

// initgroups(3), whose group is an int on macOS and a gid_t on Linux.
inline int init_groups(const char* user, gid_t group) noexcept {
#ifdef __APPLE__
  return ::initgroups(user, static_cast<int>(group));
#else
  return ::initgroups(user, group);
#endif
}

// An environment variable set (or unset, with null) for the C library
// while it lives, as zsh's local exported $TZ in bin_strftime.
struct ScopedEnv {
  ScopedEnv(const char* var, const char* value) : name(var) {
    if (const char* old = s::getenv(name)) saved = old;
    if (value) ::setenv(name, value, 1);
    else       ::unsetenv(name);
    ::tzset();
  }
  ~ScopedEnv() {
    if (saved) ::setenv(name, saved->c_str(), 1);
    else       ::unsetenv(name);
    ::tzset();
  }
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

  opt<str>    saved;
  const char* name;
};

}  // namespace jfsh

#endif  // JFSH_MODULES_SUPPORT_H
