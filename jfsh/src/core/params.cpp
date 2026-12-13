#include <cassert>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#include <algorithm>
#include <exception>
#include <iterator>

#include <jfsh/core/aliases.h>
#include <jfsh/core/locale.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/utf8.h>
#include <jfsh/core/warn.h>

namespace jfsh {

namespace {

// The locale's setters run for what the operation it lives through noted,
// with the values it leaves (ParamTable::flush_locale).
struct LocaleFlush {
  explicit LocaleFlush(ParamTable& t) noexcept : table{t} {}
  ~LocaleFlush() { table.flush_locale(); }
  LocaleFlush(const LocaleFlush&) = delete;
  LocaleFlush& operator=(const LocaleFlush&) = delete;
  ParamTable& table;
};

}  // namespace

str convbase(s::int64_t v, int base, bool cbases, bool octal_zeroes, int underscore) {
  // zsh's convbase_underscore: `16#FF`, `-2#101`; C_BASES writes `0xFF`
  // (and with OCTAL_ZEROES `010`); a negative base no prefix at all.
  if (base >= -1 and base <= 1) base = -10;
  str out = v < 0 ? "-" : "";
  if (base > 0) {
    if (cbases and base == 16)                      out += "0x";
    else if (cbases and base == 8 and octal_zeroes) out += "0";
    else if (base != 10)                            out += s::to_string(base) + "#";
  } else {
    base = -base;
  }
  constexpr strv DIGITS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  auto b = static_cast<s::uint64_t>(base);
  auto n = v < 0 ? 0 - static_cast<s::uint64_t>(v) : static_cast<s::uint64_t>(v);
  str digits;
  do {
    digits += DIGITS[n % b];
    n /= b;
  } while (n > 0);
  // From the right, a `_` every `underscore` digits.
  str grouped;
  for (s::size_t k = 0; k < digits.size(); ++k) {
    if (underscore > 0 and k > 0 and k % static_cast<s::size_t>(underscore) == 0) grouped += '_';
    grouped += digits[k];
  }
  out.append(grouped.rbegin(), grouped.rend());
  return out;
}

str Param::scalar() const noexcept {
  if (auto* s = s::get_if<str>(&value)) return *s;
  if (auto* i = s::get_if<s::int64_t>(&value)) return convbase(*i, base);
  if (auto* f = s::get_if<double>(&value)) {
    // zsh's convfloat names the non-finite values its own way.
    if (s::isinf(*f)) return *f < 0 ? "-Inf" : "Inf";
    if (s::isnan(*f)) return "NaN";
    int digits = base > 0 ? base : 10;
    char buf[400];
    if (flags & PM_EFLOAT) s::snprintf(buf, sizeof buf, "%.*e", digits - 1, *f);
    else                   s::snprintf(buf, sizeof buf, "%.*f", digits, *f);
    return buf;
  }
  return {};
}

s::int64_t Param::integer() const noexcept {
  if (auto* i = s::get_if<s::int64_t>(&value)) return *i;
  return 0;
}

double Param::floatv() const noexcept {
  if (auto* f = s::get_if<double>(&value)) return *f;
  return 0.0;
}

vec<str> Param::array() const noexcept {
  if (auto* a = s::get_if<vec<str>>(&value)) return *a;
  return {};
}

const vec<str>& Param::array_ref() const noexcept {
  static const vec<str> NONE;
  if (auto* a = s::get_if<vec<str>>(&value)) return *a;
  return NONE;
}

const umap<str, str>& Param::hash_ref() const noexcept {
  static const umap<str, str> NONE;
  if (auto* h = s::get_if<umap<str, str>>(&value)) return *h;
  return NONE;
}

vec<str> Param::take_array() noexcept {
  if (auto* a = s::get_if<vec<str>>(&value)) return s::move(*a);
  return {};
}

umap<str, str> Param::hash() const noexcept {
  using Map = umap<str, str>;
  if (auto* h = s::get_if<Map>(&value)) return *h;
  return {};
}

// A tie's scalar is set when its array is.
static void sync_tie(Param& p) noexcept {
  if (not p.handlers or not p.handlers->tied_set) return;
  if (p.handlers->tied_set()) p.flags &= ~PM_UNSET;
  else                        p.flags |= PM_UNSET;
}

// A special parameter's value is computed when it is read ($SECONDS,
// $RANDOM, …): its getter refreshes the stored value, so every reader
// (expansion, arithmetic, typeset -p, the environment) sees the same thing.
static void refresh(Param& p) noexcept {
  sync_tie(p);
  if (not p.handlers or not p.is_set()) return;
  // A getter that itself reads the parameter table (zsh/parameter's live
  // $parameters, $functions, …) can recurse through for_each → refresh →
  // get → for_each.  A parameter being refreshed is seen with its cached
  // value by the getters that run meanwhile; others ($PATH while
  // $commands is read) are still refreshed.
  static thread_local vec<const Param*> active;
  if (s::find(active.begin(), active.end(), &p) != active.end()) return;
  active.push_back(&p);
  if (p.handlers->get_hash) {
    p.value = p.handlers->get_hash();
  } else if (p.handlers->get_array) {
    p.value = p.handlers->get_array();
  } else if (p.is_float() and p.handlers->get_float) {
    p.value = p.handlers->get_float();
  } else if (p.handlers->get_scalar) {
    str v = p.handlers->get_scalar();
    if (p.is_integer())    p.value = static_cast<s::int64_t>(s::strtoll(v.c_str(), nullptr, 10));
    else if (p.is_float()) p.value = s::strtod(v.c_str(), nullptr);
    else                   p.value = s::move(v);
  }
  active.pop_back();
}

// A private parameter (zsh/param/private) is seen only from the scope that
// declared it: a function it calls looks straight through to the outer one.
static bool hidden_private(const Param& p, int scope, int current) noexcept {
  return (p.flags & PM_PRIVATE) and scope != current;
}

// zsh/param/private: a name whose only parameter is another scope's
// private one, or this scope's private one after an unset, can't be
// assigned: zsh's createparam finds the private (special) parameter and
// refuses to change it ("can't change parameter attribute").  One
// TYPESET_TO_UNSET left unset can.
const Param* ParamTable::private_blocker(strv name) const noexcept {
  if (mPrivates == 0) return nullptr;   // the common case: no private parameter
  str key(name);
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto it = mScopes[static_cast<s::size_t>(i)].find(key);
    if (it == mScopes[static_cast<s::size_t>(i)].end()) continue;
    const Param& p = it->second;
    if (hidden_private(p, i, local_scope())) {
      // Seen through to an outer one, if there is one.
      for (int j = i - 1; j >= 0; --j) {
        auto o = mScopes[static_cast<s::size_t>(j)].find(key);
        if (o != mScopes[static_cast<s::size_t>(j)].end()
            and not hidden_private(o->second, j, local_scope()))
          return nullptr;
      }
      return &p;
    }
    return (p.flags & PM_PRIVATE) and not p.is_set() and not p.is_defaulted() ? &p : nullptr;
  }
  return nullptr;
}

void ParamTable::mark_private(Param& p) noexcept {
  if (not (p.flags & PM_PRIVATE)) {
    p.flags |= PM_PRIVATE;
    ++mPrivates;
  }
}

// The error of an assignment to `name` that private parameter `blocker`
// keeps from it (private_blocker).  Through a named reference `as_named`
// (zsh's createparam on the PM_RO_BY_DESIGN parameter the reference
// reaches): the reference can't be modified, or, the private one being
// unset, it is read-only.
static ShellError private_error(strv name, strv as_named = {}, const Param* blocker = nullptr) {
  if (not as_named.empty() and as_named != name and blocker)
    return ShellError{ErrorKind::ExecError,
                      blocker->is_set() ? str(as_named) + ": can't modify read-only parameter"
                                        : "read-only variable: " + str(name)};
  return ShellError{ErrorKind::ExecError, str(name) + ": can't change parameter attribute"};
}

optref<Param> ParamTable::lookup_ref(strv name) noexcept {
  str key(name);   // made once: find() wants a str
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto it = mScopes[static_cast<s::size_t>(i)].find(key);
    if (it != mScopes[static_cast<s::size_t>(i)].end()) {
      if (hidden_private(it->second, i, local_scope())) continue;
      return s::ref(it->second);
    }
  }
  return s::nullopt;
}

optref<const Param> ParamTable::lookup_special(strv name) const noexcept {
  if (mScopes.empty()) return s::nullopt;
  str key(name);
  // A prefix assignment's copy is special when what it shadows is (zsh's
  // copy of a special keeps its gsu): the innermost copy waits for that.
  const Param* copy = nullptr;
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    const auto& sc = mScopes[static_cast<s::size_t>(i)];
    auto it = sc.find(key);
    if (it == sc.end() or hidden_private(it->second, i, local_scope())) continue;
    if (i > 0 and s::find(mPrefixScopes.begin(), mPrefixScopes.end(), i) != mPrefixScopes.end()) {
      if (not copy) copy = &it->second;
      continue;
    }
    // A local zsh made plain (-h, or over a hidden one: typeset gave it
    // no handlers) is passed by, whatever its PM_HIDE says now, and so
    // are the copies over it.
    if (i > 0 and not it->second.handlers) {
      copy = nullptr;
      continue;
    }
    return s::cref(copy ? *copy : it->second);
  }
  return s::nullopt;
}

optref<Param> ParamTable::lookup_below_prefix(strv name) noexcept {
  str key(name);
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    if (s::find(mPrefixScopes.begin(), mPrefixScopes.end(), i) != mPrefixScopes.end()) continue;
    auto& sc = mScopes[static_cast<s::size_t>(i)];
    auto it = sc.find(key);
    if (it == sc.end() or hidden_private(it->second, i, local_scope())) continue;
    return s::ref(it->second);
  }
  return s::nullopt;
}

// The flags restore_params gives back besides the value (zsh sets them all;
// the others are jfsh's own or don't change while the command runs).
constexpr s::uint32_t RESTORED_FLAGS = PM_EXPORTED | PM_UNSET | PM_READONLY | PM_NO_ENV;
constexpr s::uint32_t TYPE_FLAGS = PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH;

bool ParamTable::save_in_place(const Param& p) {
  if (mPrefixScopes.empty() or mPrefixScopes.back() != current_scope()) return false;
  int at = current_scope();
  for (const auto& r : mPrefixRestores)
    if (r.scope == at and r.name == p.name) return true;
  auto q = lookup_raw(p.name);
  if (not q) return true;
  Param& v = q->get();
  // A tie's scalar: the words of the array it reads (tied_array, as its
  // setter finds it), put back as they are (no join and split of a long
  // $PATH).
  if ((v.flags & PM_TIED) and v.is_scalar() and v.handlers and v.handlers->tied_set)
    if (auto partner = tied_partner(v.name))
      if (Param* a = tied_array(*partner, v.flags & PM_SPECIAL, v.scope); a and a->is_array()) {
        mPrefixRestores.push_back({a->value, v.name, at, v.flags, PrefixRestore::Kind::Tie});
        return true;
      }
  // (The getter's value, as zsh's copyparam takes it, set or not.  Only the
  // name assigned: a tie's other side, exported by `tt+=x f`, stays so.)
  s::uint32_t flags = v.flags;
  v.flags &= ~PM_UNSET;
  refresh(v);
  v.flags = flags;
  mPrefixRestores.push_back({v.value, v.name, at, flags});
  return true;
}

void ParamTable::release_copy(Param& copy, bool special) {
  int si = scope_of(copy);
  if (si <= 0) return;
  str name = copy.name;
  Param* below = nullptr;
  for (int j = si - 1; j >= 0 and not below; --j) {
    auto& sc = mScopes[static_cast<s::size_t>(j)];
    auto it = sc.find(name);
    if (it != sc.end() and not hidden_private(it->second, j, local_scope())) below = &it->second;
  }
  PrefixRestore r{{}, name, si, 0, PrefixRestore::Kind::Remove};
  note_assigned(name);
  if (below and (special or (below->flags & PM_SPECIAL))) {
    // zsh assigned the special itself, which keeps the value once the local
    // made over it is gone; the local has the old one back at the end.
    refresh(*below);
    r.value = below->value;
    r.flags = below->flags;
    r.kind  = PrefixRestore::Kind::Value;
    auto* a = s::get_if<vec<str>>(&copy.value);
    if (below->handlers and a and below->handlers->set_array) {
      below->handlers->set_array(*a);
    } else if (below->handlers and not a and below->handlers->set_scalar) {
      below->handlers->set_scalar(copy.scalar());
    } else {
      below->value = copy.value;
      below->flags = (below->flags & ~(TYPE_FLAGS | PM_UNSET | PM_DEFAULTED))
                   | (copy.flags & (TYPE_FLAGS | PM_UNSET));
    }
    below->flags |= copy.flags & PM_EXPORTED;
  } else if (not below) {
    // The global zsh's assignment made, which stays.
    Param& g = mScopes.front()[name];
    g.name  = name;
    g.value = copy.value;
    g.flags = copy.flags & ~(PM_LOCAL | PM_ZSH_SPECIAL);
    g.scope = 0;
    g.base  = copy.base;
    g.width = copy.width;
    r.kind  = PrefixRestore::Kind::Unset;
  }
  auto pos = s::find_if(mPrefixRestores.begin(), mPrefixRestores.end(),
                        [si](const PrefixRestore& x) { return x.scope > si; });
  mPrefixRestores.insert(pos, s::move(r));
  mScopes[static_cast<s::size_t>(si)].erase(name);
  flush_locale();
}

void ParamTable::restore_prefix(int scope) {
  auto first = s::find_if(mPrefixRestores.begin(), mPrefixRestores.end(),
                          [scope](const PrefixRestore& x) { return x.scope >= scope; });
  if (first == mPrefixRestores.end()) return;
  vec<PrefixRestore> todo(s::make_move_iterator(first),
                          s::make_move_iterator(mPrefixRestores.end()));
  mPrefixRestores.erase(first, mPrefixRestores.end());
  for (auto& r : todo) {
    // The innermost parameter of the name now (zsh's getnode).
    int at = -1;
    HashTable<Param>::iterator it;
    for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0 and at < 0; --i) {
      auto& sc = mScopes[static_cast<s::size_t>(i)];
      it = sc.find(r.name);
      if (it != sc.end() and not hidden_private(it->second, i, local_scope())) at = i;
    }
    if (at < 0) continue;
    Param& p = it->second;
    if (r.kind != PrefixRestore::Kind::Tie) note_assigned(r.name);
    switch (r.kind) {
    case PrefixRestore::Kind::Remove:
      if (at > 0) mScopes[static_cast<s::size_t>(at)].erase(it);

    break; case PrefixRestore::Kind::Unset:
      // (Whatever is innermost, as zsh's removelist: the global a copy
      // made once the local is gone.)
      p.flags &= ~PM_READONLY;
      (void)unset_at(at, it);

    break; case PrefixRestore::Kind::Value: {
      auto* a = s::get_if<vec<str>>(&r.value);
      if (p.handlers and a and p.handlers->set_array) {
        p.handlers->set_array(*a);
      } else if (p.handlers and not a and p.handlers->set_scalar) {
        p.handlers->set_scalar(Param{r.name, r.value, r.flags & ~PM_UNSET, 0, {}, {}, {}, {}}
                                   .scalar());
      } else {
        p.value = s::move(r.value);
        p.flags = (p.flags & ~TYPE_FLAGS) | (r.flags & TYPE_FLAGS);
      }
      p.flags = (p.flags & ~RESTORED_FLAGS) | (r.flags & RESTORED_FLAGS);
    }

    break; case PrefixRestore::Kind::Tie: {
      // The words the scalar's setter would make of their join: for a
      // special none is one empty word (zsh's colonsplit); a user's tie
      // has its words back as they were.  Not set again when unchanged.
      auto partner = tied_partner(r.name);
      Param* a = partner ? tied_array(*partner, p.flags & PM_SPECIAL, p.scope) : nullptr;
      auto& words = s::get<vec<str>>(r.value);
      if (words.empty() and (p.flags & PM_SPECIAL)) words.emplace_back();
      if (a and not (a->is_set() and a->is_array() and a->array_ref() == words)) {
        note_assigned(r.name);
        note_assigned(*partner);
        a->set(s::move(words));
        a->flags &= ~PM_UNSET;
      }
      p.flags = (p.flags & ~RESTORED_FLAGS) | (r.flags & RESTORED_FLAGS);
    }

    break; default:
      assert(false); // should never get here
    }
  }
  flush_locale();
}

int ParamTable::scope_of(const Param& p) const noexcept {
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    const auto& sc = mScopes[static_cast<s::size_t>(i)];
    if (auto it = sc.find(p.name); it != sc.end() and &it->second == &p) return i;
  }
  return -1;
}

ParamTable::Found ParamTable::upscope(const str& name, const Param& ref) noexcept {
  // The parameters of that name, innermost first (zsh's pm->old chain):
  // with -u the first below the reference's scope; else the outermost
  // that is still in the scope it was bound to, or further in.
  Found found;
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto& sc = mScopes[static_cast<s::size_t>(i)];
    auto it = sc.find(name);
    if (it == sc.end() or hidden_private(it->second, i, local_scope())) continue;
    Param& p = it->second;
    found.any = true;
    if (ref.flags & PM_UPPER) {
      if (p.scope < ref.scope) {
        found.param = p;
        return found;
      }
    } else if (not found.param or p.scope >= ref.base) {
      found.param = p;
    } else {
      break;
    }
  }
  return found;
}

optref<Param> ParamTable::resolve_ref(Param& ref, const Param* stop, bool keep_last) noexcept {
  // A chain longer than this has come back on itself (bind_ref refuses
  // that, but a scope's end may make one): it ends there.
  constexpr int MAX_CHAIN = 256;
  Param* pm = &ref;
  for (int n = 0; (pm->flags & PM_NAMEREF) and not (pm->flags & PM_UNSET); ++n) {
    const str& name = pm->refname();
    if (name.empty() or n == MAX_CHAIN) break;
    auto found = upscope(name, *pm);
    if (not found.any) return keep_last ? optref<Param>{*pm} : s::nullopt;
    if (not found.param) return s::nullopt;
    Param& t = found.param->get();
    if (&t == stop or (t.flags & PM_UNSET)) return t;
    pm = &t;
  }
  return *pm;
}

ParamTable::Target ParamTable::assign_target(strv name) noexcept {
  auto p = lookup_ref(name);
  if (not p) return {nullptr, str(name), false};
  Param* ref = &p->get();
  if (not (ref->flags & PM_NAMEREF) or (ref->flags & PM_UNSET) or mNoRefs > 0)
    return {ref, str(name), false};
  auto r = resolve_ref(*ref, nullptr, true);
  if (not r) return {nullptr, {}, true};
  Param* t = &r->get();
  // A reference to a name not defined: the assignment creates it.
  if ((t->flags & PM_NAMEREF) and not (t->flags & PM_UNSET) and not t->refname().empty())
    return {nullptr, t->refname(), false};
  return {t, t->name, false};
}

bool ParamTable::valid_ref_name(strv name, bool upper) noexcept {
  if (name.empty()) return false;
  auto digit = [](char c) { return s::isdigit(static_cast<unsigned char>(c)) != 0; };
  // A reference made with -u looks in the caller, whose positional
  // parameters it can't reach.
  if (upper and (digit(name[0]) or name == "argv" or name == "ARGC")) return false;
  if (strv("!?$-").find(name[0]) != strv::npos) return name.size() == 1;
  if (digit(name[0])) return s::all_of(name.begin(), name.end(), digit);
  return s::all_of(name.begin(), name.end(), [](char c) {
    return s::isalnum(static_cast<unsigned char>(c)) or c == '_'
        or static_cast<unsigned char>(c) >= 0x80;
  });
}

Result<void> ParamTable::bind_ref(Param& pm) {
  if (not (pm.flags & PM_NAMEREF)) return {};
  str name = pm.refname();
  Param* basepm = nullptr;
  // The scope of the parameter the name finds now (past the reference
  // itself, when it has the name).
  if (not (pm.flags & PM_UPPER) and not name.empty()) {
    if (auto b = lookup_ref(name); b and (b->get().flags & PM_AUTOLOAD)) (void)lookup_noget(name);
    if (auto b = lookup_ref(name)) {
      basepm = &b->get();
      for (int i = basepm == &pm ? scope_of(pm) - 1 : -1; i >= 0; --i) {
        auto& sc = mScopes[static_cast<s::size_t>(i)];
        auto it = sc.find(name);
        if (it != sc.end() and not hidden_private(it->second, i, local_scope())) {
          basepm = &it->second;
          break;
        }
      }
      set_ref_base(pm, basepm->scope);
    }
  }
  if (pm.base > pm.scope) {
    if (opts and opts->emulation() == OptionState::Emulation::KSH) {
      str msg = pm.name + ": global reference cannot refer to local variable";
      (void)unset_param(pm);
      return s::unexpected(ShellError{ErrorKind::ExecError, s::move(msg)});
    }
    if (opts and opts->get(OPT_WARNNESTEDVAR))
      zwarn("reference " + pm.name + " in enclosing scope set to local variable " + name);
  }
  if (not name.empty() and basepm != &pm) {
    auto r = resolve_ref(pm, &pm);
    basepm = r ? &r->get() : nullptr;
  }
  if (basepm == &pm) {
    (void)unset_param(pm);
    return s::unexpected(ShellError{ErrorKind::ExecError, name + ": invalid self reference"});
  }
  return {};
}

Result<void> ParamTable::set_ref(Param& ref, str name) {
  if (ref.is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + ref.name});
  if (not name.empty() and not valid_ref_name(name, ref.flags & PM_UPPER))
    return s::unexpected(ShellError{ErrorKind::ExecError, "invalid variable name: " + name});
  ref.value = s::move(name);
  ref.flags = (ref.flags
               & ~(PM_DEFAULTED | PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH))
            | PM_NAMEREF;
  return bind_ref(ref);
}

optref<Param> ParamTable::lookup(strv name) noexcept {
  auto p = lookup_noget(name);
  if (p) refresh(p->get());
  return p;
}

optref<Param> ParamTable::lookup_noget(strv name) noexcept {
  auto p = lookup_raw(name);
  if (p and (p->get().flags & PM_AUTOLOAD) and autoload_hook) {
    // zsh's getparamnode: the module comes in, then the parameter it made
    // (named as the mark is, for a named reference to it: a copy, as
    // loading the module replaces the mark).
    str module = p->get().scalar();
    str pname  = p->get().name;
    autoload_hook(pname, module, p->get().flags & PM_AUTOALL);
    // A module that didn't load leaves the mark, which reads as its
    // module's name; one that came and took it away is an error (the
    // hook reports it).
    p = lookup_raw(name);
    if (not p) ++lookup_failures;
  }
  return p;
}

// Refreshing a special parameter changes only its cached value, so the
// const lookup may do it too.
optref<const Param> ParamTable::lookup(strv name) const noexcept {
  if (auto p = const_cast<ParamTable*>(this)->lookup(name)) return s::cref(p->get());
  return s::nullopt;
}

optref<Param> ParamTable::lookup_local(strv name) noexcept {
  if (mScopes.empty()) return s::nullopt;
  for (int i = current_scope(); i >= local_scope(); --i) {
    auto& scope = mScopes[static_cast<s::size_t>(i)];
    if (auto it = scope.find(str(name)); it != scope.end()) return s::ref(it->second);
  }
  return s::nullopt;
}

bool ParamTable::in_current_scope(const Param& p) const noexcept {
  if (mScopes.empty()) return false;
  auto it = mScopes.back().find(p.name);
  return it != mScopes.back().end() and &it->second == &p;
}

bool ParamTable::in_prefix_scope(const Param& p) const noexcept {
  for (int i : mPrefixScopes) {
    const auto& scope = mScopes[static_cast<s::size_t>(i)];
    if (auto it = scope.find(p.name); it != scope.end() and &it->second == &p) return true;
  }
  return false;
}

int ParamTable::local_scope() const noexcept {
  int i = current_scope();
  for (auto it = mPrefixScopes.rbegin(); it != mPrefixScopes.rend() and *it == i; ++it) --i;
  return i;
}

Param& ParamTable::assign(
    str name, ParamValue value, s::uint32_t flags) {
  LocaleFlush flush{*this};
  note_assigned(name);
  if (mScopes.empty()) mScopes.emplace_back();
  auto& scope = mCapture ? *mCapture : mScopes.back();
  auto& p = scope[name];
  p.name  = name;
  p.value = s::move(value);
  p.flags = flags ? flags : PM_SCALAR;
  p.scope = mCapture ? 0 : current_scope();
  return p;
}

// A failure zsh reports with zwarn, or not at all: the assignment fails
// but the command line goes on.
static ShellError quiet_error(str msg = {}) {
  return ShellError{ErrorKind::Warning, s::move(msg)};
}

Result<ParamTable::Assigned> ParamTable::assign_lookup(strv name, bool get) {
  auto ref = lookup_ref(name);
  if (ref and (ref->get().flags & PM_NAMEREF) and mNoRefs == 0) {
    Target t = assign_target(name);
    if (t.lost) return s::unexpected(quiet_error());
    if (t.param) refresh(*t.param);
    return Assigned{t.param ? optref<Param>{*t.param} : s::nullopt, s::move(t.name)};
  }
  // Not a reference: as lookup() (a module's mark brings its module in).
  if (ref and (ref->get().flags & PM_AUTOLOAD)) return Assigned{lookup(name), str(name)};
  if (ref and get) refresh(ref->get());
  else if (ref) sync_tie(ref->get());
  return Assigned{ref, str(name)};
}

static ShellError hidden_error(const Param& p) {
  return ShellError{ErrorKind::ExecError, "can't change type of hidden variable: " + p.name};
}

void ParamTable::warn_assign(strv name, const char* kind, bool nested) {
  // (One that is unset is made anew where it is: zsh's createparam.)
  auto found = lookup_raw(name);
  const Param* p = found ? &found->get() : nullptr;
  bool created = not p or not (p->is_set() or (p->flags & PM_SPECIAL));
  if (created) {
    if (not opts->get(OPT_WARNCREATEGLOBAL) or (p and p->scope != 0)) return;
  } else {
    if (not nested or not opts->get(OPT_WARNNESTEDVAR) or p->scope >= local_scope()) return;
  }
  if ((p and (p->flags & PM_SPECIAL)) or not warn_hook) return;
  warn_hook(name, kind, created);
}

// Under RESTRICTED: the parameters zsh marks PM_RESTRICTED (its specials
// and restrictparam's rparams) can't be set, made local or unset.
static bool restricted_name(strv name) noexcept {
  static constexpr strv names[] = {
      "PATH", "path", "MODULE_PATH", "module_path", "GID", "EGID", "UID", "EUID",
      "USERNAME", "HISTSIZE", "SAVEHIST", "IFS", "SHELL", "HISTFILE", "LD_LIBRARY_PATH",
      "LD_AOUT_LIBRARY_PATH", "LD_PRELOAD", "LD_AOUT_PRELOAD"};
  return s::find(s::begin(names), s::end(names), name) != s::end(names);
}

opt<ShellError> ParamTable::restricted(strv name) const {
  if (not opts or not opts->get(OPT_RESTRICTED) or not restricted_name(name)) return s::nullopt;
  return ShellError{ErrorKind::ExecError, str(name) + ": restricted"};
}

Result<void> ParamTable::set_scalar(
    strv as_named, str value, bool append) {
  LocaleFlush flush{*this};
  // (No getter: the value is replaced, and `+=` reads it below.)
  auto found = assign_lookup(as_named, false);
  if (not found) return s::unexpected(found.error());
  str name = s::move(found->name);
  if (auto e = restricted(name)) return s::unexpected(*e);
  note_assigned(name);
  if (auto b = private_blocker(name)) return s::unexpected(private_error(name, as_named, b));
  if (auto existing = found->param) {
    Param& p = existing->get();
    // A placeholder reference (or, under NoRefs, any) refers to the name.
    if (p.flags & PM_NAMEREF) return set_ref(p, append ? p.refname() + value : s::move(value));
    // An array or association a named reference reaches past a local
    // that hides it can't become a scalar (zsh's resetparam).
    if ((p.is_array() or p.is_hash()) and not append and not (p.flags & (PM_SPECIAL | PM_TIED))
        and not p.handlers and hidden(p))
      return s::unexpected(hidden_error(p));
    if (p.is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "read-only variable: " + str(name)});
    // Under KSH_ARRAYS the name alone is the first element: an array keeps
    // its type, the value (or `+=` onto) its element 0; an association
    // takes no scalar (zsh's assignsparam and setstrvalue).
    if (opts and opts->get(OPT_KSH_ARRAYS) and (p.is_array() or p.is_hash())) {
      if (p.is_hash())
        return s::unexpected(ShellError{ErrorKind::ExecError,
            str(name) + ": attempt to set associative array to scalar"});
      return set_slice(name, 1, 1, {s::move(value)}, append, false, opts->multibyte());
    }
    // A special or tied array takes it as its one element ($dirstack=x,
    // `path=` is `path=('')`; zsh's assignsparam keeps their type).
    // A private one keeps its type as a special does.
    if (p.is_array() and (p.flags & (PM_SPECIAL | PM_TIED | PM_PRIVATE)) and not p.handlers
        and not append)
      return set_array(name, {s::move(value)});
    // A table with handlers of its own ($aliases, $options …), or a
    // private one, takes no scalar (zsh's setstrvalue on a special hash).
    if (p.is_hash() and (p.handlers or (p.flags & PM_PRIVATE)))
      return s::unexpected(ShellError{ErrorKind::ExecError,
          str(name) + ": attempt to set slice of associative array"});
    if (p.handlers and not p.handlers->set_scalar) {
      // A special array takes it as its one element ($dirstack=x).
      if ((p.flags & PM_SPECIAL) and p.is_array() and p.handlers->set_array) {
        p.handlers->set_array({s::move(value)});
        return {};
      }
      // A module's parameter that isn't special (zsh/example's) is a plain
      // one once a value of another type is assigned, as zsh replaces it.
      if (not (p.flags & PM_SPECIAL)) p.handlers.reset();
    }
    // A special's value comes through its getter even while this name is
    // unset: the names of a shared prompt string read one string.
    if (append)
      value = (p.handlers and p.handlers->get_scalar ? p.handlers->get_scalar() : p.scalar())
            + value;
    // An array or association becomes a new scalar: -h goes (zsh's
    // assignsparam makes it anew).
    if ((p.is_array() or p.is_hash()) and not (p.flags & (PM_SPECIAL | PM_TIED | PM_PRIVATE))
        and not append)
      p.flags &= ~PM_HIDE;
    // ALL_EXPORT exports what is assigned (zsh's assignstrvalue).
    if (all_export() and not p.is_array() and not p.is_hash()) p.flags |= PM_EXPORTED;
    p.flags &= ~PM_NO_ENV;
    if (p.handlers and p.handlers->set_scalar) {
      // A special that was unset is set again (zsh's assignsparam).
      if (p.flags & PM_SPECIAL) p.flags &= ~PM_UNSET;
      p.handlers->set_scalar(s::move(value));   // read back when next looked up
      return {};
    }
    // typeset -L/-R/-Z with no width take the length of the first value
    // assigned whole (zsh's assignstrvalue; not `+=`).
    if ((p.flags & PM_PADDED) and p.width == 0 and not append)
      p.width = static_cast<int>(value.size());
    p.set(s::move(value));
    if (p.is_scalar() and tracks_named_dir(p)) named_dir_hook(p, &s::get<str>(p.value));
    return {};
  }
  if (mScopes.empty()) mScopes.emplace_back();
  auto& p = mScopes.front()[str(name)];
  p.name  = name;
  p.flags = PM_SCALAR | new_flags();
  p.scope = 0;
  p.set(s::move(value));
  if (tracks_named_dir(p)) named_dir_hook(p, &s::get<str>(p.value));
  return {};
}

Result<void> ParamTable::set_slice(
    strv name, s::int64_t first, s::int64_t last, vec<str> value, bool append,
    bool array, bool multibyte) {
  // Through a named reference: its parameter, named as it is in the
  // messages.  (The assignments below go through the reference again.)
  auto found = assign_lookup(name);
  if (not found) return s::unexpected(found.error());
  str  tname = s::move(found->name);
  auto p = found->param;
  if (p and (p->get().flags & PM_NAMEREF))
    return s::unexpected(quiet_error(str(name) + ": can't change type of a named reference"));
  if (auto b = private_blocker(tname)) return s::unexpected(private_error(tname, name, b));
  auto error = [](str msg) {
    return s::unexpected(ShellError{ErrorKind::ExecError, s::move(msg)});
  };
  if (p and p->get().is_readonly()) return error("read-only variable: " + tname);
  auto bad_range = [&] { return error(tname + ": assignment to invalid subscript range"); };
  // zsh keeps subscripts in an int, so larger ones wrap around.
  auto wrap32 = [](s::int64_t i) {
    return static_cast<s::int64_t>(static_cast<s::int32_t>(static_cast<s::uint32_t>(i)));
  };
  first = wrap32(first);
  last  = wrap32(last);
  if (first == 0 and last == 0) return bad_range();
  // A range may start at 0, which is 1.
  if (first == 0) first = 1;
  // An unset special scalar ($RPS1, or $PS1 after unset) is still a
  // string, empty or its getter's value: the subscript picks characters.
  bool scalar = p and (p->get().is_declared() or p->get().scalar_special())
            and not p->get().is_array() and not p->get().is_hash();
  if (scalar and array) return error(tname + ": attempt to assign array value to non-array");
  str text;
  vec<str> arr;
  if (scalar) {
    const Param& sp = p->get();
    text = sp.handlers and sp.handlers->get_scalar ? sp.handlers->get_scalar() : sp.scalar();
  } else if (p and p->get().is_array()) {
    // Moved out and set again below, so one element costs no copy.
    arr = p->get().handlers ? p->get().array() : p->get().take_array();
  }
  s::int64_t written_last = last;
  // A scalar's length is counted only for a negative index.
  if (first < 0 or last < 0) {
    s::size_t n = not scalar ? arr.size() : multibyte ? code_point_count(text) : text.size();
    auto size = static_cast<s::int64_t>(n);
    if (first < 0) first = s::max<s::int64_t>(first + size + 1, 1);
    if (last < 0) last += size + 1;
  }
  // first … last are replaced (an append places its value below).
  s::int64_t at  = first - 1;
  s::int64_t end = last;
  if (scalar) {
    // Byte offsets of characters, past the end at the end.
    auto offset = [&](s::int64_t n) {
      auto k = static_cast<s::size_t>(n);
      return multibyte ? code_point_offset(text, k) : s::min(k, text.size());
    };
    // `+=` goes in by the range's end alone, as zsh's assignsparam moves
    // it (ASSPM_AUGMENT): after character N for an end N > 0, else after
    // N + size + 1 characters; one 0 there takes the first character's
    // place, one below 0 goes in front.
    if (append) {
      auto n = static_cast<s::int64_t>(multibyte ? code_point_count(text) : text.size());
      s::int64_t from = written_last > 0 ? written_last : written_last + n + 1;
      at  = s::max<s::int64_t>(from, 0);
      end = from == 0 and written_last <= 0 ? 1 : at;
    }
    str joined;
    for (const auto& w : value) joined += w;
    // What comes before the start, the value, and what comes after the
    // end, as zsh's setstrvalue joins them: a reversed range's end is
    // before its start, and what lies between is there twice
    // (`x=abcd; x[3,1]=X` gives abXbcd).
    s::size_t b = offset(at), f = offset(s::max<s::int64_t>(end, 0));
    if (f >= b) text.replace(b, f - b, joined);
    else        text = text.substr(0, b) + joined + text.substr(f);
    // (A part assigned gives typeset -L/-R/-Z no width: zsh's
    // assignstrvalue sets one only for the whole value.)
    int width = p->get().width;
    auto r = set_scalar(name, s::move(text));
    if (auto q = lookup(name)) q->get().width = width;
    return r;
  }
  end = s::max(end, at);
  // The array goes back as it was when the assignment fails.
  auto restore = [&] {
    if (p and p->get().is_array() and not p->get().handlers) p->get().set(s::move(arr));
    return bad_range();
  };
  auto size = static_cast<s::int64_t>(arr.size());
  if (append and array) {
    // An array added to a range goes in by the range's end alone, as zsh's
    // assignaparam moves it (ASSPM_AUGMENT) before setarrvalue reads it:
    // after element N for an end N > 0, else from N + size, which counts
    // from the end again when negative (`a[-1,-3]+=(x)` goes after 2,
    // `a[1,-5]+=(x)` replaces all four).
    end = written_last > 0 ? written_last - 1 : written_last + size;
    at  = written_last > 0 ? written_last : end + 1;
    if (at < 0) at = s::max<s::int64_t>(at + size, 0);
    if (end < 0) end = s::max<s::int64_t>(end + size + 1, 0);
    end = s::max(end, at);
  } else if (append) {
    // A word added to a range goes by the range's end alone, as zsh's
    // assignsparam moves it (ASSPM_AUGMENT): the element before an end
    // N > 0, else the one N counts from the end (none, before the first),
    // made that element and the word, put back over [N - 1, N) or what
    // N counts from the end (`a[3,1]+=x` gives `ax b c d`, `a[1,0]+=x`
    // `ax a b c d`, `a[3,-6]+=x` `x a b c d`).
    s::int64_t from = written_last > 0 ? written_last - 1 : written_last;
    s::int64_t k = from < 0 ? from + size : from;
    str word = k >= 0 and k < size ? arr[static_cast<s::size_t>(k)] : str{};
    word += value.empty() ? str{} : value[0];
    value = {s::move(word)};
    at  = from < 0 ? s::max<s::int64_t>(from + size, 0) : from;
    end = written_last < 0 ? s::max<s::int64_t>(written_last + size + 1, 0) : written_last;
    end = s::max(end, at);
  }
  // Growing past 2^28 elements would take gigabytes; zsh would try.
  constexpr s::int64_t MAX_GROWTH = s::int64_t{1} << 28;
  if (s::max(at, end) > size and s::max(at, end) > MAX_GROWTH) return restore();
  try {
    if (at > size) arr.resize(static_cast<s::size_t>(at));
    auto from = static_cast<s::size_t>(at);
    auto to   = static_cast<s::size_t>(
        s::clamp<s::int64_t>(end, at, static_cast<s::int64_t>(arr.size())));
    if (value.size() == 1 and to == from + 1) {
      arr[from] = s::move(value[0]);
    } else {
      arr.erase(arr.begin() + static_cast<s::ptrdiff_t>(from),
                arr.begin() + static_cast<s::ptrdiff_t>(to));
      arr.insert(arr.begin() + static_cast<s::ptrdiff_t>(from),
                 s::make_move_iterator(value.begin()), s::make_move_iterator(value.end()));
    }
  } catch (const s::exception&) {   // length_error, bad_alloc
    return restore();
  }
  return set_array(name, s::move(arr));
}

Result<void> ParamTable::set_array(
    strv as_named, vec<str> words, bool append, bool unique) {
  LocaleFlush flush{*this};
  str name(as_named);
  // Through a named reference: the parameter it stands for (one a local
  // hides keeps its type), or the name to create.  A placeholder takes no
  // array.
  bool via_ref = false;
  optref<Param> target;
  auto ref = lookup_ref(name);
  if (ref and (ref->get().flags & PM_NAMEREF)) {
    auto found = assign_lookup(name);
    if (not found) return s::unexpected(found.error());
    name   = s::move(found->name);
    target = found->param;
    if (target and (target->get().flags & PM_NAMEREF))
      return s::unexpected(quiet_error(str(as_named) + ": can't change type of a named reference"));
    const Param* t = target ? &target->get() : nullptr;
    if (t and t->is_declared() and not t->is_array() and not t->is_hash()
        and not (t->flags & (PM_SPECIAL | PM_TIED)) and hidden(*t))
      return s::unexpected(hidden_error(*t));
    via_ref = true;
  }
  auto existing_param = [&] { return via_ref ? target : lookup_noget(name); };
  if (auto b = private_blocker(name)) return s::unexpected(private_error(name, as_named, b));
  // A module's mark: the module comes in once.  One that came without the
  // parameter is the error, and nothing is assigned; a mark whose module
  // didn't load is replaced by the array, as zsh's.  (What lookup_raw
  // finds: `ref`, no reference.)
  if (auto raw = via_ref ? optref<Param>{} : ref; raw and (raw->get().flags & PM_AUTOLOAD)) {
    auto failures = lookup_failures;
    (void)lookup_noget(name);
    if (lookup_failures != failures) return {};
    if (auto mark = lookup_raw(name); mark and (mark->get().flags & PM_AUTOLOAD)
                                      and not mScopes.empty())
      mScopes.front().erase(str(name));
  }
  // As setarrvalue: read-only first, then the type.  The value isn't
  // made (a special's getter: $commands would fill the whole hash) unless
  // `+=` needs it.
  if (auto existing = existing_param()) {
    if (existing->get().is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "read-only variable: " + str(name)});
    if (existing->get().scalar_special())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          str(name) + ": attempt to assign array value to non-array"});
  }
  if (auto e = restricted(name)) return s::unexpected(*e);
  note_assigned(name);
  // The array of a tie gives its scalar a value: in the environment now.
  if (auto t = mTies.find(name); t != mTies.end())
    if (auto q = lookup_raw(t->second)) q->get().flags &= ~PM_NO_ENV;
  if (auto existing = existing_param()) {
    Param& p = existing->get();
    if (append) refresh(p);
    // A module's parameter that isn't special and can't take an array is
    // replaced by one (zsh/example's $exstr, $exint).
    if (p.handlers and not p.handlers->set_array and not p.handlers->set_hash
        and not (p.flags & PM_SPECIAL) and not p.is_hash())
      p.handlers.reset();
    if (p.handlers and p.handlers->set_array) {
      if (append) {
        auto old = p.array();
        old.insert(old.end(), words.begin(), words.end());
        words = s::move(old);
      }
      if (p.flags & PM_SPECIAL) p.flags &= ~PM_UNSET;
      p.handlers->set_array(s::move(words));
      return {};
    }
    if (p.is_hash()) {
      if (words.size() % 2 != 0)
        return s::unexpected(ShellError{ErrorKind::ExecError,
            "bad set of key/value pairs for associative array"});
      // A special one (zsh/parameter's $functions …) takes the pairs itself.
      if (p.handlers and p.handlers->set_hash) {
        umap<str, str> map;
        // `+=` sets just the new pairs where the table takes one at a time
        // ($options would otherwise write back every option); else it
        // adds to what the table has.
        if (append and p.handlers->set_elem) {
          for (s::size_t i = 0; i < words.size(); i += 2)
            p.handlers->set_elem(words[i], s::move(words[i + 1]));
          return {};
        }
        if (append and p.handlers->get_hash) map = p.handlers->get_hash();
        for (s::size_t i = 0; i < words.size(); i += 2) map[words[i]] = s::move(words[i + 1]);
        p.handlers->set_hash(s::move(map));
        return {};
      }
      auto map = append ? p.hash() : umap<str, str>{};
      for (s::size_t i = 0; i < words.size(); i += 2)
        map[words[i]] = s::move(words[i + 1]);
      p.set(s::move(map));
      return {};
    }
    // A scalar becomes a new array (zsh's assignaparam): of its
    // attributes only -U stays.
    if (not p.is_array() and not (p.flags & (PM_SPECIAL | PM_TIED))) {
      p.flags &= ~(PM_UPPER | PM_LOWER | PM_PADDED | PM_TAGGED | PM_HIDEVAL | PM_EXPORTED
                   | PM_HIDE);
      p.width = 0;
    }
    if (append) {
      auto old = p.is_array() ? p.array()
               : (p.is_declared() ? vec<str>{p.scalar()}
                             : vec<str>{});
      old.insert(old.end(), s::make_move_iterator(words.begin()),
                 s::make_move_iterator(words.end()));
      words = s::move(old);
    }
    // typeset -U: only the first of each value is kept.
    if ((p.flags & PM_UNIQUE) and unique) {
      vec<str> kept;
      for (auto& w : words)
        if (s::find(kept.begin(), kept.end(), w) == kept.end()) kept.push_back(s::move(w));
      words = s::move(kept);
    }
    p.set(s::move(words));
    return {};
  }
  if (mScopes.empty()) mScopes.emplace_back();
  auto& p = mScopes.front()[str(name)];
  p.name  = name;
  p.flags = PM_ARRAY | new_flags();
  p.scope = 0;
  p.set(s::move(words));
  return {};
}

Param& ParamTable::declare_local(str name, s::uint32_t flags) {
  if (mScopes.empty()) mScopes.emplace_back();
  auto& scope = mScopes[static_cast<s::size_t>(local_scope())];
  auto& p = scope[name];
  p.name  = name;
  p.flags = flags;
  p.scope = local_scope();
  // Noted once the local hides the parameter: the locale's environment
  // has it no more (zsh's createparam runs delenv before the setter).
  note_assigned(name);
  return p;
}

Result<void> ParamTable::unset_element(strv name, const str& key) {
  auto existing = lookup_raw(name);
  if (not existing) return {};
  Param& p = existing->get();
  // A special's read-only key ($langinfo's): the key is what is named.
  if (p.handlers and p.handlers->readonly_elem and p.handlers->readonly_elem(key))
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + key});
  if (p.is_readonly() and not (p.handlers and p.handlers->unset_elem))
    return s::unexpected(ShellError{ErrorKind::ExecError,
        "read-only variable: " + str(name)});
  if (p.handlers and p.handlers->unset_elem) {
    p.handlers->unset_elem(key);
    return {};
  }
  if (not p.is_hash())
    return s::unexpected(ShellError{ErrorKind::ExecError,
        str(name) + ": invalid element for unset"});
  if (auto* h = s::get_if<umap<str, str>>(&p.value)) h->erase(key);
  return {};
}

Result<void> ParamTable::unset(strv name, bool ref) {
  LocaleFlush flush{*this};
  // A named reference unsets the parameter it stands for, wherever it is
  // (nothing for a placeholder or a name not defined); -n the reference.
  if (auto r = lookup_ref(name); r and (r->get().flags & PM_NAMEREF) and not ref
                                 and mNoRefs == 0) {
    auto t = resolve_ref(r->get());
    if (not t or (t->get().flags & PM_NAMEREF)) return {};
    return unset_param(t->get());
  }
  note_assigned(name);
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto& scope = mScopes[static_cast<s::size_t>(i)];
    auto it = scope.find(str(name));
    if (it == scope.end()) continue;
    if (hidden_private(it->second, i, local_scope())) continue;
    return unset_at(i, it);
  }
  return {};
}

Result<void> ParamTable::unset_param(Param& p) {
  LocaleFlush flush{*this};
  int i = scope_of(p);
  if (i < 0) return {};
  note_assigned(p.name);
  auto& scope = mScopes[static_cast<s::size_t>(i)];
  return unset_at(i, scope.find(p.name));
}

Result<void> ParamTable::unset_at(int i, HashTable<Param>::iterator it) {
  auto& scope = mScopes[static_cast<s::size_t>(i)];
  str name = it->first;
  if (auto e = restricted(name)) return s::unexpected(*e);
  if (it->second.is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError,
        ((it->second.flags & PM_NAMEREF) ? "read-only reference: " : "read-only variable: ")
            + name});
  // One side of a tie: a read-only other side refuses it (zsh unsets
  // both).  A special's pair stays, unset; a user's tie (typeset -T)
  // ends, both names gone, as zsh's.
  if (it->second.flags & PM_TIED) {
    // (The other side in this scope or below: not a local hiding it.)
    auto partner = mTies.find(name);
    optref<Param> other;
    for (int j = partner != mTies.end() ? i : -1; j >= 0 and not other; --j) {
      auto& sc = mScopes[static_cast<s::size_t>(j)];
      if (auto o = sc.find(partner->second); o != sc.end() and (o->second.flags & PM_TIED))
        other = o->second;
    }
    if (other and (other->get().flags & PM_TIED)) {
      // (PermissionDenied: zsh's error comes from the other side's
      // unset, which leaves unset's status 0.)
      if (other->get().is_readonly())
        return s::unexpected(ShellError{ErrorKind::PermissionDenied,
            "read-only variable: " + partner->second});
      if (not (it->second.flags & PM_SPECIAL) and not (other->get().flags & PM_SPECIAL)) {
        str pname = partner->second;
        mTies.erase(pname);
        mTies.erase(name);
        note_assigned(pname);
        // A global goes; a local stays, unset, as any local does (zsh's
        // unsetparam_pm), so assigning it later doesn't reach outside.
        auto drop = [](HashTable<Param>& sc, HashTable<Param>::iterator o, s::size_t level) {
          if (level == 0) {
            sc.erase(o);
            return;
          }
          o->second.handlers.reset();
          o->second.value = str{};
          o->second.flags = PM_SCALAR | PM_UNSET
                          | (o->second.flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE | PM_ZSH_SPECIAL));
        };
        for (s::size_t j = 0; j < mScopes.size(); ++j) {
          auto& sc = mScopes[j];
          if (auto o = sc.find(pname); o != sc.end() and &o->second == &other->get()) {
            drop(sc, o, j);
            break;
          }
        }
        drop(scope, it, static_cast<s::size_t>(i));
        return {};
      }
    }
  }
  // A special parameter that stays set ($PREFIX in a completion
  // function) says what unsetting it means.
  if (it->second.handlers and it->second.handlers->unset_fn) {
    it->second.handlers->unset_fn();
    return {};
  }
  if (it->second.is_scalar() and not it->second.handlers and tracks_named_dir(it->second))
    named_dir_hook(it->second, nullptr);
  // A special stored as a plain value (the prompt strings) stays one,
  // unset (zsh keeps the node of a special that isn't PM_REMOVABLE).
  bool keep = (it->second.flags & PM_SPECIAL) and not it->second.handlers;
  if (i == 0 and not keep) {
    // A module's array (zsh/parameter's $dirstack) is emptied through its
    // setter first, as zsh's stdunsetfn does.
    if ((it->second.flags & PM_HIDE) and it->second.handlers and it->second.handlers->set_array)
      it->second.handlers->set_array({});
    scope.erase(it);
  } else if (i == 0) {
    it->second.flags &= ~PM_DECLARED;
    // Unsetting it again changes nothing (the string it may share).
    if (not it->second.is_set()) return {};
    // The array of a tie stays an array (its scalar follows it unset),
    // so assigning it makes the pair again.
    if (it->second.flags & PM_TIED) {
      it->second.value = vec<str>{};
      it->second.flags |= PM_UNSET;
      return {};
    }
    it->second.value = str{};
    it->second.flags = (it->second.flags & ~(PM_ARRAY | PM_HASH)) | PM_UNSET;
  } else {
    // A local stays local, so the outer parameter doesn't show through.
    // A module's parameter made in this scope (a ztie'd hash) lets go of
    // its handlers, as zsh's unset function unties it; a special's local
    // keeps them, to put the special's value back.
    if (it->second.handlers and not it->second.restore) it->second.handlers.reset();
    it->second.value = str{};
    it->second.flags = PM_SCALAR | PM_UNSET
                     | (it->second.flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE | PM_ZSH_SPECIAL));
  }
  return {};
}

void ParamTable::put_global(Param p) {
  LocaleFlush flush{*this};
  if (mScopes.empty()) mScopes.emplace_back();
  note_assigned(p.name);
  p.scope = 0;
  str name = p.name;
  mScopes.front()[name] = s::move(p);
}

opt<Param> ParamTable::take_global(strv name) {
  LocaleFlush flush{*this};
  if (mScopes.empty()) return s::nullopt;
  auto& scope = mScopes.front();
  auto it = scope.find(str(name));
  if (it == scope.end()) return s::nullopt;
  note_assigned(name);
  Param p = s::move(it->second);
  scope.erase(it);
  return p;
}

Param* ParamTable::tied_array(const str& array, bool special, int scope) noexcept {
  // A special's array is found as a name is, past a local made with -h
  // (`local -h fpath` hides it from $FPATH); a user's tie (typeset -T) is
  // to the array of its own scope, which a later local doesn't replace,
  // or of the nearest scope outside it (`typeset +x -T` of a local makes
  // a global array).
  if (not special) {
    if (scope < 0 or scope >= static_cast<int>(mScopes.size())) return nullptr;
    for (int i = scope; i >= 0; --i) {
      auto& sc = mScopes[static_cast<s::size_t>(i)];
      if (auto it = sc.find(array); it != sc.end()) return &it->second;
    }
    return nullptr;
  }
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto& sc = mScopes[static_cast<s::size_t>(i)];
    auto it = sc.find(array);
    if (it == sc.end() or (i > 0 and (it->second.flags & PM_HIDE))) continue;
    if (hidden_private(it->second, i, local_scope())) continue;
    return &it->second;
  }
  return nullptr;
}

void ParamTable::tie(Param& scalar, str array, char sep) {
  bool special = scalar.flags & PM_SPECIAL;
  int  scope   = scalar.scope;
  auto find = [this, array, special, scope] { return tied_array(array, special, scope); };
  scalar.handlers = s::make_unique<ParamHandlers>();
  scalar.handlers->tie_sep = sep;
  scalar.handlers->get_scalar = [find, sep] {
    str out;
    Param* a = find();
    if (not a or not a->is_set()) return out;
    refresh(*a);
    auto ws = a->array();
    for (s::size_t i = 0; i < ws.size(); ++i) {
      if (i) out += sep;
      out += ws[i];
    }
    return out;
  };
  scalar.handlers->set_scalar = [this, find, array, sep, name = scalar.name](str text) {
    // (An empty value is one empty element, as zsh's colonsplit makes it:
    // `PATH=` leaves $#path 1.)
    vec<str> ws;
    for (s::size_t b = 0;;) {
      s::size_t e = text.find(sep, b);
      ws.push_back(text.substr(b, e == str::npos ? str::npos : e - b));
      if (e == str::npos) break;
      b = e + 1;
    }
    // A scalar made -U keeps the words unique (zsh's colonarrsetfn).
    if (auto sp = lookup_raw(name); sp and (sp->get().flags & PM_UNIQUE)) {
      vec<str> kept;
      for (auto& w : ws)
        if (s::find(kept.begin(), kept.end(), w) == kept.end()) kept.push_back(s::move(w));
      ws = s::move(kept);
    }
    // The array a plain name finds is set as any array; one a hiding local
    // shadows, or a read-only one, is set where it is (zsh's colonarrsetfn
    // and tiedarrsetfn write the array's storage, whatever its flags).
    // The array's -U doesn't apply: they read the scalar's.
    Param* a = find();
    auto seen = lookup_raw(array);
    if (not a or (seen and &seen->get() == a and not a->is_readonly())) {
      (void)set_array(array, s::move(ws), false, false);
      return;
    }
    note_assigned(array);
    a->set(s::move(ws));
    a->flags &= ~PM_UNSET;
  };
  // Unsetting a special's scalar unsets its array: the next assignment to
  // either makes the pair again.  (unset() ends a user's tie itself.)
  scalar.handlers->unset_fn = [find] {
    if (Param* a = find()) {
      a->value = vec<str>{};
      a->flags |= PM_UNSET;
    }
  };
  scalar.handlers->tied_set = [find] {
    Param* a = find();
    return a and a->is_set();
  };
  scalar.flags = (scalar.flags & ~(PM_UNSET | PM_ARRAY | PM_HASH | PM_INTEGER | PM_FLOAT))
               | PM_SCALAR | PM_TIED;
  scalar.value = scalar.handlers->get_scalar();
  if (Param* a = find()) a->flags |= PM_TIED;
  // (A local tie keeps the entries of the pair it replaces for its end.)
  if (scope > 0)
    for (const str& n : {scalar.name, array})
      if (auto t = mTies.find(n); t != mTies.end())
        mTieShadows.emplace_back(scope, n, t->second);
  mTies[scalar.name] = array;
  mTies[array]       = scalar.name;
}

void ParamTable::tie_names(const str& scalar, const str& array) {
  for (const str* n : {&scalar, &array})
    if (auto p = lookup_raw(*n)) p->get().flags |= PM_TIED;
  mTies[scalar] = array;
  mTies[array]  = scalar;
}

Result<void> ParamTable::untie(Param& p) {
  // The other side is the one of p's scope or below (zsh's unsetparam_pm
  // walks its old chain to the tie's level), not a local hiding it.
  auto partner = mTies.find(p.name);
  Param* other = nullptr;
  for (int i = partner != mTies.end() ? scope_of(p) : -1; i >= 0 and not other; --i) {
    auto& sc = mScopes[static_cast<s::size_t>(i)];
    if (auto it = sc.find(partner->second); it != sc.end() and (it->second.flags & PM_TIED))
      other = &it->second;
  }
  if (other and other->is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + other->name});
  if (partner != mTies.end()) {
    mTies.erase(partner->second);
    mTies.erase(p.name);
  }
  p.flags &= ~PM_TIED;
  p.handlers.reset();
  if (not other) return {};
  other->flags &= ~PM_TIED;
  other->handlers.reset();
  return unset_param(*other);
}

// mScopes[0] is the global scope and is never popped.
void ParamTable::push_scope(bool prefix) {
  if (mScopes.empty()) mScopes.emplace_back();
  mScopes.emplace_back();
  ++mHistGen;
  if (prefix) mPrefixScopes.push_back(current_scope());
}

void ParamTable::pop_scope() {
  if (mScopes.size() <= 1) return;
  ++mHistGen;
  auto put_back = [](const str& name, const Param& p) {
    if (p.handlers->set_raw)
      p.handlers->set_raw(*p.restore);
    else if (auto* a = s::get_if<vec<str>>(&*p.restore); a and p.handlers->set_array)
      p.handlers->set_array(*a);
    else if (p.handlers->set_scalar)
      p.handlers->set_scalar(
          Param{name, *p.restore, p.flags & ~PM_UNSET, 0, {}, {}, {}, {}}.scalar());
  };
  // A tied special's value goes back once the scope is gone, below, so
  // its handler finds the outer array (`typeset -T PATH path` in a
  // function makes both local).
  for (auto& [name, p] : mScopes.back()) {
    if ((p.flags & PM_PRIVATE) and mPrivates > 0) --mPrivates;
    if (p.restore and p.handlers and not mTies.contains(name)) put_back(name, p);
  }
  // The writers of this scope go with it (the innermost then decides).
  if (mPrivates == 0) {
    mEnvOwner.clear();
  } else {
    int popped = current_scope();
    s::erase_if(mEnvOwner, [popped](const auto& e) { return e.second >= popped; });
  }
  if (mScopes.back().contains("PATH") or mScopes.back().contains("path"))
    note_assigned("PATH");
  bool prefix = not mPrefixScopes.empty() and mPrefixScopes.back() == current_scope();
  if (prefix) mPrefixScopes.pop_back();
  // A local named directory goes with its scope; the parameter it hid
  // puts its own back (zsh's unsetparam_pm).
  vec<str> named;
  if (named_dir_hook)
    for (auto& [name, p] : mScopes.back())
      if ((p.flags & PM_NAMEDDIR) and p.is_scalar() and not p.handlers) {
        named_dir_hook(p, nullptr);
        named.push_back(name);
      }
  auto gone = s::move(mScopes.back());
  mScopes.pop_back();
  // What was assigned in place is put back (zsh's restore_params).
  if (prefix and not mPrefixRestores.empty()) restore_prefix(static_cast<int>(mScopes.size()));
  // What a prefix assignment hid is assigned back (zsh's restore_params):
  // the last write of its name.
  if (prefix and mPrivates > 0)
    for (const auto& [name, p] : gone) note_env_owner(name);
  // A local of $LANG or an $LC_*: its setter runs with the value restored
  // (zsh's scanendscope, with the local gone from the environment), then
  // endparamscope's step.  Not for a hidden one (locale_setter): a
  // function's local by its own flags, a prefix assignment's by what it
  // restores.
  flush_locale();
  bool locale = false;
  for (strv v : gone.empty() ? s::span<const strv>{} : locale_variables()) {
    auto it = gone.find(str(v));
    if (it == gone.end()) continue;
    if (prefix ? not locale_setter(v) : not (it->second.flags & PM_ZSH_SPECIAL)) continue;
    snapshot_locale_environment();
    for (s::size_t k = 0; k < LOCALE_VARIABLES; ++k)
      if (locale_variables()[k] == v) mLocaleEnv[k].reset();
    locale_assigned(*this, v);
    locale = true;
  }
  if (locale) locale_scope_ended(*this);
  for (auto& [name, p] : gone)
    if (p.restore and p.handlers and mTies.contains(name)) put_back(name, p);
  // A user's tie of a local scalar to an outer array (`typeset +x -T` in
  // a function) ends with the scalar, the array unset (zsh's unsetfn); not
  // a tie to a local array of the scope (`local -T Y x`).
  int popped = static_cast<int>(mScopes.size());
  for (auto& [name, p] : gone) {
    if ((p.flags & (PM_TIED | PM_SPECIAL)) != PM_TIED or not p.is_scalar()) continue;
    auto t = mTies.find(name);
    if (t == mTies.end()) continue;
    if (auto g = gone.find(t->second); g != gone.end() and (g->second.flags & PM_TIED)) continue;
    auto outer = lookup_raw(name);
    auto a = lookup_raw(t->second);
    if ((outer and (outer->get().flags & PM_TIED)) or not a or not (a->get().flags & PM_TIED))
      continue;
    str array = t->second;
    mTies.erase(array);
    mTies.erase(name);
    a->get().flags &= ~PM_TIED;
    (void)unset(array);
  }
  // The scope's ties go; the pairs they replaced come back.
  if (not mTies.empty())
    for (auto& [name, p] : gone)
      if ((p.flags & (PM_TIED | PM_SPECIAL)) == PM_TIED)
        if (auto outer = lookup_raw(name); not outer or not (outer->get().flags & PM_TIED))
          mTies.erase(name);
  while (not mTieShadows.empty() and s::get<0>(mTieShadows.back()) >= popped) {
    auto& [scope, name, partner] = mTieShadows.back();
    mTies[name] = partner;
    mTieShadows.pop_back();
  }
  for (const auto& name : named)
    if (auto outer = lookup_noget(name); outer and (outer->get().flags & PM_NAMEDDIR)
                                         and outer->get().is_set() and outer->get().is_scalar())
      named_dir_hook(outer->get(), &s::get<str>(outer->get().value));
  if (not mScopeRefs.empty()) rebind_refs();
}

void ParamTable::rebind_refs() {
  // A reference bound to a parameter of a scope that is gone is bound
  // again to what its name finds now (zsh's endparamscope).
  int level = current_scope();
  vec<s::tuple<int, int, str>> again;
  for (auto it = mScopeRefs.begin(); it != mScopeRefs.end();) {
    if (s::get<0>(*it) <= level) {
      ++it;
      continue;
    }
    if (s::get<1>(*it) <= level) again.push_back(s::move(*it));
    it = mScopeRefs.erase(it);
  }
  for (const auto& [base, at, name] : again) {
    auto& sc = mScopes[static_cast<s::size_t>(at)];
    auto it = sc.find(name);
    if (it == sc.end()) continue;
    Param& pm = it->second;
    if (not (pm.flags & PM_NAMEREF) or (pm.flags & (PM_UNSET | PM_UPPER)) or pm.base <= level)
      continue;
    pm.base = 0;
    if (auto r = bind_ref(pm); not r) {
      zwarn(r.error());
      ++ref_errors;
    }
  }
}

void ParamTable::note_env_owner(strv name) {
  str key(name);
  int owner = 0;
  for (int i = static_cast<int>(mScopes.size()) - 1; i > 0; --i) {
    auto it = mScopes[static_cast<s::size_t>(i)].find(key);
    if (it != mScopes[static_cast<s::size_t>(i)].end()
        and not hidden_private(it->second, i, local_scope())) {
      owner = i;
      break;
    }
  }
  mEnvOwner[key] = owner;
}

void ParamTable::note_assigned(strv name) {
  if (name == "histchars" or name == "HISTCHARS") ++mHistGen;
  if (name == "PATH" or name == "path") ++mPathGen;
  else if (name == "HOME") mHomeNull = false;
  // zsh keeps one environment entry per name, the last written: while a
  // private parameter lives that may be a parameter other than the
  // innermost (an outer one written in a function the private is hidden
  // from).  The parameter written is the innermost one seen from here;
  // none is the global made.
  if (mPrivates > 0) note_env_owner(name);
  if (mLocaleSetters and locale_param(name)) {
    if (mLocalePending.empty()) snapshot_locale_environment();
    mLocalePending.emplace_back(name);
  }
  if (mShared.empty()) return;
  mEnvPinned.erase(str(name));
  auto group = mShared.find(str(name));
  if (group == mShared.end()) return;
  auto storage = lookup(group->second.second);
  str value = storage ? storage->get().scalar() : str{};
  for (const auto& other : group->second.first) {
    if (other == name) continue;
    auto p = lookup(other);
    if (p and p->get().is_exported() and p->get().is_set()) mEnvPinned.try_emplace(other, value);
  }
}

void ParamTable::flush_locale() {
  if (mLocalePending.empty()) return;
  for (const auto& name : s::exchange(mLocalePending, {}))
    if (locale_setter(name)) locale_assigned(*this, name);
}

bool ParamTable::locale_setter(strv name) {
  auto p = lookup_noget(name);
  return not p or locale_setter_of(p->get());
}

bool ParamTable::locale_setter_of(const Param& p) const noexcept {
  // A function's local made hidden (`local -h LANG`, or under a global
  // `typeset -h LANG`) is a plain parameter with no setter, as zsh's
  // typeset_single makes it.  A prefix assignment's is whatever it
  // shadows: the special, or such a local.
  if (p.scope == 0 or (p.flags & PM_ZSH_SPECIAL)) return true;
  if (not in_prefix_scope(p)) return false;
  for (int j = scope_of(p) - 1; j >= 0; --j) {
    const auto& scope = mScopes[static_cast<s::size_t>(j)];
    if (auto it = scope.find(p.name); it != scope.end()) return locale_setter_of(it->second);
  }
  return true;
}

void ParamTable::snapshot_locale_environment() {
  auto vars = locale_variables();
  for (s::size_t k = 0; k < LOCALE_VARIABLES; ++k) {
    auto p = lookup_noget(vars[k]);
    mLocaleEnv[k] = p and p->get().is_set() and p->get().is_exported()
                  ? opt<str>{p->get().scalar()} : s::nullopt;
  }
}

void ParamTable::share_string(vec<str> names, str storage) {
  for (const auto& n : names) mShared[n] = {names, storage};
}

// The innermost definition of a name decides whether, and with which value,
// it is exported; outer definitions it shadows are skipped.  A caller's
// private parameter counts: it is hidden, not gone.  While private
// parameters live, the one that last wrote the name decides instead.
vec<str> ParamTable::make_envp() const {
  // Only exported parameters are refreshed: refreshing every special
  // ($userdirs reads the user database) cost each external command about
  // 25 ms.
  vec<str> env;
  bool cbases = opts and opts->get(OPT_CBASES);
  bool ozero  = opts and opts->get(OPT_OCTALZEROES);
  // The parameter whose value the entry for `p`'s name has: the one that
  // wrote it last, while private parameters live (see note_assigned).
  auto source = [this](const Param& p) -> const Param& {
    if (mEnvOwner.empty()) return p;
    auto o = mEnvOwner.find(p.name);
    if (o == mEnvOwner.end() or o->second >= static_cast<int>(mScopes.size())) return p;
    const auto& sc = mScopes[static_cast<s::size_t>(o->second)];
    auto it = sc.find(p.name);
    return it == sc.end() ? p : it->second;
  };
  for_each([&](const Param& c) {
    const Param& p = source(c);
    if (&p != &c) refresh(const_cast<Param&>(p));
    if (auto pin = mEnvPinned.find(p.name); pin != mEnvPinned.end())
      env.push_back(p.name + "=" + pin->second);
    else if (p.is_scalar() or p.is_integer() or p.is_float()) {   // integers in their base
      // typeset -u / -l map the case of what goes in the environment, a
      // byte at a time (zsh's copyenvstr); the value keeps its own.
      str value = p.scalar(cbases, ozero);
      if (p.flags & (PM_UPPER | PM_LOWER))
        for (char& ch : value) {
          auto u = static_cast<unsigned char>(ch);
          ch = static_cast<char>((p.flags & PM_LOWER) ? s::tolower(u) : s::toupper(u));
        }
      env.push_back(p.name + "=" + value);
    }
  }, [&](const Param& c) {
    const Param& p = source(c);
    // A tie's scalar follows its array (`unset fpath` unsets $FPATH).
    if (not p.is_exported() or (p.flags & PM_NO_ENV)) return false;
    return p.handlers and p.handlers->tied_set ? p.handlers->tied_set() : p.is_set();
  }, true);
  return env;
}

void ParamTable::for_each(func<void(const Param&)> fn,
                          func<bool(const Param&)> filter, bool privates) const {
  HashTable<const Param*> seen;
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    for (auto const& [name, p] : mScopes[static_cast<s::size_t>(i)]) {
      if (not privates and hidden_private(p, i, local_scope())) continue;
      if (not seen.count(name)) {
        seen[name] = &p;
        if (filter and not filter(p)) continue;
        refresh(const_cast<Param&>(p));
        fn(p);
      }
    }
  }
}

str param_type_text(const Param& p) {
  str t = p.is_nameref() ? "nameref" : p.is_hash() ? "association" : p.is_array() ? "array"
        : p.is_integer() ? "integer" : p.is_float() ? "float" : "scalar";
  if (p.flags & PM_LOCAL)    t += "-local";
  if (p.flags & PM_LEFT)     t += "-left";
  if (p.flags & PM_RIGHT_B)  t += "-right_blanks";
  if (p.flags & PM_RIGHT_Z)  t += "-right_zeros";
  if (p.flags & PM_LOWER)    t += "-lower";
  if (p.flags & PM_UPPER)    t += "-upper";
  if (p.is_readonly())       t += "-readonly";
  if (p.flags & PM_TAGGED)   t += "-tag";
  if (p.flags & PM_TIED)     t += "-tied";
  if (p.is_exported())       t += "-export";
  if (p.flags & PM_UNIQUE)   t += "-unique";
  // A private parameter is zsh's PM_HIDE | PM_SPECIAL one.
  if (p.flags & (PM_HIDE | PM_PRIVATE))    t += "-hide";
  if (p.flags & PM_HIDEVAL)                t += "-hideval";
  if (p.flags & (PM_SPECIAL | PM_PRIVATE)) t += "-special";
  return t;
}

bool ParamTable::all_export() const noexcept {
  return opts and opts->get(OPT_ALLEXPORT);
}

void ParamTable::read_pwd() const {
  char buf[PATH_MAX];
  mPwd = ::getcwd(buf, sizeof buf) ? str(buf) : str(".");
}

bool ParamTable::tracks_named_dir(const Param& p) const noexcept {
  if (not named_dir_hook) return false;
  if (p.flags & PM_NAMEDDIR) return true;
  return opts and opts->interactive()
     and opts->get(OPT_AUTONAMEDIRS);
}

str padded_value(const Param& p, str value, bool multibyte, bool cbases) {
  if (not (p.flags & PM_PADDED)) return value;
  strv v = value;
  auto chars = [&](strv t) { return multibyte ? code_point_count(t) : t.size(); };
  auto offset = [&](strv t, s::size_t n) {
    return multibyte ? code_point_offset(t, n) : s::min(n, t.size());
  };
  s::size_t len   = chars(v);
  s::size_t width = p.width > 0 ? static_cast<s::size_t>(p.width) : len;
  auto blank = [](char c) { return c == ' ' or c == '\t'; };
  if (p.flags & PM_LEFT) {
    // Leading blanks go (with -Z leading zeroes), then the first `width`
    // characters, blanks after them up to the width.
    s::size_t k = 0;
    while (k < v.size() and ((p.flags & PM_RIGHT_Z) ? v[k] == '0' : blank(v[k]))) ++k;
    strv rest = v.substr(k);
    s::size_t take = s::min(width, chars(rest));
    str out(rest.substr(0, offset(rest, take)));
    out.append(width - take, ' ');
    return out;
  }
  // Right-justified: the last `width` characters, or blanks (-Z: zeroes,
  // where the value is a number) in front up to the width.
  if (len >= width) return str(v.substr(offset(v, len - width)));
  s::size_t start = 0;   // a sign, `0x` or `base#` stays in front of zeroes
  bool zero = (p.flags & PM_RIGHT_Z) and not (p.flags & PM_RIGHT_B);
  if (p.flags & PM_RIGHT_Z) {
    s::size_t k = 0;
    while (k < v.size() and blank(v[k])) ++k;
    bool number = p.is_integer() or p.is_float();
    if (number and k < v.size() and v[k] == '-') ++k;
    if (p.is_integer()) {
      if (cbases and v.substr(k).starts_with("0x")) k += 2;
      else if (auto hash = v.find('#', k); hash != strv::npos) k = hash + 1;
    }
    start = k;
    if (k == v.size()) zero = false;
    else if (not number and not s::isdigit(static_cast<unsigned char>(v[k]))) zero = false;
  }
  str out(v.substr(0, start));
  out.append(width - len, zero ? '0' : ' ');
  out.append(v.substr(start));
  return out;
}

vec<const s::pair<const str, str>*> sorted_entries(const umap<str, str>& h) {
  vec<const s::pair<const str, str>*> items;
  items.reserve(h.size());
  for (const auto& kv : h) items.push_back(&kv);
  s::sort(items.begin(), items.end(), [](auto* a, auto* b) { return a->first < b->first; });
  return items;
}

vec<str> colon_list(const ParamTable& params, strv array, strv scalar) {
  if (auto p = params.lookup(array); p and p->get().is_set() and p->get().is_array())
    return p->get().array();
  vec<str> out;
  auto q = params.lookup(scalar);
  if (not q or not q->get().is_set()) return out;
  str all = q->get().scalar();
  for (s::size_t start = 0;;) {
    s::size_t end = all.find(':', start);
    if (end == str::npos) end = all.size();
    out.push_back(all.substr(start, end - start));
    if (end == all.size()) return out;
    start = end + 1;
  }
}

}  // namespace jfsh
