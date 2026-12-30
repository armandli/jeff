#ifndef JFSH_TESTS_MORE_INPUT_H
#define JFSH_TESTS_MORE_INPUT_H
// more_input.h — whether the text of a command needs more lines, asked of
// the parser as the shell's loops ask it: whether it asks for one.

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <jfsh/core/alias_table.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>
#include <jfsh/parser/parser.h>

namespace jfsh::test {

// zsh's cmdstack where reading `src` and its newline asks for the next line
// (CmdState bytes, innermost last), which PS2's %_ shows; nothing when
// `src` is complete, or an error.
inline opt<str> incomplete_cmd_stack(strv src, const AliasTable* aliases = nullptr) {
  str text{src};
  if (not text.ends_with('\n')) text += '\n';
  str stack;
  opt<str> at_end;
  StringInputSource in{s::move(text)};
  in.on_more([&](str&) {
    at_end = stack;
    return false;
  });
  Lexer lex{in};
  lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex};
  parser.set_aliases(aliases);
  auto* outer = s::exchange(ReadCmdStack, &stack);
  (void)parser.parse_input();
  ReadCmdStack = outer;
  return at_end;
}

inline bool is_incomplete(strv src, const AliasTable* aliases = nullptr) {
  return incomplete_cmd_stack(src, aliases).has_value();
}

}  // namespace jfsh::test

#endif  // JFSH_TESTS_MORE_INPUT_H
