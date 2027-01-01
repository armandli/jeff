// The `read` builtin.

// The splitting of the line into words is derived from zsh 5.9's bin_read
// (Src/builtin.c).  zsh's copyright and licence:
//
// The Z Shell is copyright (c) 1992-2017 Paul Falstad, Richard Coleman,
// Zoltán Hidvégi, Andrew Main, Peter Stephenson, Sven Wischnowsky, and
// others.  All rights reserved.  Individual authors, whether or not
// specifically named, retain copyright in all changes; in what follows, they
// are referred to as `the Zsh Development Group'.  This is for convenience
// only and this body has no legal status.  The Z shell is distributed under
// the following licence; any provisions made in individual files take
// precedence.
//
// Permission is hereby granted, without written agreement and without
// licence or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall the Zsh Development Group be liable to any party for
// direct, indirect, special, incidental, or consequential damages arising out
// of the use of this software and its documentation, even if the Zsh
// Development Group have been advised of the possibility of such damage.
//
// The Zsh Development Group specifically disclaim any warranties, including,
// but not limited to, the implied warranties of merchantability and fitness
// for a particular purpose.  The software provided hereunder is on an "as is"
// basis, and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/subst.h>

namespace jfsh {

namespace {

// Terminal modes for -s (no echo) and -k/-q (a character at a time), put
// back when the read ends.
struct TtyModes {
  int            fd = -1;
  struct termios saved{};

  void set(int f, bool no_echo, bool raw) {
    if (not (no_echo or raw) or not ::isatty(f)) return;
    struct termios t{};
    if (::tcgetattr(f, &t) != 0) return;
    fd = f;
    saved = t;
    if (no_echo) t.c_lflag &= ~static_cast<tcflag_t>(ECHO | ECHONL);
    // zsh's setcbreak: a character at a time, still echoed.
    if (raw) {
      t.c_lflag &= ~static_cast<tcflag_t>(ICANON);
      t.c_cc[VMIN]  = 1;
      t.c_cc[VTIME] = 0;
    }
    ::tcsetattr(fd, TCSADRAIN, &t);
  }
  ~TtyModes() {
    if (fd >= 0) ::tcsetattr(fd, TCSADRAIN, &saved);
  }
};

// Interrupted: Ctrl-C, or a trap that made the shell exit.
enum class Got : int { Char, End, Timeout, Interrupted };

using Clock = s::chrono::steady_clock;

// One byte from `fd`, waiting at most `timeout` seconds (negative: no
// limit).  With `watch` (a trap is set, or this is the last stage of a
// pipeline the shell runs itself under job control) the wait also polls
// the signal self-pipe, so a signal is handled at once
// (Executor::wait_for_input), with no window before the read: its trap
// runs (CHLD too), and a stage stopped by Ctrl-Z is continued.  Without a
// self-pipe (a subshell) a trapped signal's EINTR does the same.  A trap
// other than CHLD's ends a `-t` read as a timeout, as in zsh.  `deadline`
// is when the timeout ends.  `ready` counts the bytes found waiting
// (FIONREAD), which are read without polling, as they can't block.
Got read_byte(ExecContext& ctx, int fd, double timeout, Clock::time_point deadline,
              bool watch, int& ready, char& c) {
  auto handle = [&] {
    // A `-t` read holds a job's end, its report and the CHLD trap, until
    // it is done (zsh's read_poll queues SIGCHLD; builtin_read handles it
    // then), also when another trap runs meanwhile (that one first).  The
    // wake is taken before looking, so a signal coming between isn't lost.
    bool held = timeout >= 0 and ctx.signals.pending(SIGCHLD);
    if (held) {
      ctx.signals.drain_wake();
      if (not ctx.signals.pending_besides(SIGCHLD)) return Got::Char;
      ctx.signals.clear_pending(SIGCHLD);
    }
    // (Not the CHLD trap: zsh's read goes on after it.)
    bool trapped = ctx.signals.pending_trapped(SIGCHLD) != 0;
    if (ctx.executor and held) ctx.executor->handle_signals();
    else if (ctx.executor)     ctx.executor->wait_for_input();
    if (held) ctx.signals.note(SIGCHLD);
    // (A trap's `return` ends the read too, as in zsh.)
    if (ctx.exiting or ctx.aborting or ctx.returning) return Got::Interrupted;
    return trapped and timeout >= 0 ? Got::Timeout : Got::Char;
  };
  for (;;) {
    int wake = watch ? ctx.signals.wake_fd() : -1;
    int waiting = 0;
    if (ready > 0) {
      --ready;
    } else if ((timeout >= 0 or wake >= 0) and ::ioctl(fd, FIONREAD, &waiting) == 0
               and waiting > 0) {
      ready = waiting - 1;
    } else if (timeout >= 0 or wake >= 0) {
      struct pollfd p[2]{{fd, POLLIN, 0}, {wake, POLLIN, 0}};
      int ms = -1;
      if (timeout >= 0) {
        auto left = s::chrono::ceil<s::chrono::milliseconds>(deadline - Clock::now());
        ms = static_cast<int>(s::max<s::int64_t>(left.count(), 0));
      }
      int n = ::poll(p, wake >= 0 ? 2 : 1, ms);
      if ((n < 0 and errno == EINTR)
          or (n > 0 and wake >= 0 and (p[1].revents & POLLIN) and not p[0].revents)) {
        if (Got g = handle(); g != Got::Char) return g;
        continue;
      }
      if (n == 0) return Got::Timeout;
      if (::ioctl(fd, FIONREAD, &waiting) == 0 and waiting > 0) ready = waiting - 1;
    }
    ssize_t n = ::read(fd, &c, 1);
    if (n < 0 and errno == EINTR) {
      if (Got g = handle(); g != Got::Char) return g;
      continue;
    }
    // A ^C that ended the writer too (`read x < <(cmd)`) is the shell's own
    // first, and not the end of the input.
    if (n == 0 and ctx.signals.pending(SIGINT))
      if (Got g = handle(); g != Got::Char) return g;
    return n == 1 ? Got::Char : Got::End;
  }
}

// What `read` returns when Ctrl-C or an exiting trap ended it.
int interrupted_status(const ExecContext& ctx) {
  // A TRAPxxx that ended the line: 1, or for SIGINT the trap's status.
  if (ctx.aborting and ctx.trap_failed) return 1;
  if (ctx.aborting and ctx.interrupt and not ctx.intr_echoed) return ctx.last_exit;
  return ctx.aborting ? 128 + SIGINT : 1;
}

// An optional numeric argument (zsh's execbuiltin, `%` in its option
// spec): the rest of the word when it starts with a digit (`-k3`,
// `-t0.5`, `-t1+1`), else the next word when that does (the rest of this
// one then dropped).
opt<str> optional_number(const vec<str>& args, s::size_t& i, strv rest, s::size_t& k) {
  auto digit = [](strv w) {
    return not w.empty() and s::isdigit(static_cast<unsigned char>(w[0]));
  };
  if (digit(rest)) {
    k += rest.size();
    return str(rest);
  }
  if (i + 1 < args.size() and digit(args[i + 1])) {
    k += rest.size();
    return args[++i];
  }
  return s::nullopt;
}

// What read -c and -l were asked for.
struct CompctlReadOpts {
  bool array;       // -A
  bool line;        // -l (else -c)
  bool number;      // -n
  bool echo_only;   // -e
  bool echo_too;    // -E
};

// read -c / -l in a compctl -K function (zsh's compctlread): -l the line
// (-ln the cursor's place in it), -c the command's words (-cn the index of
// the one at the cursor), 1-based.
int compctl_read(strv cmd, const vec<str>& names, const CompctlReadOpts& o, ExecContext& ctx) {
  if (not ctx.modules.is_loaded("zsh/compctl"))
    return builtin_error(cmd, "no loaded module provides read for completion context");
  if (not ctx.compctl_line)
    return builtin_error(cmd, "option valid only in functions called via compctl");
  const auto& cl = *ctx.compctl_line;
  auto set = [&](const str& name, str value) {
    return ctx.executor->assign_var(name, s::move(value), true);
  };
  str reply = names.empty() ? (o.array ? "reply" : "REPLY") : names[0];
  auto echo = [&](const str& text) {
    if (o.echo_only or o.echo_too) s::printf("%s\n", text.c_str());
  };
  if (o.number) {
    str n = s::to_string((o.line ? cl.cursor : cl.word) + 1);
    echo(n);
    if (not o.echo_only and not set(reply, n)) return 1;
    return 0;
  }
  if (o.line) {
    echo(cl.line);
    if (not o.echo_only and not set(reply, cl.line)) return 1;
    return 0;
  }
  if (o.array and not o.echo_only) {
    if (auto r = ctx.params.set_array(reply, cl.words); not r) zwarn(r.error());
    return 0;
  }
  for (const auto& w : cl.words) echo(w);
  if (o.echo_only) return 0;
  // A word for each name; the last takes the rest, joined by blanks.
  s::size_t k = 0;
  for (; k + 1 < s::max<s::size_t>(names.size(), 1) and k < cl.words.size(); ++k)
    if (not set(names[k], cl.words[k])) return 1;
  str rest;
  for (s::size_t j = k; j < cl.words.size(); ++j) rest += (j > k ? " " : "") + cl.words[j];
  str last = names.empty() ? reply : names[s::min(k, names.size() - 1)];
  return set(last, s::move(rest)) ? 0 : 1;
}

}  // namespace

// read [-rszqeEA] [-k [n]] [-d delim] [-t [secs]] [-u fd] [name[?prompt] …]
// Reads a line from fd 0 (or -u), a byte at a time so nothing past it is
// consumed, and splits it on $IFS: each name but the last takes a field,
// the last the rest.  With no name the line goes to $REPLY; with -A the
// fields fill an array ($reply).  Without -r a backslash quotes the next
// character, and before a newline joins the next line.  -k reads n
// characters, -q one (y/Y gives status 0), -d stops at another delimiter,
// -t gives up after a timeout, -s doesn't echo, -e/-E echo the input.
// Status 1 at end of input or on a timeout.
int builtin_read(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  bool raw = false, array = false, silent = false, query = false;
  bool echo_only = false, echo_too = false;
  bool from_stack = false;   // -z
  bool words = false, line_of = false, number = false;   // -c, -l, -n
  opt<s::size_t> nchars;
  char   delim   = '\n';
  str    delim_mb;   // a multibyte delimiter: its bytes
  double timeout = -1;
  opt<str> k_arg, t_arg;   // the numbers after -k and -t
  int    fd      = STDIN_FILENO;
  bool   fd_given = false;
  bool   coproc   = false;   // -p: the coprocess's output, before any -u
  opt<str> u_value;
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "--" or a == "-") { ++i; break; }
    if (a.size() < 2 or a[0] != '-') break;
    // A digit after the `-` is no option (zsh's execbuiltin): `read -t -1`
    // reads into `-1`.
    if (s::isdigit(static_cast<unsigned char>(a[1]))) break;
    // `--r` is `-r` (zsh's execbuiltin skips one dash).
    for (s::size_t k = a[1] == '-' ? 2 : 1; k < a.size(); ++k) {
      char c = a[k];
      strv rest = strv(a).substr(k + 1);
      switch (c) {
        case 'r': raw = true; break;
        case 'A': array = true; break;
        case 's': silent = true; break;
        case 'q': query = true; break;
        case 'e': echo_only = true; break;
        case 'E': echo_too = true; break;
        case 'k':
          k_arg  = optional_number(args, i, rest, k);
          nchars = 1;
          break;
        case 't':
          t_arg   = optional_number(args, i, rest, k);
          timeout = 0;
          break;
        case 'd': case 'u': {
          str value;
          if (not rest.empty()) value = str(rest);
          else if (i + 1 < args.size()) value = args[++i];
          else {
            zwarnnamf("read", "argument expected: -%c", c);
            return 1;
          }
          if (c == 'd') {
            delim = value.empty() ? '\0' : value[0];
            // A multibyte character is one delimiter (zsh's bin_read).
            s::size_t len = value.empty() ? 1 : char_len_at(value, 0, ctx.opts.multibyte());
            delim_mb = len > 1 ? value.substr(0, len) : str{};
          } else {
            u_value = s::move(value);   // the last one counts, read below
          }
          k = a.size();
          break;
        }
        case 'z': from_stack = true; break;
        case 'c': words = true; break;
        case 'l': line_of = true; break;
        case 'n': number = true; break;
        case 'p': coproc = true; break;
        default:
          zwarnnamf("read", "bad option: -%c", c);
          return 1;
      }
    }
  }
  if (k_arg) {
    // (zsh's zstrtol, which warns of a number too long.)
    auto n = zstrtol(*k_arg, 0, 10);
    if (n.end != k_arg->size()) return builtin_error(cmd, "number expected after -k: " + *k_arg);
    nchars = static_cast<s::size_t>(s::max<s::int64_t>(n.value, 0));
  }
  // -p beats -u; `-u p` is -p (zsh's bin_read).
  if (coproc or u_value == "p") {
    if (ctx.coproc_in < 0) return builtin_error(cmd, "-p: no coprocess");
    fd       = ctx.coproc_in;
    fd_given = true;
  } else if (u_value) {
    char* end = nullptr;
    long n = s::strtol(u_value->c_str(), &end, 10);
    if (u_value->empty() or *end != '\0' or n < 0)
      return builtin_error(cmd, "number expected after -u: " + *u_value);
    fd = static_cast<int>(n);
    fd_given = true;
    // An end of the shell's signal pipe reads as a closed fd would (a
    // number no fd has).
    if (ctx.signals.is_self_pipe(fd)) fd = INT_MAX;
  }
  vec<str> names(args.begin() + static_cast<s::ptrdiff_t>(i), args.end());
  if (array and names.size() > 1) return builtin_error(cmd, "only one array argument allowed");
  if (words or line_of)
    return compctl_read(cmd, names, {array, line_of, number, echo_only, echo_too}, ctx);
  // -q and -k read the terminal, not stdin, unless -u says (zsh's SHTTY).
  struct CloseFd {
    ~CloseFd() { if (fd >= 0) ::close(fd); }
    int fd = -1;
  } opened;
  if ((query or nchars) and not fd_given) {
    if (ctx.signals.tty_fd() >= 0) {
      fd = ctx.signals.tty_fd();
    } else if ((opened.fd = ::open("/dev/tty", O_RDWR | O_CLOEXEC)) >= 0) {
      fd = opened.fd;
    } else {
      // zsh prints this one bare.
      s::fputs("not interactive and can't open terminal\n", stderr);
      return 1;
    }
  }
  // `name?prompt`: the prompt is shown when the shell is interactive.
  if (not names.empty())
    if (auto q = names[0].find('?'); q != str::npos) {
      if (ctx.opts.interactive()) {
        s::fputs(names[0].c_str() + q + 1, stderr);
        s::fflush(stderr);
      }
      names[0].resize(q);
      if (names[0].empty()) names[0] = "REPLY";
    }
  // -t's seconds are an arithmetic expression (zsh's matheval): an error
  // ends the line.  A negative one is no wait.
  if (t_arg) {
    auto v = math_eval(*t_arg, ctx.params, math_options(ctx), &ctx.modules.math_funcs());
    if (not v) {
      zwarn(v.error());
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    timeout = s::max(0.0, v->as_float());
  }

  // What a `-t` read held (read_byte) comes once it is done: a job's
  // report under NOTIFY, then the CHLD trap.
  struct HeldChld {
    ExecContext& ctx;
    bool         on;
    ~HeldChld() {
      if (on and ctx.executor and ctx.signals.pending(SIGCHLD)) ctx.executor->wait_for_input();
    }
  } held{ctx, timeout >= 0};
  TtyModes modes;
  modes.set(fd, silent, nchars.has_value() or query);
  s::fflush(nullptr);
  auto deadline = Clock::now() + s::chrono::duration_cast<Clock::duration>(
                                     s::chrono::duration<double>(s::clamp(timeout, 0.0, 1e9)));
  // A regular file never blocks, so it needs no watching.
  bool trap_set = false;
  for (int sig = 1; sig <= MAX_SIG and not trap_set; ++sig)
    trap_set = ctx.signals.traps().trapped(sig);
  struct stat st{};
  // Under NOTIFY with job control a background job that ends is reported
  // while read waits, as zsh's handler does.
  bool notify = ctx.executor and ctx.executor->job_control() and ctx.opts.get(OPT_NOTIFY)
            and ctx.jobs.running_count() > 0;
  bool watch = (trap_set or ctx.pipeline_jid or notify) and ctx.executor
           and not (::fstat(fd, &st) == 0 and S_ISREG(st.st_mode));
  int ready = 0;   // bytes known to be waiting on fd (read_byte)

  // -q and -k: a fixed number of characters, kept as they are.
  if (query or nchars) {
    s::size_t want = query ? 1 : *nchars;
    str got;
    bool eof = false;
    // -k counts characters: a multibyte one is read whole (an invalid byte
    // counts as one).
    bool mb = nchars and ctx.opts.multibyte();
    s::mbstate_t state{};
    for (s::size_t count = 0; count < want;) {
      char c;
      Got g = read_byte(ctx, fd, timeout, deadline, watch, ready, c);
      if (g == Got::Interrupted) return interrupted_status(ctx);
      if (g == Got::Timeout) return 1;
      if (g == Got::End) {
        eof = true;
        break;
      }
      got += c;
      if (mb) {
        wchar_t wc;
        auto r = s::mbrtowc(&wc, &c, 1, &state);
        if (r == static_cast<s::size_t>(-2)) continue;
        if (r == static_cast<s::size_t>(-1)) state = {};
      }
      ++count;
    }
    // As in zsh, the end of input still sets the name (`n` for -q, what
    // was read for -k), with status 2 for -q and 1 for -k.
    str name = names.empty() ? "REPLY" : names[0];
    if (query) {
      bool yes = got == "y" or got == "Y";
      if (not ctx.executor->assign_var(name, yes ? "y" : "n", true)) return 1;
      return eof ? 2 : yes ? 0 : 1;
    }
    if (echo_only or echo_too) s::printf("%s\n", got.c_str());
    if (echo_only) return eof ? 1 : 0;
    if (not ctx.executor->assign_var(name, got, true)) return 1;
    return eof ? 1 : 0;
  }

  // -z: the input is the top of the editor's buffer stack (print -z),
  // all of it: no delimiter ends it.
  opt<str> stacked;
  s::size_t spos = 0;
  if (from_stack) {
    stacked.emplace();
    if (ctx.zle and not ctx.zle->buffer_stack.empty()) {
      stacked = s::move(ctx.zle->buffer_stack.back());
      ctx.zle->buffer_stack.pop_back();
    }
  }
  auto next = [&](char& c) {
    if (not stacked) return read_byte(ctx, fd, timeout, deadline, watch, ready, c);
    if (spos >= stacked->size()) return Got::End;
    c = (*stacked)[spos++];
    return Got::Char;
  };
  // Characters quoted by a backslash are marked so they don't split.
  str line;
  vec<bool> quoted;
  bool eof = false;
  for (;;) {
    char c;
    Got g = next(c);
    if (g == Got::Interrupted) return interrupted_status(ctx);
    if (g == Got::Timeout) return 1;
    if (g == Got::End) { eof = true; break; }
    if (c == delim and not stacked and delim_mb.empty()) break;
    if (c == '\\' and not raw) {
      g = next(c);
      if (g == Got::Interrupted) return interrupted_status(ctx);
      if (g == Got::Timeout) return 1;
      if (g == Got::End) { eof = true; break; }
      if (c == '\n' and delim == '\n') continue;
      line += c;
      quoted.push_back(true);
      continue;
    }
    line += c;
    quoted.push_back(false);
    if (not delim_mb.empty() and not stacked and line.ends_with(delim_mb)
        and not s::any_of(quoted.end() - static_cast<s::ptrdiff_t>(delim_mb.size()),
                          quoted.end(), [](bool q) { return q; })) {
      line.resize(line.size() - delim_mb.size());
      quoted.resize(line.size());
      break;
    }
  }
  // (-z: the end of the buffer is no failure, an empty one is.)
  if (stacked) eof = stacked->empty();
  // The end of the coprocess's output ends the coprocess, as zsh's
  // bin_read closes its pipes.
  else if (eof and fd == ctx.coproc_in) ctx.close_coproc();
  // -e and -E echo each word as it is taken (bin_read), -e without
  // assigning it.
  auto echo = [&](const str& w) {
    if (echo_only or echo_too) s::printf("%s\n", w.c_str());
  };

  str ifs = " \t\n";
  if (auto p = ctx.params.lookup("IFS"); p and p->get().is_set())
    ifs = p->get().scalar();
  // zsh's isep and iwsep: a character (multibyte with MULTIBYTE) in
  // $IFS, and IFS whitespace.
  bool mb = ctx.opts.get(OPT_MULTIBYTE);
  auto len_at = [&](s::size_t k) { return char_len_at(line, k, mb); };
  auto isep   = [&](s::size_t k) { return ifs_char(line, k, len_at(k), ifs, mb); };
  IfsWhite iwsep{ifs};
  // The words, as zsh's bin_read takes them from the line.  `first` is
  // set by a separator that isn't whitespace, after which even an empty
  // word counts; `gotnl` once the line is used up.
  s::size_t pos = 0;
  bool first = true, gotnl = false;
  auto word = [&](str& buf) {
    for (;;) {
      if (pos >= line.size()) {
        gotnl = true;
        return;
      }
      char c = line[pos];
      s::size_t at = pos, len = len_at(pos);
      bool sep = not quoted[pos] and isep(pos);
      pos += len;
      if (sep) {
        // zsh's bin_read takes a multibyte separator a byte at a time: one
        // that starts a word ends it, empty, even after whitespace.
        if (len > 1 and buf.empty()) {
          first = true;
          return;
        }
        if (not buf.empty() or (not iwsep(c) and first)) {
          first = first or not iwsep(c);
          return;
        }
        first = first or not iwsep(c);
        continue;
      }
      first = false;
      buf += line.substr(at, len);
    }
  };

  // The names are assigned as `name=value` would be (an integer one
  // evaluates the text); a failure ends the command line, as in zsh.
  if (array) {
    vec<str> fields;
    while (not gotnl) {
      str buf;
      word(buf);
      if (not buf.empty() or first or gotnl) fields.push_back(s::move(buf));
    }
    for (const auto& f : fields) echo(f);
    if (echo_only) return eof ? 1 : 0;
    str name = names.empty() ? "reply" : names[0];
    // A failed setaparam ends the line, but bin_read still returns its
    // own status.  (`a[2]` assigns that element or slice.)
    (void)ctx.executor->assign_array_var(s::move(name), s::move(fields), true);
    return eof ? 1 : 0;
  }
  if (names.empty()) names.push_back("REPLY");
  for (s::size_t n = 0; n + 1 < names.size(); ++n) {
    str buf;
    if (not gotnl) word(buf);
    echo(buf);
    if (not echo_only and not ctx.executor->assign_var(names[n], s::move(buf), true)) return 1;
  }
  // The rest of the line goes to the last name: leading IFS whitespace
  // (and one other separator, unless one ended the word before) skipped,
  // trailing IFS whitespace dropped, escaped or not.
  str rest;
  for (s::size_t len = 1; pos < line.size(); pos += len) {
    char c = line[pos];
    len = len_at(pos);
    // (A multibyte separator there is no separator to skip: zsh's
    // bin_read sees its bytes.)
    if (rest.empty() and len == 1 and not quoted[pos] and isep(pos)) {
      if (iwsep(c)) continue;
      if (not first) {
        first = true;
        continue;
      }
    }
    rest += line.substr(pos, len);
  }
  while (not rest.empty() and iwsep(rest.back())) rest.pop_back();
  echo(rest);
  if (not echo_only and not ctx.executor->assign_var(names.back(), s::move(rest), true)) return 1;
  return eof ? 1 : 0;
}

int builtin_getln(vec<str>& args, ExecContext& ctx) {
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "--" or a == "-") break;
    if (a.size() < 2 or a[0] != '-') break;
    for (s::size_t k = a[1] == '-' ? 2 : 1; k < a.size(); ++k)
      if (strv("AclneE").find(a[k]) == strv::npos) {
        zwarnnamf(args[0].c_str(), "bad option: -%c", a[k]);
        return 1;
      }
  }
  vec<str> as_read{args[0], "-zr"};
  as_read.insert(as_read.end(), args.begin() + 1, args.end());
  return builtin_read(as_read, ctx);
}

}  // namespace jfsh
