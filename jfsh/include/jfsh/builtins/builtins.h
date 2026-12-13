#ifndef JFSH_BUILTINS_BUILTINS_H
#define JFSH_BUILTINS_BUILTINS_H
// jfsh/builtins/builtins.h — shell builtin commands.
//
// Mirrors zsh's builtin.c / bltins1.c / bltins2.c.
// Each builtin is a function: (argv, ExecContext&) → exit_code.

#include <cstdint>

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct ExecContext;  // forward — defined in executor.h

enum BuiltinFlags : s::uint32_t {
  BINF_NONE     = 0,
  BINF_SPECIAL  = 1 << 0,  // POSIX special builtin (errors exit script)
  BINF_ASSIGN   = 1 << 1,  // accepts name=value args (like typeset)
  BINF_TYPESET  = 1 << 2,  // is a typeset variant
  BINF_PRINT    = 1 << 3,  // print / echo family
  BINF_ECHOOPT  = 1 << 4,  // echo with -e / -E options
  BINF_NOGLOB   = 1 << 5,  // don't glob-expand arguments
  BINF_PSPECIAL = 1 << 6,  // pseudo-special (like `export`)
};

using BuiltinFn = func<int(vec<str>&, ExecContext&)>;

struct BuiltinDef {
  const char* name;
  BuiltinFn   fn;
  s::uint32_t flags;
  int         min_args = 0;
  int         max_args = -1;  // -1 = unlimited
};

struct BuiltinTable {
  void register_all();

  optref<const BuiltinDef> find(strv name) const noexcept;

  void add(BuiltinDef def) { mTable.emplace(def.name, s::move(def)); }

  void for_each(func<void(const BuiltinDef&)>) const;

private:
  HashTable<BuiltinDef> mTable;
};

// POSIX special builtins
int builtin_break     (vec<str>&, ExecContext&);
int builtin_colon     (vec<str>&, ExecContext&);
int builtin_continue  (vec<str>&, ExecContext&);
int builtin_dot       (vec<str>&, ExecContext&);
int builtin_eval      (vec<str>&, ExecContext&);
int builtin_exec      (vec<str>&, ExecContext&);
int builtin_exit      (vec<str>&, ExecContext&);
int builtin_logout    (vec<str>&, ExecContext&);
int builtin_export    (vec<str>&, ExecContext&);
int builtin_readonly  (vec<str>&, ExecContext&);
int builtin_return    (vec<str>&, ExecContext&);
int builtin_set       (vec<str>&, ExecContext&);
int builtin_shift     (vec<str>&, ExecContext&);
int builtin_getopts   (vec<str>&, ExecContext&);
int builtin_unfunction(vec<str>&, ExecContext&);
int builtin_enable    (vec<str>&, ExecContext&);
int builtin_disable   (vec<str>&, ExecContext&);
int builtin_times     (vec<str>&, ExecContext&);
int builtin_trap      (vec<str>&, ExecContext&);
int builtin_unset     (vec<str>&, ExecContext&);

// Directory stack
int builtin_cd        (vec<str>&, ExecContext&);
int builtin_pushd     (vec<str>&, ExecContext&);
int builtin_popd      (vec<str>&, ExecContext&);
int builtin_dirs      (vec<str>&, ExecContext&);
// AUTO_CD: the directory a command word names, run as `cd -- dir`;
// `prints` set when found through $cdpath or CDABLE_VARS.
opt<str> autocd_dir(const str& word, ExecContext& ctx, bool& prints);

// Job control
int builtin_bg        (vec<str>&, ExecContext&);
int builtin_fg        (vec<str>&, ExecContext&);
int builtin_jobs      (vec<str>&, ExecContext&);
int builtin_wait      (vec<str>&, ExecContext&);
int builtin_disown    (vec<str>&, ExecContext&);
int builtin_suspend   (vec<str>&, ExecContext&);
int builtin_kill      (vec<str>&, ExecContext&);

// Variables / typeset
int builtin_typeset   (vec<str>&, ExecContext&);
int builtin_local     (vec<str>&, ExecContext&);
int builtin_declare   (vec<str>&, ExecContext&);
int builtin_integer   (vec<str>&, ExecContext&);
int builtin_float     (vec<str>&, ExecContext&);

// History
int builtin_fc        (vec<str>&, ExecContext&);
// fc -P: saves the pushed history (fc -p) and brings the one before back;
// with `save` false it is dropped unsaved.
bool hist_stack_pop(ExecContext& ctx, bool save = true);
int builtin_history   (vec<str>&, ExecContext&);
int builtin_r         (vec<str>&, ExecContext&);

// Misc
int builtin_alias     (vec<str>&, ExecContext&);
int builtin_unalias   (vec<str>&, ExecContext&);
int builtin_unhash    (vec<str>&, ExecContext&);
int builtin_where     (vec<str>&, ExecContext&);
int builtin_ttyctl    (vec<str>&, ExecContext&);
int builtin_builtin   (vec<str>&, ExecContext&);
int builtin_command   (vec<str>&, ExecContext&);
int builtin_echo      (vec<str>&, ExecContext&);
int builtin_print     (vec<str>&, ExecContext&);
int builtin_printf    (vec<str>&, ExecContext&);
int builtin_read      (vec<str>&, ExecContext&);
// getln: `read -zr` with only -AclneE (zsh's bin_read as getln).
int builtin_getln     (vec<str>&, ExecContext&);
// pushln: `print -nz`, its arguments all words (zsh's bin_print as pushln).
int builtin_pushln    (vec<str>&, ExecContext&);
int builtin_source    (vec<str>&, ExecContext&);
// zcompile: writes and lists .zwc files (exec/zwc.cpp).
int builtin_zcompile  (vec<str>&, ExecContext&);
int builtin_hash      (vec<str>&, ExecContext&);
int builtin_rehash    (vec<str>&, ExecContext&);
int builtin_pwd       (vec<str>&, ExecContext&);
int builtin_true      (vec<str>&, ExecContext&);
int builtin_false     (vec<str>&, ExecContext&);
int builtin_test      (vec<str>&, ExecContext&);
int builtin_ulimit    (vec<str>&, ExecContext&);
int builtin_limit     (vec<str>&, ExecContext&);
int builtin_unlimit   (vec<str>&, ExecContext&);
// The limits `limit` set for the shell's commands, taken by a child (zsh's
// setlimits in entersubsh).
void apply_child_limits(ExecContext& ctx);
int builtin_umask     (vec<str>&, ExecContext&);
int builtin_zmodload  (vec<str>&, ExecContext&);
int builtin_autoload  (vec<str>&, ExecContext&);
int builtin_functions (vec<str>&, ExecContext&);
int builtin_whence    (vec<str>&, ExecContext&);
int builtin_which     (vec<str>&, ExecContext&);
int builtin_type      (vec<str>&, ExecContext&);
int builtin_compdef   (vec<str>&, ExecContext&);
int builtin_compadd   (vec<str>&, ExecContext&);
int builtin_compset   (vec<str>&, ExecContext&);
int builtin_compquote (vec<str>&, ExecContext&);
// The completion conditions `[[ -prefix [n] pat ]]`, `-suffix [n] pat`,
// `-after pat` and `-between pat pat` (zsh/complete).  Returns the status,
// or -1 when `op` is none of them (or has the wrong number of arguments).
int cond_completion(strv op, const vec<str>& args, ExecContext& ctx);
int builtin__files    (vec<str>&, ExecContext&);
int builtin__directories(vec<str>&, ExecContext&);
int builtin__command_names(vec<str>&, ExecContext&);
int builtin_setopt    (vec<str>&, ExecContext&);
int builtin_unsetopt  (vec<str>&, ExecContext&);
int builtin_bindkey   (vec<str>&, ExecContext&);
int builtin_vared     (vec<str>&, ExecContext&);
int builtin_zle       (vec<str>&, ExecContext&);
int builtin_sched     (vec<str>&, ExecContext&);
int builtin_let       (vec<str>&, ExecContext&);
int builtin_emulate   (vec<str>&, ExecContext&);
int builtin_noglob    (vec<str>&, ExecContext&);
int builtin_dash      (vec<str>&, ExecContext&);

// typeset and its variants (src/builtins/vars.cpp); `implied` holds the
// options the variant stands for ("gx" for export).
int typeset_common(vec<str>& args, ExecContext& ctx, strv implied);

}  // namespace jfsh

#endif  // JFSH_BUILTINS_BUILTINS_H
