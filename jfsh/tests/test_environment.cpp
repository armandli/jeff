// The environment the suite's expected values were taken in, whatever the
// shell running the tests has: a umask of 022 (the modes of files the
// tests make) and /bin before /usr/bin on $PATH (`=ls` is /bin/ls, as on
// macOS and on Linux with /bin a link to /usr/bin, where Ubuntu's default
// $PATH has /usr/bin first).  Set before main, so every Shell and every
// process a test starts sees it.

#include <cstdlib>
#include <sys/stat.h>

#include <jfsh/core/aliases.h>

namespace jfsh {
namespace {

[[maybe_unused]] const bool kTestEnvironment = [] {
  ::umask(022);
  const char* path = s::getenv("PATH");
  str fixed = "/bin:/usr/bin";
  if (path and *path) fixed += str(":") + path;
  ::setenv("PATH", fixed.c_str(), 1);
  return true;
}();

}  // namespace
}  // namespace jfsh
