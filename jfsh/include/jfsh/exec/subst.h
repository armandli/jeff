#ifndef JFSH_EXEC_SUBST_H
#define JFSH_EXEC_SUBST_H
// jfsh/exec/subst.h — word expansion.
//
// Mirrors zsh's subst.c (prefork/postfork) and the parts of glob.c and
// utils.c it calls.  A word goes through, in zsh's order:
//   1. parameter, command and arithmetic substitution, left to right
//      ($x ${x…} $(…) `…` $((…)) $[…]), with quote handling: '…', "…",
//      $'…' and backslash;
//   2. word splitting: unquoted arrays become separate words, unquoted
//      command substitutions are split on $IFS, scalars only with
//      SH_WORD_SPLIT or ${=x};
//   3. brace expansion {a,b} {1..5} {a..e} {01..10..2} (and {abc} under
//      BRACE_CCL), skipped under IGNORE_BRACES;
//   4. tilde (~ ~user ~+ ~-) and `=cmd` (EQUALS) expansion;
//   5. filename generation (globbing), through glob_expand;
//   6. quote removal, and removal of empty unquoted words.
// Characters that came from quotes or from an expansion are literal for
// steps 3–5, unless GLOB_SUBST or ${~x} asks otherwise.
//
// Process substitution `<(…)` `>(…)` `=(…)` is left to the executor.

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/builtins/math.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>
#include <jfsh/glob/glob.h>

namespace jfsh {

// Index of the character that closes the bracket at w[open] (`[`, `(` or
// `{`), skipping quoted text and nested substitutions; npos when it is
// never closed.  `dq`: inside a ${…} in double quotes.
s::size_t find_close(strv w, s::size_t open, bool dq = false);

// zsh's dquote_parse for arithmetic, as the lexer's read_math: in `w`
// from `i`, the index of the `endchar` (`)` or `]`) that ends the text, at
// no depth of parentheses, brackets, `${…}` or backquotes; npos where a
// `)` or `]` closes none (no arithmetic) or the text ends first.  A quote
// is a character (but a `"` in `${…}`).
s::size_t math_text_end(strv w, s::size_t i, char endchar);
// An association's key as zsh's getarg reads its text again, before it is
// expanded: without the `"` of a `${…}` a bracket follows.  Only a key with
// quotes in one (quotes_in_braces) changes.
Result<str> requoted_key(strv key);
inline bool quotes_in_braces(strv key) noexcept {
  s::size_t open = key.find("${");
  return open != strv::npos and key.substr(open, key.rfind('}') - open).find('"') != strv::npos;
}

struct Executor;
struct ExecContext;

struct Expander {
  Expander(Executor& exec, ExecContext& ctx) noexcept
    : mExec{exec}, mCtx{ctx} {}

  // Command arguments: every step, so one word may become several or none.
  // An unquoted `<(cmd)` or `>(cmd)` in the word as written, or `=(cmd)`
  // at its start, is a process substitution (Executor::procsubst); one
  // in quotes or in a parameter's value never is.
  // `assign`: the elements of an array assignment (zsh's PREFORK_ASSIGN:
  // `~` and `=cmd` after each `:` too).
  Result<vec<str>> words(s::span<const str> words, bool assign = false) {
    vec<str> out;
    if (auto r = words_into(words, out, assign); not r) return s::unexpected(r.error());
    return out;
  }
  Result<vec<str>> words(const vec<str>& w, bool assign = false) {
    return words(s::span<const str>(w), assign);
  }
  // words() appending to `out`.  `tokens`, when given, gets for each word
  // appended whether its word kept an active glob character or a literal
  // `-` until its globbing (zsh's has_token after prefork).
  Result<void> words_into(s::span<const str> words, vec<str>& out, bool assign = false,
                          vec<bool>* tokens = nullptr);

  // A word that stays one word: assignment values, here-strings, `>&N`
  // targets.  No splitting, braces or globbing; arrays are joined with
  // spaces.  With `assignment`, `~` also expands after `=` and `:`.
  // Process substitutions run as for words().  With `glob_assign` (an
  // assignment of the command line, not typeset's) GLOB_ASSIGN globs it.
  Result<str> scalar(strv word, bool assignment = false, bool glob_assign = false);

  // Whether the words to come have `~` and `=cmd` after their first `=`
  // (PREFORK_TYPESET) in place of MAGIC_EQUAL_SUBST's say: true for those
  // of a builtin with zsh's BINF_MAGICEQUALS (typeset, alias, hash, …)
  // not parsed as the reserved word, false for the reserved word's.
  void typeset_words(opt<bool> on) noexcept { mTypesetWords = on; }
  // words() called for each word of one list: CSH_NULL_GLOB's "no match"
  // is for the whole list, reported by csh_list_end.
  // (Gives what the list's globs found so far, 1 for one with no match and
  // 2 for one with some; the new list starts from `found`.)
  int csh_list_begin(int found = 0) noexcept { return s::exchange(mCshList, found).value_or(0); }
  // The glob words to come are a command's, kept unglobbed until all its
  // words are expanded (glob_held), as zsh's execcmd_exec globs them once
  // it has forked for an external command.
  void hold_globs(bool on) noexcept { mHoldGlobs = on; }
  // Where in the output the first word kept goes, npos with none left.
  s::size_t held_at() const noexcept {
    return mHeldDone < mHeld.size() ? mHeld[mHeldDone].at : str::npos;
  }
  // Whether globbing a word kept may run code: its qualifiers have an `e`,
  // a `+` or a `[` (e:…:, +func, oe:…:, [n,m]).
  bool held_runs_code() const noexcept;
  // Globs the words kept into their places in `out`, or the first alone
  // (`one`); with `literal` they stay as they are (after `noglob`).
  Result<void> glob_held(vec<str>& out, bool one = false, bool literal = false);
  // `rm`'s words in an interactive shell without RM_STAR_SILENT: asks about
  // each kept `*`, or one after a last `/` (Executor::check_rm_all, zsh's
  // execcmd_exec, before globbing).  False for a no.
  bool rm_star_ask();
  Result<void> csh_list_end();
  // The last of the words in `out`, one that is globbed as it was before
  // (what zsh's execcmd_exec sets $_ to).
  str last_word(const vec<str>& out) const;

  // Text that isn't a word of the script ($mailpath messages): no process
  // substitution.
  void no_process_substitution() noexcept { mProcSubst = false; }
  // A `[[ ]]` run with no job of its own (a simple sublist, zsh's
  // execsimple): a process substitution has nothing to wait for it there,
  // and is zsh's "cannot be used here" error.
  void process_substitution_needs_job() noexcept { mProcSubstNoJob = true; }
  // The right side of `[[ a = b ]]`: a process substitution in the
  // pattern runs, as zsh's cond_subst runs it.
  void pattern_process_substitution() noexcept { mPatternProcSubst = true; }

  // The elements of `name=(…)`: `src` is the text between the parentheses,
  // split into shell words that are then expanded like arguments.  With
  // `keyed`, a word `[key]=value` (or `[key]+=value`) is a key and a value,
  // each expanded as one word (zsh's keyvalpairelement), noted there; with
  // any, no empty element is dropped.
  Result<vec<str>> array_elements(strv src, vec<KeyedWord>* keyed = nullptr);

  // After scalar() of an assignment's value under GLOB_ASSIGN: the
  // matches, when the value had wildcards (the parameter is then made
  // anew, an array unless one matched).
  const opt<vec<str>>& glob_assign() const noexcept { return mGlobAssign; }
  // After scalar() of a command line's assignment: the words, when an
  // operand's end cut the quoted value into several (zsh's addvars then
  // assigns an array: `v="${=u:-a }"` is `(a '')`).
  const opt<vec<str>>& assign_words() const noexcept { return mAssignWords; }

  // A here-document body: substitutions and backslash before $ ` \ and
  // newline only; quotes are ordinary characters.
  Result<str> heredoc(strv body);
  // The subscript of `name[sub]=…` (or a typeset argument's) expanded as
  // zsh's getarg reads it: quotes are ordinary characters, a backslash
  // quotes only `$ \ ` [ ] ( ) { }`.  `math`: an index, not a key, where
  // one before a bracket stays (`a[\(]=y` reads `\(`: zsh's parsestr).
  // `word`: of the name in an argument of the reserved word typeset, which
  // is expanded as any one word, its quotes removed.
  Result<str> subscript(strv text, bool math = false, bool word = false);
  // `${name[sub]}`'s value with `sub` as written (its flags, quotes and
  // expansions read as a subscript is, zsh's getindex), as [[ -v ]] reads
  // it: none when it is not set, else its words (a scalar's one).
  Result<opt<vec<str>>> subscripted(strv name, strv sub);
  // An index's arithmetic error held while the subscript before an
  // assignment is read (the scanner's zero_math), to be told after it.
  uptr<ShellError>& held_index_error() noexcept { return mHeldIndexError; }

  // A pattern for `case`, `[[ = ]]` and ${x#pat}: expansions done, and
  // characters that were quoted come back backslash-escaped.  For the
  // alternatives of a case arm written as a group, `(a|b)`, zsh has one
  // pattern: `group_rest` (the first alternative's) is the text of the
  // others after it, `|`s and all; a later one has none of the `~` and
  // `=cmd` expansion at its start (`filesub` false).
  Result<str> pattern(strv word, strv group_rest = {}, bool filesub = true);

  // An arithmetic expression, as in `$((…))`: substitutions are expanded
  // first, then the text is evaluated.  Used by `(( ))`, `for ((;;))`,
  // `[[ -eq ]]`, and as an integer by `repeat` and subscripts.
  // (`end`: the character that ends it, before which a backslash goes.)
  Result<MathNum>    math(strv expr, char end = 0);
  // Text that is already expanded (an operand of `[[ -eq ]]`), evaluated
  // as math() does, flagged subscripts (`a[(i)x]`) included.
  Result<MathNum>    eval_math(strv text);
  Result<s::int64_t> arith(strv expr);

  // Status of the last command substitution run, if any.
  opt<int> subst_status() const noexcept { return mSubstStatus; }
  // words_into failed globbing (no match, a bad qualifier), not expanding.
  bool glob_failed() const noexcept { return mGlobFailed; }
  // Whether there was a word after that glob.
  bool glob_not_last() const noexcept { return mGlobNotLast; }

  // Empty words are kept (see mKeepEmpty).
  bool keep_empty() const noexcept { return mKeepEmpty; }
  // Internal: used by the scanner in subst.cpp.
  Executor&    exec() noexcept { return mExec; }
  ExecContext& ctx()  noexcept { return mCtx; }
  void         note_subst_status(int rc) noexcept { mSubstStatus = rc; }
  void         clear_subst_status() noexcept { mSubstStatus.reset(); }
  bool         process_substitution() const noexcept { return mProcSubst; }
  bool         process_substitution_no_job() const noexcept { return mProcSubstNoJob; }
  // SH_FILE_EXPANSION's `~` and `=cmd` in a word as written (zsh's filesub
  // in prefork): the word rewritten, the expansions quoted into it.  Also
  // after the first `=` and the `:`s past it with `assign` (a
  // MAGIC_EQUAL_SUBST word), after each `:` with `value` (an assignment's).
  Result<str>  sh_file_expansion(const str& w, bool assign, bool value = false);
  // The command `=name` stands for.
  opt<str>     equals_path(const str& name);

private:
  // A glob word kept by hold_globs: where in the output it goes, the
  // pattern and its text; `star`: it ends in an unquoted `*`.
  struct HeldGlob {
    s::size_t at;
    str       pattern, text;
    bool      star;
  };

  // The last word globbed: where in the output its matches end, and its
  // text.
  struct LastGlob {
    s::size_t at = 0;
    str       text;
  };

  // What glob qualifiers run through the shell, made on first use.
  const GlobHooks& glob_hooks();

  Executor&    mExec;
  ExecContext& mCtx;
  GlobHooks    mGlobHooks;
  vec<HeldGlob> mHeld;     // see hold_globs
  s::size_t    mHeldDone = 0;   // how many of them glob_held has done
  LastGlob     mLastGlob;   // see last_word
  opt<int>     mSubstStatus;
  bool         mProcSubst = true;
  bool         mProcSubstNoJob = false;
  bool         mPatternProcSubst = false;
  // words_into keeps empty words, and the words (s) splits, at the top
  // level (zsh's prefork with PREFORK_KEY_VALUE).
  bool         mKeepEmpty = false;
  // A glob in words_into matched nothing and was removed (NULL_GLOB, (N)).
  bool         mGlobRemoved = false;
  bool         mGlobFailed = false;   // see glob_failed
  bool         mGlobNotLast = false;   // see glob_not_last
  bool         mHoldGlobs = false;   // see hold_globs
  opt<bool>    mTypesetWords;   // see typeset_words
  opt<int>     mCshList;   // see csh_list_begin
  opt<vec<str>> mGlobAssign;   // see glob_assign
  opt<vec<str>> mAssignWords;  // see assign_words
  uptr<ShellError> mHeldIndexError;   // see held_index_error (rare: not inline)
};

// zsh's getnameddir: the directory `~name` stands for, from the named
// directories, a scalar parameter holding an absolute path, or the user
// database (the last two kept as named directories in an interactive
// shell).  None when there is none.
opt<str> named_dir(const str& name, ExecContext& ctx);

// zsh's xsymlink: absolute `path` with its links resolved (the longest
// leading part realpath() resolves, then the rest as it is).
str real_path(str path);

// Whether `name` is one of zsh's special parameters (some of which jfsh
// keeps as plain ones, or answers in the expander: $IFS, $status, $argv).
bool zsh_special(strv name) noexcept;
// Whether `name` is one of zsh's specials that are unset when it starts
// with no environment (LANG, LC_*, TERM, RPS1, …), of those jfsh keeps as
// plain parameters: zsh keeps their nodes, unset.
bool zsh_special_unset_at_start(strv name) noexcept;
// Whether `name` is one of zsh's specials, always set in zsh, that jfsh
// doesn't keep ($COLUMNS, $LINES, $WORDCHARS, $watch, …): its absence
// says nothing of zsh's.
bool zsh_special_not_kept(strv name) noexcept;
// Whether parameter `p` named `name` counts as one of zsh's specials for
// what is assigned to it or typeset gives it: a special jfsh has
// (PM_SPECIAL), a global one of zsh's (or none, zsh's global node, hidden
// or not), or a local made special (PM_ZSH_SPECIAL).  The one helper of
// the refusals (types, arrays, ties, references).
bool zsh_special_param(const Param* p, strv name) noexcept;
// Whether a new function local of `name` that typeset makes with `on` and
// `off` over `outer` (the parameter it hides, null for none) is special:
// zsh's typeset_single's newspecial (`outer` special, neither -h nor
// outer's PM_HIDE but with +h).
bool zsh_special_local(const Param* outer, strv name, s::uint32_t on, s::uint32_t off) noexcept;
// The type of zsh's special `name` (zsh_special): "scalar", "integer" or
// "array"; empty for another name.
strv zsh_special_type(strv name) noexcept;

// Removes one level of shell quoting ('…', "…", $'…', backslash) from `w`
// without expanding anything; used by ${(Q)x}.
str remove_quotes(strv w, bool keep_substs = false);
// The quote `w` leaves open (`'`, `"` or a backquote, `(` or `{` for a
// substitution), or 0, as remove_quotes reads it.
char unclosed_quote(strv w);

// Splits `s` on the characters of `ifs` the way the shell splits unquoted
// expansions: runs of IFS whitespace are one separator, and leading and
// trailing whitespace makes no empty word.
// `multibyte`: the MULTIBYTE option (see ifs_char()).
vec<str> ifs_split(strv s, strv ifs, bool multibyte = true);

// The length of the character at s[k]: with `mb` (the MULTIBYTE option) in
// a multibyte locale a UTF-8 one, else (or invalid) a byte.
s::size_t char_len_at(strv s, s::size_t k, bool mb);
// Whether the character s[k, k + len) is one of $IFS's (`ifs`), as zsh's
// isep: an ASCII one, or with `mb` a whole valid character of it (in a
// single-byte locale any byte).
bool ifs_char(strv s, s::size_t k, s::size_t len, strv ifs, bool mb);
// zsh's iwsep for $IFS (`ifs`): whether a blank or newline is IFS
// whitespace, worked out once.  One that $IFS has only doubled in place
// (`IFS='  '`) separates as other characters do.
struct IfsWhite {
  explicit IfsWhite(strv ifs);
  bool operator()(char c) const noexcept {
    return c == ' ' ? space : c == '\t' ? tab : c == '\n' and newline;
  }

  bool space, tab, newline;
};

// A subscript search (zsh's getarg with r R i I k K): what to look for.
struct SubscriptSearch {
  s::int64_t      nth   = 1;       // (n:N:); a negative one searches the
                                   // other way (zsh's getarg)
  opt<s::int64_t> begin;           // (b:N:): N-1 from the start, or from
                                   // the end when negative; going forward
                                   // one past the end gives the count + 1,
                                   // any other out of range 0
  char            kind  = 'r';
  bool            exact = false;   // (e): the text, not a pattern
  bool            none  = false;   // the pattern doesn't compile in zsh: nothing
                                   // matches (SearchPattern::none)
  bool            whole = false;   // a scalar's pattern matches the whole rest,
                                   // else a start of it (SearchPattern::whole)

  // Whether the search goes from the end: R I K, flipped by a negative n.
  bool backward() const noexcept {
    bool down = kind == 'R' or kind == 'I' or kind == 'K';
    return nth < 0 ? not down : down;
  }
};

// What the search finds among the elements of `arr`, or with no array
// among the characters of `scalar` (where the pattern must match the start
// of the rest, or all of it: SubscriptSearch::whole), as zsh's getarg: the
// 1-based position of a hit, else 0 or, searching forward, the count + 1
// (see SubscriptSearch::begin for a start out of range).  `text` is the
// subscript, `pat` its search_pattern() compiled; (k)/(K) are (r)/(R) here.
// Shared by ${a[(i)…]} and assignments to a[(r)…].
s::int64_t subscript_search(const SubscriptSearch& q, const vec<str>* arr, strv scalar,
                            strv text, const CompiledPattern& pat, bool multibyte);

// The second bound of a scalar's range when it is a search (zsh's getarg
// with a2): how many characters the shortest (R I K: the longest) start of
// `scalar` has that `*text` matches ((e): that ends in the text), else 0 or,
// searching forward, the count + 1.  Shared by ${s[1,(i)…]} and assignments
// to s[1,(i)…].
s::int64_t subscript_search_end(const SubscriptSearch& q, strv scalar, strv text,
                                const OptionState& opts, bool extended);

// Whether `sub` has a backslash and a bracket at `k`, which zsh's getarg
// counts as no bracket (and a comma escaped so as one: `$a[2\,3]`).
bool escaped_bracket(strv sub, s::size_t k) noexcept;
// Where the first top-level comma of an expanded subscript is, or npos.
s::size_t subscript_comma_at(strv sub) noexcept;

// The pattern a search's expanded text is, as zsh's getarg tokenizes it
// (zshtokenize): a backslash quotes a pattern character after it, and is
// itself one otherwise (`\*` is `*`, `\b` a backslash and `b`).
str tokenized_search(strv text);

// One bound of a subscript, its arithmetic and expansions done.
struct SubscriptBound {
  str             text;            // the search's: a pattern, or (e)'s text
  opt<str>        sep;             // (s:sep:)'s or (f)'s
  SubscriptSearch search;
  s::int64_t      index = 0;       // without a search: as written
  bool            find  = false;   // a search
  bool            words = false;   // of a scalar's words: (w) or (f)
};
// Where a subscript of an array (in elements) or a scalar (in bytes) starts
// and ends, as zsh's getindex leaves it in a Value: from 0, a negative one
// from the end.
struct SubscriptRange {
  s::int64_t start = 0, end = 0;
  bool       empty = false;   // zsh's VALFLAG_EMPTY: unset, not to be assigned
  bool       index = false;   // an (i) or (I) search's, one too high, and a
                              // scalar's in characters (VALFLAG_INV)
};
// zsh's getindex on the elements of `arr`, or without one on `scalar`;
// `hi`: the second bound of a range.  Shared by ${a[…]} and assignments.
SubscriptRange subscript_range(const vec<str>* arr, strv scalar, const SubscriptBound& lo,
                               const SubscriptBound* hi, const OptionState& opts, bool extended,
                               strv ifs);
// The bytes of `scalar` the range holds, from and to.
s::pair<s::size_t, s::size_t> scalar_range_span(strv scalar, SubscriptRange range, bool mb);
// `scalar` with `value` put in place of the range, or with `append` after it
// (zsh's assignsparam and assignstrvalue).
str assign_scalar_range(strv scalar, SubscriptRange range, strv value, bool append,
                        const OptionState& opts);

// What `name[sub]` names in arithmetic, its subscript expanded and read once
// (zsh's getvalue): for one that has flags, or characters to expand; the
// others math.cpp reads itself.  An error it has is told once the
// arithmetic ends; the range is then where zsh still assigns.
struct SubscriptElement {
  enum class Kind : s::uint8_t {
    Range,   // `range` of an array, a scalar or a number
    Key,     // an association's key, `text`
    Found,   // what a search of an association found, `text`: assigned nowhere
  };
  str             text;
  SubscriptRange  range;
  opt<ShellError> error;
  Kind            kind = Kind::Range;
};
// `write`: only to assign to it, so an association isn't searched.
SubscriptElement subscript_element(ExecContext& ctx, strv name, strv sub, bool write);

// A search's pattern text as zsh's getarg and patcompile have it.
struct SearchPattern {
  str  text;            // to compile
  bool none  = false;   // unbalanced parentheses: patcompile fails, nothing matches
  bool whole = false;   // a scalar's text with `*` after it, matching the whole rest
};
// The pattern text of a search, not (e)'s: under SH_GLOB an active `(` or
// `<` is a character, but a KSH_GLOB group's, and so is a `)` but where a
// piece of the pattern starts (patcompile has no groups or numeric
// ranges then).  A `)` that closes nothing, or a `(` never closed, makes it
// `none`.  Of a `scalar`'s characters getarg puts a `*` after it, unless it
// ends in one, so `foo|x` is `foo|x*`; only where that differs from a match
// of the start, with an alternative (or exclusion) at the top level, is it so
// here: `whole`.
SearchPattern search_pattern(strv text, bool scalar, const OptionState& opts, bool extended);

// Whether the pattern text has a `(` that is never closed, outside bracket
// expressions: a bad pattern to zsh's patcompile, but under SH_GLOB.
bool unclosed_group(strv text);

}  // namespace jfsh

#endif  // JFSH_EXEC_SUBST_H
