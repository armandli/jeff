#ifndef JFSH_CORE_LOCALE_H
#define JFSH_CORE_LOCALE_H
// jfsh/core/locale.h — the locale that $LANG, $LC_ALL and $LC_* set, as
// zsh's setters for them do (params.c's setlang, lc_allsetfn, langsetfn,
// lcsetfn, scanendscope and endparamscope).
//
// The parameter table runs the setter as an assignment to one of them, or
// an unset, ends (ParamTable::note_assigned and flush_locale), and as a
// scope with a local of one ends (pop_scope), each with the value the
// parameter has then, so what follows (the length of a string, a
// character class, the line editor's motions) goes by it.  LC_NUMERIC
// stays the C locale jfsh formats and reads numbers in.

#include <cstddef>
#include <locale.h>
#if __has_include(<xlocale.h>)
#include <xlocale.h>
#endif
#include <span>

#include <jfsh/core/aliases.h>

namespace jfsh {

struct ParamTable;

// Whether assigning `name` changes the locale: LANG, LC_ALL, and the
// LC_* zsh has as special parameters.
bool locale_param(strv name) noexcept;

// The environment variables setlocale(LC_ALL, "") reads.
s::span<const strv> locale_variables() noexcept;
inline constexpr s::size_t LOCALE_VARIABLES = 8;

// zsh's setter of `name` (LANG, LC_ALL or an LC_*), run with the value it
// has now, `params.locale_environment()` the environment it sees.
void locale_assigned(ParamTable& params, strv name);

// endparamscope's last step, once a scope with a local of one has ended.
void locale_scope_ended(ParamTable& params);

// zsh's LC_NUMERIC, which jfsh keeps out of the global locale: the
// environment's at first, then as LANG, LC_ALL and LC_NUMERIC set it (an
// empty or unknown name changing nothing, as zsh's setters).  Null when
// the system has none.
locale_t numeric_locale();
// Back to the environment's, as a new shell starts (the in-process test
// shells, which also restore the global locale).
void reset_numeric_locale();

}  // namespace jfsh

#endif  // JFSH_CORE_LOCALE_H
