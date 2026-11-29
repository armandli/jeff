#ifndef JFSH_MODULES_COMPCTL_H
#define JFSH_MODULES_COMPCTL_H
// jfsh/modules/compctl.h — the `zsh/compctl` module (M11).
//
// Contributes `compctl` and `compcall`, zsh's old completion control, on
// top of jfsh's completion engine.  Definitions (flags, + alternatives,
// -x conditions, pattern names, -C/-D/-T, global -M matchers) are parsed,
// kept and listed as zsh does.  A command with a compctl completes through
// it: -T first, the pattern compctls, then its own, trying + alternatives
// and -x conditions; of the flags, -f -/ -c -g -W -k -K -P -S, the
// parameter, alias, function, builtin, option, widget and user ones make
// matches.  Pattern compctls only apply to commands that have one of their
// own, -C and -D only through compcall.

#include <jfsh/modules/module.h>

namespace jfsh {

void register_compctl_module(ModuleManager& mm);

}  // namespace jfsh

#endif  // JFSH_MODULES_COMPCTL_H
