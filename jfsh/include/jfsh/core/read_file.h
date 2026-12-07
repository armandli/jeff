#ifndef JFSH_CORE_READ_FILE_H
#define JFSH_CORE_READ_FILE_H
// jfsh/core/read_file.h — the whole of a file, read on a close-on-exec fd
// (scripts, sourced files, $mapfile).

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <optional>
#include <string>

#include <jfsh/core/aliases.h>

namespace jfsh {

// A file's text and the fd it was read from, still open (close-on-exec)
// for the caller to keep or close.
struct ReadFile {
  str text;
  int fd = -1;
};

// What `path` holds, up to the first read error, with its fd left open;
// nothing, with errno set, when it can't be opened or is a directory
// (EISDIR).  The path is opened once: a fifo has no second writer.
inline opt<ReadFile> read_file_keep(const str& path) {
  int fd = ::open(path.c_str(), O_RDONLY | O_NOCTTY | O_CLOEXEC);
  if (fd < 0) return s::nullopt;
  struct stat st{};
  if (::fstat(fd, &st) == 0 and S_ISDIR(st.st_mode)) {
    ::close(fd);
    errno = EISDIR;
    return s::nullopt;
  }
  ReadFile f{{}, fd};
  char buf[65536];
  for (;;) {
    ssize_t n = ::read(fd, buf, sizeof buf);
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) break;
    f.text.append(buf, static_cast<s::size_t>(n));
  }
  return f;
}

// What `path` holds, as read_file_keep, its fd closed.
inline opt<str> read_file(const str& path) {
  auto f = read_file_keep(path);
  if (not f) return s::nullopt;
  int saved = errno;
  ::close(f->fd);
  errno = saved;
  return s::move(f->text);
}

}  // namespace jfsh

#endif  // JFSH_CORE_READ_FILE_H
