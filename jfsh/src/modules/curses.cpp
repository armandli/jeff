// The zcurses builtin and its parameters in this file are derived from zsh
// 5.9's Src/Modules/curses.c.  zsh's copyright and licence:
//
// Copyright (c) 2007  Clint Adams
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall Clint Adams or the Zsh Development Group be liable
// to any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Clint Adams and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Clint Adams and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Clint Adams and the
// Zsh Development Group have no obligation to provide maintenance,
// support, updates, enhancements, or modifications.

#include <jfsh/modules/curses.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#include <algorithm>
#include <map>
#include <memory>

#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/modules/support.h>

// curses.h with its wide-character interface (wget_wch, wadd_wch, …, as
// zsh uses with MULTIBYTE_SUPPORT) and without its function-like macros
// (`move`, `clear`, `refresh`, …), which would rewrite C++ names; it comes
// last.
#ifdef JFSH_HAVE_CURSES
#define NCURSES_NOMACROS
#ifndef NCURSES_WIDECHAR
#define NCURSES_WIDECHAR 1
#endif
#include <curses.h>
#endif

// zsh/curses (M11): `zcurses`, as zsh's Src/Modules/curses.c.  The
// screen comes from newterm() on stdout/stdin rather than initscr(), so a
// terminal that can't be set up is an error status, not an exit.

namespace jfsh {

namespace {

int err(strv msg) { return mod_error("zcurses", msg); }

#ifdef JFSH_HAVE_CURSES

// One window, in creation order as $zcurses_windows lists them.
struct ZcWin {
  str         name;
  WINDOW*     win       = nullptr;
  ZcWin*      parent    = nullptr;   // a subwindow's parent (addwin's 6th argument)
  vec<ZcWin*> children;
  bool        permanent = false;     // stdscr
  bool        scroll    = false;     // `scroll on`
};

struct CursesState {
  SCREEN*                   screen = nullptr;
  vec<s::unique_ptr<ZcWin>> windows;
  // "fg/bg" → colour pair, once start_color() worked (zsh's
  // zcurses_colorpairs, NULL without colour).
  opt<s::map<str, short>>   pairs;
  int                       color_phase = 0;   // 1: the next pair named is made afresh
  short                     next_pair = 0;
  bool                      mouse_active = false;
  bool                      mouse_mask_changed = false;
  mmask_t                   mouse_mask = ALL_MOUSE_EVENTS;
};

CursesState& cs() {
  static CursesState st;
  return st;
}

struct Named { const char* name; int value; };

constexpr Named ATTRIBUTES[] = {
  {"blink", A_BLINK}, {"bold", A_BOLD}, {"dim", A_DIM}, {"reverse", A_REVERSE},
  {"standout", A_STANDOUT}, {"underline", A_UNDERLINE},
};

constexpr Named COLOR_NAMES[] = {
  {"black", COLOR_BLACK}, {"red", COLOR_RED}, {"green", COLOR_GREEN},
  {"yellow", COLOR_YELLOW}, {"blue", COLOR_BLUE}, {"magenta", COLOR_MAGENTA},
  {"cyan", COLOR_CYAN}, {"white", COLOR_WHITE}, {"default", -1},
};

// zsh's curses_keys.h: the keypad keys by name, in curses.h's order.
constexpr Named KEYS[] = {
  {"BREAK", KEY_BREAK}, {"SRESET", KEY_SRESET}, {"RESET", KEY_RESET},
  {"DOWN", KEY_DOWN}, {"UP", KEY_UP}, {"LEFT", KEY_LEFT}, {"RIGHT", KEY_RIGHT},
  {"HOME", KEY_HOME}, {"BACKSPACE", KEY_BACKSPACE}, {"F0", KEY_F0},
  {"DL", KEY_DL}, {"IL", KEY_IL}, {"DC", KEY_DC}, {"IC", KEY_IC},
  {"EIC", KEY_EIC}, {"CLEAR", KEY_CLEAR}, {"EOS", KEY_EOS}, {"EOL", KEY_EOL},
  {"SF", KEY_SF}, {"SR", KEY_SR}, {"NPAGE", KEY_NPAGE}, {"PPAGE", KEY_PPAGE},
  {"STAB", KEY_STAB}, {"CTAB", KEY_CTAB}, {"CATAB", KEY_CATAB},
  {"ENTER", KEY_ENTER}, {"PRINT", KEY_PRINT}, {"LL", KEY_LL}, {"A1", KEY_A1},
  {"A3", KEY_A3}, {"B2", KEY_B2}, {"C1", KEY_C1}, {"C3", KEY_C3},
  {"BTAB", KEY_BTAB}, {"BEG", KEY_BEG}, {"CANCEL", KEY_CANCEL},
  {"CLOSE", KEY_CLOSE}, {"COMMAND", KEY_COMMAND}, {"COPY", KEY_COPY},
  {"CREATE", KEY_CREATE}, {"END", KEY_END}, {"EXIT", KEY_EXIT},
  {"FIND", KEY_FIND}, {"HELP", KEY_HELP}, {"MARK", KEY_MARK},
  {"MESSAGE", KEY_MESSAGE}, {"MOVE", KEY_MOVE}, {"NEXT", KEY_NEXT},
  {"OPEN", KEY_OPEN}, {"OPTIONS", KEY_OPTIONS}, {"PREVIOUS", KEY_PREVIOUS},
  {"REDO", KEY_REDO}, {"REFERENCE", KEY_REFERENCE}, {"REFRESH", KEY_REFRESH},
  {"REPLACE", KEY_REPLACE}, {"RESTART", KEY_RESTART}, {"RESUME", KEY_RESUME},
  {"SAVE", KEY_SAVE}, {"SBEG", KEY_SBEG}, {"SCANCEL", KEY_SCANCEL},
  {"SCOMMAND", KEY_SCOMMAND}, {"SCOPY", KEY_SCOPY}, {"SCREATE", KEY_SCREATE},
  {"SDC", KEY_SDC}, {"SDL", KEY_SDL}, {"SELECT", KEY_SELECT},
  {"SEND", KEY_SEND}, {"SEOL", KEY_SEOL}, {"SEXIT", KEY_SEXIT},
  {"SFIND", KEY_SFIND}, {"SHELP", KEY_SHELP}, {"SHOME", KEY_SHOME},
  {"SIC", KEY_SIC}, {"SLEFT", KEY_SLEFT}, {"SMESSAGE", KEY_SMESSAGE},
  {"SMOVE", KEY_SMOVE}, {"SNEXT", KEY_SNEXT}, {"SOPTIONS", KEY_SOPTIONS},
  {"SPREVIOUS", KEY_SPREVIOUS}, {"SPRINT", KEY_SPRINT}, {"SREDO", KEY_SREDO},
  {"SREPLACE", KEY_SREPLACE}, {"SRIGHT", KEY_SRIGHT}, {"SRSUME", KEY_SRSUME},
  {"SSAVE", KEY_SSAVE}, {"SSUSPEND", KEY_SSUSPEND}, {"SUNDO", KEY_SUNDO},
  {"SUSPEND", KEY_SUSPEND}, {"UNDO", KEY_UNDO}, {"MOUSE", KEY_MOUSE},
  {"RESIZE", KEY_RESIZE},
#ifdef KEY_EVENT
  {"EVENT", KEY_EVENT},
#else
  {"EVENT", 0633},
#endif
};

// zsh's zcurses_mouse_map: the event bits by button, and their names.
struct MouseEvent { int button; const char* what; mmask_t event; };

constexpr MouseEvent MOUSE_EVENTS[] = {
  {1, "PRESSED", BUTTON1_PRESSED}, {1, "RELEASED", BUTTON1_RELEASED},
  {1, "CLICKED", BUTTON1_CLICKED}, {1, "DOUBLE_CLICKED", BUTTON1_DOUBLE_CLICKED},
  {1, "TRIPLE_CLICKED", BUTTON1_TRIPLE_CLICKED},
  {2, "PRESSED", BUTTON2_PRESSED}, {2, "RELEASED", BUTTON2_RELEASED},
  {2, "CLICKED", BUTTON2_CLICKED}, {2, "DOUBLE_CLICKED", BUTTON2_DOUBLE_CLICKED},
  {2, "TRIPLE_CLICKED", BUTTON2_TRIPLE_CLICKED},
  {3, "PRESSED", BUTTON3_PRESSED}, {3, "RELEASED", BUTTON3_RELEASED},
  {3, "CLICKED", BUTTON3_CLICKED}, {3, "DOUBLE_CLICKED", BUTTON3_DOUBLE_CLICKED},
  {3, "TRIPLE_CLICKED", BUTTON3_TRIPLE_CLICKED},
  {4, "PRESSED", BUTTON4_PRESSED}, {4, "RELEASED", BUTTON4_RELEASED},
  {4, "CLICKED", BUTTON4_CLICKED}, {4, "DOUBLE_CLICKED", BUTTON4_DOUBLE_CLICKED},
  {4, "TRIPLE_CLICKED", BUTTON4_TRIPLE_CLICKED},
#ifdef BUTTON5_PRESSED
  {5, "PRESSED", BUTTON5_PRESSED}, {5, "RELEASED", BUTTON5_RELEASED},
  {5, "CLICKED", BUTTON5_CLICKED}, {5, "DOUBLE_CLICKED", BUTTON5_DOUBLE_CLICKED},
  {5, "TRIPLE_CLICKED", BUTTON5_TRIPLE_CLICKED},
#endif
};

template <typename T, s::size_t N>
vec<str> names_of(const T (&table)[N]) {
  vec<str> v;
  for (const auto& e : table) v.emplace_back(e.name);
  return v;
}

ZcWin* find_window(strv name) {
  for (auto& w : cs().windows)
    if (w->name == name) return w.get();
  return nullptr;
}

// zsh's zcurses_validate_window with ZCURSES_USED, warning
// "window undefined: NAME" (or "window name invalid: NAME") on failure.
ZcWin* used_window(const str& name, const str& shown) {
  if (name.empty()) {
    err("window name invalid: " + shown);
    return nullptr;
  }
  ZcWin* w = find_window(name);
  if (not w) err("window undefined: " + shown);
  return w;
}

ZcWin* used_window(const str& name) { return used_window(name, name); }

// zsh's atoi on a count or coordinate.
int num(const str& s) { return static_cast<int>(s::strtol(s.c_str(), nullptr, 10)); }

// zsh's zstrtol(s, &end, 10) with `*end` checked: the whole word is an
// integer (an empty word counts as 0).
opt<long> whole_int(const str& s) {
  const char* p = s.c_str();
  while (*p == ' ' or *p == '\t') ++p;
  bool neg = *p == '-';
  if (*p == '-' or *p == '+') ++p;
  long v = 0;
  for (; *p >= '0' and *p <= '9'; ++p) v = v * 10 + (*p - '0');
  if (*p) return s::nullopt;
  return neg ? -v : v;
}

// zsh's setsparam / setaparam: a name that isn't an identifier is zerr's
// "not an identifier", which ends the command line.
bool ident(ExecContext& ctx, const str& name) {
  if (zsh_isident(name)) return true;
  zwarnf("not an identifier: %s", name.c_str());
  ctx.aborting = ctx.abort_line = true;
  return false;
}

bool set_sparam(ExecContext& ctx, const str& name, str value) {
  return ident(ctx, name) and ctx.executor->assign_var(name, s::move(value));
}

bool set_array(ExecContext& ctx, const str& name, vec<str> value) {
  return ident(ctx, name) and set_aparam(ctx, name, s::move(value));
}

// zsh's zcurses_colorget: the colour pair for "fg/bg", made the first time
// it is named (and, as in zsh, for the first one named after `init` even if
// it exists).  Colours are names or numbers.
const short* color_pair(const str& spec) {
  auto& st = cs();
  if (not st.pairs) return nullptr;
  auto it = st.pairs->find(spec);
  if (st.color_phase == 1 or it == st.pairs->end()) {
    st.color_phase = 2;
    auto slash = spec.find('/');
    if (slash == str::npos) return nullptr;
    str fs = spec.substr(0, slash), bs = spec.substr(slash + 1);
    auto color = [](const str& c) -> short {
      if (not c.empty() and c[0] >= '0' and c[0] <= '9')
        return static_cast<short>(s::atoi(c.c_str()));
      for (const auto& n : COLOR_NAMES)
        if (c == n.name) return static_cast<short>(n.value);
      return -2;
    };
    short f = color(fs), b = color(bs);
    if (f == -2 or b == -2) {
      if (f == -2) err("foreground color `" + fs + "' not known");
      if (b == -2) err("background color `" + bs + "' not known");
      return nullptr;
    }
    ++st.next_pair;
    if (st.next_pair >= COLOR_PAIRS or ::init_pair(st.next_pair, f, b) == ERR) return nullptr;
    it = st.pairs->insert_or_assign(spec, st.next_pair).first;
  }
  return &it->second;
}

// `+attr`, `-attr` or `attr` on the window's attributes (zsh's attr and bg
// both use this for the words that aren't colours).
int set_attr(WINDOW* w, const str& word) {
  bool off = not word.empty() and word[0] == '-';
  str name = not word.empty() and (word[0] == '-' or word[0] == '+') ? word.substr(1) : word;
  auto it = s::find_if(s::begin(ATTRIBUTES), s::end(ATTRIBUTES),
                       [&](const Named& n) { return name == n.name; });
  if (it == s::end(ATTRIBUTES)) return err("attribute `" + name + "' not known");
  return (off ? ::wattroff(w, it->value) : ::wattron(w, it->value)) == ERR ? 1 : 0;
}

// A shell string as a wide string, as zsh's mb_metacharlenconv walk:
// an invalid byte is dropped, a NUL ends it.
s::wstring widen(const str& s) {
  s::wstring out;
  s::mbstate_t mbs{};
  s::size_t i = 0;
  while (i < s.size()) {
    wchar_t wc = 0;
    s::size_t n = s::mbrtowc(&wc, s.data() + i, s.size() - i, &mbs);
    if (n == 0) break;
    if (n == static_cast<s::size_t>(-1) or n == static_cast<s::size_t>(-2)) {
      mbs = s::mbstate_t{};
      ++i;
      continue;
    }
    out.push_back(wc);
    i += n;
  }
  return out;
}

str narrow(wchar_t wc) {
  char buf[MB_LEN_MAX + 1];
  int n = s::wctomb(buf, wc);
  return n > 0 ? str(buf, static_cast<s::size_t>(n)) : str{};
}

int sub_init(ExecContext& ctx, const vec<str>&) {
  auto& st = cs();
  if (find_window("stdscr")) {
    ::reset_prog_mode();
    return 0;
  }
  s::fflush(stdout);
  str term = param_or(ctx.params, "TERM");
  st.screen = ::newterm(term.empty() ? nullptr : const_cast<char*>(term.c_str()), stdout, stdin);
  if (not st.screen) return err("failed to initialise terminal " + term);
  ::set_term(st.screen);
  auto w = s::make_unique<ZcWin>();
  w->name = "stdscr";
  w->win = stdscr;
  w->permanent = true;
  st.windows.push_back(s::move(w));
  if (::start_color() != ERR) {
    if (not st.color_phase) st.color_phase = 1;
    st.pairs.emplace();
    ::use_default_colors();
    (*st.pairs)["default/default"] = 0;
  }
  // cbreak because input shouldn't be line buffered, and noecho with it,
  // straight away to catch typeahead.
  ::cbreak();
  ::noecho();
  ::def_prog_mode();
  return 0;
}

int sub_end(ExecContext&, const vec<str>&) {
  if (find_window("stdscr")) {
    ::endwin();
    s::fflush(stdout);
  }
  return 0;
}

int sub_addwin(ExecContext& ctx, const vec<str>& a) {
  // An unusable name is zsh's zerrnam: it ends the command line.
  if (a[0].empty() or find_window(a[0])) {
    err(str(a[0].empty() ? "window name invalid: " : "window already defined: ") + a[0]);
    ctx.aborting = ctx.abort_line = true;
    return 1;
  }
  int lines = num(a[1]), cols = num(a[2]), y = num(a[3]), x = num(a[4]);
  auto w = s::make_unique<ZcWin>();
  w->name = a[0];
  if (a.size() > 5) {
    // zsh names the new window, not the parent, in this message.
    ZcWin* parent = used_window(a[5], a[0]);
    if (not parent) return 1;
    w->win = ::subwin(parent->win, lines, cols, y, x);
    if (w->win) {
      w->parent = parent;
      parent->children.push_back(w.get());
    }
  } else {
    w->win = ::newwin(lines, cols, y, x);
  }
  if (not w->win) return err("failed to create window `" + a[0] + "'");
  cs().windows.push_back(s::move(w));
  return 0;
}

int sub_delwin(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  if (w->permanent) return err("window `" + a[0] + "' can't be deleted");
  if (not w->children.empty())
    return err("window `" + w->name + "' has subwindows, delete those first");
  int rc = ::delwin(w->win) != OK ? 1 : 0;
  if (w->parent) {
    // The parent needs touching to refresh properly.
    auto& kids = w->parent->children;
    kids.erase(s::find(kids.begin(), kids.end(), w));
    ::touchwin(w->parent->win);
  } else {
    ::touchwin(stdscr);
  }
  auto& ws = cs().windows;
  ws.erase(s::find_if(ws.begin(), ws.end(), [&](const auto& p) { return p.get() == w; }));
  return rc;
}

int sub_refresh(ExecContext&, const vec<str>& a) {
  int rc = 0;
  if (a.empty()) rc = ::wrefresh(stdscr) != OK ? 1 : 0;
  else {
    for (const auto& n : a) {
      ZcWin* w = used_window(n);
      if (not w) return 1;
      // What the manual says a subwindow needs.
      if (w->parent) ::touchwin(w->parent->win);
      if (::wnoutrefresh(w->win) != OK) rc = 1;
    }
    if (::doupdate() != OK) rc = 1;
  }
  s::fflush(stdout);
  return rc;
}

int sub_move(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  return ::wmove(w->win, num(a[1]), num(a[2])) != OK ? 1 : 0;
}

int sub_clear(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  int rc;
  if (a.size() < 2)          rc = ::werase(w->win);
  else if (a[1] == "redraw") rc = ::wclear(w->win);
  else if (a[1] == "eol")    rc = ::wclrtoeol(w->win);
  else if (a[1] == "bot")    rc = ::wclrtobot(w->win);
  else return err("`clear' expects `redraw', `eol' or `bot'");
  return rc != OK ? 1 : 0;
}

int sub_char(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  wchar_t c = 0;
  s::mbstate_t mbs{};
  s::size_t n = s::mbrtowc(&c, a[1].data(), a[1].size(), &mbs);
  if (n == 0 or n == static_cast<s::size_t>(-1) or n == static_cast<s::size_t>(-2)) return 1;
  wchar_t wcs[2] = {c, L'\0'};
  cchar_t cc;
  if (::setcchar(&cc, wcs, A_NORMAL, 0, nullptr) == ERR) return 1;
  return ::wadd_wch(w->win, &cc) != OK ? 1 : 0;
}

int sub_string(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  s::wstring ws = widen(a[1]);
  return ::waddwstr(w->win, ws.c_str()) != OK ? 1 : 0;
}

int sub_border(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  return ::wborder(w->win, 0, 0, 0, 0, 0, 0, 0, 0) != OK ? 1 : 0;
}

// `attr win [+|-]attr fg/bg …`.
int sub_attr(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  int rc = 0;
  for (s::size_t k = 1; k < a.size(); ++k) {
    if (a[k].find('/') != str::npos) {
      const short* pair = color_pair(a[k]);
      if (not pair or ::wcolor_set(w->win, *pair, nullptr) == ERR) rc = 1;
    } else if (set_attr(w->win, a[k])) {
      rc = 1;
    }
  }
  return rc;
}

// `bg win fg/bg @char [+|-]attr …`: the colour pair and character become
// the background; attributes go on the window, as in zsh.
int sub_bg(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  int rc = 0;
  chtype ch = 0;
  for (s::size_t k = 1; k < a.size(); ++k) {
    const str& word = a[k];
    if (word.find('/') != str::npos) {
      const short* pair = color_pair(word);
      if (not pair) {
        rc = 1;
      } else if (*pair >= 256) {
        rc = err("bg color pair " + word + " has index (" + s::to_string(*pair)
                 + ") too large (max 255)");
      } else {
        ch |= static_cast<chtype>(COLOR_PAIR(*pair));
      }
    } else if (word[0] == '@') {
      if (word.size() > 1) ch |= static_cast<unsigned char>(word[1]);
    } else if (set_attr(w->win, word)) {
      rc = 1;
    }
  }
  if (rc == 0) return ::wbkgd(w->win, ch) != OK ? 1 : 0;
  return rc;
}

int sub_scroll(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  if (a[1] == "on") {
    if (::scrollok(w->win, TRUE) == ERR) return 1;
    w->scroll = true;
    return 0;
  }
  if (a[1] == "off") {
    if (::scrollok(w->win, FALSE) == ERR) return 1;
    w->scroll = false;
    return 0;
  }
  auto n = whole_int(a[1]);
  if (not n) return err("scroll requires `on', `off' or integer: " + a[1]);
  // Scrolling by hand works with scrolling off, as in zsh.
  if (not w->scroll) ::scrollok(w->win, TRUE);
  int rc = ::wscrl(w->win, static_cast<int>(*n)) == ERR ? 1 : 0;
  if (not w->scroll) ::scrollok(w->win, FALSE);
  return rc;
}

// `input win [char [key [mouse]]]`: one character into $char ($REPLY), a
// keypad key's name into $key (keypad mode is on only when $key is
// given), and a mouse event into the $mouse array.
int sub_input(ExecContext& ctx, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  auto& st = cs();
  s::size_t nargs = a.size();
  ::keypad(w->win, nargs >= 3 ? TRUE : FALSE);
  if (nargs >= 4) {
    if (not st.mouse_active or st.mouse_mask_changed) {
      if (::mousemask(st.mouse_mask, nullptr) == static_cast<mmask_t>(ERR))
        return err("current mouse mode is not supported");
      st.mouse_mask_changed = false;
      st.mouse_active = true;
    }
  } else if (st.mouse_active) {
    ::mousemask(0, nullptr);
    st.mouse_active = false;
  }
  // wget_wch may return ERR with EINTR for a signal the shell traps; the
  // trap runs and the read is repeated unless it ended the line.
  wint_t wi = 0;
  int ret;
  errno = 0;
  s::fflush(stdout);
  while ((ret = ::wget_wch(w->win, &wi)) == ERR) {
    if (errno != EINTR) break;
    ctx.executor->handle_signals();
    if (ctx.aborting or ctx.exiting or ctx.returning or ctx.break_level > 0) break;
    errno = 0;
  }
  str chr;
  int keypadnum = -1;
  if (ret == OK) {
    chr = wi == 0 ? str(1, '\0') : narrow(static_cast<wchar_t>(wi));
  } else if (ret == KEY_CODE_YES) {
    keypadnum = static_cast<int>(wi);
  } else {
    return 1;
  }
  if (not set_sparam(ctx, nargs >= 2 ? a[1] : str("REPLY"), chr)) return 1;
  if (nargs >= 3) {
    if (keypadnum > 0) {
      if (nargs >= 4 and keypadnum == KEY_MOUSE) {
        if (not set_sparam(ctx, a[2], "MOUSE")) return 1;
        MEVENT ev{};
        // No event (the mouse was outside the window, say) is an empty
        // array and success.
        if (::getmouse(&ev) == ERR) return set_array(ctx, a[3], {}) ? 0 : 1;
        vec<str> m = {s::to_string(ev.id), s::to_string(ev.x), s::to_string(ev.y),
                      s::to_string(ev.z)};
        for (const auto& e : MOUSE_EVENTS)
          if (ev.bstate & e.event) m.push_back(e.what + s::to_string(e.button));
        if (ev.bstate & BUTTON_SHIFT) m.emplace_back("SHIFT");
        if (ev.bstate & BUTTON_CTRL)  m.emplace_back("CTRL");
        if (ev.bstate & BUTTON_ALT)   m.emplace_back("ALT");
        return set_array(ctx, a[3], s::move(m)) ? 0 : 1;
      }
      // A named key leaves the mouse array alone, as in zsh.
      for (const auto& k : KEYS)
        if (keypadnum == k.value) return set_sparam(ctx, a[2], k.name) ? 0 : 1;
      str name = keypadnum > KEY_F0 ? "F" + s::to_string(keypadnum - KEY_F0)
                                    : s::to_string(keypadnum);
      if (not set_sparam(ctx, a[2], name)) return 1;
    } else if (not set_sparam(ctx, a[2], "")) {
      return 1;
    }
  }
  if (nargs >= 4) return set_array(ctx, a[3], {}) ? 0 : 1;
  return 0;
}

int sub_timeout(ExecContext&, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  auto n = whole_int(a[1]);
  if (not n) return err("timeout requires an integer: " + a[1]);
  ::wtimeout(w->win, static_cast<int>(*n));
  return 0;
}

int sub_mouse(ExecContext&, const vec<str>& a) {
  auto& st = cs();
  for (s::size_t k = 0; k < a.size(); ++k) {
    if (a[k] == "delay") {
      // zsh 5.9 tests its end pointer against NULL rather than for the
      // end of the number, so every delay is refused.
      return err("mouse delay requires an integer argument");
    }
    str arg = a[k];
    bool on = true;
    if (not arg.empty() and (arg[0] == '+' or arg[0] == '-')) {
      on = arg[0] == '+';
      arg.erase(0, 1);
    }
    if (arg != "motion") return err("unrecognised mouse command: " + arg);
    mmask_t old = st.mouse_mask;
    if (on) st.mouse_mask |= REPORT_MOUSE_POSITION;
    else    st.mouse_mask &= ~static_cast<mmask_t>(REPORT_MOUSE_POSITION);
    if (old != st.mouse_mask) st.mouse_mask_changed = true;
  }
  return 0;
}

int sub_position(ExecContext& ctx, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  WINDOW* win = w->win;
  int v[6] = {getcury(win), getcurx(win), getbegy(win), getbegx(win),
              getmaxy(win), getmaxx(win)};
  if (v[0] == -1 or v[2] == -1 or v[4] == -1) return 1;
  vec<str> out;
  for (int n : v) out.push_back(s::to_string(n));
  (void)set_array(ctx, a[1], s::move(out));
  return 0;
}

// `querychar win [array]`: the character under the cursor, its colour
// pair ("fg/bg" as it was named, else the pair's number) and attributes.
int sub_querychar(ExecContext& ctx, const vec<str>& a) {
  ZcWin* w = used_window(a[0]);
  if (not w) return 1;
  cchar_t cc;
  if (::win_wch(w->win, &cc) == ERR) return 1;
  wchar_t wcs[CCHARW_MAX + 1] = {};
  attr_t attrs = 0;
  short cp = 0;
  if (::getcchar(&cc, wcs, &attrs, &cp, nullptr) == ERR) return 1;
  // getcchar's pair can be 0 where winch's is right.
  cp = static_cast<short>(PAIR_NUMBER(static_cast<int>(::winch(w->win))));
  char buf[MB_LEN_MAX + 1];
  int n = s::wctomb(buf, wcs[0]);
  if (n == -1) return 1;
  vec<str> v = {str(buf, static_cast<s::size_t>(n))};
  str color = s::to_string(cp);
  if (cs().pairs)
    for (const auto& [spec, pair] : *cs().pairs)
      if (pair == cp) color = spec;
  v.push_back(color);
  for (const auto& at : ATTRIBUTES)
    if (attrs & static_cast<attr_t>(at.value)) v.emplace_back(at.name);
  return set_array(ctx, a.size() > 1 ? a[1] : str("reply"), s::move(v)) ? 0 : 1;
}

int sub_touch(ExecContext&, const vec<str>& a) {
  int rc = 0;
  for (const auto& n : a) {
    ZcWin* w = used_window(n);
    if (not w) return 1;
    if (::touchwin(w->win) != OK) rc = 1;
  }
  return rc;
}

int sub_resize(ExecContext&, const vec<str>& a) {
  ZcWin* std_win = find_window("stdscr");
  if (not std_win) return 1;
  int y = num(a[0]), x = num(a[1]);
  bool do_endwin = false, do_save = true;
  if (a.size() > 2) {
    if (a[2] == "endwin") {
      do_endwin = true;
    } else if (a[2] == "endwin_nosave") {
      do_endwin = true;
      do_save = false;
    } else if (a[2] == "nosave") {
      do_save = false;
    } else {
      err("`resize' expects `endwin', `nosave' or `endwin_nosave' for third argument, if given");
    }
  }
  // `resize 0 0` tests that resize_term is there.
  if (y == 0 and x == 0 and a.size() == 2) return 0;
  if (do_endwin) ::endwin();
  if (::resize_term(y, x) != OK) return 1;
  // Out of endwin, and the new state shown.
  if (do_endwin or do_save) {
    ::wnoutrefresh(std_win->win);
    ::doupdate();
    s::fflush(stdout);
  }
  if (do_save) ::def_prog_mode();
  return 0;
}

using SubFn = int (*)(ExecContext&, const vec<str>&);

struct Subcommand { const char* name; SubFn fn; int min_args; int max_args; };

constexpr Subcommand SUBCOMMANDS[] = {
  {"init", sub_init, 0, 0},           {"addwin", sub_addwin, 5, 6},
  {"delwin", sub_delwin, 1, 1},       {"refresh", sub_refresh, 0, -1},
  {"move", sub_move, 3, 3},           {"clear", sub_clear, 1, 2},
  {"position", sub_position, 2, 2},   {"char", sub_char, 2, 2},
  {"string", sub_string, 2, 2},       {"border", sub_border, 1, 1},
  {"end", sub_end, 0, 0},             {"attr", sub_attr, 2, -1},
  {"bg", sub_bg, 2, -1},              {"scroll", sub_scroll, 2, 2},
  {"input", sub_input, 1, 4},         {"timeout", sub_timeout, 2, 2},
  {"mouse", sub_mouse, 0, -1},        {"querychar", sub_querychar, 1, 2},
  {"touch", sub_touch, 1, -1},        {"resize", sub_resize, 2, 3},
};

int builtin_zcurses(vec<str>& args, ExecContext& ctx) {
  if (args.size() < 2) return err("not enough arguments");
  const str& sub = args[1];
  auto it = s::find_if(s::begin(SUBCOMMANDS), s::end(SUBCOMMANDS),
                       [&](const Subcommand& c) { return sub == c.name; });
  if (it == s::end(SUBCOMMANDS)) return err("unknown subcommand: " + sub);
  vec<str> a(args.begin() + 2, args.end());
  auto n = static_cast<int>(a.size());
  if (n < it->min_args) return err("too few arguments for subcommand: " + sub);
  if (it->max_args >= 0 and n > it->max_args)
    return err("too many arguments for subcommand: " + sub);
  if (it->fn != sub_init and it->fn != sub_end and not find_window("stdscr"))
    return err("command `" + sub + "' can't be used before `zcurses init'");
  return it->fn(ctx, a);
}

// $zcurses_* and $ZCURSES_*: readonly specials computed when read.
void add_array(ExecContext& ctx, const char* name, s::function<vec<str>()> get) {
  Param& p = ctx.params.assign(name, vec<str>{},
                               PM_ARRAY | PM_SPECIAL | PM_READONLY | PM_HIDE | PM_HIDEVAL);
  p.handlers = s::make_unique<ParamHandlers>();
  p.handlers->get_array = s::move(get);
}

void add_integer(ExecContext& ctx, const char* name, s::function<str()> get) {
  Param& p = ctx.params.assign(name, s::int64_t{0},
                               PM_INTEGER | PM_SPECIAL | PM_READONLY | PM_HIDE | PM_HIDEVAL);
  p.handlers = s::make_unique<ParamHandlers>();
  p.handlers->get_scalar = s::move(get);
}

// zsh's cleanup_: the windows are freed.  zsh leaves the screen as it is;
// here a screen still up is ended first.
void unload() {
  auto& st = cs();
  if (st.screen) {
    if (not ::isendwin()) ::endwin();
    for (auto& w : st.windows)
      if (not w->permanent) ::delwin(w->win);
    ::delscreen(st.screen);
    s::fflush(stdout);
  }
  st = CursesState{};
}

#else  // no curses

int builtin_zcurses(vec<str>&, ExecContext&) {
  return err("curses is not available (built without curses)");
}

#endif

}  // namespace

void register_curses_module(ModuleManager& mm) {
  mm.register_builtin_module("zsh/curses", [](ModuleFeatures& out, ExecContext& ctx) {
    out.builtins.push_back(BuiltinDef{"zcurses", builtin_zcurses, BINF_NONE, 0});
#ifdef JFSH_HAVE_CURSES
    add_array(ctx, "zcurses_colors", [] { return names_of(COLOR_NAMES); });
    add_array(ctx, "zcurses_attrs", [] { return names_of(ATTRIBUTES); });
    add_array(ctx, "zcurses_keycodes", [] { return names_of(KEYS); });
    add_array(ctx, "zcurses_windows", [] {
      vec<str> v;
      for (const auto& w : cs().windows) v.push_back(w->name);
      return v;
    });
    add_integer(ctx, "ZCURSES_COLORS", [] { return s::to_string(COLORS); });
    add_integer(ctx, "ZCURSES_COLOR_PAIRS", [] { return s::to_string(COLOR_PAIRS); });
    for (const char* p : {"zcurses_colors", "zcurses_attrs", "zcurses_keycodes",
                          "zcurses_windows", "ZCURSES_COLORS", "ZCURSES_COLOR_PAIRS"})
      out.params.emplace_back(p);
    out.on_unload = unload;
#else
    (void)ctx;
#endif
  });
}

}  // namespace jfsh
