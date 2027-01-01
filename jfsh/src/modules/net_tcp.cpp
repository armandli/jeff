// The ztcp builtin and its sessions in this file are derived from zsh 5.9's
// Src/Modules/tcp.c.  zsh's copyright and licence:
//
// Copyright (c) 1998-2001 Peter Stephenson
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

#include <jfsh/modules/net_tcp.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>


#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/net/tcp: `ztcp`, TCP sessions the shell keeps track of, as zsh's
// bin_ztcp: IPv4, as zsh 5.9's is.

namespace jfsh {

namespace {

// zsh's struct tcp_session: the local address (filled for a listener)
// and the peer's (for an outgoing or accepted connection).
struct TcpSession {
  int                fd = -1;
  char               kind = 'O';   // L listening, I inbound, O outbound
  struct sockaddr_in sock{};
  struct sockaddr_in peer{};
};

vec<TcpSession>& sessions() {
  static vec<TcpSession> v;
  return v;
}

TcpSession* by_fd(int fd) {
  for (auto& t : sessions())
    if (t.fd == fd) return &t;
  return nullptr;
}

void tcp_close(int fd) {
  auto& v = sessions();
  for (auto it = v.begin(); it != v.end(); ++it)
    if (it->fd == fd) {
      if (fd >= 0) ::close(fd);
      forget_module_fd(fd);
      v.erase(it);
      return;
    }
}

int redup(int x, int y) {
  if (x == y) return y;
  int ret = dup_onto(x, y) == -1 ? -1 : y;
  ::close(x);
  return ret;
}

// A port by service name or number (network order); 0 when neither.
int port_of(const str& text) {
  if (struct servent* srv = ::getservbyname(text.c_str(), "tcp")) return srv->s_port;
  return htons(static_cast<s::uint16_t>(s::atoi(text.c_str())));
}

str host_name(const struct in_addr& addr) {
  if (struct hostent* h = ::gethostbyaddr(&addr, sizeof addr, AF_INET)) return h->h_name;
  return ::inet_ntoa(addr);
}

void listing(bool script) {
  for (const auto& t : sessions()) {
    if (t.fd == -1) continue;
    str localname = host_name(t.sock.sin_addr), remotename = host_name(t.peer.sin_addr);
    int lport = ntohs(t.sock.sin_port), rport = ntohs(t.peer.sin_port);
    if (script)
      s::printf("%d %c %s %d %s %d\n", t.fd, t.kind, localname.c_str(), lport,
                remotename.c_str(), rport);
    else
      s::printf("%s:%d %s %s:%d is on fd %d\n", localname.c_str(), lport,
                t.kind == 'L' ? "-<" : t.kind == 'I' ? "<-" : "->", remotename.c_str(), rport,
                t.fd);
  }
}

// ztcp [-acflLtv] [-d fd] [args]: connect to host [port] (telnet's by
// default), listen on a port (-l), accept on a listener (-a, -t only when
// one is waiting), close (-c [fd]), or list the sessions ([-L]).
int bin_ztcp(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "acd:flLtv", 0, 3, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  vec<str> rest(args.begin() + first, args.end());
  bool force = ops.isset('f'), verbose = ops.isset('v'), test = ops.isset('t');
  int targetfd = 0;
  if (ops.isset('d')) {
    targetfd = s::atoi(ops.arg('d').c_str());
    if (not targetfd) return mod_error(nam, ops.arg('d') + " is an invalid argument to -d");
  }

  if (ops.isset('c')) {
    if (rest.empty()) {
      while (not sessions().empty()) tcp_close(sessions().back().fd);
      return 0;
    }
    int fd = s::atoi(rest[0].c_str());
    if (not fd) return mod_error(nam, rest[0] + " is an invalid argument to -c");
    if (not by_fd(fd)) return mod_error(nam, "fd " + rest[0] + " not found in tcp table");
    (void)force;   // for a zftp control connection, which jfsh's zftp doesn't share
    tcp_close(fd);
    return 0;
  }

  if (ops.isset('l')) {
    if (rest.empty()) return mod_error(nam, "-l requires an argument");
    int lport = port_of(rest[0]);
    if (not lport) return mod_error(nam, "bad service name or port number");
    TcpSession t;
    t.kind = 'L';
    t.fd = ::socket(PF_INET, SOCK_STREAM, 0);
    if (t.fd < 0) return mod_error(nam, "unable to allocate a TCP session slot");
#ifdef SO_OOBINLINE
    int one = 1;
    ::setsockopt(t.fd, SOL_SOCKET, SO_OOBINLINE, &one, sizeof one);
#endif
    t.sock.sin_family = AF_INET;
    t.sock.sin_addr.s_addr = htonl(INADDR_ANY);
    t.sock.sin_port = static_cast<in_port_t>(lport);
    if (::bind(t.fd, reinterpret_cast<struct sockaddr*>(&t.sock), sizeof t.sock)) {
      mod_error(nam, "could not bind to port " + s::to_string(ntohs(static_cast<in_port_t>(lport)))
                     + ": " + errno_text(errno));
      ::close(t.fd);
      return 1;
    }
    if (::listen(t.fd, 1)) {
      mod_error(nam, "could not listen on socket: " + errno_text(errno));
      ::close(t.fd);
      return 1;
    }
    // Moved out of the way, since no one will want to read from it.
    t.fd = targetfd ? redup(t.fd, targetfd) : movefd(t.fd);
    if (t.fd == -1) return mod_error(nam, "cannot duplicate fd -1: " + errno_text(errno));
    note_module_fd(t.fd);
    sessions().push_back(t);
    (void)set_iparam_no_convert(ctx, "REPLY", t.fd);
    if (verbose) s::printf("%d listener is on fd %d\n", ntohs(t.sock.sin_port), t.fd);
    return 0;
  }

  if (ops.isset('a')) {
    if (rest.empty()) return mod_error(nam, "-a requires an argument");
    int lfd = s::atoi(rest[0].c_str());
    if (not lfd) return mod_error(nam, "invalid numerical argument");
    TcpSession* l = by_fd(lfd);
    if (not l) return mod_error(nam, "fd " + rest[0] + " is not registered as a tcp connection");
    if (l->kind != 'L') return mod_error(nam, "tcp connection not a listener");
    if (test) {
      struct pollfd pfd{lfd, POLLIN, 0};
      int ret = ::poll(&pfd, 1, 0);
      if (ret == 0) return 1;
      if (ret == -1) return mod_error(nam, "poll error: " + errno_text(errno));
    }
    TcpSession t;
    t.kind = 'I';
    socklen_t len = sizeof t.peer;
    int rfd;
    do {
      rfd = ::accept(lfd, reinterpret_cast<struct sockaddr*>(&t.peer), &len);
    } while (rfd < 0 and errno == EINTR and not ctx.aborting);
    if (rfd == -1) return mod_error(nam, "could not accept connection: " + errno_text(errno));
    t.fd = targetfd ? redup(rfd, targetfd) : rfd;
    if (t.fd < 0) {
      mod_error(nam, "could not duplicate socket fd to " + s::to_string(targetfd) + ": "
                     + errno_text(errno));
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    note_module_fd(t.fd);
    sessions().push_back(t);
    (void)set_iparam_no_convert(ctx, "REPLY", t.fd);
    if (verbose) s::printf("%d is on fd %d\n", ntohs(t.peer.sin_port), t.fd);
    return 0;
  }

  if (rest.empty()) {
    listing(ops.isset('L'));
    return 0;
  }
  int destport = rest.size() > 1 ? port_of(rest[1]) : htons(23);
  const str& desthost = rest[0];
  struct hostent* zthost = ::gethostbyname(desthost.c_str());
  if (not zthost or zthost->h_addrtype != AF_INET)
    return mod_error(nam, "host resolution failure: " + desthost);
  vec<struct in_addr> addrs;
  // (macOS leaves the list's pointers unaligned.)
  auto list = reinterpret_cast<const char*>(zthost->h_addr_list);
  for (s::size_t at = 0;; at += sizeof(char*)) {
    const char* a = nullptr;
    s::memcpy(&a, list + at, sizeof a);
    if (not a) break;
    if (zthost->h_length != 4) mod_error(nam, "address length mismatch");
    struct in_addr in{};
    s::memcpy(&in, a, sizeof in);
    addrs.push_back(in);
  }
  TcpSession t;
  t.fd = ::socket(PF_INET, SOCK_STREAM, 0);
  if (t.fd < 0) return mod_error(nam, "socket creation failed: " + errno_text(errno));
#ifdef SO_OOBINLINE
  int one = 1;
  ::setsockopt(t.fd, SOL_SOCKET, SO_OOBINLINE, &one, sizeof one);
#endif
  int err = 1;
  for (s::size_t i = 0; err and i < addrs.size(); ++i) {
    t.peer.sin_family = AF_INET;
    t.peer.sin_port = static_cast<in_port_t>(destport);
    t.peer.sin_addr = addrs[i];
    do {
      err = ::connect(t.fd, reinterpret_cast<struct sockaddr*>(&t.peer), sizeof t.peer);
    } while (err and errno == EINTR and not ctx.aborting);
  }
  if (err) {
    mod_error(nam, "connection failed: " + errno_text(errno));
    ::close(t.fd);
    return 1;
  }
  if (targetfd) {
    t.fd = redup(t.fd, targetfd);
    if (t.fd < 0) {
      mod_error(nam, "could not duplicate socket fd to " + s::to_string(targetfd) + ": "
                     + errno_text(errno));
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
  }
  note_module_fd(t.fd);
  sessions().push_back(t);
  (void)set_iparam_no_convert(ctx, "REPLY", t.fd);
  if (verbose) s::printf("%s:%d is now on fd %d\n", desthost.c_str(), destport, t.fd);
  return 0;
}

}  // namespace

void register_net_tcp_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/net/tcp", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"ztcp", bin_ztcp, BINF_NONE});
  });
}

}  // namespace jfsh
