#ifndef JFSH_CORE_NAMEDDIR_H
#define JFSH_CORE_NAMEDDIR_H
// jfsh/core/nameddir.h — named directories (zsh's nameddirtab).
//
// `hash -d name=path` puts one in, `~name` reads it (and puts in a
// parameter's or a user's home directory it found, in an interactive
// shell), and a path is shown as `~name/rest` in prompts, by `dirs` and by
// ${(D)…} (zsh's finddir).

#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <jfsh/core/aliases.h>

namespace jfsh {

struct NamedDirs {
  struct Entry {
    str  dir;
    // From the user database (`~user`): an explicit one wins over it.
    bool user      = false;
    // $PWD and $OLDPWD under AUTO_NAME_DIRS: never shown as ~PWD.
    bool no_abbrev = false;
  };
  // The `~name` (`~` for the home directory) standing for the first `len`
  // bytes of a path.
  struct Prefix {
    str         tilde;
    s::size_t   len = 0;
  };

  opt<str> dir(strv name) const;
  // `hash -d name=dir`: the directory as given.
  void set(str name, str dir) { mDirs[s::move(name)] = Entry{s::move(dir)}; }
  // zsh's adduserdir: `dir` (null for none) for `name`, from a parameter
  // (or with `user`, the user database).  A user's entry doesn't replace
  // another; without `always` only a name already in the table changes.
  // A `dir` that isn't absolute takes the name out.  Trailing slashes go.
  void add_user_dir(const str& name, const str* dir, bool user, bool always);
  bool remove(strv name) { return mDirs.erase(str(name)) > 0; }
  void clear() noexcept { mDirs.clear(); }
  // Takes out all but the users' home directories.
  void remove_explicit() { s::erase_if(mDirs, [](const auto& e) { return not e.second.user; }); }
  bool empty() const noexcept { return mDirs.empty(); }
  // (name, directory) pairs, sorted by name.
  vec<s::pair<str, str>> sorted() const;
  // The named directory (or `home`, when it saves more) that saves the
  // most characters at the start of `path`, as zsh's finddir: its path is
  // all of `path` or ends at a `/` in it.
  opt<Prefix> find_prefix(strv path, strv home) const;
  // `path` with that prefix as `~name`; `path` itself when none fits.
  str abbreviate(strv path, strv home) const;

  // Dynamic named directories (zsh's subst_string_by_hook with
  // zsh_directory_name and $zsh_directory_name_functions): called with
  // `n` and a name for `~[name]`, `d` and a path for find_prefix; the
  // $reply of the first function that succeeds, nullopt when none does.
  // Set by the shell; empty, none is tried.
  func<opt<vec<str>>(strv how, strv arg)> dynamic{};

private:
  umap<str, Entry> mDirs;
};

}  // namespace jfsh

#endif  // JFSH_CORE_NAMEDDIR_H
