#!/usr/bin/env python3
"""bench.py --jfsh PATH [--zsh PATH] [options] [NAME...]

Times jfsh against zsh (M20 phase 20rr, `make bench-jfsh'):

  startup   SHELL -f -c :
  prompt    Enter to the next prompt, in an interactive shell on a terminal
  history   fc -R of a file of 50,000 lines, in a new shell
  pipeline  cat FILE | cat | wc -c, FILE being 1 MB, in a new shell

and fails (status 1) when jfsh takes more than LIMIT times what zsh does.  The
limit is 1.2 (--limit) for each but those in KNOWN, below.

The two shells take turns, so that what else the machine does falls on both,
and the figure is the ratio of their medians.  One above its limit is measured
again, up to --retries times, and fails only if it is above it every time: a
busy minute passes, a slower shell doesn't.  With --report one above its limit
is a warning (GitHub's ::warning::) and no failure; a shell that is missing,
fails, ends, hangs or prints something else still fails.  Nothing of the
caller's environment reaches the shells; they have a home directory of their
own.

Only the standard library; macOS and Linux.
"""
import argparse
import os
import pty
import select
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import time

LINES = 50_000
MB = 1 << 20

# What jfsh doesn't meet yet, and the limit that keeps it from getting worse.
# Linux: jfsh starts in 0.87 ms and zsh in 0.58 (1.49 to 1.51 in 20 runs): it
# loads the libraries that zsh's modules load when they are wanted, and has
# more to relocate.  The pipeline, of 2 ms, has that start in it (1.16 to 1.25).
KNOWN = {
    ('linux', 'startup'): 1.7,
    ('linux', 'pipeline'): 1.35,
}


def environment(home):
    return {'PATH': '/usr/bin:/bin', 'HOME': home, 'LOGNAME': 'bench', 'TERM': 'xterm-256color',
            'LANG': 'en_US.UTF-8'}


class Command:
    """A new shell that runs `script`, from its start to its end."""

    def __init__(self, script, output, runs):
        self.script, self.output, self.runs = script, output, runs

    def measure(self, shells, home, runs):
        env = environment(home)
        for sh in shells:   # it does what it should, or its time means nothing
            try:
                r = subprocess.run([sh, '-f', '-c', self.script], env=env, text=True,
                                   stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
            except subprocess.TimeoutExpired:
                sys.exit(f'bench: {sh} -f -c {self.script!r}: not done in 60 s')
            if (r.returncode, r.stdout.strip(), r.stderr) != (0, self.output, ''):
                sys.exit(f'bench: {sh} -f -c {self.script!r}: status {r.returncode}, '
                         f'output {r.stdout[-200:]!r}, errors {r.stderr[-200:]!r}')
        null = os.open(os.devnull, os.O_RDWR)
        to_null = [(os.POSIX_SPAWN_DUP2, null, fd) for fd in (0, 1, 2)]
        times = [[], []]
        for i in range(runs or self.runs):
            for k in (0, 1) if i % 2 else (1, 0):
                sh = shells[k]
                start = time.perf_counter()
                pid = os.posix_spawn(sh, [sh, '-f', '-c', self.script], env, file_actions=to_null)
                _, status = os.waitpid(pid, 0)
                times[k].append(time.perf_counter() - start)
                if status:
                    sys.exit(f'bench: {sh} -f -c {self.script!r}: wait status {status}')
        os.close(null)
        return times


class Terminal:
    """An interactive shell on a pseudo-terminal."""
    PROMPT = b'bench-prompt> '

    def __init__(self, sh, home):
        self.sh = sh
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.execve(sh, [sh, '-f', '-i'], environment(home))
        self.seen = b''
        self.until(b'% ')
        # (The echo of this line isn't the prompt: it has the quotes.)
        self.write(b"PS1='bench''-prompt> '\r")
        self.until(self.PROMPT)

    def fail(self, what):
        sys.exit(f'bench: {self.sh} -f -i: {what}; it wrote {self.seen[-500:]!r}')

    def read(self):
        """What the shell wrote, when there is something.  Its end is b'' on
        macOS and EIO on Linux."""
        try:
            got = os.read(self.fd, 1 << 16)
        except OSError:
            got = b''
        if not got:
            self.fail('the shell ended')
        self.seen += got

    def write(self, text):
        try:
            os.write(self.fd, text)
        except OSError:
            self.fail('the shell ended')

    def until(self, text):
        end = time.monotonic() + 20
        while text not in self.seen:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.fd], [], [], left)[0]:
                self.fail(f'no {text!r} in 20 s')
            self.read()

    def enter(self):
        time.sleep(.003)   # (the shell has gone to wait for a key)
        while select.select([self.fd], [], [], 0)[0]:
            self.read()
        self.seen = b''
        start = time.perf_counter()
        self.write(b'\r')
        self.until(self.PROMPT)
        return time.perf_counter() - start

    def close(self):
        os.kill(self.pid, signal.SIGKILL)
        os.close(self.fd)
        os.waitpid(self.pid, 0)


class Prompt:
    runs = 300

    def measure(self, shells, home, runs):
        terminals = []
        try:
            for sh in shells:
                terminals.append(Terminal(sh, home))
            times = [[], []]
            for i in range(runs or self.runs):
                for k in (0, 1) if i % 2 else (1, 0):
                    times[k].append(terminals[k].enter())
            return times
        finally:
            for t in terminals:
                t.close()


BENCHMARKS = {
    'startup': Command(':', '', 200),
    'prompt': Prompt(),
    # ($HISTSIZE is 30 as a shell starts.)  The last line is there: all were read.
    'history': Command(f'HISTSIZE=60000 SAVEHIST=60000; fc -R history; fc -ln {LINES} {LINES}',
                       f'echo command number {LINES - 1} with some text', 40),
    'pipeline': Command('cat megabyte | cat | wc -c', str(MB), 60),
}


def main():
    p = argparse.ArgumentParser(usage=__doc__)
    p.add_argument('--jfsh', required=True)
    p.add_argument('--zsh', default='/bin/zsh')
    p.add_argument('--limit', type=float, default=1.2)
    p.add_argument('--report', action='store_true', help='only warn of what is over its limit')
    p.add_argument('--retries', type=int, default=2)
    p.add_argument('--runs', type=int, default=0, help="of each shell, in place of each one's own")
    p.add_argument('names', nargs='*')
    args = p.parse_args()
    for name in args.names:
        if name not in BENCHMARKS:
            p.error(f'no benchmark {name} ({", ".join(BENCHMARKS)})')
    shells = []
    for sh in (args.zsh, args.jfsh):
        found = shutil.which(sh)
        if not found:
            p.error(f'no shell {sh}')
        shells.append(os.path.abspath(found))

    failed = []
    with tempfile.TemporaryDirectory(prefix='jfsh-bench.') as home:
        os.chdir(home)
        with open('history', 'w') as f:
            for i in range(LINES):
                f.write(f': {1700000000 + i}:0;echo command number {i} with some text\n')
        with open('megabyte', 'w') as f:
            f.write(('x' * 63 + '\n') * (MB // 64))
        print(f'{"median, ms":12}{"zsh":>9}{"jfsh":>9}{"ratio":>8}{"limit":>7}')
        for name in args.names or BENCHMARKS:
            limit = KNOWN.get((sys.platform, name), args.limit)
            for attempt in range(args.retries + 1):
                zsh, jfsh = (statistics.median(t) * 1e3
                             for t in BENCHMARKS[name].measure(shells, home, args.runs))
                ok = jfsh <= limit * zsh
                print(f'{name:12}{zsh:9.3f}{jfsh:9.3f}{jfsh / zsh:8.2f}{limit:7.2f}'
                      f'{"" if ok else "   over the limit"}', flush=True)
                if ok:
                    break
            else:
                failed.append(name)
    if failed:
        said = f'too slow, {args.retries + 1} times over: {", ".join(failed)}'
        print(f'::warning title=jfsh benchmarks::{said}' if args.report else f'bench: {said}')
    return 1 if failed and not args.report else 0


if __name__ == '__main__':
    sys.exit(main())
