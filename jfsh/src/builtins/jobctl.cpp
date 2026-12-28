// Job control and trap builtins: trap, jobs, fg, bg, wait, disown, kill.
// Messages and output formats follow zsh 5.9.

#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/parser/parser.h>

namespace jfsh {

namespace {

str trap_function_name(int sig) {
  return str("TRAP") + SignalTable::sig_to_name(sig);
}

// zsh lists traps as EXIT, the real signals in order, then ZERR and DEBUG.
vec<int> trap_listing_order() {
  vec<int> order{SIGEXIT};
  for (int sig = 1; sig <= MAX_SIG; ++sig) order.push_back(sig);
  order.push_back(SIGZERR);
  order.push_back(SIGDEBUG);
  return order;
}

str lower_first(const char* msg) {
  str s = msg;
  if (not s.empty()) s[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(s[0])));
  return s;
}

// Calls `fn` for each job named by `specs` (the current job when there
// are none), in order; a spec that names no job gets zsh's message, and
// the status becomes 127 (1 for the missing current job).
// `table`: where the jobs are looked up, the shell's own by default.
void for_each_named(const char* name, vec<str> specs, ExecContext& ctx, int& rc,
                    const func<void(int)>& fn, const JobTable* table = nullptr) {
  bool implicit = specs.empty() or (specs.size() == 1 and specs[0] == "--");
  if (not specs.empty() and specs[0] == "--") specs.erase(specs.begin());
  if (implicit) specs = {"%%"};
  for (const auto& spec : specs) {
    auto id = (table ? *table : ctx.jobs).find(spec);
    if (not id) {
      // Under POSIX_BUILTINS without a word (zsh's getjob); with no job
      // named, bin_fg's own `no current job`.
      if (not ctx.opts.get(OPT_POSIXBUILTINS))
        zwarnnam(name, implicit and id.error().message.ends_with(": no such job")
                           ? str("no current job") : id.error().message);
      rc = implicit ? 1 : 127;
      continue;
    }
    fn(*id);
  }
}

// `%1` naming a subshell's own job 1 (JobTable::own_slot); a bare `1` is
// no job spec (zsh's getjob), and to wait and kill a pid.
bool names_own_slot(const ExecContext& ctx, strv spec) {
  return spec == "%1" and ctx.jobs.own_slot(1);
}

}  // namespace

// ---- trap ------------------------------------------------------------------

// trap                  list the traps
// trap -                reset every trap
// trap SIG …            reset these (the first word is a signal)
// trap - SIG …          reset these
// trap '' SIG …         ignore these
// trap cmd SIG …        run cmd on these
int builtin_trap(vec<str>& args, ExecContext& ctx) {
  s::size_t i = 1;
  if (i < args.size() and args[i] == "--") ++i;
  auto& traps = ctx.signals.traps();

  if (i >= args.size()) {
    for (int sig : trap_listing_order()) {
      const Trap& t = traps.get(sig);
      if (t.action == TrapAction::Function) {
        str name = trap_function_name(sig);
        if (auto fn = ctx.functions.find(name); fn != ctx.functions.end())
          s::printf("%s\n", function_text(name, *fn->second).c_str());
        else if (ctx.autoloads.contains(name))   // not loaded yet
          s::printf("%s () {\n\t# undefined\n\t%s\n}\n", name.c_str(),
                    autoload_stub_body(ctx, name).c_str());
        continue;
      }
      if (t.action != TrapAction::Command and t.action != TrapAction::Ignore) continue;
      // The command as it was parsed, as zsh's getpermtext gives it.
      str text = t.prog ? program_text(*t.prog) : t.command;
      s::printf("trap -- %s %s\n", shell_quote(text).c_str(),
                t.alias ? "ERR" : SignalTable::sig_to_name(sig));
    }
    return 0;
  }

  // The TRAPxxx function goes with the trap, also one marked for autoload.
  auto drop_function = [&](int sig) {
    if (traps.get(sig).action != TrapAction::Function) return;
    ctx.functions.erase(trap_function_name(sig));
    ctx.autoloads.erase(trap_function_name(sig));
  };
  auto reset = [&](int sig) {
    drop_function(sig);
    ctx.signals.set_trap(sig, TrapAction::Default);
  };

  // (Of a word that starts with a number only that counts: zsh's getsignum.)
  auto signum = [](strv s) {
    auto digit = [](char c) { return s::isdigit(static_cast<unsigned char>(c)); };
    if (not s.empty() and digit(s[0])) s = s.substr(0, s.find_first_not_of("0123456789"));
    return SignalTable::name_to_sig(s);
  };
  str action = args[i];
  bool first_is_signal = action != "-" and signum(action).has_value();
  if (not first_is_signal) ++i;
  if (i >= args.size()) {
    // `trap -` resets everything; an action with no signal does nothing.
    if (action == "-")
      for (int sig : trap_listing_order())
        if (traps.get(sig).action != TrapAction::Default) reset(sig);
    return 0;
  }

  // The command is parsed now, once: one that doesn't parse sets no trap.
  ProgRef prog;
  if (not first_is_signal and action != "-" and not action.empty()) {
    auto parsed = ctx.executor->parse_string(action);
    if (not parsed) {
      ctx.executor->report_parse_error(parsed.error());
      zwarnnamf("trap", "couldn't parse trap command");
      return 1;
    }
    prog = s::move(*parsed);
    prog->keeps_patterns = true;   // kept by the trap, as zsh's dupeprog
  }
  for (; i < args.size(); ++i) {
    auto sig = signum(args[i]);
    if (not sig) {   // (those after it are left)
      zwarnnamf("trap", "undefined signal: %s", args[i].c_str());
      return 1;
    }
    if (first_is_signal or action == "-") {
      reset(*sig);
      continue;
    }
    // A trap set with `trap` replaces a TRAPxxx function.
    drop_function(*sig);
    if (action.empty()) ctx.signals.set_trap(*sig, TrapAction::Ignore);
    else                ctx.signals.set_trap(*sig, TrapAction::Command, action, prog,
                                         args[i] == "ERR" or args[i] == "SIGERR");
  }
  return 0;
}

// ---- jobs ------------------------------------------------------------------

// jobs [-dlprs] [job …]: -l adds pids, -p shows process groups, -d the
// directory each started in, -r and -s list only running or stopped jobs.
// Finished jobs are listed once.
int builtin_jobs(vec<str>& args, ExecContext& ctx) {
  ctx.loop.stop_msg = 2;   // an exit right after goes ahead (zsh's bin_fg)
  ctx.signals.reap(ctx.jobs);   // list what is true now
  bool long_fmt = ctx.opts.get(OPT_LONGLISTJOBS);
  bool pgid = false, running = false, stopped = false, dirs = false;
  s::size_t i = 1;
  for (; i < args.size() and args[i].size() > 1 and args[i][0] == '-'; ++i) {
    if (args[i] == "--") { ++i; break; }
    // A digit after the `-` is no option (zsh's execbuiltin).
    if (s::isdigit(static_cast<unsigned char>(args[i][1]))) break;
    for (char c : strv(args[i]).substr(1)) {
      switch (c) {
        case 'l': long_fmt = true;
        break; case 'd': dirs    = true;
        break; case 'p': pgid    = true;
        break; case 'r': running = true;
        break; case 's': stopped = true;
        break; default:
          zwarnnamf("jobs", "bad option: -%c", c);
          return 1;
      }
    }
  }
  // (After the options, as zsh's bin_fg runs scanjobs.)
  if (ctx.executor) ctx.executor->scan_jobs();
  ctx.jobs.check_current();
  if (not ctx.opts.monitor()) ctx.jobs.forget_finished_async();
  // A subshell without job control of its own lists the jobs of the shell
  // it was forked from, as they were then (zsh's oldjobtab), when there
  // were any; job specs name them too.
  const bool parents = not ctx.parent_jobs.empty();
  JobTable& table = parents ? ctx.parent_jobs : ctx.jobs;
  int rc = 0;
  // (Job specs look there whenever zsh's oldjobtab is set; under job
  // control `%1` is the subshell's own job, with nothing to list.)
  JobTable& named = ctx.jobs_copied ? ctx.parent_jobs : ctx.jobs;
  auto list = [&](int id) {
    auto found = table.get(id);
    if (not found) return;
    Job& j = found->get();
    if (running and not j.is_running()) return;
    if (stopped and not j.is_stopped()) return;
    if (j.flags & JOB_DISOWNED) return;
    s::printf("%s\n", table.format(j, long_fmt, pgid).c_str());
    // -d: where it was started (zsh's printjob with lng & 4).
    if (dirs) {
      const str& dir = not j.pwd.empty() ? j.pwd : ctx.params.pwd();
      s::printf("(pwd : %s)\n", tilde_abbrev(ctx.params, dir).c_str());
    }
    s::fflush(stdout);
    j.flags &= ~(JOB_CHANGED | JOB_BGSUPER);
    if (j.is_done() and not parents) ctx.jobs.remove(id);
  };
  // The subshell's own job (zsh's clearjobtab's) has no line, but -d
  // shows its directory (zsh's printjob of a job without processes).
  auto list_own = [&] {
    if (dirs and (running or not stopped))
      s::printf("(pwd : %s)\n", tilde_abbrev(ctx.params, ctx.jobs.own_pwd()).c_str());
  };
  if (i < args.size()) {
    vec<str> specs{args.begin() + static_cast<s::ptrdiff_t>(i), args.end()};
    // (The subshell's own job, where specs name its jobs.)
    if (ctx.opts.monitor() or not ctx.jobs_copied)
      s::erase_if(specs, [&](const str& spec) {
        if (not names_own_slot(ctx, spec)) return false;
        list_own();
        return true;
      });
    if (specs.empty()) return 0;
    for_each_named("jobs", s::move(specs), ctx, rc, list, &named);
  } else {
    if (not parents and ctx.jobs.own_slot(1)) list_own();
    for (int id : table.ids()) {
      const Job& j = table.get(id)->get();
      if (j.is_async() or j.is_stopped()) list(id);
    }
  }
  return rc;
}

// ---- fg / bg ---------------------------------------------------------------

static int fg_bg(vec<str>& args, ExecContext& ctx, bool fg) {
  const char* name = fg ? "fg" : "bg";
  // zsh's bin_fg starts with scanjobs under NO_NOTIFY.
  if (ctx.executor) ctx.executor->scan_jobs();
  ctx.jobs.check_current();
  if (not ctx.signals.job_control()) {
    zwarnnamf(name, "no job control in this shell.");
    return 1;
  }
  int rc = 0;
  for_each_named(name, {args.begin() + 1, args.end()}, ctx, rc, [&](int id) {
    auto found = ctx.jobs.get(id);
    if (not found or ctx.aborting) return;
    if (not fg and found->get().is_running()) {
      zwarnnamf("bg", "job already in background");
      rc = 1;
      return;
    }
    rc = resume_job(ctx, id, fg);
  });
  return rc;
}

int builtin_fg(vec<str>& args, ExecContext& ctx) { return fg_bg(args, ctx, true); }
int builtin_bg(vec<str>& args, ExecContext& ctx) { return fg_bg(args, ctx, false); }

// ---- wait ------------------------------------------------------------------

namespace {

// A trapped signal (or Ctrl-C under job control) cut the wait short.
bool wait_interrupted(const ExecContext& ctx) {
  return ctx.signals.pending_trapped(SIGCHLD) != 0
      or (ctx.signals.job_control() and ctx.signals.pending(SIGINT));
}

// Forgets a finished job once `wait` has handed out its status.  Its
// processes' statuses stay for one `wait PID` each, as in zsh (`wait;
// wait $!`).
void drop_if_done(ExecContext& ctx, int jid) {
  auto found = ctx.jobs.get(jid);
  if (not found or not found->get().is_done()) return;
  // A change not reported yet (NO_NOTIFY) is for the next prompt.
  if (ctx.executor and ctx.executor->job_control() and (found->get().flags & JOB_CHANGED))
    return;
  ctx.jobs.remove(jid);
}

// zsh's zwaitjob reports the job if it changed before the wait began; as
// it ends meanwhile, update_job reports it only under NOTIFY.
void report_before_wait(ExecContext& ctx, int jid) {
  if (auto found = ctx.jobs.get(jid); found and (found->get().flags & JOB_BGSUPER)) {
    found->get().flags &= ~JOB_BGSUPER;
    found->get().flags |= JOB_CHANGED;
  }
  if (ctx.executor) ctx.executor->report_job(jid);
}
void report_after_wait(ExecContext& ctx, int jid) {
  if (ctx.executor and ctx.opts.get(OPT_NOTIFY)) ctx.executor->report_job(jid);
}

// Waits for every process of job `jid`; its status, or 128 + a signal.
int wait_job(ExecContext& ctx, int jid) {
  auto found = ctx.jobs.get(jid);
  if (not found) return ctx.jobs.own_slot(jid) ? 0 : 127;
  Pid last = found->get().procs.empty() ? 0 : found->get().procs.back().pid;
  // Still the job (a trap may have started another with its number); a
  // superjob turns into the shell that went on after it, which is waited
  // for in its place.
  Pid shell = found->get().super_pid;
  // A job that finished and was forgotten meanwhile (reported under
  // NOTIFY, or a CHLD trap's handling without MONITOR): the status its
  // last process left, a superjob's shell's once it ran.
  auto gone = [&] {
    auto st = shell > 0 ? ctx.jobs.take_remembered(shell) : s::nullopt;
    if (not st) st = ctx.jobs.take_remembered(last);
    return st ? *st : 127;
  };
  auto same = [&] {
    auto f = ctx.jobs.get(jid);
    if (not f or f->get().procs.empty()) return false;
    Pid now = f->get().procs.back().pid;
    return now == last or (shell > 0 and now == shell);
  };
  report_before_wait(ctx, jid);
  // Each process still running, looked up afresh each time: a superjob's
  // processes become the stages and the shell that goes on after them.
  for (;;) {
    auto f = ctx.jobs.get(jid);
    if (not f or not same()) return gone();
    const auto& procs = f->get().procs;
    s::size_t i = 0;
    while (i < procs.size() and (procs[i].done() or procs[i].stopped())) ++i;
    if (i == procs.size()) break;
    int rc = wait_background_process(ctx, jid, i);
    if (wait_interrupted(ctx)) return rc;
    if (not same()) return gone();
  }
  found = ctx.jobs.get(jid);
  int rc = found->get().is_stopped()
         ? 128 + found->get().procs.front().stop_sig
         : found->get().exit_status();   // the last process's, as zsh's wait
  report_after_wait(ctx, jid);
  drop_if_done(ctx, jid);
  return rc;
}

}  // namespace

// The body of `wait` (builtin_wait).
static int wait_for(vec<str>& args, ExecContext& ctx) {
  if (args.size() > 1 and args[1] == "--") args.erase(args.begin() + 1);
  if (args.size() <= 1) {
    // The subshell's own job 1 first, which has nothing to wait for (zsh's
    // zwaitjob deletes it).
    if (ctx.jobs.own_slot(1)) ctx.jobs.own_slot_waited();
    for (int id : ctx.jobs.ids()) {
      auto found = ctx.jobs.get(id);
      if (not found or not found->get().is_async()) continue;
      int rc = wait_job(ctx, id);
      if (wait_interrupted(ctx)) return rc;
    }
    return 0;
  }
  int rc = 0;
  for (s::size_t i = 1; i < args.size(); ++i) {
    const str& arg = args[i];
    // Digits and minuses are a pid, as atoi reads it (zsh's isanum).
    if (not arg.empty() and arg.find_first_not_of("0123456789-") == str::npos) {
      Pid pid = static_cast<Pid>(s::atoi(arg.c_str()));
      int jid = 0;
      s::size_t idx = 0;
      for (int id : ctx.jobs.ids()) {
        const auto& procs = ctx.jobs.get(id)->get().procs;
        for (s::size_t k = 0; k < procs.size(); ++k)
          if (procs[k].pid == pid) { jid = id; idx = k; }
      }
      if (jid) {
        report_before_wait(ctx, jid);
        rc = wait_background_process(ctx, jid, idx);
        if (wait_interrupted(ctx)) return rc;
        // Forgotten meanwhile (a CHLD trap's handling): what it left.
        auto remembered = ctx.jobs.take_remembered(pid);
        if (rc == 127 and remembered) rc = *remembered;
        report_after_wait(ctx, jid);
        drop_if_done(ctx, jid);
      } else if (auto st = ctx.jobs.take_remembered(pid)) {
        rc = *st;
      } else {
        if (not ctx.opts.get(OPT_POSIXBUILTINS))
          zwarnnamf("wait", "pid %ld is not a child of this shell", static_cast<long>(pid));
        rc = 127;
      }
      continue;
    }
    // In a subshell of a shell with job control, zsh's oldjobtab is set:
    // no job of its can be waited for.  `%1` alone names the subshell's own
    // job, which there is nothing to wait for in.
    if (ctx.jobs_copied) {
      zwarnnamf("wait", "can't manipulate jobs in subshell");
      return 1;
    }
    auto id = names_own_slot(ctx, arg) ? Result<int>{1}
                                        : ctx.jobs.find(arg.starts_with('%') ? arg : "%" + arg);
    if (not id) {
      if (not ctx.opts.get(OPT_POSIXBUILTINS))
        zwarnnamf("wait", "%s", id.error().message.c_str());
      rc = 127;
      continue;
    }
    // The subshell's own job (`%1`, or a current job left there): nothing
    // to wait for, and gone after (zsh's zwaitjob deletes it).
    if (ctx.jobs.own_slot(*id) and not ctx.jobs.get(*id)) {
      ctx.jobs.own_slot_waited();
      rc = 0;
      continue;
    }
    rc = wait_job(ctx, *id);
    if (wait_interrupted(ctx)) return rc;
  }
  return rc;
}

// wait [pid | job …]: with no arguments waits for every background job
// and returns 0; otherwise returns the status of the last one named.
// A trapped signal ends the wait with 128 + its number.
int builtin_wait(vec<str>& args, ExecContext& ctx) {
  if (ctx.executor) ctx.executor->scan_jobs();
  ctx.jobs.check_current();
  bool waits = args.size() > 1;
  for (int id : ctx.jobs.ids()) waits = waits or ctx.jobs.get(id)->get().is_async();
  int rc = wait_for(args, ctx);
  if (wait_interrupted(ctx)) ctx.signal_in_builtin = true;
  // A signal whose own trap is running (this `wait` is in it) cut the wait
  // short, or was queued before the trap, and is dropped, as zsh's
  // ZSIG_IGNORED: the trap doesn't run again.  (Only when it waited.)
  if (waits and ctx.executor) ctx.executor->drop_trap_signals();
  return rc;
}

// ---- disown ----------------------------------------------------------------

// disown [job …]: forget the jobs (the current one by default), so they
// are not listed and get no SIGHUP when the shell exits.
// suspend [-f]: the shell stops itself (zsh's bin_suspend); a login shell
// only with -f.
int builtin_suspend(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "f", "", o)) return 1;
  if (o.next < args.size()) return builtin_error(args[0], "too many arguments");
  if (ctx.opts.login() and not o.has('f'))
    return builtin_error(args[0], "can't suspend login shell");
  s::fflush(nullptr);
  ctx.signals.suspend();
  return 0;
}

int builtin_disown(vec<str>& args, ExecContext& ctx) {
  if (ctx.executor) ctx.executor->scan_jobs();
  ctx.jobs.check_current();
  if (ctx.jobs_copied) {
    zwarnnamf("disown", "can't manipulate jobs in subshell");
    return 1;
  }
  int rc = 0;
  for_each_named("disown", {args.begin() + 1, args.end()}, ctx, rc, [&](int id) {
    auto found = ctx.jobs.get(id);
    if (not found) return;
    // AUTO_CONTINUE: a stopped job is continued first, as `bg` does it
    // (zsh's bin_fg turns the disown into a bg).
    bool autocont = found->get().is_stopped() and ctx.opts.get(OPT_AUTOCONTINUE);
    // A job a forked shell goes on after goes once that shell is
    // continued (zsh's STAT_DISOWN), and isn't warned about.
    if (found->get().super_pid > 0) {
      if (autocont) (void)resume_job(ctx, id, false);
      if (auto again = ctx.jobs.get(id)) again->get().flags |= JOB_DISOWNLATER;
      return;
    }
    if (autocont)
      (void)resume_job(ctx, id, false);
    else if (found->get().is_stopped())
      zwarnnamf("disown",
                "warning: job is suspended, use `kill -CONT -%d' to resume",
                static_cast<int>(found->get().pgid));
    ctx.jobs.remove(id, false);
  });
  return rc;
}

// ---- kill ------------------------------------------------------------------

namespace {

// zsh's zstrtol in base 10: blanks, a sign, digits.  `rest` is what
// follows; `used` says whether anything at all was taken.
struct Number {
  long long value = 0;
  strv      rest;
  bool      used  = false;
};

Number read_number(strv s) {
  Number n;
  s::size_t i = 0;
  while (i < s.size() and (s[i] == ' ' or s[i] == '\t')) ++i;
  bool neg = false;
  if (i < s.size() and (s[i] == '-' or s[i] == '+')) neg = s[i++] == '-';
  for (; i < s.size() and s::isdigit(static_cast<unsigned char>(s[i])); ++i)
    if (n.value < 1'000'000'000'000LL) n.value = n.value * 10 + (s[i] - '0');
  if (neg) n.value = -n.value;
  n.used = i > 0;
  n.rest = s.substr(i);
  return n;
}

str upper(strv s) {
  str u(s);
  for (char& c : u) c = static_cast<char>(s::toupper(static_cast<unsigned char>(c)));
  return u;
}

// A real signal's name, as kill takes it: case is ignored, and so is a
// leading SIG when `sig_any_case` (`kill -sigint`), else only "SIG"
// (`kill -l SIGINT`, not `kill -l sigint`).
opt<int> kill_signal_name(strv name, bool sig_any_case) {
  strv n = name;
  if (n.size() >= 3 and (sig_any_case ? upper(n.substr(0, 3)) == "SIG" : n.starts_with("SIG")))
    n.remove_prefix(3);
  auto sig = SignalTable::bare_name_to_sig(n, /*any_case=*/true);
  if (sig and is_real_signal(*sig)) return sig;
  return s::nullopt;
}

int unknown_signal(strv name) {
  zwarnnamf("kill", "unknown signal: SIG%.*s",
            static_cast<int>(name.size()), name.data());
  zwarnnamf("kill", "type kill -l for a list of signals");
  return 1;
}

// The number of failures, as zsh's kill returns it.
int failures(int n) { return n < 126 ? n : 1; }

int kill_list(const vec<str>& args, s::size_t i) {
  if (i >= args.size()) {
    str line;
    for (int sig = 1; sig <= MAX_SIG; ++sig) {
      const char* name = SignalTable::sig_to_name(sig);
      if (s::strcmp(name, "UNKNOWN") == 0) continue;
      if (not line.empty()) line += ' ';
      line += name;
    }
    s::printf("%s\n", line.c_str());
    return 0;
  }
  int errors = 0;
  for (; i < args.size(); ++i) {
    strv a = args[i];
    Number n = read_number(a);
    if (not n.used) {
      // A name: its number.
      if (auto sig = kill_signal_name(a, false)) {
        s::printf("%d\n", *sig);
        continue;
      }
      strv rest = a.starts_with("SIG") ? a.substr(3) : a;
      zwarnnamf("kill", "unknown signal: SIG%.*s",
                static_cast<int>(rest.size()), rest.data());
      ++errors;
    } else if (not n.rest.empty()) {
      zwarnnamf("kill", "unknown signal: SIG%.*s",
                static_cast<int>(n.rest.size()), n.rest.data());
      ++errors;
    } else {
      // A number is an exit status, as WIFSIGNALED / WTERMSIG read it:
      // 130 names INT.
      auto sig = static_cast<int>(n.value);
      int  low = sig & 0177;
      if (low != 0 and low != 0177) sig = low;
      const char* name = sig >= 1 and sig <= MAX_SIG ? SignalTable::sig_to_name(sig)
                                                     : "UNKNOWN";
      if (s::strcmp(name, "UNKNOWN") == 0) s::printf("%d\n", sig);
      else                                 s::printf("%s\n", name);
    }
  }
  s::fflush(stdout);
  return failures(errors);
}

}  // namespace

// kill [-s SIG | -n NUM | -SIG | -NUM] [-|--] pid|job …, kill -l [sig …]
// The parsing and messages are zsh's bin_kill.
int builtin_kill(vec<str>& args, ExecContext& ctx) {
  int sig = SIGTERM;
  s::size_t i = 1;
  if (i < args.size() and args[i].starts_with('-')) {
    strv a = args[i];
    if (a == "-l") return kill_list(args, i + 1);
    if (a == "-s" or a == "-n") {
      if (i + 1 >= args.size()) {
        zwarnnamf("kill", "%s: argument expected", args[i].c_str());
        return 1;
      }
      strv v = args[i + 1];
      if (a == "-n") {
        Number n = read_number(v);
        if (not n.rest.empty()) {
          zwarnnamf("kill", "invalid signal number: %s", args[i + 1].c_str());
          return 1;
        }
        sig = static_cast<int>(n.value);
      } else if (v.empty()) {
        zwarnnamf("kill", "-: signal name expected");
        return 1;
      } else if (v == "0") {
        sig = 0;
      } else if (auto named = kill_signal_name(v, true)) {
        sig = *named;
      } else {
        str u = upper(v);
        return unknown_signal(strv(u).starts_with("SIG") ? strv(u).substr(3) : strv(u));
      }
      i += 2;
    } else if (a != "--") {
      strv spec = a.substr(1);
      if (spec.empty()) {
        zwarnnamf("kill", "-: signal name expected");
        return 1;
      }
      if (s::isdigit(static_cast<unsigned char>(spec[0]))) {
        // A number goes to kill(2) as it is: `kill -99` fails there.
        Number n = read_number(spec);
        if (not n.rest.empty()) {
          zwarnnamf("kill", "invalid signal number: %s", args[i].c_str());
          return 1;
        }
        sig = static_cast<int>(n.value);
      } else if (auto named = kill_signal_name(spec, true)) {
        sig = *named;
      } else {
        str u = upper(spec);
        return unknown_signal(strv(u).starts_with("SIG") ? strv(u).substr(3) : strv(u));
      }
      ++i;
    }
  }
  if (i < args.size() and (args[i] == "--" or args[i] == "-")) ++i;
  if (i >= args.size()) {
    zwarnnamf("kill", "not enough arguments");
    return 1;
  }

  ctx.jobs.check_current();   // (zsh's bin_kill runs setcurjob first)
  int errors = 0;
  for (; i < args.size(); ++i) {
    const str& target = args[i];
    if (target.starts_with('%')) {
      // In a subshell the parent's jobs are found (zsh's selectjobtab),
      // but what zsh's killjb signals then is the subshell's own job of
      // that number: none.  Under job control, or where specs name the
      // subshell's jobs, `%1` is its own job.
      if ((ctx.opts.monitor() or not ctx.jobs_copied) and names_own_slot(ctx, target)) continue;
      bool parents = ctx.jobs_copied;
      auto id = (parents ? ctx.parent_jobs : ctx.jobs).find(target);
      if (id and parents) continue;
      if (not id) {
        if (not ctx.opts.get(OPT_POSIXBUILTINS))
          zwarnnamf("kill", "%s", id.error().message.c_str());
        ++errors;
        continue;
      }
      Job& j = ctx.jobs.get(*id)->get();
      if (auto r = signal_job(j, sig); not r) {
        zwarnnamf("kill", "kill %s failed: %s", target.c_str(),
                  lower_first(s::strerror(errno)).c_str());
        ++errors;
        continue;
      }
      // Running again from now on (zsh's killjb runs makerunning): an
      // `exit` right after doesn't take it for stopped.
      if (sig == SIGCONT and j.is_stopped()) {
        j.continued();
        continue;
      }
      // A stopped job can't act on most signals until it runs again.
      bool needs_cont = sig != 0 and sig != SIGKILL and sig != SIGCONT and sig != SIGSTOP
                    and sig != SIGTSTP and sig != SIGTTIN and sig != SIGTTOU;
      if (j.is_stopped() and needs_cont) (void)signal_job(j, SIGCONT);
      continue;
    }
    // zsh's isanum: digits and '-' only, read as atoi reads them.
    bool anum = not target.empty() and s::all_of(target.begin(), target.end(), [](char c) {
      return c == '-' or s::isdigit(static_cast<unsigned char>(c));
    });
    if (not anum) {
      zwarnnamf("kill", "illegal pid: %s", target.c_str());
      ++errors;
      continue;
    }
    long long value = read_number(target).value;
    if (value == ::getpid() or value == 0 or value == -::getpgrp()) ctx.signal_in_builtin = true;
    // A pid that doesn't fit is no process at all (zsh's atoi would wrap
    // it, possibly to -1: every process).
    int err = 0;
    if (value < INT32_MIN or value > INT32_MAX) err = ESRCH;
    else if (::kill(static_cast<Pid>(value), sig) != 0) err = errno;
    if (err) {
      zwarnnamf("kill", "kill %s failed: %s", target.c_str(),
                lower_first(s::strerror(err)).c_str());
      ++errors;
    }
  }
  return failures(errors);
}

}  // namespace jfsh
