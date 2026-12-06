#ifndef JFSH_MODULES_ASSIST_H
#define JFSH_MODULES_ASSIST_H
// jfsh/modules/assist.h — the `jfsh/highlight` and `jfsh/autosuggest`
// modules (M16e).
//
// jfsh's own: zsh has neither.  Loading jfsh/highlight colours the line
// being edited as zsh-syntax-highlighting's main highlighter does, styles
// from $ZSH_HIGHLIGHT_STYLES; loading jfsh/autosuggest shows a suggestion
// after it as zsh-autosuggestions does ($ZSH_AUTOSUGGEST_STRATEGY and the
// rest) and adds its autosuggest-* widgets.  Both are off until loaded,
// so `zsh -f` behaviour is unchanged.  The work is the editor's
// (src/editor/syntax.cpp, src/editor/assist.cpp).

#include <jfsh/modules/module.h>

namespace jfsh {

void register_assist_modules(ModuleManager& mm);

}  // namespace jfsh

#endif  // JFSH_MODULES_ASSIST_H
