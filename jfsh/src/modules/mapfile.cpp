// The $mapfile parameter in this file is derived from zsh 5.9's
// Src/Modules/mapfile.c.  zsh's copyright and licence:
//
// Copyright (c) 1999 Sven Wischnowsky, Peter Stephenson
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Sven Wischnowsky, Peter Stephenson or the Zsh
// Development Group be liable to any party for direct, indirect, special,
// incidental, or consequential damages arising out of the use of this
// software and its documentation, even if Sven Wischnowsky, Peter Stephenson
// and the Zsh Development Group have been advised of the possibility of such
// damage.
//
// Sven Wischnowsky, Peter Stephenson and the Zsh Development Group
// specifically disclaim any warranties, including, but not limited to, the
// implied warranties of merchantability and fitness for a particular
// purpose.  The software provided hereunder is on an "as is" basis, and Sven
// Wischnowsky, Peter Stephenson and the Zsh Development Group have no
// obligation to provide maintenance, support, updates, enhancements, or
// modifications.

#include <jfsh/modules/mapfile.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/mapfile: `$mapfile`, the files of the current directory as an
// associative array, as zsh's getpmmapfile, scanpmmapfile and
// setpmmapfile.  Each element is read or written when it is used; nothing
// is cached.

namespace jfsh {

namespace {

// setpmmapfile: the file is opened (made) read-write and given the value
// through a mapping, which an empty value can't have, so then the file is
// only made, left as it was.  A failure says nothing.
void write_file(const str& path, strv text) {
  int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_NOCTTY, 0666);
  if (fd < 0) return;
  if (not text.empty()) {
    if (::ftruncate(fd, static_cast<off_t>(text.size())) < 0)
      zwarnf("ftruncate failed: %s", errno_text(errno).c_str());
    off_t at = 0;
    while (not text.empty()) {
      ssize_t n = ::pwrite(fd, text.data(), text.size(), at);
      if (n < 0 and errno == EINTR) continue;
      if (n <= 0) break;
      text.remove_prefix(static_cast<s::size_t>(n));
      at += n;
    }
  }
  ::close(fd);
}

// get_contents: what mmap gives, so nothing (an unset element) for a file
// that can't be opened, a directory, or an empty file.
opt<str> read_contents(const str& path) {
  int fd = ::open(path.c_str(), O_RDONLY | O_NOCTTY);
  if (fd < 0) return s::nullopt;
  struct stat st{};
  if (::fstat(fd, &st) or not S_ISREG(st.st_mode) or st.st_size == 0) {
    ::close(fd);
    return s::nullopt;
  }
  str out;
  char buf[65536];
  ssize_t n;
  while ((n = ::read(fd, buf, sizeof buf)) != 0) {
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    out.append(buf, static_cast<s::size_t>(n));
  }
  ::close(fd);
  return out;
}

// scanpmmapfile: every name in the directory but `.` and `..`, each with
// an empty value (reading every file would be grotesquely wasteful).
umap<str, str> scan_cwd() {
  umap<str, str> h;
  DIR* d = ::opendir(".");
  if (not d) return h;
  while (struct dirent* e = ::readdir(d)) {
    str name = e->d_name;
    if (name == "." or name == "..") continue;
    h[s::move(name)];
  }
  ::closedir(d);
  return h;
}

}  // namespace

void register_mapfile_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/mapfile", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    Param& p = ctx.params.assign("mapfile", umap<str, str>{},
                                 PM_HASH | PM_SPECIAL | PM_HIDE | PM_HIDEVAL);
    p.handlers = s::make_unique<ParamHandlers>();
    p.handlers->get_hash   = [] { return scan_cwd(); };
    p.handlers->get_elem   = [](const str& key) { return read_contents(key); };
    p.handlers->set_elem   = [](const str& key, str value) { write_file(key, value); };
    p.handlers->unset_elem = [](const str& key) { (void)::unlink(key.c_str()); };
    // `mapfile=(file text …)` writes each file.
    p.handlers->set_array = [](vec<str> words) {
      for (s::size_t k = 0; k + 1 < words.size(); k += 2) write_file(words[k], words[k + 1]);
    };
    out.params.emplace_back("mapfile");
    out.on_unload = [ctxp] { drop_module_param(ctxp->params, "mapfile"); };
  });
}

}  // namespace jfsh
