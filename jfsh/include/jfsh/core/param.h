#ifndef JFSH_CORE_PARAM_H
#define JFSH_CORE_PARAM_H
// jfsh/core/param.h — shell parameters (variables).
//
// Mirrors zsh's Param struct and params.c.  Every shell variable — scalars,
// integers, floats, arrays, associative arrays — is a Param.  Special params
// ($?, $$, $!, $-, etc.) attach custom get/set/unset handlers.

#include <cctype>
#include <cstdint>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/locale.h>
#include <jfsh/core/nameddir.h>
#include <jfsh/core/options.h>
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
  // A named reference (zsh 5.10's typeset -n): its value is the name of
  // the parameter it stands for (empty for a placeholder), `base` the scope
  // that name was found in when it was set, and PM_UPPER (-u) has it look
  // past its own scope.
  PM_NAMEREF   = 0x0400'0000,
  // Declared by typeset under TYPESET_TO_UNSET with no value (zsh's
  // PM_DECLARED, PM_DEFAULTED with PM_UNSET): it stays unset, but shows
  // its type and attributes; any value takes it away.
  PM_DECLARED  = 0x0800'0000,
  PM_DEFAULTED = PM_DECLARED | PM_UNSET,
  // A function's local of one of zsh's specials that jfsh keeps as a plain
  // parameter, made as zsh makes a special local (its typeset_single's
  // newspecial: the parameter it hides special and not hidden, no -h):
  // it keeps the special's type.  Independent of PM_HIDE, which +h clears.
  PM_ZSH_SPECIAL = 0x1000'0000,
  // Exported, but not in the environment until a value is assigned: what
  // typeset -x (or ALL_EXPORT) makes with no value (zsh's export_param
  // runs only on an assignment, or a later typeset of it).
  PM_NO_ENV    = 0x2000'0000,
};

using ParamValue = s::variant<
  str,
  s::int64_t,
  double,
  vec<str>,
  umap<str, str>
>;

// A `[key]=value` element of an array value (zsh 5.5's key/value
// assignment, `a=([2]=x)`, `h=([k]=v)`): the index of its key among the
// expanded words, its value the word after it; `append` for `[key]+=value`.
struct KeyedWord {
  s::uint32_t at     = 0;
  bool        append = false;
};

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
  // Made for the widget function about to run, in the scope just outside
  // it: zsh's makezleparams makes them at locallevel + 1, the function's
  // own level (`typeset -p` there shows no -g).
  bool                                    function_level = false;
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
  // shown.  0 is the default (10, and 10 digits).  A named reference's:
  // the scope its name was found in (zsh's base).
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
  // Declared, typeset's type and attributes and all, but unset
  // (TYPESET_TO_UNSET).
  bool is_defaulted() const noexcept { return (flags & PM_DEFAULTED) == PM_DEFAULTED; }
  // Set, or declared so: its type is what an assignment goes by.
  bool is_declared() const noexcept { return is_set() or is_defaulted(); }
  bool is_exported() const noexcept { return flags & PM_EXPORTED; }
  bool is_readonly() const noexcept { return flags & PM_READONLY; }
  bool is_array()    const noexcept { return flags & PM_ARRAY; }
  bool is_hash()     const noexcept { return flags & PM_HASH; }
  // A special that holds no array (zsh refuses an array for it); a
  // private parameter is one too (zsh's makeprivate makes it PM_SPECIAL).
  bool scalar_special() const noexcept {
    return (flags & (PM_SPECIAL | PM_PRIVATE)) and not (flags & (PM_ARRAY | PM_HASH))
       and not (handlers and (handlers->set_array or handlers->set_hash));
  }
  bool is_integer()  const noexcept { return flags & PM_INTEGER; }
  bool is_float()    const noexcept { return flags & PM_FLOAT; }
  bool is_scalar()   const noexcept { return flags & PM_SCALAR; }
  bool is_nameref()  const noexcept { return flags & PM_NAMEREF; }
  // A named reference's name for the parameter it stands for; empty for a
  // placeholder (or another parameter).
  const str& refname() const noexcept {
    static const str NONE;
    auto* s = s::get_if<str>(&value);
    return (flags & PM_NAMEREF) and s ? *s : NONE;
  }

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
    flags = (flags & ~(PM_DEFAULTED | PM_NO_ENV | PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH))
          | PM_SCALAR;
  }
  void set(s::int64_t i) noexcept {
    value = i;
    flags = (flags & ~(PM_DEFAULTED | PM_NO_ENV | PM_SCALAR | PM_FLOAT | PM_ARRAY | PM_HASH))
          | PM_INTEGER;
  }
  void set(double f) noexcept {
    value = f;
    flags = (flags & ~(PM_DEFAULTED | PM_NO_ENV | PM_SCALAR | PM_INTEGER | PM_ARRAY | PM_HASH))
          | PM_FLOAT;
  }
  void set(vec<str> a) noexcept {
    value = s::move(a);
    flags = (flags & ~(PM_DEFAULTED | PM_NO_ENV | PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_HASH))
          | PM_ARRAY;
  }
  void set(umap<str, str> h) noexcept {
    value = s::move(h);
    flags = (flags & ~(PM_DEFAULTED | PM_NO_ENV | PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY))
          | PM_HASH;
  }
};

struct ParamTable {
  // What an assignment to a name acts on: its parameter, or the one its
  // named references stand for (a placeholder reference itself: the
  // assignment makes it refer); with no parameter, the name to create
  // (the last reference's, when they lead to a name not defined).  `lost`:
  // a reference made with -u that finds nothing below its scope, which
  // assignments fail on silently (zsh).
  struct Target {
    // A positional parameter's number (`0`, `2`, `02`): no parameter of
    // the table.
    bool positional() const noexcept {
      return not param and not name.empty()
         and s::isdigit(static_cast<unsigned char>(name[0]));
    }

    Param* param = nullptr;
    str    name;
    bool   lost  = false;
  };
  // While a NoRefs lives, the lookups don't follow named references
  // (zsh's SCANPM_NONAMEREF): `${(!)ref}`.
  struct NoRefs {
    explicit NoRefs(ParamTable& t) noexcept : table{t} { ++table.mNoRefs; }
    ~NoRefs() { --table.mNoRefs; }
    NoRefs(const NoRefs&) = delete;
    NoRefs& operator=(const NoRefs&) = delete;
    ParamTable& table;
  };

  // Look up by name, searching inner → outer scopes.
  optref<Param> lookup(strv name) noexcept;

  optref<const Param> lookup(strv name) const noexcept;

  // As lookup(), without running a special parameter's getter: for a
  // reader that wants the handlers, not the value.  lookup_raw also leaves
  // a module's PM_AUTOLOAD mark as it is; lookup_noget loads its module.
  optref<Param> lookup_raw(strv name) noexcept {
    auto p = lookup_ref(name);
    if (not p or not (p->get().flags & PM_NAMEREF) or mNoRefs > 0) return p;
    return resolve_ref(p->get());
  }
  optref<Param> lookup_noget(strv name) noexcept;

  // The parameter in the innermost scope only (for `local`), or in a
  // command's prefix scope above it.
  optref<Param> lookup_local(strv name) noexcept;

  // lookup, lookup_raw and lookup_noget follow named references to what
  // they stand for (zsh's getnode); lookup_local doesn't, nor lookup_ref:
  // the innermost parameter called `name` itself (zsh's getnode2).
  optref<Param> lookup_ref(strv name) noexcept;
  // The innermost parameter called `name` that zsh holds special: the
  // global, a local typeset made special (with the special's handlers:
  // not `local -h`, nor a local over a hidden one, as zsh decides when
  // the local is made), or a prefix assignment's copy of one of those;
  // or null.
  optref<const Param> lookup_special(strv name) const noexcept;
  // The innermost parameter called `name` outside the commands' prefix
  // scopes: what a prefix assignment's copy stands for.
  optref<Param> lookup_below_prefix(strv name) noexcept;

  // zsh's save_params for `p`, a special (or one side of a tie) that an
  // assignment in front of a command changes in place: its value and
  // flags are put back on the innermost parameter of that name when the
  // command's prefix scope ends (restore_params).
  // False, with nothing saved, when the current scope is no prefix scope.
  bool save_in_place(const Param& p);
  // typeset making a function's local over `copy`, a prefix assignment's
  // copy of a parameter outside the function: zsh had assigned that
  // parameter in place, and its restore_params then finds the local.  The
  // copy goes; a `special` one's value goes to what it stands for (the
  // local is given back that one's value when the prefix scope ends); a
  // plain one's makes a global when it stands for nothing (the local is
  // unset then), else the local goes then.
  void release_copy(Param& copy, bool special);

  // Follows named reference `ref` (zsh's resolve_nameref_rec): each name
  // is found among the parameters of that name in the scope the reference
  // was bound to (its `base`), or with PM_UPPER below the reference's own
  // scope, and followed on while it is a set named reference.  `ref`
  // itself when it is no named reference, is unset or a placeholder;
  // `stop` when the chain comes back to it; null when the name isn't
  // defined there, or with `keep_last` the last reference of the chain
  // (but for PM_UPPER with nothing below).
  optref<Param> resolve_ref(Param& ref, const Param* stop = nullptr,
                            bool keep_last = false) noexcept;

  // What an assignment to `name` acts on (see Target).
  Target assign_target(strv name) noexcept;

  // Makes named reference `ref` refer to `name` (zsh's assignstrvalue on
  // one, then setscope): refused for a read-only reference or a name that
  // can't be referred to, and for one that would refer back to `ref`
  // (which then is unset).  WARN_NESTED_VAR warns of a reference to a
  // local of a scope inside its own.
  Result<void> set_ref(Param& ref, str name);
  // Binds `ref` again to the parameter its name finds now (zsh's
  // setscope), checking it doesn't refer back to itself.
  Result<void> bind_ref(Param& ref);
  // Whether `name` may be referred to (zsh's valid_refname): an
  // identifier, a positional parameter's number, or one of `! ? $ -`; for
  // `upper` (-u) not a positional parameter, $argv or $ARGC.
  static bool valid_ref_name(strv name, bool upper) noexcept;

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
  // key/value pairs.  `unique` false: the array's -U doesn't apply (the
  // words of a tie's scalar, which goes by its own -U).
  Result<void> set_array(
    strv name,
    vec<str> words,
    bool append = false,
    bool unique = true);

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
  // readonly parameter; a name that isn't set is fine.  A named reference
  // unsets what it stands for (nothing for a placeholder or a name not
  // defined); `unset -n` (`ref`) the reference itself.
  Result<void> unset(strv name, bool ref = false);
  // The error setting, making local or unsetting `name` is under
  // RESTRICTED (`PATH: restricted`), if it is one zsh restricts.
  opt<ShellError> restricted(strv name) const;
  // Unsets parameter `p` itself, wherever it is (zsh's unsetparam_pm).
  Result<void> unset_param(Param& p);

  // typeset -T: ties scalar `scalar` (in the scope it lives in) to the
  // array `array`, which holds the value: reading the scalar joins the
  // array with `sep`, assigning it splits the text into the array.  Both
  // get PM_TIED.
  void tie(Param& scalar, str array, char sep);
  // Marks the global specials `scalar` and `array`, which keep their own
  // getters, as tied (PM_TIED, each the other's partner): $ZSH_EVAL_CONTEXT
  // and $zsh_eval_context.
  void tie_names(const str& scalar, const str& array);
  // Ends the user's tie `p` is one side of (zsh's resetparam): `p` stays
  // where it is, a plain parameter with no handlers, and the other side is
  // unset; refused (nothing changed) when the other side is read-only.
  Result<void> untie(Param& p);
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
  // `privates`: a caller's private parameters count too (the environment:
  // zsh keeps an exported private in it while it lives).
  void for_each(func<void(const Param&)> fn, func<bool(const Param&)> filter = {},
                bool privates = false) const;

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
  bool private_blocks(strv name) const noexcept { return private_blocker(name) != nullptr; }
  // The private parameter that blocks it, or null.
  const Param* private_blocker(strv name) const noexcept;
  // Makes `p` (a local of the current function) private, counted so that
  // private_blocks costs nothing while there are none.
  void mark_private(Param& p) noexcept;

  // Counts assignments to $PATH (and scopes ending with one), even those
  // that keep its text, so the command hash can be dropped on each, as zsh
  // does.
  s::uint64_t path_generation() const noexcept { return mPathGen; }
  // Counts what may change $histchars (an assignment to it or $HISTCHARS,
  // their setters, a scope begun or ended), for the history character
  // quoting reads per word.
  s::uint64_t hist_generation() const noexcept { return mHistGen; }
  void note_histchars() noexcept { ++mHistGen; }
  // Keeps `name`'s environment entry at `value` until it is assigned again
  // (zsh's environment holds what export_param read).
  void pin_env(const str& name, str value) { mEnvPinned[name] = s::move(value); }
  void unpin_env(strv name) {
    if (not mEnvPinned.empty()) mEnvPinned.erase(str(name));
  }
  // zsh's `home` is null: a shell not started as zsh had no $HOME from
  // the environment (no_home at startup), and none was assigned or unset
  // since.
  bool home_null() const noexcept { return mHomeNull; }
  void no_home() noexcept { mHomeNull = true; }
  // The shell's own idea of the current directory (zsh's pwd): set at
  // startup and by each change of directory, read by `~+`, a relative cd,
  // pwd, dirs and the prompt's %~ and %/.  $PWD is only set from it, so
  // assigning, unsetting or making it local changes neither.  A table no
  // shell started with reads the real directory the first time.
  const str& pwd() const {
    if (mPwd.empty()) read_pwd();
    return mPwd;
  }
  void set_pwd(str dir) { mPwd = s::move(dir); }
  // Runs the locale's setters (core/locale.h) for the assignments and
  // unsets of $LANG, $LC_ALL and $LC_* noted (note_assigned) and done
  // since: the table's own operations end with it, typeset calls it once
  // it has written a value.
  void flush_locale();
  // The exported values of the locale's variables (locale_variables(),
  // in its order) before the change a setter runs for: zsh's environment
  // then, which an assignment or unset updates only after it.
  const s::array<opt<str>, LOCALE_VARIABLES>& locale_environment() const noexcept {
    return mLocaleEnv;
  }
  // Off while the environment is imported: zsh runs no setter for it.
  void locale_setters(bool on) noexcept { mLocaleSetters = on; }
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
  // Errors of the references bound again as a scope ended (pop_scope): a
  // reference that came to refer to itself.  The caller ends the line.
  s::uint64_t ref_errors = 0;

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
  // WARN_CREATE_GLOBAL and WARN_NESTED_VAR (zsh's check_warn_pm), before
  // `name` is assigned as a `kind` (`scalar`, `array`, `numeric`): warns of
  // a global it makes in a function, or of a parameter of an enclosing
  // scope it sets (not with `nested` false: an element of one).  Nothing
  // to pay with both options off.
  void check_warn(strv name, const char* kind, bool nested = true) {
    if (warns()) warn_assign(name, kind, nested);
  }
  bool warns() const noexcept {
    return opts and (opts->get(OPT_WARNCREATEGLOBAL) or opts->get(OPT_WARNNESTEDVAR));
  }
  // Prints such a warning (`created`: of the first kind), if it is to be
  // given, naming the function; set by the shell.
  func<void(strv name, const char* kind, bool created)> warn_hook;
  // Whether assigning or unsetting `p` concerns a named directory: one it
  // stands for, or any under AUTO_NAME_DIRS in an interactive shell.
  bool tracks_named_dir(const Param& p) const noexcept;
  // ALL_EXPORT: what is created or assigned is exported (zsh's
  // createparam and assignstrvalue).
  bool all_export() const noexcept;
  // The attributes a parameter made by an assignment starts with.
  s::uint32_t new_flags() const noexcept { return all_export() ? +PM_EXPORTED : 0; }

protected:
  // Sets mPwd from getcwd(), else to `.` (see pwd).
  void read_pwd() const;
  // What a reference finds of a name (upscope): `param`, and whether
  // there is any parameter of that name (`any`).
  struct Found {
    optref<Param> param;
    bool          any = false;
  };
  // What an assignment acts on (assign_lookup): the parameter, if there
  // is one, and its name (or the name to create).
  struct Assigned {
    optref<Param> param;
    str           name;
  };

  // The array a tie's scalar reads and sets (see tie()).
  Param* tied_array(const str& array, bool special, int scope) noexcept;
  // unset() of the parameter `it` of scope `i`.
  Result<void> unset_at(int i, HashTable<Param>::iterator it);
  // The parameter named `name` a reference `ref` finds (zsh's upscope).
  Found upscope(const str& name, const Param& ref) noexcept;
  // The scope index `p` is stored in; -1 if it isn't.
  int scope_of(const Param& p) const noexcept;
  // The reference `ref` is bound to `base` (zsh's setscope_base); one
  // bound to a scope inside its own is bound again when that scope ends.
  void set_ref_base(Param& ref, int base) {
    ref.base = base;
    if (int at = base > ref.scope ? scope_of(ref) : -1; at >= 0)
      mScopeRefs.emplace_back(base, at, ref.name);
  }
  // lookup() for an assignment to `name`: through its named references
  // to the parameter they stand for.  A reference that finds nothing (-u)
  // fails quietly.  `get` false: no getter runs (a tie's scalar still
  // says whether its array is set).
  Result<Assigned> assign_lookup(strv name, bool get = true);
  // Whether a local of the same name hides `p`.
  bool hidden(const Param& p) noexcept {
    auto r = lookup_ref(p.name);
    return not r or &r->get() != &p;
  }
  // pop_scope(): the references bound to the scope that ended.
  void rebind_refs();
  // Takes locale_environment() from the exported parameters.
  void snapshot_locale_environment();
  // Whether what `name` finds runs the locale's setter: not a function's
  // hidden local of it (zsh's typeset_single makes that a plain one).
  bool locale_setter(strv name);

private:
  // What a prefix scope ending puts back (save_in_place, release_copy).
  struct PrefixRestore {
    enum class Kind : s::uint8_t {
      Value,    // the saved value and flags, through the setter
      Tie,      // a tie's scalar: its array's words, and its flags
      Remove,   // the local goes (zsh's saved copy takes its place)
      Unset,    // the local is unset (zsh's removelist)
    };
    ParamValue  value;
    str         name;
    int         scope = 0;   // the prefix scope's index
    s::uint32_t flags = 0;
    Kind        kind  = Kind::Value;
  };

  // locale_setter for the parameter `p`.
  bool locale_setter_of(const Param& p) const noexcept;
  // check_warn's work, with an option on.
  void warn_assign(strv name, const char* kind, bool nested);
  // Records the parameter seen from here as the last writer of `name`
  // (mEnvOwner).
  void note_env_owner(strv name);
  // pop_scope() of prefix scope `scope`: its restores, in the order made.
  void restore_prefix(int scope);

  // mScopes[0] = global; mScopes.back() = innermost local
  vec<HashTable<Param>> mScopes;
  vec<int>              mPrefixScopes;   // indexes of prefix scopes, ascending
  vec<PrefixRestore>    mPrefixRestores;   // by scope, ascending
  umap<str, str>        mEnvPinned;   // environment entries kept as they were
  HashTable<str>        mTies;        // each side of a tie → the other side
  // The mTies entries a function's tie replaced (a local `typeset -T Y x`
  // over the global X and x): its scope, the name and the old partner,
  // put back when the scope ends.
  vec<s::tuple<int, str, str>> mTieShadows;
  umap<str, s::pair<vec<str>, str>> mShared;   // share_string: name → (group, storage)
  HashTable<Param>*     mCapture = nullptr;
  s::uint64_t           mPathGen = 0;
  s::uint64_t           mHistGen = 0;
  vec<str>              mLocalePending;   // noted, for flush_locale
  s::array<opt<str>, LOCALE_VARIABLES> mLocaleEnv;   // see locale_environment
  s::uint64_t           mPrivates = 0;   // live PM_PRIVATE parameters
  // While private parameters live: the scope of the parameter that last
  // wrote each name (note_assigned), which decides its environment entry
  // as zsh's one environ entry per name does (make_envp).
  HashTable<int>        mEnvOwner;
  // References bound to a scope inside their own (zsh's scoperefs): bound
  // again when that scope ends.  Each is (base, scope index, name).
  vec<s::tuple<int, int, str>> mScopeRefs;
  NamedDirs             mNamedDirs;
  mutable str           mPwd;   // see pwd
  int                   mNoRefs = 0;     // NoRefs alive
  bool                  mLocaleSetters = true;   // see locale_setters
  bool                  mHomeNull = false;   // see home_null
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
