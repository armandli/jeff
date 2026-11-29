// The echotc builtin and the $termcap parameter in this file are derived
// from zsh 5.9's Src/Modules/termcap.c.  zsh's copyright and licence:
//
// Copyright (c) 1992-1997 Paul Falstad
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Paul Falstad or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Paul Falstad and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Paul Falstad and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Paul Falstad and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/termcap.h>

#include <cstdio>
#include <cstdlib>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>
#include <jfsh/modules/terminfo.h>

// <term.h> defines a macro per capability; it comes last (see terminfo.cpp).
#ifdef JFSH_HAVE_CURSES
#define NCURSES_NOMACROS
#include <curses.h>
#include <term.h>
#endif

// zsh/termcap (M11): `echotc` and `$termcap`, as zsh's
// Src/Modules/termcap.c, over curses' termcap emulation.

namespace jfsh {

namespace {

#ifdef JFSH_HAVE_CURSES

str term_of(ExecContext& ctx) { return param_or(ctx.params, "TERM"); }

// zsh's ztgetflag: 1 for a boolean that is on, 0 for one of the boolean
// codes that is off, -1 for anything else.
int ztgetflag(char* cap) {
  int flag = ::tgetflag(cap);
  if (flag > 0) return 1;
  if (flag == 0)
    for (s::size_t k = 0; boolcodes[k]; ++k)
      if (cap[0] == boolcodes[k][0] and cap[1] == boolcodes[k][1]) return 0;
  return -1;
}

// gettermcap: a number, yes/no for a boolean, the string (empty too).
opt<str> capability(const str& name) {
  char* cap = const_cast<char*>(name.c_str());
  if (int num = ::tgetnum(cap); num != -1) return s::to_string(num);
  if (int flag = ztgetflag(cap); flag != -1) return str(flag ? "yes" : "no");
  char  buf[2048];
  char* area = buf;
  char* v = ::tgetstr(cap, &area);
  if (v and v != reinterpret_cast<char*>(-1)) return str(v);
  return s::nullopt;
}

int put_byte(int c) { return s::putchar(c); }

// echotc cap [arg …], as zsh's bin_echotc: a capability needs as many
// arguments as its string has %d, %2, %3, %. and %+ codes; the first is
// the row, the second the column (cm's "row column").
int builtin_echotc(vec<str>& args, ExecContext& ctx) {
  if (args.size() < 2) return mod_error("echotc", "not enough arguments");
  if (not term_setup(term_of(ctx))) return 1;
  strv nam = args[0];
  char* cap = const_cast<char*>(args[1].c_str());
  if (int num = ::tgetnum(cap); num != -1) {
    s::printf("%d\n", num);
    return 0;
  }
  if (int flag = ztgetflag(cap); flag != -1) {
    s::puts(flag ? "yes" : "no");
    return 0;
  }
  char  buf[2048];
  char* area = buf;
  char* t = ::tgetstr(cap, &area);
  if (t == reinterpret_cast<char*>(-1) or not t or not *t)
    return mod_error(nam, "no such capability: " + args[1]);
  s::size_t argct = 0;
  for (char* u = t; *u; ++u)
    if (*u == '%') {
      ++u;
      if (*u == 'd' or *u == '2' or *u == '3' or *u == '.' or *u == '+') ++argct;
      if (not *u) break;
    }
  s::size_t given = args.size() - 2;
  if (given != argct)
    return mod_error(nam, given < argct ? "not enough arguments" : "too many arguments");
  if (not argct) {
    ::tputs(t, 1, put_byte);
  } else {
    int num = args.size() > 3 ? s::atoi(args[3].c_str()) : s::atoi(args[2].c_str());
    ::tputs(::tgoto(t, num, s::atoi(args[2].c_str())), 1, put_byte);
  }
  s::fflush(stdout);
  return 0;
}

#else

int builtin_echotc(vec<str>&, ExecContext&) {
  return mod_error("echotc", "termcap is not available (built without curses)");
}

#endif

}  // namespace

void register_termcap_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/termcap", [](ModuleFeatures& out, ExecContext& ctx) {
    out.builtins.push_back(BuiltinDef{"echotc", builtin_echotc, BINF_NONE});
#ifdef JFSH_HAVE_CURSES
    ExecContext* ctxp = &ctx;
    Param& p = ctx.params.assign("termcap", umap<str, str>{},
                                 PM_HASH | PM_SPECIAL | PM_READONLY | PM_HIDE | PM_HIDEVAL);
    p.handlers = s::make_unique<ParamHandlers>();
    p.handlers->get_hash = [ctxp] {
      umap<str, str> h;
      if (not term_setup(term_of(*ctxp))) return h;
      for (auto* codes : {boolcodes, numcodes, strcodes})
        for (s::size_t k = 0; codes[k]; ++k)
          if (auto v = capability(codes[k])) h[codes[k]] = *v;
      return h;
    };
    p.handlers->get_elem = [ctxp](const str& key) -> opt<str> {
      if (not term_setup(term_of(*ctxp))) return s::nullopt;
      return capability(key);
    };
    out.params.emplace_back("termcap");
    out.on_unload = [ctxp] { drop_module_param(ctxp->params, "termcap"); };
#else
    (void)ctx;
#endif
  });
}

}  // namespace jfsh
