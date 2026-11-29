#ifndef JFSH_GLOB_GLOB_H
#define JFSH_GLOB_GLOB_H
// jfsh/glob/glob.h — pathname globbing and pattern matching.
//
// Mirrors zsh's glob.c / pattern.c.  Supports:
//   Basic:   * ? [...]
//   Extended (EXTENDEDGLOB): ^ ~ # ## (zsh)
//   GLOBDOTS, GLOBCOMPLETE, NULLGLOB, NOMATCH options
//   Glob qualifiers: (.) files only, (/) dirs, (*) executables, etc.
//   Recursive glob: **/ (GLOBRECURSE)

#include <cstdint>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/types.h>

namespace jfsh {

enum GlobFlags : s::uint32_t {
  GLOB_NONE     = 0,
  GLOB_EXTGLOB  = 1 << 0,
  GLOB_DOTFILES = 1 << 1,
  GLOB_NOCASE   = 1 << 2,
  GLOB_NULLGLOB = 1 << 3,
  GLOB_NOMATCH  = 1 << 4,
  GLOB_MARK     = 1 << 5,
  GLOB_NUMERIC  = 1 << 6,
  GLOB_RECURSE  = 1 << 7,
};

// What glob qualifiers need from the shell: running code (`e:code:`,
// `+func`) and applying modifiers (`:t`, `:s/a/b/`).
struct GlobHooks {
  // Runs `code` (with `is_func`, calls the function it names) with $REPLY
  // set to `file`.  Null when it fails; else the names to use instead
  // ($reply, or $REPLY when changed), or none to keep `file`.
  func<opt<vec<str>>(strv code, bool is_func, const str& file)> eval;
  // Applies `modifiers` (`:t:r`, with the colons) to `file`.
  func<Result<str>(strv modifiers, const str& file)> modify;
  // zsh's badcshglob, for the word list being expanded: 2 is or'ed in
  // when a pattern matched, 1 when one failed under CSH_NULL_GLOB (and was
  // dropped).
  int* bad_csh_glob = nullptr;
};

struct GlobPattern {
  str                    raw;
  GlobFlags              flags = GLOB_NONE;

  static GlobPattern compile(strv pat, GlobFlags flags = GLOB_NONE);
};

// Whether the locale's characters may take several bytes (UTF-8).
bool locale_multibyte() noexcept;

// A pattern compiled once and matched many times.  Syntax, in the escaped
// form the expander produces (a `\` makes the next character literal):
//   *  ?  [abc] [a-z] [!x] [^x] [[:alpha:]]   (a|b)   a|b   <lo-hi>
// and, with `extended`, zsh's EXTENDED_GLOB operators:
//   x#  (zero or more x)   x##  (one or more)   a~b  (a but not b)
//   ^pat  (anything but pat, which runs to the next `|`, `)` or `~`)
//   (#i) (#l) (#I) (#b) (#B) (#m) (#M) (#aN) (#s) (#e) (#cN,M)  globbing flags
// What a match found: the extent of each (#b) group in bytes, npos when it
// took no part.
struct PatternMatch {
  vec<s::pair<s::size_t, s::size_t>> groups;
};

// How a prefix match is looked for, kept by the caller across the calls
// of one search through a string (each position of one ${x//…}).
struct PrefixSearch {
  // (#s) fails even at the start, (#e) even at the end, as where zsh's
  // matcher has its PAT_NOTSTART or PAT_NOTEND left set.
  bool notstart = false;
  bool notend   = false;
  // The backtracker, which decides the patterns whose zsh quirks the VM
  // does not follow (a stale (#cN,M) start, marks of nested repeats,
  // some leaked flags), ran out of steps in this search, longest or
  // shortest; the calls after it take the VM's answer instead of trying.
  bool gave_up  = false;
  // A shortest search after the search for the end zsh's reaches first,
  // which found `below`: only matches ending before it are looked for
  // (with (#aN), which tries each length of the text cut there).
  s::size_t below = strv::npos;
  // With (#aN), which has no VM to fall back on, the backtracker gave up
  // in this search: what it found is not the answer.
  bool lost = false;
};

// Which matcher decides: normally (Auto) the VM, and the backtracker where
// zsh's quirks need it, with the VM's answer where it gives up.  Tests
// compare the two: Backtrack has the backtracker decide for every
// pattern, Vm the VM for every pattern without (#aN).
enum class PatternEngine : s::uint8_t { Auto, Backtrack, Vm };

struct CompiledPattern {
  struct Node;
  struct Impl;

  // With `multibyte`, `?`, `[…]` and literals match a UTF-8 character, not
  // a byte.  A pattern zsh calls bad (`(#X)`, `#a`, `*#`) compiles to one
  // that matches nothing, with bad() true.
  static CompiledPattern compile(strv pattern,
                                 bool case_insensitive = false,
                                 bool extended = false,
                                 bool multibyte = locale_multibyte());

  // Whole-string match; `info` gets the backreferences.
  bool matches(strv text, PatternMatch* info = nullptr) const;
  // Whether text[b, e) matches, with (#s) and (#e) still at the start and
  // end of the whole `text` (${x/a(#e)/…} tries each part of x); the
  // backreferences in `info` count from b.
  bool matches(strv text, s::size_t b, s::size_t e, PatternMatch* info = nullptr) const;
  // The same, setting search.lost when (#aN)'s backtracker gave up (the
  // answer, false, is then not known).
  bool matches(strv text, s::size_t b, s::size_t e, PatternMatch* info,
               PrefixSearch& search) const;
  // Length of the shortest prefix of `text` that matches, or with
  // `longest` the one zsh's `##` takes: where its greedy search, with the
  // end left open, first gets to the end of the pattern (${x##(a|aa)} on
  // aaa takes `a`).  npos when none matches.
  s::size_t match_prefix(strv text, bool longest, PatternMatch* info = nullptr) const;
  // The same for the part of `text` from b, as matches() with a window,
  // looked for as `search` says.
  s::size_t match_prefix(strv text, s::size_t b, bool longest, PatternMatch* info = nullptr,
                         PrefixSearch* search = nullptr) const;
  // The first character start p in [from, until), as the matcher reads
  // characters from `from`, or with `last` the last, from which text[p, …)
  // matches: with `whole` to its end, as matches() with `search` decides,
  // else a prefix, as match_prefix() with `search` and longest.  npos when
  // none; with `whole`, `info` gets the match's groups.  The VM finds it
  // in one run where trying the starts one at a time would read more; else
  // each is tried, in order (`search` then changes as with those calls).
  s::size_t find_start(strv text, s::size_t from, s::size_t until, bool whole, bool last,
                       PrefixSearch& search, PatternMatch* info = nullptr) const;
  // Whether, from one place and with one PrefixSearch, a shortest prefix
  // match exists where a longest one does and ends no later than it (the
  // VM decides): without groups, the shortest search then answers alone.
  bool ordered_ends() const noexcept;
  // (#b) groups, and (#m), which set $match … and $MATCH … after a match.
  bool backrefs() const noexcept;
  // Whether (#aN) allows errors somewhere: only the backtracker runs it.
  bool approximate() const noexcept;
  bool sets_match() const noexcept;
  // Whether the pattern was bad, so callers report "bad pattern".
  bool bad() const noexcept;
  // Whether characters may take several bytes, as compile() was told.
  bool multibyte() const noexcept;
  // The same pattern matched as `e` says (for tests).
  CompiledPattern engine(PatternEngine e) const;

private:
  sptr<const Impl> mImpl;
  PatternEngine    mEngine = PatternEngine::Auto;
};

// After `pat` matched `len` bytes of `text` from `start`: with (#b) sets
// $match, $mbegin and $mend to the groups, with (#m) $MATCH, $MBEGIN and
// $MEND to the match.  The indexes count characters, 1-based (0-based
// under `ksh_arrays`); `start_char`, when known, is the characters before
// `start`.
void set_match_params(ParamTable& params, const CompiledPattern& pat, strv text,
                      s::size_t start, s::size_t len, const PatternMatch& m,
                      bool ksh_arrays = false, s::size_t start_char = strv::npos);

// Expands `pat` against the file system.  `pat.raw` is in the escaped form
// described above; zsh's glob qualifiers at the end (`(.)`, `(N-/)`,
// `(#qf:g+w:)`, `(e:code:)`, `(:t)`, …) are honoured, those that run code
// or modify through `hooks`.  Returns the sorted matches; with none,
// nothing under NULL_GLOB or CSH_NULL_GLOB, an error under NOMATCH, and
// otherwise the pattern itself with escapes removed.
Result<vec<str>> glob_expand(
  const GlobPattern& pat,
  const OptionState& opts,
  const GlobHooks*   hooks = nullptr);

Result<vec<str>> expand_args(
  vec<str>           args,
  const OptionState& opts);

bool pattern_match(
  strv pattern,
  strv text,
  bool case_insensitive = false,
  bool extended = false) noexcept;

bool ext_pattern_match(
  strv pattern,
  strv text) noexcept;

// zsh's sort order (sort.c), for globs and the (o) flag: the locale's
// collation, with runs of digits compared by value when `numeric`.  Ties
// break by byte value, so different strings never compare equal.
int collate(const str& a, const str& b, bool numeric = false);
// Sorts `v` in collate() order.
void collate_sort(vec<str>& v, bool numeric = false);
// The strxfrm() form of `s`: keys compare bytewise as collate() orders
// their strings without `numeric`, ties aside.
str collate_key(const str& s);

// True when `s` contains an unescaped pattern character.
bool has_glob_chars(strv s, bool extended = false) noexcept;

// The shell's options, which patterns read as they are compiled, as zsh's
// patcompile reads them: under SH_GLOB `(` doesn't group and `<…>` is no
// numeric range (zsh's zpc_special).  Without them, zsh's defaults.
void set_pattern_options(const OptionState* opts) noexcept;

// Removes the `\` escapes of a pattern, leaving its literal text.
str glob_unescape(strv s);

}  // namespace jfsh

#endif  // JFSH_GLOB_GLOB_H
