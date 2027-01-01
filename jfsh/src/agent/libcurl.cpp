#include <jfsh/agent/libcurl.h>

#include <dlfcn.h>

#include <jfsh/core/aliases.h>

namespace jfsh {

Result<const Libcurl*> Libcurl::load(ErrorKind kind) {
  static Libcurl lib{};
  static bool    loaded = false;
  if (loaded) return &lib;

  auto failed = [kind] {
    const char* why = ::dlerror();
    return s::unexpected(
      ShellError{kind, str("can't load libcurl: ") + (why ? why : JFSH_LIBCURL)});
  };
  // (Never closed: it stays for the next request.)
  void* handle = ::dlopen(JFSH_LIBCURL, RTLD_NOW | RTLD_LOCAL);
  if (not handle) return failed();
  auto find = [handle](auto& fn, const char* name) {
    fn = reinterpret_cast<s::remove_reference_t<decltype(fn)>>(::dlsym(handle, name));
    return fn != nullptr;
  };
  if (not find(lib.easy_init, "curl_easy_init") or not find(lib.easy_setopt, "curl_easy_setopt")
      or not find(lib.easy_perform, "curl_easy_perform")
      or not find(lib.easy_cleanup, "curl_easy_cleanup")
      or not find(lib.easy_strerror, "curl_easy_strerror")
      or not find(lib.slist_append, "curl_slist_append")
      or not find(lib.slist_free_all, "curl_slist_free_all")) {
    auto error = failed();
    ::dlclose(handle);
    return error;
  }
  loaded = true;
  return &lib;
}

}  // namespace jfsh
