// The clone builtin in this file is derived from zsh 5.9's
// Src/Modules/clone.c.  zsh's copyright and licence:
//
// Copyright (c) 1997 Zoltán Hidvégi
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Zoltán Hidvégi or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Zoltán Hidvégi and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Zoltán Hidvégi and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Zoltán Hidvégi and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/clone.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/clone: `clone tty`, as zsh's bin_clone.  Both processes return
// from the builtin and go on with the same code: the parent with $! set
// to the child, the child in a new session on the terminal.

namespace jfsh {

namespace {

int bin_clone(vec<str>& args, ExecContext& ctx) {
  if (args.size() < 2) return mod_error(args[0], "not enough arguments");
  if (args.size() > 2) return mod_error(args[0], "too many arguments");
  strv nam = args[0];
  const str& tty = args[1];
  int ttyfd = ::open(tty.c_str(), O_RDWR | O_NOCTTY);
  if (ttyfd < 0) return mod_error(nam, tty + ": " + errno_text(errno));
  s::fflush(nullptr);
  pid_t pid = ::fork();
  if (pid == 0) {
    ctx.jobs.clear();
    pid_t mypid = ::getpid();
    if (::setsid() != mypid) mod_error(nam, "failed to create new session: " + errno_text(errno));
    ::dup2(ttyfd, 0);
    ::dup2(ttyfd, 1);
    ::dup2(ttyfd, 2);
    if (ttyfd > 2) ::close(ttyfd);
    // A controlling terminal.
    int cttyfd = ::open(tty.c_str(), O_RDWR);
    if (cttyfd == -1) {
      mod_error(nam, errno_text(errno));
    } else {
#ifdef TIOCSCTTY
      ::ioctl(cttyfd, TIOCSCTTY, 0);
#endif
      ::close(cttyfd);
    }
    cttyfd = ::open("/dev/tty", O_RDWR);
    if (cttyfd == -1)
      mod_error(nam, "could not make " + tty + " my controlling tty, job control disabled");
    else
      ::close(cttyfd);
    ctx.shell_pid = mypid;
    if (auto p = ctx.params.lookup_raw("PPID")) p->get().set(static_cast<s::int64_t>(::getppid()));
    (void)ctx.params.set_scalar("TTY", tty);
  } else {
    ::close(ttyfd);
  }
  if (pid < 0) {
    mod_error(nam, "fork failed: " + errno_text(errno));
    ctx.aborting = ctx.abort_line = true;
    return 1;
  }
  if (pid > 0) ctx.last_bg_pid = pid;
  return 0;
}

}  // namespace

void register_clone_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/clone", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"clone", bin_clone, BINF_NONE});
  });
}

}  // namespace jfsh
