#!/usr/bin/env python3
"""M18 manual-run suite: an oh-my-zsh style ~/.zshrc in an interactive jfsh.

Not part of `make test-jfsh` (it needs git and takes a few seconds).  It
stands in for "start jfsh under a fresh user with oh-my-zsh's default
.zshrc": nothing is fetched from the network.  A scratch $ZDOTDIR gets a
.zshrc built the way oh-my-zsh's default one and its lib/ files are
(plugins=(git), compinit, the history and key-binding options, colors,
vcs_info in a PROMPT_SUBST prompt with a precmd hook, a robbyrussell-like
prompt), a scratch git repository is the working directory, and jfsh runs
on a pseudo-terminal with HOME and ZDOTDIR there.

Checks, in order (each prints PASS or FAIL):
  1. the startup files give no error and the prompt renders, with the git
     branch from vcs_info in it;
  2. Tab completes a command name (`ech<Tab>` -> `echo `);
  3. Tab completes a file name in the repository;
  4. git completion works: `git checko<Tab>` -> `git checkout `, and
     `git checkout fea<Tab>` completes the branch `feature`;
  5. `run-help` is the alias zsh sets up and `which-command` too;
  6. the zsh-compat-check script finds nothing to report in the .zshrc.

The frameworks themselves (oh-my-zsh, prezto, powerlevel10k, starship),
fetched at pinned commits and compared with zsh screen by screen, are the
M20b corpus: jfsh/tests/realworld (make realworld-fetch, make
test-jfsh-realworld).

Usage:
  python3 jfsh/tests/manual/zshrc_session.py [path/to/jfsh]
The default binary is build/jfsh-release/jfsh from the repository root.
Run it with zsh instead (`... /bin/zsh`) to see the same session in zsh.
Exit status 0 when every check passes.  -v prints the whole session.
"""

import os
import pty
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
CHECKER = os.path.join(ROOT, 'jfsh', 'share', 'jfsh', 'zsh-compat-check')

ZSHRC = r'''# oh-my-zsh's default .zshrc, minus the framework download.
export ZSH="$HOME/.oh-my-zsh"
ZSH_THEME="robbyrussell"
plugins=(git)
# What oh-my-zsh.sh and lib/*.zsh do.
autoload -Uz compinit && compinit -d "$ZDOTDIR/.zcompdump"
zstyle ':completion:*' matcher-list 'm:{[:lower:][:upper:]}={[:upper:][:lower:]}' 'r:|=*'
zstyle ':completion:*:*:*:*:*' menu select
setopt auto_cd auto_pushd pushd_ignore_dups extended_history hist_ignore_dups share_history
HISTFILE="$ZDOTDIR/.zsh_history"; HISTSIZE=1000; SAVEHIST=1000
bindkey -e
autoload -U up-line-or-beginning-search && zle -N up-line-or-beginning-search
bindkey '^[[A' up-line-or-beginning-search
autoload -U colors && colors
alias gst='git status'
alias gco='git checkout'
# The theme: vcs_info in place of git_prompt_info.
autoload -Uz vcs_info add-zsh-hook
zstyle ':vcs_info:*' enable git
zstyle ':vcs_info:git:*' formats '(%b)'
add-zsh-hook precmd vcs_info
setopt prompt_subst
PROMPT='%{$fg_bold[green]%}>%{$reset_color%} %c ${vcs_info_msg_0_} %# '
'''


def run(shell, home, repo, verbose):
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(repo)
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'TERM': 'xterm',
               'HOME': home, 'ZDOTDIR': home, 'LANG': 'en_US.UTF-8',
               'USER': os.environ.get('USER', 'user')}
        args = [shell, '-i']
        if os.path.basename(shell) == 'jfsh':
            args.insert(1, '--norouter')
        os.execve(shell, args, env)
    out = b''

    def drain(t):
        nonlocal out
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    return
                if not d:
                    return
                out += d

    def text():
        t = out.decode(errors='replace')
        t = re.sub(r'\x1b\[[0-9;?]*[a-zA-Z]', '', t)
        # Backspaces move back over what is redrawn: apply them.
        shown = []
        for c in t.replace('\r', ''):
            if c == '\b':
                if shown:
                    shown.pop()
            elif c != '\a':
                shown.append(c)
        return ''.join(shown)

    def send(s, wait=1.0):
        os.write(fd, s.encode())
        drain(wait)

    results = []

    def check(name, ok):
        results.append((name, ok))
        print(('PASS  ' if ok else 'FAIL  ') + name)

    drain(3.0)
    first = text()
    check('startup: no errors, prompt with the vcs_info branch',
          '(main)' in first and 'error' not in first.lower()
          and 'not found' not in first)
    mark = len(text())
    send('ech\t', 1.5)
    check('Tab completes a command name', 'echo' in text()[mark:])
    send('\x15')                        # kill the line
    mark = len(text())
    send('cat READ\t', 1.5)
    check('Tab completes a file name', 'README.md' in text()[mark:])
    send('\x15')
    mark = len(text())
    send('git checko\t', 2.5)
    check('git completion: subcommand', 'git checkout' in text()[mark:])
    send('\x15')
    mark = len(text())
    send('git checkout fea\t', 3.0)
    check('git completion: branch', 'feature' in text()[mark:])
    send('\x15')
    mark = len(text())
    send('alias run-help which-command\n', 1.0)
    t = text()[mark:]
    check('run-help and which-command aliases',
          'run-help=man' in t and 'which-command=whence' in t)
    send('exit\n', 1.0)
    try:
        os.kill(pid, 9)
    except OSError:
        pass
    os.waitpid(pid, 0)
    if verbose:
        print(text())
    return results


def main():
    verbose = '-v' in sys.argv
    argv = [a for a in sys.argv[1:] if a != '-v']
    shell = argv[0] if argv else os.path.join(ROOT, 'build', 'jfsh-release', 'jfsh')
    if not shutil.which('git'):
        print('git is needed')
        return 2
    scratch = tempfile.mkdtemp(prefix='jfsh-m18-')
    try:
        home = os.path.join(scratch, 'home')
        repo = os.path.join(scratch, 'repo')
        os.makedirs(home)
        os.makedirs(repo)
        with open(os.path.join(home, '.zshrc'), 'w') as f:
            f.write(ZSHRC)
        git = ['git', '-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'init.defaultBranch=main']
        subprocess.run(git + ['init', '-q'], cwd=repo, check=True)
        with open(os.path.join(repo, 'README.md'), 'w') as f:
            f.write('x\n')
        subprocess.run(git + ['add', '.'], cwd=repo, check=True)
        subprocess.run(git + ['commit', '-qm', 'init'], cwd=repo, check=True)
        subprocess.run(git + ['branch', 'feature'], cwd=repo, check=True)
        results = run(shell, home, repo, verbose)
        if os.path.basename(shell) == 'jfsh':
            p = subprocess.run([shell, '-f', CHECKER, '-s', shell, os.path.join(home, '.zshrc')],
                               capture_output=True, text=True)
            ok = p.returncode == 0
            print(('PASS  ' if ok else 'FAIL  ') + 'zsh-compat-check finds nothing')
            if not ok:
                print(p.stdout + p.stderr)
            results.append(('check', ok))
        return 0 if all(ok for _, ok in results) else 1
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
