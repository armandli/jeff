#include <cerrno>
#include <csignal>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include <jfsh/agent/agent.h>
#include <jfsh/agent/provider.h>
#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/jobs.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/read_file.h>
#include <jfsh/core/signals.h>
#include <jfsh/core/types.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/editor.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/invocation.h>
#include <jfsh/exec/loop.h>
#include <jfsh/history/history.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>
#include <jfsh/modules/module.h>
#include <jfsh/modules/newuser.h>
#include <jfsh/parser/parser.h>
#include <jfsh/prompt/prompt.h>
#include <jfsh/router/jeff.h>
#include <jfsh/router/jev.h>
#include <jfsh/router/router.h>

#ifndef JFSH_VERSION
#define JFSH_VERSION "0"
#endif

extern char** environ;

namespace {

namespace s = std;
using jfsh::opt;
using jfsh::str;
using jfsh::vec;

// An allocation that fails and that nothing catches ends the shell as
// zsh's zhalloc does: zerr's "fatal error: out of heap memory", then
// exit(1) (stdio flushed), not std::terminate's abort.  Any other
// exception nothing catches still aborts.
[[noreturn]] void on_terminate() noexcept {
  if (s::exception_ptr e = s::current_exception()) {
    try {
      s::rethrow_exception(e);
    } catch (const s::bad_alloc&) {
      try {
        jfsh::zwarn("fatal error: out of heap memory");
      } catch (...) {}
      s::fflush(nullptr);
      ::_exit(1);
    } catch (...) {}
  }
  s::abort();
}

// HIST_NO_FUNCTIONS's test (zsh's should_ignore_line): the first command
// of the line is a function definition on its own, in a list zsh's parser
// makes Z_SIMPLE (run at once, one sublist, no redirection, `!` or `time`).
bool defines_function(const jfsh::CompiledProgram& prog) {
  const auto& pc = prog.prog;
  if (pc.size() < 4 or jfsh::wc_code(pc[0]) != jfsh::WC_LIST
      or (jfsh::wc_list_flags(pc[0]) & jfsh::WC_LIST_ASYNC))
    return false;
  s::uint32_t sub = jfsh::wc_sublist_flags(pc[1]);
  return jfsh::wc_code(pc[1]) == jfsh::WC_SUBLIST
     and (sub & jfsh::WC_SUBLIST_TYPE) == jfsh::WC_SUBLIST_END
     and (sub & jfsh::WC_SUBLIST_SIMPLE) and jfsh::wc_code(pc[2]) == jfsh::WC_PIPE
     and jfsh::wc_pipe_count(pc[2]) == 1 and jfsh::wc_code(pc[3]) == jfsh::WC_FUNCDEF;
}

// The System 1 router the options ask for:
//   --router jeff       → local jeff-server HTTP client (default port 8765)
//   --router jev        → TypeSafe JEV cloud API
//   --router heuristic  → zsh -n heuristic (no service required)
//   Auto-detect: --typesafe-key → jev; --jeff-url → jeff; else heuristic
void load_router(jfsh::Router& router, const jfsh::Invocation& inv) {
  router.set_bypass(inv.norouter);
  bool use_jev  = inv.router == "jev" or (inv.router.empty() and not inv.typesafe_key.empty());
  bool use_jeff = inv.router == "jeff"
               or (inv.router.empty() and not inv.jeff_url.empty() and not use_jev);
  if (use_jev) {
    jfsh::JevConfig cfg = jfsh::JevConfig::from_env();
    if (not inv.typesafe_key.empty()) cfg.api_key = inv.typesafe_key;
    if (not inv.jev_model.empty())    cfg.model   = inv.jev_model;
    router.load_jev(s::move(cfg));
  } else if (use_jeff) {
    jfsh::JeffConfig cfg;
    if (not inv.jeff_url.empty()) cfg.base_url = inv.jeff_url;
    router.load_jeff(s::move(cfg));
  }
}

jfsh::ProviderConfig provider_config(const jfsh::Invocation& inv) {
  jfsh::ProviderConfig cfg = jfsh::ProviderConfig::from_env();
  if (inv.provider == "openai")          cfg.kind = jfsh::ProviderKind::OpenAI;
  else if (inv.provider == "anthropic")  cfg.kind = jfsh::ProviderKind::Anthropic;
  else if (inv.provider == "openrouter") cfg.kind = jfsh::ProviderKind::OpenRouter;
  else if (inv.provider == "ollama")     cfg.kind = jfsh::ProviderKind::Ollama;
  if (not inv.api_key.empty())   cfg.api_key = inv.api_key;
  if (not inv.llm_model.empty()) cfg.model   = inv.llm_model;
  return cfg;
}

// Whether `path` names something that is not a directory.
bool is_file(const str& path) {
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 and not S_ISDIR(st.st_mode);
}

// zsh's init_io: the shell's own terminal (SHTTY), read and written, on a
// close-on-exec fd above 9: the one standard input names, else standard
// input or output themselves, else /dev/tty.  -1 when there is none.
int open_shell_tty() {
  auto rdwr = [](int fd) { return (::fcntl(fd, F_GETFL, 0) & O_ACCMODE) == O_RDWR; };
  auto high = [](int fd) {
    if (fd < 0) return fd;
    int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, 10);
    ::close(fd);
    return moved;
  };
  if (::isatty(STDIN_FILENO)) {
    if (const char* name = ::ttyname(STDIN_FILENO))
      if (int fd = high(::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC)); fd >= 0) return fd;
    if (rdwr(STDIN_FILENO)) return ::fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
  }
  if (::isatty(STDOUT_FILENO) and rdwr(STDOUT_FILENO))
    return ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 10);
  return high(::open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC));
}

str param(jfsh::ParamTable& params, s::string_view name) {
  auto p = params.lookup(name);
  return (p and p->get().is_set()) ? p->get().scalar() : str{};
}

}  // namespace

int main(int argc, char* argv[]) {
  s::set_terminate(on_terminate);
  // The locale from the environment, as zsh's: the line editor measures
  // characters with wcwidth(), globs and ${(o)a} sort by its collation.
  // Numbers are formatted and read in the C locale (core/locale.h).
  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  auto parsed = jfsh::parse_invocation(vec<str>(argv, argv + argc));
  if (not parsed) {
    s::fprintf(stderr, "%s\n", parsed.error().message.c_str());
    return 1;
  }
  jfsh::Invocation& inv = *parsed;
  if (inv.help) {
    s::fputs(jfsh::invocation_usage(argv[0]).c_str(), stdout);
    return 0;
  }
  if (inv.version) {
    s::printf("jfsh %s\n", JFSH_VERSION);
    return 0;
  }

  // Interactive, unless told otherwise, when standard input is a terminal
  // and there is neither a command, nor a script, nor -t (zsh's parseargs).
  bool interactive = inv.interactive.value_or(
      isatty(STDIN_FILENO) and not inv.command and not inv.script and not inv.single);

  jfsh::ParamTable  params;
  jfsh::OptionState opts;
  // The emulation's options first (zsh's parseopts_setemulate), so
  // SH_WORD_SPLIT, BSD_ECHO and the rest are sh's for an `sh`.
  opts.apply_emulation(inv.emulation, /*full=*/true);
  // zsh's init_builtins: `repeat` is no reserved word outside zsh.
  if (inv.emulation != jfsh::OptionState::Emulation::ZSH)
    jfsh::Lexer::disable_reserved_word("repeat");
  // A shell run set-user-ID or set-group-ID is PRIVILEGED (zsh's
  // parseopts_setemulate), unless told otherwise.
  bool set_id = ::getuid() != ::geteuid() or ::getgid() != ::getegid();
  opts.assign(jfsh::OPT_PRIVILEGED, set_id);
  opts.assign(jfsh::OPT_INTERACTIVE,   interactive);
  opts.assign(jfsh::OPT_SHINSTDIN,     inv.shinstdin);
  // MONITOR needs a terminal: zsh's init_io turns it off when it finds none.
  // An interactive shell draws its line editor there, so `jfsh > file`
  // still prompts on the terminal.
  int shell_tty = open_shell_tty();
  opts.assign(jfsh::OPT_MONITOR,       inv.monitor.value_or(interactive) and shell_tty >= 0);
  // A shell that isn't interactive keeps the terminal open all the same,
  // as zsh's init_io does, unused.
  if (not interactive and shell_tty >= 0) {
    jfsh::Executor::keep_shell_fd(shell_tty);
    shell_tty = -1;
  }
  opts.assign(jfsh::OPT_ZLE,           inv.zle.value_or(interactive));
  opts.assign(jfsh::OPT_LOGIN,         inv.login);
  opts.assign(jfsh::OPT_RCS,           inv.rcs);
  opts.assign(jfsh::OPT_GLOBALRCS,     inv.global_rcs);
  opts.assign(jfsh::OPT_SINGLECOMMAND, inv.single);
  // HASH_DIRS defaults to INTERACTIVE, as zsh's init sets it.
  opts.assign(jfsh::OPT_HASHDIRS,      interactive);
  for (auto [idx, on] : inv.options) opts.assign(idx, on);
  // `+p` gives the IDs up, as unsetting it does.
  if (set_id and not opts.get(jfsh::OPT_PRIVILEGED)) (void)jfsh::drop_privileges();

  // (The locale they give is set: zsh runs no setter for them.)
  params.locale_setters(false);
  for (char** ep = environ; ep and *ep; ++ep) {
    str env(*ep);
    auto eq = env.find('=');
    // Only an ASCII identifier, as zsh's createparamtable takes them (before
    // MULTIBYTE is set): others aren't parameters, nor passed on.
    if (eq == str::npos or not jfsh::is_identifier(env.substr(0, eq), false)) continue;
    params.assign(env.substr(0, eq), env.substr(eq + 1),
                  jfsh::PM_SCALAR | jfsh::PM_EXPORTED);
  }
  params.locale_setters(true);

  jfsh::Signals.init(interactive, shell_tty);
  // However main returns, the terminal goes back to the process group that
  // started the shell, as zsh's release_pgrp does in zexit.
  struct ReleaseTerminal {
    ~ReleaseTerminal() { jfsh::Signals.release_terminal(); }
  } release_terminal;

  jfsh::Router router;
  load_router(router, inv);
  auto agent = jfsh::Agent::create(provider_config(inv));

  jfsh::ExecContext ctx{params, opts, jfsh::Jobs, jfsh::Signals, 0, -1};
  ctx.zsh_params = inv.emulation != jfsh::OptionState::Emulation::SH
               and inv.emulation != jfsh::OptionState::Emulation::KSH;
  ctx.arg0       = inv.arg0;
  ctx.positional = inv.positional;
  jfsh::Executor executor(ctx);
  jfsh::init_shell_params(ctx);
  // As zsh's setupvals.
  if (inv.command)            params.assign("ZSH_EXECUTION_STRING", *inv.command);
  if (inv.script) params.assign("ZSH_SCRIPT", *inv.script);
  params.assign("ZSH_ARGZERO", inv.argzero);

  // The shipped modules, with zsh's autoload marks; zsh/main is loaded.  An
  // interactive shell has zsh/compctl too, and the modules it needs (zsh/zle,
  // zsh/complete), as zsh's line editor loads them.
  jfsh::setup_shipped_modules(ctx);
  if (interactive) (void)ctx.modules.require("zsh/compctl");

  if (interactive) executor.update_window_size();

  // zsh's rule: vi editing when $VISUAL or $EDITOR mentions vi; the
  // startup files can say otherwise (bindkey -e, setopt emacs).
  {
    str visual = param(params, "VISUAL"), editor = param(params, "EDITOR");
    ctx.zle->select_main((visual.empty() ? editor : visual).find("vi") != str::npos);
  }
  ctx.zle->tty_out = shell_tty;

  // zsh/newuser (M11): an interactive shell with no user startup files
  // offers to write a starter ~/.jfshrc first, so the one it writes is
  // read straight away.
  if (interactive and ctx.opts.get(jfsh::OPT_RCS) and not ctx.opts.get(jfsh::OPT_PRIVILEGED)
      and ::isatty(STDIN_FILENO) and jfsh::newuser_needed(ctx)
      and ctx.modules.require("zsh/newuser") == 0)
    (void)executor.exec_string("zsh-newuser-install");

  jfsh::StartupConfig startup;
  startup.zsh_compat = inv.zsh_compat_rc;
  bool startup_error = jfsh::run_startup_files(executor, startup);
  ctx.aborting = false;
  ctx.end_trap_abort();
  if (inv.restricted or inv.restricted_name) opts.set(jfsh::OPT_RESTRICTED);

  // History, after the startup files have had their say on HISTFILE,
  // HISTSIZE and the history options.  Every shell has one in memory
  // (print -s, fc -p work in a script); only an interactive one with RCS
  // reads and saves the file (zsh's init_misc and zexit).  A shell that
  // exits in a startup file saves nothing.
  jfsh::HistoryManager history(jfsh::history_options(ctx));
  bool save_history = interactive and not ctx.exiting;
  if (interactive) {
    auto hist_opts = jfsh::history_options(ctx);
    if (not hist_opts.histfile.empty() and ctx.opts.get(jfsh::OPT_RCS))
      (void)history.load(hist_opts.histfile);
  }
  ctx.history = &history;   // fc, history, r, $HISTCMD
  // The :c modifier: a name with a slash when it can run, else the
  // command's path (zsh's findcmd).
  history.set_command_lookup([&executor](const str& name) -> opt<str> {
    if (name.find('/') != str::npos) {
      struct stat st{};
      bool runs = ::stat(name.c_str(), &st) == 0 and S_ISREG(st.st_mode)
                  and ::access(name.c_str(), X_OK) == 0;
      return runs ? opt<str>(name) : s::nullopt;
    }
    auto r = executor.find_command(name);
    return r ? opt<str>(*r) : s::nullopt;
  });
  // `exec` in this shell saves the history first, as zsh's execute does.
  // Nothing is written without history to write (zsh's savehistfile
  // returns without a hist_ring).
  auto write_history = [&] {
    if (not save_history or not ctx.opts.get(jfsh::OPT_RCS)) return;
    // Histories pushed with fc -p are saved and popped first (zexit's
    // saveandpophiststack).
    while (history.stack_depth() > 0)
      if (not jfsh::hist_stack_pop(ctx)) break;
    if (history.size() == 0) return;
    auto hist_opts = jfsh::history_options(ctx);
    history.set_options(hist_opts);
    // Written line by line already (INC_APPEND_HISTORY and the like), the
    // history gets only what is left, the line that is exiting too; then
    // the file is cut back to $SAVEHIST (zsh's zexit: a full savehistfile),
    // but not when a signal ends the shell (HFILE_NO_REWRITE).  What fails
    // is told.
    if (auto r = history.save(hist_opts.histfile, jfsh::HistSave::Options, false,
                              ctx.signal_exit);
        not r)
      jfsh::zwarn(r.error());
  };
  ctx.loop.save_history = write_history;

  // Exiting, as zsh's zexit does: the history is saved, a login shell reads
  // its logout files, then the EXIT trap and the zshexit hook run (neither
  // the logout files nor the hook after a trap's `exit` at the prompt).  $? in
  // the logout files is still the last command's; an `exit` there sets the
  // shell's status.  Leaving by zsh's realexit (ERR_EXIT, -t, a failed
  // `exec`) none of them runs but the EXIT trap, which ran already.
  // (zexit inside a function runs this part there, before the function's
  // EXIT trap.)
  bool prelude_ran = false;
  auto prelude = [&] {
    if (s::exchange(prelude_ran, true)) return;
    ctx.loop.shell_exiting = true;
    bool real = ctx.loop.real_exit;
    if (not real) write_history();
    save_history = false;
    if (not ctx.loop.exit_in_editor and not real) {
      if (ctx.loop.logout_status >= 0) ctx.last_exit = ctx.loop.logout_status;
      jfsh::run_logout_files(executor, startup);
    }
  };
  ctx.loop.zexit_prelude = prelude;
  auto finish = [&](int rc, bool ran_off = false, bool error_fails = false) {
    if (ctx.exiting) rc = ctx.exit_val;
    ctx.exit_val = rc;
    prelude();
    rc = ctx.exit_val;
    ctx.last_exit = rc;
    int status = rc;
    bool fn_trap = jfsh::Signals.traps().get(jfsh::SIGEXIT).action == jfsh::TrapAction::Function;
    // (zsh's shell_exiting is still 0 then: a subshell the trap forks
    // leaves by zexit, with zshexit.)
    // (Nor has -t called zexit.)
    if (ran_off or ctx.loop.real_exit) ctx.loop.shell_exiting = false;
    rc = executor.run_exit_trap(rc, ran_off, error_fails);
    ctx.loop.shell_exiting = true;
    // A -c string that ran off its end runs its EXIT trap before zexit
    // (zsh's execstring): an `exit`, a top-level `return` or `${x?}` there
    // is zsh's zexit for real, and zshexit sees its status; one in a
    // TRAPEXIT function waits for it (exit_pending) and leaves by realexit.
    if (ran_off and ctx.hard_error) {
      status = 1;
      ctx.hard_error = false;
    } else if (ran_off and ctx.signal_exit) {
      status = ctx.exit_val;   // a hangup there: zexit, zshexit sees 1
    } else if (ran_off and ctx.exiting) {
      if (fn_trap) ctx.loop.zshexit_off = true;
      else         status = ctx.exit_val;
    }
    ctx.exiting = false;
    // An error in the trap doesn't stop zshexit, which sees $? 1 (zsh's
    // dotrapargs); `${x?}` there does (ERRFLAG_HARD outlives dotrap).
    if (executor.exit_trap_erred()) status = 1;
    if (ctx.aborting and not ctx.hard_error) {
      ctx.aborting = false;
      ctx.end_trap_abort();
    }
    // zshexit sees the exit status, not the EXIT trap's (dotrap puts
    // lastval back); leaving by realexit (or ERR_EXIT in the trap), zsh
    // runs none.
    if (not ctx.loop.real_exit and not ctx.loop.exit_in_editor and not ctx.loop.zshexit_off) {
      rc = executor.run_zshexit(rc, ctx.loop.zshexit_status >= 0 ? ctx.loop.zshexit_status
                                                                 : status);
    }
    s::fflush(nullptr);
    return rc;
  };

  if (ctx.exiting) return finish(ctx.exit_val);   // `exit` in a startup file
  ctx.lineno = 1;   // as zsh's setupshin, once there is input to number

  if (inv.command) {
    ctx.eval_context = {"cmdarg"};
    // %N and the like name the -c string as the shell (zsh's scriptname).
    ctx.source_name = ctx.script_name = jfsh::shell_name();
    if (opts.get(jfsh::OPT_VERBOSE)) s::fprintf(stderr, "%s\n", inv.command->c_str());
    // A $ENV that failed to expand leaves zsh's errflag set: the string
    // doesn't run.
    if (startup_error) return finish(1);
    // zsh's init_misc reads the string with /dev/null as its input.
    (void)jfsh::Executor::open_shell_input("/dev/null");
    // Its last command may run in place of the shell (zsh's execstring
    // with `exiting`).
    int rc = executor.exec_string(*inv.command, false, 1, false, true);
    bool by_trap = executor.ended_by_trap_exit();
    if (by_trap) ctx.exiting = false;
    return finish(rc, not ctx.exiting, not by_trap);
  }

  if (inv.script) {
    const str& script = *inv.script;
    // zsh's setupshin: the script as named, unless that is no file; then,
    // with PATH_SCRIPT and no `/` in the name, the first one in $path.
    str file = script;
    if (not is_file(file)) {
      file.clear();
      if (opts.get(jfsh::OPT_PATHSCRIPT) and script.find('/') == str::npos)
        for (const auto& dir : jfsh::colon_list(params, "path", "PATH"))
          if (str f = dir + "/" + script; is_file(f)) {
            file = s::move(f);
            break;
          }
    }
    // zsh's setupshin reads the script from an fd it keeps.
    auto source = file.empty() ? s::nullopt : jfsh::read_file_keep(file);
    if (not source) {
      s::fprintf(stderr, "%s: can't open input file: %s\n", inv.arg0.c_str(), script.c_str());
      return 127;
    }
    (void)jfsh::Executor::keep_shell_input(source->fd);
    // $0 is the script from now on; the startup files saw the shell's.
    // It is also the file being read (zsh's scriptfilename).
    ctx.arg0 = ctx.source_name = script;
    executor.set_top_command_hook(
        [&](const jfsh::CompiledProgram& prog) { jfsh::before_exec(executor, {}, prog); });
    return finish(executor.exec_string(source->text, /*by_line=*/true));
  }

  if (interactive) {
    jfsh::PromptRenderer prompt_renderer(params, opts);
    prompt_renderer.set_hooks(executor.prompt_hooks());
    jfsh::Editor editor(opts, history, prompt_renderer, *ctx.zle);
    // Signals that arrive while a line is being typed: traps run, and with
    // NOTIFY finished or stopped jobs are reported at once, where the
    // prompt was; the editor draws it again below.
    ctx.zle->on_wake = [&](jfsh::Editor& ed, bool& quit) {
      // Traps run from zsh's signal handler, their output where the cursor
      // is; job notices come below the line (trashzle), before the CHLD
      // trap, as zsh's update_job prints the job first.
      bool reported = false;
      if (opts.monitor() and opts.get(jfsh::OPT_NOTIFY) and jfsh::Signals.pending(SIGCHLD)) {
        jfsh::Signals.reap(ctx.jobs);
        if (ctx.jobs.has_changes()) {
          ed.trash();
          executor.report_jobs(false, true);
          reported = true;
        }
      }
      // (zsh draws the prompt again after the job's line, and the trap
      // then writes where the cursor is: `P> CHLD`; nothing is drawn
      // again after it, the editor taking the prompt to be where it was.)
      bool printed = jfsh::Signals.pending_trapped() != 0;
      bool plain = ed.plain_read();
      if (printed and reported and not plain) ed.redraw();
      static const decltype(ctx.zle->hooks.trap_scope) no_scope;
      const auto& scope = plain ? no_scope : ctx.zle->hooks.trap_scope;
      if (printed and scope) scope(ed, true);
      executor.handle_signals();
      if (printed and scope) scope(ed, false);
      // A trap run at the prompt that ended in an error, an interrupt or a
      // `return` doesn't reach the line being typed (zsh resets errflag
      // and retflag there).
      bool returned = executor.end_prompt_trap();
      if ((ctx.aborting or returned) and not ctx.exiting) {
        // (The trap's output ends a line of its own, as zsh's, and the
        // prompt is drawn again below it; an error's message, `${x?}`'s,
        // already ended one.)
        if (not ctx.hard_error) s::fputc('\n', stderr);
        ed.forget_display();
        printed = true;
        // (Without the line editor a command being read is dropped, once the
        // line under way is in: zsh's inputline, its errflag.)
        if (plain and ctx.aborting and ed.drop_command()) ctx.zle->trap_break = ctx.last_exit;
        ctx.aborting = ctx.abort_line = ctx.interrupt = ctx.intr_echoed = ctx.lookup_error = false;
        ctx.hard_error = ctx.hard_only = false;
        ctx.end_trap_abort();
      }
      if (opts.monitor() and opts.get(jfsh::OPT_NOTIFY) and ctx.jobs.has_changes()) {
        if (not printed and not reported) ed.trash();
        executor.report_jobs(false, true);
        printed = true;
      }
      printed = printed or reported;
      s::fflush(nullptr);
      quit = ctx.exiting;
      // (A hangup or $TMOUT is zsh's zexit(…, ZEXIT_SIGNAL): the logout files
      // and zshexit run.)
      if (quit and not ctx.signal_exit) ctx.loop.exit_in_editor = true;
      return printed;
    };
    editor.set_wake([] { return jfsh::Signals.wake_fd_now(); },
                    [&](bool& quit) { return ctx.zle->on_wake(editor, quit); });

    // The interrupt key in the line editor (the prompt, PS2, isearch, vared)
    // acts as zsh's SIGINT handler there:
    // an ignored INT does nothing, a trapped one runs its trap (the signal
    // goes through the shell's own handler and wakes the editor), and only
    // an untrapped one ends the line.
    // A trap that fails (a TRAPINT returning non-zero) ends the line as an
    // interrupt would, with its status in $? (zsh's dotrap leaves errflag).
    ctx.zle->on_interrupt = [&](jfsh::Editor& ed) {
      auto action = jfsh::Signals.traps().get(SIGINT).action;
      if (action == jfsh::TrapAction::Ignore) return false;
      if (action != jfsh::TrapAction::Command and action != jfsh::TrapAction::Function)
        return true;
      // zsh runs the trap from its signal handler: its output goes where
      // the cursor is, the line staying; only what changed is drawn after.
      ed.suspend();
      ::kill(::getpid(), SIGINT);
      auto& scope = ctx.zle->hooks.trap_scope;
      if (scope) scope(ed, true);
      executor.handle_signals();
      if (scope) scope(ed, false);
      bool returned = executor.end_prompt_trap();
      s::fflush(nullptr);
      // An `exit` in the trap leaves at once (zsh's zexit from the
      // handler): the read ends and the loop goes no further.
      // (Under vared a command is running, and zsh's exit is the usual one.)
      if (ctx.exiting) {
        if (&ed == &editor) {
          if (not ctx.signal_exit) ctx.loop.exit_in_editor = true;
          ed.quit();
        }
        return true;
      }
      ed.resume();
      if (not (ctx.aborting or returned)) return false;
      ctx.zle->trap_break = ctx.last_exit;
      ctx.aborting = ctx.abort_line = ctx.interrupt = ctx.intr_echoed = ctx.lookup_error = false;
      ctx.hard_error = ctx.hard_only = false;
      ctx.end_trap_abort();
      return true;
    };

    // CHECK_JOBS: the first attempt to exit with stopped (or, with
    // CHECK_RUNNING_JOBS, running) jobs only warns.  Exiting again right
    // away, or after `jobs`, goes ahead (LoopState::stop_msg).  An `exit`
    // is checked as it runs (exit_refused); this is for the other ways
    // out (Ctrl-D, an exit a trap at the prompt left).
    int  line_no       = 1;   // the next line's number, for $LINENO
    int  eofs_ignored  = 0;   // Ctrl-Ds under IGNORE_EOF since the last command
    auto exit_blocked = [&] {
      if (not jfsh::exit_refused(ctx)) return false;
      // The `exit` that didn't leave has status 0, as in zsh.
      ctx.last_exit = 0;
      return true;
    };

    for (;;) {
      // $LINENO is the next line's between commands, as zsh's lexer has it.
      if (not (ctx.exiting and ctx.exit_now)) ctx.lineno = static_cast<s::uint32_t>(line_no);
      // The terminal as the shell keeps it: what the last command left set
      // (`stty intr ^X`), with echo and canonical input back when ZLE
      // reads the line (as zsh's zsetterm; without it, as they are).
      editor.set_use_zle(opts.get(jfsh::OPT_ZLE));
      if (opts.get(jfsh::OPT_ZLE)) jfsh::Signals.sanitize_shell_modes();
      jfsh::Signals.restore_shell_modes();
      // 1–2. Run traps, reap jobs and report the ones that changed.
      executor.handle_signals();
      // (PROMPT_SP first: zsh's preprompt marks an unfinished line before
      // the notices and precmd; not when a trap is making the shell exit.)
      if (not ctx.exiting) editor.prompt_sp();
      if (opts.monitor()) executor.report_jobs();
      // (Every error, `${x?}`'s too: zsh's loop resets errflag.)
      ctx.aborting = ctx.line_suspended = ctx.hard_error = ctx.hard_only = false;
      ctx.end_trap_abort();
      (void)executor.end_prompt_trap();
      if (ctx.exiting) {   // SIGHUP, or an EXIT-ing trap
        if (not exit_blocked()) break;
        ctx.exiting = false;
      }
      // (An `exit` that was refused isn't going on.)
      ctx.source_depth = 0;
      ctx.loop.exit_pending = false;
      // 3–4. precmd, periodic, sched, mail.
      jfsh::before_prompt(executor, s::time(nullptr));
      ctx.aborting = false;
      ctx.end_trap_abort();
      if (ctx.exiting) {
        if (not exit_blocked()) break;
        ctx.exiting = false;
      }

      // The history settings as they are now; with SHARE_HISTORY, what
      // other shells added.
      auto hist_opts = jfsh::history_options(ctx);
      history.set_options(hist_opts);
      if (hist_opts.share and not hist_opts.histfile.empty())
        (void)history.sync(hist_opts.histfile);

      // 5–6. The prompt, from $PS1 as it is now, and the line.
      prompt_renderer.reload();
      editor.set_prebuffer({});
      auto line_opt = editor.read_line();
      if (not line_opt) {   // EOF or hangup
        // IGNORE_EOF: the tenth Ctrl-D in a row exits (zsh's noexitct).
        // Read without ZLE, the message is the loop's, not for the tenth
        // (zerrnam, no bell).
        if (not ctx.exiting and editor.eof_ignored() and ++eofs_ignored < 10) {
          if (editor.plain_eof()) {
            s::fprintf(stderr, "%s: use '%s' to %s.\n", jfsh::shell_name().c_str(),
                       opts.login() ? "logout" : "exit", opts.login() ? "logout" : "exit");
            s::fflush(stderr);
          }
          continue;
        }
        if (ctx.exiting or not exit_blocked()) break;
        continue;
      }
      // The line was dropped: by the interrupt key, $? is 130 (zsh's SIGINT
      // handler sets lastval); by send-break, the parser's error leaves 1
      // unless $? already says something went wrong (zsh's loop).
      auto interrupted = [&] {
        if (ctx.exiting)              return;
        if (auto& tb = ctx.zle->trap_break; tb) ctx.last_exit = *s::exchange(tb, s::nullopt);
        else if (not editor.sent_break()) ctx.last_exit = 128 + SIGINT;
        else if (ctx.last_exit == 0)  ctx.last_exit = 1;
      };
      if (editor.interrupted()) {
        interrupted();
        continue;
      }

      str line = s::move(*line_opt);
      // VERBOSE: each line as it is read, before history expansion.
      auto echo = [&](const str& text) {
        if (not opts.get(jfsh::OPT_VERBOSE)) return;
        s::fprintf(stderr, "%s\n", text.c_str());
        s::fflush(stderr);
      };
      echo(line);
      // $LINENO counts the lines read, as zsh's lexer does; the editor may give
      // several at once.
      auto count_lines = [&](const str& text) {
        line_no += 1 + static_cast<int>(s::count(text.begin(), text.end(), '\n'));
      };
      int first_line = line_no;
      // zshaddhistory sees each line read (an empty one too) before it
      // goes into the history; a history it pushes with `fc -p` goes once
      // the line is in, unsaved (zsh's hend and pophiststack).
      s::size_t hist_depth = history.stack_depth();
      auto end_hist_hook = [&] {
        while (history.stack_depth() > hist_depth and jfsh::hist_stack_pop(ctx, false)) {}
      };
      // A hard error in the hook (`${x?}`) drops the line, unrun and
      // unsaved, $? as it was (zsh's hend clears only ERRFLAG_ERROR).
      auto hook_dropped = [&] {
        if (not ctx.hard_error) return false;
        ctx.hard_error = ctx.hard_only = ctx.aborting = false;
        end_hist_hook();
        return true;
      };
      if (line.empty()) {
        ++line_no;
        (void)jfsh::add_history_hook(executor, "\n");
        if (not hook_dropped()) end_hist_hook();
        continue;
      }
      // An unfinished `if`, loop, quote or here-document goes on over the
      // next lines, read after PS2.  Ctrl-C there drops the whole command.
      bool comments = opts.get(jfsh::OPT_INTERACTIVECOMMENTS);
      // A line as it goes into the history: HIST_REDUCE_BLANKS closes up
      // the blanks between its words (zsh's histreduceblanks in hend).
      auto history_text = [&](const str& text) {
        const jfsh::AliasTable* aliases = opts.get(jfsh::OPT_ALIASES) ? &ctx.aliases : nullptr;
        return jfsh::HistoryManager::hend_text(
            text, hist_opts.reduce_blanks ? jfsh::word_spans(text, comments, aliases) : s::nullopt,
            hist_opts);
      };
      // Bang history, on each line as it is read (zsh's histsubchar, as
      // the lexer reads): a here-document's body is left alone, quotes
      // go on from line to line, and any line can be ^old^new.
      jfsh::HistExpansion expanded;
      jfsh::HistQuoting hist_quote;
      bool hist_failed = false;
      auto expand = [&](const str& text, s::string_view before) {
        auto r = history.expand_line(text, before, true, hist_quote);
        if (not r) {
          if (not r.error().message.empty())
            jfsh::zwarn(r.error());
          ctx.last_exit = 1;
          hist_failed = true;
          return text;
        }
        hist_quote          = s::move(r->quoting);
        expanded.changed    = expanded.changed or r->changed;
        expanded.print_only = expanded.print_only or r->print_only;
        return r->text;
      };
      line = expand(line, {});
      count_lines(line);
      // The line is parsed as it is read: where the parser needs another one
      // it asks for it at PS2, whose %_ shows what the lexer and parser are
      // inside (zsh's cmdstack), until there are no more.
      jfsh::StringInputSource input{line + '\n', first_line};
      str reading;
      str dropped;   // the lines read before the interrupt key at PS2
      input.on_more([&](str& text) {
        jfsh::LexSuspend suspended;
        if (editor.prebuffer().empty()) editor.add_prebuffer(line);
        jfsh::CmdStackScope constructs{ctx.cmdstack};
        ctx.cmdstack = reading;
        auto more = editor.read_line(/*continuation=*/true);
        if (not more) {
          // $TMOUT ran out, or a hangup: the shell exits, the command
          // unread (zsh exits from the signal handler).
          if (ctx.exiting) line.clear();
          return false;
        }
        if (editor.interrupted()) {
          interrupted();
          dropped = s::exchange(line, {});
          return false;
        }
        echo(*more);
        line += '\n';
        str next = expand(*more, line);
        count_lines(next);
        if (hist_failed) return false;
        editor.add_prebuffer(next);
        line += next;
        (text += next) += '\n';
        return true;
      });
      jfsh::Result<jfsh::ProgRef> prog;
      bool first_bad = false;
      if (not hist_failed) {
        auto* outer = s::exchange(jfsh::ReadCmdStack, &reading);
        prog = executor.parse_input(input, first_bad);
        jfsh::ReadCmdStack = outer;
      }
      if (ctx.exiting and line.empty()) break;
      if (hist_failed) continue;
      // What was read goes into the history, unless not even a word was
      // whole (zsh's hend, where loop() comes to after the error).
      if (not dropped.empty()) {
        int hook = jfsh::add_history_hook(executor, dropped + "\n");
        if (hook_dropped()) continue;
        bool any_word = dropped.find_first_not_of(" \t\n\\") != str::npos;
        if (any_word and not first_bad) history.add(history_text(dropped), 0, hook);
        end_hist_hook();
      }
      if (line.empty()) continue;

      // An expanded line is shown before it runs; with HIST_VERIFY it
      // comes back to be edited instead, and :p only shows it (and keeps
      // it in the history).
      expanded.text = line;
      if (expanded.changed) {
        if (hist_opts.verify and not expanded.print_only) {
          ctx.zle->next_buffer = line;
          continue;
        }
        s::fprintf(stderr, "%s\n", line.c_str());
        if (expanded.print_only) {
          int hook = jfsh::add_history_hook(executor, line + "\n");
          if (hook_dropped()) continue;
          history.add(history_text(line), 0, hook);
          end_hist_hook();
          continue;
        }
      }
      // The line is in the history before it runs, as in zsh: `history`
      // and $HISTCMD see it.  Written at once (INC_APPEND_HISTORY,
      // SHARE_HISTORY) only with $SAVEHIST, as zsh's savehistfile.
      int hook = jfsh::add_history_hook(executor, line + "\n");
      if (hook_dropped()) continue;
      // System 1 routing
      auto decision = router.classify(line, prog.has_value());
      hist_opts = jfsh::history_options(ctx);
      str stored = history_text(line);
      // (A line whose first word is a parse error isn't kept: zsh's hend wants
      // two words.)
      bool kept = not first_bad or decision.is_agent();
      ctx.hist_line = kept ? history.add(stored, 0, hook) : 0;
      // (zsh's hend sees the program.)
      if (prog and hist_opts.no_functions and ctx.hist_line and defines_function(**prog))
        history.make_transient(ctx.hist_line);
      bool inc_append = not hist_opts.histfile.empty() and hist_opts.savehist > 0
          and (hist_opts.share or opts.get(jfsh::OPT_INCAPPENDHISTORY));
      if (inc_append and ctx.hist_line)
        (void)history.save(hist_opts.histfile, jfsh::HistSave::Incremental);
      end_hist_hook();
      s::time_t started = s::time(nullptr);

      if (decision.is_agent()) {
        auto result = agent->handle(line,
            [](s::string_view chunk) {
              s::fwrite(chunk.data(), 1, chunk.size(), stdout);
              s::fflush(stdout);
            });
        if (not result) {
          s::fprintf(stderr, "jfsh: agent error: %s\n", result.error().message.c_str());
          ctx.last_exit = 1;
        } else {
          s::putchar('\n');
          ctx.last_exit = 0;
        }
      } else {
        // 7–8. The line is parsed, preexec sees it, then it runs; $? and
        // ZERR come from the executor.
        if (not prog) {
          executor.report_parse_error(prog.error());
          // (zsh's loop: a status that isn't 0 stays.)
          if (ctx.last_exit == 0) ctx.last_exit = 1;
        } else {
          // $1 is the line as read and history-expanded, as the history
          // has it (HIST_REDUCE_BLANKS): zsh keeps it in the ring while it
          // runs even when the history then drops it.
          jfsh::before_exec(executor, stored, **prog);
          // An error in preexec doesn't stop the command, an interrupt or
          // `${x?}` does (zsh's loop clears ERRFLAG_ERROR).
          if (ctx.aborting and not ctx.interrupt and not ctx.hard_error) {
            ctx.aborting = ctx.abort_line = false;
            ctx.end_trap_abort();
          }
          // (zsh's loop, after preexec: a warning, or `jobs`, lets the exit
          // go ahead up to the next line.)
          if (ctx.loop.stop_msg > 0) --ctx.loop.stop_msg;
          // An `exit` leaves $? as it was, for the logout files.
          if (not ctx.exiting)
            if (int rc = executor.exec_parsed(**prog); not ctx.exiting) ctx.last_exit = rc;
        }
        // Ctrl-C: the terminal echoed ^C; start the prompt on a new line.
        if (s::exchange(ctx.intr_echoed, false)) s::fputc('\n', stderr);
      }
      // A line that ends the shell never finishes (zsh exits from it): the
      // exit leaves it as it is.
      if (ctx.hist_line and not ctx.exiting) {
        history.set_last_elapsed(static_cast<s::uint32_t>(s::time(nullptr) - started));
        // INC_APPEND_HISTORY_TIME: written once it is done, with its time.
        if (opts.get(jfsh::OPT_INCAPPENDHISTORYTIME) and not opts.get(jfsh::OPT_INCAPPENDHISTORY)
            and not hist_opts.share and not hist_opts.histfile.empty() and hist_opts.savehist > 0)
          (void)history.save(hist_opts.histfile, jfsh::HistSave::Incremental);
      }
      if (not ctx.exiting) ctx.hist_line = 0;

      if (ctx.exiting) {
        if (not exit_blocked()) break;
        ctx.exiting = false;
        continue;
      }
      eofs_ignored = 0;
      // -t: after one line the shell runs its EXIT trap and leaves at once
      // (zsh's loop: dotrap, realexit), without the rest of zexit.
      if (opts.get(jfsh::OPT_SINGLECOMMAND)) {
        ctx.loop.real_exit = true;
        int rc = executor.run_exit_trap(ctx.last_exit, false, true);
        s::fflush(nullptr);
        return rc;
      }
    }

    // HUP: jobs left running get SIGHUP (stopped ones too, with SIGCONT,
    // after a hangup).
    if (jfsh::Signals.job_control() and not ctx.loop.real_exit)
      if (int n = jfsh::hangup_jobs(ctx); n > 0)
        jfsh::zwarnf("warning: %d jobs SIGHUPed", n);
  } else {
    // The parser asks for the lines a command needs.  As zsh's shingetline,
    // fd 0 is read without buffering, so what the script runs (`read`,
    // `cat`, `exec <f`) gets the lines after the current one: a file a block
    // at a time, the rest given back with lseek, a pipe a byte at a time.
    executor.set_top_command_hook(
        [&](const jfsh::CompiledProgram& prog) { jfsh::before_exec(executor, {}, prog); });
    bool seekable = ::lseek(STDIN_FILENO, 0, SEEK_CUR) >= 0;
    auto get_line = [&](str& text) {
      s::size_t had = text.size();
      char b[4096];
      for (;;) {
        ssize_t n = ::read(STDIN_FILENO, b, seekable ? sizeof b : 1);
        if (n < 0 and errno == EINTR) continue;
        if (n <= 0) return text.size() > had;
        auto len = static_cast<s::size_t>(n);
        if (const void* nl = s::memchr(b, '\n', len)) {
          s::size_t k = static_cast<s::size_t>(static_cast<const char*>(nl) - b) + 1;
          text.append(b, k);
          if (k < len) ::lseek(STDIN_FILENO, -static_cast<off_t>(len - k), SEEK_CUR);
          return true;
        }
        text.append(b, len);
      }
    };
    jfsh::StringInputSource input{{}};
    input.on_more(get_line);
    (void)executor.take_top_return();   // not one a startup file left
    do {
      // Read as a script is, with its rules: an alias defined on one line
      // applies on the next, and a fatal error that leaves status 0 exits
      // with 1.  After a parse error the next line is read (zsh's loop).
      ctx.last_exit = executor.exec_lines(input, true);
      input.forget_read();
      // Between commands $LINENO is where reading has got to, blank lines
      // included (an EXIT trap at the end sees the line after the last).
      if (not (ctx.exiting and ctx.exit_now)) ctx.lineno = static_cast<s::uint32_t>(input.line());
      // A `return` at the top ends the script, as it ends a file.
    } while (not input.ended() and not ctx.exiting and not executor.take_top_return());
  }

  return finish(ctx.last_exit);
}
