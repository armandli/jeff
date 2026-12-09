#ifndef JFSH_MODULES_PRIVATE_H
#define JFSH_MODULES_PRIVATE_H
// jfsh/modules/private.h — the `zsh/param/private` module (M11).
//
// Contributes `private [typeset options] name[=value]…`: a local
// parameter seen only by the function that declared it, not by the
// functions it calls (they see the outer parameter of that name).

#include <jfsh/modules/module.h>

namespace jfsh {

void register_private_module(ModuleManager& mm);

// `private …`, and `local -P …` while the module is loaded.
int builtin_private(vec<str>& args, ExecContext& ctx);

// private's option letters (zsh's, with -n: jfsh's named references are
// zsh master's), which `local` takes while the module is loaded.
inline constexpr strv PRIVATE_OPTIONS = "AEFHLPRTUZahilmnprtux";

// How many words after args[0] are options, as zsh's execbuiltin reads
// them: `-x`, `+h`, `-L10`, up to the first that isn't one (`--`, `-`,
// `+`, `-5` or a name).
s::size_t option_words(const vec<str>& args) noexcept;

}  // namespace jfsh

#endif  // JFSH_MODULES_PRIVATE_H
