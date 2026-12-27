#ifndef JFSH_CORE_WARN_H
#define JFSH_CORE_WARN_H
// jfsh/core/warn.h — error and warning messages with zsh's prefix.
//
// zsh's zwarning and zerrmsg (utils.c) start a message with the script,
// sourced file or function running (`./s:3: `, `f: `, `(eval):1: `), or
// with the shell's name for a -c string (`jfsh:1: `); a builtin's message
// adds its name (`./s:cd:3: `).  An interactive shell names neither at the
// top level (`cd: `, `jfsh: `).

#include <cstdint>

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

// What the prefix is made of, as the running shell has it.
struct WarnState {
  // zsh's scriptname, else its argzero: the script, sourced file or
  // function running, `jfsh` for a -c string, else $0.
  strv        name;
  s::uint32_t lineno     = 0;      // $LINENO
  bool        shinstdin  = false;  // SHIN_STDIN: commands read from stdin
  bool        in_function = false; // zsh's locallevel
};

// The name the shell gives itself where zsh writes `zsh` (a message at the
// top of an interactive shell or a -c string, a job's status line, the
// SPROMPT default): `zsh` when run as zsh (its $ZSH_NAME, as the ztst
// runner runs it), else `jfsh`.
const str& shell_name() noexcept;
void set_shell_name(str name);

// Gives the shell's state to the messages; null until a shell runs, and
// the messages then just say `jfsh: `.
void set_warn_state(WarnState (*fn)()) noexcept;

// Called before each message is printed while the line editor is active,
// when stderr is a terminal (zsh's zwarning: zleentry(ZLE_CMD_TRASH)), so
// the message goes below the line being edited; null when no editor is
// reading a line.
void set_warn_trash(void (*fn)()) noexcept;

// zsh's noerrs: while set the shell's messages aren't printed (what the
// commands it runs write still is).  Returns the old setting.
bool set_warn_silent(bool on) noexcept;

// The prefix of a message of the shell (zsh's zwarn and zerr).  `line`,
// when not negative, is the line to name instead of $LINENO (a parse
// error's; 0 names none).
str warn_prefix(s::int64_t line = -1);

// The whole message on stderr, with a newline: the shell's, or (zsh's
// zwarnnam) one of a builtin or other named command.  An empty message is
// an error zsh reports with noerrs set: nothing is printed.
void zwarn(strv msg);
// `tail` is printed as it is, after the message (text of zsh's own format
// string, such as a newline, that nicezputs doesn't touch).
void zwarnnam(strv cmd, strv msg, strv tail = {});
[[gnu::format(printf, 1, 2)]] void zwarnf(const char* fmt, ...);
[[gnu::format(printf, 2, 3)]] void zwarnnamf(strv cmd, const char* fmt, ...);

// `text` as zsh's nicezputs and mb_niceformat show it: control characters
// as `^X`, `\n`, `\t`, others that don't print as `\uXXXX`, a byte that
// starts no character as `\M-…`.
str nice_format(strv text);

// A byte as zsh's messages name it with zerr's %c: wcs_nicechar of the
// byte as a signed char.  `^X` for a control character, `\n`, `\t`; a
// byte from 0x80 to 0xbf `\M-` and the character 0x40 above it (but 0x84
// to 0xa2, which zsh keeps metafied, `\M-C` for its Meta byte), one from
// 0xc0 `^` and the byte 0xc0 below it, which zsh 5.9 writes as it is
// (`^` and 0x03 for 0xc3): a message that has it says where in its
// ShellError::raw_tail (zerr_char_raw), and zwarn(const ShellError&)
// writes it so; written any other way it goes through nicezputs.
str zerr_char(char c);
// Whether zerr_char(c) ends in a byte written as it is.
bool zerr_char_raw(char c) noexcept;

// zwarn of an error's message, its raw_tail byte written as it is.
void zwarn(const ShellError& e);

// What xtrace has written of a line not finished yet: zsh's buffered
// stderr between printprompt4 and the end of a `[[ … ]]` or `(( … ))`
// line, which the condition's parts are added to as they are evaluated.
// A message (zwarn and the rest; not while xtrace has a stream of its own,
// xtrace_fd) or a trace line writes it out first, so it shows in front of
// them, and a forked child (a command substitution run meanwhile) writes
// the copy it inherits with its first one, as zsh's child flushes the
// buffer it inherited.
str& xtrace_pending() noexcept;
void flush_xtrace_pending() noexcept;

// Where xtrace writes instead of fd 2, or -1 for fd 2 (zsh's xtrerr): while
// a builtin with xtrace on runs, the shell's stderr from before its
// redirections, so what `. file 2>log` or `eval … 2>log` runs is traced
// where the command is; a function's body is traced to its fd 2 again.
int& xtrace_fd() noexcept;

}  // namespace jfsh

#endif  // JFSH_CORE_WARN_H
