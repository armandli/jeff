// resolve_with_cdpath is derived from zsh 5.9's cd_do_chdir in
// Src/builtin.c.  zsh's copyright and licence:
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

// Directory builtins: cd (chdir), pushd, popd, dirs, pwd.  $PWD is kept
// logical (symlinks as walked) unless CHASE_LINKS or -P says otherwise;
// the directory stack, without $PWD, is ExecContext::dirstack ($dirstack).

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/loop.h>

namespace jfsh {

namespace {

str param_value(const ParamTable& params, strv name) {
  auto p = params.lookup(name);
  return (p and p->get().is_set()) ? p->get().scalar() : str{};
}

str physical_cwd() {
  char buf[PATH_MAX];
  return ::getcwd(buf, sizeof buf) ? str(buf) : str{};
}

// $PWD when it names the current directory, otherwise the real path.
str current_dir(const ParamTable& params) {
  str pwd = param_value(params, "PWD");
  struct stat a{}, b{};
  if (not pwd.empty() and pwd[0] == '/' and ::stat(pwd.c_str(), &a) == 0
      and ::stat(".", &b) == 0 and a.st_dev == b.st_dev and a.st_ino == b.st_ino)
    return pwd;
  return physical_cwd();
}

// Removes `.` and `x/..` components without looking at the file system.
str lexical_clean(strv path) {
  vec<str> parts;
  s::size_t i = 0;
  while (i <= path.size()) {
    s::size_t j = path.find('/', i);
    if (j == strv::npos) j = path.size();
    strv part = path.substr(i, j - i);
    if (part == "..") {
      if (not parts.empty()) parts.pop_back();
    } else if (not part.empty() and part != ".") {
      parts.emplace_back(part);
    }
    i = j + 1;
  }
  str out;
  for (const auto& p : parts) out += "/" + p;
  return out.empty() ? "/" : out;
}

struct CdOptions {
  bool physical = false;   // -P, or CHASE_LINKS
  bool silent   = false;   // -q
  bool hard     = false;   // -s: no symbolic links on the way
};

// As zsh's lchdir with `hard`: each component of `path` (from / or from
// here) must be a directory itself, not a symbolic link to one; 0, or the
// errno it fails with (ENOTDIR for a link, dangling or not).
int walk_without_links(strv path) {
  str at = path[0] == '/' ? "/" : "";
  for (s::size_t i = 0; i < path.size();) {
    s::size_t j = path.find('/', i);
    if (j == str::npos) j = path.size();
    if (j > i) {
      if (not at.empty() and at.back() != '/') at += '/';
      at.append(path, i, j - i);
      struct stat st{};
      if (::lstat(at.c_str(), &st) != 0) return errno;
      if (not S_ISDIR(st.st_mode)) return ENOTDIR;
    }
    i = j + 1;
  }
  return 0;
}

// Changes to `target` (relative ones to $PWD), updates $PWD/$OLDPWD and
// runs chpwd.  Prints the error and returns false on failure.
bool change_dir(strv cmd, const str& target, const CdOptions& o, ExecContext& ctx,
                bool print = false) {
  str old = current_dir(ctx.params);
  bool physical = o.physical or ctx.opts.get(OPT_CHASELINKS);
  str path = target[0] == '/' ? target : old + "/" + target;
  // Logically, `a/..` is `.` (unless CHASE_DOTS asks for the real parent).
  str logical = physical or ctx.opts.get(OPT_CHASEDOTS) ? path : lexical_clean(path);
  int rc = 0, err = 0;
  // -s: the whole path checked, else (a relative one) the name as given,
  // as zsh's cd_try_chdir tries them; the error is the last one's.
  if (o.hard and (err = walk_without_links(logical)) != 0 and target[0] != '/')
    err = walk_without_links(target);
  if (err == 0) {
    rc = ::chdir(logical.c_str());
    if (rc != 0 and logical != path) rc = ::chdir(path.c_str());
    if (rc != 0) err = errno;
  }
  if (err != 0) {
    const char* why = err == ENOENT  ? "no such file or directory"
                    : err == ENOTDIR ? "not a directory"
                    : err == EACCES  ? "permission denied"
                                     : s::strerror(err);
    zwarnnamf(cmd, "%s: %s",
              why, target.c_str());
    return false;
  }
  str now = physical or ctx.opts.get(OPT_CHASEDOTS) ? physical_cwd() : lexical_clean(path);
  if (now.empty()) now = physical_cwd();
  // As zsh's set_pwd_env: $PWD and $OLDPWD are set from the shell's own
  // record, and exported when they aren't; a read-only one is an error
  // that ends the line (the directory changed).
  ctx.oldpwd = old;
  for (auto [name, value] : {s::pair<strv, const str*>{"PWD", &now}, {"OLDPWD", &ctx.oldpwd}}) {
    if (auto r = ctx.params.set_scalar(name, *value); not r) {
      if (not ctx.aborting) zwarn(r.error());
      ctx.aborting = ctx.abort_line = true;
    }
    if (auto p = ctx.params.lookup_raw(name)) p->get().flags |= PM_EXPORTED;
  }
  // As zsh's cd_new_pwd: printed when interactive or under POSIX_CD.
  if (print and (ctx.opts.interactive() or ctx.opts.get(OPT_POSIXCD)) and not o.silent
      and not ctx.opts.get(OPT_CDSILENT))
    s::printf("%s\n", tilde_abbrev(ctx.params, now).c_str());
  return true;
}

// After a change of directory (even to the same one), unless -q: the
// chpwd hook and DIRSTACKSIZE, as at the end of zsh's cd_new_pwd.
void after_change(ExecContext& ctx, const CdOptions& o) {
  s::fflush(nullptr);
  if (not o.silent) run_hook(*ctx.executor, "chpwd");
  if (auto p = ctx.params.lookup("DIRSTACKSIZE"); p and p->get().is_set()) {
    long size = s::strtol(p->get().scalar().c_str(), nullptr, 10);
    if (size > 0) {
      s::size_t keep = static_cast<s::size_t>(s::max(size, 2L)) - 1;
      if (ctx.dirstack.size() > keep) ctx.dirstack.resize(keep);
    }
  }
}

// The stack with $PWD on top.
vec<str> full_stack(const ExecContext& ctx) {
  vec<str> all{current_dir(ctx.params)};
  all.insert(all.end(), ctx.dirstack.begin(), ctx.dirstack.end());
  return all;
}

// `+N` / `-N`: an index into the full stack (PUSHD_MINUS swaps them).
opt<s::size_t> stack_index(strv arg, s::size_t size, bool minus_swapped) {
  if (arg.size() < 2 or (arg[0] != '+' and arg[0] != '-')) return s::nullopt;
  for (char c : arg.substr(1))
    if (not s::isdigit(static_cast<unsigned char>(c))) return s::nullopt;
  s::size_t n = s::strtoul(str(arg.substr(1)).c_str(), nullptr, 10);
  bool from_top = (arg[0] == '+') != minus_swapped;
  if (n >= size) return s::size_t(-1);
  return from_top ? n : size - 1 - n;
}

void print_stack(const ExecContext& ctx, bool full_paths, bool one_per_line, bool numbered) {
  auto all = full_stack(ctx);
  for (s::size_t i = 0; i < all.size(); ++i) {
    str d = full_paths ? all[i] : tilde_abbrev(ctx.params, all[i]);
    if (numbered)          s::printf("%zu\t%s\n", i, d.c_str());
    else if (one_per_line) s::printf("%s\n", d.c_str());
    else                   s::printf("%s%s", i ? " " : "", d.c_str());
  }
  if (not numbered and not one_per_line) s::printf("\n");
}

// Pushes the directory left; under PUSHD_IGNORE_DUPS the new current
// directory leaves the stack (its first copy), as zsh's cd_new_pwd.
void push_dir(ExecContext& ctx, str dir) {
  ctx.dirstack.insert(ctx.dirstack.begin(), s::move(dir));
  if (ctx.opts.get(OPT_PUSHDIGNOREDUPS))
    if (auto it = s::find(ctx.dirstack.begin(), ctx.dirstack.end(), current_dir(ctx.params));
        it != ctx.dirstack.end())
      ctx.dirstack.erase(it);
}

void print_stack_if_interactive(ExecContext& ctx) {
  if (ctx.opts.interactive() and not ctx.opts.get(OPT_PUSHDSILENT))
    print_stack(ctx, false, false, false);
}

// `cd old new`: $PWD with the first `old` replaced by `new`.
opt<str> substitute_pwd(strv cmd, const ExecContext& ctx, const str& from, const str& to) {
  str pwd = current_dir(ctx.params);
  auto at = pwd.find(from);
  if (at == str::npos) {
    builtin_error(cmd, "string not in pwd: " + from);
    return s::nullopt;
  }
  return pwd.substr(0, at) + to + pwd.substr(at + from.size());
}

// Options of cd/pushd/popd: -q -s -L -P; returns the index of the first
// argument.  Stops at a `-N`/`+N` stack index, and at a word with another
// letter, which is a directory (zsh's BINF_SKIPINVALID).
s::size_t cd_options(const vec<str>& args, CdOptions& o) {
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "--") { ++i; break; }
    if (a.size() < 2 or a[0] != '-' or s::isdigit(static_cast<unsigned char>(a[1]))
        or a.find_first_not_of("qsLP", 1) != str::npos)
      break;
    for (char c : strv(a).substr(1)) {
      if      (c == 'q') o.silent = true;
      else if (c == 's') o.hard = true;
      else if (c == 'L') o.physical = false;
      else if (c == 'P') o.physical = true;
    }
  }
  return i;
}

// Resolves a cd argument, as zsh's cd_do_chdir: CDPATH for a relative
// name (reports whether a CDPATH entry was used, which makes cd print the
// result), then CDABLE_VARS.  The name as it is comes first, unless CDPATH
// has `.` or an empty entry; under POSIX_CD it comes after CDPATH instead,
// and an empty entry is no reason to print.
str resolve_with_cdpath(const str& dir, ExecContext& ctx, bool& via_cdpath) {
  via_cdpath = false;
  bool posix = ctx.opts.get(OPT_POSIXCD);
  auto is_dir = [](const str& d) {
    struct stat st{};
    return ::stat(d.c_str(), &st) == 0 and S_ISDIR(st.st_mode);
  };
  bool nocdpath = dir == "." or dir == ".." or dir.starts_with("./") or dir.starts_with("../");
  if (dir[0] != '/') {
    vec<str> cdpath;
    if (not nocdpath) cdpath = colon_list(ctx.params, "cdpath", "CDPATH");
    bool hasdot = not posix and s::any_of(cdpath.begin(), cdpath.end(),
                                          [](const str& e) { return e.empty() or e == "."; });
    if (not hasdot and not posix and is_dir(dir)) return dir;
    for (const auto& base : cdpath) {
      str candidate = base.empty() ? dir : base + "/" + dir;
      if (not is_dir(candidate)) continue;
      via_cdpath = posix ? not base.empty() : base != ".";
      return candidate[0] == '/' ? candidate : current_dir(ctx.params) + "/" + candidate;
    }
    if (posix and is_dir(dir)) return dir;
  }
  if (ctx.opts.get(OPT_CDABLEVARS) and is_identifier(dir, ctx.opts.wide_idents())) {
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0) {
      str v = param_value(ctx.params, dir);
      if (not v.empty() and v[0] == '/') {
        via_cdpath = true;
        return v;
      }
    }
  }
  return dir;
}

// cd and chdir; with AUTO_PUSHD, pushd.
int cd_common(vec<str>& args, ExecContext& ctx, bool pushd) {
  strv cmd = args[0];
  if (ctx.opts.get(OPT_RESTRICTED)) return builtin_error(cmd, "restricted");
  CdOptions o;
  s::size_t i = cd_options(args, o);
  vec<str> rest(args.begin() + static_cast<s::ptrdiff_t>(i), args.end());
  if (rest.size() > 2) return builtin_error(cmd, "too many arguments");
  bool print = false;
  str  target;
  bool minus_swapped = ctx.opts.get(OPT_PUSHDMINUS);
  if (rest.size() == 2) {
    auto sub = substitute_pwd(cmd, ctx, rest[0], rest[1]);
    if (not sub) return 1;
    target = *sub;
    print  = true;
  } else if (rest.empty() or rest[0].empty()) {
    if (not rest.empty()) return 0;   // `cd ""` stays put
    if (pushd and not ctx.opts.get(OPT_PUSHDTOHOME) and not ctx.dirstack.empty()) {
      // pushd alone swaps the top two entries (with none, goes home).
      str top = ctx.dirstack.front();
      str here = current_dir(ctx.params);
      if (not change_dir(cmd, top, o, ctx)) return 1;
      ctx.dirstack.front() = here;
      print_stack_if_interactive(ctx);
      after_change(ctx, o);
      return 0;
    }
    target = param_value(ctx.params, "HOME");
    if (target.empty()) {
      // (An empty $HOME, or one unset since, stays put: zsh's `home` "".)
      if (ctx.params.home_null()) return builtin_error(cmd, "HOME not set");
      return 0;
    }
  } else if (rest[0] == "-" and not pushd) {
    // zsh's own previous directory, not $OLDPWD.
    target = ctx.oldpwd;
    if (target.empty()) return builtin_error(cmd, "no previous directory");
    print = true;
  } else if (auto idx = ctx.opts.get(OPT_POSIXCD)
                            ? s::nullopt
                            : stack_index(rest[0], ctx.dirstack.size() + 1, minus_swapped)) {
    if (*idx == s::size_t(-1)) return builtin_error(cmd, "no such entry in dir stack");
    auto all = full_stack(ctx);
    if (pushd) {
      // pushd +N rotates the stack so entry N is on top.
      s::rotate(all.begin(), all.begin() + static_cast<s::ptrdiff_t>(*idx), all.end());
      if (not change_dir(cmd, all.front(), o, ctx)) return 1;
      ctx.dirstack.assign(all.begin() + 1, all.end());
      print_stack_if_interactive(ctx);
      after_change(ctx, o);
      return 0;
    }
    target = all[*idx];
    if (*idx > 0) ctx.dirstack.erase(ctx.dirstack.begin() + static_cast<s::ptrdiff_t>(*idx - 1));
    str here = current_dir(ctx.params);
    if (not change_dir(cmd, target, o, ctx, true)) return 1;
    if (ctx.opts.get(OPT_AUTOPUSHD)) push_dir(ctx, here);
    after_change(ctx, o);
    return 0;
  } else {
    bool via = false;
    target = resolve_with_cdpath(rest[0], ctx, via);
    print = via;
  }
  str here = current_dir(ctx.params);
  if (not change_dir(cmd, target, o, ctx, print and not pushd)) return 1;
  if (pushd or ctx.opts.get(OPT_AUTOPUSHD)) {
    push_dir(ctx, here);
    if (pushd) print_stack_if_interactive(ctx);
  }
  after_change(ctx, o);
  return 0;
}

}  // namespace

int builtin_cd(vec<str>& args, ExecContext& ctx) { return cd_common(args, ctx, false); }
int builtin_pushd(vec<str>& args, ExecContext& ctx) { return cd_common(args, ctx, true); }

// popd [-q] [±N]: drops the top of the stack and changes to the next
// entry; with ±N drops that entry instead.
int builtin_popd(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  if (ctx.opts.get(OPT_RESTRICTED)) return builtin_error(cmd, "restricted");
  CdOptions o;
  s::size_t i = cd_options(args, o);
  // (An entry `±N` names is looked for first: zsh's cd_get_dest.)
  opt<s::size_t> n;
  if (i < args.size())
    n = stack_index(args[i], ctx.dirstack.size() + 1, ctx.opts.get(OPT_PUSHDMINUS));
  if (not n and ctx.dirstack.empty()) return builtin_error(cmd, "directory stack empty");
  s::size_t idx = 0;
  if (i < args.size()) {
    if (not n) return builtin_error(cmd, "bad argument: " + args[i]);
    if (*n == s::size_t(-1)) return builtin_error(cmd, "no such entry in dir stack");
    idx = *n;
  }
  if (idx == 0 and ctx.dirstack.empty()) {
    // `popd +0` alone: the current directory, changed to again.
    if (not change_dir(cmd, current_dir(ctx.params), o, ctx)) return 1;
  } else if (idx == 0) {
    str next = ctx.dirstack.front();
    if (not change_dir(cmd, next, o, ctx)) return 1;
    ctx.dirstack.erase(ctx.dirstack.begin());
  } else {
    ctx.dirstack.erase(ctx.dirstack.begin() + static_cast<s::ptrdiff_t>(idx - 1));
  }
  if (not o.silent) print_stack_if_interactive(ctx);
  after_change(ctx, o);
  return 0;
}

// dirs [-clpv] [dir …]: prints the stack, clears it (-c), or with
// arguments replaces it.
int builtin_dirs(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "clpv", "", o)) return 1;
  if (o.has('c')) {
    ctx.dirstack.clear();
    return 0;
  }
  if (o.next < args.size()) {
    ctx.dirstack.assign(args.begin() + static_cast<s::ptrdiff_t>(o.next), args.end());
    return 0;
  }
  print_stack(ctx, o.has('l'), o.has('p'), o.has('v'));
  return 0;
}

// pwd [-rLP]: the logical $PWD, or with -P / -r / CHASE_LINKS the real one.
int builtin_pwd(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "rLP", "", o)) return 1;
  if (o.next < args.size()) return builtin_error(args[0], "too many arguments");
  bool physical = o.has('P') or o.has('r') or ctx.opts.get(OPT_CHASELINKS);
  if (o.has('L')) physical = false;
  str dir = physical ? physical_cwd() : current_dir(ctx.params);
  if (dir.empty()) return builtin_error(args[0], s::strerror(errno));
  s::printf("%s\n", dir.c_str());
  return 0;
}

}  // namespace jfsh
