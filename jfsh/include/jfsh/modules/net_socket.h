#ifndef JFSH_MODULES_NET_SOCKET_H
#define JFSH_MODULES_NET_SOCKET_H
// jfsh/modules/net_socket.h — the `zsh/net/socket` module (M11 Phase 11a).
//
// Contributes `zsocket`, UNIX-domain stream sockets, as zsh's:
//
//   zsocket [-v] [-d fd] path        — connect;  $REPLY = fd
//   zsocket -l [-v] [-d fd] path     — listen;   $REPLY = fd (10 or above)
//   zsocket -a [-tv] [-d fd] listenfd — accept;  $REPLY = fd
//
// `-d fd` puts the socket on that descriptor; `-t` accepts only when a
// connection is waiting (1 otherwise).  Close one with `exec {fd}>&-`.

#include <jfsh/modules/module.h>

namespace jfsh {

void register_net_socket_module(ModuleManager& mm);

}  // namespace jfsh

#endif  // JFSH_MODULES_NET_SOCKET_H
