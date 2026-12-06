#include <cctype>
#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <exception>
#include <iterator>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/utf8.h>

namespace jfsh {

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
// refuses to change it ("can't change parameter attribute").
bool ParamTable::private_blocks(strv name) const noexcept {
  if (mPrivates == 0) return false;   // the common case: no private parameter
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
          return false;
      }
      return true;
    }
    return (p.flags & PM_PRIVATE) and not p.is_set();
  }
  return false;
}

void ParamTable::mark_private(Param& p) noexcept {
  if (not (p.flags & PM_PRIVATE)) {
    p.flags |= PM_PRIVATE;
    ++mPrivates;
  }
}

static ShellError private_error(strv name) {
  return ShellError{ErrorKind::ExecError, str(name) + ": can't change parameter attribute"};
}

optref<Param> ParamTable::lookup_raw(strv name) noexcept {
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

optref<Param> ParamTable::lookup(strv name) noexcept {
  auto p = lookup_noget(name);
  if (p) refresh(p->get());
  return p;
}

optref<Param> ParamTable::lookup_noget(strv name) noexcept {
  auto p = lookup_raw(name);
  if (p and (p->get().flags & PM_AUTOLOAD) and autoload_hook) {
    // zsh's getparamnode: the module comes in, then the parameter it made.
    str module = p->get().scalar();
    autoload_hook(str(name), module, p->get().flags & PM_AUTOALL);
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

Result<void> ParamTable::set_scalar(
    strv name, str value, bool append) {
  note_assigned(name);
  if (private_blocks(name)) return s::unexpected(private_error(name));
  if (auto existing = lookup(name)) {
    Param& p = existing->get();
    if (p.is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "read-only variable: " + str(name)});
    // A table with handlers of its own ($aliases, $options …) takes no
    // scalar (zsh's setstrvalue on a special hash).
    if (p.is_hash() and p.handlers)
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
    if (p.handlers and p.handlers->set_scalar) {
      // A special that was unset is set again (zsh's assignsparam).
      if (p.flags & PM_SPECIAL) p.flags &= ~PM_UNSET;
      p.handlers->set_scalar(s::move(value));   // read back when next looked up
      return {};
    }
    // typeset -u / -l stay in force.
    if (p.flags & PM_UPPER)
      for (char& ch : value) ch = static_cast<char>(s::toupper(static_cast<unsigned char>(ch)));
    if (p.flags & PM_LOWER)
      for (char& ch : value) ch = static_cast<char>(s::tolower(static_cast<unsigned char>(ch)));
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
  p.flags = PM_SCALAR;
  p.scope = 0;
  p.set(s::move(value));
  if (tracks_named_dir(p)) named_dir_hook(p, &s::get<str>(p.value));
  return {};
}

Result<void> ParamTable::set_slice(
    strv name, s::int64_t first, s::int64_t last, vec<str> value, bool append,
    bool array, bool multibyte) {
  if (private_blocks(name)) return s::unexpected(private_error(name));
  auto p = lookup(name);
  auto error = [](str msg) {
    return s::unexpected(ShellError{ErrorKind::ExecError, s::move(msg)});
  };
  if (p and p->get().is_readonly()) return error("read-only variable: " + str(name));
  auto bad_range = [&] { return error(str(name) + ": assignment to invalid subscript range"); };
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
  bool scalar = p and (p->get().is_set() or p->get().scalar_special())
            and not p->get().is_array() and not p->get().is_hash();
  if (scalar and array) return error(str(name) + ": attempt to assign array value to non-array");
  str text;
  vec<str> arr;
  if (scalar) {
    const Param& sp = p->get();
    text = sp.handlers and sp.handlers->get_scalar ? sp.handlers->get_scalar() : sp.scalar();
  } else if (p and p->get().is_array()) {
    // Moved out and set again below, so one element costs no copy.
    arr = p->get().handlers ? p->get().array() : p->get().take_array();
  }
  // A scalar's length is counted only for a negative index.
  if (first < 0 or last < 0) {
    s::size_t n = not scalar ? arr.size() : multibyte ? code_point_count(text) : text.size();
    auto size = static_cast<s::int64_t>(n);
    if (first < 0) first = s::max<s::int64_t>(first + size + 1, 1);
    if (last < 0) last += size + 1;
  }
  last = s::max(last, first - 1);
  // An append adds a word to element `last` and an array after it; else
  // first … last are replaced.
  bool to_last = append and not array and last >= 1;
  s::int64_t at  = append and (to_last or array) ? last : first - 1;
  s::int64_t end = append ? at : last;
  if (scalar) {
    // Byte offsets of characters, past the end at the end.
    auto offset = [&](s::int64_t n) {
      auto k = static_cast<s::size_t>(n);
      return multibyte ? code_point_offset(text, k) : s::min(k, text.size());
    };
    str joined;
    for (const auto& w : value) joined += w;
    s::size_t b = offset(at), f = offset(s::max(end, at));
    text.replace(b, f - b, joined);
    // (A part assigned gives typeset -L/-R/-Z no width: zsh's
    // assignstrvalue sets one only for the whole value.)
    int width = p->get().width;
    auto r = set_scalar(name, s::move(text));
    if (auto q = lookup(name)) q->get().width = width;
    return r;
  }
  // The array goes back as it was when the assignment fails.
  auto restore = [&] {
    if (p and p->get().is_array() and not p->get().handlers) p->get().set(s::move(arr));
    return bad_range();
  };
  auto size = static_cast<s::int64_t>(arr.size());
  // Growing past 2^28 elements would take gigabytes; zsh would try.
  constexpr s::int64_t MAX_GROWTH = s::int64_t{1} << 28;
  if (s::max(at, end) > size and s::max(at, end) > MAX_GROWTH) return restore();
  try {
    if (to_last) {
      if (last > size) arr.resize(static_cast<s::size_t>(last));
      arr[static_cast<s::size_t>(last - 1)] += value.empty() ? str{} : value[0];
    } else {
      if (at > size) arr.resize(static_cast<s::size_t>(at));
      auto from = static_cast<s::size_t>(at);
      auto to   = static_cast<s::size_t>(
          s::clamp<s::int64_t>(end, at, static_cast<s::int64_t>(arr.size())));
      if (not append and value.size() == 1 and to == from + 1) {
        arr[from] = s::move(value[0]);
      } else {
        arr.erase(arr.begin() + static_cast<s::ptrdiff_t>(from),
                  arr.begin() + static_cast<s::ptrdiff_t>(to));
        arr.insert(arr.begin() + static_cast<s::ptrdiff_t>(from),
                   s::make_move_iterator(value.begin()), s::make_move_iterator(value.end()));
      }
    }
  } catch (const s::exception&) {   // length_error, bad_alloc
    return restore();
  }
  return set_array(name, s::move(arr));
}

Result<void> ParamTable::set_array(
    strv name, vec<str> words, bool append) {
  if (private_blocks(name)) return s::unexpected(private_error(name));
  // A module's mark: the module comes in once.  One that came without the
  // parameter is the error, and nothing is assigned; a mark whose module
  // didn't load is replaced by the array, as zsh's.
  if (auto raw = lookup_raw(name); raw and (raw->get().flags & PM_AUTOLOAD)) {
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
  if (auto existing = lookup_noget(name)) {
    if (existing->get().is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "read-only variable: " + str(name)});
    if (existing->get().scalar_special())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          str(name) + ": attempt to assign array value to non-array"});
  }
  note_assigned(name);
  if (auto existing = lookup_noget(name)) {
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
      p.flags &= ~(PM_UPPER | PM_LOWER | PM_PADDED | PM_TAGGED | PM_HIDEVAL | PM_EXPORTED);
      p.width = 0;
    }
    if (append) {
      auto old = p.is_array() ? p.array()
               : (p.is_set() ? vec<str>{p.scalar()}
                             : vec<str>{});
      old.insert(old.end(), s::make_move_iterator(words.begin()),
                 s::make_move_iterator(words.end()));
      words = s::move(old);
    }
    // typeset -U: only the first of each value is kept.
    if (p.flags & PM_UNIQUE) {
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
  p.flags = PM_ARRAY;
  p.scope = 0;
  p.set(s::move(words));
  return {};
}

Param& ParamTable::declare_local(str name, s::uint32_t flags) {
  note_assigned(name);
  if (mScopes.empty()) mScopes.emplace_back();
  auto& scope = mScopes[static_cast<s::size_t>(local_scope())];
  auto& p = scope[name];
  p.name  = name;
  p.flags = flags;
  p.scope = local_scope();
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

Result<void> ParamTable::unset(strv name) {
  note_assigned(name);
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    auto& scope = mScopes[static_cast<s::size_t>(i)];
    auto it = scope.find(str(name));
    if (it == scope.end()) continue;
    if (hidden_private(it->second, i, local_scope())) continue;
    if (it->second.is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "read-only variable: " + str(name)});
    // One side of a tie: a read-only other side refuses it (zsh unsets
    // both).  A special's pair stays, unset; a user's tie (typeset -T)
    // ends, both names gone, as zsh's.
    if (it->second.flags & PM_TIED) {
      auto partner = mTies.find(str(name));
      auto other = partner != mTies.end() ? lookup_raw(partner->second) : s::nullopt;
      if (other and (other->get().flags & PM_TIED)) {
        // (PermissionDenied: zsh's error comes from the other side's
        // unset, which leaves unset's status 0.)
        if (other->get().is_readonly())
          return s::unexpected(ShellError{ErrorKind::PermissionDenied,
              "read-only variable: " + partner->second});
        if (not (it->second.flags & PM_SPECIAL) and not (other->get().flags & PM_SPECIAL)) {
          str pname = partner->second;
          mTies.erase(pname);
          mTies.erase(str(name));
          note_assigned(pname);
          for (auto& sc : mScopes)
            if (auto o = sc.find(pname); o != sc.end() and &o->second == &other->get()) {
              sc.erase(o);
              break;
            }
          scope.erase(str(name));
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
      it->second.value = str{};
      it->second.flags = PM_SCALAR | PM_UNSET
                       | (it->second.flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE));
    }
    return {};
  }
  return {};
}

void ParamTable::put_global(Param p) {
  if (mScopes.empty()) mScopes.emplace_back();
  note_assigned(p.name);
  p.scope = 0;
  str name = p.name;
  mScopes.front()[name] = s::move(p);
}

opt<Param> ParamTable::take_global(strv name) {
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
  // to the array of its own scope, which a later local doesn't replace.
  if (not special) {
    if (scope < 0 or scope >= static_cast<int>(mScopes.size())) return nullptr;
    auto& sc = mScopes[static_cast<s::size_t>(scope)];
    auto it = sc.find(array);
    return it == sc.end() ? nullptr : &it->second;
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
    vec<str> ws;
    for (s::size_t b = 0; not text.empty();) {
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
    // The array a plain name finds is set as any array (typeset -U,
    // read-only); one a hiding local shadows is set where it is.
    Param* a = find();
    auto seen = lookup_raw(array);
    if (not a or (seen and &seen->get() == a)) {
      (void)set_array(array, s::move(ws));
      return;
    }
    if (a->is_readonly()) return;
    note_assigned(array);
    if (a->flags & PM_UNIQUE) {
      vec<str> kept;
      for (auto& w : ws)
        if (s::find(kept.begin(), kept.end(), w) == kept.end()) kept.push_back(s::move(w));
      ws = s::move(kept);
    }
    a->set(s::move(ws));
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
  mTies[scalar.name] = array;
  mTies[array]       = scalar.name;
}

// mScopes[0] is the global scope and is never popped.
void ParamTable::push_scope(bool prefix) {
  if (mScopes.empty()) mScopes.emplace_back();
  mScopes.emplace_back();
  if (prefix) mPrefixScopes.push_back(current_scope());
}

void ParamTable::pop_scope() {
  if (mScopes.size() <= 1) return;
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
  if (mScopes.back().contains("PATH") or mScopes.back().contains("path"))
    note_assigned("PATH");
  if (not mPrefixScopes.empty() and mPrefixScopes.back() == current_scope())
    mPrefixScopes.pop_back();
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
  for (auto& [name, p] : gone)
    if (p.restore and p.handlers and mTies.contains(name)) put_back(name, p);
  for (const auto& name : named)
    if (auto outer = lookup_noget(name); outer and (outer->get().flags & PM_NAMEDDIR)
                                         and outer->get().is_set() and outer->get().is_scalar())
      named_dir_hook(outer->get(), &s::get<str>(outer->get().value));
}

void ParamTable::note_assigned(strv name) {
  if (name == "PATH" or name == "path") ++mPathGen;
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

void ParamTable::share_string(vec<str> names, str storage) {
  for (const auto& n : names) mShared[n] = {names, storage};
}

// The innermost definition of a name decides whether, and with which value,
// it is exported; outer definitions it shadows are skipped.
vec<str> ParamTable::make_envp() const {
  // Only exported parameters are refreshed: refreshing every special
  // ($userdirs reads the user database) cost each external command about
  // 25 ms.
  vec<str> env;
  bool cbases = opts and opts->get(OPT_CBASES);
  bool ozero  = opts and opts->get(OPT_OCTALZEROES);
  for_each([&](const Param& p) {
    if (auto pin = mEnvPinned.find(p.name); pin != mEnvPinned.end())
      env.push_back(p.name + "=" + pin->second);
    else if (p.is_scalar() or p.is_integer() or p.is_float())   // integers in their base
      env.push_back(p.name + "=" + p.scalar(cbases, ozero));
  }, [](const Param& p) {
    // A tie's scalar follows its array (`unset fpath` unsets $FPATH).
    if (not p.is_exported()) return false;
    return p.handlers and p.handlers->tied_set ? p.handlers->tied_set() : p.is_set();
  });
  return env;
}

void ParamTable::for_each(func<void(const Param&)> fn,
                          func<bool(const Param&)> filter) const {
  HashTable<const Param*> seen;
  for (int i = static_cast<int>(mScopes.size()) - 1; i >= 0; --i) {
    for (auto const& [name, p] : mScopes[static_cast<s::size_t>(i)]) {
      if (hidden_private(p, i, local_scope())) continue;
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
  str t = p.is_hash() ? "association" : p.is_array() ? "array"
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
