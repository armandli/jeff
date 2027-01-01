#include <jfsh/agent/openai.h>

#include <cstring>

#include <sstream>

#include <json.h>

#include <jfsh/agent/libcurl.h>
#include <jfsh/core/aliases.h>

namespace jfsh {

static s::size_t curl_write(char* ptr, s::size_t, s::size_t nmemb,
                             void* userdata) {
  static_cast<str*>(userdata)->append(ptr, nmemb);
  return nmemb;
}

// The delta text carried by one SSE line of a chat completion stream:
//   data: {"choices":[{"delta":{"content":"..."}}]}
static opt<str> sse_delta(strv line) {
  auto data = jeff::json::sse_data(line);
  if (not data or *data == "[DONE]") return s::nullopt;
  auto parsed = jeff::json::parse(*data);
  if (not parsed) return s::nullopt;
  const jeff::json::Value* text =
      parsed.value.at({"choices", 0, "delta", "content"});
  if (not text or not text->is_string() or text->as_string()->empty())
    return s::nullopt;
  return *text->as_string();
}

struct StreamState {
  StreamCallback           cb;
  str                      content;
  str                      non_sse;  // body of a non-streamed (error) response
  jeff::json::LineSplitter lines;

  void on_line(strv line) {
    if (auto text = sse_delta(line)) {
      content += *text;
      if (cb) cb(*text);
    } else if (not jeff::json::sse_data(line) and not line.empty()
               and line[0] != ':' and line.substr(0, 6) != "event:") {
      non_sse.append(line);
    }
  }
};

static s::size_t curl_stream_write(char* ptr, s::size_t, s::size_t nmemb,
                                   void* userdata) {
  auto* state = static_cast<StreamState*>(userdata);
  state->lines.feed({ptr, nmemb},
                    [state](strv line) { state->on_line(line); });
  return nmemb;
}

OpenAIBackend::OpenAIBackend(ProviderConfig cfg) : mCfg(s::move(cfg)) {}

str OpenAIBackend::build_body(const ChatRequest& req) const {
  jeff::json::Writer w;
  w.begin_object()
      .field("model",      req.config.model)
      .field("stream",     req.stream)
      .field("max_tokens", req.config.params.max_tokens)
      .key("messages").begin_array();
  for (const auto& m : req.messages) {
    const char* role = "user";
    if (m.role == Role::System)    role = "system";
    if (m.role == Role::Assistant) role = "assistant";
    w.begin_object().field("role", role).field("content", m.content).end_object();
  }
  w.end_array().end_object();
  return w.str();
}

Result<str> OpenAIBackend::http_post(strv url,
                                      strv body,
                                      strv extra_headers) const {
  auto loaded = Libcurl::load(ErrorKind::AgentError);
  if (not loaded) return s::unexpected(loaded.error());
  const Libcurl& lib = **loaded;
  CURL* curl = lib.easy_init();
  if (not curl)
    return s::unexpected(ShellError{
        ErrorKind::AgentError, "curl_easy_init failed"});

  str response;
  struct curl_slist* headers = nullptr;
  headers = lib.slist_append(headers, "Content-Type: application/json");
  if (not mCfg.api_key.empty()) {
    str auth = "Authorization: Bearer " + mCfg.api_key;
    headers = lib.slist_append(headers, auth.c_str());
  }
  if (not extra_headers.empty()) {
    // extra_headers is newline-separated
    str eh_str{extra_headers};
    s::istringstream ss{eh_str};
    str h;
    while (s::getline(ss, h))
      if (not h.empty()) headers = lib.slist_append(headers, h.c_str());
  }

  lib.easy_setopt(curl, CURLOPT_URL,           str(url).c_str());
  // POSTFIELDS is not copied by curl; body outlives curl_easy_perform below.
  lib.easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
  lib.easy_setopt(curl, CURLOPT_POSTFIELDS,    body.data());
  lib.easy_setopt(curl, CURLOPT_HTTPHEADER,    headers);
  lib.easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write);
  lib.easy_setopt(curl, CURLOPT_WRITEDATA,     &response);
  lib.easy_setopt(curl, CURLOPT_TIMEOUT_MS,    static_cast<long>(mCfg.timeout_ms));

  CURLcode rc = lib.easy_perform(curl);
  lib.slist_free_all(headers);
  lib.easy_cleanup(curl);

  if (rc != CURLE_OK)
    return s::unexpected(ShellError{ErrorKind::AgentError,
        str("curl: ") + lib.easy_strerror(rc)});
  return response;
}

Result<ChatResponse> OpenAIBackend::parse_response(strv json) const {
  // {"choices":[{"message":{"content":"..."},"finish_reason":"stop"}],
  //  "usage":{"prompt_tokens":N,"completion_tokens":M}}
  auto parsed = jeff::json::parse(json);
  if (not parsed)
    return s::unexpected(ShellError{
        ErrorKind::AgentError, "invalid response: " + parsed.error});
  if (auto err = api_error_message(parsed.value))
    return s::unexpected(ShellError{ErrorKind::AgentError, *err});

  const jeff::json::Value* choice = parsed.value.at({"choices", 0});
  const jeff::json::Value* content =
      choice ? choice->at({"message", "content"}) : nullptr;
  if (not content)
    return s::unexpected(ShellError{
        ErrorKind::AgentError, "no content in response"});

  ChatResponse r;
  if (const str* text = content->as_string()) r.content = *text;
  r.finish_reason = choice->get_string("finish_reason");
  if (const jeff::json::Value* usage = parsed.value.find("usage")) {
    r.prompt_tokens   = static_cast<int>(usage->get_int("prompt_tokens"));
    r.response_tokens = static_cast<int>(usage->get_int("completion_tokens"));
  }
  return r;
}

Result<ChatResponse> OpenAIBackend::chat(const ChatRequest& req) {
  str url = (mCfg.base_url.empty()
      ? "https://api.openai.com/v1"
      : mCfg.base_url)
      + "/chat/completions";
  auto body = build_body(req);
  auto resp = http_post(url, body);
  if (not resp) return s::unexpected(resp.error());
  return parse_response(*resp);
}

Result<ChatResponse> OpenAIBackend::chat_stream(const ChatRequest& req,
                                                 StreamCallback cb) {
  auto loaded = Libcurl::load(ErrorKind::AgentError);
  if (not loaded) return s::unexpected(loaded.error());
  const Libcurl& lib = **loaded;
  CURL* curl = lib.easy_init();
  if (not curl)
    return s::unexpected(ShellError{
        ErrorKind::AgentError, "curl_easy_init failed"});

  str url = (mCfg.base_url.empty()
      ? "https://api.openai.com/v1"
      : mCfg.base_url)
      + "/chat/completions";
  ChatRequest sreq = req;
  sreq.stream = true;
  str body = build_body(sreq);

  StreamState state{cb, {}, {}, {}};
  struct curl_slist* headers = nullptr;
  headers = lib.slist_append(headers, "Content-Type: application/json");
  headers = lib.slist_append(headers, "Accept: text/event-stream");
  if (not mCfg.api_key.empty()) {
    str auth = "Authorization: Bearer " + mCfg.api_key;
    headers = lib.slist_append(headers, auth.c_str());
  }

  lib.easy_setopt(curl, CURLOPT_URL,           url.c_str());
  lib.easy_setopt(curl, CURLOPT_POSTFIELDS,    body.c_str());
  lib.easy_setopt(curl, CURLOPT_HTTPHEADER,    headers);
  lib.easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_stream_write);
  lib.easy_setopt(curl, CURLOPT_WRITEDATA,     &state);
  lib.easy_setopt(curl, CURLOPT_TIMEOUT_MS,    static_cast<long>(mCfg.timeout_ms));

  CURLcode rc = lib.easy_perform(curl);
  lib.slist_free_all(headers);
  lib.easy_cleanup(curl);

  if (rc != CURLE_OK)
    return s::unexpected(ShellError{ErrorKind::AgentError,
        str("curl: ") + lib.easy_strerror(rc)});

  state.lines.finish([&state](strv line) { state.on_line(line); });
  if (state.content.empty() and not state.non_sse.empty()) {
    if (auto parsed = jeff::json::parse(state.non_sse))
      if (auto err = api_error_message(parsed.value))
        return s::unexpected(ShellError{ErrorKind::AgentError, *err});
  }

  ChatResponse r;
  r.content = s::move(state.content);
  return r;
}

opt<str> OpenAIBackend::parse_sse_chunk(strv line) const {
  return sse_delta(line);
}

}  // namespace jfsh
