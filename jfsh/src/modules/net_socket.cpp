// The zsocket builtin in this file is derived from zsh 5.9's
// Src/Modules/socket.c.  zsh's copyright and licence:
//
// Copyright (c) 2002 Peter Stephenson
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Peter Stephenson or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Peter Stephenson and the Zsh Development Group have been advised
// of the possibility of such damage.
//
// Peter Stephenson and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Peter Stephenson and the
// Zsh Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/net_socket.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/net/socket: `zsocket`, UNIX-domain stream sockets, as zsh's
// bin_zsocket.

namespace jfsh {

namespace {

// zsh's redup: `x` moved onto `y`; -1 when dup2 fails.
int redup(int x, int y) {
  if (x == y) return y;
  int ret = dup_onto(x, y) == -1 ? -1 : y;
  ::close(x);
  return ret;
}

// zsocket [-altv] [-d fd] [args]: `-l path` listens, `-a fd` accepts
// (`-t`: only when a connection is waiting), otherwise connects to the
// path.  The fd goes to $REPLY, or to the -d descriptor.
int bin_zsocket(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "ad:ltv", 0, 3, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  const str* arg0 = static_cast<s::size_t>(first) < args.size()
                    ? &args[static_cast<s::size_t>(first)] : nullptr;
  bool verbose = ops.isset('v'), test = ops.isset('t');
  int targetfd = 0;
  if (ops.isset('d')) {
    targetfd = s::atoi(ops.arg('d').c_str());
    if (not targetfd) return mod_error(nam, ops.arg('d') + " is an invalid argument to -d");
    if (fd_in_use_by_shell(targetfd))
      return mod_error(nam, "file descriptor " + s::to_string(targetfd)
                            + " is in use by the shell");
  }
  struct sockaddr_un soun{};
  int sfd;

  if (ops.isset('l')) {
    if (not arg0) return mod_error(nam, "-l requires an argument");
    sfd = ::socket(PF_UNIX, SOCK_STREAM, 0);
    if (sfd == -1) return mod_error(nam, "socket error: " + errno_text(errno) + " ");
    soun.sun_family = AF_UNIX;
    s::strncpy(soun.sun_path, arg0->c_str(), sizeof(soun.sun_path) - 1);
    if (::bind(sfd, reinterpret_cast<struct sockaddr*>(&soun), sizeof soun)) {
      mod_error(nam, str("could not bind to ") + soun.sun_path + ": " + errno_text(errno));
      ::close(sfd);
      return 1;
    }
    if (::listen(sfd, 1)) {
      mod_error(nam, "could not listen on socket: " + errno_text(errno));
      ::close(sfd);
      return 1;
    }
    // Moved out of the way, since no one will want to read from it.
    sfd = targetfd ? redup(sfd, targetfd) : movefd(sfd);
    if (sfd == -1)
      return mod_error(nam, "cannot duplicate fd " + s::to_string(sfd) + ": " + errno_text(errno));
    note_module_fd(sfd);
    (void)set_iparam_no_convert(ctx, "REPLY", sfd);
    if (verbose) s::printf("%s listener is on fd %d\n", soun.sun_path, sfd);
    return 0;
  }

  if (ops.isset('a')) {
    if (not arg0) return mod_error(nam, "-a requires an argument");
    int lfd = s::atoi(arg0->c_str());
    if (not lfd) return mod_error(nam, "invalid numerical argument");
    if (test) {
      struct pollfd pfd{lfd, POLLIN, 0};
      int ret = ::poll(&pfd, 1, 0);
      if (ret == 0) return 1;
      if (ret == -1) return mod_error(nam, "poll error: " + errno_text(errno));
    }
    socklen_t len = sizeof soun;
    int rfd;
    do {
      rfd = ::accept(lfd, reinterpret_cast<struct sockaddr*>(&soun), &len);
    } while (rfd < 0 and errno == EINTR and not ctx.aborting);
    if (rfd == -1) return mod_error(nam, "could not accept connection: " + errno_text(errno));
    if (targetfd) {
      sfd = redup(rfd, targetfd);
      if (sfd < 0) {
        mod_error(nam, "could not duplicate socket fd to " + s::to_string(targetfd) + ": "
                       + errno_text(errno));
        ctx.aborting = ctx.abort_line = true;
        return 1;
      }
    } else {
      sfd = rfd;
    }
    note_module_fd(sfd);
    (void)set_iparam_no_convert(ctx, "REPLY", sfd);
    if (verbose) s::printf("new connection from %s is on fd %d\n", soun.sun_path, sfd);
    return 0;
  }

  if (not arg0) return mod_error(nam, "zsocket requires an argument");
  sfd = ::socket(PF_UNIX, SOCK_STREAM, 0);
  if (sfd == -1) return mod_error(nam, "socket creation failed: " + errno_text(errno));
  soun.sun_family = AF_UNIX;
  s::strncpy(soun.sun_path, arg0->c_str(), sizeof(soun.sun_path) - 1);
  if (::connect(sfd, reinterpret_cast<struct sockaddr*>(&soun), sizeof soun)) {
    mod_error(nam, "connection failed: " + errno_text(errno));
    ::close(sfd);
    return 1;
  }
  if (targetfd) {
    if (redup(sfd, targetfd) < 0) {
      mod_error(nam, "could not duplicate socket fd to " + s::to_string(targetfd) + ": "
                     + errno_text(errno));
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    sfd = targetfd;
  }
  note_module_fd(sfd);
  (void)set_iparam_no_convert(ctx, "REPLY", sfd);
  if (verbose) s::printf("%s is now on fd %d\n", soun.sun_path, sfd);
  return 0;
}

}  // namespace

void register_net_socket_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/net/socket", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"zsocket", bin_zsocket, BINF_NONE});
  });
}

}  // namespace jfsh
