// The zselect builtin in this file is derived from zsh 5.9's
// Src/Modules/zselect.c.  zsh's copyright and licence:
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

#include <jfsh/modules/zselect.h>

#include <cerrno>
#include <sys/select.h>
#include <sys/time.h>

#include <jfsh/builtins/math.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/zselect: `zselect`, select(2) on file descriptors, as zsh's
// bin_zselect.

namespace jfsh {

namespace {

bool is_digit(char c) { return c >= '0' and c <= '9'; }

// zsh's handle_digits: `text` from `pos` is a descriptor for `set`.  An
// end of the shell's signal pipe is no fd of the user's: left out, and
// `self_pipe` set, for select's error on a closed fd.
bool handle_digits(strv nam, const str& text, s::size_t pos, fd_set& set, int& fdmax,
                   bool& self_pipe) {
  if (pos >= text.size() or not is_digit(text[pos])) {
    mod_error(nam, "expecting file descriptor: " + text.substr(pos));
    return false;
  }
  auto n = zstrtol(text, pos, 10);
  if (n.end != text.size()) {
    mod_error(nam, "garbage after file descriptor: " + text.substr(n.end));
    return false;
  }
  int fd = static_cast<int>(n.value);
  if (fd < 0 or fd >= FD_SETSIZE) {
    mod_error(nam, "expecting file descriptor: " + text.substr(pos));
    return false;
  }
  if (Signals.is_self_pipe(fd)) {
    self_pipe = true;
    return true;
  }
  FD_SET(fd, &set);
  if (fd + 1 > fdmax) fdmax = fd + 1;
  return true;
}

// zselect [-rwe] [-t timeout] [-a array | -A assoc] fd …: 0 when one is
// ready, 1 on a timeout or an error.  The ready ones go to $reply (or the
// -a array) as `-r 0 -w 1`, or to the -A association as fd → "rw".
int bin_zselect(vec<str>& args, ExecContext& ctx) {
  strv nam = args[0];
  fd_set fdset[3];
  for (auto& set : fdset) FD_ZERO(&set);
  int fdsetind = 0, fdmax = 0;
  bool self_pipe = false;   // (handle_digits)
  struct timeval tv{};
  struct timeval* tvptr = nullptr;
  str outarray = "reply";
  opt<str> outhash;
  constexpr char FDCHAR[] = "rwe";

  for (s::size_t ai = 1; ai < args.size(); ++ai) {
    const str* arg = &args[ai];
    if (arg->empty() or (*arg)[0] != '-') {
      if (not handle_digits(nam, *arg, 0, fdset[fdsetind], fdmax, self_pipe)) return 1;
      continue;
    }
    for (s::size_t p = 1; p < arg->size(); ++p) {
      char c = (*arg)[p];
      switch (c) {
      case 'a': case 'A': {
        // The name is the rest of the word, or the next word.
        str name;
        if (p + 1 < arg->size()) {
          name = arg->substr(p + 1);
        } else if (ai + 1 < args.size()) {
          name = args[++ai];
        } else {
          return mod_error(nam, str("argument expected after -") + c);
        }
        if ((not name.empty() and is_digit(name[0])) or not zsh_isident(name))
          return mod_error(nam, "invalid array name: " + name);
        if (c == 'a') outarray = name;
        else          outhash = name;
        p = arg->size();
      }

      break; case 'r':
        fdsetind = 0;

      break; case 'w':
        fdsetind = 1;

      break; case 'e':
        fdsetind = 2;

      break; case 't': {
        // In hundredths of a second, as $KEYTIMEOUT; 0 polls.
        s::size_t from = p + 1;
        if (from >= arg->size()) {
          if (ai + 1 >= args.size())
            return mod_error(nam, str("argument expected after -") + c);
          arg = &args[++ai];
          from = 0;
        }
        if (from >= arg->size() or not is_digit((*arg)[from]))
          return mod_error(nam, "number expected after -t");
        auto n = zstrtol(*arg, from, 10);
        if (n.end != arg->size())
          return mod_error(nam, "garbage after -t argument: " + arg->substr(n.end));
        tvptr = &tv;
        tv.tv_sec  = static_cast<long>(n.value / 100);
        tv.tv_usec = static_cast<int>((n.value % 100) * 10000);
        p = arg->size();
      }

      break; default:
        // Digits after options are descriptors.
        if (not handle_digits(nam, *arg, p, fdset[fdsetind], fdmax, self_pipe)) return 1;
        p = arg->size();
      }
    }
  }

  if (self_pipe) return mod_error(nam, "error on select: " + errno_text(EBADF));
  int i;
  errno = 0;
  do {
    i = ::select(fdmax, &fdset[0], &fdset[1], &fdset[2], tvptr);
  } while (i < 0 and errno == EINTR and not ctx.aborting);
  if (i <= 0) {
    if (i < 0) mod_error(nam, "error on select: " + errno_text(errno));
    return 1;
  }

  vec<str> out;
  for (int set = 0; set < 3; ++set) {
    bool doneit = false;
    for (int fd = 0; fd < fdmax; ++fd) {
      if (not FD_ISSET(fd, &fdset[set])) continue;
      str num = s::to_string(fd);
      if (outhash) {
        // Key/value pairs: the fd, and which of "rwe" it is ready for.
        bool found = false;
        for (s::size_t k = 0; k < out.size(); k += 2) {
          if (out[k] != num) continue;
          found = true;
          if (out[k + 1].find(FDCHAR[set]) == str::npos) out[k + 1] += FDCHAR[set];
          break;
        }
        if (not found) {
          out.push_back(num);
          out.emplace_back(1, FDCHAR[set]);
        }
      } else {
        if (not doneit) {
          out.push_back(str("-") + FDCHAR[set]);
          doneit = true;
        }
        out.push_back(num);
      }
    }
  }
  if (outhash) set_hparam(ctx, *outhash, s::move(out));
  else         (void)set_aparam(ctx, outarray, s::move(out));
  return 0;
}

}  // namespace

void register_zselect_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/zselect", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"zselect", bin_zselect, BINF_NONE, 0});
  });
}

}  // namespace jfsh
