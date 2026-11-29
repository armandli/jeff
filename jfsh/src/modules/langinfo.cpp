// The $langinfo parameter in this file is derived from zsh 5.9's
// Src/Modules/langinfo.c.  zsh's copyright and licence:
//
// Copyright (c) 2002 Peter Stephenson, Clint Adams
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Peter Stephenson, Clint Adams or the Zsh Development
// Group be liable to any party for direct, indirect, special, incidental, or
// consequential damages arising out of the use of this software and its
// documentation, even if Peter Stephenson, Clint Adams and the Zsh
// Development Group have been advised of the possibility of such damage.
//
// Peter Stephenson, Clint Adams and the Zsh Development Group specifically
// disclaim any warranties, including, but not limited to, the implied
// warranties of merchantability and fitness for a particular purpose.  The
// software provided hereunder is on an "as is" basis, and Peter Stephenson,
// Clint Adams and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

#include <jfsh/modules/langinfo.h>

#include <clocale>
#include <langinfo.h>
#include <locale.h>
#if __has_include(<xlocale.h>)
#include <xlocale.h>
#endif

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>

// zsh/langinfo: `$langinfo`, nl_langinfo(3) by item name, as zsh's
// getlanginfo and scanlanginfo.  Each read asks the C library, after
// bringing its locale up to $LANG / $LC_*, so the value follows them.

namespace jfsh {

namespace {

struct Item { const char* name; nl_item code; };

// zsh's nl_names and nl_vals, in their order.
constexpr Item ITEMS[] = {
#define X(n) {#n, n},
  X(CODESET) X(D_T_FMT) X(D_FMT) X(T_FMT) X(RADIXCHAR) X(THOUSEP) X(YESEXPR) X(NOEXPR)
  X(CRNCYSTR)
  X(ABDAY_1) X(ABDAY_2) X(ABDAY_3) X(ABDAY_4) X(ABDAY_5) X(ABDAY_6) X(ABDAY_7)
  X(DAY_1) X(DAY_2) X(DAY_3) X(DAY_4) X(DAY_5) X(DAY_6) X(DAY_7)
  X(ABMON_1) X(ABMON_2) X(ABMON_3) X(ABMON_4) X(ABMON_5) X(ABMON_6)
  X(ABMON_7) X(ABMON_8) X(ABMON_9) X(ABMON_10) X(ABMON_11) X(ABMON_12)
  X(MON_1) X(MON_2) X(MON_3) X(MON_4) X(MON_5) X(MON_6)
  X(MON_7) X(MON_8) X(MON_9) X(MON_10) X(MON_11) X(MON_12)
  X(T_FMT_AMPM) X(AM_STR) X(PM_STR) X(ERA) X(ERA_D_FMT) X(ERA_D_T_FMT) X(ERA_T_FMT)
  X(ALT_DIGITS)
#undef X
};

str param_text(const ParamTable& params, const char* name) {
  auto p = params.lookup(name);
  return p and p->get().is_set() ? p->get().scalar() : str{};
}

// The locale zsh's LANG, LC_ALL and LC_* setters leave each category in:
// a non-empty $LC_ALL, else a non-empty $LC_<category>, else a non-empty
// $LANG; with none, the category stays as it is.  (LC_NUMERIC is left in
// the C locale jfsh formats numbers in.)
void sync_locale(const ParamTable& params) {
  constexpr s::pair<const char*, int> CATEGORIES[] = {
    {"LC_COLLATE", LC_COLLATE}, {"LC_CTYPE", LC_CTYPE},
    {"LC_MESSAGES", LC_MESSAGES}, {"LC_TIME", LC_TIME},
  };
  str all = param_text(params, "LC_ALL"), lang = param_text(params, "LANG");
  for (const auto& [name, category] : CATEGORIES) {
    str want = not all.empty() ? all : param_text(params, name);
    if (want.empty()) want = lang;
    if (want.empty()) continue;
    const char* now = std::setlocale(category, nullptr);
    if (not now or want != now) (void)std::setlocale(category, want.c_str());
  }
}

// One item.  RADIXCHAR and THOUSEP come from the LC_NUMERIC locale the
// parameters give (zsh's own LC_NUMERIC), through a locale object, since
// jfsh keeps the global one at C for its number formatting.
const char* item_text(const ParamTable& params, nl_item code) {
  if (code != RADIXCHAR and code != THOUSEP) return ::nl_langinfo(code);
  str want = param_text(params, "LC_ALL");
  if (want.empty()) want = param_text(params, "LC_NUMERIC");
  if (want.empty()) want = param_text(params, "LANG");
  static str cached_name;
  static locale_t cached = nullptr;
  if (not cached or want != cached_name) {
    locale_t loc = ::newlocale(LC_NUMERIC_MASK, want.c_str(), nullptr);
    if (not loc) return ::nl_langinfo(code);
    if (cached) ::freelocale(cached);
    cached = loc;
    cached_name = want;
  }
  return ::nl_langinfo_l(code, cached);
}

}  // namespace

void register_langinfo_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/langinfo", [](ModuleFeatures& out, ExecContext& ctx) {
    // zsh's SPECIALPMDEF: not read-only itself, but its elements are, and
    // assigning or unsetting the whole does nothing.
    Param& p = ctx.params.assign("langinfo", umap<str, str>{},
                                 PM_HASH | PM_SPECIAL | PM_HIDE | PM_HIDEVAL);
    p.handlers = s::make_unique<ParamHandlers>();
    ParamTable* params = &ctx.params;
    p.handlers->get_hash = [params] {
      sync_locale(*params);
      umap<str, str> h;
      for (const auto& e : ITEMS)
        if (const char* v = item_text(*params, e.code)) h[e.name] = v;
      return h;
    };
    p.handlers->get_elem = [params](const str& key) -> opt<str> {
      sync_locale(*params);
      for (const auto& e : ITEMS)
        if (key == e.name)
          if (const char* v = item_text(*params, e.code)) return str(v);
      return s::nullopt;
    };
    p.handlers->set_hash      = [](umap<str, str>) {};
    p.handlers->unset_fn      = [] {};
    p.handlers->readonly_elem = [](const str&) { return true; };
    out.params.emplace_back("langinfo");
  });
}

}  // namespace jfsh
