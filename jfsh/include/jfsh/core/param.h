#ifndef JFSH_CORE_PARAM_H
#define JFSH_CORE_PARAM_H
// jfsh/core/param.h — shell parameters (variables).
//
// Mirrors zsh's Param struct and params.c.  Every shell variable — scalars,
// integers, floats, arrays, associative arrays — is a Param.  Special params
// ($?, $$, $!, $-, etc.) attach custom get/set/unset handlers.

#include <cstdint>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/nameddir.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct OptionState;

enum ParamFlags : s::uint32_t {
  PM_SCALAR    = 0x0000'0001,
  PM_INTEGER   = 0x0000'0002,
  PM_FLOAT     = 0x0000'0004,
  PM_ARRAY     = 0x0000'0008,
  PM_HASH      = 0x0000'0010,
  PM_SPECIAL   = 0x0000'0020,
  PM_READONLY  = 0x0000'0040,
  PM_EXPORTED  = 0x0000'0080,
  PM_LOCAL     = 0x0000'0100,
  PM_UNIQUE    = 0x0000'0200,
  PM_TIED      = 0x0000'0400,
  PM_UPPER     = 0x0000'0800,
  PM_LOWER     = 0x0000'1000,
  PM_HIDE      = 0x0000'2000,
  PM_UNSET     = 0x0000'4000,
  PM_EFLOAT    = 0x0000'8000,   // float shown in exponent form (typeset -E)
  // zsh/param/private (M11): visible only in the scope that declared it, not to
  // the functions that scope calls.
  PM_PRIVATE   = 0x0001'0000,
  PM_HIDEVAL   = 0x0002'0000,   // typeset -H: listings show the name only
  // A module's parameter not loaded yet (`zmodload -ap`): its value is the
  // module's name, and the first lookup loads the module.  PM_AUTOALL: the
  // module comes in with all its features (zmodload -ap, not -Fa).
  PM_AUTOLOAD  = 0x0004'0000,
  PM_AUTOALL   = 0x0008'0000,
  // A special always read-only (zsh's PM_RO_BY_DESIGN): typeset -p leaves
  // it out.  A module's read-only special without it can be listed.
  PM_RO_BY_DESIGN = 0x0010'0000,
  // typeset -L / -R / -Z N: a substitution pads or cuts the value to
  // `width` characters (zsh's PM_LEFT, PM_RIGHT_B, PM_RIGHT_Z).
  PM_LEFT      = 0x0020'0000,
  PM_RIGHT_B   = 0x0040'0000,
  PM_RIGHT_Z   = 0x0080'0000,
  PM_PADDED    = PM_LEFT | PM_RIGHT_B | PM_RIGHT_Z,
  PM_TAGGED    = 0x0100'0000,   // typeset -t: a mark with no meaning to the shell
  // A scalar `~name` found as a named directory (or any one under
  // AUTO_NAME_DIRS): its assignments keep the named directory in step.
  PM_NAMEDDIR  = 0x0200'0000,
};

using ParamValue = s::variant<
  str,
  s::int64_t,
  double,
  vec<str>,
  umap<str, str>
>;

struct ParamHandlers {
  func<str()>                     get_scalar;
  // The value as a float, for a special made `typeset -F`/`-E` ($SECONDS).
  func<double()>                  get_float;
  func<void(str)>                 set_scalar;
  func<vec<str>()>                get_array;
  func<void(vec<str>)>            set_array;
  func<umap<str, str>()>          get_hash;   // M10 Phase 2: live hash views
  func<void(umap<str, str>)>      set_hash;
  func<void()>                    unset_fn;
  // A local of the special saves what get_raw gives and has set_raw put
  // it back when its scope ends, instead of the value ($SECONDS keeps
  // counting from the clock it had: zsh's setrawseconds).
  func<ParamValue()>              get_raw;
  func<void(const ParamValue&)>   set_raw;
  // The scalar side of a tie: whether its array is set, which the scalar
  // follows (unsetting either side unsets both, as zsh).
  func<bool()>                    tied_set;
  // M11: per-key access to a special associative array ($mapfile,
  // $terminfo, a ztie'd database, …), so `${h[key]}`, `h[key]=v` and
  // `unset 'h[key]'` touch one element instead of the whole table.
  func<opt<str>(const str& key)>          get_elem;
  func<void(const str& key, str value)>   set_elem;
  func<void(const str& key)>              unset_elem;
  // Keys that cannot be assigned (`$compstate[nmatches]`).
  func<bool(const str& key)>              readonly_elem;
  // The scalar side of a tie: the character joining the elements.
  char                                    tie_sep = ':';
};

// `v` written in `base` as zsh's convbase_underscore: `16#FF`, `-2#101`,
// decimal for a base of -1 to 1, and with no `base#` for a negative one;
// `cbases` (C_BASES) writes 16 as `0xFF` and with `octal_zeroes` 8 as
// `010`.  `underscore` > 0 puts a `_` between each group of that many
// digits from the right.
str convbase(s::int64_t v, int base, bool cbases = false, bool octal_zeroes = false,
             int underscore = 0);

struct Param {
  str         name;
  ParamValue  value;
  s::uint32_t flags    = PM_SCALAR | PM_UNSET;
  int         scope    = 0;
  // typeset -i N: the base the value is shown in; -F/-E N: the digits
  // shown.  0 is the default (10, and 10 digits).
  int         base     = 0;
  // typeset -L/-R/-Z N: the width padded to; 0 until a value sets it to
  // that value's length.
  int         width    = 0;

  // nullptr for ordinary parameters
  uptr<ParamHandlers> handlers;
  // A special parameter made local: the value it had, given back through
  // the handlers when the scope ends.
  opt<ParamValue> restore;

  bool is_set()      const noexcept { return not (flags & PM_UNSET); }
  bool is_exported() const noexcept { return flags & PM_EXPORTED; }
  bool is_readonly() const noexcept { return flags & PM_READONLY; }
  bool is_array()    const noexcept { return flags & PM_ARRAY; }
  bool is_hash()     const noexcept { return flags & PM_HASH; }
  // A special that holds no array (zsh refuses an array for it).
  bool scalar_special() const noexcept {
    return (flags & PM_SPECIAL) and not (flags & (PM_ARRAY | PM_HASH))
       and not (handlers and (handlers->set_array or handlers->set_hash));
  }
  bool is_integer()  const noexcept { return flags & PM_INTEGER; }
  bool is_float()    const noexcept { return flags & PM_FLOAT; }
  bool is_scalar()   const noexcept { return flags & PM_SCALAR; }

  // An integer or float renders as text: an integer in `base` (`16#FF`),
  // floats as `typeset -F` (`base` or 10 decimals) or, with PM_EFLOAT,
  // `typeset -E` (`base` or 10 significant digits).
  str             scalar()  const noexcept;
  // scalar() as a substitution or the environment shows it: an integer
  // under C_BASES (`cbases`, with `octal_zeroes`) as convbase writes it.
  str scalar(bool cbases, bool octal_zeroes) const {
    auto* i = s::get_if<s::int64_t>(&value);
    return i and cbases ? convbase(*i, base, true, octal_zeroes) : scalar();
  }
  s::int64_t      integer() const noexcept;
  double          floatv()  const noexcept;
  vec<str>        array()   const noexcept;
  umap<str, str>  hash()    const noexcept;
  // The stored array or association itself, for reading one element
  // without copying the rest; empty for a value of another type.
  const vec<str>&       array_ref() const noexcept;
  const umap<str, str>& hash_ref()  const noexcept;
  // The stored array moved out, for a caller that sets it again; an
  // empty array for a value of another type.
  vec<str>              take_array() noexcept;
  // The stored association, to change one element in place; nullptr for
  // a value of another type.
  umap<str, str>*       hash_ptr() noexcept { return s::get_if<umap<str, str>>(&value); }

  void set(str s) noexcept {
    value = s::move(s);
    flags = (flags & ~(PM_UNSET | PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH))
          | PM_SCALAR;
  }
  void set(s::int64_t i) noexcept {
    value = i;
    flags = (flags & ~(PM_UNSET | PM_SCALAR | PM_FLOAT | PM_ARRAY | PM_HASH))
          | PM_INTEGER;
  }
  void set(double f) noexcept {
    value = f;
    flags = (flags & ~(PM_UNSET | PM_SCALAR | PM_INTEGER | PM_ARRAY | PM_HASH))
          | PM_FLOAT;
  }
  void set(vec<str> a) noexcept {
    value = s::move(a);
    flags = (flags & ~(PM_UNSET | PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_HASH))
          | PM_ARRAY;
  }
  void set(umap<str, str> h) noexcept {
    value = s::move(h);
    flags = (flags & ~(PM_UNSET | PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY))
          | PM_HASH;
  }
};

struct ParamTable {
  // Look up by name, searching inner → outer scopes.
  optref<Param> lookup(strv name) noexcept;

  optref<const Param> lookup(strv name) const noexcept;

  // As lookup(), without running a special parameter's getter: for a
  // reader that wants the handlers, not the value.  lookup_raw also leaves
  // a module's PM_AUTOLOAD mark as it is; lookup_noget loads its module.
  optref<Param> lookup_raw(strv name) noexcept;
  optref<Param> lookup_noget(strv name) noexcept;

  // The parameter in the innermost scope only (for `local`), or in a
  // command's prefix scope above it.
  optref<Param> lookup_local(strv name) noexcept;

  // Create or overwrite in the current scope.
  Param& assign(
    str name,
    ParamValue value,
    s::uint32_t flags = 0);

  // Shell assignment (`name=value`, `name+=value`): updates the innermost
  // existing parameter in place, keeping its attributes (e.g. PM_EXPORTED),
  // or creates a new global.  Fails on a readonly parameter.
  Result<void> set_scalar(
    strv name,
    str value,
    bool append = false);

  // Array assignment (`name=(…)`, `name+=(…)`), with set_scalar's scoping
  // and readonly rules.  An existing associative array takes the words as
  // key/value pairs.
  Result<void> set_array(
    strv name,
    vec<str> words,
    bool append = false);

  // `name[first,last]=value`: elements first … last (zsh's 1-based
  // indexes, a negative one counting from the end, kept in 32 bits as
  // zsh's int) of an array, or the characters of a scalar, are replaced by
  // `value`, the array growing to fit.  first > last inserts before
  // `first`, as does a negative index that lands before the start; a range
  // may start at 0, a single index may not.  With `append` a word is added
  // to element `last` and an array (`array`) inserted after it.  An unset
  // name becomes an array.  Fails on a readonly parameter, and when the
  // array would grow past 2^28 elements, and for an array value on a
  // scalar.  A scalar's characters are code points with `multibyte`
  // (MULTIBYTE), else bytes.
  Result<void> set_slice(
    strv name,
    s::int64_t first,
    s::int64_t last,
    vec<str> value,
    bool append = false,
    bool array = false,
    bool multibyte = true);

  // Declare local — creates in the innermost scope that isn't a command's
  // prefix scope, without setting.
  Param& declare_local(
    str name,
    s::uint32_t flags = PM_SCALAR | PM_UNSET);

  // `unset 'name[key]'`: removes one key of an associative array (through
  // its handlers' unset_elem when it has one).  Fails on a readonly one.
  Result<void> unset_element(strv name, const str& key);

  // `unset name`: removes the innermost parameter of that name; a local
  // one stays, unset, so the outer one doesn't show through.  Fails on a
  // readonly parameter; a name that isn't set is fine.
  Result<void> unset(strv name);

  // typeset -T: ties scalar `scalar` (in the scope it lives in) to the
  // array `array`, which holds the value: reading the scalar joins the
  // array with `sep`, assigning it splits the text into the array.  Both
  // get PM_TIED.
  void tie(Param& scalar, str array, char sep);
  // The other side of `name`'s tie (zsh's ename), if it is tied.
  opt<str> tied_partner(const str& name) const {
    auto it = mTies.find(name);
    return it == mTies.end() ? opt<str>{} : opt<str>{it->second};
  }

  // A `prefix` scope holds the assignments in front of one command:
  // `local`/`typeset` of a new name declare below it.
  void push_scope(bool prefix = false);
  void pop_scope();

  vec<str> make_envp() const;

  // `filter`, when given, picks the parameters first: the others are
  // neither refreshed nor passed to `fn`.
  void for_each(func<void(const Param&)> fn, func<bool(const Param&)> filter = {}) const;

  int current_scope() const noexcept {
    return static_cast<int>(mScopes.size()) - 1;
  }
  // The innermost scope that isn't a prefix scope.
  int local_scope() const noexcept;
  // Whether `p` lives in the innermost scope.
  bool in_current_scope(const Param& p) const noexcept;
  // Whether `p` lives in a command's prefix scope.
  bool in_prefix_scope(const Param& p) const noexcept;
  // Whether assigning `name` would reach a private parameter it may not
  // change: another scope's (with no outer one to see through to), or
  // this scope's after an unset.
  bool private_blocks(strv name) const noexcept;
  // Makes `p` (a local of the current function) private, counted so that
  // private_blocks costs nothing while there are none.
  void mark_private(Param& p) noexcept;

  // Counts assignments to $PATH (and scopes ending with one), even those
  // that keep its text, so the command hash can be dropped on each, as zsh
  // does.
  s::uint64_t path_generation() const noexcept { return mPathGen; }
  // For a caller that stores into a Param itself (typeset): counts the
  // assignment to `name`.
  void note_assigned(strv name);
  // Names that share one string (PS1, PROMPT and prompt; RPS1 and
  // RPROMPT; …), kept in `storage`'s value.  zsh's environment entry of an
  // exported name changes only when that name itself is assigned (addenv
  // per parameter): assigning (or unsetting) one keeps the others' entries
  // as they were.
  void share_string(vec<str> names, str storage);

  // Module parameters (zsh's addparamdef and deleteparamdef).  While
  // `into` is set, assign() puts what it creates there instead of in the
  // table: a module's register callback makes its parameters that way.
  void capture(HashTable<Param>* into) noexcept { mCapture = into; }
  // Puts `p` in the global scope, replacing what is there.
  void put_global(Param p);
  // Takes the global parameter `name` out of the table.
  opt<Param> take_global(strv name);
  // Loads the module of a PM_AUTOLOAD parameter `name` (zsh's
  // getparamnode), for lookup(); set by the module manager.
  func<void(const str& name, const str& module, bool all)> autoload_hook;
  // How many lookups brought a module in that didn't define the parameter
  // (the hook reports each): arithmetic stops at one, as at zsh's errflag.
  s::uint64_t lookup_failures = 0;

  // The named directories (`hash -d`, `~name`), kept here so that whatever
  // shows a path (prompts, `dirs`) can abbreviate it.
  NamedDirs&       named_dirs() noexcept { return mNamedDirs; }
  const NamedDirs& named_dirs() const noexcept { return mNamedDirs; }
  // Called when a plain scalar `p` is assigned `value`, or unset (null):
  // zsh's strsetfn keeps a named directory of that name in step.
  func<void(Param& p, const str* value)> named_dir_hook;
  // The options it reads (AUTO_NAME_DIRS, INTERACTIVE, and C_BASES and
  // OCTAL_ZEROES for the environment); null for none.
  const OptionState* opts = nullptr;
  // Whether assigning or unsetting `p` concerns a named directory: one it
  // stands for, or any under AUTO_NAME_DIRS in an interactive shell.
  bool tracks_named_dir(const Param& p) const noexcept;

private:
  // The array a tie's scalar reads and sets (see tie()).
  Param* tied_array(const str& array, bool special, int scope) noexcept;

  // mScopes[0] = global; mScopes.back() = innermost local
  vec<HashTable<Param>> mScopes;
  vec<int>              mPrefixScopes;   // indexes of prefix scopes, ascending
  umap<str, str>        mEnvPinned;   // environment entries kept as they were
  HashTable<str>        mTies;        // each side of a tie → the other side
  umap<str, s::pair<vec<str>, str>> mShared;   // share_string: name → (group, storage)
  HashTable<Param>*     mCapture = nullptr;
  s::uint64_t           mPathGen = 0;
  s::uint64_t           mPrivates = 0;   // live PM_PRIVATE parameters
  NamedDirs             mNamedDirs;
};

// The type text ${(t)name} and $parameters give: "scalar", "array-local",
// "scalar-tied-export-special", …
str param_type_text(const Param& p);

// `value` (the scalar value of `p`) padded or cut to `p`'s width as a
// substitution shows it under typeset -L, -R or -Z (zsh's getstrvalue
// with VALFLAG_SUBST); `value` itself when `p` has none of them.
// `multibyte`: the width counts characters, not bytes.  `cbases`: an
// integer's `0x` comes before the zeroes (C_BASES).
str padded_value(const Param& p, str value, bool multibyte, bool cbases);

// An associative array's entries in key order, the order $h, ${(k)h} and
// ${(kv)h} give them.  The pointers are into `h`.
vec<const s::pair<const str, str>*> sorted_entries(const umap<str, str>& h);

// The elements of one of zsh's colon lists: the array (`fpath`) when the
// shell has one, else the scalar (`FPATH`) split at its colons, as a shell
// started as `sh` has only that.  None when neither is set.
vec<str> colon_list(const ParamTable& params, strv array, strv scalar);

}  // namespace jfsh

#endif  // JFSH_CORE_PARAM_H
