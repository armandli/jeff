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
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <memory>

#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

#if defined(JFSH_HAVE_GDBM)
#include <gdbm.h>
#elif defined(JFSH_HAVE_DBOPEN)
#include <sys/types.h>
#include <db.h>
#elif defined(JFSH_HAVE_NDBM)
#include <ndbm.h>
#endif

// zsh/db/gdbm: ztie / zuntie / zgdbmpath and $zgdbm_tied, as zsh's
// bin_ztie, bin_zuntie, bin_zgdbmpath and its tied hash's GSU.  A tied
// parameter's every read and write goes to the database, each write
// synced to the file (GDBM_SYNC) so a forked shell's store is seen.
// GDBM when it was found at build time; otherwise libc's dbopen() hash
// (macOS, the BSDs), whose files aren't GDBM's but which keeps one in the
// very file named; otherwise the system's ndbm.

namespace jfsh {

namespace {

int err(strv cmd, strv msg) { return mod_error(cmd, msg); }

#if defined(JFSH_HAVE_GDBM) || defined(JFSH_HAVE_DBOPEN) || defined(JFSH_HAVE_NDBM)

// $zgdbm_tied: the tied parameters' names, oldest first (zsh's
// append_tied_name / remove_tied_name).  (Never freed: a database closed
// while the shell's tables go away at exit still takes its name out.)
vec<str>& tied_names() {
  static auto* names = new vec<str>;
  return *names;
}

// One open database, behind the operations the parameter needs.  It goes
// with the last handler of its parameter: unsetting the parameter, or the
// end of the scope of a local one, unties it (zsh's gdbmuntie).
struct Db {
  Db() = default;
  Db(const Db&) = delete;
  Db& operator=(const Db&) = delete;
  ~Db() {
    if (not h) return;
    close();
    auto& names = tied_names();
    if (auto it = s::find(names.begin(), names.end(), name); it != names.end()) names.erase(it);
  }

#ifdef JFSH_HAVE_GDBM
  bool open(const str& file, bool ro) {
    gdbm_errno = GDBM_NO_ERROR;
    h = ::gdbm_open(const_cast<char*>(file.c_str()), 0,
                    GDBM_SYNC | (ro ? GDBM_READER : GDBM_WRCREAT), 0666, nullptr);
    return h != nullptr;
  }
  static str open_error() { return ::gdbm_strerror(gdbm_errno); }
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
    datum d{const_cast<char*>(v.data()), static_cast<int>(v.size())};
    ::gdbm_store(h, key_of(k), d, GDBM_REPLACE);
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
#elif defined(JFSH_HAVE_DBOPEN)
  // The hash keeps its header and bitmaps in memory, writes them back
  // when a handle opened for writing is closed, and takes no lock: a
  // handle kept open would undo a forked shell's stores.  So the file is
  // opened for each operation (what GDBM_SYNC gives), read-only to read,
  // under a flock of its own (shared to read, exclusive to write), as
  // GDBM's reader and writer locks keep a background job's stores whole.

  // f(handle) with the file locked and open; f's result, or an empty one
  // when the file can't be opened or what it holds is damaged (a length
  // no string can take).
  template <typename F>
  auto with(bool write, F&& f) -> decltype(f(static_cast<DB*>(nullptr))) {
    using R = decltype(f(static_cast<DB*>(nullptr)));
    int lock = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (lock < 0) return R{};
    while (::flock(lock, write ? LOCK_EX : LOCK_SH) != 0 and errno == EINTR) {}
    R r{};
    if (DB* d = ::dbopen(path.c_str(), write ? O_RDWR : O_RDONLY, 0666, DB_HASH, nullptr)) {
      try {
        r = f(d);
      } catch (const s::exception&) {   // length_error, bad_alloc
        r = R{};
      }
      d->close(d);
    }
    ::close(lock);   // (the lock goes with it)
    return r;
  }
  bool open(const str& file, bool readonly) {
    ro = readonly;
    errno = 0;
    DB* d = ::dbopen(file.c_str(), ro ? O_RDONLY : O_RDWR | O_CREAT, 0666, DB_HASH, nullptr);
    if (not d) return false;
    d->close(d);
    h = true;
    return true;
  }
  static str open_error() { return s::strerror(errno); }
  void close() { h = false; }
  static DBT dbt_of(const str& k) { return DBT{const_cast<char*>(k.data()), k.size()}; }
  opt<str> fetch(const str& k) {
    return with(false, [&](DB* d) -> opt<str> {
      DBT key = dbt_of(k), v{};
      if (d->get(d, &key, &v, 0) != 0) return s::nullopt;
      return str(static_cast<const char*>(v.data), v.size);
    });
  }
  void store(const str& k, const str& v) {
    with(true, [&](DB* d) {
      DBT key = dbt_of(k), val = dbt_of(v);
      return d->put(d, &key, &val, 0);
    });
  }
  void remove(const str& k) {
    with(true, [&](DB* d) {
      DBT key = dbt_of(k);
      return d->del(d, &key, 0);
    });
  }
  static vec<s::pair<str, str>> scan(DB* d) {
    vec<s::pair<str, str>> out;
    DBT k{}, v{};
    for (int r = d->seq(d, &k, &v, R_FIRST); r == 0; r = d->seq(d, &k, &v, R_NEXT))
      out.emplace_back(str(static_cast<const char*>(k.data), k.size),
                       str(static_cast<const char*>(v.data), v.size));
    return out;
  }
  // Every key and its value, in the file's order, from one open.
  vec<s::pair<str, str>> entries() { return with(false, scan); }
  vec<str> keys() {
    vec<str> out;
    for (auto& e : entries()) out.push_back(s::move(e.first));
    return out;
  }
  // The database made `pairs`, from one open (zsh's gdbmhashsetfn).
  void replace(const umap<str, str>& pairs) {
    with(true, [&](DB* d) {
      for (auto& e : scan(d)) {
        DBT key = dbt_of(e.first);
        d->del(d, &key, 0);
      }
      for (auto& [k, v] : pairs) {
        DBT key = dbt_of(k), val = dbt_of(v);
        d->put(d, &key, &val, 0);
      }
      return 0;
    });
  }
#else
  bool open(const str& file, bool ro) {
    errno = 0;
    h = ::dbm_open(file.c_str(), ro ? O_RDONLY : O_RDWR | O_CREAT, 0666);
    return h != nullptr;
  }
  static str open_error() { return s::strerror(errno); }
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
#ifndef JFSH_HAVE_DBOPEN
  void replace(const umap<str, str>& pairs) {
    for (auto& k : keys()) remove(k);
    for (auto& [k, v] : pairs) store(k, v);
  }
  vec<s::pair<str, str>> entries() {
    vec<s::pair<str, str>> out;
    for (auto& k : keys())
      if (auto v = fetch(k)) out.emplace_back(k, s::move(*v));
    return out;
  }
#endif

  str name;   // the parameter's, as $zgdbm_tied lists it
  str path;   // absolute: zgdbmpath's, and what each operation opens
#ifdef JFSH_HAVE_GDBM
  GDBM_FILE h = nullptr;
#elif defined(JFSH_HAVE_DBOPEN)
  bool ro = false;
  bool h  = false;   // open: ztie's open worked, zuntie not yet
#else
  DBM* h = nullptr;
#endif
};

// The tied hash's element getter, which also marks the parameter as one
// (zsh's test of pm->gsu.h against gdbm_hash_gsu).
struct DbFetch {
  sptr<Db> db;
  opt<str> operator()(const str& k) const { return db->fetch(k); }
};

// The database `p` is tied to, or nullptr.
Db* db_of(const Param& p) {
  if (not p.handlers) return nullptr;
  auto* f = p.handlers->get_elem.target<DbFetch>();
  return f ? f->db.get() : nullptr;
}

// ztie -d db/gdbm -f file [-r] name: `name` becomes the database's hash
// (read-only with -r).  An existing `name` is unset first; a local one
// stays local, the tied hash taking its place (zsh's createhash).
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
  // (A read-only one is zsh's zerr: the command line ends.)
  if (auto p = ctx.params.lookup_raw(name); p and p->get().is_set()) {
    if (auto r = ctx.params.unset(name); not r) {
      zwarn(r.error().message);
      ctx.aborting = true;
      return 1;
    }
  }
  auto db = s::make_shared<Db>();
  if (not db->open(file, ro))
    return err(nam, "error opening database file " + file + " (" + Db::open_error() + ")");
  db->name = name;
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
  s::uint32_t flags = PM_HASH | PM_SPECIAL | (ro ? +PM_READONLY : 0);
  Param* p = nullptr;
  if (auto old = ctx.params.lookup_raw(name); old and (old->get().flags & PM_LOCAL)) {
    p = &old->get();
    p->value = umap<str, str>{};
    // (A private one stays private, a hidden one hidden: the scope's
    // count of privates goes by the flag.)
    p->flags = flags | (p->flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE));
    p->handlers.reset();
  } else {
    (void)ctx.params.unset(name);
    Param fresh;
    fresh.name  = name;
    fresh.value = umap<str, str>{};
    fresh.flags = flags;
    ctx.params.put_global(s::move(fresh));
    p = &ctx.params.lookup_raw(name)->get();
  }
  p->handlers = s::make_unique<ParamHandlers>();
  p->handlers->get_hash = [db] {
    umap<str, str> h;
    for (auto& [k, v] : db->entries()) h[s::move(k)] = s::move(v);
    return h;
  };
  p->handlers->get_elem = DbFetch{db};
  if (not ro) {
    p->handlers->set_elem   = [db](const str& k, str v) { db->store(k, v); };
    p->handlers->unset_elem = [db](const str& k) { db->remove(k); };
    // `name=(k v …)` replaces the whole database (gdbmhashsetfn); `+=`
    // stores each pair through set_elem.
    p->handlers->set_hash = [db](umap<str, str> h) { db->replace(h); };
  }
  tied_names().push_back(name);
  return 0;
}

// zuntie [-u] name …: the parameters unset, which closes their databases;
// -u for one tied read-only.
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
    if (not db_of(p->get())) {
      err(nam, "not a tied gdbm hash: " + name);
      ret = 1;
      continue;
    }
    if (ops.isset('u')) p->get().flags &= ~PM_READONLY;
    // (A read-only one is zsh's zerr: the command line ends once the
    // rest are done.)
    if (auto r = ctx.params.unset(name); not r) {
      zwarn(r.error().message);
      ret = 1;
      ctx.aborting = true;
    }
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
  auto p = ctx.params.lookup_raw(name);
  if (not p) return err(nam, "no such parameter: " + name);
  Db* db = db_of(p->get());
  if (not db) return err(nam, "not a tied gdbm parameter: " + name);
  (void)ctx.params.set_scalar("REPLY", db->path);
  return 0;
}

#else  // no database library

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
#if defined(JFSH_HAVE_GDBM) || defined(JFSH_HAVE_DBOPEN) || defined(JFSH_HAVE_NDBM)
    // $zgdbm_tied: a read-only array, not special (zsh's ROARRPARAMDEF).
    Param& p = ctx.params.assign("zgdbm_tied", vec<str>{}, PM_ARRAY | PM_READONLY);
    p.handlers = s::make_unique<ParamHandlers>();
    p.handlers->get_array = [] { return tied_names(); };
    out.params.emplace_back("zgdbm_tied");
    ExecContext* ctxp = &ctx;
    out.on_unload = [ctxp] {
      for (auto names = tied_names(); const auto& name : names)
        drop_module_param(ctxp->params, name);
    };
#else
    (void)ctx;
#endif
  });
}

}  // namespace jfsh
