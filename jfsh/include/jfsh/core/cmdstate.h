#ifndef JFSH_CORE_CMDSTATE_H
#define JFSH_CORE_CMDSTATE_H
// jfsh/core/cmdstate.h — the entries of zsh's cmdstack.
//
// The constructs the code being run (PS4's %_) or read (PS2's %_) is
// inside, one byte each on a stack, innermost last; %_ and %^ name them.

namespace jfsh {

// zsh's CS_* (zsh.h), in its order.
enum CmdState : unsigned char {
  CS_FOR, CS_WHILE, CS_REPEAT, CS_SELECT, CS_UNTIL, CS_IF, CS_IFTHEN, CS_ELSE,
  CS_ELIF, CS_MATH, CS_COND, CS_CMDOR, CS_CMDAND, CS_PIPE, CS_ERRPIPE, CS_FOREACH,
  CS_CASE, CS_FUNCDEF, CS_SUBSH, CS_CURSH, CS_ARRAY, CS_QUOTE, CS_DQUOTE, CS_BQUOTE,
  CS_CMDSUBST, CS_MATHSUBST, CS_ELIFTHEN, CS_HEREDOC, CS_HEREDOCD, CS_BRACE, CS_BRACEPAR,
  CS_ALWAYS, CS_COUNT,
};

}  // namespace jfsh

#endif  // JFSH_CORE_CMDSTATE_H
