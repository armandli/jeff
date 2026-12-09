// The zpty builtin and its pty reads and writes in this file are derived
// from zsh 5.9's Src/Modules/zpty.c.  zsh's copyright and licence:
//
// Copyright (c) 2000 Sven Wischnowsky
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Sven Wischnowsky or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Sven Wischnowsky and the Zsh Development Group have been advised
// of the possibility of such damage.
//
// Sven Wischnowsky and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Sven Wischnowsky and the
// Zsh Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/zpty.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include <algorithm>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/modules/support.h>

// zsh/zpty: commands on pseudo-terminals, as zsh's bin_zpty, ptyread
// and ptywrite.  The command runs in a forked copy of the shell on
// the pty's slave side; the shell keeps the master.

namespace jfsh {

namespace {

struct Pty {
  str      name;
  vec<str> cmd;
  str      old;              // what a -r that found no match read
  int      fd  = -1;         // master
  pid_t    pid = -1;
  int      status = 0;
  int      read = -1;        // a byte checkptycmd read ahead, or -1
  bool     echo = false;
  bool     nonblock = false;
  bool     done = false;     // the command has been reaped
  bool     fin = false;      // zsh's fin: the command is gone
};

vec<Pty>& ptys() {
  static vec<Pty> v;
  return v;
}


Pty* find(const str& name) {
  auto& v = ptys();
  auto it = s::find_if(v.begin(), v.end(), [&](const Pty& p) { return p.name == name; });
  return it == v.end() ? nullptr : &*it;
}

void reap(Pty& p, bool wait) {
  if (p.done or p.pid < 0) return;
  int st = 0;
  pid_t r;
  do r = ::waitpid(p.pid, &st, wait ? 0 : WNOHANG);
  while (r < 0 and errno == EINTR);
  if (r == p.pid) {
    p.done = true;
    p.status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
  }
}

void remove(Pty& p) {
  if (p.fd >= 0) ::close(p.fd);
  if (not p.done and p.pid > 0) {
    ::kill(p.pid, SIGHUP);
    reap(p, true);
  }
  auto& v = ptys();
  v.erase(v.begin() + (&p - v.data()));
}

str join(const vec<str>& words) {
  str out;
  for (const auto& w : words) out += (out.empty() ? "" : " ") + w;
  return out;
}

int start(ExecContext& ctx, const str& name, const vec<str>& cmd, bool echo, bool nonblock) {
  if (find(name)) return mod_error("zpty", "pty command name already used: " + name);
  // Parsed before the fork, as zsh's newptycmd does: a parse error is the
  // builtin's failure, and the child runs at once after its handshake.
  auto prog = ctx.executor->parse_string(join(cmd));
  if (not prog) {
    ctx.executor->report_parse_error(prog.error());
    return 1;
  }
  s::fflush(nullptr);
  int master = -1;
  pid_t pid = ::forkpty(&master, nullptr, nullptr, nullptr);
  if (pid < 0) return mod_error("zpty", "can't open pseudo terminal: " + errno_text(errno));
  if (pid == 0) {
    if (not echo) {
      struct termios t{};
      if (::tcgetattr(STDIN_FILENO, &t) == 0) {
        t.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        ::tcsetattr(STDIN_FILENO, TCSANOW, &t);
      }
    }
    for (int sig : {SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU, SIGCHLD, SIGPIPE, SIGHUP})
      ::signal(sig, SIG_DFL);
    // newptycmd's handshake: one NUL byte once the terminal is set up,
    // which the parent waits for.
    char syncch = 0;
    ssize_t w;
    do {
      w = ::write(STDOUT_FILENO, &syncch, 1);
    } while (w != 1 and (errno == EWOULDBLOCK or errno == EAGAIN or errno == EINTR));
    int rc = ctx.executor->exec_parsed(**prog);
    if (ctx.exiting) rc = ctx.exit_val;
    s::fflush(nullptr);
    ::_exit(rc);
  }
  ::fcntl(master, F_SETFD, FD_CLOEXEC);
  if (nonblock) ::fcntl(master, F_SETFL, ::fcntl(master, F_GETFL) | O_NONBLOCK);
  Pty p;
  p.name = name;
  p.cmd  = cmd;
  p.fd   = master;
  p.pid  = pid;
  p.echo = echo;
  p.nonblock = nonblock;
  // Newest first, as zsh lists them.
  ptys().insert(ptys().begin(), s::move(p));
  // The child's handshake byte (waiting for it on a non-blocking pty).
  char syncch;
  ssize_t r;
  while ((r = ::read(master, &syncch, 1)) != 1
         and (errno == EWOULDBLOCK or errno == EAGAIN or errno == EINTR)) {
    struct pollfd pf{master, POLLIN, 0};
    (void)::poll(&pf, 1, 100);
  }
  (void)set_iparam_no_convert(ctx, "REPLY", master);
  return 0;
}

// zsh's checkptycmd: whether the command has finished, found by reading
// a byte ahead (kept for the next read) and, when there is none, whether
// the process is still there.
void checkptycmd(Pty& p) {
  if (p.read != -1 or p.fin) return;
  // Only when there is something to read (or the end): zsh's read here
  // returns at once on its pty, and a blocking one would wait for output.
  struct pollfd pf{p.fd, POLLIN, 0};
  if (::poll(&pf, 1, 0) <= 0) {   // nothing yet (or interrupted)
    reap(p, false);
    if (p.done) {
      p.fin = true;
      ::close(p.fd);
      p.fd = -1;
    }
    return;
  }
  char c;
  if (::read(p.fd, &c, 1) <= 0) {
    // Gone: reaped here (a zombie still answers kill) or by the shell.
    reap(p, false);
    if (p.done or ::kill(p.pid, 0) < 0) {
      p.fin = true;
      ::close(p.fd);
      p.fd = -1;
    }
    return;
  }
  p.read = static_cast<unsigned char>(c);
}

bool interrupted(const ExecContext& ctx) {
  return ctx.aborting or ctx.returning or ctx.break_level;
}

// zsh's ptywritestr: 0 when something was written, else fin + 1.
int ptywritestr(ExecContext& ctx, Pty& p, strv text) {
  s::size_t all = 0;
  while (not interrupted(ctx) and not text.empty()) {
    ssize_t written = ::write(p.fd, text.data(), text.size());
    if (written < 0 and p.nonblock and (errno == EWOULDBLOCK or errno == EAGAIN))
      return all ? 0 : 1;
    if (written < 0) {
      checkptycmd(p);
      if (p.fin) break;
      // Wait for room rather than spin.
      struct pollfd pf{p.fd, POLLOUT, 0};
      (void)::poll(&pf, 1, 100);
      written = 0;
    }
    all += static_cast<s::size_t>(written);
    text.remove_prefix(static_cast<s::size_t>(written));
  }
  return all ? 0 : p.fin + 1;
}

// zsh's ptywrite: the words with blanks between and a newline after
// (none with -n), or without words standard input.
int ptywrite(ExecContext& ctx, Pty& p, const vec<str>& words, bool nonl) {
  if (not words.empty()) {
    for (s::size_t i = 0; i < words.size(); ++i)
      if (ptywritestr(ctx, p, words[i]) or (i + 1 < words.size() and ptywritestr(ctx, p, " ")))
        return 1;
    if (not nonl and ptywritestr(ctx, p, "\n")) return 1;
    return 0;
  }
  char buf[BUFSIZ];
  ssize_t n;
  while ((n = ::read(STDIN_FILENO, buf, sizeof buf)) > 0)
    if (ptywritestr(ctx, p, strv(buf, static_cast<s::size_t>(n)))) return 1;
  return 0;
}

void write_out(strv text) {
  while (not text.empty()) {
    ssize_t n = ::write(STDOUT_FILENO, text.data(), text.size());
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) break;
    text.remove_prefix(static_cast<s::size_t>(n));
  }
}

constexpr s::size_t READ_MAX = 1024 * 1024;

// zsh's ptyread: a line, or with a pattern what was read up to where the
// whole of it matches.  -t reads only what is there; -m makes a read that
// ends without a match fail.  Without a parameter it goes to standard
// output.  0 when something was read (and, with -m, matched), else fin + 1;
// with a pattern on a non-blocking pty that has run dry, 1, keeping what
// was read for the next time.
int ptyread(ExecContext& ctx, strv nam, Pty& p, const vec<str>& args, bool noblock,
            bool mustmatch) {
  opt<CompiledPattern> prog;
  if (args.size() > 1) {
    if (args.size() > 2) return mod_error(nam, "too many arguments");
    prog = CompiledPattern::compile(args[1], false, ctx.opts.extended_glob());
  } else {
    s::fflush(stdout);
  }
  str buf = s::move(p.old);
  p.old.clear();
  bool seen = false, matchok = false;
  ssize_t ret = 0;
  if (p.read != -1) {
    buf += static_cast<char>(p.read);
    seen = true;
    p.read = -1;
  }
  int err = 0;
  do {
    if (noblock and p.read == -1) {
      struct pollfd pf{p.fd, POLLIN, 0};
      if (p.fd < 0 or ::poll(&pf, 1, 0) == 0) break;
    }
    if (not ret) {
      checkptycmd(p);
      if (p.fin) break;
    }
    char c;
    if (p.read != -1 or (ret = ::read(p.fd, &c, 1)) == 1) {
      if (p.read != -1) {
        ret = 1;
        c = static_cast<char>(p.read);
        p.read = -1;
      }
      buf += c;
      seen = true;
      if (args.empty() and buf.size() >= 255) {
        write_out(buf);
        buf.clear();
      }
    }
    err = ret < 0 ? errno : 0;
    if (not prog) {
      if (ret <= 0 or (not args.empty() and not buf.empty() and buf.back() == '\n')) break;
    } else if (ret < 0 and err != EWOULDBLOCK and err != EAGAIN) {
      break;
    }
  } while (not interrupted(ctx) and buf.size() < READ_MAX
           and not (prog and ret and (matchok = prog->matches(buf))));
  if (prog and ret < 0 and (err == EWOULDBLOCK or err == EAGAIN)) {
    p.old = s::move(buf);
    return 1;
  }
  if (not args.empty())
    (void)ctx.executor->assign_var(args[0], buf);
  else if (not buf.empty())
    write_out(buf);
  if (seen and (not prog or matchok or not mustmatch)) return 0;
  return p.fin + 1;
}

// zpty [-e] [-b] name command …, zpty -d [name …], zpty -w [-n] name
// [string …], zpty -r [-mt] name [param [pattern]], zpty -t name, zpty
// [-L].
int bin_zpty(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "ebdmrwLnt", 0, -1, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  vec<str> rest(args.begin() + first, args.end());
  auto o = [&](char c) { return ops.isset(c); };
  if ((o('r') and o('w'))
      or ((o('r') or o('w')) and (o('d') or o('e') or o('b') or o('L')))
      or (o('w') and (o('t') or o('m')))
      or (o('n') and (o('b') or o('e') or o('r') or o('t') or o('d') or o('L') or o('m')))
      or (o('d') and (o('b') or o('e') or o('L') or o('t') or o('m')))
      or (o('L') and (o('b') or o('e') or o('m'))))
    return mod_error(nam, "illegal option combination");
  if (o('r') or o('w')) {
    if (rest.empty()) return mod_error(nam, "missing pty command name");
    Pty* p = find(rest[0]);
    if (not p) return mod_error(nam, "no such pty command: " + rest[0]);
    if (p->fin) return 2;
    vec<str> more(rest.begin() + 1, rest.end());
    return o('r') ? ptyread(ctx, nam, *p, more, o('t'), o('m'))
                  : ptywrite(ctx, *p, more, o('n'));
  }
  if (o('d')) {
    if (rest.empty()) {
      while (not ptys().empty()) remove(ptys().back());
      return 0;
    }
    int ret = 0;
    for (const auto& n : rest) {
      if (Pty* p = find(n)) {
        remove(*p);
      } else {
        mod_error(nam, "no such pty command: " + n);
        ret = 1;
      }
    }
    return ret;
  }
  if (o('t')) {
    if (rest.empty()) return mod_error(nam, "missing pty command name");
    Pty* p = find(rest[0]);
    if (not p) return mod_error(nam, "no such pty command: " + rest[0]);
    checkptycmd(*p);
    return p->fin;
  }
  if (not rest.empty()) {
    if (rest.size() < 2) return mod_error(nam, "missing command");
    return start(ctx, rest[0], vec<str>(rest.begin() + 1, rest.end()), o('e'), o('b'));
  }
  for (auto& p : ptys()) {
    checkptycmd(p);
    if (o('L'))
      s::printf("%.*s %s%s%s ", static_cast<int>(nam.size()), nam.data(), p.echo ? "-e " : "",
                p.nonblock ? "-b " : "", p.name.c_str());
    else if (p.fin)
      s::printf("(finished) %s: ", p.name.c_str());
    else
      s::printf("(%d) %s: ", static_cast<int>(p.pid), p.name.c_str());
    for (s::size_t i = 0; i < p.cmd.size(); ++i)
      s::printf("%s%s", shell_quote(p.cmd[i]).c_str(), i + 1 < p.cmd.size() ? " " : "");
    s::putchar('\n');
  }
  return 0;
}

}  // namespace

void register_zpty_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/zpty", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"zpty", bin_zpty, BINF_NONE});
    out.on_unload = [] {
      while (not ptys().empty()) remove(ptys().back());
    };
  });
}

}  // namespace jfsh
