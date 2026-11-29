// The echoti builtin and the $terminfo parameter in this file are derived
// from zsh 5.9's Src/Modules/terminfo.c.  zsh's copyright and licence:
//
// Copyright (c) 2000 Sven Wishnowsky, Clint Adams
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Sven Wishnowsky, Clint Adams or the Zsh Development
// Group be liable to any party for direct, indirect, special, incidental, or
// consequential damages arising out of the use of this software and its
// documentation, even if Sven Wishnowsky, Clint Adams and the Zsh
// Development Group have been advised of the possibility of such damage.
//
// Sven Wishnowsky, Clint Adams and the Zsh Development Group specifically
// disclaim any warranties, including, but not limited to, the implied
// warranties of merchantability and fitness for a particular purpose.  The
// software provided hereunder is on an "as is" basis, and Sven Wishnowsky,
// Clint Adams and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

#include <jfsh/modules/terminfo.h>

#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <iterator>
#include <unistd.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// <term.h> defines a macro for every capability (`lines`, `columns`,
// `tab`, …), so it comes last and this file avoids those names.
#ifdef JFSH_HAVE_CURSES
#define NCURSES_NOMACROS
#include <curses.h>
#include <term.h>
#endif

// zsh/terminfo (M11): `echoti` and `$terminfo`, as zsh's
// Src/Modules/terminfo.c.

namespace jfsh {

#ifdef JFSH_HAVE_CURSES

bool term_setup(const str& term) {
  static str loaded;
  static bool ok = false;
  if (term.empty()) return false;
  if (term == loaded) return ok;
  int status = 0;
  ok = ::setupterm(const_cast<char*>(term.c_str()), STDOUT_FILENO, &status) == OK;
  loaded = term;
  return ok;
}

int term_colors(const str& term) {
  if (not term_setup(term)) return -1;
  int n = ::tigetnum(const_cast<char*>("colors"));
  return n >= 0 ? n : -1;
}

namespace {

str term_of(ExecContext& ctx) { return param_or(ctx.params, "TERM"); }

// A capability's value as $terminfo shows it: a number, yes/no for a
// boolean, the raw string.
opt<str> capability(const str& name) {
  char* cap = const_cast<char*>(name.c_str());
  int num = ::tigetnum(cap);
  if (num != -1 and num != -2) return s::to_string(num);
  int flag = ::tigetflag(cap);
  if (flag >= 0) return str(flag ? "yes" : "no");
  char* v = ::tigetstr(cap);
  if (v and v != reinterpret_cast<char*>(-1)) return str(v);
  return s::nullopt;
}

// echoti cap [arg …], as zsh's bin_echoti: a number or yes/no is shown,
// a string sent through tparm with up to nine arguments (strings for the
// pfkey family past the first, numbers otherwise).
int builtin_echoti(vec<str>& args, ExecContext& ctx) {
  if (args.size() < 2) return mod_error("echoti", "not enough arguments");
  if (not term_setup(term_of(ctx))) return 1;
  strv nam = args[0];
  char* cap = const_cast<char*>(args[1].c_str());
  if (int num = ::tigetnum(cap); num != -1 and num != -2) {
    s::printf("%d\n", num);
    return 0;
  }
  if (int flag = ::tigetflag(cap); flag != -1) {
    s::puts(flag ? "yes" : "no");
    return 0;
  }
  char* t = ::tigetstr(cap);
  if (not t or t == reinterpret_cast<char*>(-1) or not *t)
    return mod_error(nam, "no such terminfo capability: " + args[1]);
  if (args.size() > 11) return mod_error(nam, "too many arguments");
  constexpr const char* STRCAP[] = {"pfkey", "pfloc", "pfx", "pln", "pfxl"};
  bool strarg = s::any_of(s::begin(STRCAP), s::end(STRCAP),
                          [&](const char* c) { return args[1] == c; });
  long pars[9] = {};
  s::size_t nargs = args.size() - 2;
  for (s::size_t k = 0; k < nargs; ++k)
    pars[k] = strarg and k > 0 ? reinterpret_cast<long>(args[k + 2].c_str())
                               : s::atoi(args[k + 2].c_str());
  if (not nargs)
    ::putp(t);
  else
    ::putp(::tparm(t, pars[0], pars[1], pars[2], pars[3], pars[4], pars[5], pars[6],
                   pars[7], pars[8]));
  s::fflush(stdout);
  return 0;
}

}  // namespace

void register_terminfo_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/terminfo", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    out.builtins.push_back(BuiltinDef{"echoti", builtin_echoti, BINF_NONE});
    Param& p = ctx.params.assign("terminfo", umap<str, str>{},
                                 PM_HASH | PM_SPECIAL | PM_READONLY | PM_HIDE | PM_HIDEVAL);
    p.handlers = s::make_unique<ParamHandlers>();
    p.handlers->get_hash = [ctxp] {
      umap<str, str> h;
      if (not term_setup(term_of(*ctxp))) return h;
      for (auto* names : {boolnames, numnames, strnames})
        for (s::size_t k = 0; names[k]; ++k)
          if (auto v = capability(names[k])) h[names[k]] = *v;
      return h;
    };
    p.handlers->get_elem = [ctxp](const str& key) -> opt<str> {
      if (not term_setup(term_of(*ctxp))) return s::nullopt;
      return capability(key);
    };
    out.params.emplace_back("terminfo");
    out.on_unload = [ctxp] { drop_module_param(ctxp->params, "terminfo"); };
  });
}

#else  // no curses

bool term_setup(const str&) { return false; }
int  term_colors(const str&) { return -1; }

namespace {

int builtin_echoti(vec<str>&, ExecContext&) {
  return mod_error("echoti", "terminfo is not available (built without curses)");
}

}  // namespace

void register_terminfo_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/terminfo", [](ModuleFeatures& out, ExecContext&) {
    out.builtins.push_back(BuiltinDef{"echoti", builtin_echoti, BINF_NONE});
  });
}

#endif

}  // namespace jfsh
