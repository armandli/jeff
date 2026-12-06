#include <jfsh/core/nameddir.h>

#include <climits>
#include <cstdlib>

#include <algorithm>

namespace jfsh {

namespace {

// zsh's dircmp: `dir` is all of `path`, or the part before a `/`.
bool dir_prefix(strv dir, strv path) {
  return path.starts_with(dir) and (path.size() == dir.size() or path[dir.size()] == '/');
}

}  // namespace

opt<str> NamedDirs::dir(strv name) const {
  auto it = mDirs.find(str(name));
  return it == mDirs.end() ? opt<str>{} : opt<str>{it->second.dir};
}

void NamedDirs::add_user_dir(const str& name, const str* dir, bool user, bool always) {
  bool known = mDirs.contains(name);
  if ((user and known) or (not always and not known)) return;
  if (not dir or dir->empty() or (*dir)[0] != '/' or dir->size() >= PATH_MAX) {
    mDirs.erase(name);
    return;
  }
  // Trailing slashes go, unless the path is only slashes (zsh keeps
  // those: a leading `//` can mean something).
  s::size_t end = dir->find_last_not_of('/');
  Entry e{end == str::npos ? *dir : dir->substr(0, end + 1), user, false};
  e.no_abbrev = name == "PWD" or name == "OLDPWD";
  mDirs[name] = s::move(e);
}

vec<s::pair<str, str>> NamedDirs::sorted() const {
  vec<s::pair<str, str>> out;
  out.reserve(mDirs.size());
  for (const auto& [name, e] : mDirs) out.emplace_back(name, e.dir);
  s::sort(out.begin(), out.end());
  return out;
}

opt<NamedDirs::Prefix> NamedDirs::find_prefix(strv path, strv home) const {
  opt<Prefix> best;
  // What each saves: its path's length less its name's.  $HOME as it is
  // (a `/` saves nothing), and first: a named directory must save more;
  // between those that save as much the first name in order wins.
  long saved = 0;
  const str* best_name = nullptr;
  if (home.size() > 1 and dir_prefix(home, path)) {
    best = Prefix{"~", home.size()};
    saved = static_cast<long>(home.size());
  }
  for (const auto& [name, e] : mDirs) {
    long diff = static_cast<long>(e.dir.size()) - static_cast<long>(name.size());
    if (e.no_abbrev or diff <= 0 or diff < saved or not dir_prefix(e.dir, path)) continue;
    if (diff == saved and (not best_name or name > *best_name)) continue;
    best = Prefix{"~" + name, e.dir.size()};
    saved = diff;
    best_name = &name;
  }
  // zsh_directory_name's `d`: $reply is the name and the length of the
  // prefix it stands for, used when that is longer than what the best so
  // far saves (as zsh's finddir compares them).
  if (dynamic) {
    if (auto r = dynamic("d", path); r and r->size() >= 2) {
      long len = s::strtol((*r)[1].c_str(), nullptr, 10);
      if (len > saved)
        best = Prefix{"~[" + (*r)[0] + "]", s::min(static_cast<s::size_t>(len), path.size())};
    }
  }
  return best;
}

str NamedDirs::abbreviate(strv path, strv home) const {
  auto p = find_prefix(path, home);
  return p ? p->tilde + str(path.substr(p->len)) : str(path);
}

}  // namespace jfsh
