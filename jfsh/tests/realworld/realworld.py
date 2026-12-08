#!/usr/bin/env python3
"""M20 phase 20b: the real-world .zshrc corpus, jfsh against zsh 5.9.

Each setup is a fresh user's startup files for one framework (oh-my-zsh,
prezto, powerlevel10k, starship; see SETUPS).  For each setup, zsh and
then jfsh run on a pseudo-terminal, both with no flags, in the same
scratch tree (HOME the setup's home, a scratch git repository the working
directory, a fixed environment), made afresh for each shell so neither
sees the other's caches.  The driver keeps a screen (a small VT100/xterm
emulator, below) and compares, after normalising what must differ (see
normalise()):

  start     the screen once the startup files have run and the prompt is
            drawn (startup errors show on it), and the shell then runs a
            command;
  warm      the same on a second start, with the caches the first left
            (compdump, powerlevel10k's instant prompt);
  complete  the screen after Tab on each of COMPLETIONS, one at a time from
            a cleared screen;

and reports the time from the shell's start to the last byte of its
settled first screen (cold, and the median of the warm starts), warning
when jfsh's warm start is over 500 ms (a number, not a failure: it
depends on the machine and its load).

Screens are compared cell by cell, characters and SGR attributes (the
emulator's state, so equivalent escape sequences compare equal), with the
cursor.  What may differ, and is made the same first:
  - a row starting `jfsh:` (a message naming the shell: errors, the "do
    you wish to see all" question) reads `zsh:`, one cell shorter;
  - a clock (hh:mm:ss) is `hh:mm:ss` (powerlevel10k classic's time).
What the setups change from a fresh install, so that nothing reaches the
network and both shells see the same thing:
  - the frameworks are copied without their .git: oh-my-zsh's update
    check stops at "not a git repository" instead of asking GitHub;
  - powerlevel10k's gitstatusd (a binary it downloads on first use) is off
    (POWERLEVEL9K_DISABLE_GITSTATUS, set after ~/.p10k.zsh, which unsets
    every POWERLEVEL9K_ parameter): its git segment comes from vcs_info;
  - starship is the stand-in jfsh/tests/realworld/starship, which prints
    starship's own zsh script (from the corpus) for `starship init zsh`
    and a fixed prompt from the arguments it is given.

The known differences are listed in expected.txt (`SETUP | CHECK |
REASON`): the run fails on a difference not listed, and notes a listed one
that no longer differs.  Exit status 77 (skipped) when the corpus isn't
fetched (jfsh/tests/realworld/fetch.sh).

  realworld.py [--jfsh BIN] [--zsh BIN] [--corpus DIR] [-v] [--keep]
               [--only CHECK] [--show] [SETUP ...]

-v prints every differing screen pair; --show every screen; --keep keeps
the scratch tree (printed).  Nothing from the user's environment or home
reaches the shells: the environment is built from scratch.
"""

import argparse
import codecs
import fcntl
import os
import pty
import pwd
import re
import select
import shutil
import signal
import statistics
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
SKIPPED = 77

ROWS, COLS = 40, 120

PINS = {
    'ohmyzsh': 'f79c2db60460731cf79b10e7e05a86e4cb7726b9',
    'prezto': 'a7c61670c3492358bfe1dd793cb891987bbb4f49',
    'powerlevel10k': '50a35cc8d9f1488d18fb8aea6cddcfc31189cc9f',
    'starship': 'ba231256ab937d08262f9081103eae88081d343f',
}

# ---------------------------------------------------------------------------
# The screen: enough of xterm for what zsh's line editor and the prompt
# themes send (cursor motion, erasure, insert/delete, scroll regions,
# deferred autowrap, SGR attributes; OSC titles and modes are ignored).
# Each cell holds a character and the SGR state it was drawn with.

def char_width(c):
    if unicodedata.combining(c):
        return 0
    if unicodedata.east_asian_width(c) in ('W', 'F'):
        return 2
    return 1


class Screen:
    def __init__(self, rows=ROWS, cols=COLS):
        self.rows, self.cols = rows, cols
        self.grid = [[(' ', '') for _ in range(cols)] for _ in range(rows)]
        self.y = self.x = 0
        self.wrap = False
        self.attr = {}
        self.top, self.bot = 0, rows - 1
        self.saved = (0, 0)
        self.pending = ''
        self.decoder = codecs.getincrementaldecoder('utf-8')(errors='replace')
        self.replies = b''       # answers to device status reports
        self.scrollback = []     # rows scrolled off the top

    def sgr_key(self):
        return ';'.join(f'{k}={v}' for k, v in sorted(self.attr.items()))

    def blank(self):
        return [(' ', '') for _ in range(self.cols)]

    def scroll_up(self, n=1):
        for _ in range(n):
            if self.top == 0:
                self.scrollback.append(self.grid[0])
            del self.grid[self.top]
            self.grid.insert(self.bot, self.blank())

    def scroll_down(self, n=1):
        for _ in range(n):
            del self.grid[self.bot]
            self.grid.insert(self.top, self.blank())

    def linefeed(self):
        if self.y == self.bot:
            self.scroll_up()
        elif self.y < self.rows - 1:
            self.y += 1

    def put(self, c):
        w = char_width(c)
        if w == 0:
            return
        if self.wrap or self.x + w > self.cols:
            self.x = 0
            self.linefeed()
            self.wrap = False
        self.grid[self.y][self.x] = (c, self.sgr_key())
        if w == 2 and self.x + 1 < self.cols:
            self.grid[self.y][self.x + 1] = ('', self.sgr_key())
        if self.x + w >= self.cols:
            self.x = self.cols - 1
            self.wrap = True
        else:
            self.x += w

    def sgr(self, ps):
        if not ps:
            ps = [0]
        i = 0
        while i < len(ps):
            p = ps[i]
            if p == 0:
                self.attr = {}
            elif p in (1, 2, 3, 4, 5, 7, 8, 9):
                self.attr['a%d' % p] = 1
            elif p == 22:
                self.attr.pop('a1', None)
                self.attr.pop('a2', None)
            elif p in (23, 24, 25, 27, 28, 29):
                self.attr.pop('a%d' % (p - 20), None)
            elif 30 <= p <= 37 or 90 <= p <= 97:
                self.attr['fg'] = str(p - 30 if p < 90 else p - 90 + 8)
            elif 40 <= p <= 47 or 100 <= p <= 107:
                self.attr['bg'] = str(p - 40 if p < 100 else p - 100 + 8)
            elif p in (38, 48):
                key = 'fg' if p == 38 else 'bg'
                if i + 2 < len(ps) and ps[i + 1] == 5:
                    self.attr[key] = str(ps[i + 2])
                    i += 2
                elif i + 1 < len(ps) and ps[i + 1] == 2 and i + 4 < len(ps):
                    self.attr[key] = 'rgb%d,%d,%d' % tuple(ps[i + 2:i + 5])
                    i += 4
            elif p == 39:
                self.attr.pop('fg', None)
            elif p == 49:
                self.attr.pop('bg', None)
            i += 1

    def csi(self, priv, ps, final):
        def p(i, d=1):
            v = ps[i] if i < len(ps) and ps[i] is not None else 0
            return v if v else d
        if priv:            # private modes (?2004h, ?25l, …): nothing to draw
            return
        if final != 'm':
            self.wrap = False
        if final == 'A':
            self.y = max(self.top if self.y >= self.top else 0, self.y - p(0))
        elif final == 'B':
            self.y = min(self.bot if self.y <= self.bot else self.rows - 1, self.y + p(0))
        elif final == 'C':
            self.x = min(self.cols - 1, self.x + p(0))
        elif final == 'D':
            self.x = max(0, self.x - p(0))
        elif final == 'E':
            self.y = min(self.rows - 1, self.y + p(0))
            self.x = 0
        elif final == 'F':
            self.y = max(0, self.y - p(0))
            self.x = 0
        elif final == 'G' or final == '`':
            self.x = min(self.cols - 1, p(0) - 1)
        elif final == 'd':
            self.y = min(self.rows - 1, p(0) - 1)
        elif final in 'Hf':
            self.y = min(self.rows - 1, p(0) - 1)
            self.x = min(self.cols - 1, p(1) - 1)
        elif final == 'J':
            m = p(0, 0)
            if m == 0:
                self.grid[self.y][self.x:] = self.blank()[self.x:]
                for r in range(self.y + 1, self.rows):
                    self.grid[r] = self.blank()
            elif m == 1:
                self.grid[self.y][:self.x + 1] = self.blank()[:self.x + 1]
                for r in range(0, self.y):
                    self.grid[r] = self.blank()
            else:
                self.grid = [self.blank() for _ in range(self.rows)]
        elif final == 'K':
            m = p(0, 0)
            row = self.grid[self.y]
            if m == 0:
                row[self.x:] = self.blank()[self.x:]
            elif m == 1:
                row[:self.x + 1] = self.blank()[:self.x + 1]
            else:
                self.grid[self.y] = self.blank()
        elif final == 'X':
            n = p(0)
            row = self.grid[self.y]
            for i in range(self.x, min(self.cols, self.x + n)):
                row[i] = (' ', '')
        elif final == 'P':
            n = p(0)
            row = self.grid[self.y]
            del row[self.x:self.x + n]
            row.extend([(' ', '')] * (self.cols - len(row)))
        elif final == '@':
            n = p(0)
            row = self.grid[self.y]
            for _ in range(n):
                row.insert(self.x, (' ', ''))
            del row[self.cols:]
        elif final == 'L':
            if self.top <= self.y <= self.bot:
                for _ in range(p(0)):
                    del self.grid[self.bot]
                    self.grid.insert(self.y, self.blank())
        elif final == 'M':
            if self.top <= self.y <= self.bot:
                for _ in range(p(0)):
                    del self.grid[self.y]
                    self.grid.insert(self.bot, self.blank())
        elif final == 'S':
            self.scroll_up(p(0))
        elif final == 'T':
            self.scroll_down(p(0))
        elif final == 'r':
            self.top = p(0) - 1
            self.bot = (ps[1] if len(ps) > 1 and ps[1] else self.rows) - 1
            self.y, self.x = 0, 0
        elif final == 'm':
            self.sgr([v or 0 for v in ps])
        elif final == 'n' and p(0) == 6:
            self.replies += b'\x1b[%d;%dR' % (self.y + 1, self.x + 1)
        elif final == 's':
            self.saved = (self.y, self.x)
        elif final == 'u':
            self.y, self.x = self.saved

    def feed(self, data):
        # A UTF-8 sequence cut by the read waits for its end; so does an
        # escape sequence (self.pending).
        text = self.pending + self.decoder.decode(data)
        self.pending = ''
        i, n = 0, len(text)
        while i < n:
            c = text[i]
            if c == '\x1b':
                j = self.escape(text, i)
                if j is None:
                    self.pending = text[i:]
                    return
                i = j
                continue
            i += 1
            if c == '\r':
                self.x = 0
                self.wrap = False
            elif c == '\n' or c == '\x0b' or c == '\x0c':
                self.linefeed()
                self.wrap = False
            elif c == '\b':
                if self.wrap:
                    self.wrap = False
                else:
                    self.x = max(0, self.x - 1)
            elif c == '\t':
                self.x = min(self.cols - 1, (self.x // 8 + 1) * 8)
            elif c in '\a\x00\x0e\x0f':
                pass
            elif ord(c) < 32 or c == '\x7f':
                pass
            else:
                self.put(c)

    # Returns the index after the escape at text[i], or None when it is cut off.
    def escape(self, text, i):
        n = len(text)
        if i + 1 >= n:
            return None
        c = text[i + 1]
        if c == '[':
            j = i + 2
            while j < n and not ('@' <= text[j] <= '~'):
                j += 1
            if j >= n:
                return None
            body = text[i + 2:j]
            priv = body[:1] in ('?', '>', '<', '=')
            if priv:
                body = body[1:]
            ps = [int(x) if x.isdigit() else None for x in body.split(';')] if body else []
            self.csi(priv, ps, text[j])
            return j + 1
        if c == ']':
            j = i + 2
            while j < n:
                if text[j] == '\a':
                    return j + 1
                if text[j] == '\x1b' and j + 1 < n and text[j + 1] == '\\':
                    return j + 2
                j += 1
            return None
        if c in '()*+':
            return i + 3 if i + 2 < n else None
        if c == '7':
            self.saved = (self.y, self.x)
        elif c == '8':
            self.y, self.x = self.saved
        elif c == 'M':
            if self.y == self.top:
                self.scroll_down()
            elif self.y > 0:
                self.y -= 1
        elif c == 'D':
            self.linefeed()
        elif c == 'E':
            self.x = 0
            self.linefeed()
        elif c == 'c':
            self.__init__(self.rows, self.cols)
        return i + 2

    def lines(self, attrs=False, scrollback=False, rename=False):
        out = []
        rows = (self.scrollback if scrollback else []) + self.grid
        if rename:
            rows = [renamed(r) for r in rows]
        for row in rows:
            if attrs:
                # Runs of one attribute, as `[attr]text`.
                s, cur = '', None
                for ch, a in row:
                    if a != cur and ch != ' ':
                        s += '[' + a + ']'
                        cur = a
                    elif a != cur and ch == ' ' and a:
                        s += '[' + a + ']'
                        cur = a
                    s += ch
                out.append(s.rstrip())
            else:
                out.append(''.join(ch for ch, _ in row).rstrip())
        while out and not out[-1]:
            out.pop()
        return out

    # The screen (after the rows scrolled away, with `scrollback`) and the
    # cursor.
    # `rename`: jfsh's messages as zsh's (see renamed()).
    def text(self, attrs=False, scrollback=False, rename=False):
        x = self.x
        if rename and renamed(self.grid[self.y]) is not self.grid[self.y] and x > 0:
            x -= 1
        return ('\n'.join(self.lines(attrs, scrollback, rename)) + '\n'
                + ('cursor %d,%d' % (self.y, x)))


# A row that starts with `jfsh:` (a message naming the shell, as zsh's
# start `zsh:`) with `zsh:` there instead, one cell shorter; other rows as
# they are.
def renamed(row):
    if ''.join(ch for ch, _ in row[:5]) != 'jfsh:':
        return row
    return [('z', row[1][1])] + row[2:] + [(' ', '')]


# ---------------------------------------------------------------------------
# A shell on a pseudo-terminal.

class ShellGone(Exception):
    """The shell closed its terminal while the driver still had keys for it."""


class Session:
    def __init__(self, argv, env, cwd, rows=ROWS, cols=COLS):
        self.argv = argv
        self.screen = Screen(rows, cols)
        self.raw = b''
        self.start = time.monotonic()
        self.last = None              # when the last byte arrived
        pid, fd = pty.fork()
        if pid == 0:
            try:
                fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
                os.chdir(cwd)
                os.execve(argv[0], argv, env)
            finally:
                os._exit(127)
        self.pid, self.fd = pid, fd

    def read(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        try:
            d = os.read(self.fd, 65536)
        except OSError:
            return None
        if not d:
            return None
        self.last = time.monotonic()
        self.raw += d
        self.screen.feed(d)
        if self.screen.replies:
            os.write(self.fd, self.screen.replies)
            self.screen.replies = b''
        return True

    # Reads until nothing arrives for `quiet` seconds (after at least one
    # byte when `first`), or `limit` seconds pass.  False when the shell
    # closed the terminal.
    def settle(self, quiet, limit, first=False):
        end = time.monotonic() + limit
        got = False
        idle_since = time.monotonic()
        while time.monotonic() < end:
            r = self.read(0.05)
            if r is None:
                return False
            now = time.monotonic()
            if r:
                got = True
                idle_since = now
            elif now - idle_since >= quiet and (got or not first):
                return True
        return True

    def send(self, s):
        try:
            os.write(self.fd, s.encode() if isinstance(s, str) else s)
        except OSError as e:
            raise ShellGone('%s exited early (%s)' % (self.argv[0], e.strerror)) from e

    def expect(self, needle, limit):
        end = time.monotonic() + limit
        mark = len(self.raw)
        while time.monotonic() < end:
            if needle.encode() in self.raw[max(0, mark - len(needle)):]:
                return True
            if self.read(0.05) is None:
                return needle.encode() in self.raw[mark:]
        return False

    # The shell ends as when its terminal closes: SIGHUP, and a few seconds
    # to go (zsh then saves its history and drops the history file's lock,
    # which a shell killed outright leaves for the next start to wait 10 s
    # on).  Then the shell, everything it started (snapshot of the process
    # tree: zpty and async workers live in their own sessions) and its
    # session are killed, whatever is left of them.
    def close(self):
        procs = descendants(self.pid)
        try:
            os.killpg(self.pid, signal.SIGHUP)
        except OSError:
            pass
        end = time.monotonic() + 3.0
        reaped = False
        while time.monotonic() < end:
            if self.read(0.05) is None:
                time.sleep(0.05)
            try:
                if os.waitpid(self.pid, os.WNOHANG)[0] == self.pid:
                    reaped = True
                    break
            except OSError:
                reaped = True
                break
        try:
            os.close(self.fd)
        except OSError:
            pass
        for p in ([] if reaped else [self.pid]) + procs:
            try:
                os.kill(p, signal.SIGKILL)
            except OSError:
                pass
        try:
            os.killpg(self.pid, signal.SIGKILL)
        except OSError:
            pass
        if not reaped:
            try:
                os.waitpid(self.pid, 0)
            except OSError:
                pass


def descendants(pid):
    try:
        out = subprocess.run(['/bin/ps', '-A', '-o', 'pid=,ppid='], capture_output=True,
                             text=True, check=False).stdout
    except OSError:
        return []
    kids = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) == 2:
            kids.setdefault(int(f[1]), []).append(int(f[0]))
    found, todo = [], [pid]
    while todo:
        for k in kids.get(todo.pop(), []):
            found.append(k)
            todo.append(k)
    return found


# ---------------------------------------------------------------------------
# The setups: what a fresh user of each framework has in $HOME.

def copy_tree(src, dst):
    # The frameworks without their git metadata: oh-my-zsh's update check
    # stops at "$ZSH is not a git repository" instead of asking GitHub.
    shutil.copytree(src, dst, symlinks=True,
                    ignore=shutil.ignore_patterns('.git', '.github'))


def omz_zshrc(corpus, theme, plugins, before='', after=''):
    with open(os.path.join(corpus, 'ohmyzsh', 'templates', 'zshrc.zsh-template')) as f:
        t = f.read()
    t = t.replace('ZSH_THEME="robbyrussell"', 'ZSH_THEME="%s"' % theme)
    t = t.replace('plugins=(git)', 'plugins=(%s)' % plugins)
    return before + t + after


P10K_INSTANT = '''# Enable Powerlevel10k instant prompt. Should stay close to the top of ~/.zshrc.
# Initialization code that may require console input (password prompts, [y/n]
# confirmations, etc.) must go above this block; everything else may go below.
if [[ -r "${XDG_CACHE_HOME:-$HOME/.cache}/p10k-instant-prompt-${(%):-%n}.zsh" ]]; then
  source "${XDG_CACHE_HOME:-$HOME/.cache}/p10k-instant-prompt-${(%):-%n}.zsh"
fi

'''
P10K_CONFIG = '''
# To customize prompt, run `p10k configure` or edit ~/.p10k.zsh.
[[ ! -f ~/.p10k.zsh ]] || source ~/.p10k.zsh
'''
# gitstatusd is a binary powerlevel10k downloads on first use: off, so
# the git segment comes from vcs_info and nothing is fetched or run.  (Set
# after ~/.p10k.zsh, which unsets every POWERLEVEL9K_ parameter first;
# powerlevel10k reads them at the first prompt.)
P10K_NO_GITSTATUS = 'typeset -g POWERLEVEL9K_DISABLE_GITSTATUS=true\n'


def setup_omz(corpus, home):
    copy_tree(os.path.join(corpus, 'ohmyzsh'), os.path.join(home, '.oh-my-zsh'))
    write(home, '.zshrc', omz_zshrc(corpus, 'robbyrussell', 'git'))


def setup_omz_themes(corpus, home):
    copy_tree(os.path.join(corpus, 'ohmyzsh'), os.path.join(home, '.oh-my-zsh'))
    write(home, '.zshrc', omz_zshrc(corpus, 'agnoster',
                                    'git sudo extract colored-man-pages z history'))


def setup_omz_p10k(corpus, home):
    copy_tree(os.path.join(corpus, 'ohmyzsh'), os.path.join(home, '.oh-my-zsh'))
    copy_tree(os.path.join(corpus, 'powerlevel10k'),
              os.path.join(home, '.oh-my-zsh', 'custom', 'themes', 'powerlevel10k'))
    shutil.copy(os.path.join(corpus, 'powerlevel10k', 'config', 'p10k-classic.zsh'),
                os.path.join(home, '.p10k.zsh'))
    write(home, '.zshrc', omz_zshrc(corpus, 'powerlevel10k/powerlevel10k', 'git',
                                    P10K_INSTANT, P10K_CONFIG + P10K_NO_GITSTATUS))


def setup_p10k(corpus, home):
    copy_tree(os.path.join(corpus, 'powerlevel10k'), os.path.join(home, 'powerlevel10k'))
    shutil.copy(os.path.join(corpus, 'powerlevel10k', 'config', 'p10k-lean.zsh'),
                os.path.join(home, '.p10k.zsh'))
    write(home, '.zshrc', P10K_INSTANT + 'autoload -Uz compinit && compinit\n'
          + 'source ~/powerlevel10k/powerlevel10k.zsh-theme\n' + P10K_CONFIG + P10K_NO_GITSTATUS)


def setup_prezto(corpus, home):
    copy_tree(os.path.join(corpus, 'prezto'), os.path.join(home, '.zprezto'))
    runcoms = os.path.join(home, '.zprezto', 'runcoms')
    for name in sorted(os.listdir(runcoms)):
        if name.startswith('z'):
            os.symlink(os.path.join(runcoms, name), os.path.join(home, '.' + name))


def setup_starship(corpus, home):
    write(home, '.zshrc', 'autoload -Uz compinit && compinit\n'
          'eval "$(starship init zsh)"\n')


SETUPS = {
    'omz': setup_omz,
    'omz-themes': setup_omz_themes,
    'omz-p10k': setup_omz_p10k,
    'p10k': setup_p10k,
    'prezto': setup_prezto,
    'starship': setup_starship,
}

# Typed at a cleared prompt, then Tab.
COMPLETIONS = [
    ('command', 'ech'),
    ('git-sub', 'git checko'),
    ('git-sub-list', 'git sta'),
    ('git-branch', 'git checkout fea'),
    ('git-add', 'git add '),
    ('cd', 'cd '),
    ('file', 'cat RE'),
    ('ls-opt', 'ls -'),
    ('kill-sig', 'kill -'),
    ('ssh-host', 'ssh '),
    ('make', 'make '),
    ('param', 'echo $HO'),
    ('setopt', 'setopt autol'),
    ('export', 'export LC_'),
]


def write(d, name, text, mode=0o644):
    path = os.path.join(d, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as f:
        f.write(text)
    os.chmod(path, mode)


def git(repo, *args):
    subprocess.run(['/usr/bin/git', '-c', 'user.name=t', '-c', 'user.email=t@example.com',
                    '-c', 'init.defaultBranch=main', '-c', 'commit.gpgsign=false', *args],
                   cwd=repo, check=True, env=base_env(os.path.dirname(repo)),
                   stdout=subprocess.DEVNULL)


def base_env(home):
    return {'PATH': '/usr/bin:/bin:/usr/sbin:/sbin', 'HOME': home, 'LC_ALL': 'C'}


# The scratch tree: home (the setup's files, ~/.ssh/config), the repository
# ~/work/demo with a commit, a branch `feature`, a modified file and a
# Makefile, and bin/ with the starship stand-in.
def make_scratch(root, setup, corpus):
    home = os.path.join(root, 'home')
    os.makedirs(home)
    os.makedirs(os.path.join(root, 'tmp'))
    bindir = os.path.join(root, 'bin')
    os.makedirs(bindir)
    with open(os.path.join(HERE, 'starship')) as f:
        stand_in = f.read()
    write(bindir, 'starship',
          stand_in.replace('@STARSHIP_ZSH@', os.path.join(corpus, 'starship', 'src', 'init',
                                                          'starship.zsh')), 0o755)
    write(home, '.ssh/config', 'Host example-one\n  HostName 192.0.2.1\n'
          'Host example-two\n  HostName 192.0.2.2\n')
    os.chmod(os.path.join(home, '.ssh'), 0o700)
    repo = os.path.join(home, 'work', 'demo')
    os.makedirs(repo)
    write(repo, 'README.md', 'demo\n')
    write(repo, 'Makefile', 'all: build\nbuild:\n\t@true\ncheck:\n\t@true\ninstall:\n\t@true\n')
    os.makedirs(os.path.join(repo, 'src'))
    os.makedirs(os.path.join(repo, 'docs'))
    write(repo, 'src/main.c', 'int main(void) { return 0; }\n')
    write(repo, 'docs/guide.txt', 'guide\n')
    git(repo, 'init', '-q')
    git(repo, 'add', '.')
    git(repo, 'commit', '-qm', 'init')
    git(repo, 'branch', 'feature')
    write(repo, 'README.md', 'demo, changed\n')
    SETUPS[setup](corpus, home)
    return home, repo, bindir


def shell_env(home, bindir, shell):
    user = pwd.getpwuid(os.getuid()).pw_name
    return {
        'PATH': bindir + ':/usr/bin:/bin:/usr/sbin:/sbin',
        'HOME': home,
        'USER': user,
        'LOGNAME': user,
        'SHELL': shell,
        'TERM': 'xterm-256color',
        'LANG': 'en_US.UTF-8',
        'TZ': 'UTC',
        'TMPDIR': os.path.join(os.path.dirname(home), 'tmp') + '/',
    }


# ---------------------------------------------------------------------------
# What must differ between the two shells' screens.

TIME_RE = re.compile(r'\b\d\d:\d\d:\d\d\b')


def normalise(text, name):
    # (Messages naming the shell, `jfsh:` for zsh's `zsh:`, are renamed by
    # capture().)  Clock segments (powerlevel10k classic's `time`).
    text = TIME_RE.sub('hh:mm:ss', text)
    return text


# ---------------------------------------------------------------------------

START_QUIET, START_LIMIT = 1.0, 40.0
TAB_QUIET, TAB_LIMIT = 0.7, 20.0
WARM_RUNS = 3


class Run:
    """One shell through one setup: its screens and times."""

    def __init__(self):
        self.screens = {}       # check -> screen text (with attributes)
        self.plain = {}         # check -> screen text
        self.cold_ms = None
        self.warm_ms = []
        self.alive = {}


def start(shell, argv0, env, repo):
    s = Session([shell], env, repo)
    s.argv0 = argv0
    ok = s.settle(START_QUIET, START_LIMIT, first=True)
    ms = (s.last - s.start) * 1000 if s.last else None
    return s, ok, ms


# A start's screen keeps what scrolled away (startup errors scroll the
# prompt down); a completion's starts from a cleared screen.
def capture(run, s, check, scrollback=False):
    rename = os.path.basename(getattr(s, 'argv0', '')) == 'jfsh'
    run.screens[check] = s.screen.text(attrs=True, scrollback=scrollback, rename=rename)
    run.plain[check] = s.screen.text(scrollback=scrollback, rename=rename)


# The shell runs a command: the first line it was given reached its
# parser.  (Typed after the screen settled, so the screen compared before
# is the startup's.)
def responds(s):
    s.send('print -r -- RW$((6*7))RW\r')
    return s.expect('RW42RW', 10.0)


def run_shell(shell, setup, corpus, root, only):
    run = Run()
    if os.path.exists(root):
        shutil.rmtree(root)
    os.makedirs(root)
    home, repo, bindir = make_scratch(root, setup, corpus)
    env = shell_env(home, bindir, shell)
    s, ok, ms = start(shell, shell, env, repo)
    try:
        run.cold_ms = ms
        capture(run, s, 'start', True)
        for name, text in COMPLETIONS:
            if only and only != 'complete:' + name:
                continue
            s.send('\x0c')                         # clear the screen
            s.settle(0.4, 5.0)
            s.send(text + '\t')
            s.settle(TAB_QUIET, TAB_LIMIT)
            capture(run, s, 'complete:' + name)
            # Abandon the line: ^C answers a "do you wish to see all"
            # question first, then ends the line.
            for _ in range(2):
                s.send('\x03')
                s.settle(0.4, 5.0)
        s.send('\x0c')
        s.settle(0.4, 5.0)
        run.alive['start'] = responds(s)
    finally:
        s.close()
    # Warm starts: the caches the first start made are in place.
    for i in range(WARM_RUNS):
        s, ok, ms = start(shell, shell, env, repo)
        try:
            run.warm_ms.append(ms)
            if i == 0:
                capture(run, s, 'warm', True)
                run.alive['warm'] = responds(s)
        finally:
            s.close()
    return run


def read_expected(path):
    exp = {}
    if not os.path.exists(path):
        return exp
    with open(path) as f:
        for line in f:
            line = line.rstrip('\n')
            if not line.strip() or line.lstrip().startswith('#'):
                continue
            parts = [p.strip() for p in line.split('|', 2)]
            if len(parts) == 3:
                exp[(parts[0], parts[1])] = parts[2]
    return exp


def diff(a, b):
    import difflib
    return '\n'.join(difflib.unified_diff(a.splitlines(), b.splitlines(), 'zsh', 'jfsh',
                                          lineterm='', n=2))


def check_pins(corpus):
    try:
        with open(os.path.join(corpus, 'PINS')) as f:
            got = dict(line.split() for line in f if line.strip())
    except OSError:
        return False
    return got == PINS


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--jfsh', default=os.path.join(ROOT, 'build', 'jfsh-release', 'jfsh'))
    ap.add_argument('--zsh', default='/bin/zsh')
    ap.add_argument('--corpus', default=os.environ.get('JFSH_REALWORLD_DIR')
                    or os.path.join(ROOT, 'build', 'realworld'))
    ap.add_argument('--scratch', default=None)
    ap.add_argument('--expected', default=os.path.join(HERE, 'expected.txt'))
    ap.add_argument('--only', default=None)
    ap.add_argument('-v', action='store_true')
    ap.add_argument('--show', action='store_true')
    ap.add_argument('--keep', action='store_true')
    ap.add_argument('setups', nargs='*')
    a = ap.parse_args()
    # The shells start in the scratch repository: their paths, and the
    # corpus's, are made absolute (a bare name is looked up in $PATH).
    for attr in ('jfsh', 'zsh'):
        path = getattr(a, attr)
        if os.sep not in path:
            path = shutil.which(path) or path
        path = os.path.abspath(path)
        if not (os.path.isfile(path) and os.access(path, os.X_OK)):
            print('cannot run %s' % path)
            return 2
        setattr(a, attr, path)
    a.corpus = os.path.abspath(a.corpus)

    if not check_pins(a.corpus):
        print('SKIP: no real-world corpus at the pinned commits in %s '
              '(run jfsh/tests/realworld/fetch.sh or make realworld-fetch)' % a.corpus)
        return SKIPPED
    setups = a.setups or list(SETUPS)
    for st in setups:
        if st not in SETUPS:
            print('unknown setup %s (one of %s)' % (st, ' '.join(SETUPS)))
            return 2
    expected = read_expected(a.expected)
    scratch = os.path.realpath(a.scratch or tempfile.mkdtemp(prefix='jfsh-rw-'))
    failed = False
    try:
        for st in setups:
            root = os.path.join(scratch, st)
            runs = {}
            try:
                for name, shell in (('zsh', a.zsh), ('jfsh', a.jfsh)):
                    runs[name] = run_shell(shell, st, a.corpus, root, a.only)
            except ShellGone as e:
                failed = True
                print('FAIL           %s: %s' % (st, e))
                continue
            z, j = runs['zsh'], runs['jfsh']
            print('== %s: start ms zsh %s (warm %s), jfsh %s (warm %s)' % (
                st, fmt_ms(z.cold_ms), fmt_ms(median(z.warm_ms)), fmt_ms(j.cold_ms),
                fmt_ms(median(j.warm_ms))))
            if (median(j.warm_ms) or 0) > 500:
                print('WARN %s: jfsh warm start %s ms is over 500 ms' % (
                    st, fmt_ms(median(j.warm_ms))))
            sames = {}
            for check in z.screens:
                if a.only and check != a.only:
                    continue
                zt = normalise(z.screens[check], 'zsh')
                jt = normalise(j.screens.get(check, ''), 'jfsh')
                same = zt == jt
                if check in z.alive:
                    if z.alive[check] != j.alive.get(check):
                        same = False
                sames[check] = same
                key = (st, check)
                if same and key in expected:
                    print('SAME (listed)  %s %s: %s' % (st, check, expected[key]))
                elif same:
                    print('same           %s %s' % (st, check))
                elif key in expected:
                    print('DIFF (listed)  %s %s: %s' % (st, check, expected[key]))
                else:
                    failed = True
                    print('DIFF           %s %s' % (st, check))
                if a.show or (a.v and not same):
                    print('--- zsh %s %s (alive %s)\n%s' % (
                        st, check, z.alive.get(check), normalise(z.plain[check], 'zsh')))
                    print('--- jfsh %s %s (alive %s)\n%s' % (
                        st, check, j.alive.get(check),
                        normalise(j.plain.get(check, ''), 'jfsh')))
                    if not same:
                        print(diff(zt, jt))
            comps = [c for c in sames if c.startswith('complete:')]
            print('summary %s: start %s, warm %s, jfsh runs commands %s, completions %d/%d the same, '
                  'ms zsh %s/%s jfsh %s/%s (cold/warm)' % (
                      st, word(sames.get('start')), word(sames.get('warm')),
                      'yes' if j.alive.get('start') and j.alive.get('warm') else 'no',
                      sum(sames[c] for c in comps), len(comps), fmt_ms(z.cold_ms),
                      fmt_ms(median(z.warm_ms)), fmt_ms(j.cold_ms), fmt_ms(median(j.warm_ms))))
    finally:
        if a.keep or a.scratch:
            print('scratch in %s' % scratch)
        else:
            shutil.rmtree(scratch, ignore_errors=True)
    return 1 if failed else 0


def word(b):
    return '-' if b is None else 'same' if b is True else 'differs' if b is False else str(b)


def median(xs):
    xs = [x for x in xs if x is not None]
    return statistics.median(xs) if xs else None


def fmt_ms(x):
    return '-' if x is None else '%d' % round(x)


if __name__ == '__main__':
    sys.exit(main())
