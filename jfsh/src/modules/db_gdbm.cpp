// The ztie, zuntie and zgdbmpath builtins in this file are derived from zsh
// 5.9's Src/Modules/db_gdbm.c.  zsh's copyright and licence:
//
// Copyright (c) 2008 Clint Adams
// Modifications copyright (c) 2017 Sebastian Gniazdowski
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Clint Adams or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Clint Adams and the Zsh Development Group have been advised of the
// possibility of such damage.
//
// Clint Adams and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Clint Adams and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/modules/db_gdbm.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

#include <map>
#include <memory>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

#if defined(JFSH_HAVE_GDBM)
#include <gdbm.h>
#elif defined(JFSH_HAVE_NDBM)
#include <ndbm.h>
#endif

// zsh/db/gdbm: ztie / zuntie / zgdbmpath, as zsh's bin_ztie, bin_zuntie
// and bin_zgdbmpath.  A tied parameter's every read and write goes to
// the database.  GDBM when it was found at build time; otherwise the
// system's ndbm (macOS libc), whose files aren't GDBM's but which gives
// scripts the same interface.

namespace jfsh {

namespace {

int err(strv cmd, strv msg) { return mod_error(cmd, msg); }

#if defined(JFSH_HAVE_GDBM) || defined(JFSH_HAVE_NDBM)

// One open database, behind the operations the parameter needs.
struct Db {
  str path;
  bool readonly = false;
#ifdef JFSH_HAVE_GDBM
  GDBM_FILE h = nullptr;

  bool open(const str& file, bool ro) {
    h = ::gdbm_open(const_cast<char*>(file.c_str()), 0, ro ? GDBM_READER : GDBM_WRCREAT, 0666, nullptr);
    return h != nullptr;
  }
  void close() { if (h) ::gdbm_close(h); h = nullptr; }
  static datum key_of(const str& k) {
    return datum{const_cast<char*>(k.data()), static_cast<int>(k.size())};
  }
  opt<str> fetch(const str& k) {
    datum d = ::gdbm_fetch(h, key_of(k));
    if (not d.dptr) return s::nullopt;
    str v(d.dptr, static_cast<s::size_t>(d.dsize));
    ::free(d.dptr);
    return v;
  }
  void store(const str& k, const str& v) {
    ::gdbm_store(h, key_of(k), datum{const_cast<char*>(v.data()), static_cast<int>(v.size())}, GDBM_REPLACE);
  }
  void remove(const str& k) { ::gdbm_delete(h, key_of(k)); }
  vec<str> keys() {
    vec<str> out;
    for (datum k = ::gdbm_firstkey(h); k.dptr;) {
      out.emplace_back(k.dptr, static_cast<s::size_t>(k.dsize));
      datum next = ::gdbm_nextkey(h, k);
      ::free(k.dptr);
      k = next;
    }
    return out;
  }
#else
  DBM* h = nullptr;

  bool open(const str& file, bool ro) {
    h = ::dbm_open(file.c_str(), ro ? O_RDONLY : O_RDWR | O_CREAT, 0666);
    return h != nullptr;
  }
  void close() { if (h) ::dbm_close(h); h = nullptr; }
  static datum key_of(const str& k) {
    datum d;
    d.dptr  = const_cast<char*>(k.data());
    d.dsize = k.size();
    return d;
  }
  opt<str> fetch(const str& k) {
    datum d = ::dbm_fetch(h, key_of(k));
    if (not d.dptr) return s::nullopt;
    return str(static_cast<const char*>(d.dptr), static_cast<s::size_t>(d.dsize));
  }
  void store(const str& k, const str& v) {
    datum d;
    d.dptr  = const_cast<char*>(v.data());
    d.dsize = v.size();
    ::dbm_store(h, key_of(k), d, DBM_REPLACE);
  }
  void remove(const str& k) { ::dbm_delete(h, key_of(k)); }
  vec<str> keys() {
    vec<str> out;
    for (datum k = ::dbm_firstkey(h); k.dptr; k = ::dbm_nextkey(h))
      out.emplace_back(static_cast<const char*>(k.dptr), static_cast<s::size_t>(k.dsize));
    return out;
  }
#endif
};

// Tied parameter name → its database.
s::map<str, sptr<Db>>& tied() {
  static s::map<str, sptr<Db>> m;
  return m;
}

// ztie -d db/gdbm -f file [-r] name: `name` becomes the database's hash
// (read-only with -r).  An existing `name` is unset first.
int builtin_ztie(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "d:f:r", 1, -1, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  if (not ops.isset('d')) return err(nam, "you must pass `-d db/gdbm'");
  if (not ops.isset('f')) return err(nam, "you must pass `-f' with a filename");
  if (ops.arg('d') != "db/gdbm") return err(nam, "unsupported backend type `" + ops.arg('d') + "'");
  bool ro = ops.isset('r');
  const str& file = ops.arg('f');
  const str& name = args[static_cast<s::size_t>(first)];
  if (auto p = ctx.params.lookup(name); p and p->get().is_set()) {
    if (auto r = ctx.params.unset(name); not r) {
      s::fprintf(stderr, "jfsh: %s\n", r.error().message.c_str());
      return 1;
    }
    if (auto it = tied().find(name); it != tied().end()) {
      it->second->close();
      tied().erase(it);
    }
  }
  auto db = s::make_shared<Db>();
  db->readonly = ro;
  errno = 0;
  if (not db->open(file, ro))
    return err(nam, "error opening database file " + file + " (" + s::strerror(errno) + ")");
  // The path made absolute, as zgdbmpath gives it.
  db->path = file;
  if (file.empty() or file[0] != '/') {
    char cwd[4096];
    if (::getcwd(cwd, sizeof cwd)) {
      db->path = str(cwd) + "/" + file;
      char real[PATH_MAX];
      if (::realpath(db->path.c_str(), real)) db->path = real;
    }
  }
  (void)ctx.params.unset(name);
  Param& p = ctx.params.assign(name, umap<str, str>{},
                               PM_HASH | PM_SPECIAL | (ro ? +PM_READONLY : 0));
  p.handlers = s::make_unique<ParamHandlers>();
  p.handlers->get_hash = [db] {
    umap<str, str> h;
    for (auto& k : db->keys())
      if (auto v = db->fetch(k)) h[k] = s::move(*v);
    return h;
  };
  p.handlers->get_elem = [db](const str& k) { return db->fetch(k); };
  if (not ro) {
    p.handlers->set_elem   = [db](const str& k, str v) { db->store(k, v); };
    p.handlers->unset_elem = [db](const str& k) { db->remove(k); };
    // `name=(k v …)` replaces the whole database.
    p.handlers->set_array = [db](vec<str> words) {
      for (auto& k : db->keys()) db->remove(k);
      for (s::size_t k = 0; k + 1 < words.size(); k += 2) db->store(words[k], words[k + 1]);
    };
  }
  tied()[name] = db;
  return 0;
}

// zuntie [-u] name …: the parameters unset, their databases closed; -u
// for one tied read-only.
int builtin_zuntie(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "u", 1, -1, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  int ret = 0;
  for (auto i = static_cast<s::size_t>(first); i < args.size(); ++i) {
    const str& name = args[i];
    auto p = ctx.params.lookup_raw(name);
    if (not p) {
      err(nam, "cannot untie " + name);
      ret = 1;
      continue;
    }
    auto it = tied().find(name);
    if (it == tied().end()) {
      err(nam, "not a tied gdbm hash: " + name);
      ret = 1;
      continue;
    }
    if (ops.isset('u')) p->get().flags &= ~PM_READONLY;
    if (p->get().is_readonly()) {
      s::fprintf(stderr, "jfsh: read-only variable: %s\n", name.c_str());
      ret = 1;
      continue;
    }
    it->second->close();
    tied().erase(it);
    drop_module_param(ctx.params, name);
  }
  return ret;
}

// zgdbmpath name: the database file's path in $REPLY.
int builtin_zgdbmpath(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "", 1, -1, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  const str& name = args[static_cast<s::size_t>(first)];
  if (not ctx.params.lookup_raw(name)) return err(nam, "no such parameter: " + name);
  auto it = tied().find(name);
  if (it == tied().end()) return err(nam, "not a tied gdbm parameter: " + name);
  (void)ctx.params.set_scalar("REPLY", it->second->path);
  return 0;
}

#else  // neither GDBM nor ndbm

int unavailable(strv cmd) { return err(cmd, "database support not available"); }
int builtin_ztie     (vec<str>&, ExecContext&) { return unavailable("ztie"); }
int builtin_zuntie   (vec<str>&, ExecContext&) { return unavailable("zuntie"); }
int builtin_zgdbmpath(vec<str>&, ExecContext&) { return unavailable("zgdbmpath"); }

#endif

}  // namespace

void register_db_gdbm_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/db/gdbm", [](ModuleFeatures& out, ExecContext& ctx) {
    out.builtins.push_back(BuiltinDef{"ztie",      builtin_ztie,      BINF_NONE, 0});
    out.builtins.push_back(BuiltinDef{"zuntie",    builtin_zuntie,    BINF_NONE, 0});
    out.builtins.push_back(BuiltinDef{"zgdbmpath", builtin_zgdbmpath, BINF_NONE, 0});
#if defined(JFSH_HAVE_GDBM) || defined(JFSH_HAVE_NDBM)
    ExecContext* ctxp = &ctx;
    out.on_unload = [ctxp] {
      for (auto& [name, db] : tied()) {
        db->close();
        drop_module_param(ctxp->params, name);
      }
      tied().clear();
    };
#else
    (void)ctx;
#endif
  });
}

}  // namespace jfsh
