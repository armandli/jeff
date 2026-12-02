#ifndef JFSH_CORE_SORT_H
#define JFSH_CORE_SORT_H
// jfsh/core/sort.h — string order as zsh sorts (sort.c): by the locale's
// collation (LC_COLLATE), optionally with runs of digits compared by
// value.  Used by globbing, the (o) parameter flags and completion.

#include <string>

#include <jfsh/core/aliases.h>

namespace jfsh {

// How strmetasort() orders (zsh's SORTIT_*).
enum SortIt : int {
  SORTIT_IGNORING_CASE        = 1,
  SORTIT_NUMERICALLY          = 2,
  SORTIT_NUMERICALLY_SIGNED   = 4,
  SORTIT_BACKWARDS            = 8,
  SORTIT_IGNORING_BACKSLASHES = 16,
};

// <0, 0 or >0 as `a` sorts before, with or after `b` (zsh's zstrcmp).
// With `numeric`, at the first difference runs of digits compare by
// value; `backslashes` ignores backslashes (completion matches).
int zstrcmp(strv a, strv b, bool numeric = false, bool backslashes = false);

// Strings compared again and again as zstrcmp() compares them (a glob's
// names under qsort): each is prepared once.  The strings must outlive it
// and hold no NUL.
struct ZstrcmpCache {
  void add(const str& s);
  int  compare(s::size_t a, s::size_t b, bool numeric) const;

  vec<const char*>   text;
  vec<s::wstring>    wide;    // empty where the string doesn't convert
  vec<bool>          wide_ok;
  bool               bytes = false;   // the collation is byte order
  bool               ready = false;
};

// Sorts `array` as zsh's strmetasort: its qsort, so equal strings keep
// that sort's order.
void strmetasort(vec<str>& array, int sortwhat);
// The order strmetasort() puts `array` in: the indexes of its elements.
vec<s::size_t> strmetasort_order(const vec<str>& array, int sortwhat);

inline bool zstr_less(strv a, strv b, bool numeric = false) {
  return zstrcmp(a, b, numeric) < 0;
}

}  // namespace jfsh

#endif  // JFSH_CORE_SORT_H
