// The zftp builtin, its sessions and parameters in this file are derived
// from zsh 5.9's Src/Modules/zftp.c.  zsh's copyright and licence:
//
// Copyright (c) 1998 Peter Stephenson
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall Peter Stephenson or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Peter Stephenson and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Peter Stephenson and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Peter Stephenson and the
// Zsh Development Group have no obligation to provide maintenance,
// support, updates, enhancements, or modifications.

#include <jfsh/modules/zftp.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <array>
#include <chrono>

#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/zftp (M11): an FTP client builtin, as zsh's Src/Modules/zftp.c.
// Each named session has a control connection; a data connection is
// opened per transfer, passive (PASV, EPSV over IPv6) or sent (PORT, EPRT)
// as $ZFTP_PREFS asks, in stream or block mode.  Replies go to
// $ZFTP_REPLY / $ZFTP_CODE and, as $ZFTP_VERBOSE asks, to stderr.  zsh's
// alarm() timeouts are poll() deadlines here.

namespace jfsh {

namespace {

// zftpcmdtab's flags.
enum : int {
  ZFTP_CONN = 0x0001,   // must be connected
  ZFTP_LOGI = 0x0002,   // must be logged in (not checked, as in zsh)
  ZFTP_TBIN = 0x0004,   // set transfer type image
  ZFTP_TASC = 0x0008,   // set transfer type ASCII
  ZFTP_NLST = 0x0010,   // use NLST rather than LIST
  ZFTP_DELE = 0x0020,   // a delete rather than a make
  ZFTP_SITE = 0x0040,   // a site rather than a quote
  ZFTP_APPE = 0x0080,   // append rather than overwrite
  ZFTP_HERE = 0x0100,   // here rather than over there
  ZFTP_CDUP = 0x0200,   // CDUP rather than CWD
  ZFTP_REST = 0x0400,   // restart: set point in remote file
  ZFTP_RECV = 0x0800,   // receive rather than send
  ZFTP_TEST = 0x1000,   // test command, don't test
  ZFTP_SESS = 0x2000,   // session command, don't need status
};

// A session's status bits (zfstatusp), kept in a file too so a subshell's
// changes reach the parent.
enum : int {
  ZFST_ASCI = 0x0000,   // type for next transfer is ASCII
  ZFST_IMAG = 0x0001,   // type for next transfer is image
  ZFST_TMSK = 0x0001,   // mask for type flags
  ZFST_TBIT = 0x0001,   // number of bits in type flags
  ZFST_CASC = 0x0000,   // current type is ASCII - default
  ZFST_CIMA = 0x0002,   // current type is image
  ZFST_STRE = 0x0000,   // stream mode - default
  ZFST_BLOC = 0x0004,   // block mode
  ZFST_MMSK = 0x0004,   // mask for mode flags
  ZFST_LOGI = 0x0008,   // user logged in
  ZFST_SYST = 0x0010,   // done system type check
  ZFST_NOPS = 0x0020,   // server doesn't understand PASV
  ZFST_NOSZ = 0x0040,   // server doesn't send `(XXXX bytes)' reply
  ZFST_TRSZ = 0x0080,   // tried getting 'size' from reply
  ZFST_CLOS = 0x0100,   // connection closed
};

int zfst_type(int x) { return x & ZFST_TMSK; }
int zfst_ctyp(int x) { return (x >> ZFST_TBIT) & ZFST_TMSK; }
int zfst_mode(int x) { return x & ZFST_MMSK; }

// $ZFTP_PREFS, as read on each command.
enum : int {
  ZFPF_SNDP = 0x01,   // use send port mode
  ZFPF_PASV = 0x02,   // try using passive mode
  ZFPF_DUMB = 0x04,   // don't do clever things with variables
};

// zfsetparam's flags.
enum : int {
  ZFPM_READONLY = 0x01,   // make parameter readonly
  ZFPM_IFUNSET  = 0x02,   // only set if not already set
};

// Whether the server has SIZE / MDTM.
enum : int { ZFCP_UNKN, ZFCP_YUPP, ZFCP_NOPE };

// The block mode header flags.
enum : int { ZFHD_MARK = 16, ZFHD_ERRS = 32, ZFHD_EOFB = 64, ZFHD_EORB = 128 };

// TELNET.
constexpr unsigned char IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251,
                        IP = 244, SYNCH = 242;

constexpr s::size_t ZF_BUFSIZE = 32768;
constexpr s::size_t ZF_ASCSIZE = ZF_BUFSIZE / 2;

// The connection's parameters, unset when it closes and saved with the
// session when another becomes current.
constexpr s::array<const char*, 9> ZFPARAMS = {
  "ZFTP_HOST", "ZFTP_PORT", "ZFTP_IP", "ZFTP_SYSTEM", "ZFTP_USER",
  "ZFTP_ACCOUNT", "ZFTP_PWD", "ZFTP_TYPE", "ZFTP_MODE",
};

union Sockaddr {
  struct sockaddr         a;
  struct sockaddr_in      in;
  struct sockaddr_in6     in6;
  struct sockaddr_storage ss;
};

socklen_t sockaddr_len(const Sockaddr& sa) {
  return sa.a.sa_family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
}

struct Session {
  str                                   name;
  s::array<opt<str>, ZFPARAMS.size()>   params;       // saved while not current
  opt<vec<str>>                         userparams;   // `zftp params`
  Sockaddr                              peer{};
  Sockaddr                              sock{};
  int                                   ctl      = -1;   // control connection
  int                                   dfd      = -1;   // data connection
  int                                   has_size = ZFCP_UNKN;
  int                                   has_mdtm = ZFCP_UNKN;
};

struct State {
  vec<Session>  sessions;
  vec<int>      status;          // zfstatusp, one per session
  s::size_t     sessno   = 0;
  int           statfd   = -1;   // the status for all sessions, for subshells
  int           nopen    = 0;
  // 0 keep going, 1 line finished, 2 EOF.
  int           zcfinish = 0;
  bool          closing  = false;
  bool          drrrring = false;   // a timeout went off
  bool          read_eof = false;   // block mode: the last block came
  int           prefs    = ZFPF_SNDP | ZFPF_PASV;
  str           lastmsg;
  str           lastcodestr = "000";
  int           lastcode = 0;
  ExecContext*  ctx      = nullptr;

  Session& sess() { return sessions[sessno]; }
  int&     st()   { return status[sessno]; }
};

State& zf() {
  static State st;
  return st;
}

ExecContext& ctx() { return *zf().ctx; }

void zwarn(strv name, strv msg) { mod_error(name, msg); }

bool errflag() { return ctx().aborting; }

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

// zsh's zfsetparam: a new (or unset) parameter is made, global, readonly
// with ZFPM_READONLY; an existing one of the same type is set even when
// readonly, one of another type is left alone.
void zfsetparam(strv name, ParamValue val, int flags) {
  auto& pt = ctx().params;
  bool integer = s::holds_alternative<s::int64_t>(val);
  s::uint32_t type = integer ? +PM_INTEGER : +PM_SCALAR;
  auto p = pt.lookup(name);
  if (not p or not p->get().is_set()) {
    s::uint32_t fl = type | ((flags & ZFPM_READONLY) ? +PM_READONLY : 0);
    if (p and not p->get().handlers) {
      p->get().value = s::move(val);
      p->get().flags = fl;
      return;
    }
    Param q;
    q.name  = str(name);
    q.value = s::move(val);
    q.flags = fl;
    pt.put_global(s::move(q));
    return;
  }
  if (flags & ZFPM_IFUNSET) return;
  Param& q = p->get();
  constexpr s::uint32_t NOT_SCALAR = PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH;
  bool same = integer ? q.is_integer() : q.is_scalar() and not (q.flags & NOT_SCALAR);
  if (not same) return;
  if (integer) q.set(s::get<s::int64_t>(val));
  else         q.set(s::move(s::get<str>(val)));
}

void zfunsetparam(strv name) { drop_module_param(ctx().params, name); }

opt<str> getsparam(strv name) {
  auto p = ctx().params.lookup(name);
  if (not p or not p->get().is_set()) return s::nullopt;
  return p->get().scalar();
}

// zsh's getiparam: an integer's value, a scalar evaluated.
s::int64_t getiparam(strv name) {
  auto p = ctx().params.lookup(name);
  if (not p or not p->get().is_set()) return 0;
  if (p->get().is_integer()) return p->get().integer();
  if (p->get().is_float())   return static_cast<s::int64_t>(p->get().floatv());
  auto v = arith_eval(p->get().scalar(), ctx().params, math_options(ctx()));
  return v ? *v : 0;
}

// zsh's zstrtol in base 10: blanks, a sign, digits.  `end` gets the index
// after them.
s::int64_t zstrtol(strv s, s::size_t* end = nullptr) {
  s::size_t i = 0;
  while (i < s.size() and (s[i] == ' ' or s[i] == '\t')) ++i;
  bool neg = false;
  if (i < s.size() and (s[i] == '-' or s[i] == '+')) neg = s[i++] == '-';
  s::uint64_t v = 0;
  while (i < s.size() and s::isdigit(static_cast<unsigned char>(s[i])))
    v = v * 10 + static_cast<s::uint64_t>(s[i++] - '0');
  if (end) *end = i;
  auto r = static_cast<s::int64_t>(v);
  return neg ? -r : r;
}

// ---------------------------------------------------------------------------
// Shell functions zftp calls: zftp_chpwd and zftp_progress
// ---------------------------------------------------------------------------

bool has_function(const str& fn) {
  return ctx().functions.contains(fn) or ctx().autoloads.contains(fn);
}

// zsh's doshfunc(shfunc, NULL, 1): $? stays as it was.
void call_hook(const str& fn) {
  auto& c = ctx();
  auto it = c.functions.find(fn);
  if (it == c.functions.end() and c.autoloads.contains(fn) and c.executor->load_autoload(fn))
    it = c.functions.find(fn);
  if (it == c.functions.end()) return;
  int saved = c.last_exit;
  vec<int> pipestatus = c.pipestatus;
  ProgRef body = it->second;
  vec<str> argv{fn};
  (void)c.executor->call_function(body, argv);
  c.last_exit  = saved;
  c.pipestatus = s::move(pipestatus);
}

// ---------------------------------------------------------------------------
// Timeouts: zsh's zfalarm, as a deadline for poll()
// ---------------------------------------------------------------------------

struct Deadline {
  using Clock = s::chrono::steady_clock;
  explicit Deadline(s::int64_t secs) {
    if (secs > 0) at = Clock::now() + s::chrono::seconds(secs);
  }
  int ms_left() const {
    if (not at) return -1;
    auto ms = s::chrono::duration_cast<s::chrono::milliseconds>(*at - Clock::now()).count();
    return ms < 0 ? 0 : static_cast<int>(ms);
  }
  opt<Clock::time_point> at;
};

// Waits for `events` on `fd`: false when the deadline passed first.
bool wait_fd(int fd, short events, const Deadline& dl) {
  for (;;) {
    struct pollfd p{fd, events, 0};
    int rc = ::poll(&p, 1, dl.ms_left());
    if (rc < 0 and errno == EINTR) continue;
    return rc != 0;
  }
}

ssize_t write_loop(int fd, const void* buf, s::size_t len) {
  auto* p = static_cast<const char*>(buf);
  s::size_t done = 0;
  while (done < len) {
    ssize_t n = ::write(fd, p + done, len - done);
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) return -1;
    done += static_cast<s::size_t>(n);
  }
  return static_cast<ssize_t>(done);
}

// ---------------------------------------------------------------------------
// The control connection
// ---------------------------------------------------------------------------

void zfclose(bool leaveparams);

// One byte of the control connection: -1 at EOF, -2 on a timeout.
int ctl_getc(const Deadline& dl) {
  int fd = zf().sess().ctl;
  for (;;) {
    if (not wait_fd(fd, POLLIN, dl)) return -2;
    unsigned char c;
    ssize_t n = ::read(fd, &c, 1);
    if (n == 1) return c;
    if (n < 0 and errno == EINTR) continue;
    return -1;
  }
}

// zsh's zfgetline: a line from the control connection by TELNET rules,
// at most 255 bytes of it kept.
void zfgetline(str& ln, s::int64_t tmout) {
  auto& z = zf();
  z.zcfinish = 0;
  ln.clear();
  Deadline dl(tmout);
  auto timeout = [&] {
    z.drrrring = true;
    errno = ETIMEDOUT;
    ln.clear();
    zwarn("zftp", "timeout getting response");
  };
  for (;;) {
    int ch = ctl_getc(dl);
    if (ch == -2) return timeout();
    switch (ch) {
    case -1:
      z.zcfinish = 2;

    break; case '\r':
      // always precedes something else
      ch = ctl_getc(dl);
      if (ch == -2) return timeout();
      if (ch == -1)        z.zcfinish = 2;
      else if (ch == '\n') z.zcfinish = 1;
      else                 ch = '\r';

    break; case '\n':
      z.zcfinish = 1;

    break; case IAC: {
      // TELNET commands: refuse whatever it wants.
      ch = ctl_getc(dl);
      if (ch == -2) return timeout();
      if (ch == WILL or ch == WONT or ch == DO or ch == DONT) {
        unsigned char reply = (ch == WILL or ch == WONT) ? DONT : WONT;
        int opt = ctl_getc(dl);
        if (opt == -2) return timeout();
        unsigned char cmd[3] = {IAC, reply, static_cast<unsigned char>(opt)};
        (void)write_loop(z.sess().ctl, cmd, 3);
        continue;
      }
      if (ch == -1) z.zcfinish = 2;
    }

    break; default:
      // an ordinary character
      ;
    }
    if (z.zcfinish) break;
    if (ln.size() < 255) ln += static_cast<char>(ch);
  }
}

// zsh's zfgetmsg: a whole reply.  Returns its first digit, or 6 when
// there is no point going on (the connection closed, a 530).
int zfgetmsg() {
  auto& z = zf();
  if (z.sess().ctl < 0) return 6;
  z.lastmsg.clear();
  s::int64_t tmout = getiparam("ZFTP_TMOUT");

  str line;
  zfgetline(line, tmout);
  auto isd = [&](s::size_t i) {
    return i < line.size() and s::isdigit(static_cast<unsigned char>(line[i]));
  };
  if (z.drrrring or not isd(0) or not isd(1) or not isd(2)) {
    // timeout, or not talking FTP
    z.zcfinish = 2;
    if (not z.closing) zfclose(false);
    z.lastmsg.clear();
    z.lastcodestr = "000";
    zfsetparam("ZFTP_REPLY", str(), ZFPM_READONLY);
    return 6;
  }
  z.lastcodestr = line.substr(0, 3);
  z.lastcode    = s::atoi(z.lastcodestr.c_str());
  zfsetparam("ZFTP_CODE", z.lastcodestr, ZFPM_READONLY);
  bool stopit = line.size() < 4 or line[3] != '-';
  s::size_t ptr = s::min<s::size_t>(4, line.size());

  str verbose = getsparam("ZFTP_VERBOSE").value_or("");
  int printing = 0;
  if (verbose.find(z.lastcodestr[0]) != str::npos) {
    // the whole thing verbatim
    printing = 1;
    s::fputs(line.c_str(), stderr);
  } else if (verbose.find('0') != str::npos and not stopit) {
    // multiline parts with the code stripped
    printing = 2;
    s::fputs(line.c_str() + ptr, stderr);
  }
  if (printing) s::fputc('\n', stderr);

  while (z.zcfinish != 2 and not stopit) {
    zfgetline(line, tmout);
    ptr = 0;
    if (z.drrrring) {
      line.clear();
      break;
    }
    if (line.compare(0, 3, z.lastcodestr) == 0) {
      if (line.size() > 3 and line[3] == ' ') {
        stopit = true;
        ptr = 4;
      } else if (line.size() > 3 and line[3] == '-') {
        ptr = 4;
      }
    } else if (line.starts_with("    ")) {
      ptr = 4;
    }
    if (printing == 2) {
      if (not stopit) {
        s::fputs(line.c_str() + ptr, stderr);
        s::fputc('\n', stderr);
      }
    } else if (printing) {
      s::fputs(line.c_str(), stderr);
      s::fputc('\n', stderr);
    }
  }
  if (printing) s::fflush(stderr);

  z.lastmsg = line.substr(s::min(ptr, line.size()));
  zfsetparam("ZFTP_REPLY", line, ZFPM_READONLY);
  // EOF or a 421 closes the connection, unless that was expected.
  if ((z.zcfinish == 2 or z.lastcode == 421) and not z.closing) {
    z.zcfinish = 2;
    zfclose(false);
    zwarn("zftp", "remote server has closed connection");
    return 6;
  }
  if (z.lastcode == 530) return 6;   // user not logged in
  if (z.lastcode == 120) {
    // "service ready in nnn minutes": wait for another reply.
    zwarn("zftp", "delay expected, waiting: " + z.lastmsg);
    return zfgetmsg();
  }
  return z.lastcodestr[0] - '0';
}

// zsh's zfsendcmd: `cmd` (CRLF included) and its reply.
int zfsendcmd(const str& cmd) {
  auto& z = zf();
  if (z.sess().ctl < 0) return 6;
  Deadline dl(getiparam("ZFTP_TMOUT"));
  if (not wait_fd(z.sess().ctl, POLLOUT, dl)) {
    z.drrrring = true;
    zwarn("zftp", "timeout sending message");
    return 6;
  }
  ssize_t ret;
  do ret = ::write(z.sess().ctl, cmd.data(), cmd.size());
  while (ret < 0 and errno == EINTR);
  if (ret <= 0) {
    zwarn("zftp send", "failure sending control message: " + errno_text(errno));
    return 6;
  }
  return zfgetmsg();
}

// zsh's zfargstring: `cmd args…` and CRLF.
str zfargstring(const str& cmd, const vec<str>& args, s::size_t from = 0) {
  str line = cmd;
  for (s::size_t i = from; i < args.size(); ++i) line += " " + args[i];
  return line + "\r\n";
}

// A non-blocking connect() waited for until `dl`: 0, or -1 with errno
// set (ETIMEDOUT when the deadline passed).
int connect_until(int fd, const struct sockaddr* sa, socklen_t len, const Deadline& dl) {
  int fl = ::fcntl(fd, F_GETFL);
  ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  int rc = ::connect(fd, sa, len);
  if (rc < 0 and (errno == EINPROGRESS or errno == EINTR)) {
    if (not wait_fd(fd, POLLOUT, dl)) {
      errno = ETIMEDOUT;
    } else {
      int err = 0;
      socklen_t el = sizeof err;
      ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
      if (err) errno = err;
      else     rc = 0;
    }
  }
  int saved = errno;
  ::fcntl(fd, F_SETFL, fl);
  errno = saved;
  return rc;
}

// ---------------------------------------------------------------------------
// Data connections
// ---------------------------------------------------------------------------

void zfclosedata() {
  auto& f = zf().sess();
  if (f.dfd == -1) return;
  ::close(f.dfd);
  f.dfd = -1;
}

// zsh's zfopendata: a passive connection made, or a socket listening for
// the server's (send port mode).  True on failure.
bool zfopendata(const str& name, Sockaddr& zdsock, bool& is_passive) {
  auto& z = zf();
  auto& f = z.sess();
  if (not (z.prefs & (ZFPF_SNDP | ZFPF_PASV))) {
    zwarn(name, "Must set preference S or P to transfer data");
    return true;
  }
  zfclosedata();
  f.dfd = ::socket(f.peer.a.sa_family, SOCK_STREAM, 0);
  if (f.dfd < 0) {
    zwarn(name, "can't get data socket: " + errno_text(errno));
    return true;
  }
#ifdef SO_NOSIGPIPE
  int one = 1;
  ::setsockopt(f.dfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif

  if (not (z.st() & ZFST_NOPS) and (z.prefs & ZFPF_PASV)) {
    bool v6 = f.peer.a.sa_family == AF_INET6;
    if (zfsendcmd(v6 ? "EPSV\r\n" : "PASV\r\n") == 6) {
      zfclosedata();
      return true;
    }
    if (z.lastcode >= 500 and z.lastcode <= 504) {
      // Fall back to send port mode, if the preferences allow it.
      z.st() |= ZFST_NOPS;
      zfclosedata();
      return zfopendata(name, zdsock, is_passive);
    }
    zdsock = Sockaddr{};
    zdsock.a.sa_family = f.peer.a.sa_family;
    if (v6) {
      // RFC 2428: (|||port|) with any delimiter.
      auto bad = [&] {
        zwarn(name, "bad response to EPSV: " + z.lastmsg);
        zfclosedata();
        return true;
      };
      const str& m = z.lastmsg;
      auto open = m.find('(');
      if (open == str::npos or open + 3 >= m.size()) return bad();
      char delim = m[open + 1];
      if (delim < 33 or delim > 126 or m[open + 2] != delim or m[open + 3] != delim) return bad();
      s::size_t p = open + 4;
      auto end = m.find(delim, p);
      if (end == str::npos or end + 1 >= m.size() or m[end + 1] != ')') return bad();
      while (p != end and m[p] == '0') ++p;
      if (p == end or end - p > 5 or not s::isdigit(static_cast<unsigned char>(m[p]))) return bad();
      str digits = m.substr(p, end - p);
      char* rest = nullptr;
      unsigned long port = s::strtoul(digits.c_str(), &rest, 10);
      if (*rest or port > 65535UL) return bad();
      zdsock = f.peer;
      zdsock.in6.sin6_port = htons(static_cast<unsigned short>(port));
    } else {
      // The address and port hide in the reply.
      const str& m = z.lastmsg;
      s::size_t p = 0;
      while (p < m.size() and not s::isdigit(static_cast<unsigned char>(m[p]))) ++p;
      int nums[6];
      if (s::sscanf(m.c_str() + p, "%d,%d,%d,%d,%d,%d",
                    &nums[0], &nums[1], &nums[2], &nums[3], &nums[4], &nums[5]) != 6) {
        zwarn(name, "bad response to PASV: " + z.lastmsg);
        zfclosedata();
        return true;
      }
      unsigned char iaddr[4], iport[2];
      for (int i = 0; i < 4; ++i) iaddr[i] = static_cast<unsigned char>(nums[i]);
      iport[0] = static_cast<unsigned char>(nums[4]);
      iport[1] = static_cast<unsigned char>(nums[5]);
      s::memcpy(&zdsock.in.sin_addr, iaddr, sizeof iaddr);
      s::memcpy(&zdsock.in.sin_port, iport, sizeof iport);
#ifdef __APPLE__
      zdsock.in.sin_len = sizeof(struct sockaddr_in);
#endif
    }
    // zsh retries an interrupted connect(); this waits for it to finish.
    if (connect_until(f.dfd, &zdsock.a, sockaddr_len(zdsock), Deadline(0))) {
      zwarn(name, "connect failed: " + errno_text(errno));
      zfclosedata();
      return true;
    }
    is_passive = true;
  } else {
    if (not (z.prefs & ZFPF_SNDP)) {
      zwarn(name, "only sendport mode available for data");
      zfclosedata();
      return true;
    }
    zdsock = f.sock;
    if (zdsock.a.sa_family == AF_INET6) zdsock.in6.sin6_port = 0;   // set by bind()
    else                                zdsock.in.sin_port = 0;
    socklen_t len = sockaddr_len(zdsock);
    int ret = 0;
    if (::bind(f.dfd, &zdsock.a, len) < 0)                ret = 1;
    else if (::getsockname(f.dfd, &zdsock.a, &len) < 0)   ret = 2;
    else if (::listen(f.dfd, 1) < 0)                      ret = 3;
    if (ret) {
      zwarn(name, str("failure on data socket: ")
                + (ret == 3 ? "listen" : ret == 2 ? "getsockname" : "bind") + ": "
                + errno_text(errno));
      zfclosedata();
      return true;
    }
    str portcmd;
    if (zdsock.a.sa_family == AF_INET6) {
      char addr[INET6_ADDRSTRLEN];
      ::inet_ntop(AF_INET6, &zdsock.in6.sin6_addr, addr, sizeof addr);
      portcmd = str("EPRT |2|") + addr + "|" + s::to_string(ntohs(zdsock.in6.sin6_port)) + "|\r\n";
    } else {
      auto* addr = reinterpret_cast<unsigned char*>(&zdsock.in.sin_addr);
      auto* port = reinterpret_cast<unsigned char*>(&zdsock.in.sin_port);
      char buf[64];
      s::snprintf(buf, sizeof buf, "PORT %d,%d,%d,%d,%d,%d\r\n",
                  addr[0], addr[1], addr[2], addr[3], port[0], port[1]);
      portcmd = buf;
    }
    if (zfsendcmd(portcmd) >= 5) {
      zwarn(name, "port command failed");
      zfclosedata();
      return true;
    }
    is_passive = false;
  }
  return false;
}

// zsh's zfgetdata: a data connection, with `cmd` (after `rest`, a REST)
// starting the transfer; with `getsize` (or on the first RETR) the size
// is looked for in the reply.  True on failure.
bool zfgetdata(const str& name, const str* rest, const str& cmd, bool getsize) {
  auto& z = zf();
  Sockaddr zdsock{};
  bool is_passive = false;
  if (zfopendata(name, zdsock, is_passive)) return true;

  // REST goes immediately before the transfer.
  if (rest and zfsendcmd(*rest) > 3) {
    zfclosedata();
    return true;
  }
  if (zfsendcmd(cmd) > 2) {
    zfclosedata();
    return true;
  }
  if (getsize or (not (z.st() & ZFST_TRSZ) and cmd.starts_with("RETR"))) {
    // "Opening data connection for nortypix.gif (1234567 bytes)."
    z.st() |= ZFST_NOSZ | ZFST_TRSZ;
    const str& m = z.lastmsg;
    if (auto at = m.find("bytes"); at != str::npos) {
      s::size_t p = at;
      auto dig = [&](s::size_t i) { return s::isdigit(static_cast<unsigned char>(m[i])); };
      while (p > 0 and not dig(p)) --p;
      while (p > 0 and dig(p - 1)) --p;
      if (dig(p)) {
        z.st() &= ~ZFST_NOSZ;
        if (getsize) zfsetparam("ZFTP_SIZE", zstrtol(strv(m).substr(p)), ZFPM_READONLY);
      }
    }
  }

  auto& f = z.sess();
  if (not is_passive) {
    // The server connects to the socket we listen on.  zsh waits for it
    // without a limit; this waits $ZFTP_TMOUT.
    int newfd = -1;
    if (wait_fd(f.dfd, POLLIN, Deadline(getiparam("ZFTP_TMOUT")))) {
      socklen_t len = sizeof zdsock;
      do newfd = ::accept(f.dfd, &zdsock.a, &len);
      while (newfd < 0 and errno == EINTR);
      newfd = movefd(newfd);
    } else {
      errno = ETIMEDOUT;
    }
    if (newfd < 0) zwarn(name, "unable to accept data: " + errno_text(errno));
    zfclosedata();
    if (newfd < 0) return true;
    f.dfd = newfd;
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(f.dfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
  } else {
    f.dfd = movefd(f.dfd);
  }
  struct linger li{1, 120};
  ::setsockopt(f.dfd, SOL_SOCKET, SO_LINGER, &li, sizeof li);
  ::fcntl(f.dfd, F_SETFD, FD_CLOEXEC);
  return false;
}

// zsh's zfsettype: the TYPE for the next transfer sent, when it changes.
int zfsettype(int type) {
  auto& z = zf();
  if (zfst_type(type) == zfst_ctyp(z.st())) return 0;
  if (zfsendcmd(zfst_type(type) == ZFST_ASCI ? "TYPE A\r\n" : "TYPE I\r\n") > 2) return 1;
  z.st() &= ~(ZFST_TMSK << ZFST_TBIT);
  z.st() |= type << ZFST_TBIT;
  return 0;
}

// zsh's zfstats: the size and modification time of a remote file (SIZE,
// MDTM) or a local one (`fd` >= 0 to fstat it instead).  0 on success, 1
// on failure, 2 when the server has no SIZE or MDTM.
int zfstats(const str* fnam, bool remote, s::int64_t* retsize, opt<str>* retmdtm, int fd) {
  auto& z = zf();
  s::int64_t sz = -1;
  opt<str> mt;
  if (retsize) *retsize = -1;
  if (retmdtm) *retmdtm = s::nullopt;
  if (remote) {
    auto& f = z.sess();
    if ((f.has_size == ZFCP_NOPE and retsize) or (f.has_mdtm == ZFCP_NOPE and retmdtm)) return 2;
    // Make sure we get the type right.
    zfsettype(zfst_type(z.st()));
    if (retsize) {
      if (zfsendcmd("SIZE " + *fnam + "\r\n") == 6) return 1;
      if (z.lastcode < 300) {
        sz = zstrtol(z.lastmsg);
        z.sess().has_size = ZFCP_YUPP;
      } else if (z.lastcode >= 500 and z.lastcode <= 504) {
        z.sess().has_size = ZFCP_NOPE;
        return 2;
      } else if (z.lastcode == 550) {
        return 1;
      }
    }
    if (retmdtm) {
      if (zfsendcmd("MDTM " + *fnam + "\r\n") == 6) return 1;
      if (z.lastcode < 300) {
        mt = z.lastmsg;
        z.sess().has_mdtm = ZFCP_YUPP;
      } else if (z.lastcode >= 500 and z.lastcode <= 504) {
        z.sess().has_mdtm = ZFCP_NOPE;
        return 2;
      } else if (z.lastcode == 550) {
        return 1;
      }
    }
  } else {
    struct stat sb{};
    if ((fd == -1 ? ::stat(fnam->c_str(), &sb) : ::fstat(fd, &sb)) < 0) return 1;
    sz = sb.st_size;
    if (retmdtm) {
      // gmtime() for consistency; FTP's date format is YYYYMMDDHHMMSS.
      struct tm tm{};
      ::gmtime_r(&sb.st_mtime, &tm);
      char buf[20];
      s::strftime(buf, sizeof buf, "%Y%m%d%H%M%S", &tm);
      mt = buf;
    }
  }
  if (retsize) *retsize = sz;
  if (retmdtm) *retmdtm = mt;
  return 0;
}

// Parameters saying what is coming, for zftp_progress.
void zfstarttrans(const str& nam, bool recv, s::int64_t sz) {
  // A size of 0 probably came from fstat() on a pipe: not told.
  if (sz > 0) zfsetparam("ZFTP_SIZE", sz, ZFPM_READONLY);
  zfsetparam("ZFTP_FILE", nam, ZFPM_READONLY);
  zfsetparam("ZFTP_TRANSFER", str(recv ? "G" : "P"), ZFPM_READONLY);
  zfsetparam("ZFTP_COUNT", s::int64_t{0}, ZFPM_READONLY);
}

void zfendtrans() {
  zfunsetparam("ZFTP_SIZE");
  zfunsetparam("ZFTP_FILE");
  zfunsetparam("ZFTP_TRANSFER");
  zfunsetparam("ZFTP_COUNT");
}

// Read with a timeout when `tmout` is set.
ssize_t zfread(int fd, char* bf, s::size_t sz, s::int64_t tmout) {
  if (tmout > 0 and not wait_fd(fd, POLLIN, Deadline(tmout))) {
    zf().drrrring = true;
    zwarn("zftp", "timeout on network read");
    errno = ETIMEDOUT;
    return -1;
  }
  return ::read(fd, bf, sz);
}

// Write with a timeout when `tmout` is set.
ssize_t zfwrite(int fd, const char* bf, s::size_t sz, s::int64_t tmout) {
  if (tmout > 0 and not wait_fd(fd, POLLOUT, Deadline(tmout))) {
    zf().drrrring = true;
    zwarn("zftp", "timeout on network write");
    errno = ETIMEDOUT;
    return -1;
  }
  return ::write(fd, bf, sz);
}

// zfread for block mode: one block's data (restart markers skipped).
ssize_t zfread_block(int fd, char* bf, s::size_t sz, s::int64_t tmout) {
  auto& z = zf();
  unsigned char hdr[3];
  s::size_t blksz;
  do {
    ssize_t n;
    do n = zfread(fd, reinterpret_cast<char*>(hdr), sizeof hdr, tmout);
    while (n < 0 and errno == EINTR);
    if (n != 3 and not z.drrrring) {
      zwarn("zftp", "failure reading FTP block header");
      return n;
    }
    if (hdr[0] & ZFHD_EOFB) z.read_eof = true;
    blksz = (static_cast<s::size_t>(hdr[1]) << 8) | hdr[2];
    if (blksz > sz) {
      zwarn("zftp", "block too large to handle");
      errno = EIO;
      return -1;
    }
    char* p = bf;
    s::size_t cnt = blksz;
    while (cnt) {
      n = zfread(fd, p, cnt, tmout);
      if (n > 0) {
        p   += n;
        cnt -= static_cast<s::size_t>(n);
      } else if (n < 0 and (errflag() or z.drrrring or errno != EINTR)) {
        return n;
      } else {
        break;
      }
    }
    if (cnt) {
      zwarn("zftp", "short data block");
      errno = EIO;
      return -1;
    }
  } while ((hdr[0] & ZFHD_MARK) and not z.read_eof);
  return (hdr[0] & ZFHD_MARK) ? 0 : static_cast<ssize_t>(blksz);
}

// zfwrite for block mode: `sz` bytes as one block, none as the EOF block.
ssize_t zfwrite_block(int fd, const char* bf, s::size_t sz, s::int64_t tmout) {
  auto& z = zf();
  unsigned char hdr[3] = {
    static_cast<unsigned char>(sz ? 0 : ZFHD_EOFB),
    static_cast<unsigned char>((sz & 0xff00) >> 8),
    static_cast<unsigned char>(sz & 0xff),
  };
  ssize_t n;
  do n = zfwrite(fd, reinterpret_cast<const char*>(hdr), sizeof hdr, tmout);
  while (n < 0 and errno == EINTR);
  if (n != 3 and not z.drrrring) {
    zwarn("zftp", "failure writing FTP block header");
    return n;
  }
  const char* p = bf;
  s::size_t cnt = sz;
  while (cnt) {
    n = zfwrite(fd, p, cnt, tmout);
    if (n > 0) {
      p   += n;
      cnt -= static_cast<s::size_t>(n);
    } else if (n < 0 and (errflag() or z.drrrring or errno != EINTR)) {
      return n;
    }
  }
  return static_cast<ssize_t>(sz);
}

using ReadWrite = ssize_t (*)(int, char*, s::size_t, s::int64_t);

ssize_t zfwrite_rw(int fd, char* bf, s::size_t sz, s::int64_t t) {
  return zfwrite(fd, bf, sz, t);
}
ssize_t zfwrite_block_rw(int fd, char* bf, s::size_t sz, s::int64_t t) {
  return zfwrite_block(fd, bf, sz, t);
}

// zsh's zfsenddata: the data connection copied to stdout (`recv`) or
// standard input copied to it, converting line ends for ASCII, then the
// transfer's reply.  True on failure.
bool zfsenddata(const str& name, bool recv, bool progress, s::int64_t startat) {
  auto& z = zf();
  // ret 2: the local read/write failed, so send an abort.
  int ret = 0;
  bool fromasc = false, toasc = false;
  s::int64_t rtmout = 0, wtmout = 0;
  // One byte more than zsh's buffer, so the CRLF check at the end of a
  // chunk reads what is left there as zsh's does.
  vec<char> lsbuf(ZF_BUFSIZE + 1, 0);
  vec<char> ascbuf;
  s::int64_t sofar = 0, last_sofar = 0;
  ReadWrite read_ptr = zfread, write_ptr = zfwrite_rw;
  int fdin, fdout;

  if (progress and has_function("zftp_progress")) {
    // ZFTP_COUNT is zero to start with.
    call_hook("zftp_progress");
    sofar = last_sofar = startat;
  }
  if (recv) {
    fdin   = z.sess().dfd;
    fdout  = STDOUT_FILENO;
    rtmout = getiparam("ZFTP_TMOUT");
    if (zfst_ctyp(z.st()) == ZFST_ASCI) fromasc = true;
    if (zfst_mode(z.st()) == ZFST_BLOC) read_ptr = zfread_block;
  } else {
    fdin   = STDIN_FILENO;
    fdout  = z.sess().dfd;
    wtmout = getiparam("ZFTP_TMOUT");
    if (zfst_ctyp(z.st()) == ZFST_ASCI) toasc = true;
    if (zfst_mode(z.st()) == ZFST_BLOC) write_ptr = zfwrite_block_rw;
  }
  if (toasc) ascbuf.resize(ZF_ASCSIZE);

  bool interact = ctx().opts.interactive();
  // SIGPIPE ignored: a write to a closed pipe gives EPIPE (zsh's zfpipe).
  struct sigaction ign{}, oldpipe{};
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  ::sigaction(SIGPIPE, &ign, &oldpipe);
  z.read_eof = false;
  while (not ret and not z.read_eof) {
    ssize_t n = toasc ? read_ptr(fdin, ascbuf.data(), ZF_ASCSIZE, rtmout)
                      : read_ptr(fdin, lsbuf.data(), ZF_BUFSIZE, rtmout);
    if (n > 0) {
      if (toasc) {
        // \n -> \r\n
        char* op = lsbuf.data();
        ssize_t cnt = n;
        for (const char* ip = ascbuf.data(); cnt--; ++ip) {
          if (*ip == '\n') {
            *op++ = '\r';
            ++n;
          }
          *op++ = *ip;
        }
      }
      if (fromasc) {
        auto* ip = static_cast<char*>(s::memchr(lsbuf.data(), '\r', static_cast<s::size_t>(n)));
        if (ip) {
          // \r\n -> \n
          char* op = ip;
          ssize_t cnt = n - (ip - lsbuf.data());
          while (cnt--) {
            if (*ip != '\r' or ip[1] != '\n') *op++ = *ip;
            else --n;
            ++ip;
          }
        }
      }
      char* op = lsbuf.data();
      sofar += n;
      for (;;) {
        ssize_t newn = write_ptr(fdout, op, static_cast<s::size_t>(n), wtmout);
        if (newn == n) break;
        if (newn < 0) {
          // A real error unless just an interrupt; the message is left
          // out after a timeout (reported) and, interactively, after a
          // Ctrl-C or a SIGPIPE.
          if (errno != EINTR or errflag() or z.drrrring) {
            if (not z.drrrring and (not interact or (not errflag() and errno != EPIPE))) {
              ret = recv ? 2 : 1;
              zwarn(name, "write failed: " + errno_text(errno));
            } else {
              ret = recv ? 3 : 1;
            }
            break;
          }
          continue;
        }
        op += newn;
        n  -= newn;
      }
    } else if (n < 0) {
      if (errno != EINTR or errflag() or z.drrrring) {
        if (not z.drrrring and (not interact or (not errflag() and errno != EPIPE))) {
          ret = recv ? 1 : 2;
          zwarn(name, "read failed: " + errno_text(errno));
        } else {
          ret = recv ? 1 : 3;
        }
        break;
      }
    } else {
      break;
    }
    if (not ret and sofar != last_sofar and progress and has_function("zftp_progress")) {
      zfsetparam("ZFTP_COUNT", sofar, ZFPM_READONLY);
      call_hook("zftp_progress");
      last_sofar = sofar;
    }
  }
  ::sigaction(SIGPIPE, &oldpipe, nullptr);
  // Any timeout was on the data connection: the control one stays.
  z.drrrring = false;
  if (not errflag() and not ret and not recv and zfst_mode(z.st()) == ZFST_BLOC) {
    // the end-of-file marker block
    ret = zfwrite_block(fdout, lsbuf.data(), 0, wtmout) < 0;
  }
  if (errflag() or ret > 1) {
    // Some error, maybe a local file or pipe problem: abort, as RFC 959
    // says (IAC IP, then IAC DM as urgent data, then ABOR).
    if (ret == 2) zwarn(name, "aborting data transfer...");
    unsigned char msg[4] = {IAC, IP, IAC, SYNCH};
    (void)::send(z.sess().ctl, msg, 3, 0);
    (void)::send(z.sess().ctl, msg + 3, 1, MSG_OOB);
    zfsendcmd("ABOR\r\n");
    // A 226 says the transfer went through and the abort was ignored;
    // the abort's own reply follows.
    if (z.lastcode != 226) ret = 1;
  }
  zfclosedata();
  if (zfgetmsg() > 2) ret = 1;
  return ret != 0;
}

// ---------------------------------------------------------------------------
// The status file
// ---------------------------------------------------------------------------

void write_status() {
  auto& z = zf();
  if (z.statfd == -1) return;
  ::lseek(z.statfd, static_cast<off_t>(z.sessno * sizeof(int)), SEEK_SET);
  (void)write_loop(z.statfd, &z.st(), sizeof(int));
}

void open_statfd() {
  auto& z = zf();
  if (z.statfd != -1) return;
  str tmpl = getsparam("TMPPREFIX").value_or("/tmp/zsh") + "XXXXXX";
  int fd = ::mkstemp(tmpl.data());
  if (fd < 0) return;
  ::unlink(tmpl.c_str());
  z.statfd = movefd(fd);
  ::fcntl(z.statfd, F_SETFD, FD_CLOEXEC);
}

// ---------------------------------------------------------------------------
// Opening and closing
// ---------------------------------------------------------------------------

// zsh's zfclose: the connection ended (a QUIT first unless the server
// went away).  With `leaveparams` the parameters and zftp_chpwd are left
// alone: it isn't the current session.
void zfclose(bool leaveparams) {
  auto& z = zf();
  auto& f = z.sess();
  if (f.ctl < 0) return;

  z.closing = true;
  if (z.zcfinish != 2) zfsendcmd("QUIT\r\n");
  if (f.ctl >= 0) {
    ::close(f.ctl);
    f.ctl = -1;
    --z.nopen;
  }
  if (z.statfd != -1) {
    // zsh marks the current session's status, whichever session closed.
    z.st() |= ZFST_CLOS;
    if (not z.nopen) {
      // the final status, in case this is a subshell
      write_status();
      ::close(z.statfd);
      z.statfd = -1;
    }
  }
  if (not leaveparams) {
    for (const char* p : ZFPARAMS) zfunsetparam(p);
    // ZFTP_PWD is unset now: up to zftp_chpwd to notice.
    if (has_function("zftp_chpwd")) call_hook("zftp_chpwd");
  }
  z.closing = z.drrrring = false;
}

int zftp_login(const str& name, const vec<str>& args, int flags);

// zsh's zftp_open: `host[:port] [user [password [account]]]`.
int zftp_open(const str& name, const vec<str>& args_in, int flags) {
  auto& z = zf();
  vec<str> args = args_in;
  if (args.empty()) {
    if (z.sess().userparams) {
      args = *z.sess().userparams;
    } else {
      zwarn(name, "no host specified");
      return 1;
    }
  }
  // Close the existing connection, if any.
  if (z.sess().ctl >= 0) zfclose(false);

  str hostnam = args[0];
  s::size_t suffix = 0;
  // An IPv6 address in square brackets (RFC 2732).
  if (not hostnam.empty() and hostnam[0] == '[') {
    hostnam.erase(0, 1);
    auto close = hostnam.find(']');
    if (close == str::npos or (close + 1 < hostnam.size() and hostnam[close + 1] != ':')) {
      zwarn(name, "Invalid host format: " + hostnam);
      return 1;
    }
    hostnam.erase(close, 1);
    suffix = close;
  }
  str portnam = "ftp";
  int port = -1;
  bool numeric = false;
  if (auto colon = hostnam.find(':', suffix); colon != str::npos) {
    str tail = hostnam.substr(colon + 1);
    hostnam.resize(colon);
    s::size_t end = 0;
    auto v = zstrtol(tail, &end);
    if (end < tail.size()) {
      // not numeric: looked up by name
      portnam = tail;
    } else {
      port = static_cast<unsigned short>(v);
      numeric = true;
    }
  }
  // zsh looks a numeric port up in the services database too, and fails
  // when it isn't listed; jfsh takes any port 1-65535.
  int tcp_port = -1;
  if (numeric) {
    auto nport = static_cast<int>(htons(static_cast<unsigned short>(port)));
    if (auto* se = ::getservbyport(nport, "tcp"))
      tcp_port = ntohs(static_cast<unsigned short>(se->s_port));
    else if (port > 0)
      tcp_port = port;
  } else if (auto* se = ::getservbyname(portnam.c_str(), "tcp")) {
    tcp_port = ntohs(static_cast<unsigned short>(se->s_port));
  }
  if (tcp_port < 0) {
    zwarn(name, "Can't find port for service `" + portnam + "'");
    return 1;
  }

  // don't try talking to the server yet
  z.zcfinish = 2;
  // One deadline for the lookup and the connection.
  Deadline dl(getiparam("ZFTP_TMOUT"));
  Sockaddr used{};
  bool connected = false;
  for (int af : {AF_INET6, AF_INET}) {
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family   = af;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_CANONNAME;
    if (::getaddrinfo(hostnam.c_str(), nullptr, &hints, &res) != 0 or not res or errflag()) {
      if (res) ::freeaddrinfo(res);
      if (af == AF_INET6) continue;
      zwarn(name, "host not found: " + hostnam);
      return 1;
    }
    zfsetparam("ZFTP_HOST", str(res->ai_canonname ? res->ai_canonname : hostnam.c_str()),
               ZFPM_READONLY);
    zfsetparam("ZFTP_PORT", s::int64_t{tcp_port}, ZFPM_READONLY);

    auto& f = z.sess();
    f.ctl = ::socket(af, SOCK_STREAM, 0);
    if (f.ctl < 0) {
      ::freeaddrinfo(res);
      zfunsetparam("ZFTP_HOST");
      zfunsetparam("ZFTP_PORT");
      if (af == AF_INET6) continue;
      zwarn(name, "socket failed: " + errno_text(errno));
      return 1;
    }
    // counts as `open' so long as it's not negative
    ++z.nopen;
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(f.ctl, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    // Every address in turn.
    int err = 1;
    bool timed_out = false;
    for (auto* ai = res; err and ai; ai = ai->ai_next) {
      Sockaddr sa{};
      s::memcpy(&sa, ai->ai_addr, ai->ai_addrlen);
      if (af == AF_INET6) sa.in6.sin6_port = htons(static_cast<unsigned short>(tcp_port));
      else                sa.in.sin_port   = htons(static_cast<unsigned short>(tcp_port));
      err = connect_until(f.ctl, &sa.a, static_cast<socklen_t>(ai->ai_addrlen), dl);
      if (err and errno == ETIMEDOUT and dl.at and dl.ms_left() == 0) timed_out = true;
      if (not err) used = sa;
      if (timed_out) break;
    }
    ::freeaddrinfo(res);
    if (timed_out) {
      auto host = getsparam("ZFTP_HOST");
      if (host and not host->empty()) zwarn(name, "timeout connecting to " + *host);
      else                            zwarn(name, "timeout on host name lookup");
      zfclose(false);
      return 1;
    }
    if (err) {
      int saved = errno;
      zfclose(false);
      if (af == AF_INET6) continue;
      zwarn(name, "connect failed: " + errno_text(saved));
      return 1;
    }
    connected = true;
    break;
  }
  if (not connected) return 1;

  auto& f = z.sess();
  {
    char pbuf[INET6_ADDRSTRLEN];
    if (used.a.sa_family == AF_INET6) ::inet_ntop(AF_INET6, &used.in6.sin6_addr, pbuf, sizeof pbuf);
    else                              ::inet_ntop(AF_INET, &used.in.sin_addr, pbuf, sizeof pbuf);
    zfsetparam("ZFTP_IP", str(pbuf), ZFPM_READONLY);
  }
  f.peer = used;
  // now we can talk to the control connection
  z.zcfinish = 0;
  // Out of the way of the user's 0-9.
  f.ctl = movefd(f.ctl);
  ::fcntl(f.ctl, F_SETFD, FD_CLOEXEC);

  socklen_t len = sizeof f.sock;
  if (::getsockname(f.ctl, &f.sock.a, &len) < 0) {
    zwarn(name, "getsockname failed: " + errno_text(errno));
    zfclose(false);
    return 1;
  }
#ifdef SO_OOBINLINE
  int on = 1;
  ::setsockopt(f.ctl, SOL_SOCKET, SO_OOBINLINE, &on, sizeof on);
#endif

  // What the server has to say about that.
  if (zfgetmsg() >= 4) {
    zfclose(false);
    return 1;
  }
  z.sess().has_size = z.sess().has_mdtm = ZFCP_UNKN;
  z.sess().dfd = -1;
  // open, ASCII data, stream mode
  z.st() = 0;
  // The status file stays while any connection is open.
  open_statfd();

  zfsetparam("ZFTP_MODE", str("S"), ZFPM_READONLY);
  // Any more arguments log in.
  if (args.size() > 1) return zftp_login(name, vec<str>(args.begin() + 1, args.end()), flags);
  return z.sess().ctl < 0;
}

// zsh's zfgetinfo: a line from standard input, after `prompt` on stderr
// when it is a terminal (without echo for `noecho`).
str zfgetinfo(const str& prompt, bool noecho) {
  bool resettty = false;
  struct termios saved{};
  if (::isatty(STDIN_FILENO)) {
    if (noecho and ::tcgetattr(STDIN_FILENO, &saved) == 0) {
      struct termios ti = saved;
      ti.c_lflag &= ~static_cast<tcflag_t>(ECHO);
      ::tcsetattr(STDIN_FILENO, TCSANOW, &ti);
      resettty = true;
    }
    s::fputs(prompt.c_str(), stderr);
    s::fflush(stderr);
  }
  // fgets() into 256 bytes: a line of at most 255 characters.
  str line;
  while (line.size() < 255) {
    char c;
    ssize_t n = ::read(STDIN_FILENO, &c, 1);
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) break;
    line += c;
    if (c == '\n') break;
  }
  if (not line.empty() and line.back() == '\n') line.pop_back();
  if (resettty) {
    // the newline wasn't echoed
    s::fputc('\n', stdout);
    s::fflush(stdout);
    ::tcsetattr(STDIN_FILENO, TCSANOW, &saved);
  }
  return line;
}

// ---------------------------------------------------------------------------
// The subcommands
// ---------------------------------------------------------------------------

// zsh's zftp_params: what an `open` without arguments uses.
int zftp_params(const str&, const vec<str>& args, int) {
  static const char* const prompts[] = {"Host: ", "User: ", "Password: ", "Account: "};
  auto& f = zf().sess();
  if (args.empty()) {
    if (not f.userparams) return 1;
    for (s::size_t i = 0; i < f.userparams->size(); ++i) {
      const str& v = (*f.userparams)[i];
      if (i == 2) s::printf("%s\n", str(v.size(), '*').c_str());
      else        s::printf("%s\n", v.c_str());
    }
    return 0;
  }
  if (args[0] == "-") {
    f.userparams = s::nullopt;
    return 0;
  }
  vec<str> newarr;
  for (s::size_t i = 0; i < args.size() and not errflag(); ++i) {
    const str& a = args[i];
    if (not a.empty() and a[0] == '?')
      newarr.push_back(zfgetinfo(a.size() > 1 ? a.substr(1) : str(prompts[i]), i == 2));
    else
      newarr.push_back(not a.empty() and a[0] == '\\' ? a.substr(1) : a);
  }
  if (errflag()) return 1;
  zf().sess().userparams = s::move(newarr);
  return 0;
}

// zsh's zfgetcwd: $ZFTP_PWD from PWD's reply, then zftp_chpwd.
int zfgetcwd() {
  auto& z = zf();
  if (z.prefs & ZFPF_DUMB) return 1;
  if (zfsendcmd("PWD\r\n") > 2) {
    zfunsetparam("ZFTP_PWD");
    return 1;
  }
  const str& m = z.lastmsg;
  s::size_t p = 0;
  while (p < m.size() and m[p] == ' ') ++p;
  if (p == m.size()) return 1;
  char endc = ' ';
  if (m[p] == '"') {
    ++p;
    endc = '"';
  }
  s::size_t e = p;
  while (e < m.size() and m[e] != endc) ++e;
  zfsetparam("ZFTP_PWD", m.substr(p, e - p), ZFPM_READONLY);
  if (has_function("zftp_chpwd")) call_hook("zftp_chpwd");
  return 0;
}

// zsh's zftp_login: USER, PASS and ACCT as the server asks, then SYST and
// PWD.
int zftp_login(const str& name, const vec<str>& args, int) {
  auto& z = zf();
  if ((z.st() & ZFST_LOGI) and zfsendcmd("REIN\r\n") >= 4) return 1;
  z.st() &= ~ZFST_LOGI;
  s::size_t ai = 0;
  str user = ai < args.size() ? args[ai++] : zfgetinfo("User: ", false);
  opt<str> acct;
  int stopit = zfsendcmd("USER " + user + "\r\n") == 6 ? 2 : 0;
  while (not stopit and not errflag()) {
    switch (z.lastcode) {
    case 230: case 202:   // user logged in; command not implemented, don't care
      stopit = 1;

    break; case 331: {   // need password
      str passwd = ai < args.size() ? args[ai++] : zfgetinfo("Password: ", true);
      if (zfsendcmd("PASS " + passwd + "\r\n") == 6) stopit = 2;
    }

    break; case 332: case 532:   // need account
      acct = ai < args.size() ? args[ai++] : zfgetinfo("Account: ", false);
      if (zfsendcmd("ACCT " + *acct + "\r\n") == 6) stopit = 2;

    break; default:   // 421, 501, 503, 530, 550 and whatever else
      stopit = 2;
    }
  }
  if (z.sess().ctl < 0) return 1;
  if (stopit == 2 or (z.lastcode != 230 and z.lastcode != 202)) {
    zwarn(name, "login failed");
    return 1;
  }
  if (ai < args.size())
    // (zsh's format text ends in a newline of its own.)
    zwarnnam(name, "warning: " + s::to_string(args.size() - ai) + " command arguments not used",
             "\n");
  z.st() |= ZFST_LOGI;
  zfsetparam("ZFTP_USER", user, ZFPM_READONLY);
  if (acct) zfsetparam("ZFTP_ACCOUNT", *acct, ZFPM_READONLY);

  // The system, once per connection: a UNIX L8 one transfers in binary.
  if (not (z.prefs & ZFPF_DUMB) and not (z.st() & ZFST_SYST)) {
    if (zfsendcmd("SYST\r\n") == 2) {
      str systype = z.lastmsg;
      if (systype.starts_with("UNIX Type: L8")) z.st() |= ZFST_IMAG;
      zfsetparam("ZFTP_SYSTEM", systype, ZFPM_READONLY);
    }
    z.st() |= ZFST_SYST;
  }
  zfsetparam("ZFTP_TYPE", str(zfst_type(z.st()) == ZFST_ASCI ? "A" : "I"), ZFPM_READONLY);
  return zfgetcwd();
}

// zsh's zftp_test: a message waiting on the control connection read (a
// 421 closes it).  0 while connected, 2 when it just closed.
int zftp_test(const str&, const vec<str>&, int) {
  auto& z = zf();
  if (z.sess().ctl < 0) return 1;
  struct pollfd p{z.sess().ctl, POLLIN, 0};
  int ret = ::poll(&p, 1, 0);
  if (ret < 0 and errno != EINTR and errno != EAGAIN) zfclose(false);
  else if (ret > 0 and p.revents) zfgetmsg();
  return z.sess().ctl >= 0 ? 0 : 2;
}

// zsh's zftp_dir: ls (NLST) or dir (LIST), in ASCII.
int zftp_dir(const str& name, const vec<str>& args, int flags) {
  zfsettype(ZFST_ASCI);
  if (zfgetdata(name, nullptr, zfargstring((flags & ZFTP_NLST) ? "NLST" : "LIST", args), false))
    return 1;
  s::fflush(stdout);   // since we're now using fd 1
  return zfsenddata(name, true, false, 0);
}

int zftp_cd(const str&, const vec<str>& args, int flags) {
  int ret;
  if ((flags & ZFTP_CDUP) or args[0] == ".." or args[0] == "../")
    ret = zfsendcmd("CDUP\r\n");
  else
    ret = zfsendcmd("CWD " + args[0] + "\r\n");
  if (ret > 2) return 1;
  return zfgetcwd() ? 1 : 0;
}

// zsh's zftp_type: the type for later transfers (not sent yet).
int zftp_type(const str& name, const vec<str>& args, int flags) {
  auto& z = zf();
  char nt;
  if (flags & (ZFTP_TBIN | ZFTP_TASC)) {
    nt = (flags & ZFTP_TBIN) ? 'I' : 'A';
  } else if (args.empty()) {
    s::printf("%c\n", zfst_type(z.st()) == ZFST_ASCI ? 'A' : 'I');
    s::fflush(stdout);
    return 0;
  } else {
    const str& a = args[0];
    nt = static_cast<char>(s::toupper(static_cast<unsigned char>(a.empty() ? '\0' : a[0])));
    if (a.size() != 1 or (nt != 'A' and nt != 'B' and nt != 'I')) {
      zwarn(name, "transfer type " + a + " not recognised");
      return 1;
    }
    if (nt == 'B') nt = 'I';   // binary = image
  }
  z.st() &= ~ZFST_TMSK;
  z.st() |= nt == 'I' ? ZFST_IMAG : ZFST_ASCI;
  zfsetparam("ZFTP_TYPE", str(1, nt), ZFPM_READONLY);
  return 0;
}

int zftp_mode(const str& name, const vec<str>& args, int) {
  auto& z = zf();
  if (args.empty()) {
    s::printf("%c\n", zfst_mode(z.st()) == ZFST_STRE ? 'S' : 'B');
    s::fflush(stdout);
    return 0;
  }
  str a = args[0];
  if (not a.empty()) a[0] = static_cast<char>(s::toupper(static_cast<unsigned char>(a[0])));
  char nt = a.empty() ? '\0' : a[0];
  if (a.size() != 1 or (nt != 'S' and nt != 'B')) {
    zwarn(name, "transfer mode " + a + " not recognised");
    return 1;
  }
  if (zfsendcmd(str("MODE ") + nt + "\r\n") > 2) return 1;
  // zsh keeps only the mode bit here (`&= ZFST_MMSK`, not `&= ~ZFST_MMSK`):
  // the type, login and the rest are forgotten, and block mode, once set,
  // stays.  Kept, as what transfers do next depends on it.
  z.st() &= ZFST_MMSK;
  z.st() |= nt == 'S' ? ZFST_STRE : ZFST_BLOC;
  zfsetparam("ZFTP_MODE", a, ZFPM_READONLY);
  return 0;
}

// zsh's zftp_local, for `local` and `remote`: "size mtime" of each file,
// the name first when there are several.
int zftp_local(const str&, const vec<str>& args, int flags) {
  bool more = args.size() > 1, dofd = args.empty();
  int ret = 0;
  for (s::size_t i = 0; i < args.size() or dofd; ++i) {
    s::int64_t sz;
    opt<str> mt;
    const str* fn = dofd ? nullptr : &args[i];
    int newret = zfstats(fn, not (flags & ZFTP_HERE), &sz, &mt, dofd ? 0 : -1);
    if (newret == 2) return 2;   // at least one is not implemented
    if (newret) {
      ret = 1;
      if (dofd) break;
      continue;
    }
    if (more) s::printf("%s ", fn->c_str());
    s::printf("%lld %s\n", static_cast<long long>(sz), mt ? mt->c_str() : "(null)");
    if (dofd) break;
  }
  s::fflush(stdout);
  return ret;
}

// zsh's zftp_getput: get to stdout, put and append from stdin, a whole
// file each.
int zftp_getput(const str& name, const vec<str>& args, int flags) {
  auto& z = zf();
  int ret = 0;
  bool recv = flags & ZFTP_RECV, getsize = false, progress = true;
  str cmd = recv ? "RETR " : (flags & ZFTP_APPE) ? "APPE " : "STOR ";

  zfsettype(zfst_type(z.st()));
  if (recv) s::fflush(stdout);   // since we may be using fd 1
  for (s::size_t i = 0; i < args.size(); ++i) {
    opt<str> rest;
    s::int64_t startat = 0;
    if (progress and has_function("zftp_progress")) {
      s::int64_t sz = -1;
      // SIZE for a remote file, unless a RETR reply already gave the
      // size (the first call of zftp_progress comes in zfsenddata()).
      if ((not (z.prefs & ZFPF_DUMB) and (z.st() & (ZFST_NOSZ | ZFST_TRSZ)) != ZFST_TRSZ)
          or not recv) {
        // the 0 is the local fd to fstat for a put
        zfstats(&args[i], recv, &sz, nullptr, 0);
        if (recv and sz == -1) getsize = true;
      } else {
        getsize = true;
      }
      zfstarttrans(args[i], recv, sz);
    }
    if (flags & ZFTP_REST) {
      startat = zstrtol(args[i + 1]);
      rest = "REST " + args[i + 1] + "\r\n";
    }
    if (zfgetdata(name, rest ? &*rest : nullptr, cmd + args[i] + "\r\n", getsize))
      ret = 2;
    else if (zfsenddata(name, recv, progress, startat))
      ret = 1;
    // The final progress report, when zfsenddata() was reached.
    if (progress and ret != 2 and has_function("zftp_progress")) {
      zfsetparam("ZFTP_TRANSFER", str(recv ? "GF" : "PF"), ZFPM_READONLY);
      call_hook("zftp_progress");
    }
    if (rest) ++i;
    if (errflag()) break;
  }
  zfendtrans();
  return ret != 0;
}

int zftp_delete(const str&, const vec<str>& args, int) {
  int ret = 0;
  for (const auto& a : args)
    if (zfsendcmd("DELE " + a + "\r\n") > 2) ret = 1;
  return ret;
}

int zftp_mkdir(const str&, const vec<str>& args, int flags) {
  return zfsendcmd(((flags & ZFTP_DELE) ? "RMD " : "MKD ") + args[0] + "\r\n") > 2;
}

int zftp_rename(const str&, const vec<str>& args, int) {
  if (zfsendcmd("RNFR " + args[0] + "\r\n") == 3 and zfsendcmd("RNTO " + args[1] + "\r\n") == 2)
    return 0;
  return 1;
}

int zftp_quote(const str&, const vec<str>& args, int flags) {
  str cmd = (flags & ZFTP_SITE) ? zfargstring("SITE", args) : zfargstring(args[0], args, 1);
  return zfsendcmd(cmd) > 2;
}

int zftp_close(const str&, const vec<str>&, int) {
  zfclose(false);
  return 0;
}

// ---------------------------------------------------------------------------
// Sessions: the connection, its parameters and `zftp params`
// ---------------------------------------------------------------------------

// zsh's newsession: the session `nm` made current, created when new.
void newsession(const str& nm) {
  auto& z = zf();
  s::size_t i = 0;
  while (i < z.sessions.size() and z.sessions[i].name != nm) ++i;
  if (i == z.sessions.size()) {
    Session s;
    s.name = nm;
    z.sessions.push_back(s::move(s));
    z.status.push_back(0);
  }
  z.sessno = i;
  zfsetparam("ZFTP_SESSION", nm, ZFPM_READONLY);
}

// The current session's parameters saved.
void savesession() {
  auto& f = zf().sess();
  for (s::size_t i = 0; i < ZFPARAMS.size(); ++i) f.params[i] = getsparam(ZFPARAMS[i]);
}

// zsh's switchsession: `nm` current, its parameters back (as scalars).
void switchsession(const str& nm) {
  newsession(nm);
  auto& f = zf().sess();
  for (s::size_t i = 0; i < ZFPARAMS.size(); ++i) {
    if (f.params[i]) {
      zfsetparam(ZFPARAMS[i], *f.params[i], ZFPM_READONLY);
      f.params[i] = s::nullopt;
    } else {
      zfunsetparam(ZFPARAMS[i]);
    }
  }
}

int zftp_session(const str&, const vec<str>& args, int) {
  auto& z = zf();
  if (args.empty()) {
    for (const auto& f : z.sessions) s::printf("%s\n", f.name.c_str());
    s::fflush(stdout);
    return 0;
  }
  // Already there: a no-op, not an error.
  if (args[0] == z.sess().name) return 0;
  savesession();
  switchsession(args[0]);
  return 0;
}

int zftp_rmsession(const str&, const vec<str>& args, int) {
  auto& z = zf();
  s::size_t no = 0;
  while (no < z.sessions.size()
         and not (args.empty() ? no == z.sessno : z.sessions[no].name == args[0]))
    ++no;
  if (no == z.sessions.size()) return 1;

  opt<str> newsess;
  if (no == z.sessno) {
    // The current one: closed, and the first other one made current.
    zfclosedata();
    zfclose(false);
    if (z.sessions.size() > 1) newsess = z.sessions[no == 0 ? 1 : 0].name;
  } else {
    // Another one: closed, leaving the parameters alone.  zfclose() works
    // on the current session, so that is swapped in, but zsh's session
    // number (and with it the status marked closed) stays the current one.
    s::swap(z.sessions[no], z.sessions[z.sessno]);
    zfclosedata();
    zfclose(true);
    s::swap(z.sessions[no], z.sessions[z.sessno]);
  }
  s::size_t cur = z.sessno;
  z.sessions.erase(z.sessions.begin() + static_cast<s::ptrdiff_t>(no));
  z.status.erase(z.status.begin() + static_cast<s::ptrdiff_t>(no));
  if (not z.sessions.empty()) {
    if (cur > no) z.sessno = cur - 1;
    if (newsess) switchsession(*newsess);
  } else {
    // The last one went: start again from scratch.
    newsession("default");
  }
  return 0;
}

// ---------------------------------------------------------------------------
// The builtin
// ---------------------------------------------------------------------------

struct ZftpCmd {
  const char* nam;
  int (*fun)(const str&, const vec<str>&, int);
  int min, max, flags;
};

constexpr ZftpCmd ZFTPCMDTAB[] = {
  {"open",      zftp_open,      0,  4, 0},
  {"params",    zftp_params,    0,  4, 0},
  {"login",     zftp_login,     0,  3, ZFTP_CONN},
  {"user",      zftp_login,     0,  3, ZFTP_CONN},
  {"test",      zftp_test,      0,  0, ZFTP_TEST},
  {"cd",        zftp_cd,        1,  1, ZFTP_CONN | ZFTP_LOGI},
  {"cdup",      zftp_cd,        0,  0, ZFTP_CONN | ZFTP_LOGI | ZFTP_CDUP},
  {"dir",       zftp_dir,       0, -1, ZFTP_CONN | ZFTP_LOGI},
  {"ls",        zftp_dir,       0, -1, ZFTP_CONN | ZFTP_LOGI | ZFTP_NLST},
  {"type",      zftp_type,      0,  1, ZFTP_CONN | ZFTP_LOGI},
  {"ascii",     zftp_type,      0,  0, ZFTP_CONN | ZFTP_LOGI | ZFTP_TASC},
  {"binary",    zftp_type,      0,  0, ZFTP_CONN | ZFTP_LOGI | ZFTP_TBIN},
  {"mode",      zftp_mode,      0,  1, ZFTP_CONN | ZFTP_LOGI},
  {"local",     zftp_local,     0, -1, ZFTP_HERE},
  {"remote",    zftp_local,     1, -1, ZFTP_CONN | ZFTP_LOGI},
  {"get",       zftp_getput,    1, -1, ZFTP_CONN | ZFTP_LOGI | ZFTP_RECV},
  {"getat",     zftp_getput,    2,  2, ZFTP_CONN | ZFTP_LOGI | ZFTP_RECV | ZFTP_REST},
  {"put",       zftp_getput,    1, -1, ZFTP_CONN | ZFTP_LOGI},
  {"putat",     zftp_getput,    2,  2, ZFTP_CONN | ZFTP_LOGI | ZFTP_REST},
  {"append",    zftp_getput,    1, -1, ZFTP_CONN | ZFTP_LOGI | ZFTP_APPE},
  {"appendat",  zftp_getput,    2,  2, ZFTP_CONN | ZFTP_LOGI | ZFTP_APPE | ZFTP_REST},
  {"delete",    zftp_delete,    1, -1, ZFTP_CONN | ZFTP_LOGI},
  {"mkdir",     zftp_mkdir,     1,  1, ZFTP_CONN | ZFTP_LOGI},
  {"rmdir",     zftp_mkdir,     1,  1, ZFTP_CONN | ZFTP_LOGI | ZFTP_DELE},
  {"rename",    zftp_rename,    2,  2, ZFTP_CONN | ZFTP_LOGI},
  {"quote",     zftp_quote,     1, -1, ZFTP_CONN},
  {"site",      zftp_quote,     1, -1, ZFTP_CONN | ZFTP_SITE},
  {"close",     zftp_close,     0,  0, ZFTP_CONN},
  {"quit",      zftp_close,     0,  0, ZFTP_CONN},
  {"session",   zftp_session,   0,  1, ZFTP_SESS},
  {"rmsession", zftp_rmsession, 0,  1, ZFTP_SESS},
};

int builtin_zftp(vec<str>& argv, ExecContext& c) {
  auto& z = zf();
  z.ctx = &c;
  ZOps ops;
  int first = zsh_options(argv, nullptr, 1, -1, ops);
  if (first < 0) return 1;
  const str cnam = argv[static_cast<s::size_t>(first)];
  vec<str> args(argv.begin() + first + 1, argv.end());

  const ZftpCmd* zptr = nullptr;
  for (const auto& e : ZFTPCMDTAB)
    if (cnam == e.nam) zptr = &e;
  if (not zptr) {
    zwarn("zftp", "no such subcommand: " + cnam);
    return 1;
  }
  int n = static_cast<int>(args.size());
  if (n < zptr->min or (zptr->max != -1 and n > zptr->max)) {
    zwarn("zftp", "wrong no. of arguments for " + cnam);
    return 1;
  }
  str fullname = "zftp " + cnam;

  if (z.statfd != -1 and not (zptr->flags & ZFTP_SESS)) {
    // The status, in case a subshell changed it.
    int oldstatus = z.st();
    ::lseek(z.statfd, 0, SEEK_SET);
    vec<int> buf(z.status.size(), 0);
    ssize_t got = ::read(z.statfd, buf.data(), buf.size() * sizeof(int));
    for (s::size_t i = 0; got > 0 and i < static_cast<s::size_t>(got) / sizeof(int); ++i)
      z.status[i] = buf[i];
    if (z.sess().ctl >= 0 and (z.st() & ZFST_CLOS)) {
      // closed in a subshell without us knowing
      z.zcfinish = 2;
      zfclose(false);
    } else {
      if (zfst_type(oldstatus) != zfst_type(z.st()))
        zfsetparam("ZFTP_TYPE", str(zfst_type(z.st()) == ZFST_ASCI ? "A" : "I"), ZFPM_READONLY);
      if (zfst_mode(oldstatus) != zfst_mode(z.st()))
        zfsetparam("ZFTP_MODE", str(zfst_mode(z.st()) == ZFST_BLOC ? "B" : "S"), ZFPM_READONLY);
    }
  }
  int ret = 0;
  // A message waiting (a 421) or a dead connection, noticed first.
  if (z.sess().ctl >= 0 and not (zptr->flags & (ZFTP_TEST | ZFTP_SESS)))
    ret = zftp_test("zftp test", {}, 0);
  if ((zptr->flags & ZFTP_CONN) and z.sess().ctl < 0) {
    // With 2 the test just said why.
    if (ret != 2) zwarn(fullname, "not connected.");
    return 1;
  }

  if (auto prefs = getsparam("ZFTP_PREFS")) {
    z.prefs = 0;
    for (char ch : *prefs) {
      switch (s::toupper(static_cast<unsigned char>(ch))) {
      case 'S':
        z.prefs |= ZFPF_SNDP;

      break; case 'P':
        // passive, unless sendport was asked for first
        if (not (z.prefs & ZFPF_SNDP)) z.prefs |= ZFPF_PASV;

      break; case 'D':
        z.prefs |= ZFPF_DUMB;

      break; default:
        zwarn("zftp", str("preference ") + ch + " not recognized");
      }
    }
  }

  ret = zptr->fun(fullname, args, zptr->flags);

  if (z.drrrring) {
    // A timeout: the connection closes, without a QUIT.
    z.zcfinish = 2;
    zfclose(false);
  }
  // The status, for another process, for the active session.
  write_status();
  return ret;
}

// zsh's zftp_cleanup: every session closed, the current one's parameters
// unset.
void zftp_cleanup() {
  auto& z = zf();
  s::size_t cur = z.sessno;
  for (s::size_t i = 0; i < z.sessions.size(); ++i) {
    z.sessno = i;
    zfclosedata();
    zfclose(i != cur);
  }
  z.sessno = 0;
  zfunsetparam("ZFTP_SESSION");
  if (z.statfd != -1) ::close(z.statfd);
  z.sessions.clear();
  z.status.clear();
  z.statfd = -1;
  z.nopen  = 0;
}

}  // namespace

void register_zftp_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/zftp", [](ModuleFeatures& out, ExecContext& c) {
    auto& z = zf();
    z.ctx = &c;
    // zsh's zftp.mdd has moddeps="zsh/net/tcp": its setup_ loads that
    // module first (a plain load, not a `zmodload -d` dependency).
    (void)c.modules.require("zsh/net/tcp");
    // A fresh load starts with no sessions, as in a new shell.
    if (not z.sessions.empty()) zftp_cleanup();
    z = State{};
    z.ctx = &c;
    out.builtins.push_back(BuiltinDef{"zftp", builtin_zftp, BINF_NONE, 0});
    // Defaults, not module features: they stay after an unload.
    zfsetparam("ZFTP_VERBOSE", str("450"), ZFPM_IFUNSET);
    zfsetparam("ZFTP_TMOUT", s::int64_t{60}, ZFPM_IFUNSET);
    zfsetparam("ZFTP_PREFS", str("PS"), ZFPM_IFUNSET);
    newsession("default");
    ExecContext* cp = &c;
    out.on_unload = [cp] {
      zf().ctx = cp;
      zftp_cleanup();
      zf() = State{};
    };
  });
}

}  // namespace jfsh
