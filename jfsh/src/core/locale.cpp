#include <jfsh/core/locale.h>

#include <clocale>
#include <cstdlib>
#include <iterator>

#include <jfsh/core/aliases.h>
#include <jfsh/core/param.h>

namespace jfsh {

namespace {

// zsh's lc_names: the categories that have a parameter of their own.
struct LocaleName {
  strv name;
  int  category;
};
constexpr LocaleName LC_NAMES[] = {
  {"LC_COLLATE", LC_COLLATE}, {"LC_CTYPE", LC_CTYPE}, {"LC_MESSAGES", LC_MESSAGES},
  {"LC_NUMERIC", LC_NUMERIC}, {"LC_TIME", LC_TIME},
};
// The categories setlocale(LC_ALL, "") takes from the environment
// (LC_NUMERIC into `numeric`, see locale.h).
constexpr LocaleName ENV_CATEGORIES[] = {
  {"LC_COLLATE", LC_COLLATE}, {"LC_CTYPE", LC_CTYPE}, {"LC_MESSAGES", LC_MESSAGES},
  {"LC_MONETARY", LC_MONETARY}, {"LC_NUMERIC", LC_NUMERIC}, {"LC_TIME", LC_TIME},
};

// zsh's LC_NUMERIC, kept out of the global locale: made from the process
// environment ("") at first, then from each name the setters give it.
struct NumericState {
  locale_t loc  = nullptr;
  bool     made = false;
};
NumericState& numeric() {
  static NumericState n;
  return n;
}

// setlocale(LC_NUMERIC, name): a name the system doesn't know changes
// nothing.
bool set_numeric(const str& name) {
  locale_t loc = ::newlocale(LC_NUMERIC_MASK, name.c_str(), nullptr);
  if (not loc) return false;
  NumericState& n = numeric();
  if (n.loc) ::freelocale(n.loc);
  n.loc  = loc;
  n.made = true;
  return true;
}

// zsh's getsparam: the value, or null for an unset parameter.
opt<str> value_of(ParamTable& params, strv name) {
  auto p = params.lookup(name);
  if (not p or not p->get().is_set()) return s::nullopt;
  return p->get().scalar();
}

// The value, empty for an unset parameter.
str text_of(ParamTable& params, strv name) {
  return value_of(params, name).value_or(str{});
}

constexpr strv VARIABLES[] = {
  "LANG", "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MESSAGES", "LC_MONETARY", "LC_NUMERIC",
  "LC_TIME",
};
static_assert(s::size(VARIABLES) == LOCALE_VARIABLES);

// The variable `name` of the environment the setter sees, empty for
// none.
str env_value(const ParamTable& params, strv name) {
  for (s::size_t k = 0; k < LOCALE_VARIABLES; ++k)
    if (VARIABLES[k] == name) return params.locale_environment()[k].value_or(str{});
  return {};
}

void set_category(int category, const str& value) {
  if (category == LC_NUMERIC) (void)set_numeric(value);
  else                        (void)s::setlocale(category, value.c_str());
}

// setlocale(LC_ALL, x).  An empty `x` takes each category from the
// environment, which here is what the exported parameters were (see
// locale_environment): zsh keeps its environment in step with them,
// jfsh's process environment stays as it started.
void set_all(ParamTable& params, const str& x) {
  if (not x.empty()) {
    // A name the system doesn't know changes nothing, as setlocale().
    if (not s::setlocale(LC_ALL, x.c_str())) return;
    (void)s::setlocale(LC_NUMERIC, "C");
    (void)set_numeric(x);
    return;
  }
  str all = env_value(params, "LC_ALL"), lang = env_value(params, "LANG");
  for (const auto& [name, category] : ENV_CATEGORIES) {
    str want = not all.empty() ? all : env_value(params, name);
    if (want.empty()) want = lang;
    if (want.empty()) want = "C";
    set_category(category, want);
  }
}

// zsh's setlang: `x` for every category, then each LC_* that is set and
// not empty over it; nothing while LC_ALL is set and not empty.
void setlang(ParamTable& params, const opt<str>& x) {
  if (not text_of(params, "LC_ALL").empty()) return;
  set_all(params, x.value_or(str{}));
  for (const auto& [name, category] : LC_NAMES)
    if (str v = text_of(params, name); not v.empty()) set_category(category, v);
}

// zsh's lc_allsetfn: an empty or unset LC_ALL leaves the locale to LANG
// and LC_*.
void lc_all_assigned(ParamTable& params) {
  str x = text_of(params, "LC_ALL");
  if (not x.empty()) {
    set_all(params, x);
    return;
  }
  if (str lang = text_of(params, "LANG"); not lang.empty()) setlang(params, lang);
}

// zsh's lcsetfn: an empty or unset LC_<category> stands for LANG.
void lc_assigned(ParamTable& params, strv name) {
  if (not text_of(params, "LC_ALL").empty()) return;
  str x = text_of(params, name);
  if (x.empty()) x = text_of(params, "LANG");
  if (x.empty()) return;
  for (const auto& [n, category] : LC_NAMES)
    if (n == name) set_category(category, x);
}

}  // namespace

s::span<const strv> locale_variables() noexcept { return VARIABLES; }

bool locale_param(strv name) noexcept {
  if (name.size() < 4 or name[0] != 'L') return false;
  if (name == "LANG" or name == "LC_ALL") return true;
  for (const auto& n : LC_NAMES)
    if (n.name == name) return true;
  return false;
}

void locale_assigned(ParamTable& params, strv name) {
  if (name == "LANG")        setlang(params, value_of(params, "LANG"));
  else if (name == "LC_ALL") lc_all_assigned(params);
  else                       lc_assigned(params, name);
}

void locale_scope_ended(ParamTable& params) {
  if (str all = text_of(params, "LC_ALL"); not all.empty()) {
    set_all(params, all);
    return;
  }
  if (str lang = text_of(params, "LANG"); not lang.empty()) setlang(params, lang);
  for (const auto& [name, category] : LC_NAMES)
    if (str v = text_of(params, name); not v.empty()) set_category(category, v);
}

void reset_numeric_locale() {
  NumericState& n = numeric();
  if (n.loc) ::freelocale(n.loc);
  n = {};
}

locale_t numeric_locale() {
  NumericState& n = numeric();
  if (not n.made) {
    n.made = true;
    n.loc  = ::newlocale(LC_NUMERIC_MASK, "", nullptr);
    // With a name in the environment the system doesn't know: a valid
    // LC_NUMERIC, else LANG unless LC_ALL is set, else C.  An
    // approximation: zsh passes each variable through its setter in
    // environment order, so the order can change its result.
    auto env = [](const char* var) {
      const char* v = s::getenv(var);
      return v ? str(v) : str{};
    };
    str numeric = env("LC_NUMERIC"), lang = env("LANG");
    if (not n.loc and not numeric.empty())
      n.loc = ::newlocale(LC_NUMERIC_MASK, numeric.c_str(), nullptr);
    if (not n.loc and env("LC_ALL").empty() and not lang.empty())
      n.loc = ::newlocale(LC_NUMERIC_MASK, lang.c_str(), nullptr);
  }
  return n.loc;
}

}  // namespace jfsh
