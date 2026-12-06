#ifndef JFSH_CORE_JOBS_H
#define JFSH_CORE_JOBS_H
// jfsh/core/jobs.h — job control structures.
//
// Mirrors zsh's Job/Process structs and jobs.c.  A background command, and
// under job control every foreground pipeline, is a Job; each stage of the
// pipeline is a Process.

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <sys/resource.h>
#include <termios.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/types.h>

namespace jfsh {

enum class ProcStatus : s::uint8_t {
  Running,
  Stopped,
  Done,
  Killed,
};

struct Process {
  Pid        pid       = -1;
  str        text{};         // this stage's command text, for `jobs -l`
  ProcStatus status    = ProcStatus::Running;
  int        exit_code = 0;  // WEXITSTATUS, or 128 + the signal
  int        stop_sig  = 0;  // signal that stopped or killed it
  bool       core      = false;

  bool done()    const noexcept {
    return status == ProcStatus::Done or status == ProcStatus::Killed;
  }
  bool stopped() const noexcept { return status == ProcStatus::Stopped; }
};

enum class JobStatus : s::uint8_t {
  Running,
  Stopped,
  Done,
  Signalled,
};

enum JobFlags : s::uint32_t {
  JOB_ASYNC    = 0x0001,  // started with & (background)
  JOB_DISOWNED = 0x0002,  // disown'd — no longer tracked
  JOB_NOHUP    = 0x0004,  // immune to SIGHUP
  JOB_NOTIFY   = 0x0008,  // report status changes
  JOB_CURSH    = 0x0010,  // forked stages of a pipeline whose last stage
                          // runs in the shell, while it runs
  JOB_SUBSH    = 0x0020,  // running in a subshell
  JOB_TIMED    = 0x0040,  // `time` prefix — report timing
  JOB_CHANGED  = 0x0080,  // status changed since it was last reported
  JOB_DONE     = 0x0100,  // all processes done
  JOB_PGRP     = 0x0200,  // runs in a process group of its own (job control)
};

struct Job {
  int            job_id  = 0;
  Pid            pgid    = -1;
  JobStatus      status  = JobStatus::Running;
  s::uint32_t    flags   = 0;
  vec<Process>   procs;
  // The processes `time` or $REPORTTIME watches (pid, the text %J gives),
  // reported when the job is removed: one stopped, or in the background.
  vec<s::pair<Pid, str>> timing;
  str            text;
  double         elapsed = 0.0;
  // Terminal modes saved when the job stopped, put back by `fg`.
  struct termios tmodes{};
  bool           has_tmodes = false;

  bool is_async()   const noexcept { return flags & JOB_ASYNC; }
  bool is_done()    const noexcept { return flags & JOB_DONE; }
  bool is_stopped() const noexcept { return status == JobStatus::Stopped; }
  bool is_running() const noexcept { return status == JobStatus::Running; }
  // No process is still running: all are done or stopped.
  bool settled()    const noexcept;

  // The last process's status, or with `pipefail` the last non-zero one.
  int exit_status(bool pipefail = false) const noexcept;
  // "running", "done", "exit 1", "suspended", "terminated",
  // "segmentation fault (core dumped)" …, as zsh words it.
  str status_text() const;
  // Marks every process running again after SIGCONT.
  void continued() noexcept;
};

struct JobTable {
  // Returns job_id (1-based, like zsh).  A background job becomes the
  // current job; a foreground one only does if it stops.
  int alloc(Pid pgid, s::uint32_t flags, str text,
            bool make_current = true);

  optref<Job> get(int job_id) noexcept;

  optref<const Job> get(int job_id) const noexcept;

  void add_process(int job_id, Process proc);

  // Frees the slot and picks new current and previous jobs; a job with
  // processes to report (Job::timing) goes to on_remove first.
  void remove(int job_id) noexcept;
  func<void(Job&)> on_remove;
  // Forgets every job (a forked subshell starts with none).
  void clear() noexcept {
    mTable.clear();
    mCurrent = mPrevious = 0;
    mRemembered.clear();
    mChildEvents = 0;
  }

  // Records a waitpid status.  Returns true if the pid belongs to a job.
  // A background job that stops becomes the current job (the executor
  // makes a stopped foreground job current where it reports the stop).
  bool update(Pid pid, int wait_status) noexcept;
  // `pid` was reaped elsewhere, with a status not known: done, with the
  // exit code it has, its job updated as by update().
  void mark_reaped(Pid pid) noexcept;
  // How many background jobs, or pipelines whose last stage runs in the
  // shell (JOB_CURSH), finished or stopped since the last call:
  // each runs the CHLD trap once, as zsh's update_job runs it for a job
  // other than the one in the foreground (a command's own children, a
  // command substitution or a process substitution run none).
  int  take_child_events() noexcept { return s::exchange(mChildEvents, 0); }

  // Job `id`'s status line if it changed since it was last reported (the
  // change then counts as reported), else nothing.
  opt<str> take_change(int id, bool long_format = false);
  // Removes finished and disowned jobs without printing.
  void reap();
  // Removes finished background jobs without printing, as a shell without
  // job control does: nothing reports them, and `wait $!` still finds
  // their statuses (remember).
  void forget_finished_async();

  int  current()  const noexcept { return mCurrent; }
  int  previous() const noexcept { return mPrevious; }
  void set_current(int jid) noexcept;

  // Resolves a job spec: %N, %%, %+, %-, %string, %?string.  The error is
  // zsh's message ("%3: no such job", "job not found: x", "no current
  // job").
  Result<int> find(strv spec) const;

  // A `jobs` line: "[1]  + running    sleep 10".  `long_format` adds pids
  // and puts each process of a pipeline on its own line; `pgid_only`
  // shows the process group id instead.
  str format(const Job& j, bool long_format = false,
             bool pgid_only = false) const;
  // What the shell says about a foreground job a signal killed, as zsh's
  // printjob: "jfsh: killed     cmd", or a line for each process of a
  // pipeline whose processes ended differently.
  str format_foreground(const Job& j) const;
  // A short line with `status` in place of the job's own ("continued").
  str format_status(const Job& j, strv status) const;
  // Some job changed state since it was last reported.
  bool has_changes() const noexcept;

  void for_each(func<void(const Job&)>) const;
  // Live job ids in ascending order.
  vec<int> ids() const;

  int stopped_count() const noexcept;
  int running_count() const noexcept;

  // Exit statuses of finished background processes, so `wait $!` works
  // after the job has been reported and removed.  Each is handed out once.
  void     remember(Pid pid, int status);
  opt<int> take_remembered(Pid pid) noexcept;

protected:
  int  find_free_slot() noexcept;
  bool live(int jid) const noexcept {
    return jid > 0 and jid < static_cast<int>(mTable.size())
       and mTable[static_cast<s::size_t>(jid)].job_id != 0;
  }
  // Picks the most recent stopped job, else the most recent job, other
  // than `except`.
  int  pick(int except) const noexcept;
  void fix_current() noexcept;

private:
  vec<Job> mTable;    // sparse array indexed by job_id (slot 0 unused)
  vec<s::pair<Pid,   int>> mRemembered;
  int      mCurrent  = 0;
  int      mPrevious = 0;
  int      mChildEvents = 0;   // see take_child_events
};

extern JobTable Jobs;

// What one child used, from fork to reaping (zsh's bgtime, endtime and
// ti), for `time` and $REPORTTIME.
struct ChildUsage {
  struct rusage ru{};
  double        start = 0.0;   // seconds since the epoch
  double        end   = 0.0;
  bool          ended = false;
};

// The wall clock in seconds since the epoch.
double wall_seconds() noexcept;
// When the shell started (zsh's shtimer): `time` alone times the shell.
double shell_start_seconds() noexcept;
// Starts keeping `pid`'s usage (now is its start): the next reaping of it
// by wait_child records it.
void watch_child(Pid pid) noexcept;
// waitpid() that, by wait4(), records the usage of a watched child that
// ended.  Any reaping of a child that may be watched (a job's process)
// goes through it.
Pid wait_child(Pid pid, int* status, int options) noexcept;
// `pid`'s usage, once (it is forgotten); none when it wasn't watched.
opt<ChildUsage> take_child_usage(Pid pid) noexcept;
// Whether a watched `pid` was reaped (its usage is kept).
bool child_ended(Pid pid) noexcept;

}  // namespace jfsh

#endif  // JFSH_CORE_JOBS_H
