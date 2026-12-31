#ifndef JFSH_CORE_ALIAS_TABLE_H
#define JFSH_CORE_ALIAS_TABLE_H
// jfsh/core/alias_table.h — the shell's aliases (`alias`, `unalias`).
//
// Mirrors zsh's aliastab and sufaliastab.  The lexer expands them as it
// reads tokens for the parser (Lexer::expand_alias); the builtins (`disable
// -a` and `enable -a` too) and zsh/parameter's $aliases and the like edit them.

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
  // that where there are none only command words are looked up.  One that
  // `disable -a` turned off is in `off` instead, where nothing expands or
  // finds it (zsh's DISABLED nodes, which getnode passes by); a name is in one
  // of the two.
  void set(const str& name, AliasDef def, bool disabled = false) {
    erase(name);
    if (disabled) {
      off[name] = s::move(def);
      return;
    }
    globals += def.global;
    regular[name] = s::move(def);
  }
  void set_suffix(const str& name, str text, bool disabled = false) {
    erase_suffix(name);
    (disabled ? suffix_off : suffix)[name] = s::move(text);
  }
  // Those `pred` picks, disabled ones too; how many there were.
  template<typename Pred>
  s::size_t erase_if(Pred pred) {
    s::size_t n = s::erase_if(regular, pred) + s::erase_if(off, pred);
    count_globals();
    return n;
  }
  // Those of a kind, enabled or not ($aliases, $dis_galiases, …).
  void erase_kind(bool global, bool disabled) {
    s::erase_if(disabled ? off : regular,
                [&](const auto& kv) { return kv.second.global == global; });
    count_globals();
  }
  bool erase(const str& name) {
    auto it = regular.find(name);
    if (it == regular.end()) return off.erase(name) != 0;
    globals -= it->second.global;
    regular.erase(it);
    return true;
  }
  bool erase_suffix(const str& name) {
    return suffix.erase(name) != 0 or suffix_off.erase(name) != 0;
  }
  // `enable -a` (`on`) and `disable -a`: false when there is no alias `name`.
  bool enable(const str& name, bool on) {
    auto& from = on ? off : regular;
    auto it = from.find(name);
    if (it == from.end()) return (on ? regular : off).contains(name);
    AliasDef def = it->second;
    set(str(name), s::move(def), not on);
    return true;
  }
  bool enable_suffix(const str& name, bool on) {
    auto& from = on ? suffix_off : suffix;
    auto it = from.find(name);
    if (it == from.end()) return (on ? suffix : suffix_off).contains(name);
    str text = it->second;
    set_suffix(str(name), s::move(text), not on);
    return true;
  }
  void clear() noexcept {
    regular.clear();
    off.clear();
    globals = 0;
  }
  void clear_suffix() noexcept {
    suffix.clear();
    suffix_off.clear();
  }

  HashTable<AliasDef> regular;   // changed only by the above, as `off` is
  HashTable<AliasDef> off;
  HashTable<str>      suffix;    // -s: file extension → command text
  HashTable<str>      suffix_off;
  s::size_t           globals = 0;

private:
  void count_globals() {
    globals = 0;
    for (const auto& [name, def] : regular) globals += def.global;
  }
};

// The aliases every shell starts with (zsh's createaliastable): run-help
// and which-command, which the widgets of those names run.
AliasTable default_aliases();

}  // namespace jfsh

#endif  // JFSH_CORE_ALIAS_TABLE_H
