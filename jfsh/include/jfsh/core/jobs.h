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

#include <algorithm>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
  JOB_WASSUPER = 0x0400,  // became the job of a shell that went on after
                          // it (Job::super_pid): that shell has a group
                          // of its own
  JOB_BGSUPER  = 0x0800,  // such a job put in the background with `bg`:
                          // zsh's printjob left its STAT_CHANGED, so
                          // `wait` reports it running first
  JOB_DISOWNLATER = 0x1000,  // a superjob `disown`ed: it goes once its
                             // shell is continued (zsh's STAT_DISOWN)
  JOB_SUBSLOT  = 0x2000,  // the slot a superjob's own job had (zsh's
                          // subjob): taken, never listed nor named
};

struct Job;
// What a job a forked shell goes on after (Job::super_pid) does once its
// own processes are done: the shell is continued (in the foreground when
// the job is), or, when one of them was killed, killed the same way.
using SubDoneFn = func<void(Job&, int killed_by)>;

struct Job {
  vec<Process>   procs;
  // A job stopped inside a command the shell ran itself (a loop, `{ }`, a
  // function, `time`): the shell forked one that goes on with the rest of
  // that command once this job is done (zsh's superjob, list_pipe_pid),
  // and stays stopped until then.  The job shows as itself until its
  // processes are done; then it is that shell's job: the processes of the
  // pipeline it ran in (`super_procs`, when its last stage was the
  // shell's) and the shell, `super_text` (super_pid and on below).
  vec<Process>   super_procs;
  str            super_text;
  // The processes `time` or $REPORTTIME watches (pid, the text %J gives),
  // reported when the job is removed: one stopped, or in the background.
  vec<s::pair<Pid, str>> timing;
  str            text;
  // The directory the job was started in, for `jobs -d` (zsh's jn->pwd).
  str            pwd;
  double         elapsed = 0.0;
  // Terminal modes saved when the job stopped, put back by `fg`.
  struct termios tmodes{};
  int            job_id  = 0;
  Pid            pgid    = -1;
  s::uint32_t    flags   = 0;
  Pid            super_pid    = 0;
  int            super_status = -1;   // its wait status, if it ended first
  int            sub_slot     = 0;    // the slot the job had (JOB_SUBSLOT)
  // Which job this is, whatever slot, group or processes it has now: set
  // by alloc, never reused (a wait looks for it again after traps).
  s::uint32_t    serial       = 0;
  JobStatus      status  = JobStatus::Running;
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
  // current job unless that is stopped (then the previous one, unless
  // that is); a foreground one only does if it stops.
  // `slot`: the one the pipeline holds (reserve), taken when it is free.
  int alloc(Pid pgid, s::uint32_t flags, str text,
            bool make_current = true, int slot = 0);
  // zsh's execpline takes a job slot for each pipeline it runs, which the
  // pipeline's job, if it makes one, is: a slot number held (no job in the
  // table until alloc takes it), never listed nor named, so a job started
  // inside a running loop, `{ }` or function is numbered after it (`f() {
  // sleep 1 & }; f` is job 2).  release gives it up.
  int  reserve() noexcept;
  // No slot, for what runs without a job (zsh's execsimple): while it is
  // held, no slot is the running pipeline's (held() is 0).  Returns 0.
  int  reserve_none() noexcept;
  // A subshell's own job 1, for the pipeline the subshell is (a simple
  // command forked into the background alone).  Returns 1.
  int  reserve_own() noexcept;
  void release(int slot) noexcept;
  // A superjob takes slot `to` (a free one, or the top pipeline's held
  // one), with its marks, and its own slot `from` stays taken until its
  // processes are done (zsh's subjob); returns `to`.
  int  move_to_super(int from, int to) noexcept;
  // The previous mark goes to superjob `id`'s own job's slot.
  void previous_is_subjob(int id) noexcept {
    if (live(id)) mPrevious = mTable[static_cast<s::size_t>(id)].sub_slot;
  }

  optref<Job> get(int job_id) noexcept;

  optref<const Job> get(int job_id) const noexcept;

  void add_process(int job_id, Process proc);

  // Frees the slot and, with `shuffle` (as zsh's printjob deletes a
  // job), picks new current and previous jobs; a job with processes to
  // report (Job::timing) goes to on_remove first.  `disown` doesn't
  // shuffle (zsh's deletejob alone): the job builtins' check_current does.
  void remove(int job_id, bool shuffle = true) noexcept;
  // A job done in slot `job_id` moves the current and previous marks off
  // it, as zsh's printjob when it deletes the job (remove's `shuffle`);
  // also for a command waited for without a job here (wait_command).
  void shuffle_marks(int job_id) noexcept;
  // Forgets every job (a forked subshell starts with none).
  void clear() noexcept {
    mTable.clear();
    mCurrent = mPrevious = 0;
    mRemembered.clear();
    mChildEvents = 0;
    mHeld.clear();
    mExpected.clear();
    mSubshell = mOwnWaited = false;
    mMarking  = true;
  }
  // A forked subshell's table, as zsh's clearjobtab leaves it: no jobs,
  // job 1 taken by the subshell itself (its own jobs count from 2), the
  // current and previous job numbers as they were, and a job started in
  // the background marking nothing (spawnjob in a subshell), but in one
  // the shell became as its last command (`fake`: zsh's ESUB_FAKE leaves
  // subsh unset).  `pwd`: where it starts (own_pwd).
  void enter_subshell(str pwd, bool fake) noexcept {
    mTable.clear();
    mRemembered.clear();
    mChildEvents = 0;
    mHeld.clear();
    mExpected.clear();
    mOwnPwd    = s::move(pwd);
    mSubshell  = true;
    mOwnWaited = false;
    mMarking   = fake and mMarking;   // (subsh stays set in a subshell)
  }
  // The directory of the subshell's own job for `jobs -d`: where the
  // subshell started (zsh gives it the directory a first `cd` leaves,
  // setjobpwd, and shows the shell's until then: the same one).
  const str& own_pwd() const noexcept { return mOwnPwd; }
  // A copy of the table shows a job a forked shell goes on after as zsh's
  // oldjobtab has it: that shell's job, the stages of the pipeline it ran
  // in and the shell, stopped, with the whole command's text.
  void as_superjobs();
  // Job 1 of a subshell, the subshell's own (enter_subshell): `wait %1`,
  // and under job control (POSIX_JOBS) `jobs %1` and `kill %1`, name it
  // and find nothing in it (zsh's getjob on its thisjob), until a `wait`
  // has waited for it (zsh's zwaitjob deletes it: own_slot_waited).  Not
  // while the subshell runs a command itself, outside any pipeline of its
  // own (a pipeline's stage, a command put in the background): job 1 is
  // then zsh's thisjob, which getjob doesn't name.
  bool own_slot(int id) const noexcept {
    return mSubshell and id == 1 and not mOwnWaited and held() > 1;
  }
  void own_slot_waited() noexcept { mOwnWaited = true; }
  bool empty() const noexcept {
    return s::none_of(mTable.begin(), mTable.end(), [](const Job& j) {
      return j.job_id != 0 and not (j.flags & JOB_SUBSLOT);
    });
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
  // `fg` (or `bg`) of job `jid`, as zsh's bin_fg shuffles the marks
  // before it prints the job: the current job gives way to the previous
  // one, and a new previous job is picked (the resumed job may be it).
  void resuming(int jid, bool background) noexcept;
  // `%1 &` and `%1 &|` run `bg` or `disown` in the shell, which zsh then
  // takes for a background job that forked nothing (spawnjob with an
  // empty job slot): the marks move to that slot as they would for a job.
  void spawned_nothing() noexcept;
  // zsh's setcurjob, which the job builtins run first: a current job that
  // is gone gives way to the previous one.
  void check_current() noexcept;

  // Resolves a job spec: %N, %%, %+, %-, %string, %?string.  The error is
  // zsh's message ("%3: no such job", "job not found: x", "no current
  // job").
  Result<int> find(strv spec) const;
  // The newest job, of those `find` can name, whose first command's text
  // begins with `prefix` (zsh's findjobnam, for AUTO_RESUME), or 0.
  int named(strv prefix) const noexcept;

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

  int running_count() const noexcept;

  // Exit statuses of finished background processes, so `wait $!` works
  // after the job has been reported and removed.  Each is handed out once.
  void     remember(Pid pid, int status);
  // `pid`, a command waited for without a job, is expected: update keeps
  // its status (remember) when another wait reaps it first.
  void     expect(Pid pid) { mExpected.push_back(pid); }
  void     unexpect(Pid pid) noexcept {
    s::erase(mExpected, pid);
  }
  opt<int> take_remembered(Pid pid) noexcept;

  // Called by remove for a job with processes to report (see remove).
  func<void(Job&)> on_remove;
  // Called as a job with a super_pid turns into that shell's job.
  SubDoneFn        on_sub_done;

protected:
  int  find_free_slot() noexcept;
  bool live(int jid) const noexcept {
    return jid > 0 and jid < static_cast<int>(mTable.size())
       and mTable[static_cast<s::size_t>(jid)].job_id != 0;
  }
  // Job `j`'s own processes are done: it becomes the job of the shell
  // that goes on after it (Job::super_pid), and on_sub_done runs.
  void sub_done(Job& j);
  // Picks the most recent stopped job, else the most recent job, other
  // than `except`.
  int  pick(int except, int running = 0) const noexcept;
  // The slot of the innermost pipeline being run (zsh's thisjob), or 0.
  int  held() const noexcept { return mHeld.empty() ? 0 : mHeld.back(); }
  // A pipeline being run holds `slot`.
  bool holds(int slot) const noexcept;
  // Frees a JOB_SUBSLOT slot.
  void free_sub_slot(int slot) noexcept;
  // zsh's spawnjob for job `id` (see alloc).
  void spawned(int id) noexcept;

private:
  // Sparse, indexed by job_id (slot 0 unused).  A deque: a job a trap
  // starts while the shell waits for another doesn't move that one.
  s::deque<Job> mTable;
  vec<s::pair<Pid,   int>> mRemembered;
  vec<int> mHeld;     // reserve's slots, innermost last
  vec<Pid> mExpected;  // see expect
  int      mCurrent  = 0;
  int      mPrevious = 0;
  int      mChildEvents = 0;   // see take_child_events
  s::uint32_t mSerials = 0;    // the last Job::serial given
  str      mOwnPwd;            // see own_pwd
  bool     mSubshell = false;  // see enter_subshell
  bool     mOwnWaited = false; // see own_slot
  bool     mMarking  = true;   // spawned moves the marks (not in a subshell)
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
