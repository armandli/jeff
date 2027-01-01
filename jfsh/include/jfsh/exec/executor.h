#ifndef JFSH_EXEC_EXECUTOR_H
#define JFSH_EXEC_EXECUTOR_H
// jfsh/exec/executor.h — shell executor.
//
// Mirrors zsh's exec.c hierarchy:
//   execlist() → execpline() → execpline2() → execcmd() → execsimple()
// plus subshell, function call, and async execution paths.

#include <cstdint>
#include <ctime>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <jfsh/core/alias_table.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/jobs.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/signals.h>
#include <jfsh/core/types.h>
#include <jfsh/core/wordcode.h>
#include <jfsh/glob/glob.h>
#include <jfsh/modules/module.h>
#include <jfsh/prompt/prompt.h>

namespace jfsh {

enum ExecFlags : s::uint32_t {
  EF_NONE    = 0,
  EF_ASYNC   = 1 << 0,  // run as background job
  EF_NOPRINT = 1 << 1,  // don't print job info (used internally)
  EF_DASH    = 1 << 2,  // - prefix: login shell argv[0]
  EF_NOFORK  = 1 << 3,  // exec instead of fork (last cmd in subshell)
  // The last stage of a pipeline, run from the shell: a command that forks
  // joins the pipeline's job, and exec_pline waits for it.
  EF_PIPELAST = 1 << 5,
  // A pipeline stage's own redirections: fd 1 already goes to the pipe,
  // so under MULTIOS a `>file` adds to it (EF_STAGEOUT); `|&` adds a
  // `2>&1` after them (EF_STAGEERR); fd 0 already comes from the pipe,
  // so a `<file` adds to it (EF_STAGEIN).
  EF_STAGEOUT = 1 << 6,
  EF_STAGEERR = 1 << 7,
  EF_STAGEIN  = 1 << 11,
  // With EF_ASYNC: `&|` / `&!`, not made a job.
  EF_DISOWN   = 1 << 8,
  // The sublist a background job's child runs: its own failure doesn't
  // set off ZERR or ERR_EXIT (only exec_sublist reads it).
  EF_NOERRCHECK = 1 << 9,
  // The command (or list) is the last thing the shell or subshell running
  // it does (zsh's last1 == 1 and execlist's `exiting`): an external
  // command or a subshell then runs in place of the shell when no trap is
  // set, and a `{ }`, if, case, for or `always` passes it on to the list
  // that runs last.
  EF_EXITING  = 1 << 10,
  // The redirections made are those a function was defined with (see
  // Executor::Caller).
  EF_FUNCREDIRS = 1 << 12,
};

struct Executor;
struct HistoryManager;
struct Zle;
struct StringInputSource;
struct CompletionEngine;
struct CompState;

// A `sched` event: a command to run before the first prompt at or after
// `when`.
struct SchedEvent {
  s::time_t when      = 0;
  str       cmd{};
  bool      trash_zle = false;   // -o: the line editor's line put aside first
};

// What the interactive loop remembers between prompts (M8).
struct LoopState {
  vec<SchedEvent> sched{};            // sorted by `when`
  s::time_t       last_periodic  = 0; // when `periodic` last ran
  s::time_t       last_mailcheck = 0; // when the mail files were last checked
  // Saves the interactive shell's history, before `exec` replaces it.
  func<void()>    save_history{};
  // What zsh's zexit does before the EXIT trap (the history saved, a login
  // shell's logout files), once: for zexit inside a function (a hangup),
  // whose EXIT trap runs there.
  func<void()>    zexit_prelude{};
  // What zshexit sees in $? when it isn't the exit status: the status the
  // shell was leaving with when zexit ran a function's EXIT trap, which may
  // have called `exit` (zsh's dotrap puts lastval back); -1 otherwise.
  int             zshexit_status = -1;
  // $? for the logout files when a signal made the shell leave: the status
  // when it came (zsh's zexit from the handler); -1 otherwise.
  int             logout_status = -1;
  // The shell leaves through zsh's realexit, not zexit: -t ended the
  // script or standard input, or ERR_EXIT (or ERR_RETURN at the top) did
  // (only the EXIT trap of the scope running then runs), an `exec` failed
  // or a fatal POSIX_BUILTINS error came (zsh's _exit and exit(1): neither
  // runs).  No zshexit hook, no logout files and no history saved (an
  // `exec` saved it first).
  bool            real_exit = false;
  // zshexit doesn't run: a TRAPEXIT function ended with `return N` (zsh's
  // errflag stays set), the EXIT trap zexit ran inside a function did
  // `${x?}`, or an `exit` in a function that a -c string's EXIT trap called
  // leaves by realexit.
  bool            zshexit_off = false;
  // A trap's `exit` came while the line editor was reading (zsh's zexit
  // from the signal handler): the history is saved and the EXIT trap
  // runs, but no logout files and no zshexit hook.
  bool            exit_in_editor = false;
  // zsh's stopmsg: CHECK_JOBS warned (or `jobs` ran), so an exit goes
  // ahead until two command lines have started (exit_refused sets 2, the
  // REPL takes one off as each line starts).
  s::uint8_t      stop_msg = 0;
  // The shell is leaving (zsh's shell_exiting -1): the logout files, the
  // EXIT trap and zshexit run, and an `exit` there isn't checked.  finish
  // clears it around the EXIT trap of a -c string that ran off its end
  // (zsh runs that one before zexit).
  bool            shell_exiting = false;
  // An `exit` in a function is unwinding it (zsh's exit_pending, which
  // stays set): what its `always` blocks and EXIT traps run.
  bool            exit_pending = false;
};

// Where modules hook into the running shell (M11).  Each hook is tagged
// with the module that added it so unloading the module drops it.
struct ShellHooks {
  // Around every shell-function call (zsh/zprof): the function's name and
  // true on entry, false on return.
  vec<s::pair<str, func<void(const str& name, bool entering)>>> function;
  // Before each interactive prompt, after precmd/periodic (zsh/watch).
  vec<s::pair<str, func<void()>>> before_prompt;

  void remove(strv owner) {
    auto drop = [&](auto& v) {
      s::erase_if(v, [&](const auto& e) { return e.first == owner; });
    };
    drop(function);
    drop(before_prompt);
  }
};

// fc -p's saved parameters (zsh's struct histsave).
struct HistStackParams {
  opt<str> histfile, histsize, savehist;
  // The line running's number in the history below (not in the pushed one).
  s::uint32_t hist_line = 0;
};

// A function marked with `autoload`, not loaded yet.
struct AutoloadMark {
  // An autoload marked inside a sticky emulation keeps it for the function
  // it loads (zsh's shfunc_set_sticky).
  sptr<const StickyEmulation> sticky{};
  str flags;   // zsh's "UtTkzc" letters, in that order
  // `autoload +X` couldn't load it: a call runs nothing, status 0 (zsh's
  // eval_autoload left dummy_eprog as its body), and it stays marked.
  bool failed = false;
};

struct Assignment;

// zsh's default limit on nested function calls, $FUNCNEST's value to start
// with, and used when it is unset.
inline constexpr s::int64_t DEFAULT_FUNC_NEST = 700;

struct ExecContext {
  // A coprocess sees the end of its input once its shell is gone, also one
  // that ends without exiting (an in-process shell of the tests).
  ~ExecContext() { close_coproc(); }

  // Clears trap_failed and trap_status (below); wherever `aborting` is
  // cleared.
  void end_trap_abort() noexcept {
    trap_failed  = trap_returning = trap_exit_failed = trap_rebroken = false;
    trap_status  = s::nullopt;
    lookup_error = false;
  }

  // Closes the coprocess's pipes: a new coprocess, or `read -p` at the end
  // of its output.
  void close_coproc() noexcept {
    if (coproc_in >= 0) ::close(coproc_in);
    if (coproc_out >= 0) ::close(coproc_out);
    coproc_in = coproc_out = -1;
  }
  // `fd` was closed: no longer one of the coprocess's (zsh's zclose).
  void coproc_fd_closed(int fd) noexcept {
    if (fd == coproc_in) coproc_in = -1;
    if (fd == coproc_out) coproc_out = -1;
  }

  // The failed autoload's zerr: the line ends (zsh's ERRFLAG_ERROR).
  void raise_lookup_error() noexcept { aborting = abort_line = lookup_error = true; }
  // Whether the line is ending for that error.
  bool lookup_failing() const noexcept { return aborting and lookup_error; }
  // An assignment that failed: its message, when it has one, and the end
  // of the command line (with `line` the line being edited's too), but
  // for a failure zsh only warns of (ErrorKind::Warning: a named
  // reference's).
  void assign_failed(const ShellError& e, bool line = false);

  // Takes it back where zsh clears errflag: `(( ))`, `let`, a subscript, a
  // forked command's own expansions.  True when there was one.
  bool take_lookup_error() noexcept {
    if (not lookup_failing()) return false;
    aborting = abort_line = lookup_error = false;
    return true;
  }

  ParamTable&    params;
  OptionState&   opts;
  JobTable&      jobs;
  SignalManager& signals;

  int  last_exit   = 0;     // $?
  Pid  last_bg_pid = -1;    // $!
  // The coprocess's pipes (zsh's coprocin and coprocout): the shell reads
  // its output from coproc_in and writes its input to coproc_out; -1 with
  // none.  Close-on-exec, kept by the shell's forked children.
  int  coproc_in   = -1;
  int  coproc_out  = -1;
  // The last :s modifier's sides (zsh's hsubl and hsubr), for :& and an
  // empty left side; the right one with its quoting resolved and `\`
  // kept before `&` and `\`, each character marked active or not.
  opt<str>  hsubl{};
  opt<str>  hsubr{};
  vec<bool> hsubr_active{};
  int  break_level = 0;     // loops still to leave after `break N`/`continue N`
  bool continuing  = false; // … and the last of them goes on (`continue`)
  bool prog_sh_glob = false;  // the running program's sh_glob
  int  loop_depth  = 0;     // loops being run, functions included
  int  func_depth  = 0;     // function calls being run (FUNCNEST)
  int  fork_func_depth = 0; // … when this subshell was forked (zsh's forklevel)
  bool returning   = false;
  int  return_val  = 0;
  bool exiting     = false;
  int  exit_val    = 0;
  // The exit leaves at once, without unwinding through `always` blocks:
  // `exit` outside a function, and ERR_EXIT (zsh's zexit).
  bool exit_now    = false;
  bool exit_exempt = false;   // … and it left a condition (see end_exempt)
  // Ctrl-C under job control, or a TRAPxxx function that failed: unwind
  // the command line.  An interactive shell goes back to the prompt, any
  // other shell exits.
  bool aborting    = false;
  // A failed expansion (`${x?}`) set `aborting`: in a widget function it
  // throws away the line being edited too.
  bool abort_line  = false;
  // `aborting` came from zsh's zerr in getparamnode: an autoloaded
  // parameter its module didn't define.  Unlike jfsh's other errors it
  // leaves $? alone (zerr doesn't set lastval), so each construct gives
  // zsh's status for it, and some take it back as zsh clears errflag
  // there (see raise_lookup_error and take_lookup_error).
  bool lookup_error = false;
  // ttyctl -f / -u: the terminal's settings frozen (jfsh's editor sets the
  // terminal up for each line itself, so only ttyctl reads it).
  bool tty_frozen   = false;
  // AUTO_CD found the directory it runs `cd` on through $cdpath or
  // CDABLE_VARS: that cd prints where it went (zsh's doprintdir -1).
  bool autocd_prints = false;
  // Set by `${x?}`, zsh's ERRFLAG_HARD: unlike other errors it ends more
  // than an `eval` (builtin_eval clears it before running and reads it).
  bool hard_error  = false;
  // Only ERRFLAG_HARD is left of that error: a sourced file ended in it
  // (zsh's source() clears ERRFLAG_ERROR).  It still ends the command line,
  // but not past an `always` block (zsh's exectry keeps only the error).
  bool hard_only   = false;
  // Set with `aborting` by an interrupt (Ctrl-C, a signal trap that
  // failed), as opposed to an error.  Cleared by its two readers before
  // they run their code: `source`, which ends the file on an error but goes
  // on unwinding on an interrupt, and `always` ($TRY_BLOCK_INTERRUPT).
  bool interrupt   = false;
  // Set with `aborting` when a job stopped inside a command the shell ran
  // and a forked shell took the rest (fork_rest): a stop, not an error, so
  // the loops around keep the job's status.  Cleared at the prompt.
  bool line_suspended = false;
  // $TRY_BLOCK_ERROR and $TRY_BLOCK_INTERRUPT: whether the `{ … }` of the
  // `always` block being run ended in an error (or an interrupt); -1
  // outside one.
  s::int64_t try_error     = -1;
  s::int64_t try_interrupt = -1;
  bool hangup      = false; // SIGHUP reached an interactive shell
  // The shell exits for a signal (SIGHUP, $TMOUT): zsh's ZEXIT_SIGNAL,
  // whose history write appends without rewriting the file.
  bool signal_exit = false;
  // Ctrl-C ended the command line: the terminal echoed ^C without a
  // newline, which the REPL then prints before the prompt.
  bool intr_echoed = false;
  // A TRAPxxx that ended with `return N`, N non-zero, ended the line (zsh's
  // trapreturn): `trap_failed` for any signal but SIGINT and SIGQUIT, which
  // zsh counts as an interrupt rather than an error.  Cleared with
  // `aborting` where the line ends.
  bool trap_failed = false;
  // That abort hasn't reached the end of a function yet: zsh's retflag,
  // which the function returned from clears, errflag staying set.
  bool trap_returning = false;
  // A `break` or `continue` in an always block has taken the place of that
  // trap's (zsh's breaks = loops): a loop it no longer leaves ends in the
  // error.
  bool trap_rebroken = false;
  // It was a function's TRAPEXIT that did.  The shell's or a subshell's own
  // EXIT trap still runs if that ends it, where zsh drops it (errflag).
  bool trap_exit_failed = false;
  // N while that abort is in effect (it may be negative): what dotrapargs
  // leaves in lastval, which the commands around then keep.
  opt<int> trap_status = s::nullopt;
  // The function depth the last `return` builtin ran at (zsh's
  // trap_return tells a trap's forced return from ERR_RETURN's and from a
  // nested function's or file's).  -1 when none has in the trap running;
  // see Executor::call_trap_function and run_trap_string.
  int  return_depth = -1;
  // With `returning`: a return that at the top of a script ends just the
  // current line (the trap's return an `eval` keeps, zsh's retflag).
  bool return_line = false;
  // A `return` ran that forces a trap's command to return from what the
  // trap interrupted (zsh's TRAP_STATE_FORCE_RETURN): not a bare one
  // under POSIX_TRAPS, nor ERR_RETURN, which end just the trap.  Cleared
  // before each trap's command.
  bool return_forced = false;
  // The builtin running took a signal itself: `kill` sent one to the
  // shell, or `wait` was cut short by one.
  bool signal_in_builtin = false;
  // Output that couldn't be written to stdout (print's write, or what
  // stdio held after a builtin): its errno, told of after each builtin
  // not given its own fd 1 while fd 1 is what failed (still closed, or
  // the same file), as zsh's execcmd_exec checks ferror(stdout), the
  // output left in its buffer failing again at each flush.
  struct StdoutError {
    int        err = 0;
    s::int64_t dev = -1;   // fd 1's file when it failed; -1: closed
    s::int64_t ino = -1;
  } stdout_error{};
  void note_stdout_error(int err);
  // Whether fd 1 is still the one the noted error came from.
  bool stdout_still_failing() const;
  // Under job control, the process group of a pipeline whose last stage
  // runs in the shell: it keeps the terminal while that stage runs, so a
  // foreground job started there gives the terminal back to it.
  Pid  pipeline_pgid = 0;
  int  pipeline_jid  = 0;   // … and the job of its forked stages
  // ERR_EXIT, ERR_RETURN and ZERR are off while this is positive: in the
  // conditions of if/while/until, after `!`, and in all but the last
  // pipeline of a && / || chain.
  int  noerrexit   = 0;
  // The same for ERR_RETURN, but counted per function: a function called
  // from a condition still returns on a failure inside it (zsh 5.9).
  int  noerrreturn = 0;
  bool err_reported = false; // ZERR already ran for the status in hand
  // While the startup files run: no ZERR and no ERR_EXIT, and ERR_RETURN
  // only inside a function (zsh's run_init_scripts sets noerrexit).
  bool in_startup   = false;
  // The parameters only a shell started in zsh's emulation has (zsh's
  // special_params after its sh ones): $argv, $ARGC, $status, $pipestatus,
  // $HISTCHARS, $prompt and $PROMPT…, $MANPATH, and the arrays tied to
  // $PATH, $FPATH, $CDPATH, …; an `sh` or `ksh` has those as plain colon
  // lists.  Set by main() before the parameters are made.
  bool zsh_params  = true;
  // That job is one inside a command the shell runs itself, not timed
  // (zsh's STAT_NOPRINT): CHECK_JOBS doesn't count it.
  bool waiting_noprint = false;
  int  waiting_jid = 0;    // the job wait_foreground_job waits for

  HashTable<ProgRef> functions{};  // shell functions: name → body
  // Where each function was defined: the script or sourced file, or the
  // shell's name ($0) for one typed in (`whence -v`).
  HashTable<str>     function_files{};
  // `autoload name`: loaded from $fpath when first called; name → the
  // flags it was marked with and the sticky emulation it was marked in.
  HashTable<AutoloadMark> autoloads{};
  // $ZSH_EVAL_CONTEXT: what runs the code being run, outermost first
  // (zsh's execode contexts: toplevel, cmdarg, shfunc, eval, file, trap,
  // cmdsubst, …).
  vec<strv> eval_context{"toplevel"};
  // zsh's cmdstack while code runs (%_ in PS4): CmdState bytes, innermost
  // last; a function, or a file sourced, starts with none.
  str cmdstack{};
  // The sticky emulation in effect (zsh's `sticky`): inside `emulate … -c`
  // and the functions defined there; null elsewhere.
  sptr<const StickyEmulation> sticky{};
  // `disable name`, `disable -f name`: skipped when commands are looked up.
  uset<str>          disabled_builtins{};
  uset<str>          disabled_functions{};
  AliasTable         aliases = default_aliases();
  vec<str>           dirstack{};   // pushd/popd, without $PWD ($dirstack)
  // zsh's own previous directory (its oldpwd), which `~-` and `cd -` read:
  // the starting one, then the one each change of directory left.  $OLDPWD
  // is only set from it.
  str                oldpwd{};
  // In a subshell of a shell with MONITOR and without POSIX_JOBS, that
  // shell's jobs as they were at the fork, for `jobs` to list (zsh's
  // oldjobtab); empty otherwise.
  JobTable           parent_jobs{};
  // In such a subshell zsh's oldjobtab is set, also when it is empty (the
  // pipeline that forked it had a slot): `wait %N` and `disown` refuse.
  bool               jobs_copied = false;
  int                source_depth = 0;   // `.`/`source` files being read
  // `disable -p`: the pattern characters turned off (glob.h).
  s::uint32_t        pattern_disables = 0;
  str                source_name{};      // the file being read, if any
  // What %N names (zsh's scriptname): the function or sourced file being
  // run, `jfsh` for a -c string; empty for $0.
  str                script_name{};
  // Loadable and compiled-in modules (M10): their builtins, conditions,
  // math functions (`modules.math_funcs()` feeds the arithmetic evaluator)
  // and parameters, and the autoload marks that bring them in.
  ModuleManager      modules{};

  // The executor running this context, set by its constructor, for the
  // builtins that run code (eval, source, command, …).
  Executor*       executor = nullptr;
  // The interactive shell's history, for fc/history/r; null without one.
  HistoryManager* history  = nullptr;
  // What fc -p saved of $HISTFILE, $HISTSIZE and $SAVEHIST, one per
  // pushed history.
  vec<HistStackParams> hist_stack_params{};
  // Resource limits `limit` and `unlimit` set without -s: {soft, hard} by
  // resource, for the commands the shell starts (zsh's limits[] where they
  // differ from current_limits[]).
  umap<int, s::pair<s::uint64_t, s::uint64_t>> child_limits{};
  // The line editor's keymaps, widgets and completion (bindkey, zle,
  // vared, compdef); the Executor makes one when none is given.
  Zle*            zle      = nullptr;
  // While a compctl -K or -y function runs (zsh's incompctlfunc): what
  // `read -c` and `read -l` give, the command's words and the line.
  struct CompctlLine {
    vec<str>  words;      // clwords
    str       line;       // the editor's line
    int       word   = 0;   // clwpos: the index of the word at the cursor
    int       cursor = 0;   // where the cursor is in the line
  };
  opt<CompctlLine> compctl_line{};
  // While typeset and its variants run: the array values (`name=(…)`) of
  // their words, each with its word's place counted from the end (1 for
  // the last).  Typeset assigns one as it declares its word's name (it is
  // `typeset_array` meanwhile), or as `typeset -T` ties it; none is
  // assigned otherwise (after a bad option, with -p, -f or -m).
  struct TypesetArray {
    const Assignment* value = nullptr;
    s::size_t         tail  = 0;
  };
  vec<TypesetArray> typeset_arrays{};
  // The descriptors `zsystem flock` holds locks on that are closed on exec
  // (zsh's FDT_FLOCK, counted in fdtable_flocks): while there are any the
  // last command doesn't run in place of the shell, which would let them
  // go.  A redirection that closes one takes it out (zsh's zclose).
  vec<int> flock_fds{};
  TypesetArray*     typeset_array = nullptr;

  vec<str> positional{};    // $1 … $N, also $@ $* $argv
  str      underscore{};    // $_: the last word of the command before
  str      arg0 = "jfsh";   // $0
  Pid      shell_pid = ::getpid();  // $$, unchanged in subshells

  ShellHooks  hooks{};         // module hooks (zsh/zprof, zsh/watch)

  vec<int>    pipestatus{};    // $pipestatus: each stage of the last pipeline
  // $funcstack and $functrace: the functions (and eval, sourced files)
  // being run, outermost first, each with where it was called from
  // (`caller`, the caller's name and line) and the file and line the code
  // comes from ($funcsourcetrace, zsh's filename and flineno).
  struct Frame {
    enum Kind : s::uint8_t { Function, Eval, Source };
    str         name, caller, file;
    s::uint32_t line  = 0;   // the line in the caller
    s::uint32_t fline = 0;
    Kind        kind  = Function;
  };
  vec<Frame>  funcstack{};
  // getopts: $OPTIND, the place in the option word being read, $OPTARG.
  // A function starts its own count unless POSIX_BUILTINS is set.
  s::int64_t  optind  = 1;
  s::size_t   optcind = 0;
  // $ZSH_SUBSHELL: how many subshells deep this process is.
  s::int64_t  zsh_subshell = 0;
  str         optarg{};
  s::uint32_t lineno = 0;      // $LINENO: line of the command being run
  // The number the interactive loop gave the line being run when it put
  // it in the history before running it (zsh's curline), 0 for none.
  s::uint32_t hist_line = 0;
  LoopState   loop{};
};

// The body `functions` and `whence` show for an autoload function not yet
// loaded, as zsh's: `builtin autoload -X` and the flags it was marked
// with and the directory it was named in (just U and t for $functions,
// `full` false).
inline str autoload_stub_body(const ExecContext& ctx, const str& name, bool full = true) {
  str flags;
  if (auto f = ctx.autoloads.find(name); f != ctx.autoloads.end()) flags = f->second.flags;
  if (not full) {
    s::erase_if(flags, [](char c) { return c != 'U' and c != 't'; });
    return "builtin autoload -X" + flags;
  }
  // The directory it was named in (`autoload /dir/name`, zsh's PM_LOADDIR).
  str dir;
  if (auto p = ctx.function_files.find(name); p != ctx.function_files.end())
    dir = " " + p->second.substr(0, p->second.rfind('/'));
  return "builtin autoload -X" + flags + dir;
}

// Adds `what` to $ZSH_EVAL_CONTEXT while it lasts.
struct EvalContextScope {
  EvalContextScope(ExecContext& c, strv what) : ctx(c) { ctx.eval_context.push_back(what); }
  ~EvalContextScope() { ctx.eval_context.pop_back(); }
  EvalContextScope(const EvalContextScope&) = delete;
  EvalContextScope& operator=(const EvalContextScope&) = delete;
  ExecContext& ctx;
};

// Makes `name` what messages and %N name (zsh's scriptname) while it
// lives: `(eval)` for an eval under EVAL_LINENO.
struct ScriptNameScope {
  ScriptNameScope(ExecContext& c, str name)
      : ctx(c), saved(s::exchange(c.script_name, s::move(name))) {}
  ~ScriptNameScope() { ctx.script_name = s::move(saved); }
  ScriptNameScope(const ScriptNameScope&) = delete;
  ScriptNameScope& operator=(const ScriptNameScope&) = delete;
  ExecContext& ctx;
  str          saved;
};

// Pushes a $funcstack frame for `name` while it lives.
struct FuncFrame {
  using Frame = ExecContext::Frame;
  // A function's frame says where it was defined: `file` and `fline`; an
  // eval's is worked out from the frame it runs in.
  FuncFrame(ExecContext& c, str name, Frame::Kind kind = Frame::Function, str file = {},
            s::uint32_t fline = 0);
  ~FuncFrame() { ctx.funcstack.pop_back(); }
  FuncFrame(const FuncFrame&) = delete;
  FuncFrame& operator=(const FuncFrame&) = delete;
  ExecContext& ctx;
};

// Gives `ctx.params` the parameters whose values the shell computes:
// $SECONDS, $RANDOM, $LINENO, $HISTCMD, $status, $pipestatus, $PPID,
// $EPOCHSECONDS and $EPOCHREALTIME.  The Executor constructor calls it.
void install_special_params(ExecContext& ctx);

// How much of a subscript as written its flags take (`(rb:2:)` in
// `(rb:2:)pat`): 0 when it has none, or when they are malformed (the whole
// is then the key).
s::size_t written_flags_length(strv sub);

struct Assignment;

// Records on `a` the shape of its subscript as written (flags, a top-level
// comma, flags on the second bound, `@`/`*`); returns the flags' length.
s::size_t note_written_subscript(Assignment& a, strv written);

// Whether zsh's getarg parses a bound written so (its needtok): one with a
// special character (SPECCHARS).  That forgets an earlier bound's error.
bool parsed_bound(strv text) noexcept;

struct Expander;

// Splits `name[sub]` in a.name into the name and its expanded subscript
// (one bad_subscript doesn't take: the callers ask first).
// `index`: a plain assignment's, whose subscript zsh's getarg reads as
// double-quoted text (see Expander::subscript).
// `word`: a typeset argument's.
Result<void> expand_subscript(Expander& ex, Assignment& a, bool index = false,
                              bool word = false);

// Whether `name[sub]` names no parameter: zsh's parse_subscript takes
// neither an empty subscript nor one with unbalanced parentheses.
bool bad_subscript(strv name);

// A `name=value` (or `name+=value`, `name=(…)`) word in front of a simple
// command.  For an array assignment `value` holds the source between the
// parentheses until expansion fills `elements`.
struct Assignment {
  str      name;
  str      value;
  vec<str> elements;
  // The `[key]=value` elements among them (Expander::array_elements).
  vec<KeyedWord> keyed;
  // `name[sub]=value`: the subscript, expanded, once `name` has been split
  // off it.
  opt<str> subscript;
  // An argument of typeset: how many of its other words come before it.
  s::size_t position = 0;
  // Where the comma is in `subscript`, once its bounds were expanded apart
  // (a value in the first may have one); 0 when that isn't known.
  s::size_t subscript_at = 0;
  // The subscript as written has a top-level comma (`a[2,3]=x`), as
  // opposed to one that came from an expansion (`i=2,3; a[$i]=x`).
  bool     subscript_comma = false;
  // ... and another after it (`a[1,(r)x,2]=y`).
  bool     subscript_commas = false;
  // The subscript as written is `@` or `*`, the whole parameter (`h[$k]=x`
  // with k=@ is the key `@`).
  bool     subscript_whole = false;
  // The subscript as written starts with flags (`h[(e)k]=x`), kept as
  // written in `subscript`, as opposed to text from an expansion (`h[$k]=x`,
  // `h[($k)x]=x`); and its second bound does (`a[2,(i)z]=x`).
  bool     subscript_flags = false;
  bool     subscript_hi_flags = false;
  // Its bounds as written, after their flags, have a character special to
  // zsh's lexer (`a[$i,(r)b*]=x`): getarg parses such a one, which forgets
  // an arithmetic error told before it.
  bool     subscript_special = false;
  bool     subscript_hi_special = false;
  bool     subscript_key_special = false;   // ... all of it, an association's key
  // `unset "name[sub]"`: a subscript that is an error assigns nothing.
  bool     unset = false;
  bool     append = false;   // `name+=value`
  bool     array  = false;   // `name=(…)`
  // GLOB_ASSIGN globbed the value: the parameter is made anew.
  bool     glob_assigned = false;
};

// `name=(…)` with assignment `a`'s elements (`+=` with `a.append`), as
// ParamTable::set_array; with `[key]=value` elements (zsh's
// ASSPM_KEY_VALUE) an association takes each pair, `[key]+=value` adding
// to the key's value, and any other parameter becomes an array with each
// value at its index (counted from there on by the other words), the
// elements left out empty.
Result<void> set_array_value(ExecContext& ctx, strv name, const Assignment& a);
// Whether `name` is one of zsh's scalar (or integer) specials that jfsh
// keeps as a plain parameter, as the parameter it finds counts
// (zsh_special_param: not a local made plain): zsh refuses an array for
// it, which jfsh's table doesn't know.
bool refuses_array(ExecContext& ctx, strv name);

// A single redirection decoded from the bytecode.  `fd == -1` means the
// user did not write an explicit fd prefix; the executor picks the default
// for `type` (0 for the operators that read, 1 for the rest).
struct Redirection {
  RedirType type    = REDIR_READ;
  int       fd      = -1;
  str       target{};
  str       varid{};           // `{name}>file`: the fd is new, put in $name
  bool      literal = false;   // here-doc with a quoted delimiter
  // After a `{name}` redirection: expanded as it is applied, to see $name.
  bool      expand_late = false;
  str       shown{};           // what an error calls an empty target
};

// RAII guard that restores a set of fds when it goes out of scope.
// Used around in-process builtins and shell functions so their redirections
// do not leak into the next command.
struct SavedFds {
  SavedFds() = default;
  SavedFds(const SavedFds&)            = delete;
  SavedFds& operator=(const SavedFds&) = delete;
  ~SavedFds() {
    if (permanent) leave();
    else           restore();
  }

  // Duplicate `dst` into a new high fd (CLOEXEC) if not already saved, so
  // the destructor can restore it with dup2.  If `dst` was closed, records
  // that fact, and restore closes it again.
  // False (errno set) when dst is open but can't be copied: the caller
  // then leaves dst alone.  In a forked child whose command is its last
  // (`permanent`) nothing is copied, as zsh's forked child saves nothing:
  // dst is only noted, for restore to close.
  bool save(int dst);
  // dst was closed, and the fd opened for it took its number: restore
  // closes it again.
  void mark_closed(int dst) {
    for (const auto& e : entries) if (e.dst == dst) return;
    entries.push_back({dst, -1});
  }
  // Puts the fds back (closes them, `permanent`), then waits for the
  // MULTIOS tees and process substitutions, which see the end of their
  // input once the fds writing to them are closed.  Not for one whose pipe
  // the shell itself still has (`{ exec 5>&1; … } >a >b`), which would wait
  // for ever: a forked child does that as it ends (wait_helpers).
  void restore() noexcept;
  // `permanent`: leaves that to the end of the forked child, whose EXIT trap and
  // zshexit write to the redirections still (exit_child).
  void leave() noexcept;
  // Keeps the redirections: forgets the saved fds instead of restoring them
  // (`exec >file`); the tees go on running.
  void commit() noexcept;

  struct Entry { int dst; int backup; };
  vec<Entry> entries;
  // MULTIOS helpers and `>(…)`/`<(…)` processes forked for these
  // redirections, each with the pipe the command has of it (fstat's).
  struct Helper { ino_t ino; dev_t dev; Pid pid; };
  void add_helper(Pid pid, int pipe);
  vec<Helper> tees;
  s::size_t late_before = 0;   // how many were put off before these started
  bool permanent = false;
};

// The file of an autoload, `path`, with a relative directory made
// absolute and its symbolic links resolved (zsh's dircache_set).
str absolute_function_file(const str& path);

// A function's file found along $fpath (zsh's getfpfunc): the program read
// from a .zwc file or parsed from the file, the file's path, and the style
// a .zwc file recorded for it (ZwcProgram::ksh: 2 ksh, 0 zsh, 1 neither).
struct FpathFunction {
  ProgRef prog;
  str     path;
  int     ksh = 1;
};

// The argv[0] a program gets for the command name `cmd` (zsh's execute):
// `exec -a`'s or $ARGV0's (Executor::program_name), else with a `-` before
// it under `-` or `exec -l`.
struct ProgramName {
  opt<str> value;
  bool     dash = false;

  bool renames() const noexcept { return value or dash; }
  str  argv0(const str& cmd) const { return value ? *value : dash ? "-" + cmd : cmd; }
};

// What Executor::scope_exit_trap's EXIT trap left.
struct ScopeExit {
  int  status  = 0;       // the status to leave with
  bool exited  = false;   // the trap called `exit`
  bool stopped = false;   // a `return` or `${x?}` in the trap
};

struct Executor {
  explicit Executor(ExecContext& ctx);
  ~Executor();

  // `exiting`: the shell (or a forked child) is done once it has run (a
  // -c string, `$(…)`, `<(…)`), so its last command may run in its place
  // (EF_EXITING).
  int exec(const CompiledProgram& prog, bool exiting = false);
  // Parses and runs `src`.  By default the whole text is parsed first, as
  // for `-c` and `eval`; `by_line` parses and runs one line at a time, as
  // for scripts and sourced files, so an alias defined on one line is
  // used on the next; `first_line` numbers its first line ($LINENO).
  // `shell_input`: the lines an interactive shell reads as its commands
  // (zsh's SHIN_STDIN), where a `#` starts a comment only with
  // INTERACTIVE_COMMENTS; in all other text (scripts, sourced files,
  // eval, -c) it always does.
  int exec_string(strv src, bool by_line = false, int first_line = 1, bool shell_input = false,
                  bool exiting = false);
  // The same, its commands leaving $LINENO as it is (zsh's ineval: an
  // eval without EVAL_LINENO), unless a function they call sets it.
  int exec_string_same_line(strv src);
  // An fd the user opened through a builtin (sysopen, zsh's FDT_EXTERNAL):
  // not one of the shell's, so `exec {fd}<&-` may close it.
  static void note_user_fd(int fd);
  // The fds zsh keeps for itself, kept by jfsh too so that `{fd}>file`
  // numbers as zsh's: its terminal (SHTTY) and the input it reads (SHIN:
  // a script, a sourced file, /dev/null for -c).  keep_shell_input moves
  // `fd` to a close-on-exec fd above 9 that `>&N` and `{fd}>&-` refuse and
  // returns it (-1 when it can't; errno kept), open_shell_input does so
  // for `path` opened read-only, close_shell_input closes it;
  // keep_shell_fd marks an fd already open so.
  static int  keep_shell_input(int fd);
  static int  open_shell_input(const char* path);
  static void close_shell_input(int fd);
  static void keep_shell_fd(int fd);
  // A `return` ended the outermost string (a script's top level); cleared
  // when read.  Lets a script read from standard input a line at a time
  // stop there.
  bool take_top_return() noexcept { return s::exchange(mTopReturn, false); }
  // Called before each command a script or standard input runs at its top
  // level (exec_string by line, not nested): zsh's loop runs preexec
  // there too.
  void set_top_command_hook(func<void(const CompiledProgram&)> hook) {
    mTopCommandHook = s::move(hook);
  }
  // Parses `src` as exec_string would, without running it.
  Result<ProgRef> parse_string(strv src, int first_line = 1, bool shell_input = false);
  // Before a value's text is expanded (`${(e)v}`, a prompt under PROMPT_SUBST):
  // a `$(…)` in it ends where it does with the aliases there are, while the
  // caller's ValueText lasts.
  void note_aliases_in(strv text);
  // Reads an interactive shell's next command from `in`, whose text is what
  // the editor gave, asking for the lines it needs.  `first_bad`: its first
  // token is an error.
  Result<ProgRef> parse_input(StringInputSource& in, bool& first_bad);
  // Runs the lines of a script; of one that asks for its lines (standard
  // input) only the next command, and the status is $? where it had none.
  int             exec_lines(StringInputSource& in, bool shell_input);
  void            report_parse_error(const ShellError& e);
  // Runs a program parsed by parse_string as exec_string runs its text.
  int exec_parsed(const CompiledProgram& prog, bool exiting = false);
  // In a freshly forked child that runs shell code: signals and traps
  // reset for `kind` (SignalManager::child_reset), the parent's jobs
  // forgotten, $ZSH_SUBSHELL one more (not `again`: a pipeline stage's
  // child reset once more as the subshell it runs).  exit_child ends such
  // a child with status `rc` (or its `exit` / `return` status) after
  // running an EXIT trap it set.  `fake`: the shell itself becomes the
  // `( … )` it runs last (zsh's ESUB_FAKE).
  void enter_child(ChildKind kind, bool again = false, bool fake = false);
  [[noreturn]] void exit_child(int rc);
  // A child forked for one simple command or function definition ran off its
  // end: an EXIT trap it set isn't run (zsh's _realexit).
  void forget_exit_trap() noexcept;
  // The zshexit hooks as zexit runs them, $? there `status`; the shell's
  // exit status, `rc` or what an `exit` in one of them gave.
  int run_zshexit(int rc, int status);
  // `.`/`source`: runs the file at `path` in this shell, with `args` (if
  // any) as the positional parameters meanwhile.  `name` is what errors
  // and $0 call it.  A `startup` file (zsh's source() without bin_dot)
  // leaves $0 alone and is skipped silently when it can't be read; for
  // `.` that gives SOURCE_NOT_FOUND, with errno set.  A `path.zwc` that
  // zcompile made, at least as new as the file, is run instead (zsh's
  // try_source_file), as a whole, in eval context "filecode".
  static constexpr int SOURCE_NOT_FOUND = -1;
  int source_file(const str& path, const vec<str>& args, const str& name,
                  bool startup = false);
  // Defines autoloaded function `name` from the first file of that name
  // in $fpath.  Prints why and returns false when it can't.  A ksh-style
  // file becomes a body that, once run, calls what it defined
  // (CompiledProgram::run_after, zsh's EF_RUN).
  bool load_autoload(const str& name);
  // The body of `name() { … }` when program `prog` is just that definition
  // (an autoloaded function's file, zsh's stripkshdef); null for any other.
  ProgRef definition_body(const CompiledProgram& prog, const str& name) const;
  // What load_autoload finds for `name` (zsh's getfpfunc), with `aliases`
  // expanded in a file it parses.  Nullopt when there is none, or
  // (`failed` set) when the file has a parse error, which is reported.
  // `where`: as a call loads it, in $fpath alone, or only in the directory
  // `autoload /dir/name` named.  `test_only`: whether there is a file,
  // not parsed (its prog null).
  enum class FpathSearch : s::uint8_t { Autoload, Fpath, Named };
  opt<FpathFunction> find_fpath_function(const str& name, bool aliases, bool& failed,
                                         FpathSearch where = FpathSearch::Autoload,
                                         bool test_only = false);
  // Parses the text of a function's file or a file zcompile compiles
  // (zsh's parse_string), aliases expanded when `aliases` and ALIASES.
  Result<ProgRef> parse_file(strv text, bool aliases);
  // load_autoload for a call: under FUNCTION_ARGZERO with $0 the name.
  bool load_autoload_as_call(const str& name);
  // The body of TRAPxxx function `name`, loaded first when it is marked
  // with `autoload` (zsh's dotrap finds the undefined function); null
  // when there is none.
  ProgRef trap_function(const str& name);
  // Runs `args` as an external command, bypassing functions and builtins
  // (`command`), in the shell's current fds.
  int run_command(const vec<str>& args) {
    return run_external(args, {}, {}, EF_NONE);
  }
  // The command hash table (`hash`, `rehash`), checked against $PATH.
  HashTable<str>& command_hash();
  // Fills the command hash with every executable in $PATH; what is hashed
  // already stays.
  void fill_command_hash();
  // The command hash with every command in $PATH, filled when it isn't
  // already ($commands, as zsh's HASH_LIST_ALL).
  HashTable<str>& full_command_hash() {
    auto& hash = command_hash();
    if (not mHashFull or hash.empty()) fill_command_hash();
    return mCmdHash;
  }
  // `typeset_args` are the `name=value` arguments of typeset and its
  // variants: expanded like assignments, then passed on as `name=value`.
  // `simple`: the command is a WC_SUBLIST_SIMPLE sublist of its own (zsh's
  // execsimple), which assignments alone run through.
  int exec_simple(
    vec<str>         args,
    vec<Assignment>  assigns,
    vec<Redirection> redirs,
    ExecFlags flags = EF_NONE,
    vec<Assignment>  typeset_args = {},
    bool simple = false);
  // exec_simple's work; it sets mFakeExec as it calls the builtin or
  // function `exec` named, which exec_simple then ends the shell after.
  // It takes (and may move from) exec_simple's own copies.
  int exec_simple_command(vec<str>& args, vec<Assignment>& assigns, vec<Redirection>& redirs,
                          ExecFlags flags, vec<Assignment>& typeset_args, bool simple);

  // Path to run for a command name: the name itself when it contains `/`,
  // otherwise a $PATH search (cached while HASH_CMDS is set).  Fails with
  // FileNotFound (exit 127) or PermissionDenied (exit 126).
  Result<str> find_command(strv name);
  // The same in the system's default path, `command -p`'s.
  static Result<str> find_default_command(const str& name);

  // $TMOUT in seconds, 0 when unset or not positive.
  long tmout_seconds() const;
  // Acts on signals that arrived since the last call: reaps children into
  // the job table, runs traps, turns an untrapped Ctrl-C into `aborting`
  // and SIGHUP into an exit, and follows SIGWINCH into $COLUMNS/$LINES.
  // Called between commands, and by the REPL at the prompt.
  void handle_signals();
  void run_child_trap();
  // Writes job `id`'s change, if it has one to report, to the terminal.
  void report_job(int id);
  // Writes `text` where zsh's shout goes: the terminal, else stderr.
  void write_tty(strv text);
  // Reports and drops what NO_NOTIFY left for the prompt (zsh's scanjobs).
  void scan_jobs();
  // The prompt's report: every job change, on the terminal; done jobs go.
  // `background`: not the foreground job (one being run or waited for).
  // `editing`: while the line editor runs, where zsh reports no job over
  // $REPORTTIME (should_report_time's zleactive).
  void report_jobs(bool background = false, bool editing = false);
  // Jobs were reaped while the shell waits: their reports, the CHLD trap.
  void children_ended();
  // Foreground job `jid` stopped inside a command the shell runs itself
  // (zsh's pline_level, or `time`): there zsh forks a shell to go on with
  // the rest of that command once the job is done, as one job with it
  // (its superjob).
  bool stops_inside() const noexcept;
  // The pipeline being run is inside another one (zsh's pline_level).
  bool nested_pipeline() const noexcept { return mPlineDepth > 1; }
  // Forks that shell (zsh's execpline): true in the shell, which records
  // it on job `jid`; false in the forked one, which, continued, goes on
  // as a subshell without job control and leaves once the top pipeline is
  // done (exec_pline).  nullopt when the fork failed.
  opt<bool> fork_rest(int jid);
  // A SIGCHLD came while the shell waits for foreground job `fg_jid` (0
  // for a command without one): the other jobs' processes are reaped,
  // and their changes reported (NOTIFY) with the CHLD trap run, at once.
  void background_changed(int fg_jid);
  // The foreground job, a superjob, turned into its shell's job as the
  // wait reaped its own processes (zsh's handle_sub): the CHLD trap runs
  // for its subjob now, the other traps held as by background_changed.
  void subjob_done();
  // What the shell does as a signal wakes a wait for foreground job
  // `fg_jid` (0: a command with no job): the traps that run while it waits
  // (TRAPS_ASYNC, or once a CHLD trap's own wait let them in), then the
  // other jobs' changes (background_changed).
  void while_waiting(int fg_jid);
  // Around each wait for a foreground command: one that ends inside a
  // CHLD trap run during an outer wait lets the traps that trap held in,
  // as zsh's unqueue_traps.  begin holds SIGINT for the wait unless
  // TRAPS_ASYNC or an INT trap (SignalManager::hold_interrupt), and says
  // whether it did, for end to let go.  `from`: when the command was forked
  // (SignalManager::next_arrival), as it may send a signal before the wait.
  bool begin_foreground_wait(s::uint32_t from) noexcept;
  void end_foreground_wait(bool held) noexcept;
  // Runs the trap for `sig` (a real or pseudo-signal), keeping $?.
  void run_trap(int sig);
  // After waiting for a command: drops a signal whose trap is running, as
  // zsh does there (see the definition); with `backlog`, also the arrivals
  // queued before the trap started.
  void drop_trap_signals(bool backlog = true);
  // What an untrapped signal the shell handles itself does: SIGINT ends
  // the command line, SIGHUP the shell.
  void untrapped_signal(int sig);
  // Runs the DEBUG trap with ERR_EXIT off, as zsh does; true when the trap
  // set ERR_EXIT, which skips the command that follows.
  bool run_debug_trap();
  // While the shell runs the last stage of a pipeline under job control,
  // the other stages can't be suspended without it: when one was stopped
  // (Ctrl-Z), says so and continues them, as zsh does.
  void continue_pipeline_stages();
  // For a builtin blocked reading (`read`): called when the signal
  // self-pipe (SignalManager::wake_fd) is readable; handles the signals
  // (traps, reaping, continuing stopped pipeline stages) as between
  // commands.
  void wait_for_input();
  // zsh's zexit from inside what the shell runs (`${x?}` in a shell that
  // isn't interactive, a hangup): the shell leaves at once with `status`.
  // In a function the EXIT trap in force there runs as the function ends
  // (once the error is told), with $? `status`; no other EXIT trap runs.
  // A subshell runs none for `${x?}` (zsh's _exit), but does for a
  // `signal` (zexit).  Once the shell is leaving, none runs.
  void exit_at_once(int status, bool signal = false);
  // zsh's realexit: the shell leaves at once with `status`, without an
  // EXIT trap, zshexit, logout files or saving the history.
  void real_exit(int status);
  // Whether the shell is leaving, so a child that just ends exits with 0,
  // not its last status (zsh's realexit: exit_val, which entersubsh
  // cleared), and only an `exit` in it gives another.
  bool leaving() const noexcept { return mCtx.loop.shell_exiting or mCtx.loop.exit_pending; }
  // The status zsh's realexit leaves with when the last one is `rc`.
  int  real_status(int rc) const noexcept {
    return not leaving() ? rc : mExitFromTrap >= 0 ? mExitFromTrap : mCtx.exit_val;
  }
  // The code of an `eval` or `.` is done: its status, `rc`, already says what
  // a TRAPxxx's `return N` in it did (an `always` block takes that back).
  int code_ended(int rc) noexcept {
    if (mTrapAbort) mCtx.last_exit = rc;
    mTrapAbort.reset();
    return rc;
  }

  // `eval`, `.` and `(( ))` clear errflag as they end: an `exit` from a
  // TRAPxxx function in one goes on, but $? in the EXIT traps of the
  // functions around it is `status` (0: what a TRAPEXIT that failed
  // returned, else 1).
  void trap_exit_ends(int status) noexcept {
    if (not s::exchange(mTrapExit, false)) return;
    if (status != 0)               mTrapExitStatus = status;
    else if (mTrapExitStatus == 0) mTrapExitStatus = 1;
  }
  // A trap's `return` at the prompt (outside any function): it ends there,
  // and $? is its status, as zsh's.  False when there was none.
  bool end_prompt_trap() noexcept;
  // Runs the EXIT trap once, as the shell exits with `status`; returns the
  // status to exit with (the trap may call `exit`).  `ran_off`: a -c
  // string that ended by itself, where zsh lets an `exit` in a signal trap
  // end the EXIT trap at once.  `error_fails`: an error that stops the
  // trap makes the status 1 (zsh's errflag, still set as a -c string or a
  // subshell leaves; a script, stdin or an interactive shell leaves
  // through zexit, with its status from before the trap).
  int  run_exit_trap(int status, bool ran_off = false, bool error_fails = false);
  // The last run_exit_trap ran the trap and an error (not `${x?}`)
  // stopped it: zshexit then sees $? 1.
  bool exit_trap_erred() const noexcept { return mExitTrapErred; }
  // A function's TRAPEXIT that did `return N` ended the -c string, which
  // still counts as having run off its end.
  bool ended_by_trap_exit() const noexcept { return mEndedByTrapExit; }
  // Sets $COLUMNS and $LINES from the terminal.
  void update_window_size();
  // What prompt expansion needs from this shell: PROMPT_SUBST's
  // expansion, the job count (%j) and the script name (%N).
  PromptHooks prompt_hooks();
  // `prompt` (PS3, PS4, `print -P`) expanded for output.
  str expand_prompt(strv prompt);
  // Job control is on: the shell owns a terminal and MONITOR is set.
  bool job_control() const noexcept {
    return mCtx.signals.job_control() and mCtx.opts.monitor();
  }

protected:
  int exec_list   (ExecState& es, ExecFlags);
  int exec_sublist(ExecState& es, ExecFlags);
  int exec_left_chain(ExecState& es, WordCode& type, int rc, ExecFlags, bool negated);
  int exec_pline  (ExecState& es, ExecFlags);
  // One timed, or under $REPORTTIME.
  int  exec_reported_pline(ExecState& es, ExecFlags, bool timed);
  void hold_slot();
  void release_slot() noexcept;
  // exec_pline's work, without `time` and $REPORTTIME.
  int exec_pline_stages(ExecState& es, ExecFlags);
  // `coproc pipeline`: the pipeline in the background on new coprocess
  // pipes, those of the coprocess before closed (zsh's execpline with
  // WC_SUBLIST_COPROC).  Status 0.
  int exec_coproc(ExecState& es, bool timed);
  int exec_cmd    (ExecState& es, ExecFlags);
  int exec_simple_cmd(ExecState& es, ExecFlags, bool simple);
  // A command under NO_EXEC: run nothing, but expand a simple command's
  // words and redirections (zsh's execcmd_exec), so that their errors are
  // found.  $? stays, but for a command substitution's status, 1 after an
  // error and 0 for assignments alone, words that were empty and, in a
  // `simple` sublist, a compound command.
  int noexec_cmd(ExecState& es, bool simple);
  // PRINT_EXIT_VALUE reading from stdin: a builtin's or a function's
  // failure `rc` run in the shell (`subshell_too`: in a subshell too) is
  // told, as zsh's execcmd_exec and execfuncdef do.
  void print_exit_value(int rc, bool subshell_too);

  // Compound commands: es.pc is just past the header `head`, and is left
  // at the end of the construct.
  int exec_compound(ExecState& es, ExecFlags, bool simple);
  int exec_if      (ExecState& es, WordCode head, bool exiting);
  int exec_while   (ExecState& es, WordCode head);
  // A loop that an error ended has status 1, as in zsh, and so has one
  // around a function that a TRAPxxx's `return N` ended; one that itself
  // ended with it has N (zsh's dotrapargs breaks out of the loops).
  // `broke`: a `break` that came with the error (`break '1 @'`) left the
  // loop, which keeps its status (zsh's loops look at breaks before
  // errflag); take_broke_on_error() tells.
  // `is_for`: `for` looks at retflag before errflag.
  int loop_status(int rc, bool broke, bool is_for = false) noexcept {
    if (mCtx.line_suspended) return rc;
    if (mCtx.aborting and mCtx.trap_status) {
      bool returns = mCtx.trap_returning or mCtx.returning;
      if (not broke and not (returns and (is_for or not mCtx.trap_rebroken)))
        mCtx.last_exit = mCtx.return_val = 1;
      return mCtx.last_exit;
    }
    if (broke) return rc;
    return mCtx.aborting and not mCtx.interrupt ? 1 : rc;
  }
  // Whether the last loop_done() left its loop by a `break` after an error
  // (and forgets it).
  bool take_broke_on_error() noexcept { return s::exchange(mBrokeOnError, false); }
  int exec_for     (ExecState& es, WordCode head, bool exiting);
  int exec_for_cond(ExecState& es, WordCode head);
  int exec_case    (ExecState& es, WordCode head, bool exiting);
  const CompiledPattern& cached_pattern(const str& pat);
  const CompiledPattern& kept_pattern(const CompiledProgram& prog, s::size_t at, strv raw,
                                      const str& pat);
  int exec_select  (ExecState& es, WordCode head);
  int exec_repeat  (ExecState& es, WordCode head);
  int exec_subsh   (ExecState& es, WordCode head, ExecFlags);
  // Whether the shell's last command (EF_EXITING) may run in its place:
  // no trap is set that would still have to run (zsh's nsigtrapped),
  // nor a lock held (fdtable_flocks).
  bool runs_in_place() const noexcept {
    return not mCtx.signals.traps().any_trapped() and not mInExitFunction
       and mCtx.flock_fds.empty();
  }
  int exec_funcdef (ExecState& es, WordCode head, bool simple);
  int exec_cond    (ExecState& es, WordCode head);
  int exec_cond_node(ExecState& es, WordCode head);
  int exec_cond_leaf(ExecState& es, WordCode head);
  // An operand whose expansion failed: told, and what the condition reads.
  Result<str> cond_operand(Result<str> r, strv word, bool pattern);
  int exec_arith   (ExecState& es, WordCode head);
  int exec_always  (ExecState& es, WordCode head, bool exiting);

  // The values a `for`/`select` loops over; false (after printing the
  // error) when their expansion fails.  `written_none`, when given, is set
  // when the list is written and empty (`for x in; do`).
  bool loop_values(ExecState& es, WordCode head, vec<str>& names,
                   vec<str>& values, bool* written_none = nullptr);
  // True while a break, continue, return or exit is unwinding the lists.
  bool interrupted() const noexcept {
    return mCtx.exiting or mCtx.returning or mCtx.aborting or mCtx.break_level > 0;
  }
  // Leaves a condition (or a member of a chain that isn't the last), noting
  // an exit that leaves the shell from there (see ExemptScope).
  void end_exempt() noexcept {
    --mCtx.noerrexit;
    if (mCtx.exit_now) mCtx.exit_exempt = true;
  }
  // An error (zsh's ERRFLAG_ERROR alone) ends the line: not an interrupt,
  // a stop, an exit or a failed TRAPxxx.
  bool line_error() const noexcept {
    return mCtx.aborting and not mCtx.interrupt and not mCtx.line_suspended
       and not mCtx.exiting and not mCtx.trap_status;
  }
  // After a loop's body: whether the loop stops.  Consumes one level of a
  // pending `break N`/`continue N`, also after an error, as zsh's loops
  // (a `break` that leaves this loop then sets mBrokeOnError for
  // loop_status).
  bool loop_done() noexcept;
  // A trap's `return` came while a for, case, repeat, select or `for (( ))`
  // word was expanded in a function: the command doesn't run and the
  // function returns 0, as zsh's.
  bool trap_returned_in_words() noexcept;
  // Whether a trap's `return` ends a function or a sourced file here (not
  // the shell).
  bool in_function_or_file() const noexcept {
    return mCtx.func_depth > 0 or mCtx.source_depth > 0;
  }
  // Takes a trap's `return` that came while a command was expanded in a
  // function or a sourced file.
  bool take_trap_return() noexcept {
    return mCtx.returning and in_function_or_file() and s::exchange(mTrapReturned, false);
  }
  // A trap's `return` dropped without anything running (a function, an
  // anonymous one or `.` in whose words it came) still ends the `loops`
  // around it, as zsh's bin_return sets `breaks = loops`.
  void end_loops(int loops) noexcept {
    mCtx.break_level = loops;
    mCtx.continuing  = false;
  }

  // Forks.  With job control the child joins process group `pgid` (0: a
  // new one of its own) and, when `foreground`, takes the terminal; then
  // it resets signals and traps for `kind` and forgets the parent's jobs.
  // Returns the pid, 0 in the child, -1 (after a message) on failure.
  pid_t fork_child(Pid pgid, bool foreground, ChildKind kind);
  // Command text of the pipeline being run, for job listings.
  str current_job_text() const;
  // The failing status `rc` of a command: ZERR, then ERR_EXIT/ERR_RETURN.
  void on_command_error(int rc);
  // … or of one an error ended the line: ERR_EXIT alone.
  void errexit_on_error(int rc);
  // … or of one under the error of a TRAPxxx's `return N`.
  void trap_return_failed(int rc) noexcept;
  void trap_error_failed(int rc);
  // `traced` is the command's xtrace text, printed (by the child) once
  // the assignments are made; nullptr when not tracing or already traced.
  // `lookup`: the command as already looked up (`command -p`).
  int  run_external(
    const vec<str>&         args,
    const vec<Assignment>&  assigns,
    const vec<Redirection>& redirs,
    ExecFlags flags,
    const str* traced = nullptr,
    const Result<str>* lookup = nullptr,
    const ProgramName* name = nullptr);
  // A command `args` that wasn't found (`error`): runs
  // command_not_found_handler, when there is one and the name has no
  // slash, in this process, with the command line as its arguments and
  // $0 the command's name (zsh's commandnotfound); its status, or what
  // an `exit` in it gave.  Nullopt when it doesn't run.  (`name` changes
  // the first argument: `- cmd` gives `-cmd`.)
  opt<int> run_not_found_handler(const vec<str>& args, const ShellError& error,
                                 const ProgramName* name = nullptr);
  // The child's side of run_external: applies the redirections, makes the
  // assignments, finds the command (unless `found` already has) and execs.
  void leave_shell(bool explicit_exec);
  // The name a program gets (see ProgramName), and its environment
  // without the $ARGV0 that gave it.
  ProgramName program_name(const ProgramName* name) const;
  static void drop_argv0(vec<str>& env, const OptionState& opts);
  [[noreturn]] void exec_external_child(
    const vec<str>&         args,
    vec<Assignment>         assigns,
    const vec<Redirection>& redirs,
    opt<Result<str>>        found,
    const str*              traced,
    ExecFlags               flags,
    const ProgramName*      name);
  // Forks the process of a command that runs in one of its own (an
  // external command, a subshell).  As the last stage of a pipeline
  // (EF_PIPELAST) it joins the pipeline's process group.
  pid_t fork_command(ExecFlags flags, ChildKind kind);
  // `time` and $REPORTTIME (zsh's STAT_TIMED job and should_report_time):
  // a timed pipeline, or any while $REPORTTIME or $REPORTMEMORY is set,
  // keeps the processes it forks itself, not those of the commands it
  // runs in the shell, and reports what each used when it is done.
  struct JobTiming {
    vec<s::pair<Pid, str>> procs;   // pid, command text
    int                    depth = 0;   // its exec_pline's mPlineDepth
    bool                   timed = false;
  };
  // Whether the pipeline running now keeps its processes' times.
  // The job slot the running pipeline holds, or 0 (see mSlots).
  int held_slot() const noexcept { return mSlots.empty() ? 0 : mSlots.back(); }
  // zsh's execshfunc and execcursh: a pipeline that is a function call or
  // `{ … }` alone, not the outermost one, gives up its slot as it starts
  // (deletejob), so the commands in it take their jobs' numbers from it.
  void free_command_slot() noexcept;
  // Notes the shell's directory as the one job `jid` runs in (`jobs -d`).
  void note_job_pwd(int jid) {
    if (auto j = mCtx.jobs.get(jid)) j->get().pwd = mCtx.params.pwd();
  }
  bool timing_job() const noexcept {
    return not mJobTimings.empty() and mJobTimings.back().depth == mPlineDepth;
  }
  // Keeps `pid`, forked by that pipeline: a pipeline stage (`stage`), or
  // a command forked from the shell, which zsh names only in a timed job
  // or under job control.
  void note_job_process(Pid pid, str text, bool stage);
  // Prints the times of `t`'s processes when the job is timed, or uses
  // more than $REPORTTIME seconds (its first process) or $REPORTMEMORY
  // kilobytes.  A job not done goes on to be reported when it is removed
  // (`removed`: it is being).
  void report_job_times(JobTiming& t, bool removed = false);
  // $REPORTTIME or $REPORTMEMORY as a number, -1 when unset.
  s::int64_t report_threshold(strv name);
  // Whether either is set: every job is watched.
  bool reporting() const;
  // Waits for the command fork_command started and returns its status; as
  // the last stage of a pipeline, leaves it to exec_pline (status 0).
  int   wait_command(pid_t pid);
  // Apply `redirs` in order in the current process, remembering originals
  // in `saved` so they can be restored.  Under MULTIOS several outputs to
  // one fd go through a tee.  `flags` may hold EF_STAGEOUT/EF_STAGEERR.
  // Prints the error and returns false when one fails.
  bool apply_redirects(const vec<Redirection>& redirs,
                       SavedFds& saved, ExecFlags flags = EF_NONE);
  // Process-substitution helpers.  <(cmd) → read-end fd; >(cmd) → write-end fd.
  // =(cmd) → path to a tmp file.  All fork a subshell internally to run
  // `prog`, the command parsed (parse_procsubst).
  // (`others` are the pipes of the command's redirections started before it,
  // which its child closes: held there, their processes wouldn't see the end.)
  int procsubst_in (const CompiledProgram& prog, Pid* child = nullptr,
                    const vec<int>& others = {});
  int procsubst_out(const CompiledProgram& prog, Pid* child = nullptr,
                    const vec<int>& others = {});
  str procsubst_eq (const CompiledProgram& prog);
  // What the process substitutions among a command's words left behind:
  // the fds behind their /dev/fd/N paths, kept open while the command
  // runs, the files of `=(cmd)`, removed afterwards, and the `>(cmd)`
  // processes, waited for then.
  struct ProcSubstResources {
    vec<int> open_fds;
    vec<str> tmp_files;
    vec<Pid> wait_pids;
    // When the first was forked: the command's wait is from then on.
    opt<s::uint32_t> from{};
  };
  void procsubst_release(ProcSubstResources& res) noexcept;
  // Expands the words, then the redirection targets, of a simple command
  // in place (src/exec/subst.cpp does the work); the assignments wait for
  // apply_assigns.  Prints the error and returns false when an expansion
  // fails.  `subst_status` receives the status of the last command
  // substitution, if any ran.  `fatal` is cleared when only a
  // here-document or here-string failed, which fails the command alone, as
  // in zsh.  `counts`, when given, receives how many words each of `args`
  // became.
  // Where a simple command runs, decided before its redirections are
  // expanded (zsh forks first for an external one): see fork_kind.
  enum class ForkKind : s::uint8_t { Shell, Forks, NoCommand, NoBuiltin };
  // `info`: of a command that runs, how it does and what was found; without
  // it (NO_EXEC, a compound command's redirections) nothing is forked.
  struct CommandInfo {
    // The words from here on are read without options after a precommand
    // modifier (see parse_precommands).
    s::size_t options_to = str::npos;
    // The external command's child, forked to glob its words: the shell
    // only waits for it.  In the child itself -1, and `flags` has EF_NOFORK.
    pid_t     child = -1;
    ExecFlags flags = EF_NONE;
    ForkKind  kind = ForkKind::Shell;
    // GLOB as it was before a `noglob`, which redirections don't heed.
    bool      globbing = true;
    // `command zz*`, whose glob failed: no command at all (zsh's lastval 0).
    bool      no_name = false;
  };
  bool expand_command(vec<str>& args,
                      vec<Redirection>& redirs,
                      opt<int>&         subst_status,
                      bool&             fatal,
                      vec<s::size_t>*   counts   = nullptr,
                      bool              may_fork    = false,
                      bool              noglob      = false,
                      bool              has_assigns = false,
                      CommandInfo*      info        = nullptr,
                      bool              typeset_cmd = false);
  // The precommand modifiers of a command (see parse_precommands).
  struct Precommands {
    enum class Only : s::uint8_t { Any, Builtin, External };
    ProgramName name;         // exec -a, -l, `-`
    str  error;               // exec's bad option, for exec_simple to report
    s::size_t first  = 0;     // the index of the word after the modifiers
    Only only        = Only::Any;
    bool prefixed    = false; // after a modifier other than exec
    bool bare_prefix = false; // `builtin` or `command` with nothing after it
    bool replace     = false; // exec
    bool error_fatal = false; // the error is fatal under POSIX_BUILTINS
    bool clear_env   = false; // exec -c
    bool command_p   = false; // command -p
    bool via_command = false; // run through `command`: no longer special
    bool noglob      = false; // after a `noglob` among `args`
  };
  // `options_to`: `exec` and `command` from there on take no options.
  Precommands parse_precommands(const vec<str>& args, bool noglob,
                                s::size_t options_to = str::npos) const;
  // Whether `w` is a precommand modifier the shell reads as one.
  bool is_precommand(const str& w, bool functions) const;
  // What the words so far of a command name (see name_command).
  // (ExecNoCommand, ExecNoParameter: exec's option words are followed by
  // one that gave nothing, zsh's errors.)
  // (MoreValue: More, the next word exec -a's value; MoreOption: More, the
  // next word maybe one of exec's options.)
  enum class Naming : s::uint8_t {
    More, MoreValue, MoreOption, Plain, Magic, ExecNoCommand, ExecNoParameter
  };
  // `stop` gets the word whose token, or lack of words, ended it.
  Naming name_command(const vec<str>& words, const vec<bool>& tokens,
                      const vec<s::size_t>& empties, s::size_t& stop) const;
  // What a command of only `redirs` runs ($NULLCMD, $READNULLCMD, `:`), or
  // nothing: "redirection with no command".
  opt<str> null_command(const vec<Redirection>& redirs, bool prefixed) const;
  // Where zsh runs the command `args` with `redirs` (see fork_kind).
  ForkKind fork_kind(const vec<str>& args, const vec<Redirection>& redirs, bool noglob,
                     s::size_t options_to = str::npos) const;
  // Whether an external command run with `flags` takes this process's place
  // (run_external): not one with process substitutions of its own.
  bool external_in_place(ExecFlags flags) const noexcept;
  // Where apply_assigns puts the assignments: the shell's parameters, or
  // (in front of a command) the current scope, which the caller pushed and
  // pops, optionally exported.
  enum class AssignTo : int { Shell, Prefix, Exported };
  // What apply_assigns did: `rc` 1 when an assignment failed; `warned`
  // when each failure was one zsh only warns of (a named reference's),
  // after which the command runs and the line goes on.
  struct AssignResult {
    int  rc     = 0;
    bool warned = false;
  };
  // Expands each assignment and makes it before expanding the next, so a
  // later one sees the earlier ones (`a=1 b=$a`), as zsh's addvars does.
  // Prints the error and fails on a failed expansion or a readonly name.
  // `subst_status` receives the last command substitution's status.
  // `traced`: PS4 and the assignments go into the pending trace
  // (xtrace_pending) as they are made; the caller ends the line.
  AssignResult apply_assigns(vec<Assignment>& assigns, AssignTo to, opt<int>& subst_status,
                             bool traced = false);
  // assign_var's and assign_array_var's: the name checked (zsh's
  // isident), an element's subscript expanded, then assigned; with `warn`
  // as zsh's setsparam (ASSPM_WARN, ParamTable::check_warn).
  bool assign_named(Assignment a, bool warn = false);
  // An error in a special builtin or `exec` (`special`): fatal under
  // POSIX_BUILTINS in a shell that isn't interactive.  Returns 1.
  int  exec_failed(bool special);

public:
  // Makes one assignment already expanded (`name=v`, `name[sub]=v`,
  // `name=(…)`), as for ${name[sub]:=v}.
  Result<void> assign_expanded(const Assignment& a);
  // `name=value` as for, select and read make it: as an assignment does
  // (an integer parameter evaluates the value, `2` sets $2).  A failure is
  // reported and, as in zsh, ends the command line.  `warn`: as zsh's
  // setsparam (WARN_CREATE_GLOBAL, WARN_NESTED_VAR), not its assignsparam.
  bool assign_var(str name, str value, bool warn = false);
  // `name=(values…)` as read -A makes it (zsh's setaparam): `name[sub]`
  // assigns that element or slice.
  bool assign_array_var(str name, vec<str> values, bool warn = false);
  // A `for` loop's variable (zsh's setloopvar): assign_var, but a named
  // reference is made to refer to each value in turn.
  bool loop_var(const str& name, str value);
  // zsh's checkrmall: before `rm *` (`dir` empty) or `rm dir/*`, asks on
  // the terminal whether all the files in it are to go.  True for yes, or
  // with no terminal.
  bool check_rm_all(str dir);

protected:
  // The expanded PS4 that starts each xtrace line ("" when PS4 is unset).
  str  trace_prompt();
  // One xtrace line: PS4, then `text`, written to `fd`.
  void trace_text(strv text, int fd = 2);

public:
  // Runs a process substitution met in a word (`kind` is `<`, `>` or
  // `=`) and returns its path; its fd or file lasts until the command
  // that expanded it is done.
  str  procsubst(char kind, const CompiledProgram& prog);
  // The text of a process substitution parsed in the shell, at the line
  // it is on (zsh's parsecmd); one that doesn't parse is told, then
  // `parse error in process substitution` when `tell`: null.
  ProgRef parse_procsubst(strv src, bool tell);
  bool is_builtin(strv name) const noexcept;
  // AUTO_CD: a word alone naming a directory made `cd -- dir`.
  bool autocd(vec<str>& args, bool functions);
  int  call_builtin(
    strv name,
    vec<str>& args,
    ExecContext& ctx);
  // Runs a shell function: `args[0]` is its name, the rest become $1 …
  // `returned`, when given, says whether it ended with `return`.
  // `argzero`, when given, is its $0 under FUNCTION_ARGZERO in place of
  // the name (command_not_found_handler's is the command's).
  // `redirected`: the call's own redirections, when it has any.
  int  call_function(
    const ProgRef& body,
    vec<str>& args,
    bool* returned = nullptr,
    const str* argzero = nullptr,
    const SavedFds* redirected = nullptr);
  // The builtins' names, sorted (whence -m, `builtin` listings).
  vec<str> builtin_names() const;

protected:
  // `exec cmd`: replaces the shell with `args`.  Returns only on failure,
  // with the status the shell then exits with.
  // `traced` is as for run_external, printed to `trace_to`; `missing`, when
  // given, is why there is no such command.
  int  exec_replace(const vec<str>& args, vec<Assignment> assigns,
                    const ProgramName& name, bool clear_env, const str* traced,
                    int trace_to, const ShellError* missing = nullptr);
  // What exec_string does once the code has run: a top-level `return` and
  // an aborted line end the string.
  int end_string(int rc);
  // Tells a parse error of what exec_string runs; its status.
  int parse_failed(const ShellError& e, bool by_line);
  // A trap's command string, run as exec_string would run it.
  int run_trap_command(const Trap& trap);
  // The same as dotrapargs does it: whether a `return` of the string's own
  // ended it (zsh's TRAP_STATE_FORCE_RETURN), `returning` then left set.
  // ERR_RETURN, or a bare `return` under POSIX_TRAPS, ends just the trap.
  // `nested`: so does a trap's that ran inside it, as jfsh has it for one
  // that comes while a CHLD trap waits (19e; zsh loses that return).
  bool run_trap_string(const Trap& trap, bool nested = false);
  // Runs a TRAPxxx function; `forced`: it ended with a `return N` of its
  // own, N not 0.
  int call_trap_function(const ProgRef& body, vec<str>& args, bool& forced);
  // zsh's dotrap(SIGEXIT) where zexit or ERR_EXIT leaves from inside what
  // the shell runs: the EXIT trap in force in the scope running (a
  // function's own, else POSIX_TRAPS's or the shell's) runs now, with $?
  // `status`, and no EXIT trap is left to run after it.  Returns the
  // status to leave with (ScopeExit).  `ran_off`: for ERR_EXIT, not in
  // zexit yet (see run_exit_trap).
  ScopeExit scope_exit_trap(int status, bool ran_off = false);
  // ERR_EXIT for a failure with status `rc` (on_command_error).
  void err_exit(int rc);
  // ERR_EXIT in a function's EXIT trap that runs while an `exit` unwinds
  // the function: only the trap ends.  False anywhere else.
  bool end_held_trap() noexcept;

public:
  ExecContext& context() noexcept { return mCtx; }

private:
  // The pid a pipeline's last stage got when it forked (EF_PIPELAST), and
  // the `=(…)` files to remove once it is done.
  struct PipeLast {
    pid_t    pid = -1;
    vec<str> tmp_files{};
    str      text{};   // the stage's command text
  };
  // Counts an exec_string or exec_parsed while it runs.
  struct StringDepth {
    explicit StringDepth(Executor& ex) : d(ex.mStringDepth) { ++d; }
    ~StringDepth() { --d; }
    StringDepth(const StringDepth&) = delete;
    StringDepth& operator=(const StringDepth&) = delete;
    int& d;
  };

  ExecContext& mCtx;
  // The shell whose state messages named before this one (warn.h).
  ExecContext* mPrevWarnCtx = nullptr;
  func<void(const CompiledProgram&)> mTopCommandHook;
  // The pipeline exec_pline is running, for current_job_text().
  const CompiledProgram* mPipeProg = nullptr;
  s::size_t              mPipePc   = 0;
  PipeLast*              mPipeLast = nullptr;
  // Who called the function running, for a redirection the function was
  // defined with that fails (`f() { … } >/no/such`): the message is the
  // caller's, with the stderr from before the call's own redirections, and
  // so is the failure, for ERR_EXIT and ZERR.
  struct Caller {
    const str*      name;         // for messages (%N)
    const SavedFds* redirected;   // the call's redirections, or null
    bool            failed = false;
  };
  Caller*                mCaller = nullptr;
  // Where the process substitutions of the command being expanded go, and
  // those made outside any command.
  ProcSubstResources*    mPsubst = nullptr;
  ProcSubstResources     mLooseSubst;
  // Under job control, the process group fork_child put its last child
  // in, for its job.
  Pid                    mChildPgid = 0;
  s::uint32_t            mProcSubsts = 0;   // `<( )` and `>( )` made so far
  vec<JobTiming>         mJobTimings;   // see timing_job
  // The job slot each running exec_pline holds (JobTable::reserve).
  vec<int>               mSlots;
  // The top pipeline (mPlineDepth 1) being run, for fork_rest's job text.
  const CompiledProgram* mTopProg = nullptr;
  s::size_t              mTopPc   = 0;
  int                    mPlineDepth = 0;   // exec_pline calls running
  // A background pipeline's first stage reads mAsyncIn and its last
  // writes mAsyncOut (the coprocess's pipes), taken by exec_pline_stages;
  // -1 for the shell's own.
  int                    mAsyncIn    = -1;
  int                    mAsyncOut   = -1;
  bool                   mTimeNext   = false;   // the next exec_pline is timed
  bool                   mTopTimed   = false;   // the top pipeline is timed
  // This is the shell fork_rest forked (zsh's list_pipe_child).
  bool                   mRestChild  = false;

  s::array<bool, TRAP_TABLE_SIZE> mInTrap{};
  // Arrivals of a signal while its own trap ran (mQueued), and those that
  // came with the one that started it (mBacklog), for after it.
  s::array<s::uint16_t, MAX_SIG + 1> mQueued{};
  s::array<s::uint16_t, MAX_SIG + 1> mBacklog{};
  int            mTrapDepth  = 0;     // traps being run
  int            mHoldTraps  = 0;     // see handle_signals
  int            mFgWaits    = 0;     // foreground waits running
  // The signals handle_signals has taken but not run the traps of yet.
  struct DueSignals {
    s::size_t                  size = 0;
    s::array<int, MAX_SIG + 1> order;   // the first `size`
    SignalCounts               counts{};
    s::array<bool, MAX_SIG + 1> trapped{};   // ... when they were taken
    // They came in a foreground wait, which queues them all in zsh; what
    // comes while a `$(…)` is read has its trap run there one by one.
    s::array<bool, MAX_SIG + 1> waited{};
  };
  void run_due_signals(DueSignals& due, DueSignals*& around);
  DueSignals*    mDue        = nullptr;
  // The signals' times when the last foreground wait began and ended.
  s::uint32_t    mWaitFrom   = 0;
  s::uint32_t    mWaitTo     = 0;
  s::uint32_t    mWinchFrom  = 0;   // ... and as it waits, WINCH's turn
  s::uint32_t    mForkedAt   = 0;   // ... and when fork_child last forked
  int            mStringDepth = 0;   // nested exec_string calls
  int            mTryDepth    = 0;   // `{ … } always` lists running, functions included
  // A TRAPxxx run by handle_signals aborted with a status: {signal, status}.
  opt<s::pair<int, int>> mTrapAbort;
  // The status of an `exit` in a signal trap run from the EXIT trap, or -1.
  int            mExitFromTrap = -1;
  int            mExitTrapFuncDepth = 0;   // func_depth when the EXIT trap began
  int            mStatusBeforeParseError = 0;   // $? when exec_string hit one
  // The function depth a trap's command text runs at, while one does: its
  // commands don't set $LINENO there.  -1 otherwise.
  int            mEvalTrapFuncDepth = -1;
  // The string depth of an eval run without EVAL_LINENO (it has no frame),
  // while one runs; -1 otherwise.
  int            mBareEvalDepth = -1;
  bool           mExitTrapRan = false;
  // exit_at_once in a function: the EXIT trap in force runs as the
  // function ends (scope_exit_trap).
  bool           mScopeExitTrap = false;
  bool           mExitTrapReturned = false;   // run_exit_trap: the trap did `return`
  bool           mExitTrapErred = false;      // see exit_trap_erred
  bool           mEndedByTrapExit = false;   // see ended_by_trap_exit
  bool           mRealExiting = false;   // real_exit: nothing more runs
  bool           mExitHeld      = false;   // see end_held_trap
  bool           mHeldTrapEnded = false;   // it ended the trap, being unwound
  // An `exit` in a TRAPxxx function: zsh's dotrapargs left errflag set,
  // which `always` blocks see.  (There the functions around it run no EXIT
  // trap; here they do, so that no cleanup is lost.)
  bool           mTrapExit    = false;
  // The `exit` was in a trap's command string, run inside such a function:
  // not the function's own.
  bool           mTrapCommandExit = false;
  int            mTrapExitStatus  = 0;   // see trap_exit_ends
  bool           mInExitTrap  = false;
  bool           mExitTrapRanOff = false;   // run_exit_trap's ran_off
  bool           mInExitFunction = false;   // it runs TRAPEXIT, still set for zsh
  // An `always` block ended with the error still set, and nothing came
  // after it: a child's EXIT trap still runs (exit_child).
  bool           mTryEndedChild = false;
  bool           mSigTrapInExit = false;   // run_trap: a signal trap in the EXIT trap
  bool           mExitInSigTrap = false;   // an `exit` in a function there
  bool           mExitEndsExitTrap = false;   // ... which now ends the EXIT trap
  bool           mTrapReturned = false;   // a trap handle_signals ran did `return`
  bool           mNestedReturn = false;   // so did one in the trap string running
  bool           mTrapErred = false;      // the last trap run ended in an error
  // A trap's `return N` ended a sublist at a script's top where ERR_EXIT acts.
  bool           mTopTrapReturn = false;
  bool           mReturnAfterCommand = false;   // see exec_simple
  bool           mSelfSignal  = false;   // handle_signals after `kill` to the shell
  bool           mHoldReleased = false;   // see end_foreground_wait
  bool           mChildIntoTrap = false;  // the next trap takes SIGCHLD in: while_waiting
  bool           mParseFailed = false;   // exec_string hit a parse error (source)
  bool           mSimpleSublist = false;   // the sublist being run is WC_SUBLIST_SIMPLE
  bool           mTopReturn   = false;   // see take_top_return
  // In a forked foreground pipeline stage, until its command starts: a
  // `( … )` there is reset as a subshell (exec_subsh).
  bool           mStageChild = false;
  // In a job's or pipeline stage's child forked for a simple command:
  // that command (exec_simple_command takes it) has no fds of its own to
  // put back, as zsh's forked execcmd_exec.
  bool           mForkedSimple = false;
  // A simple command put in the background alone: the pipeline the child
  // runs it in is the child's own job 1 (zsh's thisjob there).
  bool           mOwnJob = false;
  // The child fork_command makes next is a `( … )` that keeps job control
  // (POSIX_JOBS); enter_child takes it.
  bool           mKeepJobControl = false;
  bool           mHashFull  = false;   // fill_command_hash() since cleared
  s::uint8_t     mFuncTrace = 0;   // the running function's trace (zsh's oflags)
  bool           mEditing   = false;   // see report_jobs
  bool           mFakeExec  = false;   // see exec_simple_command
  bool           mGlobChild = false;   // this is the child of CommandInfo
  // The command exec_simple_cmd is about to run was parsed as the reserved
  // word typeset (WC_TYPESET); exec_simple_command takes it.
  bool           mTypesetCmd = false;
  // expand_command failed expanding a word, not globbing it or in a
  // redirection: the status stays unless it is 0.
  bool           mWordsFailed = false;
  s::uint8_t     mTrapChain = 0;   // run_trap handling what came during a trap
  s::uint16_t    mChildOwed   = 0;   // CHLD trap runs held back while it ran
  bool           mCondTrace   = false;     // the [[ ]] being run is traced
  bool           mCondNoJob   = false;     // it runs as a simple sublist
  bool           mCondNoJobFailed = false;   // an operand hit ProcSubstNoJob
  bool           mBrokeOnError = false;   // see loop_done
  // zsh's this_noerrexit: a compound command (exec_compound) or a `!`
  // before the last pipeline was run since the list's last sublist
  // started (exec_sublist).  What runs a list inside clears it, so `! f`
  // isn't exempt from ERR_EXIT and ZERR once f ran commands, as in zsh.
  bool           mThisNoErrexit = false;
  // `case` and `[[ = ]]` patterns compiled, by their text after expansion
  // and the options compile() takes (cached_pattern).
  HashTable<CompiledPattern> mPatterns;
  HashTable<str> mCmdHash;     // command name → resolved path
  str            mHashedPath;  // $PATH the hash was built against
  // `bg` or `disown`: what a `%job` command exec_simple_cmd runs next
  // does (exec_list's `%1 &`, `%1 &|`); `fg` when empty.
  str            mJobVerb;
  s::uint64_t    mHashedGen = 0;   // ParamTable::path_generation() then
  uptr<Zle>              mOwnZle;
  uptr<CompletionEngine> mOwnCompletion;
  DueSignals     mDueOnExit;   // those an `exit` in a trap left (big: last)
};

// Lets the line editor run shell functions (user widgets, compdef
// functions) and commands through `ex`, and tells completion about its
// builtins, functions and aliases (src/builtins/zle.cpp).
void install_zle_hooks(Executor& ex);

// While a completion function runs: binds $words, $CURRENT, $PREFIX, …
// and $compstate to `st` in the current scope, and has every function
// called meanwhile restore them on return as $compstate[restore] says
// (src/builtins/complete.cpp).  unbind_… drops that again.
void bind_completion_params(ExecContext& ctx, CompState& st);
void unbind_completion_params(ExecContext& ctx);

// ---- Job control (src/exec/jobctl.cpp) ---------------------------------------

// Waits for foreground job `jid` under job control: gives it the terminal,
// waits until every process is done or stopped, and takes the terminal
// back.  A stopped job stays in the table (reported as `jfsh: suspended
// cmd`) and gives 128 + the signal; a finished one is removed and gives its
// exit status.  Ctrl-C killing the job sets ctx.aborting.
// `nested`: the job was started inside a command the shell runs itself,
// which a stop forks (Executor::fork_rest).
int wait_foreground_job(ExecContext& ctx, int jid, bool nested, s::uint32_t from);

// Continues job `jid` (SIGCONT if stopped): in the foreground, `fg`, which
// then waits for it, or in the background, `bg`.  Prints the job line
// first, as zsh does.  Returns the status for $?.
int resume_job(ExecContext& ctx, int jid, bool foreground);

// Sends `sig` to every process of the job: to its process group when it
// has one of its own, otherwise to each live process.
Result<void> signal_job(const Job& job, int sig);

// Waits for one process of background job `jid` (`wait`).  Returns its
// status, or 128 + the signal when a trapped signal (or Ctrl-C under job
// control) interrupts the wait.
int wait_background_process(ExecContext& ctx, int jid, s::size_t proc_index);

// CHECK_JOBS as zsh's zexit runs checkjobs before an interactive shell with
// job control exits: unless it warned since the line before last
// (LoopState::stop_msg), the first job (by number) stopped, or with
// CHECK_RUNNING_JOBS running, the one being waited for too (a trap's
// `exit`), is warned of and the exit doesn't happen.  True then.  What
// NO_NOTIFY left is reported first (zsh's scanjobs).
bool exit_refused(ExecContext& ctx);

// Sends SIGHUP to the running jobs an exiting interactive shell leaves
// behind, unless NO_HUP or disowned; after a SIGHUP of its own, stopped
// ones too (with SIGCONT).  Returns how many it signalled.
int hangup_jobs(ExecContext& ctx);

// zsh's printtime: a line of $TIMEFMT (its default when unset) on stderr
// for what `desc` used: `elapsed` seconds of wall time, and `ru`.
void print_times(const ParamTable& params, double elapsed, const struct rusage& ru, strv desc);
// `time` with no pipeline (zsh's shelltime): what the shell used since it
// started, then what its children did.
void print_shell_times(const ParamTable& params);

// ---- $PATH (src/exec/executor.cpp) -------------------------------------------

// The directories of $PATH, in order: none when PATH is unset, and an empty
// one (the current directory) for each empty component, so `PATH=` alone
// searches the current directory, as in zsh.
vec<str> path_dirs(const ParamTable& params);

}  // namespace jfsh

#endif  // JFSH_EXEC_EXECUTOR_H
