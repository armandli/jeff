#ifndef JFSH_CORE_ALIAS_TABLE_H
#define JFSH_CORE_ALIAS_TABLE_H
// jfsh/core/alias_table.h — the shell's aliases (`alias`, `unalias`).
//
// Mirrors zsh's aliastab and sufaliastab.  The lexer expands them as it
// reads tokens for the parser (Lexer::expand_alias); the builtins edit them.

#include <cstddef>

#include <string>
#include <utility>

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct AliasDef {
  str  text;
  bool global = false;   // -g: expands in any word position
};

struct AliasTable {
  // Regular and global aliases by name; `globals` counts the global ones, so
  // that where there are none only command words are looked up.
  void set(const str& name, AliasDef def) {
    auto& at = regular[name];
    globals += s::size_t{def.global} - s::size_t{at.global};
    at = s::move(def);
  }
  template<typename Pred>
  s::size_t erase_if(Pred pred) {
    return s::erase_if(regular, [&](const auto& kv) {
      bool hit = pred(kv);
      if (hit and kv.second.global) --globals;
      return hit;
    });
  }
  bool erase(const str& name) {
    auto it = regular.find(name);
    if (it == regular.end()) return false;
    globals -= it->second.global;
    regular.erase(it);
    return true;
  }
  void clear() noexcept {
    regular.clear();
    globals = 0;
  }

  HashTable<AliasDef> regular;   // changed only by the above
  HashTable<str>      suffix;    // -s: file extension → command text
  s::size_t           globals = 0;
};

// The aliases every shell starts with (zsh's createaliastable): run-help
// and which-command, which the widgets of those names run.
AliasTable default_aliases();

}  // namespace jfsh

#endif  // JFSH_CORE_ALIAS_TABLE_H
