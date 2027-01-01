#ifndef JFSH_AGENT_LIBCURL_H
#define JFSH_AGENT_LIBCURL_H
// jfsh/agent/libcurl.h — libcurl, loaded when the router or the agent first
// makes a request.
//
// Linked to the program it was the larger half of the shell's start (it
// brings in some thirty libraries on Linux, CFNetwork's on macOS), which
// every script paid for.  The functions have curl.h's own types.

#include <curl/curl.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct Libcurl {
  decltype(&curl_easy_init)       easy_init;
  decltype(&curl_easy_setopt)     easy_setopt;
  decltype(&curl_easy_perform)    easy_perform;
  decltype(&curl_easy_cleanup)    easy_cleanup;
  decltype(&curl_easy_strerror)   easy_strerror;
  decltype(&curl_slist_append)    slist_append;
  decltype(&curl_slist_free_all)  slist_free_all;

  // Loads JFSH_LIBCURL (cmake/Dependencies.cmake) the first time; an error
  // of `kind` when it can't, and the next call tries again.  Call it in the
  // shell itself, as the prompt's loop does, not in a child it forked:
  // macOS's frameworks don't allow being started there.
  static Result<const Libcurl*> load(ErrorKind kind);
};

}  // namespace jfsh

#endif  // JFSH_AGENT_LIBCURL_H
