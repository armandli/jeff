// The message prefix in this file is derived from zsh 5.9's Src/utils.c
// (zwarning, zerrmsg).  zsh's copyright and licence:
//
// Copyright (c) 1992-1997 Paul Falstad
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Paul Falstad or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Paul Falstad and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Paul Falstad and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Paul Falstad and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/core/warn.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <unistd.h>

#include <string>
#include <utility>

namespace jfsh {

namespace {

WarnState (*StateFn)() = nullptr;
void (*TrashFn)() = nullptr;
bool Silent = false;

// zsh's nicechar for one byte below 0x80: a newline or tab as `\n`, `\t`,
// another control character as `^X` (NUL as `^@`), DEL as `^?`.
void nice_byte(str& out, unsigned char c) {
  if (c == '\n')       out += "\\n";
  else if (c == '\t')  out += "\\t";
  else if (c < 0x20)   (out += '^') += static_cast<char>(c | 0x40);
  else if (c == 0x7f)  out += "^?";
  else                 out += static_cast<char>(c);
}

// zsh's nicezputs, which its messages print their names and arguments
// with.  In a multibyte locale a character that doesn't print is `\uXXXX`
// (`\UXXXXXXXX`, a C1 control `\M-^X`), a byte that starts no character
// `\M-` and the nicechar of its low seven bits; in a single-byte one a
// C1 byte is `\M-^X` and the other high bytes stay.
str nice(strv text) {
  str out;
  out.reserve(text.size());
  bool multibyte = MB_CUR_MAX > 1;
  s::mbstate_t st{};
  for (s::size_t i = 0; i < text.size();) {
    auto c = static_cast<unsigned char>(text[i]);
    if (c < 0x80 or not multibyte) {
      if (c < 0x80) {
        nice_byte(out, c);
      } else if (c < 0xa0) {
        // A C1 control byte; other high bytes of a single-byte locale stay.
        out += "\\M-";
        nice_byte(out, c & 0x7f);
      } else {
        out += static_cast<char>(c);
      }
      ++i;
      continue;
    }
    wchar_t wc = 0;
    s::size_t n = s::mbrtowc(&wc, text.data() + i, text.size() - i, &st);
    if (n == static_cast<s::size_t>(-1) or n == static_cast<s::size_t>(-2) or n == 0) {
      st = {};
      out += "\\M-";
      nice_byte(out, c & 0x7f);
      ++i;
      continue;
    }
    if (s::iswprint(static_cast<wint_t>(wc))) {
      out.append(text, i, n);
    } else if (wc < 0x100) {
      // (zsh's wcs_nicechar: a C1 control is its byte's nicechar.)
      out += "\\M-";
      nice_byte(out, static_cast<unsigned char>(wc & 0x7f));
    } else {
      char buf[16];
      auto u = static_cast<unsigned long>(wc);
      s::snprintf(buf, sizeof buf, u > 0xffff ? "\\U%08lx" : "\\u%04lx", u);
      out += buf;
    }
    i += n;
  }
  return out;
}

str ShellName = "jfsh";

// See xtrace_pending() and xtrace_fd().
str PendingTrace;
int TraceFd = -1;

void put(const str& text) {
  if (Silent) return;
  if (TrashFn and ::isatty(STDERR_FILENO)) TrashFn();
  if (TraceFd < 0) flush_xtrace_pending();
  s::fwrite(text.data(), 1, text.size(), stderr);
}

// zwarning's name and zerrmsg's line number.
str prefix(const strv* cmd, s::int64_t line) {
  if (not StateFn) return ShellName + ": " + (cmd ? str(*cmd) + ": " : str{});
  WarnState w = StateFn();
  if (line < 0) line = w.lineno;
  bool named = not w.shinstdin or w.in_function;
  str out;
  if (cmd) {
    if (named) out.append(nice(w.name)).push_back(':');
    out.append(nice(*cmd)).push_back(':');
  } else {
    // zsh's own name at the top of an interactive shell or a stdin script.
    out.append(named ? nice(w.name) : ShellName).push_back(':');
  }
  if (named and line) out += s::to_string(line) + ": ";
  else out.push_back(' ');
  return out;
}

void vwarn(const strv* cmd, const char* fmt, va_list ap) {
  str msg;
  va_list copy;
  va_copy(copy, ap);
  int n = s::vsnprintf(nullptr, 0, fmt, copy);
  va_end(copy);
  if (n > 0) {
    msg.resize(static_cast<s::size_t>(n) + 1);
    s::vsnprintf(msg.data(), msg.size(), fmt, ap);
    msg.pop_back();
  }
  put(prefix(cmd, -1) + nice(msg) + '\n');
}

}  // namespace

const str& shell_name() noexcept { return ShellName; }

// (zsh's own name is the literal `zsh`; jfsh's `jfsh`, unless run as zsh.)
void set_shell_name(str name) { ShellName = name == "zsh" ? s::move(name) : str("jfsh"); }

void set_warn_state(WarnState (*fn)()) noexcept { StateFn = fn; }

void set_warn_trash(void (*fn)()) noexcept { TrashFn = fn; }

bool set_warn_silent(bool on) noexcept { return s::exchange(Silent, on); }

str warn_prefix(s::int64_t line) { return prefix(nullptr, line); }

void zwarn(strv msg) {
  if (not msg.empty()) put(prefix(nullptr, -1) + nice(msg) + '\n');
}

str nice_format(strv text) { return nice(text); }

bool zerr_char_raw(char c) noexcept { return static_cast<unsigned char>(c) >= 0xc0; }

void zwarn(const ShellError& e) {
  strv msg = e.message;
  // (Only where zerr_char's `^` and control byte are.)
  auto tail = static_cast<s::size_t>(e.raw_tail);
  if (e.raw_tail < 0 or msg.size() < tail + 2 or msg[msg.size() - tail - 2] != '^'
      or static_cast<unsigned char>(msg[msg.size() - tail - 1]) >= 0x20) {
    zwarn(msg);
    return;
  }
  // The one byte zerr_char gave as it is; the rest through nicezputs.
  s::size_t at = msg.size() - 1 - tail;
  put(prefix(nullptr, -1) + nice(msg.substr(0, at)) + msg[at] + nice(msg.substr(at + 1)) + '\n');
}

str zerr_char(char c) {
  auto b = static_cast<unsigned char>(c);
  str out;
  if (b >= 0xc0) {
    // wcs_nicechar's `^` for a code below 0x20, then the code plus 0x40
    // written out as it is (a NUL too; see zerr_char_raw).
    out += '^';
    out += static_cast<char>(b - 0xc0);
    return out;
  }
  // zsh keeps 0x83 to 0xa2 metafied: %c gets the Meta byte, 0x83.
  if (b > 0x83 and b <= 0xa2) b = 0x83;
  if (b >= 0x80) {
    // A code wcrtomb() refuses: nicechar of its low byte, 0x40 above.
    out += "\\M-";
    b = static_cast<unsigned char>((b + 0x40) & 0x7f);
  }
  if (b == 0x7f)      out += "^?";
  else if (b == '\n') out += "\\n";
  else if (b == '\t') out += "\\t";
  else if (b < 0x20)  out.append({'^', static_cast<char>(b + 0x40)});
  else                out += static_cast<char>(b);
  return out;
}

str& xtrace_pending() noexcept { return PendingTrace; }

int& xtrace_fd() noexcept { return TraceFd; }

void flush_xtrace_pending() noexcept {
  if (PendingTrace.empty()) return;
  str text = s::move(PendingTrace);
  PendingTrace.clear();
  s::fflush(stderr);
  int fd = TraceFd >= 0 ? TraceFd : STDERR_FILENO;
  for (s::size_t done = 0; done < text.size();) {
    auto n = ::write(fd, text.data() + done, text.size() - done);
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) break;
    done += static_cast<s::size_t>(n);
  }
}

void zwarnnam(strv cmd, strv msg, strv tail) {
  put(prefix(&cmd, -1) + nice(msg) + str(tail) + '\n');
}

void zwarnf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vwarn(nullptr, fmt, ap);
  va_end(ap);
}

void zwarnnamf(strv cmd, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vwarn(&cmd, fmt, ap);
  va_end(ap);
}

}  // namespace jfsh
