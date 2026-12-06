// jfsh/exec/spell.cpp — spelling correction (zsh's utils.c: spckword,
// spname, mindist, spdist).
#include <jfsh/exec/spell.h>

#include <cctype>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/builtins/util.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/subst.h>
#include <jfsh/glob/glob.h>

namespace jfsh {

namespace {

// The keyboards spdist knows mistyped letters on: each row 15 wide, so
// a key's neighbours are 1, 13, 14 and 15 away.
constexpr char QWERTY[] =
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n"
  "\t1234567890-=\t"
  "\tqwertyuiop[]\t"
  "\tasdfghjkl;'\n\t"
  "\tzxcvbnm,./\t\t\t"
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n"
  "\t!@#$%^&*()_+\t"
  "\tQWERTYUIOP{}\t"
  "\tASDFGHJKL:\"\n\t"
  "\tZXCVBNM<>?\n\n\t"
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n";
constexpr char DVORAK[] =
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n"
  "\t1234567890[]\t"
  "\t',.pyfgcrl/=\t"
  "\taoeuidhtns-\n\t"
  "\t;qjkxbmwvz\t\t\t"
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n"
  "\t!@#$%^&*(){}\t"
  "\t\"<>PYFGCRL?+\t"
  "\tAOEUIDHTNS_\n\t"
  "\t:QJKXBMWVZ\n\n\t"
  "\n\n\n\n\n\n\n\n\n\n\n\n\n\n";

// The character at `i`, NUL past the end (as the C strings have it).
char at(strv v, s::size_t i) noexcept { return i < v.size() ? v[i] : '\0'; }

int threshold(strv guess) { return static_cast<int>(guess.size() / 4) + 1; }

struct Speller {
  // The nearest name found so far, and how far it is.
  struct Found {
    str best;
    int dist = 100;
  };

  Speller(Executor& e, ExecContext& c) : ex(e), ctx(c) {}

  bool ignored(const opt<str>& pat, strv name) const {
    return pat and pattern_match(*pat, name, false, extended);
  }

  // zsh's spscan: `found` with the names of a table looked at, the
  // nearest kept (a later one as near wins).
  Found scan(vec<str> names, strv guess, Found found) const {
    s::sort(names.begin(), names.end());
    for (auto& n : names) {
      if (ignored(ignore, n)) continue;
      int nd = spell_distance(n, guess, threshold(guess), dvorak);
      if (nd <= found.dist) found = {s::move(n), nd};
    }
    return found;
  }

  // zsh's mindist: the entry of `dir` nearest `guess` (a directory when
  // `wantdir`).
  Found mindist(strv dir, strv guess, bool wantdir) const {
    str d = dir.empty() ? str(".") : str(dir);
    struct stat st{};
    if (::stat((d + "/" + str(guess)).c_str(), &st) == 0 and (not wantdir or S_ISDIR(st.st_mode)))
      return {str(guess), 0};
    Found found;
    DIR* dd = ::opendir(d.c_str());
    if (not dd) return found;
    while (dirent* e = ::readdir(dd)) {
      strv fn = e->d_name;
      if (ignored(ignore_file, fn)) continue;
      int nd = spell_distance(fn, guess, threshold(guess), dvorak);
      if (nd > found.dist) continue;
      if (wantdir
          and (::stat((d + "/" + str(fn)).c_str(), &st) != 0 or not S_ISDIR(st.st_mode)))
        continue;
      found.best = fn;
      found.dist = nd;
      if (nd == 0) break;
    }
    ::closedir(dd);
    return found;
  }

  // zsh's spname: each directory of `old` corrected while the corrections
  // stay under a threshold; nullopt when the first can't be.
  opt<str> spname(strv old) const {
    str out;
    s::size_t i = 0;
    int bestdist = 0, maxthresh = 0;
    for (;;) {
      while (i < old.size() and old[i] == '/') out += old[i++];
      if (i == old.size()) return out;
      s::size_t j = s::min(old.find('/', i), old.size());
      strv part = old.substr(i, j - i);
      // A single distance-2 correction or two of 1 for each part; longer
      // ones get more.
      int thresh = s::clamp(threshold(part), 3, 100);
      Found f = mindist(out, part, j < old.size());
      if (f.dist >= thresh) {
        if (bestdist < maxthresh) return out + str(old.substr(i));
        return s::nullopt;
      }
      maxthresh = bestdist + thresh;
      bestdist += f.dist;
      out += f.best;
      i = j;
    }
  }

  // zsh's hashcmd: a command of that name in $PATH.
  bool is_command(strv name) {
    return name.find('/') == strv::npos and ex.find_command(name).has_value();
  }

  vec<str> keys_of(const auto& table) const {
    vec<str> v;
    v.reserve(table.size());
    for (const auto& [name, _] : table) v.push_back(name);
    return v;
  }

  Executor&    ex;
  ExecContext& ctx;
  opt<str>     ignore;        // $CORRECT_IGNORE
  opt<str>     ignore_file;   // $CORRECT_IGNORE_FILE
  bool         dvorak   = false;
  bool         extended = false;
};

}  // namespace

int spell_distance(strv s, strv t, int thresh, bool dvorak) {
  if (s == t) return 0;
  // Any number of case mistakes: 1.
  s::size_t i = 0;
  while (i < s.size()
         and s::tolower(static_cast<unsigned char>(s[i]))
               == s::tolower(static_cast<unsigned char>(at(t, i))))
    ++i;
  if (i == s.size() and i == t.size()) return 1;
  if (thresh == 0) return 200;
  for (i = 0; i < s.size() and i < t.size(); ++i) {
    if (s[i] == t[i]) continue;   // (not "aa" taken as transposed)
    if (at(s, i + 1) == t[i] and at(t, i + 1) == s[i])   // transposed
      return spell_distance(s.substr(i + 2), t.substr(i + 2), thresh - 1, dvorak) + 1;
    if (at(s, i + 1) == t[i])   // a letter missing
      return spell_distance(s.substr(i + 1), t.substr(i), thresh - 1, dvorak) + 2;
    if (s[i] == at(t, i + 1))
      return spell_distance(s.substr(i), t.substr(i + 1), thresh - 1, dvorak) + 2;
    break;
  }
  if ((i == s.size() and t.size() - i == 1) or (i == t.size() and s.size() - i == 1)) return 2;
  const char* keymap = dvorak ? DVORAK : QWERTY;
  for (i = 0; i < s.size() and i < t.size(); ++i) {
    if (s[i] != t[i] and at(s, i + 1) == at(t, i + 1)) {
      // A mistyped letter: 2 for a key next to the right one.
      const char* z = s::strchr(keymap, s[i]);
      if (not z or *z == '\n' or *z == '\t')
        return spell_distance(s.substr(i + 1), t.substr(i + 1), thresh - 1, dvorak) + 1;
      s::ptrdiff_t k = z - keymap;
      for (int off : {-15, -14, -13, -1, 1, 13, 14, 15})
        if (t[i] == keymap[k + off])
          return spell_distance(s.substr(i + 1), t.substr(i + 1), thresh - 1, dvorak) + 2;
      return 200;
    }
    if (s[i] != t[i]) break;
  }
  return 200;
}

str spell_word(Executor& ex, strv word, bool cmd, char lead) {
  ExecContext& ctx = ex.context();
  const OptionState& opts = ctx.opts;
  str orig(word);
  bool autocd = cmd and opts.get(OPT_AUTOCD) and word != "." and word != "..";
  if (word.size() < 2) return orig;
  // A leading % is a job, a leading - an option.
  if (cmd ? word[0] == '%' : word[0] == '-') return orig;
  if (word == "in") return orig;
  if (cmd) {
    str w(word);
    if (ctx.functions.contains(w) or ctx.autoloads.contains(w) or ex.is_builtin(w)
        or ex.command_hash().contains(w) or ctx.aliases.regular.contains(w)
        or is_reserved_word(w))
      return orig;
    if (opts.get(OPT_HASHLISTALL) and ex.full_command_hash().contains(w)) return orig;
  }
  s::size_t slash = s::min(word.find('/'), word.size());
  if (lead == '~' and slash == word.size()) return orig;

  Speller sp{ex, ctx};
  auto param = [&ctx](strv name) -> opt<str> {
    auto p = ctx.params.lookup(name);
    if (not p or not p->get().is_set()) return s::nullopt;
    return p->get().scalar();
  };
  sp.ignore      = param("CORRECT_IGNORE");
  sp.ignore_file = param("CORRECT_IGNORE_FILE");
  sp.dvorak      = opts.get(OPT_DVORAK);
  sp.extended    = opts.get(OPT_EXTENDEDGLOB);

  auto ident = [](char c) { return s::isalnum(static_cast<unsigned char>(c)) or c == '_'; };
  Speller::Found found;
  bool have = false;
  str guess;
  s::size_t preflen = 0;
  char ic = 0;
  if (lead == '$' and slash == word.size()) {
    // A parameter's name.
    guess = word.substr(1);
    if (guess.empty() or not ident(guess[0])) return orig;
    ic = '$';
    vec<str> names;
    ctx.params.for_each([&names](const Param& p) { names.push_back(p.name); });
    found = sp.scan(s::move(names), guess, s::move(found));
    have = not found.best.empty();
  } else if (lead == '=') {
    // A command's (`=cmd`): the aliases and the commands hashed.
    if (slash < word.size()) return orig;
    guess = word.substr(1);
    if (sp.is_command(guess)) return orig;
    ic = '=';
    found = sp.scan(sp.keys_of(ctx.aliases.regular), guess, s::move(found));
    found = sp.scan(sp.keys_of(ex.command_hash()), guess, s::move(found));
    have = not found.best.empty();
  } else {
    guess = word;
    if (lead == '~' or lead == '$') {
      // The path after the expanded first part.
      ic = lead;
      if (slash + 1 >= word.size()) return orig;
      bool silent = set_warn_silent(true);
      Expander x{ex, ctx};
      auto r = x.scalar(word);
      bool failed = not r or ctx.aborting;
      ctx.aborting = ctx.abort_line = false;
      set_warn_silent(silent);
      if (failed) return orig;
      guess = s::move(*r);
      s::size_t tail = word.size() - slash - 1;
      if (guess.size() < tail) return orig;
      preflen = guess.size() - tail;
    }
    if (::access(guess.c_str(), F_OK) == 0) return orig;
    if (auto b = sp.spname(guess)) {
      found.best = s::move(*b);
      have = true;
    }
    if (slash == word.size() and cmd) {
      if (sp.is_command(guess)) return orig;
      found.dist = 100;
      vec<str> reswds(reserved_words().begin(), reserved_words().end());
      found = sp.scan(s::move(reswds), guess, s::move(found));
      found = sp.scan(sp.keys_of(ctx.aliases.regular), guess, s::move(found));
      vec<str> fns = sp.keys_of(ctx.functions);
      for (const auto& [name, _] : ctx.autoloads) fns.push_back(name);
      found = sp.scan(s::move(fns), guess, s::move(found));
      found = sp.scan(ex.builtin_names(), guess, s::move(found));
      found = sp.scan(sp.keys_of(ex.command_hash()), guess, s::move(found));
      if (autocd) {
        if (opts.get(OPT_CDABLEVARS)) {
          struct stat st{};
          auto v = param(guess);
          if (v and ::stat(v->c_str(), &st) == 0 and S_ISDIR(st.st_mode)) return orig;
        }
        // A directory in $cdpath, only when nearer than anything so far.
        auto cdpath = ctx.params.lookup("cdpath");
        if (cdpath and cdpath->get().is_set() and cdpath->get().is_array()) {
          for (const auto& dir : cdpath->get().array()) {
            Speller::Found f = sp.mindist(dir, word, true);
            if (f.dist < found.dist) found = s::move(f);
          }
        }
      }
      have = have or not found.best.empty();
    }
  }
  const str& best = found.best;
  if (not have or best.size() <= 1 or best == guess) return orig;
  if (not ic) return best;
  if (preflen) {
    // Not a correction of what the expansion gave.
    if (best.compare(0, preflen, guess, 0, preflen) != 0) return orig;
    return str(word.substr(0, slash + 1)) + best.substr(preflen);
  }
  return ic + best;
}

}  // namespace jfsh
