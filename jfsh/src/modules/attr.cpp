// The builtins in this file are derived from zsh 5.9's Src/Modules/attr.c.
// zsh's copyright and licence:
//
// Copyright (c) 2009 Mikael Magnusson
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Mikael Magnusson or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Mikael Magnusson and the Zsh Development Group have been advised
// of the possibility of such damage.
//
// Mikael Magnusson and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Mikael Magnusson and the
// Zsh Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/attr.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/types.h>
#if __has_include(<sys/xattr.h>)
#include <sys/xattr.h>
#define JFSH_HAVE_XATTR 1
#endif

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/attr: extended attributes, as zsh's bin_getattr, bin_setattr,
// bin_delattr and bin_listattr.
// macOS's calls take a position and an options word (XATTR_NOFOLLOW for
// -h); Linux has separate l* calls for symlinks.

namespace jfsh {

namespace {

#ifdef JFSH_HAVE_XATTR

ssize_t x_get(const str& f, const str& n, void* buf, s::size_t size, bool nofollow) {
#ifdef __APPLE__
  return ::getxattr(f.c_str(), n.c_str(), buf, size, 0, nofollow ? XATTR_NOFOLLOW : 0);
#else
  return nofollow ? ::lgetxattr(f.c_str(), n.c_str(), buf, size)
                  : ::getxattr(f.c_str(), n.c_str(), buf, size);
#endif
}

int x_set(const str& f, const str& n, const str& v, bool nofollow) {
#ifdef __APPLE__
  return ::setxattr(f.c_str(), n.c_str(), v.data(), v.size(), 0, nofollow ? XATTR_NOFOLLOW : 0);
#else
  return nofollow ? ::lsetxattr(f.c_str(), n.c_str(), v.data(), v.size(), 0)
                  : ::setxattr(f.c_str(), n.c_str(), v.data(), v.size(), 0);
#endif
}

int x_del(const str& f, const str& n, bool nofollow) {
#ifdef __APPLE__
  return ::removexattr(f.c_str(), n.c_str(), nofollow ? XATTR_NOFOLLOW : 0);
#else
  return nofollow ? ::lremovexattr(f.c_str(), n.c_str()) : ::removexattr(f.c_str(), n.c_str());
#endif
}

ssize_t x_list(const str& f, char* buf, s::size_t size, bool nofollow) {
#ifdef __APPLE__
  return ::listxattr(f.c_str(), buf, size, nofollow ? XATTR_NOFOLLOW : 0);
#else
  return nofollow ? ::llistxattr(f.c_str(), buf, size) : ::listxattr(f.c_str(), buf, size);
#endif
}

int fail(strv nam, const str& file) { return mod_error(nam, file + ": " + errno_text(errno)); }

// zgetattr [-h] file attr [param]: the value printed or put in param; an
// empty value unsets param.  1 when the file or attribute isn't there, 2
// when the value changed under it.
int bin_getattr(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "h", 2, 3, ops);
  if (first < 0) return 1;
  auto i = static_cast<s::size_t>(first);
  strv nam = args[0];
  const str& file = args[i];
  const str& attr = args[i + 1];
  const str* param = i + 2 < args.size() ? &args[i + 2] : nullptr;
  bool symlink = ops.isset('h');
  ssize_t val_len = x_get(file, attr, nullptr, 0, symlink), attr_len = 0;
  if (val_len == 0) {
    if (param) (void)ctx.params.unset(*param);
    return 0;
  }
  if (val_len > 0) {
    str value(static_cast<s::size_t>(val_len), '\0');
    attr_len = x_get(file, attr, value.data(), value.size(), symlink);
    if (attr_len > 0 and attr_len <= val_len) {
      value.resize(static_cast<s::size_t>(attr_len));
      if (param) (void)ctx.executor->assign_var(*param, s::move(value));
      else       s::printf("%s\n", value.c_str());
    }
  }
  if (val_len < 0 or attr_len < 0 or attr_len > val_len) {
    fail(nam, file);
    return 1 + ((val_len > 0 and attr_len > val_len) or attr_len < 0);
  }
  return 0;
}

// zsetattr [-h] file attr value.
int bin_setattr(vec<str>& args, ExecContext&) {
  ZOps ops;
  int first = zsh_options(args, "h", 3, 3, ops);
  if (first < 0) return 1;
  auto i = static_cast<s::size_t>(first);
  if (x_set(args[i], args[i + 1], args[i + 2], ops.isset('h')) != 0) return fail(args[0], args[i]);
  return 0;
}

// zdelattr [-h] file attr …: stops at the first that can't be removed.
int bin_delattr(vec<str>& args, ExecContext&) {
  ZOps ops;
  int first = zsh_options(args, "h", 2, -1, ops);
  if (first < 0) return 1;
  auto i = static_cast<s::size_t>(first);
  for (s::size_t k = i + 1; k < args.size(); ++k)
    if (x_del(args[i], args[k], ops.isset('h')) != 0) return fail(args[0], args[i]);
  return 0;
}

// zlistattr [-h] file [param]: the names printed a line each, or put in
// the array param (unset when there are none).
int bin_listattr(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "h", 1, 2, ops);
  if (first < 0) return 1;
  auto i = static_cast<s::size_t>(first);
  strv nam = args[0];
  const str& file = args[i];
  const str* param = i + 1 < args.size() ? &args[i + 1] : nullptr;
  bool symlink = ops.isset('h');
  ssize_t val_len = x_list(file, nullptr, 0, symlink), list_len = 0;
  if (val_len == 0) {
    if (param) (void)ctx.params.unset(*param);
    return 0;
  }
  if (val_len > 0) {
    str value(static_cast<s::size_t>(val_len) + 1, '\0');
    list_len = x_list(file, value.data(), static_cast<s::size_t>(val_len), symlink);
    if (list_len > 0 and list_len <= val_len) {
      vec<str> names;
      for (s::size_t k = 0; k < static_cast<s::size_t>(list_len);) {
        str n = value.c_str() + k;
        k += n.size() + 1;
        names.push_back(s::move(n));
      }
      if (param) {
        (void)set_aparam(ctx, *param, s::move(names));
      } else {
        for (const auto& n : names) s::printf("%s\n", n.c_str());
      }
    }
  }
  if (val_len < 0 or list_len < 0 or list_len > val_len) {
    fail(nam, file);
    return 1 + (list_len > val_len or list_len < 0);
  }
  return 0;
}

#else

int none(strv cmd) { return mod_error(cmd, "extended attributes are not supported on this system"); }
int bin_getattr (vec<str>&, ExecContext&) { return none("zgetattr"); }
int bin_setattr (vec<str>&, ExecContext&) { return none("zsetattr"); }
int bin_delattr (vec<str>&, ExecContext&) { return none("zdelattr"); }
int bin_listattr(vec<str>&, ExecContext&) { return none("zlistattr"); }

#endif

}  // namespace

void register_attr_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/attr", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"zgetattr",  bin_getattr,  BINF_NONE});
    out.builtins.push_back(BuiltinDef{"zsetattr",  bin_setattr,  BINF_NONE});
    out.builtins.push_back(BuiltinDef{"zdelattr",  bin_delattr,  BINF_NONE});
    out.builtins.push_back(BuiltinDef{"zlistattr", bin_listattr, BINF_NONE});
  });
}

}  // namespace jfsh
