// Job control: foreground waits under a terminal, fg/bg, signalling jobs,
// `wait` on background processes, and SIGHUP for jobs left behind.
// Mirrors the waitjob/killjb/bin_fg parts of zsh's jobs.c.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>

namespace jfsh {

// Where zsh's shout goes (Executor::write_tty), or stderr without one.
static void to_tty(ExecContext& ctx, const str& text) {
  if (ctx.executor) {
    ctx.executor->write_tty(text);
    return;
  }
  s::fputs(text.c_str(), stderr);
  s::fflush(stderr);
}

// What wait_foreground_job waits on: the job's process group, but a
// pipeline's processes one by one once the shell that went on after them
// (a superjob's, in a group of its own) is one of them.
static Pid wait_target(const Job& j) {
  if (not (j.flags & JOB_WASSUPER) or j.procs.size() < 2) return -j.pgid;
  for (const auto& p : j.procs)
    if (p.status == ProcStatus::Running) return p.pid;
  return -j.pgid;
}

int wait_foreground_job(ExecContext& ctx, int jid, bool nested, s::uint32_t from) {
  auto found = ctx.jobs.get(jid);
  if (not found) return 0;
  Job& j = found->get();
  auto& sig = ctx.signals;
  struct Waiting {
    ~Waiting() {
      ctx.waiting_jid     = outer;
      ctx.waiting_noprint = outer_noprint;
      if (ctx.executor) ctx.executor->end_foreground_wait(held);
    }

    ExecContext& ctx;
    int          outer;
    bool         outer_noprint;
    bool         held = false;   // begin_foreground_wait held SIGINT
  } waiting{ctx, s::exchange(ctx.waiting_jid, jid), ctx.waiting_noprint};
  ctx.waiting_noprint = ctx.executor and ctx.executor->nested_pipeline()
                        and not (j.flags & JOB_TIMED);
  if (ctx.executor) waiting.held = ctx.executor->begin_foreground_wait(from);

  // A trap run meanwhile may report the job done and remove it (its
  // `wait`, `jobs`): its status is lost then, $? left as it was (zsh's
  // too), and `j` no longer looked at.  (A superjob's slot, group and
  // processes change as its own job is done; its serial doesn't.)
  auto gone = [&, serial = j.serial] {
    auto now = ctx.jobs.get(jid);
    return not now or now->get().serial != serial;
  };
  auto lost = [&] {
    if (ctx.executor) ctx.executor->drop_trap_signals();
    if (ctx.pipeline_pgid and ::kill(-ctx.pipeline_pgid, 0) == 0)
      sig.give_terminal(ctx.pipeline_pgid);
    else
      sig.take_terminal();
    return ctx.last_exit;
  };

  sig.give_terminal(j.pgid);
again:
  while (not j.settled()) {
    int status = 0;
    // (A superjob whose own job is done, here or by a wait in a trap, runs
    // the CHLD trap for it: subjob_done.)
    bool super = j.super_pid > 0;
    sig.let_kept_through(true);
    pid_t pid = sig.wait_or_signal(wait_target(j), &status, WUNTRACED);
    sig.let_kept_through(false);
    if (pid < 0) {
      if (errno == EINTR) {
        // Traps that run while waiting, and the other jobs' changes; an
        // `exit` there leaves at once, the job left be (zsh's zexit); in a
        // function it waits for the job and the function to end (zsh's
        // exit_pending).
        if (ctx.executor) {
          ctx.executor->while_waiting(jid);
          if (ctx.exiting and ctx.func_depth == 0 and not sig.pending(SIGHUP))
            return ctx.exit_val;
          if (gone()) return lost();
          if (super and j.super_pid == 0) {
            ctx.executor->subjob_done();
            if (gone()) return lost();
          }
        }
        // Hung up: as zsh, the shell goes at once; the job is SIGHUPed with
        // the others on the way out (hangup_jobs).
        if (sig.pending(SIGHUP) and not sig.traps().trapped(SIGHUP)
            and sig.traps().get(SIGHUP).action != TrapAction::Ignore and ctx.executor) {
          ctx.executor->handle_signals();
          if (gone()) return ctx.hangup and ctx.exiting ? 128 + SIGHUP : lost();
          if (ctx.hangup and ctx.exiting) {
            // The terminal stays the job's, so the hangup reaches it (even
            // under NO_HUP).  A job started inside a function is zsh's
            // STAT_NOPRINT one (pline_level): killrunjobs leaves it to that
            // hangup and doesn't count it.
            if (ctx.func_depth > 0) j.flags |= JOB_NOHUP;
            return 128 + SIGHUP;
          }
        }
        continue;
      }
      // Nothing left to wait for (already reaped): count it as done.
      for (auto& p : j.procs)
        if (p.status == ProcStatus::Running) p.status = ProcStatus::Done;
      j.status = JobStatus::Done;
      j.flags |= JOB_DONE;
      break;
    }
    ctx.jobs.update(pid, status);
    if (super and j.super_pid == 0 and ctx.executor) {
      ctx.executor->subjob_done();
      if (gone()) return lost();
    }
  }
  if (ctx.executor) ctx.executor->drop_trap_signals();
  // Inside the last stage of a pipeline, which runs in the shell, the
  // terminal goes back to the pipeline's other stages.
  if (ctx.pipeline_pgid and not j.is_stopped() and ::kill(-ctx.pipeline_pgid, 0) == 0)
    sig.give_terminal(ctx.pipeline_pgid);
  else
    sig.take_terminal();

  // $pipestatus: what each stage of the foreground pipeline ended with.
  ctx.pipestatus.clear();
  for (const auto& p : j.procs)
    ctx.pipestatus.push_back(p.stopped() ? 128 + p.stop_sig : p.exit_code);

  if (j.is_stopped()) {
    // Keep the job's terminal modes for `fg`, and put the shell's back.
    j.has_tmodes = sig.read_modes(j.tmodes);
    sig.restore_shell_modes();
    j.flags &= ~JOB_CHANGED;   // reported here, not before the next prompt
    int stop = SIGTSTP;
    for (const auto& p : j.procs)
      if (p.stopped()) { stop = p.stop_sig; break; }
    // Stopped inside a command the shell runs itself: a forked shell goes
    // on with the rest of it once the job is done (zsh's execpline).
    bool fork = nested and ctx.executor and ctx.executor->stops_inside();
    // On the terminal, as zsh's printjob writes it to shout.  The job's
    // own report (the terminal echoed ^Z without a newline) isn't made for
    // one inside such a command unless it is timed (zsh's STAT_NOPRINT);
    // a superjob's report comes after it, as the job's again.
    // (Stages in different states get a line each: `done  true |`.)
    str line = ctx.jobs.format_foreground(j) + "\n";
    if (not fork or (j.flags & JOB_TIMED))
      to_tty(ctx, (stop == SIGTSTP ? "\n" : "") + line);
    if (j.super_pid > 0) to_tty(ctx, line);
    ctx.jobs.set_current(jid);
    if (fork) {
      auto shell = ctx.executor->fork_rest(jid);
      // The forked shell: on with the rest once continued (`j` is gone
      // from its table).
      if (shell and not *shell) return 128 + stop;
      if (shell) {
        to_tty(ctx, line);
        ctx.aborting = ctx.line_suspended = true;
        return 128 + stop;
      }
      // No fork: zsh's message, and the job goes on in the foreground.
      zwarnf("job can't be suspended");
      s::fflush(stderr);
      (void)signal_job(j, SIGCONT);
      j.continued();
      if (j.has_tmodes) sig.write_modes(j.tmodes);
      sig.give_terminal(j.pgid);
      goto again;
    }
    // (Elsewhere, `fg` in a loop for one, what comes next goes on, as
    // after zsh's bin_fg.)
    return 128 + stop;
  }

  // As zsh: a job killed by a signal may have left the terminal in a
  // strange state, so the shell's modes go back; one that finished keeps
  // what it set (`stty intr ^X` lasts).
  bool signalled = s::any_of(j.procs.begin(), j.procs.end(), [](const Process& p) {
    return p.status == ProcStatus::Killed;
  });
  if (signalled) sig.restore_shell_modes();
  else           sig.save_shell_modes();
  int rc = j.exit_status(ctx.opts.get(OPT_PIPEFAIL));
  auto killed_by = [&](int signal) {
    return s::any_of(j.procs.begin(), j.procs.end(), [&](const Process& p) {
      return p.status == ProcStatus::Killed and p.stop_sig == signal;
    });
  };
  // As zsh's update_job: a job that Ctrl-C (or Ctrl-\) killed acts as if
  // the shell had the signal too: its trap runs, and without one the whole
  // command line ends.
  int by = killed_by(SIGINT) ? SIGINT : killed_by(SIGQUIT) ? SIGQUIT : 0;
  // A process killed by a signal other than SIGINT or SIGPIPE is reported.
  // Under PRINT_EXIT_VALUE in an interactive shell reading the terminal,
  // any signal or non-zero exit is (zsh's printjob).
  bool pev = ctx.opts.get(OPT_PRINTEXITVALUE) and ctx.opts.get(OPT_SHINSTDIN)
         and ctx.opts.interactive();
  bool report = (by != SIGINT or pev)
            and s::any_of(j.procs.begin(), j.procs.end(), [&](const Process& p) {
                  if (p.status == ProcStatus::Killed)
                    return pev or (p.stop_sig != SIGINT and p.stop_sig != SIGPIPE);
                  return pev and p.exit_code != 0;
                });
  // (A ^C's newline comes first, zsh's doputnl, and is owed no more.)
  bool nl_done = report and by == SIGINT;
  if (nl_done) s::fputc('\n', stderr);
  if (report) s::fprintf(stderr, "%s\n", ctx.jobs.format_foreground(j).c_str());
  s::fflush(stderr);
  ctx.jobs.remove(jid);
  // (Inside the INT trap itself, nothing more: zsh's ZSIG_IGNORED.)
  if (by and not (sig.running_trap(by) and sig.traps().trapped(by))) {
    if (sig.traps().trapped(by) and ctx.executor) {
      // The terminal echoed ^C without a newline.
      if (by == SIGINT and not nl_done) s::fputc('\n', stderr);
      s::fflush(stderr);
      // The trap's commands don't change the job's $? and $pipestatus.
      ctx.last_exit = rc;
      vec<int> pipestatus = ctx.pipestatus;
      ctx.executor->run_trap(by);
      ctx.pipestatus = s::move(pipestatus);
      // A TRAPINT that returned non-zero ends the line with its status.
      if (ctx.aborting) rc = ctx.last_exit;
    } else {
      ctx.aborting = ctx.interrupt = true;
      if (by == SIGINT and not nl_done) ctx.intr_echoed = true;
    }
  }
  return rc;
}

Result<void> signal_job(const Job& job, int sig) {
  // A forked shell goes on after the job (Job::super_pid): it is continued
  // once the job's processes are done, but other signals reach it now, as
  // zsh's killjb gives them to the superjob too; once it is the job's own
  // process, it is in a group of its own.
  if (job.super_pid > 0 and sig != SIGCONT) (void)::kill(job.super_pid, sig);
  if ((job.flags & JOB_WASSUPER) and job.procs.size() > 1 and not job.procs.back().done())
    (void)::kill(job.procs.back().pid, sig);
  if (job.flags & JOB_PGRP) return SignalManager::kill_job(job.pgid, sig);
  for (const auto& p : job.procs) {
    if (p.done() or p.pid <= 1) continue;
    if (::kill(p.pid, sig) != 0)
      return s::unexpected(ShellError::from_errno(ErrorKind::ExecError, "kill"));
  }
  return {};
}

int resume_job(ExecContext& ctx, int jid, bool foreground) {
  auto found = ctx.jobs.get(jid);
  if (not found) return 1;
  Job& j = found->get();
  bool was_stopped = j.is_stopped();
  // The line shows the marks as zsh's bin_fg leaves them (`fg` of the
  // current job with another one about says `-`); POSIX_JOBS shows just
  // the job's text.
  ctx.jobs.resuming(jid, not foreground);
  str line = ctx.opts.get(OPT_POSIXJOBS)
           ? j.text
           : ctx.jobs.format_status(j, was_stopped ? "continued" : j.status_text());
  to_tty(ctx, line + "\n");

  if (not foreground) {
    if (auto r = signal_job(j, SIGCONT); not r) {
      zwarnnam("bg", r.error().message);
      return 1;
    }
    j.continued();
    j.flags |= JOB_ASYNC;
    // A superjob's line was its own processes' (zsh's printjob shows the
    // subjob), so its change stays to be reported: by `wait`, or under
    // NO_NOTIFY at the prompt.
    if (j.super_pid > 0) j.flags |= ctx.opts.get(OPT_NOTIFY) ? +JOB_BGSUPER : +JOB_CHANGED;
    return 0;
  }

  j.flags &= ~JOB_ASYNC;
  ctx.signals.give_terminal(j.pgid);
  if (j.has_tmodes) ctx.signals.write_modes(j.tmodes);
  if (was_stopped) {
    if (auto r = signal_job(j, SIGCONT); not r) {
      ctx.signals.take_terminal();
      zwarnnam("fg", r.error().message);
      return 1;
    }
    j.continued();
  }
  return wait_foreground_job(ctx, jid, false, ctx.signals.next_arrival());
}

int wait_background_process(ExecContext& ctx, int jid, s::size_t proc_index) {
  bool jc = ctx.signals.job_control();
  for (;;) {
    auto found = ctx.jobs.get(jid);
    if (not found or proc_index >= found->get().procs.size()) return 127;
    Process& p = found->get().procs[proc_index];
    // A trapped signal ends the wait, and its trap runs right after, also
    // when the process ended meanwhile (zsh's waitjob looks at the signal
    // first); the CHLD trap runs as the jobs end, and the wait goes on
    // (zsh makes an exception of SIGCHLD).
    if (int s = ctx.signals.pending_trapped(SIGCHLD)) return 128 + s;
    if (p.done())    return p.exit_code;
    if (p.stopped()) return 128 + p.stop_sig;
    if (jc and ctx.signals.pending(SIGINT)) return 128 + SIGINT;
    // Any child, as zsh's waitjob takes them while it waits: each job
    // that ends is reported (under NOTIFY) and runs the CHLD trap as it
    // ends.  (A child someone waits for by its pid finds it
    // reaped, with the status recorded in its job, as after
    // SignalManager::reap.)
    int status = 0;
    Pid target = p.pid;
    ctx.signals.let_kept_through(true);
    ctx.signals.let_interrupt_through(true);
    pid_t pid = wait_child(-1, &status, jc ? WUNTRACED : 0);
    ctx.signals.let_interrupt_through(false);
    ctx.signals.let_kept_through(false);
    if (pid < 0) {
      if (errno == EINTR) continue;
      // Reaped already, without a status we know (its job may finish, and
      // count for the CHLD trap).
      auto again = ctx.jobs.get(jid);
      if (not again or proc_index >= again->get().procs.size()) return 127;
      int code = again->get().procs[proc_index].exit_code;
      ctx.jobs.mark_reaped(target);
      return code;
    }
    // The waited-for job too: zsh's update_job reports it (under NOTIFY)
    // and runs the CHLD trap before the wait returns.
    ctx.jobs.update(pid, status);
    if (ctx.executor) {
      // (The SIGCHLD is taken: any other child that ended with it is
      // reaped now, not left for a signal that won't come.)
      ctx.signals.clear_pending(SIGCHLD);
      ctx.signals.reap(ctx.jobs);
      ctx.executor->children_ended();
    }
  }
}

namespace {

// zsh's printhhmmss: `h:mm:ss.ss`, `m:ss.ss` or `s.sss`.
str hhmmss(double secs) {
  int mins  = static_cast<int>(secs) / 60;
  int hours = mins / 60;
  secs -= 60 * mins;
  mins -= 60 * hours;
  char buf[64];
  if (hours)     s::snprintf(buf, sizeof buf, "%d:%02d:%05.2f", hours, mins, secs);
  else if (mins) s::snprintf(buf, sizeof buf, "%d:%05.2f", mins, secs);
  else           s::snprintf(buf, sizeof buf, "%.3f", secs);
  return buf;
}

double seconds(const struct timeval& tv) {
  return static_cast<double>(tv.tv_sec) + static_cast<double>(tv.tv_usec) / 1e6;
}

}  // namespace

void print_times(const ParamTable& params, double elapsed, const struct rusage& ru, strv desc) {
  double user  = seconds(ru.ru_utime);
  double sys   = seconds(ru.ru_stime);
  double total = user + sys;
  int percent = elapsed > 0 ? static_cast<int>(100.0 * total / elapsed) : 0;
  auto per_second = [&](long v) {
    return total != 0.0 ? static_cast<long>(static_cast<double>(v) / total) : 0L;
  };
  str fmt = "%J  %U user %S system %P cpu %*E total";
  if (auto p = params.lookup("TIMEFMT"); p and p->get().is_set()) fmt = p->get().scalar();
  str out;
  auto fixed = [&](const char* f, double v) {
    char buf[64];
    s::snprintf(buf, sizeof buf, f, v);
    out += buf;
  };
  // The time of `E`, `U` or `S` after %m, %u or %*; nullopt for another.
  auto pick = [&](char c) -> opt<double> {
    if (c == 'E') return elapsed;
    if (c == 'U') return user;
    if (c == 'S') return sys;
    return s::nullopt;
  };
  for (s::size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') {
      out += fmt[i];
      continue;
    }
    if (++i == fmt.size()) break;
    char c = fmt[i];
    switch (c) {
      case 'E': fixed("%4.2fs", elapsed);
      break; case 'U': fixed("%4.2fs", user);
      break; case 'S': fixed("%4.2fs", sys);

      break; case 'm': case 'u': case '*': {
        opt<double> v = i + 1 < fmt.size() ? pick(fmt[i + 1]) : s::nullopt;
        if (not v) {
          out += '%';
          out += c;
        } else {
          ++i;
          if (c == 'm')      fixed("%0.fms", *v * 1000.0);
          else if (c == 'u') fixed("%0.fus", *v * 1000000.0);
          else               out += hhmmss(*v);
        }
      }

      break; case 'P': out += s::to_string(percent) + "%";
      break; case 'W': out += s::to_string(ru.ru_nswap);
      break; case 'X': out += s::to_string(per_second(ru.ru_ixrss));
      break; case 'D': out += s::to_string(per_second(ru.ru_idrss + ru.ru_isrss));
      break; case 'K': out += s::to_string(per_second(ru.ru_ixrss + ru.ru_idrss + ru.ru_isrss));
      break; case 'M': out += s::to_string(ru.ru_maxrss / 1024);
      break; case 'F': out += s::to_string(ru.ru_majflt);
      break; case 'R': out += s::to_string(ru.ru_minflt);
      break; case 'I': out += s::to_string(ru.ru_inblock);
      break; case 'O': out += s::to_string(ru.ru_oublock);
      break; case 'r': out += s::to_string(ru.ru_msgrcv);
      break; case 's': out += s::to_string(ru.ru_msgsnd);
      break; case 'k': out += s::to_string(ru.ru_nsignals);
      break; case 'w': out += s::to_string(ru.ru_nvcsw);
      break; case 'c': out += s::to_string(ru.ru_nivcsw);
      break; case 'J': out += desc;
      break; case '%': out += '%';

      break; default:
        out += '%';
        out += c;
    }
  }
  out += '\n';
  s::fflush(stdout);
  s::fwrite(out.data(), 1, out.size(), stderr);
  s::fflush(stderr);
}

void print_shell_times(const ParamTable& params) {
  struct rusage ru{};
  double elapsed = wall_seconds() - shell_start_seconds();
  ::getrusage(RUSAGE_SELF, &ru);
  print_times(params, elapsed, ru, "shell");
  ::getrusage(RUSAGE_CHILDREN, &ru);
  print_times(params, elapsed, ru, "children");
}

bool exit_refused(ExecContext& ctx) {
  if (ctx.hangup or ctx.loop.shell_exiting or ctx.loop.real_exit or ctx.loop.stop_msg > 0
      or not ctx.opts.monitor())
    return false;
  // What NO_NOTIFY left is reported first (zsh's zexit runs scanjobs).
  if (ctx.executor) ctx.executor->scan_jobs();
  if (not ctx.signals.job_control() or not ctx.opts.get(OPT_CHECKJOBS)) return false;
  // (The job waited for is no longer zsh's thisjob while a trap runs.)
  bool running = ctx.opts.get(OPT_CHECKRUNNINGJOBS);
  const Job* first = nullptr;
  ctx.jobs.for_each([&](const Job& j) {
    if (first or (j.flags & JOB_DISOWNED)) return;
    bool waited = j.job_id == ctx.waiting_jid and not ctx.waiting_noprint;
    if (j.is_stopped() or (running and j.is_running() and (j.is_async() or waited)))
      first = &j;
  });
  if (not first) return false;
  zwarn(first->is_stopped() ? "you have suspended jobs." : "you have running jobs.");
  ctx.loop.stop_msg = 2;
  return true;
}

int hangup_jobs(ExecContext& ctx) {
  if (not ctx.opts.get(OPT_HUP)) return 0;
  int n = 0;
  for (int id : ctx.jobs.ids()) {
    const Job& j = ctx.jobs.get(id)->get();
    // After a hangup, the foreground job the shell left too.
    if (j.is_done() or not (j.is_async() or j.is_stopped() or ctx.hangup)) continue;
    // As zsh's killrunjobs: a stopped job is left to the kernel (an
    // orphaned stopped group gets SIGHUP and SIGCONT) unless the shell
    // itself was hung up.
    if (j.is_stopped() and not ctx.hangup) continue;
    if (j.flags & (JOB_DISOWNED | JOB_NOHUP)) continue;
    (void)signal_job(j, SIGHUP);
    if (j.is_stopped()) (void)signal_job(j, SIGCONT);
    ++n;
  }
  return n;
}

}  // namespace jfsh
