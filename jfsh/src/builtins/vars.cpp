// Parameter builtins: typeset and its variants (local, declare, integer,
// float, export, readonly), and unset.

#include <cctype>
#include <cstdio>

#include <algorithm>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/subst.h>
#include <jfsh/glob/glob.h>
#include <jfsh/modules/private.h>

namespace jfsh {

namespace {

// Attributes typeset can give a parameter, from its option letters.
struct TypesetAttrs {
  opt<int>    base{};   // -i N (output base), -F N / -E N (digits)
  // -L N, -R N, -Z N: the width each gave (the first of them that is on
  // counts, as zsh's typeset_setwidth).
  opt<int>    width_left{};
  opt<int>    width_right{};
  opt<int>    width_zero{};
  s::uint32_t on     = 0;   // PM_EXPORTED, PM_READONLY, PM_UPPER, PM_LOWER, …
  s::uint32_t off    = 0;
  // The types taken away: +i PM_INTEGER, +F PM_FLOAT, +E PM_EFLOAT, +a
  // PM_ARRAY, +A PM_HASH (see type_bits).
  s::uint32_t off_types = 0;
  char        type   = 0;   // 'a', 'A', 'i' or 'F'; 0 for scalar
  bool        global = false;
  bool        print  = false;      // -p
  bool        lines  = false;      // -p1: elements on lines of their own
  bool        no_list = false;     // -t, -k, -z: flags no parameter has here
  bool        off_array = false;   // +a / +A
  bool        names_only = false;  // a bare `+`
  bool        pattern = false;     // -m
  bool        functions = false;   // -f
  bool        tie    = false;      // -T
  // `export -p` / `readonly -p` under POSIX_BUILTINS (but in ksh
  // emulation): zsh's PRINT_POSIX_EXPORT / PRINT_POSIX_READONLY.
  char        posix_list = 0;      // 'x' or 'r'
  // A name before this one failed (zsh's errflag): a number value is 0,
  // as zsh's matheval gives under errflag.
  bool        errflag = false;
  // The name is what a named reference stands for: it isn't followed again.
  bool        through_ref = false;
};

vec<str> unique(vec<str> words) {
  vec<str> out;
  for (auto& w : words)
    if (s::find(out.begin(), out.end(), w) == out.end()) out.push_back(s::move(w));
  return out;
}

// zsh's PM_READONLY_SPECIAL parameters that are names ($ARGC, $status and
// $zsh_eval_context only in zsh's emulation, where they are special).
static bool readonly_special(strv name, const ExecContext& ctx) {
  for (strv n : {"HISTCMD", "LINENO", "PPID", "TTYIDLE", "ZSH_EVAL_CONTEXT", "ZSH_SUBSHELL"})
    if (name == n) return true;
  return ctx.zsh_params and (name == "ARGC" or name == "status" or name == "zsh_eval_context");
}

// `p`'s type as TypesetAttrs::off_types names it: a float made with -E is
// PM_EFLOAT, one made with -F PM_FLOAT.
static s::uint32_t type_bits(const Param& p) {
  if (p.is_float()) return (p.flags & PM_EFLOAT) ? +PM_EFLOAT : +PM_FLOAT;
  return p.flags & (PM_INTEGER | PM_ARRAY | PM_HASH);
}

// Whether what typeset acts on for `name` counts as one of zsh's specials
// (zsh_special_param): the parameter of the scope it declares in, or the
// new local it makes there (zsh_special_local, over the parameter that
// local hides).  zsh refuses another type, an array or a tie for one, and
// never leaves one PM_DEFAULTED.
static bool typeset_special(strv name, const TypesetAttrs& attrs, ExecContext& ctx) {
  auto& params = ctx.params;
  bool local = not attrs.global and params.local_scope() > 0;
  auto here = local ? params.lookup_local(name) : params.lookup_ref(name);
  if (here or not local) return zsh_special_param(here ? &here->get() : nullptr, name);
  auto outer = params.lookup_ref(name);
  return zsh_special_local(outer ? &outer->get() : nullptr, name, attrs.on, attrs.off);
}

// typeset_one's status for a failure zsh only warns of (zwarnnam): the
// status is 1, but the command line goes on.
constexpr int TYPESET_WARNED = -1;

// Declares or updates one `name` / `name=value` argument of typeset.
static int typeset_one_param(strv cmd, strv arg, const TypesetAttrs& attrs, ExecContext& ctx);

bool ro_by_design(const Param& p);

// The name typeset acts on for `name`: what a named reference of the
// scope typeset declares in stands for (see typeset_one_param).
static str typeset_target(const str& name, const TypesetAttrs& attrs, ExecContext& ctx) {
  auto raw = ctx.params.lookup_ref(name);
  if (not raw or not raw->get().is_nameref() or (attrs.off & PM_NAMEREF)) return name;
  bool local = not attrs.global and ctx.params.local_scope() > 0;
  if (local and raw->get().scope != ctx.params.local_scope()) return name;
  auto t = ctx.params.assign_target(name);
  return t.lost or (t.param and t.param->is_nameref()) ? name : t.name;
}

// typeset -n: declares or updates named reference `name`, `name=ref`
// making it refer to `ref` (zsh 5.10's typeset_single with PM_NAMEREF).
// An existing reference of this scope (or, with -g or outside functions,
// the innermost) is updated; another parameter there becomes one, its
// value the name it refers to; else a new one is made, local in a
// function unless -g.  No name makes a placeholder.
static int typeset_nameref(strv cmd, strv arg, const TypesetAttrs& attrs, ExecContext& ctx) {
  auto& params = ctx.params;
  s::size_t eq = arg.find('=');
  bool has_value = eq != strv::npos;
  str  name(arg.substr(0, has_value ? eq : arg.size()));
  str  value = has_value ? str(arg.substr(eq + 1)) : str{};
  auto fatal = [&](const str& msg) {
    builtin_error(cmd, msg);
    ctx.aborting = true;
    return 1;
  };
  if (ctx.typeset_array) return builtin_error(cmd, name + ": inconsistent type for assignment");
  if (name.find('[') != str::npos) return fatal(name + ": reference variable cannot be an array");
  if (not is_identifier(name, ctx.opts.wide_idents())) {
    bool digit = not name.empty() and s::isdigit(static_cast<unsigned char>(name[0]));
    return builtin_error(cmd, (digit ? "not an identifier: " : "not valid in this context: ")
                                  + name);
  }
  bool local = not attrs.global and params.local_scope() > 0;
  s::uint32_t on = attrs.on & ~(PM_NAMEREF | PM_READONLY);
  s::uint32_t keep = 0;   // read-only, exported: kept from a parameter made a reference
  auto raw = params.lookup_ref(name);
  Param* pm = raw ? &raw->get() : nullptr;
  bool use = pm and pm->is_set() and (not local or pm->scope == params.local_scope());
  // A special parameter can't become a reference, nor can a new
  // reference hide one but with -h (zsh's typeset_single: the special's
  // type change).  (jfsh keeps some of zsh's specials, and their locals,
  // as plain parameters: zsh_special_param, zsh_special_local.)
  const Param* plain = pm and not pm->is_nameref() ? pm : nullptr;
  bool special = use ? plain and zsh_special_param(plain, name)
                     : not (pm and pm->is_nameref())
                       and zsh_special_local(plain, name, attrs.on, attrs.off);
  if (special) return fatal(name + ": can't change type of a special parameter");
  if (use and not pm->is_nameref()) {
    // Another parameter becomes a reference, its value (unless one is
    // given) the name: made anew in its scope.
    if (pm->flags & PM_SPECIAL) return fatal(name + ": can't change type of a special parameter");
    if (pm->flags & PM_AUTOLOAD) return fatal(name + ": can't change type of autoloaded parameter");
    if (not has_value and not pm->is_array() and not pm->is_hash()) {
      value = pm->scalar();
      has_value = true;
    }
    keep = pm->flags & (PM_READONLY | PM_EXPORTED) & ~attrs.off;
    pm->flags &= ~PM_READONLY;
    (void)params.unset_param(*pm);
    use = false;
  }
  if (use) {
    // A reference of this scope: its attributes, and the name it refers to.
    if (pm->is_readonly() and not (attrs.off & PM_READONLY))
      return fatal(name + ": read-only reference");
    pm->flags = (pm->flags | on) & ~attrs.off;
  } else {
    // A new one, where `typeset` makes parameters: an unset one of this
    // scope (with -g, the innermost) is used.
    auto old = local ? params.lookup_local(name) : params.lookup_ref(name);
    s::uint32_t local_flag = 0;
    if (old and not old->get().is_set()) {
      pm = &old->get();
      local_flag = pm->flags & PM_LOCAL;
    } else if (local) {
      pm = &params.declare_local(name);
      local_flag = ctx.func_depth > 0 ? +PM_LOCAL : 0u;
    } else {
      Param fresh;
      fresh.name = name;
      params.put_global(s::move(fresh));
      pm = &params.lookup_ref(name)->get();
    }
    pm->value = str{};
    pm->base  = 0;
    pm->width = 0;
    pm->handlers.reset();
    pm->flags = PM_NAMEREF | (on & ~attrs.off) | (keep & ~PM_READONLY) | local_flag;
    // A placeholder under TYPESET_TO_UNSET is unset (zsh's PM_DEFAULTED).
    if (not has_value and ctx.opts.get(OPT_TYPESETTOUNSET)) pm->flags |= PM_DEFAULTED;
    params.note_assigned(name);
  }
  if (has_value) {
    if (auto r = params.set_ref(*pm, s::move(value)); not r) {
      zwarn(r.error());
      ctx.aborting = true;
      return 1;
    }
  }
  pm->flags |= (attrs.on | keep) & PM_READONLY;
  return 0;
}

// typeset_one_param, but a new local whose special's setter failed
// (`local UID=1`) ends the line with the function's status 0, as zsh's
// typeset_single does (elsewhere the failure makes the command's status 1).
int typeset_one(strv cmd, strv arg, const TypesetAttrs& attrs, ExecContext& ctx) {
  if (attrs.on & PM_NAMEREF) return typeset_nameref(cmd, arg, attrs, ctx);
  str name(arg.substr(0, arg.find('=')));
  bool new_local = ctx.func_depth > 0 and not attrs.global
               and not ctx.params.lookup_local(name);
  auto failures = ctx.params.lookup_failures;
  int rc = typeset_one_param(cmd, arg, attrs, ctx);
  // A value it wrote, or a local it made, of $LANG or an $LC_*: its
  // setter runs now (zsh's typeset_single assigns through it).
  ctx.params.flush_locale();
  if (new_local and ctx.params.lookup_failures != failures and ctx.lookup_failing())
    ctx.params.lookup_failures = failures;
  return rc;
}

static int typeset_one_param(strv cmd, strv arg, const TypesetAttrs& attrs,
                             ExecContext& ctx) {
  s::size_t eq = arg.find('=');
  bool has_value = eq != strv::npos;
  // `x+=v` is no assignment to typeset: `x+` is refused as a name below,
  // as zsh does.
  str  name(arg.substr(0, has_value ? eq : arg.size()));
  str  value = has_value ? str(arg.substr(eq + 1)) : str{};
  // `name[sub]=value` sets an element of a parameter that exists in the
  // scope typeset declares in, as an assignment would.
  // `name[sub]+=value` gets the same checks, then isn't an identifier.
  auto lb = name.find('[');
  bool element = lb != str::npos and lb > 0
                 and is_identifier(strv(name).substr(0, lb), ctx.opts.wide_idents())
                 and (name.ends_with(']') or name.ends_with("]+"));
  if (element) {
    str base = name.substr(0, lb);
    auto fail = [&](const str& msg) {
      builtin_error(cmd, msg);
      ctx.aborting = ctx.abort_line = true;
      return 1;
    };
    // bin_typeset's order: read-only first, then local.
    if (attrs.on & PM_READONLY) return fail(name + ": can't create readonly array elements");
    if (not attrs.global and ctx.params.local_scope() > 0 and not ctx.params.lookup_local(base))
      return fail(name + ": can't create local array elements");
  }
  if (element and name.back() == ']') {
    str base = name.substr(0, lb);
    auto not_ident = [&] {
      zwarnf("not an identifier: %s", name.c_str());
      ctx.aborting = ctx.abort_line = true;
      return 1;
    };
    // Nor is one whose subscript ends before the last `]`, or doesn't
    // (zsh's parse_subscript); an empty one is refused below.
    if (lb + 2 < name.size() and math_text_end(name, lb + 1, ']') != name.size() - 1)
      return not_ident();
    // An array value, `name[sub]=(…)`, is a slice's (zsh's assignaparam).
    const Assignment* array = ctx.typeset_array ? ctx.typeset_array->value : nullptr;
    // A scalar value for an array or association type is refused, as an
    // array value for another type is (zsh's bin_typeset).
    if (array ? (attrs.type and attrs.type != 'a') : (attrs.type == 'a' or attrs.type == 'A'))
      return builtin_error(cmd, name + ": inconsistent type for assignment");
    // (With no value it is set empty: zsh's assignsparam of "".)
    if (attrs.type and not array)
      return builtin_error(cmd, name + ": inconsistent array element or slice assignment");
    // An empty subscript is none either (`typeset a[$e]=y`), once the
    // type is checked.
    if (lb + 2 == name.size()) return not_ident();
    Assignment a;
    if (array) {
      a = *array;
    } else {
      // The subscript is expanded again, as zsh's getarg does (`typeset
      // 'h[$k]'=v` is $k's key); flags stay as written.
      a.name = name;
      Expander ex(*ctx.executor, ctx);
      if (auto r = expand_subscript(ex, a); not r) {
        zwarn(r.error());
        ctx.aborting = ctx.abort_line = true;
        return 1;
      }
      a.value = s::move(value);
    }
    auto target = ctx.params.lookup(a.name);
    bool readonly = target and target->get().is_readonly();
    if (auto r = ctx.executor->assign_expanded(a); not r) {
      // zsh's zerr from the assignment: the line ends; the status is 1
      // only for a read-only parameter (its error sets it), else 0.
      zwarn(r.error());
      ctx.aborting = ctx.abort_line = true;
      return readonly ? 1 : 0;
    }
    return 0;
  }
  // ($0 is a parameter, zsh's argzero.)
  if (not is_identifier(name, ctx.opts.wide_idents()) and name != "0") {
    // A value for one of the punctuation specials ($#, $?, …) is zsh's
    // zerr: the line ends.
    if (has_value and name.size() == 1 and strv("#?!$*@").find(name[0]) != strv::npos) {
      zwarnf("not an identifier: %s", name.c_str());
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    // A subscript that isn't an element assignment (`h[k]+=v`) is zsh's
    // zerr from the assignment's parse: it ends the line.
    if (name.find('[') != str::npos) {
      zwarnf("not an identifier: %s", name.c_str());
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    bool digit = not name.empty() and s::isdigit(static_cast<unsigned char>(name[0]));
    return builtin_error(cmd, (digit ? "not an identifier: " : "not valid in this context: ")
                                  + name);
  }
  // A named reference of this scope (any, with -g or outside functions)
  // stands for what it refers to (zsh's typeset_single): typeset acts on
  // that name as on one given here, so in a function a reference to a
  // caller's parameter makes a local of that name.  A placeholder takes no
  // attribute but -r, and a name to refer to; +n makes the reference a
  // scalar whose value is the name.
  if (auto raw = ctx.params.lookup_ref(name); raw and raw->get().is_nameref()
                                              and not attrs.through_ref) {
    Param& ref = raw->get();
    bool local = not attrs.global and ctx.params.local_scope() > 0;
    if (not local or ref.scope == ctx.params.local_scope()) {
      if (attrs.off & PM_NAMEREF) {
        // (Its value is the name already.)
        ref.base  = 0;
        ref.flags = PM_SCALAR | (ref.flags & (PM_READONLY | PM_EXPORTED | PM_LOCAL));
      } else {
        auto t = ctx.params.assign_target(name);
        // A -u reference that finds nothing: zsh's createparam fails, saying
        // so only for a number or width attribute.
        if (t.lost) {
          if (attrs.type == 'i' or attrs.type == 'F' or (attrs.on & PM_PADDED))
            return builtin_error(cmd, name + ": can't change parameter attribute");
          return TYPESET_WARNED;
        }
        if (t.param and t.param->is_nameref()) {
          Param& ph = *t.param;
          if (attrs.type or ctx.typeset_array or (attrs.on & ~PM_READONLY)) {
            zwarnnamf(cmd, "%s: can't change type of a named reference", ph.name.c_str());
            return TYPESET_WARNED;
          }
          if (ph.is_readonly() and not (attrs.off & PM_READONLY)) {
            ctx.aborting = true;
            return builtin_error(cmd, ph.name + ": read-only reference");
          }
          ph.flags &= ~attrs.off;
          if (has_value) {
            if (auto r = ctx.params.set_ref(ph, s::move(value)); not r) {
              zwarn(r.error());
              ctx.aborting = true;
              return 1;
            }
          }
          ph.flags |= attrs.on & PM_READONLY;
          return 0;
        }
        TypesetAttrs through = attrs;
        through.through_ref = true;
        return typeset_one_param(cmd, has_value ? t.name + "=" + value : t.name, through, ctx);
      }
    }
  }
  // A module's parameter not loaded yet keeps its type (zsh's
  // typeset_single).  Its module comes in only for a value or -x (zsh's
  // export_param reads it); other attributes leave the mark as it is.
  // A new local in a function just hides it.
  bool autoload_mark = false;
  if (auto raw = ctx.params.lookup_raw(name); raw and (raw->get().flags & PM_AUTOLOAD)) {
    autoload_mark = true;
    if (attrs.global or ctx.params.local_scope() == 0) {
      if (attrs.type)
        return builtin_error(cmd, name + ": can't change type of autoloaded parameter");
      if (not has_value and not (attrs.on & PM_EXPORTED)) return 0;
      auto failures = ctx.params.lookup_failures;
      (void)ctx.params.lookup_noget(name);
      // Its module came without it: zsh's typeset_single fails.
      if (ctx.params.lookup_failures != failures) return 1;
      autoload_mark = false;
    }
  }
  // Under RESTRICTED it can only be shown (zsh's typeset_single, a zerrnam
  // that ends the line; the status 0).
  if (auto e = ctx.params.restricted(name)) {
    bool local = not attrs.global and ctx.params.local_scope() > 0;
    if (has_value or ctx.typeset_array or attrs.type or attrs.on or attrs.off or attrs.off_types
        or attrs.width_left or attrs.width_right or attrs.width_zero or attrs.base or local) {
      zwarnnam(cmd, e->message);
      ctx.aborting = true;
      return 0;
    }
  }
  // A mark whose module didn't load is tried once (one message).
  bool tried = not autoload_mark and ctx.params.lookup_raw(name)
               and (ctx.params.lookup_raw(name)->get().flags & PM_AUTOLOAD);
  auto existing = attrs.global ? (tried ? ctx.params.lookup_raw(name) : ctx.params.lookup(name))
                               : ctx.params.lookup_local(name);
  // A prefix assignment's copy of a parameter outside the function (`x=5
  // local x`, `IFS=: eval 'local IFS'`) is no local of it: zsh assigned
  // that parameter in place and makes the local over it.
  while (not attrs.global and existing and ctx.params.local_scope() > 0
         and existing->get().scope < ctx.params.local_scope()
         and ctx.params.in_prefix_scope(existing->get())) {
    auto below = ctx.params.lookup_below_prefix(name);
    ctx.params.release_copy(existing->get(),
                            zsh_special_param(below ? &below->get() : nullptr, name));
    existing = ctx.params.lookup_local(name);
  }
  // One TYPESET_TO_UNSET left unset is made anew, as an unset one (zsh's
  // createparam): its type and attributes go, read-only and exported too.
  if (existing and existing->get().is_defaulted()
      and not zsh_special_param(&existing->get(), name)
      and not (existing->get().flags & PM_TIED)) {
    Param& d = existing->get();
    d.flags = PM_SCALAR | PM_UNSET | (d.flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE | PM_ZSH_SPECIAL));
    d.value = str{};
    d.base  = 0;
    d.width = 0;
    d.handlers.reset();
  }
  // `typeset +r` takes the attribute away, except from a special; a
  // read-only special (a function's local of one too) keeps its type
  // unless a number becomes another base (the type rule below).
  bool ro_special_param = existing and existing->get().is_readonly()
                      and (existing->get().flags & PM_SPECIAL);
  if (ro_special_param and (attrs.off & PM_READONLY))
    return builtin_error(cmd, name + ": can't change type of a special parameter");
  // A read-only parameter can be given another type, which makes it anew
  // with a value if one is given, and still read-only (zsh's
  // typeset_single); its value alone it can't change.
  // (An array value, `name=(…)`, is assigned once typeset returns.)
  const Param* ep = existing ? &existing->get() : nullptr;
  bool array_value = ctx.typeset_array != nullptr;
  // Taking its type away (+i, +F, +E, +a, +A) makes the parameter anew
  // (zsh's typeset_single), in the scope it had: a scalar, which keeps the
  // value of a number when none is given, still read-only and exported.
  // A special's type stays, a private one's too (zsh's makeprivate makes
  // it special).  An array value makes a number an array; an array or
  // association it can't take once +a or +A took the type.
  if (ep and ep->is_set() and not attrs.type and (attrs.off_types & type_bits(*ep))) {
    if (ep->flags & (PM_SPECIAL | PM_PRIVATE))
      return builtin_error(cmd, name + ": can't change type of a special parameter");
    if (array_value and (attrs.off_types & type_bits(*ep) & (PM_ARRAY | PM_HASH)))
      return builtin_error(cmd, name + ": inconsistent type for assignment");
    TypesetAttrs made = attrs;
    made.off_types = 0;
    made.off_array = false;
    made.on |= ep->flags & (PM_READONLY | PM_EXPORTED) & ~attrs.off;
    str made_arg(arg);
    if (not has_value and not array_value and not ep->is_array() and not ep->is_hash())
      made_arg = name + "=" + ep->scalar();
    existing->get().flags &= ~PM_READONLY;
    if (auto r = ctx.params.unset_param(existing->get()); not r) {
      zwarn(r.error());
      ctx.aborting = true;
      return 1;
    }
    return typeset_one_param(cmd, made_arg, made, ctx);
  }
  // A value that doesn't fit the type given, or the parameter's own, is
  // refused before anything changes (zsh's typeset_single): an array value
  // without -a or -A makes an array (but of an array or association), a
  // number type takes no array value, and a change of type makes the
  // parameter anew.  (Specials have their own rules below.)
  if ((has_value or array_value) and not (ep and (ep->flags & PM_SPECIAL))) {
    bool use = ep and ep->is_set();
    bool use_arrayish = use and (ep->is_array() or ep->is_hash());
    char type = attrs.type;
    if (array_value and not type and not use_arrayish) type = 'a';
    if (use and array_value and not use_arrayish) {
      if (type == 'i' or type == 'F')
        return builtin_error(cmd, name + ": can't assign array value to non-array");
      use = false;
    }
    if (use and type
        and ((type == 'a') != ep->is_array() or (type == 'A') != ep->is_hash()
             or (type == 'i') != ep->is_integer() or (type == 'F') != ep->is_float()))
      use = false;
    bool arrayish = use ? use_arrayish : type == 'a' or type == 'A';
    if (array_value != arrayish)
      return builtin_error(cmd, name + ": inconsistent type for assignment");
  }
  // An array value without -a or -A makes an array (`typeset -r q=1;
  // typeset q=(2)`, a new local), but of an array or association.
  if (array_value and not attrs.type
      and not (ep and ep->is_set() and (ep->is_array() or ep->is_hash()))) {
    TypesetAttrs as_array = attrs;
    as_array.type = 'a';
    return typeset_one_param(cmd, arg, as_array, ctx);
  }
  bool type_change = ep and ((attrs.type == 'a' and not ep->is_array())
                             or (attrs.type == 'A' and not ep->is_hash())
                             or (attrs.type == 'i' and not ep->is_integer())
                             or (attrs.type == 'F' and not ep->is_float()));
  // Under POSIX_BUILTINS a read-only parameter typeset keeps (no other
  // type) can't be declared again without -r, but by export (zsh's
  // typeset_single): `typeset +r ro` is zsh's zerr.
  if (ep and ep->is_readonly() and ctx.opts.get(OPT_POSIXBUILTINS) and not type_change
      and not (attrs.on & PM_READONLY) and cmd != "export") {
    zwarnf("read-only variable: %s", name.c_str());
    ctx.aborting = true;
    return 1;
  }
  if (ep and ep->is_readonly() and (has_value or array_value) and not (attrs.off & PM_READONLY)
      and (ro_special_param or not type_change)) {
    zwarnf("read-only variable: %s", name.c_str());
    return 1;
  }
  // Another type for one side of a user's tie (typeset -T) ends the tie,
  // the other side gone, as an unset does; this side is made anew.
  // A read-only side stays read-only (and exported), its value carried
  // to a number type; a read-only other side can't go (zsh's error from
  // its unset, which leaves typeset's status 0 and the tie as it was).
  if (type_change and (ep->flags & PM_TIED) and not (ep->flags & PM_SPECIAL)) {
    auto partner = ctx.params.tied_partner(name);
    auto other = partner ? ctx.params.lookup_raw(*partner) : s::nullopt;
    if (other and other->get().is_readonly()) {
      zwarnf("read-only variable: %s", partner->c_str());
      ctx.aborting = true;
      return 0;
    }
    if (not ep->is_readonly()) {
      if (auto r = ctx.params.unset(name); r) return typeset_one_param(cmd, arg, attrs, ctx);
    } else if (partner) {
      TypesetAttrs made = attrs;
      made.on |= ep->flags & (PM_READONLY | PM_EXPORTED) & ~attrs.off;
      str made_arg(arg);
      if (not has_value and not array_value and ep->is_scalar() and attrs.type != 'a'
          and attrs.type != 'A')
        made_arg = name + "=" + (ep->handlers and ep->handlers->get_scalar
                                     ? ep->handlers->get_scalar() : ep->scalar());
      existing->get().flags &= ~PM_READONLY;
      if (auto r = ctx.params.unset(name); r) return typeset_one_param(cmd, made_arg, made, ctx);
    }
  }
  Param* p = existing ? &existing->get() : nullptr;
  bool created = not p;   // made below: a new local (or global)
  // Under TYPESET_TO_UNSET one typeset makes (or makes again, being unset)
  // with no value stays unset (zsh's PM_DEFAULTED): a special keeps its.
  // So is one whose type changes to or from an array or association,
  // which keeps no value.
  // (Whether it counts as one of zsh's specials: see typeset_special.)
  bool hidden_special = typeset_special(name, attrs, ctx);
  // One of zsh's specials jfsh keeps as a plain parameter, unset (at the
  // start, or by the user: jfsh drops its node) or not there, stays unset
  // outside a new local: zsh keeps its node, unset, and typeset with no
  // value doesn't set it.  (Not one zsh always has set that jfsh doesn't
  // keep: zsh_special_not_kept.)
  bool special_stays_unset = hidden_special and not has_value and not array_value
                             and not zsh_special_not_kept(name)
                             and (not p or (not p->is_set() and not (p->flags & PM_SPECIAL)))
                             and (attrs.global or ctx.params.local_scope() == 0
                                  or (p and p->scope == ctx.params.local_scope()));
  bool defaulted = ctx.opts.get(OPT_TYPESETTOUNSET) and not has_value and not array_value
                   and not hidden_special
                   and (not p or not p->is_set()
                        or (type_change and (p->is_array() or p->is_hash() or attrs.type == 'a'
                                             or attrs.type == 'A')));
  // Under POSIX_BUILTINS `export x` or `readonly x` of a name not set
  // leaves it unset (zsh's typeset_single).
  bool posix_unset = ctx.opts.get(OPT_POSIXBUILTINS) and not has_value
                     and (attrs.on & (PM_READONLY | PM_EXPORTED)) and (not p or not p->is_set());
  // A special keeps its type (zsh's typeset_single): no special becomes an
  // array, a string one ($PS1, $histchars) no number either, and an
  // integer one (but $SECONDS) no float.
  // A new local that -h makes plain takes any type (zsh's typeset_single
  // makes no special of it).
  bool plain_local = not existing and (attrs.on & PM_HIDE) and not attrs.global
                     and ctx.params.local_scope() > 0;
  if (attrs.type and not plain_local) {
    auto sp = existing ? existing : tried ? ctx.params.lookup_raw(name) : ctx.params.lookup(name);
    bool string = sp and not sp->get().is_integer() and not sp->get().is_float();
    bool special = sp and sp->get().scalar_special();
    bool integer = sp and sp->get().is_integer() and name != "SECONDS";
    // A special array ($path, $argv, $pipestatus) stays an array.
    bool array = sp and (sp->get().flags & PM_SPECIAL) and sp->get().is_array();
    // A private parameter is a special one in zsh (makeprivate): it keeps
    // its type, whatever that is.
    const Param* pp = sp and (sp->get().flags & PM_PRIVATE) ? &sp->get() : nullptr;
    char now = not pp ? 0 : pp->is_array() ? 'a' : pp->is_hash() ? 'A'
             : pp->is_integer() ? 'i' : pp->is_float() ? 'F' : 0;
    if ((special and (attrs.type == 'a' or attrs.type == 'A' or string
                      or (integer and attrs.type == 'F')))
        or (array and attrs.type != 'a') or (pp and attrs.type != now))
      return builtin_error(cmd, name + ": can't change type of a special parameter");
    // One of zsh's specials jfsh keeps as a plain parameter keeps zsh's
    // type: a string one takes none, an integer one -i only (but a local
    // made plain: typeset_special).
    if (not special and not array and not (sp and (sp->get().flags & PM_SPECIAL))
        and hidden_special) {
      strv t = zsh_special_type(name);
      bool scalar = t == "scalar" or t == "integer";
      // (A new local is made as a special anew: its type change first.)
      bool new_local = not attrs.global and ctx.params.local_scope() > 0 and not existing;
      if (scalar and ctx.typeset_array and not new_local)
        return builtin_error(cmd, name + ": can't assign array value to non-array special");
      if (t == "scalar" or (t == "integer" and attrs.type != 'i')
          or (t == "array" and attrs.type != 'a'))
        return builtin_error(cmd, name + ": can't change type of a special parameter");
    }
  }
  if (not p) {
    // A new local is not exported (unless -x), even when the parameter it
    // hides is, as in zsh: children see the local's absence.
    // (A special that -h hides isn't read: $RANDOM keeps its number.)
    optref<Param> outer = autoload_mark ? optref<Param>{}
                        : tried ? ctx.params.lookup_raw(name)
                        : (attrs.on & PM_HIDE) ? ctx.params.lookup_noget(name)
                                               : ctx.params.lookup(name);
    if (attrs.global) {
      // A caller's private parameter can't be made global here: zsh's zerr.
      if (auto r = ctx.params.set_scalar(name, ""); not r) {
        zwarn(r.error());
        ctx.aborting = ctx.abort_line = true;
        return 1;
      }
      p = &ctx.params.lookup(name)->get();
    } else {
      // A special parameter stays special in the function, as in zsh
      // (unless -h, or it is a module's that hides, PM_HIDE, and +h
      // doesn't say otherwise): it starts empty and has its value back at
      // the end.  A view with no setter ($commands) just stays a view
      // (_command_names' `local -A +h commands`).
      // (Over a prefix assignment's copy, which has no handlers, what the
      // copy stands for: zsh's copy of a special is special.)
      optref<Param> below = outer and ctx.params.in_prefix_scope(outer->get())
                                ? ctx.params.lookup_below_prefix(name)
                                : outer;
      Param* special = below and (below->get().flags & PM_SPECIAL) and below->get().handlers
                           and not (attrs.on & PM_HIDE)
                           and (not (below->get().flags & PM_HIDE) or (attrs.off & PM_HIDE))
                       ? &below->get() : nullptr;
      // A value for a local of one of zsh's read-only specials
      // (PM_READONLY_SPECIAL) is refused: the line ends, and the function
      // with status 0 (typeset_single's zerr).  Without a value it is
      // made, read-only, with the special's value and type ($PPID's,
      // $LINENO's, $ZSH_SUBSHELL's).
      // `+r` can't take the attribute away.  (-h makes a plain one.)  A
      // special that is read-only otherwise (a module's, unhidden with +h:
      // $EPOCHSECONDS) keeps that too (typeset_single: "Readonlyness of
      // special parameters must be preserved").
      bool ro_special = not (attrs.on & PM_HIDE)
                    and (readonly_special(name, ctx)
                         or (special and (special->flags & PM_READONLY)));
      if (ro_special) {
        if (attrs.off & PM_READONLY) {
          builtin_error(cmd, name + ": can't change type of a special parameter");
          ctx.aborting = ctx.abort_line = true;
          return 1;
        }
        if (has_value) {
          zwarnf("read-only variable: %s", name.c_str());
          ctx.aborting = ctx.abort_line = true;
          return ctx.func_depth > 0 ? 0 : 1;
        }
      }
      // $UID and its kin are the process's own: a local keeps the value,
      // and only an assignment changes it (zsh's setuid).
      bool own_id = name == "UID" or name == "EUID" or name == "GID" or name == "EGID";
      bool settable = special and not own_id
                  and (special->handlers->set_scalar or special->handlers->set_array);
      // The value to put back is the getter's (zsh's copyparam), even for
      // a name that is unset: a name of a shared string reads the string.
      ParamValue saved = special ? special->value : ParamValue{};
      if (special and special->is_scalar() and special->handlers->get_scalar)
        saved = special->handlers->get_scalar();
      if (special and special->handlers->get_raw) saved = special->handlers->get_raw();
      s::uint32_t kind = special ? special->flags & (PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY
                                                     | PM_HASH)
                                 : PM_SCALAR;
      // (Its value, type and base are those of what it hides: the special
      // or a caller's local of it.)
      Param* plain_special = ro_special and not special and outer ? &outer->get() : nullptr;
      if (plain_special)
        kind = plain_special->flags & (PM_SCALAR | PM_INTEGER | PM_FLOAT | PM_ARRAY | PM_HASH);
      ParamValue plain_value = plain_special ? plain_special->value : ParamValue{};
      // One that has no code of its own ($LINES, $FUNCNEST): an integer from 0.
      bool plain_int = hidden_special and not special and not plain_special
                   and zsh_special_type(name) == "integer";
      if (plain_int) kind = PM_INTEGER;
      // The array of a tied special ($path, whose scalar has the getter)
      // makes a tied special array, empty but when the scalar is a local
      // of this scope: zsh's pair is one store, which that local took.
      Param* tied_array = not special and outer and not (attrs.on & PM_HIDE)
                          and (outer->get().flags & (PM_SPECIAL | PM_TIED | PM_HIDE))
                                  == (PM_SPECIAL | PM_TIED)
                          and outer->get().is_array() ? &outer->get() : nullptr;
      vec<str> tied_value;
      if (tied_array) {
        kind = PM_ARRAY;
        auto partner = ctx.params.tied_partner(name);
        auto sp = partner ? ctx.params.lookup_local(*partner) : s::nullopt;
        if (sp and (sp->get().flags & PM_SPECIAL) and sp->get().scope == ctx.params.local_scope())
          tied_value = tied_array->array();
      }
      int        base        = special ? special->base : plain_special ? plain_special->base : 0;
      p = &ctx.params.declare_local(name, kind | (ctx.func_depth ? +PM_LOCAL : 0));
      // (An integer special shows its base, `typeset -i10 -r PPID=…`,
      // unless -i gives none: `typeset -ir PPID=…`.)
      bool base10 = kind & PM_INTEGER;
      p->base = attrs.type == 'i' ? 0 : (base != 0 or not base10) ? base : 10;
      if (ro_special) p->flags |= PM_READONLY;
      if (plain_special) {
        p->flags |= PM_SPECIAL;
        p->value = s::move(plain_value);
      } else if (special) {
        p->handlers = s::make_unique<ParamHandlers>(*special->handlers);
        // (A tied one's local is still tied, as zsh's special local.)
        p->flags |= PM_SPECIAL | (special->flags & PM_TIED);
        p->value = special->value;
        if (settable) {
          p->restore = s::move(saved);
          if (p->is_array() and p->handlers->set_array) p->handlers->set_array({});
          else if (p->handlers->set_scalar)
            p->handlers->set_scalar(p->is_scalar() ? str{} : str("0"));
        }
      } else if (tied_array) {
        p->flags |= PM_SPECIAL | PM_TIED;
        p->set(s::move(tied_value));
      } else if (plain_int) {
        p->set(s::int64_t{0});
      } else {
        p->set(str{});
      }
    }
    if (attrs.type == 'i' and not has_value and not p->is_readonly()) p->set(s::int64_t{0});
    if (attrs.type == 'F' and not has_value and not p->is_readonly()) p->set(0.0);
  } else if (not p->is_set() and not has_value and not (p->flags & PM_SPECIAL)
             and not defaulted) {
    // `local x` after `unset x` sets it again, empty (an unset special,
    // RPS1 at the start, stays unset: `export RPS1`).
    p->set(str{});
  }
  // A change of type makes a new parameter (zsh's typeset_single): the
  // attributes not given now go (-h too), but read-only and exported.
  if (not created and not (p->flags & PM_SPECIAL)
      and ((attrs.type == 'a' and not p->is_array()) or (attrs.type == 'A' and not p->is_hash())
           or (attrs.type == 'i' and not p->is_integer())
           or (attrs.type == 'F' and not p->is_float()))) {
    p->flags &= ~(PM_UPPER | PM_LOWER | PM_UNIQUE | PM_PADDED | PM_TAGGED | PM_HIDEVAL
                  | (attrs.on & PM_HIDE ? 0 : +PM_HIDE));
    p->width = 0;
  }
  // (-u and -l map the case of what a substitution reads, not the value:
  // zsh's getstrvalue.)
  auto value_size = static_cast<int>(value.size());
  int last_base = -1;
  auto math = [&](strv text) {
    if (attrs.errflag) return MathNum::of(s::int64_t{0});
    MathOptions mo = math_options(ctx);
    mo.last_base = &last_base;
    auto v = math_eval(text, ctx.params, mo, &ctx.modules.math_funcs());
    // A bad expression is zsh's zerr: the line ends, the parameter is 0
    // and typeset doesn't fail for it.
    if (not v) {
      zwarn(v.error());
      ctx.aborting = true;
      return MathNum::of(s::int64_t{0});
    }
    return *v;
  };
  // Before the write, so the other exported names of a shared prompt
  // string keep the environment value they had.
  if (has_value) ctx.params.note_assigned(name);
  bool was_integer = p->is_integer(), was_float = p->is_float();
  // A module's parameter that isn't special (zsh/example's) is replaced by
  // a plain one when typeset gives it another type, as zsh's.
  if (p->handlers and not (p->flags & PM_SPECIAL)
      and ((attrs.type == 'a' and not p->is_array()) or (attrs.type == 'A' and not p->is_hash())
           or (attrs.type == 'i' and not p->is_integer())
           or (attrs.type == 'F' and not p->is_float())))
    p->handlers.reset();
  switch (attrs.type) {
    case 'a':
      // A parameter that becomes an array starts empty, as zsh makes a
      // new one for a change of type.
      if (has_value) p->set(vec<str>{value});
      else if (not p->is_array()) p->set(vec<str>{});
      break;
    case 'A':
      if (not p->is_hash()) p->set(umap<str, str>{});
      break;
    case 'i':
    case 'F':
      if (has_value or (attrs.type == 'i' ? not p->is_integer() : not p->is_float())) {
        MathNum v = math(has_value ? value : p->scalar());
        if (attrs.type == 'i') p->set(v.as_int());
        else                   p->set(v.as_float());
        // A special one ($OPTIND) takes it through its setter too.
        if (has_value and p->handlers and p->handlers->set_scalar)
          p->handlers->set_scalar(p->scalar());
      }
      break;
    default:
      // `typeset +a`: an array becomes an empty scalar.
      // (Only for the type it has: `+a` leaves an association, `+A` an
      // array, as zsh's chflags.)
      if (attrs.off_array and (attrs.off_types & type_bits(*p)) and not (p->flags & PM_SPECIAL))
        p->set(str{});
      if (has_value) {
        if (p->is_integer() or p->is_float()) {
          MathNum v = math(value);
          // A special one (a local $TRY_BLOCK_ERROR) takes it through its
          // setter, which its getter reads back.
          if (p->handlers and p->handlers->set_scalar)
            p->handlers->set_scalar(p->is_integer() ? s::to_string(v.as_int()) : p->scalar());
          if (p->is_integer()) p->set(v.as_int());
          else                 p->set(v.as_float());
        } else if (created and p->is_array() and (p->flags & PM_SPECIAL)) {
          // A new local of a special array ($argv, $pipestatus) keeps its
          // type: the value is its one element, none when it is empty
          // (zsh's typeset_single: `local path=` is `local path=()`).
          vec<str> words;
          if (not value.empty()) words.push_back(s::move(value));
          if (p->handlers and p->handlers->set_array) p->handlers->set_array(words);
          p->set(s::move(words));
        } else if (p->is_array() or p->is_hash()) {
          zwarnnamf(cmd, "%s: inconsistent type for assignment", name.c_str());
          return 1;
        } else if (p->handlers and p->handlers->set_scalar) {
          p->handlers->set_scalar(s::move(value));
        } else {
          p->set(s::move(value));
        }
      }
  }
  // One the shell sets itself ($ARGC, $LINENO) is in the environment as it
  // was when it was exported: nothing assigns it later (zsh's addenv).
  if ((attrs.on & PM_EXPORTED) and not p->is_exported() and p->scope == 0 and ro_by_design(*p))
    ctx.params.pin_env(name, p->scalar());
  if (attrs.off & PM_EXPORTED) ctx.params.unpin_env(name);
  p->flags = (p->flags | attrs.on) & ~attrs.off;
  // ALL_EXPORT: what typeset makes is exported (zsh's createparam), and
  // what it gives a value (assignstrvalue), +x or not.
  if (ctx.params.all_export()
      and (created or (has_value and not p->is_array() and not p->is_hash())))
    p->flags |= PM_EXPORTED;
  // One it made with no value isn't in the environment until assigned
  // (zsh's export_param); a later typeset of it puts it there.  (Not a
  // special's.  A tie's scalar until its array is assigned: set_array.)
  if (created and not has_value and p->is_exported() and not p->handlers)
    p->flags |= PM_NO_ENV;
  else
    p->flags &= ~PM_NO_ENV;
  // -L/-R/-Z N set the width; a new parameter without N has none until a
  // value gives it its length (zsh's typeset_setwidth, assignstrvalue).
  if (attrs.on & PM_PADDED) {
    opt<int> width = (attrs.on & PM_LEFT) and attrs.width_left     ? attrs.width_left
                   : (attrs.on & PM_RIGHT_B) and attrs.width_right ? attrs.width_right
                   : (attrs.on & PM_RIGHT_Z) and attrs.width_zero  ? attrs.width_zero
                                                                   : s::nullopt;
    if (width) p->width = *width;
    else if (created) p->width = 0;
  }
  if (has_value and (p->flags & PM_PADDED) and p->width == 0) p->width = value_size;
  // The base or digits given stay until another is; a parameter that
  // becomes an integer or a float starts from the default.
  if (attrs.base) p->base = *attrs.base;
  else if ((attrs.type == 'i' and not was_integer) or (attrs.type == 'F' and not was_float))
    p->base = 0;
  // As zsh's setstrvalue: an integer with no base takes the constants'
  // (`typeset -i x=16#ff` is 16#FF).
  if (has_value and p->is_integer() and p->base == 0 and last_base >= 2) p->base = last_base;
  // (Not a tied special's new local array: zsh's keeps its value as it
  // is, `local PATH; path=(a a); typeset -U path`.)
  bool tied_local = created and (p->flags & (PM_SPECIAL | PM_TIED)) == (PM_SPECIAL | PM_TIED);
  if ((p->flags & PM_UNIQUE) and p->is_array() and not tied_local) p->set(unique(p->array()));
  // -U on the scalar of a tie makes its words unique, now and when it is
  // assigned (zsh's typeset_single through the tie): `typeset -U PATH`.
  if ((attrs.on & PM_UNIQUE) and (p->flags & PM_TIED) and p->is_scalar()
      and p->handlers and p->handlers->set_scalar and p->handlers->get_scalar)
    p->handlers->set_scalar(p->handlers->get_scalar());
  // A named directory follows the value, as an assignment's does.
  if (has_value and p->is_scalar() and not p->handlers and ctx.params.tracks_named_dir(*p))
    if (auto* v = s::get_if<str>(&p->value)) ctx.params.named_dir_hook(*p, v);
  if (posix_unset or special_stays_unset) p->flags |= PM_UNSET;
  if (defaulted and not hidden_special) p->flags |= PM_DEFAULTED;
  // A new local made special keeps it, whatever +h or a type change does
  // to it later (zsh's newspecial).
  if (created and p->scope > 0 and hidden_special and not (p->flags & PM_SPECIAL))
    p->flags |= PM_ZSH_SPECIAL;
  return 0;
}

// zsh's PM_RO_BY_DESIGN: a special that is always read-only can't be
// restored, so `typeset -p` leaves it out (not a function's local of one).
bool ro_by_design(const Param& p) {
  if (p.flags & PM_RO_BY_DESIGN) return true;
  if (p.flags & PM_LOCAL) return false;
  // A module's (PM_HIDE) says so itself; else one with a getter and no
  // setter ($LINENO), not one made read-only ($PATH, `readonly path`).
  const ParamHandlers* h = p.handlers.get();
  return (p.flags & (PM_SPECIAL | PM_READONLY | PM_HIDE)) == (PM_SPECIAL | PM_READONLY)
     and h and not h->set_scalar and not h->set_array and not h->set_hash;
}

// The attributes of `p` in zsh's pmtypes order, each as `letter` (for
// `typeset -p`) or `word` (for a bare `typeset`), with the base or width
// that follows it (0 for none).  An export shows only on a local, an
// array or an association (printparamnode).
template <typename Fn>
void for_each_attr(const Param& p, Fn&& fn) {
  // (A width shows as zsh's unsigned int: `-L2147483648`.)
  auto width = static_cast<s::int64_t>(static_cast<s::uint32_t>(p.width));
  if (p.flags & PM_AUTOLOAD) fn(0, "undefined", 0);
  if (p.is_integer()) fn('i', "integer", p.base);
  if (p.is_float())   fn((p.flags & PM_EFLOAT) ? 'E' : 'F', "float", 0);
  if (p.is_array())   fn('a', "array", 0);
  if (p.is_hash())    fn('A', "association", 0);
  if (p.scope > 0)    fn(0, "local", 0);
  if (p.flags & PM_LEFT)     fn('L', "left justified", width);
  if (p.flags & PM_RIGHT_B)  fn('R', "right justified", width);
  if (p.flags & PM_RIGHT_Z)  fn('Z', "zero filled", width);
  if (p.flags & PM_LOWER)    fn('l', "lowercase", 0);
  if (p.flags & PM_UPPER)    fn('u', "uppercase", 0);
  if (p.is_readonly())       fn('r', "readonly", 0);
  if (p.flags & PM_TAGGED)   fn('t', "tagged", 0);
  if (p.is_exported() and (p.scope > 0 or (p.flags & (PM_LOCAL | PM_ARRAY | PM_HASH))))
    fn('x', "exported", 0);
  if (p.flags & PM_UNIQUE)   fn('U', "unique", 0);
  if (p.flags & PM_TIED)     fn('T', "tied", 0);
  if (p.flags & PM_NAMEREF)  fn('n', "nameref", 0);
}

// The other side of a tie `p` is one side of, as zsh's printparamnode
// names it: null when it isn't tied.
const Param* tie_peer(const Param& p, const ParamTable& params) {
  if (not (p.flags & PM_TIED)) return nullptr;
  auto name = params.tied_partner(p.name);
  if (not name) return nullptr;
  auto peer = params.lookup(*name);
  return peer ? &peer->get() : nullptr;
}

// `typeset -p` form, as zsh's printparamnode with PRINT_TYPESET:
// `typeset -i n=3`, `export X=1`, `typeset -g` for a global seen from a
// function (`locallevel` is the current function scope, 0 outside).
// `lines` (-p1) puts each element of an array on a line of its own.
str typeset_line(const Param& p, const ParamTable& params, int locallevel, bool lines = false) {
  // (The specials made for a widget function, in the scope just outside
  // it, are the function's own: ParamHandlers::function_level.)
  bool own = locallevel > 0
         and (p.scope >= locallevel
              or (p.handlers and p.handlers->function_level and p.scope == locallevel - 1));
  str out = own ? "typeset "
          : p.is_exported() and not (p.flags & (PM_ARRAY | PM_HASH)) ? "export "
          : locallevel > 0 ? "typeset -g "
                           : "typeset ";
  bool minus = false;
  for_each_attr(p, [&](char letter, const char*, s::int64_t base) {
    if (not letter) return;
    if (not minus) out += '-';
    minus = true;
    out += letter;
    if (base) {
      out += s::to_string(base) + ' ';
      minus = false;
    }
  });
  if (minus) out += ' ';
  // A tie shows as `typeset -T SCALAR array=(…)` from either side, with
  // the array's value and its join character when it isn't `:`.
  const Param* peer = tie_peer(p, params);
  const Param* scalar = peer and p.is_array() ? peer : &p;
  if (peer) {
    out += shell_quote(scalar->name) + ' ';
    const Param& array = p.is_array() ? p : *peer;
    str line = out + shell_quote(array.name);
    if ((array.flags & PM_HIDEVAL) or array.is_defaulted()) return line;
    line += '=' + param_value_text(array);
    char sep = scalar->handlers ? scalar->handlers->tie_sep : ':';
    // (A NUL ends zsh's string of it: `''`.)
    if (sep != ':' and not (scalar->flags & PM_SPECIAL))
      line += ' ' + shell_quote(sep ? str(1, sep) : str{});
    return line;
  }
  out += shell_quote(p.name);
  if ((p.flags & PM_HIDEVAL) or p.is_defaulted()) return out;
  out += '=';
  if (lines and (p.is_array() or p.is_hash())) {
    out += '(';
    BangChar bang = bang_char();
    if (p.is_array()) {
      for (const auto& e : p.array()) out += "\n  " + shell_quote(e, bang);
      if (not p.array().empty()) out += '\n';
    } else {
      auto h = p.hash();
      vec<str> keys;
      for (const auto& [k, v] : h) keys.push_back(k);
      s::sort(keys.begin(), keys.end());
      for (const auto& k : keys)
        out += "\n  [" + shell_quote(k, bang) + "]=" + shell_quote(h[k], bang);
      if (not keys.empty()) out += '\n';
    }
    return out + ')';
  }
  return out + param_value_text(p);
}

// The type words a bare `typeset` prints in front of a name, then the
// other side of a tie (`tied path PATH=…`).
str type_words(const Param& p, const ParamTable& params) {
  str out;
  for_each_attr(p, [&](char, const char* word, s::int64_t base) {
    out += word;
    out += ' ';
    if (base) out += s::to_string(base) + ' ';
  });
  if (const Param* peer = tie_peer(p, params)) out += shell_quote(peer->name) + ' ';
  return out;
}

// Whether `p` has every attribute the options asked for (`typeset -i`
// lists the integers).
bool has_attrs(const Param& p, const TypesetAttrs& a) {
  switch (a.type) {
    case 'a': if (not p.is_array())   return false; break;
    case 'A': if (not p.is_hash())    return false; break;
    case 'i': if (not p.is_integer()) return false; break;
    case 'F': if (not p.is_float())   return false; break;
    default: ;
  }
  return (p.flags & a.on) == a.on;
}

// Lists the parameters with the attributes asked for that match
// `pattern` (all of them when null).
int typeset_list(const TypesetAttrs& attrs, const CompiledPattern* pattern, ExecContext& ctx) {
  s::uint32_t posix_flag = attrs.posix_list == 'x' ? +PM_EXPORTED
                          : attrs.posix_list == 'r' ? +PM_READONLY : 0u;
  auto params = sorted_params(ctx.params, [&](const Param& p) {
    // As printparamnode: an unset parameter isn't shown (but in a POSIX
    // listing one with the attribute), nor with -p a special that is
    // read-only by design.
    // (`typeset -m` passes over one TYPESET_TO_UNSET left unset.)
    if (not p.is_set() and not (p.flags & posix_flag)
        and not (p.is_defaulted() and not (attrs.pattern and not attrs.names_only)))
      return false;
    // Under RESTRICTED `-m` passes over those it restricts (zsh's
    // bin_typeset; `+m` lists them, scanmatchtable).
    if (pattern and attrs.pattern and not attrs.names_only and ctx.params.restricted(p.name))
      return false;
    // (makeprivate gives a private parameter PM_RO_BY_DESIGN.)
    if (attrs.print and (ro_by_design(p) or (p.flags & (PM_AUTOLOAD | PM_PRIVATE))))
      return false;
    // A POSIX listing has those with its attribute, arrays and
    // associations only when -a or -A asks (zsh's exclude).
    if (posix_flag) {
      if (not (p.flags & posix_flag)) return false;
      if ((p.is_array() and attrs.type != 'a') or (p.is_hash() and attrs.type != 'A'))
        return false;
    } else if (not has_attrs(p, attrs)) {
      return false;
    }
    return not pattern or pattern->matches(p.name);
  });
  bool plain = attrs.on or attrs.type or attrs.pattern;
  for (const Param* p : params) {
    if (posix_flag) {
      // `export NAME=value`, no other attributes; NAME alone when unset.
      str line = (attrs.posix_list == 'x' ? "export " : "readonly ") + shell_quote(p->name);
      if (p->is_set())
        line += "=" + (p->is_array() or p->is_hash() ? param_value_text(*p)
                                                     : shell_quote(p->scalar()));
      s::printf("%s\n", line.c_str());
    } else if (attrs.print)
      s::printf("%s\n", typeset_line(*p, ctx.params,
                                     ctx.params.local_scope(), attrs.lines).c_str());
    else if (attrs.names_only or (p->flags & PM_AUTOLOAD) or p->is_defaulted()
             or ((p->flags & PM_HIDEVAL) and not attrs.pattern))
      s::printf("%s%s\n",
                attrs.on or attrs.type
                        or ((p->flags & PM_AUTOLOAD) and attrs.pattern and not attrs.names_only)
                    ? "" : type_words(*p, ctx.params).c_str(),
                shell_quote(p->name).c_str());
    else
      s::printf("%s%s=%s\n", plain ? "" : type_words(*p, ctx.params).c_str(),
                shell_quote(p->name).c_str(),
                param_value_text(*p).c_str());
  }
  return 0;
}

// typeset_list for each of `patterns` in turn, as zsh's bin_typeset scans
// the table for each (`typeset -m b a` shows b's, then a's).
int typeset_list(strv cmd, const TypesetAttrs& attrs, const vec<str>& patterns,
                 ExecContext& ctx) {
  if (patterns.empty()) return typeset_list(attrs, nullptr, ctx);
  int rc = 0;
  for (const auto& pat : patterns) {
    auto c = CompiledPattern::compile(pat);
    if (bad_match_pattern(cmd, c, pat)) rc = 1;
    typeset_list(attrs, &c, ctx);
  }
  return rc;
}

// typeset -T SCALAR[=text] array [sep]: declares both and ties them; an
// `array=(…)` value is assigned once they are tied.
int typeset_tie(strv cmd, const vec<str>& names, const TypesetAttrs& attrs, ExecContext& ctx) {
  auto fail = [&](strv msg) {
    zwarnnam(cmd, msg);
    return 1;
  };
  if (names.size() < 2) return fail("-T requires names of scalar and array");
  if (names.size() > 3) return fail("too many arguments for -T");
  s::size_t eq = names[0].find('=');
  str scalar = names[0].substr(0, eq);
  str array  = names[1].substr(0, names[1].find('='));
  if (scalar == array) return fail("can't tie a variable to itself: " + scalar);
  if (eq != str::npos and not ctx.typeset_arrays.empty()) {
    ctx.aborting = true;
    return fail("only one tied parameter can have value: " + scalar);
  }
  // zsh's zerrnam: the command line ends too.
  if (scalar.find('[') != str::npos or array.find('[') != str::npos) {
    ctx.aborting = true;
    return fail("can't tie array elements: " + scalar);
  }
  // An empty third argument joins with NUL, as in zsh.
  char sep = names.size() == 3 ? (names[2].empty() ? '\0' : names[2][0]) : ':';
  // zsh's checks of a pair already tied: a special one only with its own
  // partner and `:`; another scalar only with the array it has.
  auto sp = ctx.params.lookup_raw(scalar);
  auto ap = ctx.params.lookup_raw(array);
  auto special_tied = [](const Param& p) {
    return (p.flags & (PM_SPECIAL | PM_TIED)) == (PM_SPECIAL | PM_TIED);
  };
  if (sp and special_tied(sp->get())) {
    str partner = ctx.params.tied_partner(scalar).value_or(str{});
    if (partner != array or not ap or not (ap->get().flags & PM_SPECIAL))
      return fail(scalar + " special parameter can only be tied to special parameter " + partner);
    if (sep != ':') return fail("cannot change the join character of special tied parameters");
    // Already tied: each side is declared again as it is (zsh's
    // typeset_single on the scalar, then the array).
    TypesetAttrs side = attrs;
    side.tie = false;
    side.type = 0;
    if (sp->get().is_array()) {   // `typeset -T path PATH`: path is the array
      ctx.aborting = true;
      return fail(scalar + ": can't change type of a special parameter");
    }
    if (int rc = typeset_one(cmd, scalar, side, ctx); rc != 0) return rc;
    side.type = 'a';
    return typeset_one(cmd, array, side, ctx);
  }
  if (ap and special_tied(ap->get()))
    return fail(array + " special parameter can only be tied to special parameter "
                + ctx.params.tied_partner(array).value_or(str{}));
  // Another of zsh's specials (also one jfsh keeps as a plain parameter)
  // can't be tied (zsh's zerrnam), but a local made plain
  // (typeset_special).
  for (const str& n : {scalar, array}) {
    if (typeset_special(n, attrs, ctx)) {
      ctx.aborting = true;
      return fail(n + ": can't change type of a special parameter");
    }
  }
  // A scalar of this scope (or any, with -g) already tied to the array
  // is declared again; one that isn't tied keeps its value, now split
  // into the array, and its export (but +x), as zsh's bin_typeset.
  // `oldval`: the text to split, also when only the join character
  // changes (not with a value: that is split with the old one).
  opt<str> oldval;
  s::uint32_t keep = 0;
  if (sp and (sp->get().is_set() or sp->get().is_defaulted())
      and (sp->get().scope == ctx.params.current_scope() or attrs.global)) {
    const Param& old = sp->get();
    char old_sep = old.handlers ? old.handlers->tie_sep : ':';
    if (old.flags & PM_TIED) {
      if (not old.is_scalar()) return fail("already tied as non-scalar: " + scalar);
      if (ctx.params.tied_partner(scalar) != array)
        return fail("can't tie already tied scalar: " + scalar);
      // (The array joined with the new one, as zsh's getsparam reads it
      // once the join character changed.)
      if (old_sep != sep and eq == str::npos) {
        auto a = ctx.params.lookup(array);
        vec<str> words = a and a->get().is_array() ? a->get().array() : vec<str>{};
        oldval.emplace();
        for (s::size_t k = 0; k < words.size(); ++k) {
          if (k) *oldval += sep;
          *oldval += words[k];
        }
      } else if (old_sep != sep) {
        sep = old_sep;
      }
    } else {
      if (eq == str::npos and ctx.typeset_arrays.empty() and not old.is_array()
          and not old.is_hash() and old.is_set())
        oldval = ctx.params.lookup(scalar)->get().scalar();
      keep = old.flags & ~attrs.off & PM_EXPORTED;
    }
  }
  // -r goes on both sides once the scalar's value is in.
  TypesetAttrs plain = attrs;
  plain.tie = false;
  plain.type = 'a';
  plain.on &= PM_UNIQUE | PM_HIDE;
  if (typeset_one(cmd, array, plain, ctx) != 0) return 1;
  plain.type = 0;
  plain.on = (attrs.on | keep) & ~PM_READONLY;   // -U shows on the scalar too, as zsh's
  if (typeset_one(cmd, scalar, plain, ctx) != 0) return 1;
  auto p = ctx.params.lookup_raw(scalar);
  if (not p) return 1;
  bool readonly = p->get().is_readonly();
  ctx.params.tie(p->get(), array, sep);
  if (eq != str::npos or oldval) {
    p->get().handlers->set_scalar(oldval ? *oldval : names[0].substr(eq + 1));
    p->get().flags &= ~PM_NO_ENV;
    // A read-only scalar's own value is in the array all the same, but its
    // assignment is zsh's zerr.
    if (oldval and readonly) {
      zwarnf("read-only variable: %s", scalar.c_str());
      ctx.aborting = true;
      return 1;
    }
  }
  if (attrs.on & PM_READONLY) {
    p->get().flags |= PM_READONLY;
    if (auto a = ctx.params.lookup_raw(array)) a->get().flags |= PM_READONLY;
  }
  return 0;
}

// typeset_tie, then the array's value, `aa=(…)` (only one side can have
// one), after the -r: zsh's assignaparam refuses it.
int typeset_tie_assign(strv cmd, const vec<str>& names, const TypesetAttrs& attrs,
                       ExecContext& ctx) {
  if (int rc = typeset_tie(cmd, names, attrs, ctx); rc != 0) return rc;
  for (const auto& t : ctx.typeset_arrays) {
    const Assignment& a = *t.value;
    auto p = ctx.params.lookup(a.name);
    // (zsh's zerr from the assignment: the line ends, typeset's status 0.)
    if (p and p->get().is_readonly()) {
      zwarnf("read-only variable: %s", a.name.c_str());
      ctx.aborting = true;
      return 0;
    }
    if (auto r = set_array_value(ctx, a.name, a); not r) {
      ctx.assign_failed(r.error());
      return 1;
    }
  }
  return 0;
}

}  // namespace

// The option letters each of typeset's variants takes (zsh's optstr in
// its builtin table): `export -x` and `readonly -r` are bad options.
static strv typeset_letters(strv cmd) noexcept {
  if (cmd == "export")   return "EFHLRTUZafhilprtu";
  if (cmd == "readonly") return "AEFHLRTUZafghilptux";
  if (cmd == "local")    return "AEFHLRTUZahilnprtux";
  if (cmd == "private")  return PRIVATE_OPTIONS;   // (its -P taken off before)
  if (cmd == "integer")  return "HLRZghilprtux";
  if (cmd == "float")    return "EFHLRZghlprtux";
  if (cmd == "declare")  return "AEFHLRTUZafghiklmnprtuxz";
  return "AEFHLRTUZafghiklmnprtuxz";
}

// typeset [±aAEFfgilmprUuxT] [name[=value] …].  Without -g a name is
// declared in the innermost scope, which inside a function is local to it.
// A new parameter is set and empty (0 for -i/-F, () for -a/-A).  `implied`
// holds the options the variant stands for (export is `typeset -gx`).
// With no names it lists the parameters that have the attributes given.
int typeset_common(vec<str>& args, ExecContext& ctx, strv implied) {
  strv cmd = args[0];
  TypesetAttrs attrs;
  // The type letters given (a A i F E), for zsh's rule when there are
  // several (below).
  str types;
  bool x_given = false, plus_g = false;   // ±x, +g: see GLOBAL_EXPORT below
  bool minus_m = false;
  str  given;   // the option letters given, either way
  auto apply = [&](char c, bool on) {
    // A letter given again with the other sign: the last one counts, as
    // zsh's option parsing keeps one sign per letter.
    auto flag = [&](s::uint32_t f) {
      (on ? attrs.on : attrs.off) |= f;
      (on ? attrs.off : attrs.on) &= ~f;
    };
    if (c == 'x') x_given = true;
    if (c == 'g' and not on) plus_g = true;
    if (strv("aAiFE").find(c) != strv::npos) {
      s::erase(types, c);
      if (on) types += c;
    }
    switch (c) {
      case 'a': case 'A':
        attrs.type = on ? c : 0;
        attrs.off_array = not on;
        if (not on) attrs.off_types |= c == 'a' ? +PM_ARRAY : +PM_HASH;
        return true;
      case 'i':
        attrs.type = on ? c : 0;
        if (not on) attrs.off_types |= PM_INTEGER;
        return true;
      case 'F': case 'E':
        attrs.type = on ? 'F' : 0;
        if (on) (c == 'E' ? attrs.on : attrs.off) |= PM_EFLOAT;
        else attrs.off_types |= c == 'E' ? +PM_EFLOAT : +PM_FLOAT;
        return true;
      case 'g': attrs.global = on; return true;
      case 'p': attrs.print = true; return true;   // +p too, as zsh's OPT_ISSET
      // ±m and ±f both mean it; +f lists the names only.
      case 'm': attrs.pattern = true; minus_m |= on; return true;
      case 'f': attrs.functions = true; attrs.names_only |= not on; return true;
      case 'T': attrs.tie = on; if (not on) attrs.off |= PM_TIED; return true;
      case 'x': flag(PM_EXPORTED); return true;
      case 'r': flag(PM_READONLY); return true;
      case 'u': flag(PM_UPPER);    return true;
      case 'l': flag(PM_LOWER);    return true;
      case 'U': flag(PM_UNIQUE);   return true;
      case 'H': flag(PM_HIDEVAL);  return true;
      case 'h': flag(PM_HIDE);     return true;
      case 'L': flag(PM_LEFT);     return true;
      case 'R': flag(PM_RIGHT_B);  return true;
      case 'Z': flag(PM_RIGHT_Z);  return true;
      case 't': flag(PM_TAGGED);   return true;
      case 'n': flag(PM_NAMEREF);  return true;
      // Accepted, no effect: -k and -z are for functions.
      case 'k': case 'z': attrs.no_list = on; return true;
      default:  return false;
    }
  };
  for (char c : implied) apply(c, true);
  str plus;   // the options given with `+`: a listing of names only
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    const str& a = args[i];
    // A lone `-` ends the options too (zsh's execbuiltin).
    if (a == "--" or a == "-") { ++i; break; }
    if (a == "+") { attrs.names_only = true; continue; }
    if (a.size() < 2 or (a[0] != '-' and a[0] != '+')) break;
    auto is_digit = [](char c) { return s::isdigit(static_cast<unsigned char>(c)) != 0; };
    auto digit = [&](strv t) { return not t.empty() and is_digit(t[0]); };
    // `-5` is no option but a name (zsh's execbuiltin), and `--x` is `-x`.
    if (is_digit(a[1])) break;
    for (s::size_t k = a[0] == '-' and a[1] == '-' ? 2 : 1; k < a.size(); ++k) {
      if (a[0] == '+') plus += a[k];
      given += a[k];
      // While zsh/param/private is loaded `local` takes private's options
      // (its setup_), -m among them.
      bool letter = typeset_letters(cmd).find(a[k]) != strv::npos
                 or (a[k] == 'm' and cmd == "local"
                     and ctx.modules.is_loaded("zsh/param/private"));
      if (not letter or not apply(a[k], a[0] == '-')) {
        zwarnnamf(cmd, "bad option: %c%c", a[0], a[k]);
        return 1;
      }
      // -p, -i, -F, -E, -L, -R and -Z take a number (zsh's `:%`), with
      // either sign: the rest of the word when it starts with a digit, or
      // the next word when that does (the rest of this one then goes).
      // It must be all digits.
      if (strv("pFELRZi").find(a[k]) == strv::npos) continue;
      // (Not private's -p, which `local` has while the module is loaded.)
      if (a[k] == 'p' and (cmd == "private"
                           or (cmd == "local" and ctx.modules.is_loaded("zsh/param/private"))))
        continue;
      str digits = a.substr(k + 1);
      if (not digit(digits)) {
        if (i + 1 >= args.size() or not digit(args[i + 1])) continue;
        digits = args[++i];
      }
      // 1 puts array elements on lines of their own (zsh's PRINT_LINE).
      if (a[k] == 'p') {
        if (digits != "0" and digits != "1")
          return builtin_error(cmd, "bad argument to -p: " + digits);
        attrs.lines = digits == "1";
        break;
      }
      if (a[0] == '+') break;   // (a number for an attribute taken away)
      bool base = strv("iFE").find(a[k]) != strv::npos;
      if (not s::all_of(digits.begin(), digits.end(), is_digit)) {
        strv what = a[k] == 'i' ? "bad base value: "
                  : base        ? "bad precision value: "
                                : "bad width value: ";
        return builtin_error(cmd, str(what) + digits);
      }
      if (base) {
        attrs.base = static_cast<int>(s::min(s::strtol(digits.c_str(), nullptr, 10), 9999L));
        break;
      }
      // An int, as zsh keeps it (a larger one wraps).
      auto width = static_cast<int>(
          static_cast<s::uint32_t>(s::strtoull(digits.c_str(), nullptr, 10)));
      if (a[k] == 'L')      attrs.width_left  = width;
      else if (a[k] == 'R') attrs.width_right = width;
      else                  attrs.width_zero  = width;
      break;
    }
  }
  // Several type letters: as zsh's bin_typeset, -F takes away -E, -i, -a
  // and -A, -E all but -F, -i all but itself (so -i with -F or -E leaves
  // none), -A takes away -a.
  if (types.size() > 1) {
    auto has = [&](char c) { return types.find(c) != str::npos; };
    bool f = has('F'), e = has('E'), in = has('i');
    bool fl = f and not in, el = e and not f and not in, il = in and not f and not e;
    bool hash = has('A') and not f and not e and not in;
    bool arr  = has('a') and not has('A') and not f and not e and not in;
    attrs.type = fl or el ? 'F' : il ? 'i' : hash ? 'A' : arr ? 'a' : 0;
    attrs.on  &= ~PM_EFLOAT;
    attrs.off &= ~PM_EFLOAT;
    if (el) attrs.on |= PM_EFLOAT;
    if (fl) attrs.off |= PM_EFLOAT;
  }
  // As zsh's bin_typeset: -u and -l cancel each other.
  if ((attrs.on & PM_UPPER) and (attrs.on & PM_LOWER)) attrs.on &= ~(PM_UPPER | PM_LOWER);
  if (attrs.on & PM_UPPER) attrs.off |= PM_LOWER;
  if (attrs.on & PM_LOWER) attrs.off |= PM_UPPER;
  // -L and -Z go together (left-justified, leading zeroes dropped); -R
  // with either cancels both.
  if (attrs.on & (PM_LEFT | PM_RIGHT_Z)) attrs.off |= PM_RIGHT_B;
  if (attrs.on & PM_RIGHT_B) attrs.off |= PM_LEFT | PM_RIGHT_Z;
  attrs.on &= ~(attrs.off & PM_PADDED);
  if (attrs.type == 'i' and attrs.base and (*attrs.base < 2 or *attrs.base > 36))
    return builtin_error(cmd, "invalid base (must be 2 to 36 inclusive): "
                                  + s::to_string(*attrs.base));
  // ±x outside `local` makes the parameter global under GLOBAL_EXPORT
  // (zsh's bin_typeset), unless +g.
  if (x_given and not plus_g and not cmd.starts_with('l') and ctx.opts.get(OPT_GLOBALEXPORT))
    attrs.global = true;
  if (cmd == "local" or cmd == "private") attrs.global = false;
  vec<str> names(args.begin() + static_cast<s::ptrdiff_t>(i), args.end());
  // Under POSIX_BUILTINS `export` and `readonly` ignore -p with names, as
  // bash and ksh do (zsh's bin_typeset).
  if ((cmd == "export" or cmd == "readonly") and ctx.opts.get(OPT_POSIXBUILTINS)
      and not names.empty())
    attrs.print = false;
  if ((cmd == "export" or cmd == "readonly") and attrs.print and names.empty()
      and ctx.opts.get(OPT_POSIXBUILTINS) and ctx.opts.emulation() != OptionState::Emulation::KSH)
    attrs.posix_list = cmd == "export" ? 'x' : 'r';

  if (attrs.functions) {
    vec<str> fargs{str(cmd)};
    if (attrs.names_only) fargs.emplace_back("+");
    if (attrs.pattern) fargs.emplace_back("-m");
    // typeset -fu / -fU: autoload (-u and -U are their letters here).
    if (attrs.on & PM_UPPER)  fargs.emplace_back("-u");
    if (attrs.on & PM_UNIQUE) fargs.emplace_back("-U");
    // typeset -ft / +ft: tracing.
    if (attrs.on & PM_TAGGED)  fargs.emplace_back("-t");
    if (attrs.off & PM_TAGGED) fargs.emplace_back("+t");
    fargs.insert(fargs.end(), names.begin(), names.end());
    return builtin_functions(fargs, ctx);
  }
  // -n takes no other attribute but -r, -u, -h and -H: zsh's bin_typeset
  // names each other one (in its order) and fails; nor -m.
  if (attrs.on & PM_NAMEREF) {
    bool bad = false;
    for (char c : strv("aiEFALRZlurtxUhHT"))
      if (given.find(c) != str::npos and strv("ruhH").find(c) == strv::npos) {
        zwarnnamf(cmd, "-%c not allowed with -n", c);
        bad = true;
      }
    if (bad) return 1;
    if (minus_m and not attrs.print) {
      ctx.aborting = true;
      return builtin_error(cmd, "-m not allowed with -n");
    }
  }
  // -m: each name is a pattern (`pattern=value` too) for the parameters
  // set that match it, which typeset then takes as if each were named
  // (zsh's bin_typeset and typeset_single): `typeset -m -x 'a*'`, or
  // `typeset +g -m 'a*'` making a local of each in a function.  With no
  // attribute, value or local to make they are shown (with -g not), as
  // `+m` lists their names (with +g none).  A
  // pattern that doesn't compile is a warning and status 1, the others
  // go on.
  int pattern_rc = 0;
  if (attrs.pattern and not attrs.print and not names.empty()) {
    vec<str> good;
    for (auto& name : names) {
      str pat = name.substr(0, name.find('='));
      if (bad_match_pattern(cmd, CompiledPattern::compile(pat), pat)) {
        pattern_rc = 1;
      } else {
        good.push_back(s::move(name));
      }
    }
    names = s::move(good);
    if (names.empty()) return pattern_rc;
    bool values = s::any_of(names.begin(), names.end(),
                            [](const str& n) { return n.find('=') != str::npos; });
    bool plus_m  = plus.find('m') != str::npos;
    bool minus_g = given.find('g') != str::npos and not plus_g;
    // zsh's PM_LOCAL for -m: +g, or no -g under NO_GLOBAL_EXPORT.
    // (And for `local`: zsh's `*name == 'l'`.)
    bool local  = plus_g or cmd == "local"
               or (not minus_g and not ctx.opts.get(OPT_GLOBALEXPORT));
    bool change = attrs.on or attrs.off or attrs.type or attrs.off_array or local or values;
    if (change and not (plus_m and not values)) {
      attrs.global = not local;
      int rc = pattern_rc;
      for (const auto& name : names) {
        auto eq = name.find('=');
        auto cp = CompiledPattern::compile(name.substr(0, eq));
        str value = eq == str::npos ? str{} : name.substr(eq);
        vec<str> matched;
        ctx.params.for_each([&](const Param& p) {
          // (Under RESTRICTED not those it restricts: zsh's bin_typeset.)
          if (p.is_set() and cp.matches(p.name) and not ctx.params.restricted(p.name))
            matched.push_back(p.name);
        });
        for (const auto& n : matched)
          if (typeset_one(cmd, n + value, attrs, ctx) != 0) rc = 1;
      }
      return rc;
    }
    // (With +g, zsh's scanmatchtable takes PM_LOCAL among the flags to
    // match, which no parameter keeps: nothing is listed.)
    if ((minus_g and not plus_m) or (plus_m and local)) return pattern_rc;
  }
  if (names.empty() and attrs.no_list) return 0;
  if (names.empty() or attrs.pattern) {
    // `typeset +i`, `typeset +m pat`: the names only, of the parameters
    // with the attributes the `+` options name.
    if (not plus.empty()) {
      for (char c : plus) apply(c, true);
      attrs.names_only = true;
    }
    // (-T or +T lists the tied ones.)
    if (attrs.tie) attrs.on |= PM_TIED;
    // `export -p` lists the exported parameters as `export X=…`; plain
    // `export` lists them as `X=…`.
    return typeset_list(cmd, attrs, names, ctx) | pattern_rc;
  }
  if (attrs.tie) return typeset_tie_assign(cmd, names, attrs, ctx);
  if (attrs.off & PM_TIED) {
    ctx.aborting = true;
    return builtin_error(cmd, "use unset to remove tied variables");
  }
  int rc = 0;
  if (attrs.print) {
    for (const auto& name : names) {
      // A module's mark can't be restored, so isn't printed (zsh's
      // printparamnode); nor is its module loaded for it.
      if (auto raw = ctx.params.lookup_raw(name); raw and (raw->get().flags & PM_AUTOLOAD))
        continue;
      // A named reference is shown itself (zsh's getnode2).
      auto p = ctx.params.lookup_ref(name);
      if (not p or not p->get().is_nameref()) p = ctx.params.lookup(name);
      // A prefix assignment's copy that was unset is gone, as in zsh.
      if (p and not p->get().is_set() and ctx.params.in_prefix_scope(p->get()))
        p.reset();
      // The shell's own `$*`, `$?`, … are read-only by design.
      if (not p and name.size() == 1 and strv("*@#?$!-").find(name[0]) != strv::npos)
        continue;
      if (not p) {
        zwarnnamf(cmd, "no such variable: %s", name.c_str());
        rc = 1;
        continue;
      }
      // As printparamnode: an unset one, or a special read-only by
      // design, prints nothing.
      if ((not p->get().is_set() and not p->get().is_defaulted()) or ro_by_design(p->get())
          or (p->get().flags & PM_PRIVATE))
        continue;
      s::printf("%s\n", typeset_line(p->get(), ctx.params,
                                     ctx.params.local_scope(), attrs.lines).c_str());
    }
    return rc;
  }
  // `typeset x` with no attributes, for a parameter of this scope: zsh's
  // typeset_single shows it (`x=1`) unless TYPESET_SILENT.
  bool show = implied.empty() and not attrs.on and not attrs.off and not attrs.type
              and not attrs.off_array and not attrs.global and plus.empty()
              and not ctx.opts.get(OPT_TYPESETSILENT);
  // After a name fails (zsh's errflag: each of typeset_single's errors
  // is a zerr) the rest are still declared and assigned, silently, a
  // number value as 0.
  TypesetAttrs quiet = attrs;
  quiet.errflag = true;
  bool warned = false;
  for (s::size_t k = 0; k < names.size(); ++k) {
    const str& name = names[k];
    bool errflag = rc != 0 or ctx.aborting;
    const TypesetAttrs& one_attrs = errflag ? quiet : attrs;
    bool was_silent = set_warn_silent(true);
    set_warn_silent(was_silent or errflag);
    struct Restore {
      bool silent;
      ~Restore() { set_warn_silent(silent); }
    } restore{was_silent};
    // A name given an array value, `name=(…)`, isn't shown: the value is
    // assigned as the name is declared (zsh's typeset_single).
    ExecContext::TypesetArray* array = nullptr;
    for (auto& t : ctx.typeset_arrays)
      if (t.tail == names.size() - k) array = &t;
    if (show and name.find('=') == str::npos and not array) {
      auto p = ctx.params.lookup_local(name);
      // A named reference shows what it stands for (a placeholder itself,
      // its name alone when TYPESET_TO_UNSET left it unset) when that is
      // of this scope; else typeset makes it here, as zsh's typeset_single
      // (in a function a local of the name).
      if (p and p->get().is_nameref()) {
        auto t = ctx.params.assign_target(name);
        const Param* q = t.param;
        int here = ctx.params.local_scope();
        if (not q or (here > 0 and q->scope != here)) {
          if (typeset_one(cmd, typeset_target(name, one_attrs, ctx), one_attrs, ctx) != 0) rc = 1;
          continue;
        }
        if (q->is_set() or (q->is_defaulted() and q->is_nameref())) {
          s::printf("%s%s%s\n", shell_quote(q->name).c_str(), q->is_set() ? "=" : "",
                    q->is_set() ? param_value_text(*q).c_str() : "");
          continue;
        }
        p = *t.param;
      }
      // A module's mark shows as its name, and its module stays out.
      if (p and (p->get().flags & PM_AUTOLOAD) and ctx.params.local_scope() == 0) {
        s::printf("%s\n", shell_quote(name).c_str());
        continue;
      }
      // (Read through its getter: a tie's scalar, $PATH.)
      if (p) (void)ctx.params.lookup(name);
      // (Under POSIX_BUILTINS a read-only one is refused: typeset_one.)
      bool posix_ro = p and p->get().is_readonly() and ctx.opts.get(OPT_POSIXBUILTINS);
      if (p and p->get().is_set() and not posix_ro
          and (p->get().scope == ctx.params.local_scope() or ctx.params.local_scope() == 0)) {
        s::printf("%s=%s\n", shell_quote(name).c_str(), param_value_text(p->get()).c_str());
        continue;
      }
    }
    if (not array) {
      int one = typeset_one(cmd, name, one_attrs, ctx);
      if (one == TYPESET_WARNED) warned = true;
      else if (one != 0) rc = 1;
      continue;
    }
    // (A named reference's: what typeset made, the name it stands for.)
    str aname = typeset_target(array->value->name, one_attrs, ctx);
    // An association that stays (in the scope it had) and refuses the
    // value fails typeset; one typeset made, not (zsh's typeset_single).
    auto before = ctx.params.lookup(aname);
    int hash_scope = before and before->get().is_set() and before->get().is_hash()
                   ? before->get().scope : -1;
    ctx.typeset_array = array;
    int one = typeset_one(cmd, name, one_attrs, ctx);
    ctx.typeset_array = nullptr;
    if (one == TYPESET_WARNED) {
      warned = true;
      continue;
    }
    if (one != 0) {
      rc = 1;
      continue;
    }
    // A slice, `name[sub]=(…)`, was assigned there.
    if (array->value->subscript) continue;
    // Declared, and maybe -r: the value goes in all the same.
    const Assignment& a = *array->value;
    auto p = ctx.params.lookup(aname);
    bool lift = p and p->get().is_readonly();
    if (lift) p->get().flags &= ~PM_READONLY;
    auto r = set_array_value(ctx, aname, a);
    if (lift)
      if (auto q = ctx.params.lookup(aname)) q->get().flags |= PM_READONLY;
    if (not r) {
      zwarn(r.error());
      ctx.aborting = true;
      auto q = ctx.params.lookup(aname);
      if (hash_scope >= 0 and q and q->get().scope == hash_scope) rc = 1;
    }
  }
  // As in zsh, a name that can't be declared or assigned ends the command
  // line once the rest are done (but one zsh only warns of).
  if (rc != 0) ctx.aborting = true;
  return rc != 0 or warned ? 1 : 0;
}

int builtin_typeset(vec<str>& args, ExecContext& ctx) { return typeset_common(args, ctx, ""); }
// With zsh/param/private loaded `local -P` (or +P) declares private
// parameters (the module's bin_private takes `local` over, as its setup_
// does).
// (Its other options are then private's too: typeset_common.)
int builtin_local(vec<str>& args, ExecContext& ctx) {
  s::size_t end = option_words(args);
  for (s::size_t i = 1; i <= end; ++i)
    if (args[i].find('P') != str::npos and ctx.modules.is_loaded("zsh/param/private"))
      return builtin_private(args, ctx);
  return typeset_common(args, ctx, "");
}
int builtin_declare(vec<str>& args, ExecContext& ctx) { return typeset_common(args, ctx, ""); }
int builtin_integer(vec<str>& args, ExecContext& ctx) { return typeset_common(args, ctx, "i"); }
// zsh's `float` is `typeset -E`.
int builtin_float  (vec<str>& args, ExecContext& ctx) { return typeset_common(args, ctx, "E"); }

// `export` is `typeset -gx`.
int builtin_export(vec<str>& args, ExecContext& ctx) {
  return typeset_common(args, ctx, "gx");
}

// `readonly` is `typeset -r` (so local in a function), and `typeset -gr`
// under POSIX_BUILTINS, as in zsh.
int builtin_readonly(vec<str>& args, ExecContext& ctx) {
  return typeset_common(args, ctx, ctx.opts.get(OPT_POSIXBUILTINS) ? "gr" : "r");
}

// unfunction [-m] name …: unset -f.
int builtin_unfunction(vec<str>& args, ExecContext& ctx) {
  args.insert(args.begin() + 1, "-f");
  return builtin_unset(args, ctx);
}

// unset [-fmv] name …: -v (the default) removes parameters, `name[i]` or
// `name[key]` one element, -f functions, and -m takes patterns.
int builtin_unset(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "fmnv", "", o)) return 1;
  bool funcs   = o.has('f');
  bool pattern = o.has('m');
  // -n: a named reference itself, not what it stands for.
  bool ref     = o.has('n');
  if (o.next >= args.size()) return builtin_error(args[0], "not enough arguments");
  int  rc = 0;
  bool matched = false;   // -m: by any of the patterns
  bool bad     = false;   // ... one of which is no pattern
  // A name that isn't one, or a read-only parameter, is zsh's zerrnam /
  // zerr: the command line ends once the rest are done.
  struct Abort {
    ~Abort() { if (fatal) ctx.aborting = true; }
    ExecContext& ctx;
    bool         fatal = false;
  } abort{ctx};
  for (s::size_t i = o.next; i < args.size(); ++i) {
    const str& name = args[i];
    if (funcs) {
      vec<str> victims;
      if (pattern) {
        // Autoload-only names too.
        auto pat = CompiledPattern::compile(name);
        bad = bad_match_pattern(args[0], pat, name) or bad;
        for (const auto& [n, body] : ctx.functions)
          if (pat.matches(n)) victims.push_back(n);
        for (const auto& [n, _] : ctx.autoloads)
          if (pat.matches(n) and not ctx.functions.contains(n)) victims.push_back(n);
        matched = matched or not victims.empty();
      } else if (ctx.functions.contains(name) or ctx.autoloads.contains(name)) {
        victims.push_back(name);
      } else if (not ctx.opts.get(OPT_POSIXBUILTINS)) {
        // (POSIX: unsetting what isn't there is no error.)
        zwarnnamf(args[0], "no such hash table element: %s", name.c_str());
        rc = 1;
        continue;
      }
      for (const auto& v : victims) {
        ctx.functions.erase(v);
        ctx.function_files.erase(v);
        ctx.autoloads.erase(v);
        // `unset -f TRAPINT` removes the trap it was.
        if (v.starts_with("TRAP"))
          if (auto sig = SignalTable::name_to_sig(strv(v).substr(4)))
            if (ctx.signals.traps().get(*sig).action == TrapAction::Function)
              ctx.signals.set_trap(*sig, TrapAction::Default);
      }
      continue;
    }
    if (pattern) {
      auto pat = CompiledPattern::compile(name);
      bad = bad_match_pattern(args[0], pat, name) or bad;
      vec<str> victims;
      // jfsh's own read-only specials ($aliases, $EPOCHSECONDS, …, which
      // `zsh -f` doesn't have) are passed over.
      ctx.params.for_each([&](const Param& p) {
        if (not pat.matches(p.name)) return;
        matched = true;
        if (not ro_by_design(p)) victims.push_back(p.name);
      });
      // A read-only one ends the line, but leaves the status 0: zsh's
      // returnval is only for a bad pattern or no match.
      for (const auto& v : victims)
        if (auto r = ctx.params.unset(v, ref); not r) {
          zwarn(r.error());
          abort.fatal = true;
        }
      continue;
    }
    // (Of several such errors zsh tells the first.)
    auto bad_name = [&] {
      if (not abort.fatal) zwarnnamf("unset", "%s: invalid parameter name", name.c_str());
      rc = 1;
      abort.fatal = true;
    };
    // name[subscript]: one element of an array or associative array.
    if (auto lb = name.find('['); lb != str::npos and name.back() == ']') {
      str base = name.substr(0, lb);
      if (not is_identifier(base, ctx.opts.wide_idents())
          and (base.empty() or base.find_first_not_of("0123456789") != str::npos)) {
        bad_name();
        continue;
      }
      str key  = name.substr(lb + 1, name.size() - lb - 2);
      auto raw = ctx.params.lookup_raw(base);
      // A special hash with per-key handlers ($mapfile, a ztie'd db)
      // deletes just that key; a read-only key ($langinfo's) ends the line.
      if (raw and raw->get().handlers
          and (raw->get().handlers->unset_elem or raw->get().handlers->readonly_elem)) {
        if (auto r = ctx.params.unset_element(base, key); not r) {
          // zsh's zerr: the line ends, unset's status stays 0.
          zwarn(r.error());
          abort.fatal = true;
          continue;
        }
        if (raw->get().handlers->unset_elem) continue;
      }
      // A module's mark stays unloaded (zsh's getnode2): zsh takes it for
      // a scalar, whose subscript is a position, and position 0 is an error.
      if (raw and (raw->get().flags & PM_AUTOLOAD)) {
        auto v = math_eval(key, ctx.params, math_options(ctx), &ctx.modules.math_funcs());
        if (v and v->as_int() != 0) continue;
        str msg = v ? base + ": assignment to invalid subscript range" : v.error().message;
        zwarn(msg);
        rc = 1;
        continue;
      }
      auto p = ctx.params.lookup(base);
      if (not p or not p->get().is_set()) continue;
      Param& prm = p->get();
      // (A read-only association's key goes all the same: zsh's bin_unset
      // unsets it in the association's own table.  An array's or a scalar's
      // assignment fails, and zsh takes the error back: the line goes on.)
      if (prm.is_hash()) {
        if (auto* h = prm.hash_ptr()) h->erase(key);
      } else if (prm.is_array() or prm.is_scalar()) {
        // zsh's parse_subscript: the `]` that ends it needn't be the last.
        auto end = math_text_end(name, lb + 1, ']');
        if (end == str::npos or end == lb + 1) {
          zwarn("invalid subscript");
          rc = 1;
          abort.fatal = false;
          continue;
        }
        // An array's element (or range) becomes one empty element, when
        // it starts inside the array; a scalar's characters go (zsh's
        // bin_unset assigns "" to them, through a subscript that getindex
        // reads as an assignment's).
        Assignment a;
        a.name  = name.substr(0, end + 1);
        a.unset = true;
        a.array = prm.is_array();
        if (a.array) a.elements = {str{}};
        Expander ex(*ctx.executor, ctx);
        auto r = expand_subscript(ex, a, true);
        if (r) r = ctx.executor->assign_expanded(a);
        // (zsh takes back the error of a name before it as well.)
        rc = r ? 0 : 1;
        abort.fatal = false;
        if (not r) {
          // (A read-only one says so rather than that the range is empty.)
          // (Looked up again: a math function in the subscript may have unset it.)
          p = ctx.params.lookup(base);
          if (p and p->get().is_readonly()
              and r.error().message.ends_with("invalid subscript range"))
            zwarnf("read-only variable: %s", p->get().name.c_str());
          else
            zwarn(r.error());
        }
      } else {
        if (not abort.fatal) zwarnnamf("unset", "%s: invalid element for unset", base.c_str());
        rc = 1;
        abort.fatal = true;
      }
      continue;
    }
    if (not is_identifier(name, ctx.opts.wide_idents()) and name != "0") {
      bad_name();
      continue;
    }
    // A named reference to a positional parameter takes it out of $@ (not
    // $0), the ones after it moving down (zsh's unsetparam_pm on argn).
    str target = name;
    if (auto raw = ctx.params.lookup_ref(name); raw and raw->get().is_nameref() and not ref) {
      auto t = ctx.params.assign_target(name);
      if (t.positional()) {
        s::size_t n = s::strtoul(t.name.c_str(), nullptr, 10);
        if (n >= 1 and n <= ctx.positional.size())
          ctx.positional.erase(ctx.positional.begin() + static_cast<s::ptrdiff_t>(n - 1));
        continue;
      }
      if (not t.param) target = t.name;
    }
    // $ARGC (computed, no parameter jfsh keeps) is one of zsh's read-only
    // specials: zsh's zerr ends the line.
    if (target == "ARGC" and ctx.zsh_params and not ctx.params.lookup_raw(target)) {
      zwarnf("read-only variable: %s", target.c_str());
      rc = 1;
      abort.fatal = true;
      continue;
    }
    // (Under RESTRICTED, zsh's zerrnam.)
    if (auto e = ctx.params.restricted(target)) {
      zwarnnam("unset", e->message);
      rc = 1;
      abort.fatal = true;
      continue;
    }
    if (auto r = ctx.params.unset(name, ref); not r) {
      zwarn(r.error());
      // A read-only other side of a tie ends the line with status 0, as
      // zsh's error from inside the special's unset does.
      if (r.error().kind != ErrorKind::PermissionDenied) rc = 1;
      abort.fatal = true;
    }
  }
  // Nothing that a pattern matched (parameters, or functions with -f):
  // status 1, as zsh's.
  if (pattern and (bad or not matched)) rc = 1;
  return rc;
}

}  // namespace jfsh
