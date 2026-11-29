// The builtins in this file are derived from zsh 5.9's Src/Modules/cap.c.
// zsh's copyright and licence:
//
// Copyright (c) 1997 Andrew Main
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Andrew Main or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Andrew Main and the Zsh Development Group have been advised of the
// possibility of such damage.
//
// Andrew Main and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Andrew Main and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/cap.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

#ifdef JFSH_HAVE_LIBCAP
#include <sys/capability.h>
#endif

// zsh/cap: POSIX.1e capabilities, as zsh's bin_cap, bin_getcap and
// bin_setcap.  Only Linux with libcap has them; elsewhere the builtins
// say so (zsh's bin_notavail), after the argument count is checked.

namespace jfsh {

namespace {

// execbuiltin's argument count check.
bool counted(vec<str>& args, int min, int max) {
  ZOps ops;
  return zsh_options(args, nullptr, min, max, ops) >= 0;
}

#ifdef JFSH_HAVE_LIBCAP

// cap [capabilities]: the process's set shown, or set.
int bin_cap(vec<str>& args, ExecContext&) {
  if (not counted(args, 0, 1)) return 1;
  strv nam = args[0];
  int ret = 0;
  cap_t caps;
  if (args.size() > 1) {
    caps = ::cap_from_text(args[1].c_str());
    if (not caps) return mod_error(nam, "invalid capability string");
    if (::cap_set_proc(caps)) {
      mod_error(nam, "can't change capabilities: " + errno_text(errno));
      ret = 1;
    }
  } else {
    char* result = nullptr;
    caps = ::cap_get_proc();
    if (caps) result = ::cap_to_text(caps, nullptr);
    if (not caps or not result) {
      mod_error(nam, "can't get capabilities: " + errno_text(errno));
      ret = 1;
    } else {
      s::puts(result);
      ::cap_free(result);
    }
  }
  ::cap_free(caps);
  return ret;
}

// getcap file …: each file's capabilities.
int bin_getcap(vec<str>& args, ExecContext&) {
  if (not counted(args, 1, -1)) return 1;
  strv nam = args[0];
  int ret = 0;
  for (s::size_t i = 1; i < args.size(); ++i) {
    char* result = nullptr;
    cap_t caps = ::cap_get_file(args[i].c_str());
    if (caps) result = ::cap_to_text(caps, nullptr);
    if (not caps or not result) {
      mod_error(nam, args[i] + ": " + errno_text(errno));
      ret = 1;
    } else {
      s::printf("%s %s\n", args[i].c_str(), result);
      ::cap_free(result);
    }
    ::cap_free(caps);
  }
  return ret;
}

// setcap capabilities file ….
int bin_setcap(vec<str>& args, ExecContext&) {
  if (not counted(args, 2, -1)) return 1;
  strv nam = args[0];
  cap_t caps = ::cap_from_text(args[1].c_str());
  if (not caps) return mod_error(nam, "invalid capability string");
  int ret = 0;
  for (s::size_t i = 2; i < args.size(); ++i)
    if (::cap_set_file(args[i].c_str(), caps)) {
      mod_error(nam, args[i] + ": " + errno_text(errno));
      ret = 1;
    }
  ::cap_free(caps);
  return ret;
}

#else

int notavail(vec<str>& args, int min, int max) {
  if (not counted(args, min, max)) return 1;
  return mod_error(args[0], "not available on this system");
}
int bin_cap   (vec<str>& args, ExecContext&) { return notavail(args, 0, 1); }
int bin_getcap(vec<str>& args, ExecContext&) { return notavail(args, 1, -1); }
int bin_setcap(vec<str>& args, ExecContext&) { return notavail(args, 2, -1); }

#endif

}  // namespace

void register_cap_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/cap", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"cap",    bin_cap,    BINF_NONE});
    out.builtins.push_back(BuiltinDef{"getcap", bin_getcap, BINF_NONE});
    out.builtins.push_back(BuiltinDef{"setcap", bin_setcap, BINF_NONE});
  });
}

}  // namespace jfsh
