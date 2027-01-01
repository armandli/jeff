// The directory builtins are derived from zsh 5.9's bin_cd, cd_get_dest,
// cd_do_chdir, cd_able_vars, cd_try_chdir, cd_new_pwd, fixdir, bin_dirs and
// bin_pwd in Src/builtin.c, lchdir in Src/utils.c, zgetdir, zgetcwd and
// zchdir in Src/compat.c, and AUTO_CD's cancd and cancd2 in Src/exec.c.
// zsh's copyright and licence:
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

// Directory builtins: cd (chdir), pushd, popd, dirs, pwd.  The shell keeps
// its own idea of the current directory (ParamTable::pwd, zsh's pwd) and of
// the previous one (ExecContext::oldpwd): logical, links as walked, unless
// CHASE_LINKS or -P says otherwise.  $PWD and $OLDPWD are only set from
// them.  The directory stack, without the current directory, is
// ExecContext::dirstack ($dirstack).

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <iterator>
#include <list>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/loop.h>
#include <jfsh/exec/subst.h>
#include <jfsh/modules/support.h>

namespace jfsh {

namespace {

// The current directory opened to come back to (fchdir), needing only
// search permission where the system allows it; -1 when it can't be.
int open_here() {
#ifdef O_SEARCH
  if (int fd = ::open(".", O_SEARCH | O_CLOEXEC); fd >= 0) return fd;
#endif
  return ::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

// The name in directory `parent` of the directory with `dev` and `ino`,
// with `by_ino` looking only at entries whose d_ino is `ino`; empty when
// none is.
str find_entry(int parent, dev_t dev, ino_t ino, bool by_ino) {
  int  dfd = ::dup(parent);
  DIR* d   = dfd >= 0 ? ::fdopendir(dfd) : nullptr;
  if (not d) {
    if (dfd >= 0) ::close(dfd);
    return {};
  }
  ::rewinddir(d);   // (the offset is shared with `parent`'s other reads)
  str name;
  while (const dirent* e = ::readdir(d)) {
    strv n = e->d_name;
    if (n == "." or n == ".." or (by_ino and e->d_ino != ino)) continue;
    struct stat here{};
    if (::fstatat(parent, e->d_name, &here, AT_SYMLINK_NOFOLLOW) == 0 and here.st_dev == dev
        and here.st_ino == ino) {
      name = n;
      break;
    }
  }
  ::closedir(d);
  return name;
}

// zsh's zgetdir: the current directory's path, found by going up from it,
// each parent searched for the inode below it (without changing to any),
// for where getcwd() fails (a path longer than PATH_MAX).  None when a
// parent can't be read.
opt<str> walk_up_cwd() {
  struct stat st{};
  if (::stat(".", &st) < 0) return s::nullopt;
  dev_t dev = st.st_dev;
  ino_t ino = st.st_ino;
  str   path;
  for (int at = AT_FDCWD;;) {
    int parent = ::openat(at, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (at != AT_FDCWD) ::close(at);
    if (parent < 0) return s::nullopt;
    struct stat up{};
    if (::fstat(parent, &up) < 0) {
      ::close(parent);
      return s::nullopt;
    }
    if (up.st_dev == dev and up.st_ino == ino) {
      ::close(parent);
      // The root, unless this was an orphaned directory.
      struct stat root{};
      if (::stat("/", &root) < 0 or root.st_dev != dev or root.st_ino != ino) return s::nullopt;
      return path.empty() ? str("/") : path;
    }
    // By d_ino first (zsh's test; on another device any entry may be it),
    // then, as a firmlink's d_ino (/Users in / on macOS) isn't the
    // directory's, every entry.
    str name = find_entry(parent, dev, ino, up.st_dev == dev);
    if (name.empty() and up.st_dev == dev) name = find_entry(parent, dev, ino, false);
    if (name.empty()) {
      ::close(parent);
      return s::nullopt;
    }
    path.insert(0, "/" + name);
    at  = parent;
    dev = up.st_dev;
    ino = up.st_ino;
  }
}

// zsh's zgetcwd: the real current directory, else the shell's own.
str zgetcwd(const ParamTable& params) {
  char buf[PATH_MAX];
  if (::getcwd(buf, sizeof buf)) return buf;
  if (auto walked = walk_up_cwd()) return *walked;
  return params.pwd();
}

// zsh's zchdir: chdir(), a path too long for it taken a piece (under
// PATH_MAX, ending at a slash) at a time, going back to where it started
// when a later piece fails.  0, or -1 with errno set.
int zchdir(const str& path) {
  if (path.empty() or ::chdir(path.c_str()) == 0) return 0;
  int here = -2;
  int err  = errno;
  for (s::size_t from = 0;;) {
    if ((err != ENAMETOOLONG and err != ENOMEM) or path.size() - from < PATH_MAX) break;
    s::size_t cut = path.rfind('/', from + PATH_MAX - 1);
    if (cut == str::npos or cut <= from) break;
    if (here == -2) here = open_here();
    if (::chdir(path.substr(from, cut - from).c_str()) < 0) {
      err = errno;
      break;
    }
    from = path.find_first_not_of('/', cut);
    if (from == str::npos or ::chdir(path.c_str() + from) == 0) {
      if (here >= 0) ::close(here);
      return 0;
    }
    err = errno;
  }
  if (here >= 0) {
    [[maybe_unused]] int rc = ::fchdir(here);
    ::close(here);
  }
  errno = err;
  return -1;
}

// What fixdir makes of a path.
struct FixedDir {
  str  path;
  bool chase = false;   // links must be chased (see fixdir)
};

// zsh's fixdir: `src` (absolute, or relative when the shell's directory
// is `.`) without `.` components, `x/..` pairs and repeated or trailing
// slashes, as text.  A `..` after something that isn't a directory stops
// it there, the rest kept as written.  Links must be chased then: after
// that, or a `..` kept because CHASE_DOTS is set or the shell's directory
// is `.` (it was removed under us).
FixedDir fixdir(strv src, const str& pwd, bool chase_dots_opt) {
  FixedDir out;
  str&     dest = out.path;
  auto at = [&](s::size_t i) { return i < src.size() ? src[i] : '\0'; };
  int chase_dots = (at(0) == '.' and pwd == "."
                    and (at(1) == '/' or (at(1) == '.' and at(2) == '/'))) * 2;
  s::size_t i = 0;
  for (;;) {
    if (at(i) == '/') {
      dest += src[i++];
      while (at(i) == '/') ++i;
    }
    if (i >= src.size()) {
      while (dest.size() > 1 and dest.back() == '/') dest.pop_back();
      out.chase = chase_dots != 0;
      return out;
    }
    if (at(i) == '.' and at(i + 1) == '.' and (at(i + 2) == '\0' or at(i + 2) == '/')) {
      if (chase_dots_opt or chase_dots > 1) {
        chase_dots = 1;   // and kept as a component
      } else {
        if (dest.size() > 1) {
          // `foo/..` goes only when foo is a directory.
          struct stat st{};
          if (::stat(dest.c_str(), &st) < 0 or not S_ISDIR(st.st_mode)) {
            dest.append(src.substr(i));
            out.chase = true;
            return out;
          }
          s::size_t e = dest.size() - 1;
          while (e > 1 and dest[e - 1] != '/') --e;
          if (dest[e - 1] != '/') --e;
          dest.resize(e);
        }
        i += 2;
        while (at(i) == '/') ++i;
        continue;
      }
    }
    if (at(i) == '.' and (at(i + 1) == '/' or at(i + 1) == '\0')) {
      ++i;
      while (at(i) == '/') ++i;
    } else {
      while (i < src.size() and src[i] != '/') dest += src[i++];
    }
  }
}

// zsh's cd_able_vars: under CDABLE_VARS, `name/rest` with name the
// named directory `~name` would give.
opt<str> cd_able_var(const str& dest, ExecContext& ctx) {
  if (not ctx.opts.get(OPT_CDABLEVARS)) return s::nullopt;
  s::size_t slash = s::min(dest.find('/'), dest.size());
  auto dir = named_dir(dest.substr(0, slash), ctx);
  if (dir and slash < dest.size()) *dir += dest.substr(slash);
  return dir;
}

// zsh's cancd2: whether `path` is a directory that can be searched, as the
// shell's directory makes it logical (unless links or dots are chased).
bool can_cd(const str& path, const ExecContext& ctx) {
  str full = path;
  if (not ctx.opts.get(OPT_CHASEDOTS) and not ctx.opts.get(OPT_CHASELINKS)) {
    const str& pwd = ctx.params.pwd();
    if (path.empty() or path[0] != '/') full = (pwd.size() > 1 ? pwd : str{}) + "/" + path;
    full = fixdir(full, pwd, false).path;
  }
  struct stat st{};
  return ::access(full.c_str(), X_OK) == 0 and ::stat(full.c_str(), &st) == 0
         and S_ISDIR(st.st_mode);
}

// The shell's directory and the stack on one line (zsh's printdirstack),
// the directories abbreviated with `~` unless `full_paths`.
void print_stack(const ExecContext& ctx, bool full_paths) {
  auto show = [&](const str& d) { return full_paths ? d : tilde_abbrev(ctx.params, d); };
  str line = show(ctx.params.pwd());
  for (const str& d : ctx.dirstack) line += " " + show(d);
  s::printf("%s\n", line.c_str());
}

enum struct CdFunc : s::uint8_t { Cd, Pushd, Popd };

// One cd, chdir, pushd or popd (zsh's bin_cd with the globals it sets).
struct ChangeDir {
  using Node = s::list<str>::iterator;

  ChangeDir(strv cmd, CdFunc func, ExecContext& ctx);

  int run(const vec<str>& argv, bool hard, bool chase, bool quiet);

protected:
  bool set(OptIndex o) const noexcept { return mCtx.opts.get(o); }

  opt<Node> dest(const vec<str>& argv);
  opt<str>  do_chdir(const str& dest);
  opt<str>  able_var(const str& dest);
  opt<str>  try_chdir(const str* prefix, const str& dest);
  int       lchdir(const str& path);
  void      lost_directory(int err);
  void      new_pwd(Node dir);
  void      after(bool quiet);

private:
  ExecContext& mCtx;
  strv         mCmd;
  s::list<str> mStack;   // zsh's dirstack: the shell's directory on top
  int          mPrint = 0;   // zsh's doprintdir
  CdFunc       mFunc;
  bool         mHard = false;      // -s
  bool         mChasing = false;   // zsh's chasinglinks
  // The directory left couldn't be gone back to (lost_directory): the
  // error is told, and nothing more is (zsh's errflag).
  bool         mLost = false;
};

// The stack's strings are moved in, and back when it ends (nothing on the
// way reads $dirstack).
ChangeDir::ChangeDir(strv cmd, CdFunc func, ExecContext& ctx)
  : mCtx(ctx),
    mCmd(cmd),
    mStack(s::make_move_iterator(ctx.dirstack.begin()), s::make_move_iterator(ctx.dirstack.end())),
    mPrint(s::exchange(ctx.autocd_prints, false)),
    mFunc(func) {}

int ChangeDir::run(const vec<str>& argv, bool hard, bool chase, bool quiet) {
  mHard    = hard;
  mChasing = chase;
  mStack.push_front(mCtx.params.pwd());
  auto dir = dest(argv);
  if (not dir) {
    if (not mStack.empty()) mStack.pop_front();
  } else {
    new_pwd(*dir);
  }
  mCtx.dirstack.assign(s::make_move_iterator(mStack.begin()),
                       s::make_move_iterator(mStack.end()));
  if (dir) after(quiet);
  return dir ? 0 : 1;
}

// zsh's cd_get_dest: the stack's node of the directory to change to,
// changed to.
auto ChangeDir::dest(const vec<str>& argv) -> opt<Node> {
  Node none = mStack.end();
  Node dir  = none;
  if (argv.empty()) {
    if (mFunc == CdFunc::Popd and s::next(mStack.begin()) == none) {
      zwarnnam(mCmd, "directory stack empty");
      return s::nullopt;
    }
    if (mFunc == CdFunc::Pushd and not set(OPT_PUSHDTOHOME)) dir = s::next(mStack.begin());
    if (dir != none) {
      // pushd alone: the current directory goes under the next one.
      mStack.splice(s::next(dir), mStack, mStack.begin());
    } else if (mFunc != CdFunc::Popd) {
      // (An empty $HOME, or one unset since, is zsh's `home` "".)
      if (mCtx.params.home_null()) {
        zwarnnam(mCmd, "HOME not set");
        return s::nullopt;
      }
      auto home = mCtx.params.lookup("HOME");
      mStack.push_front(home and home->get().is_set() ? home->get().scalar() : str{});
    }
  } else if (argv.size() == 1) {
    const str& arg = argv[0];
    ++mPrint;
    if (not set(OPT_POSIXCD) and arg.size() > 1 and (arg[0] == '+' or arg[0] == '-')
        and arg.find_first_not_of("0123456789", 1) == str::npos) {
      // ±N: an entry of the stack, the current directory being +0.
      unsigned long n = s::strtoul(arg.c_str() + 1, nullptr, 10);
      if ((arg[0] == '+') != set(OPT_PUSHDMINUS)) {
        for (dir = mStack.begin(); dir != none and n; --n, ++dir) {}
      } else {
        dir = mStack.empty() ? none : s::prev(none);
        for (; dir != none and n; --n) dir = dir == mStack.begin() ? none : s::prev(dir);
      }
      if (dir == none) {
        zwarnnam(mCmd, "no such entry in dir stack");
        return s::nullopt;
      }
    }
    if (dir == none) {
      if (arg == "-") {
        mStack.push_front(mCtx.oldpwd);
      } else {
        --mPrint;
        mStack.push_front(arg);
      }
    }
  } else {
    // `cd old new`: the shell's directory with the first `old` replaced.
    const str& pwd = mCtx.params.pwd();
    auto at = pwd.find(argv[0]);
    if (at == str::npos) {
      zwarnnamf(mCmd, "string not in pwd: %s", argv[0].c_str());
      return s::nullopt;
    }
    mStack.push_front(pwd.substr(0, at) + argv[1] + pwd.substr(at + argv[0].size()));
    ++mPrint;
  }
  Node target = dir;
  if (mFunc == CdFunc::Popd) {
    if (dir == none)                 target = dir = mStack.begin();
    else if (dir != mStack.begin()) return dir;   // popd +N: no change
    dir = s::next(dir);
  }
  if (dir == none) dir = mStack.begin();
  auto changed = do_chdir(*dir);
  if (not changed) {
    if (target == none and not mStack.empty()) mStack.pop_front();
    if (mFunc == CdFunc::Popd) mStack.erase(dir);
    return s::nullopt;
  }
  *dir = s::move(*changed);
  return target != none ? target : dir;
}

// zsh's cd_do_chdir: `dest` as an absolute path, else from here and
// through $cdpath (in POSIX_CD's order), then CDABLE_VARS.  The path
// changed to, or none, the error told.
opt<str> ChangeDir::do_chdir(const str& dest) {
  auto at = [&](s::size_t i) { return i < dest.size() ? dest[i] : '\0'; };
  bool nocdpath = at(0) == '.'
                  and (at(1) == '/' or at(1) == '\0'
                       or (at(1) == '.' and (at(2) == '/' or at(2) == '\0')));
  int err = ENOENT;
  if (at(0) == '/') {
    if (auto r = try_chdir(nullptr, dest)) return r;
    if (not mLost) zwarnnamf(mCmd, "%s: %s", errno_text(errno).c_str(), dest.c_str());
    return s::nullopt;
  }
  bool posix = set(OPT_POSIXCD);
  vec<str> cdpath = colon_list(mCtx.params, "cdpath", "CDPATH");
  bool hasdot = not nocdpath and not posix
                and s::any_of(cdpath.begin(), cdpath.end(),
                              [](const str& e) { return e.empty() or e == "."; });
  auto here = [&]() -> opt<str> {
    if (auto r = try_chdir(nullptr, dest)) return r;
    if (errno != ENOENT) err = errno;
    return s::nullopt;
  };
  if (not hasdot and not posix)
    if (auto r = here()) return r;
  if (not nocdpath) {
    for (const str& base : cdpath) {
      if (mLost) return s::nullopt;
      if (auto r = try_chdir(&base, dest)) {
        // A $cdpath entry other than `.` (under POSIX_CD, than an empty
        // one) makes cd print where it went.
        if (posix ? not base.empty() : base != ".") ++mPrint;
        return r;
      }
      if (errno != ENOENT) err = errno;
    }
  }
  if (posix and not mLost)
    if (auto r = here()) return r;
  if (mLost) return s::nullopt;
  if (auto var = able_var(dest)) {
    if (auto r = try_chdir(nullptr, *var)) {
      ++mPrint;
      return r;
    }
    if (errno != ENOENT) err = errno;
  }
  if (not mLost) zwarnnamf(mCmd, "%s: %s", errno_text(err).c_str(), dest.c_str());
  return s::nullopt;
}

opt<str> ChangeDir::able_var(const str& dest) { return cd_able_var(dest, mCtx); }

// zsh's cd_try_chdir: changes to `dest` after `prefix` (a $cdpath entry,
// relative ones from the shell's directory), else after the shell's
// directory; the path made logical (fixdir) unless links are chased.
// When that fails and there is no prefix, `dest` as it is.  The new
// path, or none with errno set.
opt<str> ChangeDir::try_chdir(const str* prefix, const str& dest) {
  const str& pwd = mCtx.params.pwd();
  str path;
  if (prefix and not prefix->empty()) {
    if ((*prefix)[0] == '/') path = *prefix + "/" + dest;
    else path = (pwd == "/" ? str{} : pwd) + "/" + *prefix + "/" + dest;
  } else if (not dest.empty() and dest[0] == '/') {
    path = dest;
  } else {
    path = (not pwd.empty() and pwd.back() == '/' ? pwd.substr(0, pwd.size() - 1) : pwd)
           + "/" + dest;
  }
  bool chase = false;
  if (not mChasing) {
    auto fixed = fixdir(path, pwd, set(OPT_CHASEDOTS));
    path  = s::move(fixed.path);
    chase = fixed.chase;
  }
  if (int r = lchdir(path); r != 0
      and (r == -2 or prefix or (not dest.empty() and dest[0] == '/') or lchdir(dest) != 0))
    return s::nullopt;
  if (chase) mChasing = true;
  return path;
}

// zsh's lchdir: zchdir(), or with -s one component at a time, each a
// directory itself and not a link (ENOTDIR), going back on a failure to
// where it started (by the shell's directory when that can't be opened).
// 0, or -1 with errno set; -2 when it couldn't go back (lost_directory).
int ChangeDir::lchdir(const str& path) {
  if (not mHard) return zchdir(path);
  int here = open_here();
  int err  = 0;
  int told = 0;   // see below
  if (path[0] == '/' and ::chdir("/") < 0)
    zwarnf("failed to chdir(/): %s", errno_text(errno).c_str());
  for (s::size_t i = 0;;) {
    while (i < path.size() and path[i] == '/') ++i;
    if (i >= path.size()) break;
    s::size_t j = path.find('/', i);
    if (j == str::npos) j = path.size();
    if (j - i > PATH_MAX) {
      err = ENAMETOOLONG;
      break;
    }
    str part = path.substr(i, j - i);
    i = j;
    struct stat st1{}, st2{};
    if (::lstat(part.c_str(), &st1) != 0) {
      err = errno;
      break;
    }
    if (not S_ISDIR(st1.st_mode)) {
      err = ENOTDIR;
      told = errno;
      break;
    }
    if (::chdir(part.c_str()) != 0) {
      err = errno;
      break;
    }
    if (::lstat(".", &st2) != 0) {
      err = errno;
      break;
    }
    if (st1.st_dev != st2.st_dev or st1.st_ino != st2.st_ino) {
      err = ENOTDIR;
      told = errno;
      break;
    }
  }
  if (err != 0) {
    // zsh's restoredir; when it fails, zsh tells the errno left by the
    // walk: its error, or for a part that isn't a directory, whatever
    // failed before (as a rule, opening `.`).
    if (here >= 0 ? ::fchdir(here) != 0 : zchdir(mCtx.params.pwd()) != 0) {
      lost_directory(told ? told : err);
      if (here >= 0) ::close(here);
      errno = err;
      return -2;
    }
  }
  if (here >= 0) ::close(here);
  errno = err;
  return err ? -1 : 0;
}

// The directory left can't be gone back to: as zsh's lchdir, the home
// directory or `/` becomes the shell's, and the line ends.
void ChangeDir::lost_directory(int err) {
  auto home = mCtx.params.lookup("HOME");
  str  to   = home and home->get().is_set() ? home->get().scalar() : str{};
  if (to.empty() or ::chdir(to.c_str()) != 0) {
    to = "/";
    if (::chdir("/") != 0) {
      zwarnf("lost current directory, failed to cd to /: %s", errno_text(errno).c_str());
      mLost = true;
      mCtx.aborting = mCtx.abort_line = true;
      return;
    }
  }
  mCtx.params.set_pwd(to);
  zwarnf("lost current directory: %s: changed to `%s'", errno_text(err).c_str(), to.c_str());
  mLost = true;
  mCtx.aborting = mCtx.abort_line = true;
}

// zsh's cd_new_pwd: the stack and the shell's directories set after the
// change to `dir`'s entry.
void ChangeDir::new_pwd(Node dir) {
  // pushd: the entries above go to the bottom.
  if (mFunc == CdFunc::Pushd) mStack.splice(mStack.end(), mStack, mStack.begin(), dir);
  str now = s::move(*dir);
  mStack.erase(dir);
  if (mFunc == CdFunc::Popd and not mStack.empty()) {
    now = s::move(mStack.front());
    mStack.pop_front();
  } else if (mFunc == CdFunc::Cd and not set(OPT_AUTOPUSHD) and not mStack.empty()) {
    mStack.pop_front();
  }
  const str& pwd = mCtx.params.pwd();
  if (mChasing and now[0] != '/') now = (pwd.size() > 1 ? pwd : str{}) + "/" + now;
  if (mChasing) now = real_path(s::move(now));
  if (set(OPT_PUSHDIGNOREDUPS))
    if (auto it = s::find(mStack.begin(), mStack.end(), now); it != mStack.end())
      mStack.erase(it);
  struct stat st1{}, st2{};
  if (::stat(now.c_str(), &st1) < 0) {
    now = zgetcwd(mCtx.params);
  } else if (::stat(".", &st2) < 0) {
    if (::chdir(now.c_str()) < 0)
      zwarnf("unable to chdir(%s): %s", now.c_str(), errno_text(errno).c_str());
  } else if (st1.st_ino != st2.st_ino or st1.st_dev != st2.st_dev) {
    if (mChasing)
      now = zgetcwd(mCtx.params);
    else if (::chdir(now.c_str()) < 0)
      zwarnf("unable to chdir(%s): %s", now.c_str(), errno_text(errno).c_str());
  }
  mCtx.oldpwd = pwd;
  mCtx.params.set_pwd(s::move(now));
  // As zsh's set_pwd_env: $PWD and $OLDPWD are set from the shell's own
  // record, and exported when they aren't; a read-only one is an error
  // that ends the line (the directory changed).
  for (auto [name, value] : {s::pair<strv, const str*>{"PWD", &mCtx.params.pwd()},
                             {"OLDPWD", &mCtx.oldpwd}}) {
    if (auto r = mCtx.params.set_scalar(name, *value); not r) {
      if (not mCtx.aborting) zwarn(r.error());
      mCtx.aborting = mCtx.abort_line = true;
    }
    if (auto p = mCtx.params.lookup_raw(name)) p->get().flags |= PM_EXPORTED;
  }
}

// The rest of cd_new_pwd, once $dirstack holds the stack: the new
// directory or the stack printed when they should be, the chpwd hook (not
// with -q) and DIRSTACKSIZE.
void ChangeDir::after(bool quiet) {
  if (mCtx.opts.interactive() or set(OPT_POSIXCD)) {
    if (mFunc != CdFunc::Cd and mCtx.opts.interactive()) {
      if (not set(OPT_PUSHDSILENT) and not quiet) print_stack(mCtx, false);
    } else if (not set(OPT_CDSILENT) and mPrint) {
      s::printf("%s\n", tilde_abbrev(mCtx.params, mCtx.params.pwd()).c_str());
    }
  }
  s::fflush(nullptr);
  if (not quiet) run_hook(*mCtx.executor, "chpwd");
  // (zsh's getiparam: a scalar is evaluated, an error told, ending the
  // line.)
  s::int64_t size = 0;
  if (auto p = mCtx.params.lookup("DIRSTACKSIZE"); p and p->get().is_set())
    size = p->get().is_integer() ? p->get().integer()
                                 : math_eval_told(p->get().scalar(), mCtx);
  if (size > 0) {
    auto keep = static_cast<s::size_t>(s::max<s::int64_t>(size, 2)) - 1;
    if (mCtx.dirstack.size() > keep) mCtx.dirstack.resize(keep);
  }
}

// The options of cd, chdir, pushd or popd, and where the arguments start.
struct CdOptions {
  s::size_t first = 1;   // the first argument
  str       letters;     // the option letters given
};

// zsh's execbuiltin with BINF_SKIPINVALID, BINF_SKIPDASH and
// BINF_DASHDASHVALID, for the option `letters` (cd, chdir and pushd qsPL,
// popd q): a word with another letter, `-` alone or `-N`, is the first
// argument.
CdOptions cd_options(const vec<str>& args, strv letters) {
  CdOptions o;
  for (; o.first < args.size(); ++o.first) {
    const str& a = args[o.first];
    if (a == "--") {
      ++o.first;
      break;
    }
    if (a.size() < 2 or a[0] != '-' or a.find_first_not_of(letters, 1) != str::npos) break;
    o.letters.append(a, 1);
  }
  return o;
}

int cd_common(vec<str>& args, ExecContext& ctx, CdFunc func) {
  strv cmd = args[0];
  if (ctx.opts.get(OPT_RESTRICTED)) return builtin_error(cmd, "restricted");
  auto [first, letters] = cd_options(args, func == CdFunc::Popd ? "q" : "qsPL");
  vec<str> rest(args.begin() + static_cast<s::ptrdiff_t>(first), args.end());
  if (rest.size() > (func == CdFunc::Popd ? 1u : 2u))
    return builtin_error(cmd, "too many arguments");
  auto has = [&](char c) { return letters.find(c) != str::npos; };
  bool chase = has('P') or (ctx.opts.get(OPT_CHASELINKS) and not has('L'));
  return ChangeDir(cmd, func, ctx).run(rest, has('s'), chase, has('q'));
}

}  // namespace

int builtin_cd(vec<str>& args, ExecContext& ctx) { return cd_common(args, ctx, CdFunc::Cd); }

// zsh's cancd: the directory a command word names for AUTO_CD (relative
// ones from here, else through $cdpath unless it starts with `./` or `../`,
// else CDABLE_VARS), or none: also for a relative word that can be run.
// `prints`: found through $cdpath or CDABLE_VARS (zsh's doprintdir -1).
opt<str> autocd_dir(const str& word, ExecContext& ctx, bool& prints) {
  if (not word.empty() and word[0] == '/') return can_cd(word, ctx) ? opt<str>(word) : s::nullopt;
  if (can_cd(word, ctx)) return word;
  if (::access(word.c_str(), X_OK) == 0) return s::nullopt;
  // (zsh's test: `..` alone is not one of them.)
  bool nocdpath = word.starts_with("./") or word == "." or word.starts_with("../");
  if (not nocdpath) {
    for (const str& base : colon_list(ctx.params, "cdpath", "CDPATH")) {
      if (base.size() + word.size() + 1 >= PATH_MAX) continue;
      str path = base.empty() ? word : base + "/" + word;
      if (can_cd(path, ctx)) {
        prints = true;
        return path;
      }
    }
  }
  if (auto dir = cd_able_var(word, ctx); dir and can_cd(*dir, ctx)) {
    prints = true;
    return dir;
  }
  return s::nullopt;
}

int builtin_pushd(vec<str>& args, ExecContext& ctx) {
  return cd_common(args, ctx, CdFunc::Pushd);
}
int builtin_popd(vec<str>& args, ExecContext& ctx) { return cd_common(args, ctx, CdFunc::Popd); }

// dirs [-clpv] [dir …]: prints the stack (with -v or -p even with
// arguments), else replaces it with the arguments (-c: with none).
int builtin_dirs(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "clpv", "", o)) return 1;
  if ((o.next >= args.size() and not o.has('c')) or o.has('v') or o.has('p')) {
    bool full = o.has('l');
    auto show = [&](const str& d) { return full ? d : tilde_abbrev(ctx.params, d); };
    if (o.has('v')) {
      s::printf("0\t%s\n", show(ctx.params.pwd()).c_str());
      for (s::size_t k = 0; k < ctx.dirstack.size(); ++k)
        s::printf("%zu\t%s\n", k + 1, show(ctx.dirstack[k]).c_str());
    } else if (o.has('p')) {
      s::printf("%s\n", show(ctx.params.pwd()).c_str());
      for (const str& d : ctx.dirstack) s::printf("%s\n", show(d).c_str());
    } else {
      print_stack(ctx, full);
    }
    return 0;
  }
  ctx.dirstack.assign(args.begin() + static_cast<s::ptrdiff_t>(o.next), args.end());
  return 0;
}

// pwd [-rLP]: the shell's directory, or with -r, -P or CHASE_LINKS (not
// -L) the real one.
int builtin_pwd(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "rLP", "", o)) return 1;
  if (o.next < args.size()) return builtin_error(args[0], "too many arguments");
  bool physical = o.has('r') or o.has('P') or (ctx.opts.get(OPT_CHASELINKS) and not o.has('L'));
  s::printf("%s\n", (physical ? zgetcwd(ctx.params) : ctx.params.pwd()).c_str());
  return 0;
}

}  // namespace jfsh
