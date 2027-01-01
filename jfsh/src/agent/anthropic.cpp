#include <jfsh/agent/anthropic.h>

#include <json.h>

#include <jfsh/agent/libcurl.h>
#include <jfsh/core/aliases.h>

namespace jfsh {

static s::size_t curl_write_anthropic(char* ptr, s::size_t, s::size_t nmemb,
                                       void* ud) {
  static_cast<str*>(ud)->append(ptr, nmemb);
  return nmemb;
}

AnthropicBackend::AnthropicBackend(ProviderConfig cfg) : mCfg(s::move(cfg)) {}

str AnthropicBackend::build_body(const ChatRequest& req) const {
  strv system_text;
  for (const auto& m : req.messages)
    if (m.role == Role::System) system_text = m.content;

  jeff::json::Writer w;
  w.begin_object()
      .field("model",      req.config.model)
      .field("max_tokens", req.config.params.max_tokens);
  if (not system_text.empty()) w.field("system", system_text);
  if (req.stream)              w.field("stream", true);
  w.key("messages").begin_array();
  for (const auto& m : req.messages) {
    if (m.role == Role::System) continue;
    const char* role = m.role == Role::Assistant ? "assistant" : "user";
    w.begin_object().field("role", role).field("content", m.content).end_object();
  }
  w.end_array().end_object();
  return w.str();
}

Result<str> AnthropicBackend::http_post(strv url,
                                         strv body) const {
  auto loaded = Libcurl::load(ErrorKind::AgentError);
  if (not loaded) return s::unexpected(loaded.error());
  const Libcurl& lib = **loaded;
  CURL* curl = lib.easy_init();
  if (not curl)
    return s::unexpected(ShellError{ErrorKind::AgentError, "curl init failed"});

  str resp;
  struct curl_slist* hdrs = nullptr;
  hdrs = lib.slist_append(hdrs, "Content-Type: application/json");
  str ak = "x-api-key: " + mCfg.api_key;
  hdrs = lib.slist_append(hdrs, ak.c_str());
  str av = str("anthropic-version: ") + str(kApiVersion);
  hdrs = lib.slist_append(hdrs, av.c_str());

  lib.easy_setopt(curl, CURLOPT_URL,           str(url).c_str());
  // POSTFIELDS is not copied by curl; body outlives curl_easy_perform below.
  lib.easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
  lib.easy_setopt(curl, CURLOPT_POSTFIELDS,    body.data());
  lib.easy_setopt(curl, CURLOPT_HTTPHEADER,    hdrs);
  lib.easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_anthropic);
  lib.easy_setopt(curl, CURLOPT_WRITEDATA,     &resp);
  lib.easy_setopt(curl, CURLOPT_TIMEOUT_MS,    static_cast<long>(mCfg.timeout_ms));

  CURLcode rc = lib.easy_perform(curl);
  lib.slist_free_all(hdrs);
  lib.easy_cleanup(curl);

  if (rc != CURLE_OK)
    return s::unexpected(ShellError{ErrorKind::AgentError,
        str("curl: ") + lib.easy_strerror(rc)});
  return resp;
}

Result<ChatResponse> AnthropicBackend::parse_response(strv json) const {
  // {"content":[{"type":"text","text":"..."},...],"stop_reason":"end_turn",
  //  "usage":{"input_tokens":N,"output_tokens":M}}
  auto parsed = jeff::json::parse(json);
  if (not parsed)
    return s::unexpected(ShellError{
        ErrorKind::AgentError, "invalid response: " + parsed.error});
  if (auto err = api_error_message(parsed.value))
    return s::unexpected(ShellError{ErrorKind::AgentError, *err});

  const jeff::json::Value* blocks = parsed.value.find("content");
  if (not blocks or not blocks->is_array())
    return s::unexpected(ShellError{ErrorKind::AgentError, "no content in response"});

  ChatResponse r;
  for (const auto& block : *blocks->as_array())
    if (block.get_string("type") == "text") r.content += block.get_string("text");
  r.finish_reason = parsed.value.get_string("stop_reason");
  if (const jeff::json::Value* usage = parsed.value.find("usage")) {
    r.prompt_tokens   = static_cast<int>(usage->get_int("input_tokens"));
    r.response_tokens = static_cast<int>(usage->get_int("output_tokens"));
  }
  return r;
}

opt<str> AnthropicBackend::parse_sse_chunk(strv line) const {
  // data: {"type":"content_block_delta","delta":{"type":"text_delta","text":"..."}}
  auto data = jeff::json::sse_data(line);
  if (not data) return s::nullopt;
  auto parsed = jeff::json::parse(*data);
  if (not parsed or parsed.value.get_string("type") != "content_block_delta")
    return s::nullopt;
  const jeff::json::Value* delta = parsed.value.find("delta");
  if (not delta or delta->get_string("type") != "text_delta") return s::nullopt;
  return delta->get_string("text");
}

Result<ChatResponse> AnthropicBackend::chat(const ChatRequest& req) {
  str url = (mCfg.base_url.empty()
      ? "https://api.anthropic.com"
      : mCfg.base_url)
      + "/v1/messages";
  auto body = build_body(req);
  auto resp = http_post(url, body);
  if (not resp) return s::unexpected(resp.error());
  return parse_response(*resp);
}

Result<ChatResponse> AnthropicBackend::chat_stream(const ChatRequest& req,
                                                    StreamCallback cb) {
  // TODO(anthropic/stream): Implement SSE streaming for the Anthropic API.
  //   Anthropic SSE events:
  //     event: content_block_delta  → data: {"type":"content_block_delta","delta":{"text":"..."}}
  //     event: message_stop         → streaming complete
  //   Use a CURLOPT_WRITEFUNCTION callback (like curl_stream_write in openai.cpp)
  //   that feeds a jeff::json::LineSplitter and passes each line to
  //   parse_sse_chunk(), which already decodes content_block_delta events.
  //   Wire CURLOPT_HTTPHEADER with Accept: text/event-stream.
  ChatRequest sreq = req; sreq.stream = true;
  auto resp = chat(sreq);  // fallback to non-streaming until TODO above is done
  if (resp and cb) cb(resp->content);
  return resp;
}

}  // namespace jfsh
