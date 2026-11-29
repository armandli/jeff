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

namespace {

int builtin_private(vec<str>& args, ExecContext& ctx) {
  // At the top level it is typeset (bin_private's locallevel 0).
  if (ctx.params.local_scope() == 0) {
    vec<str> typeset_args = args;
    typeset_args[0] = "typeset";
    return builtin_typeset(typeset_args, ctx);
  }
  // The names, before `local` sees (and may rewrite) the arguments.
  vec<str> local_args{"local"}, names;
  bool options = true, listing = false;
  int rc = 0;
  for (s::size_t i = 1; i < args.size(); ++i) {
    const str& a = args[i];
    if (options and a == "--") { options = false; local_args.push_back(a); continue; }
    if (options and not a.empty() and (a[0] == '-' or a[0] == '+')) {
      if (a.find_first_of("pm") != str::npos or a == "+") listing = true;
      local_args.push_back(a);
      continue;
    }
    options = false;
    auto eq = a.find('=');
    str name = a.substr(0, eq);
    if (not name.empty() and name.back() == '+') name.pop_back();
    // makeprivate: a parameter of this scope already, or a special one,
    // keeps its scope.
    if (not listing) {
      auto here = ctx.params.lookup_local(name);
      auto seen = ctx.params.lookup_raw(name);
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
  if (listing) {
    local_args[0] = "private";
    return builtin_local(local_args, ctx);
  }
  if (int r = builtin_local(local_args, ctx); r != 0) return r;
  for (const auto& n : names)
    if (auto p = ctx.params.lookup_local(n)) ctx.params.mark_private(p->get());
  return rc;
}

}  // namespace

void register_private_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/param/private", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"private", builtin_private, BINF_TYPESET, 0});
  });
}

}  // namespace jfsh
