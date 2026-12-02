// zstrcmp and strmetasort are a port of zsh 5.9's eltpcmp, zstrcmp and
// strmetasort (Src/sort.c).  zsh's copyright and licence:
//
// The Z Shell is copyright (c) 1992-2017 Paul Falstad, Richard Coleman,
// Zoltán Hidvégi, Andrew Main, Peter Stephenson, Sven Wischnowsky, and
// others.  All rights reserved.  Individual authors, whether or not
// specifically named, retain copyright in all changes; in what follows, they
// are referred to as `the Zsh Development Group'.  This is for convenience
// only and this body has no legal status.  The Z shell is distributed under
// the following licence; any provisions made in individual files take
// precedence.
//
// Permission is hereby granted, without written agreement and without
// licence or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall the Zsh Development Group be liable to any party for
// direct, indirect, special, incidental, or consequential damages arising out
// of the use of this software and its documentation, even if the Zsh
// Development Group have been advised of the possibility of such damage.
//
// The Zsh Development Group specifically disclaim any warranties, including,
// but not limited to, the implied warranties of merchantability and fitness
// for a particular purpose.  The software provided hereunder is on an "as is"
// basis, and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

#include <jfsh/core/sort.h>

#include <cctype>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>

namespace jfsh {

namespace {

bool is_digit(char c) { return s::isdigit(static_cast<unsigned char>(c)) != 0; }

// One string to compare (zsh's struct sortelt): `cmp` NUL-terminated, and
// `len` its length when it holds a NUL, else -1.
struct SortElt {
  const char* cmp;
  int         len;
  // The string as wide characters, when the whole of it converts: macOS's
  // strcoll() converts both strings on every call, and wcscoll() on them
  // gives its answer (strmetasort's elements are converted once).
  const wchar_t* wide = nullptr;
};

// zsh's sortdir, sortnobslash and sortnumeric for one sort.
struct SortState {
  int dir     = 1;
  bool nobslash = false;
  int numeric = 0;
};

thread_local SortState Sort;

// Whether the collation is byte order (as in macOS's UTF-8 locales), when
// strcmp() gives strcoll()'s answers much faster.  Checked once per
// LC_COLLATE setting, on pairs where any real collation differs.
bool collation_is_bytes() {
  thread_local str checked = "\x01";
  thread_local bool bytes = false;
  const char* cur = ::setlocale(LC_COLLATE, nullptr);
  if (cur and checked == cur) return bytes;
  checked = cur ? cur : "";
  static const char* const pairs[][2] = {
    {"a", "B"}, {"B", "a"}, {"a", "A"}, {"A", "b"}, {"a b", "a-b"}, {"ab", "a_b"},
    {"1", "a"}, {"Z", "a"}, {"\xc3\xa9", "f"}, {"e", "\xc3\xa9"}, {"a.b", "aB"},
    {"\xc3\x89", "\xc3\xa9"}, {"_a", "a"}, {"-1", "1"}, {"\xff", "a"},
  };
  bytes = true;
  for (const auto& p : pairs) {
    int c = s::strcoll(p[0], p[1]), b = s::strcmp(p[0], p[1]);
    if ((c < 0) != (b < 0) or (c > 0) != (b > 0)) { bytes = false; break; }
  }
  return bytes;
}

thread_local bool CollBytes = false;

// zsh's eltpcmp.
int eltpcmp(const SortElt& ae, const SortElt& be) {
  const char* as = ae.cmp;
  const char* bs = be.cmp;
  const char* ao = as;
  int cmp = 0;
  if (ae.len != -1 or be.len != -1) {
    // Embedded NULs: compare from after the last NUL both have.
    const char* laststarta = as;
    int len;
    if (ae.len != -1) {
      len = ae.len;
      if (be.len != -1 and len > be.len) len = be.len;
    } else {
      len = be.len;
    }
    const char* cmpa = as;
    const char* cmpb = bs;
    for (; *cmpa == *cmpb and len--; ++cmpa, ++cmpb) {
      if (not *cmpa) {
        if (ae.len == -1 or be.len == -1) break;
        laststarta = cmpa + 1;
      }
    }
    if (*cmpa == *cmpb and ae.len != be.len) {
      if (ae.len != -1) {
        if (be.len != -1) return (ae.len - be.len) * Sort.dir;
        return Sort.dir;
      }
      return -Sort.dir;
    }
    bs += laststarta - as;
    as += laststarta - as;
  }
  if (Sort.nobslash) {
    while (*as and *bs) {
      if (*as == '\\') ++as;
      if (*bs == '\\') ++bs;
      if (*as != *bs or not *as) break;
      ++as;
      ++bs;
    }
  }
  if (CollBytes)
    cmp = s::strcmp(as, bs);
  else if (ae.wide and be.wide and as == ae.cmp and bs == be.cmp)
    cmp = s::wcscoll(ae.wide, be.wide);
  else
    cmp = s::strcoll(as, bs);
  if (Sort.numeric) {
    int mul = 0;
    for (; *as == *bs and *as; ++as, ++bs) {}
    if (Sort.numeric < 0) {
      if (*as == '-' and is_digit(as[1]) and is_digit(*bs)) {
        cmp = -1;
        mul = 1;
      } else if (*bs == '-' and is_digit(bs[1]) and is_digit(*as)) {
        cmp = 1;
        mul = 1;
      }
    }
    if (not mul and (is_digit(*as) or is_digit(*bs))) {
      for (; as > ao and is_digit(as[-1]); --as, --bs) {}
      mul = (Sort.numeric < 0 and as > ao and as[-1] == '-') ? -1 : 1;
      if (is_digit(*as) and is_digit(*bs)) {
        while (*as == '0') ++as;
        while (*bs == '0') ++bs;
        for (; is_digit(*as) and *as == *bs; ++as, ++bs) {}
        if (is_digit(*as) or is_digit(*bs)) {
          cmp = mul * (static_cast<unsigned char>(*as) - static_cast<unsigned char>(*bs));
          while (is_digit(*as) and is_digit(*bs)) ++as, ++bs;
          if (is_digit(*as) and not is_digit(*bs)) return mul * Sort.dir;
          if (is_digit(*bs) and not is_digit(*as)) return -mul * Sort.dir;
        }
      }
    }
  }
  return Sort.dir * cmp;
}

thread_local const vec<SortElt>* SortElts = nullptr;

int qsort_cmp(const void* a, const void* b) {
  return eltpcmp((*SortElts)[*static_cast<const s::size_t*>(a)],
                 (*SortElts)[*static_cast<const s::size_t*>(b)]);
}

}  // namespace

int zstrcmp(strv a, strv b, bool numeric, bool backslashes) {
  // zsh compares metafied strings, which hold no NUL: as C strings.
  str x(a), y(b);
  CollBytes = collation_is_bytes();
  SortState saved = Sort;
  Sort = {1, backslashes, numeric ? 1 : 0};
  int r = eltpcmp({x.c_str(), -1}, {y.c_str(), -1});
  Sort = saved;
  return r;
}

void ZstrcmpCache::add(const str& s) {
  if (not ready) {
    bytes = collation_is_bytes();
    ready = true;
  }
  text.push_back(s.c_str());
  wide.emplace_back();
  wide_ok.push_back(false);
  if (bytes or MB_CUR_MAX == 1) return;
  auto& w = wide.back();
  w.resize(s.size() + 1);
  s::mbstate_t st{};
  const char* src = s.c_str();
  s::size_t got = s::mbsrtowcs(w.data(), &src, w.size(), &st);
  if (got == static_cast<s::size_t>(-1) or src != nullptr) return;
  w.resize(got);
  wide_ok.back() = true;
}

int ZstrcmpCache::compare(s::size_t a, s::size_t b, bool numeric) const {
  SortElt ea{text[a], -1, wide_ok[a] ? wide[a].c_str() : nullptr};
  SortElt eb{text[b], -1, wide_ok[b] ? wide[b].c_str() : nullptr};
  SortState saved = Sort;
  bool saved_bytes = CollBytes;
  Sort = {1, false, numeric ? 1 : 0};
  CollBytes = bytes;
  int r = eltpcmp(ea, eb);
  Sort = saved;
  CollBytes = saved_bytes;
  return r;
}

vec<s::size_t> strmetasort_order(const vec<str>& array, int sortwhat) {
  s::size_t n = array.size();
  vec<s::size_t> order(n);
  for (s::size_t k = 0; k < n; ++k) order[k] = k;
  if (n < 2) return order;
  bool mb = MB_CUR_MAX > 1;
  // The strings compared: changed copies with (i) or backslashes
  // ignored, else the elements themselves.
  bool changed = sortwhat & (SORTIT_IGNORING_CASE | SORTIT_IGNORING_BACKSLASHES);
  vec<str> copies;
  if (changed) copies.reserve(n);
  vec<SortElt> elts;
  elts.reserve(n);
  for (const auto& e : array) {
    bool needlen = e.find('\0') != str::npos;
    if (changed) {
      str dst;
      if (sortwhat & SORTIT_IGNORING_CASE) {
        if (mb) {
          // Lower the case through wide characters; an invalid or
          // unfinished sequence lowers the rest as bytes.
          s::mbstate_t in{}, out{};
          for (s::size_t k = 0; k < e.size();) {
            wchar_t wc = 0;
            s::size_t clen = s::mbrtowc(&wc, e.data() + k, e.size() - k, &in);
            if (clen == static_cast<s::size_t>(-1) or clen == static_cast<s::size_t>(-2)) {
              for (; k < e.size(); ++k)
                dst += static_cast<char>(s::tolower(static_cast<unsigned char>(e[k])));
              break;
            }
            if (clen == 0) {
              dst += '\0';
              ++k;
              continue;
            }
            k += clen;
            wc = static_cast<wchar_t>(s::towlower(static_cast<wint_t>(wc)));
            char buf[MB_LEN_MAX];
            s::size_t olen = s::wcrtomb(buf, wc, &out);
            if (olen != static_cast<s::size_t>(-1)) dst.append(buf, olen);
          }
        } else {
          for (char c : e) dst += static_cast<char>(s::tolower(static_cast<unsigned char>(c)));
        }
      } else {
        dst = e;
      }
      if (sortwhat & SORTIT_IGNORING_BACKSLASHES) {
        str nb;
        for (s::size_t k = 0; k < dst.size(); ++k) {
          if (dst[k] == '\\') ++k;
          if (k < dst.size()) nb += dst[k];
        }
        dst = s::move(nb);
      }
      copies.push_back(s::move(dst));
    }
    const str& c = changed ? copies.back() : e;
    elts.push_back({nullptr, needlen ? static_cast<int>(c.size()) : -1});
  }
  const vec<str>& text = changed ? copies : array;
  for (s::size_t k = 0; k < n; ++k) elts[k].cmp = text[k].c_str();
  vec<s::wstring> wides;
  bool coll_bytes = collation_is_bytes();
  if (mb and not coll_bytes and not (sortwhat & SORTIT_IGNORING_BACKSLASHES)) {
    wides.resize(n);
    for (s::size_t k = 0; k < n; ++k) {
      if (elts[k].len != -1) continue;
      const str& c = text[k];
      wides[k].resize(c.size() + 1);
      s::mbstate_t st{};
      const char* src = c.c_str();
      s::size_t got = s::mbsrtowcs(wides[k].data(), &src, wides[k].size(), &st);
      if (got == static_cast<s::size_t>(-1) or src != nullptr) continue;
      wides[k].resize(got);
      elts[k].wide = wides[k].c_str();
    }
  }
  CollBytes = coll_bytes;
  SortState saved = Sort;
  Sort = {(sortwhat & SORTIT_BACKWARDS) ? -1 : 1, false,
          (sortwhat & SORTIT_NUMERICALLY_SIGNED) ? -1 : (sortwhat & SORTIT_NUMERICALLY) ? 1 : 0};
  const vec<SortElt>* saved_elts = SortElts;
  SortElts = &elts;
  ::qsort(order.data(), n, sizeof(s::size_t), qsort_cmp);
  SortElts = saved_elts;
  Sort = saved;
  return order;
}

void strmetasort(vec<str>& array, int sortwhat) {
  if (array.size() < 2) return;
  vec<str> sorted;
  sorted.reserve(array.size());
  for (s::size_t k : strmetasort_order(array, sortwhat)) sorted.push_back(s::move(array[k]));
  array = s::move(sorted);
}

}  // namespace jfsh
