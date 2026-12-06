// The compctl definitions, listing and the compctl/compcall builtins in this
// file are derived from zsh 5.9's Src/Zle/compctl.c.  zsh's copyright and
// licence:
//
// Copyright (c) 1992-1997 Paul Falstad
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall Paul Falstad or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Paul Falstad and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Paul Falstad and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Paul Falstad and the
// Zsh Development Group have no obligation to provide maintenance,
// support, updates, enhancements, or modifications.

#include <jfsh/modules/compctl.h>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <map>

#include <jfsh/builtins/util.h>
#include <jfsh/core/alias_table.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/editor/completion.h>
#include <jfsh/editor/compmatch.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/history/history.h>
#include <jfsh/modules/support.h>

// zsh/compctl (M11): the old `compctl` completion control.  Definitions
// are parsed, kept and listed as zsh's compctl.c does; each command with
// a compctl gets a C++ completer in the completion engine that runs
// zsh's makecomplistcmd on it (-T first, the pattern compctls, then the
// command's own, with + alternatives and -x conditions).

namespace jfsh {

namespace {

// What to complete (zsh's CC_* in compctl.h): mask ...
constexpr s::uint32_t CC_FILES     = 1u << 0;
constexpr s::uint32_t CC_COMMPATH  = 1u << 1;
constexpr s::uint32_t CC_REMOVE    = 1u << 2;
constexpr s::uint32_t CC_OPTIONS   = 1u << 3;
constexpr s::uint32_t CC_VARS      = 1u << 4;
constexpr s::uint32_t CC_BINDINGS  = 1u << 5;
constexpr s::uint32_t CC_ARRAYS    = 1u << 6;
constexpr s::uint32_t CC_INTVARS   = 1u << 7;
constexpr s::uint32_t CC_SHFUNCS   = 1u << 8;
constexpr s::uint32_t CC_PARAMS    = 1u << 9;
constexpr s::uint32_t CC_ENVVARS   = 1u << 10;
constexpr s::uint32_t CC_JOBS      = 1u << 11;
constexpr s::uint32_t CC_RUNNING   = 1u << 12;
constexpr s::uint32_t CC_STOPPED   = 1u << 13;
constexpr s::uint32_t CC_BUILTINS  = 1u << 14;
constexpr s::uint32_t CC_ALREG     = 1u << 15;
constexpr s::uint32_t CC_ALGLOB    = 1u << 16;
constexpr s::uint32_t CC_USERS     = 1u << 17;
constexpr s::uint32_t CC_DISCMDS   = 1u << 18;
constexpr s::uint32_t CC_EXCMDS    = 1u << 19;
constexpr s::uint32_t CC_SCALARS   = 1u << 20;
constexpr s::uint32_t CC_READONLYS = 1u << 21;
constexpr s::uint32_t CC_SPECIALS  = 1u << 22;
constexpr s::uint32_t CC_DELETE    = 1u << 23;
constexpr s::uint32_t CC_NAMED     = 1u << 24;
constexpr s::uint32_t CC_QUOTEFLAG = 1u << 25;
constexpr s::uint32_t CC_EXTCMDS   = 1u << 26;
constexpr s::uint32_t CC_RESWDS    = 1u << 27;
constexpr s::uint32_t CC_DIRS      = 1u << 28;
constexpr s::uint32_t CC_EXPANDEXPL = 1u << 30;
// ... and mask2.
constexpr s::uint32_t CC_NOSORT  = 1u << 0;
constexpr s::uint32_t CC_XORCONT = 1u << 1;
constexpr s::uint32_t CC_CCCONT  = 1u << 2;
constexpr s::uint32_t CC_PATCONT = 1u << 3;
constexpr s::uint32_t CC_DEFCONT = 1u << 4;
constexpr s::uint32_t CC_UNIQCON = 1u << 5;
constexpr s::uint32_t CC_UNIQALL = 1u << 6;

// The -x condition codes (CCT_*), indexes in the listing's " pcCwWsSnNmrRq".
enum CondType : int {
  CCT_UNUSED, CCT_POS, CCT_CURSTR, CCT_CURPAT, CCT_WORDSTR, CCT_WORDPAT, CCT_CURSUF,
  CCT_CURPRE, CCT_CURSUB, CCT_CURSUBC, CCT_NUMWORDS, CCT_RANGESTR, CCT_RANGEPAT, CCT_QUOTE
};

// bin_compctl's cclist.
constexpr int COMP_LIST      = 1 << 0;   // -L
constexpr int COMP_COMMAND   = 1 << 1;   // -C
constexpr int COMP_DEFAULT   = 1 << 2;   // -D
constexpr int COMP_FIRST     = 1 << 3;   // -T
constexpr int COMP_REMOVE    = 1 << 4;
constexpr int COMP_LISTMATCH = 1 << 5;   // -L and -M
constexpr int COMP_SPECIAL   = COMP_COMMAND | COMP_DEFAULT | COMP_FIRST;

// What makecomplistcmd leaves out (compcall without -T, -D).
constexpr int CFN_FIRST   = 1;
constexpr int CFN_DEFAULT = 2;

// One test of a -x condition with its [...] arguments (zsh's compcond):
// numbers in a and b (p, m: the range; c, C, w, W, n, N: a the offset),
// strings in str1 and, for r and R, the optional end in str2.
struct Cond {
  vec<int>      a, b;
  vec<str>      str1;
  vec<opt<str>> str2;
  int           type = CCT_UNUSED;
  int           n    = 0;         // the number of [...]
};

// A condition: alternatives (`,`) of tests that must all hold.
using Condition = vec<vec<Cond>>;

struct Compctl;
using CompctlP = sptr<Compctl>;

// A compctl (zsh's struct compctl).
struct Compctl {
  opt<str>       keyvar, glob, strx, func, explain, ylist, prefix, suffix, subcmd, substr,
                 withd, hpat, gname, mstr;
  vec<CompctlP>  ext;       // -x: the compctls, each with its condition
  Condition      cond;
  CompctlP       alt;       // +: the next alternative
  s::uint32_t    mask = 0, mask2 = 0;
  int            hnum = 0;
  bool           alt_default = false;   // `+` alone: default completion next
};

struct CompctlState {
  s::map<str, CompctlP>          table;      // command → compctl
  vec<s::pair<str, CompctlP>>    patterns;   // pattern compctls, newest first
  vec<str>                       gmatchers;  // compctl -M
  CompctlP compos = s::make_shared<Compctl>();   // -C
  CompctlP def    = s::make_shared<Compctl>();   // -D
  CompctlP first  = s::make_shared<Compctl>();   // -T
  int      cclist = 0;
};

CompctlState& state() {
  static CompctlState st;
  return st;
}

void reset_state() {
  CompctlState& st = state();
  st = CompctlState{};
  st.compos->mask = CC_COMMPATH;
  st.def->mask    = CC_FILES;
  st.first->mask2 = CC_CCCONT;
}

void warn(strv msg) { (void)mod_error("compctl", msg); }

// zsh's atoi: optional blanks and sign, then digits.
int to_int(strv w) { return static_cast<int>(s::strtol(str(w).c_str(), nullptr, 10)); }

str rembslash(strv w) {
  str out;
  for (s::size_t i = 0; i < w.size(); ++i) {
    if (w[i] == '\\' and i + 1 < w.size()) ++i;
    out += w[i];
  }
  return out;
}

// quotestring(s, QT_BACKSLASH): a backslash before each special character
// (`=` and `~` only at the start).
str backslash(strv w) {
  str out;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (strv("#$^*()=|{}[]`<>?~;&!\n\t \\'\"").find(c) != strv::npos
        and ((c != '=' and c != '~') or i == 0))
      out += '\\';
    out += c;
  }
  return out;
}

// Whether a command name is a pattern (zsh's haswilds on the tokenized
// name).
bool has_wilds(strv w, bool extended) {
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\') {
      ++i;
    } else if (strv("*?[(|<").find(c) != strv::npos
               or (extended and strv("^#~").find(c) != strv::npos)) {
      return true;
    }
  }
  return false;
}

// ---- Parsing (get_compctl, get_xcompctl, cc_assign) ---------------------

// The arguments being read, zsh's argv: word i, at character pos.
struct Parser {
  vec<str>  w;
  s::size_t i   = 0;
  s::size_t pos = 0;

  bool has(s::size_t k) const noexcept { return k < w.size(); }
  char ch(s::size_t k, s::size_t at) const noexcept {
    return k < w.size() and at < w[k].size() ? w[k][at] : '\0';
  }
};

bool get_compctl(Parser& p, CompctlP cc, bool first, bool isdef);

// cc_reassign: a special compctl (-C, -D, -T) loses its -x and + parts.
void cc_reassign(Compctl& cc) {
  cc.ext.clear();
  cc.alt.reset();
  cc.alt_default = false;
}

// cc_assign: the flags read (cct) go into *ccp, which -C, -D and -T first
// point at their special compctl.  false after an error.
bool cc_assign(CompctlP& ccp, const Compctl& cct, bool reass) {
  CompctlState& st = state();
  if (reass and not (st.cclist & COMP_LIST)) {
    int l = st.cclist;
    if (l == (COMP_COMMAND | COMP_DEFAULT) or l == (COMP_COMMAND | COMP_FIRST)
        or l == (COMP_DEFAULT | COMP_FIRST) or l == COMP_SPECIAL) {
      warn("can't set -D, -T, and -C simultaneously");
      return false;
    }
    if (l & COMP_COMMAND)      ccp = st.compos;
    else if (l & COMP_DEFAULT) ccp = st.def;
    else if (l & COMP_FIRST)   ccp = st.first;
    if (l & COMP_SPECIAL) cc_reassign(*ccp);
  }
  Compctl& cc = *ccp;
  cc.mask    = cct.mask;
  cc.mask2   = cct.mask2;
  cc.keyvar  = cct.keyvar;
  cc.glob    = cct.glob;
  cc.strx    = cct.strx;
  cc.func    = cct.func;
  cc.explain = cct.explain;
  cc.ylist   = cct.ylist;
  cc.prefix  = cct.prefix;
  cc.suffix  = cct.suffix;
  cc.subcmd  = cct.subcmd;
  cc.substr  = cct.substr;
  cc.withd   = cct.withd;
  cc.gname   = cct.gname;
  cc.hpat    = cct.hpat;
  cc.hnum    = cct.hnum;
  cc.mstr    = cct.mstr;
  cc.ext     = cct.ext;
  return true;
}

// get_xcompctl: the `-x cond flags - cond flags --` part, from p.i (the
// first condition) into cc.ext.  Leaves p.i at the last word it used.
bool get_xcompctl(Parser& p, Compctl& cc, bool isdef) {
  constexpr char END   = static_cast<char>(0x80);   // an active ]
  constexpr char COMMA = static_cast<char>(0x81);   // an active ,
  bool ready = false;
  while (not ready) {
    Condition groups{{Cond{}}};
    str t = p.w[p.i];
    auto at = [&](s::size_t k) { return k < t.size() ? t[k] : '\0'; };
    auto fail = [&](strv msg) {
      warn(msg);
      return false;
    };
    for (s::size_t k = 0; at(k);) {
      while (at(k) == ' ') ++k;
      Cond& c = groups.back().back();
      switch (at(k)) {
        case 'q':
          c.type = CCT_QUOTE;

        break; case 's':
          c.type = CCT_CURSUF;

        break; case 'S':
          c.type = CCT_CURPRE;

        break; case 'p':
          c.type = CCT_POS;

        break; case 'c':
          c.type = CCT_CURSTR;

        break; case 'C':
          c.type = CCT_CURPAT;

        break; case 'w':
          c.type = CCT_WORDSTR;

        break; case 'W':
          c.type = CCT_WORDPAT;

        break; case 'n':
          c.type = CCT_CURSUB;

        break; case 'N':
          c.type = CCT_CURSUBC;

        break; case 'm':
          c.type = CCT_NUMWORDS;

        break; case 'r':
          c.type = CCT_RANGESTR;

        break; case 'R':
          c.type = CCT_RANGEPAT;

        break; default:
          return fail("unknown condition code: " + str(at(k) ? 1 : 0, at(k)));
      }
      if (at(k + 1) != '[')
        return fail("expected condition after condition code: " + str(1, at(k)));
      ++k;
      // Count the [...]s, marking the ]s and ,s that count.
      int n = 0, l = 0;
      for (s::size_t tt = k; at(tt) == '['; ++n) {
        for (l = 1, ++tt; at(tt) and l; ++tt) {
          if (at(tt) == '\\' and at(tt + 1)) ++tt;
          else if (at(tt) == '[') ++l;
          else if (at(tt) == ']') --l;
          else if (l == 1 and at(tt) == ',') t[tt] = COMMA;
        }
        if (t[tt - 1] == ']') t[tt - 1] = END;
      }
      if (l) return fail("error after condition code: " + str(1, at(k)));
      c.n = n;
      auto upto = [&](s::size_t& k2, bool stop_comma, bool keep_commas) {
        for (; at(k2) and at(k2) != END and not (stop_comma and at(k2) == COMMA); ++k2)
          if (keep_commas and at(k2) == COMMA) t[k2] = ',';
      };
      for (; at(k) == '['; ++k) {
        for (++k; at(k) == ' '; ++k) {}
        s::size_t tt = k;
        if (c.type == CCT_POS or c.type == CCT_NUMWORDS) {
          upto(k, true, false);
          char sav = at(k);
          if (not sav) return fail("error in condition");
          c.a.push_back(to_int(strv(t).substr(tt, k - tt)));
          if (sav == END) {
            c.b.push_back(c.a.back());
          } else {
            tt = ++k;
            upto(k, false, false);
            if (not at(k)) return fail("error in condition");
            c.b.push_back(to_int(strv(t).substr(tt, k - tt)));
          }
        } else if (c.type == CCT_CURSUF or c.type == CCT_CURPRE or c.type == CCT_QUOTE) {
          upto(k, false, true);
          if (not at(k)) return fail("error in condition");
          c.str1.push_back(t.substr(tt, k - tt));
        } else if (c.type == CCT_RANGESTR or c.type == CCT_RANGEPAT) {
          upto(k, true, false);
          if (not at(k)) return fail("error in condition");
          bool hc = at(k) == COMMA;
          c.str1.push_back(t.substr(tt, k - tt));
          if (hc) {
            tt = ++k;
            upto(k, false, true);
            if (not at(k)) return fail("error in condition");
            c.str2.push_back(t.substr(tt, k - tt));
          } else {
            c.str2.push_back(s::nullopt);
          }
        } else {
          upto(k, true, false);
          if (not at(k) or at(k) == END) return fail("error in condition");
          c.a.push_back(to_int(strv(t).substr(tt, k - tt)));
          tt = ++k;
          upto(k, false, true);
          if (not at(k)) return fail("error in condition");
          c.str1.push_back(t.substr(tt, k - tt));
        }
      }
      while (at(k) == ' ') ++k;
      if (at(k) == ',') {
        groups.push_back({Cond{}});   // another condition to `or'
        ++k;
      } else if (at(k)) {
        groups.back().push_back(Cond{});   // another to `and'
      }
    }
    auto next = s::make_shared<Compctl>();
    next->cond = s::move(groups);
    cc.ext.push_back(next);
    ++p.i;
    // The flags that go with the condition.
    if (get_compctl(p, next, false, isdef)) return false;
    if (not p.has(p.i) and (state().cclist & COMP_SPECIAL)) {
      ready = true;
    } else {
      if (not p.has(p.i) or p.ch(p.i, 0) != '-'
          or ((not p.ch(p.i, 1) or p.ch(p.i, 1) == '+') and not p.has(p.i + 1)))
        return fail("missing command names");
      if (p.w[p.i] == "--") {
        ready = true;
      } else if (p.w[p.i] == "-+" and p.has(p.i + 1) and p.w[p.i + 1] == "--") {
        ready = true;
        ++p.i;
      }
      ++p.i;
    }
  }
  --p.i;
  return true;
}

// get_compctl: the flags from p.i on into cc.  `first`: not after -x.
// Returns true after an error; p.i is left at the first command name.
bool get_compctl(Parser& p, CompctlP cc, bool first, bool isdef) {
  CompctlState& st = state();
  // `compctl + foo …': delete.
  if (first and p.w[p.i] == "+" and not (p.has(p.i + 1) and p.ch(p.i + 1, 0) == '-'
                                         and p.ch(p.i + 1, 1))) {
    ++p.i;
    if (p.ch(p.i, 0) == '-') ++p.i;
    st.cclist = COMP_REMOVE;
    return false;
  }
  Compctl cct;
  cct.mask2 = CC_CCCONT;
  int  ready = 0;
  bool hx    = false;
  while (not ready and p.has(p.i) and p.ch(p.i, 0) == '-' and (p.ch(p.i, 1) or not first)) {
    if (not p.ch(p.i, 1)) p.w[p.i] = "-+";
    p.pos = 0;
    while (not ready and ++p.pos < p.w[p.i].size()) {
      char c = p.w[p.i][p.pos];
      auto flag = [&](strv what) { return str(what) + " -" + c; };
      // A flag's argument: the rest of the word, or the next word.
      auto take = [&](strv what) -> opt<str> {
        str& word = p.w[p.i];
        if (p.pos + 1 < word.size()) {
          str v = word.substr(p.pos + 1);
          p.pos = word.size();
          return v;
        }
        if (not p.has(p.i + 1)) {
          warn(flag(str(what) + " expected after"));
          return s::nullopt;
        }
        ++p.i;
        p.pos = p.w[p.i].size();
        return p.w[p.i];
      };
      auto special = [&](int bit, strv what) {
        if (first and not hx) {
          st.cclist |= bit;
          return true;
        }
        warn("misplaced " + str(what) + " (-" + c + ") flag");
        return false;
      };
      switch (c) {
        case 'f':
          cct.mask |= CC_FILES;

        break; case 'c':
          cct.mask |= CC_COMMPATH;

        break; case 'm':
          cct.mask |= CC_EXTCMDS;

        break; case 'w':
          cct.mask |= CC_RESWDS;

        break; case 'o':
          cct.mask |= CC_OPTIONS;

        break; case 'v':
          cct.mask |= CC_VARS;

        break; case 'b':
          cct.mask |= CC_BINDINGS;

        break; case 'A':
          cct.mask |= CC_ARRAYS;

        break; case 'I':
          cct.mask |= CC_INTVARS;

        break; case 'F':
          cct.mask |= CC_SHFUNCS;

        break; case 'p':
          cct.mask |= CC_PARAMS;

        break; case 'E':
          cct.mask |= CC_ENVVARS;

        break; case 'j':
          cct.mask |= CC_JOBS;

        break; case 'r':
          cct.mask |= CC_RUNNING;

        break; case 'z':
          cct.mask |= CC_STOPPED;

        break; case 'B':
          cct.mask |= CC_BUILTINS;

        break; case 'a':
          cct.mask |= CC_ALREG | CC_ALGLOB;

        break; case 'R':
          cct.mask |= CC_ALREG;

        break; case 'G':
          cct.mask |= CC_ALGLOB;

        break; case 'u':
          cct.mask |= CC_USERS;

        break; case 'd':
          cct.mask |= CC_DISCMDS;

        break; case 'e':
          cct.mask |= CC_EXCMDS;

        break; case 'N':
          cct.mask |= CC_SCALARS;

        break; case 'O':
          cct.mask |= CC_READONLYS;

        break; case 'Z':
          cct.mask |= CC_SPECIALS;

        break; case 'q':
          cct.mask |= CC_REMOVE;

        break; case 'U':
          cct.mask |= CC_DELETE;

        break; case 'n':
          cct.mask |= CC_NAMED;

        break; case 'Q':
          cct.mask |= CC_QUOTEFLAG;

        break; case '/':
          cct.mask |= CC_DIRS;

        break; case 't': {
          auto v = take("retry specification");
          if (not v) return true;
          switch (v->empty() ? '\0' : (*v)[0]) {
            case '+':
              cct.mask2 = CC_XORCONT;

            break; case 'n':
              cct.mask2 = 0;

            break; case '-':
              cct.mask2 = CC_PATCONT;

            break; case 'x':
              cct.mask2 = CC_DEFCONT;

            break; default:
              warn("invalid retry specification character `" + v->substr(0, 1) + "'");
              return true;
          }
          if (v->size() > 1) {
            warn("too many retry specification characters: `" + v->substr(1) + "'");
            return true;
          }
        }

        break; case 'k':
          if (not (cct.keyvar = take("variable name"))) return true;

        break; case 'K':
          if (not (cct.func = take("function name"))) return true;

        break; case 'Y': case 'X':
          if (c == 'Y') cct.mask |= CC_EXPANDEXPL;
          else          cct.mask &= ~CC_EXPANDEXPL;
          if (not (cct.explain = take("string"))) return true;

        break; case 'y':
          cct.ylist = take("function/variable");  // no error status

        break; case 'P':
          if (not (cct.prefix = take("string"))) return true;

        break; case 'S':
          if (not (cct.suffix = take("string"))) return true;

        break; case 'g':
          if (not (cct.glob = take("glob pattern"))) return true;

        break; case 's':
          if (not (cct.strx = take("command string"))) return true;

        break; case 'l':
          if (not (cct.subcmd = take("command name"))) return true;

        break; case 'h':
          if (not (cct.substr = take("command name"))) return true;

        break; case 'W':
          if (not (cct.withd = take("path"))) return true;

        break; case 'J':
          if (not (cct.gname = take("group name"))) return true;

        break; case 'V':
          if (not (cct.gname = take("group name"))) return true;
          cct.mask2 |= CC_NOSORT;

        break; case '1':
          cct.mask2 |= CC_UNIQALL;
          cct.mask2 &= ~CC_UNIQCON;

        break; case '2':
          cct.mask2 |= CC_UNIQCON;
          cct.mask2 &= ~CC_UNIQALL;

        break; case 'M':
          if (st.cclist & COMP_LIST) {
            st.cclist |= COMP_LISTMATCH;
          } else {
            auto v = take("matching specification");
            if (not v) return true;
            str err;
            if (not MatcherSpec::parse(*v, err)) {
              warn(err);
              return true;
            }
            cct.mstr = v;
          }

        break; case 'H': {
          str& word = p.w[p.i];
          if (p.pos + 1 < word.size()) {
            cct.hnum = to_int(strv(word).substr(p.pos + 1));
          } else if (p.has(p.i + 1)) {
            cct.hnum = to_int(p.w[++p.i]);
            p.pos = 0;
          } else {
            warn(flag("number expected after"));
            return true;
          }
          if (not p.has(p.i + 1)) {
            warn(str("missing pattern after -") + p.ch(p.i, p.pos));
            return true;
          }
          cct.hpat = p.w[++p.i];
          if (cct.hnum < 1) cct.hnum = 0;
          if (*cct.hpat == "*") cct.hpat = "";
          p.pos = p.w[p.i].size();
        }

        break; case 'C':
          if (not special(COMP_COMMAND, "command completion")) return true;

        break; case 'D':
          if (not special(COMP_DEFAULT, "default completion")) return true;
          isdef = true;

        break; case 'T':
          if (not special(COMP_FIRST, "first completion")) return true;

        break; case 'L':
          if (not first or hx) {
            warn("illegal use of -L flag");
            return true;
          }
          st.cclist |= COMP_LIST;

        break; case 'x':
          if (not p.has(p.i + 1)) {
            warn(flag("condition expected after"));
            return true;
          }
          if (not first) {
            warn("recursive extended completion not allowed");
            return true;
          }
          ++p.i;
          if (not get_xcompctl(p, cct, isdef)) return true;
          ready = 2;

        break; default:
          if (not first and (c == '-' or c == '+') and p.pos + 1 >= p.w[p.i].size()) {
            // The `-' (now `-+') or `--' after -x flags: back to it.
            p.pos = 0;
            --p.i;
            ready = 1;
          } else {
            warn(str("bad option: -") + c);
            return true;
          }
      }
    }
    ++p.i;
    if (p.has(p.i) and ready != 1 and p.w[p.i] == "+") {
      // An alternative (+) completion: assign what we have so far.
      if (not cc_assign(cc, cct, first and not hx)) return true;
      hx    = true;
      ready = 0;
      ++p.i;
      if (not p.has(p.i) or p.ch(p.i, 0) != '-' or p.w[p.i] == "-" or p.w[p.i] == "--") {
        // No flags after +: default completion.
        if (isdef) warn("recursive xor'd default completions not allowed");
        else       cc->alt_default = true;
      } else {
        cc->alt = s::make_shared<Compctl>();
        cc = cc->alt;
        cct = Compctl{};
        cct.mask2 = CC_CCCONT;
      }
    }
  }
  if (not ready and p.ch(p.i, 0) == '-') ++p.i;
  if (not (cct.mask & (CC_EXCMDS | CC_DISCMDS))) cct.mask |= CC_EXCMDS;
  return not cc_assign(cc, cct, first and not hx);
}

// ---- Listing (printcompctl) -----------------------------------------------

// printqt: a single quote as '\''.
str printqt(strv w) {
  str out;
  for (char c : w) out += c == '\'' ? str("'\\''") : str(1, c);
  return out;
}

// printcompctl: `name` null for the parts after -x and +, "" for -C -D
// -T under -L.  Only compctls with a flag in `showmask` are listed.
void printcompctl(str& out, const str* name, const Compctl& cc, bool ispat,
                  s::uint32_t showmask = 0)
{
  static constexpr strv css = "fcqovbAIFpEjrzBRGudeNOZUnQmw/";
  static constexpr strv mss = " pcCwWsSnNmrRq";
  const CompctlState& st = state();
  bool list = st.cclist & COMP_LIST;
  s::uint32_t t = 0x7fffffff, flags = cc.mask, flags2 = cc.mask2;
  if ((flags & CC_EXCMDS) and not (flags & CC_DISCMDS)) flags &= ~CC_EXCMDS;
  if (showmask and not (flags & showmask)) return;
  bool special = &cc == st.compos.get() or &cc == st.def.get() or &cc == st.first.get();
  if (name) {
    if (list) {
      out += "compctl";
      if (&cc == st.compos.get()) out += " -C";
      if (&cc == st.def.get())    out += " -D";
      if (&cc == st.first.get())  out += " -T";
    } else {
      out += shell_quote(ispat ? *name : backslash(*name));
    }
  }
  if ((flags & t) or (flags2 & (CC_UNIQALL | CC_UNIQCON))) {
    out += " -";
    if ((flags & (CC_ALREG | CC_ALGLOB)) == (CC_ALREG | CC_ALGLOB)) {
      out += 'a';
      flags &= ~(CC_ALREG | CC_ALGLOB);
    }
    for (char c : css) {
      if (flags & t & 1) out += c;
      flags >>= 1;
      t >>= 1;
    }
    if (flags2 & CC_UNIQALL)      out += '1';
    else if (flags2 & CC_UNIQCON) out += '2';
  }
  if (flags2 & (CC_XORCONT | CC_PATCONT | CC_DEFCONT)) {
    out += " -t";
    if (flags2 & CC_XORCONT) out += '+';
    if (flags2 & CC_PATCONT) out += '-';
    if (flags2 & CC_DEFCONT) out += 'x';
  } else if (not (flags2 & CC_CCCONT)) {
    out += " -tn";
  }
  auto printif = [&](const opt<str>& v, char c) {
    if (v) out += str(" -") + c + " " + shell_quote(*v);
  };
  printif(cc.mstr, 'M');
  printif(cc.gname, (flags2 & CC_NOSORT) ? 'V' : 'J');
  printif(cc.keyvar, 'k');
  printif(cc.func, 'K');
  printif(cc.explain, (cc.mask & CC_EXPANDEXPL) ? 'Y' : 'X');
  printif(cc.ylist, 'y');
  printif(cc.prefix, 'P');
  printif(cc.suffix, 'S');
  printif(cc.glob, 'g');
  printif(cc.strx, 's');
  printif(cc.subcmd, 'l');
  printif(cc.substr, 'h');
  printif(cc.withd, 'W');
  if (cc.hpat) out += " -H " + s::to_string(cc.hnum) + " " + shell_quote(*cc.hpat);
  if (not cc.ext.empty()) {
    out += " -x";
    for (s::size_t e = 0; e < cc.ext.size(); ++e) {
      const Compctl& x = *cc.ext[e];
      out += " '";
      for (s::size_t g = 0; g < x.cond.size(); ++g) {
        if (g) out += " , ";
        for (s::size_t k = 0; k < x.cond[g].size(); ++k) {
          const Cond& c = x.cond[g][k];
          if (k) out += ' ';
          out += mss[static_cast<s::size_t>(c.type)];
          for (int i = 0; i < c.n; ++i) {
            auto u = static_cast<s::size_t>(i);
            out += '[';
            switch (c.type) {
              case CCT_POS: case CCT_NUMWORDS:
                out += s::to_string(c.a[u]) + "," + s::to_string(c.b[u]);

              break; case CCT_CURSUF: case CCT_CURPRE: case CCT_QUOTE:
                out += printqt(c.str1[u]);

              break; case CCT_RANGESTR: case CCT_RANGEPAT:
                // zsh crashes on an r[a] without its end; it is left out.
                out += printqt(c.str1[u]);
                if (c.str2[u]) out += "," + printqt(*c.str2[u]);

              break; default:
                out += s::to_string(c.a[u]) + "," + printqt(c.str1[u]);
            }
            out += ']';
          }
        }
      }
      out += '\'';
      printcompctl(out, nullptr, x, false);
      if (e + 1 < cc.ext.size()) out += " -";
    }
    if (list) out += " --";
  }
  if (cc.alt or cc.alt_default) {
    out += " +";
    if (cc.alt) printcompctl(out, nullptr, *cc.alt, false);
  }
  if (name) {
    if (list and not special) {
      if (not name->empty() and ((*name)[0] == '-' or (*name)[0] == '+')) out += " -";
      out += ' ';
      out += shell_quote(ispat ? *name : backslash(*name));
    }
    out += '\n';
  }
}

void print_gmatcher(str& out, bool as_command) {
  const auto& gm = state().gmatchers;
  if (gm.empty()) return;
  out += as_command ? "compctl -M" : "MATCH";
  for (const auto& m : gm) out += " '" + m + "'";
  out += '\n';
}

void flush(const str& out) {
  s::fputs(out.c_str(), stdout);
  s::fflush(stdout);
}

// ---- Completion (makecomplistcmd … makecomplistflags) ---------------------

// One completion run over the compctls: the words of the command line,
// the word at the cursor and the matches so far.
struct Gen {
  ExecContext&       ctx;
  CompletionEngine*  eng;
  vec<str>           words;        // clwords
  str                cmd;          // cmdstr
  str                word;         // the current word, to the cursor
  vec<CompCandidate> out;
  vec<const Compctl*> stack;       // ccstack
  str                line{};       // the editor's line, for read -l
  s::uint32_t        ccont = 0;
  int                pos   = 0;    // clwpos: the current word's index
  int                brange = 0, erange = 0;
  int                cursor = 0;   // where the cursor is in `line`
  char               ins   = 0;    // the word's quote: s, d or b

  int num() const noexcept { return static_cast<int>(words.size()); }
};

vec<str> words_of(ExecContext& ctx, const str& spec) {
  if (spec.size() >= 2 and spec.front() == '(' and spec.back() == ')') {
    vec<str> out;
    str cur;
    for (char c : spec.substr(1, spec.size() - 2)) {
      if (c == ' ' or c == '\t' or c == '\n') {
        if (not cur.empty()) out.push_back(s::move(cur));
        cur.clear();
      } else {
        cur += c;
      }
    }
    if (not cur.empty()) out.push_back(s::move(cur));
    return out;
  }
  auto p = ctx.params.lookup(spec);
  if (not p or not p->get().is_set()) return {};
  return p->get().is_array() ? p->get().array() : vec<str>{p->get().scalar()};
}

bool pattern_matches(ExecContext& ctx, const str& pat, const str& w) {
  return CompiledPattern::compile(pat, false, ctx.opts.extended_glob()).matches(w);
}

// getcpat: where the n'th (from the end when negative) occurrence of
// `pat` (with `cls`, of one of its characters) in `w` ends, or -1.
int getcpat(const str& w, int idx, const str& raw, bool cls) {
  if (w.empty()) return -1;
  str pat = rembslash(raw);
  bool back = false;
  if (not idx) idx = 1;
  else if ((back = idx < 0)) idx = -idx;
  auto n = static_cast<s::ptrdiff_t>(w.size());
  for (s::ptrdiff_t k = back ? n - 1 : 0; back ? k >= 0 : k < n; back ? --k : ++k) {
    auto t = static_cast<s::size_t>(k);
    s::size_t q = 0;
    for (; t < w.size() and q < pat.size(); ++q) {
      if (cls) {
        if (pat[q] == w[static_cast<s::size_t>(k)] and not --idx) return static_cast<int>(k + 1);
      } else if (w[t++] != pat[q]) {
        break;
      }
    }
    if (not cls and q == pat.size() and not --idx) return static_cast<int>(t);
  }
  return -1;
}

// zsh's reserved words.
constexpr const char* RESWDS[] = {
  "!", "[[", "{", "}", "case", "coproc", "declare", "do", "done", "elif", "else", "end",
  "esac", "export", "fi", "float", "for", "foreach", "function", "if", "integer", "local",
  "nocorrect", "readonly", "repeat", "select", "then", "time", "typeset", "until", "while",
};

// The executables in $PATH (zsh's command table under HASH_LIST_ALL).
vec<str> path_commands(ExecContext& ctx) {
  vec<str> out;
  str path = param_or(ctx.params, "PATH");
  for (s::size_t at = 0; at <= path.size();) {
    auto colon = path.find(':', at);
    str dir = path.substr(at, colon == str::npos ? str::npos : colon - at);
    if (dir.empty()) dir = ".";
    if (DIR* d = ::opendir(dir.c_str())) {
      while (struct dirent* ent = ::readdir(d)) {
        str full = dir + "/" + ent->d_name;
        struct stat st{};
        if (ent->d_name[0] != '.' and ::stat(full.c_str(), &st) == 0 and S_ISREG(st.st_mode)
            and ::access(full.c_str(), X_OK) == 0)
          out.emplace_back(ent->d_name);
      }
      ::closedir(d);
    }
    if (colon == str::npos) break;
    at = colon + 1;
  }
  return out;
}

void makecomplistor(Gen& g, const Compctl* cc, int compadd, bool sub);

// makecomplistflags, for what jfsh can generate: the matches of the
// flags of one compctl, with the first `compadd` characters of the word
// kept as they are.
void makecomplistflags(Gen& g, const Compctl& cc, int compadd) {
  g.ccont |= cc.mask2 & (CC_CCCONT | CC_DEFCONT | CC_PATCONT);
  if (s::find(g.stack.begin(), g.stack.end(), &cc) != g.stack.end()) return;
  g.stack.push_back(&cc);
  struct Pop {
    Gen& g;
    ~Pop() { g.stack.pop_back(); }
  } pop{g};

  str w = g.word;
  if (static_cast<s::size_t>(compadd) > w.size()) return;
  str ipre = w.substr(0, static_cast<s::size_t>(compadd));
  w = w.substr(static_cast<s::size_t>(compadd));
  str pre = cc.prefix ? rembslash(*cc.prefix) : str{};
  str suf = cc.suffix ? rembslash(*cc.suffix) : str{};
  if (not pre.empty()) {
    // What of the prefix is already on the line is not completed.
    s::size_t pl = 0;
    while (pl < pre.size() and pl < w.size() and pre[pl] == w[pl]) ++pl;
    w = w.substr(pl);
  }
  // The files' words are the last path component; what goes before
  // them is only theirs when the word has no directory part.
  bool in_dir = w.find('/') != str::npos;
  auto add_cand = [&](CompCandidate c, bool file) {
    if (not file or not in_dir) c.word = ipre + pre + c.word;
    if (cc.suffix) {
      c.word += suf;
      c.suffix = "";
    }
    g.out.push_back(s::move(c));
  };
  auto add = [&](const str& m) {
    if (not strv(m).starts_with(w)) return;
    CompCandidate c;
    c.word = m;
    add_cand(s::move(c), false);
  };
  ExecContext& ctx = g.ctx;
  CompletionEngine* eng = g.eng;
  if (eng) {
    // Files (-f, -/, -g) are looked up in the -W directories: an array,
    // a `(…)' list or the directory itself.
    vec<str> bases{""};
    if (cc.withd) {
      bases = words_of(ctx, *cc.withd);
      if (bases.empty()) bases = {*cc.withd};
      for (auto& b : bases) if (not b.ends_with('/')) b += '/';
    }
    for (const auto& base : bases) {
      if (cc.mask & (CC_FILES | CC_DIRS))
        for (auto& c : eng->complete_files(base + w, not (cc.mask & CC_FILES)))
          add_cand(s::move(c), true);
      if (cc.glob) {
        // Each of the space-separated patterns; directories only when
        // they match too.
        for (const auto& pat : words_of(ctx, "(" + *cc.glob + ")"))
          for (auto& c : eng->complete_files(base + w, false, false, pat))
            if (c.type != '/' or pattern_matches(ctx, pat, c.word)) add_cand(s::move(c), true);
      }
    }
    if (cc.mask & CC_COMMPATH)
      for (auto& c : eng->complete_commands(w)) add_cand(s::move(c), false);
    if (cc.mask & CC_USERS) for (auto& c : eng->complete_users(w)) add_cand(s::move(c), false);
  }
  constexpr s::uint32_t kParams = CC_VARS | CC_ARRAYS | CC_INTVARS | CC_PARAMS | CC_ENVVARS
                                | CC_SCALARS | CC_READONLYS | CC_SPECIALS;
  if (cc.mask & kParams) {
    ctx.params.for_each([&](const Param& p) {
      if (not p.is_set()) return;
      s::uint32_t m = cc.mask;
      // As zsh's dumphashtable: -p is the parameters not exported, and
      // -N none (it tests the PM_SCALAR bit, which is 0).
      if ((m & CC_VARS) or ((m & CC_ARRAYS) and p.is_array())
          or ((m & CC_INTVARS) and p.is_integer()) or ((m & CC_ENVVARS) and p.is_exported())
          or ((m & CC_READONLYS) and p.is_readonly())
          or ((m & CC_SPECIALS) and (p.flags & PM_SPECIAL))
          or ((m & CC_PARAMS) and not p.is_exported()))
        add(p.name);
    });
  }
  // Functions, builtins, external commands, reserved words and aliases,
  // the enabled ones (-e, the default) and the disabled ones (-d).  jfsh
  // can't disable the last three.
  bool enabled = cc.mask & CC_EXCMDS, disabled = cc.mask & CC_DISCMDS;
  auto pick = [&](const str& name, bool off) {
    if (off ? disabled : enabled) add(name);
  };
  if (cc.mask & CC_SHFUNCS)
    for (const auto& [name, _] : ctx.functions) pick(name, ctx.disabled_functions.contains(name));
  if ((cc.mask & CC_BUILTINS) and ctx.executor)
    for (const auto& n : ctx.executor->builtin_names()) pick(n, ctx.disabled_builtins.contains(n));
  if ((cc.mask & CC_EXTCMDS) and enabled)
    for (const auto& n : path_commands(ctx)) add(n);
  if ((cc.mask & CC_RESWDS) and enabled)
    for (const char* r : RESWDS) add(r);
  if ((cc.mask & (CC_ALREG | CC_ALGLOB)) and enabled)
    for (const auto& [name, def] : ctx.aliases.regular)
      if (cc.mask & (def.global ? CC_ALGLOB : CC_ALREG)) add(name);
  // -j, -r, -z: the jobs' (first process's) texts.
  if (cc.mask & (CC_JOBS | CC_RUNNING | CC_STOPPED)) {
    ctx.jobs.for_each([&](const Job& j) {
      if (j.is_done() or j.procs.empty() or j.procs[0].text.empty()) return;
      bool stopped = j.is_stopped();
      if ((cc.mask & CC_JOBS) or (stopped and (cc.mask & CC_STOPPED))
          or (not stopped and (cc.mask & CC_RUNNING)))
        add(j.procs[0].text);
    });
  }
  // -H n pat: the words of the last n history lines (all for 0), newest
  // first, that match pat, but not those starting with a quote or `$'.
  if (cc.hpat and ctx.history) {
    const auto& ents = ctx.history->entries();
    int n = cc.hnum ? cc.hnum : -1;
    opt<CompiledPattern> pat;
    if (not cc.hpat->empty())
      pat = CompiledPattern::compile(*cc.hpat, false, ctx.opts.extended_glob());
    for (auto e = ents.rbegin(); n-- and e != ents.rend(); ++e) {
      vec<str> hw = HistoryManager::split_words(e->text);
      for (auto h = hw.rbegin(); h != hw.rend(); ++h)
        if (not h->empty() and strv("'\"`$").find((*h)[0]) == strv::npos
            and (not pat or pat->matches(*h)))
          add(*h);
    }
  }
  if (cc.mask & CC_OPTIONS) for (const auto& o : OPTION_INFO) add(o.name);
  if ((cc.mask & CC_BINDINGS) and ctx.zle) {
    for (const auto& b : Zle::builtin_widgets()) add(b);
    for (const auto& [b, _] : ctx.zle->user_widgets) add(b);
  }
  if (cc.keyvar) for (const auto& k : words_of(ctx, *cc.keyvar)) add(k);
  if (cc.func and ctx.executor) {
    // -K: the function gets the word's prefix and suffix and sets $reply.
    // `read -c` and `read -l` work in it.
    (void)ctx.params.unset("reply");
    auto outer = s::exchange(ctx.compctl_line,
                             ExecContext::CompctlLine{g.words, g.line, g.pos, g.cursor});
    ctx.executor->exec_string(shell_quote(*cc.func) + " " + shell_quote(w) + " ''");
    ctx.compctl_line = s::move(outer);
    if (auto r = ctx.params.lookup("reply"); r and r->get().is_set())
      for (const auto& m : r->get().is_array() ? r->get().array() : vec<str>{r->get().scalar()})
        add(m);
  }
}

// makecomplistext: the -x conditions of occ; the flags of the first that
// holds (and the next ones, with -t-), or occ's own when none does.
void makecomplistext(Gen& g, const Compctl& occ) {
  bool m = false, d = false;
  int  num = g.num();
  for (const auto& compc : occ.ext) {
    int  compadd = 0;
    bool t = false;
    g.brange = 0;
    g.erange = num - 1;
    for (s::size_t o = 0; o < compc->cond.size() and not t; ++o) {
      t = true;
      for (s::size_t k = 0; k < compc->cond[o].size() and t; ++k) {
        const Cond& c = compc->cond[o][k];
        t = false;
        for (int i = 0; i < c.n and not t; ++i) {
          auto u = static_cast<s::size_t>(i);
          g.brange = 0;
          g.erange = num - 1;
          switch (c.type) {
            case CCT_QUOTE: {
              char q = c.str1[u].empty() ? '\0' : c.str1[u][0];
              t = (q == 's' or q == 'd' or q == 'b') and q == g.ins;
            }

            break; case CCT_POS: case CCT_NUMWORDS: {
              int tt = c.type == CCT_POS ? g.pos : num;
              int a = c.a[u] < 0 ? c.a[u] + num : c.a[u];
              int b = c.b[u] < 0 ? c.b[u] + num : c.b[u];
              if (c.type == CCT_POS) g.brange = a, g.erange = b;
              t = tt >= a and tt <= b;
            }

            break; case CCT_CURSUF: case CCT_CURPRE: {
              str w  = g.pos < num ? g.word : str{};
              str sc = rembslash(c.str1[u]);
              if (w.starts_with(sc)) {
                compadd = c.type == CCT_CURSUF ? static_cast<int>(sc.size()) : 0;
                t = true;
              }
            }

            break; case CCT_CURSUB: case CCT_CURSUBC:
              if (g.pos >= 0 and g.pos < num) {
                int a = getcpat(g.word, c.a[u], c.str1[u], c.type == CCT_CURSUBC);
                if (a != -1) compadd = a, t = true;
              }

            break; case CCT_CURPAT: case CCT_CURSTR: case CCT_WORDPAT: case CCT_WORDSTR: {
              int tt = (c.type == CCT_CURPAT or c.type == CCT_CURSTR) ? g.pos : 0;
              int a  = tt + c.a[u];
              if (a < 0) a += num;
              str w = (a < 0 or a >= num) ? str{} : g.words[static_cast<s::size_t>(a)];
              if (c.type == CCT_CURPAT or c.type == CCT_WORDPAT)
                t = pattern_matches(g.ctx, c.str1[u], w);
              else
                t = w == rembslash(c.str1[u]);
            }

            break; case CCT_RANGESTR: case CCT_RANGEPAT: {
              bool pat = c.type == CCT_RANGEPAT;
              auto hit = [&](const str& want, const str& w) {
                return pat ? pattern_matches(g.ctx, want, w) : w.starts_with(rembslash(want));
              };
              int j = g.pos - 1;
              for (; j > 0; --j) {
                if (hit(c.str1[u], g.words[static_cast<s::size_t>(j)])) {
                  g.brange = j + 1;
                  t = true;
                  break;
                }
              }
              if (t and c.str2[u]) {
                for (++j; j < num; ++j) {
                  if (hit(*c.str2[u], g.words[static_cast<s::size_t>(j)])) {
                    g.erange = j - 1;
                    t = g.pos <= g.erange;
                    break;
                  }
                }
              }
            }

            break; default:
              break;
          }
        }
      }
    }
    if (t) {
      // The condition holds: its flags.
      m = true;
      g.ccont &= ~(CC_PATCONT | CC_DEFCONT);
      makecomplistor(g, compc.get(), compadd, true);
      if (not d and (g.ccont & CC_DEFCONT)) {
        d = true;
        g.brange = 0;
        g.erange = num - 1;
        makecomplistflags(g, occ, 0);
      }
      if (not (g.ccont & CC_PATCONT)) break;
    }
  }
  if (not m) {
    g.brange = 0;
    g.erange = num - 1;
    makecomplistflags(g, occ, 0);
  }
}

// makecomplistor: a compctl and its + alternatives, up to the first that
// gives matches (-t+ goes on to the next one as well).
void makecomplistor(Gen& g, const Compctl* cc, int compadd, bool sub) {
  const Compctl* def = state().def.get();
  do {
    s::size_t mn = g.out.size();
    bool ct;
    do {
      if (not sub) {
        g.brange = 0;
        g.erange = g.num() - 1;
      }
      if (not cc->ext.empty()) makecomplistext(g, *cc);
      else                     makecomplistflags(g, *cc, compadd);
      ct = cc->mask2 & CC_XORCONT;
      cc = cc->alt_default ? def : cc->alt.get();
    } while (cc and ct);
    if (mn != g.out.size()) break;
    if (cc) {
      g.ccont &= ~(CC_DEFCONT | CC_PATCONT);
      if (not sub) g.ccont &= ~CC_CCCONT;
    }
  } while (cc);
}

void makecomplistcc(Gen& g, const Compctl* cc) {
  g.ccont = 0;
  makecomplistor(g, cc, 0, false);
}

// makecomplistcmd: -T first, then the pattern compctls that match the
// command, then the command's own (or -D's).
void makecomplistcmd(Gen& g, int flags) {
  CompctlState& st = state();
  g.ccont = CC_CCCONT;
  if (not (flags & CFN_FIRST)) {
    makecomplistcc(g, st.first.get());
    if (not (g.ccont & CC_CCCONT)) return;
  }
  if (not g.cmd.empty()) {
    auto pats = st.patterns;   // a -K function may change them
    for (const auto& [pat, pc] : pats) {
      if (pattern_matches(g.ctx, pat, g.cmd)) {
        makecomplistcc(g, pc.get());
        if (not (g.ccont & CC_CCCONT)) return;
      }
    }
  }
  CompctlP cc;
  if (auto it = st.table.find(g.cmd); it != st.table.end()) {
    cc = it->second;
  } else if (auto sl = g.cmd.rfind('/'); sl != str::npos) {
    if (auto it2 = st.table.find(g.cmd.substr(sl + 1)); it2 != st.table.end()) cc = it2->second;
  }
  if (not cc) {
    if (flags & CFN_DEFAULT) return;
    cc = st.def;
  }
  makecomplistcc(g, cc.get());
}

// The completer handed to the engine for a command with a compctl.
vec<CompCandidate> complete(ExecContext& ctx, CompletionEngine& eng, const CompContext& cc) {
  Gen g{ctx, &eng, {}, cc.command, cc.prefix, {}, {}};
  g.line   = cc.line;
  g.cursor = static_cast<int>(cc.cursor);
  for (const auto& w : cc.words) g.words.push_back(comp_unquote(w, 0));
  g.pos = cc.current - 1;
  if (g.pos >= 0 and g.pos < g.num()) g.words[static_cast<s::size_t>(g.pos)] = cc.prefix;
  g.ins = cc.quote == '\'' ? 's' : cc.quote == '"' ? 'd' : cc.backtick ? 'b' : 0;
  makecomplistcmd(g, 0);
  CompletionEngine::tidy(g.out);
  return s::move(g.out);
}

void install(ExecContext& ctx, const str& cmd) {
  if (not ctx.zle or not ctx.zle->completion) return;
  ExecContext* ctxp = &ctx;
  CompletionEngine* eng = ctx.zle->completion;
  eng->compdef_fn(cmd, [ctxp, eng](const CompContext& cc) { return complete(*ctxp, *eng, cc); });
}

void uninstall(ExecContext& ctx, const str& cmd) {
  if (ctx.zle and ctx.zle->completion) ctx.zle->completion->compdef_fn_remove(cmd);
}

// ---- The builtins ----------------------------------------------------------

// compctl_name_pat: whether a command name is a pattern; if not, it loses
// its backslashes.
bool name_pat(ExecContext& ctx, str& n) {
  if (has_wilds(n, ctx.opts.extended_glob())) return true;
  n = rembslash(n);
  return false;
}

void delpatcomp(const str& n) {
  auto& pats = state().patterns;
  auto it = s::find_if(pats.begin(), pats.end(), [&](const auto& pc) { return pc.first == n; });
  if (it != pats.end()) pats.erase(it);
}

// compctl_process_cc: cc for each name, or with `compctl +` none.
void process_cc(ExecContext& ctx, const vec<str>& names, const CompctlP& cc) {
  CompctlState& st = state();
  for (str n : names) {
    bool pat = name_pat(ctx, n);
    if (st.cclist & COMP_REMOVE) {
      if (pat) {
        delpatcomp(n);
      } else if (st.table.erase(n)) {
        uninstall(ctx, n);
      }
    } else if (pat) {
      delpatcomp(n);
      st.patterns.insert(st.patterns.begin(), {n, cc});
    } else {
      st.table[n] = cc;
      install(ctx, n);
    }
  }
}

// get_gmatcher: `compctl -M spec …' with no other flags sets the global
// matchers.  0 when it is not that, else 1 + the status (always 1).
int get_gmatcher(const vec<str>& w) {
  if (w.empty() or w[0] != "-M") return 0;
  for (s::size_t k = 1; k < w.size(); ++k)
    if (not w[k].empty() and w[k][0] == '-') return 0;
  vec<str> specs(w.begin() + 1, w.end());
  for (const auto& sp : specs) {
    str err;
    if (not MatcherSpec::parse(sp, err)) {
      warn(err);
      return 2;
    }
  }
  state().gmatchers = s::move(specs);
  return 2;
}

int builtin_compctl(vec<str>& args, ExecContext& ctx) {
  CompctlState& st = state();
  st.cclist = 0;
  s::uint32_t showmask = 0;
  int ret = 0;
  Parser p{vec<str>(args.begin() + 1, args.end())};
  CompctlP cc;
  if (not p.w.empty()) {
    if (int r = get_gmatcher(p.w)) return r - 1;
    cc = s::make_shared<Compctl>();
    if (get_compctl(p, cc, true, false)) return 1;
    // Remember the flags for listing.
    showmask = cc->mask;
    if ((showmask & CC_EXCMDS) and not (showmask & CC_DISCMDS)) showmask &= ~CC_EXCMDS;
  }
  vec<str> names(p.w.begin() + static_cast<s::ptrdiff_t>(s::min(p.i, p.w.size())), p.w.end());
  str out;
  bool list = st.cclist & COMP_LIST;
  // No commands and no -C, -D, -T: list them all (with flags given, those
  // that have one of them).
  if (names.empty() and not (st.cclist & (COMP_SPECIAL | COMP_LISTMATCH))) {
    for (const auto& [pat, pc] : st.patterns) printcompctl(out, &pat, *pc, true, showmask);
    for (const auto& [name, c] : st.table) printcompctl(out, &name, *c, false, showmask);
    const str names3[] = {"COMMAND", "DEFAULT", "FIRST", ""};
    printcompctl(out, list ? &names3[3] : &names3[0], *st.compos, false, showmask);
    printcompctl(out, list ? &names3[3] : &names3[1], *st.def, false, showmask);
    printcompctl(out, list ? &names3[3] : &names3[2], *st.first, false, showmask);
    print_gmatcher(out, list);
    flush(out);
    return ret;
  }
  if (list) {
    for (str n : names) {
      bool found = false;
      if (name_pat(ctx, n)) {
        for (const auto& [pat, pc] : st.patterns) {
          if (pat == n) {
            printcompctl(out, &pat, *pc, true);
            found = true;
            break;
          }
        }
      } else if (auto it = st.table.find(n); it != st.table.end()) {
        printcompctl(out, &it->first, *it->second, false);
        found = true;
      }
      if (not found) {
        flush(out);
        out.clear();
        warn("no compctl defined for " + n);
        ret = 1;
      }
    }
    const str none;
    if (st.cclist & COMP_COMMAND)   printcompctl(out, &none, *st.compos, false);
    if (st.cclist & COMP_DEFAULT)   printcompctl(out, &none, *st.def, false);
    if (st.cclist & COMP_FIRST)     printcompctl(out, &none, *st.first, false);
    if (st.cclist & COMP_LISTMATCH) print_gmatcher(out, true);
    flush(out);
    return ret;
  }
  if (not names.empty()) {
    if (st.cclist & COMP_SPECIAL) warn("extraneous commands ignored");
    else                          process_cc(ctx, names, cc);
  }
  return ret;
}

// compcall: compctl completion from a completion function (-T: with the
// -T compctl, -D: with -D's when the command has none).
int builtin_compcall(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  if (zsh_options(args, "TD", 0, 0, ops) < 0) return 1;
  CompletionEngine* eng = ctx.zle ? ctx.zle->completion : nullptr;
  CompState* cs = eng ? eng->state() : nullptr;
  if (not cs) return mod_error("compcall", "can only be called from completion function");
  Gen g{ctx, eng, {}, {}, cs->prefix, {}, {}};
  for (const auto& w : cs->words) g.words.push_back(comp_unquote(w, 0));
  g.cmd = g.words.empty() ? str{} : g.words[0];
  g.pos = static_cast<int>(cs->current) - 1;
  if (g.pos >= 0 and g.pos < g.num()) g.words[static_cast<s::size_t>(g.pos)] = cs->prefix;
  g.ins = cs->quote == '\'' ? 's' : cs->quote == '"' ? 'd' : cs->quote == '`' ? 'b' : 0;
  makecomplistcmd(g, (ops.isset('T') ? 0 : CFN_FIRST) | (ops.isset('D') ? 0 : CFN_DEFAULT));
  CompletionEngine::tidy(g.out);
  vec<str> words;
  for (const auto& c : g.out) words.push_back(c.word);
  CompAddSpec spec;
  (void)cs->add(spec, words);
  return 0;
}

}  // namespace

void register_compctl_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/compctl", [](ModuleFeatures& out, ExecContext& ctx) {
    ExecContext* ctxp = &ctx;
    reset_state();
    out.builtins.push_back(BuiltinDef{"compcall", builtin_compcall, BINF_NONE, 0});
    out.builtins.push_back(BuiltinDef{"compctl", builtin_compctl, BINF_NONE, 0});
    out.on_unload = [ctxp] {
      for (const auto& [cmd, _] : state().table) uninstall(*ctxp, cmd);
      reset_state();
    };
  });
}

}  // namespace jfsh
