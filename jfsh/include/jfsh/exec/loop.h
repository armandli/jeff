#ifndef JFSH_EXEC_LOOP_H
#define JFSH_EXEC_LOOP_H
// jfsh/exec/loop.h — what the shell does around the commands it reads:
// startup and logout files, and the hooks the interactive loop runs before
// each prompt and each command (zsh's init.c and the preprompt() of
// utils.c).

#include <ctime>
#include <string>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <jfsh/history/history.h>

#ifndef JFSH_SYSCONFDIR
#define JFSH_SYSCONFDIR "/etc"
#endif
// Where zsh's own system-wide files (zshenv, zprofile, zshrc, zlogin,
// zlogout) are; empty: /etc/zsh when that is a directory, else /etc.
#ifndef JFSH_ZSH_SYSCONFDIR
#define JFSH_ZSH_SYSCONFDIR ""
#endif
// The default $fpath: the site directory, then the shipped function
// library.  A build that isn't installed falls back to the library in the
// source tree.
#ifndef JFSH_SITE_FUNCTIONS_DIR
#define JFSH_SITE_FUNCTIONS_DIR ""
#endif
#ifndef JFSH_FUNCTIONS_DIR
#define JFSH_FUNCTIONS_DIR ""
#endif
#ifndef JFSH_SOURCE_FUNCTIONS_DIR
#define JFSH_SOURCE_FUNCTIONS_DIR ""
#endif

namespace jfsh {

struct StartupConfig {
  str  sysconfdir     = JFSH_SYSCONFDIR;       // where jfshenv, jfshrc, … live
  bool zsh_compat     = true;                  // also read zsh's files
  str  zsh_sysconfdir = JFSH_ZSH_SYSCONFDIR;   // where zshenv, zshrc, … live
};

// The parameters a new shell sets from its environment, as zsh's
// setupvals: $SHLVL one more than it was, $PWD (the home directory or the
// environment's $PWD when it names the current directory by an absolute
// path without `.` or `..`, else the real path) and $OLDPWD the same, all
// exported; $MAILCHECK 60; the tied pairs ($PATH and $path, $FPATH and
// $fpath, …), $fpath defaulting to the function library.
void init_shell_params(ExecContext& ctx);

// Reads the startup files, in zsh's order, zsh's own file (with
// zsh_compat) before jfsh's at each step, so that jfsh's can change what
// zsh's did:
//   ZSHDIR/zshenv, SYSCONFDIR/jfshenv               always
//   $ZDOTDIR/.zshenv, $ZDOTDIR/.jfshenv             with RCS
//   ZSHDIR/zprofile, SYSCONFDIR/jfsh_profile        login, with RCS and GLOBAL_RCS
//   $ZDOTDIR/.zprofile, $ZDOTDIR/.jfsh_profile      login, with RCS
//   ZSHDIR/zshrc, SYSCONFDIR/jfshrc                 interactive, with RCS and GLOBAL_RCS
//   $ZDOTDIR/.zshrc, $ZDOTDIR/.jfshrc               interactive, with RCS
//   ZSHDIR/zlogin, SYSCONFDIR/jfsh_login            login, with RCS and GLOBAL_RCS
//   $ZDOTDIR/.zlogin, $ZDOTDIR/.jfsh_login          login, with RCS
// ZSHDIR is zsh_sysconfdir.  $ZDOTDIR defaults to $HOME.  RCS and
// GLOBAL_RCS are looked at before each file, so a file can turn them off
// for the ones after it; the user's files aren't read under PRIVILEGED.
// Stops early when a file exits the shell.
// Under sh or ksh emulation the files are zsh's run_init_scripts's
// (SYSCONFDIR/profile, ~/.profile, $ENV, SYSCONFDIR/suid_profile).  True
// when $ENV failed to expand, an error still pending for the command.
bool run_startup_files(Executor& ex, const StartupConfig& cfg);

// A login shell's logout files: $ZDOTDIR/.zlogout (with zsh_compat) and
// $ZDOTDIR/.jfsh_logout, then ZSHDIR/zlogout (with zsh_compat) and
// SYSCONFDIR/jfsh_logout.
void run_logout_files(Executor& ex, const StartupConfig& cfg);

// Calls the function `name`, then each function named in the array
// `${name}_functions`, with `args` as their positional parameters.  $? and
// $pipestatus are kept.  Returns whether any function was called.
bool run_hook(Executor& ex, strv name, const vec<str>& args = {});

// zshaddhistory and $zshaddhistory_functions with $1 the line read, its
// newline included, before it goes into the history.  Returns the first
// status that isn't 0: 1 (or another) keeps the line only until the next
// one, 2 keeps it in memory but out of the history file.  A hard error in
// it (`${x?}`) leaves ctx.hard_error set: the line is then dropped.
int add_history_hook(Executor& ex, const str& line);

// Before each primary prompt: precmd, then periodic if $PERIOD seconds have
// passed, then the `sched` events that are due, then the mail files when
// $MAILCHECK seconds have passed.
void before_prompt(Executor& ex, s::time_t now);

// Before a command line runs: preexec with $1 the line as read (after
// history expansion), $2 the parsed line on one line, $3 the parsed line
// in full, as zsh's loop passes them.
void before_exec(Executor& ex, const str& line, const CompiledProgram& prog);

// Runs the `sched` events due at `now`, earliest first, `before` called
// with each before it runs (the line editor puts its line aside for a -o
// one).
void run_sched(Executor& ex, s::time_t now, const func<void(const SchedEvent&)>& before = {});

// Checks $mailpath (or $MAILPATH, or $MAIL) and reports files that changed
// since the last check, on stderr.
void check_mail(Executor& ex, s::time_t now);

// The history settings as the options and $HISTSIZE, $SAVEHIST,
// $HISTFILE and $histchars have them now.  Unset, $HISTSIZE is 30 and
// $SAVEHIST 0, zsh's defaults.
HistOptions history_options(const ExecContext& ctx);

}  // namespace jfsh

#endif  // JFSH_EXEC_LOOP_H
