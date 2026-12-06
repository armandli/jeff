#ifndef JFSH_EXEC_SPELL_H
#define JFSH_EXEC_SPELL_H
// jfsh/exec/spell.h — spelling correction.
//
// Mirrors zsh's spckword, spname, mindist and spdist (utils.c): the
// nearest command, parameter or file name to a word typed wrong, as the
// spell-word widget (and CORRECT, which jfsh doesn't have yet) uses it.

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct Executor;

// zsh's spdist: how far typo `t` is from `s`: 0 the same, 1 for case
// alone, 2 for a letter missing, two swapped or a key next to the right
// one, and so on, `thresh` corrections deep; 200 when too far.
int spell_distance(strv s, strv t, int thresh, bool dvorak = false);

// zsh's spckword(&word, 0, cmd, 0): `word` (unquoted) corrected, or as
// it was.  `cmd`: the word is in command position, where commands,
// functions, builtins, aliases and reserved words are looked at as well
// as files; `lead` is the word's first character when it is a `~`, `$`
// or `=` the lexer took as such (zsh's Tilde, String, Equals tokens).
str spell_word(Executor& ex, strv word, bool cmd, char lead);

}  // namespace jfsh

#endif  // JFSH_EXEC_SPELL_H
