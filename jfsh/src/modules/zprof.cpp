// The profiler and the zprof builtin in this file are derived from zsh 5.9's
// Src/Modules/zprof.c.  zsh's copyright and licence:
//
// Copyright (c) 1996-1997 Sven Wischnowsky
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Sven Wischnowsky or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Sven Wischnowsky and the Zsh Development Group have been advised
// of the possibility of such damage.
//
// Sven Wischnowsky and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Sven Wischnowsky and the
// Zsh Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/zprof.h>

#include <cstdio>
#include <sys/time.h>

#include <algorithm>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// zsh/zprof: a shell-function profiler, as zsh's zprof_wrapper and
// bin_zprof.  ExecContext::hooks.function brackets every call; times are
// wall-clock milliseconds.

namespace jfsh {

namespace {

// zsh's struct pfunc: one function's calls, total time (a recursive call
// counted once) and self time.
struct Parc;

struct Pfunc {
  str                 name;
  umap<Pfunc*, Parc*> callees;     // the arcs from it, by callee
  double              time  = 0;
  double              self  = 0;
  long                calls = 0;
  long                num   = 0;   // its line in the listing
  int                 depth = 0;   // its calls in progress
};

// zsh's struct parc: the calls from one function to another.
struct Parc {
  Pfunc* from;
  Pfunc* to;
  long   calls = 0;
  double time  = 0;
  double self  = 0;
};

// zsh's struct sfunc: a call in progress.  `beg` moves on past the time
// its callees take, so that what is left is the call's own.
struct Sfunc {
  Pfunc* p;
  Parc*  a;
  double beg;
  double prev;
};

struct Profile {
  // Oldest first; zsh's lists are newest first (its sorts keep ties in
  // that order), so the report walks them backwards.
  vec<uptr<Pfunc>>   calls;
  vec<uptr<Parc>>    arcs;
  umap<str, Pfunc*>  by_name;
  vec<Sfunc>         stack;
};

Profile& prof() {
  static Profile p;
  return p;
}

double now_ms() {
  struct timeval tv{};
  ::gettimeofday(&tv, nullptr);
  return static_cast<double>(tv.tv_sec) * 1000.0 + static_cast<double>(tv.tv_usec) / 1000.0;
}

void on_call(const str& name, bool entering) {
  auto& p = prof();
  if (entering) {
    Pfunc*& f = p.by_name[name];
    if (not f) {
      p.calls.push_back(s::make_unique<Pfunc>());
      f = p.calls.back().get();
      f->name = name;
    }
    Parc* a = nullptr;
    if (not p.stack.empty() and p.stack.back().p) {
      Parc*& arc = p.stack.back().p->callees[f];
      if (not arc) {
        p.arcs.push_back(s::make_unique<Parc>(Parc{p.stack.back().p, f}));
        arc = p.arcs.back().get();
      }
      a = arc;
    }
    ++f->calls;
    ++f->depth;
    double t = now_ms();
    p.stack.push_back({f, a, t, t});
    return;
  }
  if (p.stack.empty()) return;
  Sfunc sf = p.stack.back();
  p.stack.pop_back();
  double t = now_ms();
  if (not sf.p) {
    if (not p.stack.empty()) p.stack.back().beg += t - sf.prev;
    return;
  }
  sf.p->self += t - sf.beg;
  // A recursive call's time is already in the outer call's.
  if (--sf.p->depth == 0) sf.p->time += t - sf.prev;
  if (sf.a) {
    ++sf.a->calls;
    sf.a->self += t - sf.beg;
  }
  if (not p.stack.empty()) {
    p.stack.back().beg += t - sf.prev;
    if (sf.a) sf.a->time += t - sf.prev;
  }
}

constexpr const char* RULE =
    "-----------------------------------------------------------------------------------";

void print_func(const Pfunc& f, double total) {
  double calls = static_cast<double>(f.calls);
  s::printf("%2ld) %4ld       %8.2f %8.2f  %6.2f%%  %8.2f %8.2f  %6.2f%%  %s\n",
            f.num, f.calls, f.time, f.time / calls, (f.time / total) * 100.0,
            f.self, f.self / calls, (f.self / total) * 100.0, f.name.c_str());
}

void print_arc(const Parc& a, long calls, const Pfunc& other, double total) {
  double n = static_cast<double>(a.calls);
  s::printf("    %4ld/%-4ld  %8.2f %8.2f  %6.2f%%  %8.2f %8.2f             %s [%ld]\n",
            a.calls, calls, a.time, a.time / n, (a.time / total) * 100.0,
            a.self, a.self / n, other.name.c_str(), other.num);
}

void report() {
  auto& p = prof();
  vec<Pfunc*> fs;
  double total = 0.0;
  for (auto it = p.calls.rbegin(); it != p.calls.rend(); ++it) {
    fs.push_back(it->get());
    total += (*it)->self;
  }
  vec<Parc*> as;
  for (auto it = p.arcs.rbegin(); it != p.arcs.rend(); ++it) as.push_back(it->get());
  s::stable_sort(fs.begin(), fs.end(), [](Pfunc* a, Pfunc* b) { return a->self > b->self; });
  s::stable_sort(as.begin(), as.end(), [](Parc* a, Parc* b) { return a->time > b->time; });
  s::printf("num  calls                time                       self            name\n%s\n",
            RULE);
  long i = 1;
  for (Pfunc* f : fs) {
    f->num = i++;
    print_func(*f, total);
  }
  s::stable_sort(fs.begin(), fs.end(), [](Pfunc* a, Pfunc* b) { return a->time > b->time; });
  for (Pfunc* f : fs) {
    s::printf("\n%s\n\n", RULE);
    for (Parc* a : as)
      if (a->to == f) print_arc(*a, f->calls, *a->from, total);
    print_func(*f, total);
    for (auto it = as.rbegin(); it != as.rend(); ++it)
      if ((*it)->from == f) print_arc(**it, (*it)->to->calls, *(*it)->to, total);
  }
}

// zprof [-c]: the report, or with -c the counts cleared.
int bin_zprof(vec<str>& args, ExecContext&) {
  ZOps ops;
  if (zsh_options(args, "c", 0, 0, ops) < 0) return 1;
  if (ops.isset('c')) {
    auto& p = prof();
    p.calls.clear();
    p.arcs.clear();
    p.by_name.clear();
    // Calls in progress go on, uncounted.
    for (auto& sf : p.stack) sf.p = nullptr, sf.a = nullptr;
  } else {
    report();
  }
  return 0;
}

}  // namespace

void register_zprof_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/zprof", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    prof() = Profile{};
    ctx.hooks.function.emplace_back("zsh/zprof", on_call);
    out.builtins.push_back(BuiltinDef{"zprof", bin_zprof, BINF_NONE});
    out.on_unload = [ctxp] {
      ctxp->hooks.remove("zsh/zprof");
      prof() = Profile{};
    };
  });
}

}  // namespace jfsh
