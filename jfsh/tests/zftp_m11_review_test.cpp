// Tests for the M11 review of zsh/zftp: messages, argument checks, return
// codes, the $ZFTP_* parameters, verbose replies, sessions, passive and
// send-port data connections, block mode, restarts and the zftp_chpwd and
// zftp_progress hooks.  Expected values are zsh 5.9's, against a server
// that answers as the scripted one below.  Uses the in-process Shell
// fixture and loopback on ephemeral ports.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh::test {

namespace {

// A small FTP server over an in-memory tree: hello.txt, crlf.txt and
// sub/inner.txt to start with.  Users: anon/secret (230 after a two-line
// 230-), nopass (no password), acct (asks for an account), win (a
// Windows_NT system), bad (refused).  SITE extras: multi, close, late421,
// delay, sleep N, junk, nopasv.
struct FtpServer {
  FtpServer() {
    files["/hello.txt"]     = "line1\nline2\n";
    files["/crlf.txt"]      = "a\r\nb\nc\r";
    files["/sub/inner.txt"] = "nested\n";
    dirs = {"/", "/sub"};
    listen_fd = listen_on(port);
    acceptor = s::thread([this] { accept_loop(); });
  }
  ~FtpServer() {
    stop = true;
    acceptor.join();
    for (auto& t : workers) t.join();
    ::close(listen_fd);
  }

  static int listen_on(int& port_out) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof a);
    ::listen(fd, 5);
    socklen_t len = sizeof a;
    ::getsockname(fd, reinterpret_cast<struct sockaddr*>(&a), &len);
    port_out = ntohs(a.sin_port);
    return fd;
  }

  static bool readable(int fd, int ms) {
    struct pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, ms) > 0;
  }

  void accept_loop() {
    while (not stop) {
      if (not readable(listen_fd, 50)) continue;
      int c = ::accept(listen_fd, nullptr, nullptr);
      if (c >= 0) workers.emplace_back([this, c] { Conn(*this, c).run(); });
    }
  }

  str file(const str& path) {
    s::lock_guard lock(mu);
    return files[path];
  }

  struct Conn {
    Conn(FtpServer& server, int fd) : srv(server), c(fd) {}

    FtpServer& srv;
    int        c;
    str        cwd = "/";
    char       type = 'A';
    char       mode = 'S';
    int        pasv = -1;
    int        port = -1;
    long       rest = 0;
    str        user, rnfr, syst = "215 UNIX Type: L8";
    bool       nopasv = false;

    void send(const str& text) {
      str t = text + "\r\n";
      (void)::send(c, t.data(), t.size(), 0);
    }

    str path(str p) const {
      if (p.empty() or p[0] != '/') p = cwd + "/" + p;
      vec<str> parts;
      s::size_t i = 0;
      while (i <= p.size()) {
        auto j = p.find('/', i);
        if (j == str::npos) j = p.size();
        str w = p.substr(i, j - i);
        if (w == "..") { if (not parts.empty()) parts.pop_back(); }
        else if (not w.empty() and w != ".") parts.push_back(w);
        i = j + 1;
      }
      str out;
      for (const auto& w : parts) out += "/" + w;
      return out.empty() ? "/" : out;
    }

    int data() {
      int d = -1;
      if (pasv >= 0) {
        if (readable(pasv, 10000)) d = ::accept(pasv, nullptr, nullptr);
        ::close(pasv);
        pasv = -1;
      } else if (port >= 0) {
        d = ::socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(static_cast<s::uint16_t>(port));
        ::connect(d, reinterpret_cast<struct sockaddr*>(&a), sizeof a);
        port = -1;
      }
      return d;
    }

    void send_data(str body) {
      if (type == 'A') {
        str t;
        for (s::size_t i = 0; i < body.size(); ++i) {
          if (body[i] == '\r' and i + 1 < body.size() and body[i + 1] == '\n') continue;
          if (body[i] == '\n') t += '\r';
          t += body[i];
        }
        body = t;
      }
      if (mode == 'B') {
        str out;
        for (s::size_t i = 0; i < body.size(); i += 1000) {
          str chunk = body.substr(i, 1000);
          out += '\0';
          out += static_cast<char>(chunk.size() >> 8);
          out += static_cast<char>(chunk.size() & 255);
          out += chunk;
        }
        out += str("\x40\0\0", 3);
        body = out;
      }
      int d = data();
      (void)::send(d, body.data(), body.size(), 0);
      ::close(d);
    }

    str recv_data() {
      int d = data();
      str buf;
      char b[4096];
      ssize_t n;
      while ((n = ::read(d, b, sizeof b)) > 0) buf.append(b, static_cast<s::size_t>(n));
      ::close(d);
      if (mode == 'B') {
        str out;
        for (s::size_t i = 0; i + 3 <= buf.size();) {
          auto fl = static_cast<unsigned char>(buf[i]);
          s::size_t len = static_cast<unsigned char>(buf[i + 1]) * 256u
                        + static_cast<unsigned char>(buf[i + 2]);
          out += buf.substr(i + 3, len);
          i += 3 + len;
          if (fl & 64) break;
        }
        buf = out;
      }
      if (type == 'A') {
        str t;
        for (s::size_t i = 0; i < buf.size(); ++i)
          if (not (buf[i] == '\r' and i + 1 < buf.size() and buf[i + 1] == '\n')) t += buf[i];
        buf = t;
      }
      return buf;
    }

    bool isfile(const str& p) { s::lock_guard l(srv.mu); return srv.files.contains(p); }
    bool isdir(const str& p)  { s::lock_guard l(srv.mu); return srv.dirs.contains(p); }

    vec<str> listdir(const str& dir) {
      s::lock_guard l(srv.mu);
      vec<str> names;
      str prefix = dir == "/" ? "/" : dir + "/";
      auto add = [&](const str& p) {
        if (p.size() > prefix.size() and p.starts_with(prefix)
            and p.find('/', prefix.size()) == str::npos)
          names.push_back(p.substr(prefix.size()));
      };
      for (const auto& [p, _] : srv.files) add(p);
      for (const auto& p : srv.dirs) add(p);
      s::sort(names.begin(), names.end());
      return names;
    }

    void listing(const str& a, bool nlst) {
      str arg = a;
      if (a.starts_with("-")) arg = a.find(' ') == str::npos ? "" : a.substr(a.find(' ') + 1);
      str p = path(arg.empty() ? "." : arg);
      if (not isdir(p) and not isfile(p)) {
        send("550 " + (arg.empty() ? str(".") : arg) + ": No such file or directory");
        return;
      }
      vec<str> names = isdir(p) ? listdir(p) : vec<str>{p.substr(p.rfind('/') + 1)};
      send("150 Opening ASCII mode data connection for file list");
      str body;
      for (const auto& n : names) {
        if (nlst) {
          body += n + "\n";
        } else {
          str full = isdir(p) ? (p == "/" ? "/" + n : p + "/" + n) : p;
          bool d = isdir(full);
          char line[256];
          s::snprintf(line, sizeof line, "%s 1 ftp ftp %8zu Jan  1 00:00 %s\n",
                      d ? "drwxr-xr-x" : "-rw-r--r--", d ? 0 : srv.file(full).size(), n.c_str());
          body += line;
        }
      }
      send_data(body);
      send("226 Transfer complete");
    }

    void store(const str& a, bool append) {
      str p = path(a);
      send("150 Ok to send data");
      str body = recv_data();
      {
        s::lock_guard l(srv.mu);
        str& f = srv.files[p];
        if (append) {
          f += body;
        } else if (rest) {
          if (f.size() > static_cast<s::size_t>(rest)) f.resize(static_cast<s::size_t>(rest));
          f += body;
        } else {
          f = body;
        }
      }
      rest = 0;
      send("226 Transfer complete");
    }

    void run() {
      send("220 fake ftp ready");
      str buf;
      char ch;
      for (;;) {
        // The shell may leave a session open: stop with the server.
        while (not srv.stop and not readable(c, 50)) {}
        if (srv.stop) break;
        ssize_t n = ::read(c, &ch, 1);
        if (n <= 0) break;
        if (ch != '\n') { buf += ch; continue; }
        if (not buf.empty() and buf.back() == '\r') buf.pop_back();
        str line = s::move(buf);
        buf.clear();
        auto sp = line.find(' ');
        str verb = line.substr(0, sp);
        str a = sp == str::npos ? "" : line.substr(sp + 1);
        if (not handle(verb, a)) break;
      }
      ::close(c);
      if (pasv >= 0) ::close(pasv);
    }

    // false: the connection ends
    bool handle(const str& verb, const str& a) {
      if (verb == "USER") {
        user = a;
        if (a == "nopass")   send("230 logged in, no password");
        else if (a == "bad") send("530 go away");
        else {
          if (a == "win") syst = "215 Windows_NT";
          send("331 password please");
        }
      } else if (verb == "PASS") {
        if (user == "acct")     send("332 need account");
        else if (a == "secret") send("230-welcome\r\n230-  second line\r\n230 logged in");
        else                    send("530 login incorrect");
      } else if (verb == "NOOP") {
        send("200 noop");
      } else if (verb == "ACCT") {
        send("230 account ok");
      } else if (verb == "REIN") {
        send("220 reinitialised");
      } else if (verb == "SYST") {
        send(syst);
      } else if (verb == "TYPE") {
        type = a[0];
        send(str("200 Type set to ") + type);
      } else if (verb == "MODE") {
        mode = a[0];
        send(str("200 Mode set to ") + mode);
      } else if (verb == "PWD") {
        send("257 \"" + cwd + "\" is current directory");
      } else if (verb == "CWD" or verb == "CDUP") {
        str p = path(verb == "CDUP" ? ".." : a);
        if (isdir(p)) { cwd = p; send("250 CWD ok"); }
        else          send("550 " + a + ": No such file or directory");
      } else if (verb == "PASV") {
        if (nopasv) { send("502 no passive"); return true; }
        int p = 0;
        pasv = listen_on(p);
        send("227 Entering Passive Mode (127,0,0,1," + s::to_string(p >> 8) + ","
             + s::to_string(p & 255) + ").");
      } else if (verb == "PORT") {
        int n[6];
        s::sscanf(a.c_str(), "%d,%d,%d,%d,%d,%d", &n[0], &n[1], &n[2], &n[3], &n[4], &n[5]);
        port = n[4] * 256 + n[5];
        send("200 PORT command successful");
      } else if (verb == "LIST" or verb == "NLST") {
        listing(a, verb == "NLST");
      } else if (verb == "REST") {
        rest = s::atol(a.c_str());
        send("350 Restarting at " + a);
      } else if (verb == "RETR") {
        str p = path(a);
        if (not isfile(p)) {
          send("550 " + a + ": No such file or directory");
          rest = 0;
          if (pasv >= 0) { ::close(pasv); pasv = -1; }
          return true;
        }
        str body = srv.file(p);
        body = body.substr(s::min(body.size(), static_cast<s::size_t>(rest)));
        rest = 0;
        send(str("150 Opening ") + (type == 'I' ? "BINARY" : "ASCII") + " mode data connection for "
             + a + " (" + s::to_string(body.size()) + " bytes).");
        send_data(body);
        send("226 Transfer complete");
      } else if (verb == "STOR" or verb == "APPE") {
        store(a, verb == "APPE");
      } else if (verb == "DELE") {
        str p = path(a);
        s::lock_guard l(srv.mu);
        if (srv.files.erase(p)) send("250 DELE command successful");
        else                    send("550 " + a + ": No such file or directory");
      } else if (verb == "MKD") {
        str p = path(a);
        s::lock_guard l(srv.mu);
        if (srv.dirs.insert(p).second) send("257 \"" + a + "\" created");
        else                           send("550 " + a + ": File exists");
      } else if (verb == "RMD") {
        s::lock_guard l(srv.mu);
        if (srv.dirs.erase(path(a))) send("250 RMD command successful");
        else                         send("550 " + a + ": No such file or directory");
      } else if (verb == "RNFR") {
        if (isfile(path(a))) { rnfr = a; send("350 ready for RNTO"); }
        else                 send("550 " + a + ": No such file or directory");
      } else if (verb == "RNTO") {
        s::lock_guard l(srv.mu);
        auto node = srv.files.extract(path(rnfr));
        node.key() = path(a);
        srv.files.insert(s::move(node));
        send("250 rename successful");
      } else if (verb == "SIZE") {
        str p = path(a);
        if (isfile(p)) send("213 " + s::to_string(srv.file(p).size()));
        else           send("550 " + a + ": No such file or directory");
      } else if (verb == "MDTM") {
        if (isfile(path(a))) send("213 20260102080405");
        else                 send("550 " + a + ": No such file or directory");
      } else if (verb == "SITE") {
        str w = a.substr(0, a.find(' '));
        if (w == "multi") {
          send("211-first line\r\n continued text\r\n211-third\r\n211 end");
        } else if (w == "close") {
          send("421 closing down");
          return false;
        } else if (w == "late421") {
          send("200 ok");
          s::this_thread::sleep_for(s::chrono::milliseconds(200));
          send("421 timeout, closing");
          return false;
        } else if (w == "delay") {
          send("120 wait a bit");
          send("200 ready now");
        } else if (w == "sleep") {
          s::this_thread::sleep_for(s::chrono::seconds(s::atoi(a.c_str() + 6)));
          send("200 slept");
        } else if (w == "junk") {
          send("hello there");
        } else if (w == "nopasv") {
          nopasv = true;
          send("200 no pasv now");
        } else {
          send("200 SITE " + a + " ok");
        }
      } else if (verb == "QUIT") {
        send("221 Goodbye.");
        return false;
      } else {
        send("502 command not implemented");
      }
      return true;
    }
  };

  s::mutex                 mu;
  s::map<str, str>         files;
  s::set<str>              dirs;
  int                      listen_fd = -1;
  int                      port = 0;
  s::atomic<bool>          stop{false};
  s::thread                acceptor;
  vec<s::thread>           workers;
};

// The script with `P` replaced by the server's port.
str with_port(str script, int port) {
  str p = s::to_string(port);
  for (s::size_t at; (at = script.find("127.0.0.1:P")) != str::npos;)
    script.replace(at + 10, 1, p);
  return "zmodload zsh/zftp\n" + script;
}

str slurp(const sf::path& p) {
  str s;
  if (s::FILE* f = s::fopen(p.c_str(), "rb")) {
    char b[256];
    s::size_t n;
    while ((n = s::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    s::fclose(f);
  }
  return s;
}

str od(strv bytes) {
  str out;
  for (char c : bytes) {
    auto ch = static_cast<unsigned char>(c);
    if (ch == '\n')      out += "\\n";
    else if (ch == '\r') out += "\\r";
    else                 out += static_cast<char>(ch);
  }
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Without a server
// ---------------------------------------------------------------------------

TEST(ZftpM11Review, ArgumentAndConnectionErrors) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp\n"
                  "zftp; print $?\n"
                  "zftp -x; zftp cd; zftp cd a b; zftp session a b; zftp getat x\n"
                  "zftp ls; zftp close; zftp type; print $?\n"
                  "zftp test; print test:$?\n"
                  "zftp rmsession nope; print rm:$?\n"
                  "zftp open; print open:$?");
  EXPECT_EQ(r.out, "1\n1\ntest:1\nrm:1\nopen:1\n");
  EXPECT_EQ(r.err,
            "jfsh:zftp:2: not enough arguments\n"
            "jfsh:zftp:3: no such subcommand: -x\n"
            "jfsh:zftp:3: wrong no. of arguments for cd\n"
            "jfsh:zftp:3: wrong no. of arguments for cd\n"
            "jfsh:zftp:3: wrong no. of arguments for session\n"
            "jfsh:zftp:3: wrong no. of arguments for getat\n"
            "jfsh:zftp ls:4: not connected.\n"
            "jfsh:zftp close:4: not connected.\n"
            "jfsh:zftp type:4: not connected.\n"
            "jfsh:zftp open:7: no host specified\n");
}

TEST(ZftpM11Review, OpenFailures) {
  int port = 0;
  int fd = FtpServer::listen_on(port);
  ::close(fd);   // nothing listens there now
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp\n"
                  "zftp open 127.0.0.1:" + s::to_string(port) + "; print $?\n"
                  "print ${ZFTP_HOST-unset} ${ZFTP_PORT-unset}\n"
                  "zftp open '[::1'; zftp open '[::1]x'; zftp open 127.0.0.1:nosuchsvc\n"
                  "zftp open 127.0.0.1:; zftp open host.invalid; print $?");
  EXPECT_EQ(r.out, "1\nunset unset\n1\n");
  EXPECT_EQ(r.err,
            "jfsh:zftp open:2: connect failed: connection refused\n"
            "jfsh:zftp open:4: Invalid host format: ::1\n"
            "jfsh:zftp open:4: Invalid host format: ::1]x\n"
            "jfsh:zftp open:4: Can't find port for service `nosuchsvc'\n"
            "jfsh:zftp open:5: Can't find port for service `ftp'\n"
            "jfsh:zftp open:5: host not found: host.invalid\n");
}

// zftp.mdd's moddeps: zsh/net/tcp is loaded first, as a plain load (no
// `zmodload -d` dependency), so it can be unloaded again.
TEST(ZftpM11Review, NetTcpIsLoadedFirst) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp; zmodload | grep -v zsh/main\n"
                  "zmodload -Ld | grep -c zftp\n"
                  "zmodload -u zsh/net/tcp; print u:$?; zmodload | grep -v zsh/main");
  EXPECT_EQ(r.out, "zsh/net/tcp\nzsh/zftp\n0\nu:0\nzsh/zftp\n");
  EXPECT_EQ(r.err, "");
}

TEST(ZftpM11Review, DefaultParameters) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp\n"
                  "typeset -p ZFTP_VERBOSE ZFTP_TMOUT ZFTP_PREFS ZFTP_SESSION\n"
                  "print ${ZFTP_TYPE-unset} ${ZFTP_MODE-unset}\n"
                  "ZFTP_SESSION=x");
  EXPECT_EQ(r.out,
            "typeset ZFTP_VERBOSE=450\n"
            "typeset -i ZFTP_TMOUT=60\n"
            "typeset ZFTP_PREFS=PS\n"
            "typeset -r ZFTP_SESSION=default\n"
            "unset unset\n");
  EXPECT_EQ(r.err, "jfsh:4: read-only variable: ZFTP_SESSION\n");
}

TEST(ZftpM11Review, ParamsAndLocal) {
  TempDir td;
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp; D=" + td.path.string() + "\n"
                  "zftp params; print $?\n"
                  "zftp params host user secret '\\?acct'; zftp params\n"
                  "zftp params -; zftp params; print $?\n"
                  "zftp params a b c d e; print $?\n"
                  "ZFTP_PREFS=XQ; zftp local /nonexistent; print local:$?; ZFTP_PREFS=PS\n"
                  "print -n abc > $D/f1; print -n defgh > $D/f2\n"
                  "TZ=UTC touch -t 202601020304.05 $D/f1 $D/f2\n"
                  "(cd $D; zftp local f1; zftp local f1 nope f2; print local:$?)");
  EXPECT_EQ(r.out,
            "1\nhost\nuser\n******\n?acct\n1\n1\nlocal:1\n"
            "3 20260102030405\nf1 3 20260102030405\nf2 5 20260102030405\nlocal:1\n");
  EXPECT_EQ(r.err,
            "jfsh:zftp:5: wrong no. of arguments for params\n"
            "jfsh:zftp:6: preference X not recognized\n"
            "jfsh:zftp:6: preference Q not recognized\n");
}

TEST(ZftpM11Review, SessionsWithoutConnections) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zftp\n"
                  "zftp session a; zftp session b; zftp session; print $ZFTP_SESSION\n"
                  "zftp rmsession; print $ZFTP_SESSION; zftp session\n"
                  "zftp rmsession a; zftp session\n"
                  "zftp rmsession default; zftp session; print $ZFTP_SESSION");
  EXPECT_EQ(r.out, "default\na\nb\nb\ndefault\ndefault\na\ndefault\ndefault\ndefault\n");
}

// ---------------------------------------------------------------------------
// Against the server
// ---------------------------------------------------------------------------

TEST(ZftpM11Review, ParametersOfAConnection) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret; print open:$?\n"
      "typeset -p ZFTP_HOST ZFTP_IP ZFTP_USER ZFTP_SYSTEM ZFTP_PWD ZFTP_TYPE ZFTP_MODE\n"
      "typeset -p ZFTP_CODE ZFTP_REPLY ZFTP_SESSION\n"
      "[[ $ZFTP_PORT == " + s::to_string(srv.port) + " && ${(t)ZFTP_PORT} == integer-readonly ]]"
      " && print port ok\n"
      "zftp close; print close:$?\n"
      "typeset -p ZFTP_CODE ZFTP_REPLY ZFTP_SESSION\n"
      "print ${ZFTP_HOST-unset} ${ZFTP_PORT-unset} ${ZFTP_IP-unset} ${ZFTP_USER-unset} "
      "${ZFTP_SYSTEM-unset} ${ZFTP_PWD-unset} ${ZFTP_TYPE-unset} ${ZFTP_MODE-unset}", srv.port));
  EXPECT_EQ(r.out,
            "open:0\n"
            "typeset -r ZFTP_HOST=127.0.0.1\n"
            "typeset -r ZFTP_IP=127.0.0.1\n"
            "typeset -r ZFTP_USER=anon\n"
            "typeset -r ZFTP_SYSTEM='UNIX Type: L8'\n"
            "typeset -r ZFTP_PWD=/\n"
            "typeset -r ZFTP_TYPE=I\n"
            "typeset -r ZFTP_MODE=S\n"
            "typeset -r ZFTP_CODE=257\n"
            "typeset -r ZFTP_REPLY='257 \"/\" is current directory'\n"
            "typeset -r ZFTP_SESSION=default\n"
            "port ok\n"
            "close:0\n"
            "typeset -r ZFTP_CODE=221\n"
            "typeset -r ZFTP_REPLY='221 Goodbye.'\n"
            "typeset -r ZFTP_SESSION=default\n"
            "unset unset unset unset unset unset unset unset\n");
  // $ZFTP_VERBOSE 450: a multi-line 2xx reply's lines, without the codes.
  EXPECT_EQ(r.err, "welcome\n  second line\n");
}

TEST(ZftpM11Review, VerboseRepliesAndCodes) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "ZFTP_VERBOSE=12345\n"
      "zftp site multi; print $? \"[$ZFTP_REPLY]\" $ZFTP_CODE\n"
      "ZFTP_VERBOSE=0\n"
      "zftp site multi\n"
      "ZFTP_VERBOSE=\n"
      "zftp site delay; print delay:$? $ZFTP_REPLY\n"
      "zftp quote NOOP; print $? $ZFTP_REPLY\n"
      "zftp quote FOO bar; print $? $ZFTP_REPLY\n"
      "zftp site junk; print junk:$? \"[$ZFTP_REPLY]\" $ZFTP_CODE ${ZFTP_HOST-unset}", srv.port));
  EXPECT_EQ(r.out,
            "0 [211 end] 211\n"
            "delay:0 200 ready now\n"
            "0 200 noop\n"
            "1 502 command not implemented\n"
            "junk:1 [] 502 unset\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "211-first line\n continued text\n211-third\n211 end\n"
            "first line\n continued text\nthird\n"
            "jfsh:zftp:8: delay expected, waiting: wait a bit\n");
}

TEST(ZftpM11Review, TransfersAsciiAndBinary) {
  TempDir td;
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "D=" + td.path.string() + "; zftp open 127.0.0.1:P anon secret\n"
      "zftp ls; print ls:$?\n"
      "zftp get hello.txt; print get:$?\n"
      "zftp ascii; zftp get crlf.txt > $D/o1\n"
      "zftp binary; zftp get crlf.txt > $D/o2\n"
      "zftp get nope.txt crlf.txt > $D/o3; print get:$?\n"
      "print -r -- payload | zftp put up.txt; print put:$?\n"
      "print -r -- more | zftp append up.txt; print append:$?\n"
      "zftp get up.txt\n"
      "zftp remote hello.txt up.txt nope; print remote:$?\n"
      "zftp remote hello.txt; print remote:$?\n"
      "zftp ascii; print -n 'a\\nb\\n' | zftp put asc.txt", srv.port));
  EXPECT_EQ(r.out,
            "crlf.txt\nhello.txt\nsub\nls:0\n"
            "line1\nline2\nget:0\n"
            "get:1\nput:0\nappend:0\npayload\nmore\n"
            "hello.txt 12 20260102080405\nup.txt 13 20260102080405\nremote:1\n"
            "12 20260102080405\nremote:0\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "550 nope.txt: No such file or directory\n"
            "550 nope: No such file or directory\n");
  // ASCII: CRLF to LF, a lone CR kept; image: as sent.
  EXPECT_EQ(od(slurp(td.path / "o1")), "a\\nb\\nc\\r");
  EXPECT_EQ(od(slurp(td.path / "o2")), "a\\r\\nb\\nc\\r");
  EXPECT_EQ(od(slurp(td.path / "o3")), "a\\r\\nb\\nc\\r");
  EXPECT_EQ(srv.file("/up.txt"), "payload\nmore\n");
  EXPECT_EQ(srv.file("/asc.txt"), "a\nb\n");
}

TEST(ZftpM11Review, DirectoriesAndFiles) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp cd sub; print cd:$? $ZFTP_PWD\n"
      "zftp cd nope; print cd:$? $ZFTP_PWD\n"
      "zftp cdup; print cdup:$? $ZFTP_PWD\n"
      "zftp cd sub; zftp cd ..; print $ZFTP_PWD\n"
      "zftp dir sub\n"
      "zftp mkdir newdir; print mkdir:$?\n"
      "zftp mkdir newdir; print mkdir:$?\n"
      "zftp rmdir newdir; print rmdir:$?\n"
      "zftp rename hello.txt moved.txt; print rename:$?\n"
      "zftp rename nope x; print rename:$?\n"
      "zftp delete moved.txt nope; print delete:$?\n"
      "zftp ls", srv.port));
  EXPECT_EQ(r.out,
            "cd:0 /sub\ncd:1 /sub\ncdup:0 /\n/\n"
            "-rw-r--r-- 1 ftp ftp        7 Jan  1 00:00 inner.txt\n"
            "mkdir:0\nmkdir:1\nrmdir:0\nrename:0\nrename:1\ndelete:1\ncrlf.txt\nsub\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "550 nope: No such file or directory\n"
            "550 newdir: File exists\n"
            "550 nope: No such file or directory\n"
            "550 nope: No such file or directory\n");
}

TEST(ZftpM11Review, PrefsPassiveFallbackAndSendPort) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "ZFTP_PREFS=S\n"
      "zftp ls; print ls:$?\n"
      "ZFTP_PREFS=PS\n"
      "zftp site nopasv\n"
      "ZFTP_VERBOSE=125\n"
      "zftp get hello.txt; print get:$?\n"
      "ZFTP_VERBOSE=450\n"
      "ZFTP_PREFS=P\n"
      "zftp ls; print ls:$?\n"
      "ZFTP_PREFS=D\n"
      "zftp ls; print ls:$?", srv.port));
  EXPECT_EQ(r.out, "crlf.txt\nhello.txt\nsub\nls:0\nline1\nline2\nget:0\nls:1\nls:1\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "200 Type set to I\n"
            "502 no passive\n"
            "200 PORT command successful\n"
            "150 Opening BINARY mode data connection for hello.txt (12 bytes).\n"
            "226 Transfer complete\n"
            "jfsh:zftp ls:11: only sendport mode available for data\n"
            "jfsh:zftp ls:13: Must set preference S or P to transfer data\n");
}

TEST(ZftpM11Review, BlockMode) {
  TempDir td;
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "D=" + td.path.string() + "; zftp open 127.0.0.1:P anon secret\n"
      "zftp mode b; print mode:$? $ZFTP_MODE; zftp mode\n"
      "zftp binary\n"
      "zftp get crlf.txt > $D/o4\n"
      "zftp binary\n"
      "print -r -- blockdata | zftp put b.txt; print put:$?\n"
      "zftp get b.txt\n"
      "zftp mode x; print $?\n"
      "zftp mode sb; print $?\n"
      // zsh's `mode S` keeps only the block bit: still block mode, and
      // the type is back to ASCII.
      "zftp mode s; print $ZFTP_MODE; zftp mode; zftp type", srv.port));
  EXPECT_EQ(r.out, "mode:0 B\nB\nput:0\nblockdata\n1\n1\nS\nB\nA\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "jfsh:zftp mode:9: transfer mode X not recognised\n"
            "jfsh:zftp mode:10: transfer mode Sb not recognised\n");
  EXPECT_EQ(srv.file("/b.txt"), "blockdata\n");
}

TEST(ZftpM11Review, RestartedTransfers) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp getat hello.txt 3; print getat:$?\n"
      "print -n XY | zftp putat hello.txt 2; print putat:$?\n"
      "zftp get hello.txt; print\n"
      "print -n ZZ | zftp appendat hello.txt 100; print appendat:$?\n"
      "zftp get hello.txt; print", srv.port));
  EXPECT_EQ(r.out, "e1\nline2\ngetat:0\nputat:0\nliXY\nappendat:0\nliXYZZ\n");
  EXPECT_EQ(r.err, "welcome\n  second line\n");
}

TEST(ZftpM11Review, ChpwdAndProgressHooks) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp_chpwd() { print -r -- \"chpwd: ${ZFTP_PWD-unset} $?\" }\n"
      "zftp_progress() {\n"
      "  print -r -- \"progress: $ZFTP_FILE $ZFTP_TRANSFER ${ZFTP_SIZE-nosize} $ZFTP_COUNT\"\n"
      "}\n"
      "zftp open 127.0.0.1:P anon secret; print open:$?\n"
      "zftp cd sub; zftp cdup\n"
      "zftp get hello.txt; print get:$?\n"
      "zftp get hello.txt; print get:$?\n"
      "zftp getat hello.txt 4\n"
      "print ${ZFTP_FILE-unset} ${ZFTP_COUNT-unset}\n"
      "false; zftp close; print close:$?", srv.port));
  EXPECT_EQ(r.out,
            "chpwd: / 0\nopen:0\nchpwd: /sub 0\nchpwd: / 0\n"
            "progress: hello.txt G 12 0\nline1\nline2\n"
            "progress: hello.txt G 12 12\nprogress: hello.txt GF 12 12\nget:0\n"
            "progress: hello.txt G 12 0\nline1\nline2\n"
            "progress: hello.txt G 12 12\nprogress: hello.txt GF 12 12\nget:0\n"
            "progress: hello.txt G 8 0\n1\nline2\n"
            "progress: hello.txt G 8 12\nprogress: hello.txt GF 8 12\n"
            "unset unset\nchpwd: unset 1\nclose:0\n");
}

TEST(ZftpM11Review, SessionsKeepTheirParameters) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp session two; print $ZFTP_SESSION ${ZFTP_HOST-unset}\n"
      "zftp ls; print ls:$?\n"
      "zftp open 127.0.0.1:P nopass; print open:$? $ZFTP_USER\n"
      "zftp cd sub\n"
      "zftp session default; print $ZFTP_SESSION $ZFTP_USER $ZFTP_PWD\n"
      "zftp session two; print $ZFTP_SESSION $ZFTP_USER $ZFTP_PWD\n"
      // Switched back from an unconnected session, it is a scalar now.
      "zftp session three; zftp session two; print ${(t)ZFTP_PORT}\n"
      "zftp session; zftp session two; print same:$?", srv.port));
  EXPECT_EQ(r.out,
            "two unset\nls:1\nopen:0 nopass\ndefault anon /\ntwo nopass /sub\n"
            "scalar-readonly\ndefault\ntwo\nthree\nsame:0\n");
  EXPECT_EQ(r.err, "welcome\n  second line\njfsh:zftp ls:4: not connected.\n");
}

TEST(ZftpM11Review, RmsessionOfAnotherMarksTheCurrentClosed) {
  FtpServer srv;
  Shell sh;
  // zsh's zfclose() marks the current session's status closed, whichever
  // session it closes, so the next command finds the current one gone.
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp session two\n"
      "zftp open 127.0.0.1:P nopass\n"
      "zftp session default\n"
      "zftp rmsession two; print rm:$?\n"
      "zftp session\n"
      "zftp ls; print ls:$? ${ZFTP_HOST-unset}", srv.port));
  EXPECT_EQ(r.out, "rm:0\ndefault\nls:1 unset\n");
  EXPECT_EQ(r.err, "welcome\n  second line\njfsh:zftp ls:8: not connected.\n");
}

TEST(ZftpM11Review, ServerClosesAndTimeouts) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp site close; print site:$? $ZFTP_CODE ${ZFTP_HOST-unset}\n"
      "zftp ls; print ls:$?\n"
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp site late421; print site:$?\n"
      "sleep 0.5\n"
      "zftp test; print test:$? $ZFTP_CODE\n"
      "zftp open 127.0.0.1:P anon secret\n"
      "zftp site late421; sleep 0.5; zftp ls; print ls:$?\n"
      "zftp open 127.0.0.1:P anon secret\n"
      "ZFTP_TMOUT=1\n"
      "zftp site sleep 2; print sleep:$? \"[$ZFTP_REPLY]\" ${ZFTP_HOST-unset}", srv.port));
  EXPECT_EQ(r.out, "site:1 421 unset\nls:1\nsite:0\ntest:2 421\nls:1\nsleep:1 [] unset\n");
  EXPECT_EQ(r.err,
            "welcome\n  second line\n"
            "421 closing down\n"
            "jfsh:zftp:3: remote server has closed connection\n"
            "jfsh:zftp ls:4: not connected.\n"
            "welcome\n  second line\n"
            "421 timeout, closing\n"
            "jfsh:zftp:8: remote server has closed connection\n"
            "welcome\n  second line\n"
            "421 timeout, closing\n"
            "jfsh:zftp:10: remote server has closed connection\n"
            "welcome\n  second line\n"
            "jfsh:zftp:13: timeout getting response\n");
}

TEST(ZftpM11Review, Login) {
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "zftp open 127.0.0.1:P; print open:$? ${ZFTP_USER-nouser} ${ZFTP_TYPE-notype} $ZFTP_MODE\n"
      "zftp login bad; print login:$?\n"
      "zftp login anon wrong; print login:$?\n"
      "zftp login nopass extra1 extra2; print login:$? $ZFTP_USER $ZFTP_SYSTEM\n"
      "zftp user acct pw myacct; print login:$? $ZFTP_ACCOUNT\n"
      "zftp close\n"
      "zftp open 127.0.0.1:P win secret; print $ZFTP_SYSTEM $ZFTP_TYPE\n"
      "zftp close\n"
      "zftp params 127.0.0.1:P anon secret; zftp open; print reopen:$? $ZFTP_USER", srv.port));
  EXPECT_EQ(r.out,
            "open:0 nouser notype S\nlogin:1\nlogin:1\nlogin:0 nopass UNIX Type: L8\n"
            "login:0 myacct\nWindows_NT A\nreopen:0 anon\n");
  EXPECT_EQ(r.err,
            "530 go away\n"
            "jfsh:zftp login:3: login failed\n"
            "530 login incorrect\n"
            "jfsh:zftp login:4: login failed\n"
            "jfsh:zftp login:5: warning: 2 command arguments not used\n\n"
            "welcome\n  second line\n"
            "welcome\n  second line\n");
}

TEST(ZftpM11Review, SubshellChangesReachTheShell) {
  TempDir td;
  FtpServer srv;
  Shell sh;
  auto r = sh.run(with_port(
      "D=" + td.path.string() + "; zftp open 127.0.0.1:P anon secret\n"
      "( zftp ascii; zftp get crlf.txt >/dev/null )\n"
      "print $ZFTP_TYPE; zftp type; print $ZFTP_TYPE\n"
      "zftp get crlf.txt > $D/o5\n"
      "( zftp close )\n"
      "print ${ZFTP_HOST-unset}\n"
      "zftp type; print $? ${ZFTP_HOST-unset}", srv.port));
  EXPECT_EQ(r.out, "I\nA\nA\n127.0.0.1\n1 unset\n");
  EXPECT_EQ(r.err, "welcome\n  second line\njfsh:zftp type:8: not connected.\n");
  EXPECT_EQ(od(slurp(td.path / "o5")), "a\\nb\\nc\\r");
}

}  // namespace jfsh::test
