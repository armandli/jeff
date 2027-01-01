// M20 phase 20rr: the router's and the agent's requests, with libcurl loaded
// when the first is made, to a server of the test's own on 127.0.0.1.

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include <jfsh/agent/agent.h>
#include <jfsh/agent/libcurl.h>
#include <jfsh/core/aliases.h>
#include <jfsh/router/router.h>

#include <pty_rig.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

// Answers each POST by its path, and keeps what was asked.
struct FakeService {
  int            listen_fd = -1;
  int            port      = 0;
  s::thread      th;
  s::mutex       lock;
  vec<str>       requests;
  s::map<str, str> answers;

  explicit FakeService(s::map<str, str> a) : answers(s::move(a)) {
    // (A proxy in the tests' environment isn't for this machine.)
    ::setenv("no_proxy", "127.0.0.1", 1);
    listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in at{};
    at.sin_family      = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(listen_fd, reinterpret_cast<struct sockaddr*>(&at), sizeof at);
    ::listen(listen_fd, 4);
    socklen_t len = sizeof at;
    ::getsockname(listen_fd, reinterpret_cast<struct sockaddr*>(&at), &len);
    port = ntohs(at.sin_port);
    th = s::thread([this] {
      for (int c; (c = ::accept(listen_fd, nullptr, nullptr)) >= 0;) serve(c);
    });
  }
  ~FakeService() {
    // A last connection ends the loop, where closing the socket needn't.
    {
      s::lock_guard hold{lock};
      answers.clear();
    }
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in at{};
    at.sin_family      = AF_INET;
    at.sin_port        = htons(static_cast<s::uint16_t>(port));
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::shutdown(listen_fd, SHUT_RDWR);
    (void)::connect(fd, reinterpret_cast<struct sockaddr*>(&at), sizeof at);
    ::close(listen_fd);
    ::close(fd);
    th.join();
  }

  str url() const { return "http://127.0.0.1:" + s::to_string(port); }

  void serve(int c) {
    str text;
    char b[4096];
    s::size_t whole = str::npos;
    while (text.size() < whole) {
      ssize_t n = ::read(c, b, sizeof b);
      if (n <= 0) break;
      text.append(b, static_cast<s::size_t>(n));
      auto head = text.find("\r\n\r\n");
      if (head == str::npos) continue;
      auto at = text.find("Content-Length: ");
      whole = head + 4 + (at < head ? s::strtoul(text.c_str() + at + 16, nullptr, 10) : 0);
    }
    str path = text.substr(0, text.find(" HTTP/"));
    s::lock_guard hold{lock};
    if (auto it = answers.find(path); it != answers.end()) {
      requests.push_back(text);
      test::write_text(c, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "
                              + s::to_string(it->second.size()) + "\r\n\r\n" + it->second);
    }
    ::close(c);
  }

  // Whether the last request has `part` in it.
  bool asked(strv part) {
    s::lock_guard hold{lock};
    return not requests.empty() and requests.back().find(part) != str::npos;
  }
};

const str OLLAMA = R"({"message":{"role":"assistant","content":"hello from the model"}})";

TEST(RequestsM20rr, EachProviderAnswers) {
  FakeService service{{
      {"POST /api/chat", OLLAMA},
      {"POST /v1/messages", R"({"content":[{"type":"text","text":"from two"}]})"},
      {"POST /chat/completions", "data: {\"choices\":[{\"delta\":{\"content\":\"from \"}}]}\n\n"
                                 "data: {\"choices\":[{\"delta\":{\"content\":\"three\"}}]}\n\n"
                                 "data: [DONE]\n\n"},
  }};
  auto ask = [&](ProviderKind kind) {
    ProviderConfig cfg;
    cfg.kind     = kind;
    cfg.base_url = service.url();
    cfg.api_key  = "not-a-key";
    cfg.model    = "some-model";
    str streamed;
    auto r = Agent::create(cfg)->handle("a question", [&](strv text) { streamed += text; });
    EXPECT_TRUE(r) << (r ? str{} : r.error().message);
    EXPECT_EQ(r ? *r : str{}, streamed);
    EXPECT_TRUE(service.asked("a question") and service.asked("some-model"));
    return streamed;
  };
  EXPECT_EQ(ask(ProviderKind::Ollama), "hello from the model");
  EXPECT_EQ(ask(ProviderKind::Anthropic), "from two");
  EXPECT_TRUE(service.asked("x-api-key: not-a-key\r\n"));
  EXPECT_EQ(ask(ProviderKind::OpenAI), "from three");
  EXPECT_TRUE(service.asked("Authorization: Bearer not-a-key\r\n"));
}

TEST(RequestsM20rr, RoutersAskTheirServices) {
  FakeService service{{
      {"POST /classify", R"({"verdict":"agent","confidence":0.8})"},
      {"POST /v1/systemone", R"({"answers":{"routing":{"choice":"agent","confidence":0.7}}})"},
  }};
  Router router;
  router.load_jeff({.base_url = service.url()});
  auto d = router.classify("what is this", true);   // (also when the line parses)
  EXPECT_TRUE(d.is_agent());
  EXPECT_EQ(d.model_name, "jeff");
  EXPECT_TRUE(service.asked(R"({"line":"what is this"})"));
  router.load_jev({.api_key = "not-a-key", .base_url = service.url()});
  d = router.classify("what is this");
  EXPECT_TRUE(d.is_agent());
  EXPECT_EQ(d.model_name, "jev");
  EXPECT_TRUE(service.asked("Authorization: Bearer not-a-key\r\n"));
}

TEST(RequestsM20rr, NoServiceIsAnErrorOfCurls) {
  // A port that nothing listens on: taken, and given back.
  str nowhere = FakeService{{}}.url();
  ProviderConfig cfg;
  cfg.base_url = nowhere;
  auto r = Agent::create(cfg)->handle("x", [](strv) {});
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().kind, ErrorKind::AgentError);
  EXPECT_TRUE(r.error().message.starts_with("curl: ")) << r.error().message;
  auto lib = Libcurl::load(ErrorKind::AgentError);
  ASSERT_TRUE(lib) << lib.error().message;
  EXPECT_EQ(*lib, *Libcurl::load(ErrorKind::RouterError));   // loaded once
}

// What makes the shell start late, and a request needs: not before it.
TEST(RequestsM20rr, TheShellStartsWithoutTheirLibraries) {
#if defined(__APPLE__)
  const str command = "/usr/bin/otool -L " JFSH_BINARY;
#else
  const str command = "ldd " JFSH_BINARY;
#endif
  s::FILE* f = ::popen(command.c_str(), "r");
  str libs;
  for (char b[512]; s::size_t n = s::fread(b, 1, sizeof b, f);) libs.append(b, n);
  ASSERT_EQ(::pclose(f), 0) << command;
  EXPECT_NE(libs.find("curses"), str::npos) << libs;
  for (strv lib : {"libcurl", "libssl", "libcrypto"}) EXPECT_EQ(libs.find(lib), str::npos) << libs;
#if defined(__apple_build_version__)
  // (Apple's compiler goes with the system's libc++, whatever $LDFLAGS says.)
  EXPECT_NE(libs.find("/usr/lib/libc++.1.dylib"), str::npos) << libs;
#endif
}

// The whole way, in the program: the router sends a line to the agent, whose
// answer is printed, and runs the next.
TEST(RequestsM20rr, AShellAsksAndGoesOn) {
  FakeService service{{
      {"POST /classify", R"({"verdict":"agent","confidence":0.9})"}, {"POST /api/chat", OLLAMA}}};
  test::Pty p;
  ASSERT_TRUE(p.expect("% "));
  p.line("JFSH_BASE_URL=" + service.url() + " " JFSH_BINARY " -f -i --router jeff --jeff-url "
         + service.url());
  p.line("PS1='in''ner> '; true");   // (goes to the agent, like every line here)
  ASSERT_TRUE(p.expect("hello from the model")) << p.out;
  {
    s::lock_guard hold{service.lock};
    service.answers["POST /classify"] = R"({"verdict":"run","confidence":0.9})";
  }
  p.line("print status=$? $((6 * 7))");
  EXPECT_TRUE(p.expect("status=0 42")) << p.out;
  // No service: told, and the line runs by the heuristic.
  {
    s::lock_guard hold{service.lock};
    service.answers.clear();
  }
  p.line("print still $((6 * 8))");
  EXPECT_TRUE(p.expect("jfsh: jeff router: curl: ")) << p.out;
  EXPECT_TRUE(p.expect("falling back to heuristic")) << p.out;
  EXPECT_TRUE(p.expect("still 48")) << p.out;
}

}  // namespace
}  // namespace jfsh
