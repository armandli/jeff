// The private builtin in this file is derived from zsh 5.9's bin_private and
// makeprivate in Src/Modules/param_private.c.  zsh's copyright and licence:
//
// Copyright (c) 2015 Barton E. Schaefer
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Barton E. Schaefer or the Zsh Development Group be
// liable to any party for direct, indirect, special, incidental, or
// consequential damages arising out of the use of this software and its
// documentation, even if Barton E. Schaefer and the Zsh Development Group
// have been advised of the possibility of such damage.
//
// Barton E. Schaefer and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Barton E. Schaefer and the
// Zsh Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/private.h>

#include <jfsh/builtins/builtins.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>

// zsh/param/private (M11): `private`, a `local` that the functions it calls
// can't see, as zsh's Src/Modules/param_private.c.  The parameter table
// does the hiding (PM_PRIVATE, see ParamTable::lookup_raw); this builtin
// declares the parameters through `local` and marks them.

namespace jfsh {

s::size_t option_words(const vec<str>& args) noexcept {
  s::size_t n = 0;
  for (s::size_t i = 1; i < args.size(); ++i, ++n) {
    const str& a = args[i];
    if (a.size() < 2 or (a[0] != '-' and a[0] != '+') or a == "--"
        or s::isdigit(static_cast<unsigned char>(a[1])))
      break;
  }
  return n;
}

namespace {

// An option letter that takes a number (zsh's `:%`), the rest of its word
// when that starts with a digit.  (-p takes none in private's options.)
bool takes_number(char c) noexcept { return strv("EFLRZi").find(c) != strv::npos; }

// Option word `a` without its P (what private stands for), a number given
// to a letter kept as it is (`-L3P` is a bad width, `3P`).
str without_p(const str& a) {
  str o(1, a[0]);
  for (s::size_t k = 1; k < a.size(); ++k) {
    if (s::isdigit(static_cast<unsigned char>(a[k])) and takes_number(a[k - 1])) {
      o.append(a, k);
      break;
    }
    if (a[k] != 'P') o += a[k];
  }
  return o;
}

// private's options checked as zsh's execbuiltin and bin_private check
// them, named as typed (`local` for `local -P`): a letter it doesn't
// take, a digit that follows none taking a number (`-P3`: `bad option:
// -3`), a number that isn't one (`-L3P`), and -T.
bool check_options(const vec<str>& args, s::size_t end) {
  for (s::size_t i = 1; i <= end; ++i) {
    const str& a = args[i];
    for (s::size_t k = 1; k < a.size(); ++k) {
      char c = a[k];
      if (s::isdigit(static_cast<unsigned char>(c))) {
        if (not takes_number(a[k - 1])) {
          zwarnnamf(args[0], "bad option: %c%c", a[0], c);
          return false;
        }
        strv digits = strv(a).substr(k);
        if (digits.find_first_not_of("0123456789") != strv::npos) {
          char l = a[k - 1];
          strv what = l == 'i' ? "bad base value: " : l == 'E' or l == 'F'
                    ? "bad precision value: " : "bad width value: ";
          zwarnnamf(args[0], "%s%s", str(what).c_str(), str(digits).c_str());
          return false;
        }
        break;
      }
      if (PRIVATE_OPTIONS.find(c) == strv::npos) {
        zwarnnamf(args[0], "bad option: %c%c", a[0], c);
        return false;
      }
    }
  }
  for (s::size_t i = 1; i <= end; ++i)
    if (args[i].find('T') != str::npos) {
      zwarn("bad option: -T");
      return false;
    }
  return true;
}

}  // namespace

int builtin_private(vec<str>& args, ExecContext& ctx) {
  s::size_t end = option_words(args);
  if (not check_options(args, end)) return 1;
  // At the top level it is typeset (bin_private's locallevel 0), warned of
  // under WARN_CREATE_GLOBAL.
  if (ctx.params.local_scope() == 0) {
    if (ctx.opts.get(OPT_WARNCREATEGLOBAL))
      zwarnnamf(args[0], "invalid local scope, using globals");
    vec<str> typeset_args{"private"};
    for (s::size_t i = 1; i < args.size(); ++i) {
      str o = i <= end ? without_p(args[i]) : args[i];
      if (o.size() > 1 or i > end) typeset_args.push_back(s::move(o));
    }
    return builtin_local(typeset_args, ctx);
  }
  // The names, before `local` sees (and may rewrite) the arguments.
  vec<str> local_args{"private"}, names;
  bool options = true, listing = false, hide = false;
  int rc = 0;
  for (s::size_t i = 1; i < args.size(); ++i) {
    const str& a = args[i];
    if (options and a == "--") { options = false; local_args.push_back(a); continue; }
    if (options and not a.empty() and (a[0] == '-' or a[0] == '+')) {
      if (a.find_first_of("pm") != str::npos or a == "+") listing = true;
      if (a.find('h') != str::npos) hide = a[0] == '-';
      // ±P (`local -P`) is what private stands for.  (A bare `+` or `-`
      // stays: it is no -P.)
      str o = without_p(a);
      if (o.size() > 1 or a.size() == 1) local_args.push_back(s::move(o));
      continue;
    }
    options = false;
    auto eq = a.find('=');
    str name = a.substr(0, eq);
    if (not name.empty() and name.back() == '+') name.pop_back();
    // makeprivate: a parameter of this scope already, or a special one
    // (that -h doesn't hide), keeps its scope.
    if (not listing) {
      auto here = ctx.params.lookup_local(name);
      auto seen = hide ? s::nullopt : ctx.params.lookup_raw(name);
      if (here or (seen and (seen->get().flags & PM_SPECIAL))) {
        zwarnnamf("private", "can't change scope of existing param: %s",
                  name.c_str());
        rc = 1;
        continue;
      }
    }
    local_args.push_back(a);
    names.push_back(s::move(name));
  }
  // Every name refused: nothing to declare (nor to list).
  if (names.empty() and rc) return rc;
  if (listing) return builtin_local(local_args, ctx);
  if (int r = builtin_local(local_args, ctx); r != 0) return r;
  for (const auto& n : names)
    if (auto p = ctx.params.lookup_local(n)) ctx.params.mark_private(p->get());
  return rc;
}

void register_private_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/param/private", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"private", builtin_private, BINF_TYPESET, 0});
  });
}

}  // namespace jfsh
