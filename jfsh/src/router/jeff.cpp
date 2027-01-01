#include <jfsh/router/jeff.h>

#include <cstdio>

#include <json.h>

#include <jfsh/agent/libcurl.h>
#include <jfsh/core/aliases.h>

namespace jfsh {

static s::size_t curl_write_jeff(char* ptr, s::size_t, s::size_t nmemb,
                                  void* ud) {
  static_cast<str*>(ud)->append(ptr, nmemb);
  return nmemb;
}

str JeffRouter::build_body(strv line) const {
  jeff::json::Writer w;
  w.begin_object().field("line", line).end_object();
  return w.str();
}

Result<str> JeffRouter::http_post(strv url,
                                   strv body) const {
  auto loaded = Libcurl::load(ErrorKind::RouterError);
  if (not loaded) return s::unexpected(loaded.error());
  const Libcurl& lib = **loaded;
  CURL* curl = lib.easy_init();
  if (not curl)
    return s::unexpected(ShellError{ErrorKind::RouterError, "curl init"});

  str resp;
  struct curl_slist* hdrs = nullptr;
  hdrs = lib.slist_append(hdrs, "Content-Type: application/json");

  lib.easy_setopt(curl, CURLOPT_URL,           str(url).c_str());
  // POSTFIELDS is not copied by curl; body outlives curl_easy_perform below.
  lib.easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
  lib.easy_setopt(curl, CURLOPT_POSTFIELDS,    body.data());
  lib.easy_setopt(curl, CURLOPT_HTTPHEADER,    hdrs);
  lib.easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_jeff);
  lib.easy_setopt(curl, CURLOPT_WRITEDATA,     &resp);
  lib.easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                   static_cast<long>(mCfg.timeout_ms));

  CURLcode rc = lib.easy_perform(curl);
  lib.slist_free_all(hdrs);
  lib.easy_cleanup(curl);

  if (rc != CURLE_OK)
    return s::unexpected(ShellError{ErrorKind::RouterError,
        str("curl: ") + lib.easy_strerror(rc)});
  return resp;
}

Result<RouterDecision> JeffRouter::parse_response(
    strv json) const {
  // {"verdict":"run"|"agent","confidence":<float>,"model":"jeff"}
  auto parsed = jeff::json::parse(json);
  if (not parsed)
    return s::unexpected(ShellError{ErrorKind::RouterError,
        "jeff: invalid response: " + parsed.error});
  const jeff::json::Value* verdict = parsed.value.find("verdict");
  if (not verdict or not verdict->is_string())
    return s::unexpected(
        ShellError{ErrorKind::RouterError, "jeff: no verdict in response"});

  RouterDecision d;
  d.model_name = "jeff";
  d.verdict    = (*verdict->as_string() == "agent") ? RouterVerdict::Agent
                                                    : RouterVerdict::Run;
  d.confidence = static_cast<float>(parsed.value.get_double("confidence", 0.9));
  return d;
}

RouterDecision JeffRouter::classify(strv line) {
  str  url  = mCfg.base_url + "/classify";
  auto body = build_body(line);
  auto resp = http_post(url, body);
  if (not resp) {
    s::fprintf(stderr,
               "jfsh: jeff router: %s — falling back to heuristic\n",
               resp.error().message.c_str());
    HeuristicRouter fallback;
    return fallback.classify(line);
  }
  auto decision = parse_response(*resp);
  if (not decision) {
    s::fprintf(stderr,
               "jfsh: jeff router: %s — falling back to heuristic\n",
               decision.error().message.c_str());
    HeuristicRouter fallback;
    return fallback.classify(line);
  }
  return *decision;
}

}  // namespace jfsh
