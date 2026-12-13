#include <jfsh/core/jobs.h>

#include <cassert>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <sys/time.h>
#include <sys/wait.h>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/signals.h>
#include <jfsh/core/warn.h>

namespace jfsh {

// ---- Child usage -----------------------------------------------------------

namespace {

// The watched children, few at a time (a timed pipeline's stages).
vec<s::pair<Pid, ChildUsage>>& watched() {
  static vec<s::pair<Pid, ChildUsage>> table;
  return table;
}

const double SHELL_START = wall_seconds();

}  // namespace

double wall_seconds() noexcept {
  struct timeval tv{};
  ::gettimeofday(&tv, nullptr);
  return static_cast<double>(tv.tv_sec) + static_cast<double>(tv.tv_usec) / 1e6;
}

double shell_start_seconds() noexcept { return SHELL_START; }

void watch_child(Pid pid) noexcept {
  auto& t = watched();
  // A child no one took (its pipeline stopped) doesn't stay for ever.
  if (t.size() >= 256) t.erase(t.begin());
  ChildUsage u;
  u.start = wall_seconds();
  t.emplace_back(pid, u);
}

Pid wait_child(Pid pid, int* status, int options) noexcept {
  struct rusage ru{};
  Pid got = ::wait4(pid, status, options, &ru);
  if (got > 0 and (WIFEXITED(*status) or WIFSIGNALED(*status)))
    for (auto& [p, u] : watched())
      if (p == got and not u.ended) {
        u.ru    = ru;
        u.end   = wall_seconds();
        u.ended = true;
        break;
      }
  return got;
}

bool child_ended(Pid pid) noexcept {
  for (const auto& [p, u] : watched())
    if (p == pid) return u.ended;
  return false;
}

opt<ChildUsage> take_child_usage(Pid pid) noexcept {
  auto& t = watched();
  for (auto it = t.begin(); it != t.end(); ++it)
    if (it->first == pid) {
      ChildUsage u = it->second;
      t.erase(it);
      return u;
    }
  return s::nullopt;
}

// ---- Job -------------------------------------------------------------------

bool Job::settled() const noexcept {
  return s::none_of(procs.begin(), procs.end(), [](const Process& p) {
    return p.status == ProcStatus::Running;
  });
}

int Job::exit_status(bool pipefail) const noexcept {
  if (procs.empty()) return 0;
  if (pipefail) {
    for (auto it = procs.rbegin(); it != procs.rend(); ++it)
      if (it->exit_code != 0) return it->exit_code;
    return 0;
  }
  return procs.back().exit_code;
}

static str proc_status_text(const Process& p) {
  switch (p.status) {
    case ProcStatus::Running: return "running";
    case ProcStatus::Stopped: return SignalTable::sig_message(p.stop_sig);
    case ProcStatus::Killed: {
      str s = SignalTable::sig_message(p.stop_sig);
      if (p.core) s += " (core dumped)";
      return s;
    }
    case ProcStatus::Done:
      return p.exit_code == 0 ? "done" : "exit " + s::to_string(p.exit_code);
    default:
      assert(false);  // should never get here
  }
  return "running";
}

str Job::status_text() const {
  if (procs.empty()) return "done";
  for (const auto& p : procs)
    if (p.status == ProcStatus::Running) return "running";
  for (const auto& p : procs)
    if (p.stopped()) return proc_status_text(p);
  return proc_status_text(procs.back());
}

void Job::continued() noexcept {
  for (auto& p : procs)
    if (p.stopped()) p.status = ProcStatus::Running;
  // (The stages a superjob's shell goes on after were continued too.)
  for (auto& p : super_procs)
    if (p.stopped()) p.status = ProcStatus::Running;
  status = JobStatus::Running;
}

// ---- JobTable --------------------------------------------------------------

static str pad9(str s) {
  if (s.size() < 9) s.append(9 - s.size(), ' ');
  return s;
}

int JobTable::find_free_slot() noexcept {
  // Slot 0 is permanently reserved so job ids start at 1; in a subshell 1
  // is the subshell's own until a `wait` deletes it.
  // A slot a running pipeline holds (reserve) is taken too.
  int first = mSubshell and not mOwnWaited ? 2 : 1;
  int i = first;
  for (; i < static_cast<int>(mTable.size()); ++i)
    if (mTable[static_cast<s::size_t>(i)].job_id == 0 and not holds(i)) return i;
  while (holds(i)) ++i;
  return i;
}

bool JobTable::holds(int slot) const noexcept {
  return s::find(mHeld.begin(), mHeld.end(), slot) != mHeld.end();
}

int JobTable::alloc(Pid pgid, s::uint32_t flags, str text,
                    bool make_current, int slot) {
  bool held = slot > 0 and holds(slot) and not live(slot);
  int id = held ? slot : find_free_slot();
  if (id >= static_cast<int>(mTable.size()))
    mTable.resize(static_cast<s::size_t>(id + 1));
  auto& j = mTable[static_cast<s::size_t>(id)];
  j = Job{};
  j.job_id = id;
  j.serial = ++mSerials;
  j.pgid   = pgid;
  j.flags  = flags;
  j.text   = s::move(text);
  if (make_current) spawned(id);
  return id;
}

optref<Job> JobTable::get(int job_id) noexcept {
  if (not live(job_id)) return s::nullopt;
  return s::ref(mTable[static_cast<s::size_t>(job_id)]);
}

optref<const Job> JobTable::get(int job_id) const noexcept {
  if (not live(job_id)) return s::nullopt;
  return s::cref(mTable[static_cast<s::size_t>(job_id)]);
}

void JobTable::add_process(int job_id, Process proc) {
  if (auto j = get(job_id)) j->get().procs.push_back(s::move(proc));
}

void JobTable::remove(int job_id, bool shuffle) noexcept {
  if (not live(job_id)) return;
  Job& j = mTable[static_cast<s::size_t>(job_id)];
  if (on_remove and not j.timing.empty()) on_remove(j);
  int sub = j.super_pid > 0 ? j.sub_slot : 0;
  mTable[static_cast<s::size_t>(job_id)] = Job{};
  free_sub_slot(sub);
  // Trailing free slots go, so the next job id is the lowest free one.
  while (mTable.size() > 1 and mTable.back().job_id == 0) mTable.pop_back();
  if (shuffle) shuffle_marks(job_id);
}

void JobTable::shuffle_marks(int job_id) noexcept {
  // As zsh's printjob deletes a job: the previous job becomes current, and
  // a new previous one is picked.
  if (job_id == 0) return;
  if (job_id == mCurrent) {
    mCurrent  = mPrevious;
    mPrevious = job_id;
  }
  if (job_id == mPrevious) mPrevious = pick(mCurrent);
}

int JobTable::pick(int except, int running) const noexcept {
  // zsh's setprevjob: the newest stopped job, else the newest one in use,
  // other than `except` and the slot of the pipeline being run (thisjob).
  // A foreground job being waited for is never current or previous; the
  // slot a running pipeline holds may be, and is gone once it is done.
  // `running` (`fg` or `bg` of it) counts as one in the background.
  // (A superjob's own job's slot, zsh's subjob, never is; a subshell's
  // own job 1 is in use.)
  int self = held();
  auto eligible = [&](const Job& j) {
    return j.job_id != 0 and j.job_id != except and j.job_id != self
       and not (j.flags & JOB_SUBSLOT)
       and (j.is_async() or j.is_stopped() or j.job_id == running);
  };
  for (auto it = mTable.rbegin(); it != mTable.rend(); ++it)
    if (eligible(*it) and it->is_stopped() and it->job_id != running) return it->job_id;
  int top = static_cast<int>(mTable.size()) - 1;
  for (int h : mHeld) top = s::max(top, h);
  for (int id = top; id > 0; --id) {
    if (live(id) ? eligible(mTable[static_cast<s::size_t>(id)])
                 : id != except and id != self and (holds(id) or own_slot(id)))
      return id;
  }
  return 0;
}

void JobTable::check_current() noexcept {
  // zsh's setcurjob: a current job that is gone gives way to the previous
  // one (twice, if that is gone too).
  // (In a subshell job 1, the subshell's own, counts as there; the slot
  // of the pipeline being run doesn't, as zsh's thisjob.)
  auto gone = [&](int k) {
    return (not live(k) and not holds(k) and not own_slot(k))
        or (k != 0 and k == held());
  };
  for (int i = 0; i < 2 and mCurrent != 0 and gone(mCurrent); ++i) {
    mCurrent  = mPrevious;
    mPrevious = pick(mCurrent);
  }
}

void JobTable::set_current(int jid) noexcept {
  // As zsh's update_job for a job that stops.
  mPrevious = mCurrent;
  mCurrent  = jid;
}

int JobTable::reserve() noexcept {
  int id = find_free_slot();
  mHeld.push_back(id);
  return id;
}

int JobTable::reserve_own() noexcept {
  mHeld.push_back(1);
  return 1;
}

int JobTable::reserve_none() noexcept {
  mHeld.push_back(0);
  return 0;
}

void JobTable::release(int slot) noexcept {
  if (not mHeld.empty() and mHeld.back() == slot) mHeld.pop_back();
}

int JobTable::move_to_super(int from, int to) noexcept {
  if (from == to or not live(from) or to <= 0 or live(to)) return from;
  if (to >= static_cast<int>(mTable.size())) mTable.resize(static_cast<s::size_t>(to + 1));
  auto& dst = mTable[static_cast<s::size_t>(to)];
  dst = s::move(mTable[static_cast<s::size_t>(from)]);
  dst.job_id   = to;
  dst.sub_slot = from;
  // The job's own slot stays taken (zsh's subjob) until it is done.
  Job& sub = mTable[static_cast<s::size_t>(from)];
  sub = Job{};
  sub.job_id = from;
  sub.flags  = JOB_SUBSLOT;
  if (mCurrent == from)  mCurrent  = to;
  if (mPrevious == from) mPrevious = to;
  return to;
}

void JobTable::free_sub_slot(int slot) noexcept {
  if (not live(slot) or not (mTable[static_cast<s::size_t>(slot)].flags & JOB_SUBSLOT)) return;
  mTable[static_cast<s::size_t>(slot)] = Job{};
  while (mTable.size() > 1 and mTable.back().job_id == 0) mTable.pop_back();
}

void JobTable::spawned(int id) noexcept {
  // zsh's spawnjob: a background job becomes the current one unless that
  // is stopped, else the previous one unless that is; not in a subshell.
  if (not mMarking) return;
  auto stopped = [&](int k) { return live(k) and mTable[static_cast<s::size_t>(k)].is_stopped(); };
  if (not stopped(mCurrent)) {
    mCurrent  = id;
    mPrevious = pick(mCurrent);
  } else if (not stopped(mPrevious)) {
    mPrevious = id;
  }
}

void JobTable::spawned_nothing() noexcept { spawned(find_free_slot()); }

void JobTable::resuming(int jid, bool background) noexcept {
  if (mCurrent == jid) {
    mCurrent  = mPrevious;
    mPrevious = background ? 0 : jid;
  }
  if (mPrevious == jid or mPrevious == 0) mPrevious = pick(mCurrent, jid);
  if (mCurrent == 0) {
    mCurrent  = mPrevious;
    mPrevious = pick(mCurrent, jid);
  }
}

// Records a wait status in `p`.
static void record(Process& p, int wait_status) noexcept {
  if (WIFEXITED(wait_status)) {
    p.status    = ProcStatus::Done;
    p.exit_code = WEXITSTATUS(wait_status);
  } else if (WIFSIGNALED(wait_status)) {
    p.status    = ProcStatus::Killed;
    p.stop_sig  = WTERMSIG(wait_status);
    p.exit_code = 128 + p.stop_sig;
#ifdef WCOREDUMP
    p.core      = WCOREDUMP(wait_status);
#endif
  } else if (WIFSTOPPED(wait_status)) {
    p.status   = ProcStatus::Stopped;
    p.stop_sig = WSTOPSIG(wait_status);
  } else if (WIFCONTINUED(wait_status)) {
    p.status   = ProcStatus::Running;
  }
}

void JobTable::as_superjobs() {
  for (auto& j : mTable) {
    if (not j.job_id or j.super_pid <= 0) continue;
    Process shell;
    shell.pid      = j.super_pid;
    shell.text     = j.super_text;
    shell.status   = ProcStatus::Stopped;
    shell.stop_sig = SIGTSTP;
    j.procs = s::move(j.super_procs);
    str text;
    for (const auto& p : j.procs) text += p.text + " | ";
    j.procs.push_back(s::move(shell));
    j.text = text + j.super_text;
    j.super_procs.clear();
    j.super_pid = 0;
  }
}

void JobTable::sub_done(Job& j) {
  // zsh's handle_sub: a process killed by a signal kills the shell too.
  int killed_by = 0;
  for (const auto& p : j.procs)
    if (p.status == ProcStatus::Killed) {
      killed_by = p.stop_sig;
      break;
    }
  // `time`'s report for the job's own processes comes now (zsh deletes
  // the subjob).
  if (on_remove and not j.timing.empty()) on_remove(j);
  j.timing.clear();
  j.flags &= ~JOB_TIMED;
  Process shell;
  shell.pid  = j.super_pid;
  shell.text = j.super_text;
  if (j.super_status >= 0) record(shell, j.super_status);
  j.procs = s::move(j.super_procs);
  j.super_procs.clear();
  // Alone, or after stages whose group is gone, the shell leads the job's
  // group, and has the terminal (zsh's handle_sub, its `cp`).
  bool gone = s::all_of(j.procs.begin(), j.procs.end(), [](const Process& p) { return p.done(); })
          and ::kill(-j.pgid, 0) == -1 and errno == ESRCH;
  if (j.procs.empty() or gone) j.pgid = j.super_pid;
  // The job's text: its processes', as zsh's printjob joins them.
  str text;
  for (const auto& p : j.procs) text += p.text + " | ";
  j.procs.push_back(s::move(shell));
  j.text = text + j.super_text;
  j.flags |= JOB_WASSUPER;
  j.super_text.clear();
  j.super_pid = 0;
  j.super_status = -1;
  free_sub_slot(s::exchange(j.sub_slot, 0));
  j.status = JobStatus::Running;
  if (on_sub_done and j.procs.back().status == ProcStatus::Running) on_sub_done(j, killed_by);
  if (j.flags & JOB_DISOWNLATER) j.flags |= JOB_DISOWNED;
  mCurrent = j.job_id;   // (zsh's handle_sub: curjob)
}

bool JobTable::update(Pid pid, int wait_status) noexcept {
  for (auto& j : mTable) {
    if (not j.job_id) continue;
    // The shell that goes on after the job: only its end before then
    // counts (its own SIGSTOP doesn't).
    if (j.super_pid == pid) {
      if (WIFEXITED(wait_status) or WIFSIGNALED(wait_status)) j.super_status = wait_status;
      return true;
    }
    for (auto& p : j.super_procs)
      if (p.pid == pid) {
        record(p, wait_status);
        return true;
      }
    for (auto& p : j.procs) {
      if (p.pid != pid) continue;
      record(p, wait_status);
      if (not WIFCONTINUED(wait_status)) j.flags &= ~JOB_BGSUPER;
      if (p.done() and j.is_async()) remember(p.pid, p.exit_code);

      auto finished = [&] {
        return s::all_of(j.procs.begin(), j.procs.end(),
                         [](const Process& q) { return q.done(); });
      };
      bool all_done = finished();
      if (all_done and j.super_pid > 0) {
        sub_done(j);   // (`p` is gone)
        all_done = finished();
        // The subjob, never the job in the foreground, ran its course:
        // the CHLD trap runs for it (zsh's update_job), the job resumed
        // with `fg` or not.
        ++mChildEvents;
      }
      if (all_done) {
        if (not j.is_done()) {
          j.flags |= JOB_DONE | JOB_CHANGED;
          if (j.is_async() or (j.flags & JOB_CURSH)) ++mChildEvents;
        }
        j.status = j.procs.back().status == ProcStatus::Killed
                 ? JobStatus::Signalled : JobStatus::Done;
      } else if (j.settled()) {
        if (j.status != JobStatus::Stopped) {
          j.status = JobStatus::Stopped;
          j.flags |= JOB_CHANGED;
          if (j.is_async() or (j.flags & JOB_CURSH)) ++mChildEvents;
          // A foreground job becomes current where its stop is reported.
          if (j.is_async()) set_current(j.job_id);
        }
      } else {
        j.status = JobStatus::Running;
      }
      return true;
    }
  }
  // A command waited for without a job (wait_command), reaped by someone
  // else meanwhile (a trap's reaping): its status is kept for its waiter.
  if (s::find(mExpected.begin(), mExpected.end(), pid) != mExpected.end()
      and (WIFEXITED(wait_status) or WIFSIGNALED(wait_status))) {
    remember(pid, WIFEXITED(wait_status) ? WEXITSTATUS(wait_status)
                                         : 128 + WTERMSIG(wait_status));
    return true;
  }
  return false;
}

void JobTable::mark_reaped(Pid pid) noexcept {
  for (auto& j : mTable) {
    if (not j.job_id) continue;
    for (auto& p : j.procs)
      if (p.pid == pid) {
        (void)update(pid, (p.exit_code & 0xff) << 8);   // as WIFEXITED with it
        return;
      }
  }
}

opt<str> JobTable::take_change(int id, bool long_format) {
  auto found = get(id);
  if (not found or not (found->get().flags & JOB_CHANGED)) return s::nullopt;
  found->get().flags &= ~JOB_CHANGED;
  return format(found->get(), long_format);
}

void JobTable::reap() {
  for (int id : ids()) {
    const auto& j = mTable[static_cast<s::size_t>(id)];
    if (j.is_done() or (j.flags & JOB_DISOWNED)) remove(id);
  }
}

void JobTable::forget_finished_async() {
  for (int id : ids()) {
    const auto& j = mTable[static_cast<s::size_t>(id)];
    if (j.is_done() and j.is_async()) remove(id);
  }
}

Result<int> JobTable::find(strv spec) const {
  auto fail = [](str msg) {
    return s::unexpected(ShellError{ErrorKind::ExecError, s::move(msg)});
  };
  strv s = spec;
  // Without a `%` it is a command's name (zsh's getjob): `jobs 1` looks
  // for a job `1 …`.
  bool name = not s.starts_with('%');
  if (not name) s.remove_prefix(1);
  auto shown = [&](int k) {
    return live(k) and not (mTable[static_cast<s::size_t>(k)].flags & JOB_SUBSLOT);
  };
  // The current or previous job's number may be a slot no job is in, but
  // one a running pipeline holds (as zsh's curjob is left where a job was
  // when a pipeline took its slot after it): no such job then, unless it
  // is a subshell's own (zsh's bin_fg on a job not in use, or STAT_NOPRINT).
  auto named = [&](int k, const char* none) -> Result<int> {
    if (k == 0) return fail(none);
    if (not shown(k) and not own_slot(k)) return fail(str(spec) + ": no such job");
    return k;
  };
  if (not name and (s.empty() or s == "%" or s == "+"))
    return named(mCurrent, "no current job");
  if (not name and s == "-") return named(mPrevious, "no previous job");
  if (not name and s::all_of(s.begin(), s.end(),
                [](char c) { return s::isdigit(static_cast<unsigned char>(c)); })) {
    int n = 0;
    for (char c : s) {
      n = n * 10 + (c - '0');
      if (n > 1'000'000) break;
    }
    auto j = get(n);
    // A foreground job being waited for is not one the user can name.
    if (not j or not (j->get().is_async() or j->get().is_stopped()))
      return fail(str(spec) + ": no such job");
    return n;
  }
  bool anywhere = not name and s.starts_with('?');
  strv needle = anywhere ? s.substr(1) : s;
  for (auto it = mTable.rbegin(); it != mTable.rend(); ++it) {
    if (not it->job_id or not (it->is_async() or it->is_stopped())) continue;
    bool hit = anywhere ? it->text.find(needle) != str::npos
                        : strv(it->text).starts_with(needle);
    if (hit) return it->job_id;
  }
  return fail("job not found: " + str(s));
}

int JobTable::named(strv prefix) const noexcept {
  for (auto it = mTable.rbegin(); it != mTable.rend(); ++it) {
    if (not it->job_id or not (it->is_async() or it->is_stopped()) or it->procs.empty())
      continue;
    const Process& first = it->procs.front();
    strv text = first.text.empty() and it->procs.size() == 1 ? strv(it->text) : strv(first.text);
    if (not text.empty() and text.starts_with(prefix)) return it->job_id;
  }
  return 0;
}

str JobTable::format(const Job& j, bool long_format, bool pgid_only) const {
  char mark = j.job_id == mCurrent ? '+' : j.job_id == mPrevious ? '-' : ' ';
  str prefix = "[" + s::to_string(j.job_id) + "]  " + mark + " ";
  bool per_proc = j.procs.size() > 1
               and s::all_of(j.procs.begin(), j.procs.end(),
                             [](const Process& p) { return not p.text.empty(); });
  // As zsh's printjob: a pipeline whose processes differ in state gets a
  // line for each, also in the short format, with the states padded alike.
  bool differ = per_proc
            and s::any_of(j.procs.begin(), j.procs.end(), [&](const Process& p) {
                  return proc_status_text(p) != proc_status_text(j.procs.front());
                });
  s::size_t width = 9;
  if (differ)
    for (const auto& p : j.procs) width = s::max(width, proc_status_text(p).size());
  auto pad = [&](str t) {
    if (t.size() < width) t.append(width - t.size(), ' ');
    return t;
  };
  // Without job control zsh lists every process of a pipeline anyway.
  bool split = differ or (per_proc and not (j.flags & JOB_PGRP));
  if (not long_format and not pgid_only and not split)
    return prefix + pad9(j.status_text()) + "  " + j.text;

  if (not per_proc) {
    Pid pid = pgid_only or j.procs.empty() ? j.pgid : j.procs.front().pid;
    return prefix + s::to_string(pid) + " " + pad9(j.status_text()) + "  " + j.text;
  }
  str out;
  str pgid_field = s::to_string(j.pgid) + " ";
  for (s::size_t i = 0; i < j.procs.size(); ++i) {
    const auto& p = j.procs[i];
    if (i > 0) out += '\n';
    out += i == 0 ? prefix : str(prefix.size(), ' ');
    if (pgid_only)        out += i == 0 ? pgid_field : str(pgid_field.size(), ' ');
    else if (long_format) out += s::to_string(p.pid) + " ";
    out += pad(proc_status_text(p)) + "  " + p.text;
    if (i + 1 < j.procs.size()) out += " | ";
  }
  return out;
}

str JobTable::format_foreground(const Job& j) const {
  bool per_proc = j.procs.size() > 1
               and s::all_of(j.procs.begin(), j.procs.end(),
                             [](const Process& p) { return not p.text.empty(); });
  bool differ = per_proc
            and s::any_of(j.procs.begin(), j.procs.end(), [&](const Process& p) {
                  return proc_status_text(p) != proc_status_text(j.procs.front());
                });
  // (A pipeline whose last stage ran in the shell has one process: its
  // text, as zsh's printjob shows the processes.)
  const str& text = j.procs.size() == 1 and not j.procs[0].text.empty() ? j.procs[0].text
                                                                       : j.text;
  if (not differ) return shell_name() + ": " + pad9(j.status_text()) + "  " + text;
  s::size_t width = 9;
  for (const auto& p : j.procs) width = s::max(width, proc_status_text(p).size());
  str out;
  for (s::size_t i = 0; i < j.procs.size(); ++i) {
    const auto& p = j.procs[i];
    str st = proc_status_text(p);
    st.append(width - st.size(), ' ');
    if (i > 0) out += '\n';
    out += shell_name() + ": " + st + "  " + p.text;
    if (i + 1 < j.procs.size()) out += " | ";
  }
  return out;
}

str JobTable::format_status(const Job& j, strv status) const {
  char mark = j.job_id == mCurrent ? '+' : j.job_id == mPrevious ? '-' : ' ';
  return "[" + s::to_string(j.job_id) + "]  " + mark + " "
       + pad9(str(status)) + "  " + j.text;
}

bool JobTable::has_changes() const noexcept {
  for (const auto& j : mTable)
    if (j.job_id and (j.flags & JOB_CHANGED)) return true;
  return false;
}

void JobTable::for_each(func<void(const Job&)> fn) const {
  for (const auto& j : mTable)
    if (j.job_id and not (j.flags & JOB_SUBSLOT)) fn(j);
}

vec<int> JobTable::ids() const {
  vec<int> v;
  for (const auto& j : mTable)
    if (j.job_id and not (j.flags & JOB_SUBSLOT)) v.push_back(j.job_id);
  return v;
}

int JobTable::running_count() const noexcept {
  int n = 0;
  for (const auto& j : mTable)
    if (j.job_id and j.is_running() and j.is_async()) ++n;
  return n;
}

void JobTable::remember(Pid pid, int status) {
  s::erase_if(mRemembered, [&](const auto& e) { return e.first == pid; });
  if (mRemembered.size() >= 1024) mRemembered.erase(mRemembered.begin());
  mRemembered.emplace_back(pid, status);
}

opt<int> JobTable::take_remembered(Pid pid) noexcept {
  for (auto it = mRemembered.begin(); it != mRemembered.end(); ++it) {
    if (it->first != pid) continue;
    int status = it->second;
    mRemembered.erase(it);
    return status;
  }
  return s::nullopt;
}

}  // namespace jfsh
