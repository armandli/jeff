# jfsh — remaining work

Status as of 2026-11-18: M1 (simple commands), M2 (pipelines, redirections, lists,
background jobs), M3 (word expansion), M4 (compound commands and functions), M5
(arithmetic, `[[ ]]`, `test`), M6 (job control, signals, traps), M7 (builtins), M8
(startup files, invocation, the interactive loop's hooks) and M9 (line editor,
completion, prompt, history) are done, along with the part of M0 they needed.
**M10 Phase 1** (modules framework, `zmodload` rewrite, zsh/datetime,
zsh/mathfunc) is done (merged, PR #18). **M10 Phase 2a** (zsh/parameter,
zsh/zutil) is done (merged, PR #19). **M10 Phase 2b** (zsh/system,
zsh/files) is done (merged, PR #20). **M10 Phase 2c** (zsh/stat,
zsh/pcre) is done (merged, PR #21). **M10 polish**
(`$module_path` default, `zmodload -F` toggles, `[[ -pcre-match ]]` /
`[[ -regex-match ]]` cond wiring, `zsh/regex` + `zsh/example` modules)
is done on branch `jfsh-m10-polish`. **M10 is now feature-complete.**

**Goal: full zsh feature compatibility.** M10–M20 extend the plan to cover every
remaining component of zsh (every module zsh ships, every builtin, every option,
every special parameter, the full compsys completion system, ZLE hooks and
highlighting, emulation modes, PCRE/`BASH_REMATCH`, coprocesses and named
references, zsh's shipped function library, and `.zshrc` compatibility). M20
runs the upstream `zsh/Test` suite plus a hand-curated corpus as the final pass
criterion. Every milestone from M10 on is a cumulative step toward "a `.zshrc`
that works under `zsh -f` works under `jfsh -f`, with the same output".

jfsh builds on macOS and Linux and has gtest coverage for the pieces that work. It runs
**simple commands**, pipelines and background jobs joined by `;`, newlines, `&&`, `||` and
`!`, with redirections, here-documents, `NAME=value` and `NAME=(…)` assignments, and the
full word expansion pipeline (parameters, command and arithmetic substitution, splitting,
braces, tilde, globbing), and compound commands: `if`, `while`/`until`, `for` (all three
forms), `case`, `select`, `repeat`, subshells, brace groups, `always` blocks, `(( ))` and
shell functions with `local`, and conditions: `[[ … ]]`, `test`/`[` and integer and
floating-point arithmetic. Commands that span lines work in scripts, on stdin and at the
prompt (with `PS2`). Interactively it has job control (Ctrl-Z, `fg`, `bg`, `jobs`, job
notices, Ctrl-C that ends the command line but not the shell), and `trap`, `kill` and
`wait` work in every shell. The builtins are real (M7): options (`set`, `setopt`,
`emulate`), sourcing, aliases, the directory stack, `print`/`printf`, history,
`whence` and friends; only the ones that need modules (`zmodload`, `zpty`) say `not
implemented`. It reads zsh-style startup files (`.jfshenv`, `.jfshrc`, …), takes zsh's
command-line options, and runs `precmd`/`preexec`/`periodic`/`zshexit` hooks, `sched`
events and mail checks (M8). The line editor has zsh's emacs and vi keymaps,
`bindkey`, `zle` user widgets and `vared`; Tab completes commands, files, parameters and
users, and `compdef` functions; prompts have zsh's escapes; `!` history expansion works
anywhere in a line, and the history file is zsh's format (M9). The System 1 router and
the LLM agent layer work end to end.

This file has two parts:

1. **[Missing components](#part-1--missing-components)**: what each subsystem must do,
   in the order it has to be built.
2. **[Bugs](#part-2--bugs-in-the-current-implementation)**: defects in code that
   already exists. Items marked **confirmed** were reproduced with a runtime probe (most
   under ASan); the rest come from code reading.

Code-level `TODO(area/topic)` comments in the sources carry implementation notes; this
file names them in brackets so the two stay linked.

---

## Build order

```mermaid
flowchart TD
  M0["M0 Bytecode contract<br/>+ exec_string"] --> M1["M1 Simple commands<br/>words, assignments, PATH exec"]
  M1 --> M2["M2 Pipelines, redirections,<br/>lists, background jobs"]
  M1 --> M3["M3 Expansion<br/>quotes, $var, ~, globs"]
  M2 --> M4["M4 Compound commands<br/>if/while/for/case/functions"]
  M3 --> M4
  M4 --> M5["M5 Arithmetic + [[ ]] + test"]
  M2 --> M6["M6 Job control + signals + traps"]
  M4 --> M7["M7 Builtins (full set)"]
  M5 --> M7
  M7 --> M8["M8 Startup files + REPL hooks"]
  M6 --> M8
  M8 --> M9["M9 Line editor, completion,<br/>prompt, history polish"]
  M9 --> M10["M10 Modules framework<br/>+ core modules"]
  M10 --> M11["M11 Specialized modules<br/>(pcre, curses, net, zpty, ...)"]
  M7 --> M12["M12 Emulation modes<br/>(sh/ksh/zsh, invocation name)"]
  M3 --> M13["M13 Expansion + glob<br/>completeness"]
  M4 --> M14["M14 Short compound forms<br/>+ PCRE =~ + BASH_REMATCH"]
  M10 --> M15["M15 Full compsys<br/>(_arguments, menu-select,<br/>shipped functions)"]
  M9 --> M16["M16 ZLE hooks, $region_highlight,<br/>syntax highlighting, autosuggest"]
  M7 --> M17["M17 Remaining builtins, specials,<br/>history options, PRIVILEGED"]
  M15 --> M18["M18 Default function library<br/>+ .zshrc compatibility"]
  M2 --> M19["M19 Coproc, fd allocation,<br/>named references, time"]
  M11 --> M20["M20 zsh compatibility corpus<br/>+ CI + packaging"]
  M12 --> M20
  M13 --> M20
  M14 --> M20
  M16 --> M20
  M17 --> M20
  M18 --> M20
  M19 --> M20
  M1 --> R["R System 1 router / agent<br/>(independent track)"]
```

Milestones M0–M4 are the minimum for jfsh to be usable as a shell; M0–M9 are the
daily-driver subset already in main. Milestones M10–M20 bring jfsh to full zsh
feature compatibility, culminating in M20's upstream-test corpus. The router/agent
track (R) can proceed in parallel at any time.

---

## Part 1 — Missing components

### M0. Bytecode contract and `exec_string`

**Done** (with M1): the prefix layout for lists, sublists, pipelines, simple commands and
assignments is written down in `include/jfsh/core/wordcode.h`, with skip lengths on
`WC_LIST` and `WC_SUBLIST` so un-taken branches are jumped over; the parser and executor
follow it (bug B1). `StringInputSource`/`FileInputSource` are public in
`include/jfsh/lexer/input.h`. `Parser::parse_string` and `Executor::exec_string` work,
parse errors print `jfsh:LINE: parse error near `X'` with status 1, and leftover tokens
are an error (B9). `disassemble()` (`src/parser/text.cpp`) backs `tests/parser_test.cpp`.

**Remaining**
- Each construct that lands later adds its layout to the comment in `wordcode.h`, its
  own `disassemble()` formatting, and parser tests asserting the exact bytecode, as
  redirections (M2), compound commands (M4) and `[[ ]]` (M5) did.
- The source-text decompiler for `functions`/`which` [text/decompile] is still to do.

### M1. Simple commands

**Done.** Implemented in `src/exec/executor.cpp` (`exec_simple`, `apply_assigns`,
`run_external`, `find_command`), with tests in `tests/exec_test.cpp`:
- Words go through quote removal (the only M3 step so far), then dispatch to a builtin
  or an external command.
- Leading `NAME=value` / `NAME+=value` / `NAME[sub]=value` words (unquoted identifier
  before the `=`) are assignments. As in zsh's addvars, the command's words and
  redirection targets are expanded first, then each assignment is expanded and made
  before the next, so `a=1 b=$a` sees `a`:
  - with no command they set shell parameters through `ParamTable::set_scalar` /
    `set_array`, which update the existing parameter wherever it lives, keep its
    attributes, refuse readonly parameters, and create new ones as globals. On an
    integer or float the value is arithmetic (`i+=1` adds); `a+=x` on an array appends
    an element;
  - in front of a command they go into a scope of its own, as a copy of the outer
    parameter (type and attributes kept, readonly refused), which is popped after it.
    Before an external command they are made in the child, after its redirections,
    and exported; arrays are not exported. Before a function they are exported to
    what it runs. Before a builtin they last only while it runs; following zsh rather
    than POSIX, they persist after a **special** builtin only when `POSIX_BUILTINS` is
    set. A readonly name or failed expansion ends the command line, except before an
    external command, where only that command fails (status 1). The prefix scope is
    marked as such, so `local`/`typeset` of a new name declares below it; typeset's
    `name=value` arguments are expanded after the prefix assignments. `a[i]=x` in
    front of a builtin or function changes the array itself, as in zsh. In front of
    `exec` with redirections the assignments are temporary; alone, or with only
    redirections, they stay.
- External commands: the `$PATH` search reads the shell's own `PATH` parameter, or the
  one assigned in front of the command. An empty component (and `PATH=` alone) means
  the current directory, where the name is run as it is; a directory or non-executable
  entry of that name gives "permission denied". The shell looks the name up (and
  hashes it) in its own `PATH` even when a `PATH=` prefix sends the child elsewhere.
  Results from absolute directories are added to the hash while `HASH_CMDS` is set;
  entries (also `hash name=path`) are used either way. The hash is dropped on any
  assignment to `PATH`, including `export`/`typeset` ones. `command -p` searches only
  the default path.
  The command runs with `execve` and an environment from `ParamTable::make_envp()`. A
  file with no `#!` line and no NUL in its first bytes runs under `/bin/sh` (also as a
  pipeline stage, background job, or under `exec`); a missing `#!` interpreter is
  "bad interpreter". Messages are zsh's `<strerror>: name`; statuses: 127 for not
  found and other errors, 126 for EACCES/ENOEXEC, `128+sig` for signalled.
- `$?` (`ExecContext::last_exit`) is updated after every pipeline, and `exit` stops the
  program.
- `xtrace` prints the prompt-expanded `PS4` (initially zsh's `+%N:%i> `, nothing when
  unset) plus the expanded command, quoted as zsh does (`'…'`, or `$'…'` with control
  characters), **before** running it, to the stderr from before its redirections.
  Assignments show their values: `+a=1 +:` before a builtin or function, `+a=1 cmd`
  before an external one.

**Review fixes** (branch jfsh-m1-review): left-to-right assignments, expanded after
the words; `a+=x` on an array appends; `PATH=… cmd` searches the new `PATH`; prefix
assignments keep the parameter's type and attributes and don't export arrays; a
readonly prefix before a builtin or function ends the line; one exec helper
(`exec_program`) for the forked, `EF_NOFORK` and `exec` paths with zsh's `/bin/sh`
fallback, messages and 126/127 statuses; `find_command` goes through `command_hash()`,
`path_dirs()` is the one `$PATH` splitter (also for `.` and `whence`), an empty `PATH`
searches `.`, a directory on `$PATH` is 126; the hash is dropped on any `PATH`
assignment (`ParamTable::path_generation`); xtrace quoting, `PS4` default and placement
as zsh's. Round 2: temporary assignments before `exec` redirections, `command -p`
failing when the default path lacks the name, `export`/`typeset PATH=` dropping the
hash, no trace line for a redirection-only command, parent-side hashing with a `PATH=`
prefix, `hash` entries used under `NO_HASH_CMDS`, prefix assignments before typeset's
arguments (prefix scopes, `ParamTable::push_scope(true)`), subscripted prefixes
persisting, typeset arguments traced as assignments. Round 3: the typeset variants
(typeset, local, declare, integer, float, private) count as POSIX-special, so their
prefix assignments stay under `POSIX_BUILTINS`; a failed typeset-argument expansion ends
the line; one scope guard for every prefix scope of a builtin or function; `typeset -p`
in a function prints `-g` for a parameter from outside it (a prefix copy keeps the
original's level); tests for locals and private parameters under a prefix scope.
Round 4: `command` takes the POSIX-special status away again (prefix assignments before
`command typeset`/`export` don't stay under `POSIX_BUILTINS`; `builtin` keeps it);
typeset's arguments are expanded after the command's redirections and prefix
assignments, in the builtin branch, so `typeset y=${zz?boom} 2>/dev/null` is silent; an
unset prefix copy is "no such variable" to `typeset -p`; the module is now
`zsh/param/private`, as in zsh (`zsh/private` stays as an alias).

**Left to other milestones**
- `typeset name` on an existing parameter doesn't print it, so `x=1 typeset x` shows
  nothing (zsh prints `x=1`); a typeset listing gap, not a prefix one.
- zsh runs a `#!` script whose interpreter is itself a script by hand; jfsh reports
  "exec format error".
- `read`, `for` and `${x=v}` still store text into an integer or float parameter.

### M2. Pipelines, redirections, lists, background

**Done.** Implemented in the M2 PR, reworked by the review below:
- Pipelines `a | b | c` and `|&` (`WC_PIPE` encodes `n` plus a per-connector stderr
  bitmask). As in zsh every stage but the last forks; the last runs in the shell with
  its stdin from the last pipe, so `echo x | read v`, `… | while read l` and `echo |
  f` change the shell, and `echo y | exit 4` exits it. An external command or a
  subshell there forks into the pipeline's process group and job (`EF_PIPELAST`,
  `Executor::fork_command`/`wait_command`). The forked stages are always a job, so
  their statuses survive the SIGCHLD reaper; `$pipestatus` has every stage, and
  `PIPEFAIL` takes the rightmost failure. `! pipeline` comes out of `WC_SUBLIST_NOT`.
- `&` forks a child that re-enters `exec_sublist`; a lone pipeline (`a | b &`)
  instead forks each stage from the shell into one `JOB_ASYNC` job, `$!` is the last
  stage and an interactive shell prints `[N] pid pid…`, as zsh does.
- The redirection set (`Parser::par_redir`, `Executor::apply_redirects`): `<`, `>`,
  `>>`, `<>`, `<<`, `<<-`, `<<<`, `>&N`, `<&N`, `>&-`, `<&-`, `&>`, `&>>`, `>& file`
  (`&>`), `>>& file` (`&>>`), and the forms that ignore NO_CLOBBER, `>|`, `>!`,
  `>>|`, `>>!`, `&>|`, `&>!`, `&>>|`, `>&|`, `>&!` (the lexer spells `!` as `|`);
  the fd prefix is one digit, as in zsh (`2>`, `0<`; `12>f` is the word 12).
  `N>&file` writes the file to N and 2. A `>&$x` target that is a number dups, `-`
  closes, anything else is a file; `<&word` is "file number expected", which ends the
  command line.
- Redirections are made in order. Files open as zsh's `clobber_open`: under
  NO_CLOBBER `>` refuses an existing regular file (`file exists: f`) but opens a
  device or fifo (`>/dev/null`), and an empty one with CLOBBER_EMPTY; `>>` creates
  nothing unless CLOBBER or APPEND_CREATE. `>&N` refuses the shell's own fds above 9
  (they are close-on-exec), as zsh does (`N: bad file descriptor`). Errors read as
  zsh's, after `jfsh: ` (`no such file or directory: f`); a target that expands to
  nothing fails the command, not the line.
- `MULTIOS`: the second output redirection to an fd turns it into a pipe to a tee
  that writes to what the fd went to before and to the new target; it is forked once
  the redirections are done, or before another redirection reads the fd (`>a 2>&1
  >b`), and `SavedFds::restore` waits for it, so the next command reads whole files.
  A pipeline stage's pipe is its first stdout redirection and `|&` a trailing `2>&1`
  (`EF_STAGEOUT`/`EF_STAGEERR`), so `echo y >c | cat` writes to both and `{ … }
  2>/dev/null |& cat` sees the errors; `>&2` targets take part too.
- A command of nothing but redirections runs `$NULLCMD` (`cat`), or `$READNULLCMD`
  (`more`) for a lone `<file`; `:` under SH_NULLCMD; "redirection with no command"
  (ending the line) under CSH_NULLCMD, with an empty `$NULLCMD` or after `builtin`,
  `command`, `noglob`, `-`, `nocorrect`. `NULLCMD`, `READNULLCMD` and `TMPPREFIX`
  start as in zsh.
- Here-documents: `par_redir` registers the delimiter with `Lexer::register_heredoc`
  (the lexer reads the body at the end of the line, B62) after quote removal on it
  (`'a"b'`, `E\\OF`); any quoting makes the body literal; `<<-` strips leading tabs.
  The body is written straight into a pipe; one longer than the pipe holds is fed by a
  forked writer.
- Process substitution `<(cmd)`, `>(cmd)`, `=(cmd)`: the lexer keeps the command (read
  as `$(…)` is, past quotes and nested substitutions) in its word, alone or with other
  text (`--f=<(cmd)`, `<(cmd)x`); the Expander's `Scan` runs it in place
  (`Executor::procsubst`) when it is unquoted at the word's top level (`=(…)` only at
  its start), in command words, assignments and typeset arguments, `for`/`foreach`
  lists, arrays, the `case` subject and a `<<<` target; quoted text and parameter
  values never are. It gives `/dev/fd/N` (N ≥ 10) or a `$TMPPREFIX…` file; the fd is
  closed and the file removed once the command (`exec_cmd`/`exec_simple`) is done,
  after the pipeline for a forked last stage. Without job control `<(…)` and `=(…)`
  read /dev/null. `< <(cmd)` and `> >(cmd)` are redirections joined to the pipe;
  `< =(cmd)` reads the file.
- Pipes, here-document and tee pipes are moved to fds ≥ 10, so pipelines work with
  the shell's own fd 0 or 1 closed.
- `EF_NOFORK`: `run_external` honours the flag by `execve`-ing in place.
- SIGCHLD is handled with a self-pipe on fds ≥ 10 (`pipe2` with `O_CLOEXEC|O_NONBLOCK`
  where it exists, `pipe` and `fcntl` on macOS); the handler writes one byte, and the
  executor reaps between commands (B22).
- Bug B4 fix: `JobTable::alloc` never returns `id=0` (slot 0 reserved).

**Review fixes** (branch jfsh-m2-review): `<&-` closes fd 0 (it closed stdout);
process substitution decided by the parser, not by expanded text; the MULTIOS tee
waited for; NO_CLOBBER for each MULTIOS target, for devices (`>/dev/null`) and for
`>>` without APPEND_CREATE; one-digit fd prefixes, and `>&N` refusing the shell's own
fds; the last pipeline stage in the shell; the pipe and `>&N` taking part in MULTIOS,
and `|&` after the stage's redirections; redirections in order, a failed one reported
once; the clobber spellings and `>& file`; pipelines with fd 0 or 1 closed; `$!` of a
background pipeline is its last stage; an empty target fails only the command;
`$NULLCMD`/`$READNULLCMD` and SH_NULLCMD as `:`; zsh's redirection messages; quote
removal on here-doc delimiters; here-documents without a fork; `$TMPPREFIX`; `<(…)`
reading /dev/null; `functions` prints `<&-` and leaves out default fds. Tests in
`tests/exec_test.cpp` (M2 section), `tests/interactive_test.cpp`
(`LastPipelineStageRunsInTheShell`) and `tests/lexer_test.cpp` (`ClobberSpellings`);
the NULLCMD tests in `tests/emulate_test.cpp` now expect zsh's behaviour.
Round 2: Ctrl-Z on a pipeline whose last stage the shell runs prints "job can't be
suspended" and continues the stopped stages (`Executor::continue_pipeline_stages`, also
while `read` blocks, through the signal self-pipe), as zsh; `&|` and `&!` run a list
in the background without a job (`WC_LIST_DISOWN`); a process substitution inside a
word (`--f=<(cmd)`, `<(cmd)x`), in an assignment or typeset argument (`x=<(cmd)`), a
`for`/`foreach` list or an array (`a=(<(cmd))`) runs in place through the Expander
(only unquoted, at the word's top level), its fd lasting until the command is done;
`functions` prints `3< <(cmd)` / `> >(cmd)`; `exit` in the last stage doesn't wait
for the others; `>&N` refuses only fds the shell recorded as its own (by fd and
inode), so a user's close-on-exec fd above 9 works; `jobs` lists a pipeline a line a
stage when their states differ, and `wait %N` gives the last stage's status, as zsh.
Round 3: a process substitution's command ends at its matching `)` past quotes and
nested substitutions (`<(echo ")")`, `a<(echo ')')b`), in the lexer (`slurp_nested`)
and the Expander (`find_close`); `read` handles signals while it blocks, so a trap
runs at once (and, since round 5, ends a `-t` read as zsh does); `case <(cmd) in`, `<<<
<(cmd)` and `< =(cmd)` (a real file, printed as written) work; an `EF_NOFORK`
external with an `=(…)` file forks so the file is removed after it.
Round 4: `read` polls only with a timeout, or for the self-pipe while it is the last
stage of a pipeline under job control (and never for a regular file); otherwise a
trapped signal's EINTR has it handle the signals and go on, in subshells too, so
`while read` without a trap is back at the base speed; at the end of input with nothing read it
empties its names (an array gets one empty element), as zsh; an `open` that a signal
interrupts (a fifo waiting for its other end) is retried after handling the signals;
`$'…\'…'` inside `$(…)`/`<(…)` no longer ends it; an unfinished `<(…`/`>(…`/`=(…`
is a parse error, and interactively asks for more input.
Round 5: a signal-interrupted fifo `open` is retried only for an untrapped signal (a
job ending); a trapped one, Ctrl-C or an exit fails the redirection quietly, so Ctrl-C
gets the prompt back from `exec 3<fifo`; with a signal trap set, `read` polls the
self-pipe (race-free, and CHLD traps run too) and a trap ends a `-t` read as a
timeout, as zsh; Ctrl-C ends `read` with 130; `read -k` at the end of input sets what
it got (status 1) and `read -q` sets `n` (status 2); `echo`/`print`/`printf` report a
write error with its own errno (`write error: broken pipe`), writing straight to the
fd so nothing stays buffered.
Round 6: when `read` watches the self-pipe (a signal trap is set, or the last stage
under job control) it asks FIONREAD how many bytes are waiting and reads those without
polling, so `trap … INT; cat big | while read` costs 0.8-0.9 s for 200000 lines (zsh
1.05 s, no trap 0.7 s) instead of 1.85 s; output a builtin left in stdio for a fd that
fails to take it (`type echo >&-`) is dropped when the redirections are undone
(`SavedFds::restore`), not written to the restored stdout; tests for the write errors.

**Left to other milestones**
- Errors carry no line number (`jfsh: …` where zsh says `zsh:4: …`), as everywhere
  in jfsh.
- With MULTIOS, zsh concatenates several input redirections to one fd (`cat <a <b`,
  `>o <a <a`); jfsh lets the last one win.  Done in 20e.
- Under NO_MULTIOS zsh doesn't glob a redirection target (non-interactive) and writes
  to `*.t` literally; jfsh globs and reports "ambiguous redirect".
- Job control with the last stage in the shell: a foreground command run there joins
  the pipeline's process group; when it is suspended it becomes a job of its own
  beside the pipeline's (zsh makes them one job). A builtin other than `read` that
  blocks there (`… | cat`-like builtins) notices a stopped stage only when it
  returns. A pipeline's forked stages are also a (foreground) job without job
  control, in the table only while the pipeline runs.
- Two process substitutions next to each other (`<(a)<(b)`) are two words; zsh makes
  them one.
- Comments, here-documents and `case` patterns inside `<(…)` or `$(…)`
  (`<(echo a # x )⏎…)`, `<(cat <<E⏎a ) b⏎E⏎)`, `<(case x in x) echo y;; esac)`): the
  lexer counts parentheses (past quotes and substitutions) instead of parsing the
  command, so a `)` there ends it early (M3's command-substitution lexing). An
  unfinished `<(…` inside a word (`--f=<(cmd`) is text, not a parse error.
- With a signal trap set, or under job control in the last stage of a pipeline,
  `read` checks FIONREAD (and polls when nothing is waiting) once per `read`, so such
  a `while read` loop is about 15-25% slower than without (still faster than zsh).
- `echo x >&-` (also `print`, `printf`) is silent with status 0 in zsh; jfsh reports
  `write error: bad file descriptor` with status 1.  Done in 20e.
- With SIGPIPE ignored when the shell starts, zsh's `( … )` pipeline stage still dies
  of SIGPIPE (`(sleep .3; echo b) | true` gives `$pipestatus` `141 0`); jfsh's keeps
  it ignored, reports `write error: broken pipe` and gives `1 0` (signal setup in
  subshells, M6).
- With MULTIOS, `cat < =(echo a) <<< b` reads both in zsh; jfsh reads the last one
  (the input-concatenation item above).  Done in 20e.
- A MULTIOS tee forked for an external command is the command's child, not the
  shell's, so the shell doesn't wait for it (zsh doesn't either).
- The `wait` builtin's `%jobid`, `-n`, `-f` came with M6. `$(<file)` and `{fd}>file`
  belong to other milestones.
- (`cmd1 && cmd2 &` runs `cmd1` in the shell and only `cmd2` in the background, and
  `! cmd &` ignores the `!`, as zsh's execlist: M19a's review.)

### M3. Word expansion [exec/expand], [subst/*]

**Done.** The expander is `src/exec/subst.cpp` (`Expander`, documented in
`include/jfsh/exec/subst.h`); `Executor::expand_command` runs it over a simple command's
assignments, words and redirection targets. Tests: `tests/subst_test.cpp` (the
`SubstReview` tests cover the review below), `tests/subst_m13_test.cpp`,
`tests/subst_m13b_test.cpp`, `tests/glob_test.cpp` and `tests/math_test.cpp`.
- **Lexer (bug B8 fixed):** `$(…)`, `${…}`, `$((…))`, `$[…]`, backquotes and `$'…'` stay
  in one word, nested to any depth and with quotes tracked inside them. `{`/`}` are
  reserved only as words of their own, so `a{b,c}`, `{1..3}` and `{}` are words; `(…)`
  inside a word (`*.(c|h)`, `*(.)`, `name=(…)`) and `<lo-hi>` stay in the word.
- **Here-documents:** the lexer reads bodies when it reaches the end of the line
  (`Lexer::take_heredocs`), so the rest of the line and the following lines still parse
  (bug B62). Bodies are expanded unless the delimiter was quoted (`literal` bit in
  `WC_REDIR`); an expansion error in a body or a here-string fails only the command.
- **Quotes:** `'…'`, `"…"` (with `\$ \` \" \\ \newline`), `$'…'` C escapes with zsh's
  `\C-x`, `\M-x` and `\M-\C-x`, `\`.
- **Parameters:** `$name`, `${name}`, `$1`…`$10…` (all digits unless `KSH_ARRAYS`), `$#`,
  `$@`, `$*`, `$argv`, `$?`, `$$`, `$!`, `$-`, `$0`, `$PPID`, `$RANDOM`; `$name[sub]`
  without braces; `$#name`, `$=name`, `$~name`; `${:-word}` and `${(flags):-word}` with
  no name. Under `KSH_ARRAYS` an array named without a subscript is its first element.
  - Operators: `- := = ::= ? + ` (with and without `:`), `# ## % %%`, `/ // /# /% :/`,
    `:offset:length` (saturating, with zsh's `substring expression` error); the
    pattern of `# % /` is never double-quoted text, though in double quotes the
    replacement is; `${y//#…}`/`${y//%…}` anchors after `//`; the
    modifiers `:h :t` (with counts, ignoring trailing slashes) `:r :e :u :l :q :Q :a :A`
    (chainable), `${#x}`, `${+x}`, `${=x}`/`${==x}`, `${~x}`.
  - Subscripts `[i]`, `[i,j]`, negative indices, `[@]`, `[*]`, scalar character
    ranges, associative-array keys, read in place without copying the array; nested
    `${${x#a}%b}`, `${(f)"$(cmd)"}` (quotes inside the command included); `(P)` on a
    nested value or a value with a subscript (`x='a[2]'`), whose subscript never runs a
    command.
  - Flags `U L C j:…: s:…: f F q qq qqq qqqq q- q+ Q k v o O i n u @ P t z p`: `(s)`,
    `(f)`, `(z)` and `${=x}` keep words apart in double quotes; `(i)`/`(n)` sort on
    their own, `(n)` in zsh's natural order and `(o)` by the locale's collation; `(z)`
    takes an array assignment apart; `(t)` knows zsh's special parameters.
  - `NO_UNSET` fails for unset positional parameters, missing elements and keys
    (`a[5]: parameter not set`) and names in arithmetic.
- **Command substitution:** `$(…)` and `` `…` `` fork, capture stdout, strip trailing
  newlines and set `$?` (so `x=$(false)` returns 1).
- **Arithmetic:** `$((…))` and `$[…]` through the evaluator in
  `include/jfsh/builtins/math.h`; double quotes in the expression are removed and a
  single quote is "illegal character"; `##c` and `#name` give character codes; a
  literal past INT64_MAX is truncated with zsh's warning; recursion (parentheses,
  unary operators, the right side of `**`, `=` and `?:` chains) fails with zsh's
  "stack overflow" when the thread's stack runs low (`stack_low()` in
  `include/jfsh/core/stack.h`), about 4300 levels of parentheses with an 8 MB stack.
- **Splitting:** spacesplit as zsh does it: two non-whitespace IFS separators in a row,
  or one at either end, leave an empty word (`IFS=:; $=x`, `$(…)`, SH_WORD_SPLIT); unquoted
  arrays become separate words, empty elements going away unless glued to text;
  scalar contexts join arrays with the first character of `$IFS`.
- **Brace expansion:** `{a,b}`, nested, `{1..5}`, `{5..1}`, `{01..10..2}`, negative steps
  reversing, `{a..e}` (stepped character ranges stay literal), `BRACE_CCL` `{abc}` and
  `{a-d}`, `IGNORE_BRACES`. Only braces and commas written unquoted in the script are
  active; the text of a sequence may come from an expansion (`{1..$n}`). Which braces
  expand is decided by a port of zsh's hasbraces() (so `{{{a,b}` stays literal) and
  the expansion by its xpandbraces() (`{1..3..}` gives `1..3..`, `{+1..3}` stays); the
  groups of a word expand as one product, left to right, so a run of groups is
  linear; only real nesting recurses, and nesting past the stack stays literal.
- **Tilde and equals:** `~`, `~/x`, `~user`, `~+`, `~-`; after `=` and `:` in assignments,
  and in arguments under `MAGIC_EQUAL_SUBST`. `=cmd` expands to the command's path
  (`EQUALS`). Only the `~` or `=` must be unquoted: `~"root"`, `=$x`.
- **Globbing (bug B30 fixed):** see M13. The matcher (`src/glob/glob.cpp`) runs over a set
  of positions, so long subjects and patterns use no stack and `${x//p/r}`, `${x#p}` are
  linear for simple patterns; `?` and `[…]` take a UTF-8 character under MULTIBYTE;
  results sort by the locale's collation (`collate`); a final `**/` lists directories
  recursively; an unclosed `[` is "bad pattern" (the word itself under
  NO_BAD_PATTERN); a pattern whose groups nest deeper than the stack holds is matched
  as literal text as a whole. Characters that came from quotes or
  expansions are literal unless `GLOB_SUBST` or `${~x}`.
- **Multibyte:** under MULTIBYTE in a UTF-8 locale `${#x}`, `${x:o:l}`, `${x[i]}`,
  `(s::)`, `(l)`/`(r)` padding, `(c)`, `(U)`/`(L)`/`(C)` and `:u`/`:l` count and map
  characters (`Chars` in subst.cpp).
- Redirection targets are expanded like words; several results (`> {a,b}`) become several
  redirections that MULTIOS fans out. Without MULTIOS a target is one literal word
  (`> a*` writes `a*`). `<<<` and `>&$fd` targets stay one word.

**Review fixes** (branch jfsh-m3-review): splitting flags and `${=x}` inside double
quotes keep their words (with zsh's empty-piece rules, `(@)`, and arrays joined before
splitting), and an inner `(@)` no longer stops the outer level joining; `ifs_split`
follows zsh's spacesplit (empty fields after non-whitespace separators, in `$=x`,
`$(…)` and SH_WORD_SPLIT); `${a:off:len}` saturates (it threw `length_error`); stepped
character ranges stay literal (an int64 step hung); arithmetic nesting is bounded; the
pattern matcher is a position-set simulation instead of per-character continuation
recursion (200000-character subjects crashed, `${x//a/b}` on 30 KB took 10 s);
`$[…]` stays one word in the lexer; `${:-word}`; quotes inside `$(…)` inside `${"…"}`;
`(P)` on nested values and subscripted names; `$10`; NO_UNSET for positionals,
elements, keys and arithmetic, with the subscript in the message, and `${y:?}` saying
"parameter not set"; `(q)` and `:q` round-trip through eval (`''`, `$'\n'`), plus
`(qqq)`, `(qqqq)`, `(q+)`; brace expansion from script text only, sequence elements
literal, empty brace words kept, BRACE_CCL ranges, `{x..y..-n}` reversed, linear pair
search; double quotes in `$((…))`; multibyte characters in lengths, offsets,
subscripts, patterns, padding and case mapping; `Param::array_ref`/`hash_ref` so
`${a[i]}`, `${h[k]}`, `$((a[i]))` and element assignment no longer copy the container
(2000 lookups in a 20000-key hash: 11 s → 0.05 s); collation for globs and `(o)`,
`collate` with zsh's numeric rule for `(n)` and NUMERIC_GLOB_SORT, `LC_COLLATE` set at
startup; `**/` and `***/` as the last segment; `:h`/`:t` trailing slashes and counts;
IFS-joined scalars; here-document and here-string errors not fatal; `##c`, `#name`,
truncated literals; offset and subscript range errors as zsh's; `(i)`/`(n)` sorting;
`\C-`/`\M-` escapes; `=$x`, `="ls"`, `=a/b` not found, `~"root"`, `~` with HOME unset
empty, `~-` without OLDPWD; the dq null test on arrays; nested `${…}` bounded at 1000;
`(t)` for zsh's specials; `${(k)h[a]}`; `(z)` on array assignments; `${x///X}`; KSH_ARRAYS
`$a`; NO_MULTIOS targets; `[]`, `[!]` and unclosed `[` as zsh. Round 3: the pattern of
`# ## % %% / // /# /%` is read without the double-quote state of the substitution, so
`"${x#*/}"`, `y="${x#*/}"`, here-documents, `$((…))` and `[[ "${x%.*}" … ]]` match
again (the operand's own quotes still quote; the replacement is read as double-quoted
text in double quotes); the arithmetic limit counts every recursive level, so `**`,
`=`, `+=` and `?:` chains give "stack overflow" instead of crashing; NO_BAD_PATTERN
keeps an unclosed `[`; consecutive brace groups expand as one product with one pair
scan (9000 groups: 1.6 s → 0.01 s) and only nesting counts toward the depth limit;
`$((` nesting is bounded through the Expander's depth count (it also counts nested
scalar expansions, so `"${"${…}"}"` stops near 500 levels), the lexer's nested slurping
at 10000 and pattern groups at 1000; KSH_ARRAYS first element for `(P)`; `:#` joins
the array first in double quotes; `${y//#/Q}`; G4/E2/D2 style fixes in the matcher,
`Chars` and the tests. The old `Subst13.Filter*` tests expected the unjoined dq
filter and now hold zsh's values. Round 4: in a double-quoted `${…}` operand or
replacement `\}` drops its backslash and a `"…"` inside is a nested double-quoted
region where it stays (`Scan::brace_dq`), as zsh; a single quote there quotes only
when closed, and neither the Expander's `find_close` nor the lexer looks for the
closing `}` inside one (`"${y:-'}'}"` gives `''}`); an unquoted replacement takes
`~`; brace expansion is a re-implementation of hasbraces()/xpandbraces() (a 2500-word
fuzz against zsh: 432 differences before, 1 after); the depth limits of
`${…}`, arithmetic, braces, pattern groups and the lexer are a stack-headroom check
instead of level counts, so the depths that worked before (1100 nested `${…}`, 600
`"${"${…}"}"`, 1000 parentheses) work again, deeper ones fail with an error; a pattern
nested past the stack is literal as a whole. Round 5: the flag group of `${(…)…}` ends
where zsh's flag parser says, skipping the delimited arguments of (j) (s) (l) (r)
(`"${(s:':)x}"`, `${(s:):)x}`); in a word that stays one word (an assignment, a
here-string, a pattern) the outermost `${…}` does not apply (s), (f) or `=`
(`y="${(s:,:)x}"` keeps `a,b`), as zsh, while (z) and the operands of `:-`, `:+` and
`=` still split (round 6); the stack margin is min(512 KB, a quarter of the stack), so a
`ulimit -s 512` shell still expands; the lexer passes a stack-low failure up;
running out of stack in `find_close` says "substitutions nested too deeply"; nested
brace expansion works on index ranges of one field and moves the words of a group
that is the whole range (9000 nested levels: 3.0 s → 0.53 s, as zsh), and a `}` that
zsh's lexer would not count as a brace (more `}` than `{` before it) is plain text,
which removes the last brace-fuzz differences (15000 words of the reviewer's fuzz and
2500 of ours: none left outside lexer errors); `${x:?word}` prints the word as written,
as zsh 5.9 (no expansion, so no command runs); the depth tests run on a 1 MB thread
(`test::on_stack`) and assert the errors, and `SmallStackStillExpands` runs ordinary
expansions on 256 KB. Round 6: the operands of `:-`, `:+`, `=`, `:=` are scanned
as words (zsh's multsub), so a nested (s)/(f) or `$a` splits there and the words are
joined with IFS's first character (`y=${z:-${(s:,:)x}}` gives `a b`; empty elements
drop); replacement and pattern operands stay unsplit; (z) splits in one-word contexts
too; a nested `${=x}` (or SH_WORD_SPLIT on a nested `${x}`) splits before the outer
level's subscripts and flags; `${x::=word}` works (the `::=` form was parsed wrongly
and failed as "bad substitution"); flags (A), (AA), (0) and (Z:opts:) (C, c and n
as completed in round 7);
a subscript index stops at its first top-level comma (`i=2,3; ${a[$i]}` is `${a[2]}`);
the `?` message shows control characters as zerr() does (`\t`, `^X`);
`test::on_stack` reports a failed thread and rethrows exceptions. Round 7 (regressions
only): a split operand (`${=t:+…}`, SH_WORD_SPLIT) splits at unquoted IFS characters
only, its expansions having been split when it was scanned, and each piece keeps its
quoting and pattern characters (`${t:+a\ b}` is one word, `${t+a*}` globs, braces in it
expand); one-word contexts reach nested operands (`no_shwordsplit` is inherited); the
`=` operators assign, and go on with, the words joined as one string unless (A) is
given; (Z:opts:) finds comments in a pre-pass (a `#` starting a word runs to the
newline, quotes in it included; c keeps it as one word, C drops it), n makes newlines
blanks, unknown letters are "error in flags" and empty options split nothing; (AA)
of an empty operand is an empty association; the range end of a subscript and an
assigned element's index also stop at a top-level comma; one `split_on()` helper. Round 8
(regressions only): `${^z:=…}` (and RC_EXPAND_PARAM) keeps the product when its scalar
result splits, as do `x${^=v}y` and `x${^v}y` under SH_WORD_SPLIT; when the result of an
assigning operator is to be split (`${=z:=…}`, or SH_WORD_SPLIT where words are made)
the operand is assigned with no `${=…}`, SH_WORD_SPLIT, (s) or (f) splitting at its own
top level (zsh's PREFORK_SINGLE; one level deeper they apply: `${=z:=${(s:,:)v}}` with
v=`a,b c` assigns `a,b c`, `${=z:=${${(s:,:)v}}}` assigns `a b c`), and (A) splits its
words then; the `${^…}` product of a split scalar keeps the empty pieces of leading and
trailing blanks (`v=' a '; x${^=v}y` gives `[xy][xay][xy]`); in double quotes `${=…}` no longer splits an operand's value, as in
the base, since zsh splits only the unquoted text there;
a quoted empty string in a split operand stays a word (`Field::qmarks`); (Z:c:)/(Z:C:)
find comments only at top-level word starts, after an unescaped blank, skipping
substitutions and backquotes; a comma written in an element-assignment subscript is
left to the arithmetic again (`a[2,]=X` is an error), only an expanded one is cut.
Tests: the `SubstReview`
tests in `tests/subst_test.cpp`, `GlobPatternMatch.LongSubjectsAndPatterns`,
`RepeatsAndGroups`, `PrefixMatchesWithOperators`, `MultibyteCharacters` and
`GlobCollate.NumericRunsAndTies` in `tests/glob_test.cpp`, and `Math.CharacterCodes`,
`LiteralsPastTheIntegerRangeAreTruncated`, `DeepNestingFailsInsteadOfCrashing`,
`NoUnsetNames` in `tests/math_test.cpp`. Updated tests that encoded the old behaviour:
`Subst.Flags`, `Subst.NestedSubstitutions`, `Subst.WordSplitting`,
`Subst.IfsWithNonWhitespaceSeparators`, `Subst.PositionalParameters` and
`Emulate.KshArraysLengthStillArraySize` (now `KshArraysNameAloneIsFirstElement`).

**Left**
- (`CSH_NULL_GLOB` came in M12's review.)
- (A quote, `${`, `$(` … the input ends inside; an operand's `~`, `=cmd` and braces;
  a case pattern's `~` and `=cmd`; `"${=x:-a b c}"`; read-only special locals: done
  in the follow-ups to M12's review.)
- (`coproc { … }` and every `coproc`, `print -p`, `read -p`, `>&p`: done in M19a.)
- Locale: jfsh sets `LC_CTYPE` and `LC_COLLATE` once at startup; assigning `LANG` or
  `LC_*` in the shell does not call setlocale again as zsh does. MULTIBYTE patterns in
  builtins without the shell's options (`print -m`, `zstyle`, …) follow the locale only.
- Multibyte: `(V)`, `(q)` of invalid bytes inside an otherwise valid string and
  `${x/pat/repl}` on a match ending inside a character are byte-based; `(l)`/`(r)` pad by
  characters, not display columns, as zsh does for most text.
- Arithmetic: `[#16]` output bases and `C_BASES`; literals longer than 19 digits are
  truncated at a different digit than zsh's.
- Nesting stops where the stack runs low (512 KB left, or a quarter of a smaller stack), so how deep `${…}`, `$((…))`,
  parentheses, braces and pattern groups go depends on `ulimit -s` and the build
  (zsh goes deeper: 30000 parentheses); the very deep cases are slow, as each level
  rescans the rest of the word or subject: 50000 nested `$((` take 7 s to fail, and a
  10000-level pattern group from a value (`${#v//$~v/q}`) takes 6.7 s where zsh takes
  0.5 s (the matcher walks every nesting level from every start position).
- In double quotes an operand that makes several words keeps them apart in zsh:
  `"${x:-$@}"`, `"${x:+$@}"`, `"${x:-${a[@]}}"`, `"${x:-$a[@]}"`, `"${x:-${(@)a}}"`,
  `"${v+${(s:,:)c}}"` (`[1][2]`) and `"${x:-a$@b}"` (`[ap][q rb]`); jfsh joins them.
- zsh quirks not copied: in double quotes zsh ends an operand at its first `}`
  (`"${z:+{1,2}}"` gives `}`, jfsh an empty word), and it expands a here-string after
  forking, so `cat <<< ${z=Q}` (and a here-document's `${u:=…}`) leaves the
  parameter unset where jfsh sets it.
- Slice assignment `a[2,3]=X` is not supported: zsh replaces the slice, jfsh assigns
  the element the comma expression gives (`a[3]`); `a+=([2,3]=x)` gives "no matches
  found", and subscript flags in assignments (`a[(i)3]=X`, `s[(i)c]=X`) are "bad math
  expression"; `a[2]=()` is a parse error.
- Quoted operand words still split under SH_WORD_SPLIT or `=`: `x${^z:-"$@"}y` with
  SH_WORD_SPLIT gives zsh `[xx yy][xzy]`, jfsh `[xxy][xyy][xzy]` (also `"${a[@]}"`).
- `${1::=…}` and `${@::=…}`: zsh assigns the positionals (or says "not an identifier:
  @"); jfsh says "can't set 1".
- (z): `a (b c) d` gives zsh `[a][(b c)][d]` where jfsh splits the parentheses, and a
  backslash-newline is not removed (zsh `[ab]`); zsh's lexer reads a comment inside
  `$(…)` or `<(…)` to the end of the line, so `(Z:c:)` of `a $(x # y) d` gives zsh
  `[a][$(x # y) d]`, jfsh `[a][$(x # y)][d]`.
- Unquoted `${(f)$(printf 'a b\nc')}` gives zsh `[a b c]`, jfsh `[a b][c]`.
- Under RC_EXPAND_PARAM with SH_WORD_SPLIT (or
  `${=z:-a b}`), `x${z:-a b}y` gives zsh `[xay][xby]`, jfsh `[xa][by]`.
- In double quotes `${=…}` does not split an operand's value: zsh splits its unquoted
  text (`"${=t:+a b}"` gives `[a][b]`) but not what came from an expansion.
- Brace sequence steps are int64; zsh truncates them to an int, so
  `{1..10..4294967298}` steps by 2 and `{0..9223372036854775807..4611686018427387904}`
  stays literal there.
- `typeset -a y=${(s:,:)x}` is accepted where zsh reports "inconsistent type for
  assignment".
- Parameter flags not implemented: (a) (b) (I:n:) (m) (W) (X) (~) (R) (_:…:) and the
  (S)/(B)/(E)/(N) match positions; `${a[(2,3)]}` takes `(2,3)` as subscript flags where
  zsh evaluates it as arithmetic.
- `setopt [no]braceexpand` is unknown: jfsh has no option aliases (zsh's BRACE_EXPAND is
  NO_IGNORE_BRACES).
- A word nested too deeply for the stack at the end of the input is left as it is
  (the lexer's error scan gives up there), where zsh reports a parse error.
- A word ending in an unmatched `}` (`print a}`, `{a,b\}`) is a parse error in zsh
  and accepted by jfsh; under IGNORE_BRACES zsh accepts `print -r -- }` where jfsh
  gives a parse error.
- `(q+)`/`(q-)` follow zsh for the cases tested (control characters, quotes, `~`, `=`
  at the start), not every corner of zsh's quotestring.
- `(t)` decorates only parameters that exist in jfsh (jfsh has no `$IFS`, `$path`,
  `$fpath`, … parameters until M17).
- Brace expansion still materializes every word of a large sequence as a `Field`
  (`echo {1..2000000}`: 343 MB against zsh's 123 MB, 487 MB before).
- `${(q)x:-""}` prints `''` where zsh prints nothing (zsh's operand null marker).
- Pre-existing, found while testing: a readonly array element assignment reports
  "read-only variable" twice; `a[-5]=x` on a 2-element array is "invalid subscript
  range" where zsh prepends; `path[3]=…` does not update `$PATH` (M17 tied arrays);
  `print -3` takes `-3` as an option.
- History expansion still happens in the REPL before parsing (`HistoryManager::expand`).

### M4. Compound commands and functions [parser/*], [exec/*]

**Done.** Bytecode layouts are in `include/jfsh/core/wordcode.h`: each compound header
carries a type and a skip length, bodies are nested `list* WC_END` programs, and two
opcodes were added, `WC_CURSH` and `WC_WORDS`. The parser is in `src/parser/parser.cpp`,
the executor in `src/exec/executor.cpp`. Tests: `tests/parser_test.cpp` (exact bytecode)
and `tests/compound_test.cpp` (behaviour, with zsh's output as the expected value).
- `if`/`elif`/`else`, `while`/`until`, `for name… in words`, `for name (words)`,
  `for name` (over `"$@"`), `for ((init; cond; step))`, `case` with `;;`, `;&` and `;|`,
  `select` (menu and `PS3` on stderr, `$REPLY`), `repeat N`, `{ … } always { … }`, and
  `(( expr ))` as a command (status 2 on an arithmetic error). Loop bodies may be
  `do … done`, `{ … }` or a single sublist (`for x (a b) echo $x`, `repeat 3 cmd`).
- Several names per `for` (`for k v in …`). The value list goes through full expansion;
  `case` patterns use `Expander::pattern`, so characters from quotes or `$v` are literal.
- `break N` and `continue N` (bug B18): `ExecContext::break_level` counts the loops left
  to unwind and `continuing` marks a `continue`; `loop_depth` gives the "not in while,
  until, select, or repeat loop" error. As in zsh, `break` in a function leaves the
  caller's loop.
- Subshells `( … )` fork; brace groups `{ … }` run in the current shell (bug B11). `))`
  is now two tokens, so `(a; (b))` closes both; `(( … ))` is read raw by
  `Lexer::read_arith`.
- Redirections after any compound command (`while …; done < f`, `{ … } 2>&1 | x`) are
  moved in front of it in the bytecode and applied around it in-process.
- Functions: `name () body`, `name1 name2 () body`, `function name [()] body`, with a
  `{ … }` or single-command body, and anonymous `() { … } args`. `ExecContext::functions`
  maps names to a `ProgRef` copied out of the defining program, so bodies outlive it.
  Functions are looked up before builtins. Each call scopes `$1…`/`$#`/`$@`, sets `$0`
  under `FUNCTION_ARGZERO`, pushes a parameter scope, and honours `return N`,
  `LOCAL_OPTIONS`, `LOCAL_TRAPS` and `FUNCNEST` (default 700, as in zsh). Assignments in
  front of a function call are exported to what it runs. `return` outside a function ends
  the script or `-c` string, as in zsh.
- `typeset`, `local`, `declare`, `integer`, `float`, `export` and `readonly` are parsed
  as zsh's reserved-word typeset (`WC_TYPESET`), so `local x=$(cmd)` isn't split and
  `local a=(1 2)` makes an array. The builtins handle `-a -A -i -F/-E -g -l -u -r -x` and
  `+` to turn attributes off. A new local is set but empty, and not exported (unless
  `-x`), whatever it hides. A builtin with no prefix assignments no longer gets its
  own parameter scope, so `local` lands in the function's scope.
- `read [-rA] [name…]` (needed by `while read` loops): IFS splitting, with the rest of the
  line in the last name, `$REPLY` with no name, backslash handling without `-r`, and
  status 1 at end of input.
- Keywords only act as keywords in command position (bug B7): wherever the parser
  expects words (`for … in` lists, `case` patterns and subjects, `repeat` counts,
  anonymous function arguments), it takes a reserved word as a word.
- Multi-line input (bug B31, and the continuation item of M8): `is_incomplete()`
  (`include/jfsh/parser/parser.h`) reports input cut off inside a construct, quote or
  here-document. stdin mode collects lines until a command is complete, and the prompt
  reads more lines after `PS2` (`Editor::read_line(true)`). The editor now switches raw
  mode with `TCSADRAIN`, so pasted multi-line input isn't discarded.

**Review fixes** (branch jfsh-m4-review): `always` follows zsh's exectry: an error in
the `{ … }` (`$((1/0))`, a fatal builtin error) is held in the new specials
`$TRY_BLOCK_ERROR` / `$TRY_BLOCK_INTERRUPT` (integers, -1 outside an always block)
while the always block runs, with the error flag cleared, and comes back unless the
block set `TRY_BLOCK_ERROR=0`; an error in the always block itself is dropped; the
status is the first block's even for a `return` in the always block; `exit` outside a
function, ERR_EXIT and `${x?}` in a shell that isn't interactive leave at once
(`ExecContext::exit_now`) without running it. Errors zsh calls with zerr end the
command line (`aborting`): `break`/`continue` outside a loop or with a bad count, the
FUNCNEST limit (now evaluated arithmetically, `FUNCNEST=abc` is 0), arithmetic errors in
`for ((…))` and `repeat`, expansion errors in `for … in`, `select` and `case`, typeset
names (`not an identifier: 1`, `not valid in this context`, `a[1]: can't create local
array elements`, after the other names are done) and failed assignments in for, select
and read. Those three assign through `Executor::assign_var` (as `name=value`: `typeset
-i n; for n in 1+1` gives 2, `for 1 in a b` sets `$1`); `typeset a[1]=x` sets the
element. `typeset -i N`/`-F N`/`-E N` take a base or a number of digits, attached or
the next word (`Param::base`; `16#FF`, `typeset -i16`, `1.50`, `1.23e+03`; "invalid
base"). `.`/`source` run with no enclosing loops, and an error ends just the file
(status 126). Locals are not exported. `readonly` in a function is local (`typeset -r`,
`-gr` under POSIX_BUILTINS). Function names are expanded as words (`'if'() …`,
`$n() …`, `f*()` → no matches). `! f` with f a function, eval or sourced file that ran
commands is not exempt from ERR_EXIT and ZERR (zsh 5.9's behaviour). for/select/foreach
names must be identifiers or numbers (parse error otherwise), `for in in a b` works,
select takes one name and reads its reply as atoi does. `( )` is an empty subshell and
`()` an anonymous function (`LexToken::inout`), `{}` in command position an empty group,
and separators may come before a function body (`f(); echo hi`). A parse error at the
end of the input names the last token, as zsh's (`near `then'`, `near `\n'` in a
script). `[[ ]]` allows newlines around an operator and before a pattern. stdin mode
joins a backslash-newline and an unclosed `name=(` with the next line
(`is_incomplete`); `<<-` handles an end line without a newline. The condition parser is
an operator-precedence loop with no recursion and lays chains out to the right; the
executor walks the right side in a loop, and a left-nested chain too deep for the stack
fails with "condition nested too deeply" (40000 `||`s: crash → 0.04 s; 30000 nested
`( … )` and 20000 `!`s: crash → 0.01 s). Trailing redirections are moved in front of
their command in one pass at the end of parsing (6000 nested `{ … } 2>&1`: 0.30 s →
0.04 s), and `case` keeps its compiled patterns by text and options (50000 passes of a
10-arm case: 0.20 s → 0.08 s). An unclosed `[` is a bad pattern in `case`, `[[ ]]` and
`${x#…}` (globbing still lets a lone `[` be a word). `functions`/`whence -f` text reads
back the same: `[[ ]]` parenthesised as zsh's text.c does, here-documents with their
own delimiter as written (the string is `delimiter NUL body`, `split_heredoc`), `|&` as
`2>&1 |` (also in job text), case alternatives as `a | b` or, written as a group,
`(a|b)` (`WC_CASE_GROUPED`); the one-line and multi-line texts share `Reader` for words,
redirections, patterns and conditions, and a job's here-document shows as `<<<'body'`.
Tests: `CompoundM4Review.*` in `tests/compound_test.cpp`, and
`Parser.ErrorAtTheEndNamesTheLastToken`, `CondChainsGroupToTheRight`,
`LoopNamesAreIdentifiers` and new `IncompleteInputAsksForMore` cases in
`tests/parser_test.cpp`. Round 2: an error in a trap (a command trap, a TRAPxxx
function, a function's EXIT trap) ends just the trap again, as zsh's (a regression of
round 1's fatal errors; a trap function failing other than by an error still counts as
an interrupt); a function's EXIT trap also runs on an `exit` in it; an `exit` that has
unwound the functions to the top level skips the `always` blocks there (`exit_now`); a
sourced file's runtime error under ERR_EXIT exits with 1, and its parse error gives the
caller 126; `functions` quotes a name that needs it (`'a b' () {`); an exported integer
is passed on in its base (`16#FF`); `typeset -F 1.5` / `-i 1x` say "bad precision
value" / "bad base value" without ending the line; a local of a special integer
(`local TRY_BLOCK_ERROR=3`) sets it through its setter; `exec_case` uses the cached
pattern by reference. Tests: `CompoundM4Review2.*`. Round 3: a function's EXIT trap
run by `exit` sees `$?` 0; the "an error ends just the trap" logic of `run_trap` and of
that EXIT-trap path is one RAII helper (`TrapErrorScope`); `$LINENO` and `$HISTCMD`
are read-only, also as locals (zsh's other read-only specials may be made local); a
`local -i` of a special integer (`$OPTIND`) is set through its setter. Tests:
`CompoundM4Review3.LocalSpecials`.

**Left**
- Fixed in the review: deeply nested `[[ ( ( … ) ) ]]` crashed the condition parser
  (found in the M3 review); the parser no longer recurses. The short forms, function
  redirections and `EF_NOFORK` items that were here were done in M14.
- zsh's job and process text for a multi-process job lists each process on its own line
  (`sleep 1 2>&1 |` / `cat`); jfsh prints the pipeline on one line.
- `$TRY_BLOCK_INTERRUPT` is set for Ctrl-C and failed signal traps only (`interrupt`);
  `typeset -p TRY_BLOCK_ERROR` says `-i`, zsh `-i10`.
- `x=$(case a in a) echo c;; esac)`: the lexer's `$(…)` scan ends at the pattern's `)`
  (a parse error); zsh parses the command substitution.
- `$é` and other multibyte parameter names don't expand (for-loop names accept them).
- `$functions[f]` (zsh/parameter) holds the whole `f () { … }` text; zsh's holds only
  the body.
- Job texts lack zsh's `; }` and `do;` details as well as its per-process lines.
- MULTIOS with a function defined with a redirection, in a pipeline (`f() { … } >
  /dev/stdout; f | cat`), prints once; zsh prints twice.
- Fixed in the M5 review: an error inside `eval` ended the caller too.
- `typeset -F2 -i8` and `-iF 3` combinations, and `-Z`/`-L`/`-R` padding, are not
  zsh's yet [builtin/typeset].
- The function call depth is bounded by the C++ stack: a Debug build reaches the default
  `FUNCNEST=700` with about 2× headroom but crashes somewhere between 1500 and 3000; under
  ASan, 700 already overflows.

### M5. Arithmetic, `[[ ]]`, `test`

**Done.** Arithmetic is `src/builtins/math.cpp` (`math_eval`, documented in
`include/jfsh/builtins/math.h`); the conditions shared by `[[ ]]` and `test` are
`src/builtins/cond.cpp` (`include/jfsh/builtins/cond.h`), which also holds the `test`
builtin; `[[ ]]` is parsed by `Parser::par_cond` and run by `Executor::exec_cond`. Tests:
`tests/math_test.cpp`, `tests/cond_test.cpp` (expected values from zsh 5.9), and bytecode
and lexer tests in `tests/parser_test.cpp` and `tests/lexer_test.cpp`.
- **Arithmetic** (`$(( ))`, `(( ))`, `let`, `for (( ))`, `[[ -eq ]]`, subscripts,
  `typeset -i/-F/-E`): values are 64-bit integers or doubles (`MathNum`). Float literals
  (`1.5`, `1.`, `.5`, `1e3`), `Inf`/`NaN`, float parameters, and an integer `**` a
  negative exponent give floats; mixed operands promote; comparisons and bitwise operators
  give integers. `$(( ))` prints floats as zsh does (`10.`, `0.30000000000000004`,
  `1e+20`). Integers wrap on overflow; integer division by zero is an error, float
  division gives `Inf`.
- The evaluator works over two precedence tables: zsh's default (shifts and
  bitwise operators bind tighter than `**`, `*` and `+`, which the old evaluator had
  backwards) and C's under `C_PRECEDENCES`. All assignment operators (`^^=`, as in zsh,
  computes without assigning); `&&`, `||`, `&&=`, `||=` and `?:` don't evaluate the
  un-taken side. Since the review it is a port of zsh's math.c (see Review fixes).
- Literals: `0x`, `0b`, `base#digits`, `_` between digits, `0` octal under
  `OCTAL_ZEROES`; `FORCE_FLOAT` makes integer constants floats. `name[i]` reads and
  assigns array elements (negative indexes, growing the array) and `name[key]`
  associative-array elements.
- Assigning to a new name gives it the value's type (`(( n = 5 ))` is an integer,
  `(( g = 2.5 ))` a float); an existing integer or float keeps its type, and a scalar stays
  a scalar. `name=value` and `name+=value` on an integer or float parameter are evaluated
  arithmetically. Float parameters print as `typeset -F` (`2.5000000000`) or, with the new
  `PM_EFLOAT`, as `typeset -E` (`2.500000000e+00`); `Param::scalar()` renders integer and
  float values.
- Errors match zsh's messages (`operator expected at `…'`, `lvalue required`,
  `invalid base`, `math recursion limit exceeded`) and set status 1, or 2 for `(( ))`.
- **`[[ … ]]`:** `[[` is a command word that switches the lexer to `LEX_COND`, where `<`
  and `>` are words and `((` is two `(`. Bytecode is a `WC_COND` tree (`wordcode.h`):
  `!`, `&&`, `||` and `( )` with zsh's precedence, newlines allowed between parts.
  Operands are expanded without splitting or globbing. The right side of `=`, `==`, `!=`
  is a pattern read raw by `Lexer::read_cond_pattern`, so `(a|b)*` stays one operand;
  quoted parts and parameter values are literal unless `${~x}`. `=~` is a POSIX extended
  regex that sets `$MATCH`, `$MBEGIN`, `$MEND`, `$match`, `$mbegin`, `$mend` (character
  offsets, -1 for a group that took no part). `<`/`>` compare strings; `-eq` … `-ge`
  compare arithmetic expressions (`[[ n+1 -gt 2.5 ]]`).
- Unary tests `-a -b -c -d -e -f -g -h -k -n -o -p -r -s -t -u -v -w -x -z -L -O -G -S -N`
  and `-nt -ot -ef` (false unless both files exist). Status 2 and a message for an unknown
  condition, 3 for `-o` with no such option, as in zsh.
- **`test` / `[`** (bug B19 for these two): POSIX's rules for up to four arguments (so
  `test = = =` and `test ! = !` compare strings), then `!`, `-a`, `-o` and `( )` by
  precedence. Integers must be decimal (`integer expression expected`, status 2), and `[`
  needs its `]`. Since the review `test` is zsh's bin_test (see Review fixes).
- `OptionState::find` matches exact names before stripping `no` and reports the negation
  (bug B15), so `[[ -o nomatch ]]` and `[[ -o nonomatch ]]` both work.
- A `!` that isn't a word of its own (`!=`, `!x`) is now part of a word; it used to split
  `test a != b` into `a ! = b`. `${~x}` and `GLOB_SUBST` now make a value active in `case`
  and `[[ = ]]` patterns, as they already did in arguments.

**Review fixes** (branch jfsh-m5-review): `src/builtins/math.cpp` is now a port of
zsh 5.9's math.c: its lexer (zzlex, lexconstant), checkunary, mathparse and op, with
zsh's token, precedence and type tables. mathparse's recursion is a loop over a heap
stack of frames, so nesting is no longer bounded by the C++ stack (200000 nested
`(`, `!` or `- ` evaluate, where zsh 5.9 crashes and jfsh used to stop at about 8000
parentheses with "stack overflow"); zsh's own limits are kept: 100 pending values
("stack overflow", e.g. 100 `2**`) and 256 nested evaluations of parameter values,
subscripts and arguments ("math recursion limit exceeded", was 64). What this fixed:
the middle of `?:` is a conditional, not an assignment (`1 ? x = 5 : 6` is "':'
expected"); `(x)` and assignment results stay lvalues (`(x) = 3`, `(x += 1)++`);
`^^=` computes without assigning, as zsh's type table says; `&&`, `||`, `^^` and `!`
take floats as integers (`0.5 && 1` is 0); in an un-taken branch nothing is looked up
or called (`0 && nosuch(1)`, `0 && zz` under NO_UNSET, `0 && a` with a=b b=a);
`name[sub]` is resolved once for a read and the write after it (`a[i++] += 7` steps i
once), picks characters of a scalar (`s[2]`, `(( s[1] = 9 ))`), takes ranges
(`a[2,3] = 9`), doesn't evaluate the subscript of an unset name, and `a[(r)pat] = v`
assigns the found element; literals follow zstrtol (`0#0x10`, `010#1`, `16# ff`,
zsh's truncation check and warning, which shows the rest of the expression); `.`,
`1.5.3` are "bad floating point constant"; zsh's messages: "illegal character: @",
"operand/operator expected at `…'" cut to 10 characters with `...`, "unexpected
')'", "':' without '?'", "imaginary power", "unknown function: f", "wrong number of
arguments: sqrt(1,2)", and `3 -- 2` names the `2` first; `$` is $$, `?` in operand
position $?, `#` alone $#, `"` is ignored, `ARGC`/`argv` read the shell's
(`MathOptions::shell`, `math_options(ctx)`); multibyte letters are name characters;
zsh's lastbase: an integer with no base takes the base of the constants assigned to it
(`typeset -i x=16#ff` is `16#FF`, `(( n = 0x10 ))` gives `typeset -i16`). `let` with
no arguments says "not enough arguments", and an error is reported without `let:` and
gives status 1. Element assignment (`a[-4]=5` inserts in front, `a[-9,2]=x`, scalars
by character, KSH_ARRAYS and KSH_ZERO_SUBSCRIPT, which assignments ignored) is one
helper, `ParamTable::set_slice`, for arithmetic and `name[sub]=value`; zsh/mathfunc's
`atan` takes two arguments. `[[ ]]`: words are read as zsh's par_cond_2 /
par_cond_double / triple / multi (`[[ x = ]]` "parse error: condition expected: x",
`[[ x = y z ]]` "condition expected: x", `[[ -n x -a -n y ]]` an unknown condition
`-n`, `[[ -foo ]]` a string test, newlines between any words); a status of 2 (unknown
condition, an unloaded `-pcre-match`, a bad pattern) ends the command line, as zsh's
execcond; `-eq` operands are expanded words (`[[ 3 -eq '1 + 2' ]]`) and an arithmetic
error ends the line with the failed side as 0; `-v a[2]`, `-v h[k]`, `-v 1`; `-t`
takes an arithmetic expression; `-o e` is an option letter, and under POSIX_BUILTINS
an unknown option is false. `test` / `[` is zsh's bin_test: its testlex tokens and
par_cond_2's argument counting (`test x y z` "condition expected: y", `test '(' x`
"argument expected", `test x ')'` and `test -a x` "too many arguments", `test x -a`
false, `[ -t ]` is `[ -t 1 ]`, integers by zstrtol: `test 1 -eq ''` is false, `' 1 '`
an error), parsed before anything runs and evaluated without recursion on `-a`/`-o`
chains. Performance: `$(( ))` text with nothing to expand skips the expander,
`Expander::scalar` returns plain words as they are, the evaluator's stacks are reused
from a per-thread pool, `ParamTable::lookup_raw` builds its key once, and `[[ = ]]`
patterns share `case`'s compiled-pattern cache (`Executor::cached_pattern`). 100000
`(( i++ ))`: 0.07 s → 0.05 s (zsh 0.04); `[[ $i == *5* ]]` ×100000: 0.18 → 0.09
(zsh 0.06); `[[ $i -gt 50000 && -n $i ]]` ×100000: 0.13 → 0.09 (zsh 0.06); a
200000-term `$(( 1+1+… ))` ×20: 0.13 → 0.08 (zsh 0.07); `s=$(( s + i * 2 % 7 ))`
×100000: 0.16 → 0.12 (zsh 0.08). A `$(` nested past the stack is an error instead of
literal text. Tests: `MathM5Review.*` in `tests/math_test.cpp`, `CondM5Review.*` and
`TestM5Review.*` in `tests/cond_test.cpp`. Round 2: `set_slice` keeps indexes in 32
bits as zsh's int does (`a[9223372036854775807]=x` sets the last element,
`a[1000000000000]=x` inserts in front; was an abort or a hang) and refuses to grow an
array past 2^28 elements, a failed allocation being an error too; a range may start
at 0 (`a[0,2]=x`); `+=` on a subscript adds a word to the last element and inserts an
array after it (`a[2,3]+=x` is `1 2 3x`, `a[2]+=(x y)` `1 2 x y 3`, `s[2,3]+=X`
`helXlo`); scalar elements are found by walking the UTF-8 text (`code_point_offset`)
instead of splitting it into one string per character (2000 `$(( s[i] ))` on a
20000-character `s`: 0.19 s → 0.02, `s[i]=y`: 0.29 → 0.03); an integer or float
parameter's subscript assigns the whole value and keeps the type (`integer i=123;
i[2]=9` is `typeset -i i=9`; `i[1]+=3` is "attempt to add to slice of a numeric
variable"); KSH_ARRAYS indexes wrap instead of overflowing (INT64_MAX is an invalid
subscript, as in zsh); `[[ -eq ]]` operands evaluate flagged subscripts
(`Expander::eval_math`) and compare operator by operator (`cond_numeric`: NaN is
unequal to everything); an error inside `eval` ends just the eval, which returns its
status (`${x?}`, zsh's hard error, still ends the line: `ExecContext::hard_error`), and
a loop an error ended has status 1; `[[ - ]]` is "condition expected: -" and `[[ x !
]]` a parse error at the `!`; the evaluator's pooled vectors are let go above 4096
entries; `TestNode` holds one index vector. Tests: `MathM5Review2.*`,
`CondM5Review2.*`. Round 3: in arithmetic too a subscript on an integer or float is
the whole value (`integer i=123; (( i[2] += 9 ))` is 132; the subscript is still
evaluated once), and an array value on a number's or a scalar's subscript is "attempt
to assign array value to non-array"; scalar subscripts count bytes under
NO_MULTIBYTE (`set_slice`'s `multibyte`, `MathOptions::multibyte`); a scalar is read
in place and its length counted only for a negative index (2000 `s[i]=y` on a
20000-character `é` string: 0.18 s → 0.01, zsh 0.01); arithmetic reads wrap
subscripts to 32 bits as writes do (`$(( a[4294967297] ))` is a[1]); the loop
statuses follow zsh's execwhile: an error in `while`'s condition keeps the last
body's status, `until`'s gives 1, `select` keeps 2; a failed allocation in
`set_slice` puts the array back. `test::Utf8Ctype` moved to `tests/shell_fixture.h`.
Tests: `MathM5Review3.*`, `CondM5Review3.*` (with an interactive session for
`${x?}` in eval). Round 4: `name[@]` / `name[*]` on a set scalar or number is the
whole parameter, in arithmetic and in assignments, keeping the type (`integer i=123;
(( i[*] = 5 ))`, `i[@]+=7` is 130, `s[@]=5`); on an array or an unset name it takes
the words (`a[*]+=y` appends); a subscript is taken as flags only when the
parentheses hold zsh's flag letters (`is_subscript_flags`), so `a[(1+1)]`,
`a[(i+1)*1]` and `a[(t=3),3]` are arithmetic, in `$(( ))` and in `a[(1+1)]=9`; an
illegal character is shown as zsh's nicechar does (`^A`, `^?`, `\M-…`); math.cpp and
cond.cpp carry zsh's copyright and licence, as the parts derived from zsh 5.9's
math.c, bin_test, par_cond_2 and evalcond. Tests: `MathM5Review4.*`. Round 5:
`h[@]` / `h[*]` on an associative array reads its values (in key order, as `$h`)
and an arithmetic assignment to it leaves the array as it is, as in zsh, where it
had become a bad key/value list; `h[@]=v` and `h[*]+=v` are "attempt to set slice of
associative array" instead of a key `@`; a subscript flag the expander rejects
(`a[(e)2]`) is an error in `$(( ))` instead of 0 (`MathOptions::flagged_element`
returns a Result); a byte above 0x7f shows as zsh 5.9 does for 0x80–0x82 (`\M-A`
for 0x81, no `^`); parser.cpp carries zsh's licence for `par_cond_primary`. Tests:
`MathM5Review5.*` and a `\M-` case in `MathM5Review4.IllegalCharactersShownAsZshDoes`.
Round 6: an arithmetic write through flags on an associative array leaves it as it
is and gives the operator's value (`(( h[(r)2]++ ))` is 2; it was a bad key/value
list or an invalid subscript, and on main a junk key `(r)2`); a whole array or
association in arithmetic follows zsh's setnparam: `=` replaces an ordinary one with a
number (`typeset -A h; (( h = 5 ))` is `typeset -i h=5`), while `+=`, `++` … leave an
association alone and give an array the value as its one element, as does `=` on a
tied or special array (`tt`, `argv`, `path`); on main all of these became text
scalars; only `@` / `*` as written is the whole parameter (`Assignment::
subscript_whole`), so `k=@; h[$k]=5` stores the key `@` again (a round-5
regression; main did this) and `a[$k]=x` is bad arithmetic; a number's subscript is
evaluated and checked (`i[0]=5` is an invalid subscript); `sorted_entries` (param.h)
gives an association's entries in key order for `$h` and `$(( h[@] ))`, reading the
map in place. Tests: `MathM5Review6.*`, and write-path and `let` cases in
`MathM5Review5.FlagErrorsReachArithmetic`.

**Left**
- Done elsewhere: zsh/mathfunc (M10), `##x` character codes (M5), REMATCH_PCRE,
  BASH_REMATCH, a lone `[[ -n ]]` and xtrace of `[[ ]]` / `(( ))` (M14).
- Output bases `$(( [#16] x ))`, `[##16]`, C_BASES and the input form `[16]ff`
  [math/output]; `[` is an illegal character for now.
- `test` accepts `<` and `>` (POSIX 2024) and `test -o option`, where zsh errors
  (deliberate, see M14).
- An error inside a function is reported as `jfsh: …`; zsh names the function
  (`f: division by zero`). This is how all of jfsh's errors are reported.
- A `[[ ]]` missing an operand (`[[ ]]`, `[[ x && ]]`) is a parse error near `]]`; zsh
  names the token its lexer read after the `]]` (`near `;'`).
- An unbalanced `$((` (`$(( ( 1 ))`, `$(( 1 +` at the end of the input) is taken as a
  word ("bad pattern"); zsh reports a parse error (the lexer's `$((` scan, M3).
- zsh's integer `**` multiplies in a loop, so `2 ** (1 << 62)` hangs it; jfsh gives
  the same value modulo 2^64 at once (deliberate).
- An array assignment that would grow past 2^28 elements (`(( a[100000000000] = 1 ))`)
  is "assignment to invalid subscript range"; zsh tries to allocate it (deliberate).
- `a=(1 2 3); a[-4]+=(x y)` gives `x y 1 2 3`; zsh's `( x y )`, `a[-5]+=(x y)` → `1 2
  x y 3` and `a[-6]+=(x y)` → `1 x y 2 3` look like a zsh bug (deliberate).
- `${a[4294967297]}` (the expander's subscripts, M3) doesn't wrap to 32 bits as zsh's
  int does; assignments and arithmetic do.
- Under NO_MULTIBYTE a byte above 0x7f that is an illegal character shows as
  `\M-` and its low seven bits; zsh shows what its metafied form gives (`\M-i` for
  0xa9, `^)` for 0xe9).
- `typeset -T TT tt; (( tt = 5 ))`: the values match, but `typeset -p TT` prints
  `typeset TT=5` where zsh prints `typeset -T TT tt=( 5 )` (typeset -p of a tie).
- Interactive `{ eval "echo \${x?boom}" } always { … }; echo after`: zsh runs `after`
  (its always block drops a hard error that came through eval); jfsh ends the line.

### M6. Job control, signals, traps [signals/*], [builtin/bg|fg|jobs|wait|disown|kill]

**Done.** Signals and traps are `src/core/signals.cpp` (`include/jfsh/core/signals.h`),
the job table `src/core/jobs.cpp`, foreground waits and fg/bg `src/exec/jobctl.cpp`
(declared at the end of `include/jfsh/exec/executor.h`), the builtins
`src/builtins/jobctl.cpp`, and the one-line job text `pipeline_text`/`sublist_text` in
`src/parser/text.cpp`. Tests: `tests/jobs_test.cpp` (in-process) and
`tests/interactive_test.cpp`, which drives the `jfsh` binary through a pty; expected
output is from zsh 5.9 (`zsh -f -c`, `zsh -f -i`).
- **Signals:** one handler for every signal the shell catches sets a bit in a lock-free
  atomic pending set and writes a byte to the self-pipe (B22). The executor acts on them
  between commands (`Executor::handle_signals`): it reaps children, runs traps, turns an
  untrapped Ctrl-C into "abort the command line" and SIGHUP into an exit, and follows
  SIGWINCH into `$COLUMNS`/`$LINES`. Dispositions come from the trap table plus job
  control (`SignalManager::install`); signals ignored when the shell started stay ignored.
- **Interactive setup:** the shell takes `/dev/tty`, waits to be in the foreground,
  puts itself in its own process group, takes the terminal and saves its modes. It
  catches SIGINT, SIGHUP and SIGWINCH, catches and drops SIGQUIT, SIGTERM and SIGTSTP
  (caught rather than ignored so a child forked a moment ago still gets them), and
  ignores SIGTTIN and SIGTTOU (B23). Without a terminal job control stays off and
  `fg`/`bg` say `no job control in this shell.`
- **Children:** `Executor::fork_child` blocks every signal across `fork`; the child joins
  the job's process group, takes the terminal if it's in the foreground, resets
  dispositions and traps (`SignalManager::child_reset`; since the review by zsh's
  entersubsh rules, see Review fixes), forgets the parent's jobs, then unblocks. Command and
  process substitution and here-doc writers reset too. A background job without job
  control ignores SIGINT and SIGQUIT; with it and BG_NICE it runs at nice 5. A lone
  background pipeline and every pipeline stage `exec` their command instead of forking
  again, so `$!` and `kill %1` reach the command itself.
- **Foreground jobs** (only under job control; otherwise the old pid waits): each
  pipeline, external command and `( … )` is a job; `wait_foreground_job` gives it the
  terminal, waits with WUNTRACED and takes the terminal back (B14). A stopped job keeps
  its terminal modes for `fg`, becomes the current job and prints
  `jfsh: suspended  cmd` (status 128 + signal); a stop inside a loop also ends the
  command line. A job killed by Ctrl-C ends the whole command line, as in zsh; one killed
  by another signal prints `jfsh: killed     cmd` (not for SIGPIPE).
- **Job table:** ids start at 1, `%+`/`%-` follow zsh (a job that stops becomes
  current; removing a job promotes the previous one; B41), statuses say `running`,
  `done`, `exit 1`, `terminated`, `suspended (tty input)`, `segmentation fault (core
  dumped)` …, padded as zsh does. `jobs -l` puts each process of a pipeline on its own
  line. Finished background jobs are reported before the prompt and, with NOTIFY (now on
  by default, as BG_NICE is), right away while a line is being typed. Exit statuses of
  finished background processes are kept for `wait $!`.
- **Job specs:** `%N`, `%%`, `%+`, `%`, `%-`, `%string`, `%?string`, with zsh's messages
  (`%3: no such job`, `job not found: x`, `no current job`).
- **Builtins:** `jobs [-lprs]`, `fg`, `bg` (`job already in background`), `wait [pid|job
  …]` (127 and `pid N is not a child of this shell`; a trapped signal ends it with 128 +
  the signal), `disown` (warns about a suspended job), `kill [-s SIG|-n N|-SIG] pid|job`
  (a stopped job also gets SIGCONT) and `kill -l [sig|status …]` (B19 for these).
- **Traps:** `trap`, `trap cmd SIG…`, `trap '' SIG`, `trap - SIG`, `trap SIG…`, `trap -`,
  signal numbers, `0` for EXIT, `--`, `undefined signal: X`; the listing is zsh's
  (`trap -- 'echo hi' INT`, in signal order). Traps run between commands, and right
  after a builtin that raised the signal, with `$?` preserved (B16). `TRAPINT() { … }`
  functions get the signal number as `$1`; one that returns non-zero with `return`
  aborts the command line (see Review fixes); `trap` and `TRAPxxx` replace each other. EXIT runs when the shell exits (all
  of `-c`, scripts, stdin and the REPL), when a `( … )` subshell that set it exits, and
  at the end of a function that set it. DEBUG runs before each command, ZERR after a
  failing one; neither runs inside another trap. LOCAL_TRAPS is decided when the
  function returns, and only the traps the function changed are put back.
- **ZERR, ERR_EXIT, ERR_RETURN** are the executor's (B33): set off by a failing simple
  command, function call, pipeline, `( … )`, `[[ ]]` or `(( ))` (not by `{ }`, if,
  loops or case, whose failing command already did), except in if/while/until
  conditions, `!`, and all but the last pipeline of a `&&`/`||` chain. ZERR and
  ERR_EXIT act once per failure and are off anywhere under such a context; ERR_RETURN
  minds only the command's own place (so a function called from a condition still
  returns) and acts at every level.
- **Exit:** CHECK_JOBS warns `you have suspended jobs.` (or, with
  CHECK_RUNNING_JOBS, `running jobs`) once; exiting again, or after `jobs`, goes ahead.
  With HUP, running jobs left behind get SIGHUP (stopped ones too, with SIGCONT, only
  after a hangup): `jfsh: warning: N jobs SIGHUPed`.
- **Line editor:** Ctrl-C drops the line, or at PS2 the whole command (B24); EOF or a
  hung-up terminal ends the read instead of spinning (B29); the editor polls the signal
  self-pipe so traps run and job notices print while it waits, then redraws.

**Review fixes** (branch jfsh-m6-review): `kill` follows zsh's bin_kill: `-l` takes
exit statuses as WIFSIGNALED/WTERMSIG read them (`kill -l 1000` is 104, `-5` 123, `256`
256), names in any case but `SIG` in upper case (`kill -l sigint` fails), only `-l`
lists (`-L` is a signal name); `-NAME`/`-s NAME` take any case with or without SIG,
`-s 30` and `-L` are unknown signals (upper-cased in the message), `-99` goes to kill(2)
("failed: invalid argument"), `-1x` and `-n INT` are "invalid signal number", `-s` with
nothing is "argument expected", a lone `-` is "signal name expected" before the
targets and skipped after them, targets are zsh's isanum (`' 5'`, `+5` illegal), a pid
that doesn't fit is "no such process" (zsh's atoi could turn it into -1), and the status
is the number of failures. `trap` takes only upper-case names (`trap x sigint` is an
undefined signal), parses its command when it is set ("couldn't parse trap command",
status 1, nothing set; `Trap::prog` keeps the parsed program, so a trap is never parsed
again: a DEBUG trap over 100000 commands 0.12 s → 0.07, zsh 0.14) and lists the parsed
text (`program_text`, zsh's getpermtext: `$'if true\nthen\n\techo a\nfi'`, `'a=b '`)
quoted as zsh's quotedzputs, which `shell_quote` now is for `typeset -p` too (`\''a'\'`);
`trap … ERR` is listed as ERR; in a function only that function's EXIT trap is listed;
CLD is an alias on Linux only. Traps and `return`: a `return` in a signal trap returns
from the function it interrupted with the interrupted builtin's status (`kill`'s 0,
`wait`'s 128 + the signal), or the trap's after an external command (round 4: through
any compound command too), and at the top
ends the script with its status; ZERR's returns with its own; an EXIT trap's gives the
exit status. A TRAPxxx function aborts the line only when it ends with an explicit
non-zero `return` (`TRAPUSR1() { false }` doesn't), and the status is then the
builtin's in a -c string and 1 in a script (the trap's own for SIGINT), the trap's after
an external command or in a subshell (old Left item). TRAPZERR and TRAPDEBUG get zsh's numbers as `$1`
(`SignalTable::zsh_number`: 32 and 33 on macOS). DEBUG sets `$ZSH_DEBUG_CMD` (`list_text`)
and runs after each command under NO_DEBUG_BEFORE_CMD. Children follow zsh's entersubsh
(`ChildKind` Subshell / Stage / Other, `Executor::enter_child`/`exit_child`): `( )`,
`$( )`, `<( )`, `>( )`, `=( )`, background jobs and background pipeline stages put
signal traps and ignored signals back to their defaults (also signals ignored when the
shell started; POSIX_TRAPS keeps `trap ''`, and a SIGQUIT ignored at start is one),
keep TRAPxxx functions, ZERR and DEBUG,
and run an EXIT trap they set (`x=$(trap 'echo e' EXIT)`); a foreground pipeline stage
keeps every trap; a background job without job control lists `trap -- '' INT` and QUIT;
a background job's own failure sets off no ZERR or ERR_EXIT (`false &`; `EF_NOERRCHECK`).
An interactive shell no longer passes on signals it was started with ignored (SIGPIPE
from a Python parent, SIGHUP from nohup), and a script that gets SIGHUP runs its EXIT
trap and exits 1.
Jobs: without MONITOR a finished background job is forgotten as it is reaped (`jobs`
doesn't list it, `wait %1` is "no such job", `wait $!` still has the status; old Left
item); bad job specs give 127 (1 for a missing current job) and are reported in order;
`wait --`; `%?str` isn't a pattern (zsh's haswilds); job texts are zsh's getjobtext
(`( a; b; )`, `if a; then; b; fi`, `{; a; } always {; b; }`, `f () { ... }`, a background
`a && b` is `b`); a notice prints every line before removing finished jobs, so the marks
are the ones jobs had, and `fg %-` prints `-`. Interactive: a foreground job killed by
Ctrl-C or Ctrl-\ runs the INT / QUIT trap and the line goes on (zsh's update_job; an
untrapped Ctrl-\ now ends the line), a TRAPINT that returns non-zero ends it with its
status; a pipeline a signal killed part of is reported a process a line (`jfsh: killed
sh -c … | ` / `jfsh: done       cat`); what a job that finished set with stty lasts
(`stty intr ^X`), with ICANON and ECHO put back before each prompt; the `exit` that only
warned about jobs has status 0; on `exit` a stopped job is left to the kernel's SIGHUP of
an orphaned group, without "SIGHUPed" (zsh's killrunjobs). Performance: each external
command refreshed every special parameter for its environment (`make_envp` now
refreshes only exported ones; `$userdirs` reads the user database): 50 externals 1.44 s
→ 0.20 (zsh 0.08), 2000 `/usr/bin/true &` 51.7 s → 0.99 (zsh 1.15). Tests:
`JobsM6Review.*` and `TrapsM6Review.*` in `tests/jobs_test.cpp`, `InteractiveM6Review.*`
in `tests/interactive_test.cpp`; `SignalTable.ChildrenResetTrapsByKind`, `JobText.*`
and three older tests changed to zsh's behaviour.
Round 2: a `( … )` that is a forked stage of a foreground pipeline is reset as the
subshell it is (`(trap) | cat` lists nothing; `Executor::mStageChild`); an interactive
shell resets SIGHUP ignored at start too (zsh's HUP option stays on); POSIX_TRAPS keeps
only `trap ''` entries, and a SIGQUIT ignored at start is recorded as `trap -- '' QUIT`,
as zsh does; only Ctrl-C owes the newline the REPL prints before the prompt
(`ExecContext::intr_echoed`), so Ctrl-\ and a TRAPINT that ends the line leave no blank
line; `wait` and `wait %N` leave each process's status for one `wait PID` (`wait;
wait $!`, already wrong on main); a TRAPEXIT defined in a function is that function's
EXIT trap, and a TRAPxxx the function's frame hid comes back with its trap (`Trap::prog`
holds the function body); a TRAPUSR1 returning non-zero leaves `kill`'s status in a -c
string and 1 in a script, as zsh; a signal sent from its own trap is handled when the trap
ends rather than after the next command (round 3 reworked how); without
MONITOR `jobs` lists each process of a pipeline; array assignments are written
`x=(a b)` in trap listings and `functions` (was `x=( a b )`, on main too);
`ParamTable::for_each` takes a filter, which `make_envp` uses. Tests:
`TrapsM6Review.ASubshellStageResetsTraps`, `PosixTrapsKeepsOnlyTrapIgnores`,
`AFunctionsTrapexitIsItsExitTrap`, `ASignalFromItsOwnTrapIsHandledWhenTheTrapEnds`,
`ArrayAssignmentsAreWrittenAsZsh`, `JobsM6Review.BareWaitKeepsStatusesForWaitPid`,
`PipelineStagesListedSeparatelyWithoutMonitor`,
`InteractiveM6Review.NoBlankLineAfterQuitOrATrapThatEndsTheLine`, and HUP in
`InteractiveM6Review.SignalsIgnoredAtStartAreNotPassedOn`.
Round 3: the signal mask of round 2 is gone (a program `exec`ed in a trap inherited it);
a signal's running trap now follows zsh's ZSIG_IGNORED model: while it runs, its
disposition stays (`SignalManager::begin_trap`/`end_trap`, so `trap - SIG` takes effect
when the trap ends); the same signal is kept for after it (`Executor::mQueued`) and then runs the trap
again, or with the trap gone acts as the default disposition (`raise_default`) — round 4
corrected which arrivals are dropped and what a subshell forked meanwhile gets. A TRAPxxx that
returns non-zero is an error, as zsh's trapreturn (ERRFLAG_ERROR), except for SIGINT
and SIGQUIT (an interrupt): `ExecContext::trap_failed`; `eval` and `$( … )` then fail
with 1 (a signal that came during `$( … )` is handled there; round 4 made the command
around it stop and gave `eval` zsh's retflag), a sourced file ends just
itself, `read` gives 1 (the trap's status for SIGINT) and stops on a trap's `return`,
a loop keeps its status, a script turns 0 into 1; the explicit-return flag is passed
back by `call_function` instead of a member a nested call overwrote; no EXIT trap runs
inside a trap; a TRAPEXIT's `return N` acts as `return N` in the function; the TRAPxxx
functions follow every trap a frame restores (`pop_frame` reports each with the action
it had, EXIT always), so `trap - EXIT` in a function only hides an outer TRAPEXIT and a
TRAPUSR1 defined under LOCAL_TRAPS goes. Trapping or resetting a signal forgets that it
was ignored at start (zsh's settrap). An interactive shell started with SIGCHLD ignored
keeps its handler. Without job control `<( … )` ignores INT and QUIT. A hung-up shell
leaves a command it waits for at once. `array_words` keeps `<( )`, `>( )`, `=( )` and
`$[ ]`. The DEBUG trap no longer pays sigprocmask: 100000 commands 0.08 s (zsh 0.14).
Executor's bools are packed (round 4: 1 byte of padding left). Tests: `TrapsM6Review.
NoExitTrapRunsInsideATrap`, `AFailingTrapFunctionIsAnErrorWhereverItStrikes`,
`ASignalWhileItsTrapRunsIsHandledAsZsh`, `TrappingASignalForgetsItWasIgnoredAtStart`,
`ProcessSubstitutionIgnoresIntAndQuitWithoutJobControl`, `JobsM6Review.
AHangupEndsAWaitAtOnce`, `InteractiveM6Review.SigchldIgnoredAtStartStillReportsJobs`,
and new cases in `AFunctionsTrapexitIsItsExitTrap` and `ArrayAssignmentsAreWrittenAsZsh`.
Round 4, from zsh 5.9's source (signals.c zhandler/dotrapargs/handletrap/queue_traps,
jobs.c waitforpid/zwaitjob, builtin.c eval, init.c loop): a TRAPxxx's non-zero `return`
sets errflag (ERRFLAG_INT for SIGINT and SIGQUIT, ERRFLAG_ERROR otherwise), retflag,
`breaks = loops` and `lastval = N`; whatever command the trap ran inside then sets $?
after it. jfsh now keeps the trap's status (`ExecContext::trap_status`) through every
enclosing `{ }`, if, case, loop, function and `always` (zsh 7 where jfsh gave 0 or 1);
a builtin's own status comes after the trap's only when the trap ran inside it (`kill`
sent the shell the signal, `read` handled it, `wait` was cut short:
`ExecContext::signal_in_builtin`), otherwise an arrival between commands keeps N; SIGQUIT
is an interrupt as SIGINT is (`TRAPQUIT() { return 5 }` gives 5). A failed TRAPxxx during
a command's expansion (`echo a $(kill -USR1 $$) b`, `$(( ))`, backquotes, externals)
skips the command with status 1. `trap_failed`/`trap_status` are cleared wherever
`aborting` is (TrapErrorScope, `always`, sched, zle widgets, the REPL, `source`), and
`eval` and `read` test them together with `aborting`. `eval` keeps the trap's retflag:
the enclosing function returns 1, at a script's top only the line ends
(`ExecContext::return_line`), as zsh's loop() goes on; a `TRY_BLOCK_ERROR=0` doesn't
clear that retflag either. Under ERR_EXIT a trap's `return N` exits with N (zsh's
execlist checks the trap's own commands). A function called from an EXIT trap runs no
EXIT trap of its own. An `exit` in a signal trap run from a script's EXIT trap lets the
EXIT trap finish. `>( … )` ignores INT and QUIT without job control, as `<( … )`.
Signals follow zsh's queue: arrivals are counted, not merged (`SignalCounts`), and each
runs the trap in turn; while a signal's trap runs, a new arrival waits for it to end,
unless it comes while the trap waits for a child (an external command, `$( … )`, a
builtin's process substitution, a `wait` that waited), where zsh's trap queue drains
and ZSIG_IGNORED drops it (`Executor::drop_trap_signals`; the arrivals queued with the
one that started the trap, `mBacklog`, are dropped there too). A subshell forked during
a command trap has the signal blocked, not `trap ''` (a TRAPxxx's subshell neither), and
its children keep the block. `raise_default` no longer kills an interactive shell:
SIGINT (with job control or interactive) and SIGHUP whose trap was reset in their own
trap act as untrapped (`Executor::untrapped_signal`): SIGINT ends the trap and the line
with $? 1 (a trap that ended in an error or interrupt leaves 1, zsh's traperr), SIGHUP
is queued and then exits with 1, zsh's zexit(SIGHUP) status, for an interactive shell
too (was 129). A trap run at the prompt that ends the line doesn't reach the next line.
Ctrl-C killing a job inside the INT trap lets the trap go on without a newline. Header
layout follows E2/E3 (StringDepth with PipeLast, end_string and run_trap_command
protected). Tests: `TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC` (36 cases from
`zsh -f -c`), `InteractiveM6Review.AResetIntOrHupInItsOwnTrapIsTheShellsOwn`,
`InteractiveM6Review.CtrlCInsideTheIntTrapLetsItFinish`.

Round 5: the trap-failure state a failed TRAPxxx leaves (`return_line`, `trap_failed`,
`trap_status`) is cleared with `aborting` where a string ends, before the EXIT trap and
in `eval`'s error branch (`ExecContext::end_trap_abort`), so an error in an `eval` the
EXIT trap runs ends just the eval (a script prints `ev 1`, status 1); a -c string that
an error or interrupt ended runs no EXIT trap, as zsh's errflag (`${x?}` still runs it).
A failed TRAPxxx inside `$( … )` gives zsh's statuses: the command word's 1, an
assignment's (or backquote's) 1, or 2 for SIGINT and SIGQUIT (`x=$(kill -INT $$)`),
and `(( $(…) ))` 2. A trap's
plain `return` there ends the line at the top (status 3) and, in a function, lets the
command run and the function return its status. A trap set inside a subshell a trap
forked runs (the parent's running-trap marks, queue and backlog are reset in the
child); the signal stays blocked there only when the shell sent it to itself, and a
pipeline stage keeps the marks for the `( … )` it runs. While such a subshell waits for
a child the kept signals come through (`SignalManager::let_kept_through`, zsh's
sigsuspend), so it dies of a default one while its children keep the block. A Command
or Function trap unblocks its signal (`SignalManager::unblock`). `SignalCounts` keeps counts only. An
untrapped `kill -INT $$` ends the line with 130 and owes no newline. SIGHUP during a
foreground job exits at once with 1 and SIGHUPs the job (was after the job ended). The
DEBUG trap runs with ERR_EXIT off, a TRAPDEBUG or TRAPZERR that returns N aborts with N,
and a DEBUG trap that sets ERR_EXIT skips the next command (zsh's donedebug). An `exit`
in a function the EXIT trap calls lets the trap finish. A trap that fails at the prompt
ends its line with a newline. Hang guards: ctest runs with a 120 s per-test and 300 s
overall timeout and stdin /dev/null, `Rig::finish` and `run_binary` have deadlines, and
the tests' `popen`s read /dev/null. Tests: 20 more rows in
`TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC`,
`TrapsM6Review.AnEvalErrorInTheExitTrapAfterATrapFailure`,
`InteractiveM6Review.KillIntToTheShellGives130`,
`InteractiveM6Review.AFailedTrapAtThePromptEndsItsLine`,
`InteractiveM6Review.HangupDuringAForegroundJobExitsAtOnce`.

Round 6, from zsh 5.9's source: a substitution keeps its own status (zsh's cmdoutval);
the 1 or 2 of a failed TRAPxxx is an assignment's (`lastval = errflag ? errflag :
cmdoutval`). So, after a failed TRAPxxx in a word: typeset, local, export and readonly
don't run; case gives 0 (execcase doesn't check errflag; a script still turns that 0
into 1); `(( ))` gives 2, and since
execarith clears the error but not the trap's retflag, the enclosing function returns
2 and at the top the EXIT trap still runs. (Round 7 corrects typeset's status and
`[[ ]]`, below.) A trap's plain `return` while a for or case word is expanded in a
function makes the function return 0 without running the command; `[[ ]]` and `(( ))` run and the function returns their status, as a simple
command does; a function called with such a word doesn't run (doshfunc clears retflag),
and the caller goes on with the substitution's status. A forked child that an error
ended (`$((1/0))`, `${x?}`) runs no EXIT trap of its own, in `$( )`, `<( )`, pipeline
stages and `( )` (errflag is still set in its dotrapargs). An `exit` in a function the
EXIT trap runs acts as `return` from that function with $? 0, and the shell exits with
its status (zexit while the shell is exiting). An `exit` in a signal trap run from the
EXIT trap ends the EXIT trap when a -c string ran off its end, as zsh's. `${x?}` in a
function runs no global EXIT trap (zsh exits from there). A trap's `return` at the
prompt ends there (`Executor::end_prompt_trap`): $? is its status, the next line runs,
and its output ends with a newline; in a typed line it ends the line with the status of
the builtin it ran in (`kill`'s 0). On SIGHUP during a foreground job the terminal stays
the job's, so the hangup reaches it under NO_HUP too, and a job started in a function
(zsh's STAT_NOPRINT, pline_level) is left to that hangup and not counted.
`let_kept_through` reads a cached `mHaveKept`. Tests: 24 rows under `// Round 6.` in
`TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC` (renamed from Round4…),
`InteractiveM6Review.ATrapReturnAtThePromptEndsThere`,
`InteractiveM6Review.ATrapReturnInALineKeepsTheBuiltinsStatus`.

Round 7: a child forked inside the EXIT trap (`x=$(g)`, `g &`, `( g )`) exits with the
status of an `exit` in a function there, as zsh's _realexit uses exit_val with
exit_pending (`mExitFromTrap` is reset in `enter_child` and used by `exit_child`). After
a -c string ran off its end, an `exit` in a function a signal trap runs inside the EXIT
trap ends the EXIT trap once that trap is done (`mSigTrapInExit`, `mExitInSigTrap`). A
substitution a failed TRAPxxx ended expands to nothing, and `[[ ]]` gives the test's own
status with it (`[[ -n $(kill -USR1 $$) ]]` 1, `[[ -z … ]]` 0; for -eq … -ge see
Round 8). typeset, local, export
and readonly give 0 after such a failure. A child whose last command is an `always`
block that ended in an error still runs its EXIT trap (zsh runs that command in exec
mode with errflag cleared); with more code after the block it doesn't
(`mTryEndedChild`). A trap's `return` in a repeat, select or `for (( ))` word in a
function makes the function return 0: repeat and `for (( ))` don't run, select shows
its menu first, as zsh's. Tests: 23 rows under `// Round 7.` in
`TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC`.

Round 8: once an `exit` in a signal trap's function has ended the EXIT trap (a -c string
that ran off its end), the functions around that signal trap no longer turn it back
into a return (`mExitEndsExitTrap`, cleared by run_exit_trap), so `f` calling `kill
-USR1 $$` from the EXIT trap gives zsh's `hi ex u`, status 5, also from TRAPEXIT and
through two functions. After a failed TRAPxxx, `[[ ]]`'s -eq … -ge compare 0 with 0, as
zsh's matheval gives 0 for every operand while errflag is set (math.c): `-eq` 0, `-ne`
1. Tests: 10 rows under `// Round 8.` in
`TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC`.

**Left**
- Done elsewhere: POSIX_TRAPS and TRAPS_ASYNC (M12's review); the editor re-laying out on
  SIGWINCH (M9, B27).
  Planned elsewhere: `suspend`, `time`/JOB_TIMED and `$ZSH_SUBSHELL` (M17).
  (POSIX_JOBS, AUTO_CONTINUE, AUTO_RESUME and the rest of a suspended loop becoming a
  job of its own: M19b.  The CHLD trap no longer runs for the stages of a foreground
  pipeline, `trap … CHLD; (sleep 0.3; echo a) | cat`, as zsh's: checked in M19b.)
- zsh/parameter's `$jobstates`, `$jobtexts`, `$jobdirs` are missing (zsh autoloads them).
  Reason: module work (M10/M11), and jobs don't record their directory yet.
- `jobs -Z name` (rename the shell process) is a bad option. Reason: needs rewriting
  argv in place, which is platform-specific and unrelated to jobs.
- Without MONITOR, `! a | b &` (a sublist run in a subshell) is listed on one line; zsh
  lists its pipeline's processes. Reason: that job has a single process (the subshell).
- (In a subshell zsh finds the parent's jobs, `jobs` lists them and `kill %1` signals
  nothing: M19b's copy of the table, zsh's oldjobtab.)
- Several jobs reaped together are reported in job order; zsh reports them as it reaps
  them. Reason: deliberate; zsh's order depends on timing.
- A trap's commands overwrite `$pipestatus` in zsh (`trap 'echo int' INT; sleep 5 |
  cat` + Ctrl-C leaves it `0`); jfsh keeps the pipeline's. Reason: deliberate, the
  pipeline's statuses are the useful ones and `$?` agrees with them.
- A WINCH trap for `kill -WINCH $$` runs at once in jfsh, later in zsh. Reason: a zsh
  quirk of when it handles SIGWINCH; not worth copying.
- A trap that keeps raising its own signal (or two traps raising each other's) loops
  for ever in zsh; jfsh handles 32 in a row and then lets the next command run.
  Reason: deliberate, bounds the recursion.
- After `fg` of a job stopped with echo off, zsh still echoes `^C`; jfsh restores the
  job's modes as saved. Reason: unclear zsh rule for when it saves a job's tty modes.
- `trap 'echo (' INT` is a parse error in jfsh; zsh parses `echo (` and fails at run time
  with "bad pattern". Reason: the parser's handling of a lone `(` (M3/M4).
- An exported special keeps updating in the environment (`export SECONDS`); zsh's
  environment copy changes only on assignment. Reason: parameters (M3/M17), as on main.
- zsh 5.9's entersubsh loop stops before the last signal (SIGUSR2 on macOS), so a trap
  on it survives into subshells (`trap 'echo x' USR2; (trap)` lists it). Reason:
  deliberate, a zsh bug; jfsh resets it as any other.
- `TRAPEXIT() { return 3 }` at the top gives zsh -c status 3 (a script 0); jfsh 0.
  Reason: a -c-only quirk of zsh's exit path.
- A TRAPUSR1 that returns 5 while `$(kill -USR1 $$; exit 3)` is expanded in a function
  (`: $(…)`, `. ./s $(…)`) makes zsh exit with 3 or 1 (it varies between runs); jfsh
  always 1. Found in M12's review, as on main.
- (select's `$REPLY` at EOF and its buffered input, a function's EXIT trap after its
  frame, and autoloaded TRAPxxx functions: done in the follow-ups to M12's review;
  `trap "return 3" USR1` in a sourced file already gave zsh's 0.)
- In a function, `${x?}` runs the function's own EXIT trap in zsh (other errors don't);
  jfsh doesn't. (Neither runs the shell's.) Reason: zsh's hard-error flag escapes its
  "no trap after an error" check; a distinction jfsh's error flags don't make.
- `x=$(…) &` is a parse error in zsh; jfsh runs it. Reason: the parser (M2).
- `x=( $(case a in a) echo hi;; esac) )` doesn't parse in jfsh. Reason: the lexer's
  `$(` scan (M3).
- A failed TRAPxxx in a redirection word's `$( … )` (`cat < $(kill -USR1 $$)`) leaves
  zsh's status at the trap's N; jfsh gives 1 as for an argument word. Reason: jfsh
  expands redirection and argument words together.
- A here-document whose `$( … )` sets off a failed TRAPUSR1 exits 3 in a zsh script
  (the trap's status), 1 in jfsh. Reason: zsh expands here-documents in the forked
  command, after the point where jfsh fails the command.
- A plain `return` (status 0) in a trap run at the prompt leaves $? 1 in zsh; jfsh 0
  (`return 3` gives 3 in both). Reason: zsh's bin_return gives lastval, 0 there, so
  the 1 comes from zle's handling of a retflag while it reads; not found in its source.
- A failed TRAPxxx in `typeset x=$(kill -USR1 $$; exit 7)` gives jfsh 0; zsh sometimes
  gives 7 (a script 7 rather than 1). Only a child that does an immediate `exit N` can
  give N in zsh (`false`, `(exit 6)`, `sh -c "exit 6"` all give 0). Reason: zsh's
  status there depends on whether that child has exited when the trap runs; jfsh
  always waits first.
- An `always` block's marker for a child's EXIT trap (`mTryEndedChild`) can outlive the
  block: when `eval` or `source` clears the error in between, with `{…} always {…} ||
  echo x` (or `&&`) as the child's last command, or with an always block ending a
  function body that is the subshell's last command, jfsh prints the child's EXIT trap
  output (`e`) and zsh doesn't (also on main). Reason: zsh clears errflag only for the
  command it runs in exec mode as the child's last (exec.c), which jfsh approximates
  without tracking that exec mode.
- A subshell inside the EXIT trap runs its own EXIT trap when it ends by itself; zsh
  doesn't: `trap 'echo t; ( trap "echo ie" EXIT; echo more); echo after $?' EXIT; true`
  gives zsh `t more after 0` (also on main). So `x=$(trap "echo ie" EXIT; g)`, with g
  doing `exit 4`, now captures `ie` too. Reason: zsh's child keeps the parent's
  exiting state (exit_pending, in_exit_trap), under which its dotrapargs runs no EXIT
  trap; jfsh resets the child's EXIT trap state in enter_child.
- A failed TRAPxxx in the words of for, repeat, select or `for (( ))` at the top of a
  -c string gives jfsh 0, zsh 1 (execfor and the others return 1 when errflag is set);
  `for ((i=$(kill -USR1 $$; echo 0); …))` also prints "bad math expression" in jfsh,
  nothing in zsh. Reason: those loops check the expansion's error, not errflag; left
  to keep round 8 narrow.
- `wait` inside a trap with two jobs, where the trap's signal arrives: zsh returns 0
  (a SIGCHLD that comes later replaces its last_signal), jfsh 158. Reason: depends on
  zsh's signal timing.
- `kill -CHLD $$` runs a CHLD trap in jfsh; zsh runs it only when a child is reaped.
  Reason: jfsh reaps children in several places and runs the trap per arrival.
- In a loop, Ctrl-\ killing a job prints `jfsh: quit` and Ctrl-C a newline; zsh prints
  neither there. Reason: cosmetic, zsh's printjob rule for jobs in loops.
- A Ctrl-C that kills a job inside a loop is followed by a newline in jfsh; zsh prints
  none there (only after a job that ends the line), so the next output follows `^C`.
  Reason: cosmetic, and zsh's rule for it (printjob) is unclear; main does the same.
- A Ctrl-C while lines are typed ahead and not yet read drops them (also on main).
  Reason: the line editor's terminal-mode switches (M9).

### M7. Builtins [builtin/*]

**Done.** The builtins are in `src/builtins/` by group: `vars.cpp` (typeset and its
variants, unset), `setopt.cpp` (set, setopt, unsetopt, emulate, shift), `dirs.cpp`,
`print.cpp` (echo, print, printf), `read.cpp`, `eval.cpp` (`.`, source, eval, exit,
return, autoload, functions), `lookup.cpp` (whence, which, type, command -v, builtin,
hash, rehash, alias, unalias), `limits.cpp` (ulimit, umask, times), `hist.cpp` (fc,
history, r), with shared helpers (option parsing, zsh-style quoting) in `util.cpp`. The
ones that call the executor are compiled into `jfsh_exec`. Tests: `tests/builtins_test.cpp`;
expected output is from zsh 5.9 (`zsh -f -c`, `zsh -f -i`).
- **Options:** the option table is regenerated from zsh 5.9 itself: every option zsh
  has (185), with each emulation's defaults, which ones a plain `emulate` resets and
  which are special. Single letters follow zsh (`set -e`, `$-` = `569X…`) or, with
  SH_OPTION_LETTERS, ksh. `set` handles `-o`/`+o` (both listings), `--`, `-`, `-s`,
  `-A`/`+A` and lists parameters; `setopt`/`unsetopt` take names with `no`, `_` and any
  case, `-m` patterns and letters, and list what differs from the defaults (all options
  under KSH_OPTION_PRINT). Invocation options (`interactive`, `shinstdin`, …) can't be
  changed. `emulate [-LR] mode [-c cmd]`. ERR_EXIT, ERR_RETURN, NO_UNSET, XTRACE and the
  rest are now reachable from scripts.
- **Errors abort:** an expansion error (`${x?}`, NO_UNSET, `$((1/0))`) or an assignment
  to a readonly parameter ends the command line, so a non-interactive shell exits, as
  zsh's errflag does.
- **Variables:** `typeset -p`/`-m`/`+`, the bare listings (`typeset -i`, `export`,
  `export -p`, `readonly -p`), `-f`, `-U`, with `-u`/`-l`/`-U` kept in force by later
  assignments; `float` is `typeset -E` as in zsh. `unset [-fmv]`, `name[i]`/`name[key]`,
  locals that stay local when unset, `unset -f TRAPxxx` removing the trap.
- **Sourcing:** `.` searches `$PATH`, `source` the current directory first; arguments
  become the positional parameters meanwhile, `$0` is the file, `return` ends the file,
  127 when it isn't found. Scripts and sourced files are parsed a line at a time
  (`Parser::parse_line`), so aliases defined on one line apply on the next; `-c` and
  `eval` parse the whole text first, as zsh does.
- **Precommand modifiers** are handled by `exec_simple`: `builtin`, `command [-pvV]`
  (bypasses functions and builtins), `exec [-cl] [-a name]` (replaces the shell;
  alone, keeps its redirections), `noglob`, `-`, `nocorrect`.
- **Aliases** (`include/jfsh/core/alias_table.h`): regular, global (`-g`) and suffix
  (`-s`) aliases expanded by the parser in command position (after assignments, and
  after an alias whose text ends in a blank), global ones anywhere; the alias text is
  pushed onto the lexer's input (`LexInput`) and each token remembers the aliases it came
  from, so `alias ls='ls -l'` and `a=b b=a` don't recurse. Reserved words can be aliased.
  `alias` lists (`-L`, `-m`, `-g`, `-s`), `unalias [-ams]`.
- **Directories:** `cd`/`chdir` with `-`, `±N`, `old new`, CDPATH, CDABLE_VARS, `-L`/`-P`
  (logical `$PWD` by default), CHASE_LINKS/CHASE_DOTS, errors as zsh words them, and the
  `chpwd` function; `pushd`/`popd` (`±N`, PUSHD_MINUS, PUSHD_SILENT, PUSHD_TO_HOME,
  PUSHD_IGNORE_DUPS, AUTO_PUSHD), `dirs [-clpv]`, `$dirstack`, `~N`/`~+N`/`~-N`, `pwd
  [-rLP]`. Like zsh, they print the stack or new directory only when interactive (B20).
- **Output:** `echo` interprets escapes unless `-E` or BSD_ECHO; `print` has `-r -R -n
  -l -N -c -C -a -o -O -i -m -u -v -f -x -X -D -P -s`; `printf` has zsh's conversions
  (`%b %q %c %s %d %i %o %u %x %X %e %E %f %g %G`; zsh 5.9 has no `%a`, and `%n` is
  left), flags, `*` widths, `%N$`, arithmetic
  arguments, `'c` character codes, `\c`, reuse of the format and `-v`.
- **read:** `-r -A -k N -q -s -d delim -t secs -u fd -e -E` and `name?prompt`; `$REPLY`
  is trimmed like any other name, as in zsh.
- **Lookup:** `whence [-vcwpafmsS]`, `type`, `which`, `command -v/-V` with zsh's wording,
  `hash [-fLmrv] [name[=path]]` and `rehash` on the executor's command hash.
- **Functions:** `functions [-mu+]` and `whence -f`/`which` print definitions as zsh does
  (`function_text` in `src/parser/text.cpp`, the multi-line decompiler); `trap` lists
  TRAPxxx functions; `autoload [-UXtkz] [+X] name|/path/name` loads zsh-style (the file is the
  body) or ksh-style (the file defines the function) from `$fpath` on first call.
- **History:** `fc -l [-nrdfiD]`, `fc -s`/`-e -`/`r` with `old=new`, `fc -e editor`,
  `fc -W/-R/-A`; `history` is `fc -l`. Event numbers, `-N` offsets and prefixes.
- **Limits:** `ulimit [-HSa] -tfdscmunlvxiqerN [value]` with zsh's labels, `umask [-S]`
  octal or symbolic, `times` from `getrusage`.
- **Control:** `exit`/`return` take arithmetic expressions and reject extra arguments.
- **Stubs** that needed later milestones are gone: `bindkey`, `zle`, `vared` (M9), `zpty`
  (B21), `zmodload` (M10); `compinit` is a function, as in zsh. The options still
  missing (see Left) are bad options or say "not implemented" (`read -n`, `fc -p`,
  `hash -d`).

**Review fixes** (branch jfsh-m7-review), against zsh 5.9 (about 950 probes, `-c` and
script, plus pty runs): listings quote as zsh's quotedzputs (`shell_quote`): a value
with an unprintable character is `$'…'` with zsh's `\C-[`, `\M-\C-@`, `\u…` forms, an
empty array is `(  )`. typeset: `-p` lines are printparamnode's (`export -r x=5`,
`typeset -g` for a global from a function, attributes in zsh's order, `-x` shown only
on a local or an array), unset parameters and read-only-by-design specials are left
out, `-p1` puts elements on lines of their own and `-p N` takes its number, `typeset
x` on an existing parameter of this scope prints `x=…`, `-m` without `-p` prints
`name=value` and with attributes sets them, `-u`/`-l` cancel, a type change starts a
fresh parameter (`typeset -a x` after `x=1` is `(  )`, `+a` makes an empty scalar),
`+r` takes read-only away, `x+=` is "not valid in this context: x+", `-t`/`-k`/`-z`
are accepted, a failed `typeset -A h=(a)` ends the line with typeset's 0; `export -n`
is a bad option. unset: "not enough arguments"; a bad name or a read-only parameter
ends the line (zsh's zerrnam/zerr). set: a bad option or name ends the line after
trying the others; NO_EXEC (`set -n`, `unsetopt exec`) skips the rest, and can't be set
interactively; HASH_DIRS defaults to INTERACTIVE (main.cpp). echo/print/printf
escapes are zsh's getkeystring for each caller (`ESC_ECHO`, `ESC_PRINT` with `\E`,
`\M-`, `\C-` and dropped unknown backslashes, `ESC_PRINTF_FMT`, `ESC_PRINTF_ARG` where
`\101` stays); `-e` beats `-E`/`-r`/BSD_ECHO, `echo -` drops the `-`, print's `\c` drops
the words after it, `print -p` "no coprocess", `-u` "bad file number", `-C` errors,
`-v` checks the name (ending the line), `-lv` keeps the last newline, `-x 0` is an
error, `-aC` pads every column but the last, `-c` without $COLUMNS is one column.
printf: `%q` is zsh's quotestring (`=`/`~` only first, `$'\n'`, `$'\200'`), `%c` of
nothing is a NUL, `%s` widths count characters, `%N$` out of range and `%0$`, one
size modifier (`%lld`, `%a` are invalid), the message names the directive (`%5`),
an arithmetic error has no `printf:`. read: words are split as bin_read's loops
(`a,b,,` gives `( a b '' '' )`, an empty line `( '' )`, trailing escaped blanks are
dropped), `-A` takes one name, `-k`/`-q` keep the terminal's echo (setcbreak), "not
interactive and can't open terminal" is bare. cd/pushd/popd: a word with letters
other than `qsLP` is a directory (`cd -x`), `pushd` with an empty stack goes home,
`$dirstack` can be assigned, chpwd and `chpwd_functions` run after every change but
`-q` (`run_hook`), DIRSTACKSIZE, POSIX_CD/CDSILENT printing, PUSHD_IGNORE_DUPS as
cd_new_pwd; `pwd x` "too many arguments". eval drops a first `--`, and its `return`
at the top ends the script or the sourced file (`end_string`); `.` reads any file but a
directory found by search (fifos, /dev/null; a path may name a directory). autoload
keeps its `UtTkz` flags for the `builtin autoload -X…` stub, `-X` in a function loads
it and runs it with its arguments, `+X` loads now, `-X` elsewhere is "bad autoload";
`functions -x N`. whence: zsh's reserved words (typeset family, `end`; not `in`,
`always`), `-m` by table, `-s` always shows `->`, `-vf` the definition alone, `$PATH`
duplicates kept, no arguments 1; `command -x` runs `-x`, `command exec` runs a command
named exec (unless POSIX_BUILTINS). alias: `-L a=b` looks up, `=x` "bad assignment",
"illegal combination of options", suffix aliases only with `-s`. ulimit: resources in
RLIMIT order with `-m` dropped where it is `-v` (macOS), `-N n`, no `soft`, "no limits
allowed with -a", each shown once after the ones set. umask is bin_umask (`0222`,
zsh's messages, one argument). `times x`, `shift --`. fc names `fc` in its messages
(also for `history` and `r`), "no such event: N" for numbers, "too many arguments",
`-m pattern`, `-W`/`-A` write nothing without $SAVEHIST, and without history (`-c`)
"no such event: 1". Carried over from M6: after a failed TRAPxxx in `[[ ]]`, `&&` and
`||` go on (evalcond has no errflag check) with the words after it taken as written
(`pattern_as_written`; `[[ … || $x == '$x' ]]` is true). Performance was already on a
par (typeset -p of 50000 parameters 0.08 s vs zsh 0.04, `print -l {1..1000000}` 0.17
vs 0.18, a 10000-line read loop 0.09 vs 0.10). Tests: `BuiltinsM7Review.BuiltinsAsZshC`
(87 rows from `zsh -f -c`), `InteractiveM7Review.ReadKAndQEchoWhatIsTyped`,
`InteractiveM7Review.FcMessagesAndMatching`,
`InteractiveM7Review.PushdAloneWithAnEmptyStackGoesHome`, 9 rows under `// M7 review`
in `TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC`; tests updated to zsh's
output: `Alias.ListingAndUnalias`, `Umask.OctalAndSymbolic`, `Autoload.LoadsFromFpath`,
`History.ListsAndReruns`, `HistoryFile.FcWriteAndAppend`. Code close to zsh's
(getkeystring, quotestring, quotedzputs, bin_read, bin_umask, bin_ulimit) is in
`print.cpp`, `util.cpp`, `read.cpp` and `limits.cpp`.

Round 2: after a failed TRAPxxx a `[[ ]]` pattern with a glob operator matches
nothing, as zsh's patmatch stops at errflag (`[[ … || ab == a* ]]` is 1, `!=` 0); only
a plain string compares equal. `whence -S` follows the links a step at a time as
zsh's print_if_link / xsymlinks (`P/b/m -> P/b/l -> /bin/ls`; a file that is no link
gets nothing), `-s` adds the real path. `autoload -X dir` loads the function from
`dir`, two arguments are "-X: too many arguments" (status 1, the line goes on), and
the function is the innermost one (not an `eval`). `set -o nosuch -o` and `-A`
listings end the line too, `set +o … -o` lists the `set +o` form and `set +A` the
names. `print -cv` keeps the last newline; `command -` and `command nocorrect` are
command names. `unset -m` with no match is 1. `read -e`/`-E` echo each word taken.
Without history, fc's messages are zsh -c's ("current history line would recurse
endlessly, aborted", "event not found: x", "no events in that range"). A script (not a
-c string) that an error ended with status 0 exits 1, as zsh's main loop
(`exec_string`). `autoload_flags` entries go with their function. Tests: 20 more rows
in `BuiltinsM7Review.BuiltinsAsZshC` (107), `BuiltinsM7Review.AFatalErrorEndsAScriptWithOne`,
8 rows under `// M7 review round 2` in `TrapsM6Review.TrapFailuresQueueingAndExitTrapsAsZshC`.

Round 3: `ExecContext::autoloads` is one table, name → flags (no second table to keep
in step), and `autoload` merges flags as bin_functions (`(flags | on) & ~off`, `-z`
and `-k` clearing each other, both together "invalid option(s)"): `autoload -U g;
autoload g` stays `-XU`. A failed `autoload -X` leaves the function undefined. A script
read from standard input gets the script rule (main.cpp runs it by line), so a fatal
error leaving status 0 exits 1 there too. fc resolves events as fcgetcomm (a
negative number counts from the current line, down to 0; `-0` is text) and reports an
empty range as fclist: `no such event: N` when both ends are N, else `no events in that
range`. `nocorrect` is taken only as the first word; `unset -m` on a read-only
parameter ends the line with status 0. Tests: 9 more rows in
`BuiltinsM7Review.BuiltinsAsZshC` (116), `BuiltinsM7Review.StdinScriptEndedByAnErrorExitsOne`.

Round 4: `nocorrect` is a reserved word the parser takes before the command word, any
number of times and among the assignments (zsh's par_simple: `nocorrect nocorrect echo
hi`, `nocorrect x=1`); the executor no longer looks for it. `fc -m` that matches
nothing is "no matching events found", listed or run. An autoloaded file is parsed with
aliases unless `-U`, and in ksh style with `-k` or KSH_AUTOLOAD without `-z`
(`load_autoload`). `unfunction -m`/`unset -fm` take autoload-only names too and are 1
when nothing matched; a disabled function isn't listed or found by `functions`;
`functions -u`/`-U` (and `typeset -fu`/`-fU`) are autoload with `-U`, `-k`, `-z`; an
autoload named by path shows its directory in the stub (`builtin autoload -XU /d`). A
script read from standard input is read unbuffered a line at a time, as zsh's
shingetline (a file a block at a time with the rest given back by lseek, a pipe a byte
at a time), so `read`, `cat` and `exec <f` in it get the next lines; $LINENO counts on
across chunks and a top-level `return` ends it (`Executor::take_top_return`). A
100000-line script: from a file 0.19 s (0.20 before), from a pipe 0.42 s (zsh 0.42; was
0.14 with stdio's read-ahead). Tests: 18 more rows in `BuiltinsM7Review.BuiltinsAsZshC`
(134), `BuiltinsM7Review.StdinScriptIsReadALineAtATime`, two `fc -m` checks in
`InteractiveM7Review.FcMessagesAndMatching`.

Round 5 (reworked in round 6): a `nocorrect` with no command after it was made a null
command, and a ksh-style autoload file was run in the call; round 6 replaced both.

Round 6: a bare `nocorrect` follows zsh's grammar (parse.c). par_simple returns "null":
no code and no error (`Parser::mNull`); the pipeline drops it (after `|` it is an
error); a sublist drops it, but after `!` keeps an empty command negated (`! nocorrect`
is 1, shown as `!`); `a && <null>` and `a || <null>` are `a`; the list stops there,
its separator left for the construct around: the if, elif, while and until conditions
and an `always` block (zsh's par_subsh) skip it (`if nocorrect; then`, `{ … } always {
nocorrect; }`), a body, the first block of a `{ … } always`, a brace group or the top
level don't (`{ nocorrect; }`, `nocorrect; echo a` are parse errors), a line of a
script or of standard input (zsh's par_event) never takes one (interactive lines do,
see Left), and a short function body must be a command. $? is left as
it was (`false; nocorrect` is 1). A ksh-style autoload file (`-k`, KSH_AUTOLOAD
without `-z`, or a file that only defines the function) is loaded as the function's
body (`CompiledProgram::run_after`, zsh's EF_RUN); `call_function` runs it and then, in
the same frame (locals, `$0`, traps, `return`), the function it defined, unless the
file returned or the line is ending; a file that didn't define it prints "NAME:
function not defined by file" (not after an error, nor once ERR_EXIT has left) and
leaves the autoload, status 1, as zsh's execautofn. `functions` shows such a body
with its `name "$@"` line. Neither autoload path touches `$0`'s script name any more
(xtrace shows `+g:1>`). Tests (with round 7's always block): 30 more rows in
`BuiltinsM7Review.BuiltinsAsZshC` (178);
`InteractiveM6Review.TrappedCtrlCRunsTheTrapAndTheLineGoesOn` waits longer for its
trap.

**Left**
- (`exec` of a builtin or a function, and `noglob` after `exec`, came in the
  follow-ups to M12's review.)  `- noglob echo a*` and `x=noglob; exec $x echo a*`
  still glob, where zsh doesn't: the precommand words are read before expansion.
- Done elsewhere: `f() {}` and `< <(cmd)` (M14); `bindkey`/`zle`/`vared` (M9); `fc -p/-P`
  and the default aliases `run-help` and `which-command` (M9's review).
  Planned elsewhere (M17): `typeset -Z/-L/-R` padding and `-t` (and `functions -t/-T`);
  `autoload -w`; `read -z -c -l -n -p`; `print -z`; `hash -d`; a forked stage's
  HASH_CMDS. (zsh's message prefixes came in the follow-ups to M12's review.)
  (Coprocesses, `print -p` and `coproc` in a function, came in M19a.)
  (Special-builtin errors under POSIX_BUILTINS, `emulate -l`, `emulate nosuch`, its `-c`
  messages and sticky emulation came in M12's review.)
- `typeset -u`/`-l` fold the value when it is assigned; zsh keeps it as given and
  folds it when read, so only `typeset -p` shows the difference. Reason: needs a
  raw-value path through `Param` (core/params).
- Tied parameters list as two (`typeset FOO=a:b`, `typeset -a foo=…`); zsh shows
  `typeset -T FOO foo=( … )` and `export -T PATH path`. Reason: `Param` keeps no name
  of its tied peer.
- zsh's integer specials have base 10 (`typeset -i10 SECONDS`, `integer 10 readonly
  '#'`); jfsh's have none. Reason: the specials' setup (M17), not typeset.
- The parameter set differs from `zsh -f`: no `0`, `*`, `@` entries (so `set -A` and
  `typeset -p 0` list them in zsh), and jfsh has `$aliases`, `$dirstack`, `_` and
  others loaded; `$pipestatus` starts as `( 0 )`, zsh's empty. Reason: parameter
  setup (M3/M17).
- A key like `h[$'k\n']=v` is stored as written by zsh (`['$'\''k\n'\']`); jfsh
  expands it. Reason: subscript expansion in assignments (M3).
- `ulimit -H -n 100; ulimit -n 200` succeeds in zsh, which keeps a hard limit it set
  for the shell's children only; jfsh applies it at once. Reason: deliberate, zsh's
  deferred limits aren't worth copying.
- `exec -x` says "bad option: -x"; zsh "exec requires a command to execute".
  Reason: cosmetic, exec's option parsing in exec_simple.
- U+2028 and a few other characters zsh's own tables call unprintable are shown as
  they are. Reason: jfsh asks iswprint.
- `trap 'echo (' INT`-style lone `(` (`. ./f` with `syntax ( error`) is a parse
  error; zsh reports a bad pattern at run time. Reason: the parser (M3/M4).
- `alias for=echo; for x` parses as a `for` loop in jfsh. Reason: the parser.
- A TRAPINT that returns non-zero inside `[[ -n $(kill -INT $$) ]]` ends the line with
  1 in zsh, 0 in jfsh (also on main). Reason: an interrupt, not a TRAPxxx failure;
  zsh's ERRFLAG_INT status path, left with M6's.
- `whence -m 'ec*'` lists zsh's autoloadable module builtins (`echotc`); jfsh lists
  loaded builtins only. Reason: module builtins aren't known before loading (M10).
- At the top of a script file zsh's `autoload -X` is a non-fatal "invalid option(s)"
  (a -c string: the fatal "bad autoload", which jfsh gives in both). Reason: a quirk
  of zsh's scriptname test; jfsh doesn't tell a script from -c there.
- `ulimit -N n` for a number with no resource is "bad option" in jfsh; zsh prints a
  value read past its table, or "can't read limit". Reason: not worth copying.
- `unset dirstack` / `unset argv` keep the special in jfsh; zsh drops its special
  meaning. Reason: the M17 item on unsetting specials.
- `autoload -t`/`-T` and `functions -t`/`-T` show no `# traced` line (and `functions
  -t` is a bad option). Reason: tracing is M17's `-t`.
- `typeset -a x=1` (and `-A h=1`) sets an array in jfsh; zsh reports "x: inconsistent
  type for assignment" and goes on (also on main). Reason: the parameter zsh leaves
  behind is unset but declared, which jfsh's typeset doesn't model.
- `{ eval 'return 8'; … } always { … }` at the top of a -c string ends it with 8 in zsh
  without running the always block; jfsh runs it first. Reason: zsh's retflag at the
  top skips the always list (M4's exectry).
- `[[ $((1/0)) == 2 || 1 ]]` ends a -c string with 0 in zsh, 1 in jfsh (also on main).
  Reason: an arithmetic error's status in `[[ ]]` (M5).
- A function `autoload -X` loads runs through an `eval` in zsh, so its `$funcstack`
  shows `(eval)`; jfsh calls it directly. Reason: cosmetic.
- `autoload +X g` inside `g` gives zsh status 1; jfsh loads it. Reason: zsh refuses
  to replace a function being run; an edge case.
- `whence -S` of a name hashed with `hash m=path` follows the link in jfsh; zsh shows
  the hashed path alone. Reason: an edge of zsh's hashed-command path.
- `x=$(nocorrect)` is a parse error in zsh (its par_event in the substitution); jfsh
  runs nothing there. Reason: jfsh parses the substitution's text as a list.
- `if true; then nocorrect; fi` is a parse error in both, near `fi` in zsh and near `;`
  in jfsh. Reason: zsh's lexer has read ahead; cosmetic.
- Under `-c`, zsh's xtrace names a ksh-style autoload file's lines `+zsh:1>` and the
  function it defined `+g:0>`; jfsh `+g:1>` for both (as zsh does in a script). After
  such a load `whence -v` says "from zsh" (the script) in zsh and "from g" in jfsh.
  Reason: zsh's scriptname and line bookkeeping for EF_RUN.
- When a zle widget's ksh-style file defines no widget, zsh prints the error under the
  redrawn line, jfsh before it. Reason: the editor's display (M9).
- A lone `nocorrect` typed at an interactive prompt is a parse error in zsh (`parse
  error near '\n'`, $? 1); jfsh runs nothing (also main). Reason: jfsh's interactive
  lines are parsed as a list, not as zsh's par_event (M9 reads the lines).
- (`time nocorrect` and `coproc nocorrect` are null commands, as in zsh: M17a and
  M19a.)
- `true && nocorrect & echo b` is a parse error near `&` in zsh; jfsh runs it (also
  main). Reason: zsh's par_sublist marks the reduced sublist complex before the `&`,
  which jfsh's list doesn't track.
- `f() ! nocorrect` is a parse error near `!` in zsh; jfsh defines `f () { ! }` (also
  main). Reason: zsh's short body takes a simple command only, jfsh's a sublist.

### M8. Startup, REPL loop, invocation [loop/*]

**Done.** Invocation is parsed in `src/exec/invocation.cpp` (`parse_invocation`), the
startup files, hooks, `sched` events and mail checks are in `src/exec/loop.cpp`
(`include/jfsh/exec/loop.h`), the special parameters in `src/exec/context.cpp`, and
`src/main.cpp` strings them together. Tests: `tests/startup_test.cpp` (in-process, plus
the `jfsh` binary run with arguments) and the M8 cases in `tests/interactive_test.cpp`.
- **Invocation:** zsh's parseopts and parseargs: letter clusters (`-xe`, `+x`, `-xc
  cmd`), `-o name`/`+o name`/`-oname`, `--name`/`--no-name` and `+-name` for any option,
  `--emulate name` before any other option, `-b` ending the options after its
  argument, `--`, `-`, `+` and `+-` ending them, blanks allowed at the end of an
  argument; `-c` taking the first argument after the options (later ones are `$0` and
  the positional parameters, or all positional with `-s`), `script args…`, `-s
  args…`, `-i`, `-l`/`--login` (or a `$0` starting with `-`), `-f` (NO_RCS), `-d`
  (NO_GLOBAL_RCS), `-t` (one command from the script, standard input or the
  terminal, then the EXIT trap and out), `-v`
  (VERBOSE: each line shown as it is read, a -c string whole). `--help`, `--version`
  (jfsh's own text). Interactive by default when standard input is a terminal and
  there is no command, script or `-t`. The shell opens its terminal as zsh's
  init_io (SHTTY: the one stdin names, else stdin or stdout, else /dev/tty; above fd
  9, close-on-exec); the line editor draws there, so `jfsh > file` prompts on the
  terminal; MONITOR is turned off without one.
  Errors are zerr's, named by `$0` (by `jfsh` once `-c` is seen), and exit 1: `bad
  option: -q` (also for `+q`), `bad option string: '-x-y'`, `no such option: x`,
  `string expected after -cx`/`-o`, `--emulate: must precede other options`; an
  unknown `--router` or `--provider` value is an error too (B32). A script that isn't
  a readable file (a directory too; with PATH_SCRIPT, searched in `$path`): `$0: can't
  open input file: x`, 127. `$ZSH_EXECUTION_STRING` and `$ZSH_SCRIPT` are set.
- **Startup files**, in zsh's order: `SYSCONFDIR/jfshenv` (always), `$ZDOTDIR/.jfshenv`,
  then for a login shell `jfsh_profile`/`.jfsh_profile`, for an interactive one
  `jfshrc`/`.jfshrc`, for a login shell `jfsh_login`/`.jfsh_login`. RCS and GLOBAL_RCS
  are checked before each file, `$ZDOTDIR` (set even to nothing; else `$HOME`, else the
  password file's home) is re-read before each, `exit` in a file ends the shell. Each
  is read as zsh's source(): one that can't be read is skipped silently, `$0` stays the
  shell's (a script becomes `$0` only after them; `0=x` there stays), SHINSTDIN is off,
  an error abandons that file only with `$?` as it left it, and ERR_EXIT, ZERR and (at
  the top) ERR_RETURN are off meanwhile (zsh's noerrexit). `SYSCONFDIR` is the CMake
  cache variable `JFSH_SYSCONFDIR` (default `/etc`).
  - **Decision on `.zshrc`:** not read by default, since a real `.zshrc` usually needs
    ZLE, `compinit` and modules jfsh doesn't have yet. `--zsh-compat-rc` reads the
    user's `.zshenv`, `.zprofile`, `.zshrc`, `.zlogin` and `.zlogout` right after the
    matching jfsh file (not `/etc/zsh*`).  (M18 turned this round: zsh's files, the
    system ones too, are read by default, each before jfsh's; see M18.)
- **Exit**, as zsh's `zexit`: an interactive shell with RCS saves its history (not when
  it exits in a startup file; HISTFILE, SAVEHIST > 0), an interactive login shell with
  RCS reads `.jfsh_logout` then `SYSCONFDIR/jfsh_logout` (`$?` there is still the last
  command's, an `exit` in them sets the status), then the EXIT trap runs, then the
  `zshexit` hook. `logout` is `exit` in a login shell, else "not login shell". `exec`
  saves the history first, and `exec` in the shell itself makes `$SHLVL` one less.
- **The interactive loop**, each iteration: traps and job reaping, job notices; zsh's
  preprompt: `precmd` (and `precmd_functions`), `periodic` when `$PERIOD` seconds have
  passed, mail (`$mailpath` when its first entry isn't empty, else `$MAIL`, every
  `$MAILCHECK` seconds, 60 from startup; directories are looked into; `file?message`
  expanded with `$_` set to the file; MAIL_WARNING), due `sched` events, the modules'
  hooks — an error stops it; the prompt from `$PS1` as it is now (B38); the line is
  added to the history **before** it runs, so `$HISTCMD` is its number and `fc -l`
  stops before it unless asked for it (a first `history` lists itself); `r`/`fc -s`
  keep their line and add the command they rerun after it, shown on stderr (zsh's
  stuff()); the line is parsed, then `preexec` (and `preexec_functions`) gets `$1` the
  line read (history-expanded, also when the history drops it), `$2` the parsed line
  on one line, `$3` in full (getjobtext and getpermtext); then it runs. `$LINENO`
  counts the lines read. Hooks keep `$?` and `$pipestatus`. Ctrl-C at the prompt
  leaves `$?` 130. History settings (`HISTFILE`, `HISTSIZE`, `SAVEHIST`) are read after
  the startup files, and the file only with RCS. IGNORE_EOF: Ctrl-D says "use 'exit'
  to exit." (or `logout`), the tenth in a row exits.
- **`sched`** (`src/builtins/sched.cpp`, bin_sched): `sched [-o] [--] [+]hh:mm[:ss][am|pm]
  | [+]secs cmd…`, `sched` lists in zsh's format (a command starting with `-` after
  `-- `), `sched -N` removes, zsh's messages; `$zsh_scheduled_events`.
- **Special parameters** (getters and setters in `ParamHandlers`, which `ParamTable` now
  calls on every lookup and assignment, so expansion, arithmetic, `typeset` and the
  environment all see them): `$SECONDS` (assignable, rounded down, wraps as zsh's;
  `typeset -F` makes it fractional), `$RANDOM` (assigning seeds it), `$HISTSIZE` (30, at
  least 1) and `$SAVEHIST` (0, at least 0), `$LINENO` (lines of the script, `-c` string,
  sourced file or `eval` text; in a function counted from its definition's line as 0;
  a short `f() cmd` body keeps the caller's line; a trap's text leaves it; `$( … )`
  counts on from its line; put back after each list as zsh's execlist, so an EXIT
  trap sees the line before a -c string or where reading got to in a script, and
  DEBUG sees the command's line), `$HISTCMD`, `$status`, `$pipestatus` (empty at first; a
  command a simple sublist runs as zsh's execsimple leaves it: assignments alone, a
  function definition, `(( ))`, `[[ ]]`, `if`, `case`, …; any other sets it), `$_` (the last word of the
  command before, after precommand modifiers; words expanding to nothing leave it;
  compound commands empty it as zsh's execcmd_exec; a program finds its path in it), `$PPID` (fixed at startup,
  readonly), `$EPOCHSECONDS`, `$EPOCHREALTIME`, `$MAILCHECK` (60). Integer specials
  show as `typeset -i10`; SECONDS, RANDOM, HISTSIZE and SAVEHIST take a value from
  the environment. `$SHLVL` is incremented (an integer) and `$PWD`/`$OLDPWD` set and
  exported at startup as zsh's setupvals: `$HOME` or the environment's `$PWD` when it
  names this directory without `.` or `..`, else the real path; `$OLDPWD` the same.
  Each command's first word records the line the command starts on.
- **Scripts** were already run a command at a time (`Parser::parse_line`), so a syntax
  error at the end no longer stops the lines before it from running.

**Review fixes** (branch jfsh-m8-review), against zsh 5.9 (about 610 new probe runs:
`-c`, script, standard input, arbitrary argv and per-probe HOME/ZDOTDIR startup files,
and pty runs; with M7's 3304-run corpus and 194 standard-input runs run again three
ways, 0 regressions against main). Invocation is a port of parseopts/parseargs (was:
`+`, `+-name`, `-b`, `--emulate`, blanks, `-s` with `-c`, `-cx` messages, `$0` naming
the errors were all wrong or missing; a directory "script" ran nothing with status 0;
interactivity also needed a terminal on stdout). Startup files are read as zsh's
source(): an error there no longer ends a non-interactive shell (a file sourced with
no command around it is not the top level any more), `$0`, SHINSTDIN, unreadable files,
an empty `$ZDOTDIR`, noerrexit. Exit: only interactive shells with RCS save history
and read logout files (non-interactive login shells read `.jfsh_logout` before), and a
shell that exited during its startup files no longer rewrites HISTFILE with an empty
history; `$?` and `exit` in the logout files; `logout`; `exec` saves history and
lowers `$SHLVL`. History: `r`/`fc -s`/`fc -e` keep their own line (M7's Left), `old=new`
that applies nowhere is "no substitutions performed", listings can show the current
line. The loop: preprompt order (mail before sched; an error stops it), mail
(`$mailpath` being an empty array hid `$MAIL`; directories, MAIL_WARNING, `$_` put
back, first check from startup), preexec `$2`/`$3`, IGNORE_EOF (the count and the
message), `$LINENO` per line, VERBOSE (not implemented before), `-t` (also
interactive), INC_APPEND_HISTORY and SHARE_HISTORY writing only with `$SAVEHIST`.
The new-user setup ran `zsh-newuser-install` as an external command ("command not
found") since M11; it runs the builtin now, for an existing `$ZDOTDIR`. `sched` is bin_sched (`--`
after the time stays in the command, `sched -0`, `-`, `+-5`, insertion order,
`$zsh_scheduled_events`). Specials: `$SECONDS` floor/wrap/float, `typeset -i10`,
HISTSIZE/SAVEHIST/MAILCHECK, env import, `$_`, `$pipestatus`, `$LINENO` in one-line
functions, short bodies, traps and `$( … )`, `$PWD`/`$OLDPWD`, SHLVL as an integer.
Performance was on a par (`jfsh -f -c :` 12.7 ms, all but about 1 ms of it loading the
dynamic libraries, as `jfsh --version` takes 11.5 ms; zsh 3.4 ms; a getpwuid the fix
first added at startup, 0.8 ms, was taken out again; 100000-line HISTFILE read and
saved 0.04 s vs zsh 0.16; 200000 `$RANDOM`/`$SECONDS` reads 0.22 s vs 0.11, the
executor's own pace; the prompt loop about 0.1 ms per line in both). Tests:
`StartupM8Review.InvocationAsZsh`, `StartupM8Review.StartupFilesAsZsh`,
`StartupM8Review.SpecialParametersAsZsh`, `StartupM8Review.SchedAsZsh`,
`StartupM8Review.PwdFromTheEnvironment`,
`InteractiveM8Review.RerunKeepsItsLineAndHistoryListsItself`,
`InteractiveM8Review.PreexecGetsTheParsedLine`, `InteractiveM8Review.LinenoAndVerbose`,
`InteractiveM8Review.IgnoreEofAndLogout`, `InteractiveM8Review.LogoutFileStatus`,
`InteractiveM8Review.NoHistoryFileWithoutRcs`; tests updated to zsh's output:
`Invocation.ScriptAndStdin`, `Invocation.Errors`, `Specials.StatusAndPipestatus`,
`Hooks.PreexecGetsTheLine`, `Sched.QueuesListsRemovesAndRuns`,
`Mail.BeforePromptChecksEveryMailcheckSeconds`, `History.TheLineBeingRunIsLeftOut`,
`History.ListsAndReruns`, `Editor.EofAndInterrupt`,
`Interactive.LineIsInHistoryWhileItRuns`, `Binary.BadOptionsFail`,
`Binary.OptionsReachTheShell`, `Binary.StartupFilesAndLogout`,
`Binary.B5HistoryFileGetsOnlyNewLines`.

Round 2 (review findings): the shell opens its terminal (SHTTY) as zsh's init_io and
the line editor draws there (`jfsh > file` from a terminal wrote the prompt into the
file once interactivity no longer needed a terminal on stdout); preexec's `$1` is the
line read even when the history drops it; execlist's `$LINENO` save and restore (an
EXIT trap saw the last command's line; DEBUG saw 1; an `exit` that leaves at once keeps
its line for the trap); preexec's `$2` has newlines as blanks (taddstr); zshexit sees the exit status, not
the EXIT trap's; -t ending a script runs only the EXIT trap; `exec` with nothing read
writes no HISTFILE; `$_` is left by words expanding to nothing and set after
precommand modifiers; `$OPTARG` comes from the environment; `jfsh ''` is "can't open
input file" (Invocation::script is optional); one close-on-exec `read_file`
(`include/jfsh/core/read_file.h`) for scripts, sourced files and `$mapfile`.
`src/exec/invocation.cpp` (parseopts, parseargs) and `src/builtins/sched.cpp`
(bin_sched, zstrtol) carry zsh's attribution and licence. Tests: rows added to
`StartupM8Review.InvocationAsZsh` and `StartupM8Review.SpecialParametersAsZsh`,
`StartupM8Review.ExecWithoutHistoryWritesNoFile`,
`InteractiveM8Review.PreexecGetsTheLineTheHistoryDrops`,
`InteractiveM8Review.EditorUsesTheTerminalWhenStdoutIsAFile`.

Round 3: the shell's terminal is opened once and shared with job control (zsh's SHTTY
serves init_io and acquire_pgrp; jfsh held two); it is the shell's own, as zsh's
FDT_INTERNAL: `>&10` is "bad file descriptor" and `{fd}>&-` on it is "file descriptor 10
used by shell, not closed" (the editor lost its terminal before). `$_` and compound
commands (reworked in round 4); an anonymous function's last argument sets it; array
assignments alone and a bare `exec` run nothing and leave it. `$LINENO` after an `exit` in a sourced file, and at end of input (interactive and
standard input, blank lines counted). preexec's `$1` is the line as HIST_REDUCE_BLANKS
keeps it (the reduction itself reworked in round 4). Ctrl-C at the prompt or at PS2
leaves `$?` 130 (reworked in round 4 for trapped and ignored INT and send-break). `read_file` refuses a directory by fstat (`. dir` still reads
nothing). Tests: rows in `StartupM8Review.SpecialParametersAsZsh`,
`InteractiveM8Review.TheShellsTerminalFdIsInternal`,
`InteractiveM8Review.CtrlCAtThePromptSetsStatus`,
`InteractiveM8Review.LinenoAtEofAndReducedBlanks`.

Round 4: `$_` follows zsh's parser instead of the command's type. The parser keeps
zsh's `cmplx` (`Parser::mCmplx`): a command word, a redirection, an array assignment or
a process substitution in an assignment, a subshell, select, `|`, `!`, `&` or an
anonymous function's arguments set it, it passes out of every
enclosing construct but not out of a function body, and each sublist without it is
marked WC_SUBLIST_SIMPLE (zsh's set_sublist_code). A compound command in a simple
sublist runs as zsh's execsimple and leaves `$_`; any other empties it (`case x in y)
echo q;; esac` and `{ $empty; }` empty it, `if [[ -n x ]]; then fi`, `for i in x; do
done` and `repeat 1 [[ -n x ]]` leave it). The interrupt key at the prompt and at PS2
acts as zsh's SIGINT handler there: with INT ignored it does nothing (the line stays);
trapped, the trap runs and the line goes on, unless a TRAPINT returns non-zero, which
ends the line with that status; otherwise `$?` is 130. send-break (^G) rings the bell
and leaves `$?` 1 unless it was already non-zero (zsh's loop: `if (tok == LEXERR &&
!lastval) lastval = 1`). HIST_REDUCE_BLANKS is zsh's histreduceblanks over the lexer's
word spans (`word_spans`, zsh's chwords; a line with a here-document stays as typed, see round 5):
the first character of each gap between words is kept, blanks inside words (`$(  a  )`,
quotes, `${x:-a   b}`, `$((  1 ))`) and a comment after the last word stay, leading
blanks go unless HIST_IGNORE_SPACE; it applies to lines read (and `r`, `:p`), not to
`print -s`. `{fd}>&-` on a closed fd is "failed to close file descriptor 50: bad file
descriptor" with status 0, and `. unreadable` is "permission denied" with status 127
(zsh's bin_dot). Tests: `StartupM8Review.UnderscoreFollowsZshsCmplx` (15 rows),
`InteractiveM8Review.CtrlCAtThePromptRunsTheIntTrap`, ^G rows in
`InteractiveM8Review.CtrlCAtThePromptSetsStatus`, `History.ReduceBlanksCollapsesWhitespaceRuns`
rewritten for the word rule.

Round 5: the word spans come from parsing the line (no aliases), as zsh's lexer reads
it: `LexInput::pos()` leaves out text read ahead and pushed back (the `((` lookahead
recorded `(( 1 ))))) ;`), `(( … ))` and a `[[ ]]` pattern are a word each, `for ((`
has a word per expression (blanks before its `;` kept), and an array assignment has
`name=(`, each element and `)` (`a=(  1   2  )` → `a=( 1 2 )`). zsh's hend reduces a
line only when its last word ends at the line's end, so a line with a here-document
or a parse error (`echo   a  )  b`, `echo a;;  `) stays as typed;
`HistoryManager::hend_text` does this for the loop and `r`/`fc`. An `exit` in the INT
trap at the prompt, at PS2 or in isearch leaves at once, with nothing typed after the
Ctrl-C (it waited for Enter). Assignments alone clear `$_` only in a simple sublist or
with redirections (`! x=1`, `nocorrect x=1`, `x=<(:)` leave it); the parser looks for
an unquoted `<(`/`>(` or a leading `=(` (`x='<(:)'` is simple). `$pipestatus` is set by
every command except one run by zsh's execsimple (`(( 0 ))`, `[[ -z x ]]`, `{ (( 1 )); }`,
`if`, `case`, `f() { :; }` leave it; `f() { :; } >/dev/null` sets it): the parser's cmplx goes
back to its value before the words at `f()` (zsh's `*cmplx = c`) and redirections after
a function body set it (par_cmd). The interrupt-key hook is the `Zle`'s
(`Zle::on_interrupt`, `Zle::trap_break`), so vared's Ctrl-C runs the INT trap as at the
prompt: untrapped it ends the command line with `$?` 130, a TRAPINT returning 6 with 6,
`trap 'echo T' INT` or `trap '' INT` let editing go on; send-break ends the line with `$?`
left. Tests: rows in `History.ReduceBlanksCollapsesWhitespaceRuns` (`((`, `[[`, `for ((`,
arrays, here-documents, parse errors),
`InteractiveM8Review.ExitInTheIntTrapAtThePromptLeavesAtOnce`,
`InteractiveM8Review.CtrlCInVaredRunsTheIntTrap`.

Round 6: the word spans come from parsing the line with the shell's aliases
(`word_spans(text, comments, aliases)`, from the loop and `r`/`fc`), so a line that
parses only through an alias is reduced (`alias b='{'`: `b   echo   a ;  }` → `b echo
a ; }`). A token that starts in an alias's text has no span (zsh's ihwend drops a word
that put nothing in chline), and `LexInput::pos()` counts only source text pushed back
(`LexInput::in_alias`). An `exit` from a trap while the line editor reads at the prompt
(INT, or any trap run by the editor's signal wake-up) saves the history and runs the
EXIT trap but no logout files and no zshexit hook, as zsh 5.9's zexit from the signal
handler (`LoopState::exit_in_editor`); under vared a command runs and both still run.
vared's untrapped Ctrl-C is the error kind of abort, so a loop around it ends with 1
(zsh's execfor/execwhile `lastval = 1`), 130 elsewhere; a TRAPINT's `return 5` gives
5 in a loop too (`trap_status`). `Zle::tty_out` moved next to `next_hist_index`
(packing); the lexer records a token's start only while recording spans. Tests:
alias rows in `History.ReduceBlanksCollapsesWhitespaceRuns`, a login shell with a
logout file, zshexit and HISTFILE in
`InteractiveM8Review.ExitInTheIntTrapAtThePromptLeavesAtOnce`, loop rows in
`InteractiveM8Review.CtrlCInVaredRunsTheIntTrap`.

**Left**
- Ctrl-C at a `select` prompt: zsh reads the reply with zleread under its SIGINT
  handler (untrapped, the command line ends with `$?` 130; a trap runs and the read
  goes on); jfsh reads it from the terminal in cooked mode, so the `^C` is echoed and
  the loop goes on. Reason:
  select's reading is the executor's, not the line editor's (M2/M9).
- (Done in M9's review: an `exit` in a trap at the prompt leaves the screen as it is;
  `$TMOUT` is implemented.)
- With HIST_REDUCE_BLANKS, a line jfsh can't parse is stored as typed (zsh's hend
  rule), so `$(case … esac)` lines keep their blanks where zsh reduces them.
  (`time …` and `coproc …` lines parse since M17a and M19a and are reduced as
  zsh's.)
- (Checked again in M9's review: vared's and `^R`'s screens are zsh's; what is left of
  the display after trap output is in M9's Left.)
- `sched` events only run before a prompt; zsh also runs them while the line editor
  waits for input (a timed fd watch). `sched -o` is accepted but there is no line to
  clear. Planned in M16.
- `preexec`'s `$2` (and job texts) aren't cut at zsh's 80-character JOBTEXTSIZE, which
  drops the words that don't fit. Reason: text.c's limited buffer, shared with jobs (M6).
- The last command of a `-c` string forks where zsh execs it in place (execlist's
  `last1`), so `$SHLVL` and `$PPID` in it are one level off. Reason: an executor
  change (M2's lone-command path).
- RESTRICTED (`-r`, `-o restricted`) is accepted and does nothing; zsh's restrictions
  (cd, PATH, redirections, …) aren't implemented anywhere.
- (Single-letter options under `--emulate sh` or an `sh` `$0`, and the startup files
  under sh/ksh emulation, came in M12's review.)
- (zsh's message prefixes, `$funcfiletrace` of a file sourced at the top, and `local
  LINENO`: done in the follow-ups to M12's review.)  `local SECONDS` sets back the
  shell's clock on return. Reason: local specials are M17's.
- `$funcfiletrace` and the other missing specials are M17's; zsh/datetime's
  `$EPOCHSECONDS` is loaded at startup (M10's decision; `zsh -f` doesn't).
- PRIVILEGED doesn't skip the user's startup files (M17; done in 17c).
- A subshell that leaves by `exit` runs no `zshexit` hook; zsh's does (`(exit 4)` calls
  zexit, whose callhookfunc runs in the child). Reason: exit_child is M6's subshell exit
  path, without the hooks of the loop.
- An EXIT trap's `$LINENO` after a -c string ending in a compound command (zsh: its
  line, as the last command runs in exiting mode) or after a parse error in a script
  (zsh: the line after, as its lexer flushes the rest of the line) differs by a line.
  Reason: zsh's execstring `exiting` and inerrflush, tied to the last-command exec above.
- jfsh keeps fds of its own at 10 and up in every shell (the signal self-pipe), so
  `{fd}` starts higher than zsh's and `{fd}>&-` on one of them is "used by shell"
  where zsh, which has no such fds in a non-interactive shell, says "failed to close".
- `${(k)mapfile}` leaves out directories; zsh lists them. Reason: zsh/mapfile (M11).
- Job notices, the IGNORE_EOF message and "you have suspended jobs" go to stderr;
  zsh writes them to its terminal (shout), so `jfsh 2>file` differs. Reason: the job
  table (M6) prints to a stdio stream.
- The new-user setup (M11) is offered whenever `$ZDOTDIR` exists without jfsh's
  startup files; zsh's only runs where its `newuser` script is installed.

### M9. Line editor (ZLE), completion, prompt, history

**Done.** Expected behaviour comes from zsh 5.9 (`zsh -f`, `zsh -f -i`), which could be
run on the machine M9 was written on: default keymaps and `bindkey` listings, `print -P`
output, bang expansions and xtrace lines were compared with it; the M9 review compared
the rest again, screen by screen (see Review fixes).
- **Keymaps and widgets** (`src/editor/keymap.cpp`, `include/jfsh/editor/zle.h`): keys
  are looked up in data-driven keymaps (`emacs`, `viins`, `vicmd`, `visual`, `viopp`,
  `isearch`, `command`, `.safe`; `main` is another name for emacs or viins) holding
  zsh's default bindings (bytes from 0x80 up are self-insert in emacs and viins, which
  reads the rest of a UTF-8 character as zsh's getrestchar; `command` has `^G ^J ^M`;
  `.safe` is zsh's immutable fallback), plus jfsh's own Home/End/Delete, Shift-Tab and
  Ctrl-X Ctrl-E. A sequence that is a prefix of a longer binding waits `$KEYTIMEOUT`;
  unbound escape sequences are swallowed, not inserted. `main` is viins when
  `$VISUAL`/`$EDITOR` mentions vi, as in zsh; `$KEYMAP` is the name selected (`main` at
  the prompt). Keymaps live in the `Zle` object (one per shell, on `ExecContext::zle`),
  so a .jfshrc can set them up before the first prompt. Every widget zsh 5.9 has is
  there (`zle -la` lists them and their `.names`).
- **Emacs widgets** (`src/editor/editor.cpp`, ports of zsh's zle_move.c, zle_word.c,
  zle_misc.c): movement by character, word (zsh's `forward-word`, with `$WORDCHARS`) and
  line, a negative count going the other way; deleting and killing into zsh's cut
  buffer and 8-entry kill ring (kills in a row join, `yank`/`yank-pop`), which also feed
  the vi registers, one set for the whole shell (the prompt's editor and vared's share
  them, as zsh's globals) and `$killring` in widgets; transpose
  (`gosmacs-transpose-chars` too) and case; mark and region; undo/redo, one step per
  widget as zsh's handleundo (each change kept as what it replaced, so a long line costs
  little; a change remembers its history line, and text a read starts with, vared's or
  push-line's, is a change); numeric arguments as zsh's tmult (`Alt-digits`,
  `neg-argument`, `universal-argument` reading its digits, `argument-base`);
  `quoted-insert`; overwrite mode; bracketed paste; history (`up/down-line-or-history`,
  `…-or-search`, with counts and the column a run of line moves keeps to, as zsh's
  upline/downline; `history-search-*`, `history-beginning-search-*`, incremental search
  with `^R`/`^S`/`^G`/backspace, `insert-last-word`, `copy-prev-word`,
  `copy-prev-shell-word`, `infer-next-history`, `beginning/end-of-line-hist`);
  `push-line`/`get-line`, `accept-and-hold`, `accept-line-and-down-history`,
  `accept-and-infer-next-history`; `expand-history`/`magic-space`; `edit-command-line`
  (`$VISUAL`/`$EDITOR`); `execute-named-cmd` and `where-is` (zsh's executenamedcommand:
  the name completed on Tab or space, listed on `^D`); `describe-key-briefly`,
  `what-cursor-position`; `run-help` and `which-command` (zsh's processcmd: they run the
  aliases of their names, `run-help=man` and `which-command=whence`, which every shell
  now starts with); `clear-screen`, `reset-prompt`. Ctrl-D on an empty line is EOF
  (IGNORE_EOF says "use 'exit' to exit"); Ctrl-C goes through `Zle::on_interrupt`.
  With FLOW_CONTROL (the default) `^S`/`^Q` stay the terminal's, as in zsh.
- **Vi mode** (`src/editor/vi.cpp`): insert/normal/visual (`v`, `V`)/replace (`R`);
  motions `h l w W b B e E ge gE 0 ^ $ | f F t T ; , %`, history `k j + - G / ? n N`;
  operators `d c y gu gU g~ > <` with a motion, doubled for lines, or a text object
  (`iw aw iW aW`, and jfsh's own `i" a" i' a' i( a( i[ a[ i{ a{ i< a<`, which zsh has as
  shell functions); `> <` need lines (a motion within one does nothing); `x X D C S s Y p
  P r ~ J o O i a I A`; counts on both the operator and the motion (`2d3w`); registers
  `"a`–`"z` (`"A` appends, `"_` discards), `"0` (the last yank) and `"1`–`"9` (the last
  deletions, shifting); marks `m` `` ` `` `'`; `u` and `^R`; `.` repeats the last change,
  an insert included, a count or register given to it replacing the change's and
  `"1p..` stepping through `"2`… (zsh's virepeatchange). Leaving insert mode steps back a
  character, and the cursor stays on the line's last character in vicmd. In insert mode
  `^W`, `^U` and backspace stop where the insert began (zsh's viinsbegin). With main
  linked to viins every read starts in an insert (zsh's viinsert_init), so what is typed
  before the first Esc is one undo step, at the prompt and in vared.
- **UTF-8** (`src/core/utf8.cpp`, B25): the cursor moves by character (a base
  character and its combining marks are one), widths come from `wcwidth()` with a
  built-in table for characters the locale doesn't know. `main` sets `LC_CTYPE` from
  the environment.
- **Rendering** (`src/editor/refresh.cpp`, B26, B27): the prompt is expanded once per
  line; each refresh draws prompt and buffer again from the prompt's first row,
  breaking rows itself (so it always knows where the cursor is): multi-line prompts and
  buffers, wrapped lines, wide characters, tabs as blanks to the next multiple of 8,
  other control characters as `^X`, the region in standout, `RPROMPT`/`RPS1` on the
  last prompt row when the line fits (TRANSIENT_RPROMPT drops it on accept), messages
  and completion lists below the line, on the shell's terminal (`Zle::tty_out`). The
  width is read on every refresh, so SIGWINCH means drawing again. PROMPT_CR/PROMPT_SP
  mark output that didn't end in a newline with `$PROMPT_EOL_MARK`, as zsh does. A job
  notice or a listing too tall for the screen goes below the line, which stays (zsh's
  trashzle, `Editor::trash`), and the line is drawn again after it; a trap run at the
  prompt writes where the cursor is, and an `exit` in it leaves the screen as it is.
- **`bindkey`** (`src/builtins/zle.cpp`, zsh's bin_bindkey): `-e -v -a -M -l -L -N -A -D
  -d -r -s -R -p -m`, the operation and keymap checks and messages in zsh's order,
  listing in zsh's order and format (scankeymap, bindlistout: ranges like `" "-"~"
  self-insert`, `bindkey -R -M km`, `-a` for vicmd, `-s` for strings, `--` before a key
  starting with `-`), keys printed as printbind (bindztrdup in dquotedztrdup's quotes:
  `"\\\\"` for a backslash) and read as getkeystring (`^X`, `\e`, `\M-x`, `\C-x`, `\NNN`,
  `\xNN`, `\uNNNN`, the modifiers applying to the escaped character that follows).
- **`zle`** (zsh's bin_zle): `-N` (user widgets, which may replace builtin ones; `.name`
  is always the builtin), `-D` (a builtin's name too), `-A` (the widget the name has
  now), `-C`, `-l [-L] [-a] [names]` (aliases of builtins are builtin), `-M`, `-U`,
  `-K`, `-R`, `-I`, `-f yank|kill|…` and `zle widget [-n num] [-N] [-K keymap] [-w]
  [-f nolast] args` from inside a widget; the argument counts and messages are zsh's.
  A user widget's function (run without XTRACE) sees `$BUFFER`, `$CURSOR`, `$LBUFFER`,
  `$RBUFFER`, `$PREBUFFER`, `$WIDGET`, `$LASTWIDGET`, `$KEYS`, `$KEYMAP`, `$NUMERIC`,
  `$HISTNO`, `$MARK`, `$CUTBUFFER`, `$BUFFERLINES`, `$REGION_ACTIVE` as special
  parameters bound to the editor, so assigning them edits the line at once. A widget
  without a function, or a name taken away, says so and runs the builtin of that name.
- **`vared [-p prompt] [-r rprompt] [-c] [-a|-A] [-h] [-M keymap] [-m keymap] name`**,
  with zsh's checks and messages (bin_vared); an array's elements are joined with
  separators and backslashes quoted, and split back so; `-M` and `-m` link `main` and
  `vicmd` to the keymaps named for the edit and back after it (zsh's savekeymap and
  restorekeymap, with their warnings).
- **Completion** (`src/editor/completion.cpp`, B28, B52): the word at the cursor is
  found by a small tokenizer (quotes, backslashes, separators, redirections, `$(`,
  precommand modifiers, assignments). Contexts: `$name` and `${name` → parameters (with
  the closing `}`); `~user` → users; command position → builtins, functions, aliases,
  reserved words and `$PATH` executables (executable only, each name once, sorted,
  cached per directory mtime), or files when the word has a `/`; after `cd`, `pushd`,
  `rmdir` → directories; otherwise files, with `/` after directories, LIST_TYPES
  markers in lists, and quoting (backslashes, or inside an open `'`/`"`, closed on a
  unique match). Tab with only blanks before it on its line inserts itself (zsh's
  usetab). Tab inserts the longest common prefix; a Tab that adds nothing lists
  (AUTO_LIST, LIST_AMBIGUOUS, LIST_ROWS_FIRST, columns, `$LISTMAX` with "do you wish to
  see all N possibilities", answered as zsh's getzlequery: typed-ahead keys are a no and
  stay to be read, only `y` or Tab lists); the next one starts menu completion (AUTO_MENU,
  MENU_COMPLETE, Shift-Tab goes back). `compdef fn cmd…` / `compdef -d` hand a
  command's arguments to a shell function, which sees `$words`, `$CURRENT`, `$PREFIX`
  and adds matches with `compadd` (every option, M15), or `_files [-/] [-g pat]`,
  `_directories` and `_command_names`. `compinit` is accepted and does nothing.
- **Prompt** (`src/prompt/prompt.cpp`, B34–B37, B61, structured as zsh's
  putpromptchar and prompttrunc): numeric arguments (`%2~`, `%-1/`, `%3c`, `%2m`, `%-`
  alone is -1); `%~` replaces `$HOME` (from the shell's parameters) only at a component
  boundary; `%B %b %U %u %S %s %E`, sent every time, the attributes still on sent again
  after `%B %b %s %u` (tsetcap's TSC_DIRTY); `%F{…}`/`%K{…}` (the name prompt-expanded)
  with names, 0–255 and `#rrggbb`, else the number before the letter, `%f %k`; `%? %j %L
  %h %! %i %I %N %x %e %y %l %n %m %M %# %v %d %/ %c %. %C` (`%e` the depth of
  `$funcstack`, `%x` the file, `%m %M` `$HOST`); `%D{fmt}` through a port of zsh's
  ztrftime (`%f %K %L`, `%.`/`%3.` fractions, `%N`), `%D %T %t %@ %* %w %W`;
  `%(x.true.false)` with every test zsh has (a letter that isn't one shows neither
  branch; a branch the string ends in ends it, shown as far as it got); truncation
  `%N<…<`, `%N>…>`, `%N[x…]`, `%-N<…<` (N short of `$COLUMNS`), ended by `%<<` or the
  enclosing group, zero-width parts kept after the truncation string; `%{…%}`; unknown
  escapes and a `%` at the end expand to nothing. PROMPT_SUBST (parameter, command and
  arithmetic expansion first; quotes kept), PROMPT_BANG and PROMPT_PERCENT. Zero-width
  parts are marked so the editor knows the prompt's width. `print -P`, PS3 and PS4 use
  the same expander; PS1 and PS2 start as zsh's setupvals sets them (`%m%# ` and `%_> `
  in an interactive shell, `$ ` and `> ` under sh/ksh emulation, empty otherwise; unset,
  a prompt is empty), PS3 as `?# `, PS4 as `+%N:%i> ` (`+ ` for sh/ksh) (and
  an assignment's trace ends in a space, as zsh's does); `$PROMPT`, `$PROMPT2`,
  `$PROMPT3`, `$PROMPT4` are other names for `$PS1`…`$PS4` (unsetting one empties the
  prompt and unsets only that name); `$psvar` given a scalar is one element. A number
  past 64 bits is cut with zstrtol's "number truncated" warning.
- **History** (`src/history/history.cpp`, a port of zsh's histsubchar): bang expansion
  on each line as it is read, a here-document's body left alone, the quoting going on
  from one line of a command to the next: `!!`, `!N`, `!-N`, `!str`, `!?str?`, `!#`,
  `!{…}`, `^old^new^` on any line read (with modifiers after it), word
  designators (`:0 ^ $ * % x-y -y x* x-`, the colon optional before `^ $ * %`; the words
  as they are in the event, its spacing kept), modifiers (`:h :t :r :e` with counts,
  failing as zsh's, `:s :gs :& :g& :G :q :Q :x :u :l :a :A :P :p :c`), `$histchars` (one
  parameter with `$HISTCHARS`; set empty, no expansion); an event
  ends where zsh's does; nothing expands inside single quotes, after a backslash, after
  `!"` (which goes, and ends expansion for the line), or before a blank, `=` or `(`. The
  interactive loop prints an expanded line before running it; HIST_VERIFY puts it back
  in the editor (without one the line is dropped, as zsh's); `:p` only prints it. Errors
  are zsh's (`no such event: N`, `event not found: str`, `no such word in event`,
  `modifier failed: h`, `% with no previous word matched`, `no previous substitution`,
  `substitution failed`, `illegal modifier: z`).
- **History file**: reads and writes zsh's format: EXTENDED_HISTORY lines (`: start:
  elapsed;cmd`), multi-line entries as `\` continuations, and zsh's metafied bytes.
  APPEND_HISTORY appends only entries not yet in the file (B5) and then cuts the file
  back to `$SAVEHIST`; without it the file is rewritten (HIST_SAVE_NO_DUPS honoured).
  `fcntl` locks while reading and writing ("locking failed for FILE: …" when the file
  can't be opened). INC_APPEND_HISTORY writes each line as it is entered,
  INC_APPEND_HISTORY_TIME after it ran (with its time), SHARE_HISTORY also reads what
  other shells wrote before each prompt (these only with `$SAVEHIST`, M8). `fc -W`
  rewrites and `fc -A` appends the whole list (with `-I` only the entries not read or
  written yet, as savehistfile's HFILE_SKIPOLD; `fc -RI` leaves out lines the list
  already has), only in an interactive shell; `fc -p [-a] [file [size [savesize]]]`/`fc -P`
  push and pop a history (zsh's pushhiststack; `-a` pops when the function returns, the
  shell's exit saves and pops them all). `fc -l` writes a command as nicezputs (`\n` for a newline).
- **History options**, read from the options and `$HISTSIZE` (default 30), `$SAVEHIST`
  (default 0), `$HISTFILE` before each prompt (M8): HIST_IGNORE_SPACE and HIST_NO_STORE
  keep their lines only until the next one comes (zsh's HIST_TMPSTORE, so `!!` still
  finds them; B40), HIST_IGNORE_DUPS (the repeat takes the last entry's place),
  HIST_IGNORE_ALL_DUPS (drops the older copy, B58), HIST_REDUCE_BLANKS (zsh's
  histreduceblanks over the lexer's word spans, M8), HIST_FIND_NO_DUPS (in the editor's
  searches), HIST_VERIFY, BANG_HIST, CSH_JUNKIE_HISTORY.
- `$TMOUT`: armed around every read the line editor does on the terminal (PS1, PS2,
  vared: zsh's zleread), not when an interactive shell reads without one; SIGALRM's trap
  runs (and the alarm starts again), else the shell says "timeout" and exits with 14
  unless the terminal was used within `$TMOUT` seconds (zsh's handler, which an
  interactive shell has for any SIGALRM, and its subshells don't).
- Without a terminal (`jfsh -i < file`) the prompt goes to stderr and the line is read
  unbuffered (B54).
- Tests: `tests/editor_test.cpp` drives an `Editor` through a pty in process and feeds
  its output to a small terminal emulator, so the tests check the screen and cursor;
  `tests/prompt_test.cpp`; bang expansion and history-file cases in
  `tests/history_test.cpp`; Tab, `^R`, bang expansion and .jfshrc bindings end to end in
  `tests/interactive_test.cpp`; history file and prompts without a terminal in
  `tests/startup_test.cpp`.

**Review fixes** (branch jfsh-m9-review), against zsh 5.9, comparing final screens
through a terminal emulator (scratchpad m9/vt.py, m9/drv.py: pty probes, `-c` and
standard-input runs) three ways (zsh, main, branch): 1,168 probes (scratchpad m9/p),
with M7's 1,678-probe corpus (3,356 runs) and M8's pty, startup and history corpora
run again.
Keymaps and listings were the largest gap: `bindkey` and `zle` are now ports of
bin_bindkey and bin_zle (operation tables, argument counts, messages, -lL, -rR, -m,
.safe protected, the listing order and quoting), the default keymaps zsh's (meta keys,
viins `^X` unbound, vicmd `ga`, `command`, `.safe`), and the 22 widgets zsh had that jfsh
didn't are there. The emacs widgets are ports (negative counts everywhere, transposes,
case, copy-prev-word with a count, what-cursor-position, execute-named-cmd with
completion and listing, which-command/run-help as processcmd with zsh's two default
aliases), the kill ring is zsh's cut buffer, ring and vi registers (`"0`, `"1`–`"9`
were missing), undo is per widget (typing was one step) and stores changes rather than
copies of the line (a 10,000-character line typed key by key had made 10,000 copies),
the numeric argument is zsh's tmult (universal-argument reads its digits), self-insert
is doinsert (a negative count, overwrite), `$KEYMAP` is the selected name, FLOW_CONTROL
is honoured, tabs show as blanks. Vi: `V` with an operator works on the whole lines (it
cut one character), `>`/`<` need lines, `3$` beyond the buffer fails in place, viins
`^W ^U ^H` stop at the insert's start, `/`'s match leaves the cursor at the end. The
prompt follows putpromptchar and prompttrunc (always-sent attributes and TSC_DIRTY,
`%F` without braces, `%-`, `%(x` tests and unterminated branches, `%[`, negative
truncation widths, the truncation string before kept escapes, the right truncation
overshoot, a trailing `%`), `%t %@` pad the hour, `%D{%3.}`, `%e`, `%x`, `$psvar` as a
scalar, `$PROMPT*` and the PS1/PS3/SPROMPT defaults. History expansion is a port of
histsubchar (event and designator rules, `:h`/`:t`/`:e`/`:r` failures, `:G :Q :P`, `:q`
and `:x` quoting, `\&`, `^a^b^:G`, `${!}`, `!"`, word spacing), runs per line so a
here-document stays as typed, HIST_IGNORE_SPACE/HIST_NO_STORE lines stay until the next
line, `fc -p`/`-P` exist, `fc -l` escapes newlines as nicezputs, and history-file errors
are zsh's. `$TMOUT` (M8's Left) and the screen after an `exit` in a trap at the prompt
(M8's Left) are zsh's; job notices keep the line above them (trashzle). `alias +g`,
`+r`, `+s`, `+m` and a lone `+` list names only (exposed by the new default aliases).
Performance was on a par with zsh (per key with a 10,000-character or 200-line buffer,
a 10,000-character paste, `^R` and history-beginning-search over 100,000 entries,
completion over 10,000 files and a 200-directory `$PATH`: within the 0.05–0.3 s
settling time of the harness for both shells). Tests: `EditorM9Review.NegativeCountsRunTheOtherWay`,
`EditorM9Review.UndoIsPerWidget`, `EditorM9Review.TransposeCopyAndDelete`,
`EditorM9Review.KillRingAsZsh`, `EditorM9Review.MessagesAndNamedCommands`,
`EditorM9Review.TabsShowAsBlanks`, `EditorM9Review.ViInsertStopsWhereTheInsertBegan`,
`EditorM9Review.ViRegistersLinesAndIndent`, `EditorM9Review.BindkeyAsBinBindkey`,
`EditorM9Review.ZleAsBinZle`, `PromptM9Review.AttributesAlwaysGoOut`,
`PromptM9Review.ConditionalsAndTheirTests`, `PromptM9Review.TruncationAsPrompttrunc`,
`PromptM9Review.TimeAndDepth`, `PromptM9Review.PromptParametersAreOneAnother`,
`HistoryM9Review.EventsAsZshFindsThem`, `HistoryM9Review.WordsKeepTheirSpacing`,
`HistoryM9Review.ModifiersCanFail`, `HistoryM9Review.LinesKeptUntilTheNext`,
`HistoryM9Review.FcListingAndStacks`, `InteractiveM9Review.BangInAHereDocumentStays`,
`InteractiveM9Review.ExitInATrapAtThePromptLeavesTheScreen`,
`InteractiveM9Review.TmoutSendsAlrmAtThePrompt`,
`InteractiveM9Review.WhichCommandRunsItsName`; tests updated to zsh's values:
`Editor.UndoAndNumericArguments`, `Editor.HistorySearchAndLastWord`,
`Bindkey.ListingMatchesZsh`, `Bindkey.KeyNotation`, `Zle.Builtin`,
`Alias.ListingAndUnalias`, `History.IgnoreSpaceDropsLeadingSpaceLines`,
`History.B40NoStoreDropsHistoryCommandsOnly`, `HistoryExpand.QuotingAndLiteralBangs`,
`HistoryExpand.RangesAndErrors`. Ported from zsh, with its attribution and licence:
`src/editor/editor.cpp`, `src/editor/keymap.cpp`, `src/builtins/zle.cpp`,
`src/prompt/prompt.cpp`, `src/history/history.cpp`, `src/builtins/hist.cpp`.

**Review fixes, round 1.** The round-0 driver counted a regression only where main
matched zsh exactly, and zsh's `%_> ` continuation prompt never matched jfsh's `> `, so
two line-reading regressions passed as "changed"; the driver now gives both shells
PS2='> ', normalises zsh's `for>`-style prompts and the temporary directory's name, and
every "changed" line is read as well. Three regressions were fixed: a fresh viins
prompt (and vared) wasn't in an insert, so `abc` Esc `u` undid one key (zleread's
viinsert_init); bang expansion forgot a quote opened on an earlier line (the quote
state now goes from line to line, as zsh's lexer state does, and every line read may be
`^old^new`, as zsh's inputline sets isfirstch); subshells of an interactive shell kept
its SIGALRM handler and ignored the signal. `$TMOUT` is armed around every editor read
on the terminal (PS2 and vared included; an unfinished command isn't reported as a parse
error when it fires) and not without one. PS1/PS2/PS4 are assigned as setupvals does,
with no fallback when unset; `unset PROMPT` empties PS1. vared `-M`/`-m` port
savekeymap. The cut buffer, kill ring (kept newest first) and vi registers moved from the
editor to `Zle`, so vared shares them, and `$killring` reads and sets the ring. Widgets
fixed: copy-prev-shell-word (bufferwords' rule for the word at the cursor),
accept-and-infer-next-history and infer-next-history (infernexthist: from two entries
back, nothing accepted when nothing is inferred), argument-base (resets the count),
describe-key-briefly and where-is (keys quoted as bindztrdup), end-of-list (keeps the
listing on the screen), vi-caps-lock-panic (its message), up/down-line and the
`…-or-history`/`…-or-search` widgets (counts, lastcol). ztrftime's `%E`/`%O` and the
other flags after a plain start go to strftime with the next character (morefmt). Vi:
`"1p..` steps the registers, a count given to `.` replaces the change's, a put repeats
once, operators fail in an empty buffer (dd stored an empty line). Undo follows the
history line each change was made in (unapplychange), and text a read starts with is a
change. `fc -p` works in a shell that isn't interactive (every shell has an in-memory
history now, as zsh's), applies its sizes to the file it reads at once, keeps the
running line in the old history, and `fc -P` saves only when interactive (savehistfile).
Older bugs fixed on the way: `histchars=''` turns bang history off (and `$histchars` is
`$HISTCHARS`); a `bindkey -s` macro that calls itself no longer redraws on every key
(zsh draws only with no key pushed back); prompt numbers past 64 bits warn as zstrtol;
`$'…` unclosed at the end of a line goes on to the next (it ran as two commands); the
`:c` modifier; zsh's option aliases (`histexpand`, `braceexpand`, `dotglob`, `log`, …);
Tab with only blanks before it inserts a tab (usetab), and the "do you wish to see all"
question is getzlequery's; traps run while the editor reads see `$BUFFER` and the others
read-only (zlebeforetrap). vi.cpp and options.cpp carry zsh's licence for what they port.
Counts (three ways): the reviewer's 440 probes 407 the same as zsh, 2 flagged (a zsh
`$TMOUT` timing flake; a `.`-after-`cw` probe whose zsh run hadn't settled, matching
with a longer wait); this round's 153 probes and the
M9 corpus (1,176 probes) no regressions; M7's 3,304 runs 4, `fc -l -1` in a shell
without a line being run (fixed); M8's corpora 3, all `$MAILCHECK` timing; history
corpora (93 cases) none.
Tests: `EditorM9Review.ViUndoAtAFreshPrompt`, `EditorM9Review.UndoFollowsHistoryLines`,
`EditorM9Review.LineMovesTakeCountsAndKeepTheColumn`,
`EditorM9Review.CopyPrevShellWordAsBufferwords`, `EditorM9Review.WidgetsAsZshHasThem`,
`EditorM9Review.KillRingIsGlobal`, `EditorM9Review.ViRepeatStepsNumberedRegisters`,
`PromptM9Review.TimeFlagsGoToStrftime`, `PromptM9Review.NumbersTruncatedWithAWarning`,
`HistoryM9Review.QuotesAndCaretsAcrossLines`, `HistoryM9Review.CommandPathModifier`,
`HistoryM9Review.HistcharsAndOptionAliases`, `HistoryM9Review.FcPushReadsWithItsSizes`,
`InteractiveM9Review.SubshellsDieOfAlrm`, `InteractiveM9Review.TmoutAtEveryEditorRead`,
`InteractiveM9Review.BangKeepsQuotesAcrossLines`,
`InteractiveM9Review.VaredKeymapsAndViUndo`; updated to zsh's values:
`Prompt.DefaultsFollowZsh`, `HistoryM9Review.FcListingAndStacks`.

**Review fixes, round 2.** Bang expansion follows the lexer's three quoting states:
`'…'` (a backslash is a plain character, nothing expands), `$'…'` (a backslash escapes,
nothing expands) and `"…"` (a backslash escapes, history expands); `^old^new` isn't
done inside `'…'` or `$'…'`. `fc` is a port of bin_fc and fcgetcomm with zsh's curline
and curhist (a shell that isn't interactive has no current line: `-1` is event 0,
re-running stops short of the newest event, the default re-run event is the first),
addhistnum, and fclist's "can't be executed backwards"; `fc -W`/`-A` write nothing in a
shell that isn't interactive (savehistfile). Vi command mode is the keymap selected by
the name `vicmd` (invicmdmode), so under `vared -M vicmd` the cursor may sit on a
newline. `unset killring` in a widget unsets it; `$WIDGET` between keys is the last
widget a key ran, as a trap sees it; `histchars`/`HISTCHARS` are one value with a flag
each (three ASCII characters at most, the defaults when unset); `PROMPT=x` doesn't set
an unset PS1; `$prompt` is one more name for PS1, as in zsh. Tests:
`HistoryM9Review.ThreeQuotingStates`,
`HistoryM9Review.FcWithoutACurrentLine`, `EditorM9Review.VicmdModeIsTheName`,
`InteractiveM9Review.TrapSeesTheLastWidget`; extended: `EditorM9Review.KillRingIsGlobal`,
`HistoryM9Review.HistcharsAndOptionAliases`, `Prompt.DefaultsFollowZsh`; set up as an
interactive shell's history: `History.ListsAndReruns`,
`History.TheLineBeingRunIsLeftOut`, `HistoryFile.FcWriteAndAppend`,
`HistoryM9Review.FcListingAndStacks`. Counts (three ways): the reviewer's 440 and 230
probes, this branch's 180 and the M9 corpus (1,167) no regressions; M7's 3,304 runs
none; M8's corpora 4, all timing (`$PERIOD` and `$MAILCHECK` compare whole seconds, and
main misses the same way at another second's phase); history corpora (93) none.

**Review fixes, round 3.** `fc` string events are found as hcomsearch finds them, from
the entry before the newest, and the line being run keeps the number the loop gave it
(`ExecContext::hist_line`, zsh's curline), so a function's `print -s` after it is listed.
History expansion follows lex.c's STOPHIST rules with a stack of the lexer's contexts
(`HistQuoting`, returned with each expansion): `$(…)` read as a command (its quotes,
nesting and comments), `"…"`, `` `…` `` with a `'…'` inside, `${…}`, and with
INTERACTIVE_COMMENTS a comment at a word's start read without history; the text an
expansion brings is lexed too. `$WIDGET` and `$LASTWIDGET` follow bindk and lbindk:
`zle name` sets `$WIDGET` only for a builtin widget or with `-w`, `-f nolast` keeps
`$LASTWIDGET`, which goes on from the last line. `fc -W`/`-A` write the whole list and
`-I` only what wasn't read or written; `fc -RI` skips lines already there; the time
formats are fclist's (`-t fmt`, `-i`, `-E`, `-f`, `-d`). The prompt strings: PS1 shares
its string with PROMPT and prompt, RPS1 with RPROMPT (RPS2 with RPROMPT2), each name with
its own unset flag; the editor shows the string whatever the flags; assigning through
another name leaves an exported PS1's environment entry alone (`ParamTable::pin_env`);
PS1–PS4 and SPROMPT are special, and stay special when unset; a special scalar refuses
an array (`histchars=(a b)`). hist.cpp carries zsh's licence for what it ports. The
probe drivers now pass `--norouter` to every jfsh run. Tests:
`HistoryM9Review.NestingAndComments`, `HistoryM9Review.FcWriteReadAndTimes`,
`EditorM9Review.WidgetAndLastWidget`, `InteractiveM9Review.FcStringEventsAndTheCurrentLine`;
extended: `HistoryM9Review.FcWithoutACurrentLine`, `Prompt.DefaultsFollowZsh`; updated:
`History.ListsAndReruns` (the lines run as the loop runs them),
`HistoryFile.FcWriteAndAppend` (`-A` appends the whole list),
`HistoryFile.ShareHistoryReadsWhatOthersWrote`.

**Review fixes, round 4.** History expansion now follows gettok's rule for where a
comment starts: only at a token's start at command level, inside `$(…)` or an array
assignment's `(…)`, never inside `${…}` or math (round 5 corrected the glob-group and
`=(` rules this round had only in part).
Math (`$((…))`, `((…))` at a command's start, `$[…]`) is read as dquote_parse reads it:
no comments, `'` and `"` plain, its parentheses counted. Here-documents opened inside
`$(…)` have their bodies read without history up to their end word (`<<-` strips
tabs, quoted end words too). The names sharing a prompt string (PS1/PROMPT/prompt,
PS2–PS4 with PROMPT2–PROMPT4, RPS1/RPROMPT, RPS2/RPROMPT2) keep each exported name's
environment entry until that name itself is assigned (`ParamTable::share_string`,
replacing pin_env); unsetting a name already unset changes nothing; RPS1 and RPS2
exist from the start as unset specials (`typeset -p RPS1` prints nothing, `export RPS1`
leaves it unset). A special scalar refuses an array from every writer
(`ParamTable::set_array`: `set -A`, `read -A`, `name+=(…)`), `typeset name=(…)` says
"can't assign array value to non-array special", `typeset -a`/`-A` and a new `local`
array "can't change type of a special parameter"; PS1–PS4, SPROMPT, RPS1, RPS2 are
such specials, and a string special ($PS1, `$histchars`) refuses `typeset -i`/`-F`/`-E`
the same way (an integer one such as $SECONDS doesn't); a failed `set -A` ends the
command line as an assignment does, with status 0 as bin_set's. `export PS1=a PROMPT=b`
keeps PS1's entry: typeset notes the assignment before it writes.
INC_APPEND_HISTORY, INC_APPEND_HISTORY_TIME and SHARE_HISTORY cut the file back to
SAVEHIST once it has more than SAVEHIST and a fifth lines (zsh's histfile_linect;
SHARE_HISTORY counts again after reading the rewritten file, the others go on
counting; the rewrite is in EXTENDED_HISTORY's own format), at exit too only through
that rule; a line that exits the shell is not finished (INC_APPEND_HISTORY_TIME
doesn't write it). `$LASTWIDGET` is the isearch widget when a key ends the search
and runs its widget, and the repeated widget after vi `.`. Tests:
`PromptM9Review.SharedStringsAndTheEnvironment`,
`PromptM9Review.SpecialScalarsRefuseArrays`; extended:
`HistoryM9Review.NestingAndComments`, `HistoryM9Review.FcWriteReadAndTimes` (the trim),
`EditorM9Review.WidgetAndLastWidget` (isearch), `EditorM9Review.ViRepeatStepsNumberedRegisters`
(`.`).

**Review fixes, round 5.** The history lexer keeps gettokstr's state for the word
being read (`HistQuoting::Word`: its open glob-group parentheses, braces and
brackets, whether it has an assignment's `=`): inside a glob group blanks, `|` and the
newline belong to the word, so no comment starts there; `;`, `&` and a redirection end
it. A `(` is a token (subshell) only in command position or in `[[ … ]]` (not as the
third word of a test, which incond 2 lexes as a word); `((` is math there or after
`for`; elsewhere it starts or continues a glob group. `=(` is an array assignment only
after a name (digits, or an identifier with a subscript, either with `+`) in command
position or after typeset and the like (intypeset); at a word's start it is a process
substitution, read as a command like `<(…)` and `>(…)`. incmdpos follows ctxtlex and
the parser more closely: precommand words (`builtin`, `command`, `exec`, `noglob`,
`-`) are no reserved words; a redirection's word gives back the incmdpos before it
(`echo 2>f (a #!!)` expands); for/foreach/select's name and list, repeat's count and
function's names are tracked; a backslash before the line's end joins the lines
before a token starts. Here-document operators are queued at every level (top level,
`{…}`, if/for/while/case, functions, subshells, after `|` and `&&`), and their bodies
are read without history up to the end word, which is read as any word is (history
expanded, then unquoted: `cat <<!!` ends at `echo` after `echo hi`);
`is_incomplete`'s `in_heredoc` and the lexer's flag behind it are gone.
`ParamTable::set_array` checks read-only before the
array refusal (`LINENO=(a)`, `readonly PS4; PS4=(a)` say "read-only variable"); a
subscript on a special scalar that is unset picks characters of its getter's value
(`RPS1[1]=z`, `unset PS1; PS1[2,3]=yz`, `unset histchars; histchars[1]=z` → `z^#`);
`+=` takes the old value through the special's getter whether the name is set or
not (`RPS1=x; RPROMPT+=y` → `xy` in both); a failed `read -A` ends the line with
bin_read's own status. An isearch pushes back the key that ends it (ungetkeycmd) and
returns, so the main loop runs that key with the search as `$LASTWIDGET`; the search
reads its keys in the main keymap with the `isearch` keymap over it and puts back the
keymap it found; Esc (vi-cmd-mode) switches the keymap the search reads with,
clear-screen and redisplay run inside it, a string binding's keys go on into the
search, magic-space adds a space, backward-kill-word and the like go back past
repeated searches, the accept widgets end it and run (exitfn), accept-search only ends
it; with no numeric argument a lower-case letter matches either case (zlinecmp). Also:
an unbound key runs undefined-key (`$LASTWIDGET`); execute-named-cmd and
execute-last-named-cmd leave the named widget as `$LASTWIDGET` (getkeycmd), and an
aborted name runs undefined-key; accept-and-hold and push-line keep the cursor for the
line taken back (stackcs), and push-line with a count pushes empty lines over it.
Tests: `HistoryM9Review.HereDocumentBodies`, `PromptM9Review.AppendThroughASharedName`,
`EditorM9Review.IsearchEndsByPushingItsKeyBack`; extended:
`HistoryM9Review.NestingAndComments` (glob groups, `=(`, redirections, for/[[ … ]]),
`PromptM9Review.SpecialScalarsRefuseArrays` (subscripts, read-only first, `read -A`).
(Round 6: the here-document and comment rules here held only for lines read one at a
time; a buffer of several lines went through as one line until round 6.)

**Review fixes, round 6.** `HistoryManager::expand_line` reads text holding several
lines (a bracketed paste, ^V^J, an entry recalled with Up) a line at a time, as the
lexer reads it: each newline ends a comment and (outside a glob group, and unless a
backslash escapes it) a command, queued here-document bodies are copied unexpanded
to their end word, and only the first line may be `^old^new`. expand-history
(`expand_buffer`, zsh's doexpandhist) lexes the buffer the same way but reads no
here-document body. A local (or typeset in a function) of a special saves the
getter's value to put back (copyparam), so a local of one name of a shared string
leaves the string as it was (`RPS1=a; f(){ local RPROMPT=x }; f` keeps `a`; the bang
characters after `local HISTCHARS`). The isearch has doisearch's other branches:
bracketed-paste adds the pasted text to the search, quoted-insert and
vi-quoted-insert (which shows `^`) add the next key read raw, vi-repeat-search and
vi-rev-repeat-search search again the first way or the other, and the pattern
widgets repeat as the plain ones; a repeat that changes direction starts from the
match (skip_pos only for the same way), a forward match leaves the cursor at its end,
and a line equal to the one a step starts on is passed over with or without
HIST_FIND_NO_DUPS (last_line). exchange-point-and-mark is zsh's: a mark never set is
0, a count of 0 only activates the region, a negative one swaps without it.
undefined-key has its own widget, which beeps and fails. The history lexer follows
par_case: after `case WORD in` and after `;;`, `;&` or `;|` a pattern is next, and its
`)` (or a pattern in parentheses) puts a command next, also inside `$(…)`. Also: a
control character in a message showed as `^X` (round 7 replaced this one rule with
zsh's two). Tests: `PromptM9Review.LocalOfASharedName`,
`EditorM9Review.IsearchPasteQuotedAndRepeats`,
`EditorM9Review.ExchangePointAndMarkAndUndefinedKey`; extended:
`HistoryM9Review.NestingAndComments` (case patterns, multi-line text, expand_buffer),
`HistoryM9Review.HereDocumentBodies` (multi-line text).

**Review fixes, round 7.** A character typed into an isearch goes in whole
(getrestchar; getfullchar after quoted-insert), so each step of the search's undo
holds a whole character and ^H takes one off; the isearch State is ordered to 40
bytes. Messages are made printable where they are made, by zsh's two rules: zle -M
through showmsg (`Editor::nice_message`: each character through wcs_nicechar, `\t`,
`^X`, `^?`, `\M-…` for a byte that is no character or a C1 control, `\u…` for other
unprintable ones, a newline kept as a line break), and the status line (isearch,
execute-named-cmd and the other minibuffers, describe-key's prompt, zle -R: every
control character, a newline too, as `^X`; `Editor::status_text`); refresh draws the
message as it is. A failing widget rings the bell only when it is the key's own
(zlecore's handlefeep): undefined-key just fails, and a widget run inside another
(`zle w`, the one execute-named-cmd runs) doesn't ring. A builtin widget that changed
the text ended an active region (round 8 narrowed this to inserts and deletes); a user
widget's own assignments to BUFFER don't, and `$REGION_ACTIVE` can be assigned
(set_region_active).
`$MARK` counts characters, as `$CURSOR` does, clamped to the buffer. Tests:
`EditorM9Review.IsearchWholeCharacters`, `EditorM9Review.MessageAsShowmsg`; extended:
`EditorM9Review.ExchangePointAndMarkAndUndefinedKey` (region after edits, `$MARK`,
bells counted in the raw output).

**Review fixes, round 8.** The region ends where zsh's spaceinline and shiftchars
run, not on any change of the text: `LineBuffer`'s insert, insert_at, erase and
replace set `spaced`, which run_widget reads (after the auto-suffix is removed, and
after the widget); the widgets that rewrite in place edit the text without them and
keep the region (transpose-chars, transpose-words, gosmacs-transpose-chars, the
case-word widgets, quote-line, vi's case operators, overwrite-mode self-insert over
as many bytes as it writes, push-line, a history line). expand-history ends it, as
doexpandhist does. describe-key-briefly reads a character that inserts itself, or one
with no binding, whole (`"\M-f\M-^W\M-%" is self-insert`), and nothing goes into the
line. Tests: extended `EditorM9Review.ExchangePointAndMarkAndUndefinedKey` (in-place
widgets keep the region), the describe-key cases in the widget test.

**Left**
- Syntax highlighting and autosuggestions (optional in the plan) aren't done.
- Completion: no `_arguments`/`_describe`-style specs, no option or `--long` completion,
  no reading of zsh's own completion functions, no menu selection (`menuselect`
  keymap, arrow keys in the list), no named directories (`hash -d`) or `cdpath`.
  (`compadd` has every option, `-M` matchers included: M15 phases 15a and
  15b.) `expand-word`,
  `list-expand` and `spell-word` only beep, so Tab doesn't expand globs or `$vars` in
  place. The builtin completer (before compinit) lists names unquoted and completes
  directories after `cd`, as compsys does; `zsh -f` (compctl's default) lists them as
  they would be inserted (`a\ b`) and completes files everywhere. COMPLETE_IN_WORD
  completes from the cursor but doesn't match the part after it (zsh: no match for
  `su|foo`), and Tab in a here-document's body completes where zsh inserts a tab.
  Reason: the builtin completer's contexts and matching (B28).
- `zle -F` (fd handlers) and `zle -T` say `not implemented`; `zle-line-init`,
  `zle-line-finish` and `zle-keymap-select` hooks aren't called; `$zle_highlight` and
  `$region_highlight` are ignored; `vared -i/-f` (init/finish widgets), `-t`, `-e` and a
  subscripted name are accepted and ignored; vared can't be used inside a
  widget. `read-command` and `recursive-edit` fail, `split-undo` and `set-local-history`
  do nothing, `history-incremental-pattern-search-*` search for the text, not a
  pattern; a user widget's standard input isn't `/dev/null`.
- Vi: no `:` ex commands beyond `execute-named-cmd`; `aa`/`ia` (shell words) are treated
  as blank-delimited words; vi.cpp is jfsh's own (only the widgets the review found
  wrong are ports).
- Rendering redraws everything on every key: fine for normal lines, slow for a buffer
  of thousands of characters over a slow link. After SIGWINCH, a terminal that reflows
  the old lines can leave stale rows above a multi-row prompt. `%G` is ignored.
  Combining characters join their base character (B25); zsh, with COMBINING_CHARS
  unset by default, shows them as `<0301>` and moves over them one by one. Reason: B25's
  utf8.cpp stepping is shared by the whole shell.
- After a widget writes to the terminal, jfsh draws the prompt and line again below
  it; zsh redraws only what changed from where it thinks the cursor is.  (Trap output
  at the prompt does as zsh's since 19e: `% abcTR` then `d`.)  An error printed while
  the editor reads (a trap's, `zle w` recursing) comes after the line; zsh's zwarning
  moves below the line first (trashzle). Reason: errors are printed in many places.
- With `$BAUD` set zsh skips redrawing while keys are typed ahead; jfsh redraws after
  every key not pushed back by a macro.
- Ctrl-C typed together with other keys: zsh's terminal (ISIG) flushes the keys before
  it, jfsh reads them as keys first (`abc` ^W ^C in one write kills `def` into the ring
  in jfsh). Reason: jfsh's raw mode reads VINTR as a key.
- `%F{N}` for N from 8 up and `%F{#rrggbb}` don't look at the terminal's colour count;
  zsh (terminfo `colors`) falls back to the default colour when the terminal has fewer.
  Reason: jfsh doesn't read terminfo for prompts.
- `%I` inside a function is the line in the function, not in the file (zsh adds the
  function's start line, funcstack's flineno, which jfsh doesn't keep).
- `sched -o` still has no line to clear (the events don't run while the editor waits;
  M16).
- History: HIST_EXPIRE_DUPS_FIRST, HIST_LEX_WORDS, HIST_SAVE_BY_COPY (the file is
  rewritten in place, under the lock) and HIST_NO_FUNCTIONS aren't honoured; history
  words are found by a blank/quote splitter, not zsh's lexer (chwords). A bang error on
  a continuation line drops the whole command, where zsh's history keeps what was read
  (`for i in 1; do\necho`); a line whose parse fails at its first word (`done`) is kept,
  where zsh's hend drops it (chwordpos). Reason: zsh's history is filled by its lexer as
  it reads. The comment character `$histchars[3]` is ignored (the
  lexer's `#`). Read without a terminal, zsh drops a line's leading blanks from the
  history; jfsh keeps them (M8's input path).
- Kept on purpose: Home, End, Delete (`^[[H`, `^[[F`, `^[[3~` and their variants) and
  `^X^E` (edit-command-line) are bound by default; zsh -f leaves them unbound.
- Error messages from a builtin or a function keep jfsh's `jfsh: name:` prefix where
  zsh writes `name:` (or `zsh:name:N:`): M7's message format.
- History expansion follows the lexer's contexts, but jfsh's own lexer and parser
  differ in places the history doesn't decide: a comment inside an array assignment
  (`a=(x #c)`: zsh's comment eats the `)`), `echo a&&#c`, a `$(…)` holding
  here-documents run in a word (`echo $(cat <<E …) x` fails with "no matches found"),
  `case … a)` inside `"$(…)"`, glob qualifiers like `(#a)` (a quote left open at the
  end of input is zsh's `unmatched "` since the follow-ups to M12's review), a glob
  group open at a line's end (zsh's word goes on over the newline, `echo x(a⏎#!!)`
  expands there; jfsh's lexer ends the command),
  here-documents in backquotes and two here-documents on one command (multios).
  Reason: M2/M3.
- isearch: a search starting with `^` isn't anchored, and the zle-isearch-update and
  zle-isearch-exit hooks aren't called; ^C in a search leaves the found line drawn
  before the new prompt (zsh puts the original line back first). An insert before the
  mark doesn't move it (zsh's spaceinline does: `abc ^@ ^A d` gives MARK 4), and a
  delete that has nothing to delete (delete-char at the end) leaves the region active
  (zsh's foredel of nothing still ends it).
- A function with locals of both names of a shared prompt string (`local PS1=x
  PROMPT=y`) puts them back in jfsh's order; zsh's follows its hash table, so the
  string after the call differs by group. ^C at a here-document's PS2 ends it in jfsh;
  zsh's lexer still reads the next line as the here-document. `esac` as a case pattern
  (`case esac in esac)`) is a parse error in zsh, which then expands nothing; jfsh's
  history step reads it as a pattern. A `zle -M` message longer than the terminal is
  cut at its width; zsh wraps it.
- isearch: a search that stops matching doesn't ring the bell (zsh's doisearch
  feeps). `zle w` returns 1 for any failing user widget; zsh passes the function's
  status. zle -R text stays on screen after the widget returns; zsh's next refresh
  clears it. `zle nosuchw` in a widget shows nothing under the message (zsh: "No
  such widget"). Up at the oldest entry rings the bell (zsh doesn't). ^H after a base
  character and a combining mark in an isearch leaves the base (zsh empties the
  search). zle -M shows U+2028 as itself (zsh, not printable: a blank). forward-char
  stops between a character and its combining mark. set-mark-command in vicmd isn't
  a visual selection for x, ~, r, p, gU and the like; copy-region-as-kill ends the
  region (zsh keeps it active).
- Parameters outside M9 that zsh treats as specials or types differently: `$HOME` isn't
  special (`typeset -i HOME` doesn't refuse; IFS, WORDCHARS, TERM, ZDOTDIR likewise),
  `typeset -F SECONDS` keeps an integer, `typeset -l PS1=ABC` changes all the names of
  the string (zsh's case flag is per name), `typeset -Z3 PS1` is refused as a bad
  option, and `a=([1]=x)` (zsh 5.9's subscripted array assignment) isn't parsed.
  Reason: M4/M5.
- `"a\!b"` typed at the prompt runs as `a\!b`; zsh's lexer drops the backslash before
  the bang character inside double quotes when BANG_HIST is on (`a!b`). Reason: the
  lexer doesn't know about history (M2).
- `%_` and `%^` (parser state) are always empty, so PS2's default `%_> ` is `> `.
  Reason: zsh's cmdpush/cmdpop run all through its lexer and parser (M2/M3); jfsh's
  parser keeps no such stack.

### M10. Modules framework and core modules [modules/*]

Builds the module subsystem that every other zsh module, most of the compsys
completion code (M15), and the shipped function library (M18) depend on. Fixes
bug B53 (`ModuleManager` never instantiated).

**Phase 1 — done** (branch `jfsh-m10-modules`): the framework is wired in and
two core modules ship. `ExecContext::modules` owns a `ModuleManager`;
`main.cpp` registers compiled-in modules at startup and auto-loads
`zsh/datetime` and `zsh/mathfunc`. `zmodload` is a real builtin with
`-L/-l/-i/-u/-A/-R/-a/-e/-F`, listing in zsh's sourceable form, aliases
(`zmodload -A new=zsh/x`), autoload marking, and zsh-worded errors. The
arithmetic evaluator takes an optional `const MathFuncRegistry*` and resolves
bare `name(args…)` through it (fed by `ctx.modules.math_funcs()`); every
`math_eval` / `arith_eval` call site passes it. Executor's builtin lookup
checks `ctx.modules.find_builtin()` after the core `Builtins` table, so
module-contributed builtins (`strftime`) run through the same dispatch.

New files: `include/jfsh/modules/{module,datetime,mathfunc}.h`,
`src/modules/{datetime,mathfunc}.cpp`, `tests/modules_test.cpp`.
Shipped module contents:
- `zsh/datetime`: `strftime [-rs] fmt [epochtime]` builtin (forward and
  reverse through `strptime`); records `$EPOCHSECONDS`/`$EPOCHREALTIME`/
  `$epochtime` in its feature list (the specials themselves are still
  installed by `install_special_params`, M8).
- `zsh/mathfunc`: 37 math functions resolvable from `$((…))`, `(( ))` and
  `let`: `abs acos acosh asin asinh atan atan2 cbrt ceil cos cosh erf erfc
  exp expm1 fabs float floor gamma hypot int lgamma log log10 log1p log2
  logb pow rand48 rint signgam sin sinh sqrt tan tanh` (plus `j0 j1 y0 y1`
  on glibc).

Tests: 27 cases in `tests/modules_test.cpp` covering zmodload list / load /
unload / alias / autoload / `-e` / bad flags, and per-module math function
arity, truncation, promotion, unknown-function errors, and strftime
formatting. `tests/shell_fixture.h` registers and auto-loads the shipped
modules so the in-process `Shell` matches the real binary.

**Phase 2a — done** (branch `jfsh-m10-phase2-parameter-zutil`):
`zsh/parameter` and `zsh/zutil` ship.
- `zsh/parameter` installs 19 live-view specials through a new
  `ParamHandlers::get_hash`/`set_hash` channel: `$parameters`, `$commands`,
  `$functions`, `$dis_functions`, `$aliases`, `$galiases`, `$saliases`,
  `$dis_aliases`, `$dis_galiases`, `$dis_saliases`, `$builtins`,
  `$dis_builtins`, `$modules`, `$options`, `$widgets`, `$reswords`,
  `$dis_reswords`, `$patchars`, `$dis_patchars`.  Each is PM_READONLY and
  recomputed on every lookup, so compsys sees the current state of the
  function / alias / module / option tables.  `refresh()` gained a
  thread-local reentrancy guard so a getter that walks `ParamTable` doesn't
  recurse through itself.
- `zsh/zutil` ships `zstyle` (set / list / `-L` / `-d` / `-s` / `-b` /
  `-a` / `-t` / `-T` / `-m` / `-e`, pattern contexts resolved through
  `CompiledPattern`), `zparseopts` (`-D -E -K -F -M -A -a` plus
  `name[+][:[:]][=target]` specs), `is-at-least` (numeric-aware version
  comparison, falls back to `$ZSH_VERSION`), and `zformat -f var fmt
  args…` (`%key`, `%NNkey`, `%-NNkey`, `%%`, missing key → empty).
- `main.cpp` and `tests/shell_fixture.h` register and auto-load all four
  Phase-1/2a modules so compsys-style code works without a user
  `zmodload`.
- 31 new tests (62 total in `tests/modules_test.cpp`) cover every surface.

**Phase 2b — done** (branch `jfsh-m10-phase2b-system-files`): `zsh/system`
and `zsh/files` ship.
- **`zsh/system`** (auto-loaded): `syserror [-e var] [-p prefix] errno`
  (accepts a numeric errno or a name like `EACCES`); `sysopen -o
  read|write|readwrite|append|create|excl|truncate|nonblock|noctty|
  sync|cloexec -u var file` plus `-r`/`-w`/`-a` shortcuts; `sysread
  [-c cnt] [-i fd] [-o fd] [-s size] [-t timeout] [name]` with
  `select()`-based timeout (exit 1 on timeout, 2 on `-t 0` would-block,
  zsh's convention); `syswrite [-c cnt] [-o fd] data`; `sysseek [-u fd]
  [-w start|end|current] offset`; `zsystem flock [-t secs] [-f var]
  [-r] file` (polls with `LOCK_NB` under a timeout), `zsystem unflock
  fd`, `zsystem supports feature`; `$errnos` associative array covering
  ~80 POSIX+GNU errno names.
- **`zsh/files`** (registered but NOT auto-loaded, so user keeps GNU
  coreutils' extended flags by default; opt in with `zmodload zsh/files`):
  `chmod MODE file…`, `chown OWNER[:GROUP] file…`, `chgrp GROUP file…`
  (names or numeric ids, `-` sentinel to leave unchanged), `ln [-fs]
  src dst`, `mkdir [-p] [-m MODE] dir…`, `mv src… dst` (dst can be a
  directory), `rm [-rRfv] file…`, `rmdir dir…`, `sync`.  Errors follow
  zsh's `jfsh: NAME: strerror: path` format.
- `main.cpp` registers both, auto-loads only `zsh/system`.  Test fixture
  mirrors that.
- 22 new tests (84 total in `tests/modules_test.cpp`) cover every
  surface: errno lookup, pipe-based sysread timing, fd round-trips with
  sysopen/sysseek, flock acquire/release, mkdir/rm/mv/ln/chmod against
  a `TempDir`, dispatch from `${builtins[…]}` showing module ownership.

**Phase 2c — done** (branch `jfsh-m10-phase2c-stat-pcre`): `zsh/stat` and
`zsh/pcre` ship, closing out M10's core-module set.
- **`zsh/stat`** (registered but NOT auto-loaded so GNU coreutils `stat`
  stays the default; opt in with `zmodload zsh/stat`): `zstat [-glLnoNrstT]
  [-H hash | -A arr] [+element] file…` with the 15 zsh elements
  (`device inode mode nlink uid gid rdev size atime mtime ctime blksize
  blocks link type`).  Flags implemented: `-l` list elements, `-L` don't
  follow symlinks, `-o` octal mode, `-r` raw numeric, `-s` symbolic
  (uid→name, gid→name, mode→-rwxr-xr-x, type→"regular"/"directory"/…),
  `-t` / `-T` timestamp-as-integer.  Also registers `stat` as an alias
  of `zstat`.
- **`zsh/pcre`** (registered but NOT auto-loaded; requires `libpcre2-dev`
  at build time, else the builtins register but return "not built in"):
  `pcre_compile [-aimsx] pattern` (PCRE2_ANCHORED / CASELESS / MULTILINE
  / DOTALL / EXTENDED), `pcre_study` (no-op; PCRE2 JITs on demand),
  `pcre_match [-v var] [-a arr] [-n offset] string` setting `$PCRE_MATCH`
  (whole match) and `$pcre_match` (array of captured groups, 1-based).
  State is a single compiled pattern per shell (matches zsh's module-
  local heap approach).  CMake's `cmake/Dependencies.cmake` adds a
  `jfsh_dep_pcre2` INTERFACE target via `pkg_check_modules(libpcre2-8)`.
- `main.cpp` registers both; test fixture mirrors that; `ModuleManager::
  list_all()` now preserves autoload marks on registered builtin modules
  so `zmodload -L` prints `zmodload -a zsh/pcre` after `zmodload -a`
  regardless of whether the module is also compiled in.
- 20 new tests (104 total in `tests/modules_test.cpp`) cover zstat
  elements (array / hash / stdout, octal mode, symlink follow vs `-L`,
  directory type), pcre compile / match / captures / case-insensitive /
  bad pattern / no-match-returns-1, and the `pcre_match` without compile
  error wording.

**M10 polish — done** (branch `jfsh-m10-polish`).  The last framework
items landed together, closing M10:
- `$module_path` default seeded from the `JFSH_MODULE_DIR` CMake cache
  variable (defaults to `${CMAKE_INSTALL_PREFIX}/lib/jfsh`; empty disables
  the dlopen search).
- `zmodload -F NAME +feat / -feat` filter: a module-local `uset<str>` of
  disabled feature names drops matching `BuiltinDef`, `MathFuncDef` and
  `CondDef` entries at load/re-load time.  `-F` with no toggle is a no-op.
- `[[ … -pcre-match … ]]` and `[[ … -regex-match … ]]` wired through the
  executor's cond dispatch.  New `ModuleFeatures.conds` + `CondDef` +
  `ModuleManager::find_cond()`.  `cond_is_binary()` accepts any
  `-[a-z0-9-]+-[a-z0-9]+` string so third-party modules register new
  conditions without touching the parser.  Both shipped matchers set
  `$MATCH` and `$match` the way `=~` does.
- `zsh/regex` (new, registered but not auto-loaded): POSIX ERE bindings
  via `<regex.h>`, contributes only `[[ -regex-match ]]`.
- `zsh/example` (new, registered but not auto-loaded): minimal reference
  module exercising every `ModuleFeatures` contribution type (builtin,
  math function, binary condition, feature names).  Used by the `-F`
  tests and documented in the header as a template for third-party
  module authors.

**Review fixes** (branch jfsh-m10-review), against zsh 5.9 (848 probes, each run as
`-c` and as a script, three ways: zsh, main and the branch; scratchpad m10/p, driver
m10/reg.py; M7's 1,652-probe corpus and M9's and M8's pty, startup and history corpora
run again). The framework is a port of zsh's Src/module.c: the module table (loaded
modules, aliases, entries that only have dependencies or autoload marks), features
(`b:` builtins, `c:`/`C:` conditions, `f:` math functions, `p:` parameters) each on or
off, autoload marks for each kind (the first use loads the module with just that
feature, or with -ab/-ap all of it, as zsh's FEAT_AUTOALL), dependencies loaded first,
and `zmodload` is bin_zmodload with all its sub-commands (-A/-R, -e, -d, -a/-u with
-b/-c/-p/-f, -F with -l/-L/-e/-m/-a/-P, -i, -s), zsh's listings (printmodulenode,
autoloadscan, printautoparams) and messages. Before, `-F` re-loaded the module,
`-ab`/`-ac`/`-ap`/`-af`, `-d`, `-m`, `-P`, `-s` did nothing or the wrong thing, listings
weren't zsh's, `zmodload -A` printed `x -> y` for -L too, `$builtins` gave module names
and `$modules` had no autoloaded ones. A shell starts as `zsh -f` does: zsh/main loaded,
nothing else (zsh/zle too in an interactive shell), with zsh 5.9's bltinmods autoload
marks and dependencies; jfsh had auto-loaded zsh/datetime, zsh/mathfunc, zsh/parameter,
zsh/zutil, zsh/computil and zsh/system, so `$EPOCHSECONDS`, `sqrt()` and `syserror`
worked without `zmodload` and `zmodload` listed six modules. zsh's modules whose
builtins jfsh keeps with the shell are modules again (zsh/main, zsh/zle with bindkey,
vared and zle; zsh/complete with compadd, compset and the -after/-between/-prefix/-suffix
conditions; zsh/complist; zsh/rlimits with ulimit; zsh/sched with sched and
`$zsh_scheduled_events`; compquote went to zsh/computil), and `$EPOCHSECONDS`,
`$funcstack`, `$functrace` and `$dirstack` moved from install_special_params into their
modules. A module's parameters go to the module first (`ParamTable::capture`) and into
the table when their feature is turned on, with zsh's checkaddparam ("Can't add module
parameter"); a PM_AUTOLOAD mark loads its module on lookup (lookup_noget is lookup
without a getter), typeset lists it as `undefined` and by name, typeset -p and set leave
it out, and typeset can't change its type. A module special with PM_HIDE is hidden by a
`local`, as in zsh, and an unset module array is emptied first. `=~` runs zsh/regex's
`C:regex-match` (zsh/pcre's under RE_MATCH_PCRE), as zsh's COND_REGEX, and a module's
prefix condition (`[[ -len … ]]`) is found by name. `$module_path`/`$MODULE_PATH` exist
(tied, not imported, default JFSH_MODULE_DIR); a module not compiled in is dlopen'd from
it with zsh's messages. The zsh/socket and zsh/private aliases jfsh had added are gone.
The core modules are ports: zsh/datetime (bin_strftime: -n -q -r -s, nanoseconds,
zsh's checks, a local exported `$TZ`; the specials are integer, float and array,
read-only), zsh/mathfunc (zsh's mftab: copysign fmod ilogb jn ldexp nextafter scalb yn
added, atan2 and pow, which zsh doesn't have, gone, rand48 as a string function with its
seed parameter), zsh/parameter (all 34 parameters: added $functions_source,
$dis_functions_source, $funcfiletrace, $funcsourcetrace, $history, $historywords,
$jobdirs, $jobstates and $jobtexts; $functions, $aliases,
$galiases, $saliases, $commands, $options, $dis_functions and $dirstack are assignable
as in zsh; values in zsh's form — function bodies as getpermtext, reswords in zsh's hash
order, the 15 patchars, option aliases in $options; $widgets went to zsh/zleparameter,
where zsh has it), zsh/zutil (bin_zstyle with weights and listing order, -e, -g, -t/-T
statuses; zformat -f/-F with ternaries and -a; zparseopts including -M, -K, -A, -F and
zsh's quirks; zregexparse, which was missing; is-at-least, a builtin jfsh had added, is
the $fpath function again), zsh/system (execbuiltin options, sysopen's -o list and -m,
sysread/syswrite statuses, sysseek, systell(), zsystem flock -e -i -t -u, `$errnos` an
array, `$sysparams` added), zsh/files (zf_ names, rm -d -i -s, ln -h -n -i, mv's
questions, zsh's messages), zsh/stat (bin_stat: -f -F -g -n -N -t -T, `stat` too; the
`type` element jfsh had added is gone), zsh/pcre (PCRE2: -b and `$ZPCRE_OP`, `$MATCH`/
`$match` as zsh sets them, BASH_REMATCH, case blind under RE_MATCH_PCRE without
CASE_MATCH; `$PCRE_MATCH`/`$pcre_match` were jfsh's), zsh/regex (CASE_MATCH, KSH_ARRAYS,
BASH_REMATCH, multibyte offsets) and zsh/example (its builtin, `[[ -len ]]`, `[[ a -ex b
]]`, length() and sum(), the bound parameters, the GLOB_DOTS function wrapper). Every
builtin reads its options as zsh's execbuiltin (`ZOps`, `zsh_options` in
builtins/util.h). Older bugs fixed on the way: `${h[(I)…]}` and other subscript flags on
a special hash went to its element getter; `$commands[x]` after `hash x=…`; `$jobtexts`
etc. by job spec; `exec {fd}<&-` on an fd sysopen made ("used by shell"); compmatch's
match_str read bytes before the text it matched a suffix against (zsh's does, on its
heap), so `Matcher.WithTheOtherOptions` passed or failed with the heap's layout: the
copies it keeps have NULs around them now.
Counts: 848 probes, 1,696 runs: 1,612 as zsh, 1,054 fixed against main, 84 still different (listed under Still open; most are messages naming the function, PCRE2's wording, hash order, and the missing core builtins), 2 "regressions" that are one probe (`${#builtins}`: main's extra builtins had made its count equal zsh's by chance). M7's corpus: 1,652 probes, 0 regressions, 16 fixed. M9's and M8's pty, startup and history corpora (5,504 probes, and the 93 history round-trip cases): 4,959 as zsh, 16 fixed, the round-trips as before, 8 flagged that are timing (`PERIOD=1`, `MAILCHECK=1` and `TMOUT=1` probes land either side of a second; zsh itself gives either result from one run to the next).
Performance: `$parameters[x]` 10,000 times took over 30 s on main (each lookup made every
special's value) and 0.03 s now (zsh 0.02); `typeset`/`set` listings no longer make the
hidden values; `$commands[x]`, `${#commands}`, `${(k)functions}`, 1,000 styles with
10,000 zstyle lookups, `$EPOCHSECONDS`/`sqrt()`/strftime loops are within 0.01–0.02 s of
zsh. Tests: `ModulesM10Review.StartupStateAsZshF`, `ModulesM10Review.AutoloadBringsOneFeature`,
`ModulesM10Review.FailedAutoloads`, `ModulesM10Review.FeaturesListedAndToggled`,
`ModulesM10Review.AliasesAndDependencies`, `ModulesM10Review.ErrorsAsBinZmodload`,
`ModulesM10Review.ModuleParametersClash`, `ModulesM10Review.BuiltinsModulesAndLookup`,
`ModulesM10Review.ParameterTablesAssignable`, `ModulesM10Review.ParameterViews`,
`ModulesM10Review.ModuleSpecialsHideUnderLocal`, `ModulesM10Review.ZstyleAsBinZstyle`,
`ModulesM10Review.ZformatAsBinZformat`, `ModulesM10Review.ZparseoptsAsBinZparseopts`,
`ModulesM10Review.ZregexparseAsBinZregexparse`, `ModulesM10Review.StrftimeAsBinStrftime`,
`ModulesM10Review.MathfuncAsZsh`, `ModulesM10Review.SystemAsZsh`,
`ModulesM10Review.FilesAsZsh`, `ModulesM10Review.StatAsBinStat`,
`ModulesM10Review.RegexAndPcreConditions`, `ModulesM10Review.ExampleAsZsh`
(`tests/modules_m10_review_test.cpp`, each command's output, errors and status taken
from `zsh -f -c`); updated to zsh's values (most `Modules.*` tests had relied on the
auto-loaded modules or on jfsh's own builtins and parameters): `Modules.Zmodload*`,
`Modules.Mathfunc*` (`MathfuncAtan2OfOneOne` is `MathfuncAtanOfOneOne`),
`Modules.LetUsesMathfunc`, `Modules.Strftime*`, `Modules.EpochSecondsIsIntegerWithPositiveValue`,
`Modules.ParameterBuiltinsIncludesModuleContributed`,
`Modules.ParameterModulesIncludesAutoloaded`, `Modules.FilesAfterZmodloadBuiltinsExist`,
`Modules.ErrnosArrayByNumber` (was `ErrnosHashHasCommonEntries`), `Modules.Syserror*`,
`Modules.SysopenSysreadSyswriteSysseekRoundTrip`,
`Modules.SysreadTimeoutZeroOnEmptyPipe` (was `…ReturnsTwoOnEmpty`), `Modules.Zsystem*`,
`Modules.Example*` (`ExampleModuleFeatures` was `…DashMChecksMathFuncExists`),
`Modules.Pcre*` (`PcreMatchSetsMatch` was `PcreMatchSetsPcreMatch`), `Modules.Stat*`
(`StatDirectoryModeString` was `StatDirectoryTypeIsDirectory`),
`Modules.ZsocketIsNotAName` (was `ZsocketAliasForNetSocket`),
`Modules.IsAtLeastIsAFunctionNotABuiltin` (the three `IsAtLeast*` tests),
`Cond.RegexSetsMatchParameters`, `MathM5Review.ShellValuesAndFunctions`,
`Specials.EpochAndHistcmd`, `Interactive.TabCompletionAndHistoryKeys` (`ech` Tab is
ambiguous in zsh: echotc and echoti are autoloadable builtins). Ported from zsh, with its attribution and licence:
`src/modules/module.cpp`, `src/modules/datetime.cpp`, `src/modules/mathfunc.cpp`,
`src/modules/parameter.cpp`, `src/modules/zutil.cpp`, `src/modules/system.cpp`,
`src/modules/files.cpp`, `src/modules/stat.cpp`, `src/modules/pcre.cpp`,
`src/modules/regex.cpp`, `src/modules/example.cpp`.

**Review fixes, round 1.** A parameter mark whose module came without defining it is
zsh's zerr: the message, then the command line stops with status 1 (a subshell's too);
the math-function one returns its error through `MathFuncRegistry::find`'s Result
instead of a static stand-in. Assigning all of `$aliases`, `$galiases` or `$saliases`
first removes the aliases of that kind (zsh's setaliases); assigning `$commands` no
longer fills the whole command hash (set_array doesn't make a special's value unless
`+=` needs it). typeset on a mark: the name alone prints the name, `-r`, `+x`, `-g`
and a `local` in a function leave the mark and its module alone, a value or `-x`
loads it (zsh's export_param reads it); `unset 'name[sub]'` on a mark is zsh's
scalar subscript (position 0: "assignment to invalid subscript range", status 1, no
load). Unsetting either side of a tied special (`$module_path`/`$MODULE_PATH`,
`$fpath`, `$path`, …) unsets both, the array keeping its type, so an assignment to
either makes the pair again (`ParamHandlers::tied_set`; on main `unset fpath;
fpath=(…)` failed). whence, type, which and `command -v` pass over disabled builtins
and functions; a module loaded anew enables its builtins again, as zsh frees the
disabled node (toggling a feature keeps the mark). Added `bye`, `where` (whence -ca),
`unhash` (zsh's bin_unhash: -a, -s, -f, -d, -m, the command hash) and `ttyctl`
(-f/-u accepted; jfsh's editor sets the terminal up for each line). A module builtin
runs from a copy of its function, so one that unloads its own module (`zmodload -u`
from a `zstyle -e` value: a heap-use-after-free under ASan, zsh segfaults) keeps its
state until it returns. One lookup per module-builtin command (`resolve_builtin` with
a `marked` flag; `has_builtin` for is_builtin). The licence headers of datetime.cpp,
system.cpp, pcre.cpp and regex.cpp are now zsh's exactly (all ported files were checked
against zsh-5.9's sources and LICENCE); `break; case` switches (F3) and the
module.h layout (E8, E2). The M10 plan bullets that the review overturned are marked.
Tests: `ModulesM10Review.TypesetLeavesMarks`, `ModulesM10Review.TiedSpecialsUnsetTogether`,
`ModulesM10Review.CoreBuiltinsBecomeZsh`, and new cases in `…FailedAutoloads`,
`…BuiltinsModulesAndLookup` and `…ParameterTablesAssignable`. Round-1 counts: the 848 probes (1,696 runs) give 1,625 as zsh (1,612 before), 1,068 fixed against main; the two `${#builtins}` runs are still flagged (100, zsh 103, main's 102 by chance), and `sysread -t abc` once (a pipe race). The reviewer's 429 probes (m10rv1 p1–p14, s1) differ now only where listed under Still open, or in dlopen's text naming its module path. M7's corpus: 1,652 probes, 0 regressions, 20 fixed. M8's and M9's pty, startup and history corpora: 5,504 probes, 4,961 as zsh, 18 fixed, the 93 history round-trips as before; the 6 flagged are again the `PERIOD=1`/`MAILCHECK=1` probes and one `exit-trap-int` that was still alive when the driver stopped waiting (6 of 6 again as zsh). Run 6 times each, zsh and the branch both land either side: `period` zsh 4 runs/2 runs, branch 3/3; `mail-default`, `mail-mailpath-scalar` and `mail-dir` 4/2 or 3/3 in both. `tmout-notrap-empty` differs as on main (M9's).

**Review fixes, round 2.** The failed parameter autoload now has zsh's status in each
place zsh has its own: `(( ))` gives 2 and `let` 1 and the line goes on (execarith and
bin_let clear errflag), a subscripted `${name[1]}` goes on empty with 0 (getindex), an
external command's redirection fails just that command with 1 (zsh expands it in the
child), typeset/export of the mark return 1, and an EXIT trap that hit it makes the
shell exit 1 unless it called `exit N` (`ExecContext::lookup_error`, set by the hook).
(Round 2 also had `case` end with 0, `[[ ]]` fail, and any command that returned 0
while the line ended give 1: those were wrong, and round 3 replaces them with zsh's
rules, below.) `aliases=()` (and `galiases=()`, `saliases=()`, `set -A aliases`)
changes nothing, as setaliases returns at once; `+=` on a special hash adds to what
the table has (round 3: one pair at a time where the table can). Ties: `make_envp` brings a tied scalar's set flag up to date before it exports,
so `unset FPATH; export FPATH=/q` reaches the environment and `export FPATH; unset
fpath` leaves it out; unsetting one side of a user's tie (`typeset -T`) ends the tie
and both names go, as zsh's; a read-only other side refuses the unset (the message,
the line stops, status 0, as zsh); a tie's scalar reads the array past a `local -h`
of it, and a user's tie keeps to the array of its own scope (`ParamTable::tied_array`,
`mTies`); an unset `local -h` keeps hiding. A mark whose module doesn't load is tried
once per typeset or assignment (one "failed to load module" line, as zsh). `unalias
-m`/`unhash -am` that match nothing are status 1; `ttyctl` alone says whether the tty
is frozen; `unset 'mark[1+]'` reports the math error. Style: the remaining switches
(zstyle, zformat, zmodload) have their grouped labels and blank lines; RParseState,
Zoptdesc and Recursive are ordered without inner padding (-Wpadded on every struct
the branch adds shows only tail padding); the three long test lines are split. Tests:
new cases in `ModulesM10Review.FailedAutoloads`, `…ParameterTablesAssignable`,
`…TiedSpecialsUnsetTogether`, `…CoreBuiltinsBecomeZsh`, `…BuiltinsModulesAndLookup`
(a zstyle -e value that unloads zsh/zutil: `v 0`, where zsh segfaults), and
`Binary.FailedAutoloadInExitTrap`. Round-2 counts: the 848 probes as in round 1 (1,625 runs as zsh, 1,068 fixed, the same `${#builtins}` and `sysread -t abc` flags); the round-1 reviewer's 429 probes unchanged; the round-2 reviewer's 225 (m10rv2 q1–q8) differ in 11, each a function or `(eval)` naming its messages, a Still open item (named directories, `enable -p`, `typeset -p` of ties, hash order), the compiled-in modules ignoring an empty `$module_path`, or the two shells' own `$fpath`. M7: 1,652 probes, 0 regressions, 20 fixed. M8/M9: 5,504 probes, 4,959 as zsh, 17 fixed, the history round-trips as before, 5 flagged, all the `PERIOD=1`/`MAILCHECK=1` probes shown above to land either side of a second in both shells.

**Review fixes, round 3.** The failed autoload now follows zsh's errflag as one model
instead of per-site statuses. The hook raises it (`ExecContext::raise_lookup_error`:
`aborting`, `abort_line`, `lookup_error`) and, as zsh's zerr, leaves `$?` alone; a
sublist that starts with no error pending drops the mark, and so does
`end_trap_abort`, so it can't outlive its error; where zsh clears errflag one helper,
`take_lookup_error`, takes it back; each construct then gives the status zsh's code
gives (zsh 5.9: params.c getparamnode, exec.c execcmd_exec/execsimple/addvars,
loop.c execwhile, cond.c, math.c op/setmathvar, builtin.c bin_let, signals.c dotrap),
each probed against zsh:

| construct (after a failed autoload; `$?` before it 0 / 3) | zsh and jfsh (probed in round 4) |
|---|---|
| a word of a simple command (`echo $x`), `$(( x ))` | line ends; `$?` 1 / 3 (execcmd: `if (!lastval) lastval = 1`) |
| `${x:?msg}` | line ends, 1 / 1 (paramsubst's exit(1) after the silenced zerr) |
| assignment alone (`y=$x`, `y=$(exit 4)$x`) | line ends, 1 / 1 |
| prefix assignment of a builtin or function (`x=$x true`) | line ends, 1 / 1 |
| redirection of a command run in the shell (`echo hi > $x`, `command -v … > $x`, `{ … } > $x`) | line ends, 1 / 1 |
| prefix assignment or redirection of a forked command (`x=$x /bin/echo`, `/bin/echo > $x`, `command /bin/echo`, a disabled builtin, `> $x` alone) | the child fails, 1; the line goes on (also `${x?}` there) |
| `[[ … ]]` | the test on what the word kept (text after the failure in the same word is dropped: `[[ -z ${x}y ]]` is 0, `[[ x${x} = x ]]` 0), then the line ends |
| `[[ … ]] && …`, `[[ … ]] \|\| …` when the next part would run | 1 / 3 (execcmd for it) |
| `! [[ -n $x ]]` | 1 / 1 (no inversion under errflag) |
| `while`/`until` condition | stop: `$?` from before the loop, 0 on the first pass; go on: 1 |
| `case $x` | 0 / 0 (nothing matches under errflag) |
| `for i in $x`, `select i in $x` | 1 / 1 |
| `(( … ))` | 2, line goes on; no binary assignment after it, `x++` on it stores; a `$x` in its text evaluates nothing |
| `let x` | 1, line goes on |
| `${x[1]}`, `x[1]=v` | message, then goes on with 0 (getindex clears errflag) |
| typeset/export/read of the mark | 1 / 1 |
| `eval '…$x…'` | the eval ends, `$?` 1 / 3, the line goes on |
| the EXIT trap at the end | 1 when the script ran off its end; `exit N`/`return N` give N |
| a function's EXIT trap | the function returns 1, the caller goes on |

Assignment to a mark loads its module once and then takes the normal path (`exint=3+4`
is 7, `exint+=2` adds), the error assigning nothing; a mark whose module doesn't load
takes a scalar itself, or is replaced by an array, with one "failed to load module"
line. A module's parameter that isn't special (zsh/example's) becomes a plain one when
a value of another type is assigned; a special array takes a scalar as its one element
(`dirstack=x`); a special hash refuses a scalar ("attempt to set slice of associative
array"); `options+=(…)` sets only the pairs given. `make_envp` reads a tie's state
without changing flags. Tests: new rows in `ModulesM10Review.FailedAutoloads` (the
table above), `…ExampleAsZsh`, `…ParameterTablesAssignable`, and
`Binary.FailedAutoloadInExitTrap` (`return 4`, `false`). Round-3 counts: the 848 probes, 1,626 runs as zsh (sy one more), 1,069 fixed, the `${#builtins}` flag; the round-3 reviewer's 285 (m10rv3 r1–r16) went from 85 differing to 31: dlopen's path in the zsh/x messages, a function's or `(eval)`'s name in messages, zsh's blank line before xtrace output after `options[xtrace]=on`, `typeset -T` re-ties, `time`, `case ${x:bad}`, and the module messages a forked command's child repeats; round 1's 429 and round 2's 225 (11 differ) unchanged; M7: 1,652 probes, 0 regressions, 21 fixed; M8/M9: 5,504 probes, 4,959 as zsh, 16 fixed, the round-trips as before, 6 flagged: the `PERIOD=1`/`MAILCHECK=1` timing probes and `rand-p-s`, a three-digit `$RANDOM` the driver doesn't mask (3 of 3 reruns same).

**Review fixes, round 4.** Two regressions from round 3: `command` with -v/-V (or,
under POSIX_BUILTINS, before a builtin) runs in the shell, so `runs_forked` reads
command's options; and a typeset that changes the type of a module's parameter that
isn't special (`typeset -A exarr`) now drops its handlers, as zsh replaces the
parameter. The failed autoload drops the rest of its word (`${x}y` keeps nothing after
it, `x${x}` keeps the `x`) and `(( ))`/`$(( ))` evaluate nothing once it is raised;
`case` gives 0; the next part of a `&&`/`||` that would run gives 1 if `$?` is 0; `!`
doesn't invert; `select` and a builtin whose assignment failed (`read exnosuch`) give
1; a redirection of a command run in the shell sets 1 whatever `$?` was; `${x:?msg}`
adds no message and gives 1. The forked child exits before its xtrace line; a forked
failure sets `$_` from the words. The table above is now the probed one: every row run
from `$?` 0 and 3 against zsh (scratchpad m10/table.py, 41 rows × 2, all the same).
Tests: rows in `ModulesM10Review.FailedAutoloads` and `…ExampleAsZsh`. Round-4 counts: the 848 probes as in round 3 (1,626 runs as zsh, 1,069 fixed); the round-4 reviewer's sets (m10rv4 e1, e2, t1–t3, 931 probes, each as -c and as a script) show 0 regressions against main, and their remaining behaviour differences are the pre-existing core-error items now under Still open, the forked command's expansions done in the parent, `time`/`coproc`, and `aliases+=`; m10rv1, m10rv2 (11) and m10rv3 (31) unchanged; M7: 1,652 probes, 0 regressions, 21 fixed (`times` is clock noise); M8/M9: 5,504 probes, 4,959 as zsh, 17 fixed, the round-trips as before, 8 flagged, all timing: `PERIOD=1`/`MAILCHECK=1`, a three-digit `$RANDOM`, and vi `R-mode`'s cursor (4 of 4 reruns same as zsh).

**Review fixes, round 5.** A command of only redirections forks only when zsh's
execcmd_exec would: `fork_kind` (replacing runs_forked) gives "no command" after a
precommand modifier (`noglob`, `-`, `command`, bare `builtin`), under CSH_NULLCMD or
with `$NULLCMD` empty, and then no redirection is expanded before "redirection with no
command" (round 6: one parser and one decision for this, below); it runs in the shell under SH_NULLCMD or when `$NULLCMD` (`$READNULLCMD` for
a lone `<`) is a builtin or function, and forks otherwise (a regression from round 3,
which forked for every such command). After a failed autoload the kept part of a word
gets no `~`, `=` or glob expansion (zsh's prefork under errflag). Rows in
`ModulesM10Review.FailedAutoloads`. Counts: table.py 82 of 82 as zsh; m10rv5 (w1–w6,
cmd; 166 probes, -c and script, -m) 0 regressions, the behaviour differences left being
the Still open core-error statuses (`(exit 3); : ${x:bad}` keeps 3 in zsh) and `hash
-d`; m10rv4 (931) 0 regressions, unchanged; m10rv1–3 unchanged; the 848 probes as
before (1,626 runs as zsh, 1,069 fixed); M7 1,652 probes, 0 regressions, 21 fixed.

**Review fixes, round 6.** Round 5's `fork_kind` read the precommand words its own way
(after `command`, a `-`/`noglob`/`nocorrect` was one more modifier and `exec` ran in the
shell), so where it said "no command" exec_simple ran a command with its redirections
unexpanded (`command noglob > f$(echo X)` made `f$(echo X)`). Now one parser,
`parse_precommands`, reads the modifiers for both; `expand_command` hands its decision
(`ForkKind`) to exec_simple, which reports "redirection with no command" (and "no such
builtin") from it, so a redirection is never used unexpanded; one `null_command` picks
`$NULLCMD`/`$READNULLCMD`/`:`. Without POSIX_BUILTINS the word after `command` is an
external name (forks); under it a builtin runs in the shell, and `noglob`/`-` after
`command` are modifiers (`nocorrect` is a reserved word only where the parser takes
it), and so is `builtin` (round 7). `builtin name` with no such builtin reports it before any
redirection is expanded and goes on with 1 (`builtin /bin/echo > ${nox?}` too). Rows in
`ModulesM10Review.FailedAutoloads`. Counts: the reviewer's m10rv6 (n1–n5, 297 probes, -c and script, -m) 0 regressions, the differences left listed under Still open; m10rv5 and m10rv4 0 regressions, unchanged; m10rv1–3 unchanged; table.py 82/82; M7 1,652 probes, 0 regressions, 21 fixed (an intermediate build that also took `nocorrect` after another modifier for one showed 26 regressions there, so it doesn't: zsh's `nocorrect` is a reserved word only); the 848 probes as before but for the `sysread -t abc` pipe race.

**Review fixes, round 7.** Under POSIX_BUILTINS `command builtin echo > ${nox?}` was taken
for an external command (the line went on); `fork_kind` now settles `builtin` first,
after `command` too: an enabled builtin runs in the shell, else "no such builtin".
`parse_precommands` reads a `const` vector and returns the index of the command word, so
`fork_kind` copies nothing and exec_simple drops the modifiers itself; `fork_kind` runs
only for a command with redirections (a 200,000-iteration loop is 2.39 s on main and on
the branch, zsh 2.20 s). Rows in `ModulesM10Review.FailedAutoloads`. Counts: m10rv7
(a1–a7, 331 probes, -m) 0 regressions; m10rv4–6 0 regressions, unchanged; table.py 82/82; r6.py as round 6; M7 1,652 probes, 0 regressions, 21 fixed. The remaining m10rv7 differences are the Still open items below and assignments in a forked command's redirection (`> ${x::=f}`) staying in the parent.

**M10z — done** (branch `jfsh-m10z-zcompile`): `zcompile` and `.zwc` files, as
zsh 5.9's dump files (Src/parse.c), in src/exec/zwc.cpp and include/jfsh/exec/zwc.h.
- `zcompile [-U] [-z|-k] [-R|-M] file [name …]`, `-c`/`-a` [`-m`] from the shell's
  functions and `-t file [name …]`: bin_zcompile's option checks and messages ("illegal
  combination of options", "too few arguments", "functions will use zsh style
  autoloading"), build_dump (`zcompile file` writes `file.zwc`, a `.zwc` name alone
  gives `name.zwc.zwc`; `-k`/`-z` among the files change the style of those after;
  "can't open file", "can't read file" after the parse error at the file's line, "can't
  write zwc file"; the old file is unlinked first, the new one is 0444 and removed again
  on an error), build_cur_dump/cur_add_func ("no functions", "unknown function", "bad
  pattern", "function is not loaded", "function is already loaded", "can't load
  function"; a ksh-style autoload loaded but not run is stored ksh style, an autoloaded
  one is its file, parsed with its `-U`), and the `-t` listing (`zwc file (read|mapped)
  for VERSION`, the names as given; with names, status 1 when one is missing).  Aliases
  are expanded at compile time unless `-U`.
- Reading back: zsh's getfpfunc/try_dump_file for each `$fpath` element (an element
  ending in `.zwc`, else the digest `dir.zwc` when it is as new as `dir/name` and
  `dir/name.zwc`, then `dir/name.zwc` when as new as `dir/name`; the same second counts
  as newer), also for `autoload /dir/name`; the style recorded with `-k`/`-z` comes
  before KSH_AUTOLOAD and autoload's `-k`/`-z`, a file of just `name() { … }` still
  defines the function.  `.`/`source` and the startup files run `file.zwc` when it is as
  new as `file` (try_source_file), as a whole, in eval context `filecode`; a path with a
  slash may name only the `.zwc`.  `autoload -w file[.zwc]` marks each function in it for
  autoloading as a new function (a defined one too) with the flags given, loaded at once
  with `+X` (dump_autoload); its errors are zsh's.
- Format (decision for this milestone): zsh's header layout, so each shell refuses the
  other's files cleanly (FD_MAGIC, the flags/other word, a 40-byte version field, then
  zsh's per-function descriptions: start, len, npats 0, strs, hlen, flags | name tail
  << 2, the name padded to a word), then jfsh's own serialized `CompiledProgram` per
  function (word count, string count, line_base, a redir_body flag, an FNV-1a checksum;
  the wordcode, its line map, the string lengths and bytes), in the writer's byte order
  only (the "other" offset points at the end).  The version string is
  `jfsh-<PROJECT_VERSION>-zwc<ZWC_FORMAT>-<hash>` (e.g. `jfsh-0.1.0-zwc1-bf0921d4`): the
  hash is the first 8 hex digits of a SHA-256 over the files that define the wordcode
  and its serialization (core/wordcode.h, parser/parser.h, parser.cpp, exec/zwc.h,
  zwc.cpp; CMake's JFSH_ZWC_LAYOUT_FILES, configure dependencies, defined for zwc.cpp
  alone), so any build that changes them refuses older files even if ZWC_FORMAT
  wasn't raised; `Zcompile.SerializedFormIsStable` is a golden check of the bytes.  Messages and `-t` show a jfsh version as it is and zsh's as `zsh-5.9`:
  `zwc file has wrong version (zsh-5.9): f.zwc` for `-t`/`-w`, silently passed over for
  the source in fpath and `.` lookups (zsh's own and compinit's `.zwc` files keep
  working next to their sources); zsh reports jfsh's as `wrong version
  (zsh-jfsh-0.1.0-zwc1)`.  Every offset and length is checked against the file (header
  entries, name NULs and tails, body bounds, string lengths, trailing padding, npats and
  strs against the body), opcodes must be known, string indexes in range and the
  program have the parser's layout: a verifier walks wordcode.h's grammar (each list,
  sublist and compound skip, pipeline count, argc, WC_WORDS and typeset count inside
  its construct, the operands that are strings WC_STRING, redirection types known, a
  `for`/`select`/named function with at least one name, a typeset with its command
  name first, compound commands nested at most 2500 deep (counted once per construct;
  zcompile says "can't write zwc file" rather than write what would be refused, and
  jfsh itself runs out of stack from a source nested about 4000 deep), `[[ ]]` trees
  walked without recursion as the executor does); the checksum catches what was cut
  short, overwritten or bit-flipped.
  A damaged file is "invalid zwc file" to `-t`/`-w` and passed over by the lookups.
  Headers are cached by path with the file's dev, inode, size, mtime and ctime, a
  name index for lookups, and the body read through the same fd (2000 functions from
  one digest: 0.04 s, as from their files).
- Tests: `Zcompile.*` in tests/zcompile_test.cpp (options, listing, write errors,
  source, digests, per-function files, styles, `-c`/`-a`/`-m`, `-U`, a round trip of
  every construct through autoload and `.` compared with the source, `autoload -w`,
  zsh's and later versions' files, serialization, and files cut at every length, with
  bytes changed and of random bytes; words changed with the checksum made again, the
  structure check over zsh's whole function library, a golden serialization, startup
  files that are only their `.zwc`, `autoload -w` of a TRAPxxx, `autoload /name`).
  zsh-compat-check reports `zcompile` as "no effect" (jfsh's format replaces zsh's file
  of that name) and a `.zwc` elsewhere too (zsh's files are passed over).  Compared with zsh 5.9
  on 18 scenario scripts (about 150 commands) run by both shells: the same but for the
  hash-table order of `-c`/`-m`, a pre-existing parser difference (`echo (` is a parse
  error in jfsh, a bad pattern at run time in zsh), and the startup files' pre-existing
  `$ZSH_EVAL_CONTEXT` (`toplevel:filecode` where zsh has `filecode`, as for `file`).
- Different from zsh on purpose: `zcompile -c` of `f() { … } > file` keeps the
  redirections (zsh's dupeprog of the body loses them); see Still open for the rest.

**M10z review fixes, round 1.** Startup files are read when only their `.zwc` exists
(source_if_exists, as zsh's source() tries try_source_file first); the structure check
above (a `.zwc` with one word changed and its checksum made again crashed jfsh with
SIGBUS) and load_autoload's `name() { … }` check reading code[4]/[5] only when they are
WC_WORDS and WC_STRING; the layout hash in the version string; `autoload -w` doesn't
make a TRAPxxx the trap (dump_autoload has no settrap); `autoload /name` looks in `/`
and `/.zwc`, not `.zwc` in the current directory; headers cached (above);
zsh-compat-check notes `zcompile`.

**M10z review fixes, round 2.** The structure check took a `for`/`select` with no names
(`WC_WORDS(0)`, which the parser never writes): `select` read `names[0]` of an empty
vector, `for` stepped by 0 and never ended.  Names are now required, and an audit of what
the executor assumes of what it reads found two more: a typeset's command name (first
item, a string) and a named function's names; pipeline stages, case arms and patterns,
`if` branches, cond operands and redirections are taken in any number, and arbitrary
strings are what source text gives anyway.  `wc_pipe_stderr` (and the parser's `|&`
mask) no longer shift by 32 or more for a pipeline of more than 19 stages.  Nesting is
counted once per compound command (2500, was 1000 at two per level, so 500 nested
`{ }` from a `.zwc` were refused), and zcompile refuses what wouldn't read back.
`Zcompile.StructureIsChecked` now prints (function_text, program_text) and runs each
mutant the check lets through (570) in a child with a 0.3 s limit: none dies of a
signal; the 18 still running are loops the change made (`until false`, `while :`, a
`for ((…))` step that doesn't advance).  `Zcompile.LoopsNeedNames` has the review's
files.  The review's fuzz.py on an ASan+UBSan build (35,690 mutants of two programs):
its 77 flagged runs are 65 such loops and 12 stack overflows from self-recursion the
change made (`: () { … : … }`, a function calling itself), which overflow ASan's stack
from source too (`f() { f }; f`); every one was checked by deparsing it.  hfuzz.py
(708 header mutants and truncations): 0.  Under ASan the executor overflows its stack
running 600 nested `{ }` from source as from a `.zwc` (not M10z's).

**M10z review fixes, round 3** (tests only).  `Zcompile.NestingLimit`: 2500 nested
`{ }` compile and run from the `.zwc` alone; 2501 give `can't write zwc file: d.zwc`,
status 1, no file.  `Zcompile.FunctionsAndTypesetsNeedTheirNames`: a named function
with `WC_WORDS(0)`, a typeset whose first item is an assignment and an empty typeset
refused, each beside the program taken.  `Zcompile.LongPipelinesKeepTheirFirstStderrPipes`:
25 stages with `|&` after the 1st and the 22nd, run, shown by `functions` and through
a `.zwc` (the 22nd a plain `|`, as above), so a UBSan build sees the shift guard.
StructureIsChecked's children are waited for each millisecond with `waitid(WNOWAIT)`,
their process group killed before they are reaped (no recycled id signalled), 0.2 s
each: 6 s, was 14.

**Still open** (moved to follow-up work; not blocking M10 "done"):
- Still different from zsh, on purpose or for want of the shell feature: modules are
  compiled in, so `module_path=()` doesn't stop `zmodload zsh/x` and a dlopen'd module
  has no features; zsh/rlimits has no `limit`/`unlimit`, zsh/compctl no `compcall`,
  zsh/watch no `WATCH`/`watch` (so zsh's marks for them aren't made); jfsh has no
  disabled aliases, reserved words or pattern characters, nor named directories
  (`$dis_aliases`, `$dis_galiases`, `$dis_saliases`, `$dis_reswords`, `$dis_patchars`
  and `$nameddirs` are empty); `$jobdirs` is `$PWD` (jobs keep no directory);
  `$userdirs`/`$usergroups` list every user and group, as zsh built with getpwent does
  (macOS's /bin/zsh lists none); hash-table order of `${(k)…}` (jfsh's are sorted;
  arrays such as `$reswords` follow zsh's order); PCRE2's error messages; a zstyle
  pattern with an unbalanced `(` isn't refused; zsh's messages from a function name
  their function (`f: Can't add module parameter …`).
- M10z leftovers (see **M10z — done** above): `zcompile -c`/`-a`/`-m` take the
  functions in name order where zsh walks its hash table (so with several errors
  the first reported, and the order `-t` lists, can differ); `-M` records the flag
  but the file is read, not mapped; the default `(mapped)` comes from jfsh's file
  size, not zsh's; no copy in the other byte order is written.  Not M10z's, seen
  while comparing: `autoload -X` at a script's top level is zsh's "invalid option(s)"
  (status 1, the script goes on), jfsh's "bad autoload" (the script ends).  A
  pipeline of more than 255 stages overflows WC_PIPE's 8-bit count in the parser
  (zcompile refuses such a file, as it doesn't read back).  `|&` after a pipeline's
  19th stage is a plain `|`, at run time and in `functions` (WC_PIPE has 19 mask bits;
  zsh pipes stderr).  Both pre-existing.
- The other core builtins jfsh lacks: zsh/compctl's `compcall` (`getln`, `pushln`,
  zsh/rlimits' `limit` and `unlimit` came in M18, `suspend` before), so its feature
  list and `$builtins` are short of it.  jfsh's own `_command_names`, `_directories`, `_files` and
  `compdef` builtins (compsys helpers zsh has as functions) are in `$builtins` and
  `whence -w`, which `zsh -f` has none of.
- `functions -M` / `+M` (user math functions calling a shell function, the value of
  the last arithmetic it evaluates: zsh's lastmathval, which jfsh's evaluator doesn't
  keep); zsh/watch's `log` is status 1 where zsh's is 0 (M11).
- zsh/parameter corners: `functions[f]='echo ('` defines f in zsh (its parse error
  comes when f runs), jfsh refuses it; `aliases+=(…)` (and `galiases+=`,
  `saliases+=`) in zsh empties the aliases of that kind and adds nothing (its
  augmenting assignment to a special hash), jfsh keeps them and adds the new ones;
  `commands+=(…)` doesn't fill the whole command hash as zsh's does.
- Found here, outside M10: `${(v)h[(I)pat]}` gives keys, not values; `typeset -x` in
  a function shows `-local` in `$parameters`, zsh doesn't; KSH_ARRAYS doesn't make
  `$a[0]` the scalar `$a` and a literal `[0]`; `typeset -Z`/`-L`/`-R` aren't
  implemented (so `$parameters` has no `right_zeros`, `left`, `right_blanks`);
  `enable -p` lists no pattern characters; zsh/zleparameter's `$widgets` lacks
  `hide-hideval` in its type (M11); `typeset -p` of a tied pair prints plain
  `typeset FPATH=…`/`typeset -a fpath=(…)` where zsh prints `-T`/`-aT`; `typeset -U
  path; PATH=/a:/a` drops the repeat (zsh keeps it); `disable -f` lists names, zsh
  the definitions; `${x?}` in a here-string of a builtin or a `{ … }` goes on (zsh
  stops the line); `case ${x?} in …`/`case ${x:bad} …` end with 1 (zsh's case gives
  0); jfsh's other expansion errors (`${x:bad}`, `${(Q}`, `$((1+))`, `$((1/0))`) set
  `$?` to 1 where zsh's zerr leaves it (`typeset y=${x:bad}`, `until [[ -z ${x:bad} ]]`:
  zsh 0), and `(( ${(Q} ))` gives 1 (zsh 2); such an error (or NOMATCH) in the
  redirection of `{ … }` or `function { … }` goes on with 1 where zsh ends the line,
  and NOMATCH in an external command's words (`/bin/echo /nonexist*zz`) ends the line
  where zsh's child globs and fails with 1 (`time`/`coproc` the same); `builtin
  command /bin/echo > ${nox?}` ends the line, zsh goes on; `exec -q`, `exec -c`/`exec -a
  z` with no command are run (zsh: "exec requires a command to execute"); `builtin
  builtin > f` and `builtin noglob > f` run (zsh: "redirection with no command"); `x=1
  command > f` and `command -p noglob > f` don't create f (zsh's child opens it before
  it fails); a here-string's error in a forked command leaves `> f` unopened; `echo foo
  | < in` and `< in < in` don't copy the pipe/both inputs as zsh's cat does; `local -h
  NULLCMD=` in a function is "redirection with no command" (zsh uses the global); a
  function named `command`/`builtin`/`noglob`/`exec` doesn't shadow the modifier, and
  `disable builtin`/`exec`/`noglob` leaves it working (zsh: command not found);
  `builtin noglob echo *`, `exec noglob echo *` and (POSIX_BUILTINS) `command noglob
  echo *` still glob; `setopt posixbuiltins; command f` runs function f (zsh: command
  not found); `x=1 builtin` doesn't keep x; `exec exec echo hi` is "command not found:
  exec"; `exec -a "" cmd` and `exec -a foo -l cmd` give the wrong argv0; `echo hi |
  builtin cat` is 1 (zsh 0); `setopt posixbuiltins; command -p cd /` doesn't cd; a
  `noglob` command's redirection targets aren't globbed; a builtin's autoload mark
  brings its module in after the redirections are expanded, zsh before; `typeset -T FOO bar` on a FOO already tied is accepted (zsh: "can't tie
  already tied scalar"), `typeset +T` doesn't untie.  (`time cmd` and `coproc cmd` parse
  since M17a and M19a.)
- A forked command's own expansions are done in jfsh's parent, so what they change
  stays (a module they load, a mark they use up) where zsh's child takes it away;
  `XX[1]=v` on a mark whose module doesn't load tries it twice more than zsh.
  `Computil.ComptagsAndComptry` fails when run in one process after the `Matcher.*`
  tests (`--gtest_filter='Matcher.*:Comp*'`), on main too; ctest runs it alone.
- A loadable `.so` example (today the module ABI runs through compiled-in
  `RegisterFn` callbacks; the `dlopen` path exists but has no in-tree
  test target).  Lands with the M11 external-module work.

(The plan below is M10's as first written; where it says otherwise, the review block
above is what landed: `atan2`/`pow` aren't zsh/mathfunc's, `is-at-least` is zsh's
`$fpath` function, `$errnos` is an array, zsh/pcre sets `$MATCH`/`$match`, and there
is no `zstat` alias.)

**Framework**
- Wire `ModuleManager` into `Shell`/`Executor`; own it on `ExecContext`. Expose
  `$module_path` (default `/usr/lib/zsh/$ZSH_VERSION`, plus jfsh's own module
  dir, configurable via `JFSH_MODULE_DIR` CMake cache). Walk it to resolve
  `zsh/x` → `$module_path/zsh/x.so` / `.bundle` / `.dylib`.
- `zmodload [-abcdeFiIlLmpuUR] [-A|-R alias=name] [name [params…]]`: load,
  unload, list (`-L` in sourceable form), features (`-F`, `-l -F`), aliases
  (`-A`, `-R`), autoload builtins (`-a`, `-ab`, `-ac`, `-ap`), parameters
  (`-p`), conditions (`-c`), math functions (`-f`), unload with `-u`. Match
  zsh's error wording (`failed to load module: x`, `no such feature: y`).
- Module ABI: a C API — `boot_<module>`, `cleanup_<module>`, `features_<module>`,
  `enables_<module>`, `finish_<module>`. Built-in modules link into the binary
  and register through the same table as loaded ones, so a jfsh built without
  `dlopen` support still has every shipped module available. Loaded builtins
  are visible to `whence`, `which`, `builtin`, `hash`, `type`, `command -v`.
- Decision recorded in code: shipped modules are compiled in by default; the
  `dlopen` path is for third-party modules only. A CMake option
  `JFSH_MODULES_STATIC=ON|OFF` picks.
- `autoload` finds module-provided functions through `$fpath` once
  `zsh/parameter` (below) exposes it.

**Core modules** (each compiled in; each also loadable at runtime)
- `zsh/datetime`: `strftime [-rs] fmt [epochtime]`, `$EPOCHSECONDS`,
  `$EPOCHREALTIME`, `$epochtime` array. Wire the existing specials through
  the module's parameter table so `unset` drops them as zsh does.
- `zsh/mathfunc`: zsh's mftab (`abs acos acosh asin asinh atan atanh cbrt ceil
  copysign cos cosh erf erfc exp expm1 fabs float floor fmod gamma hypot ilogb int
  isinf isnan j0 j1 jn ldexp lgamma log log10 log1p log2 logb nextafter rint scalb
  signgam sin sinh sqrt tan tanh y0 y1 yn`) and `rand48`.
- `zsh/parameter`: expose shell state as live associative-array / array
  parameters. Each of these must read through to the live table: `$parameters`,
  `$commands`, `$functions`, `$dis_functions`, `$aliases`, `$dis_aliases`,
  `$galiases`, `$dis_galiases`, `$saliases`, `$dis_saliases`, `$builtins`,
  `$dis_builtins`, `$reswords`, `$dis_reswords`, `$patchars`, `$dis_patchars`,
  `$options`, `$modules`, `$widgets`, `$jobdirs`, `$jobstates`, `$jobtexts`,
  `$nameddirs`, `$userdirs`, `$history`, `$historywords`, `$funcstack`,
  `$funcfiletrace`, `$funcsourcetrace`, `$functrace`. Needed by compsys
  (`_arguments`, `_describe` scan these).
- `zsh/zutil`: `zstyle [-eLs delim name param|…]` with pattern contexts;
  `zformat -f var spec args…` and `zformat -a var sep key=val…`;
  `zregexparse [-c] [-d] [-A arr] [-M arr] subject regex`;
  `zparseopts [-D] [-K] [-M] [-E] [-F] [-A arr] [-a arr] spec…` with
  `name+=` / `name:` / `name:-` / `name::` forms. (`zcompile` is M10z, done; `is-at-least` is zsh's
  `$fpath` function.) Needed by compsys and every non-trivial zsh script.
- `zsh/system`: `syserror [-e var] [-p prefix] errno`, `sysopen -o flags
  -u fd file`, `sysread [-c count] [-i fd] [-o fd] [-s size] [-t secs]
  [name]`, `sysseek [-u fd] [-w start|end|current] offset`, `syswrite
  [-c count] [-o fd] data`, `zsystem flock [-t secs] [-f fd] [-r] file`,
  `zsystem supports feature`, the `$errnos` array, `$sysparams`.
- `zsh/files`: builtin `chmod`, `chown`, `chgrp`, `ln`, `mkdir`, `mv`, `rm`,
  `rmdir`, `sync`. Register through the module so they override the externals
  only when enabled, as zsh does.
- `zsh/stat` (builtins `zstat` and `stat`): `zstat [-glLnoNrstT] [+element] [-A arr | -H
  hash] file…` with every stat field; a format string with zsh's placeholders.
- `zsh/pcre`: `pcre_compile [-aimsx] pattern`, `pcre_study`,
  `pcre_match [-b] [-v var] [-a arr] [-n offset] string`, `$MATCH`,
  `$match`, `$ZPCRE_OP`; `[[ string -pcre-match pattern ]]` condition (wired into
  `[[ ]]` in M14). Uses PCRE2.

**Tests**
- `tests/modules_test.cpp`: `zmodload` listing, loading, unloading, aliases,
  autoload, `-F`, dependencies, and failure wording.
- One test file per core module (`tests/modules/datetime_test.cpp`,
  `mathfunc_test.cpp`, `parameter_test.cpp`, `zutil_test.cpp`, `system_test.cpp`,
  `files_test.cpp`, `stat_test.cpp`, `pcre_test.cpp`) with expected output from
  `zsh -f -c` captured once zsh is installable on the test host (today it is
  not; the sanitizer/clang/g++ test matrix still applies).

### M11. Specialized modules [modules/*]

The modules that round out zsh's feature set but aren't required by the core
runtime. Each lands with its own tests; group ordering is suggested, not
required.

**Phase 11a — done** (branch `jfsh-m11a-small-modules`): four small
POSIX-only modules, each registered but not auto-loaded.
- `zsh/langinfo`: `$langinfo` associative array over `nl_langinfo(3)`,
  ~55 standard items (`CODESET`, `D_FMT`, `T_FMT`, `AM_STR`, `DAY_1`…
  `DAY_7`, `ABDAY_*`, `MON_*`, `ABMON_*`, `ERA_*`, `RADIXCHAR`, `YESEXPR`,
  `NOEXPR`, `CRNCYSTR`, `ALT_DIGITS`).  Getter re-queries `nl_langinfo`
  on every lookup so `setlocale()` changes are live.
- `zsh/zselect`: `zselect [-A arr] [-t centisec] [-r fd…] [-w fd…] [-e fd…]`
  wrapping `pselect(2)`; the following-fd convention switches among read
  / write / except sets with `-r` / `-w` / `-e`.  With `-A`, ready fds
  land as `r:N` / `w:N` / `e:N` array entries; without, they go to stdout.
  Returns 1 on timeout, 2 on EINTR.
- `zsh/net/socket`: `zsocket -l path` (listen), `zsocket path` (connect),
  `zsocket -a listenfd` (accept), `zsocket -d fd` (close), all for
  AF_UNIX streams; stores the resulting fd in `$REPLY`.  `zsh/socket` is
  registered as an alias (zsh's historical name).
- `zsh/zleparameter`: live `$widgets` (name → `"builtin"` / `"user:FUN"`
  / `"alias:TARGET"`) and `$keymaps` (sorted array) off the shell's
  `Zle` object, so compsys and ZLE theme functions can introspect.
  Supersedes `zsh/parameter`'s stub `$widgets` when loaded.

15 new tests (134 total in `tests/modules_test.cpp`).

**Phase 11b — done** (branch `jfsh-m11b-remaining-modules`): every
remaining module, each registered but not auto-loaded (`zmodload NAME`).
- Networking: `zsh/net/tcp` (`ztcp` connect / `-l` listen / `-a [-t]`
  accept / `-c [-f]` close / `-d fd` / `-L` list, IPv4 and IPv6 through
  getaddrinfo); `zsh/zftp` (named sessions; open, login/user, params, cd,
  cdup, dir, ls, get, getat, put, putat, append, appendat, delete, mkdir,
  rmdir, rename, remote, local, type/ascii/binary, mode S, quote, site,
  close/quit, test, session, rmsession; passive data connections; ASCII
  CRLF conversion; `$ZFTP_*` parameters, `$ZFTP_VERBOSE`, `$ZFTP_TMOUT`).
  `zsh/socket` stays the alias of `zsh/net/socket` from Phase 11a.
- Terminal: `zsh/terminfo` (`echoti` with tparm arguments, `$terminfo`)
  and `zsh/termcap` (`echotc` with tgoto arguments, `$termcap`) over
  (n)curses, sharing one `term_setup()`; `zsh/curses` (`zcurses` init,
  end, addwin, delwin, refresh, touch, move, clear, position, char,
  string, border, attr, bg, scroll, input, timeout, mouse (accepted),
  querychar, resize; `$ZCURSES_COLORS`, `$ZCURSES_COLOR_PAIRS`,
  `$zcurses_windows`, `$zcurses_attrs`, `$zcurses_colors`; newterm() so a
  bad terminal is an error, not an exit); `zsh/nearcolor` (a
  `truecolor_mapper` hook in prompt.cpp maps `#rrggbb` to the nearest of
  256 colours, or 16 when `$TERM` / terminfo has fewer).
- Data: `zsh/mapfile` (`$mapfile` read / write / `+=` / unset per key,
  keys = regular files in `$PWD`); `zsh/db/gdbm` (`ztie -d db/gdbm -f
  file [-r]`, `zuntie [-u]`, `zgdbmpath`; GDBM when found, else libc's
  dbopen() hash (20p), else the system ndbm, else stubs); `zsh/param/private` (`private`, PM_PRIVATE; `zsh/private` is an alias).
  (`zsh/regex` was done in M10 polish.)
- Process and ZLE: `zsh/zpty` (replaces the core "not implemented"
  stub: `-e`, `-b`, `-d`, `-w [-n]`, `-r [-mt] [param [pattern]]`, `-t`,
  `-L`; the command runs in a forked copy of the shell under forkpty);
  `zsh/zprof` (calls, total / self time, caller→callee arcs, `-c`);
  `zsh/attr` (zgetattr / zsetattr / zdelattr / zlistattr, `-h`, macOS
  and Linux xattr APIs); `zsh/cap` (cap / getcap / setcap with libcap on
  Linux, "not supported" elsewhere); `zsh/deltochar` (delete-to-char,
  zap-to-char, with numeric and negative arguments); `zsh/compctl`
  (full flag syntax parsed; -f -/ -c -v -a -A -B -F -o -u -e -b -k -g -K
  -P -S -X complete through the completion engine; `-L`, `+ cmd`; `-x`
  and `+` alternatives say `unsupported option`); `zsh/clone` (`clone
  tty`); `zsh/watch` (`$watch` with all / notme / user@host%line
  patterns, `$WATCHFMT` escapes incl. `%(a.x.y)`, `$LOGCHECK`, `log`,
  utmpx); `zsh/newuser` (`zsh-newuser-install [-f]`: quit / blank rc /
  starter `.jfshrc` with one of four prompts; main() runs it for an
  interactive shell with none of the user startup files).

Core support that came with them:
- Subscripted assignment `name[sub]=value`, `+=`, `name[i]=(…)` slices,
  a character of a scalar; the lexer keeps blanks inside the subscript
  (`h[a b]=1`).  (Was the TODO(exec/assign) in executor.cpp.)
- `ParamHandlers::get_elem / set_elem / unset_elem` so `${h[k]}`,
  `h[k]=v` and `unset 'h[k]'` touch one key of a special association;
  `ParamTable::lookup_raw`, `ParamTable::unset_element`.
- `PM_PRIVATE` in ParamTable lookups; `private` parses as a typeset
  command.
- `ExecContext::hooks` (function entry/exit, before-prompt) and
  `ModuleFeatures::on_unload`; `Zle::module_widgets`; module builtins are
  now seen by `whence`, `builtin`, `$builtins` (Executor::is_builtin /
  call_builtin / builtin_names).

36 new tests in `tests/modules_m11_test.cpp` (plus `Editor.DeltocharWidgets`
in `editor_test.cpp`), 615 in all.

**Review fixes** (branch `jfsh-m11-review`): each module compared with zsh 5.9
by three-way probes (zsh, main, branch) and its builtins and parameters ported
from zsh's C, with zsh's licence notice at the top of each file.
- zsh/zselect: zsh's bin_zselect: ready fds go to `$reply` (or `-a array`) as
  `-r 3 -w 4`, or to `-A assoc` as fd → "rw"; options and fds may be run
  together (`-r3`, `-t5`); zsh's messages (expecting file descriptor, garbage
  after …, number expected after -t, invalid array name, error on select); no
  fds is no error.
- zsh/net/socket: `-d fd` is the target descriptor (it closed one), refused
  when the shell uses it ("in use by the shell"); a listener moves to 10 or
  above; `-t` for `-a`; zsh's `-v` lines and messages; a long path is cut as
  zsh's strncpy cuts it.  `movefd`, `note_module_fd` and `fd_in_use_by_shell`
  are in `modules/support.h`, with `set_aparam` / `set_hparam`.
- zsh/langinfo: zsh's item list and order; the hash isn't read-only but its keys
  are (`langinfo[k]=v` and `unset 'langinfo[k]'` say "read-only variable: k",
  `langinfo=(…)` and `unset langinfo` do nothing); PM_HIDE|PM_HIDEVAL; each
  read brings the C locale up to `$LANG` / `$LC_ALL` / `$LC_*` (zsh's
  setlang/lcsetfn; LC_NUMERIC stays C).  `ParamHandlers::readonly_elem` is now
  honoured by `unset` and `ParamTable::unset_element` too.
- zsh/zleparameter: `$widgets` / `$keymaps` are hide-hideval specials.
- zsh/param/private: assigning a name only a caller's private holds, or one's
  own private after `unset`, is "NAME: can't change parameter attribute"
  (`ParamTable::private_blocks`); `private` of a name already local here or of
  a special is "can't change scope of existing param"; at the top level it is
  `typeset`; `${(t)}` shows `-hide-special`; `typeset -p` leaves privates out.
- zsh/mapfile: keys are every name in the directory (values empty, as zsh's
  scan); an empty, unreadable or directory element is unset; writing opens
  O_RDWR|O_CREAT and an empty value leaves the file as it was; failures say
  nothing; hide-hideval.
- zsh/zprof: zsh's report layout (column widths, `[n]` after arcs, callers
  sorted by time, callees in reverse), self time measured as zsh's (the
  caller's start moves past its callees), `-c` while calls are in progress,
  `too many arguments`.
- zsh/terminfo, zsh/termcap: hide-hideval; a bad `$TERM` is a silent 1;
  `$termcap` includes booleans that are off ("no") and empty strings;
  `echotc` counts the % codes for its arguments (not enough / too many) and
  takes row then column, as zsh; `echoti` passes string arguments to the
  pfkey family.
- zsh/attr: zsh's bin_getattr/setattr/delattr/listattr: argument counts and
  messages, lower-case errno text, an empty value unsets the parameter,
  `zdelattr` stops at the first failure, status 2 for a changed value.
- zsh/cap: zsh's argument counts, "not available on this system".
- zsh/clone: zsh's messages, `$$`/`$PPID` in the child, "could not make … my
  controlling tty".
- zsh/watch: `$watch` (array) and `$WATCH` (colon-separated scalar) share one
  list, set from the start; `$LOGCHECK` an integer 60; `log` with an empty
  `$watch` is 0; dowatch/watchlog/watchlog2 ported (utmpx mtime check, ucmp
  order, pattern-or-prefix matching, `\` escapes, `%(x.a.b)` with any
  separator, `%m` up to a dot not before a digit, `%T` as `%K:%M`, `%D{…}`).
- zsh/nearcolor: zsh's CIELab nearest colour for 256- and 88-colour terminals;
  any other count shows the default colour (the mapper may return "" for
  `color_seq`'s default).
- zsh/curses: zsh's curses.c ported: subcommand table with zsh's counts and
  messages ("can't be used before `zcurses init'", "window undefined", a
  duplicate or bad addwin name ends the line), windows in creation order,
  subwindows (`subwin`, delwin refusing a parent), zsh's colour-pair logic and
  messages, `bg` with `@char`, scroll/timeout/clear/resize argument checks,
  mouse motion and masks, `input` with wide characters, key names and mouse
  events filling the 4th parameter (the known gap), `querychar`,
  `$zcurses_keycodes`; the parameters are read-only hide-hideval specials.
  Tests in `tests/curses_m11_review_test.cpp` (`CursesM11Review.*`).
- zsh/compctl: zsh's compctl.c ported for definitions and listings
  (get_compctl, get_xcompctl, cc_assign, printcompctl, global `-M`
  matchers): every flag, `-t` retry specs, `+` alternatives, `-x` conditions,
  `-C`/`-D`/`-T` with their defaults (`compctl -C -c -tn` …), pattern names,
  zsh's flag order in listings, filtering by flag, zsh's messages.  Completion
  ports makecomplistcmd/or/ext and getcpat: `-T` first, then pattern
  compctls, then the command's own, `+` alternatives when one gives nothing,
  `-t` continuation, every `-x` condition type, and the match-producing flags.
  `compcall` (autoloadable with `compctl`).  Tests in
  `tests/compctl_m11_review_test.cpp` (`CompctlM11Review.*`).
- zsh/zftp: zsh's zftp.c ported: command table, counts, flags and messages
  (`zftp ls: not connected.`, `wrong no. of arguments for X` …), parameter
  types (integer ZFTP_PORT/TMOUT/SIZE/COUNT, read-only ones), zsh's reply
  reader (TELNET IAC, ZFTP_VERBOSE modes, 421/EOF), PASV/EPSV with
  `$ZFTP_PREFS` (P, S, D) and the PORT/EPRT fallback (active mode), block mode
  (`mode B`), REST, ASCII conversion, `test`/`remote`/`local`/`params` output
  (one `*` per password character), login's prompts, the zftp_chpwd and
  zftp_progress hooks, sessions in list order with the status file that
  carries a subshell's changes back.  Tests in `tests/zftp_m11_review_test.cpp`
  (`ZftpM11Review.*`), against an in-process fake server.
- zsh/zpty: zsh's option-combination check and messages, `checkptycmd` (a
  byte read ahead, `fin`), `-t` returns fin, a finished command's `-r`/`-w`
  is 2, `-r` with a pattern keeps what it read on a dry non-blocking pty, `-m`,
  `too many arguments`, listings newest first with `(finished)` and quoted
  words.
- zsh/net/tcp: zsh 5.9's IPv4 `ztcp` (no port 0, listener on 0.0.0.0 moved to
  10+, `-<`/`<-`/`->` listing with host names, telnet port by default) and its
  messages.
- zsh/db/gdbm: zsh's ztie/zuntie/zgdbmpath options and messages, an existing
  parameter unset first, the path made absolute.
- Core: `name[sub]=v` no longer takes blanks in the subscript (`h[a b]=1` is a
  bad pattern in zsh); `h[(e)key]=v` assigns the literal key, a search flag is
  "attempt to set slice of associative array"; `typeset 'h[k]+=v'` is "not an
  identifier" and ends the line.

Already working: `zmodload -a` autoload on first use of a builtin, `h[k]=v cmd`
prefix assignments and `typeset h[k]=v` (done in M10).  Deltochar matches
zsh's deltochar.

Tests: `tests/modules_m11_review_test.cpp` (`ModulesM11Review.*`); the M11 and
M11a tests that encoded the old behaviour now expect zsh's.

Round 1: `typeset -g`/`export`/`typeset -gi` of a name a caller holds private
no longer crash (the failed set is reported and ends the line), nor do `[[ =~
]]`'s integer sets or `getopts` (status 1); subscript flags are recognized only
as written (`Assignment::subscript_flags`: `k='(e)x'; h[$k]=1` and `h[\(r\)x]=1`
assign those keys), and a hash's flags follow zsh's getarg (e w f p s:x: are
dropped, n/b keep the key, a search is "slice" when it matches or for I R K,
else "set associative array to scalar"); zpty's checkptycmd finishes a
command only when kill(pid, 0) fails, as zsh's; `$langinfo[RADIXCHAR]` and
`[THOUSEP]` come from the LC_NUMERIC locale through newlocale/nl_langinfo_l;
private_blocks costs nothing while no private parameter lives (a count in
ParamTable); `typeset 'h[k]+=v'` in a function and `readonly 'x[1]=3'` get
zsh's "can't create local/readonly array elements"; `unset 'h[k]'` does one
lookup and goes through unset_element; zsh/watch's `$WATCHFMT` colours (%F %K
%f %k, as the prompt's) and, in an interactive shell, attributes (%B %b %U %u
%S %s); compctl's -j -r -z -m -w -d -e -H produce matches; loading zsh/zftp
loads zsh/net/tcp (zsh's moddeps, through setup_); zftp's tests write in a
temporary directory; private.cpp carries zsh's licence; member order, naming
and long lines as format-cpp asks.  A math assignment to a caller's private
(`(( x = 3 ))`) is reported with status 2 as other math assignment errors
(a read-only one) are; zsh 5.9 crashes there (status 139), so there is no
behaviour to follow past the message.

Round 2: the lexer counts brackets in an assignment's subscript again (zsh's
bct): a `(` there is literal, blanks still end the word, and a subscript with
unbalanced parentheses is "not an identifier" (it used to open a glob group
that swallowed the rest of the input); zpty's newptycmd handshake (the child
sends a NUL once set up, the parent waits for it) and the command parsed
before the fork, so `zpty -b` reads what is there; the subscript searches
match the expanded pattern directly (it was expanded a second time, running
`$(…)` in a key); a caller's private parameter also refuses a prefix
assignment (`o=3 cmd`), `zparseopts -A`, `zstat -A/-H` (through
set_aparam/set_hparam) and `typeset -A` on one's own ("can't change type of a
special parameter"); readonly is checked before local for `typeset
'x[1]=v'`; flags as written on a number (`i[(e)x]=5` is an invalid range, a
search or a splitting flag leaves it alone) and on arrays and scalars (e w f
p s drop off: `a[(e)2]=X`); after a failed assignment the builtin's status
stands (getopts, select, `unset 'langinfo[k]'`) and getopts says no more;
zprof indexes its functions and arcs and counts recursion per function;
format-cpp's switch layout.  Kept as zsh does: loading zsh/zftp loads
zsh/net/tcp without declaring a dependency, since zsh 5.9's `zmodload -Ld`
shows none after `zmodload zsh/zftp` and `zmodload -u zsh/net/tcp` succeeds
there.

Round 3: the subscript of `name[…]=` is read ahead again (main's
read_assign_subscript), counting blanks as zsh's lexer does: inside
parentheses (or braces, quotes, `$(…)`) a blank or `|` belongs to it
(`h[(a b)]=1`, `a[(r)(y|z)]=Q`), outside them a blank, `|` or `)` ends the
word (and `;`, `&`, `<`, `>` anywhere, since round 5), so it is no assignment (`h[a b]=1` stays a bad pattern, `h[)]=1` a
parse error); words that aren't assignments (`echo x[a(b|c)]`, `case`
patterns, `for` lists) lex as before.  The unbalanced-paren check skips
`$(…)` and `${…}` (quoted parentheses count, as in zsh) and runs for typeset
arguments too.  The assignment searches share one helper with
`${a[(i)…]}` (`subscript_search`, exec/subst.h): a scalar's characters
(multibyte), KSH_ARRAYS, n and b, `(I)` with no match inserting before the
first, a range whose bounds are searches (`a[(r)2,(r)3]=X`); the flags are
parsed as zsh's getarg (`written_flags`: n/b/s with their delimited
arguments, a malformed one making the subscript the key), so `h[(b:2:)ab]`
assigns `ab`, `a[(n:2:)2]` indexes 2, `s[(w)2]` replaces a word (kept in
range as zsh does), `(k)` takes keys as patterns with (e) too, and `typeset
'h[(e)x]=1'` honours the flags; hash_flags_key returns the key.  The corpora
drivers run the current build.

Round 4: written subscript flags pair their delimiters as zsh's get_strarg
(`(n(2))`, `(b[2])`, `(n{2})`, `(s(x))`); a number's subscript goes through
the same parse (`i[(n:1:)1]=7`, an index of 0 refused); words of an empty
scalar are an invalid range; the subscript look-ahead gives back end of
input once and keeps 2048 characters of where-from history (a long alias
subscript in a script lost characters at 32), giving up past 1024; (k)/(K)
on an array are (r)/(R), for reads and assignments; an (i)/(I) search can't
start a range ("invalid subscript", reads too); `a[(i)pat]+=v` appends to
the index, as zsh's quirk does; zpty's checkptycmd looks before it reads
(the blocking read waited for the command's output) and reaps the command,
and a full pty is waited for with poll; the paren count skips `"…"` and
`` `…` `` inside `$(…)`; the hash search compiles with MULTIBYTE as set; no
copies of the hash, the array or the characters for a search
(`search_in` takes subst.cpp's Chars).

Round 5: a read range refuses only an (i)/(I) search as its first bound,
the kind found as written (the last of r R i I k K, past s/n/b's
arguments); s:x: doesn't count words, only w and f do; words at a
separator skip empty fields (but for the last), as findword does; a
negative (n:N:) searches the other way (SubscriptSearch::backward), its
no-match fallback too; (p) reads the separator's escapes (GETKEYS_SEP,
`unescape_sep`), and the written flags are kept out of the subscript's
expansion; a flagged second bound with a plain first (`a[2,(i)z]`); (I)
with no match and `+=` gives `0Q`; an empty index after flags on a number
is "empty string"; in the look-ahead `;`, `&`, `>` and a `<` that starts
no `<n-m>` end the word inside parentheses too, and `$(…)` is taken whole
with the word lexer's scanner; zpty's look before reading treats an
interrupted poll as nothing yet; the lexer's where-from history is a ring
(bigf.zsh: 0.09 s, main 0.11 s; big.zsh: 0.28 s, main 0.33 s); no copy of
a scalar for a search; ModulesM11.ZptyRunsWritesAndReads keeps its command
waiting past the -t read.

Round 6: a subscript read ahead and not taken is given back whole
(push_back_text), not a character at a time, so an alias's subscript of any
length can't lose track of where its characters came from (it looped
forever past the lexer's 2048-character history); only `${` opens a brace
in the look-ahead (`h[{a b}]=1` is a bad pattern); written flags are found
without is_subscript_flags, so their arguments may hold `$(…)` or `$((…))`,
kept unexpanded as zsh keeps them (`s[(ws:$(echo ,):)2]` splits at that
text, `(rn:$(echo 2):)` is bad arithmetic); tests for round 5's look-ahead
ends and command substitutions.

Round 7: subscript flags are only those written: `Assignment::subscript_flags`
(and `subscript_hi_flags` for a range's second bound) come from
`written_flags_length` of the text as written, and nothing expanded is read
as flags (`k=e; h[($k)x]=1` sets `(e)x`, `f=r; a[($f)b]=Q` is bad
arithmetic, as in zsh; main took `($k)` as flags too); typeset's element
arguments use the same test; LexInput::RawHistory sits with Pushed.

Round 8: one helper, `note_written_subscript`, reads the shape of a
subscript as written (flags, the first top-level comma outside quotes,
`$(…)`, `${…}` and brackets, flags on the second bound, `@`/`*`) for
assignments and for typeset/local/readonly's element arguments, so
`typeset a[2,3]=Q`, `typeset a[$k]=Q` with `k=2,3`, `typeset a[2,(r)c]=Q`
and `typeset a[(r)b,(r)c]=Q` assign ranges as zsh does; an element
argument's assignment error ends the line with status 0 (1 for a
read-only parameter), as zsh's zerr does.

Round 9: a written comma counts quoted or escaped, as zsh's getarg finds it
(`a["2,3"]=Q`, `a[2\,3]=Q`; round 8's scanner had skipped them); a bound
left out after a search is "bad math expression: empty string"; one
top-level-comma scan for the expanded subscript (`top_comma`, shared by
split_comma and the plain range); typeset's element status comes from the
parameter being read-only, not the message; the Assignment declarations
and layout tidied (its bools together).

**Left (non-blocking follow-ups):**
- Subscripts with more than one comma: `a[(r)b,(r)c,4]=Q`, `a[1,2,3]=Q` and
  `typeset a[1,2,3]=Q` give zsh `Q`, jfsh a range of the first two;
  `a[2,$(echo 3,4)]=Q` gives zsh `a Q d e`, jfsh `a Q e`;
  `a[${x:-1,2},3]=Q` and `a[2,${x:-3,4}]=Q` are "closing brace expected" in
  zsh.
- zpty: only `-t` on a finished command differs (`zpty P 'print a'; sleep
  0.3; zpty -r P l; zpty -r P l; zpty -t P` gives `rc:1 t:1` in jfsh,
  `rc:1 t:0` in zsh, whose checkptycmd sees a process it hasn't reaped yet);
  jfsh reaps it, so `zpty P 'sleep 1'; sleep 1.3; zpty -t P` is 1 as in zsh
  (main 0).
- `s='a\b'; s[(pws:\\:)2]=Q`: zsh gives `Q` (its tokenized backslash in the
  separator), jfsh `a\Q`.
- `x=(1 2 3); x[2]\<newline>=Q`: zsh joins the line and assigns; jfsh's
  subscript look-ahead doesn't skip a backslash-newline after `]` (as main).
- `alias e='echo x[(a '; alias z=ZZ; e q)] z` (script, -s): zsh prints `z`,
  jfsh `ZZ`: the alias's trailing blank still marks the next word an alias
  candidate after the look-ahead read past the alias (as main).
- `h[(a;b)]=1`, `h[(a&b)]=1`, `h[(a<b)]=1`, `a[(rn<2>)y]=Q`: zsh's lexer
  ends the word at the `;` (and so on) and reports the `)` or `>`; jfsh's
  word lexer takes a `(…)` in a word as one glob group, so these assign.
- `$(case a in a) …;; esac)` is a parse error in jfsh anywhere (the word
  lexer's command-substitution scanner balances the `)` of the case
  pattern), so also as a subscript.
- `s=abc; s[(I)z]=X`: zsh gives `abXabc`.
- Read-side subscript flags (from main): `${s[(f)2]}` and `${a[(p)2]}` say
  "unknown subscript flag"; `${s[(s(,))2]}` and `${s[(s: :)3]}` take words;
  `${s[(ws:\t:)2]}` doesn't read the escape; `${s[(ws:,:)2]}` counts empty
  fields; `a=(xi y z); ${a[(e)xi,3]}` (zsh `xi y z`) and `s='a)b)c';
  ${s[(ws:):)2]}` (zsh "invalid subscript") say "bad subscript flags"; `${h[(i)a,b]}` and `${h[(k)a,b]}` are empty; `${(kv)h[(I)a]}`;
  `h[()x]=2` should be "bad pattern: h[".
- `a[$(echo ")")]=Q` and `h[$(echo "x)")]=1`: zsh reports an invalid range
  and a slice (it reads the expanded subscript's parentheses); jfsh, like
  main, does arithmetic on `)` and assigns the key `x)`.
- `setopt nonomatch; echo x[a(b] y`: zsh prints `x[a(b] y`; jfsh's word
  lexer opens a glob group at the `(` that takes the rest of the line (as on
  main).
- `a[$(echo '(')1]=Q`: zsh says "assignment to invalid subscript range",
  jfsh (and main) "bad math expression: ')' expected".
- `private` parses as typeset (`private -a o=(1 2)` assigns); in zsh 5.9 it is
  a plain builtin, so the parentheses are a glob qualifier ("unknown file
  attribute: 1").  Making it a plain builtin is a parser change.
- GLOBAL_EXPORT isn't honoured: `f(){ typeset -x v=1; }; f; echo $v` is empty
  in jfsh and 1 in zsh (for the typeset owner).
- `a[(n2)2]=X`: zsh prints a second "bad math expression" message.
- zsh/cap has only been compiled against libcap on Linux, not exercised
  by tests (the macOS dev host has no capabilities).
- Subscripts keep their quotes in zsh (`h["x"]=1` makes the key `"x"`, and
  `${h["x"]}` finds it); jfsh removes them.  A core subscript change.
  The same holds for a comma: `a["2,(r)c"]=Q` gives zsh `a Q` (jfsh
  `a Q d`), and
  `a[2,"(r)c"]` and `a[2,\(r\)c]` report the quote or backslash in zsh's
  message.
- Hash key order is zsh's hash-table order in zsh (`${(k)h}`, `$keymaps`,
  `${langinfo[(i)D*]}`); jfsh's is its own.
- compctl: `-P` text isn't completed before any of it is typed (the
  completion engine drops matches not starting with the word); pattern
  compctls apply only to commands with one of their own, `-C`/`-D` only
  through `compcall`; `-n` has no named directories to give (jfsh has no
  `hash -d` table); `-X -Y -J -V -1 -2 -M -U -q -Q` (and `-s -l -h -y`) are
  kept and listed but don't change completion, since they depend on the
  completion listing UI (explanations, groups, matchers, insertion).
- zftp: any numeric port is taken (zsh wants it in /etc/services, which
  tests on ephemeral ports can't meet); no QUIT on exit (no exit hook);
  active mode waits at most `$ZFTP_TMOUT` for the server.
- zcurses: `mouse foo` crashes zsh 5.9 (jfsh says "unrecognised mouse
  command"); `init` on an unusable terminal is an error, not an exit
  (newterm); /bin/zsh's older ncurses ABI reports no attributes in
  `querychar` and no mouse releases, where jfsh's reports them.
- zsh/watch: a logout's time is now (zsh searches wtmp).
- ztcp's listing shows "localhost" for `0.0.0.0` where zsh shows an empty
  name, probably from zsh's two gethostbyaddr calls sharing one static
  buffer; ztcp sessions aren't shared with zftp (`Z` sessions, `-f`).
- zpty: a `zpty -r` in a pipeline stage still reads the pty (zsh's forked
  stage has closed it).
- zsh/newuser stays jfsh's own `zsh-newuser-install` builtin (zsh sources a
  newuser script from its script directory).
- The shell holds one more fd above 9 than zsh, so the first descriptor a
  module moves up is 12 where zsh's is 11.
- `${(t)IFS}` is empty (IFS isn't in the parameter table), so `private IFS` is
  not refused.

### M12. Emulation modes [core/options], [exec/invocation]

Already in place: zsh's full option table (M7) with each emulation's defaults.

**Phase 12c — done** (branch `jfsh-m12c-posix-traps-nullcmd`):
- `POSIX_TRAPS`: the function-return path now treats the option as "also
  restore the trap frame" alongside `LOCAL_TRAPS`, so a `trap … SIG` set
  inside a function goes out of scope when the function returns —
  matching POSIX and zsh's `POSIX_TRAPS` semantics.  The existing M6
  trap-frame plumbing (`push_trap_frame` / `pop_trap_frame(restore)`)
  carries it with a one-line change at the call site.
- `SH_NULLCMD` / `CSH_NULLCMD`: a command made of nothing but
  redirections (`> f`, `< f`) reports "redirection with no command"
  when either option is on.  (The M2 review made this zsh's: SH_NULLCMD
  runs `:`, CSH_NULLCMD is the error, and by default `$NULLCMD` runs.)
  Automatic under `emulate sh` and `emulate ksh` (both set `SH_NULLCMD`).
- 7 new tests in `tests/emulate_test.cpp` cover the zsh default (trap
  survives function return; redirect-only command is accepted), the
  POSIX_TRAPS path, the LOCAL_TRAPS path (as a consistency check), and
  the SH_NULLCMD / CSH_NULLCMD / emulate-ksh refusals plus the revert
  via `emulate zsh`.

**Phase 12b — done** (branch `jfsh-m12b-ksh-arrays`):
- `KSH_ARRAYS`: 0-based array subscripts in parameter expansion
  (`${a[0]}` → first, `${a[-1]}` → last) and in the arithmetic evaluator
  (`$((a[i]))`, `(( a[i] = v ))` through `array_slot()`).  `${a[@]}`,
  `${a[*]}` and `${#a}` continue to mean "all elements" / "array length"
  regardless of mode.  `emulate ksh` turns the option on by default; the
  state follows the option, so a script can `setopt ksharrays`
  mid-execution and the next subscript picks it up.
- `KSH_ZERO_SUBSCRIPT`: under zsh mode, `$a[0]` reads `$a[1]` instead of
  being empty, matching zsh's `KSH_ZERO_SUBSCRIPT` semantics.  Also
  wired through `array_slot()` so expansion and arithmetic agree.
- Both options flow through a shared `MathOptions` (`ksh_arrays`,
  `ksh_zero_subscript`) so `math_options(opts)` populates them once and
  every caller sees the same indexing — no risk of expansion and
  `(( ))` disagreeing on where an element sits.
- 14 new tests cover zsh-vs-ksh indexing (positive / negative / zero /
  out-of-range), ksh slices, `${#a}` under ksh, `${a[@]}` under ksh,
  arithmetic indexing + assignment, zsh-mode `KSH_ZERO_SUBSCRIPT`, and
  the round-trip `emulate ksh → emulate zsh`.

**Phase 12a — done** (branch `jfsh-m12-emulation`):
- `emulate [-LR] [zsh|sh|ksh|csh|bash] [-c cmd]` — mode switch with the
  right options reset; `emulate -R` fully resets non-special options;
  `-L` sets `LOCAL_OPTIONS`/`LOCAL_TRAPS`/`LOCAL_PATTERNS` so the
  function-return path restores them (that path was already there from
  M7 and now covers the `emulate` case too); `-c cmd` runs the command
  under the new mode and puts options back.
- `emulate -l` — print `emulate -R MODE` followed by `setopt`/`unsetopt`
  lines for every non-special option that differs from the mode's default,
  so the output is a sourceable restoration script.  `emulate -l MODE`
  prints the delta `MODE` would apply to the current state.
- Invocation-name detection in `parse_invocation()` — argv[0]'s basename
  (minus a login `-` prefix, with `/`-stripping) is matched against
  `sh`/`bash`/`rbash`/`ash`/`dash` → `SH`, `ksh`/`ksh93`/`mksh`/`pdksh`
  → `KSH`, `csh`/`tcsh` → `CSH`.  `main.cpp` calls
  `opts.apply_emulation(..., full=true)` before reading rc files, so
  `SH_WORD_SPLIT`, `BSD_ECHO`, `SH_OPTION_LETTERS`, `POSIX_BUILTINS` and
  the rest are the emulation's defaults by the time `.jfshrc` runs.
- Option code paths already wired through (just verified under the new
  emulations): `SH_WORD_SPLIT` (scalar-param split on `$IFS`),
  `BSD_ECHO` (`echo` literal unless `-e`), `SH_OPTION_LETTERS` (ksh's
  letters for `$-`/`set -X`), `POSIX_BUILTINS` (special-builtin dispatch
  path), `GLOB_SUBST` interplay.
- 24 new tests in `tests/emulate_test.cpp` cover the builtin (switch,
  `-R`, `-l`, `-l MODE`, `-c`, unknown-mode), the per-option effects
  (SHWORDSPLIT off under zsh / on under sh/ksh, BSD_ECHO literal
  default), special-option exemption, LOCAL_OPTIONS on function return,
  and the invocation-name path (the real binary copied under
  `sh`/`ksh`/`csh`/`bash`/`jfsh` basenames via `/tmp/<mktemp>/NAME`).

**Review fixes** (branch `jfsh-m12-review`), against zsh 5.9 (862 probes in six
corpora, each run with `zsh -f`, main's jfsh and the branch's; script files where
an option changes how later lines are read; invocation probes through links named `sh`,
`ksh`, `rzsh`, `su`, … and `exec -a -sh`).  The phase blocks above overstated some
things; what they claimed is now as zsh has it:
- `emulate` is zsh's bin_emulate, with its own option parsing ported from parseopts:
  the mode is read by its first letter (after an `r`: c, k, s or b, else zsh, so
  `emulate rksh`, `emulate bourne` and `emulate perl` are no errors); `-l` lists the
  options the emulation sets (with `-R` all but the special ones, `-L` adds the local
  three) as `name`/`noname` in name order, and switches the emulation but no option;
  `-L` with `-c` is refused; options after the mode take letters as the current
  emulation reads them (`-y`, `-9`, `-k` …), `-o name`, `+o`, `-b`, `--`, and `-c cmd`
  runs as `eval`; a can't-change option (`-i`, `-m`, `vi`) warns and the command still
  runs; zsh's messages throughout (not enough arguments, bad option string, unknown
  argument, string expected after -c, too many arguments for -l).
- The option table: EMACS, EXEC, VERBOSE and XTRACE aren't emulation options (a plain
  `emulate` leaves them), RCS and HASH_DIRS aren't special (`emulate -R` resets them).
  zsh's dosetopt: setting VI or EMACS unsets the other and picks its keymap, and is
  refused under a sticky emulation; MONITOR and ZLE can always be turned off.  `bad
  option: -x` always with `-` (zsh's message for `set +j`).
- Sticky emulation (zsh's Emulation_options): a function defined inside `emulate …
  -c` keeps the emulation, -R and the options given with it (also anonymous ones,
  `$functions[f]=…`, and autoload marks, whose file is then read in ksh or zsh style as
  KSH_AUTOLOAD is under that emulation); calling it from another (or no) sticky
  emulation switches to it and puts every option back after (doshfunc).  A function
  now keeps XTRACE, PRINT_EXIT_VALUE, LOCAL_OPTIONS, LOCAL_LOOPS and WARN_NESTED_VAR to
  itself, runs with PRINT_EXIT_VALUE off, and under LOCAL_OPTIONS keeps PRIVILEGED and
  RESTRICTED as they became; FUNCTION_ARGZERO is read after the sticky switch.
- Traps follow zsh's model (signals.c removetrap, starttrapscope, endtrapscope): a trap
  set in a function is saved for its end when LOCAL_TRAPS is on as it is set (for EXIT:
  unless POSIX_TRAPS) and it was set outside the function; the caller's EXIT trap is put
  away for the call; an EXIT trap the function left runs when it returns, unless it is
  POSIX_TRAPS's, which is the shell's (Phase 12c had POSIX_TRAPS make every trap
  function-local, which is wrong).  Under POSIX_TRAPS a bare `return` in a trap ends
  only the trap.  TRAPS_ASYNC runs a trap while a foreground command is waited for.
- Invocation (zsh_main, parseargs, setupvals, init_misc): the emulation from the first
  letter of argv[0]'s last element without a login `-` (`ssh` is sh, `jfsh` zsh, `su`
  stands for $SHELL), `r` first makes the shell restricted (the flag only: no
  restrictions exist yet), as does `-r` once the startup files are read; single letters
  are the emulation's (`sh -f` is NO_GLOB, `-b` ends the options only before the first
  option is read); an sh or ksh reads `$sysconfdir/profile` and `~/.profile` when a
  login shell, the file `$ENV` names (expanded) when interactive, `suid_profile` when
  privileged, whatever NO_RCS says, and none of jfsh's own; `$ZDOTDIR` isn't looked at
  there.  $IFS is set (with a NUL in zsh's emulation, not taken from the environment).
  An sh or ksh has none of zsh's own specials ($argv, $ARGC, $status, $pipestatus,
  $HISTCHARS, $prompt and $PROMPT…, $MANPATH, the arrays tied to $PATH, $FPATH, …; the
  scalars are plain colon lists, `colon_list` reads either), $HOME only from the
  environment (zsh's emulation sets it from the password file), and `repeat` is no
  reserved word.
- Emulation-specific paths: under sh the last stage of a pipeline forks (`echo x | read
  v` leaves v), NaN and Inf are names in arithmetic; under ksh `${!name}` is (k).
- Lexer and parser read the live options (`Lexer::set_options`): CSH_JUNKIE_QUOTES (a
  quote doesn't run over a newline unless escaped: `unmatched '`), CSH_JUNKIE_LOOPS
  (`for …; body; end`), SHORT_LOOPS/SHORT_REPEAT (without them a loop body needs `do`),
  SH_GLOB (a `(` ends a word, an argument can't start with one, only `name()` defines a
  function), POSIX_ALIASES (only plain unquoted words that aren't reserved words).
- SH_GLOB in patterns (`set_pattern_options`): `(` doesn't group, `<…>` is no range,
  and a GLOB_SUBST value's ( ) | < don't glob.  CSH_NULL_GLOB: a pattern that matches
  nothing is dropped, and a list where none matched is `no match` (over NO_NOMATCH).
  SH_FILE_EXPANSION: `~` and `=cmd` starting a word are expanded as written, before
  parameters and braces.  KSH_ARRAYS: an unbraced `$a[1]` or `$x:h` is no subscript or
  modifier; `unset 'a[0]'` counts from 0.  Without NOMATCH `~nosuchuser` stays.
- POSIX_BUILTINS: `command` skips functions; assignments before a function (not after
  `command`) stay, exported; an error in a special builtin or `exec` or their
  redirections exits a shell that isn't interactive with 1 (`.` and `source` of a
  missing file too; `source` is special now), but after `command` it doesn't even end
  the line; `export`/`readonly` ignore -p with names and leave an unset name unset;
  `unset -f` of nothing is no error; `jobs`/`wait`/`kill` say nothing of a missing job;
  getopts moves past a bad option.  `getopts`'s messages aren't named by the builtin.
- POSIX_CD: `cd ±N` and `pushd ±N` are directory names; CDPATH comes before the current
  directory and its entries print, an empty one not (and without it a `.` or empty
  entry in CDPATH puts the name as given in CDPATH's order, as zsh's cd_do_chdir).
  POSIX_STRINGS: a NUL from `\0`, `\x00` or `\C-@` ends `$'…'` (one from `\u` doesn't).
  POSIX_IDENTIFIERS: `$#name`, `$#1`, `$#*`, `$#?` … are lengths only without it (they
  weren't recognised at all for digits and specials).
- Tests in `tests/emulate_m12_review_test.cpp` (`EmulateM12Review.*`); the Phase 12a/12b/12c
  tests that encoded jfsh's own choices (`emulate bogus` an error, a sourceable `-l`,
  POSIX_TRAPS confining traps, `$a[0]` a subscript under KSH_ARRAYS) now expect zsh's.
  Probe corpora and runner: `run.py` in the review's scratch directory (`c_*.txt`).

**Review fixes, round 1.** `=cmd` and `~` under SH_FILE_EXPANSION are zsh's filesub on
the word as written (`Expander::sh_file_expansion`): `=` runs to the end of the word (or
`(`, or `:` when assign-like), its name looked up as written (`=ls/x`, `=$x`, `=ls"x"`
not found), not found an error only under NOMATCH (in the normal path too: `setopt
nonomatch; echo =nosuch` stays); a `~` with no user name after it is left alone; with
MAGIC_EQUAL_SUBST after the `=` and each `:`.  ERR_EXIT acted only once per failure
however the failure was handled: as zsh's donetrap, only a ZERR trap that ran keeps the
caller's check off, so `f` failing with ERR_EXIT off inside (a sticky emulation, or
LOCAL_OPTIONS) still exits.  `eval` (and so `emulate -c`) has a frame in $funcstack and
lines of its own only under EVAL_LINENO; without it its commands keep $LINENO (zsh's
ineval).  SH_GLOB in `[[ ]]` (`(a|b)` is the condition's own `(`, a `(` in a word ends
it) and in case patterns (no leading group).  `export -p`/`readonly -p` under
POSIX_BUILTINS (not in ksh emulation) list as zsh's PRINT_POSIX_EXPORT/READONLY:
`export NAME=value`, a name alone when unset, no arrays.  Under KSH_ARRAYS a hash named
without a subscript is one value whatever (k)/(v) say (in ksh emulation the key `0`'s).
A `[[ = ]]` pattern with nothing to expand is compiled once per position in a function's
body (zsh's prog->pats), so a later `setopt shglob` doesn't change it.  In a trap's
command only a `return` builtin (not a bare one under POSIX_TRAPS) returns from what the
trap interrupted; ERR_RETURN there ends just the trap.  exec's own errors are zsh's
(`exec requires a command to execute`, `exec flag -a requires a parameter`, `unknown
exec flag -q`), end the line, and the first two are fatal under POSIX_BUILTINS.  `unmatched
'` names the line the quote began on.  `-h` on the command line is the emulation's
letter (HIST_IGNORE_DUPS; none for sh), help only `--help`.  A `$ENV` that fails to
expand leaves its error: the `-c` string doesn't run, status 1.  Autoload marks hold
their sticky emulation (`AutoloadMark`); zsh's licence notice added to the files with
code ported this review (signals.cpp, executor.cpp, loop.cpp, subst.cpp, dirs.cpp,
lexer.cpp).  Tests: the `Round 1` block of `EmulateM12Review`.

**Review fixes, round 2.** `su` stands for $SHELL once (zsh's `arg0 != sh`), so a
$SHELL that is `su` again no longer loops.  Patterns kept per position now cover case
arms too, and the bodies of `$functions[f]=…` and autoloaded functions; the cache is a
vector the size of the program, made on first use, each slot either the compiled pattern
or a mark that the word has expansions (so it is looked at once).  Once a ZERR trap has
run for a failure (zsh's donetrap) ERR_RETURN doesn't act for it in the callers either.
`exec -a NAME` wins over `-l` in either order.  `type`/`whence` honour a reserved word
turned off (`repeat` in an `sh`), and `${(t)PATH}` has no `-tied` there.  Under
SH_FILE_EXPANSION the operands of `${x:-word}` and the like get `~` and `=cmd` as written
too (zsh's prefork on multsub's words).  Tests: the `Round 2` block of
`EmulateM12Review`.  Two non-M12 gaps found on the way are in M3's Left (a quote the
input ends inside, `${x:=~/b}`).

**Review fixes, round 3.** A trap's command keeps its patterns as a function's body does
(zsh's dupeprog in bin_trap).  The pattern cache is sparse: a sorted vector of
(position, pattern) entries, only for the positions used.  Under SH_FILE_EXPANSION an
operand that will be split (`${=x:-…}`, SH_WORD_SPLIT) gets `~`/`=cmd` in each of its
words as written (multsub's PREFORK_SPLIT; new `written_words`).  An `sh`'s $CDPATH,
$FIGNORE, $PSVAR and $MAILPATH exist, empty; there `${(t)}` of zsh's own specials
(MANPATH, path, argv, …) is that of a plain parameter.  `return N` fails at the
function's own level for ZERR and ERR_RETURN (a return in hand waits while ZERR runs, as
dotrapargs saves retflag); `{ … } always { … }` that fails counts (zsh's exectry).  Under
SH_GLOB a `((` at a case pattern is arithmetic, `parse error near `a|b'`.
$ZSH_EVAL_CONTEXT (and in zsh's emulation $zsh_eval_context), which jfsh didn't have:
read-only, from zsh's execode contexts toplevel, cmdarg, shfunc, eval, file, trap,
cmdsubst, outsubst, insubst, equalsubst, globqual and sched (zle widgets' aren't
pushed).  Tests: the `Round 3` block of `EmulateM12Review`.

**Review fixes, round 4.** `return` outside a function and a sourced file (but at an
interactive prompt) is `exit` at once, as zsh's bin_break calls zexit: no ZERR, no
`always` block (round 3 had made it run ZERR).  A trap's `exit` (or such a `return`)
during a command's expansion (`$(kill -USR1 $$)`) stops the command.  A ZERR trap's own
`return N` gives the status: the function returns N, and ERR_EXIT acts only when N isn't
0.  `! return 3` returns 0.  $ZSH_EVAL_CONTEXT: `trap` for the shell's EXIT trap and a
function's (whose `shfunc` has gone by then), `loadautofunc` for an autoloaded function's
first run (also the one a ksh-style file defines) and `evalautofunc` for a ksh-style
file's body; `autoload +X` loads without that.  Tests: the `Round 4` block of
`EmulateM12Review`.

**Review fixes, round 5.** A trap that runs while the assignments in front of a builtin
or function are expanded (`x=$(kill -USR1 $$) echo cmd`) is acted on as one in its
words, by the same check (`trap_stops` in exec_simple): an `exit` or a top-level
`return` stops the command, a failed TRAPxxx ends the line with 1, and in a function a
`return` lets the builtin run and the function return its status.  `autoload -X` runs
the function in an eval context (and an `(eval)` frame under EVAL_LINENO), as zsh's
eval_autoload goes through `eval '"$@"'`.  Tests: the `Round 5` block of
`EmulateM12Review`, and `autoload +X` in `EvalContextOfExitTrapsAndAutoloads`.

**Review fixes, round 6.** A trap's `return` during a command's expansion at the top of a
sourced file is as in a function (round 5 had stopped the command): the command runs and
the file returns its status; one inside a builtin there gives the builtin's status too.
`.` and `source` end such a return with their file (zsh's source() clears retflag), so
`x=$(kill -USR1 $$) . file` and `. file $(kill -USR1 $$)` in a function go on with it.
One during typeset's assignments (`local y=$(kill -USR1 $$)`) makes the function return
typeset's status, not the trap's.  `autoload -X`'s `(eval)` frame is at line 1; with a
trap's return in its words it doesn't load, leaving the function undefined (zsh's eval
stops before the call).  Tests: `AutoloadMinusXEvalFrameLine` and
`TrapReturnsInSourcedFilesAndTypeset` in `EmulateM12Review`.

**Review fixes, round 7.** A trap's `return` in the words or prefix assignments of `.`,
`source` or `eval` runs nothing (zsh's retflag is already set) and leaves `$?` as it
stood, the substitution's: `source_file` then clears the return (and the pending
"return after this command"), as zsh's source() clears retflag, so the caller goes on;
`eval` keeps it, so the function returns the substitution's status.  The name test for
`.`/`source` after every builtin call is gone (source_file does it).  A trap's return in
the words of `for`, `select`, `case`, `[[ ]]` and `(( ))` at the top of a sourced file
is handled as in a function.  Tests: more rows in `TrapReturnsInSourcedFilesAndTypeset`.

**Review fixes, round 8.** A trap's `return` that is dropped without anything running (a
function or `.` in whose words it came) still ends the loops around it, as zsh's
bin_return sets `breaks = loops` and only retflag is cleared (`end_loops`): `for`,
`while`, `repeat` and nested loops end with the command's status.  An anonymous
function with one in its arguments is as a named one: it doesn't run and the caller
goes on with `$?`.  select with one in its words shows its menu and takes one choice
(REPLY and the name are set) but runs no body, then the function returns 0; at the top,
where the return is an `exit`, it shows nothing.  The repeated "trap return in a
function or sourced file" test is `take_trap_return()` / `in_function_or_file()`.
Tests: more rows in `TrapReturnsInSourcedFilesAndTypeset`.

**Follow-ups to M12's review** (branch `jfsh-m12-followups`): the gaps outside M12 the
review recorded in the Left lists of M3, M4, M6, M7 and M8, against zsh 5.9 (probes in
the scratchpad's `fu/c*.txt` and `fu/hd.txt`, 524 probes, run three ways by `fu/p.py`,
which compares error prefixes as printed: 472 as zsh's, main 150; `fu/all.sh` runs
those and every earlier corpus, M10's to M12's review's, with no regression).
- Error-message prefixes (M8, M7, M6): zsh's zwarning and zerrmsg, ported in
  `core/warn.{h,cpp}` (`zwarn`, `zwarnnam`, `warn_prefix`): the script, sourced file,
  function, `(anon)` or `(eval)` running (zsh's scriptname), a builtin's name, and the
  line when there is one (`./s:cd:2: `, `f: `, `(eval):1: `, `jfsh:1: ` for a -c
  string); with commands from standard input (interactive or not) nothing is named at
  the top (`cd: …`, `jfsh: command not found: …`).  Every `jfsh: ` message goes
  through
  them (`builtin_error`, `mod_error`, the modules' `warn`); each call was checked
  against zsh's zerr/zwarnnam (math errors and `typeset -i x=1+` name no builtin,
  `test`/`[` do).  An eval under EVAL_LINENO names `(eval)`, also for `%N`; parse errors
  name the file (`~/.jfshenv:2: parse error …`); a load message of an autoload
  function names its caller (zsh's loadautofn), its parse error the function and the
  file's line.  `$funcfiletrace` of a file sourced at the top names `jfsh` (or the
  script), as zsh's own name.  The test files' expectations were rewritten to zsh's
  format (the line numbers and names checked by the probes).
- Input that ends inside a word (M3, M4, M6, M7): the lexer gives zsh's error for it
  (`WordError`, from lex.c's gettokstr, dquote_parse and skipcomm): `unmatched "`
  (or `'`, `` ` ``), `closing brace expected` for `${`, "parse error near" the word
  (yyerror's 20 characters) for `$(`, `$((`, `$[`, `<(`, a case pattern's group and
  an array assignment (its last element), an error inside a command substitution
  followed by its own; the parser returns it, so nothing of a -c string, an eval or
  a trap's text runs.  The line is where the input ended, counted from a function
  body's start inside one (zsh's par_funcdef; line 0 names none).  A backslash at
  the end of the input is dropped.  The line editor still continues such lines
  (`is_incomplete`).
- An autoloaded file that doesn't parse (M4): `af:2: closing brace expected`, the call
  fails with 1, the shell goes on.
- An operand of `${x:-…}`, `${x:+…}`, `${x=…}`, `${x:=…}`, `${x::=…}` (M3):
  prefork's
  braces (not for the `=` operand of a split result: PREFORK_SINGLE) and `~` and
  `=cmd` at the start of each word, also in a word that stays one word
  (`y=${x:-~}`, `y=${t:+x{1,2}}`, `${z::=x{1,2}}`).  Scalars (assignments, the case
  word, here-strings, `[[ ]]` operands) get `=cmd` at the start, and assignments after
  each `:`, as zsh's filesub (`x==ls`, `x=a:=ls`).
- A case pattern, each `|` alternative of it, and a `[[ = ]]` pattern get `~` and `=cmd`
  at their start (zsh's singsub); an error in the case word or a pattern ends the line
  with status 0, as no arm ran.
- `"${=x:-a b c}"` (M3): the operand as written is split at `$IFS` outside quotes and
  substitutions, each piece one double-quoted word; blanks at the start and separators
  at the end leave an empty word.
- Read-only special locals (M3, M8): a value for a local of `$status`, `$ARGC`,
  `$zsh_eval_context` (zsh's emulation), `$ZSH_EVAL_CONTEXT`, `$PPID`, `$HISTCMD`,
  `$LINENO`, `$ZSH_SUBSHELL` or `$TTYIDLE` is "read-only variable": the line ends, a
  function with status 0; `+r` is "can't change type of a special parameter"; without
  a value (or with -h) the local is made.
- select (M6): at the end of input `$REPLY` is emptied; choices are read through a
  buffer as zsh's fdopen(dup(0)) and fgets(…, 256) (`SelectInput`): a line of 255 bytes
  or more comes in pieces, a select takes more of a pipe than its line (a nested select
  or a `read` in its body finds it gone), and closing puts a seekable file's offset
  back.  Here-documents and here-strings are now temp files named after `$TMPPREFIX`,
  as zsh's getherestr (`can't create temp file for here document: …`), so that
  holds for them too.
- A function's EXIT trap (M6) runs once the function is gone: its `$funcstack` entry,
  locals, positional parameters, `$0` and script name are the caller's again.
- An autoloaded TRAPxxx (M6) is that signal's trap from `autoload` on (zsh's shfunctab
  addnode), loaded when the signal comes (`trap_function`); `trap` lists its stub, and
  `trap cmd SIG` or `trap - SIG` drop it.
- `exec` of a builtin or a function (M7): it runs in the shell, which then exits with
  its status without the EXIT trap or zshexit (zsh's fake exec; an interactive shell
  saves its history); an `exit`, or a `return` at the top, in it ends the shell the
  usual way; under POSIX_BUILTINS exec runs only external commands.
- Already as zsh's on main (M6): `trap "return 3" USR1` fired in a sourced file leaves
  `$?` 0.  (`coproc` and `coproc { … }`: M19a.)
- The scratchpad's runners (`m12rv1/p.py`, `m12/reg/reg7.py`, `reg10.py`, `drv8.py`)
  read jfsh's new `jfsh:1:`/`jfsh:cd:1:` prefixes as zsh's (`zsh:…`) before their own
  normalisation, so main's old `jfsh: cd:` and the branch's compare alike; `fu/p.py`
  compares strictly (only zsh's own name read as `jfsh`, `-n` normalises), `-p` lists
  the probes that differ only in a prefix.  Run the corpora one at a time.
Tests: `FollowupsM12.*` in `tests/followups_m12_test.cpp`; the expected error texts of
the other test files moved to zsh's format.

Follow-ups, round 1.  `exec` of a builtin or function exits only once it has been
called: a failed redirection leaves the shell going on with status 1 (zsh's execerr).
select with no stdin to dup finds its end at once (zsh 5.9 crashes).  An operand in an
assignment's value (a scalar, a typeset/export/local argument, an array element) gets
`~` and `=cmd` after each `:` too (PREFORK_ASSIGN: `y=${x:-a:~}`, `a=(${x:-b:=ls})`), as
do an array assignment's own elements (`a=(a:~ =ls:x)`); the operand pass runs only for
a field with an unquoted `{`, `:`, or `~`/`=` at its start.  `echo a \` at the end of
the input keeps an empty word.  `noglob` after `exec` (and its options) or `builtin`
stops globbing.  The lexer's error scan keeps a command substitution's inner error
before `unmatched "` or `closing brace expected`; `((` and `for ((` the input ends
inside are "parse error near" their text (the last part for `for`), `(( 1 )` near `)`.
A backquote's text is parsed before it runs: an error there is zsh's, then "parse error
in command substitution", status 1.  A grouped case arm, `(a|~)`, is one pattern to zsh:
`~` expands at its start only before a `/`, `=cmd` names `cmd|…`, the later alternatives
get neither.  `local '#'=5` (and `?`, `!`, `$`, `*`, `@`) is "not an identifier"; a
special array local takes a scalar as its one element (`local argv=1`); `$UID`, `$EUID`,
`$GID` and `$EGID` change the process's IDs, "failed to change … ID" ending the line (a
local keeps the value).  Messages print the shell's names and texts through zsh's
nicezputs (`^[`, `\t`, `\n`, NUL as `^@`).  `fu/p.py` also counts regressions with
prefixes normalised.  Still different: an array assignment cut off at the end of a
script (jfsh's parse error names its last element, zsh's the newline); the `af:1:` line
number after `autoload -X`; `%x` and `$funcsourcetrace` for functions defined from
standard input; `${x:-$(echo}` (zsh's parse error of the substitution's `}` first);
`${x:-=(cmd)}` isn't a process substitution; `EUID=1` in front of a command;
`$ZSH_SUBSHELL` (M17).  Tests: `FollowupsM12.ReviewRound1AsZshC` and more rows in
`ExecOfBuiltinsAndFunctions`.

Follow-ups, round 2.  `$UID`, `$EUID`, `$GID`, `$EGID` and `histchars`/`HISTCHARS`
aren't taken from the environment (zsh's PM_DONTIMPORT), so no setuid runs at startup
and nothing is exported.  A failed ID setter is a zerr as a failed autoload's: the
command (typeset, read, an assignment, `${UID::=…}`) fails with 1, a new local's with
the function's 0, and `(( ))` takes it back with 2; an unset ID parameter stays special.
A scalar for a special array is one element only for a new local (`typeset argv=q` is
"inconsistent type for assignment").  An operand's own prefork has no PREFORK_ASSIGN
(`x=(${y:-=ls:a})` is "ls:a not found"); in an assignment's value the operand's text
then gets the assignment's `~` and `=cmd` after each `:` (joined in a scalar:
`x=${y:-{a,b}:~}` gives `a:~ b:$HOME`).  `exec` of an autoload that can't be loaded
leaves the shell with 1.  Messages print their arguments through a port of nicezputs
with no exception for newlines (zsh's own trailing newlines, zftp's and sysopen's, are a
raw tail of zwarnnam); in a multibyte locale a non-printing character is `\uXXXX` and a
stray byte `\M-…`.  A backquote's text is parsed once, the child runs that program.
`for ((` cut off names its last part with text, or `((`; WordError and read_arith share
`parse_error_near`.  In double quotes a `\` in a `${=…}` operand quotes only `$`, `` `
``, `"` and `\`.  MAGIC_EQUAL_SUBST does `=cmd` after `:`.  `fu/p.py` reads output bytes
with backslashreplace and `-n` strips the old `jfsh: cmd:` form only for builtin names
(`fu/builtins.list`).  Still different: `${x:-a:~}bc` (zsh sees `~bc` across the
operand's end); `- noglob echo a*` and `x=noglob; exec $x echo a*` glob; `emulate sh -c
'f() { cd /nx; }; f'` gives zsh `f:cd:1:` (jfsh `f:cd:`); `KEYBOARD_HACK` isn't special
(imported); `EUID=1` in front of a command; under SH_FILE_EXPANSION an array element's
`~` and `=cmd` after `:`; in a single-byte locale bytes above 127 print as they are.
Tests: `FollowupsM12.ReviewRound2AsZshC` and `ProcessIdParameters`.

Follow-ups, round 3.  (The gate on the operand pass this round added was too narrow and
misdescribed zsh; round 4 replaces it.)  `UID=… cmd` (and EUID, GID, EGID) goes through
the setter: a failure stops the command (a function's whole line), a success exports the
value for it.  A failed setter halts `(( ))` at once (`x=1, UID=0, y=2` leaves y unset,
status 2), and a subscript's (`a[UID=0]=1`) gives no second error.  A C1 control prints
as `\M-^X`, also as a byte of a single-byte locale.  Loading an autoload for a call (or
a trap) names $0 after the function under FUNCTION_ARGZERO, so a script's load error is
`TRAPUSR1:1: …` (`load_autoload_as_call`); after a failed `autoload +X` the function is
an empty body (zsh's dummy_eprog): calls run nothing with status 0, and it still lists
as marked. Still different: `${(U)x:-a:~}` (zsh `A:$HOME`; main too); U+E0001 prints raw
in zsh, `\U000e0001` in jfsh; `private UID` gives `UID=0` (zsh the getter's value);
`TRAP1() {…}; kill -1 $$` zsh ignores, jfsh dies; `f() { readonly UID=0; }; f` zsh
"read-only variable: UID", jfsh "failed to change user ID"; `y=${x:-a:~}${x:=b:~}` zsh
"no such user or named directory: b"; under `emulate sh -c` a function's `$LINENO` is 0
where zsh's is 1 (`af:1:` after `autoload -X`); a prefix `SECONDS=…`/`OPTIND=…` in front
of a function (main too).  Tests: `FollowupsM12.ReviewRound3AsZshC`, more rows in
`ProcessIdParameters` and `AutoloadedTrapFunctions`.  The test Shell is named as a -c
string (`jfsh`), so four `BuiltinsM7Review.BuiltinsAsZshC` rows that had the function's
name now have zsh's `jfsh:1:`.

Follow-ups, round 4.  zsh's "tokens survive" model for an operand in an assignment's
value: the operand's `~`, `=` and `:` as written (none quoted or from an expansion) stay
active in the word (`Value::assign_tokens`, made unquoted again when the value goes into
the field), so the assignment's own filesub (`Expander::scalar`, `words(…, true)`)
expands them on the final value, after case, join and split flags and through nesting:
`y=${${x:-a:~}}`, `${(L)x:-a:~}`, `${(U)x:-a:~}` (`A:$HOME`), `${=x:-a:=ls}`,
`${x:-${z:-a:~}}`, and `y=${x:-a:~}bc` is zsh's "no such user or named directory: bc".
(e), (V), (Q), (%), `#`, modifiers, pattern operations and the `=` family rebuild the
text, which comes out literal (also for a plain operand nested in one).  After a failed
`autoload +X` a call runs nothing (status 0) but no body is stored, so `whence`,
`which`, `type` and `$functions` still show the autoload, and each `+X` tries the load
again.  `.` of a missing file names $0 after it under FUNCTION_ARGZERO, so a script's
message is `./nofile:.:1: …`.  Still different: `UID=0 true &` gives `wait` 1 (zsh 0);
`%x` in an autoloaded function run from a script names the script (zsh the function's
file); `setopt shfileexpansion globsubst; y=${x:-a:~}` and `emulate sh/ksh -c
'y=${x:-a:~}'` give `a:$HOME` (zsh `a:~`, main too); `${+x:-${z:-a:~}}` is 0 (zsh's
parse takes `+x:-…` otherwise); `typeset -i x=1+` status 1 (zsh 0) and `trap 'echo exit
[$v]' EXIT` in a function, no-match status (main too).  Tests:
`FollowupsM12.ReviewRound4AsZshC` and more rows in `AutoloadedTrapFunctions`.

Follow-ups, round 5.  The operand's tokens are tracked per character
(`Value::token_mask`: '1' at an `~` or `=` the operand wrote unquoted, '0' at another),
so only those are made active again in the word (`reactivate`); text laid out
differently (joined) gets them back only when all were tokens.  A value that (e), (Q),
(V), (%), `#`, a modifier or a pattern operation rebuilt also loses them in the words it
keeps (`drop_tokens`): `y=${x:-${(e):-a:~}}` is `a:~`, `y=${x:-${(e)x:-a:~}:~}`
`a:~:$HOME`, and a substitution's or a parameter's `~` stays text (`${x:-a:~$(echo
':~')}` is `a:$HOME:~`).  An assignment's `~` and `=cmd` after `:` follow any `:`,
quoted or from an expansion, as zsh's strchr (`y="a:"~`, `v=a:; y=$v~`), only the `~` or
`=` itself must be active.  After a failed `autoload +X` a call is one of a shared empty
function, never stored: its redirections, prefix assignments, xtrace and `exec` work as
for any function.  Still different: `${(b)x:-a:~}` (zsh `a:$HOME`),
`${${x:-a:~}:s/a/b/}` (zsh `b:$HOME`), `${(pj:\::)x:-a:~}`, `${x:-${x:-a:~}[1,3]}` (zsh
"no directory expansion: ~[1,3]"), `h=([k]=${x:-a:~})` (zsh "bad subscript for direct
array assignment"); after a failed `autoload +X`, `autoload -R f` (zsh status 1, two
messages), `autoload +X $PWD/d/f` (zsh 1, jfsh loads it) and `${(t)functions[f]}` (zsh
empty).  Tests: `FollowupsM12.ReviewRound5AsZshC` and more rows in
`AutoloadedTrapFunctions`.

Follow-ups, round 6.  `~` and `=cmd` after the first `=` are PREFORK_TYPESET's, only a
command word's under MAGIC_EQUAL_SUBST (there also `k==ls`, and after a `:` only past
that `=`); an assignment's value and an array's elements, with or without the option,
get PREFORK_ASSIGN's start and after-`:` ones (`y=a=~`, `y=${x:-a=~}`,
`o=(--prefix=~/x)`, `typeset -A h=(k a:~ j a=~)` are `a=~` where they were `a=$HOME`;
`o=(=~)` is "~ not found").  The operand's token mask has one place per character, so a
case flag that changes a character's byte length keeps it aligned
(`y=(${(L)x:-Ɐ:"~" İ:~})` is `ɐ:~ i:$HOME`).  Under SH_FILE_EXPANSION an assignment's
value has them on the word as written, after each `:` outside its expansions, and none
in what the parameters give (GLOB_SUBST's tokens neither: `emulate sh -c
'y=${x:-a:~}'` is `a:~`); an array's elements after each `:` too (`a=(a:~)`), and
never MAGIC_EQUAL_SUBST's (as on main before).  Still different, as on main: the flag
`(a)` is "error in flags" (`${(Oa)x:-…}`), and `o=([1]=a:~)` globs (zsh 5.9 `a:~`, jfsh
"no matches found").  Tests: `FollowupsM12.ReviewRound6AsZshC`.

Follow-ups, round 7.  SH_FILE_EXPANSION's `~` and `=cmd` are those of the lexed word: an
unquoted `~` in a `${…}` counts (`emulate sh -c 'y=${x:-a:~/b}'` is `a:$HOME/b`, `~}`
stays), the text of a `$(…)` (nested parens counted) or `…` never does
(`` y=`echo a:~/x` `` is `a:~/x`), and in an assignment any `:` starts one (also `\:`).
Under PREFORK_TYPESET the start is done first, its error first (`echo =ls=~` is "ls=~
not found"), and the first `=` is looked for in what it gave.  The words of a
BINF_MAGICEQUALS builtin (typeset, declare, export, float, integer, local, private,
readonly, alias, hash) not parsed as the reserved word are PREFORK_TYPESET's once the
words so far name it past the precommand modifiers (`builtin typeset a=b:~`, `$t`,
`\typeset`, `noglob typeset`, `alias x=~`, `hash foo==ls`); the reserved word's are never
MAGIC_EQUAL_SUBST's (`typeset "a"=b:~` stays, as zsh's `type != WC_TYPESET`).  The words
are expanded one at a time for it, CSH_NULL_GLOB's "no match" still for the whole list.
Still different, as on main: `$(case a in a) echo b;; esac)` and `${x:-$(echo })}` are
parse errors; `~éé` (a non-ASCII user name) stays literal (zsh "no such user or named
directory: éé"), also `${(r.4..é.)x:-:~}`; `integer a=~` is status 1 (zsh 0); `builtin
typeset -a a=b:~` assigns (zsh "inconsistent type for assignment"); `${(C)x:-éa}` with a
combining accent is `ÉA` (zsh `Éa`); NO_MULTIBYTE `(L)` of a multibyte character; the
order `typeset -A` lists elements in; `ǅ` title case (libc); `disable -r typeset`; `hash
-d`.  Tests: `FollowupsM12.ReviewRound7AsZshC`.

Follow-ups, round 8.  The search for a BINF_MAGICEQUALS builtin reads the precommand
modifiers as zsh's execcmd_exec (`name_command`): `builtin`, `-` and `exec` (its options
read there, never as the command) also after `builtin`, a function first unless after
`builtin` or `command`; a word read as the command that gives no words or keeps a token
(an active glob character, a literal `-`) ends it with none (`c=; $c export b=~/x`,
`expor? b=~/x`, ` - typeset` stay `~/x`; `builtin builtin export`, `x=-; $x typeset`
expand).  The words are expanded one at a time only until the command is named, then the
rest at once (20 words, 300k runs: 1.18 s before, 0.90-0.92 s now, main 0.86 s; the rest
of the gap predates this round).  PREFORK_TYPESET is every word's of such a command or
under MAGIC_EQUAL_SUBST, with or without `=`: without one only the start, ended by a `:`
(`echo ~:x =ls:x` is `$HOME:x /bin/ls:x`).  filesub goes left to right, the first error
ending it: the start, after the first `=`, after each `:` (`a==nosuch:=nosuch2` is
"nosuch not found").  Still different, as on main: a reserved word typeset whose value
fails to expand leaves status 1 (zsh 0: `true; export a==nosuch; echo $?`, `local
a==nosuch`, `export a=$((1/0))`, `export a=(=nosuch)`, `setopt cshnullglob; typeset b=1
q*`, `integer a=1+`); zsh does all substitutions before any globbing (`echo * $(touch
zz)` lists zz); the reserved word typeset goes before a function, an autoload or
`disable` (`function export {…}; export a=1` runs the builtin, `autoload -Uz local`,
`disable typeset`; `typeset() {…}` is a parse error in jfsh); `x=noglob; $x echo *`
(zsh `*`); `typeset -Z`; `setopt nonomatch; x=export; $x =nosuch=a` (zsh "bad
assignment", status 0).  Tests: `FollowupsM12.ReviewRound8AsZshC`.

Follow-ups, round 9.  `name_command` checks each word it reads as the command or a
modifier for tokens (a per-word flag from `Expander::words_into`), also after exec's and
command's options (`command expor?`, `exec typese?`, `exec - export` stay); under
POSIX_BUILTINS nothing after exec is looked at; exec's -a takes a word only when its
value isn't in the same one (one helper with exec_simple_command: `-afoo`, `-al`, `-aa`);
every modifier but `builtin` and `command` clears what those chose (`builtin exec hash`
runs a function `hash`).  noglob drops a `builtin` before it (`builtin noglob f` runs
the function), and `-` is read as a modifier there too (`- noglob echo a*`).  A
value-less local of a read-only special is read-only with the special's value, type and
base (`local PPID` is `typeset -i10 -r PPID=…`; LINENO's and HISTCMD's now listed).
Simple commands: words appended in place (`words_into`), `~` and `=` checked inline,
brace expansion skipped for words without `{`, exec_simple_command's arguments by
reference.  Timings (hyperfine, `: a … t` 600k runs / `:` 2M / `: a … i` 300k): main
1.71 / 1.10 / 0.50 s, round 8 about 1.84 / 1.25 / 0.55 s (scaled), now 1.28 / 1.08 /
0.38 s.
Still different, as on main: `fflush(nullptr)` after each builtin is about a fifth of a
builtin loop; `local ZSH_SUBSHELL`/`TTYIDLE` are empty (not parameters here) and
`typeset -p` of them, or of ERRNO, is "no such variable" (zsh prints nothing); functions
named noglob, builtin or exec are never called; `disable builtin; builtin export …`
still runs (zsh "command not found: builtin"); `setopt posixbuiltins; command -p export
…` and `builtin command export …` are "command not found: export"; `setopt
posixbuiltins; command noglob echo a*` globs; `set -x; (builtin exec echo hi)` and
`(exec exec export …)` trace two lines (zsh one), `x=(exec -a); $x export b` traces
`'b=~/x'` (zsh `export`); `disable export; export b=~/x` (zsh still runs the reserved
word); `export -x` isn't "bad option"; `x=export; time $x b` is a parse error; `float
b=~` is status 1 (zsh 0).  Tests: `FollowupsM12.ReviewRound9AsZshC`.

Follow-ups, round 10.  A read-only special, and a function's local of one (now marked
special too), keeps -r (`+r` is "can't change type of a special parameter", also at the
top) and its type: an integer special but $SECONDS takes no -F or -E (`local -F LINENO`,
`local -E PPID`, `local -F EUID`, `local -F RANDOM`), while `typeset -i8 PPID` only
changes the base.  A nested local of one takes its caller's value, type and base (`local
-i8 PPID` then `local PPID` in a callee is `typeset -i8 -r PPID=…`), and `local -i`
alone gives no base (`typeset -ir PPID=…`).  After exec, a word that gave nothing
following an option or -a's value is zsh's error ("exec requires a command to execute",
"exec flag -a requires a parameter"); right after exec it ends the options.  Still
different, as on main: after such an empty word zsh reads the next word as the command
(`exec $x -l alias` is "command not found: -l"); disabled modifiers still act (`disable
noglob; noglob typeset a=~`, zsh 127; `disable exec; (exec typeset a=~; echo y)`, zsh
"command not found: exec" then `y`; `disable command; command typeset a=~`, zsh 0, jfsh
127); a quoted or escaped noglob isn't one (`"noglob" echo /bin/z*`, `\noglob`, `builtin
"noglob"`); `local zsh_eval_context` and `local ZSH_EVAL_CONTEXT` are listed without
-T; `integer a=~`, like `float b=~`, is status 1 (zsh 0).  Tests:
`FollowupsM12.ReviewRound10AsZshC`.

Follow-ups, round 11 (review approved; still different, all as on main).  `typeset -T`
on a special isn't refused (`typeset -T PPID ppid; ppid=(1 2)` changes $PPID; zsh "can't
change type of a special parameter", status 1, and `typeset -T x status` goes on where
zsh ends the line).  COLUMNS, LINES, SHLVL and ERRNO are held as scalars, so `typeset -F
COLUMNS` is accepted and `local ERRNO` / `local SHLVL` list as `typeset ERRNO=''` (zsh
`-i10 … =0`).  `local -x` of a special (status, RANDOM, PPID, LINENO) exports it; zsh
doesn't.  `local ARGC`, like ZSH_SUBSHELL and TTYIDLE, gets an empty value (zsh
`typeset -i10 -r ARGC=<count>`).  `${(t)}` of a `-h` local of a special reads the hidden
special (`local -h status=4` gives `integer-local-readonly-special`; zsh
`scalar-local-hide`).  The `exec $x -l` item above also holds after `builtin`:
`x=; builtin $x exec -l echo hi` runs echo (zsh "command not found: -l", 127).

**Remaining**
- Function tracing (`functions -t`/`-T`, PM_TAGGED) doesn't exist, so `emulate` in a
  traced function doesn't turn XTRACE on (M17's `functions -t`).
- Pattern disables (`disable -p`, LOCAL_PATTERNS) don't exist (planned with `disable
  -p/-a/-r`); `emulate -L` sets LOCAL_PATTERNS for nothing.
- RESTRICTED is only a flag (see M8's Left).
- Non-ASCII identifiers (`é=1`), which zsh allows unless POSIX_IDENTIFIERS, aren't
  recognised anywhere (lexer, expansion, typeset).
- (POSIX_JOBS: fg and bg print just the job text, subshells and `$(jobs)`: M19b.)
- CSH_JUNKIE_HISTORY (`!` alone is the previous command): the history expansion's.
- A hash of several elements under KSH_ARRAYS named without `[@]` gives the first value
  in zsh's hash table order, jfsh's first by key.
- A function loaded by `autoload -X` keeps its stub's definition place in zsh
  (`$funcsourcetrace` `zsh:1`); jfsh gives its file's (`…/af:0`), as on main.
- Under NO_EVAL_LINENO a function's first run through `autoload -X` counts no lines in
  zsh (`$LINENO` 0 on every line); jfsh counts its file's lines, as on main.
- KSH_GLOB is M13's, BASH_REMATCH M14's; RC_QUOTES and IGNORE_CLOSE_BRACES aren't
  read by the lexer yet (outside M12).

**Tests**
- `tests/emulate_test.cpp`: under each emulation, `[[ -o option ]]` reports the
  right defaults; `KSH_ARRAYS` indexing switches base; `SH_WORD_SPLIT` splits
  scalars; `POSIX_BUILTINS` keeps assignments after special builtins;
  `POSIX_TRAPS` keeps an EXIT trap set in a function for the shell; a login `sh` reads
  `/etc/profile`.

### M13. Expansion and glob completeness [exec/expand], [glob/*]

**Phase 13a — done** (branch `jfsh-m13a-expansion`): the parameter-flag
and element-filter / modifier gaps that compsys and shipped functions
depend on.
- **`${x:#pat}` / `${(M)x:#pat}`** — array filter: drops elements that
  match the pattern (scalar becomes empty on match); `(M)` inverts to
  keep matches instead.  Pattern operand read with `dq=false` so glob
  characters stay active inside a `"..."` substitution.
- **`(V)` flag** — visible representation: `\t` / `\n` / `\r` / `\\`
  and `\xNN` for every other control byte; empty element renders as
  `''` so it survives splitting.
- **`(#)` flag** — arithmetic-evaluate each element through
  `math_eval()` with the shell's math function registry; a non-numeric
  element folds to `0`, as in zsh.
- **`(c)` flag** — character length per element (`${#x}` per array
  element).
- **`(w)` flag** — word count per element (IFS-split).
- **`(D)` flag** — abbreviate home-relative paths: `/home/user/x` →
  `~/x`.  Named directories (`hash -d`) stay M17.
- **`(M)` flag** — now parsed as a ParamFlag so `${(M)x:#pat}` works.
- **`:s/pat/repl/` / `:gs/pat/repl/` / `:&`** modifier: history-style
  substitution chained after the existing `:h :t :r :e :u :l :q :Q :a
  :A` modifiers.  Any delimiter (`/`, `|`, `:`, …); `:&` repeats the
  last `:s` pattern/replacement.
- **No-op path unjoined under dq**: `"${(flag)x}"` on an array no
  longer pre-joins before the element-wise flags run; the final
  dq-join still collapses the result at the end.
- 27 new tests in `tests/subst_m13_test.cpp` cover filter / (V) / (#) /
  (c) / (w) / (D) / :s / :gs / :& and their interplay with `:t`.

**Phase 13b — done** (branch `jfsh-m13b-expansion`): the rest of the
expansion list, leaving globbing for the next phases.
- **`${^x}` / `${^^x}` / `RC_EXPAND_PARAM`** — the word around an array
  is copied once per element (after `${=x}` splitting), two `^` arrays
  in one word make the cartesian product, an empty array removes the
  word, and `"${^a[@]}"` distributes inside double quotes too (a plain
  `"${^a}"` still joins, as in zsh).  `${^^x}` turns the option off.
- **Subscript flags** `[(r)pat]` `[(R)pat]` `[(i)pat]` `[(I)pat]`, with
  `(e)` exact matching, `(n:N:)` Nth match and `(b:N:)` begin-at; on a
  scalar they search character positions; on an association `(r)`/`(R)`
  search values, `(i)`/`(I)` keys, and `(k)`/`(K)` use the keys as
  patterns; `(w)` / `(s:sep:)` index words of a scalar.  Unquoted
  parameter values in the subscript are pattern text (`${a[(r)$p]}`),
  quoted ones literal.  `(i)` honours `KSH_ARRAYS`.
- **Padding** `(l:n::fill::once:)` / `(r:n::fill::once:)`: width is
  arithmetic, any delimiter (including `<…>` pairs), truncation keeps
  the rightmost (l) or leftmost (r) characters, multi-character fill
  aligned as zsh does, both flags together centre the word.  Applied
  after double-quoted joining.
- **`(%)`** prompt-escape expansion through `Executor::expand_prompt`;
  **`(e)`** re-expands parameters, command and arithmetic substitutions
  in the value, leaving quotes alone.
- **`:c`** (command path) and **`:P`** (physical path) modifiers.  `:x`
  and `:G` are history-only in zsh (it reports "unrecognized modifier"
  in `${…}`), so they stay out.
- **`${x:-word}` globbing**: the operand's words keep their quoting, so
  `${x:-*.md}` globs while `${x:-$y}` and `${x:-"*.md"}` do not.  Also
  for `:+` and `:=`.
- **Failed `${x?}`** already ended a non-interactive shell (subshells
  only end themselves); the stale TODO is gone and tests pin it.
- 37 new tests in `tests/subst_m13b_test.cpp`.

**Expansion** (left after 13b; see the review's Left below)
- Named directories for `(D)` and `(%)`'s `%~` (M17: `hash -d` is not
  there yet).  (`(g)`, `(S)`, `(B)`/`(E)`/`(N)` came in M15c; subscript
  flags on the left of an assignment, `a[(i)x]=y`, `h[(r)v]=…`, work, and
  the M13 review checked them against zsh.)

**Glob** — done: the flags and qualifiers came in M15c, `KSH_GLOB`, the
qualifier set and `CSH_NULL_GLOB` in the M13 review (below), which also
added `tests/expansion_m13_review_test.cpp` for them.

**Phase 13c — done** (branch `jfsh-pattern-vm`): pattern matcher: zsh
semantics and a linear-time VM.

The M3/M15c merge (7c5d28d) left two matchers in `src/glob/glob.cpp`.
`SetMatcher` is a position-set NFA that decides matches and prefix
lengths. `Matcher` is a backtracker that fills in `(#b)` groups and runs
`(#aN)`. A review against zsh 5.9 found that `##`, `/` and `//` pick the
longest match where zsh picks the first end its greedy search reaches,
that a `^` past the start of a branch is literal text, that `$mbegin`
and friends count bytes, and that `(#aN)`, case folding and empty
repeats differ from zsh. It also found patterns that are still
super-linear. The reviewer's reproducers and a differential tester
against `zsh -f -c` are in the review scratch directory; every item
below adds its cases to `tests/glob_test.cpp` / `tests/subst_test.cpp`
with expected values from zsh 5.9.

```mermaid
flowchart LR
  A["13c.1 zsh semantics<br/>^ anywhere, first-found end,<br/>flags, | in operands"] --> B["13c.2 Pike VM<br/>decide + capture + end<br/>in one linear pass"]
  B --> C["13c.3 (#aN) to zsh's rules<br/>on the backtracker"]
  B --> D["13c.4 performance<br/>and cleanup"]
  C --> D
```

Policy decisions:
- **`~` exclusions follow the documented set semantics.** zsh tests an
  exclusion at the first point its backtracking reaches it, so
  `[[ ba = (b|ba)~b ]]` fails in zsh and matches in jfsh. That order has
  no linear-time form. Tests pin the jfsh result, with a comment naming
  the zsh difference.  zsh compiles `^x` as `*~x`, so `^` falls under the
  same policy.
- **The `(S)` + `(#s)`/`(#e)` quirks** (`x=abc; ${(SB)x#(#e)}` is `1` in
  zsh) are pinned the same way unless 13c.1 finds their cause in zsh's
  getmatch and they come out of the same rule.  (13c.1 found it: they come
  from igetmatch's structure and its stale PAT_NOTSTART/PAT_NOTEND, and
  are now copied.)
- **`(#aN)` stays on a backtracker.** A linear form (NFA states × error
  count) is possible, but matching zsh's exact error placement and
  capture order is risky, and `(#a)` is rare and used on short input.

**13c.1 — done** (branch `jfsh-pattern-vm`): zsh semantics on the current
matchers.
- **`^` anywhere under EXTENDED_GLOB** negates the rest of its branch, up to
  `|`, `)` or `~` (`a^x`, `*^b`, `(#i)^*.txt`, `a|^b`, `a~^b`), as a
  one-alternative negated Group.  The top level is one Group too, so
  `Impl::negate`/`excludes` are gone.
- **First-found end.** `match_prefix(longest)` runs the backtracker with
  the end left open and returns the end zsh's greedy search reaches first;
  the set matcher still filters out subjects with no match and gives the
  shortest end.  The backtracker gives up (`deep`) on a stack nearly used
  up or after 2^22 + 16·(n+1)·(pattern size) steps, and then the longest
  end is used; a `PrefixSearch`, kept by the caller for one search (one
  ${x//…}), remembers a give-up on steps so later positions do not pay it
  again.  (13c.2: the VM finds the end itself, so
  `x=${(l:300::a:)}c${(l:300::a:)}; ${#${x##*a*a*a(c|ca)}}`, 299 here, is
  zsh's 300.)
- **zsh's igetmatch.** `get_match`/`substitute` go through one
  `find_match`, shaped as igetmatch: (S)% and (S)%% scan for the nth start
  from the end; (S)#'s empty match at the end is reported at the start
  (${(SB)x#(#e)} is 1); a shortest search leaves (#e) failing after it and
  (S)% looks for its shortest with the (#s) and the character index of the
  last start scanned, and % retries the empty match at the end with the
  (#s) of the last start (so on one character (#s) matches there) — the
  stale PAT_NOTEND/PAT_NOTSTART and ioff, so the (S) quirks of the policy
  above come out of the same rule; zsh's tries at the end take the byte
  length as their index; (B)/(E)/(N)/(M)/(R) join with spaces even when
  empty.  `${x#…}`, `${x%…}` and `${x:#…}` now set $match/$MATCH for
  (#b)/(#m), as zsh does.
- **Character positions.** $mbegin/$mend/$MBEGIN/$MEND count characters
  (`set_match_params` takes the start's character index);
  `PatternMatch` stays in bytes.
- **Case flags on non-ASCII.** Under MULTIBYTE a literal is one code point
  compared with zsh's CHARMATCH (towlower/towupper); brackets are never
  folded, for (#i), (#l) and NO_CASE_GLOB alike (zsh's filename generation
  checked: `setopt nocaseglob; print [a]*` lists `abc`, not `ABD`).
  `GlobPatternMatch.BracketExpressions` pinned the old folding and now pins
  zsh's.
- **Repeats** as zsh runs them: one-character x#/x## in a loop (no
  recursion per character, so (#b)(a#) on 200k gives its group); complex
  x# with zsh's P_WBRANCH marks (while the outermost x# on a node tries a
  repeat, a repeat is tried from a position once, so an empty repeat ends
  it with its groups kept and nested repeats stay polynomial; the marks
  are dropped before the outermost one tries what follows, kept in a
  per-node hash set); (#cN,M) with P_COUNT's per-node start, stale values
  included.  The stale start makes zsh reject matches the set matcher
  finds (`[[ cba = (?|cb)(#c1,2) ]]` fails), so with a (#cN,M)
  (`Impl::counted`) the backtracker decides and the set matcher only
  filters; when the backtracker gives up the set matcher's answer stands.
  x#'s node takes its operand's case flags.
- **At most 9 (#b) groups.**  Flags of exclusions, as zsh: at the top
  level a `~` exclusion and the text after `^` start with the flags their
  branch ends with (so `(#b)*~(aaa)` has a group), inside a group with the
  group's flags (`((#i)a~A|b)` matches `a`); both without (#aN).  A `~`
  right after leading flags excludes (`(#i)~a` matches the empty string).
- **Bad patterns**: unknown flags, (#a) without a number or over 254,
  (#s)/(#e) not alone, (#c) not right after a piece, `#` with nothing to
  repeat, `*#`, `x###`, an unclosed `(#`.  `CompiledPattern::bad()`;
  [[ ]] fails with status 2, `case` with 0, ${…} (and `:s` with
  HIST_SUBST_PATTERN) with 1, globbing with 1 (or the word as is under
  NO_BAD_PATTERN), each ending the command line.
- **`|` in operands**: written outside parentheses in ${x#…}, ${x/…} or a
  HIST_SUBST_PATTERN `:s` it is text; one from $~var alternates.
- **Bytes**: a pattern byte that starts no character matches only such a
  byte; zsh's anchored `*`/x# before final literal text compares that text
  with the last bytes of the subject (`(|\xc3)?#\xa9` matches é,
  `(|\xc3)\xa9` does not), copied as `TailLiteral`.
- Filename generation compiles each segment once, not once per
  directory.  `SubstReview.DeepNestingFailsCleanly` no longer pins the
  depth where the stack runs out.
- (#cN,M) reads its numbers as zstrtol: blanks (and newlines) and a sign
  may come first, a lone sign is 0, a negative M is no limit and a
  negative N is 0.
- Tests: `Pattern13c.*` (18) in `tests/subst_test.cpp`,
  `GlobPattern13c.*` (10) in `tests/glob_test.cpp`, expected values from
  zsh 5.9; `ExclusionsFollowSetSemantics` pins the policy divergence.
- Random differential tests against zsh (lines that differ, before 13c.1
  → after): review gen.py 3 seeds × 3000 per mode, plain 116 → 48, (#b)
  2929 → 97, (#b) without `^`/`~` 1049 → 0, genb 616 → 43; review2
  gen3.py without `^`/`~`, 11 seeds × 3000: 30532 → 0; gen5.py ((#c)),
  seeds 1-5 × 4000: 1840 → 0.  gen3.py with `^`/`~` still differs (with
  $match reset per case, 75-104 lines per seed), and every such case has
  `^` or `~`.  zsh tests an exclusion only after the rest of the pattern
  has matched, and keeps per-invocation sync marks that attempts rejected
  later (by that exclusion or an inner one, `^` being zsh's `*~`) leave
  behind: `[[ ba = (b|ba)~b ]]` and `((^)#~b)` on anything fail in zsh;
  `${x##(#b)(^ac)(#c1,2)}` on `ac` takes one repeat in zsh, two in jfsh
  (not reduced further).  The policy keeps set semantics.

Left after 13c.1:
- zsh drops MULTIBYTE in top-level alternatives after the first
  (`[[ é = a|? ]]` fails in zsh); not copied.
- An unclosed `(` or `[` in [[ ]] or ${x#…} is text in jfsh, "bad pattern"
  in zsh (`x='a(b'; ${x%%(*}`).
- Unrelated, seen in the differential test: zsh's ${(qq)a} of an empty
  array is `''`, jfsh's is nothing.
- Flags leaking past (#cN,M) are copied (`Node::leaks`): when a further
  repeat of a one-branch group fails, the case flags zsh last set while
  trying it stay on for the literals that follow with no flag change of
  their own (`[[ aB = ((#i)A)(#c1,2)b ]]` matches), through enclosing
  groups that change no flags themselves.  The places that set flags are
  the changes in the counted group's branch and in one-branch groups
  inside it, and the ends of those that changed flags, which put them
  back; the backtracker notes the last one it passes.  The backtracker
  decides such patterns (`Impl::leaky`) where the VM does not follow
  (13c.2, `Impl::vm_leaks`).  A group with a `~` puts its flags back, as
  zsh's exclusion does.  An approximation: zsh's leaked flags also reach
  earlier literals that an enclosing repeat or alternative runs again
  (`[[ AbA = (B|((#i)A)(#c1,2))# ]]` is 0 in zsh, 1 in jfsh); jfsh applies
  the leak only to literals after the count.  Missed leaks: a flag group
  under `##` or an inner (#c) in the counted branch
  (`[[ aB = (((#i)A)##)(#c1,2)b ]]` and `(((#i)A)(#c1))(#c1,2)b` are 0 in
  zsh, 1 in jfsh), and with (#aN) (`((#a1)(#i)A)(#c1,2)b` was zsh 0 /
  jfsh 1 on aB, zsh 1 / jfsh 0 on aaB; zsh's since 13c.3).  gen6 (review3,
  3 seeds × 3000) differs now in the mid-literal (#I) below, in s3 #2735 (the
  enclosing-repeat case) and in $match left over from it (#2736, #2737).
- Not copied: zsh drops the text after a mid-literal `(#I)` when no case
  flag is on, so `[[ Ba = B(#I)a ]]` fails and `[[ B = B(#I)a ]]` matches.
- Fixed in the M5 review (round 2): an error inside `eval` ended the whole
  command line; now it ends only the eval, and `${x?}` (zsh's hard error,
  `ExecContext::hard_error`) still ends the line.

**13c.2 — done** (branch `jfsh-pattern-vm`): one priority-ordered Pike VM
for every pattern without (#aN); `SetMatcher`, `confirm()` and the
set-matcher fallbacks are gone.
- `VmProgram` (`src/glob/glob.cpp`): the Node tree compiled to `Char`
  (a Lit, Any or Class through `Subject::one`), `AnyChar`, `Digit` (a
  `<lo-hi>` as an automaton over digits, saturating as zsh, longest
  first), `Split`, `Loop` (x#, `*`, the body of `^`: as zsh's P_WBRANCH
  marks, a thread arriving again at a position goes on with what follows),
  `Jmp`, `Boundary`, `Save`, `AtStart`/`AtEnd` (of the whole string, for
  windows), `CountInit`/`CountTest`/`CountInc` (P_COUNT: a counter, and
  where the repeat being tried began, so an empty repeat ends the count),
  `CtxStart`/`NegExit`/`ExclCheck`, `Tail` (TailLiteral, whole matches)
  and `Match`.  x## compiles its operand twice (up to a size), so a repeat
  from where the first one ended is tried before the first one's other
  ways, as zsh does.  Two entries: whole match (with the TailLiteral
  forms) and prefix.
- `Vm`: threads in zsh's backtracking order; a thread at the same
  instruction with the same state registers as an earlier one at that
  position is dropped.  The state registers are counters (past N, one
  that can no longer reach M before the end, an empty repeat counting
  too, is clamped to N, so `*(a)(#c1,100000)c` keeps one thread per
  instruction), where a repeat began (only whether it began here: a
  repeat that may match nothing keeps its states apart from those of one
  that began before, as zsh's frames are), context starts (as a class
  representative, see Contexts), and leaked flags.  One pass decides the
  match, the groups (2 registers per group, at most 9) and the end zsh's
  search reaches first (`First`: the last match recorded, lower threads
  cut); `Shortest` stops at the first end and takes its groups from a
  whole match of that window, `Ends` lists every end.  zsh tries each
  length of a shortest match on the text cut there, whose end counts as
  a place a character may start; that differs from the VM's run only
  before a byte that continues no character (`*`, or an exclusion's, may
  end there).  Without `^`/`~` the run decides those places itself: the
  threads a `Boundary` stopped there are followed again with it open,
  reading nothing (`Vm::cut_match()`); with them, a match of the cut text
  at each such place up to where the run stopped (`cut_ends()`).
  `x=$'\xa9A'; ${(M)x#*}` is empty, as zsh.  Registers live in a slab
  with a free list, visited sets use generation stamps, the buffers are
  thread_local and reused: a step allocates nothing once grown.  No
  recursion with the subject.
- Cached steps: a run with no state registers and no TailLiteral depends
  on its threads' instructions alone, but for the group registers, which
  only take the position.  After 8 steps its thread lists become the
  states of a DFA built as it goes (at most 256), each step on an ASCII
  byte cached where the position does not matter (not at lim, a
  character starting after it), with where each thread came from and the
  group registers it set; without the groups only the states are
  followed.  `b*`, `*/`, `.*`, `a##`, `(*)(*)c` on 200k run at the speed
  of HEAD's set matcher or better.
- Contexts: `^x`'s x and a branch's exclusions run as set programs beside
  the threads, each state carrying the starts it was reached from as
  ranges, so the starts that pile up after a `*` share one run.  Starts
  in the same states of a context, and matching here alike, go on alike:
  a thread's start register becomes the first of its class (`Vm::rep()`,
  from the ranges between the states' starts' ends, while a context has
  at most 16 states and 64 ranges), so `*(^*b)c` keeps one thread in the
  `^` rather than one per start, and `*(^*(^*(^*b)))c` is linear (3.6 ms
  at 2000 characters; HEAD did not finish in 120 s).  Set semantics, as
  the policy says.
- Flags leaking past (#cN,M) are followed by the VM where the count's
  operand matches in one way and holds no repeat, the count is in no
  repeat and there is no `^`/`~`: the further repeats are then one chain,
  walked once ahead with the backtracker to find the change of flags zsh's
  failed repeat passed last (memoized per repeat), kept in a Leak register
  for the literals that follow.  `x=${(l:20000::a:)}b;
  [[ $x = ((#i)A)(#c1,200000)B ]]` is now 0, as zsh.
- Routed to the backtracker, which decides (the VM only filters: these
  quirks only reject matches; where the backtracker gives up, the VM's
  answer):
  - `Impl::stale`: a (#cN,M) whose operand may match more than one way
    from a place (`calls_once()`: alternatives must start with literals no
    character matches both of; an exact (#cN) of such an operand is
    allowed; no `*`, x#, `<->`, `^`).  zsh's stale
    start depends on attempts that failed later, which a VM cannot know.
    `(a|b)(#c1,300000)` is not stale and runs on the counter.
  - `Impl::marks`: a repeat of a group inside another repeat
    (`nested_repeats()`).  zsh keeps the inner repeat's marks across the
    outer one's repeats, so a repeat is not tried again from a place an
    attempt that failed tried it from, even where what follows differs:
    `p='(#b)(((|?)#)|()a)#'; [[ ba = $~p ]]` sets the last group
    ($mbegin[4] $mend[4] are 2 1), which the VM alone leaves unset.
    Following it needs each mark's window as thread state.
  - Leaks outside the class above (no filter there: leaked flags allow
    more).
- The backtracker's step budget and give-up now matter only for those;
  `PrefixSearch::gave_up`, set when it runs out of steps (not of stack),
  in the longest search or the shortest, makes the rest of the search
  take the VM's answer.  Where it gives up, the answer the VM found when
  it filtered is taken, not run again.  A give-up inside an exclusion's
  test no longer reports a match (`backtrack()` checks `deep` first).
  (#aN) patterns are not compiled for the VM.
- A required-literal filter: ASCII literals without case flags every match
  has (`VmProgram::needs`); when one is missing from the rest of the
  subject nothing runs (`${x//(#b)(*)(*)c/x}` on 30 KB: 25 s without it,
  0.01 s).
- `PatternEngine` (glob.h) and `CompiledPattern::engine()` for tests:
  `Backtrack` routes every pattern to the backtracker (the oracle), `Vm`
  none.
- Tests: `GlobPattern13c2.*` (12) in `tests/glob_test.cpp` (the VM
  against the backtracker on 5 × 4000 random patterns × 6 subjects: with
  `^`/`~` whose contents have no repeats, counts, case flags, and the VM
  alone on patterns without group repeats; 250 patterns on 24-character
  subjects without groups, for the cached steps; the routed quirks; time
  bounds on 200k subjects, a 300000 count, a 20000-repeat leak, nested
  `^`, a count, `^` and `~` after `*`, the DFA shapes, 20000 stray
  continuation bytes, 30 KB prefix searches); `Pattern13c2.*` (6) in
  `tests/subst_test.cpp` with zsh's values; `Pattern13c.SearchStateIsPerCall`
  pins zsh's 300.
- Differential tests against zsh (lines that differ, unchanged from
  13c.1, outputs byte-identical): gen5 seeds 1-5 × 4000: 0; gen3 `x` 11
  seeds × 3000: 0; gen6 seeds 1-3: 1/1/7; gen.py (#b) without `^`/`~`: 0,
  plain 48, (#b) 97, genb 43; gen3 `excl` seeds 21/31: 222/215 (HEAD
  224/215, both changed lines now zsh's); the review's seeds 61-63 equal
  HEAD's but for gen6 62 (7, HEAD 8).  The VM against the backtracker in
  fuzzers (`(#b)`, `^`/`~`, counts, case flags, MULTIBYTE with é and
  stray bytes, 30-character subjects without groups): 0.
- Timings (HEAD → 13c.2, release, inside the shell; z is 200k a's, x
  `b` then 200k of `ab/c.d`, e 8000 a's): `[[ $x = b* ]]` 1.6 → 1.7 ms,
  `${x%%.*}` 0.5 → 0.6 ms, `${x##*/}` 1.0 → 0.8 ms, `${z%%a*}` 0.6 →
  0.5 ms, `${z%%a##}` 0.9 → 0.5 ms, `[[ ${z}c = (*)(*)c ]]` 2.5 → 1.7 ms,
  with (#b) 2.7 → 6.3 ms; `[[ ${e}bc = *(a)(#c1,100000)c ]]` 0.26 s →
  2.4 ms (zsh 1.23 s); `[[ ${e}c = *(^*b)c ]]` 0.28 s → 3.3 ms (zsh
  0.60 s), `(#b)*(^*b)c` 0.28 s → 3.5 ms, `(#b)(*)(*~*b)c` 0.31 s →
  3.8 ms; `x=${(pl:20000::\xa9:)}A; ${x#*[[:upper:]]}` 0.2 → 1.6 ms;
  `${z//a/b}` 17 → 17 ms; `${z##(a|b)#}` 24 → 0.9 ms; `${x#*((#i)A)(#c1,2)b}`
  at 20k 39.7 s → 19 ms (zsh 18.5 s); `${(S)x#*((#i)A)(#c1,2)c}` at 10k
  10.0 s → 10 ms (zsh 4.6 s), `${(S)x#((#i)A)(#c1,2)*c}` 0.30 s → 4 ms;
  `(a|b)(#c1,300000)` on 200k 38 s → 40 ms; `*^b` on 200k 103 s → 48 ms;
  `*(^*(^*(^*b)))c` at 2000 > 120 s → 3.6 ms.

Left after 13c.2:
- Inside `^` and `~` contents the VM keeps set semantics where the
  backtracker shares its repeats' marks with the rest of the match (as
  zsh, partly), and exclusions keep the policy's set semantics with the
  routed classes too: `p='(((^)#)~??)#'; x=ab; ${(M)x##$~p}` is empty in
  zsh, `a` in jfsh.
- x## whose operand, compiled twice, would make the program longer than
  32768 instructions loops back to its one copy, so its first repeat's
  other ways come before a repeat from where it ended (not zsh's order;
  only the groups can differ).
- The routed classes above.
- A (#cN,M) whose M is below the length of what follows it keeps its
  counts apart, so after a `*` it is quadratic (one thread per count:
  `*(a)(#c1,5000)c` on 8000 a's).
- (13c.4: the context fallback, the cut texts and the grouped steps are
  in 13c.4's notes.)

**13c.3 — done** (branch `jfsh-pattern-vm`): `(#aN)` as zsh 5.9's
pattern.c runs it (read from its source: patmatch's approximation code,
P_EXACTLY, P_END, and igetmatch), on the backtracker.
- **Literal strings.** A literal is in one of zsh's strings (P_EXACTLY,
  `Node::run`): a run of literals in a branch, ended by anything else,
  globbing flags included; the literal a `#` or (#cN,M) repeats is one of
  its own.  `Matcher::exact()` matches a string; only where it first fails,
  with errors left, does it try, each as one error, an extra input
  character, two characters the wrong way round inside the string, a
  wrong one and a missing one, then goes on with the rest of the string.
  A string that matched is not tried with errors when what follows fails.
  Characters are characters under MULTIBYTE.
- **Other nodes.** `?`, `[…]`, <lo-hi>, (#s) and (#e) never take a wrong
  character or go missing; when one fails, an extra character before it
  is an error and it is tried again (zsh's last gasp, `skip()`), and the
  error counts even at the end of the input.  So extra characters before
  (#e) are errors (`x=abcd; ${x#(#a2)ab(#e)}` is empty).
- **The end.** In a whole match extra characters after the pattern cost
  one error each (P_END), with the (#aN) in force there at run time;
  zsh compares a plain string as a string (PAT_PURES, `Impl::pure`, so
  `[[ x = (#a1) ]]` fails) and drops flags at the very end of a pattern
  (`[[ abx = (#a1)ab(#a0) ]]` matches).  `match_prefix` runs the search
  with the end left open (PAT_NOANCH, `Matcher::open()`): the longest is
  the end it reaches first (`x=cab; ${x##(#a1)ca}` is `b`), the shortest
  each length below that on the text cut there, as igetmatch;
  `PrefixSearch::below` passes the first search's end so the shortest one
  does not run it again with (#e) off.  The longest is one run per call,
  the shortest one more per cut length below its end, as zsh's
  (`${x#(#a1)*zz}` on 20k characters: 14.0 s, zsh 8.7 s); the lengths end
  on characters.  Existence checks ((S)%'s starts, (r) subscripts) take
  the one run (`x=z${(l:4000::ab:)}z; ${(S)x%(#a1)z*zz}`: 1.31 → 0.78 s,
  zsh 0.40 s).
- **zsh's exactend.** After an error zsh goes on with the rest of the
  string up to the end of the string that failed last; when the tries
  before failed in another string, that is another string's end
  (`Matcher::exact_end`): one before this string leaves nothing to
  compare, one after it the compiled pattern's bytes, which fail and use
  up the errors left.  So a missing character at the end of a string in a
  group, before more literals, costs that string twice over (`[[ ac =
  (#a1)a(b)c ]]` fails, `(#a3)(ab)c` matches), and a `?` or `[…]` between
  them changes it (`[[ a1c = (#a1)(ab)[1]c ]]` matches, `(ab)?c` does not).
  Exclusions, tested at the group's end in jfsh but after the whole
  pattern in zsh, leave it alone.
- **Run-time flags and errors.** The (#aN) in force is kept as zsh's flags
  word is (`cur_approx`): set where a flags node or a group's restore
  runs (`Node::reset`, `alt_end_reset`, `restores`; header flags at the
  start, (#a0) for later top-level alternatives), and put back with the
  error count (`Tally`) where zsh puts them back: after a failed
  alternative, x# or `^`, before each shorter `*` or one-character
  repeat (not after the last), and before each try at an error, which
  also puts back the case flags a (#cN,M) leaks (`passed`).  Not after a
  (#cN,M) or <lo-hi> whose attempts failed, so what they spent stays spent
  and the flags they set stay set: `[[ a = (#a2)(a[c])(#c0,1)acb ]]`,
  `[[ b = (#a2)((#a0)cab*)(#c0,2)cba ]]`, `[[ c11c = (#a1)((#a2)<1-5>)c ]]`
  fail as in zsh, and the recorded `((#a1)(#i)A)(#c1,2)b` is zsh's (0 on
  aB, 1 on aaB).  A x# mark takes the errors now even when an attempt with
  fewer was made there, as zsh's.  Exclusions run with no errors and no
  (#aN) but their own (`[[ ab = (#a1)ab~(#a1)ac ]]` fails); the branch
  before a top-level `^` keeps its (#aN) for its end (`[[ ab = (#a1)^ab ]]`
  matches).
- Top-level alternatives after the first start without the header's
  (#aN), the TailLiteral ones too (`[[ Ab = (#a1)c|b*b ]]` fails).
- Long subjects: no recursion per length any more.  zsh's search with
  errors is quadratic on a repeated group, so with (#aN) the step budget
  is quadratic in the subject, up to 2^28 steps (about 4 s):
  `x=${(l:1500::ab:)}; [[ ${x}d = (#a3)(a|ab|b)#cc ]]` matches (0.13 s,
  zsh 0.06 s; 3000: 0.52 s, zsh 0.25 s).  A repeat per character deeper
  than the stack gives up as no match (zsh's recursion crashes:
  `x=${(l:200000::a:)}; ${x##(#a1)a#}`).  Whenever the backtracker gives
  up in a ${x#…} ${x%…} ${x/…} search (`PrefixSearch::lost`, also from
  `matches(…, search)` for the % forms), the whole expansion is no match:
  the searches after it are skipped (so one budget bounds it:
  `x=${(l:300::ab:)}; ${x//(#a2)((ab|a|b)(ab|a|b))#cccc/Z}` 24.5 s →
  0.09 s, zsh > 100 s), and with (#aN) `find_match` calls `hit` (the
  replacement's expansion) only after a scan that lost nothing.  Timings (release, inside the
  shell, x 200000 characters of `ab`, HEAD → 13c.3, zsh):
  `${x//(#a1)abc/Z}` > 120 s → 15 ms (zsh 2.1 s); `${x##(#a2)abc}`
  230 ms → 1.6 ms (2.4 ms); `${x#(#a1)ab}` 50 ms → 1.6 ms (2.4 ms);
  `${x##(#a2)*abc}` 1.6 ms (2.0 ms); `${x%%(#a1)abc}` 72 → 26 ms (13 ms);
  z of 200000 a's, `${z##(#a2)a#}` > 30 s → 3 ms (gives up; zsh crashes).
- Tests: `Pattern13c3.*` (9) in `tests/subst_test.cpp`, `GlobPattern13c3.*`
  (4) in `tests/glob_test.cpp`, expected values from zsh 5.9.
- Differential tests against zsh: a new generator for (#aN), impl3
  `gen7.py` (literal runs, `?`, `[…]`, <lo-hi>, `*`, groups with `#`,
  `##`, (#c), nested (#aN)/(#i)/(#I)/(#a0), (#s)/(#e), (#b); modes
  `plain`, `mb` with é, `excl` with `^`/`~`, `alt` with top-level `|`;
  each case in its own process with a 5 s limit, ${x##} ${x#} (S)## (S)#
  // %% % (S)%, [[ ]] with $match and `case`): plain seeds 1-10, mb and
  alt seeds 1-4 × 3000: 0 cases differ; excl seeds 1-4: 2/3/2/6, all
  with `^` or `~` (zsh's exclusion sync marks, the policy above); the
  review's gen9 (top-level `|`): 0.  About 0.4% of the cases crash zsh
  (status 139; causes not traced, many have nested repeats:
  `[[ bba = (#a2)((c)#)# ]]`) and are not counted.  The earlier testers
  are unchanged: gen5 seeds 1-5 × 4000: 0; gen3 `x` 11 seeds: 0; gen6
  seeds 1-3: 1/1/7; gen.py (#b) without `^`/`~` 0, plain 48, (#b) 97;
  outputs byte-identical to HEAD's on all of them and on genb; the
  review5 engine fuzzer: 0.

Left after 13c.3:
- Exclusions with (#aN) keep the policy's set semantics: zsh tests them
  after the whole pattern, with sync marks that remember errors.
- A stale exactend after a later string is taken to fail; zsh compares
  the compiled pattern's bytes and could, with 16 or more errors left
  (or input holding those bytes), get through them.
- Filename generation: zsh counts (#aN)'s errors across the segments of a
  path (PAT_FILE keeps errsfound), jfsh per segment: with sub/abc and
  sub/xbc, `print (#a1)sux/xbc` is `sub/xbc` in zsh and both in jfsh.
  (Flags reaching later segments came in the M13 review.)
- A repeat per character deeper than the stack (about 10k repeats; zsh
  succeeds there and crashes further on) gives up as no match.  On
  `x=${(l:20000::ab:)}`, p='(#a2)(ab)##c', zsh gives the lengths 1, 1, 0,
  19999, 0 and 20000 for ${x//p/Z} ${x/p/Z} ${(S)x##p} ${(S)x#p} ${x%%p}
  ${(MS)x##p}, the jfsh binary 20000, 20000, 20000, 20000, 20000 and 0
  (no match; in-process tests, with more stack, get zsh's).  ${(S)x%p}
  and ${x%p} search from the end and agree (19999, 19998).  Searches
  past the 2^28-step budget give up the same way.
- Only the (#aN) part of zsh's flags word is kept at run time; case flags
  keep 13c.1's model (Node::leaks), with the approx tries putting back
  what a count leaks.

**13c.4 — done** (branch `jfsh-pattern-vm`): performance and cleanup.
- **The split.** `src/glob/pattern.cpp` holds the parser, the routing
  (`route()`: Impl::stale/marks/vm_leaks), the dispatch and the
  CompiledPattern API; `pattern_backtrack.cpp` the backtracker (`Matcher`,
  `backtrack()`, `backtrack_open()`, `repeat_once()` for the VM's leaked
  flags); `pattern_vm.cpp` the VM; `pattern_internal.h` (namespace
  `jfsh::pattern`, private, `#include <glob/pattern_internal.h>`) the Node
  tree, Impl, Subject and the entry points they share.  `glob.cpp` keeps
  filename generation; `pattern_syntax.h` gives it `pattern::bracket_end()`
  for its `[` check, apart from the matchers' internals.
- **Stray bytes.** `Subject::boundary()` lets a character start at a
  continuation byte that no character reaches (it scans back at most three
  bytes, not past where the run began, `Subject::origin`), so
  `[[ $'\xa9' = *? ]]` and `[[ $'b\xa9' = b*? ]]` are 0 as in zsh.  The
  VM's cut texts (`Vm::cut_match()`, `cut_ends()`) are gone: with the
  boundaries right a run agrees with zsh's tries on the cut text.  zsh
  counts the places of a match from its start with a conversion state a
  byte that starts no character leaves in error (macOS libc), so each byte
  after one counts as a character for $mbegin/$mend/$MBEGIN/$MEND
  (`chars_in(…, stray)`): `[[ $'\xffb\xff\xc3\xa9a' = (#b)(????)? ]]`
  gives $mend 5; (B)/(E)/(N) count apart and are unchanged.
- **One run for all starts.** `CompiledPattern::find_start()`: the first
  (or last) character start with a whole or prefix match, and a whole
  match's groups.  Starts after the last of a character every match has
  (`VmProgram::needs`) are not tried.  The VM tries the nearest starts one
  at a time (walking back by `boundary()` for the last) while that has read
  no more than one run reads, then runs once with a start at every
  character
  (`Vm::Starts`: threads in the order of their starts; a match cuts the
  threads after it, and with ascending starts stops new ones; a thread of
  a later start at the same state as an earlier one goes, as it has a
  match where that one has).  Cached steps add the new start (`NEW_START`).
  Where the backtracker decides, one call per start as before.
  `scan_match` uses it for `%`, `%%`, (S)% and (S)%% (also with (I:n:))
  and, after eight starts in a row without a match, for the next start of
  the (S)#, ${x/…} and ${x//…} scans.
- **(S) shortest searches**: once (#e) is off for the search and without
  groups, where the VM decides (`ordered_ends()`), the shortest search
  answers alone (it ends no later than the first-found one and exists
  where it does).  `${(S)x//a/Z}` on 20k: 3.9 → 1.6 ms (base 1.6).
- **VM.** A cached step's copies and ending threads are worked out when
  it is cached (`record()`, `COPY`, `dfa_dead`; not for runs that follow
  the states alone); `canon()` works on each
  register in place (`Inst::live_bits`); a context with many start ranges
  finds its classes by the states of each start asked for
  (`Ctx::by_items`), so `*(^(ab)#c)z` keeps one thread per class.
- Backtracker continuations are `FnRef` (non-owning) instead of
  std::function; one `Subject::range_ends()` for <lo-hi>'s saturating
  digit scan; `parse_flags` takes and returns its flags; blank lines
  between the case blocks of the parser's switch and the routing ones.
- Tests: `Pattern13c4.*` (4) in `tests/subst_test.cpp` (zsh's values:
  stray bytes, places after one, searches, benchmarks with time bounds:
  30 KB `${x//a/b}`, `(#b)(*)x(*)(*)(*)y(*)` at 200, nested `^` after `*`,
  `(#a1)` on 8 KB, the 200k shapes, the //, %, %% and (S) runs on 20k, the
  context of every other place); `GlobPattern13c4.*` (3) in
  `tests/glob_test.cpp` (find_start() against one call per start on 400
  random patterns, and on 80 under MULTIBYTE with stray bytes and
  subjects of 30 bytes or more; stray bytes and starts inside a character;
  time bounds).
- Differential tests (zsh vs jfsh, lines/cases): gen5 seeds 1-5: 0; gen3
  `x` 11 seeds: 0; gen6: 1/1/7; gen.py plain 48, (#b) 97, (#b) without
  `^`/`~` 0; genb 280/293/288; gen7 plain, mb, alt 0, excl 2/3/2/6; gen9 0;
  outputs byte-identical to 13c.3's on all of them; review6 gen8 (`(#a)`
  with stray bytes) seeds 21-23: 8/2/1 → 0, its other modes 0.  The
  review5 engine fuzzer (Auto modes): 0; a find_start() fuzzer (9 modes ×
  3 seeds × 2000): 0.
- Timings (release, best of 3 inside the shell, 13c.3 → 13c.4; z 20k a's
  unless said): `${z//a*[b]/Z}`, `${z%%a*[b]}`, `${z%a*[b]}`,
  `${(S)z#a*[b]}`, `${(S)z%a*[b]}`, `${(S)z//a*[b]/Z}` 0.36 s → 0.3-0.7 ms
  each, `${z//(#b)(a)*[b]/Z}` 2.0 s → 1.9 ms, `${z%%(#b)(a)*[b]}` 2.0 s →
  0.7 ms; z 20k of ab: `${(S)z//a*b/Z}` 0.28 s → 1.8 ms,
  `${(S)z//(#b)(a*b)/Z}` 1.75 → 1.36 s, `${(S)z%%a*c}` 4.7 → 0.0 ms,
  `${(SI:5000:)z%%a}` 0.7 → 0.7 ms, `${(SI:500:)z%a*b}` 1.1 → 0.2 ms;
  `z=${(l:16000::ab:)}; [[ ${z}z = *(^(ab)#c)z ]]` 10.8 → 0.79 s; 200k
  `(#b)(*)(*)c` 5.1 → 4.4 ms, `(a|b)(#c1,300000)` 41 → 31 ms, `*^b` 73 →
  49 ms; `${(S)z//a/Z}` 2.9 → 1.6 ms.  On f=/usr/local/lib/foo.tar.gz, 100000
  times: `%.*` 0.136 → 0.137 s, `%%.*` 0.237 → 0.205, `%/*` 0.169 →
  0.160, `%u*` 0.207 → 0.187, `%q*` 0.155 → 0.138, `(S)%/` 0.158 →
  0.146, `(S)%l*b` 0.313 → 0.254, `%[/]*` 0.215 → 0.200, `//\//:` 0.235
  → 0.221, `##*/` 0.221 → 0.220, `#*/` 0.259 → 0.255, `%%/*` 0.183 →
  0.181, `%(#b)(.*)` 0.179 → 0.182.  Dense ${x//…}: 30k of ab `//a/b`
  2.1 → 1.8 ms, `//c/Z` 10.4 → 0.0 ms, `(S)//a/b` 3.2 → 1.8 ms,
  `//(#b)(a)/b` 5.7 → 5.3 ms; 200k a's `//a/b` 15.2 → 13.7 ms; 20k a's
  `//a/Z` 1.6 → 1.4 ms.  A VM call no longer allocates (the all-clear
  state registers and the match's group registers live in the scratch):
  a short call is 49 ns, 60 on 13c.3.  The other 200k shapes (`b*`,
  `%%.*`, `##*/`, `%%a*`, `%%a##`, `(*)(*)c`, `##(a|b)#`) are 0.5-1.6 ms
  on both.

Left after 13c.4 (the phase's open items):
- From 13c.1: MULTIBYTE dropped in later top-level alternatives, unclosed
  `(`/`[` as text, `${(qq)a}` of an empty array, leaks reaching earlier
  literals, mid-literal `(#I)`, errors inside `eval` (above, 13c.1;
  HIST_SUBST_PATTERN `\*` and leading flags in later glob segments came in
  the M13 review).
- From 13c.2: set semantics inside `^`/`~`; x## over 32768 instructions;
  the routed classes (stale counts, marks of nested repeats, some leaks);
  a (#cN,M) whose M is below what follows keeps its counts apart.
- From 13c.3: the (#aN) items above.
- A context of many start ranges is still quadratic in them (its sets of
  starts are copied per step): `*(^(ab)#c)z` at 16000 is 0.79 s, zsh
  0.0001 s.
- (S) shortest searches with groups still run the first-found search at
  each start (its groups are the answer when the two ends agree).
- The VM's grouped steps still copy registers per thread (200k
  `(#b)(*)(*)c` 3.2 ms in the library, the pre-VM build's 2.7).
- The $mend count after a stray byte copies macOS libc's state after an
  invalid sequence; on glibc zsh may count characters.
- Chars and length counting (as on HEAD): zsh counts an incomplete UTF-8
  sequence as one character for ${#x} and (B)/(E)/(N), jfsh each byte:
  `x=$'\xe2\x82'; print ${#x}` is 1 in zsh, 2 in jfsh;
  `x=$'\xe2\x82b'; ${(SBE)x#b}` `2 4` / `3 4`; `x=$'a\xf0\x9f\x98';
  ${#x} ${(SBE)x%?}` `2 3 3` / `4 4 5`.
- `%`/`%%` with (#b): find_start() takes the groups from the run of the
  start it tried alone; one it found in the run for all starts is matched
  again for its groups.

**Review fixes** (branch `jfsh-m13-review`), against zsh 5.9: 1104 probes in
the review's corpora (each run with `zsh -f`, main's jfsh and the branch's; the
glob ones in a fresh tree of files with set sizes, times, modes, links and dot
files), zsh's own test files run under jfsh with zsh's harness (`Test/ztst.zsh`
with jfsh as the shell: D02glob, D04parameter, D06subscript, D07multibyte,
D09brace and others), `Misc/globtests` and `globtests.ksh`, and a random pattern
differential tester (22500 cases in five modes).  What the phases claimed is now
as zsh has it, with these fixes:
- **KSH_GLOB** (zsh's patcomppiece): `@(…)`, `*(…)`, `+(…)`, `?(…)` and `!(…)`
  are groups (`*(x)` is (x)#, `+(x)` (x)##, `?(x)` (x|), `!(x)` (^(x))), also
  after `**`, with `@(#…)` as globbing flags and a quoted `!` still starting
  `!(…)`; a repeat or count of one is a bad pattern (`@(a)#`).  haswilds counts
  them, so they glob (`print !(*.c)`).  `globtests.ksh` now passes.
- **Filename generation is zsh's zglob** (`src/glob/glob.cpp`, ported from
  glob.c): qualifier lists read from the right and merged as zglob merges
  them (`,` alternatives distributed, an empty alternative passing), with
  zsh's qualifier functions and messages (`unknown file attribute: #` for a
  `(#q…)` without EXTENDED_GLOB, `invalid subscript`, `number expected`,
  `doubled sort specifier`, `value too big: Y…`, `missing delimiter for 'u'
  glob qualifier`); parsecomplist's components (`(dir/)#` and `(dir/)##`
  closures, `**/`, `***/`, GLOB_STAR_SHORT's `**.c` and `d1/**`, a `/`
  inside a group a bad pattern, `.//*.c` and `d1/sub/` kept as written);
  scanner()'s walk, insert()'s stat buffers (`-` per qualifier, M and T with
  their follow flag), e:'s $reply/$REPLY taken as zsh's qualsheval takes
  them; `oe:…:`/`o+fn` sort keys; P's words before (or, `^P`, after) each
  match; the `[n,m]` subscript as getindex reads it (arithmetic, `[0]` and
  `[5,3]` empty, out-of-range empty but no error); and gmatchcmp under the
  system qsort, so ties (`*(oL)` of empty files, `*(od)`) come out in zsh's
  order.  Globbing flags carry from one path segment to the next (PAT_FILE):
  `(#i)SU*/ABC`, `(#a1)sub/abc`; NO_CASE_GLOB matches every segment against
  the directory (`D1/*` gives `d1/…`), `.` and `..` excepted; a leading dot
  is matched only by a literal one.
- Patterns: zsh's own classes `[[:IDENT:]]`, `[[:IFS:]]`, `[[:IFSSPACE:]]`,
  `[[:WORD:]]` (from $IFS and $WORDCHARS); a quoted `-` or `!` in brackets is
  literal (`['a-z']`, `["$cset"]`); `<n-m>` starting a word or before
  `(…)` is a numeric glob, not a redirection or process substitution
  (`N<->(N)`, `print <1-5>`); a word ending in `(#q…)` in `[[ ]]` is globbed
  (cond_subst).  `disable -p` / `enable -p` (zsh's pat_enables, the
  characters kept in ExecContext, LOCAL_PATTERNS restoring them as a
  function ends); the pattern cache now keys on KSH_GLOB and them.
- GLOB_ASSIGN (zsh's addvars): `x=*.c` globs, the parameter made anew (an
  array for several matches, its integer type gone); not typeset's values.
- Parameter flags, as paramsubst reads them: errors are zsh's `error in
  flags near position N in '${…}…'` (q after b or q-, q- after q, unknown
  (Z:…:) and (g:…:) letters, an unclosed argument); `{…}` delimits; `(_:…:)`
  is reserved; `(*)` gives the substitution's patterns EXTENDED_GLOB; `(X)`
  reports errors; `(p)` takes `$name` as a separator's value.  `(V)` is
  zsh's nicedup (`^A`, `\M-^@`, an empty word stays empty); `(#)` gives the
  character (substevalchar; a bad expression ends the word without a
  message, as with noerrs); `(c)`, `(w)` and the new `(W)` count only with
  `${#…}`, as getlen/wordcount do; `(l)`/`(r)` widths are absolute and 0
  pads nothing; `(o)`, `(O)`, `(i)`, `(n)`, the new `(-)` (signed) and `(a)`
  sort as strmetasort (`src/core/sort.cpp`, also zstrcmp: strcoll on whole
  strings, NULs as zsh orders them); `(q+)` under RC_QUOTES; `(Q)` leaves a
  word with an unclosed quote as it is (`(QX)`: `unmatched "`); `(%)` runs
  with PROMPT_SUBST and PROMPT_BANG off, `(%%)` with them as set; unquoted,
  `(e)`'s result is scanned again in the word, so a substitution's output in
  it splits (`${(e)foo}` of `$(print a b)`) and the rest stays as it is.
- A GLOB_SUBST value's backslashes stay in a word that matches nothing
  (the no-match word, NOMATCH's message, NO_BAD_PATTERN's word).
- `${a:^b}` and `${a:^^b}` (zipping); `${x/#%p/r}` anchors both ends.
- Modifiers are zsh's modify(): `g`, `w`, `W:sep:`, `f` and `F:n:` prefixes;
  `:s`'s delimiter may be escaped (`:s/\//+/`); the last left side and right
  side are the shell's (hsubl/hsubr: `:s//r/` reuses the left side, `:&`
  repeats, `no previous substitution`); `&` is the left side (convamps);
  the right side's quoting resolved as zsh's (quotes go, `'` literal in
  double quotes), and unquoted its active characters stay so: its pattern
  characters glob and its `$…`, `$(…)` and `$((…))` expand in the result
  (`${x:s/b/$((1+2))/}`, zsh's `$yc` quirk included); under
  HIST_SUBST_PATTERN `#`/`%` anchor, the right side expands per match
  ((#b)'s $match), and quoting does not protect the left side (zsh parses
  it again: `${x:s/\*/Z/}`); `:a` is chabspath, `:A` and `:P` chrealpath
  (`:P` resolves symlinks before `..`).
- Subscripts (getarg): flags without a search are an ordinary subscript
  (`${a[(e)bar]}`, `(( a[(e)2] = 1 ))`), an unknown flag makes the whole
  subscript one (`${x[(W)2]}` is a math error); `(w)`, `(s:…:)`, `(f)`, `(p)`
  as getarg reads them, a word range's second bound a character index (zsh's
  quirk: `${x[(w)2,3]}`); a search for a range's end on a scalar finds where
  the match ends (`*pat`), past the end when there is none; a backslash
  quoting leaves in a search pattern quotes the pattern's next character
  (getarg's second parse: `$a[(i)\\?]`); `(kv)` with `(r)` gives the key and
  value; ranges skip escaped brackets.
- `options=(…)` (zsh/parameter) goes through dosetopt, so setting an
  option to the value it has is no error (`can't change option: zle`).
- Tests: `tests/expansion_m13_review_test.cpp` (`ExpansionM13Review.*`, 49);
  the Phase 13a tests that pinned jfsh's own (V), (#), (c), (w) and the M5
  test that pinned `a[(e)2]` as an error now expect zsh's; `Subst.Globbing`
  sorts by name where sizes tie.
- Timings (release, hyperfine, mean of 5, main → branch): `for i in
  {1..200000}; do x=$i; done` 142 → 143 ms; `a=(*)` ×2000 in 200 files
  760 → 740 ms; `a=(**/*.c)` ×300 482 → 486 ms; `a=(*(.om))` ×2000 3.82 →
  0.64 s; `${x:s/a/b/}` ×100k 132 → 94 ms; `${x//b/Z}` ×100k 181 → 178 ms;
  `${x:t:r}` ×100k 91 → 94 ms; `${(l:10:)i}` ×100k 98 → 98 ms; `[[ abc =
  a*c ]]` ×100k 63 → 64 ms; `${(on)a}` of 20000 ×20 128 → 116 ms; `${(o)a}`
  of 20000 ×20 132 → 347 ms (strcoll is the price of zsh's order: main's
  strxfrm keys sort differently on macOS; wcscoll on strings converted once
  gives strcoll's answers three times faster).
- Results: the corpora 1004 of 1104 as zsh (main 792); zsh's test files
  with jfsh as the shell: D02glob, D05array, D07multibyte, D09brace all
  pass, D06subscript 10 of 36 failing, D04parameter 52 of 226 (see Left),
  A06assign 2 of 103; globtests and globtests.ksh as zsh; the random
  pattern tester 2 of 22500 cases differ, both the `~` policy above (main:
  363, its KSH_GLOB cases).  Probe corpora, harness and runner in the
  review's scratch directory (`m13/run_all.sh OUTDIR` runs all of it); no
  regressions against main in the M10/M11 corpora (3231 runs).

**Review fixes, round 1.** Glob qualifiers: a mode `f:640:` no longer
leaves its closing delimiter to be read as a modifier, and a qualifier's
modifiers stop silently at an empty or unknown one as zsh's modify() does
(`*(:)`, `*(:t:x)`; `${x:z}` is still an error); a component is a plain
string by what its compiled pattern is (PAT_PURES), after the flags in force,
so `(#i)x/(#I)y/*` looks up `y`; `e:`'s `reply=()` inserts nothing and empty
words in $reply stay; an `exit` in `e:…:` ends the glob and the shell at
once; a failing stat in a `**/` or `***/` closure other than a missing file is
told (`too many levels of symbolic links: loop`).  GLOB_ASSIGN also for `+=`
(the parameter made anew: the matches alone) and for elements (`z[2]=q*`
splices them in, a hash element is `attempt to set slice of associative
array`).  NO_UNSET reaches `${x/…}`, the modifiers, `${a:|b}`/`${a:*b}`;
`${a:|b}` and `${a:*b}` take b only as an array (none: `:*` empty, `:|`
unchanged), join in double quotes first, and check that the name has only
identifier characters (an empty one is no array: `${:*}`).  `(~)` makes
only the separators read after it tokens: `${(~j.|.)a}` joins literal values
with an active `|`, and a `(~s:…:)` separator with pattern characters never
splits.  `${${(P)n}[k]}` subscripts the parameter `n` names (an element or a
key, not the joined value).  `(g:…:)` is zsh's getkeystring with `o`, `e` and
`c` (GETKEY_OCTAL_ESC, GETKEY_EMACS, GETKEY_CTRL), not print's escapes.  A
subscript's `*` or `@` after flags is no whole-array subscript (`${a[(e)*]}`
is a math error); a backward search that finds nothing is the first element
under KSH_ZERO_SUBSCRIPT; `(p)` keeps `$name` as text when name is unset.
Speed: a glob's names (and oe/o+ keys) are prepared once for the sort
(`ZstrcmpCache`: wide forms and the byte-order check), the stat keys are kept
apart from the names and only when a sort uses them, a component's leading
dot is decided once, and $IFS/$WORDCHARS are read in place.  Style: the new
switches in `break; case` form with defaults, Seg/Glob/ExecContext members
regrouped.  Tests: `ExpansionM13Review.*` now 72, with nine qualifier tests
(types, sizes in all units, times in all units, owners, modes in every form,
mode bits, F/l/d, M/T/Y/n/D, sort keys) on a tree of set sizes, times, modes
and links, and the `Round1*` tests.  The reviewer's probes (`m13rv1/p`,
copied to `m13/rv1/` and run by `run_all.sh`): g1 66 of 69, s1 86 of 89, g2 58
of 63 as zsh, the script files all as zsh; what differs is below or out of
scope.

**Review fixes, round 2.** A file glob's (#aN) errors are counted over
the whole path, as zsh's errsfound: each subdirectory goes on with the errors
made to reach it, and a directory matched with more errors than it needs is
tried again allowing fewer (forceerrs), so `(#a1)sux/xbc` is `sub/xbc` alone
and `(#a1)Abx/Dxf/g` nothing (the backtracker takes the errors made before
and a cap).  CASE_PATHS with NO_CASE_GLOB starts case-sensitive and matches
each component that is no plain string without case (zsh ORs GF_IGNCASE into
that component only).  A case flag after `(~j)` keeps the separator active
(`${(L~j.|.)a}`), and so do double quotes (`"${(~j.|.)a}"`: the values
literal, the separator not).  `[[ … ]]` globs a word only when its `(#q…)`
list is unquoted.  NO_UNSET reaches `${x:#pat}` and `${x:off}`/`${x:off:len}`.
`${${(P)n}[k]}` is zsh's MULTSUB_PARAM_NAME: the inner value, its flags
applied, is the name the outer ${…} goes on with (`${${(PU)n}[2]}` reads
`A`, a padded name is a bad substitution, an array of names is `parameter
name reference used with array`, no name nothing).  A quoted `]` does not
end a `[…]` qualifier argument (zsh's get_strarg looks for the `]` token;
quoted `:` `}` and the others still end theirs), and a quoted `*` is no
qualifier.  A search of a scalar's words that finds none is 0 for every
direction, which KSH_ZERO_SUBSCRIPT reads as the first word.  A path past
PATH_MAX is read from directories opened on the way (zsh's lchdir, with
openat/fstatat instead of changing directory), so `**/target` on seven
201-character levels finds it.  Layout and cleanups: ParamFlags 352 to 344
bytes, `pattern_disables` beside `source_depth`, getkeystring's dead breaks,
strmetasort compares the elements in place unless (i) or backslashes
change them.  A second subscript on a hash element applies to its value
(`${h[k][2,3]}`, so `${${(P)n}[2,3]}` with n='h[k]').  Tests: `ExpansionM13Review.*` now 85 (the `Round2*` ones).
The reviewer's probes (`m13rv2/p`, copied to `m13/rv2/` and run by
`run_all.sh` with the PATH_MAX tree): 339 of 347 as zsh, the rest below.

**Review fixes, round 3.** `[[ -v name[…] ]]` is zsh's issetvar: text
after the first subscript, or a subscript of a scalar, is no variable
(`assoc[key][1]`, `a[1][1]`, `s[1]`), and an unclosed or empty one is
`invalid subscript`, which ends the line.  `${(P)${…}[k]}` fetches the
parameter the inner value names before the subscript (an association's is
then one of its values as an array's).  A word search's `(i)`/`(I)` gives the
character where the word starts, counting non-empty words as zsh's
findword.  `${${(P)n}…}`'s name is data: its `$`, quotes and backslashes are
text, a `}` in it ends the substitution, a `$` or backquote in a subscript of
it gives nothing (as `${(P)n}` does), assigning to it (`:=`, `=`, `::=`) is
`not an identifier:`, a bad index in it is told and the word goes on, and a
`[]` in it or in double quotes is `invalid subscript`; an index that
expands to nothing is `bad math expression: empty string` (blanks: `operand
expected at end of string`).  A quoted `]` in `f[…]` is an invalid mode.
Qualifier and sort code keeps the glob's line numbers.  Style: matches_file,
seg_matches and the backtracker return the errors made (opt<int>) instead of
updating an argument, compile_segment returns the pattern and the flags it
leaves, `errssofar` is taken as scanner() starts (as zsh), Glob's members
regrouped.  Tests: `ExpansionM13Review.*` now 93 (the `Round3*` ones).  The
reviewer's probes (`m13rv3`, copied to `m13/rv3/` and run by `run_all.sh`):
222 of 230 as zsh, fd.zsh, deepq.zsh and mv.zsh as zsh, inj.zsh as zsh but
for the code in a subscript, which jfsh does not run.

**Review fixes, round 4.** `[[ -v name[…] ]]` reads the name first: an
unset or positional one is false with its subscript unread, and only a set
one's bad subscript is `invalid subscript` (told as zsh's zerr, also for
`test`/`[`); `$@`/`$*` take subscripts as arrays; a scalar's subscript is the
variable when it covers the whole value (`s[@]`, `s[*]`, `s[1,-1]`), as
zsh's slice test; the closing `]` is found as for `${…}` (find_close).  A
word search of a scalar with no words gives `(i)` 1 and `(I)` 0, and its
offsets come from findword's words (under $IFS too: the nth field is the
nth non-empty word or 0).  `${${(P)n}…}`'s name keeps quotes and backslashes
as text in its subscripts too (`h["k"]` is the key `"k"`; `\]` still
skipped), and `}`, `$`, backquotes, quotes and backslashes after them; a
`}` ends the substitution only right after the name and its subscripts.  A
name that is no ASCII identifier (one starting with `[`, or with a letter
past ASCII) names no parameter: its subscripts are read to no value and
what follows must be an operator (else a bad substitution); an invalid byte
in a name is a bad substitution.  Text right after a modifier is
`unrecognized modifier` (`${s:uq}`, `${s:u:}`).  The operators of
param_value_at() run in lambdas out of line (those with a word apart, and
`=`'s assignment apart again), and the (P) name reading and `${(P)${…}[k]}`
in functions of their own: its frame, which each nested `${…}` costs, is
2144 bytes (main 2672, before this 3024), so 200 nested `"${…}"` work on a
1 MB stack again (244 there, main 217; `${x:-${x:-…}}` 184, main 185).
Tests: `ExpansionM13Review.*` now 98 (the `Round4*` ones).  The reviewer's
probes (`m13rv4`, run by `run_all.sh`): v 81 of 95, v2, w, w2, g all, p 37
of 38, inj 8 of 15 (the code-in-a-subscript policy), ms2 35 of 44, e 10 of
11, none worse than main; fuzz_ms 400 cases × 3 seeds, nothing executed,
exec_try.zsh creates no file.

**Review fixes, round 5.** In a (P) name's index that is math (not an
association's key, no flags) double quotes are quotes again, as zsh reads
it (`n='a["1"]'` is `x`; `h["k"]`'s key is still `"k"`).  A forward word
search starting past the last word gives the count + 1 (`(wb:4:i)`), and
with `(s::)` the words are the characters (one empty one for none).  `[[ -v
s[1,-1] ]]` takes 1 as the first character only without KSH_ARRAYS, a bound
that is no expression (`s[,-1]`, `s[$x,-1]`, `s[1+,-1]`) is zsh's math
error, which ends the line with status 1, and `@[]` ends it with status 1.
$IFS is read in characters, not bytes: splitting, `"$*"`'s joiner and the
word searches (`IFS=é`).  `${x:%…}` leaves the value as it is, the rest
unread, as zsh.  A bad index in a (P) name is told and the word goes on only
when nothing follows the name's subscripts there.  Tests:
`ExpansionM13Review.*` now 104 (the `Round5*` ones).  The reviewer's probes
(`m13rv5`, run by `run_all.sh`): v 99 of 105, v2 and w all, p1 26 of 29,
p2 16 of 19, mod 403 of 404, none worse than main; fuzz5 4 × 500 with no
regression against main and nothing executed; the deep scripts as main.

**Review fixes, round 6.** Corrections to round 5: `${x:%pat}` and
`${x:%%pat}` are not a no-op but, as zsh's colon makes them SUB_ALL, the
whole-value match of `${x:#pat}` (removed when the whole value matches; the
operand expanded, a bad pattern an error, NO_UNSET applies); and round 5
said `read` split $IFS in characters, which it did not.  Now: `:#`, `:%`
and `:%%` with (B), (E) or (N) keep every element as zsh's buildmatch
makes it (`${(N)s:#abc}` is 3, `${(MN)a:#ab}` `ab 2  0 ab 2`); an unclosed
`(` in an operator's pattern is a bad pattern.  $IFS is read by the
MULTIBYTE option, not the locale alone: without it its non-ASCII bytes never
separate and `"$*"` joins with its first byte, in a single-byte locale each
byte is a character, and with it an undecodable byte of $IFS never matches
(zsh's ifs_wide); `read` (`read x y`, `read -A`, `-e`) and `wordcount`
((w), (W), `${s[(w)n]}`) and the `:w` modifier step by those characters too;
a blank or newline that $IFS holds only doubled in place separates as any
other character (corrected in round 7).
A (b:N:) search starts as zsh's getarg has it, for words, arrays and
characters alike: N > 0 is N-1, a negative start counts from the end, going
forward a start past the end gives the count + 1 (for words a byte offset
getindex reads), any other start outside gives 0, going back a start before
the first gives 0, and KSH_ARRAYS does not move it; a word found is the nth
non-empty word as findword finds it.  `[[ -v ]]` takes the specials (`#`,
`?`, `0`, `$`, `-`, `!`, `*`) as set: `*[]` and the like are `invalid
subscript`, a scalar one's whole-value subscript is true, a bad index (also
`s[1+]`) is zsh's math error (status 1), `@` alone is not set, `!` is.
Tests: `ExpansionM13Review.*` now 109 (the `Round6*` ones).  The
reviewer's probes (`m13rv6`, run by `run_all.sh`): ifs 61 of 66, ifs2 30 of
32, ifsC (C locale) 91 of 97, pct, pn all, v 37 of 38, wb.zsh and ab.zsh as
zsh's outputs.

**Review fixes, round 7.** IFS whitespace is zsh's inittyptab rule: a
blank or newline is whitespace unless every time $IFS has it the next byte
is the same blank (that pair skipped), so `' : '`, `$' \t '`, `' x  '` and
three spaces keep it whitespace, four spaces do not (round 6 counted the
occurrences); worked out once per split (IfsWhite), in splitting, word
counts and `read`.  An index search assigned to that gives 0 going forward
(a (b:N:) start before the first) assigns as a[1,0], as going back did
(`a[(b:-6:i)x]=Q` is `Q x y x z x`, `+=` `0Q x y x z x`).  `:#`, `:%` and
`:%%` with (M) and (R) together keep every element as matched text and rest
(`${(MR)s:#ab}` is ` abc`).  Unbraced modifiers take the g, w and W:sep:
prefixes and `&` (`$s:ws/a/A/`, `$s:s/a/b/:g&`).  Cleanups:
subscript_search lost its unused KSH_ARRAYS argument and the assignment its
unused count, and its comment says what a miss gives.  Tests:
`ExpansionM13Review.*` now 114 (the `Round7*` ones).  The reviewer's probes
(`m13rv7`, run by `run_all.sh`): white2.zsh as zsh; cf 600, paren 101,
paren2 45, v 184, bn 679, ifs 792 and ifsC (C locale) 792 probes with no
regression against main (the differences left are as main or in Left).

**Review fixes, round 8.** `read` takes a multibyte $IFS separator as zsh's
bin_read does, a byte at a time: one that starts a word ends it, empty
(after whitespace too), and the rest of the line does not skip one (`IFS='é
'; read -A` of `a é b c é ` is `a '' b c '' ''`).  An array for a set
scalar's element is refused before the subscript is read (`a='';
a[(r)q]=(P Q)`: `attempt to assign array value to non-array`).  A ${…}
nested in another in double quotes drops its split's empty words
(`"${(@)${=s}}"` of ` a b ` is 2 words; made exact in round 9).  A word search's (i)/(I) takes
the field's start from the split itself when no empty field comes before
it.  Tests: `ExpansionM13Review.*` now 118 (the `Round8*` ones).  The
reviewer's probes (`m13rv8`, run by `run_all.sh`): ifs 254, ifsx 340,
ifsy 168, mr 168 and readmb 65 all as zsh; asn 327 of 348, mod 34 of 43,
amp 18 of 21, none worse than main.

**Review fixes, round 9.** Round 8's nested split was wrong: a ${…}
nested in another in double quotes gives the words it gives at the top
level, and only when it has no (@) do its split's empty words go, once the
words are final (after quoting, case, padding, (e)): any an (s) or (f)
left, and for ${=x} those IFS whitespace left at the ends (a separator's
stay; none go with $IFS unset; sorted or (u)nique, as many empty words as
whitespace left).  In double quotes (s)'s empty middle words likewise go
only if still empty after quoting and padding (`"${(s.:.qq)x}"` keeps
`''`).  A word search records where its fields start only for (i) and
(I).  Tests: `ExpansionM13Review.*` now 119 (`Round9NestedSplitKeepsTopLevelWords`).
The reviewer's probes (`m13rv9`, run by `run_all.sh`): ns 168 of 173, ns2 49
of 52, ns3 and rd all as zsh, none worse than main.

**Review fixes, round 10.** The empty split words dropped last (round 9)
are those empty before (e) expanded them, as zsh tests the text before
prefork (`x='a:$e:b'; "${(s.:.e)x}"` with e empty keeps `''`), in double
quotes and nested alike.  A nested (s) split whose operand is itself a
nested ${…}'s array keeps the empty words its empty elements make (zsh's
MULTSUB_WS_AT_START/END: `a=('' a b ''); "${(@)${(s. .)${(@)a}}}"` is 4
words), but not those the elements' own separators make, nor any for a
plain array operand.  Tests: `ExpansionM13Review.*` now 121 (the `Round10*`
ones).  The reviewer's probes (`m13rv10`, run by `run_all.sh`): a 64 of 73,
b 90 of 94, c 43 of 55, d 19 of 22, regress 6 of 9, none worse than main;
the fuzzer 10 × 400 cases, 367 to 381 each as zsh, no regression against
main.

**Review fixes, round 11.** The round-10 rule for empty elements, as
finally implemented: when an array a nested ${…} gave is joined for an
(s) split (by $IFS's first character, or by (j)'s separator), the empty
pieces that sit where its empty elements were are words a nested split in
double quotes keeps; sorted or made unique, as many empty words stay as
there were such pieces; (e), (V), (Q) or (%) make them ordinary words that
go.  A ${=x} split of an array joins it first with $IFS's first character
also under (@), as zsh (`a=(' a ' 'b:c'); "${(@)=a}"` is `'' a b:c`;
(s) still splits each element).  (Round 12 replaced the
special cases this round added for double quotes and empty arrays with
zsh's rule; see below.)
The late drop of empty words runs once (the nested and the double-quoted
middle drops no longer shift each other's marks), and the empty-element
positions are walked with a cursor.  The probe runners now start each
probe in its own session and kill its process group after it (the shared
`procgroup.py`, `pgrun.py` for other scripts, a `timeout` shim for the
cmp.sh ones), so no coproc or background child outlives a probe.  Tests:
`ExpansionM13Review.*` now 126 (the `Round11*` ones).  The reviewer's
probes (`m13rv11`, run by `run_all.sh`): reg11 all 13 as zsh, n1 691 of
864, n2 26 of 30, n3 68 of 108, n4 245 of 315, n5, n6, n7 all, none worse
than main; fz11 seeds 1-11 × 300 and the rv10 fuzzer seeds 11-14 × 400
with no regression against main.

**Review fixes, round 12.** zsh's rule for arrays in double quotes: an
array that is not kept apart ((@), [@], $@) is joined as it is fetched,
before any flag works on it (paramsubst's `qt && !getlen && isarr > 0`),
unless (j) or a split joins it itself.  So `"${(q)a}"` is `'a\ b\ c'`,
`"${(qq)a}"` of `('a b' c)` is `'a b c'`, `"${(qo)a}"` of `(c b a b)` is
`'c\ b\ a\ b'` (nothing left to sort), and `"${(q)@}"`,
`"${(q)a[@]}"`, `"${(q)argv[@]}"` of nothing are no word.  This replaces
round 11's two special cases (no sorting in double quotes without (@),
and `''` for any empty array): only an empty array that is not kept apart
quotes to `''`, which still matters unquoted and nested (`${(q)a}` is
`''`, `${(q)a[@]}` nothing).  With $IFS set and empty, ${=a} keeps the
elements apart (zsh's nojoin): `IFS=; "${=a}"` of `('a b' '' 'c d')` is
three words, the empty one included.  (D) quotes what it does not turn
into `~` with backslashes, as zsh's quotestring (`a\*b\ \[c\]`).  (Q)
drops a lone trailing backslash (`a\` is `a`).  Unquoted, ${=x} (and
SH_WORD_SPLIT) splits before (q) and (D) quote, each piece kept until then
(`${(q)=x}` of ` a  b ` is `'' a b ''`), which also settles round 10's
Left entry for `${(qq)=s}`.  An empty word a separator makes there (zsh's
nulstring) stays empty under (q), (q-), (q+) and (D) and is a word even
unquoted (`IFS=:; ${(q)=x}` of `:b::c:` is `'' b '' c ''`); (qq) and up
quote it.  After (e), (V), (Q) or (%) those words go: unquoted all of
them, in double quotes those in the middle (`${(e)=x}` is `b c`,
`"${(e)=x}"` is `'' b c ''`).  (q) and (b) count up and (Q) down, as
zsh's quotemod: what is left decides, so `(Qq)` does neither and
`(qqQ)` is (qq).  With $IFS set and empty, (@) still joins an array that
is split (`${(@)=a}` is `abc`; only ${=a} keeps the elements apart).
Tests: `ExpansionM13Review.*` now 134 (the `Round12*` ones).  The reviewer's probes (`m13rv12`, run by `run_all.sh`):
p1 665 of 682 as zsh, p2 131 of 132, p3 476 of 499, q, q2, q4, o1 all,
q3 3 of 4, none worse than main by line (linereg) or by probe; min1 and
min2 as zsh; fz12 seeds 101-106 × 300 with no regression against main.

**Review fixes, round 13.** Words made from a value (:s's replacement,
(~j)'s joined words) split at every $IFS character (round 14: as
spacesplit; round 15: an array's joined first), their marks only
saying what globs (`${=x:s/a/Q/}`, SH_WORD_SPLIT's `${x:gs/b/B/}`,
`${(~j. .)=a}`, nested `${=${…}}`).  A separator's empty words are sorted
and made unique as zsh's nulstring (its Nularg byte, after the letters)
and keep their places otherwise (`IFS=': '; ${(D)=x}` of ` a :: b ` is
`a '' b`).  A q after (q+) puts the text in single quotes as it is
(`(q+q)` of `it's a` is `'it's a'`); only a q after (q-) is a flag error,
and so is a (b) after (b).  With $IFS empty, an empty element kept apart
is a real word, not a separator's.  A nested split's empty words go in
double quotes under RC_EXPAND_PARAM and ${^…} too, and still when (u)
left one of several; a ${=x} split of a nested array, like (s), keeps an
empty word for each empty element joined there (`"${(@)${=${(@)a}}}"`
of `('' a)` is `'' a`), not one glued to text, and in double quotes it is
a nulstring ((q) leaves it empty, (e) drops it but under (@)).  `Value`
puts its strings and vectors first (128 bytes); the nested erase builds
its flags only when there are any.  Substitution loops (the reviewer's
perf/p1, p2): 565.7 and 336.7 ms against main's 552.3 and 331.5 (+2.4%,
+1.6%) at round 13; since round 20 about +4% and +3% (round 27: 568.4 and
342.1 ms against 543.2 and 326.9).  Tests: `ExpansionM13Review.*` now 141 (the
`Round13*` ones).  The reviewer's probes (`m13rv13`, run by
`run_all.sh`): q, q2, ev, dd, r1-r5, s, op, tj all as zsh; a, b, c, d, e,
qq, r6 none worse than main; fz12 seeds 131-134 and fz13 seeds 1-4 × 300
with no regression but fz13 seed 4's (#q+) one (below).

**Review fixes, round 14.** Words made from a value (:s, (~j)) split by
zsh's spacesplit rules (ifs_pieces), so `IFS=:; x='a::b'; ${=x:s/a/A/}`
keeps its empty field and a leading or trailing `:` makes one, and a
multibyte $IFS character is one.  A separator's empty word's flag goes
along with the sort (an index order from the same comparator, where the
word compares as Nularg) and (u) tells it from a real word, so a real
`$'\xa1'` word is kept; with (Q), (%) or (V) those words sort as plain
empty ones.  Unquoted, ${=x} and SH_WORD_SPLIT also split before (o),
(O), (u), (i), (n) and padding (`${(o)=x}` of `c b a b` is `a b b c`,
`${(l:3:)=x}` pads each word; a separator's empty word pads as one
character, zsh's Nularg).  (q) of an early split that made no words is
one `''`, with (@), [@], $@, ${^…} or RC_EXPAND_PARAM too (not with $IFS
empty, where nothing was joined); one that made no words and is not
quoted leaves the empty value as it was (nested, `${${(o)a[2]}:h}` is
`.`).  A nested ${…} whose (#) fails (zsh's noerrs) gives the outer one an
empty value instead of ending the word (`"x${${(#)…}:h}y"` is `x.y`).
Tests: `ExpansionM13Review.*` now 146 (the `Round14*` ones).  The
reviewer's probes (`m13rv14`, run by `run_all.sh`): reg14 all 17 as zsh in
UTF-8, ISO-8859-1 and C; grids a-u none worse than main but the item-7
cases below (f, p, q); fz14 seeds 141-147 and fz12 seeds 141-143 × 300
with no regression but those.

**Review fixes, round 15.** Words made from an array's value (`${=a:s/a/A/}`,
SH_WORD_SPLIT `${a:gs/a/A/}`) are joined with $IFS's first character
before the split, so an empty element is an empty field as in zsh; an
early split drops the words :s made (they would be taken for the split
words).  An outer #, ##, %, %%, /, //, :# or :^ makes the separator's
empty words of a nested ${(u)=x} and the like plain empty ones, which go
unquoted (`IFS=:; P=/a/:/b::/a/:; ${${(u)=P}%/}` is `/a /b`); :s, :h and
no operator keep them.  Sorting and (u) now come after the quoting
flags, (D) and (V), before (e) and padding (`${(oq)=x}` of `a-:a b` is
`a- a\ b`, `${(oQ)a}` sorts the unquoted words; round 16 put (#), (g),
(%) and (u) where zsh has them); a separator's empty word quoted by (qq)
and up sorts as its Nularg inside the quotes.  In a scalar assignment's
value (zsh's ssub) an array without (@), [@] and $@ too, is joined, and
nothing is split, sorted or made unique, even with (@): `x="${(q)@}"` is
`a\ b\ c`, `x="${(o)@}"` keeps the order (round 16: the join comes after
the operators and (#), not at the fetch, and not under nojoin).  Tests: `ExpansionM13Review.*`
now 150 (the `Round15*` ones).  The reviewer's probes (`m13rv15`, run by
`run_all.sh`): reg1-reg5, reg15, asg, r2-r6 all as zsh; r1, r7, r8 none
worse than main; fz15 seeds 1-10 and fz14 seeds 151-153 × 300 with no
regression; rv14's f and p now all as zsh.  Timings: see the report
(perf1-3 sort 20000 words: the earlier rounds' locale sort, faster than
zsh, slower than main).

**Review fixes, round 16.** The stages follow zsh's paramsubst order:
operators and modifiers, (#), the scalar assignment's join, case, (g),
(%), (Q)/(b)/(q…), (D), (V), (u), sorting, then (e) and padding.  So
`v=${(q)a#b}` quotes the joined `x  y`, `x=${(#)a}` of `(65 66)` is
`A B`, `${(U#)x}` of 97 is `A`, `${(q#)x}` of 32 is `\ `, `${(D%)a}`
expands the prompt first, `${(Qg:e:)x}` turns `\t` into a tab, and
`${(uOa)a}` of `(x y x z y)` is `z y x`.  In an assignment, ${=…} and
SH_WORD_SPLIT with $IFS empty or unset keep the elements apart (zsh's
nojoin; `IFS=; v=${(q)=a}` of `(10 '' 1)` is `10''1`), and the elements
kept apart, by nojoin or (@), are joined with $IFS's first character
before padding (`IFS=:; v=${(@l:3:)=a}` of `('a b' '' c)` is `::c`).  A
separator's empty word goes through the modifiers as a stand-in byte: it
stays such a word only where the modifiers leave it as it is (:h, :t, :s,
:q), and :e, :Q make it a plain empty one (`${${(o)=P}:e}` gives no
word).  Tests: `ExpansionM13Review.*` now 155 (the `Round16*` ones).  The
reviewer's probes (`m13rv16`, run by `run_all.sh`): findings (18), a1,
a4-a8, real, cond, mode, smod, isect, ifse-ifse5 all as zsh; op, mod,
pairs none worse than main; fz16 seeds 1-19, fz16b seeds 1-7 and fz15
seeds 161-165 × 300 with no regression.

**Review fixes, round 17.** (e)'s rescan and :s's rescan of a
replacement with substitutions write a newline of the value single-quoted
instead of after a backslash, which the scan took for a line
continuation (`y=Y; x=$'a\nb $y'; ${(e)x}` is `a` and `b Y`, `${x:s/b/$y/}`
of `a\nb` keeps its newline); (e) drops the value's own backslash and
newline, as in double quotes.  The last of (U), (L), (C) wins (zsh's
casmod: `${(UL)x}` of `aB` is `ab`, `${(CL)x}` `ab`).  (u) compares the
words in place unless a separator's empty word is among them.  Tests:
`ExpansionM13Review.*` now 158 (the `Round17*` ones).  The reviewer's
probes (`m13rv17`, run by `run_all.sh`): m2, m3, m5-m8 all as zsh; m1,
m4, real none worse than main; pairs.py's 38016 pairs and random seeds
1-5 × 6000, pairs_nl.py's newline values (seeds 1-2 × 4000): see the
report.

**Review fixes, round 18.** (e)'s rescan reads an unbraced reference as
the scan does (one helper now, unbraced_ref_end()): subscripts, csh
modifiers and the $+, $=, $~, $^, $# forms stay active (`$fg[red]text
$HOME:t` is `Rtext tmp`, `$a[2]`, `$y:u`, `$+y`), and an unclosed `${` in
the value is "bad substitution" as in zsh.  A :s replacement's
substitutions are expanded again only where the ${…} is the whole word
or nested in another; with text beside it a scalar's replacement stays
text (`x${x:s/a/$y/}` is `x$y`, and a command in it no longer runs).
(Round 19 corrected the rule for arrays.)  Each word that rescan makes is a word of the value
(`${x:s/a/$(print -r "1 2")/}` gives two).  Tests: `ExpansionM13Review.*`
now 161 (the `Round18*` ones).  The reviewer's probes (`m13rv18`, run by
`run_all.sh`): m1-m15 none worse than main; specfuzz seed 1 and its
no-index form seeds 2-5 × 300: see the report.

**Review fixes, round 19.** zsh expands a :s replacement's substitutions
again only for a ${…} that is the whole word or nested in another, or for
two or more words that stay apart (zsh's prefork rescans new list
nodes; one word goes into the word as text).  jfsh now does it only
there: with text beside the ${…}, an array of one element (or one after
(u)), an assignment's, [[ ]]'s or case's join, and (j) keep the
replacement as text (`a=(abc); x${a:s/b/$y/}` is `xa$yc`).  zsh expands
the words after the later stages; where one of those changes the text
(case, quoting, (D), (V), (#), (g), (%), (e), padding, (u), (s), (z), a
${=…} or SH_WORD_SPLIT split) jfsh doesn't expand them at all, so it never
runs a command zsh would not, at the price of leaving some text zsh would
expand.  Under SH_WORD_SPLIT (e) splits first too, as zsh does.  An
unrecognized modifier after :s is the error before anything runs.
`$@[2]`, `$*[2]`, `$#[1]` take their subscript unbraced as in zsh (not
`$1[2]`).  (D) leaves a :s replacement's tokens (`$y`, `${y}`, `$(…)`,
backquotes) unquoted, carrying their marks through later modifiers.
Tests: `ExpansionM13Review.*` now 165 (the `Round19*` ones, with stderr
markers for commands that must or must not run).  The reviewer's probes
(`m13rv19`, run by `run_all.sh`): e1, e2, n1 none worse than main and no
probe making a file zsh doesn't; specfuzz19 seeds 1-7 × 400 with no
command run that zsh doesn't run (exec-more 0).

**Review fixes, round 20.** A :s replacement keeps a `$(…)`, `$((…))` or
backquoted command as written, its quotes included (zsh removes quotes
only at the top level), so `$(print -r "a;touch F1")` is that command,
not one that runs `touch`.  A replacement that zsh doesn't expand again
keeps its tokens for globbing as zsh does: its pattern characters, a
`$(…)`'s parentheses and `${…}`'s included, glob (`x${x:s/b/$(touch F)/}`
is "no matches found"), not inside `$((…))` or backquotes; (V)'s result
doesn't glob.  Where zsh would expand it after a later stage that jfsh
doesn't (round 19), a word with a substitution in it stays text, as main
leaves it.  Split (${=…}, SH_WORD_SPLIT, (s)), the pieces keep those
marks, so `${=x:s/b/\$(touch F5)/}` is "bad pattern: a$(touch" as in
zsh, not text an eval would run.  In a word that stays one word (an assignment,
[[ ]], case, a here-string) the expanded replacement's command output
isn't split (`v=${x:s/b/$(printf "q  z")/}` is `aq  zc`).  The marks (D)
reads are cleared at each ${…}.  Scan keeps its strings and vectors
ahead of its bools.  Tests: `ExpansionM13Review.*` now 168 (the
`Round20*` ones, stderr markers).  The reviewer's probes (`m13rv20`, run
by `run_all.sh`): c2, c7, c8 all as zsh, c1, c3-c6 none worse than main;
specfuzz20 seeds 1-6 × 400: no command run that main doesn't run, and
the few zsh doesn't run come through an eval, (e) or `print -P` of the
printed words (see Left); its differences from main are (D)'s quoting
listed in Left.

**Review fixes, round 21.** zsh drops a :s result's tokens where it
untokenizes, and so does jfsh now: :Q after :s, the (e), (Q), (%), (g)
and (z) flags, an outer :Q or (Q), and an outer #, ##, %, %%, /, //, :#
(zsh matches on an untokenized copy), so none of those glob or run a glob
qualifier (`${p:s/x/a*/:Q}` is `a*`, `${${p:s/x/*(e:…:)/}/z/w}` runs
nothing).  Inside an operand a :s result is text, as in main (an outer
split there would cut zsh's tokens where jfsh doesn't).  An outer (e)
over a :s result whose replacement brought in a substitution that an
explicit ${=…} or (s) then cuts apart leaves it as text, as main does
(`"${(e):-${=x:s/b/\$(touch F3)/}}"` runs nothing; round 22 narrowed
this).  Tests:
`ExpansionM13Review.*` now 172 (the `Round21*` ones: globbing a :s result
with NULL_GLOB, CSH_NULL_GLOB, NO_NOMATCH, and stderr markers for what
must not run).  The reviewer's probes (`m13rv21`, run by `run_all.sh`):
r1-r12 none worse than main; specfuzz21 seeds 1-10 × 400 with no command
run that main doesn't run (and 0-3 output differences from main each,
see Left).

**Review fixes, round 22.** Round 21's (e) suppression no longer uses a
global count (round 23 made it structural, see below), so
`cmd='$HOME/bin foo'; ${(e)${=cmd:s/foo/bar/}}` is `/H/bin bar`
again, a `$` from the value or a :s that changes nothing never stops
(e), and nothing in an operand, subscript or discarded ${…} leaks into
it.  apply_modifiers reports the modifiers it ran (`:s/:Q//` is not a
:Q; `:g&` is a :s), and one ParamFlags::untokenizes() lists the flags
that drop zsh's tokens.  (e) of a nested ${…}'s words under
SH_WORD_SPLIT works on them as the inner one split them
(`${(e@)${(f)x:s/b/$(…)/}}` runs it, as zsh and main; round 24: not when
the replacement's code was written escaped, which zsh's split cuts).  Tests:
`ExpansionM13Review.*` now 176 (the `Round22*` ones).  The reviewer's
probes (`m13rv22`, run by `run_all.sh`): s1-s5 none worse than main
(s4, s5 as zsh), s6, s7 the emulate sh :q cases in Left; specfuzz22
seeds 1-4 × 300 and specfuzz21b seeds 11-13 with no command run that
main doesn't run.

**Review fixes, round 23.** The (e) suppression is structural: a :s that
matched with a `$` or backquote in its replacement marks the value
(`subst_code`, carried through nesting and operands), and an (e) leaves
it as text only when, after all of its own level's splits (${=…}, (s),
SH_WORD_SPLIT), an element still holds a `$(`, `${` or backquote cut
apart, or when such cut pieces were joined again in double quotes (an
outer "${(e)…}" over them, `subst_cut`).  So the split at the (e)'s own
level, at an outer level that ran no :s, SH_WORD_SPLIT's and a
replacement that keeps the count of `$` are all covered (zsh: "no
matches found: $(:>F)", nothing run), while (e) runs again once a
subscript or :# removed the cut pieces (`${(e)${=x:s/b/\$(echo q
r)/}[1]}` is `Y`) or (j) joined them (`a 3`).  Scan's modifier bits are a
byte next to its other non-bool members, and its fifteen one-byte flags
are one-bit fields in two bytes (round 24 corrected the comment).  Tests: `ExpansionM13Review.*`
now 178 (the `Round23*` ones).  The reviewer's probes (`m13rv23`, run by
`run_all.sh`): p1-p9, p13-p17 and real.txt none worse than main (real: 37
fixed), p10-p12 the (eD) quoting in Left; specfuzz22 seeds 1-4 with no
command run that main and zsh don't; specfuzz23 seeds 1-4: the ones left
are the Left cases below.

**Review fixes, round 24.** An (e) that leaves a value as text marks it,
so an outer (e) (an assignment, [[ ]], a here-string, case) doesn't
rejoin and run it (`v=${(e)${(e)=x:s/a/\$(touch F G)/}}` runs nothing).
Under SH_WORD_SPLIT, a :s replacement's escaped `\$` or backquote is no
zsh token, so an (e) over a value whose $IFS would cut such a
substitution leaves it as text (`setopt shwordsplit; x=ab;
${(e)${(s.:.)x:s/b/\$(touch F)/}}` runs nothing); an active `$(…)` in the
replacement still runs, as zsh, where an explicit (s), (f) or ${=…}
split it (round 25: in a word that stays one word zsh's nested split
cuts it too).  (Q), :Q (after the :s), (%), (g) and (z) make the
replacement's code plain text for an outer (e) (round 25: not under
SH_WORD_SPLIT unquoted, and an unquoted (z) lexes each element), which
runs
it as zsh and main (`"${(e)${(Q)${=x:s/a/\$(touch F G)/}}}"`); an (e) at
the same level still sees zsh's broken tokens (`"${(eQ)${=x:s/b/$(touch
F6)/}}"` runs nothing).  The (e)
decision is one helper (reeval_allowed()), the dq joins' mark another
(mark_cut_join()), and the marks are one-bit fields so Value doesn't
grow.  Tests: `ExpansionM13Review.*` now 180 (the `Round24*` ones).  The
reviewer's probes (`m13rv24`, run by `run_all.sh`): q1-q3, q6, q7, min,
quote none worse than main; q4, q5 the safe-direction (e)-over-(e) cases
in Left; specfuzz24 seeds 1-8 × 300: 33 commands run that neither zsh
nor main runs (the reviewer's run had 40), every one in a Left class
below (24 subscripts of a nested split, 7 the nested `\${…}` parse, 1
sorting, 1 an escaped blank).

**Review fixes, round 25.** The SH_WORD_SPLIT check for an escaped
replacement no longer fires in a word that stays one word (an
assignment, local, typeset, a here-string, [[ ]], case), where zsh
doesn't split (`setopt shwordsplit; v=${(e)tpl:s/DATE/\$(echo 2026 12)/}`
is `Today: 2026 12` again); there, zsh's nested split under
SH_WORD_SPLIT still cuts an active replacement's `$(…)` or backquote, and
jfsh leaves it as text (`v=${(e)${x:s/b/$(touch F3)/}}` runs nothing,
zsh fails on a broken piece).  An unquoted (z) of an array lexes each
element on its own (round 26: not with (s) or (f) at the same level, which
join and split first), as zsh's bufferwords per element (`a=('$(touch'
'F3)'); ${(z)a}` is `$(touch` `F3` `)`); in double quotes the joined
value.  (Q), :Q, (%), (g), (z) keep the marks under SH_WORD_SPLIT
unquoted.  has_cut_span() reads the value in place.  Tests:
`ExpansionM13Review.*` now 183 (the `Round25*` ones).  The reviewer's
probes (`m13rv25`, run by `run_all.sh`): d1, d2, d4-d8, d10, d12-d14 and
real25 (50 of 52 as zsh) with no regression or command run that neither
zsh nor main runs; d3 the separator class below; d9, d11 run less than
zsh and main (below); specfuzz25 seeds 1-6 × 300: every command run that
neither runs is in a Left class (see the report).

**Review fixes, round 26.** (z) of an unclosed `name=(`, as one line of
a multi-line assignment read with (f), gives `name=(` and its words
(`plugins=(git` is `plugins=(` `git`; `s='x=(1 2'; ${(z)s}` is `x=(` `1`
`2`), and a trailing unpaired backslash stays on the last word or as a
word of its own (`a\`, `echo a \` is `echo` `a` `\`).  (z) with (s) or (f)
at the same level joins the elements, splits at the separator and lexes
each piece, as zsh (`IFS=,; ${(fz)a}` of `(b 'a c' '' B)` is `b,a`
`c,,B`).  Under SH_WORD_SPLIT, an (e) over an operand's value
(`${(e)${:-${x:s/b/$(touch F3)/}}}` in an assignment) or over a :s result
in an operand of a word that stays one word leaves the cut replacement as
text, as main (zsh fails on a broken piece); clear_subst_marks() is the
one place the marks are cleared.  Tests: `ExpansionM13Review.*` now 186
(the `Round26*` ones; Round25's (z) test now uses words that tell the
per-element lexing apart).  The reviewer's probes (`m13rv26`, run by
`run_all.sh`): z1-z4, zs, t1, t2, e1, m1 none worse than main (zs, t1:
10 and 27 fixed); m2's one is the direct :- operand below; zfuzz26,
specfuzz26, specfuzz25 seeds 26-29 and the rv17 random runs: zfuzz26 no
command run that main does not run; the 22 such cases in specfuzz26 and
specfuzz25 are the Left classes below (18 SH_WORD_SPLIT with `:` in
$IFS, where zsh says "bad substitution"; 4 with a substitution character
as the separator); their regressions run less than zsh or word an error
differently; rv17 rand/randnl keep only the (P) one.

**Review fixes, round 27.** shell_words() takes each word's text from
the input as well as from the lexer.  The trailing-backslash fix-up gives
the last word only the backslashes the lexer dropped from it (`echo a\\\`
is `a\\\`, `\\\` one word), and none when the word kept them, as an
unclosed `$(`, backquote, `${`, quote or `name=(` does (`echo 'a \`,
`x=(1 \`, `plugins=(git \` as a line: no doubled `\`).  The elements of
`name=(…)` are read from the input up to the `)` that closes it: a `#` is
a plain word (`plugins=( ; git # vcs ; docker ; )`), a backslash-newline is
dropped, `;` `|` `&` `<` `>` (and `;;` `||` `&&` `|&` `>>` `<<` `>&` `<&`
`&>` `>|`) are words of their own, a file descriptor's digits stay with
the redirection (`1>`), `<1-2>` stays in its word, an unclosed quote or
substitution runs to the end (`a=( 1 "2 3`), and a `name=(` after a
newline or an operator starts a nested array (`a=( b ; c=( d e ) f )`;
elsewhere `c=(d e)` is one word).  A comment the lexer dropped from a word
stays (`$(a # b)`, `local a=(1 # x)`), `( )` is one word (`f() {`), and
`then`, `do`, `if`, `else`, `elif`, `while`, `until`, `!`, `time` keep
command position, so `if true; then a=(1 2` lexes the array.  Tests:
`ExpansionM13Review.*` now 187 (`Round27ZArrayElementsAsTheLexer`;
`Round26ZOfMultiLineAssignment` takes the trailing-backslash cases).  The
reviewer's probes (`m13rv27`, run by `run_all.sh`): z1-z5 and e1 no
regression against main (z1 34, z2 14, z3 7, z4 8, z5 22, e1 38 fixed);
e2's 4 are the SH_WORD_SPLIT :- operand case in Left; zfuzz27 seeds 1-2
267 and 271 of 300 as zsh, no regression; specfuzz26 seeds 41-42 run no
command main does not run outside the SH_WORD_SPLIT-with-`:`-in-$IFS
class below (16).

**Review fixes, round 28.** shell_words() lexes the text from one input
source and, after each `name=(…)`, goes on from where its elements end
(StringInputSource::seek), instead of copying the rest of the text: (z) of
64000 `aN=(x y z) # c` lines takes 0.077 s (main 0.074, zsh 0.068; round
27 0.705).  shell_words_at() takes the command position by value and
returns `ZWordsAt` (the last word's text, where to go on, command
position).  A backslash-newline before a word is skipped when its text is
taken, so `a=(1) \<newline> b=(2 3)` and `echo a && \<newline> x=(1 2)`
lex the second array.  `;&`, `;|`, `&|` and `&!` are operators in the
elements and keep command position after them, `&!` is written `&|` as
zsh does; `fi`, `done`, `esac`, `}`, `coproc` and `nocorrect` keep command
position; `()` in the elements is a word of its own (`f()` is `f` `()`); a
trailing backslash after an operator is a word, and after `(` joins it
(`echo a;\` is `echo a ; \`, `echo (\` is `echo (\`).  Tests:
`Round27ZArrayElementsAsTheLexer` takes these.  The reviewer's probes
(`m13rv28`, run by `run_all.sh`): z1-z6 no regression against main (z1
42, z3 29, z2 12 fixed; z6's 8 left are the `$(…)` comment past a newline
below); repro.sh 6 of 7 as zsh (the seventh is that case); zfuzz28 seeds
1-3 258, 252, 252 of 300 as zsh, no regression, no command run; big2's
(z) 0.074 s (main 0.072, zsh 0.066), big3's 0.141 and 0.226 s (main 0.134
and 0.212).

**Review fixes, round 29.** shell_words_at() measures each word's text
with Lexer::pos() (the source's position less what the lexer read ahead
and put back), so a word the lexer read past keeps its own text
(`typeset a[$#x] y` is `typeset` `a[$#x]` `y`, not `a[$#x] `).  `(( … ))`
is one word as written (`if (( $#x > 1 ))` is `if` `(( $#x > 1 ))`, where
the `#` duplicated the words); after `for` it is `((`, each part with its
`;`, and `))`; an unclosed one is the rest of the text, or `(` `(` when a
`)` follows (`(( a )`).  A trailing backslash after a `(` that starts a
command is a word (`(\` is `(` `\`), and `&!` counts as an operator
before one.  StringInputSource::seek's comment says lines already passed
to on_line() are not passed again.  Tests: `ExpansionM13Review.*` now 188
(`Round29ZArithmeticIsOneWord`; `Round27ZArrayElementsAsTheLexer` takes
the read-ahead and backslash cases).  The reviewer's probes (`m13rv29`,
run by `run_all.sh`): z1-z4 no regression against main (z1 32, z2 8, z3
13, z4 5 fixed; what is left is older and main's too: below); zfuzz29
seeds 1-4 248, 251, 254, 240 of 300 as zsh, no regression, no command
run.

**Review fixes, round 30.** An unclosed `((` is the rest of the text as
one word (`if (( $#a > $(wc -l) `, `(( x = (1+2) * 3`), and `(` `(` only
when a `)` that is not `))` ends it (`(( a )`, `(( a ) b`).  The `for`
form (`((`, the parts, `))`) needs a `for` that starts a command, and
applies to an unclosed `for ((` too (`for ((;` is `for` `((` `;`); after
`for` as an argument (`print for ((;;)) {`) it is `((` and the words after
it.  (Q) keeps a trailing backslash inside an unclosed `$(` or `$((`
(`$(a \`; zsh still drops it in `a \`, `${a \` and `<(a \`).  A `''`
that ends a longer word is no empty word before a trailing ` \`
(`echo a'' \` is `echo` `a''` `\`).  Tests: `ExpansionM13Review.*` now
189 (`Round30ZUnclosedArithmeticAndQuotes`).  The reviewer's probes
(`m13rv30`, run by `run_all.sh`): a1-a8 and q1 no regression against main
(a1 42, a2 33, a3 14, a4 10, a7 12 fixed); zfuzz30 seeds 1-4 246, 247,
246, 248 of 300 as zsh, its 3 regressions are the SH_WORD_SPLIT cases in
Left below; the corpus (r30/zcorpus.sh: (z) of the 1275 Functions and
Completion files of zsh 5.9, whole and by line): files 1824 of 2551 as
zsh (main 832), lines 121193 of 122902 (main 94099), no regression.

Left after the M13 review:
- Associative array keys keep their quoting in zsh (`h["a"]=1` is the key
  `"a"`, `h[\*]` is `\*`, `$h["a"]` finds it); jfsh removes it (D06's quoted
  key tests; done in 20l).  `${h[(i)pat][1]}` is `1` in zsh (jfsh: the
  key's first character).
- `"${(#)a}"` of an array in double quotes is `"` in zsh.  `(l<5><->)`:
  zsh's lexer makes `<->` a token there.  `${a[(e)@]}`'s message is the
  math evaluator's `illegal character: @` (zsh: `operand expected at @`).
- The lexer: `print *(o+'f')` is a parse error in zsh; `a(; echo x` under
  NO_BAD_PATTERN (zsh's lexer ends the word at `(`; jfsh's reads a group).
- `:s`'s right side ending in `\\` and `$'…'` there (zsh drops the rest of
  the word); the active characters of a :s don't survive a later modifier.
- `*(f<u+x>)`: zsh's lexer ends the word at `<` (a parse error); jfsh reads
  it as the qualifier.  `*(`/`?(` stay KSH_GLOB's when only that form is
  disabled.  A leading dot in a component like `(.a|*b)` is allowed when
  some alternative starts with a literal dot (zsh: only that alternative).
- Assigning LANG, LC_ALL or LC_* does not change the locale (zsh's setlang),
  so collation stays the startup one (E01's HIST_SUBST_PATTERN test sorts in
  the C locale the harness sets), and so does $IFS's reading (`LC_ALL=C;
  IFS=é; s=aébéc; a=($=s)` is 5 words in zsh, 3 here): M17.
- D04parameter tests outside the flags, modifiers and subscripts above:
  `${##}` forms, GLOB_SUBST with nested quoted operands, SH_WORD_SPLIT
  inside `$(…)` inside `${…}`, nested `${=1+"$@"}`,
  typeset -T recreation, $ZSH_SUBSHELL, bash-style offsets with blanks,
  `[key]=val` array assignments and `a[2]+=x`.
- (z) differences main shares: zsh drops a backslash-newline in a plain or
  double-quoted word (`echo a\<newline>b` is `ab`) but keeps it in `$(…)`,
  jfsh keeps it everywhere; `f (a) b` gives `(a)` as one word in zsh; (Z:n:)
  takes a newline as a blank before lexing, so after one a `name=(` inside
  an unclosed array is no nested array (zsh: `x=( x=( 1 2`).  A comment
  inside `$(…)` that the lexer drops runs past a newline in the text, so
  `echo $(a # b)<newline>echo c` is one word after `echo` (zsh:
  `echo $(a # b) ; echo c`; zsh rejects such code when run).  Command
  position after `repeat N` (zsh lexes `repeat 3 x=(1)`'s array); after
  `always {` zsh keeps `b=(2)` one word; `case $x in (a|b)` gives `(a|b)`
  in zsh; a redirection and its target keep command position in zsh
  (`x=(1) >f y=(2)`, `2>x x=(1)`, `x=(1)<<<a y=(2)`), and so does
  `function f {`; a here-document's body is not lexed as words there
  (`cat <<-EOF; x=(1 2)` …); in `[[ $a == (b|c) ]]` zsh keeps `(b|c)`;
  `{` in command position is a word of its own in zsh
  (`{kdebug,kd}'[…]' \` is `{` `kdebug,kd}'[…]'` `\`), and `{fd}>&-` is
  `{fd}` `>&` `-`; after `))` outside command position zsh goes on with
  the word (`echo (( a )),`, `echo ((a))x y`); `for ((a;b;c;d))` has
  `c;d` as one part in zsh, `for (())` is `for` `((`, a for part keeps a
  leading newline, and a backslash-newline stays inside `(( a \<newline>
  + b ))`; after `((a))` zsh lexes `x=(1 2)` as an array, and after
  `case x in (x)` an `(( a ))`; under SH_WORD_SPLIT zsh splits an unquoted
  `${(z)…}` result again at $IFS (`setopt shwordsplit; t='echo "a b" c';
  print -rl -- ${(z)t}` is `echo` `"a` `b"` `c` there, jfsh and main keep
  `"a b"`; so `t='(( a + 1 ))'; w=(${(z)t})` is six words in zsh, one in
  jfsh, and main matches only because its lexer split `((`), and
  `v=${${(z)t}[1]}` splits the chosen word (`t='$(a b) c'` is `$(a`, jfsh
  and main `$(a b)`); a half-typed command-position `for ((…)` with one
  `)` is `for` `((` and the parts up to that `)` in zsh, which drops the
  rest (`for ((i=0; i<3; i++)` is `for` `((` `i=0;` `i<3;` `i++`, jfsh
  `for` `(` `(` …), `echo for (( a` is `(( a` as one word there, and a
  `for ((a;b))` with fewer than three parts stops after them; malformed
  `((` with stray parentheses (`(( ) ))`) comes apart differently; an
  unclosed `(`
  outside command position
  runs to the end in zsh (`echo (\\` is `echo (\\`, `echo (a` is
  `echo (a`).
- (Q) and `:Q` remove quoting inside `$(…)`, backquotes, `$((…))` and
  `$[…]`; zsh leaves those spans as written, closed or unclosed
  (`s='$(a "b")'; ${(Q)s}` is `$(a "b")` in zsh, `$(a b)` in jfsh and
  main; also `"${(@Q)${(z)s}}"` of `echo $(git log "--format=%h") x`).
  Only the trailing backslash of an unclosed `$(` or `$((` is kept as zsh
  keeps it; that of an unclosed `$[` or backquote is dropped (`$[a \`:
  zsh and main `$[a \`, jfsh `$[a `).
- `${${(P)n}…}` reads the inner value as a name (zsh's MULTSUB_PARAM_NAME)
  only when a subscript follows; zsh does it before any operator
  (`${${(PU)n}:-x}` is `${A:-x}` there, `${${(P)a}}` with an array of names
  is `parameter name reference used with array`, `${${(P)n}::=q}` is `not
  an identifier:`).  A `$` or backquote in a subscript of a name (P) reads
  (`n='a[$(cmd)]'`) is run by zsh; jfsh gives nothing, so harmless forms
  like `a[$((1+1))]` and `a[${i}]` give nothing too (zsh: `y`).
  `${(kP)${m}[k]}` of an association is `0` in zsh.  An inner NO_UNSET error is
  followed in zsh by a second `: parameter not set` from the outer one.
- Past PATH_MAX zsh 5.9 itself loses some matches (`*/*/*/*/*/*/*` on
  seven 201-character levels finds none, `**/*` 6 of 8 entries); jfsh,
  reading from directories opened on the way, finds them all.
- The parser: zsh's `eval 'true &&'` (and so `*(e:'… && :':)`) accepts a
  trailing `&&` or `||`; the lexer: `*(e<…>)`, `*(:&)`, `*(:s/a/&&/)` and
  `[[ -n *(#q.\) ]]` are parse errors in zsh.
- jfsh globs a word before the next words are expanded; zsh expands all
  the words first (`x=0; print *(e:'((x++))':) $x` prints `0` there; an
  `e:'cd a':` changes `$PWD` for later words in jfsh only).  `${(P)+n}` is
  a bad substitution in zsh (jfsh: 1).  `${(t)h[key]}` is empty in zsh
  (jfsh: the value).  `*(g<staff>)`, `*(u<…>)`, `*(P<…>)`, `*(e<…>)` are
  parse errors in zsh's lexer.
- $IFS with a NUL; $IFS with an undecodable byte beside a
  valid character (`IFS=$'\303\251\303'`: zsh splits nothing); `read`
  after an undecodable byte (`a\303\303\251b`); `"${=x:-…}"`'s operand
  split as written reads $IFS by bytes.
- In double quotes `"${a:1}"`, `"${a:0:2}"`, `"${*:1}"` apply the offset
  to each element (zsh's quoted_array_with_offset): zsh `'y z'`, jfsh
  `' y z'`.  Unquoted nested `${${=x}}` and `${(q)^=x}` with `IFS=:;
  x=:b::c:` keep the separator's empty words in zsh (5 words), jfsh
  `b c`.  `IFS=; a=(); "${=a}"`, `"${(q)=a}"`: no word in zsh, jfsh `''`.
  (#) of a failing expression (`${(#q+)*}`) goes on with 0 (NUL) in zsh;
  jfsh ends the word there (nested in another ${…} it now goes on).  (Q)
  of `$'a\'\` drops the backslash in zsh.
- (D) only turns $HOME into `~`, not the `hash -d` named directories.
  `"${(~j.|.)a}"` globs the joined pattern in zsh even in double quotes
  (as main).  rv12's min3: `"${(Q)=${(q)x}/a/}"` keeps one empty word
  too many.  `"${(qqqo)=a:-z}"`-style sorts under ${^…} put a separator's
  empty words where zsh does not.
- zsh's nulstring words, where jfsh still differs: the inner form of a
  nested split in double quotes (`IFS=': '; x=' a :: b ';
  "${(@)${(u)=x}}"` is `a '' b`, jfsh `a b`; `"${(@)${(Oa)=x}}"` is
  `b '' a`, jfsh `b a ''`); (#) of one (`x=65::66;
  "${(@)${(#s.:.)x}}"` is `''`, jfsh `A ^@ B`; `IFS=:; y="65::66:";
  "${(@#o)=y}"` gives `"` in zsh); `${(oz)=x}` splits by $IFS first
  in zsh (`IFS=,; row='a,,b,'` gives `a b`, jfsh `a,,b,`); (q) of an
  empty element of a nested (s) operand (`a=(a '' b);
  "${(@)${(s. .q)${(@)a}}}"` is `a '' b`, jfsh `a "''" b`); (g::) of
  one prints `M-!`.
- Nested in nested double quotes, (V), (Q), (e) or (%) drop an empty word
  that IFS whitespace left in the inner ${…} but keep a real empty
  element (`a=(b a b ''); "${(@)${(V)=${(@)=a}}}"` is `b a b` in zsh,
  jfsh keeps the empty word); jfsh does not carry which one it was out of
  the inner ${…}.
- (P) of a value that is not a name (`a=(b 'a c'); ${(P)a[2]}`): zsh reads
  the leading name, `a`'s value (with (#), `'a c'` then fails and the word
  ends, so `v=${(#zPq+)a[2]}` is empty); jfsh gives nothing (main too),
  and (#) of that is NUL.
- An unclosed `$(`, `$((`, `$[` or backquote in an (e) value: zsh fails
  the (e) without running anything, and jfsh too since 20cc; but zsh leaves
  an empty word (a `"` in double quotes) and ends the word there (`x${(e)x}y`
  is `x`), jfsh no word and the text after it, and of an array's elements
  jfsh runs those before the unclosed one.  A :s replacement's
  `"$(…)"` in double quotes, and the quotes inside a replacement's `$(…)`
  (`"${(@)${x:s/a/$(print -r "1 2")/}}"`), are expanded in zsh; jfsh has
  removed those quotes by then.  Under ${^…} the words one element's (e)
  makes (`a2=('$@ z' b); x${(e)^a2}x` with `set -- one two`) take the
  prefix and suffix only at the ends in zsh (`xone`, `two zx`); jfsh puts
  them on each word.
- A :s replacement's words in zsh are expanded again after the later
  flags (`a=(abc b); ${(U)a:s/b/$y/}` is `A`, `${(l:6::.:)a:s/b/$y/}`
  `..a ....Y`); jfsh leaves them as text there (see round 19), and with
  text beside it expands them before the flags (`${a:s/b/$y/}x`: zsh `a`,
  jfsh `a Yx`).  Under `emulate sh`, (D) quotes the replacement's tokens
  (`${(D)a:gs/b/$a[1]/}x`).
- A :s replacement's command that a split breaks apart: zsh expands the
  pieces again (`emulate sh; ${x:s/b/"$(touch F2)"/}` runs `touc` and
  fails), jfsh prints them (`a$(touch` `F2)c`), and an eval, (e) or
  `print -P` of those words then runs the command (main too).  In double
  quotes `"${x:s/b/$(printf "q  z")/}"` globs in zsh.  (D) and (q) quote a
  replacement's tokens joined for an assignment
  (`setopt globsubst; v=x${(D)a:s/b/\`touch F3\`/}` of two elements) or
  under (q) (`${(q)a:s/b/\$(touch F7)/}`: zsh `a\$(touch\ F7)c`, jfsh
  `a\$\(touch\ F7\)c`); under SH_WORD_SPLIT `x='$(print -r "q  z")';
  ${(e)x}` is an empty word in zsh.
- Under SH_WORD_SPLIT an (e) over its own `:-` operand's :s result in a
  word that stays one word (`v=${(e):-${x:s/b/$(touch F3)/}}`) leaves it
  as text; zsh runs it there (jfsh runs less; zsh breaks it only with a
  nested ${…} around the operand).
- A split whose separator is one of a substitution's own characters (`$`
  or a backquote in $IFS or (s), or `(`, `{`): jfsh's cut check sees no
  cut, and a double-quoted join with `$` as $IFS's first character or a
  (z) rebuilds a substitution zsh doesn't run (`setopt shwordsplit;
  IFS='$'; x=(a b); [[ "${(ez):-${(s:$:)x:s/b/$y\$(touch F7)/:u}}" = q
  ]]`, `IFS=" ("` with a backquote replacement).  Under KSH_ARRAYS and
  SH_WORD_SPLIT a (Qj: :) or (g::) chain through a :- operand reaches the
  outer (e) as an array, and the one-word rule above misses it.  Where an
  inner explicit (s) or (V) leaves one word of an active replacement, the
  (e) leaves it as text though zsh and main run it
  (`v=${(e)${(s.:.)x:s/b/$(touch F3)/}}`, `x${(ej: :)${(V)${(s.:.)…}}}x`;
  jfsh runs less).  `setopt shwordsplit; x='a $(echo q r)'; ${(e)x}`:
  zsh `a`, main `a q r`, jfsh prints the pieces `a` `$(echo` `q` `r)`.
- A :s replacement's `\${y}` in a nested ${…} in double quotes: zsh ends
  the replacement at its `}` ("bad substitution", `closing brace
  expected`), jfsh doesn't (main neither), and an (e) over it then runs
  the rest (`y=Y; x=ab; "${(e)${x:s/b/\${y}\$(touch F)/}}"`).  zsh sorts
  and uniques a split :s result's tokenised pieces in its own order, so
  (o) or (u) between the split and an (e) can join a command zsh runs
  differently (`IFS=$' \t\n:'; x='a b';
  ${(e)${(o)${=${x:gs/b/\$(touch F)/}}}}`: zsh runs `touch F`, jfsh
  `touch a F`); a backquote replacement in a :- operand under
  SH_WORD_SPLIT (zsh `closing brace expected`).  The subscript quirk below
  covers slices too (`${(e)${${(s.:.)x:gs/ /\`touch F\`/}}[1,2]}`).  An
  (e) over an inner (e) that left a cut value as text leaves it too
  (`"${(e)${(e)${(s: :)x:s/a/\$(touch F G)/}}}"`; zsh runs it: jfsh runs
  less), and so does (eQ) over a :- operand's split :s result
  (`"${(eQ)${:-${=x:s/a/\$(:>F7) \$(echo q r)/}}}"`).
- zsh quirks main shares, where jfsh's (e) runs a :s replacement's
  command: a nested split that gives one word is a string to zsh, so
  [1] takes its first character (`x='a b';
  ${(e)${${(f)x:s/b/\`touch F\`/}}[1]}` is `a`, nothing run); under
  SH_WORD_SPLIT with `:` in $IFS any ${x:…} in an operand is "bad
  substitution" (`setopt shwordsplit; IFS=:;
  ${(e):-${x:s/b/\$(touch F)/}}`); an escaped blank in the replacement
  keeps its backslash for zsh's (e) (`${(ez)${(@s: :)x:s/b/\$(touch\
  F9)/}}` under SH_WORD_SPLIT); `setopt shwordsplit; v=${x:s/b/\$(:>F)
  \$(echo q r)/}; ${(e)v}` (main runs the plain-value form too).  (eD)
  over a :s result with a command substitution quotes its `(` `)`
  (`x='a b'; ${(eD)${(s: :)x:s/b/\$(echo q)/}}`: zsh and main `$(echo`,
  jfsh `\$\(echo`).
- Under emulate sh or ksh, :q after :s with a pattern character
  (`emulate sh; a=ab; ${a:s/b/x*/:q}`: zsh and main `ax*`, jfsh `ax\*`;
  main matches by accident, its sh-mode :q quoting nothing: `a='a#';
  ${a:q}` is `a\#` in zsh and jfsh, `a#` in main).
- After :s with a pattern character, zsh globs the result of (q), (qq),
  (qqq), (qqqq), (q-), (q+), (b), (l:n:), (r:n:), (O), (f), (j), (s) and
  :q (`touch ab; p=a; ${(q)p:s/a/a*/}` is `ab`; jfsh and main `a\*`), and
  an outer split of a :s result inside an operand (`setopt nullglob;
  ${=${:-${${x}:s/c/*(e:…:)/}}}` is "bad pattern" in zsh; jfsh and main
  print the text).  Under GLOBSUBST, (q) or (V) of a :s result with a
  pattern character, and (D) of one joined for an assignment, give text
  where zsh and main glob or error (a few specfuzz21 cases).  An outer (e)
  over a ${=…}-split :s result in double quotes: zsh breaks it (`"`),
  jfsh and main leave the text.
- `${(Dz)…}`; (P) with a quoting or sort flag nested in `"${(@)…}"`
  (`"${(@)${(qP)nm}}"`); `${(@Dfq+)a:#b}` drops the `''` of an empty
  element (main too).
- :a, :A and :P of a separator's empty word give `$PWD/` in zsh (jfsh and
  main `$PWD`).
- The (~), (e), (qqq) combination `a=('\$e' '\$e');
  x${(s.:.qqqe)~${(Vj.:.)${a}:#}}y` (zsh `x"\\$e"`, jfsh `x"\$e"`).
- Nested ${…} splits: `"${(@)${=x}:-z}"` with x empty is `z` in zsh (jfsh
  an empty word); `"${(@)${(Ps.:.)x}}"` is `parameter name reference used
  with array` in zsh (jfsh an empty word).
- A scalar's (b:N:I) search started past its end assigns where zsh's
  getarg points, past the end (`a=xyxzx; a[(b:9:I)x]=Q` is `xyxzQxyxzx`
  in zsh; jfsh `Qxyxzx`): a zsh artefact.
- `${s::u}` is `/A/B.C` in zsh (jfsh: bad substitution).  zsh 5.9's
  modify() gives `:wu`/`:wl` a word's copy with the rest of the value
  (`${s:wu}` of `ab cd` is `AB CD CD`), not always (`:wu:wl` is `ab cd`):
  jfsh maps each word alone.  `${#${=s}}` and `${${=s}[2]}` with one word
  are a string's length and character in zsh (`s=abc; ${#${=s}}` is 3;
  jfsh 1 and empty).  Without MULTIBYTE `${(L)s}` lowers high bytes with
  tolower in zsh.  `${(P)n}` with
  quotes in n's subscript (`h["k"]`, `a[(r)"y"]`) and `\` there
  (`a[\2]`) as zsh reads it; in a ${${(P)n}…} name `a['1']` and `a[\1]`
  are math errors with zsh's wording, `[2,3]:` zsh's `bad base syntax`.
- `[[ -v … ]]` is false in zsh for `path[@]`, an empty array's `e[@]`,
  `s[(i)a,-1]`, `s[1,-1,]`, `a[[1]]`, `a[$i]` with i unset, `a[@]`, `a[1,3]` past the end,
  `a[(i)…]`, `h[(I|R|K)z]`, `h[@]`, `'#[1]'`, `'?[1]'`, `'a [1]'` (jfsh:
  true), and a math error there (`a[1+]`, `a[\]]`) ends the line.
  `${h[2][(i)y]}` and `${h[(r)*][(i)y]}` are empty in zsh, and so is `(i)`
  or `(I)` on an unset parameter (jfsh: 1, 0).  `a[$e]=q` with e empty is
  `bad math expression: empty string` (jfsh: `assignment to invalid
  subscript range`).  The math evaluator has no `[base]` syntax (`bad base
  syntax`, `bad output format specification`), and `${s:[1]}`-style offsets
  after other characters are a bad substitution in jfsh.
- `${(P=)n}`: zsh's "error in flags" lets the command go on (an empty
  word, status 0); jfsh's ends it.  `cd` into a directory whose path is
  past PATH_MAX fails in jfsh (`file name too long`), zsh goes there in
  pieces.

### M14. Compound short forms, PCRE `=~`, `BASH_REMATCH` [parser/short], [builtins/cond]

**Done** (branch `jfsh-m14-short-forms`):
- `if cond { … } elif cond { … } else { … }` with no `fi`, mixed with
  the long form (`if a; then b; elif c { d }`), and the single-command
  form `if [[ … ]] cmd`.  As in zsh, `{` right after a command word is an
  argument (`echo {` prints `{`), so `if true {` and `while false {` stay
  parse errors while `if [[ … ]] {` / `until (( … )) {` work; `}` always
  closes.  The loop short forms (`while`/`until`/`for`/`for ((;;))`/
  `select`/`repeat` with `{ }` or one command, `for x in a b; cmd`)
  already parsed and are now under test.
- `foreach name… (words) … end` and `foreach name… in words; … end`;
  `foreach` and `end` are reserved words (`end` alone is a parse error,
  as in zsh).
- `f() { … } > log` / `function f { … } 2>&1`: the redirections become
  part of the body (`{ … } > log` as its one command) and apply on every
  call; `functions f` prints them after the closing brace.
- `f() {}` defines a function with an empty body (`function g {}` is zsh's
  definition of `g` and `{}`, see the review fixes).
- `< <(cmd)`, `> >(cmd)` and `2> >(cmd)`: a process substitution as a
  redirection target joins the fd to the pipe.  (Since the M2 review
  `< =(cmd)` reads the file.)
- `( … )` that is a pipeline stage or a lone background job runs in that
  already-forked child (EF_NOFORK) instead of forking again; its EXIT
  trap still runs.
- `[[ s =~ re ]]` under `REMATCH_PCRE` loads `zsh/pcre` and matches with
  PCRE2 (a bad pattern is a false test); `-pcre-match` now sets
  `$MBEGIN`/`$MEND`/`$mbegin`/`$mend` too.  Without the option it stays a
  POSIX ERE.
- `BASH_REMATCH`: a match fills `$BASH_REMATCH` (whole match, then the
  groups) and leaves `$MATCH`/`$match`/`$MBEGIN`… as they were; a failed
  match leaves `$BASH_REMATCH` alone.
- `[[ -n ]]` (an unquoted `-word` alone) is "unknown condition: -n",
  status 2, and ends a non-interactive shell like zsh; `[[ $x ]]` with
  `x=-n` and `[[ "-n" ]]` remain string tests.  An expansion error inside
  `[[ ]]` now also ends the command line.
- xtrace prints `[[ … ]]` with the evaluated part of the condition
  (operands expanded and quoted, short-circuited branches left out) and
  `(( … ))` with its substitutions done.
- `test` / `[` with `<` / `>` and `test -o option` were already in place
  (zsh 5.9 itself rejects them; jfsh keeps the POSIX 2024 behaviour).
- `-pcre-match` / `-regex-match` were already wired through the module
  condition table.
- 13 new tests in `tests/compound_test.cpp`, 9 in `tests/cond_test.cpp`.

**Left**
- (Fixed in the review: xtrace of `=~` prints zsh's `-regex-match` /
  `-pcre-match` form.)

**Review fixes** (branch `jfsh-m14-review`), against zsh 5.9: 852 probes in
the review's corpora (`c/*.txt` in the review harness, each run with `zsh -f`,
main's jfsh and the branch's, as a -c string and as a script file), zsh's own
A01grammar, A04redirect, A07control, C02cond, C04funcdef, D07multibyte,
E02xtrace and V07pcre run under jfsh with zsh's harness, and the M10, M11 and
M13 corpora (no regressions).  What M14 claimed is now as zsh has it, with
these fixes:
- **`if` is zsh's par_if**: after a `{ … }` branch comes `elif`, `else`, `fi`
  or a separator, which ends the `if`, so `if c { a }` at the very end of a -c
  string, `if c { a } | cat` and `f() { if c { a } }` are zsh's parse errors,
  a newline then `else {` too, and `if c { a } fi` works; an `else` after a
  braced branch takes `{ … }`, any other runs to `fi` (`if c { a } else b;
  fi`); the token after a bad one is the one the error names, as zsh reads
  past it.
- **Short bodies are zsh's par_list1**: separators (`;` too) are skipped
  before the body, and where no command starts the body is empty (`for i in a
  b` then a newline or the end, `repeat 2`, `{ for i (a b) }`, `while true; {
  … }` with the braces as the condition); read a line at a time (stdin, the
  editor) the end of the line waits for the body (`is_incomplete`'s
  `PARSE_MORE`), as zsh's lexer reads on.  `{` and `{}` where a command may
  start are split as zsh's lexer splits them (`if c {}`, `else {}`, `always
  {}`, `case w {}`).
- **`for`/`foreach` are zsh's par_for**: `foreach name;` loops over `$@`;
  separators may come between the words of `( … )`; `()` is no list (`for i
  (); cmd` runs an anonymous function as the body); a `(` after a newline
  opens none; `{` is a word of the list; `for (( … ))`'s parts keep no
  leading blanks (`functions` prints `for ((i=0; i<2; i++))`).
- **`case word { … }`**, zsh's other short form, with `}` or `esac` ending
  the arms where a pattern would be.
- **`function` is zsh's par_funcdef**: `-T` and then `--` are taken (the
  tracing `-T` asks for is M17's), every word up to a lone `{` is a name
  (`function g {}` defines `g` and `{}`, the next command its body), and a
  short body after `function` is an optional sublist under SHORT_LOOPS;
  `f()` at the end names `()` in its error.
- **Function redirections**: `f() { … } > x` is marked in its wordcode
  (`WC_FUNCDEF_REDIRS`, `CompiledProgram::redir_body`), so a body that is
  itself a redirected group (`f() { { … } > x }`) and a nested definition
  print as zsh prints them; an anonymous function's redirections, also among
  its arguments (`() { … } > x arg`), are the call's.
- **Process substitution targets** as zsh's par_redir and getpipe: `<>`
  joins either kind (printed `< <(…)`); `>>`, `&>`, `>&`, `&>>`, `>>|` and
  `> =(…)` take the path as a file; `> <(…)` and `< >(…)` are parse errors;
  `< <(cmd)x` is "invalid syntax for process substitution in redirection".
  The shell waits for the process of a redirection, and of a `>(…)`
  argument or assignment, of a command it runs itself (zsh's auxiliary
  processes of the job; `exec 3> >(…)` and a forked external don't), so `echo
  out > >(cat); echo after` prints in order.  In a `[[ ]]` run as a simple
  sublist a process substitution is zsh's "process substitution <(…) cannot
  be used here"; in a pipeline, after `!` or in the background it runs.
- **xtrace of `[[ ]]`, `(( ))` and `for (( ))`** as zsh's execcond, evalcond,
  execarith and execfor: the line is written as it is evaluated (a pending
  trace in `core/warn`, `xtrace_pending()`, which messages and trace lines
  write out first and a forked command substitution writes as zsh's child
  flushes the stderr buffer it inherited), so an error lands inside it
  (`[[zsh:1: unknown condition: -n⏎ ]]`, `((  1/0 zsh:1: division by zero⏎
  ))`); `=~` shows as `-regex-match`/`-pcre-match` with its words as
  written, a module's condition as tracemodcond does (its name's `-` the
  Dash token, as zsh prints it), `[[ word ]]` as `-n word`, numeric operands
  expanded, the pattern of `=`, `==`, `!=` as quote_tokenized_output (an
  empty one as nothing, `\$`, a leading `\=`) and expanded a second time,
  as zsh does under xtrace; `for (( ))` traces its parts.
- `[[ -x ]]` alone is par_cond_multi's condition with no arguments, printed
  `[[ -x  ]]`; `||` goes on after `-o nosuchoption`'s status 3; a
  read-only `$MATCH`/`$match`/`$BASH_REMATCH` is zsh's "read-only variable"
  error that ends the line; PCRE2's compile errors and UTF-8 match errors are
  given in the PCRE words and numbers zsh 5.9 prints (`missing )`, `nothing
  to repeat`, `[-10]`).
- A redirection of a compound command whose expansion fails (`{ … } >
  $((1/0))`) ends the command line, as for a simple command.
- The CHLD trap runs once for each background job that finishes or stops
  (zsh's update_job, `job != thisjob`), not for every child: a foreground
  command, a subshell, a command substitution or a process substitution the
  shell now waits for runs none (`JobTable::take_child_events`).
- Tests: `CompoundM14Review.*` (12) in `tests/compound_test.cpp`,
  `CondM14Review.*` (7) in `tests/cond_test.cpp`, `TrapsM14Review.*` (1) in
  `tests/jobs_test.cpp`.

Round 1: a `( … )` subshell's redirection that fails to expand fails just
the subshell (status 1, even `${x?}`), as zsh expands them in the child; the
line goes on (the compound-command fix had ended it).  The CHLD trap runs
once per job also when several end together: the runs held back while the
trap ran are owed to SIGCHLD (`mChildOwed`), not lost when it is queued
again; a job `wait` finds reaped already counts (`JobTable::mark_reaped`);
and `wait` goes on after a CHLD trap, as zsh's waitjob (a trapped SIGCHLD
no longer ends it).  `{fd}< <(cmd)` and `{fd}> >(cmd)` keep the name: the
pipe goes to a new fd of 10 or more, left open, its process not waited
for.  A compound command's here-documents are printed after its closing
word and redirections (`} <<EOF`, `fi <<EOF`, `() { … } x <<EOF`), so
`functions` output reads back.  `>>(cmd)` is `>` and `>(cmd)`; `always`
where a command starts is a command word; a process substitution that
"cannot be used here" leaves the condition going on with the word as
written (`[[ -n <(x) ]]` is then 0, as in zsh), and an expansion that fails
in the trace of a pattern shows the word as written (`[[ a = =a ]]`).
Tests: `CompoundM14Review.SubshellRedirectionErrorFailsJustTheSubshell`,
`…NamedFdForAProcessSubstitution`, `…HereDocumentsOfACompoundFollowItsEnd`,
`…ZshLexingOfRedirectionsAndAlways`, `TrapsM14Review.ChldTrapRunsOncePerJob`.

Round 2: a command whose words or redirections fail to expand sets `$?` to 1 as
it returns, so a forked pipeline stage exits 1 (`{ … } 2> $((1/0)) | cat` gives
`$pipestatus` `1 0`, PIPE_FAIL 1). `x<(cmd)` is one word in `[[ ]]` too; the
pattern of `=`, `==`, `!=` runs a process substitution (zsh's cond_subst), so
`[[ x = <(echo) ]]` as a simple sublist is "cannot be used here" with status 2
and in a pipeline compares with `/dev/fd/N`. `<<(cmd)` is `<` and `<(cmd)`;
`always` can be a loop's name. The "cannot be used here" error has an ErrorKind
of its own (`ProcSubstNoJob`); `mCondNoJob` is saved and restored around each
`[[ ]]`. While `wait` waits, a SIGCHLD reaps and runs the CHLD trap alone
(`handle_child_signal` then, `children_ended` since Round 8), leaving other
signals pending to end the wait (`wait $p` with a USR1 trap is 158 again); a
job that ended and was forgotten while `wait` waited for another gives the
status its last process left, not 127; and a trapped signal that came as the
process ended still ends the wait (128 + it), as zsh's waitjob looks at the
signal first.
Tests: `CompoundM14Review.FailedRedirectionExpansionGivesTheStageStatus`,
`…HereDocumentArrowBeforeAProcessSubstitution`,
`CondM14Review.ProcessSubstitutionInsideACondWord`,
`…ProcessSubstitutionInThePattern`,
`TrapsM14Review.OtherTrappedSignalsStillEndWait`,
`…WaitForAJobForgottenMeanwhile`.

Round 3: the jobs that end while the CHLD trap waits for a command (its
own `wait` too) are SIGCHLDs zsh drops there: `drop_trap_signals` now
discards their count, so a trap that starts a job and waits for it no
longer runs again (or for ever); `n=0; trap '((n++)); wait' CHLD; …; wait`
is 1.  `wait $pid` for a job forgotten meanwhile gives the status it left.
Under MONITOR `wait` reports the job it saw end (`[1]  + done  sleep 1`)
before the CHLD trap, as zsh's update_job, with or without a trap (main
printed it after the trap, or not at all).  `run_child_trap` serves both
`handle_signals` and `wait` (now `children_ended`); `JobTable::clear` resets the
count; `wait %N` checks the job is still the one it named (a trap may
reuse the number).  Tests: `TrapsM14Review.ChldTrapThatWaitsRunsOnce`,
`…WaitPidForAJobForgottenMeanwhile`,
`InteractiveM14Review.WaitReportsTheJobThatEnded`.

Round 4: `wait`'s report of a job follows zsh's zwaitjob and update_job:
the job it names is reported first if it had changed already (under any
NOTIFY setting); one that ends while it waits is reported only under
NOTIFY (before the CHLD trap), and under NO_NOTIFY left for the next prompt
(`drop_if_done` keeps it); only with job control (`Executor::job_control`,
so not in a subshell or a command substitution); and on the terminal
(`Executor::report_job`, the tty fd) rather than stderr, so `wait
2>/dev/null` still shows it.  Tests:
`InteractiveM14Review.WaitReportsAsNotifyAndJobControlSay`,
`TrapsM14Review.WaitForAJobNumberStaysWithItsJob`.

Round 5: under NO_NOTIFY `jobs`, `fg`, `bg`, `wait` and `disown` first
report what was left for the prompt and drop the done jobs
(`Executor::scan_jobs`, zsh's scanjobs at the start of bin_fg), so after
`wait %1` a `fg` is "no current job" (1), a second `wait %1` or `disown
%1` "no such job" (127), `wait $p; wait $p` "not a child of this shell",
and a loop of `cmd & wait $!` reuses the job numbers.  The `[1] 4242` line
of `cmd &` is written with job control only and on the terminal
(`Executor::write_tty`), as zsh: not in `$(…)`, a subshell or under `set
+m`, and not hidden by `2>/dev/null`.  Test:
`InteractiveM14Review.JobBuiltinsScanJobsUnderNoNotify`.

Round 6: the job reports of `wait`, `jobs` and the scan follow
LONG_LIST_JOBS (`[1]  + 4242 done  sleep 1`), and the prompt's report is
the same scan (`Executor::report_jobs`), on the terminal as zsh writes it
to shout, so `exec 2>/dev/null` no longer hides it; `jobs -y` says "bad
option" before it reports anything.  Tests:
`InteractiveM14Review.JobReportsFollowLongListJobs`, and in
`…JobBuiltinsScanJobsUnderNoNotify` the `[1] PID` line matched exactly,
`set +m` (no line) and `bg`/`jobs` after `wait %1`.

Round 7: under NOTIFY a done job that `wait` reports while it waits for
another goes at once, as zsh's printjob deletes it (it leaked into
`$jobstates` and `fg`), and the prompt's report drops every done job
(see Round 8 for what `wait` reaps while it waits).  ^Z's `suspended`
line and fg/bg's `continued` go to the terminal (`write_tty`, which uses
`write_all`), so `exec 2>/dev/null` no longer hides them.
`JobTable::notify_changes` is gone (its test is
`JobTable.ChangeIsTakenOnce`).  Tests:
`InteractiveM14Review.JobsReportedDuringWaitGo`,
`…SuspendedAndContinuedGoToTheTerminal`.

Round 8: `wait` waits for any child (`waitpid(-1)`), as zsh's waitjob: every job
that ends meanwhile, the waited-for one too, is reported under NOTIFY and
dropped (so `sleep .6 & sleep .1 & wait %1; wait %2` reports `[2]` first and the
second `wait` is "no such job", 127) and runs the CHLD trap as it ends
(`Executor::children_ended`); a child another wait by pid looks for finds its
status recorded in its job, as after `SignalManager::reap`. When the CHLD trap
waits for a command, the jobs that ended meanwhile are reaped there and their
SIGCHLDs dropped, as zsh's handler reaps them while the trap's command runs
(`trap 'echo c; sleep .1' CHLD; … & … & wait` runs once). These reports, and the
NO_NOTIFY scan of the job builtins, leave the foreground job alone
(`report_jobs(true)`): a pipeline whose last stage runs in the shell and calls
`wait` (`seq 3 | while …; do sleep .1 & wait $!; done`) is no longer reported,
dropped and left for the shell to exit on.
Tests:
`InteractiveM14Review.WaitInAPipelineStageLeavesTheForegroundJob`,
`…WaitReportsOtherJobsAsTheyEnd`.

Round 9: ^Z while `wait` waits in a pipeline's last stage run in the
shell (`cat | { sleep 1 & wait $!; }`) only says "job can't be
suspended": `children_ended` continues the stopped stages before it
reports, `report_jobs(true)` skips the shell's own pipeline job, and
`JobTable::update` makes only a background job current when it stops (the
executor does it for a foreground one where it reports the stop), so the
later `[2]  + done` keeps its `+`.  While the last stage of a pipeline runs
in the shell, the job of its forked stages is flagged `JOB_CURSH` and
their end runs the CHLD trap, as zsh's (job != thisjob): `trap 'echo c'
CHLD; (sleep .1; exit 3) | { sleep .3; echo in; }` gives `c in` (main `c c
in`, Round 8 `in`); the flag goes before the final wait for them, so `true
| true` and `sleep .1 | cat` still run no trap.  `handle_child_signal`,
left without callers in Round 8, is gone.
`TrapsM14Review.OtherTrappedSignalsStillEndWait` no longer depends on
whether the CHLD trap of the sender job runs first.  Tests:
`TrapsM14Review.ChldTrapForStagesOfAPipelineRunInTheShell`, a
`drop_trap_signals` row in `…ChldTrapThatWaitsRunsOnce` (`trap 'echo c;
sleep .2' CHLD; sleep .1 & sleep .15 & sleep .4 & wait %3` is `c c`),
`InteractiveM14Review.SuspendInAPipelineStageWaitIsNoJob`,
`JobTable.AForegroundJobDoesNotBecomeCurrentOnUpdate` (was
`…OnlyBecomesCurrentWhenItStops`).

**Left** (after the review)
- `function -T` is parsed but the function isn't traced: function tracing
  (`functions -t/-T`) is M17's.
- `$ZSH_SUBSHELL` (M17).
- With MULTIOS zsh concatenates input redirections (`cat < <(a) < <(b)`, `echo
  a | cat - < <(b)`, `<<< x < <(y)`): the M2 Left item.  Done in 20e.
- `cat <> >(cmd)`: zsh's `cat` reads the write end and fails (EBADF); jfsh's
  gets end of file.
- PCRE errors that PCRE2 finds at another place than PCRE does (`(?`, `(?<`,
  `(?P`, `\g`) keep PCRE2's message.
- Error tokens jfsh's lexer reads whole where zsh splits them: `function g {
  } {}` names `{}` (zsh `{`), `case a in { (a)` names `(a)` (zsh `(`).
- `test`/`[` with `<`, `>` and `-o option` keep the POSIX 2024 behaviour
  (zsh 5.9 says "condition expected" and "too many arguments").
- The assignment trace of `x=$(cmd)` doesn't repeat `x=` in the child's
  trace as zsh's buffered stderr does (xtrace of assignments, not M14's).
- Redirections are all expanded before any is made, so `cat {fd}<file
  <&$fd` (`$fd` set by the first) is "file number expected" (as on main).
- `() { … } {fd}>&1 arg`: zsh's anonymous-function argument loop takes
  `{fd}` as an argument; jfsh takes the named-fd redirection.
- A function defined with a redirection applies it inside the call, so an
  error expanding it names the function (`f: division by zero`); zsh's
  shf->redir names the caller.
- `( kill -TERM $$; sleep .1; echo survived ) | cat`: zsh's `cat` dies with
  the shell; jfsh's prints `survived` (also on main; timing-dependent).
- A new fd for `{fd}<…` may be a different number from zsh's (12 for 11).
- A `( … )`'s redirections are expanded in the parent, so their side
  effects (`> ${x::=f}`, `> $((y=3))f`) stay; zsh makes them in the child
  (also on main).
- The CHLD trap: `wait` with no arguments doesn't wait for jobs the trap
  started; a signal sent from inside it during `wait`.  (It runs at once
  while a foreground command is waited for: M19b.)
- `trap 'trap - CHLD; (exit 9) &' CHLD; (sleep .1; exit 3) & wait %1`:
  zsh waits on the job slot, which the trap's job takes, and gives 9; jfsh
  stays with the job it named and gives 3 (as main).
- (Under NOTIFY each job is reported as it ends, also during a foreground
  command and while `read` waits: M19b.)
- `wait` with no arguments ends at a trapped signal (158); zsh's goes on
  waiting.  Under load a CHLD trap for a job that ended with a signal sent
  to the shell may run before that signal's trap (jfsh handles pending
  signals by number, zsh in the order they came).
- Without job control `wait %1 %2` gives %2's status where zsh, having
  forgotten the job while it waited for %1, sometimes says `%2: no such
  job` (127); for two jobs neither can name zsh stops at the first
  message, jfsh reports both (as main).
- Without job control `wait $p` for a process that gets stopped gives 0
  (zsh 145); with it, zsh waits on until the job is continued, jfsh gives
  145 (as main).
- `kill -CONT %1; wait %1` after ^Z is "no such job": `JobTable::find`
  takes only background or stopped jobs.
- A bare `wait` in a pipeline's last stage run in the shell: zsh waits for
  the pipeline's other stages too, and `$pipestatus` is then the last
  stage's alone (`print -n | { sleep .1 & wait; }` is `0`, jfsh `0 0`).
- A USR1 trap that runs `(exit 8) & wait $!` while `wait $p` waits: zsh's
  outer `wait` goes on and gives 0, jfsh's ends with 158.
- ^C during `cat | { sleep 1 & wait $!; echo w=$?; }`: zsh kills the
  `sleep` and ends the line; jfsh prints `w=0`.
  ^Z there: zsh says "job can't be suspended" twice and gives `w=146`;
  jfsh says it once and gives `w=0` (as main).
- Job numbers while a foreground command holds a job of its own (a
  process substitution, a `wait` a trap interrupts): zsh's job for it
  takes a number (`[2]`, `[4]`), jfsh's background job the lower one.
- `zsh -f -m -c 'sleep 1 & wait'` and `setopt monitor` in -c: zsh turns
  job control on and writes `[1] PID` to stdout; jfsh refuses the option,
  and `write_tty` falls back to stderr where zsh falls back to stdout.
- `(jobs)` and `$(jobs)` list the parent's jobs in zsh, none in jfsh.
- A job started while another is suspended has its done line marked `+`
  (zsh `-`), as on main.
- Under NO_NOTIFY `seq 2 | while read i; do sleep .1; jobs; done`: zsh's
  `jobs` lists the foreground job as `seq 2` (and `$pipestatus` is `1`);
  jfsh lists nothing.
- After `wait %2` under NO_NOTIFY zsh marks both prompt lines `+`; jfsh
  marks the first `-` (all three as on main).
- `kill %1` on a job that finished: zsh 0, jfsh 1; `wait %1 &` in a
  subshell: zsh says "can't manipulate jobs in subshell"; under NOTIFY a
  job that ends during a foreground command isn't reported at once, so
  `fg` and `disown` still find it; reading `$jobstates` or `$jobtexts`
  under NO_NOTIFY doesn't drop the done jobs as zsh's does (all as on
  main).
- `wait $p` for a job that is stopped: zsh returns 145 as it stops, jfsh
  137 after the kill; an interactive `wait` interrupted by ^C returns 130
  (zsh goes on waiting); `trap 'echo c; (sleep .05) &' CHLD` runs once
  (zsh again for each job the trap started); the TERM/CHLD race around
  `wait %1`; the token the `1<<(2)` parse error names (all as on main).
- `{fd}< <(…)` with no command, `{1fd}`, and a read-only `fd` say jfsh's
  words, not zsh's ("can't allocate file descriptor to readonly
  parameter").
- `[[ 1 -eq <(echo) ]]` adds a math error after "cannot be used here";
  `set -x; [[ =a = a ]]` doesn't show `'=a' = a` after the error;
  `[[ x = <(echo) ]]` under xtrace prints the error twice (zsh once).
- `echo a >>(x` says "expected target after `>'" (zsh "parse error near
  `>(x'"); `[[ a<b ]]` is a parse error (zsh compares; also on main);
  `cat <<<(echo q)` (zsh: the here-string `(echo q)`) is an error (also on
  main).

**Short compound forms**
- `if [[ … ]] { … }` / `if cond { … }` with `{ } else { } elif cond { }`.
- `while cond { … }`, `until cond { … }`, `for name (words) { … }`,
  `for ((;;)) { … }`, `select name (words) { … }`, `repeat N { … }`.
- `foreach name (words); body; end`.
- `for x in a b; cmd` (no `do … done`; single command after `;`).
- Redirections on a function definition (`f() { … } > log`) become part of
  the function body (M4 left item).
- `f() {}` parses as a function with an empty body (today it parses as "run
  the command `{}`"; M7 left item).
- `< <(cmd)` (process substitution as a redirection target) parses (M7 left
  item).
- `EF_NOFORK` for a `( … )` subshell that is already a forked pipeline stage
  (M4 left item).

**Regex**
- `[[ s =~ p ]]` under `REMATCH_PCRE`: compile `p` with PCRE2 (through
  `zsh/pcre` from M10); fall back to POSIX ERE without the option.
- `BASH_REMATCH` option: write `$BASH_REMATCH` array with full-match at
  index 0 (for ksh/bash emulations).
- `[[ -pcre-match ]]` and `[[ -regex-match ]]` conditions wired in from
  M10/M11.
- `[[ -n ]]` alone becomes an unknown condition (zsh's wording), not a
  string test (M5 left item).
- `test` / `[` accepts `<` and `>` (POSIX 2024) and `test -o option`
  (M5 left item).
- xtrace prints `[[ … ]]` and `(( … ))` commands (M5 left item).

**Tests**
- `tests/compound_test.cpp`: every short form under `zsh -f -c`.
- `tests/cond_test.cpp`: PCRE under feature flag; `BASH_REMATCH`.

### M15. Full completion system (compsys) [completion/*]

Replaces the hand-rolled context code (M9) with the full compsys framework.

**Phase 15a — done** (branch `jfsh-m15a-complete-core`): the zsh/complete
C-side substrate the compsys shell functions build on.  The engine keeps
its home in `src/editor/completion.cpp` (a `CompState` per run of a
completion function); the builtins are in `src/builtins/complete.cpp`.
- **Completion widgets**: `zle -C name builtin-widget function` makes a
  real completion widget (`complete-word`, `expand-or-complete[-prefix]`,
  `menu-complete`, `menu-expand-or-complete`, `reverse-menu-complete`,
  `list-choices`, `delete-char-or-list`, also with a leading `.`).  The
  function runs with the completion parameters bound, then its matches go
  through the editor's insertion, listing and menu code as that builtin
  widget's would; the menu goes round without calling the function again.
  `zle -l [-L]` lists them as zsh does; `$WIDGETSTYLE` is set, and
  `$BUFFER`, `$CURSOR`, … are read-only inside.  compdef'd functions (the
  M9 path) now run through the same code, so they get every parameter and
  option below.
- **Special parameters**, live and editable: `$words` (the whole command,
  words after the cursor too), `$CURRENT`, `$PREFIX`, `$SUFFIX` (the text
  after the cursor under COMPLETE_IN_WORD), `$IPREFIX`, `$ISUFFIX`,
  `$QIPREFIX`/`$QISUFFIX` (read-only); `$PREFIX` keeps backslashes and
  drops quote characters as zsh's does; `$fo`/`${fo` put `$`/`${` in
  `$IPREFIX`.  compadd matches against the current values and the line is
  rebuilt from them.  With `compstate[restore]=auto` every function
  called puts them back on return; `unset PREFIX` empties it.
- **`$compstate`**: `context` (command, redirect, value, array_value,
  subscript, condition, math, parameter, brace_parameter), `parameter`,
  `redirect` (the operator as typed), `quote`, `quoting`, `all_quotes`,
  `nmatches`, `unambiguous` (quoted as it goes into the line, after the
  open quote) and `unambiguous_cursor`, `exact`/`exact_string` (REC_EXACT,
  or `exact` set before the match is added), `ignored`,
  `list_lines`, `insert` and `list` initialised per widget and options
  (`automenu-unambiguous`, `automenu` on the press after a listing,
  `menu`, `unambiguous`; `ambiguous`, `autolist`, `list`, `packed`,
  `rows`) and honoured on return (`menu[:N]`, `automenu`, `unambiguous`,
  a number with or without a trailing space — negative inserts nothing, as
  in zsh 5.9 —, `all`, `tab`, `''`; `list`/`autolist`/`ambiguous`/`force`
  /`explanations`/`messages`, `''`), `old_list` (`yes`/`shown`, and
  `keep` reuses the last matches), `old_insert`, `list_max` (used as
  LISTMAX), `vared`, `to_end`, `last_prompt`, `pattern_insert`,
  `pattern_match`, `restore`, `insert_positions`,
  `unambiguous_positions`.  Read-only keys refuse assignment.  As in zsh,
  an error in a zle -N widget function throws the line away; in a
  completion function it drops the matches, and an expansion error
  (`${x?}`, also in `[[ ]]`) throws the line away too.  An error in a
  widget run with `zle name` stops the widgets that ran it.
  A user widget that leaves the line alone doesn't end menu completion
  or the run of presses automenu counts.
  `compstate[list]=list` (list-choices, `^D`) lists a single match too.
- **`compadd`** with every option but `-M` (phase 15b, below):
  zsh's seven fields `-i -P -p -s -S -I` (`-p`/`-s` quoted, a `-P`
  already on the line skipped when matching, a common hidden suffix
  inserted after the cursor), `-U`, `-Q`, `-W` (joined to the word as it
  is) with `-f` (directory slash, no space for a file that isn't there,
  LIST_TYPES markers), `-e` (AUTO_PARAM_SLASH), `-a`/`-k` with
  subscripts, `-d` (array or `(…)`), `-l`, `-n`, `-J`/`-V` groups with
  `-1`/`-2` (duplicates dropped as they are added, so `nmatches` and the
  status see them gone), `-o [match|nosort,…]` (a named group only), `-X`
  (prompt attributes left out, `%%`; `-x` in the same call wins) and `-x`
  in listings, `-F` (feeds `ignored`), `-O`/`-A`/`-D`, `-E` (one empty
  match per group, sorted as the empty string), `-C`, `-q`/`-r`/`-R`
  auto-removable suffixes (removed by the next key that matches, by
  builtin widgets that insert nothing, taken by backspace, left alone by
  user widgets; `-R`'s function gets the length).  Matching compares the
  match quoted for the word's quoting with `$PREFIX`/`$SUFFIX`; the
  unambiguous string is computed on the quoted matches (`a\` for `a b`
  and `a$c`), as zsh does.
- **Auto-removable space and slash** (all completion, the builtin
  completers too): the space after a unique match and (AUTO_REMOVE_SLASH)
  a directory's slash go when a blank, `;`, `&`, `|` (a `/` after the
  slash) is typed, or when a builtin widget runs that zsh doesn't mark
  ZLE_KEEPSUFFIX (accept-line, motion such as forward-word or
  beginning-of-line, case changes).  The ZLE_KEEPSUFFIX widgets keep it:
  those that insert after it (yank, quoted-insert, insert-last-word, the
  vi puts…), kill or delete (kill-line, delete-char, vi-delete…),
  copy-region-as-kill, redo and the select-* text objects, after which it
  is no longer removable; and set-mark-command, what-cursor-position,
  vi-set-mark, vi-set-buffer, the argument widgets, redisplay and
  clear-screen, after which it still is.  A per-widget `SuffixRule` in
  `Editor::widget_table()` says which, checked against zsh widget by
  widget, and module widgets carry the same rule (zsh/deltochar's
  delete-to-char and zap-to-char keep it).  A widget function that sets
  `$BUFFER`, `$CURSOR`, `$LBUFFER` or `$RBUFFER` makes it permanent
  (zsh's fixsuffix).  The `auto-suffix-remove` and `auto-suffix-retain`
  widgets are there.  As in zsh, `cd dir/<Enter>` runs `cd dir` and vared
  gets `foo`, not `foo `.
- **`compset`** `-p -P [n] -s -S [n] -n begin [end] -N beg [end] -q`
  with zsh's statuses and messages; `-q` takes one level of quoting off
  and splits the rest as shell words (nested `-q` grows `$QIPREFIX`,
  `all_quotes`, and sets `quote`/`quoting`); **`compquote [-p]`** for
  scalars and arrays in each quoting (`-p` leaves a leading `=` alone).
- `#` is now quoted anywhere in a completed word (`\~x\#`), as zsh does.
- The editor's pty rig moved to `tests/editor_rig.h`; 26 tests in
  `tests/completion_test.cpp`, checked against zsh 5.9 (774 tests pass).

**Phase 15b — done** (branch `jfsh-m15b-matchers-computil`): match
specifications, the completion condition codes and zsh/computil.
- **`compadd -M`** (`src/editor/compmatch.cpp`, a port of zsh's
  compmatch.c with parse_cmatcher, add_match_data's cline assembly and
  compresult.c's cut_cline/cline_str): `m:`, `M:`, `l:`, `L:`, `r:`, `R:`,
  `b:`, `B:`, `e:`, `E:` with one or two anchors (`l:a|w=t`, `l:a||c=t`,
  `r:w|a=t`, `r:c||a=t`), `*` and `**`, `?`, `[...]`/`[!...]` and `{...}`
  equivalence classes with ranges and `[:lower:]`-style classes, several
  matchers, several `-M` adding up, and `x:`; zsh's messages for bad
  specifications.  The canonical forms work as in zsh: `m:{a-z}={A-Z}`,
  `m:{a-zA-Z}={A-Za-z}`, `r:|[._-]=* r:|=*` (`c.s.u` gives `comp.s.unix`
  with the cursor after the `s`), `l:|=* r:|=*`, `r:|.=* r:|=*`.  Upper-case
  matchers put the line's characters in the match (`M:_=`: `f_o` →
  `f_oo`).  Matching goes through zsh's match_str, so `-p`/`-s` are
  matched as far as the line goes, a `-P` already typed is skipped when it
  is a prefix of the word or the word of it, and `-O`/`-A`/`-D`, `nmatches`
  and `exact_string` see the matcher's results (`-A` gets the string that
  goes in the line).
- **The unambiguous string** is built as zsh builds it, from every match's
  cline list joined as the match is added (with or without matchers, so
  `-p`, `-s`, `-P`, `-S`, `-i`, `-I`, `$IPREFIX`, `$QIPREFIX` … take part
  as in zsh): `$compstate[unambiguous]`, `unambiguous_cursor` and now
  `unambiguous_positions` are zsh's, the cursor goes where the matches
  differ even when the text doesn't change (`l:|=*`: `foo` with `xxfoo
  yyfoo` puts the cursor before `foo`), and an unambiguous string shorter
  than the word leaves the word alone unless the function changed
  `$PREFIX`/`$SUFFIX` or added with `-U` (zsh's lenchanged/hasunmatched).
- **Condition codes** `[[ -prefix [n] pat ]]`, `-suffix [n] pat`,
  `-after pat`, `-between pat pat` (zsh's do_comp_vars tests, the
  parameters left alone, the count evaluated as arithmetic); outside a completion function an error that ends
  the command line, the wrong number of arguments "unknown condition".
  The parser takes any `-name arg…` condition with several arguments
  (`WC_COND_MOD`), printed back by `which`; `-name -x word…` is a parse
  error, as in zsh.
- **zsh/computil** (`src/modules/computil.cpp`, loaded at startup like
  zsh/zutil, `zmodload zsh/computil` works): `comptags -i/-C/-T/-N/-R/-S/
  -A` (one set of tags per function level, `-X-` for the caller's),
  `comptry [-s] tags…` and `comptry -m 'pat[:label]…'` (patterns and
  `{a,b}`; as in zsh each argument's tags add to the ones before),
  `compdescribe -i/-I` with `-g` grouping of matches with the same
  description and `-g csl opts matches displays` handing out the runs
  `_describe` adds (`-l` lines, `-2V` columns, `-E` dummies with the
  explanation lines, hidden `-`/`--`, zsh's quirks included),
  `compvalues -i [-s sep] [-S sep] [-w] descr specs…` with `-D -C -V -s -S
  -d -L -v` (moving the values before the cursor into `$IPREFIX` as zsh
  does), `compfiles -p/-p-/-P` (the glob patterns `_path_files` uses,
  `accept-exact`, the special dirs, fake files and matchers turned into
  character classes), `compfiles -i` and `-r`, and `compgroups`.
- 17 tests in `tests/computil_test.cpp` (814 pass), every expected value
  checked against zsh 5.9; 239 zsh probe cases (matchers, conditions, each
  computil builtin) give the same results but for the `f:compadd:` vs
  `jfsh: compadd:` message prefix and a hash's key order, and the 15a
  probe corpus (238 cases run on zsh, this branch and main) gives the
  same results as main.

**Left after 15b**
- Brace expansion in the word (`{a,b}`) isn't handled by matching,
  as in jfsh before.  Matchers compare bytes; zsh's patterns compare
  multibyte characters.  `fignore`-style alternates (`-F`) don't feed the
  unambiguous string when there are no other matches (zsh's fainfo).
- `[[ -after … ]]` and `[[ -between … ]]` outside a completion function
  report the error; zsh 5.9 crashes there.
- Already so on main, found probing: `list-choices` (`^D`) followed by a
  completion widget starts menu completion in jfsh (zsh doesn't); an
  external command run from a completion widget function (`touch x`) kills
  jfsh.  (Tab on an empty line and `echo a[b*`'s subscript were fixed in
  the M15 review.)
- Also so on main (found reviewing 15b): `[[ -prefix ]]` or `[[ -foo ]]`
  alone (one `-NAME` word longer than two characters) is a non-empty
  string test in zsh (status 0), "unknown condition" with status 2 in
  jfsh.  Under REC_EXACT `$compstate[exact]` starts as `accept` in zsh
  even with no matches; jfsh leaves it empty until an exact match is
  added.  Matches are sorted by byte value,
  zsh sorts by the locale's collation (en_US.UTF-8: zsh lists `fax foo
  Foo`, jfsh `Foo fax foo`; fixed in 15c).  Without a completion function, with
  COMPLETE_IN_WORD and the cursor inside the word, `ls abfile` gave `ls
  abfile file` where zsh gives `ls abfile ` (fixed in the M15 review,
  round 3, for a single match).

**Left after 15a**
- `-o numeric`/`reverse` are accepted and, as in zsh 5.9 here, change
  nothing.  (The shared column grid for several groups, and pipelines or
  subshells in widget functions, were fixed in 15c.)
- When an auto-removable suffix becomes permanent (a widget function sets
  `$BUFFER`…, a ZLE_KEEPSUFFIX widget, auto-suffix-retain) jfsh forgets
  its `compadd -R` function; zsh keeps it and calls it once with length 0
  at the next removal (`rf:0:echo foo1/` in zsh, no call in jfsh; the
  buffers are the same).
- Module widgets (zsh/deltochar's delete-to-char, zap-to-char) aren't
  listed by an interactive `zle -la` while the module is loaded (zsh lists
  them; `$widgets` has them), and their `.name` forms do nothing:
  `bindkey '^Xq' .delete-to-char`, `echo dduni<Tab>^Xqe|` gives zsh
  `echo dduniq1/|`, jfsh `echo dduniq1/e|`.  Already so on main.
- `zle name` returns 1 when the widget fails where zsh returns the widget
  function's status: `w2(){ return 3 }; w(){ zle w2; BUFFER=after-$? }`
  gives `after-3` in zsh, `after-1` in jfsh.
- zsh's ZLE_MENUCMP widgets that don't complete (redisplay, clear-screen,
  digit-argument) don't end menu completion or the automenu run; jfsh's
  do (already so on main).  `echo mm<Tab><Tab>^L<Tab>` with mm1/ mm2/
  mm3/ gives zsh `echo mm2/`, jfsh `echo mm1/`; with `ESC 2` for `^L`
  zsh gives `mm3/`; listing, redisplay, Tab gives zsh `mm1/`, jfsh `mm`.
- Errors the executor doesn't treat as ending the command line, so they
  don't end a widget function (or throw the line away) as in zsh: a
  failed expansion in `for i in ${x?}`, `case ${x?} in …` and
  `local y=${x?}`, and `unset` of a read-only parameter.  zsh: `zsh -f -c
  'for i in ${xx?}; do :; done; echo after'` reports the error with rc 1;
  jfsh prints `after`, rc 0 (likewise `case`, `f(){ local y=${xx?}; echo
  after }; f`, `typeset -r ro=1; f(){ unset ro; echo after }; f`).
- `print` without `-r` keeps the backslash of an unknown escape (`\ `,
  `\'`, `\]`); zsh drops it.  Found comparing completion probes.

**Phase 15c — done** (branch `jfsh-m15c-compsys`): zsh's own completion
system runs on jfsh.  The planned `src/completion/compsys.cpp` is
superseded: compsys is zsh's shell-function library, run as is.
- **Shipped library**: `share/jfsh/functions/` holds zsh 5.9's function
  library unchanged (1203 files) and its `LICENCE`.  It is installed to
  `JFSH_FUNCTIONS_DIR` (CMake cache, default `share/jfsh/functions`).  The
  default `$fpath` is the site-functions directory, then the library; it
  falls back to the source tree's copy when the install directory is
  missing.  `autoload -Uz compinit; compinit` works with no setup.
  `docs/completion-compat.md` lists what is verified and what is known to
  differ.
- **compinit** is the library's function, and the `compinit` builtin
  stub is removed:
  - the dump (`-d`, and `-D` to skip it) is identical to zsh's;
  - compaudit's insecure-directory check runs;
  - it defines `compdef`, `_comps` and `_patcomps`, and binds the
    completion widgets to `_main_complete`.

  Before compinit, the M9 builtins `compdef`/`_files`/`_directories` still
  work; afterwards the functions win, because functions are looked up
  before builtins.
- **`comparguments`** (`src/modules/computil.cpp`) is a port of zsh's
  computil.c parser for `_arguments`.  It takes `-i -D -O -L -s -M -a -W -n`
  and keeps zsh's cache of eight parsed definitions.  All of `_arguments`
  works through it: options and descriptions, `--long=` values,
  exclusion lists, `*::rest` arguments, `->state` and `{code}` actions,
  `-s` clustering, `-A`, `-S`, `-C`.
- **Shell gaps** fixed in the general shell, each matching zsh 5.9:
  - typeset and parameters:
    - `typeset -H` / `-h` / `-T` (tied scalar and array, `PATH`/`path` and
      the other tied specials), `+f` / `+m`
    - specials stay special when made local, and give their value back
      (`local OPTIND`)
    - positional assignment (`2=x`), `argv`, and `a[i,j]=(…)` ranges
  - specials:
    - `$funcstack`, `$functrace`, `$signals`
    - `$UID`, `$EUID`, `$GID`, `$EGID`, `$USERNAME`
    - `$LOGNAME` set and exported when the environment has none
    - `$ZSH_VERSION` 5.9, `$HOST`, `$OSTYPE` and the rest
  - zsh/parameter:
    - `$commands` with every command on the path
    - `$functions` showing autoload stubs
    - `$parameters` with zsh's type names and the specials
    - `$userdirs`, `$usergroups`, `$nameddirs`
    - autoloadable module builtins listed in `$builtins`
  - builtins:
    - `getopts`
    - `emulate -o`
    - `set -A` / `set -`
    - `enable` / `disable [-f]`, `unfunction`
    - `read -k` / `-q` from the terminal
  - zsh/zutil and computil helpers:
    - zstyle rewritten with zsh's pattern weights, `-e`,
      `-L -g -d -s -b -a -t -T -m`
    - zparseopts and zformat (`-f` ternaries and padding, `-a`) ported
    - `sort` and the match order use the locale's collation (zsh's
      eltpcmp)
  - patterns and globbing:
    - the pattern matcher rewritten with globbing flags
      (`#i #l #I #b #B #m #M #s #e #aN #cN,M`), approximate matching and
      backreferences (`$match` `$mbegin` `$mend` `$MATCH`)
    - top-level `a|b`
    - the full set of glob qualifiers: types, modes, owners, sizes,
      times, `e:`/`+func`, sorting, `[n,m]`, `,` alternatives, `(#q)`,
      modifiers
  - parameter expansion:
    - unbraced `$+x`, `$^x`, `$x:h` / `$0:t`
    - the flags `~ b S B E N R I A AA m X g Z 0 q+ qqq qqqq -`
    - `(k)`/`(kv)` with `(r)`/`(R)`
    - `::=`, `:|`, `:*`, `(P)` with a subscript
    - nested and split quoting fixes
    - in `"${…}"` a `{` doesn't pair, `\}` is `}` and `'` is plain
  - arithmetic: flagged subscripts (`(( words[(I)-x] ))`)
  - parser and lexer:
    - `{fd}>file` redirections
    - case patterns:
      - `case w; in`, `(w)` subjects, `<n-m>` and `(…)` groups in
        patterns
      - empty alternatives (`|a)`)
      - a body starting with `(`
    - `then;` / `do;`, `foreach … do`/`{ }`, and empty commands
      (`a; ; b`, a line of `;`)
    - `(((`, which is a subshell holding `((`, as zsh's cmd_or_math
      decides
    - anonymous `function {}` / `() {}` taking `=(…)` arguments
    - `{echo hi}`
    - `(a|b)` / `(#i)` group words after the command word
    - `[[ n -gt ((x+4)) ]]`
    - comments inside `name=(…)` and `$(…)`
  - redirections: `>&p` with no coprocess gives zsh's error instead of
    creating a file `p`.
  - an interactive jfsh hands the terminal and its process group back on
    exit, as zsh's release_pgrp does.  Already broken on main: a
    `make test` run from a terminal was stopped by SIGTTIN once a test's
    `jfsh -i` exited (`Binary.InteractiveShellGivesTheTerminalBack`).
  - widgets:
    - pipelines, subshells and `exec </dev/null` work in widget and
      completion functions (stdin, stdout and stderr are kept, and the
      terminal goes back to raw mode)
    - listings use zsh's calclist layout (a shared column grid, packed
      columns, rows-first) and stay below the prompt when they fit
- **Verification**: about 90 end-to-end pty cases give the same line,
  cursor and screen as `zsh -f` after `compinit -D -u` (the list is in
  `docs/completion-compat.md`).
- **Tests**: 70 new, every expected value taken from zsh 5.9; 916 tests
  pass.
  - `tests/compsys_test.cpp` (new): `Compinit.*` and `Compsys.*` cover
    compinit, compdef, the dump, compaudit, `_arguments` dispatch, states
    and code, exclusions and clustering, `_describe`, `_values`,
    compstate, `_approximate`, and format with group-name.
  - `Builtins15c`, `Subst15c`, `Compound15c` and `Exec15c` cover the shell
    gaps.
  - The old `a ; ;` parse-error test now expects zsh's behaviour: it is
    an empty command.
- **Review round 1 fixes**:
  - files: compadd -f looks a file up as `-W dir` (or `./`) plus the word,
    not with the `-p` prefix too, so files under a subdirectory get their
    space and `/` (`ls dir/Mak<Tab>`, `cd dir/<Tab>` listing `other/`).
  - patterns: `*`, `#`, `##` and `(#cN,M)` are greedy, so `(#b)`/`(#m)`
    captures are zsh's.  `~` and `^` work inside groups, `~` binds tighter
    than `|` at the top level (`b~b|a`), a `~` with nothing after it is a
    plain `~`, and `${x//pat/r}` tries no empty match at the end.  An
    unclosed `(` or `[` is a bad pattern.  A word that is all one group
    with no `|` or `~` is qualifiers (`(a1)` finds nothing).  `*(T)`
    marks plain files with a blank.
  - completion: matches found by matching the line as a pattern (as
    `_approximate` does) go in by menu completion while
    `compstate[pattern_insert]` is `menu`, so several corrections cycle.
  - expansion: a split in double quotes keeps one empty word for an empty
    value, merges runs of separators and keeps empty fields at the ends
    (`"${(s:,:)x}"`, `(f)`, `(z)`).  `{1..$#a}` is a range, since brace
    expansion comes after parameter expansion.  `${(tP)${…}}` and
    `${(P)${…}}` indirect through a nested subject.  `:s/l/r/` takes `l`
    as text unless HIST_SUBST_PATTERN is set.
  - parser and lexer: `!(…)` after the command word is one word, `(a|b)`
    starts a word in `for … in` and in `a=( … )`, and `{echo}` runs echo.
  - typeset: `typeset +m pat` and `typeset +i` (and the other `+`
    options) list names only.
  - install: `JFSH_FUNCTIONS_DIR` stays relative in the install rule, so
    `cmake --install … --prefix X` installs the library under X.
- **Review round 2 fixes**:
  - `(#s)` and `(#e)` anchor to the whole value in substitutions: the
    matcher takes a window of the string
    (`CompiledPattern::matches(text, b, e)`, `match_prefix(text, b, …)`),
    so `${x//(#s)a/q}`, `${x/a(#e)/q}`, `${x%(#s)b}` and (S) are zsh's.
    `${x//pat/r}` tries the end of the string when nothing else matched
    (`${x//(#e)/Z}` is `abcZ`, `${x//a#/q}` on `aaab` still `qqb`).
  - compadd -f with a hidden `-s` suffix adds no `/` or space of its own,
    so `_approximate` correcting a directory (`ls rvt/abx<Tab>`) gives
    `mvd/abx` as zsh does.
  - a word ending in `~` is no pattern (`rm foo.c~`); `(~a)` in a group is
    "nothing but a"; `${x:&}` with no `:s` before it leaves the value.
  - matching speed: runs of plain characters are matched in a loop, and a
    `*` before a plain character tries only where that character is, so
    `[[ a…b = *a*a*a*a*a*a*c ]]` (55 a's) takes 0.7 s (zsh 1.3 s; it was
    6.5 s).
  - `Exec.BackgroundPipelineBangIsTheLastStage` (from M2) raced `ps`
    against the stage's exec; it now waits 0.3 s first.
- **Review round 3 fixes**:
  - a scalar's `(r)`/`(i)`/`(I)` subscript matches each tail on its own,
    as zsh's getarg, so `(#s)` there is where the tail starts.
  - `${x//pat/r}` tries the empty match at the end unless the step that
    got there was a match (`${x//(b|(#e))/Z}` on `abcd` is `aZcdZ`,
    `${x//a#/q}` on `aaab` still `qqb`); replace() and replace_each() are
    one loop, `substitute()`, with a replacement callback.
  - `~` alone never makes a word a pattern (`echo x~y foo.c~y`), while
    `*.c~foo*` and `foo.c~f*` still exclude.
  - `#` and `%` anchor after `//` too: `${y//#/Z}` is `Zabc`.
  - the structs added or rewritten in 15c put methods before data
    (FuncFrame, EmptyWord, PopState, Matcher, PatternParser and the test
    helpers); `param_value`'s unused `inner` parameter is gone.

**Left after 15c**
- Phase 15d:
  - menu selection (`zsh/complist`): the `menu-select` widget, the
    `menuselect` keymap, `$MENUSELECT`, `LIST_COLORS` and the
    `list-colors` style;
  - `hash -d` / `~name` named directories in completion (`$nameddirs`
    is empty), and `_cdpath`.
- The M20 compat corpus: run the function-library tests zsh ships.
- Library files that do not parse yet: `_growisofs` and `compinstall`.
- `zmodload` completion offers only module aliases: jfsh's modules are
  built in, so there is no `$module_path` with module files.
- (Coprocesses, `coproc` and `>&p`, came in M19a.)
- Parameters zsh always defines that jfsh leaves unset in `-c` mode:
  `IFS`, `PS1`…`PS4`, `PROMPT*`, `LINES`/`COLUMNS`, `HISTSIZE`/`SAVEHIST`,
  `WORDCHARS`, `TTY`, `ZSH_SUBSHELL`, `histchars`, `MAILCHECK`, `FUNCNEST`,
  `TIMEFMT`, `KEYTIMEOUT`, `LISTMAX`, `ZSH_ARGZERO`, `module_path`, …
- Patterns: `${a:#a|b}` alternates in jfsh; in zsh it does not.  An
  unclosed group's word runs past `;` (`echo a (b; echo c` says "bad
  pattern: (b; echo c"; zsh "bad pattern: (b").  KSH_GLOB's `@(…)`,
  `+(…)`, `?(…)`, `!(…)` aren't there.  The error for `(#q)` without
  EXTENDED_GLOB is "no matches found", where zsh says "unknown file
  attribute".  Also so on main:
  - matching goes byte by byte on UTF-8: with `x='é日本x'`, `${x//?/Q}`
    gives 9 Qs (zsh 4) and `${#x}` is 9 (zsh 4); `[[ $x = ?日本? ]]`
    fails, `echo ?.txt` doesn't find `é.txt`, and `${x//[é]/E}` on
    `aé日本é` gives `aEE日本EE` (zsh `aE日本E`).
  - a match takes the longest length, not zsh's first alternative that
    succeeds: `x=abc; ${x//(|c)/Z}` gives zsh `ZaZbZc`, jfsh `ZaZbZ`.
  - `^` in the middle of a pattern isn't supported: `[[ a.h = *.^c ]]`,
    `${x/a^b/Z}`.
- `$parameters[HOME]` and the other parameters zsh makes special without
  jfsh having a special for them say `scalar-export` where zsh says
  `scalar-export-special`.  `exec {fd}>…` gives fd 12 where zsh gives
  11: jfsh's signal self-pipe holds 10 and 11.  `"${(o)a}"` sorts before
  joining (zsh leaves the order), `${=x:-a b}` doesn't split the
  operand, and `"${x:-$a[@]}"` doesn't give separate words.
- `(q)` of an array inside double quotes; `Z:c:` comment handling;
  `{a,b}` at command position; `$functrace` values are approximate;
  `$LINENO` inside `local`; `typeset -p` for tied pairs;
  `disable -p/-a/-r`.
- xtrace output differs in places (the order of assignments, how
  `case`/`for` are traced).
- Speed: `ls -<Tab>` takes about 0.14 s, zsh 0.02 s.  Nested repeats
  that fail are exponential: `[[ a…ab = (a#)#c ]]` (30 a's) doesn't
  finish in 5 s; zsh answers at once.
- Glob sorting: ties on the sort key are ordered by name; zsh's qsort
  order is unstable.
- `exec cmd` from an interactive shell doesn't hand the terminal's process
  group back first (zsh's release_pgrp runs there too); only exiting does.
- Ctrl-C on a typed line: zsh's screen leaves a bare prompt row where jfsh
  keeps `> echo foo` (seen in the pty probes, with or without completion).

**Review fixes** (branch `jfsh-m15-review`), against zsh 5.9: the review's
corpora (in the review harness: `c/*.txt`, 369 probes of the 15c shell
gaps, each run with `zsh -f`, main's jfsh and the branch's, as a -c string
and as a script file; `pc/*.txt`, 1023 interactive cases typed into `zsh -f`,
main and the branch on an 80x24 pty, most after `compinit -D -u`, comparing
the line, the cursor, the screen and what the functions logged) and the
M13 and M14 review corpora (no regressions).  What M15 claimed is now as zsh
has it, with these fixes:
- **The completion word** (`build_context`, zsh's get_comp_string): a `(` in
  a word is the word's (`ls *(` completes glob qualifiers instead of
  listing every command; `f() {` ends a function's name); a `[` not closed
  before the cursor outside quotes is a subscript (`$a[`, `${a[`,
  `$x[a][`, `[[ $a[`, `(( a[`, with zsh's parameter), `$[` is math, and
  `$((` starts the word after the `((` (` fo`), all only when the cursor
  ends the word (zsh's addx; inside a word an assignment's value is a
  subscript from the start of the line, as zsh's zlemetacs_qsub of 0 makes
  it); typeset, local, export, readonly, declare, integer and float take
  `name=value` (value context, the arguments as `$words`) and `name=(…`
  (array_value, the name a word); after other assignments `$words` are
  they (`x=1 y=2 z=fo`); `&>`, `&>>` and `>!` are redirections, named as
  zsh's tokstrings (`>>&`, `>|`); `$( … )` and `` `…` `` in double quotes
  are command lines of their own.
- **Parameter names** are found by a port of zsh's check_param: `$=`,
  `$^`, `$~`, `$#`, `$+`, `${(flags)` go to `$IPREFIX`, the rest of the word
  to `$ISUFFIX`, `$x:mod` is parameter context, `$$` and `${x[1]` are not,
  and in double quotes the quote isn't reported.  `compadd -e` matches
  there get zsh's suffix (do_single, partest): `}` in braces, then a slash
  for a directory (AUTO_PARAM_SLASH) or a space; AUTO_PARAM_KEYS removes it
  for `:[` (and `#%?-+=` in braces).  The builtin completer does the same
  (`echo $HOM` gives `$HOME/`).
- **expand-or-complete expands first** (zsh's docomplete with
  COMP_EXPAND_COMPLETE and doexpansion): a word with a wildcard
  (cmphaswilds, not under GLOB_COMPLETE), a parameter named up to the
  cursor that is the only one so starting (checkparams), a `${…}` closed
  at the cursor, `$(…)` or `` `…` `` is replaced by its expansion
  (NULL_GLOB, no messages), quoted, a space after each when there are
  several; the word is completed when nothing expands.  So Tab now runs
  the command of a `$(…)` or `` `…` `` in the word, as zsh's does (main
  never ran it).
- **Errors in widget functions**: a message while a line is edited goes
  below it, the line drawn again after it (zsh's zwarning calling
  trashzle; `set_warn_trash`); in a completion function only `${x?}`
  (ERRFLAG_HARD) throws the line away, other errors just drop the matches
  (a `${x?}` from before doesn't count).  The editor's raw mode keeps
  OPOST and ONLCR, as zsh's zsetterm, so what widgets print starts at the
  left edge (comptest's `\r\n`).
- **compstate and compadd**: `insert_positions` (the unambiguous positions
  from the word's start); `exact_string` skips a `-P` prefix on the line;
  matches are sorted by zsh's matchcmp (display strings first, `-l` ones
  first among them), so menus start where listings do (`kill -` gives
  `-l`); listings show matches quoted (`\=`, `sp\ ace/`), and compadd -f
  finds a quoted name's file type (zsh's ztat); `-C` lists its match as a
  line of the others (bld_all_str) and counts in `list_lines`; `-d '(…)'`
  is split as zsh's get_user_var (backslashes, commas); menu completion
  closes an open quote after the match (zsh's autoq); Tab with only blanks
  before it gives `tab …` in `$compstate[insert]` and inserts a tab when it
  stays (`insert-tab`); `compquote` needs a name; `[[ -prefix "2-1" x ]]`
  evaluates its count unquoted; `compvalues -s` with no separator is empty,
  not a NUL (_tar's `-A` had a NUL after it).
- **Shell gaps the library reached**: `${(P)opts[-r]::=v}` assigns to the
  parameter the value names, with the subscript in that name, so
  `_pick_variant` works (rm, find, env, make, chmod, man… listed nothing
  and printed an error); `local -A +h commands` keeps a module's special
  (_command_names, so `sudo ech` completes); `${x:##pat}` is `${x:#pat}`
  (zsh's SUB_LONG; `zsh -<Tab>`'s "bad pattern"); `functions -M` with no
  names lists nothing (_user_math_func in `$((`); `${(k)a[(r)pat]}` is
  the index, and an outer `(k)` reads the association an inner `(P)` names
  (`${(k)${(P)n}}`, _subscript: `echo ${options[aut<Tab>` completes);
  `$signals` is a plain array; typeset -T's checks of tied
  pairs (`typeset -T path PATH`, `PATH x`, an already tied scalar,
  `typeset +T`); the builtin completer's listing is quoted and sorted as
  zsh's.
- **Comments**: a `#` starts a comment in sourced files, eval and -c
  strings of an interactive shell too (zsh: `!interact || unset(SHINSTDIN)
  || strin`); only the lines the shell reads as its commands need
  INTERACTIVE_COMMENTS.  compinit reading an existing dump failed on its
  `#files:` line in an interactive jfsh.
- Tests: `CompletionM15Review.*` (16) in `tests/completion_test.cpp`,
  `CompsysM15Review.*` (10) in `tests/compsys_test.cpp`,
  `SubstM15Review.*` (6) and `TypesetM15Review.*` (1) in
  `tests/subst_test.cpp`, `InteractiveM15Review.*` (3) in
  `tests/interactive_test.cpp`; `CompletionWidget.CompstateContext`'s
  `"$fo` case now expects zsh's empty quote, and
  `Exec.InteractiveCommentsNeedTheOption` tells the shell's own input from
  other text.

Round 2 (after the first review): Tab in a `$( … )`, `` `…` ``,
`<( … )`, `>( … )` or `=( … )` not closed before the cursor expands only
the word in there (zsh's get_comp_string), so it runs nothing; a
backquote ends a word.  `=(` at a word's start opens a command line, as
`<(` does (`diff =(ec<Tab>`).  The one-character specials `$?`, `$!`,
`$$`, `$#`, `$*`, `$@` are found for expansion (zsh's checkparams), and
`$-` is no parameter name (zsh's lexer
makes that `-` a Dash token).  The shell's own messages are silenced while
Tab expands (zsh's noerrs, `set_warn_silent`), not fd 2, so a command in
`$( … )` still writes its errors.  A parameter's suffix is worked out only
for the match going into the line (do_single), and with a `"` before the
`$` no slash is added (under compinit; the builtin completer in round 3); a listing quotes a leading `=` after a `-p` prefix
too (`chmod u<Tab>`); `typeset -T x y; typeset -T y z` says "already tied
as non-scalar".  An interactive shell on a terminal that gives no size
sets `$COLUMNS` 80 and `$LINES` 24, as zsh's adjustcolumns (_describe's
grouping read an empty `$COLUMNS`).  `word_tokens` now serves
check_param, the subscript test and the expansion test (the expansion's
word bounds still had scanners of their own until round 3); packing of
CompCandidate, CompState and CompAddSpec; the enum in try_expand is an enum
class.  New tests: `CompletionM15Review.ExpansionInsideOpenSubstitutions`,
`CompsysM15Review.ProcessSubstitutionCompletesCommands`, and
`CompsysM15Review.PickVariantCommands` checks zsh's rows.

Round 3: the word expand-or-complete expands is the one build_context
finds (zsh's get_comp_string); its own scanners are gone, so a
reserved-word `{` (`f() { echo $x<Tab>`, `{ ls *.c<Tab>`) is no longer
taken into the word and escaped.  In build_context each `$( … )`,
`<( … )`, `>( … )`, `=( … )` and `` `…` `` keeps the outer command's state
(words, arguments, command position, quoting, `${` and `(` depth) and puts
it back at its end, where the word it is in goes on, as zsh's lexer
reads it: `echo $(echo q) fo<Tab>` and `cat <(ls) a.<Tab>` complete
arguments (words `echo,$(echo q),fo`, `cat,<(ls),a.`), and a `$(` in a
`${ … }` (`echo ${(f)"$(ech<Tab>`) completes a command.  `$'…'` takes
backslash escapes there.  The builtin completer's `"${name`/`"$name`
gets no directory's slash (`param_text_before`), and with
COMPLETE_IN_WORD it matches prefix*suffix and a single match replaces the
whole word (zsh's builtin completion: `ls ab|file` gives `ls abfile `,
`ec|xx` in a `"$(` leaves the line).  `$COLUMNS`/`$LINES` get their 80/24
defaults only with a terminal (`env -i jfsh -f -i -c … </dev/null` sets
none).  New tests: `CompletionM15Review.ClosedSubstitutionsAreWords`,
`${(f)"$(ech` in `RedirectionsAndSubstitutionsInQuotes`, `f() { echo
$x`, `{ echo $(…)` and `{ ls *.c` in the expansion tests, the builtin
`"${D` in `ParameterNameSuffixes`.

Round 4: in arithmetic without a completion function expand-or-complete
expands nothing (zsh's get_comp_string takes just the name at the cursor
for IN_MATH, so docomplete finds no `$`): `x=5; echo $((1+$x<Tab>` gives
`$x `, and `echo $((1+$(cmd)<Tab>` runs no command; the builtin completer
completes there the parameters that aren't exported (compctl's
CC_PARAMS: `$((1+LIN` gives `LINE`, `HOM` nothing).  A subscript that
isn't an association's is the same (`echo $a[zz<Tab>` gives `$a[zzv `,
`echo $a[<Tab>` lists names), and a `$( … )` opened in arithmetic holds
commands (`echo $(( $(ech<Tab>`).  Under compinit the expansion stays, as
in zsh.  COMPLETE_IN_WORD's single match keeps the
word's closing quote (`ls 'sp a|ce'` gives `'sp ace/'`).  The frames take
the outer command's state by move; `InDir` moved to `tests/shell_fixture.h`
and serves the test that `cd`s.  New tests:
`CompletionM15Review.ArithmeticCompletesNames`,
`CompletionM15Review.CompleteInWordMatchesTheRest`.

Round 5: an unbraced `$name[` (or `$@[`, `$#name[`) whose `[` is never
closed is an "invalid subscript" error, as zsh's getindex has it (it
was `$name` then the text `[…`), and expand-or-complete leaves a word
with an unclosed `$name[`, `$[` or `$((` alone: `echo "$a[1<Tab>` and
`echo "$[1+$x<Tab>` no longer put a mangled expansion in.  A `$name`
at the cursor in a subscript or arithmetic is completed as a parameter
(zsh tests ispar before IN_MATH): context `parameter`/`brace_parameter`,
`$IPREFIX` the text before the name, the words the command's (`echo
$a[$x` gives words `echo,$a[$x`, `(( y = $x` the text in the
parentheses).  The arithmetic test finds the last unquoted `((` or
`$((` (a `"$((` too) and follows its parentheses: `echo "((" fil` and
`((ls) ; ls fil` complete files; a `((` after `;`, `&`, `|`, `(` or a
newline whose `)` comes back to one level is a subshell's, as zsh's
lexer falls back (round 6 extends this to every command position).
Without a function the name in arithmetic is the one around the cursor:
with COMPLETE_IN_WORD the rest of it ends the match (`$((xy|b))` gives
`$((xyab ))`), and without it the name's end is where completion runs
(`$((xyz|+1))` gives `$((xyzzy +1))`).  `names_only` serves the
builtin completer, try_expand and do_complete.  New tests:
`CompletionM15Review.QuotedParenthesesAreNoArithmetic`, the `"$a[1`,
`"$[1+$x`, mid-word and COMPLETE_IN_WORD cases in
`ArithmeticCompletesNames`, the parameter contexts in
`RedirectionsAndSubstitutionsInQuotes`.

Round 6: the arithmetic test reads from the left and takes the first
`((` still open at the cursor (`(((ls) ; ls fil` and `echo $(((ls) ;
ls fil` stay arithmetic, as in zsh).  The subshell fallback holds for a
`((` wherever a command starts (zsh's cmd_or_math where incmdpos):
build_context records each `(` it opens in command position, after a
keyword, `{`, `!`, `time`, a backquote, `f()` or `repeat N` too (round 7
narrows which `((` are arithmetic at all), and a `$((` inside arithmetic
is arithmetic (`echo $(( $(( xyz`).  With a completion function the word
expand-or-complete expands in arithmetic or a subscript starts after the
`((` or `[` (zsh's get_comp_string): under compinit `echo $a[$x<Tab>`
gives `$a[5`.  When the scan back finds no `[` or `((` the word stays
as it is (it ran to the line's start and dropped a character), except
for an assignment's value with the cursor inside it, where zsh does run
to the line's start.  New test `SubstM15Review.UnclosedUnbracedSubscript`
(round 5's "invalid subscript": `$a[`, `"$a["`, `$@[`, `$#a[`, `$=a[`,
`"x$?[1"`, a here-document line, and `$a[1]x[`, `$x:h[`, `${x}\[`, and
KSH_ARRAYS's `"$a["` that stay text); the command positions and the
nested `(((` in `QuotedParenthesesAreNoArithmetic`.

Round 7: a `((` is arithmetic only where zsh's lexer makes it so: a
`$((` (or `"$((`), a `((` right after `for`, or one where a command
starts (cmd_or_math, only where incmdpos holds; the subshell fallback
stays).  Any other `((` is a word's text: `echo ((ls) ; ls fil`, `ls
x((ls)`, `[[ ((ls)`, `f () ((ls)`, `function f ((ls)`, `case x in (a)
((ls)` complete files as in zsh, and a case pattern's `((` is no
arithmetic (zsh's incasepat).  Arithmetic is looked for only after the
last command substitution still open (`echo $(( $( ((x + fi` is the
inner `((`'s).  Blanks in a word's `( … )` or a `${ … }` are the word's,
as zsh's lexer reads them (`echo ((x + fi`, `case x in ((a) ls fil`
and `echo ${x:-((ls) ; ls fil` complete nothing, as in zsh), and in a
`[[ … ]]` a `(` or `)` between words is a token of its own (`[[ ( -n
fo` is a condition).  The new rows are in
`QuotedParenthesesAreNoArithmetic`, with `for ((i=0; i<fiz`, and the
`[[ (` context in `RedirectionsAndSubstitutionsInQuotes`.

Round 8: `()` anywhere is a function's definition (zsh's INOUTPAR): `f
() ech`, `function f() ech`, `function f () ech` complete commands again
(round 7 had lost `f ()` with the blank), and `f () ((x + fi` is
cmd_or_math.  Command position for a `(` is now the lexer's (incmdpos):
after a separator, a reserved word or `()`, not after a `)` (OUTPAR: a
case pattern's) nor after a precommand such as `sudo`; a `(` there is
a word's, so `case x in a) ((x + fi` and `sudo ((x + fi` complete
nothing, as in zsh; an assignment before the command keeps it (`y=1
((x + fi` is arithmetic).  An array's element and a redirection's
target are words with their `( … )` (`y=((x + fi` is array_value, `ls >
((x + fi` a redirection's word).  The `((` lookups use binary_search.  The rig's
`type_until` waits for late output (the `$(( $(zzq` row).  New rows in
`QuotedParenthesesAreNoArithmetic`: the `()` forms, `$(( $( ((ls) ; ls
fil` and `$(( $( ((x + fiz`, `case x in ((a+fi`, `function f ((x + fi`,
`case x in ((a) fil` and the case arms.

Round 9: `name+=( … )` (and `name[sub]+=(`) is an array assignment
again (round 7 had joined its `(` to the word): `path+=( /us<Tab>`
completes `/usr/`, `$compstate[parameter]` is `a+` as in zsh.  The
lexer's command position for a `(` follows zsh's incmdpos more closely:
a redirection's target and a closing `fi`, `done`, `esac` or `}` leave
it as it was, and an array assignment's `)` sets it (`> out ((x + fi`,
`y=(a) ((x + fi`, `if …; fi ((x + fi` are arithmetic, as in zsh), a
`]]` sets it and a reserved word keeps it (`if [[ a ]] then ((x + fi`);
a `[[`'s `(` tokens end at its `]]`; after
a typeset's array a command comes (`local a=(x) zzq` completes
`zzqfunc`).  New rows in `QuotedParenthesesAreNoArithmetic` (those, and
`sudo`/`noglob ((x + fi`) and the `a=( x (y) fil`, `a+=( x (y) fil`
contexts.

Round 10: an array assignment's name may be digits or empty, as zsh's
ENVARRAY takes (`1=(x) zzq`, `+=( fil`, `[1]+=( dd/s`), and a scalar
append is an assignment (`a+=x zzq` completes a command).  Only an
unquoted `]]` closing an open `[[` sets the lexer's command position
(`echo ]] ((x + fi` stays a word's; round 11 tracks the open `[[`
itself).  New rows in
`QuotedParenthesesAreNoArithmetic`: `[[ a ]] `, `if [[ a ]] then `,
`a=(x) > out ` before `((x + fiz`, the two `]]` words, `a+=( fil`,
`1=(x) zzq`, `+=( fil` and `a+=x zzq`.

Round 11: one recognizer, `assignment_eq`, reads an assignment word as
zsh's lexer does (ENVSTRING and ENVARRAY: a name that is an identifier,
digits or none, a subscript, `+`, `=`; a bare `=word` is `=cmd`'s) on
the text as typed; it serves
the lexer's command position, the array test and the value context, so
a quoted `'a'+=x` is no assignment, `a[1]=x zzq`, `1=x zzq` and `+=x
zzq` complete commands, `12a=(x)` is no array, and `name+=value` and
`name[sub]+=value` are value contexts (`a+=fil<Tab>` completes the file,
`PATH+=:/us` gives `[value|:/us|…|PATH]`).  A `[[` being open is a flag
(`cond_open`) set by the command word `[[`, cleared by its unquoted `]]`
or a new command and kept by the substitution frames, so a quoted or
escaped `]]` (`[[ a == ']]' ]] ((x + fi`) no longer closes it, and the
test is no longer quadratic (an open `[[` of 20000 words: Tab in under
10 ms).  New rows: `[[ a == ']]' ]] `, `[[ "]]" == a ]] `, the
assignment forms, `a+=fil`, `x=1 a+=fil`, `'a'+=x zzq`, `12a=(x) zzq`,
`a-b=( fil`, `++=( fil`, `=x zzq` and the `PATH+=:/us` context.

Round 12: the builtin completer completes a value where build_context
found it (context `value`, from its `comp_start`) instead of reading
the unquoted word again: `a[x=1]=Mak<Tab>` keeps the `1]=`, a quoted
`'a'+=fil` is no assignment, and `export PATH=/us`, `local a=fi`,
`x="Mak` complete (a value in open quotes is one too).  The value
context takes any name assignment_eq does (`1=fil`, `+=fil`,
`[1]=fil`).  After a precommand (`sudo`, `env`, `noglob`, …) a word is
no assignment, array or typeset (zsh's lexer): `sudo a+=fil`, `sudo
local a=(x) zzq`, `noglob a+=( fil` complete nothing.  In an open
`[[ … ]]`, `&&` and `||` are its operators (`[[ a && b ]] ((x + fi` is
arithmetic), and a `[[` opens a condition only where the lexer is in
command position (`noglob [[ a ]] ((x + fi`).  New rows in
`QuotedParenthesesAreNoArithmetic` for these, and the `1=fil` and `sudo
a+=fo` contexts.

Round 13: a precommand belongs to its command line: the substitution
frames keep `after_precmd` (`x=$(sudo y) y=1 ech`, `export
FOO=$(command -v git) BAR=/us` complete again; `sudo x=$(true) a+=fil`
stays no assignment).  A typeset's argument in open quotes is no value
(zsh's context is the command's: `export PATH="/us` gives
`PATH=/usr/` under compinit, `export b="Mak` nothing without it); a
command-position `x="Mak` still is.  The builtin value is the end of
the unquoted word as long as the typed value unquotes to, and
assignment_eq skips quoted and escaped brackets in a subscript
(`a[x\]=1]=Mak`, `a["]"]=Mak`).  Without a function a condition's word
completes files and the parameters not exported (compctl's IN_COND:
`[[ -f fi`, `[[ a && fi` with names `fi…` list, `[[ 1 -eq xyz` gives
`xyzzy`).  New rows in
`QuotedParenthesesAreNoArithmetic` and
`CompsysM15Review.TypesetArgumentInQuotes`.

Round 14: the context is `condition` only while the `[[` is open at the
cursor (`cond_open`), not whenever the command word is `[[`: after its
`]]` the names no longer leak into the listing (`if [[ a ]] then ls
fi<Tab>` lists `file1 fizz.c` as zsh and main do, `[[ a ]] fi` files as
main), and under compinit `[[ a ]] fo` is `command` as in zsh.  The
array test at a `(` checks the word ends in `=` first, and the scan of
its name and subscript (`assignment_name_end`, split out of
`assignment_eq`) runs once a word, so a word `a[` with 40000 `(` or
`=(` after it no longer takes seconds a Tab (0.1 s, main's time).  New
test `CompletionM15Review.ConditionWordsAndTheirEnd` (an exported name
left out, `[[ 1 -eq xyz` → `xyzzy`, the listing after `]]`, the
contexts).

Round 15: a `<(` or `>(` in the middle of a word opens a process
substitution, as zsh's lexer reads it (main completes a command in it
too, but ends the word at the `<`: `echo x<(ls) fil` completes nothing
there; the branch had taken it for a redirection since the `<(` test
went to word starts only):
`cmd --file=<(zzqf`, `echo x<(zzqf`, `a=x<(zzqf`, `typeset a=<(zzqf`,
`echo 2>(zzqf` complete commands again, and `a=<(fi` is `command`
under compinit.  An assignment's value starting `=(` holds a command
too (`a==(zzqf`, `a[1]==(`, `a+==(`, `typeset a==(`; not `echo a==(`
or `a=b=(`, as zsh).  The name and subscript scan is resumable
(`NameScan`): a word's scan goes on where it stopped and reads no
further than the `(` asking, so an unclosed subscript no longer reads
the rest of the buffer once a word (`typeset` with 300000 characters of
`a[=(x) ` words: 0.14 s a Tab, was 32 s).  zsh's completion splits a
subscript at its blanks too (`a[1 + 1]=fi`: words `a[1,+,1]=fi`, as
jfsh), so no blank rule was needed.  New test
`CompletionM15Review.ProcessSubstitutionsInAWord`.

Round 16: `<<(` and `>>(` (an fd before them too) are `<` or `>` then
a process substitution, as zsh's gettok gives the second character back
(`cat <<(zzqf`, `cat >>(zzqf`, `cat 2>>(zzqf`, `x<<(zzqf`, `done
<<(zzqf` complete commands again; `<>(`, `>|(`, `>!(`, `&>(`, `&>>(`,
`>&(`, `<&(`, `<<<(` still complete nothing, as zsh).  The substitution
frames keep the name scan of the word they are in, so a `$( … =( … ))`
inside a word with its own `=(` no longer restarts the outer word's
scan.  New rows in `ProcessSubstitutionsInAWord`.

Round 17: a redirection's operator is read as zsh's gettok reads it
(`<`, `<>`, `<&`, `<<`, `<<<`, `<<-`; `>`, `>&`, `>!`, `>|`, `>>`,
`>>&`, `>>!`, `>>|`, the `&` and `!`/`|` forms; `&>`, `&>>` with
`!`/`|`), no longer every `<>&|!` after it, so a `<(` or `>(` after any
full operator is a process substitution (`cat >>>(zzqf`, `cat
2>>>(zzqf`, `cat <<>(zzqf`, `cat <>>(zzqf`, `cat >|>(zzqf`, `cat
>&>(zzqf`, `cat <&<(zzqf`, `cat &>>>(zzqf`, `cat <<<<(zzqf` complete
commands again; `cat <>(zzqf`, `cat <<<(zzqf`, `cat &>>(zzqf` nothing,
as zsh).  New rows in `ProcessSubstitutionsInAWord`.

**Left after the M15 review**
- `$'…'` quoting in completion (`compstate[quote]` `$'`, QIPREFIX, the
  quoting of matches); in double quotes a word with a parameter in it
  (`"${a[fo`, `"$a[fo`) keeps its quote where zsh drops it.
- `compadd -s`: with the hidden suffix already typed, a second Tab leaves
  the cursor before it where zsh puts it after (`compadd -s ss foo food`,
  `x fo` Tab Tab).  `compadd -o` followed by a word that isn't an order
  turns matching off in zsh (parse_ordering sets the flags to MATSORT);
  jfsh keeps it.
- `fc -`/`history -` list the history events after the options (zsh
  before).  `limit` isn't a builtin (`_limits` says so).
- zsh's Y01completion, Y02compmatch and Y03arguments can't run under jfsh:
  comptest drives the shell through zpty and takes `<PROMPT>` in the
  output as the end of a command, and jfsh's refresh draws the prompt
  again for every key typed (zsh writes just the character), so the setup
  file is removed before it is sourced.  (Their listings would also need
  zsh/complist's `list-colors`, phase 15d.)  Incremental refresh is M16's.
- `=cmd` words are not expanded by expand-or-complete (zsh expands one that
  names the only command so starting), and `echo =ls<Tab>`, `export
  =fi<Tab>` complete files where zsh lists commands.
- `echo $(cmd)fo<Tab>`: zsh expands when the command prints something
  (`echo $(echo q)Mak` → `qMak`, as jfsh) and keeps the line when the
  output is empty (doexpansion compares pointers, `peekfirst(vl) ==
  ss`); for `echo $(true)Mak`, `` echo `true`Mak ``, `x=$(echo)Mak` jfsh
  gives `echo Mak`.  `a[$(echo ])]=Mak<Tab>` completes `Makefile` in zsh,
  nothing in jfsh (main too); `a[$(echo ])]==(zzqf<Tab>` completes
  nothing (zsh and main `zzqfunc`): NameScan doesn't skip a `$( … )` or
  backquotes in a subscript.  ``echo `cat >>(zzqf<Tab>`` gives `zzqfunc `
  where zsh closes the backquote (main the same as jfsh).  `echo "$HOM<Tab>` without compinit deletes the
  word in zsh (jfsh completes `"$HOME `).  `vared v` then Tab under
  compinit differs.
- Builtin COMPLETE_IN_WORD (main differs too): `ls "ab|file"` gives
  `"abfile" ` where zsh drops the closing quote (`"abfile `); `ls
  sp\ a|ce` gives `sp\ ace/ ace` (zsh `sp\ ace/`); `ls rv|/abc.txt`
  leaves the line (zsh `rvt/abc.txt `); `echo ${HO|E}` beeps (zsh
  `${HOME}/}`); several matches insert at the cursor, the rest of the word
  kept after the match.
- build_context's words (already so on main): `echo $[ 1 + 2 ] fo` splits
  the `$[ … ]` at its blanks (zsh: one word; counting `[` with the `${`
  braces breaks `$[1+$x`'s parameter context); `&&` and `||` in a
  `[[ … ]]` are left out of the words (`[[ a && fi`: zsh's `[[,a,&&,fi`
  CURRENT 4, jfsh `[[,a,fi` 3); `( echo a ) fo` (zsh's words `echo,a,fo`), `case x in a)
  ech` and `$(case x in a) ech`, `echo $(ls *(. ech`.  Without compinit
  an association's subscript completes no keys (`$h[k<Tab>`, zsh
  `$h[ky]`).  `$((1+ZSH_SUB<Tab>`: jfsh has no `$ZSH_SUBSHELL`.
  `for x ((a fi` and `foreach x ((a fi` list names in zsh (infor makes
  the `((` a DINPAR); jfsh nothing.  A word joined across blanks keeps them unquoted in
  `$PREFIX` (`ls *(. fo`: zsh `*(.\ fo`).  `case x in a) ech`
  completes commands (zsh's incmdpos is 0 after the `)`).  `[[ () ]]
  zzq` (zsh: a command), `case x in () zzq` and `for x () zzq` (zsh:
  nothing), and `ls *(a()b) fil` (zsh's words `b,fil`).  Completion's
  own command position isn't set after `]]` or a closing `fi`, `done`,
  `esac`, `}` (main too): `[[ a ]] zzq`, `if [[ a ]] then zzq`, `if x;
  then y; fi zzq`, `for …; done zzq` complete commands in zsh, nothing
  in jfsh, and the words after `]]` keep the condition's (`[[ a ]] fo`:
  zsh's `fo` CURRENT 1, jfsh `[[,a,]],fo` 4).  A `[[ … ]]` over several lines (`[[ a` ^V^J `]] ((x
  + fi`) isn't followed.  Without compinit `[[ a ]]]] ((x + fi`, `[[
  $(echo ]]) ((x + fi`, `[[ ${x:-]]} ((x + fi`, `[[ a ]] && [[ b ((x +
  fi`, `[[ a ]]x ((x + fi` and `[[ -f fi` list files and names in zsh
  (its condition completion); jfsh completes the file (main too).
  (Under compinit they match zsh; a condition's names, round 13, made
  `[[ a ]]x ((x + fi` and `[[ -f fi` match without it too.)  Under compinit `echo a+=( dd/s` and `a-=( dd/s`: zsh
  quotes the blank (`a+=(\ dd/s`), jfsh completes `dd/sub/`.
- Arithmetic and subscripts (main differs too): `"$[1+xyz` and,
  under compinit, `"$a[zz` (zsh drops the quote: `$a[zzv `) don't
  complete; under compinit a `"$((xyz` match gets a closing `"`, the
  cursor inside a name in arithmetic (`$((1+$xyz|+1))`, `$a[$xyz|]`)
  completes nothing, and `echo $a[zz|]` lists nothing (zsh lists
  names).
  `for (( …; i<$x`: zsh's words are `for,i<$x`.  zsh 5.9 itself dies on
  `typeset -A h; echo $h[$x<Tab>` without compinit.  `echo "$[1+$x<Tab>`
  under compinit: zsh expands to `"$[1+5` (jfsh takes `$[` in double
  quotes for no arithmetic).  `case x in ((a) $x` and `((x)+$x`: zsh's
  word runs from the `((` (IPREFIX `((a) $`, words `x,+$x`); jfsh's is
  the word at the cursor.
- An unclosed `$name[` (already so on main): `y='$x['; echo ${(e)y}`
  expands where zsh says "invalid subscript"; `local b=$a[` exits 1
  (zsh 0 after the message); `echo $x["]"` (zsh: bad math); `setopt
  noexec; echo $a[` (zsh reports the error).
- `${(U)HOM<Tab>`: without compinit zsh gives `${(U)HOME}/` and jfsh
  leaves the word; under compinit `"${(U)HOM` gives `"${(U)HOME} `.
- Already so on main: `compadd -a arr -` takes the trailing `-` as `$-`;
  `echo $(true)<Tab>` offers every command where zsh beeps; without
  compinit `echo $*<Tab>` and `echo $@<Tab>` get no space and `echo
  $#<Tab>` no listing; `echo $'a\'b'$(true; ech<Tab>` doesn't complete
  (the PREFIX keeps the `$` of `$'`).
- Assignment values: `a[1]+=fil<Tab>`, `a[1]+=dd/s`, `export
  a[1]+=Mak` complete a value in jfsh (round 11) where zsh's
  get_comp_string skips the `+` and then the subscript, never reaching
  the `=`, and leaves the line as main does (under compinit context
  `value` with an empty parameter and words, CURRENT 0).  Under
  compinit `x="Mak` keeps the quote in `$words` (`"Mak`, zsh `Mak`), and
  zsh drops a typeset value's quote (`export b="Mak<Tab>` → `export
  b=Makefile `; also `local x="Mak`, `typeset a="fiz`, `export x='Mak`)
  where jfsh keeps it (`export b=Makefile" `, main too).  Quotes inside
  a value (main too): `x=a"bf`, `x=Ma"ke`, `x=Ma'ke` lose the quote in
  zsh, not in jfsh; `x="Ma"ke` gives `x="Makefile" ` in zsh, `x=Makefile
  ` in jfsh; `x=dd/"su` zsh `x=dd/sub/`, jfsh `x=dd/"sub/`; `x=$'Ma` zsh
  `x=$'Makefile' `, jfsh nothing.  `(sudo x) a+=fil<Tab>` (invalid
  syntax) completes `a+=file1 ` (zsh and main nothing).
- Without compinit after a precommand jfsh completes commands where zsh
  completes nothing: `sudo ech`, `command ech`, `builtin ech`, `exec
  ech`, `echo $(sudo ech`, `x="$(sudo ech` (main the same but the last).
- Code: the builtin completer's value code (completion.cpp, the
  `value` context's start) is a third unquoting scanner beside
  build_context's loop and comp_unquote.
- TrapsM14Review.WaitForAJobForgottenMeanwhile is timing-flaky (rc 127
  instead of 3, about 1 run in 10 on main, more under load).
- Redirection operators (main differs too): `$compstate[redirect]` names
  the noclobber `&` forms `>&|` where zsh's tokstrings give `&>|` (`cat
  >&!fi`, `cat &>|fi`), and with an fd keeps the `!` (`2>!`, zsh `2>|`;
  `2>&!`, zsh `2&>|`); zsh takes one digit as the fd (`cat 10>>fi`: zsh
  `>>` with `10` in `$words`, jfsh `10>>`).  `&!` after a command isn't
  one token: `echo a &!zzqf<Tab>` (nobanghist) completes nothing (zsh
  `zzqfunc`).  A numeric glob `<1-3>` is read as redirections (`cat
  <1-3>fil<Tab>` gives `file1`; zsh's isnumglob makes it a word).  With
  the cursor inside an operator (`cat >>&! fi`, `cat 2>> fi`, cursor
  moved back) PREFIX, words and the fd differ from zsh's handling of a
  cursor in a redirection (zle_tricky.c).
- A message from a completion function shows the line with the word being
  completed as zsh has it while it runs (an open quote `x "` shows as `x`
  in zsh).
- Output a widget function prints itself (`print -u2`) makes jfsh redraw
  the line below it; zsh writes what changed where it thinks the cursor is.

### M16. ZLE polish and highlighting [editor/*]

**Phase 16a — done** (branch `jfsh-m16a-zle-hooks`): the hook widgets,
`$region_highlight` / `$zle_highlight` and `zle -F` / `zle -T`, checked
against zsh 5.9 driven on a pty (`zsh -f -i`).  Attributes are in
`src/editor/highlight.cpp` (zsh's zattr, match_highlight,
output_highlight); hooks in `src/editor/editor.cpp`, drawing in
`refresh.cpp`, the builtins in `src/builtins/zle.cpp`.
- **Hooks** (zsh's zlecallhook): `zle-line-init` once the line is drawn,
  `zle-line-finish` when it is accepted (not at EOF, ^C, send-break or an
  error; what it does to `$BUFFER` is the line read), `zle-keymap-select`
  on each change of `$KEYMAP` while reading (the old name as `$1`; not for
  the keymap a read starts with; vi-cmd-mode selects before moving the
  cursor; isearch, execute-named-cmd and the vi `/` `?` minibuffer select
  `main` and back as zsh's do), `zle-isearch-update` before each key of
  an isearch and `zle-isearch-exit` at its end (`zle -M` from them shows
  below the status line and stays), `zle-history-line-set` whenever a
  history line is put in the buffer (zle_setline: every isearch match,
  the line it is on too, undo, vi searches; the cursor at the end, on
  the last character in vicmd), and
  `zle-line-pre-redraw` (zsh's redrawhook: after init when the line isn't
  empty, after each key's widget, around isearch; `$1` its own name,
  `$WIDGET`/`$LASTWIDGET` left alone).  A hook is `$WIDGET` and then
  `$LASTWIDGET`; an error in it doesn't end the line, send-break does.
  vared runs init/finish too.  `$LASTWIDGET` and `$KEYS` now carry from
  the prompt's editor to vared's and back (zsh's global lbindk and
  keybuf); `$KEYS` is empty after a ^C; ^D ignored under IGNORE_EOF
  leaves its widget as `$LASTWIDGET`.
- **`$region_highlight`**: `[P]start end spec [memo=tag]` parsed and
  written back as zsh's set/get_region_highlight do (colour names and
  their abbreviations, 0-255, `#rgb`/`#rrggbb`, `default`; bold,
  standout, underline, none; a bad word ends the spec; the memo up to a
  comma or blank); set per line, emptied when it is done, unset empties
  it, read-only in completion widgets.  zsh 5.9 has no `blink` or
  `reverse` (the plan's list), so neither does jfsh.
- **`$zle_highlight`** (unset by default): `none`, `default:`,
  `special:`, `region:`, `isearch:`, `suffix:`, `paste:`.  The display
  draws each character with the highlights over it in zsh's order
  (region, isearch match, a completion's auto-removable suffix, the last
  yank or bracketed paste, then `$region_highlight`): a later colour
  replaces what came before, other attributes add up; control characters
  get `special`.  New defaults that show: the isearch match underlined,
  an auto-removable suffix bold, a yank/paste in standout, `^X` in
  standout.
- **`zle -F [-L|-w] [fd [handler]]`** (bin_zle_fd): add, replace, remove
  (`No handler installed for fd N`), list as `zle -F [-w ]fd handler`.
  While a line is read the descriptors are polled with the terminal; a
  ready one (or POLLERR/POLLHUP/POLLNVAL) calls its function with the fd
  and `err`/`hup`/`nval`, or a `-w` widget as a hook with the fd as `$1`;
  the line is redrawn if a handler invalidated it (`zle -I`).  `zle`
  options stop at a word like `-1` (execbuiltin without BINF_KEEPNUM).
- **`zle -T tc func` / `-Tr tc` / `-TL [tc]`** (bin_zle_transform, its
  messages): the editor's cursor moves and clears (`up`/`UP n`,
  `nd`/`RI n`, `cd`, `cl`) go through the function, `$REPLY` written
  instead; CR, NL and attributes are not transformed, as in zsh.
- Tests: `EditorM16.*` in `tests/editor_test.cpp` (hooks and their
  parameters in emacs, vi and isearch, line hooks changing the line,
  `$region_highlight` entries, colours on the screen, `zle -F` handlers,
  `zle -F`/`-T` builtins, the tc transformation).

**Phase 16b — done** (branch `jfsh-m16b-zle-params-vared`): the rest of
16a's ZLE parameters and fixes, and `vared -i`/`-f`, checked against zsh
5.9 driven on a pty (`zsh -f -i`).
- **Parameters** (zle_params.c), in characters: `$PREDISPLAY` and
  `$POSTDISPLAY` (drawn around the buffer, highlighted with it, emptied
  for each line; a `P` entry of `$region_highlight` counts from
  `$PREDISPLAY`'s start, others from the buffer's), `$YANK_START` and
  `$YANK_END` (settable, 0 at each line) and `$YANK_ACTIVE` (the last
  widget's: 1 a yank or paste, 2 a put after, `zle -f yank`),
  `$ISEARCHMATCH_START`/`_END` (kept after the search, from line to line)
  and `_ACTIVE` (1 through zle-isearch-exit), `$SUFFIX_START`/`_END`/
  `_ACTIVE` (the auto-removable suffix before the cursor),
  `$ZLE_STATE` (`globalhistory insert` or `… overwrite`),
  `$KEYS_QUEUED_COUNT` (keys pushed back: `zle -U`, an isearch's ending
  key); all read-only in completion widgets.  `$ZLE_LINE_ABORTED` (vared:
  `$ZLE_VARED_ABORTED`) keeps a line given up by ^C, send-break or an
  error.  `$zle_bracketed_paste` is set by zsh/zle's boot (a new
  `ModuleFeatures::on_boot`): an interactive shell's before the startup
  files, otherwise when `bindkey`, `zle` or `vared` autoloads the module.
  Its two strings turn bracketed paste on and off around each read (after
  zle-line-init; after zle-line-finish's output, as zsh's buffered write
  comes out; not when a trap's `exit` ends the read), on any terminal, as
  zsh's; unset or not two, none.
- `zle -F`: an error in a handler function ends the handlers' turn, and
  the descriptors aren't polled again until a key is read (zsh's
  errtry); a widget's error doesn't (zlecallhook keeps it).
- `$zle_highlight`'s `fg_start_code:`, `fg_default_code:`,
  `fg_end_code:` and the `bg_` ones (bindkey notation): the display's
  colours are written with them (start, the number or the default code,
  end; a 24-bit colour still with the standard sequences), and they stay
  once given, as zsh's fg_bg_sequences.
- ^C in an isearch ends only the search (zsh's selectlocalmap clears the
  interrupt): the line goes back to where the search began, without
  zle-isearch-exit or zle-history-line-set, and the editing goes on;
  `$ZLE_LINE_ABORTED` is left alone.  A key that ends a search is pushed
  back before zle-isearch-exit runs.
- bracketed-paste puts the text in the cut buffer (CUT_REPLACE, the old
  one to the kill ring; with a vi register given only there), so yank-pop
  replaces it as after a yank.
- Undo: what zle-line-init does to the line is part of the first key's
  undo step; an undo (redo, vi-undo-change) as the first key, or one that
  goes to another history line, leaves it as a step of its own (zsh's
  handleundo), of the line it was made in.
- `vared -i init-widget -f finish-widget`: run in place of zle-line-init
  and zle-line-finish (a name that isn't a widget runs nothing).  `vared`
  inside a widget stays refused (`ZLE cannot be used recursively (yet)`),
  as zsh 5.9 refuses it: the plan's push/pop of the editor state isn't
  zsh's.
- Tests: `EditorM16b.*` in `tests/editor_test.cpp`,
  `InteractiveM16b.ZleBracketedPasteIsSet`.

**Phase 16c — done** (branch `jfsh-m16c-widgets`): 16b's leftovers and
the widgets, checked against zsh 5.9 driven on a pty (`zsh -f -i`).
- `$region_highlight`'s entries and the mark move with text inserted or
  deleted before them (zsh's spaceinline and shiftchars, through
  `LineBuffer::shifted`): undo, yank and kills too; a `P` entry counts
  from `$PREDISPLAY`'s start, and one in deleted text goes to where the
  text was (without the `$PREDISPLAY` length, as zsh has it).
- The prompt's `%F`/`%K`/`%f`/`%k` (and `print -P`'s) are written with
  `$zle_highlight`'s `*_code:` entries as zsh's set_colour_attribute
  writes them: the standard sequence while the codes are zsh's own, the
  entries read (allocate_colour_buffer) when a default or 24-bit colour
  is written or the codes are custom (a new `PromptHooks::colour_code`).
- set-local-history (a numeric argument sets it, none toggles it; it
  stays from line to line): `$ZLE_STATE` says `localhistory`, and the
  history widgets (up/down, history-search-*, history-beginning-search-*,
  isearch, vi searches) pass over the lines SHARE_HISTORY read from other
  shells (zsh's HIST_FOREIGN, `HistEntry::foreign`); insert-last-word,
  infer-next-history and accept-line-and-down-history always do.  OVERSTRIKE starts
  each line and vicmd in overwrite mode; vi-insert, vi-replace-chars and
  the operators insert (zsh's insmode).
- User widgets, ZLE hooks, `zle -F` handlers, the `zle -T` function and
  completion functions leave `$?` and `$pipestatus` as they were (zsh's
  doshfunc with noreturnval).  A read-only `$zle_bracketed_paste` makes
  zsh/zle's boot an error that ends the command line; the builtin it was
  autoloaded for doesn't run (status 1).
- expand-word (`^X*`): the word's expansion whatever it is (zsh's
  COMP_EXPAND, NULL_GLOB), a beep when nothing changes; list-expand
  (`^Xg`): the expansion listed, the line kept; spell-word (`Esc-s`):
  zsh's spckword (`src/exec/spell.cpp`: spdist, mindist, spname) on the
  word at the cursor, which goes back unquoted with the cursor after it:
  reserved words, aliases, functions, builtins and commands in command
  position, a parameter after `$`, `=cmd`, files directory by directory
  (`~` and `$x` prefixes expanded first), `$CORRECT_IGNORE`,
  `$CORRECT_IGNORE_FILE`, `cdpath` under AUTO_CD.  (The reserved words
  moved to `builtins/util.h`.)
- Vi `.` with its own count: it replaces the change's count for good,
  and a repeated operator takes it whatever its motion's; as zsh's
  getvirange the change keeps mult1 * tmult, so `3dw` repeats as `9dw`.
  The insert a vi line starts with is a change (`o` on an empty line,
  else `i`, `a` or `R`); a yank is one too; `2dd` on fewer lines fails.
  Keys read past a binding and pushed back are taken off the recorded
  change (zsh's getkeymapcmd), so `cwZ<Esc>w.` no longer repeats the `w`.
  A change in visual mode is recorded from its operator.  When
  zle-line-init selects vicmd, the opening insert stays recorded (zsh's
  vichgflag 1): no command is a change and `.` fails until an insert
  ends.
- `aa`/`ia` (select-a-shell-word, select-in-shell-word) are zsh's
  selectargument: the lexer's words (a quoted string, `$(…)`, `${…}`,
  `;` or `|` each one; a `(…)` group after the command word), counted
  back from the one past the cursor (an array's `name=(` is a word, an
  unclosed `$(` ends the words); `aa` takes the blanks before, `ia`
  leaves them and the quotes (or `$'…'`, `$(…)`, `${…}`) out; in emacs
  mode they set the region.
- The plan's vi `:` ex commands (`:w`, `:q`, `:s/…/…/`, `:map`) don't
  apply: zsh 5.9 has none (`:` is execute-named-cmd in vicmd, as in
  jfsh).  The `menuselect` keymap is zsh/complist's menu selection,
  phase 15d (see Left after 15c).
- Tests: `EditorM16c.*` in `tests/editor_test.cpp`.

**Phase 16d — done** (branch `jfsh-m16d-rendering`): rendering, 16c's
leftovers and its review's findings, checked against zsh 5.9 driven on a
pty (`zsh -f -i`, screens compared through a small terminal emulator).
- **Rendering** (`src/editor/refresh.cpp`): the display is laid out in
  rows of cells (zsh's video buffer, `ScreenCell`), and each refresh
  writes only the cells that changed since the last (zsh's refreshline):
  from the first that differs, over to the last, or with characters
  inserted or deleted (`ic`/`dc`, `\e[N@`/`\e[NP`, through `zle -T tc`
  as `ic`/`IC`/`dc`/`DC`) where the rest of a row just moved; rows no
  longer used are cleared.  A key in the middle of a 1500-character line
  writes a few bytes a row.  A line taller than the terminal shows in a
  window (zsh's nextline/scrollwindow, with its numscrolls memory), with
  `>....` after the prompt and ` <.... ` at the end of the last row, the
  rows zsh shows.  RPROMPT goes on the prompt's row whenever that row
  leaves room (zsh's put_rpmpt), not only when the whole line fits; the
  blanks before it are a cell each, so a key typed costs a byte or so.
  A tab that reaches the margin goes to the next row with no blanks
  (zrefresh).  zle -M messages wider than the terminal wrap (showmsg).
- **SIGWINCH**: a change of width or height draws it all again (zsh's
  resetneeded) from the prompt's first row, up the rows as drawn and no
  further than the screen's top, the window laid out for the new height.
  (Counting the rows a reflowing terminal would make of them was tried:
  on a terminal that doesn't reflow it cleared earlier output, so the
  count is zsh's.)  Every wake of the editor (a signal, a trap)
  refreshes; nothing is written when nothing changed.
- **`%G`** (zsh's Nularg, `PROMPT_GLITCH`): a column of width with nothing
  written; `%N{` is `%{%NG`; widths, truncation and RPROMPT count it.
- **`sched`** events run while the editor waits for a key (zsh's
  checksched as a timed function: the poll waits no longer than the next
  is due); a `-o` one puts the line aside first (trashzle, the terminal in
  its normal modes) and the line is drawn again after; an `exit` in one
  ends the read.  (`ZleHooks::next_timed` and `run_timed`.)
- History references are expanded before completion and expansion
  (zsh's docomplete calling doexpandhist: expand-or-complete, complete-
  word, menu-complete, list-choices, expand-word, list-expand,
  spell-word, `zle -C` widgets), not while a menu is gone round; the
  cursor stays with its text (in a reference, back by what the length
  changed); expand-history fails when nothing changed, quietly.
- list-expand's listing (zsh's listlist) is written once and left below
  the line: not drawn again (after ^L), cleared only by text written over
  it or when the line is accepted.
- `aa`/`ia`: `for ((…))` as zsh's lexer gives it (`((`, each part with
  its `;`, the last with `))`), and a character-wise range that ends with
  a newline leaves it out (getvirange: `daa` just after a newline deletes
  nothing).  `${(z)…}` keeps a `(a|b)` after the command word as one word
  (not in `[[ … ]]` but after `=`, `==`, `!=`, `=~`; not after `repeat`
  or its count, nor after `(( … ))`).
- insert-last-word goes on back while the word it put is still just
  before the cursor, whatever ran in between (zsh's lastinsert).
- A `zle -C` widget's status is its function's when that isn't 0
  (completecall), else the completion's; `zle widget` returns a user
  widget's function's status (not just 0 or 1).
- The mark starts at the line's start (zsh's zleread), so quote-region,
  kill-region and the like work before one is set.
- 16c review: a vi operator on an empty line runs its motion before it
  fails (getvirange: `d<CR>` accepts the line, so does `Vd.<CR>`), and a
  motion that changed the line or the history line is undone (`dG`);
  `name+=(` is an array assignment's word for `aa`; visual `r` replaces
  the region (zsh's vireplacechars: a return replaces the characters with
  one newline, too few characters read no key); after zle-line-init went
  to vicmd with `zle -K`, each command is an undo step of its own (zsh
  merges an insert's changes only in vi-cmd-mode); stale comments fixed.
- Tests: `EditorM16d.*` in `tests/editor_test.cpp`,
  `InteractiveM16d.SchedRunsWhileTheEditorWaits`,
  `SubstM16d.ZKeepsAGroupAfterTheCommandWord`; the rig's terminal
  emulator does `\e[N@` and `\e[NP`.

**Phase 16e — done** (branch `jfsh-m16e-highlight-autosuggest`): 16d's
review minors and leftovers, then syntax highlighting and suggestions,
jfsh's own (zsh has neither), checked against zsh 5.9 driven on a pty
(`zsh -f -i`) where zsh has the behaviour.
- **Cursor moves** (zsh's singmoveto and tcmultout, xterm's terminfo):
  left with backspaces while that is shorter than `\e[ND` (up to 7
  columns), to column 0 with a return, right always `\e[NC`; up one row
  `\e[A` (two `\e[A\e[A`, then `\e[NA`).  Through `zle -T tc` as `le`/`LE`,
  `up`/`UP`, and `RI` for any move right, as zsh passes them.  ^B costs a
  byte, as zsh's.
- `${(z)…}` in `[[ … ]]`: a `(` is a group after any word (`-n (a)`,
  `a -eq (b)`, `(a) (b)`) and a token of its own where an expression
  starts (after `[[`, `!`, `(`, `&&`, `||`); after the `]]` a command
  starts (`[[ a ]] (c)` splits), as zsh's lexer has it.
- list-expand's listing (and execute-named-cmd's) is zsh's listlist:
  (width + 2) / (longest + 2) columns, a line may fill the row.
- Completion that leaves matches ambiguous fails under LIST_BEEP (zsh's
  do_ambiguous: the bell, `zle complete-word` returns 1), a menu started
  too, unless LIST_AMBIGUOUS took the prefix that went in; such a Tab
  makes the next one start the automenu (zsh's lastambig), also after a
  prefix went in without LIST_AMBIGUOUS.  (16d's note had the cause
  wrong: it isn't "after other completions in the same widget".)  The
  listing now rings the bell with it, as zsh's.
- **jfsh/highlight** (`zmodload jfsh/highlight`, off by default; a
  module so no option joins zsh's namespace): the line is read with
  jfsh's lexer (`src/editor/syntax.cpp`) and coloured as
  zsh-syntax-highlighting's main highlighter does: reserved words,
  aliases (suffix, global), functions, builtins, precommands (`builtin`,
  `command`, `exec`, `noglob`, `nocorrect`, `-`, `sudo`, `env`, …),
  hashed commands and commands, autodirectory (AUTO_CD), unknown tokens,
  separators, assignments, redirections (here-documents' text left out),
  options, paths and the line's last word as a path prefix, globbing,
  history expansion (BANG_HIST), quoted strings (`'…'`, `"…"` with `$x`
  and `\"` in them, `$'…'` with its escapes, RC_QUOTES' `''`, unclosed
  ones), backquotes, `$(…)`, `<(…)` (read as commands inside),
  `$((…))`, comments (INTERACTIVE_COMMENTS), `for`/`for ((…))`/`for x (…)
  cmd`/`foreach`/`case` (arms with zsh's optional `(pattern)`, `|`
  between patterns part of them)/`function`/
  `repeat` forms, `name ()` definitions, a continuation line after
  `$PREBUFFER`.  Styles come from `$ZSH_HIGHLIGHT_STYLES` (the module
  sets it, zsh-syntax-highlighting's defaults filled in for keys the
  user hasn't set; its fallbacks: `command` → `arg0`, `…-unclosed` →
  `…`).  The spans go into `$region_highlight` before the other entries
  (a widget's or hook's show over them) with `memo=jfsh-highlight`,
  replaced at each refresh; the user's entries are left alone; not in
  vared.  The shell is asked about each word once a line.
  Fast path: the highlighter keeps the last line's spans and each
  command start after a separator with its state; a changed line is read
  from the last start before the first changed byte up to the first start
  after the change where the last reading was in the same state, the rest
  moved.  A start is kept only where the lexer had read no further than
  the separator's next character (not inside a `((` it read ahead of and
  took as subshells), and `name ()` marks only the word just before it,
  so the result is a full read's: checked by a random-edit fuzz (40 seeds
  × 200 lines × 200 edits, with and without INTERACTIVE_COMMENTS, `((`,
  `for ((`, `for x (…)`, `(…)` case arms, `()`, here-documents): no
  differences.  50 000 bytes (1 000 commands): all of it 1.2-1.5 ms, a key in
  the middle 0.09 ms (0.58 ms before the resync), at the end 0.05 ms,
  unchanged 1 µs; per key through the pty on a 4 700-character line
  2.34 ms without the module, 2.52 ms with it (the rig's 2 ms wait
  included).
- **jfsh/autosuggest** (`zmodload jfsh/autosuggest`, off by default):
  zsh-autosuggestions' behaviour.  The suggestion is the rest of a line
  that starts with the buffer, in `$POSTDISPLAY` with a
  `$region_highlight` entry (`memo=jfsh-autosuggest`) styled by
  `$ZSH_AUTOSUGGEST_HIGHLIGHT_STYLE` (`fg=8`); `$ZSH_AUTOSUGGEST_STRATEGY`
  (default `(history)`) tried in order: `history` (the newest line
  starting with the buffer, `$ZSH_AUTOSUGGEST_HISTORY_IGNORE` left out),
  `match_prev_cmd`, `completion` (the first match, as
  zsh-autosuggestions inserts match 1; `$ZSH_AUTOSUGGEST_COMPLETION_IGNORE`).
  Widgets by its lists (`$ZSH_AUTOSUGGEST_ACCEPT_WIDGETS`: forward-char,
  end-of-line, vi-forward-char, vi-end-of-line, vi-add-eol, taking it
  with the cursor at the end (on the last character in vicmd);
  `…_PARTIAL_ACCEPT_WIDGETS`: forward-word and the vi word motions, up to
  where the cursor went; `…_CLEAR_WIDGETS`: accept-line, the history
  widgets; `…_EXECUTE_WIDGETS`; `…_IGNORE_WIDGETS`; any other widget
  fetches a new one when it changed the line, keeps the rest when the
  line was typed as suggested), `$ZSH_AUTOSUGGEST_BUFFER_MAX_SIZE`, and
  the widgets autosuggest-accept, -execute, -clear, -fetch, -enable,
  -disable, -toggle.  Accepting is an undo step.  Nothing is suggested
  for an empty line, while a menu completion goes round or an isearch
  runs, in vared, or over a `$POSTDISPLAY` a widget set; the suggestion
  goes before the line is drawn for the last time, so nothing of it is
  left after Enter (^C, EOF) nor goes into the line or history.
- Tests: `EditorM16e.*` in `tests/editor_test.cpp` (cursor moves,
  listlist columns, ambiguous completion's status, the highlighter's
  kinds and the incremental reading against a full one over a fixed
  sequence of edits and the fuzz's reduced cases, `$region_highlight` entries across edits with the
  user's entries and hooks, continuation lines, suggestions: off by
  default, accept, partial accept, vicmd, Enter, undo, the strategies,
  the ignore patterns, the widget lists, the autosuggest-* widgets),
  `SubstM16e.ZGroupsInAConditionAsZshsLexer`.

**Left after 16a**
- `zle-finish` (in the plan) and `$OLDKEYMAP` don't exist in zsh 5.9: the
  old keymap is `$1` of zle-keymap-select.
- A colour number zsh's terminfo doesn't have (`fg=255` with TERM=xterm,
  8 colours) is refused by zsh (`none`); jfsh takes 0-255 whatever the
  terminal.  zsh/nearcolor maps `#rrggbb` in prompts but not in
  `$region_highlight` yet.
- `zle -F` handlers: zsh on macOS is built with select(), so it never
  passes `hup`/`err`; jfsh polls and passes `hup` for a closed pipe, as
  zsh does where it has poll().
- `local region_highlight` (or `local BUFFER`) in a widget makes a new
  local in jfsh; in zsh it is the editor's own parameter, so the
  assignment shows (true of every ZLE special in jfsh).

**Left after 16b**
- Assigning `$ISEARCHMATCH_START`/`_END` or `$SUFFIX_START`/`_END` does
  nothing (zsh 5.9 has no setter for them and crashes).

**Left after 16c**
- spell-word: names as near as each other are taken in sorted order
  within each table, zsh's in hash order (`eho` is `who` or `echo`).
  Won't match: zsh's order is its hash tables' layout.

**Left after 16d**
- The CORRECT and CORRECT_ALL options (spckword asking with `$SPROMPT`
  and the `nyae` answers before a command runs) are not done: they hook
  into the parser's words, a piece of work of its own;
  `src/exec/spell.cpp` has the search.
- On a terminal that reflows its lines (iTerm2, VTE, kitty), getting
  narrower can leave a copy of a prompt wider than the new width above
  the redrawn one, as zsh 5.9 does: the redraw counts the rows as drawn,
  since a terminal that doesn't reflow (xterm) would lose output to more.
- zle -M messages (and other messages below the line) go at the next
  key; zsh's stay until something clears the listing area (^L, accept, a
  new listing).  The editor's one message line serves the isearch and
  minibuffer status too, so this is a change of its own.
- With zle-line-init going to vicmd (or after any line), zsh 5.9's
  getvirange puts back its lastline, which can be the line before:
  `d^P` on an empty line gives `q: hist` after `: hist`.  Not copied: the
  line goes back as it was.
- The display's cells (`ScreenCell`, 40 bytes, a string each) are laid
  out for the whole buffer on every refresh, though only the window is
  drawn: about 1.2 ms a key on a 50 k-character line, fine; offsets into
  one buffer and laying out from the window's first row would cut it.
- `${(z)…}` and `aa`: `g ( x ) y` is one word `( x )` for zsh's lexer;
  jfsh's lexer starts no group at a `(` followed by a blank.
- After a `sched` event without `-o`, zsh and jfsh both write over the
  line where the cursor is, and the display is off until the next full
  redraw (zsh's too).
- With zle-line-init going to vicmd, `cwQ<Esc>w.` gives zsh 5.9 an empty
  line: its getvirange compares against a stale lastline.  A zsh quirk,
  not copied (jfsh changes the next word).

**Left after 16e**
- Under BASH_AUTO_LIST, zsh's completeword lists on the Tab after an
  ambiguous one (lastambig 1 → COMP_LIST_COMPLETE, lastambig 2) and
  starts the menu one Tab later; jfsh starts it a Tab early, so
  `zle complete-word` statuses differ there (`ls al` ^T^T^T: zsh 0 1 0,
  jfsh 0 1 1).  It predates 16e (main inserts on the third Tab too).
- Still open from 16d's list: CORRECT/CORRECT_ALL, zle -M messages that
  stay, the reflowing terminal's stale copies, the `ScreenCell` layout
  cost on very long lines, `g ( x ) y`, the stale-lastline vi quirks.
- jfsh/highlight is close to zsh-syntax-highlighting's main highlighter,
  not the same: no `brackets`, `pattern`, `cursor`, `regexp`, `root` or
  `line` highlighters; an alias's expansion isn't looked into (its first
  word's kind); a precommand's option arguments (`sudo -u root cmd`) are
  not known, so `root` reads as the command; `$cmd` in command position
  is left uncoloured; the `*_pathseparator`, `named-fd`/`numeric-fd`,
  `command-substitution-quoted` and `arg0_*` keys aren't used; no
  `$ZSH_HIGHLIGHT_MAXLENGTH`.  A word's kind is asked once a line, so a
  command or file made while the line is edited shows at the next line.
- jfsh/autosuggest: no `async` (suggestions are fetched in the editor's
  thread: the completion strategy runs completion functions each time
  the line changes), no `$ZSH_AUTOSUGGEST_MANUAL_REBIND` (the lists are
  read at each key, so changes take effect at once, which the plugin
  needs a rebind for); widgets bound by other names than the lists'
  (`zle -A`) are judged by the bound name, as the plugin's wrapping is.

**Tests**
- (Hooks and `$region_highlight`: 16a's `EditorM16.*`; the other ZLE
  parameters and `vared -i`/`-f`: 16b's `EditorM16b.*`; the widgets:
  16c's `EditorM16c.*`; rendering: 16d's `EditorM16d.*`; highlighting
  and suggestions: 16e's `EditorM16e.*`.)

### M17. Remaining builtins, specials, history options, PRIVILEGED

**Phase 17a — done** (branch `jfsh-m17a-builtins`): the Builtins list,
checked against zsh 5.9 (`zsh -f -c`, and `zsh -f -i` on a pty for the
interactive parts).
- `typeset -L N`, `-R N`, `-Z N` (zsh's PM_LEFT, PM_RIGHT_B, PM_RIGHT_Z
  and `width`): a substitution pads or cuts the value (`$x`, `${x[1,2]}`,
  `${#x}`, `[[ $x = … ]]`), not `typeset -p`, the environment or
  arithmetic; characters counted with MULTIBYTE; -L drops leading blanks
  (with -Z leading zeroes), -R/-Z keep the last N characters, -Z pads
  with zeroes after a sign, `0x` (C_BASES) or `base#` where the value is a
  number (blanks for other text, leading blanks kept); no N takes the
  length of the first value assigned whole (`x=12`, typeset, integers as
  written; not `x+=…` nor `x[1]=…`, as zsh's assignstrvalue); -L with -R
  or -R with -Z cancel each other;
  `-Z 5x` "bad width value"; widths wrap as zsh's int.  `typeset -p`
  shows `-Z5`, `-iZ5`, `-L5 -Z5`, `-i16 -Z8`, `-FZ5`, `-aZ5`; the
  listing words `left justified 3`, `right justified`, `zero filled`;
  `${(t)x}` `-left`, `-right_blanks`, `-right_zeros`, `-tag`.
  `typeset -t` tags (PM_TAGGED): `-t` in `typeset -p` (after -r),
  `tagged` in listings, `typeset -t`/`+t` list the tagged.  A numeric
  option argument is zsh's `:%` one everywhere (`-i5x`, `-F2x` are bad
  values, not `-5`), with either sign (`+L5`), the next word taken when
  the rest of the word isn't a number (`-iL 5` is `-i5`), `-5` a name;
  `-pR` is -p and -R, `+p` is -p.
- Function tracing, which earlier reviews left to this item (`functions
  -t`/`-T`, `+t`/`+T`, `-tm pat`, `typeset -ft`, `autoload -t`/`-T`;
  zsh's PM_TAGGED and PM_TAGGED_LOCAL, kept on the body so a new
  definition isn't traced): XTRACE is on while the function runs and
  goes back after; under -T a function it calls runs untraced, but an
  anonymous one; `functions -t` lists the traced, `functions +t` their
  names; `# traced` in listings (also an autoload's stub); `emulate`
  inside a traced function keeps XTRACE (zsh's installemulation).  An
  anonymous function's call is traced as `'(anon)' args`, as zsh's.
- A change of type (`typeset -i` on a scalar, …) makes a new parameter
  as zsh's typeset_single: attributes not given go (-u, -l, -U, -L/-R/-Z,
  -t, -H), read-only and exported stay; an array assigned to a scalar
  keeps only -U (no -u, no export).
- **Named directories** (`include/jfsh/core/nameddir.h`, kept in the
  ParamTable so prompts can abbreviate): `hash -d name=dir` (as given,
  `invalid character in directory name`), `hash -d` / `-dL` (`hash -d --
  -x=…`) / `-dm pat` / `-dv` / `-dr` (`too many arguments` with names) /
  `-df` (the users, interactive only), `hash -d name` (`no such directory
  name`), `unhash -d` and `-dm`; `~name` is zsh's getnameddir: the table,
  a scalar parameter holding an absolute path, a user's home; in an
  interactive shell the last two go into the table (a user's never over
  an explicit one), and such a parameter (PM_NAMEDDIR) keeps it in step
  when assigned, unset or a local of it ends; AUTO_NAME_DIRS adds any
  absolute path a parameter is assigned ($PWD and $OLDPWD never shown as
  `~PWD`), trailing slashes dropped.  zsh's finddir abbreviates in `%~`,
  `%(~…)`, `%c`/`%.`, `dirs`, cd/pushd's listing, `print -D` and
  `${(D)…}`: the entry saving the most characters (`$HOME` first, as it
  is: `HOME=/usr/` abbreviates nothing under `/usr`).  `hash -d` names
  take alphanumeric characters of a multibyte locale (zsh's IUSER).
  `$nameddirs` is live: reading, `nameddirs[k]=…`, `unset 'nameddirs[k]'`,
  `nameddirs=(…)` replacing all but the users' (an empty one changes
  nothing).
- **`time`** (a reserved word before a sublist, WC_SUBLIST_TIMED and
  WC_SUBLIST_TIMED_NOT for `time !`, which negates inside the time: no
  ERR_EXIT/ZERR exemption; `$pipestatus` is the time's status; inside a
  `time` another `time` is a word, zsh's inpartime; `time !` alone times
  an empty command, status 1; `functions` and job texts show it):
  each process the pipeline forks itself (stages, a forked last stage, an
  external command or subshell) is reported with its own wall time and
  rusage (`wait4` through `wait_child` wherever children are reaped,
  `watch_child` at fork), not those of commands run in the shell (`time
  f`, `time { … }`, `$(…)` print nothing); `time` alone, or before a list
  end or `&&`/`||`, prints the shell's and the children's times (zsh's
  shelltime); the job is JOB_TIMED; a background `time …` reports when it
  ends.  `$TIMEFMT` (zsh's default set at start): %E %U %S %P %J %%,
  %mE/%mU/%mS, %uE/%uU/%uS, %*E/%*U/%*S (h:mm:ss.ss), %W %X %D %K %M %F
  %R %I %O %r %s %k %w %c from rusage as zsh on macOS, an unknown one
  kept as written, a trailing `%` dropped.  Texts as zsh's: a stage's own
  text, a command forked from the shell named only when timed or under
  job control and never inside a function (execcmd's `!sfcontext`).
  `$REPORTTIME` (and `$REPORTMEMORY`) report any job whose first process
  used that many whole CPU seconds (kilobytes), read as an arithmetic
  expression (a bad one warns, as 0); not while the editor runs.  A job
  that stops (^Z) or runs in the background keeps its processes on the
  Job and is reported when it is removed (zsh's dumptime from
  update_job).  In a forked child (subshell, `$(…)`, `<(…)`) the last
  pipeline of its own list, which zsh execs in place of the child, isn't
  reported (the parent reports the child).
- `read -z` reads all of the top of the editor's buffer stack (no
  delimiter; status 1 only for an empty one, which an empty stack gives);
  `print -z` (also `-zf`) pushes the words joined by blanks; zsh's
  `only one of -s, -S, -v, or -z`, `-c or -C not allowed with -s, -S, or
  -z`, `-p or -u not allowed with -s, -S, -v, or -z`.  `read -c`/`-cn`/
  `-cA`/`-l`/`-ln` (with -e/-E) in a compctl -K function (zsh's
  compctlread: the words, the current word's index, the line, the
  cursor); outside one `option valid only in functions called via
  compctl`, or `no loaded module provides read for completion context`
  without zsh/compctl; `-n` alone is ignored.  `read -p`, `read -u p`,
  `print -u p` say `-p: no coprocess`.
- `suspend [-f]` (zsh's bin_suspend): SIGTSTP to the group the shell
  started in (with job control back in it first, its own group and the
  terminal taken again when continued); `can't suspend login shell`
  without -f.
- `fc -p` with no file unsets `$HISTFILE` until `fc -P` (zsh passes "").
- Generic option parsing (parse_options) as zsh's execbuiltin: `--x` is
  `-x`, and print's `-` among its letters ends the options after that
  word (`print --abc x` is `print -abc x`, `print ---` an empty line);
  read and typeset take `--x` as `-x` too; for set and setopt a `-` among
  the letters ends the options, the rest of the word dropped (`set --x`
  is `set --`).
- `suspend` and the shell's start share `acquire_pgrp` (zsh's): wait to
  be in the foreground, lead a group, take the terminal with SIGTTOU
  ignored.
- printf: widths and precisions are not capped (zsh 5.9 prints
  `%0600d` as 600 characters, not 511 as the plan said; one the C library
  refuses, `%2147483647d`, prints nothing).
- Found already working (tests added where missing): `autoload -X`
  (bodies from fpath or a dir, `-XU`, `-Xk`, outside a function `bad
  autoload`); `fc -p file size save`, `fc -P`, `fc -ap` popped at
  function exit; special-builtin errors under POSIX_BUILTINS (`set -o
  nosuch`, `unset` of a read-only, `export 1x=2`, `typeset -i i=1+`,
  `unset -v 'a['`, `break 0`, failed redirections, `.` of a missing
  file; not `shift 5`, not after `command`), `-c` and as a script.
- Matched zsh, no change: a forked pipeline stage's command hash does not
  flow back in zsh either (`ls | true; hash` is empty in both, `true |
  ls` hashes ls in the parent in both); `zsh -f` (and `zsh -f -i`) defines
  no functions; zsh's messages always say `zsh:` (its own name, whatever
  `$0`, `exec -a`, `emulate sh` or a symlink called `sh` say), so jfsh's
  always say `jfsh:`.
- Tests: `BuiltinsM17a.*` in `tests/builtins_test.cpp` (padding and
  tags, type changes, named directories non-interactive and interactive,
  `time` and `$REPORTTIME`, `$TIMEFMT` escapes, print/read -z, read -c/-l
  in a compctl function, coprocess messages, `--x` options, printf
  widths, `fc -p`, suspend, POSIX_BUILTINS errors, `typeset -n`,
  function tracing, the review's round 1 cases),
  `InteractiveM17a.ATimedJobStoppedAndContinuedIsReported`,
  `Parser.TimeMarksTheSublist`, `Read.MoreOptions` updated.

**Builtins** (left after 17a)
- (`read -p`, `print -p`, `read -u p`, `print -u p` with a coprocess: M19a.)
- (`typeset -n ref=name`: zsh 5.9 has no `-n` (`bad option: -n`); jfsh
  has zsh 5.10's named references since M19c.)

**Phase 17b — done** (branch `jfsh-m17b-specials`): 17a's leftovers and
its approving review's minors, then the Specials list, checked against
zsh 5.9 (`zsh -f -c`, script files, a pty for `-i -c`).
- **Exec in place** (zsh's `last1`/`exiting`, EF_EXITING): the last
  command of a `-c` string, of `$(…)`, `<(…)`, `>(…)`, `=(…)`, of a
  subshell, a forked pipeline stage or a background `a && b &` runs in
  place of the shell (an external command execs, a `( … )` runs in the
  shell, which becomes the subshell, $ZSH_SUBSHELL one more) when no trap
  that runs code is set (zsh's nsigtrapped: EXIT, ZERR, DEBUG, a signal's
  or a TRAPxxx; `trap '' SIG` doesn't count) and the command has no
  process substitution of its own (havefiles).  It is carried into the
  last list of a `{ }`, the branches of an if (not the conditions), a
  case arm ended by `;;`, a for's last pass and an `always` block; not
  after `!` or `time`, nor to a `&&`/`||` element but the last, a
  function's body, a while, repeat or select, or the last stage of a
  multi-stage pipeline.  Observable: `REPORTTIME=0; sleep 0` reports
  nothing, `( if true; then /usr/bin/true; fi )` and `( { … } )` report
  once, `( trap 'echo t' EXIT; cmd )` reports the command before the
  trap's output, `$$` is the command's pid, `$SHLVL` one less (after the
  redirections, so a `<(…)` there sees the shell's level), the shell's
  signals as a forked command's.  This replaces 17a's "the last pipeline
  of a forked child isn't timed" workaround (mFinalList, mExecLastNext and
  mChildTopDepth are gone).
- C_BASES and OCTAL_ZEROES in output (zsh's convbase, `convbase()` in
  param.h): `$x` of a `typeset -i16` is `0xFF`, of `-i8` `010`, in
  substitutions (padding keeps the `0x` first) and the environment, not
  in `typeset -p`.  Output bases in arithmetic (the TODO(math/output)
  item): `[#16]`, `[##16]` (no base), `[#16_4]`/`[#_]` (digits grouped by
  `_`, a float's from the point), skipped as a blank where they stand,
  kept across nested evaluations (`$(( x ))` of `x='[#16] 5'`); `$(( ))`
  writes its result so (a float with a radix as an integer), `(( [#16] y
  = 255 ))` makes a new `y` an `-i16` integer and writes a scalar in that
  form; `[16]77` input bases; zsh's `bad output format specification`,
  `invalid base (must be 2 to 36 inclusive)`, `bad base syntax`.
- `time` is also a command, as zsh's par_cmd `case TIME` (WC_TIMED, a
  stage holding a WC_SUBLIST_TIMED sublist): `a | time b` (timing the
  rest of the pipeline), `time | cat` and `echo x | time` (timing
  nothing: the shell's times), `time ! cmd` as a stage; `functions` shows
  them.  A command of only redirections shows with zsh's leading blank in
  job texts (`time 2>/dev/null` is ` 2> /dev/null` in %J).  17a's sublist
  flag stays for a `time` that starts a sublist.
- typeset: a read-only parameter can change type, made anew, still
  read-only, with a value if given (`typeset -ru x=abc; typeset -i x` is
  `typeset -ir x=0`; `typeset -r x=5; typeset -a x=(1 2)`; an array value
  makes a scalar an array: `typeset -r q=1; typeset q=(2)` and `local
  q=(2 3)`), and a read-only integer can change base; its value alone it
  can't (`typeset -ra x=(1); typeset -a x=(2)` fails with status 1).
  typeset_single's checks on a value come first, before anything changes:
  an array value without -a or -A makes an array (but of an array or
  association), a number type takes none (`x: can't assign array value to
  non-array` for a set scalar or number, else `x: inconsistent type for
  assignment`, as is a scalar value for an array or association); a change
  of type for one side of a user's tie ends the tie, the other side gone.
  Several type letters as zsh's bin_typeset (`-ia` is -i, `-iF` none,
  `-Ea` -E, `-aA` -A).  An array value (ExecContext::typeset_arrays, by
  the word's place) is assigned as its word is declared, so `typeset x=(2)
  x` lists `x=( 2 )`; an association typeset kept that refuses it fails
  typeset (1), one it made not (0).  `-x` (or `+x`) outside `local` makes
  the parameter global under GLOBAL_EXPORT, unless `+g`.  `typeset -UT`
  puts the U on the scalar too, and `typeset -U` of a tie's scalar
  (`typeset -U PATH`) makes its words unique, now and when assigned.
  Checked over every existing parameter (none, scalar, read-only scalar,
  integer, float, array, read-only array, association, tied, exported,
  -U) × typeset, -a, -A, -i, -F, -E, integer, float, local, export,
  readonly, -x, -r, -U, -g, declare, -T, -ia, -aA × scalar, array and
  empty-array values, at the top and in a function (1422 probes, all as
  zsh's).  A tie
  shows as zsh's printparamnode: `typeset -T AA aa=( a b ) +` from either
  side (`-aT`, `-aUT`, `export -T`, the join character when not `:`, the
  shell's own `export -T PATH path=( … )`), `tied aa AA=…` and `array
  tied AA aa=…` in listings; `typeset +T` lists the tied names.  Widths
  show as zsh's unsigned int (`-L2147483648`).
- Each typeset variant takes zsh's option letters only (`export -x`,
  `export --x`, `export -g`, `readonly -r`, `local -m`, `integer -a`,
  `float -i`: `bad option`); a lone `-` ends typeset's options
  (`typeset -L3 - x=abcd`).  `setopt --` / `unsetopt --` alone list as
  bare setopt/unsetopt; a lone `-` or `+` ends setopt's options.
- Specials: `$ZSH_SUBSHELL` (read-only, one more in each forked child and
  in a subshell run in place: `0 1 2`); `$TTYIDLE` (read-only, seconds
  since the shell's terminal was read, -1 without one); `$ZSH_ARGZERO`
  (the -c name or the script as given, else argv[0]: zsh's posixzero, a
  plain parameter).  Unset, a special stays special (zsh's aren't
  PM_REMOVABLE): it reads as unset (`typeset -p` prints nothing) until
  assigned, through its setter (`unset SECONDS; SECONDS=5` counts on,
  `unset RANDOM; RANDOM=5` seeds, `unset HISTSIZE; HISTSIZE=0` is 1, `((
  SECONDS = 7 ))` too); `unset argv` empties the positional parameters,
  and `$argv` stays unset and empty (`$@` doesn't) until assigned.
  `local -h` of a special doesn't read it (`$RANDOM` keeps its number).
  `${(t)SECONDS}` is `float-special` once `typeset -F`/`-E` made it count
  fractions.
  `local SECONDS` gives back the clock it hid, not the value (zsh's
  setrawseconds: the count goes on).  `$RANDOM` is the C library's
  rand()/srand(), as zsh's (a seed gives zsh's numbers).  `USERNAME=name`
  becomes that user (zsh's usernamesetfn: initgroups, setgid, setuid;
  `failed to change group ID: …` is told and the line goes on; not taken
  from the environment).
- Found already working (tests where missing): `$IFS` (its value,
  `typeset -p IFS`), `$HISTCHARS`, `$ZSH_EVAL_CONTEXT`, `$funcfiletrace`
  and `$funcsourcetrace` (zsh names a -c string by `$0`'s value, as
  jfsh), the `$UID`/`$EUID`/`$GID`/`$EGID` setters and their errors,
  `local` of `$RANDOM`, `$HISTSIZE`, `$OPTIND`, `local -h` of specials.
- Matched zsh, deliberately not copied: `time x=1` (zsh runs nothing: the
  timed sublist is a simple one, which zsh's execpline skips) and `time !
  | cat` (zsh times the `cat` stage, and `functions` shows `time ! cat |
  `) are wordcode bugs of zsh 5.9; jfsh runs the assignment and times
  nothing.  `typeset - - x=1` (zsh lists `$-`) still says `not valid in
  this context: -`.  `typeset +T` doesn't list `ZSH_EVAL_CONTEXT` (jfsh's
  isn't tied to `$zsh_eval_context`).  zsh decides havefiles before it
  expands the redirections, so `cmd < =(…)` runs in place and leaves the
  temporary file behind; jfsh forks and removes it (so `sh -c 'echo
  $SHLVL' < =(echo)` shows one level more than zsh).
- Tests: `BuiltinsM17b.*` (LastCommandRunsInPlaceOfAForkedChild,
  LastCommandOfMinusCRunsInPlaceOfTheShell, ZshSubshellAndTtyIdle,
  ZshArgzero, OutputBasesAndCBases, TimeIsACommand,
  TypesetTypeChangesAndTies, OptionsOfTypesetVariantsAndSetopt,
  ReviewRound1) and
  `VarsM17b.*` (SpecialsStaySpecial, AssigningUsername) in
  `tests/builtins_test.cpp`;
  `CompoundM14.SubshellInPipelineRunsInTheStageProcess` (the last command
  now runs in place of the stage), `MathM5Review6.WholeArraysInArithmetic`
  (zsh shows the tie) and `Specials.UnsetKeepsTheSpecialMeaning` (was
  UnsetLosesTheSpecialMeaning) updated to zsh's output.

**Phase 17c — done** (branch `jfsh-m17c-history-privileged`): 17b's
approving review's minors, the small leftovers, the History options and
PRIVILEGED, checked against zsh 5.9 (`zsh -f -c`, script files, `zsh -f
-i` on a pty with `$HISTFILE`, `print -s`, `fc -R`/`-W`).
- typeset after a name fails (zsh's errflag: every typeset_single error
  is a zerr): the rest are still declared and assigned, silently, a number
  value as 0 (zsh's matheval under errflag); a bad math value (`typeset -i
  a=1+`) leaves 0, ends the line and doesn't fail typeset.  An array value
  goes in only as its name is declared or as `typeset -T` ties it: not
  after a bad option, nor with -p, -f or -m (the executor's assigning
  loop after the builtin is gone).
- A read-only side of a user's tie changes type made anew, still
  read-only (and exported), a scalar's value carried to a number, the tie
  and the other side gone; with the other side read-only too, zsh's
  `read-only variable: OTHER` (status 0, the line ends).  `typeset -rT`
  makes both sides read-only after the scalar's value, so an array value
  is refused (`read-only variable: aa`); `typeset -T AA=x aa=(…)` is
  `only one tied parameter can have value`.  `typeset AA` and `typeset
  PATH` show a tie's scalar (read through its getter); a special array
  (`$path`, `$argv`, `$pipestatus`, `$fpath`, …) can't change type.
- `~[name]` and the `d` abbreviation from `zsh_directory_name` and
  `$zsh_directory_name_functions` (zsh's subst_string_by_hook: the first
  function that returns 0 with `$reply` an array; `$?` kept; `no directory
  expansion: ~[x]` under NOMATCH): `~[a/b]rest` (the name runs to the
  first `]`), in assignments after `:`; `%~`, `${(D)}`, `print -D` and
  `dirs` take a `d` reply longer than what the table saves.  Completion's
  `c` direction is left.
- CHASE_LINKS: `~user` is the real path of the user's home (zsh's
  xsymlink, for a home that doesn't exist the real path of what does).
- `autoload -w file` says zsh's `can't open zwc file: file.zwc` or, for a
  file that exists, `invalid zwc file: …`, status 1 (since M10z it reads the
  `.zwc` files jfsh's zcompile writes and marks their functions).
- `zsystem flock` locks closed on exec (not `-e`) keep the last command
  from running in place (zsh's fdtable_flocks: `ExecContext::flock_fds`).
- History: HIST_EXPIRE_DUPS_FIRST as zsh's putoldhistentryontop — when
  the history is full (HISTSIZE, and the file cut to SAVEHIST, which zsh
  does by reading it back into a history that size), an older copy of a
  line that comes again goes before the oldest line, found past at most
  `$SAVEHIST` unique lines (so with SAVEHIST 0 or 1 it changes little);
  room is made before a line comes in (prepnexthistent), loading and
  sharing too.  HIST_LEX_WORDS: lines read from a file (`fc -R`, the
  start; SHARE_HISTORY's reads always) are split at blanks for word
  designators, `!?str?:%` and insert-last-word unless it was set when they
  were read (zsh's histsplitwords).  HIST_SAVE_BY_COPY: every rewrite goes
  to `file.new` (owner and mode kept, `rewriting … would change its
  ownership`) renamed over the file under the lock; without it the file is
  rewritten in place (through a symbolic link).  HIST_NO_FUNCTIONS: a line
  whose first command is a function definition on its own (zsh's Z_SIMPLE
  list: no `&`, redirection, `!` or `time`) stays only until the next line
  (the interactive loop parses the line before the history write).
- History file writes as zsh's savehistfile: at exit (also with
  INC_APPEND_HISTORY/SHARE_HISTORY) what is left is appended, the exiting
  line too, then the file is read back to SAVEHIST and rewritten (as
  EXTENDED_HISTORY itself says, so SHARE_HISTORY's stamps go); without
  APPEND_HISTORY the whole list is written, not cut to SAVEHIST.  `fc
  -R`/`-W`/`-A` take the options as they are on that line.
- PRIVILEGED (zsh's run_init_scripts): `-p` or `setopt privileged` reads
  none of the user's files (`.jfshenv`, `.jfsh_profile`, `.jfshrc`,
  `.jfsh_login`, and as zsh 5.9's binary does no `.jfsh_logout`), the
  system ones still; `$PS4` isn't taken from the environment (zsh's
  PM_DONTIMPORT_SUID) nor exported; a set-user-ID or set-group-ID start
  turns it on; unsetting it (or `+p`) gives up the IDs as zsh's dosetopt
  (group, supplementary groups as root, user; its `unsetopt` messages);
  zsh/newuser isn't offered.  Not testable here as setuid.
- Found already working (tests added): HIST_IGNORE_SPACE keeps the line
  until the next one, so `!!` finds it (the M9 item); CSH_JUNKIE_HISTORY.
- The plan was wrong, zsh followed: CSH_JUNKIE_HISTORY makes a lone `!`
  (`!:2`, `!$`) the previous command rather than the last event looked at;
  `!x` stays a prefix search.  HIST_EXPIRE_DUPS_FIRST works on HISTSIZE in
  memory, bounded by SAVEHIST.  PRIVILEGED reads `/etc/zshenv` (jfsh's
  system `jfshenv`) as always; there is no `/etc/zshenv.privileged`.
  `$IFS` is never imported (already so), and nothing resets it on
  assignment.
- Matched zsh, deliberately not copied: `readonly BB bb` on a tie and then
  `typeset -i bb` leaves zsh with a half-made tie (`typeset -rT BB bb=0`,
  `typeset -ir bb=0`); jfsh leaves both as they were.  zsh 5.9's source
  sources `.zlogout` under PRIVILEGED, its binary (`/bin/zsh`) doesn't;
  jfsh follows the binary.  Unloading zsh/system closes jfsh's flock fds
  (zsh keeps them, still locked).  zsh's default lock is a `.LOCK`
  symlink (HIST_FCNTL_LOCK off); jfsh always takes an fcntl lock on the
  file, which both shells' fcntl locks see (so with a HISTFILE in a
  directory it can't write, zsh says `locking failed` and writes nothing,
  jfsh appends and then can't rewrite by copy).  A line that begins with
  a colon but isn't `: start:elapsed;` (`:x`, `: foo`, which jfsh builds
  before 17c wrote unescaped) zsh reads as an empty entry and writes back
  as an empty line; jfsh keeps it as it is (written back `\:x`), so such
  files lose nothing on upgrade, and drops an empty `: start:elapsed;`
  entry.  A file's last entry ending in a backslash right before the end
  of the file is kept (`foo\`); zsh's readhistline drops it.  A negative
  elapsed time (`: T:-3;`) is read as 0; zsh keeps -3.
- Review round 1: a shell waiting for the history file's lock follows a
  rewrite renamed over the path meanwhile (it locks again what the path
  names, so its lines aren't written to the unlinked file); an exit for a
  signal (SIGHUP, $TMOUT) only appends (zsh's HFILE_NO_REWRITE, also for
  `fc -p` histories popped then); trimming and reading are linear without
  HIST_EXPIRE_DUPS_FIRST and with it count copies once (200000 lines into
  HISTSIZE 10000: 0.03 s, 2.2 s with the option, zsh 0.05 s and 7.9 s);
  a read-only other side of a tie stops a change of type (`read-only
  variable: aa`, status 0, the tie kept); `typeset -rT CC cc=(x y)` has
  status 0; HIST_IGNORE_ALL_DUPS keeps the newest copy of lines read and
  in the exit's read-back; the file escapes a leading `:` (`\:`) and
  puts a blank after ending backslashes, and reads both back; a lock fd
  closed by a redirection (`exec {fd}>&-`) no longer stops exec in
  place (`ExecContext::flock_fds` holds the fds); a history file that
  can't be written is told at exit (`failed to write history file F:
  permission denied`; a read-only file is locked for reading, so a
  rewrite by copy still works, as zsh's).
- Review round 2: the file reader continues a line that ends in a
  backslash before its newline whatever the number of backslashes (zsh's
  readhistline), so `echo a \`⏎`b` survives the exit's read-back in every
  mode and `fc -R` (checked byte for byte against zsh with 1–3 backslashes
  before an embedded newline and at an entry's end, blanks after them,
  plain/append/inc/share/extended, `fc -W/-A/-R`, and loading zsh's file);
  a `: start:elapsed;` line is read as zsh's readhistfile reads it
  (numbers in base 0, blanks before them), other `:` lines kept (review
  round 3: files of earlier builds), and a line without a stamp is
  stamped with the time it was read (zsh's `stim = tim`); the copy renamed over the file is
  locked first, so the lock stays held until the save is done; a file of
  another owner says `-- skipped` under an APPEND_HISTORY kind of option.
- Tests: `BuiltinsM17c.*` in `tests/builtins_test.cpp`
  (ANameThatFailsSilencesTheRest, TiesAndSpecialArrays,
  DynamicNamedDirectories, ChaseLinksForAUsersHome,
  AutoloadZwcFilesAndFlockFds), `HistoryM17c.*` in `tests/history_test.cpp`
  (ExpireDupsFirstInMemory, ExpireDupsFirstCutsTheFile, SaveByCopy,
  LexWordsForLinesReadFromAFile, TransientEntriesAndCshJunkie,
  AWaitingWriterFollowsARename, NoRewriteOnlyAppends,
  IgnoreAllDupsAndEscapesInTheFile, ReadingABigFileIsLinear,
  BackslashesBeforeANewlineRoundTrip, ColonLinesOfEarlierBuildsSurvive) and
  `tests/interactive_test.cpp` (NoFunctionsKeepsADefinitionUntilTheNextLine,
  HangupAppendsAndFailuresAreTold),
  `PrivilegedM17c.*` in the new `tests/privileged_test.cpp`
  (NoUserStartupFiles, EnvironmentAndTheOption);
  `HistoryFile.B39ExtendedAndMultiLineEntries` sets EXTENDED_HISTORY
  itself (the exit rewrite writes as that option says).

**Left after 17c** (M17's open items, all bound elsewhere)
- (NOTIFY and the CHLD trap while the shell waits for a foreground job,
  and a timed job's doubled `suspended` line and `done time /bin/sleep N`
  after ^Z and `bg`: M19b.)
- (`time coproc …`, and `read -p`, `print -p`, `read -u p`, `print -u p`
  with a coprocess: M19a.  `typeset -n` namerefs: M19c.)
- zsh_directory_name's `c` direction (completing `~[`) is left to the
  completion work.
- `$REPORTTIME`/`$REPORTMEMORY` are looked up (two hash lookups) for each
  pipeline to decide whether to watch it; negligible next to a fork, so
  not cached.
- (`typeset -T PATH path=(…)` in a function and the `zshaddhistory` hook
  were done in M18.)

**Tests**
- `tests/builtins_test.cpp`, `tests/vars_test.cpp`, `tests/history_test.cpp`,
  `tests/privileged_test.cpp`. Expected outputs from `zsh -f -c`.

### M18. Default function library and `.zshrc` compatibility [share/*]

- Install `share/jfsh/functions/` (CMake cache `JFSH_FUNCTIONS_DIR`) with a
  subset of zsh's shipped function library: `Base/`, `Completion/`, `Misc/`,
  `Prompts/`, `VCS_Info/`, `Zle/`, `Zftp/`, `Zutil/`, `Chpwd/`, `MIME/`.
- Default aliases: `run-help` and `which-command` (all `zsh -f` sets up) are there since
  M9's review (`default_aliases()`); `history` is a builtin.
- `run-help` function dispatching to `man` or format-specific handlers;
  `run-help-git`, `run-help-sudo`, `run-help-svn`.
- `promptinit`, `prompt -l`, `prompt theme [args]` and a handful of bundled
  themes (`adam1`, `clint`, `fade`, `walters`, `redhat`, `bart`).
- `vcs_info` with git support at minimum (`hg`, `svn` optional):
  `zstyle ':vcs_info:*' …` keys, `$vcs_info_msg_N_`.
- `add-zsh-hook`, `add-zle-hook-widget` (compose the hook arrays
  `precmd_functions`, `preexec_functions`, …).
- `.zshrc` compatibility: the current `--zsh-compat-rc` opt-in becomes the
  default once M10–M16 are landed, with `--no-zsh-compat-rc` to turn it
  off. Read `/etc/zsh/zshenv`, `/etc/zsh/zprofile`, `/etc/zsh/zshrc`,
  `/etc/zsh/zlogin`, `/etc/zsh/zlogout` alongside the `jfsh*` ones.
- A shipped `jfsh/zsh-compat-check` shell script scans a `.zshrc` for
  constructs jfsh doesn't yet support and prints a summary.

**Tests**
- `tests/compat_rc_test.cpp`: a corpus of real-world `.zshrc` lines
  (oh-my-zsh, prezto, starship, powerlevel10k) parse and set the expected
  state.
- `tests/prompt_themes_test.cpp`: every bundled theme renders without errors.
- Manual-run suite: start jfsh under a fresh user with oh-my-zsh's default
  `.zshrc`; the prompt renders, Tab works, `git` completion works.

**M18 — done** (branch `jfsh-m18-compat`): M17's two leftovers, the
function library checked against zsh's, zsh's startup files read by
default, zsh-compat-check, and what running real `.zshrc` code turned up,
checked against zsh 5.9 (`zsh -f -c`, script files, `zsh -f -i` on a pty,
the same corpus files run by both shells).
- M17's leftovers.  `typeset -T PATH path=(…)` (any special pair) in a
  function: both sides are locals, and the outer values come back when it
  returns; a tied special's value is put back once its scope is gone, so
  its handler finds the outer array (`pop_scope`).  The `zshaddhistory`
  hook and `$zshaddhistory_functions` (zsh's hend): each line read, an
  empty one too, with its newline as `$1`, before it goes into the history;
  the first status that isn't 0 counts: 1 (or another) keeps the line only
  until the next one (HIST_TMPSTORE, not merged by HIST_IGNORE_DUPS), 2
  keeps it in memory but out of what is appended (HIST_NOWRITE, as
  HIST_OLD; a full rewrite writes it, as zsh's); `$?` kept, an error in it
  doesn't stop the line, but a hard one (`${x?}`, zsh's ERRFLAG_HARD,
  which hend doesn't clear) drops it, unrun and unsaved, `$?` as it was;
  `fc -p` there pushes a history that gets the line
  (and writes it with INC_APPEND_HISTORY and the like) and is popped unsaved
  once the line is in (zsh's pophiststack).
- The function library: it stays flat in `share/jfsh/functions` (1204
  files since M15, installed under `JFSH_FUNCTIONS_DIR`, the default
  `$fpath`); nothing looks up the zsh source tree's `Base/`, `Completion/`,
  … subdirectories (zsh installs them flat too, one directory per `$fpath`
  entry being only a packaging choice), so the plan's layout isn't needed.
  `run-help` (alias and function, with `getln`/`pushln` now builtins: zsh's
  `getln` is `read -zr` with -AclneE, `pushln` is `print -nz`),
  `run-help-git`/`-sudo`/`-svn`, `$HELPDIR` files and `-l`; `promptinit`,
  `prompt -l`, every theme `prompt -l` lists with its precmd hooks, `prompt
  restore`, theme arguments; `vcs_info` in a git repository (formats,
  `%s %b %r %S %u`, check-for-changes, branches, outside a repository);
  `add-zsh-hook` (`-d`, `-D`, `-L`, a bad hook) and `add-zle-hook-widget`
  (`-L`, `-d`, its `azhw:` widgets): all as zsh's, so no function was
  changed.  `prompt bart` itself works in both; what printed nothing in
  zsh was rendering its `$PS1` off a terminal (`zsh -f -c 'prompt bart;
  print -P "$PS1"'` never returns: zsh 5.9 loops, with `$COLUMNS` 0), so
  there is nothing to match: jfsh renders it.
- Found running the themes and the corpus: `zstyle -e` code that deletes
  its own style (promptinit's `prompt restore`) ran from freed code and
  lost its assignments (it runs from its own reference now);
  PROMPT_SUBST keeps `$?` across the prompt's substitutions (zsh's
  promptexpand restores lastval, so `%?` after a `$(…)` is the command's);
  a prompt that doesn't parse (an unclosed backquote or `$(`, where a
  backslash quotes neither) is left unsubstituted after `parse error`, as
  zsh's parsestr fails (adam2 without `8bit`); `${(kv)h[(I)pat]}` and
  `(i)` on an association give keys and values, `(v)` values (zsh's
  getarg; prezto's key_info loop); a script's (or standard input's) top
  level runs `preexec` before each command, `$1` empty, as zsh's loop does
  (not `-c`, not a sourced file; an `exit` there ends the script).  Its
  `$2`, the job text, keeps the blank after an assignment that ends a
  command, as zsh's gettext2 (`x=1 `, `typeset -i n=3 `, `a+=(p2) ; f`;
  `jobs` shows the same).  `%N(l…)` counts the column with the prompt
  wrapped at `$COLUMNS` (zsh's countprompt), as bart's time needs.
- zsh/rlimits' `limit` and `unlimit` (`limit coredumpsize 0` is a common
  `.zshrc` line), as zsh's bin_limit/bin_unlimit (and `pushln` drops a
  first `--`, as execbuiltin does for a builtin without options): names by prefix (or
  number), units (`h`/`m`/`:` for times, `k`/`M`/`G` for sizes,
  "unlimited"), showlimits' `%-16s` lines in kB/MB, `h:mm:ss`, `us`, the
  messages; without -s they set the limits of the commands the shell
  starts (zsh's limits[] against current_limits[]: `ctx.child_limits`,
  taken by every child in `enter_child` and by an `exec` in place in
  `leave_shell`), -s the shell's own too, `limit -s` alone all of them;
  `ulimit` reads and sets through the same table.
- `.zshrc` compatibility is the default: `--no-zsh-compat-rc` turns it
  off (`--zsh-compat-rc` is still accepted).  zsh's system files are read
  from `JFSH_ZSH_SYSCONFDIR` (CMake cache; empty: `/etc/zsh` when it is a
  directory, as Debian's zsh, else `/etc`, as macOS's and zsh's default
  build), with zsh's rules: `zshenv` always, even under `-f`/NO_RCS and
  PRIVILEGED (as zsh reads GLOBAL_ZSHENV); `zprofile`, `zshrc`, `zlogin`,
  `zlogout` with RCS and GLOBAL_RCS; the user's `.zshenv` … `.zlogout`
  with RCS and not PRIVILEGED.  At each step zsh's file comes first, then
  jfsh's, so a `.jfshrc` can change what a `.zshrc` did:
  `zshenv jfshenv .zshenv .jfshenv | zprofile jfsh_profile .zprofile
  .jfsh_profile | zshrc jfshrc .zshrc .jfshrc | zlogin jfsh_login .zlogin
  .jfsh_login`, and on logout `.zlogout .jfsh_logout zlogout jfsh_logout`
  (an `exit` in a logout file ends that file only).  The options are looked
  at before each file.  zsh-newuser-install isn't offered when there is a
  `.zshrc` (or another zsh file).  The tests that run the binary pass
  `--no-zsh-compat-rc` (macOS's `/etc/zshrc` sets `$PS1` and `$HISTFILE`).
- `share/jfsh/zsh-compat-check` (installed as `bin/zsh-compat-check`): a
  jfsh (or zsh) script that scans `.zshrc` and the like (by default the
  zsh startup files in `${ZDOTDIR:-$HOME}`) and prints `FILE:LINE: KIND:
  what` and a summary: unsupported (coproc and `print -p`/`read -p`
  until M19a, `typeset -n` until M19c, `setopt` of an unknown option, `zmodload` of a module
  jfsh doesn't have, what `jfsh -n` can't parse; `zcompile` and `.zwc`
  files until M10z) and no effect (`.zwc` files since M10z: zsh's are
  passed over; CORRECT, CORRECT_ALL, TYPESET_TO_UNSET from M19c until
  M19d (TRAPS_ASYNC, POSIX_TRAPS, POSIX_JOBS, AUTO_CONTINUE and AUTO_RESUME
  until M19b), only when turned
  on: `unsetopt correct` and `setopt no_correct_all` are fine); each command of a line
  (its words as `${(Z+C+)}` reads them, so a `#` in quotes is no
  comment); `-q` the summary only, `-s shell`; status 0, 1 when it found
  something, 2 for a usage error or an unreadable file.  Run by jfsh, it
  asks itself about options and modules (and parses with its own binary,
  from /proc or ps); run by zsh, it asks the jfsh `-s` names (or the one in
  `$PATH`) through `-f -c`, and with none says that options, modules and
  parsing weren't checked.
- Tests: `tests/compat_rc_test.cpp` (CompatRc: the four corpora, each run
  by the binary with zsh's output as the expected one, parsed with `-n` and
  passed by zsh-compat-check; the checker's findings and usage; preexec in
  scripts; PROMPT_SUBST parse errors and `$?`; hash subscript flags;
  zstyle -e deleting itself; vcs_info, add-zsh-hook and
  add-zle-hook-widget; run-help), `tests/prompt_themes_test.cpp`
  (PromptThemes: every `prompt -l` theme's prompts byte for byte as zsh's,
  rendered without errors but adam2's, `prompt restore`, arguments),
  `BuiltinsM18` (typeset -T of a special in a function, limit and unlimit,
  getln and pushln), `HistoryM18` (zshaddhistory on a pty, with `fc -p`),
  `Startup` and `Binary` (zsh's files and their order, NO_RCS, GLOBAL_RCS,
  PRIVILEGED, `exit` in them, the default and `--no-zsh-compat-rc`).  The
  manual-run suite is `tests/manual/zshrc_session.py`: an oh-my-zsh style
  `.zshrc` in a scratch `$ZDOTDIR` and a scratch git repository, jfsh on a
  pty: the prompt renders with the vcs_info branch, Tab completes a
  command and a file, `git checko<Tab>` and a branch complete, the
  aliases are there, zsh-compat-check passes (it runs under zsh too).

**Left after M18**
- Prompt attributes from the terminal's capabilities: zsh's `%B %U %S` and
  their ends are terminfo's (`md`, `us`/`ue`, `so`/`se`), so `TERM=dumb`
  (or none) gives nothing and vt100 `\e[m`; jfsh always sends the ANSI
  ones (colours are ANSI in both).  Seen in run-help's "Press any key"
  line.
- A `<` or `>` inside a word's parentheses ends the word in zsh's lexer
  (`echo a(b>c)` is `parse error near )`, `[[ a == (b>c) ]]` `parse error
  near >`); jfsh's keeps it in the glob group.  Only wrong input reaches
  it (adam2's prompt with its backquote closed by PS2's, `print -P
  "$PS1$PS2"`).
- After a PROMPT_SUBST parse error zsh prints what its lexer left of the
  string (adam2's whole `$PS1` comes out empty); jfsh prints the string
  as it is, its backquotes' backslashes dropped.
- `(q+)`, `(q)` and friends in the C locale: zsh takes a byte ≥ 0x80 as
  printable when the C library's isprint says so (macOS), so it is left
  as it is (or `\M-…` half-way through a UTF-8 sequence); jfsh quotes it
  as in a UTF-8 locale.
- `add-zsh-hook -L` (and `typeset` of several names) list in zsh's hash
  order; jfsh's are sorted (as everywhere, M10).
- `x=2 &` (assignments alone in the background) is `parse error near &`
  in zsh 5.9; jfsh runs it.
- zsh-compat-check reads only the files it is given (oh-my-zsh.sh and
  plugins it sources aren't followed) and looks at single lines.
- `limit -h` without -s lowers a hard limit in the table only, as zsh's;
  `$MACHTYPE`/`$OSTYPE` are jfsh's own build's (clint's prompt shows them).
- `$COLUMNS` and `$LINES` are zsh's integer specials from the start
  (`typeset -i10 COLUMNS=0` off a terminal, `export -i10` from the
  environment); jfsh sets them only on a terminal, as scalars.  Making them
  always there needs `print -c`, the completion listing and the editor to
  take 0 as "no width" first (zsh's zterm_columns).

### M19. Coprocesses, fd allocation, named references, async traps [exec/*]

**Phase 19a — done** (branch `jfsh-m19a-coproc`): coprocesses and `{name}`
fd allocation, checked against zsh 5.9 (`zsh -f -c`, script files, `zsh -f
-i` on a pty; about 110 coprocess and 120 fd probes, the same output but
for pids, times and the differences below).
- The plan was wrong, zsh followed: zsh has one coprocess at a time, its
  pipes in `coprocin`/`coprocout` (no `$COPROC`, no named coprocesses, as
  bash has); a new `coproc` closes the pipes of the one before, which then
  sees the end of its input.
- `coproc` is a reserved word before a sublist's pipeline, instead of `!`
  (zsh's par_sublist2: `coproc ! x`, `! coproc x`, `a | coproc b` and
  `x=1 coproc` are parse errors), also after `&&`/`||` and in `time
  coproc` (WC_SUBLIST_COPROC; `time coproc` keeps which came first in the
  `!` bit, `coproc time` is the coprocess's own WC_TIMED); alone (`coproc`,
  `time coproc`, `coproc nocorrect`) it runs nothing, status 0, and the
  coprocess there is stays.  `! ;` and `!` before a newline are a negated
  null command (status 1), as zsh's.  Function text shows it as written.
- The pipeline runs in the background on two new pipes (moved above 9,
  close-on-exec), its first stage reading the shell's `coproc_out` and its
  last writing `coproc_in` (`Executor::exec_coproc`, the stages' ends in
  `mAsyncIn`/`mAsyncOut`); status 0, `$!` its last process, a job (`jobs`
  names the pipeline without `coproc`; `wait`, `kill %1`); `&` changes
  nothing and `&|` doesn't disown it (zsh's coproc sets Z_ASYNC).  The
  shell's forked children that stay shells keep the pipes (a subshell, `$(
  )`, a background job, the coprocess itself: a `coproc { while read …; }`
  never sees the end of its input, as in zsh); commands they run don't
  (zsh closes them before execve).
- `print -p`, `print -u p`, `read -p`, `read -u p` (-p before -u N, also
  for -k and -q), `>&p`, `<&p` (`p` from an expansion too), `exec 3>&p`,
  `{fd}<&p`; read at the end of the coprocess's output (not -k/-q, as zsh)
  closes both pipes, after which there is none (`-p: no coprocess`).
  `>&N` refuses the coprocess's fds; `{fd}>&-` may close them.
- `{name}` fds number as zsh's: jfsh keeps fds where zsh keeps its own and
  none elsewhere.  The signal self-pipe moved from 10/11 to the highest
  free fds below the open-file limit (1024 at most); -c keeps /dev/null and
  a script keeps its file open above 9 (zsh's SHIN), `.`/`source` and the
  startup files keep theirs while they run, and a shell that isn't
  interactive keeps its terminal open (zsh's SHTTY), all refused by `>&N`
  and `{fd}>&-` as the shell's.  (`exec {a}>/dev/null {b}</dev/null` gives
  11 12 for -c without a terminal, as zsh; 12 13 before.)
- `{name}` redirections: here-documents (`{fd}<<E`, `<<-`), `{fd}&>file`,
  `{fd}&>>file`, `{fd}>&file` (standard error goes there too, its copy
  made first, as zsh's dfil); the parameter set as zsh's setiparam (an
  integer when new or an array or association, its type kept otherwise);
  any identifier characters (`{9}` sets $9, `{1a}` is `not an identifier`
  when run); a read-only parameter (`can't allocate file descriptor to
  readonly parameter`, `can't close file descriptor from readonly
  parameter`); NO_CLOBBER keeps a parameter holding an fd a `{name}`
  opened (`can't clobber parameter a containing file descriptor 11`, with
  zsh's extra errno-0 message for a read); `{fd}>&-` reads the parameter
  as zsh's zstrtol (base 0, blanks, `16#c`; a bad base is zsh's error and
  ends the line); `{fd}<&word` ends the line; `{fd}>&N` refuses the
  shell's fds.  `{name}>` is a simple command's only: in command position
  its `{` opens a group (`{a}>/dev/null` runs `a`), also after leading
  redirections; after assignments or `nocorrect` it is a parse error near
  `{`, and after a compound command near `{` or, after `fi`/`done`/`end`,
  near `{a}` (zsh's lexer state there).
- Found already working (tests added): `{fd}>file`, `>>`, `<>`, `<<<`,
  `< <(…)`, `>&N`, closing, a fd kept after a non-`exec` command (also a
  function's), `{a}2>` is a word and `2>`.
- Also: the .zwc format changed (ZWC_FORMAT 2: the sublist flag bits);
  zsh-compat-check no longer reports `coproc`, `print -p` and `read -p`.
- Matched zsh, deliberately not copied: zsh's coprocess fds are in its
  fdtable as unused, and once `max_zsh_fd` has shrunk below `coprocout`
  zsh lets `>&N` duplicate it and a `{fd}>&-` closing it leaves `print -p`
  writing to the closed fd (`bad file number: 14`); jfsh refuses `>&N` for
  both pipes and forgets a pipe closed so (`-p: no coprocess`).  A
  `{fd}>&-` of a negative number says `bad file descriptor` (zsh prints
  whatever errno was left, often `no such file or directory`).  zsh frees
  an fd a `{name}` opened in the last stage of a pipeline (`echo x | {
  exec {e}>/dev/null }`) once the pipeline is done; jfsh keeps it.
  Multibyte parameter names (`{é}`) are taken, but `$é` is not jfsh's yet.
- Review round 1:
  - `.`/`source` and a script read their file from the one fd they keep
    (`read_file_keep`), so a fifo is opened once (it hung).
  - `{name}` before a redirection with blanks between (`echo {a} >f`), as
    zsh's par_simple takes the word; `echo {a} 2>f` and `{a} <(cmd)` stay
    words.
  - The redirections after a `{name}` one are expanded as they are applied
    (`Redirection::expand_late`), so `exec {fd}>f 2>&$fd` sees the fd; an
    error there ends the line as one before running would.
  - Before `&` a `&&`/`||` chain runs in the shell and only its last
    pipeline in the background, without its `!` (zsh's execlist gives just
    that one Z_ASYNC): `cd /tmp && cmd &` changes the shell's directory, a
    coprocess anywhere in the chain is the shell's, `false && x &` leaves
    $? 1, `! cmd &` runs cmd as it is (M2's "`wait $!` after `cmd1 && cmd2
    &`" item).  `time coproc cmd &` is a timed job forked whole (zsh's
    WC_TIMED), so its coprocess isn't the shell's.
  - Redirections may come before any compound command (`>f { … }`,
    `2>/dev/null if …`, `>f [[ … ]]`), as zsh's par_cmd: they stay in
    front of it (`Parser::par_compound`); this was a parse error before.
  - `read -u p -u 0` reads fd 0: the last -u counts and only -p beats it.
  - Under a low open-file limit (fewer than 10 fds above 9) the signal
    pipe stays below 10 (round 2: on the highest free fds), moved out of a
    redirection's way
    (`SignalManager::vacate`); a shell pipe (a pipeline's, the
    coprocess's) that can't go above 9 stays where it is; a coprocess
    whose pipes can't be made runs as a plain background job (zsh's
    fallback, with its `pipe failed` message).  With `ulimit -n 12`/`13`
    jfsh's coprocess works where zsh's movefd leaves it half made
    (`-p: no coprocess`, `cat: stdin: Bad file descriptor`).
  - A construct longer than a sublist's skip (2^20 - 1 words, about
    200000 commands in one `{ … }`) is `program too large` instead of
    being miscompiled; zsh runs it.  (`|` pipelines of more than 255
    stages are left as they were.)
  - Also deliberate: `{x}>&-` of the coprocess's input makes `read -p` say
    `-p: no coprocess` where zsh reads the closed fd (status 1, no
    message).
- Review round 2:
  - Redirections before a named function's definition are the
    function's, shown after its `}` (`>f function g { … }`, `>f g() …`,
    `>f g h() …`; zsh's execcmd_exec passes them to execfuncdef as
    redir_prog): the parser takes them out and puts them with the body's
    own (`Parser::LeadRedirs`, the `{ … } redirs` body form), before any
    written after `}`; before an anonymous function they stay the call's.
    `>f time { … }` is taken too.
  - `time coproc cmd &`'s job text keeps `coproc`.
  - Out of fds for a `{name}` (a low limit), zsh's `cannot moved fd 3:
    too many open files`, which ends the line; the signal pipe goes on the
    highest free fds below 10 then, so the fd zsh names is the same.
  - Deliberate: after `time coproc cat` (in the foreground) zsh's
    coprocess is job 2 (the `time` takes job 1) and its time is reported
    when its pipes are closed; jfsh's is job 1, timed until it ends.
    Ctrl-C during the first part of `a || b &` (on a terminal) ends the
    line in jfsh; zsh still forks `b`, which dies at once of the
    interrupt it inherited (`[1]  + exit 130`).  `x=1 >f g() …` is a
    parse error near `(` (zsh `()`).
- Review round 3: under a low limit the signal pipe sits below 10, so
  every place that puts something on an fd the user names moves it out
  of the way first (`dup_onto` in modules/support.h: `sysopen -u`,
  `zsocket -d`, `ztcp -d`; `SignalManager::vacate` in SavedFds' save and
  restore and before `{x}>&-` closes), and every place that reads, writes
  or watches one treats the pipe's ends as closed, as they are to zsh,
  which has no such pipe: `print -u N` (`bad file number: N`), `read -u
  N` (status 1), `sysread -i`/`-o`, `syswrite -o`, `sysseek -u` (status
  2, `user_fd`), `zselect` (`error on select: bad file descriptor`);
  `>&N` and `{x}<&N` refused them already.  Audited and left: `zle -F
  fd` watches without reading (zsh polls a closed fd there too), the
  pipeline and process-substitution dup2s go onto 0-2, zpty and zftp
  move their fds above 9, `systell` on the pipe is -1 like a closed fd's.
  Not in scope, seen while probing: `print $(( systell(55) ))` gives
  `bad option: -1` (print reads `-1` as options; zsh prints it), and
  `zselect` on a closed fd says `error on select` where zsh, past its fd
  limit or with poll, can return 1 silently.
- Review round 4, and a sweep of fd-using commands (redirections of
  builtins, groups, if/for, functions and external commands, MULTIOS,
  `exec N>`/`N<&M`/`N>&-`, `{name}` opening and closing, coproc,
  `<(…)`, here-documents and strings, `$(…)` and subshells, sysopen,
  zsocket, ztcp, print/read -u, `[[ -e /dev/fd/N ]]`) at `ulimit -n`
  11-18, 20 and the default, each followed by a trapped signal and a
  background job, against zsh:
  - The signal pipe's place is chosen in one place (`copy_to_its_place`):
    the highest free fds below the limit, or under a low one 9 down to 3;
    `vacate` moves it there first and, with no fd left at all, drops it
    until a signal is next caught (the handler then writes nowhere).  A
    restore that closes an fd leaves the pipe alone when it has moved
    there (it closed the read end before: SIGPIPE killed the shell).
  - A redirection copies the fd it replaces away before it opens anything
    above 9, as zsh's addfd: the opened fd is put straight on it (only one
    kept for a MULTIOS stream moves above 9, below 10 when it can't), and
    one that took the closed fd's own number is noted as closed.  An fd
    that can't be copied is zsh's `cannot duplicate fd N: …`, which ends
    the line, the fd left as it was (no more redirections without a way
    back); a close that can't copy closes all the same, as zsh's.  In a
    forked child whose command is the last (EF_NOFORK: a pipeline stage,
    a lone background job) and an external command's child nothing is
    copied, as zsh's forked child saves nothing.
  - `read -u N -q` on a pipe end is read's end of input (2), and
    `/dev/fd/N` of one is no file to `[[ ]]`/test.
  - Deliberately different, all where zsh's movefd can't go above 9 and it
    runs on with a -1 fd (`write error: bad file descriptor`, lost output,
    `cat: stdout: Bad file descriptor`, `-p: no coprocess`): jfsh keeps
    such a pipe or MULTIOS fd below 10 and works (coprocesses at 11-14,
    `<(…)` and `$(…)` at 11-12, MULTIOS and stage redirections at 12-16).
    At 11-13, where both fail, the messages can differ (zsh's own is often
    lost to the fd it couldn't set up).
- Review round 5:
  - The line editor asks for the signal pipe's read end before each wait
    (`Editor::set_wake` takes a getter; `SignalManager::wake_fd_now`
    makes the pipe again if `vacate` dropped it): it kept the fd it was
    given, so after a redirection moved the pipe under a low limit it
    spun on a stale fd and stopped reading keys.  The other users of the
    pipe read its fds afresh each time (read's wait, the handler, the
    drain, a child's reset); the zle -F, zselect, zpty and socket polls
    watch only the user's fds.
  - A forked child that keeps its redirections (`SavedFds::permanent`)
    still waits for its `>(…)`/`<(…)` processes and MULTIOS copies, the
    fds it redirected closed first so they see the end of their input
    (they were dropped: `echo z > >(sleep .3; cat >h) & wait` ended
    before h was written).  Checked against zsh and main for builtins,
    functions, groups, loops, coprocesses and external commands in the
    background and in pipelines.
  - `SavedFds` lost its unused `fail` and its move operations.
- Tests: `CoprocM19a.*` in the new `tests/coproc_test.cpp`
  (PrintAndReadThroughTheCoprocess, WhatACoprocessRuns, ParsingAndText,
  StatusJobsAndTheEnd, NoCoprocess, ChildrenAndCommands, ReadOptions,
  InTheBackground), `FdallocM19a.*` in the new `tests/fdalloc_test.cpp`
  (NumbersAsZshGivesThem and CoprocessFdsAndLimits, run as the binary
  without a terminal; FifoInput, Forms, TheParameter,
  BlanksAndLaterRedirections, OnlyASimpleCommandsRedirection),
  `Zcompile.RedirectionsBeforeACompoundCommand`,
  `Interactive.TheSignalPipeMovedByARedirection`,
  `FdallocM19a.ProcessSubstitutionsInTheBackground`,
  `Parser.ProgramTooLarge` (`CompoundM4Review.LongAndDeepConditions`
  nests 200000 deep now: 300000 is too large), `Parser.CoprocMarksTheSublist`
  (replacing `Parser.UnimplementedConstructsFailClearly`),
  `CompatRc.CompatCheckFindings`/`CompatCheckUsage` and
  `Zcompile.LoopsNeedNames`/`SerializedFormIsStable` updated.

**Phase 19b — done** (branch `jfsh-m19b-jobs-traps`): job control and
the job and trap options, checked against zsh 5.9 (`zsh -f -c`, script
files, and `zsh -f -i` on a pty driven with keystrokes: about 60 pty
sessions and 80 non-interactive probes, the same output but for pids,
times and the differences below).
- A job stopped inside a command the shell runs itself (a loop, `{ }`,
  `if`, a function, a timed pipeline, the shell's last stage of a
  pipeline) makes the rest of that command a job of its own, as zsh's
  superjob (execpline's list_pipe fork): `Executor::fork_rest` forks a
  shell that stops itself in a group of its own; the parent ends the line
  ($? 128 + the stop signal) and keeps it on the stopped job
  (`Job::super_pid`, `super_text`, `super_procs` for the stages of a
  pipeline whose last stage it was).  The job shows as itself until its
  processes are done; then (`JobTable::sub_done`, zsh's handle_sub) it
  turns into that shell's job, text the top pipeline's last stage (with
  `time`), the shell continued with the terminal when in the foreground,
  or killed with the signal that killed one of them.  The forked shell is
  a subshell without MONITOR or INTERACTIVE, $? the stop's (146), and
  leaves with 0 once the top pipeline is done (zsh's `_exit(0)`) unless
  it runs `exit`.  Reported as zsh: no newline and one line for the
  stop, but a timed job's own line first; `fg` of it and another ^Z twice;
  `kill %1` reaches both (`signal_job`); `bg` leaves it to be reported
  running by `wait` (`JOB_BGSUPER`); `disown` keeps it until the shell is
  continued (zsh's STAT_DISOWN, `JOB_DISOWNLATER`).  A fork that fails is
  zsh's `job can't be suspended`, and the job goes on.  A command forked
  in a function has no job text (zsh's `!sfcontext`: `jfsh: suspended  `,
  `sleep 1 | `).  The stop ends the line as a stop, not an error
  (`ExecContext::line_suspended`), so a loop around keeps its status
  (`loop_status`: `for …; do sleep 5; done` and ^Z leave $? 146; a stop
  in a while's condition the body's 0, as zsh's execwhile).  The job's
  own slot stays taken until it is done (zsh's subjob, `JOB_SUBSLOT`), so
  the next one is job 3.
- NOTIFY and traps while the shell waits for a foreground command: the
  waits are woken by any signal (`SignalManager::wait_or_signal`,
  sigsuspend with every signal held from the look at the child on, and a
  signal that came since the last wait, before the caller's checks,
  ending the next at once; as zsh's signal_suspend), and
  a SIGCHLD reaps the other jobs' own processes
  (`Executor::background_changed`, not a process or command
  substitution's): under NOTIFY each change is reported at once and the
  CHLD trap runs then, also without job control; `read` reports them as
  it waits.  The 17c and M14 items.  TRAPS_ASYNC was already done (M12).
  The CHLD trap no longer ends a `read -t` (as a timeout, status 1, with
  what was typed then run as a command): zsh exempts SIGCHLD and the read
  goes on, holding the job's report and the CHLD trap until it is done
  (zsh's read_poll; `SignalManager::drain_wake`, builtin_read's
  HeldChld); a read without -t has them as the job ends; other trapped
  signals still end a `-t` read (on main too).
- Job slots as zsh's execpline takes them: each pipeline being run holds
  one (`JobTable::reserve`, a number in `mHeld`, no job in the table
  until alloc takes it; `Executor::mSlots`), which its job, if it makes
  one, is; so a job started inside a loop, `{ }`, `if`, a function or a
  subshell is numbered after the pipelines around it (`f() { sleep 1 & };
  f` is job 2, `(for …; do sleep 1 & done)` job 3), and a superjob takes
  the top pipeline's slot (`JobTable::move_to_super`).
- The current and previous jobs (`%+`, `%-`) move as zsh's spawnjob,
  update_job, printjob and bin_fg move them: a background job doesn't
  take a stopped job's place; `fg`/`bg` shuffle the marks before the job
  line (`JobTable::resuming`); a deleted current job gives way to the
  previous one (not after `disown`, zsh's deletejob); the previous mark
  may rest on a running pipeline's slot, never on the one being run
  (zsh's thisjob); the job builtins first run zsh's setcurjob
  (`check_current`); `%1 &` leaves the mark on the slot it would have
  had (`spawned_nothing`).  `fg` in a loop no longer ends the loop when
  the job stops again: what comes next goes on, as after zsh's bin_fg.
- `wait` reaps every child that ended with the SIGCHLD it takes (a
  stopped job `kill`ed with it was left unreaped, `you have suspended
  jobs`), and a job that was stopped and ends meanwhile is reported then.
- AUTO_RESUME: a lone word with no redirection, not in a pipeline or a
  forked job, that begins a job's first command runs `fg` with it (zsh's
  findjobnam, `JobTable::named`).  AUTO_CONTINUE: `disown` of a stopped
  job continues it first, as `bg` does.  A first word starting with `%`
  is `fg` (`%1`), `bg` before `&`, `disown` before `&|` (AUTO_CONTINUE on
  for it), run in the shell, $? 0 for the background ones.
- POSIX_JOBS: `fg` and `bg` show just the job text; a foreground `( … )`
  keeps job control (its jobs in groups of their own, the terminal handed
  on: `child_reset`'s keep_job_control) and MONITOR.  Every other subshell
  has MONITOR off (zsh's entersubsh), and a table of its own as zsh's
  clearjobtab leaves it: job 1 its own, its jobs counted from 2 and not
  made current, the current and previous numbers the parent's
  (`JobTable::enter_subshell`); `[N] pid` isn't shown there.  Without
  POSIX_JOBS a subshell of a shell with MONITOR keeps a copy of its jobs
  (`ExecContext::parent_jobs`, zsh's oldjobtab, superjobs in it shown as
  the forked shell's with the whole command, `as_superjobs`) that `jobs`
  lists and job specs name until it starts a job of its own; `kill %1`
  finds them and signals nothing, as zsh's killjb on its own table;
  `wait %N` and `disown` say `can't manipulate jobs in subshell`
  (`jobs_copied`, set also when there were none).  In a subshell `wait
  %1`, and under job control (POSIX_JOBS) `jobs %1` and `kill %1`, name
  its own job 1 and find nothing there (`own_slot`).
- PROMPT_SP comes before the job notices and precmd (zsh's preprompt,
  `Editor::prompt_sp`), not after them.
- Anonymous functions: `{` is a word among the arguments (`() { … } a {
  b`, a parse error before); the rest (`$0`, scoping, `always` after
  `return`, `function { }`) already matched.
- Found already matching (tests added or kept): `jobs -l` with each
  stage's pid; `cmd | ( body )` doesn't fork twice (M17's EF_NOFORK), also
  with a trap set; `time` and $REPORTTIME per pipeline ($REPORTTIME and
  $REPORTMEMORY are looked up per pipeline, as zsh per job); POSIX_TRAPS;
  the CHLD trap doesn't run for a foreground pipeline's stages; a USR1 trap
  during a foreground command with and without TRAPS_ASYNC.
- zsh-compat-check no longer reports TRAPS_ASYNC, POSIX_TRAPS,
  POSIX_JOBS, AUTO_CONTINUE and AUTO_RESUME.
- Not copied: zsh's `jobs` in `true | { sleep 1 & jobs }` lists the
  pipeline's finished `true` (`[1]  - done  true`); the `-` mark after
  some sequences (`fg` of a superjob stopped in an `if` after a job was
  killed shows `-` in zsh) follows zsh's slots for commands that fork
  nothing, which jfsh doesn't keep.  In a forked child zsh's numbers
  depend on whether the child's command went through an execpline of its
  own: `{ … } &`, `for …; done &` and `$(true; { sleep 1 & jobs })` give
  zsh's job 2 where jfsh's every pipeline takes a slot (3, or 4 for `{
  true; { sleep 1 & jobs } } &`); with MONITOR, a pipeline stage's `{
  sleep 5 & jobs } | cat` lists `[1]  + running` in zsh, `[2]    running`
  in jfsh (as it is without MONITOR in both).  Under POSIX_JOBS `kill %1`
  in a `( … )` kills the subshell itself in zsh (its job 1's group is its
  own); jfsh's finds nothing to signal.  `kill` of a stopped superjob:
  zsh reports it `running` with the stopped command's text and leaves
  the forked shell stopped; jfsh's ends.  `fg` of a superjob whose
  stopped job is a pipeline (`for …; do sleep 5 | cat; done`), then ^Z:
  zsh doesn't stop it (no prompt until the pipeline ends, its job
  numbers and marks then askew); jfsh reports it suspended (twice, as
  any superjob's job stopped again) and gives the prompt.
- Deliberately different: ^Z in a POSIX_JOBS `( … )` hangs zsh (the
  subshell waits for the stopped job for ever); jfsh reports it there and
  goes on.  `kill %1` of a superjob stopped in a function's pipeline
  (`f() { sleep 30 | cat }`) leaves zsh's job running and listed; jfsh's
  ends.  Jobs reaped together are still reported in job order (zsh's
  order, and so the marks shown, follow the reaping).
  A superjob stopped inside the last stage of a pipeline nested in another
  one takes only the innermost pipeline's stages.
- Review round 1: a stop inside a loop left $? 1 (the loop took the
  abort for an error; `line_suspended`); the CHLD trap ended `read -t`;
  wait_or_signal held only SIGCHLD before suspending, so a signal coming
  just before could wait for the job (all are held now, and one since
  the last wait ends the next); the held job slots are numbers, not jobs
  in the table (a loop's commands cost no more than before); the
  stopped job's slot stays taken (zsh's subjob); a subshell's copy of
  the jobs shows superjobs whole, `wait %N`/`disown` refuse there and
  `%1` names its own job as zsh's; the tests that wait on fifos are
  bounded; ExecContext's new members moved to keep its padding.
- Review round 2: a superjob stopped in the shell's last stage of a
  pipeline whose earlier stages are gone now gets the shell as its group
  leader, with the terminal (zsh's handle_sub `cp`: ^C and ^Z after `fg`
  hung); its text is the whole pipeline's (`true | for …`), a stop shows
  each stage's state (`done  true |` / `suspended  while …`, the stop
  line as format_foreground); `wait %1` waits for its shell (each running
  process looked up afresh); `fg`/`bg` mark its stages running again
  (`Job::continued`); $pipestatus keeps the stopped pipeline's when the
  commands around it end (`line_suspended`); with stages still running
  zsh's previous mark rests on the stopped job's own slot, so `fg`/`bg`
  show it with `-` (`previous_is_subjob`); `read -t` holds SIGCHLD;
  $jobstates, $jobtexts and $jobdirs in a subshell read the copy of the
  jobs; the -c tests run in a process group killed at their deadline;
  `Job`'s members regrouped (240 to 232 bytes).
- Review round 3: a CHLD trap run inside a foreground wait let another
  trapped signal's trap run at its commands' boundaries (without
  TRAPS_ASYNC; its `return` was lost): those wait for the job now
  (`Executor::mHoldTraps`, handle_signals sees only SIGCHLD then);
  `wait %1` of a superjob reported done meanwhile gives its shell's status
  (`exit 7`); the superjob is current once its shell goes on (zsh's
  handle_sub); a `-t` read ended by another trap runs that trap before the
  held CHLD one, and takes its wake before looking (no lost wakeup);
  $jobstates shows a superjob's stages and shell.  Fixed too, though
  main had them: a trap that runs while a `return` is on its way out (a
  trap's `return` ended a `read`) runs its commands, the return kept aside
  (zsh's dotrapargs), so the CHLD trap isn't lost there; a stopped
  command's process has its text ($jobtexts); at the prompt NOTIFY's done
  line comes before the CHLD trap.
- Review round 4: the CHLD trap's hold on the other traps follows zsh's
  trap queueing further: a child forked meanwhile takes it along only
  until its first wait for a command ends (a `{ trap … TERM; while :; do
  /bin/sleep 0.1; done } &` the CHLD trap started never ran its TERM trap
  and couldn't be stopped); a wait the CHLD trap itself makes lets the
  held traps in as it ends, and the rest of the outer wait runs traps as
  they come (`begin/end_foreground_wait`, `mHoldReleased`, as zsh's
  unqueue_traps); traps that run while waiting (that, or TRAPS_ASYNC) come
  before the CHLD trap for jobs that ended with them (`while_waiting`: a
  USR1 trap's `return` gave 0, 3 or was lost); a trap keeps a function's
  `return` from a trap before it aside too (`mTrapReturned`); an `exit` in
  a trap run while waiting leaves at once, the job left be (zsh's zexit;
  on main under TRAPS_ASYNC too).
- Review round 5: an `exit` in a trap run while waiting leaves at once
  only outside a function (in one zsh's exit_pending waits for the job
  and the function to end: `jfsh` left at 0.2 s); a trap run inside
  another after that one's `return` puts `return_forced` back too (the
  outer `return` was dropped: the e2.sh race, rv19be/r8.sh, r9.sh, also on
  main); the shell fork_rest forks keeps its count of the waits it goes
  on through; a command waited for without a job keeps its status when a
  trap's reaping takes it first (`JobTable::expect`; `waitpid: No child
  processes` under TRAPS_ASYNC, rv19be/e4.sh).
- Tests: `AsyncTrapM19b.*` in the new `tests/async_trap_test.cpp`
  (ChldTrapRunsWhileTheForegroundCommandRuns,
  NotifyReportsDuringAForegroundCommand, NotifyReportsWhileReadWaits,
  TrapsAsyncDuringAForegroundCommand, ReadTimeoutGoesOnAfterTheChldTrap,
  OtherTrapsWaitWhileTheChldTrapRuns, ChldTrapRunsWhileATrapsReturnIsPending,
  TheChldTrapsHoldEndsWithItsWaits, ExitInATrapWhileWaiting,
  ATrapInsideAnotherAfterItsReturn),
  `InteractiveM19b.*` (TheRestOfAStoppedCommandIsAJob, PipedSuperjobs,
  StatusAfterAStopInALoop, FunctionsTimeAndKill,
  TheRestInTheBackground, AutoResume, AutoContinueAndJobWords,
  CurrentAndPreviousJobs, JobsInSubshells, FgInALoop), `JobsM19b.*`
  (SubshellJobTables, JobWordsAsCommands,
  JobsStartedInsideCommandsAreNumberedAfterThem); the pty driver moved
  to `tests/pty_rig.h`; `Interactive.JfshrcHooksAndPromptReload`
  (PROMPT_SP before precmd), `InteractiveM14Review.
  JobBuiltinsScanJobsUnderNoNotify` (`{ sleep .1 & }` is job 2, as zsh's)
  and `CompatRc.CompatCheckFindings` updated.

**Left after 19b** (the rest of M19's plan below, for later phases)
- (`typeset -n` namerefs: done in 19c, below.)
- (The trap, signal and job-timing items: done in 19e, below, or recorded
  there under "Not copied": the CHLD trap's output at the prompt after a
  NOTIFY line; `exit` in a trap during a foreground wait with no other
  job (rv19be/i2); a signal during a trap's builtins (rv19be/r7.sh,
  r4.sh: already so, the probes' differences were timing); TRAPS_ASYNC's
  rv19be/e4.sh and e5.sh–e8.sh (not copied); SIGINT held while a CHLD
  trap runs (rv19bd/s.sh); the current mark after a backgrounded piped
  superjob (rv19bc/p16); and the minor findings of 19b's review.)

**Phase 19c — done** (branch `jfsh-m19c-namerefs`): named references
(`typeset -n`), with zsh 5.10's semantics (zsh 5.9 has none: `bad option:
-n`).  The reference is zsh's master sources (Src/params.c, builtin.c,
subst.c, Modules/parameter.c, Doc/Zsh/params.yo, expn.yo, builtins.yo;
read only, not built or run) and its Test/K01nameref.ztst: about 120 of
its cases, run in a function as ztst runs them, give K01's output but for
what is listed under "Left after 19c".
- Model, as zsh's: PM_NAMEREF, the value is the name referred to (empty
  for a placeholder), `base` the scope that name was found in when it was
  set, PM_UPPER for -u.  `ParamTable::lookup`, `lookup_raw` and
  `lookup_noget` follow references (zsh's getnode), the new `lookup_ref`
  doesn't (getnode2); `resolve_ref` is resolve_nameref_rec (each name
  found among the parameters of that name: the outermost still in the
  bound scope, or with -u the first below the reference's own scope;
  zsh's upscope); `assign_target` says what an assignment acts on (the
  parameter, a placeholder, or the name to create); `bind_ref` is
  setscope (the base, `NAME: invalid self reference` which unsets the
  reference, WARN_NESTED_VAR's `reference R in enclosing scope set to
  local variable V`, ksh's `global reference cannot refer to local
  variable`); a reference bound to a local of a scope inside its own is
  bound again when that scope ends (zsh's scoperefs: `mScopeRefs`,
  `rebind_refs`; an error there ends the line with status 1).
- Assignment through references (set_scalar, set_array, set_slice, the
  executor's elements and numbers, arithmetic, read, print -v, `+=`,
  ${ref::=x}): the parameter referred to, wherever it is; one a local
  hides keeps its type (`can't change type of hidden variable: V`); a
  name not defined is made global; a placeholder takes the name assigned;
  an array for a placeholder is `R: can't change type of a named
  reference`, zsh's zwarn (status 1, the line goes on:
  `ErrorKind::Warning`, `Executor::AssignResult`,
  `ExecContext::assign_failed`); a -u reference with nothing
  below fails without a message.  References to `! ? $ - _ argv ARGC`
  read those; to positional parameters (`0`, `00`, `2`, `02`) read, set
  and unset them (taken out of `$@`; `$0` stays); an array value is
  refused (`2: attempt to assign array value to non-array`).  A prefix
  assignment (`ref=x cmd`) sets what it refers to for the command, put
  back afterwards.
- typeset/local/declare -n: makes or updates a reference (local in a
  function unless -g); takes -r, -u, -h and -H only (`-a not allowed with
  -n`, … in zsh's TYPESET_OPTSTR order, status 1), not -m (`-m not allowed
  with -n`); `R[1]: reference variable cannot be an array`; an array value
  is an inconsistent type; a scalar of the scope becomes a reference, its
  value the name, read-only and export kept; `R: read-only reference`;
  `invalid variable name: N` (no subscripts, no `@ * #`; with -u no
  positional parameter, $argv or $ARGC: zsh's valid_refname); +n makes it
  a scalar again, its value the name.  Without -n a reference of the
  scope typeset declares in (any with -g or outside functions) stands
  for what it refers to: typeset acts on that name (in a function making
  a local of it, as zsh), a placeholder takes only -r and a name
  (`can't change type of a named reference`, zsh's zwarnnam).
  `typeset -p` and listings show the reference itself (`typeset -n
  r=x`, `typeset -g -n`, `-rn`, `-un`, attribute `n` last as zsh's
  pmtypes; `nameref` among the type words); `typeset -n` lists them.
- unset: through a reference the parameter it stands for, where it is (a
  hidden one too), nothing for a placeholder or a name not defined;
  `unset -n` the reference; elements through it; -m; `read-only
  reference: R`.
- `for ref in …` with a reference: each value is the name it refers to
  (zsh's setloopvar: `read-only reference: R`, `invalid variable name`).
- Expansion: `${(!)ref}` reads and assigns the reference itself (zsh's
  SCANPM_NONAMEREF: `ParamTable::NoRefs`), `${(t)ref}` is `nameref` for a
  placeholder, `$parameters[ref]` `nameref-local-scalar-local` (zsh's
  paramtypestr), (P) of and on a reference.
- `zsh-compat-check` no longer reports `typeset -n`; it reports
  TYPESET_TO_UNSET turned on as having no effect.
- zsh 5.9 behaviour of plain parameters K01's cases needed, fixed and
  checked with `zsh -f -c`: `typeset +r x=v` on a read-only `x` sets it;
  `typeset a[2,4]=(…)` is a slice (`can't create local array elements` in
  a function, `inconsistent type for assignment` with -i); `unset 'x[3]'`
  and `'x[2,3]'` take a scalar's characters out, `unset 'a[2,4]'` leaves
  one empty element, and a read-only scalar's or array's element unset
  leaves the line going on (status 1); `$00` is `$0`.  A mark's module
  loaded by `lookup_noget` is named from a copy (the name was read after
  the mark was replaced).
- Review round 1: a special parameter can't become a reference, nor a
  new local reference hide one but with -h (`PATH: can't change type of
  a special parameter`, also for zsh's specials jfsh keeps as plain
  parameters, $IFS, and their locals: `zsh_special` in subst.h); a failure zsh only warns of
  (an array for a placeholder, a -u reference that finds nothing) goes
  on in builtins and expansions too (`ExecContext::assign_failed`: read,
  read -A, set -A, print -v, getopts, `${(A)r::=…}`, `${r::=…}`; typeset
  of a lost reference fails silently but with a number or width
  attribute), and a later error in the same command still ends the line
  (apply_assigns keeps the warning in a local); `~ref` is no named
  directory and doesn't make one (K01's interactive case, run under
  `-fis`, with its two $PS3 cases); `ParamTable::assign_lookup` walks the
  scopes once for a plain name and returns `Assigned`, `resolve_ref` and
  `upscope` return `optref`, `Target::positional()`, the helpers
  protected, the short ones inline; zsh-compat-check reports
  TYPESET_TO_UNSET as having no effect; `unset 'a[0]'` says `a:
  assignment to invalid subscript range` (status 1, the line goes on)
  and a read-only association's key is unset, status 0, as zsh 5.9.
- Review round 2: `${(AA)ref::=…}` goes through references (a -u one
  that finds nothing fails quietly: it crashed; a placeholder becomes an
  association anew, as zsh's resetparam, not a hash keeping PM_NAMEREF);
  a failure zsh only warns of in front of a command lets the command run
  (builtin, function, external, exec: `Executor::AssignResult` from
  apply_assigns, no member), and in zutil's builtins and the other
  modules' setters (zparseopts, zstyle -a, `set_aparam`), `[[ =~ ]]`'s
  and typeset -T's (`ExecContext::assign_failed`, inline, void); the
  special-parameter check covers a local of one of zsh's specials jfsh
  keeps plain (`local IFS; local -n IFS`), not a module's a local may
  hide ($dirstack, $funcstack), and zsh's specials ${(t)…} didn't list
  ($LANG, $LC_*, $TERMINFO, $ERRNO, $POSTEDIT, …); set_array walks the
  scopes as often as before 19c; lookup_raw inline.
- Review round 3: `${(AA)…::=…}` makes another parameter an
  association only where zsh's sethparam does: not one a local hides
  (`can't change type of hidden variable`, also reached through a
  reference), not a special (`IFS: can't change type of a special
  parameter`, also `$path`: on main it was replaced), and anew (its
  attributes go); `${(A)…::=…}` of an association takes the words as
  key/value pairs (zsh 5.9; on main it became an array) and goes through
  references without unsetting through them.  For assignments alone
  after a failure zsh only warns of, the status is 1 unless a later
  command substitution gives another (zsh's cmdoutval: `x=$(exit 3)
  r=(a)` is 3, `r=(a) x=$(true)` 0).  `ExecContext::assign_failed`
  out of line again (in context.cpp).
- Tests: `NamerefM19c.*` in the new `tests/nameref_test.cpp`
  (DeclareListAndConvert, Expansion, AssignAndTypesetThroughAReference,
  ChainsAndSelfReferences, ReferentNames, PositionalParameters, Scopes,
  LocalAndGlobalReferences, AssignmentAtADifferentScope,
  BoundAgainWhenAScopeEnds, ForLoops, Unset, TypeChanges,
  SettingNotFullyDefinedReferences, Options, BangFlag, PrefixAssignment,
  SpecialParameters, FailuresThatGoOn, InteractiveCases,
  PlainParametersTheCasesNeeded); `BuiltinsM17a.PrintReadAndPrintf`
  (its bad-option case is `export -n` now) and
  `CompatRc.CompatCheckFindings`, `CompatRc.CompatCheckUsage` updated.

**Left after 19c**
- (Done in 19d, below: TYPESET_TO_UNSET.)
- Namespaces (`.K01.scalar`, `foo.bar`, zsh 5.10): K01's "references to
  invalid variable names" and "unset various types" cases with dots.
- (Done in 19d, below: `functions -c`; `h=([k]=v)` and `a=([2]=x)`,
  and `${!arr[1,2]}`'s `invalid subscript`; the types typeset takes away;
  `$0` as a parameter and `unset ARGC`.)
- zsh/random's `$SRANDOM` (jfsh has no zsh/random): K01's autoload cases.
  A reference to a module's parameter not loaded yet loads it when bound
  (bind_ref), as zsh's setscope; untested.
- (Done in 19d, below: private references' errors.  `typeset -p` of a
  private parameter printing nothing is zsh 5.9's; zsh master's `typeset
  -hn p=val` is the `-h` item below.)
- `typeset -p` shows no `-h` (zsh 5.9's pmtypes has no letter for it;
  zsh 5.10's prints `typeset -hn ref`, `typeset -h var`).
- (Done in 19d, below: `typeset -g` through a reference, and `typeset
  ref` with no attribute.)

- (Done in 19a, above: `coproc cmd` as zsh's single coprocess rather than
  the `$COPROC` pairs planned here; `print -p`, `read -p`; `cmd |& cmd`
  unchanged; `{var}` fd allocation, which keeps the fd until it is closed,
  as zsh, not until its last use.)
- (Done in 19c, above: `typeset -n ref=name` with zsh 5.10's semantics:
  assignment writes through to `name`, found in the scope the reference
  was bound to; `unset -n`, `${(!)ref}`, -u.)
- (Done in 19b, above: anonymous functions; `( )` and EF_NOFORK; `jobs -l`
  with each stage's pid; the suspended command's rest as its own job;
  TRAPS_ASYNC, POSIX_TRAPS, POSIX_JOBS, AUTO_CONTINUE, AUTO_RESUME; `time`
  and $REPORTTIME per pipeline.)

**Phase 19d — done** (branch `jfsh-m19d-typeset`): the typeset and
parameter leftovers of 19c, checked against zsh 5.9 (`zsh -f -c`, about
230 probes, the same run through jfsh), and for named references against
zsh master's sources and Test/K01nameref.ztst and V10private.ztst (read
only).  K01, run as 19c's reviewers' harness runs it: 30 of its 133
cases failed before, 9 after: namespaces, `$SRANDOM` and `-h` (two
each, under "Left after 19d"), part 14 (an expected failure in zsh too),
and two the harness can't compare (a `q` case's `$$` and `$-` patterns,
and $nameddirs' order and the shell's name in a message).
- TYPESET_TO_UNSET (zsh's PM_DECLARED, `PM_DEFAULTED` with PM_UNSET;
  `Param::is_defaulted`): what typeset makes (or makes again, being
  unset) with no value, and what changes type to or from an array or
  association, stays unset; `typeset -p` and the listings show its
  attributes and name (`typeset -i x`, `typeset -T X x`, `local x`),
  ${(t)…} its type, $parameters nothing; `typeset -m pat` passes over it;
  a value of any kind (`x+=1` arithmetic on a number, `x+=(a)`, `h[k]=v`)
  sets it; an unset of a global special clears the flag.  A named
  reference's placeholder is unset too (`typeset -n ptr` shows `ptr`,
  `${+ref}` 0), and `typeset ph` names it.  A private parameter left so
  takes a value.  zsh-compat-check no longer reports the option.
- `functions -c old new` (zsh 5.9's bin_functions): a copy of the
  function, an autoloaded one loaded first; `-c: requires two arguments`,
  `no such function`, `invalid option(s)` with -m or -x.
- `name=([key]=value …)`, `+=` and typeset's (zsh 5.5's
  keyvalpairelement and assignaparam with ASSPM_KEY_VALUE): a word with an
  unquoted `[` first and `=` or `+=` after its first unquoted `]` is a key
  and a value, each expanded as one word (`KeyedWord`,
  `Assignment::keyed`, `Expander::array_elements`); with any, no empty
  element is dropped.  `set_array_value` (executor.h): an association takes
  the pairs (all must be: `bad [key]=value syntax for associative array`),
  `[k]+=v` adding to the key's value; anything else becomes an array, each
  value at its index (`bad subscript for direct array assignment: k`, from
  0 under KSH_ARRAYS), the other words after it, the elements left out
  empty.
- (k) without (v) on an array's subscript (zsh's getindex, an inverse
  subscript): the index itself, a negative one counted from the end, an
  index past the end kept; a range is `invalid subscript`: ksh's
  `${!arr[1,2]}` (K01's ksh-emulation case).
- Types taken away (zsh's typeset_single `tc`): +i, +F, +E, +a, +A on a
  parameter of that type make it anew, a scalar, with the number's value
  when none is given (`typeset -i16 v=255; typeset +i v` is `v='16#FF'`),
  read-only and exported kept; a special's is `can't change type of a
  special parameter`; an array value makes a number an array, but after
  +a or +A is `inconsistent type for assignment`
  (`TypesetAttrs::off_types`).  `-i` over an array or association and
  `-a`/`-A` over a number were zsh 5.9's already.
- `$0` is a parameter (zsh's argzero, a special scalar over
  `ExecContext::arg0`): `typeset -p -- 0` (`typeset -g 0=f` in a
  function), `typeset 0=x`, `local 0` hiding it for the function,
  `typeset -r 0`, `typeset -h 0=a`, listings and `set`; unset leaves it.
  (`typeset -p 0` without `--` takes 0 as -p's number, as zsh does, and
  lists everything, `$0` first.)
- `unset ARGC`, also through a reference: zsh's `read-only variable:
  ARGC`, which ends the line (in a shell started as `sh`, no $ARGC).
- `${(AA)=x::=…}` (19c's review): one side of a tie unties, the other side
  going (zsh's resetparam: `read-only variable: X` for a read-only other
  side); a special is refused first, then a read-only parameter, and only
  then an odd number of words, the parameter an empty association by then.
- Private references (zsh master's createparam on a PM_RO_BY_DESIGN
  parameter): a reference reaching another scope's private parameter is
  `ptr1: can't modify read-only parameter`, or for an unset one `read-only
  variable: ptr2` (`ParamTable::private_blocker`); V10private's nameref
  cases give zsh master's output but for its `typeset -hn` lines.
- `typeset ref` with no attribute shows what the reference stands for
  when that is of this scope, else makes it here as typeset of the name
  would (a local of a caller's parameter: zsh master's typeset_single).
  `typeset -g var=…` through a `-u` reference to a name a local hides acts
  on the innermost (K01's part 14, an expected failure in zsh too: jfsh
  gives what zsh does).
- Tests: `TypesetM19d.*` in the new `tests/typeset_m19d_test.cpp`
  (TypesetToUnset, FunctionsCopy, KeyValueAssignment,
  KeysOfAnArraySubscript, TypeTakenAway, ZeroAndArgc,
  AssociationAssignmentInExpansion, PrivateReferences,
  PlainTypesetOfAReference); `NamerefM19c.*` run under TYPESET_TO_UNSET as
  K01 does, with K01's placeholders (`ptr`, not `ptr=''`), all of K01's
  typed-typeset type changes and `functions -c j k`;
  `CompatRc.CompatCheckFindings` updated.
- Review round 1: an association TYPESET_TO_UNSET left unset takes
  `[k]=v` pairs (it went the array way: `bad subscript for direct array
  assignment`); one left so and typeset again is made anew, its type and
  attributes gone (`typeset -i b; typeset -x b` is `export b`); `set` and
  `set +` list it by name (`set +` alone lists the names, as zsh's
  hadplus; it listed nothing).  ${(AA)…::=…} on one side of a local tie
  unties in place (`ParamTable::untie`), the association staying in the
  function (it was made global).  +i, +F, +E with an array value make
  an array (`typeset -ri x=1; typeset +i x=(1 2)` is `-ar x=( 1 2 )`).
  `functions -c` (and +c, which zsh takes for -c) of an autoloaded
  function whose file is just its definition copies the body
  (`Executor::definition_body`, zsh's stripkshdef), not the file.  A
  `[key]=value` index of 2^28 or more is `array too large` (zsh 5.9
  crashes; it was a bad_alloc); with a pair, an array's empty elements
  stay (`Expander` keeps empty words: `mKeepEmpty`); `a[i]=(…)` and
  `a[i,j]=(…)` with pairs splice in the elements the pairs make
  (`keyed_elements`; with `+=` made over the whole array, replacing the
  slice, as zsh).  `${0::=x}`, `${1::=x}` and `${3:=x}` set $0 and the
  positional parameters (it was `can't set 0`); another special is zsh's
  `not an identifier: ?`.  `NamerefM19c.PlaceholdersWithoutTypesetToUnset`
  keeps placeholders without the option tested; the cases are in
  `TypesetM19d.*`.
- Review round 2: zsh's specials are never left unset by
  TYPESET_TO_UNSET (`local IFS` is set, empty: it split words), also
  those jfsh keeps as plain parameters and their locals (PS3, IFS, path,
  LANG; `special_param`, not one made with -h).  An element, a slice and
  `+=(…)` go by the declared type of one left unset (`Param::is_declared`:
  `typeset s; s[1]=x` is a scalar, `typeset -i n; n+=(a)` is `( 0 a )`).
  `ParamTable::untie` finds the other side in the tie's own scope or
  below, not a local of that name hiding it.  With a `[key]=value` pair
  (s)/(f) keep their empty words at the top level and a glob that matched
  nothing (NULL_GLOB, (N)) gives no empty element (`mKeepEmpty`,
  `mGlobRemoved`).  `${(A)1::=a b}` joins the words into $1, `${(AA)1::=…}`
  is `1: can't change type of a special parameter`.  load_autoload tests
  a definition file without copying its body (`is_definition_file`).
  `typeset +a` leaves an association and `+A` an array (only the type
  the parameter has is taken away; on main they were emptied).  Unset of
  one side of a tie also finds the other side in the tie's scope or
  below (a local of that name hid it).  `${n::=…}` and `${n:=…}` assign
  as `n=…` does (arithmetic for a number: `typeset -i n; : ${n::=3+1}` is
  4; on main the text, making n a scalar).
- Review round 3: RPS1 and RPS2 are among zsh's specials (`zsh_special`),
  so a local of either is set, empty, under TYPESET_TO_UNSET; one of
  zsh's specials jfsh keeps as a plain parameter, unset or not there,
  stays unset when typeset declares it without a value outside a new local
  (`typeset LC_ALL TERM LANG`, with or without the option: zsh keeps its
  node, unset; on main it was set, empty).  `${(AA)=…}` of an unset one
  (RPS1 at the start, IFS after `unset IFS`) is `attempt to assign array
  value to non-array`.  With a `[key]=value` pair CSH_NULL_GLOB's `no
  match` is for the whole list (`csh_list_begin`, as words()), and (e)'s
  re-scan of a top-level word keeps (s)'s empty words too
  (`Scan::reeval_top`).
- Review round 4: of zsh's specials jfsh keeps as plain parameters,
  those unset at zsh's start (`zsh_special_unset_at_start`: LANG, LC_*,
  TERM, TERMINFO, TERMINFO_DIRS, POSTEDIT, ERRNO, ZLE_RPROMPT_INDENT,
  RPS1, RPS2, …) or unset by the user (`unset IFS; typeset IFS`) stay
  unset when typeset declares them without a value; $COLUMNS, $LINES,
  $WORDCHARS, $FUNCNEST, … (always set in zsh, not kept by jfsh:
  `zsh_special_not_kept`) are set as on main.  Those of zsh's scalar or
  integer type take no array (`refuses_array`: `LANG=(a b)`,
  `${(A)=IFS::=…}` after `unset IFS`: `attempt to assign array value to
  non-array`; `typeset -a LANG=(a)`: `can't assign array value to
  non-array special`), but a local made with -h.  `${(AA)=…}` of an
  unset array special ($path after `unset
  path`) assigns the words as an array, of one jfsh doesn't keep but zsh
  has set ($watch) is `can't change type of a special parameter`.  An
  element of one of those unset-at-start specials, unset, is a character
  (`LANG[2]=x` is `x`, also on main an array).  A type for one of zsh's
  specials jfsh keeps as a plain parameter is refused as zsh's
  (`zsh_special_type`: `typeset -i LANG`, `-a ZLE_RPROMPT_INDENT`,
  `local -i LANG`; not with -h), as is tying one (`typeset -T LC_ALL lc`,
  `-T X LANG`; not a function's new local made plain, see round 6).
- Review round 5: a local -h makes (or made) in a function can be one
  side of a tie (`typeset_tie` keeps -h for the array side, so `typeset
  -hT foo LANG` works); at top level -h does not hide the special itself,
  so `typeset -h LANG; LANG=(a b)`, `typeset -h LANG=(a b)` and `typeset
  -hi LANG` are refused as zsh refuses them.  The stays-unset rule's test
  is `not zsh_special_not_kept(name)` alone (the two lists share no name).
- Review round 6: zsh's typeset_single newspecial rule, as one helper
  for every refusal (another type, an array, a tie, a named reference,
  `${(A)…}`/`${(AA)…}`, TYPESET_TO_UNSET): `zsh_special_param` says
  whether a parameter counts as one of zsh's specials (a special jfsh
  has; a global of one of zsh's, hidden or not; a function local made
  special, PM_ZSH_SPECIAL), `zsh_special_local` whether a new local is
  made special (the parameter it hides counts and isn't hidden, but with
  +h, and no -h), and vars.cpp's `typeset_special` what typeset acts on.
  So a function's new local over a hidden parameter (a top-level
  `typeset -h LANG`, `-gh`, an outer function's `local -h`, or a plain
  local over one of those) is plain: it takes an array, a type, a tie, as
  in zsh and on main; one over a special that isn't hidden keeps the
  special's rules, whatever +h does to it later (the bit is apart from
  PM_HIDE, and kept by unset and TYPESET_TO_UNSET).  At top level -h does
  not hide the special itself (`typeset -h IFS; ${(AA)=IFS::=a b}` is
  refused).  rv19de's and rv19df's probes: no case where main matched zsh
  and the branch doesn't.

**Left after 19d**
- Namespaces (`.K01.scalar`, `foo.bar`, zsh 5.10): K01's "references to
  invalid variable names" and "unset various types" cases.
- zsh/random's `$SRANDOM` (jfsh has no zsh/random): K01's autoload cases.
- `typeset -p` shows no `-h` (zsh 5.9 has no letter for it; zsh master's
  `typeset -hn ref`, `typeset -h var`, and `typeset -hn p=val` for a
  private reference): K01's "hidden global" and "hidden special" cases,
  V10private's `-hn` lines.  (V10private's `local -P` is zsh 5.9's with
  the module loaded: done in 20k.)
- Found on the way, not done: `typeset -u x; x=ab; typeset -p x` shows
  `x=AB` (zsh 5.9 keeps `ab`, upper-casing as it reads it); zsh 5.9's
  `private` isn't parsed as an assignment builtin (`private -a a=(1 2)` is
  a glob qualifier error there; jfsh takes the array); `${(kP)${:-a}[2]}`
  gives the element, zsh 5.9 the index; a local tie's `${(AA)=x::=…}` on
  its array side makes an association of x in the function (zsh 5.9
  makes it an array there, oddly: `typeset -a x=( k v )`); `: ${$::=3}`
  says `not an identifier: ` without the `$`, `: ${#::=3}` without the
  `#`.
- Found in review, already so on main: a read-only special (`typeset -r
  0`, PS3, HISTSIZE) is hidden by a function's `local 0=y` where zsh says
  `read-only variable: 0`; `typeset -i 0` is `invalid base` where zsh
  takes the 0 as the base and lists the integers; `set` and `set +` list
  no `! # $ * - ? @ ARGC` and others the expander answers, nor $COLUMNS,
  $LINES, … (zsh does); `typeset -p` of a local `path` shows `-a path`,
  zsh `-aT PATH path`; a function's `local -T X x` over a global tie of
  the same names, then `unset x`, leaves the global pair mixed up (zsh
  keeps it); a function's `local -T X x` then `unset X` removes both
  names (zsh keeps them in place, unset, until the function ends: `typeset
  -p X x` there prints nothing), and with `local -T Y x` over a global `-T
  X x` jfsh's listing of x loses Y; under TYPESET_TO_UNSET `typeset X` on
  a declared tie's scalar keeps `-T` (zsh shows `typeset X` while x stays
  `-aT X x`); `local watch WATCH` is set where zsh -f, without zsh/watch,
  has neither as a special (so leaves them unset under TYPESET_TO_UNSET);
  `typeset -l s; s[1]=X` stores `x` (zsh `X`, lower-casing as it reads,
  as for `-u` above); `unset WORDCHARS` (or another special jfsh doesn't
  keep) then `${(AA)=WORDCHARS::=…}` says `can't change type` where zsh,
  having it unset, says `attempt to assign array value to non-array`;
  `typeset -a watch` is accepted (zsh -f: `can't change type of
  autoloaded parameter`); `unset COLUMNS; typeset COLUMNS` (LINES,
  WORDCHARS, WATCH, watch, FUNCNEST, KEYBOARD_HACK: zsh's always set,
  jfsh doesn't keep them) sets it again where zsh leaves it unset; a named
  reference to LANG takes an array (`typeset -n r=LANG; r=(a b)`: the
  refusal looks at the name written, unconfirmed against zsh master);
  `typeset LINES COLUMNS` prints nothing (zsh
  shows `LINES=0`: jfsh keeps neither), `typeset -i COLUMNS=(1)` says
  `inconsistent type for assignment` (zsh `can't assign array value to
  non-array`); with `local -h IFS` an unset IFS still splits as zsh's
  ($IFS's own) where zsh's `${(AA)=IFS::=a b}` makes the local an
  association; `${(t)TERM}` after a function's `typeset -h TERM` (or
  `-hT TERM t`) shows `scalar-local-special` (zsh `scalar-local-hide`,
  `scalar-local-tied-hide`); a type change keeps -h (zsh drops it:
  `typeset -h LANG; typeset -i LANG=3` is `integer-local` there,
  `integer-local-hide` in jfsh); a function's `typeset -T FOO foo=(a b);
  unset foo` leaves FOO unset (zsh `${+FOO} ${+foo}` is `0 1`; at top
  level both give `0 0`); `typeset -p1` of a tie prints the array on one
  line (zsh one element a line).

**Phase 19e — done** (branch `jfsh-m19e-traps`): the trap, signal and
job-timing leftovers of 19b, checked against zsh 5.9 (`zsh -f` scripts,
about 40, and `zsh -f -i` on a pty driven with keystrokes, about 25
sessions, rv19b*'s probes among them; the same through jfsh, the same
output but for pids, times and what is below).
- At the prompt a trap writes where the cursor is and the line isn't drawn
  again after it, typing going on from there (`P> CHLD` then `echo next`
  below it; `% abcTR` then `d`); after a NOTIFY report the prompt is
  drawn again first (zsh's zrefresh in its handler).  A trap that ends
  its line still draws the prompt below its output.  (M9's difference
  about trap output at the prompt is gone with it.)
- CHECK_JOBS as zsh's zexit runs it, as `exit` runs (`exit_refused`, from
  builtin_exit and the REPL's other ways out): the first job by number
  that is stopped, or with CHECK_RUNNING_JOBS running, is warned of (zsh's
  order: a running job 1 before a stopped job 2 says `running`), as an
  error (`f: you have running jobs.` in a function, the line ended, $? 0);
  in a trap the trap ends there and the line goes on.  A trap's `exit`
  while the shell waits for a command counts that command (zsh's thisjob
  is the trap's own then; not one inside a command the shell runs itself,
  zsh's STAT_NOPRINT: `ExecContext::waiting_noprint`), so rv19be/i2 warns,
  waits and prints `after`.  zsh's stopmsg (`LoopState::stop_msg`, 2 when
  it warns or `jobs` runs, one off as each line starts) replaces the REPL's
  own flags: `jobs; exit` on one line leaves, and so does the Ctrl-D after
  a warning even once another line ran.  `kill -CONT %1` marks the job
  running at once (zsh's killjb runs makerunning), so an `exit` right
  after doesn't take it for stopped.  Before it looks, what NO_NOTIFY
  left is reported (zsh's zexit runs scanjobs): `[1]  + done …` as the
  shell leaves.
- An untrapped SIGINT that comes while the shell waits for a foreground
  command (not under TRAPS_ASYNC) waits for it, and for a CHLD trap run
  meanwhile (zsh's signal_suspend has it in the sigsuspend mask): the
  waits hold it (`SignalManager::hold_interrupt`, nested waits too) and
  let it through once what woke them is done (`pass_interrupt`, also as
  the outermost trap ends, before a SIGCHLD that came meanwhile runs the
  CHLD trap again).  A shell without a handler for it dies of it then:
  rv19bd/s.sh gives `chld-end` before the 130, and `kill -INT $$` during
  `/bin/sleep 1` ends the script when the sleep does.  The `wait` builtin
  lets it through as it waits, inside such a trap too (zsh's wait_cmd;
  `SignalManager::let_interrupt_through`).
- The CHLD trap runs for a superjob's own job as it is done (zsh's subjob
  is never thisjob): resumed with `fg`, before the rest of the command
  goes on, or as ^C kills it (`^CCHLD`); in the background, then again as
  the whole job is done (`JobTable::update` counts it,
  `Executor::subjob_done`).
- Under TRAPS_ASYNC, a job that ended with the signal whose trap runs
  while the shell waits has its CHLD trap run inside that trap, at its
  first command (zsh's SIGCHLD handler inside the other's;
  `mChildIntoTrap`): rv19be/e10.sh's `trap,trap`.
- `kill` moves the current mark off a job that is gone first (zsh's
  bin_kill runs setcurjob): rv19bc/p16's `[1]  + killed`.
- JobTable::clear() and enter_subshell() forget the expected pids (19b's
  review); the table is a deque, so a job a trap starts while the shell
  waits for another doesn't move the one waited for, and the waits look
  the job up again after the traps they run, ending when one reported it
  done and removed it (a CHLD trap's `wait; jobs`): its status is lost
  then, $? left as it was, as zsh's (rv19ea/w2: `rc=0` in both).
- Found on the way and fixed: `${x?}` at an interactive prompt left its
  error set, so the next line was dropped unrun (also on main); in a trap
  it now ends the line around the trap, as zsh's ERRFLAG_HARD, where any
  other error in a trap still lets the line go on; run at an idle prompt,
  its message is the line's end (no blank line after it) and the next line
  runs.
- Found already working: a signal that comes while a trap runs builtins is
  handled as the builtin ends, inside the trap (rv19be/r7.sh, r4.sh): the
  probes' differences were timing (jfsh's `${(l:30000000:)x}` takes half
  zsh's time, so the USR2 came after the trap, during the `/bin/sleep 0.5`
  that waits for it, or after the shell was gone); with the trap kept busy
  (or sending the signal itself) both shells agree.
- Not copied: when a trap's own wait (`wait`, a CHLD trap's command) reaps
  the foreground command, zsh loses that command's status (rv19bf/a1.sh,
  a6.sh: `rc=0` for a command that exited 7; rv19be/e4.sh: the function
  returns 3, the status the USR1 trap's `return 3` left, not the
  command's): jfsh keeps the command's status (19b's `JobTable::expect`),
  as zsh does when nothing reaps it first (rv19bd/e2.sh).  A trap's
  `return` that comes while the CHLD trap waits for a command (rv19be/
  e5.sh–e8.sh) is lost in zsh, its function going on (`inner=0`); jfsh
  keeps it, the function returning once the command is done, with its
  status, as when no CHLD trap runs (rv19be/e3.sh).  Both are zsh's
  bookkeeping going wrong, not behaviour to rely on.  Commands a trap
  forks while SIGINT is held start with it unblocked in jfsh; zsh's
  inherit the signal handler's mask, SIGINT blocked through exec
  (rv19ea/e.sh: a `/bin/sh -c 'kill -INT $$; …'` in the CHLD trap survives
  in zsh, ^C during the CHLD trap's `/bin/sleep 1` without MONITOR doesn't
  stop it): the handler's mask leaking into the commands.
- Tests: `AsyncTrapM19e.*` (InterruptWaitsForTheCommandAndTheChldTrap,
  ASignalDuringATrapRunsInsideIt, ChldTrapRunsInsideAnotherUnderTrapsAsync,
  ATrapsWaitAndTheForegroundCommand: also the JobTable::expect regression
  19b's review asked for), `InteractiveM19e.*`
  (TrapOutputAtThePromptGoesWhereTheCursorIs, ExitInATrapChecksTheJobs,
  CheckJobsAsZsh, ChldTrapForASuperjobsOwnJob, HardErrorsEndOnlyTheirLine,
  CurrentJobAfterABackgroundSuperjob); run_jfsh_script gives 128 + the
  signal for a shell a signal killed.
- Review round 1: the `wait` builtin in a CHLD trap during a held wait
  let SIGINT wait for the trap (rv19ea/iw.sh); a `${x?}` in a trap at an
  idle prompt left the error set and dropped the next line, with a blank
  line after its message; ATrapsWaitAndTheForegroundCommand's e4 case
  raced (the USR1 sender ended with the signal: it now lingers 0.05 s);
  the waits no longer read a job a trap removed (rv19ea/w2); NO_NOTIFY's
  report as an `exit` runs; the holds are kept by the wait scopes (a
  `bool`, no depth bitmask) and the SIGINT mask helpers are inline.
- Review round 2: the waits told a removed job by its group, which a
  superjob's changes when its own job is done, so a wait in a trap that
  reaped that job made `fg` return while the rest still ran (rv19eb/g5):
  a job has a serial now (`Job::serial`, from alloc, kept by
  move_to_super and sub_done), and the wait also runs the CHLD trap for a
  subjob such a wait reaped; an `exit` in the EXIT trap or zshexit isn't
  checked once the shell is leaving (`LoopState::shell_exiting`, zsh's
  shell_exiting), and zshexit's `exit N` gives the shell's status (6, not
  the 2 of the `exit` that started it; also on main); the `wait` builtin
  lets a held SIGINT through even where a subshell keeps it blocked.

**Left after 19e**
- `kill -INT $$` while an interactive shell waits for a command: zsh's $?
  is 130 after, jfsh's the command's (0), with a blank line before the
  prompt; and a CHLD trap for a job that ended meanwhile runs after it in
  jfsh, where zsh's dotrapargs runs no trap while errflag is set (rv19bd/
  s.sh on a terminal: zsh runs the trap once, jfsh twice).
- A trap at the prompt that ends its line (an error, a `return`) leaves
  what was typed in jfsh (`abc` then `d` runs `abcd`); zsh drops it (`d`),
  and starts its next prompt afresh, with PROMPT_SP's mark (jfsh draws it
  again in place).
- Traps for signals that came together run in signal-number order in jfsh
  (a CHLD trap before a USR1 one when both came during a builtin), in the
  order they came in zsh, whose handler runs each as it comes, nested.
  Under TRAPS_ASYNC rv19be/e10.sh's CHLD trap is nested only when the job's
  end has come by the time the USR1 trap starts or before it ends; jfsh's
  short trap is often done first (zsh's takes longer): about half the runs.
- Seen in probes, timing: a background job that `kill -STOP` stops is
  reported before the next prompt in jfsh, after it (redrawn) in zsh;
  `kill -9 %1; exit` counts the killed job in `warning: 1 jobs SIGHUPed`
  when it isn't reaped yet (zsh's handler reaps it first).

**Tests**
- `tests/coproc_test.cpp`, `tests/fdalloc_test.cpp` (19a), `tests/async_trap_test.cpp`
  (19b, 19e), `tests/nameref_test.cpp` (19c), `tests/typeset_m19d_test.cpp` (19d),
  `InteractiveM19e.*` in `tests/interactive_test.cpp` (19e).

### M20. zsh compatibility corpus, CI, packaging

The final pass criterion: jfsh runs the upstream zsh test suite, plus a hand-
curated real-world corpus, and ships as a drop-in `/bin/zsh` for interactive
use.

**Corpus**
- `tests/compat/` zsh scripts: each runnable under `zsh -f` and `jfsh -f`,
  with outputs diffed in CI. Grows per milestone.
- Import zsh's own `Test/` suite: `A*.ztst` (basic), `B*` (builtins),
  `C*` (compat), `D*` (prompts/ZLE), `E*` (modules), `V*` (variables),
  `Y*` (completion). Write a `.ztst` parser/runner (`tests/ztst_runner.cpp`);
  mark unsupported cases `SKIP`; grow the pass set per milestone. A green
  run is the "full zsh compatibility" line.
- Real-world corpus: oh-my-zsh, prezto, starship and powerlevel10k `.zshrc`s
  parse and start a prompt.

**CI**
- Matrix: g++-15, clang-21, Apple clang; Debug + Release + ASan+UBSan + LSan;
  on every PR.
- Benchmark harness: compare jfsh and zsh on startup time, prompt latency,
  a 50 k-line history read, and a 1 MB pipeline. Thresholds in CI: jfsh
  within 20% of zsh on each.
- Warn-free under `-Wall -Wextra -Wpedantic -Werror`; B56's
  `-Wno-unused-parameter` comes off.

**Packaging**
- `make install` lays out `bin/jfsh`, `share/jfsh/functions/*`,
  `lib/jfsh/modules/*.so`, `share/man/man1/jfsh.1` (generated from
  `jfsh --help` and the per-builtin `--help` strings), `share/doc/jfsh/`.
- Debian, RPM and Homebrew formulas once the compat corpus is green.
- `update-shells` integration: install adds `/usr/local/bin/jfsh` to
  `/etc/shells`.

**Pass criteria**
- `zsh/Test` A, B, C, D, E, V, Y run at ≥ 95% pass rate.
- A fresh user's `.zshrc` from `oh-my-zsh` or `prezto` starts a prompt in
  under 500 ms on reference hardware.
- Running `jfsh` with no flags against the same `.zshrc` as `zsh` shows the
  same prompt, the same completion for a dozen common commands, and the
  same output for the compat corpus.

**Phase 20a — done** (branch `jfsh-m20a-compat`): the compatibility corpus
and zsh's own test suite, both run by `make test-jfsh`.
- `tests/compat/`: 19 scripts (grammar, quoting, params, expansion, arith,
  cond, glob, builtins, functions, traps, redirect, status, exitstatus
  (ends with `exit 3`), options, errors, aliases, subst, loops, modules)
  with zsh 5.9's stdout, stderr and
  exit status beside each (`NAME.out`, `NAME.err`, `NAME.status`).
  `tests/compat_test.cpp` (`jfsh_compat_tests`, label `compat`) runs each
  under the jfsh binary as `zsh -f ../NAME.zsh` (argv[0] `zsh`, so error
  messages carry zsh's prefix without rewriting) in a scratch directory
  with a plain environment (PATH=/usr/bin:/bin, LC_ALL=C, TZ=UTC, HOME the
  scratch directory), the scratch path written `$TMP` in both.  `make
  compat-regen` (`COMPAT_SHELL=/bin/zsh`; not `ZSH`, which oh-my-zsh
  exports) records zsh's results again, and refuses to write anything for
  a shell that isn't an executable file or doesn't run.  The scripts avoid
  what differs today (below), times, pids and host paths.
- zsh 5.9's `Test/` vendored unmodified in `tests/ztst/zsh-5.9/` (the 64
  `.ztst` files, ztst.zsh, runtests.zsh, comptest, README, `Misc/
  globtests*` for D02glob, zsh's LICENCE).
- `tests/ztst_runner.cpp` (`jfsh_ztst`): a port of ztst.zsh.  The C++ side
  reads the file as ztst.zsh does (ZTST_getline/getsect/getchunk/getredir,
  ZTST_test's parsing and its pass/fail rules: status `N`/`-`, flags `d`,
  `D`, `q`, `f` with XPASS a failure, `<`, `>`, `?`, `*>`/`*?`, `F:`,
  their quirks kept: comments dropped everywhere, the code kept from one
  test to the next, `<` substituted by the last status line's flags).  Each
  file runs in one child of the shell under test, so state carries from
  `%prep` through the tests as under ztst.zsh: `tests/ztst/driver.zsh`
  (ztst.zsh's set-up, ZTST_execchunk with its option save/restore, ZTST_
  test's locals, its `q` substitutions and its pattern diff, kept in the
  shell) gets each chunk over a pipe and replies with the status and the
  pattern comparisons; the runner compares plain output byte for byte.
  ZTST_skip, ZTST_unimplemented, %prep failures (the file's tests counted
  as not run) and %clean are handled as ztst.zsh does, but every test runs
  (ZTST_continue), and a test or file that skips itself fails unless the
  skip list expects it (`self-skip:`, as zsh skips it here too).  A chunk over `--timeout` (15 s) or a shell that dies
  fails its test; the runner starts a new shell, runs %prep again and goes
  on.  The child runs in a scratch tree laid out as a zsh build tree
  (`Test/` with the vendored files, `Src/zsh` the shell as `ZTST_exe=../
  Src/zsh`, `Misc/`, `Functions/` the shipped library for `$fpath`,
  `config.h` with PATH_DEV_FD and HAVE_FIFOS; PATH=/usr/bin:/bin:/usr/
  sbin:/sbin unless `--path` says otherwise), so the tests' own paths
  (`$ZTST_testdir/../Src/zsh`, `$ZTST_srcdir/comptest`, V10private's
  rerun of B02typeset through ztst.zsh) work.  Under `--shell /bin/zsh
  --no-skip-list` zsh 5.9 passes all of it but V01zmodload (needs a
  build's config.modules), E02xtrace's test 6 (macOS's C locale),
  V06parameter's tests 1-2 (a build tree's module_path) and the tests it
  skips itself (the `self-skip:` ones, and V11db_gdbm without gdbm).
  However the runner ends, the shell's process group and the scratch tree
  go: a watchdog (`/bin/sh`, started outside the runner's process tree and
  session) waits for a pipe only the runner holds to close, then kills the
  last group the runner named and removes the tree, so CTest's timeout
  (SIGKILL) leaves nothing behind; SIGTERM, SIGINT and SIGHUP also kill
  the group at once from an async-signal-safe handler.  The runner
  ignores SIGPIPE (the shell gets it back).
- `tests/ztst/skip.txt`: the tests not run, `FILE | SELECTOR | REASON`
  (the test's message, `#N` where it is empty or repeated, `*` for a whole
  file), each reason starting `M20:` (jfsh differs; `unsupported — X` for
  a missing feature, else the area and how it fails), `platform:` (zsh
  fails it here too), `harness:`, or `self-skip:` (run, and expected to
  skip itself as under zsh 5.9 here: D01's two colour tests under
  TERM=dumb, P01privileged without root, V09's two strftime-extension
  tests); "dependent" marks tests that fail only once the tests before
  them are skipped.  `--emit-skips REASON` prints
  candidate lines, `--run-skipped` reports listed tests that pass now.
- CTest: one test per file (`ztst.A01grammar` …, label `ztst`); `make
  test-jfsh-compat` runs only the `ztst` and `compat` labels, `make ztst
  ZTST='A01grammar B02typeset' ZTST_ARGS='--no-skip-list'` runs files
  verbosely with the failures' diffs (`--only '#N'`, `-vv`, `--keep`,
  `--results` for a line per test).  `ZtstHarness.*` (in
  `compat_test.cpp`) run the runner on `tests/ztst/selftest/` with its own
  skip lists and check every verdict and summary.  H01harness: plain and
  pattern diffs, `d`, `D`, `q` on `<` and `>`, `-`, the code carried over,
  `f` and XPASS, ZTST_skip listed `self-skip:` and not, `self-skip:` tests
  that don't skip themselves (judged as usual), tests listed by message
  and by `#N`, a hang past `--timeout 2` and a shell killed, each followed
  by a restart that runs %prep again (zsh's own ztst.zsh gives the same
  verdicts but for the last two, which end it), and with `--run-skipped`
  the LISTED BUT PASSES line.  H02unimplemented: a %prep setting
  ZTST_unimplemented fails the file (2 not run) unless listed `* |
  self-skip:` (2 skipped, passes).  H03prepfail: a failing %prep (2 not
  run, the file fails).
- The 64 files take about 45 s of CPU, a few seconds of wall time in
  `make test-jfsh`'s parallel run (C03traps 10 s, A05execution 7 s,
  V14system 5 s: their tests sleep); the compat corpus under a second.
- Results (2110 tests; passed / listed / skipped by the file itself as
  the skip list expects (`self-skip:`, all of them skipped by zsh 5.9 here
  too); the pass rate is of the tests passed or listed):

  | | tests | pass | listed | self-skip | pass % |
  |---|---|---|---|---|---|
  | A | 371 | 320 | 51 | 0 | 86 |
  | B | 240 | 204 | 36 | 0 | 85 |
  | C | 265 | 236 | 29 | 0 | 89 |
  | D | 484 | 391 | 91 | 2 | 81 |
  | E | 125 | 96 | 29 | 0 | 77 |
  | P | 8 | 0 | 0 | 8 (not root) | — |
  | V | 278 | 202 | 74 | 2 | 73 |
  | W | 21 | 7 | 14 | 0 | 33 |
  | X | 115 | 69 | 46 | 0 | 60 |
  | Y | 182 | 88 | 94 | 0 | 48 |
  | Z | 21 | 3 | 18 | 0 | 14 |
  | all | 2110 | 1616 | 482 | 12 | 77 |

  By file, the listed ones: A01 9, A02 10, A03 1, A04 23, A05 5, A06 2,
  A07 1, B01 2, B02 20, B03 14, C01 5, C02 2, C04 22, D01 2, D03 3, D04
  25, D06 6, D07 all 50, D08 5, E01 19, E02 6, E03 4, V01 all 40, V04 1,
  V06 1, V07 all 9, V10 15, V11 7, V14 1, W02 all 11, W03 all 3, X02 32,
  X03 2, X04 all 12, Y01 21, Y02 30, Y03 43, Z02 all 6, Z03 all 12; every
  other file passes whole.
- Found on the way: the driver reads its files with `$(/bin/cat -- …)`,
  not `$(<file)`, since jfsh runs `$READNULLCMD` for `$(<file)` and E01options
  sets it (61 more of its 93 tests pass so).

**Left after 20a** (the skip list's classes first, then the rest of M20)
- LANG and LC_* assignments don't call setlocale, so the tests that look
  for a UTF-8 locale find none and skip themselves where zsh runs and
  passes them: D07multibyte (all 50), V07pcre (all 9), X02zlevi's
  multibyte word motion, X03zlebindkey's two multibyte tests, Y01's
  multibyte prefix (listed `M20:`).  Done in 20c (D07 but four, listed;
  those done in 20q).
- `$(<file)` runs `$READNULLCMD` (zsh reads the file itself; A04 test 39).
  Done in 20c.
- ALL_EXPORT doesn't export (E01 test 3); RC_QUOTES isn't supported (`''`
  stays two quotes, also under eval: A03 test 7, E01 test 67).  Done in
  20c.
- `typeset +g -m` and `typeset -h -m` under NO_GLOB list the parameters
  instead of making locals, so B02typeset's stress test unsets the
  globals and the shell's state is lost (B02 tests 37-38, E03 test 1).
  Done in 20c.
- Unsupported: `functions -M` (C04 tests 7-11, Z02zmathfunc's %prep).
  Done in 20b.
- An interactive jfsh in a zpty (`-fiV +Z`) draws ZLE (bracketed paste,
  redraws) where zsh doesn't: W02jobs, W03jobparameters, X04zlehighlight
  fail whole; comptest's completion listings differ in Y01 (20), Y02 (30),
  Y03 (43) and vi mode in X02zlevi (31).  Done in 20d (Y01's test 24, its
  dependent 26 and Y02's tests 27 and 40 listed).
- run-help (Z03, all 12: `shift` errors, `whence` output).  Done in 20e.
- Here-documents: `$'…'` and quoted delimiters, line continuation, two
  here-documents shown by `functions` (A04 tests 9, 10, 16, 17, 73), here-strings
  under a restrictive umask (76); POSIX_BUILTINS errors for failed
  redirections and assignments (A04 tests 52-61; done in 20d with the
  shell's name but the two CONTINUE_ON_ERROR exit statuses, 59 and 61);
  input multios (36-37).  Done in 20e.
- print/printf: `%n`, `%b` widths, infinity, `%N$` argument numbers (B03,
  14; done in 20f); typeset output of tied specials, `-T` re-splitting,
  POSIX `export -p`/`readonly -p` (B02, 20; done in 20g); aliases (A02,
  10; done in 20f); parameter
  expansion (D04, 25; done in 20h), subscripts (D06, 6; done in 20l),
  command substitution with unmatched parentheses in `case` (D08, 5; done
  in 20l); xtrace (E02, 6; done in 20m, but #6, listed as platform); the
  other
  options (E01, 19; done in 20j); zsh/param/private scoping (V10, 15; done
  in 20k); zsh/db/gdbm
  (V11, 7; done in 20p); autoload `-d`/`-r`/`-R`/`-X` with paths (C04; done in 20i).
- V01zmodload needs a `config.modules` and the `.mdd` files: generate them
  from jfsh's module table.
- Found writing the compat corpus, left out of it: after a parse error
  that ends a script zsh exits with the last status (127 after a command
  not found), jfsh 1; `${(k)builtins[print]}` gives `defined` (zsh
  `print`); `$'é'` in the C locale is an error in zsh ("character not
  in range", the script stops), jfsh prints the bytes (done in 20q);
  `[[ ]]` reports its parse error at another token.
- The real-world corpus (oh-my-zsh, prezto, starship, powerlevel10k
  `.zshrc`s parse and start a prompt): done in 20b, below.  CI (the
  matrix, sanitizers, `-Werror`, a calibration run of the ztst runner with
  `--shell zsh`), benchmarks and packaging, as above.

**Phase 20b — done** (branch `jfsh-m20b-realworld`): the real-world
corpus.  oh-my-zsh, prezto, powerlevel10k and starship, each as a fresh
user installs it, start a prompt under jfsh (no flags) with no error and
the same screen as zsh 5.9's, and complete 14 common commands the same
but for two listed differences (both prezto's).
- `tests/realworld/fetch.sh` (`make realworld-fetch`, `REALWORLD_DIR`,
  default `build/realworld`, gitignored) clones the public repositories
  read-only, shallow, at pinned commits, checked after the fetch, and
  writes a `PINS` stamp the driver checks: oh-my-zsh `f79c2db6` (master,
  2026-12-07), prezto `a7c61670` (master, 2026-11-19) with the submodules
  its default modules load (zsh-completions, history-substring-search,
  zsh-async and the prompt themes promptinit lists, at prezto's
  gitlinks), powerlevel10k `50a35cc8` (tag v1.21.0), starship `ba231256`
  (tag v1.28.0; `src/init/starship.zsh` and its licence only, sparse).
  Each project's licence is in its clone; nothing is vendored.
- starship's program is a stand-in, `tests/realworld/starship` (`/bin/sh`):
  `starship init zsh [--print-full-init]` prints starship's own
  `starship.zsh` from the corpus with `::STARSHIP::` replaced by its
  quoted path, as starship's print_script does; `starship prompt` prints
  a fixed prompt in starship's default layout (blank line, directory, git
  branch, `❯` red after a failure), its colours in `%{ %}`, and a right
  prompt showing the status, pipestatus, keymap, jobs and width it was
  given, so the integration's arguments are compared too.  Nothing is
  built or downloaded to run.
- The setups (`realworld.py`'s SETUPS): `omz` (the template `.zshrc`,
  robbyrussell, `plugins=(git)`), `omz-themes` (agnoster, `git sudo extract
  colored-man-pages z history`), `omz-p10k` (powerlevel10k as an oh-my-zsh
  theme, `p10k-classic.zsh` as `~/.p10k.zsh`, the wizard's instant-prompt
  preamble), `p10k` (standalone, `p10k-lean.zsh`, instant prompt,
  compinit), `prezto` (the runcoms linked as its README says: sorin
  prompt, the default modules), `starship` (compinit and `eval "$(starship
  init zsh)"`).  What they change from a fresh install so that nothing
  reaches the network: the frameworks are copied without `.git`
  (oh-my-zsh's update check stops at "not a git repository"), and
  powerlevel10k's gitstatusd (a binary it downloads) is off
  (`POWERLEVEL9K_DISABLE_GITSTATUS`, set after `~/.p10k.zsh`, which unsets
  every `POWERLEVEL9K_` parameter): its git segment comes from vcs_info.
- `tests/realworld/realworld.py` (python3; `make test-jfsh-realworld`,
  one CTest per setup, label `realworld`, exit 77 = skipped without the
  corpus; `make test-jfsh` leaves the label out and needs no network):
  for each setup zsh and then jfsh run on a pty (120×40), each in a fresh
  copy of the same scratch tree (HOME with the setup, `~/.ssh/config`
  with two hosts, the git repository `~/work/demo` as the working
  directory: a commit, a branch `feature`, a modified README.md, a
  Makefile), the environment built from scratch (PATH `bin:/usr/bin:/bin:
  /usr/sbin:/sbin`, TERM xterm-256color, LANG en_US.UTF-8, TZ UTC, TMPDIR
  in the tree; nothing from the user's), the shell and everything it
  started ended after each run (SIGHUP as when a terminal closes, three
  seconds, then SIGKILL for what is left: a zsh killed outright leaves
  its history file's lock, and its next start waits 10 s on it, which
  the first version of the driver took for an omz-p10k difference).  A
  small xterm emulator keeps the screen
  (cells with their SGR state, scrollback, deferred wrap, DSR answered),
  and the driver compares: `start` (the screen with what scrolled away
  once nothing has come for a second, then whether a command runs),
  `warm` (a second start, with the caches the first left: compdump,
  powerlevel10k's instant prompt) and `complete:NAME` (Tab on each of 14
  lines from a cleared screen, then ^C ^C).  Normalised: a row starting
  `jfsh:` reads `zsh:` (one cell shorter; zsh's "do you wish to see all"
  question is hard-coded `zsh:`), a clock `hh:mm:ss`.  The start time is
  the shell's start to the last byte of its settled screen; a jfsh warm
  start over 500 ms is a warning, not a failure (it depends on the
  machine and its load).  `tests/realworld/expected.txt` lists the known
  differences (`SETUP | CHECK | REASON`); one not listed fails.  `-v`
  shows each differing pair of screens with a diff, `--show` all,
  `--keep` keeps the tree; `REALWORLD_ARGS='-v prezto'` runs it so.
  `tests/manual/zshrc_session.py` (M18) stays the network-free check.
- Results (this machine, arm64 macOS, zsh 5.9, one setup at a time; ms
  from the start to the settled prompt, cold = the first start, with
  compinit's dump and the caches to make, warm = the median of three
  more):

  | setup | starts | prompt | warm prompt | completions | zsh ms cold/warm | jfsh ms cold/warm |
  |---|---|---|---|---|---|---|
  | omz | yes | same | same | 14/14 | 389 / 133 | 349 / 153 |
  | omz-themes (agnoster) | yes | same | same | 14/14 | 565 / 274 | 492 / 295 |
  | omz-p10k | yes | same | same | 14/14 | 694 / 249 | 543 / 281 |
  | p10k | yes | same | same | 14/14 | 601 / 219 | 429 / 255 |
  | prezto (sorin) | yes | same | same | 12/14 (2 listed) | 301 / 86 | 336 / 58 |
  | starship | yes | same | same | 14/14 | 393 / 104 | 286 / 121 |

  Each warm start is under 500 ms under jfsh as under zsh.  The 14
  completions (all the same but where listed): `ech` (command), `git
  checko`, `git sta` (subcommands with descriptions), `git checkout fea`
  (branch), `git add ` (modified file), `cd ` (directories), `cat RE`
  (file), `ls -` (111 options: the "do you wish to see all" question, or
  under prezto's list-prompt the listing), `kill -` (signals), `ssh `
  (users and `~/.ssh/config` hosts, prezto's tag-order and
  ignored-patterns), `make ` (targets), `echo $HO` (parameters), `setopt
  autol` (options), `export LC_` (prezto: _approximate's corrections).
- jfsh fixes (zsh 5.9's behaviour ported; tests `…M20b` in
  `tests/realworld_m20b_test.cpp`, `tests/interactive_test.cpp` and
  `tests/completion_test.cpp`):
  - `read`, `sysread`, `print -v` and the other builtins that assign a
    name take `name[subscript]`, the subscript expanded (zsh's isident,
    assignsparam and getarg): oh-my-zsh's async prompt (`read -u $fd
    "_OMZ_ASYNC_PIDS[$handler]"`), powerlevel10k's worker (`sysread …
    'buf[$#buf+1]'`); `read -A 'a[2]'` assigns that element or slice
    (zsh's setaparam), where it made a parameter named `a[2]`.
    (ReadM20b.ElementNames)
  - `functions -M [-s] name [min [max [shfn]]]`, `+M`, `-m` (its
    patterns with EXTENDED_GLOB, a bad one an error), the listing and its
    errors (zsh's bin_functions -M): the math function
    runs the shell function, $0 its own name, `$?` kept, and its value is
    zsh's lastmathval, the last expression it evaluated (stored once per
    evaluation and for a function's arguments, not at each
    sub-expression as zsh does, which cost 3% on `(( y += sin(i) ))`; the
    values are the same: arguments, `(( ))`, subscripts and integer
    assignments in the function were checked against zsh); `math recursion
    limit exceeded` at 256 nested evaluations; `[#base]` reset at the top
    level only.  powerlevel10k's prompt calls `_p9k_on_expand()`.  C04
    tests 7-11 and Z02zmathfunc (6) pass now, off the skip list: zsh's
    Test/ suite 1627 of 2110 passing, 471 listed (78% of those run).
    (FunctionsM20b.*)
  - `exec {1}>&-` closes the fd positional parameter $1 holds
    (powerlevel10k's `_p9k_do_dump`).  (RedirM20b.CloseThroughPositional)
  - In double quotes a `{` in a nested `${…}` doesn't pair with a `}`
    (zsh's dquote_parse counts `${` only): `"${${:-%F{070\}}+}"` in
    powerlevel10k's prompt was shown as its source.
    (SubstM20b.InnerBraceInDoubleQuotes)
  - zsh/complist makes the `menuselect` and `listscroll` keymaps with
    zsh's bindings (oh-my-zsh's `bindkey -M menuselect '^o' …` failed),
    gone on unload (ComplistM20b.Keymaps); with it loaded, `$ZLS_COLORS`
    (compsys's list-colors) colours listings as complist.c does: `no fi di
    ln … ex lc rc ec tc sp` with zsh's defaults, `(group)` prefixes,
    `*.ext`, `=pattern=col[=col…]` with (#b) groups coloured in the
    match, `ln=target` (colour and type mark the target's), orphans, the
    type mark in `tc`, the padding in `sp` (CompletionM20b.ListColors,
    .ListColorsLinkTarget); and `$LISTPROMPT` (list-prompt) means no "do
    you wish to see all" question (prezto).
  - A listing's explanations and messages show their `%B %b %S %s %U %u
    %F %f %K %k` as attributes (zsh's printfmt; prezto's `%F{yellow}-- %d
    --%f`), not stripped.  (CompletionM20b.ExplanationAttributesAndListPrompt)
  - compadd `-F` patterns are compiled with compadd's EXTENDED_GLOB:
    prezto's `^[-[:alnum:]]##(…)##` ignored-patterns for ssh's
    hosts-domain and hosts-ipaddr.  (CompletionM20b.IgnoredPatternsAreExtended)
  - A command word's alias is expanded in the words completion reads,
    unquoted, where the lexer reads a command, recursively but not into
    itself, the words after a separator in it starting the command
    (zsh's get_comp_string unless COMPLETE_ALIASES): oh-my-zsh's `alias
    ls='ls -G'` gives _ls `ls -G`.  (CompletionM20b.AliasesExpandInTheWords)
  - `$TTY`: the terminal standard input names, else standard output's,
    else /dev/tty's (zsh's init_io); powerlevel10k's instant prompt stats
    it.  (InteractiveM20b.TtyParameter)
  - `zle reset-prompt` expands the prompt with the status the line began
    with (zsh's pre_zle_status), not a widget's or a `zle -F` handler's:
    prezto's sorin prompt showed `✘ 2`.
    (InteractiveM20b.ResetPromptShowsTheLinesStatus)
  - Each function of a hook (precmd_functions, …) starts with the hook's
    `$?` and `$pipestatus`, not the function before it's (doshfunc's
    noreturnval): powerlevel10k's `_p9k_precmd` comes after
    `_p9k_do_nothing`.  (InteractiveM20b.HookFunctionsSeeTheStatus)
  - After RPROMPT the attributes the main prompt left are put back (zsh's
    put_rpmpt to pmpt_attr): text typed after powerlevel10k's frame took
    its RPROMPT colour; the cell is made when the prompts are expanded,
    not at each refresh.  (InteractiveM20b.RpromptRestoresThePromptsAttributes)
  - `zle redisplay` draws everything again from the prompt (zsh's
    resetneeded): prezto's expand-or-complete-with-indicator's `...`
    stayed on the line.  (InteractiveM20b.RedisplayDrawsItAll)
  - In a forked child of an interactive shell the line editor's terminal
    fd, closed there, is no longer the shell's: `{fd}>…` may take its
    number and `2>&$fd` use it (`_call_program: 10: bad file descriptor`
    in every git completion).  (InteractiveM20b.TerminalFdFreeInASubstitution)

**Left after 20b**
- Listed in `tests/realworld/expected.txt`:
  - prezto's `git checkout fea<Tab>` (group-name ''): jfsh offers
    `feature` in a `local head` and a `head` group, zsh only the first, so
    jfsh's isn't a unique match and gets no space; _git's heads and the
    tags offered (comptags / _alternative) differ.
  - Menu selection (`menu-select`, zsh/complist's selection, its
    `menuselect` keymap now there but unused) and the list-prompt pager
    (a listing taller than the screen is shown whole): phase 15d's.
- Found on the way: `getopts a 'o[1]' -a` assigns nothing (`typeset -p
  o`: "no such variable: o"; zsh assigns `o=(a)` through setsparam:
  getopts doesn't use assign_var's element path); `print -1` is "bad option: -1" (zsh prints
  `-1`); zsh keeps its terminal fd open in a subshell, jfsh
  closes it, so `{fd}` numbers in a `$(…)` of an interactive shell are one
  lower (10, zsh 11); preexec's `$2` is the whole line in jfsh, zsh's is
  size-limited text (`print -r -- ` for a line with a long quoted word);
  list-colors' `sa` (suffix aliases) isn't looked at; an unquoted
  `${${:-a{1\}}+}` is zsh's "closing brace expected", jfsh's `unmatched
  "`.
- The rest of 20a's Left list but `functions -M`; CI (the matrix,
  sanitizers, `-Werror`, a ztst calibration run with `--shell zsh`, and
  this corpus with a fetch), benchmarks beyond the start times above, and
  packaging, as in the M20 plan.

**Phase 20c — done** (branch `jfsh-m20c-locale-options`): the first
classes of 20a's skip list.  zsh's Test/ suite: 1693 of 2110 passing
(80%), 405 listed, 12 skipping themselves as under zsh (1627 before);
D07multibyte (46 of 50), V07pcre (9), X02zlevi's and X03zlebindkey's
multibyte tests, Y01's multibyte prefix, A03 test 7, A04 test 39, B02
tests 37-38, E01 tests 3 and 67 and E03 test 1 are off the list.  Tests
`…M20c` in `tests/locale_options_m20c_test.cpp`.
- `$LANG`, `$LC_ALL` and `$LC_COLLATE`/`CTYPE`/`MESSAGES`/`NUMERIC`/`TIME`
  set the locale as zsh's setters do (`core/locale.h`, `src/core/
  locale.cpp`: params.c's setlang, lc_allsetfn, langsetfn, lcsetfn,
  scanendscope and endparamscope), each as its change is made, with the
  value then: the parameter table notes an assignment or unset
  (`note_assigned`) and runs the setter as the operation ends
  (`flush_locale`; typeset calls it once it has written; a new local is
  noted once it hides the exported one, as zsh's createparam runs delenv
  first); at the end of a scope with a local of one (a prefix assignment's
  too) the setter runs with the value restored, the local gone from the
  environment, then endparamscope's step (`f() { local
  LC_CTYPE=en_US.UTF-8 }` leaves UTF-8 with LANG unset, as zsh); within
  one command too (`LANG=… x=${#y}`, `${LANG::=…}`).  `setlocale(LC_ALL,
  "")` reads the environment as zsh's is when its setter runs (the
  exported values before the change: `unset LANG` of an exported LANG
  keeps its locale, as in zsh).  The environment's own values set no
  setter at the start.  The shell starts with `setlocale(LC_ALL, "")` (it
  set only LC_CTYPE and LC_COLLATE); LC_NUMERIC stays C, where jfsh
  formats and reads numbers (zsh's `printf %f` under a `,` locale prints
  `1,5`, jfsh `1.5`: a deliberate difference, as before).  The fixture's
  Shell puts the test process's locale back.  A function's hidden local
  (`local -h LANG`, or `local LANG` under a global `typeset -h LANG`) is
  a plain parameter, as zsh's typeset_single makes it: no setter runs as
  it is made, assigned, unset or ends (`ParamTable::locale_setter`: a
  local runs it only with PM_ZSH_SPECIAL; a prefix assignment's
  parameter is special as what it shadows is, so `LANG=C cmd` over a
  hidden local runs none, made or ended).
  (LocaleM20c.AssignmentsSetTheLocale, LocaleM20c.FromTheEnvironment)
- What is multibyte follows: `read -d` takes a multibyte delimiter whole
  and `read -k N` counts characters; `print -X`/`-x` count columns by
  character width (zsh's zexpandtabs); the delimiters of `${(r£5££X£)x}`
  and the other flags' arguments may be multibyte (get_strarg);
  `[[:IDENT:]]` has no character past ASCII under POSIX_IDENTIFIERS
  (wcsitype); a byte past ASCII is no letter of a name whatever the
  locale says (`$\xe9` stays text, as zsh's typtab; macOS's isalpha()
  takes Latin-1 letters in a UTF-8 locale); `printf %q` with no argument
  left prints nothing, not `''`.  (`read -d €` of `a\€b€`: jfsh's
  backslash quotes the whole character, `a€b`; zsh's quotes its first
  byte and loses its last, `a\342\202b`.  Left as it is.)
  (LocaleM20c.MultibyteFollowsTheLocale)
- `$(<file)`, `$(0<file)`: the shell reads the file itself when the
  substitution is that one redirection alone (zsh's getoutput and
  simple_redir_name), with no `$READNULLCMD`; the name is expanded as one
  word; a file it can't open is `no such file or directory: f` and
  status 1, else the status stays and an assignment's is 0.  The ztst
  driver's `ZTST_slurp` reads with `$(<file)` again, as ztst.zsh.
  (CommandSubstM20c.ReadsTheFile)
- ALL_EXPORT exports what is made (zsh's createparam: arrays and
  associations get the attribute, the environment only scalars) and what
  an assignment sets (assignstrvalue), typeset's too, after its `+x`.
  What typeset makes exported with no value (`typeset -x y`, ALL_EXPORT's
  `typeset y`, `local -x z`, a tie's scalar until its array is assigned)
  is in the environment only once assigned or typeset again (PM_NO_ENV;
  zsh's export_param).  (OptionsM20c.AllExport)
- RC_QUOTES: `''` inside `'…'` is a `'`, as zsh's lexer reads it, in a
  word, `${…}`, a case pattern in parentheses, a condition's pattern and
  so under eval; kept as `'\''` in the word, so `functions` shows
  `'in'\''fn'` where zsh shows `'in'fn'` (its own output doesn't read
  back).  A `$(…)`'s text is kept as written (parsed again under the
  option: its here-documents keep `''`).  `${(qq)x}` quotes a `'` as `''`
  (zsh's quotestring).  (OptionsM20c.RcQuotes)
- typeset -m as zsh's bin_typeset: `pattern=value` assigns, each
  parameter that matches goes through typeset as if named, a local made
  for each with `+g` (or without `-g` under NO_GLOBAL_EXPORT), with or
  without `-h`; with nothing to change they are shown, with `-g` not; `+m`
  lists names (with `+g` none, as zsh's scanmatchtable looks for
  PM_LOCAL); a pattern that doesn't compile is `bad pattern : [` and
  status 1, the others go on.  (TypesetM20c.PatternLocals)

**Left after 20c**
- D07multibyte, listed: identifiers with multibyte letters (`hähä=3`,
  `$hähä` without POSIX_IDENTIFIERS: the lexer, the parser and the
  expansion take ASCII names only); `$'é'` after `LC_ALL=C` (with the
  `$'é'` item above); a byte that starts no character matches the
  character of its code point in a bracket (`[[ $'\xcc' = [$'\ucc'] ]]`);
  `[[:INCOMPLETE:]]` and `[[:INVALID:]]`.  Done in 20q.
- Under RC_QUOTES zsh's `${x/''''/Q}` matches no `'` (its pattern text,
  `'` among quotes, is read again); jfsh's does.  With the `functions`
  difference above.
- A read-only local of a special in a function (`readonly LANG=C`,
  `local -r HISTSIZE=1`, `typeset -r TERM=x`) is zsh's "read-only
  variable" error, which ends the function; jfsh makes it and goes on.
- Under RC_QUOTES zsh's listings quote a `'` as `''` (quotedzputs:
  `typeset -p`, `alias`, `set`, an association's keys and values); jfsh's
  `shell_quote` still writes `'\''` (it reads back the same).  It takes
  no options: its 50-odd callers would pass RC_QUOTES.
- Y01completion's tests 3, 5, 6, 9, 17, 20-23 and 25-27 and X02zlevi's
  test 49 pass under `--run-skipped` here (their reasons are the zpty
  ones above); not looked at in this phase.  Done in 20d.
- The rest of 20a's Left list; CI, benchmarks and packaging, as in the
  M20 plan.

**Phase 20d — done** (branch `jfsh-m20d-zpty`): the zpty class of 20a's
skip list.  zsh's Test/ suite: 1849 of 2110 passing (88%), 249 listed,
12 skipping themselves (1693 before); W02jobs (11), W03jobparameters (3),
X04zlehighlight (12), X02zlevi (94) and Y03arguments (97) pass whole,
Y01completion 25 of 27 and Y02compmatch 56 of 58 (all 150 entries off
the list, 4 listed again with reasons of their own: 146 fewer), and with
the shell's name A01 tests 76-77 and A04 tests 52-58 and 60 (`zsh:`
messages).  Tests `…M20d` in `tests/zpty_m20d_test.cpp`,
`editor_test.cpp` and `completion_test.cpp`; six older tests of the
display's bytes take the attributes-off codes and trashzle's clear as
zsh writes them (RegionHighlightColorsTheLine's highlight bytes are
jfsh's: see below).
- Without ZLE (`+Z`, or `unsetopt zle`) the shell's lines are read from
  the terminal as it is set, as zsh's inputline without zle (shingetline,
  the prompt to fd 2): nothing drawn, no bracketed paste
  (`Editor::set_use_zle`, from the REPL before each read; vared still
  edits).  Signals are acted on while it waits: traps run and, under
  NOTIFY, a job's notice comes as it ends (on a terminal only: a pipe is
  read without a poll before each byte, as fast as before).  An EOF
  under IGNORE_EOF, a terminal's or not, is counted and given zsh's
  loop's `zsh: use 'exit' to exit.` (no bell) but for the tenth, which
  exits: nine messages, as zsh's noexitct.
  Echo and canonical input are
  put back into the kept terminal modes only for a ZLE read (zsh's
  zsetterm; `SignalManager::sanitize_shell_modes`), so a zpty's `-echo`
  lasts.  The kept modes are compared without PENDIN and FLUSHO (macOS
  sets PENDIN when canonical input comes back with keys typed ahead; the
  TCSADRAIN that followed waited for the other side, keys typed meanwhile
  echoed), and ZLE goes into raw mode with TCSANOW.
  (InteractiveM20d.NoZleReadsTheTerminal, IgnoreEofWithoutZle,
  IgnoreEofCountsWithoutATerminal)
- Where zsh writes its literal name `zsh` (a message at the top of an
  interactive shell or a -c string, `zsh:1: command not found`, a job's
  status line, "do you wish to see all", SPROMPT's default, "use 'exit'
  to exit", an option error after -c), jfsh writes `shell_name()`: `zsh`
  when run as zsh ($ZSH_NAME, as the ztst runner's Src/zsh runs it), else
  `jfsh` (any other argv[0]: `sh`, `jfsh-x`).  (NameM20d.ZshWhenRunAsZsh)
- `jobs -d`: `(pwd : DIR)` after each job, the directory it was started in
  (`Job::pwd`, $PWD when made), `~`-abbreviated as zsh's fprintdir.
  (JobsM20d.Directory)
- The display as zsh's zrefresh draws it: a fresh draw writes the
  attributes off (`\e[0m\e[27m\e[24m`) and clears to the end without a
  carriage return (PROMPT_CR's `\r` is the read's, zleread's); trashzle
  clears below the line only when something is drawn there; a
  highlight's attributes are turned off after its last character (or the
  line's), so an earlier one under it is set again (zsh's base_atr_off:
  `CDE|31|rCDE|39|CDE|32|u`); with zsh/nearcolor a `#rrggbb` highlight is
  read as the nearest palette colour (the get_color_attr hook,
  `NearestColour`); a memo ends at a NUL; the widget's specials
  ($BUFFER, $region_highlight …) are its own level, so `typeset -p` in
  it shows no -g (`ParamHandlers::function_level`, zsh's makezleparams at
  locallevel + 1).  (InteractiveM20d.ResetAndTrash, RegionHighlightEnds,
  WidgetSpecialsAndMemos)
- Completion: a list already shown is drawn again by clear-screen (zsh's
  resetvideo: showinglist back to -2) while it is valid, no widget but
  completion and display-only ones having run since (else zsh's
  invalidatelist set showinglist to 0: `x ^L`, `^B ^L` leave none), and
  with ALWAYS_LAST_PROMPT (without it zsh printed it above the prompt);
  one still to be shown is drawn either way;
  clear-screen, redisplay, reset-prompt and the other display-only
  builtins leave a menu going (ZLE_MENUCMP); compadd -o takes zsh's order
  words (match, nosort, numeric, reverse, shortened; numeric and reverse
  sort); compstate[to_end] emptied leaves the cursor before the ignored
  suffix (do_single with movetoend 0); compstate[insert] emptied lists the
  matches, even one (`!useline && uselist`); matches an `M:` matcher puts
  in as the same string are one (matcheq); BASH_AUTO_LIST's lastambig (a
  completion that left the matches as they were lists them next time; its
  menu starts after that).  (CompletionM20d.*,
  InteractiveM20d.ClearScreenRedrawsTheList)
- vi mode as zsh's zle_word.c, textobjects.c and zle_vi.c: the word
  motions with a newline a class of its own (an empty line is a word), aw
  and iw as selectword (blanks either side, counts, a visual selection
  going on), J with a count or over a selection, a line-wise yank keeping
  the column the range started in (lastcol, and the ZLE_LASTCOL widgets
  that keep it), `v`/`V` after an operator forcing its range
  character-wise or line-wise, `` ` ``/`'` back to the last jump's
  start, undo in a vi insert taking back its last change (the insert's
  steps merged as it ends; split-undo), a put from `"_` a change `.`
  repeats, visual `C` changing whole lines, `cw` through zsh's wordflag,
  and `cia` taking a `{` in command position alone.  (ViModeM20d.*)
- The heuristic router runs a line with a NUL (system() took the command
  up to the NUL, a quote unclosed, and sent the line to the agent; X04's
  memo test).  (RouterM20d.NulRuns)

**Left after 20d**
- Y01completion test 24 (and 26, which needs its parameters):
  _parameters' extra-verbose values come from `typeset -m`, whose
  association elements are in jfsh's order, not zsh's hash table's; the
  values' control characters show as `$'\C-@'` where zsh's listing has
  `'^@'`; and a listing line cut at the terminal's width loses its
  list-colors end code (zsh cuts the text before `ec`).
- Y02compmatch tests 27 and 40: completing in the middle of a word with
  `m:{a-zA-Z}={A-Za-z}` and with `r:|[A-Z0-9]=** r:|=*`, the second Tab's
  unambiguous string and insert positions differ (zsh's cline merging).
- zsh's zwcputc writes a character's attributes as its own state has
  them: every "on" attribute again when they differ from the last
  character's (`\e[1m\e[4m\e[31mc` where jfsh writes `\e[4mc`), and an
  attribute it believes still on (`lastatr`, which `\e[0m` doesn't clear)
  turned off again; jfsh writes the change from the terminal's actual
  state.  The screen is the same; X04 passes; the bytes differ with
  overlapping highlights.
- Under `--run-skipped` C04 tests 27, 32, 34 and 39 and D06 test 34 pass
  here too (listed for other classes; not looked at).
- Without ZLE, `print hi^D` (the EOF key ending a partial line) runs the
  line at once, and the next ^D exits: the one-byte reads see macOS's ^D
  terminator as a 0-byte read.  zsh keeps reading: `C> `, and later runs
  `hiprint alive` with the next line.  (zsh too reads a byte at a time;
  its lexer takes a line without a newline as unfinished.)
- `zle -R "status" one two three` in a widget: zsh shows a blank row and
  the strings listed (`one    three  two`) below the line; jfsh only the
  status.  As on main.
- ^C while a line is read without ZLE: zsh's tty echoes `^C`, writes no
  newline, and drops the next line read (`abc^Cprint after` runs nothing;
  errflag in its inputline), then prompts; jfsh writes a newline, prompts
  and runs the next line.
- vi undo: `abc ESC A x ^_ y ESC u` (undo bound in viins) leaves `` in
  zsh, `abc` in jfsh: zsh's mergeundo after an undo back to the group's
  start links the new change with the one before the insert (changeno
  past vistartchange + 1).  As on main.
- Found by the 20d review, outside this phase: vicmd `G` doesn't move the
  cursor to the buffer's end; `d'a` (and `` d` `` motions to a mark) with
  the mark on the same line deletes the line where zsh does nothing; a
  second `.` in a row doesn't repeat (`abc ESC Axy ESC . .`: zsh
  abcxyxyxy, jfsh abcxyxy); PROMPT_SP writes one space fewer than zsh (78
  against 79 at 80 columns); under TERM=dumb zsh writes no attribute
  reset or clear while jfsh's hard-coded xterm codes (now also
  `\e[0m\e[27m\e[24m`) still go out.
- The rest of 20a's Left list (run-help, here-documents, print/printf,
  typeset, aliases, parameter expansion, V01's module files, the compat
  corpus's leftovers) and 20c's; CI, benchmarks and packaging, as in the
  M20 plan.

**Phase 20e — done** (branch `jfsh-m20e-heredoc-runhelp`): the run-help
and redirection classes of 20a's skip list.  zsh's Test/ suite: 1880 of
2110 passing (89%), 218 listed, 12 skipping themselves (1849 before);
Z03run-help (12) and A04redirect (78) pass whole, and five more entries
that were `which -x2` (B02 test 53, C02 58, C04 28) or input MULTIOS (E01
44 and 46) are off the list: 31 fewer.  Tests `…M20e` in
`tests/heredoc_runhelp_m20e_test.cpp`; Echo.WriteErrors takes zsh's
silence for `echo x >&-`.
- A function named after a precommand modifier (`builtin`, `command`,
  `exec`, `noglob`, `-`) is called in its place, but after `builtin` or
  `command`; a disabled one is a command's name (zsh's execcmd_exec looks
  the modifiers up in the builtin table, after the functions:
  `Executor::is_precommand`, in exec_simple's noglob scan and
  parse_precommands; an `exec -a builtin` value is no `builtin`).  Z03's %prep defines `builtin`, which run-help's
  helpers call.  (PrecommandsM20e.FunctionsTakeModifierNames)
- Here-documents as zsh's gethere: the delimiter's quotes removed and
  `$'…'` decoded, nothing expanded (`c_escapes` moved to core/utf8 for
  the parser), `<<-` stripping its tabs too; with an unquoted delimiter a
  backslash-newline joins the lines (the second keeps its tabs) and an
  escaped backslash doesn't, so `functions` shows the body joined.
  (HeredocM20e.DelimiterQuoting, LineContinuation)
- `whence`/`which`/`where -x N` (`-xN`): a function's indentation N spaces
  a level, 0 or less none, else "number expected after -x"; `type` takes
  no -x.  `function_text` takes the indentation, so a here-document's
  body (or a line in it starting with a tab) is left as it is
  (`functions -x` too, which also takes `''` and negative numbers as 0);
  an autoload stub is indented the same way.
  (HeredocM20e.TwoInALineAndIndentation)
- Input MULTIOS (zsh's addfd and closemn): a second input redirection to
  an fd splits it into a pipe from a cat of the sources in order (the
  first, then each one added), a pipeline stage's pipe first
  (`EF_STAGEIN`: `cat a | sed … <b`); an input and an output to one fd
  are "file mode mismatch on fd N" (an error that ends the line).  A
  target that globs to several words has its redirections put after the
  others, as xpandredir appends them (`cat <in* <<<x` reads x first).
  (RedirM20e.InputMultios)
- print, echo and printf writing to a closed stdout (`>&-`) return 0 with
  no message of their own (bin_print's CLOSE_CLEANLY).  As zsh's
  execcmd_exec flushes stdout and checks ferror after each builtin not
  given its own fd 1, jfsh flushes what stdio holds (`pwd`, `typeset -p`)
  and warns `write error: …` (no builtin name) for that or for what print
  couldn't write, again after each builtin while fd 1 is still the
  closed fd or the same file (a broken pipe), as zsh's buffer keeps
  failing (`ExecContext::stdout_error`, `note_stdout_error`).  A builtin
  forked for itself (a job, a pipeline stage: `print x >&- &`) has no fd
  1 of its own there, as zsh's forked command saves none
  (`mForkedSimple`).  (RedirM20e.ClosedStdout)
- CONTINUE_ON_ERROR: an error in a script or standard input ends its
  command line only (zsh's main loop goes on), not in a -c string or a
  sourced file, nor for `${x?}`.  A failed assignment in front of a
  special builtin under POSIX_BUILTINS is fatal there too, and that exit
  (exec_failed) runs no EXIT trap or zshexit, as zsh's exit(1).
  (ContinueOnErrorM20e.ScriptGoesOn)
- Assignments in front of `exec` with redirections stay under
  POSIX_BUILTINS (zsh's nullexec without save_params).
  (RedirM20e.ExecAssignmentsUnderPosixBuiltins)
- Here-document and here-string temp files are made mode 0600 whatever
  the umask (fchmod; zsh's gettempfile sets umask 0177), so `umask 0777`
  doesn't make them unreadable.
  (RedirM20e.HereDocumentsUnderAnyUmask)

**Left after 20e**
- 20d's leftovers: Y01 tests 24 and 26 (`typeset -m` order and
  listing), Y02 tests 27 and 40 (cline merging), zwcputc's attribute
  bytes, C04 27/32/34/39 and D06 34 passing under `--run-skipped` (listed
  as dependent), `print hi^D` without ZLE, `zle -R` with strings, ^C
  while reading without ZLE, the vi undo merge, and the 20d review's vi,
  PROMPT_SP and TERM=dumb items.
- `nocorrect() { … }`: zsh takes `nocorrect` as the reserved word and
  `() { … }` as an anonymous function run at once; jfsh's parse error.
- Under POSIX_BUILTINS, a failed redirection of a special builtin or a
  missing `.` file inside a function exits the shell (zsh's exit(1), no
  traps), but jfsh still runs the function's own EXIT trap (`f() { trap
  "echo FT" EXIT; set x >/nonexist/a; }; f` prints FT).  A failed
  assignment in front of one runs no trap, as in zsh.
- The rest of 20a's Left list (print/printf, typeset, aliases, parameter
  expansion, V01's module files, the compat corpus's leftovers) and 20c's;
  CI, benchmarks and packaging, as in the M20 plan.

**Phase 20f — done** (branch `jfsh-m20f-print-alias`): the print/printf
and aliases classes of 20a's skip list.  zsh's Test/ suite: 1906 of 2110
passing (90%), 192 listed, 12 skipping themselves (1880 before);
B03print (66) and A02alias (18) pass whole, and D01prompt 8 (`print -P
-f`) and D04parameter 135 (`printf %n` of a bad name) are off the list
too: 26 fewer.  Tests `…M20f` in `tests/print_alias_m20f_test.cpp`;
BuiltinsM7Review.BuiltinsAsZshC runs in a UTF-8 LC_CTYPE, as zsh did.
- printf (and print -f) as bin_print's printf-style loop (`Printf::run`):
  the format's escapes read first (a \c ends it and it runs once; a `%`
  from an octal or hex escape stays literal, GETKEY_PRINTF_PERCENT), then
  `%N$` taking argument N of those its pass started at, `*` and `*N$`
  widths and precisions (after which arguments go on from there), one of
  each flag, numbers read as strtoul(…, 0) (`%.010d` is octal), each pass
  after a `%N$` starting past the highest argument used, and "N: argument
  specifier out of range" against what is left; `%n` setting what the
  pass printed (a new name an integer, as setiparam); `%s`/`%b` widths in
  characters under MULTIBYTE (bytes in the C locale), `%q` widths in
  bytes; `%e`…`%G` reading a strtod constant first (`Infinity`, `NaN`)
  with Inf and NaN printed as `inf`/`-inf`/`nan` without the width;
  `%o`…`%X` reading zstrtoul_underscore's constants (`1_000`, `0b101`);
  the directive in "invalid directive" cut at a NUL; numbers printed in
  zsh's LC_NUMERIC (`%'d` grouping, the radix).  That locale is now kept
  as zsh's setters set it (`numeric_locale`: the environment's at first,
  then what LANG, LC_ALL and LC_NUMERIC give, an empty or unknown name
  changing nothing), not worked out from the parameters on each use;
  read for each directive, as a math function an argument calls may
  assign it; at the start, with a name the system doesn't know in the
  environment, a valid LC_NUMERIC, else LANG unless LC_ALL is set (an
  approximation of zsh 5.9, see Left after 20f); zsh/langinfo's
  RADIXCHAR and THOUSEP use it too, and the test shells reset it.
  (PrintfM20f.ExplicitArguments, ArgumentOutOfRange, CountDirective,
  InfinityAndNaN, Directives, LongResults, NumericLocale,
  NumericLocaleFromABadEnvironment)
- print -f: -P, -D, -o/-O and -m apply to the arguments (nothing printed
  when -m or a sort leaves none, "no pattern specified" without one), -r
  runs the format once, -s and -z store it and -S prints it, and an
  error that stops the format stores nothing.  -v (print and printf) of
  an array variable makes one element a pass of the format.
  (PrintfM20f.PrintFormatOptions, IntoAnArray)
- An alias's text is followed by a space only when no blank follows it
  in the input (zsh's checkalias), and that space doesn't make the next
  word an alias candidate: only a text ending in a space does (not a
  tab, as inpoptop), so `QQQ QQQ` and `\bar \bar` expand once and
  `alias -g S=\"` opens a string at the blank after it.  After such an
  alias a suffix alias doesn't apply (zsh's incmdpos).  The flag is the
  alias's own (a suffix alias's text ending in a space makes the word
  after the file name a candidate), and a word expanded for following
  such a text passes it on to its own text's first word (zsh resets
  inalmore only for a word not expanded: `alias sudo='echo sudo '
  ll='ls -l' ls='ls -G'; sudo ll` runs `ls -G -l`; also wrong on main).
  (AliasM20f.NextWordAfterAlias)
- `!`, `coproc` and `time` are alias candidates in command position
  (par_sublist expands before taking them); a separator, pipe or
  parenthesis token is looked up by its text as a global alias or after
  an alias ending in a space (zsh's exalias on a token without tokstr),
  so `alias -g '&&=…'` works, a function definition's `()` (INOUTPAR)
  as `()`, not `(`; under POSIX_ALIASES neither.  In command
  position an alias for `{` applies to `{word` (gettokstr's lone `{`).
  (AliasM20f.SeparatorsAndReservedWords)
- whence/type/which of `name.ext` with a suffix alias for `ext` (told by
  the suffix: `txt: suffix alias`), `type -w` of a global alias `global
  alias`; `alias -L` warns "invalid alias 'x=y' encountered while
  printing aliases" for a name with `=` and writes `--` before a name
  starting with `-` or `+`.  (AliasM20f.SuffixAliases, ListingAsCommands)
- NO_ALIAS_FUNC_DEF (the default): `name ()` with the name read from an
  alias whose text the `()` isn't in is "defining function based on
  alias `name'" and a parse error near `()` (zsh's hasalias in
  par_simple; a suffix alias named by its suffix, kept among a token's
  aliases under a NUL so a regular alias named `.txt` isn't mistaken
  for it).
  (AliasM20f.AliasFuncDef, AliasFuncDefOfSuffixAlias)
- An interactive line (and standard input read as a script) is checked
  for completeness with the shell's aliases and options, so `alias
  \{=echo` makes `{ begin` complete; and the heuristic router takes a line
  the shell parsed (with its aliases, which `zsh -n` lacks) as shell
  without running `zsh -n` (B42 for those lines).
  (AliasM20f.IncompleteWithAliases, ParsedLineRunsUnderHeuristic)

**Left after 20f**
- 20e's leftovers: 20d's (Y01 tests 24 and 26, Y02 tests 27 and 40,
  zwcputc's attribute bytes, C04 27/32/34/39 and D06 34 passing under
  `--run-skipped` as dependent, `print hi^D` without ZLE, `zle -R` with
  strings, ^C while reading without ZLE, the vi undo merge, the 20d
  review's vi, PROMPT_SP and TERM=dumb items), `nocorrect() { … }`, and
  POSIX_BUILTINS fatal errors inside a function running its EXIT trap.
- `echo hi >f; exec 1<f; pwd; exec 1<f; true` warns twice in jfsh, once
  in zsh: reopening the same file on fd 1 should clear the pending stdout
  error (20e review).
- A backslash-newline inside a here-document's delimiter word isn't
  removed as zsh's lexer removes it (`$'cat <<E\\\nOF\na\nEOF\nE\nOF'`;
  20e review).
- Global aliases on special tokens are looked up only where par_simple
  and par_sublist expand aliases, not wherever zsh's lexer meets the
  token (20f review): `alias -g '>=X'; eval 'echo a > /dev/null'` (zsh
  `a X /dev/null`, jfsh nothing); `alias -g ';=;echo S;'` then a `for`
  loop (zsh a parse error, jfsh runs it); `alias -g '}=X'; eval '{ echo
  a; }'` (zsh a parse error, jfsh `a`); `alias -g '||=&&'; eval '[[ -n a
  || -z a ]]'` (zsh status 1, jfsh 0).  And, from before 20f, `alias
  x='echo $(x)'; eval x`: zsh an empty line, jfsh `parse error near )`.
- Locale variables from the environment pass through their setters in
  environment order (zsh's createparamtable); jfsh applies
  setlocale(LC_ALL, "") once plus a fixed LC_NUMERIC fallback, so an
  unknown name before or after LC_ALL can give a different locale (all
  categories): `LC_ALL=bogus LC_NUMERIC=de_DE.UTF-8` zsh `1.5`, jfsh
  `1,5`; `LANG=de_DE.UTF-8 LC_ALL=bogus` zsh `1,5`, jfsh `1.5`;
  `LC_NUMERIC=bogus LANG=de_DE.UTF-8 LC_ALL=bogus` zsh `1,5`, jfsh
  `1.5` (printf "%.1f" 1.5); `LANG=en_US.UTF-8 LC_ALL=bogus` and
  `x=éé; print ${#x}`: zsh 2, jfsh 4, as on main (20f review).
- print -S with -f prints, as zsh; `-x`/`-X`, `-c`/`-C`, `-l`, `-N` and
  `-n` mean nothing with a format, as in zsh (not checked beyond that).
- The rest of 20a's Left list (typeset, parameter expansion, subscripts,
  command substitution, xtrace, options, V10/V11, C04 autoload paths,
  V01's module files, the compat corpus's leftovers) and 20c's; CI,
  benchmarks and packaging, as in the M20 plan.

**Phase 20g — done** (branch `jfsh-m20g-typeset`): the typeset class of
20a's skip list.  zsh's Test/ suite: 1924 of 2110 passing (91%), 174
listed, 12 skipping themselves (1906 before); B02typeset (79) passes
whole, and V10private 24 (B02 run again with zsh/param/private loaded)
is off the list too: 18 fewer.  Tests `TypesetM20g.*` in
`tests/typeset_m20g_test.cpp`, run with init_shell_params's tied
specials.
- `typeset -m`/`+m` list each pattern's parameters in turn (bin_typeset
  scans the table once a pattern; within one, still sorted, not zsh's
  hash order).  (TypesetM20g.PatternsListedInTurn)
- -u and -l keep the value as assigned and map its case where zsh's
  getstrvalue does with VALFLAG_SUBST: in a substitution, after the -L/-R/-Z
  padding (map_case, multibyte), and byte by byte in the environment
  (copyenvstr); typeset -p, ${(P)name}'s name (neither padded nor
  mapped now) and arithmetic read the value.
  (TypesetM20g.CaseMappedWhereRead)
- Ties: a NUL join character prints as `''`; tying again with another
  join character splits the array joined with it (`typeset -T VAR=a+b
  var; typeset -T VAR var +` gives `a b`; with a value the old one
  stays); a scalar of the scope that isn't tied keeps its value, split
  into the array, and its export but with +x (a read-only one's goes
  in too, then zsh's zerr); a user's tie finds its array in the scalar's scope or the
  nearest outside it (`typeset +x -T` of a local is global, so the array
  is), and that array is unset when the local scalar's scope ends (not
  a local array of the scope; a local tie keeps the pair entries it
  replaced, `mTieShadows`, and puts them back at the scope's end, so
  `typeset -T X x; f() { local -T Y x; }` leaves X and x tied).
  (TypesetM20g.NulJoinCharacterShownEmpty, TieReSplitWithNewJoinCharacter,
  TiedScalarKeepsValueAndExport)
- Tied specials: a function's local of $PATH (or another tied scalar)
  stays tied (`typeset -T PATH path=(…)`); a local of the array ($path,
  which has no getter of its own) is a tied special array, empty unless
  the scalar's local of the scope holds the pair's value, not made
  unique when created; so `typeset MANPATH; manpath=(/ /); typeset -UT
  MANPATH manpath` in a function works.  $ZSH_EVAL_CONTEXT and
  $zsh_eval_context are tied (zsh emulation), `readonly tied …` in +m.
  (TypesetM20g.TiedSpecialLocals, EvalContextIsTied)
- A special counts as read-only by design (typeset -p leaves it out) by
  PM_RO_BY_DESIGN ($PPID now has it) or as a getter with no setter, not
  for being read-only: `readonly PATH` in sh shows `export -r PATH=/bin`.
  POSIX `export -p`/`readonly -p` list arrays and associations only with
  -a or -A, as `NAME=( … )`.  Under POSIX_BUILTINS typeset of a read-only
  parameter without -r (but export, and a change of type) is zsh's zerr
  "read-only variable", also `typeset ro` with no options.
  (TypesetM20g.SpecialMadeReadonlyShown, PosixListingWithArrays,
  PosixBuiltinsReadonlyRedeclared)
- `enable -r`/`disable -r` (with -m, and listings, sorted) turn reserved
  words on and off: the keyword table's, the typeset family's (then a
  builtin's name, its words split), `[[`, `!`, `{`, `}` and `nocorrect`.
  The reserved word typeset runs its builtin even when that is disabled,
  and never a function of its name.  With -m (builtins and functions
  too) the status is 1 when no pattern matched anything or one doesn't
  compile ("bad pattern : [", zsh's bin_enable).
  (TypesetM20g.DisabledReservedWord, DisabledSyntaxWords)

**Left after 20g**
- 20f's leftovers, above: 20e's (with 20d's), the pending stdout error on
  reopening fd 1, the backslash-newline in a here-document's delimiter,
  global aliases on special tokens and `alias x='echo $(x)'`, locale
  variables in environment order, print -f's other options.
- Line numbers (`$LINENO`, error messages) after an alias whose text
  contains a newline are one lower than zsh's (zsh counts the alias
  text's newlines): `alias nl=$'echo a\necho b'; nl; nonexist` in a
  script, zsh `:4:`, jfsh `:3:`; same on main (20f review).
- `typeset() { … }` (the reserved word typeset before `()`) is a parse
  error in jfsh; zsh defines the function (which the reserved word never
  runs).
- Tie lifetimes still differing from zsh (also on main): a nested
  `typeset +x -T` (`f() { local BAR=a:b; typeset +x -T BAR bar; g;
  typeset -p bar }; g() { local BAR=c:d; typeset +x -T BAR bar; }`: zsh's
  bar is unset in f after g, jfsh's `( c d )`); `typeset -T BAR
  bar=(1); f() { local BAR=a:b; typeset +x -T BAR bar; }; f` (zsh leaves
  both unset, jfsh the global BAR tied to `( a b )`); `unset -v bar;
  bar=(n)` in such a function (jfsh keeps `( n )` after it returns, zsh
  unsets it); `a=(1 2); typeset -T A a` (zsh empties a, jfsh keeps it).
- -u and -l map the case before a subscript's (i), (I), (r), (R) search
  the value; zsh searches the value as it is: `typeset -u x=abc; print
  ${x[(i)B]} ${x[(i)b]} ${x[(I)b]}` zsh `4 2 2`, jfsh `2 4 0` (plain
  ranges agree).
- `zsh -f -c 'readonly A=a:b; typeset -T A a'` exits 0, jfsh 1 (as a
  script file both 1): a zsh quirk.
- `typeset -m` within one pattern lists sorted, not in zsh's hash table
  order (Y01 test 24 depends on it).  `local PATH; typeset -U path` in a
  function: jfsh's local path is `( )`, zsh's `( '' )` (the empty local
  scalar's value split, one store).  With `env -i`, zsh -f's $path
  has its built-in default (`/bin /usr/bin /usr/ucb /usr/local/bin`),
  jfsh's is empty.
- The rest of 20a's Left list (parameter expansion, subscripts, command
  substitution, xtrace, options, V10/V11, C04 autoload paths, V01's
  module files, the compat corpus's leftovers) and 20c's; CI, benchmarks
  and packaging, as in the M20 plan.

**Phase 20h — done** (branch `jfsh-m20h-param-expansion`): the parameter
expansion class of 20a's skip list.  zsh's Test/ suite: 1948 of 2110
passing (92%), 150 listed, 12 skipping themselves (1924 before);
D04parameter (226) passes whole: 24 fewer listed.  Tests
`ParamExpansionM20h.*` in `tests/param_expansion_m20h_test.cpp`.
- The lexer drops a backslash-newline after an unquoted `$` (every one,
  as gettokstr) and one after `$(` (cmd_or_math_sub): `$\⏎(cmd)`,
  `$\⏎((1+2))`, `$(\⏎(1+2))`, `$\⏎(` a parse error on line 2.
  (ParamExpansionM20h.LineContinuationAfterDollar)
- `${x:offset:length}` read as check_colon_subscript: after the colon
  anything but a letter, `&`, an operator or nothing (`${x::3}`, `${x: }`
  0); a `:` in `${…}`, `$(…)`, `$[…]` or backquotes doesn't end the offset,
  one in parentheses does; modifiers may follow (`${x:1:h}`, per element
  of an array); an empty length, or one that doesn't parse (`${x:0:${\"}}`),
  is a modifier: "unrecognized modifier" (`` `$' ``).  After them only
  modifiers, not operators: `${x:1:2:#c*}` is the error, which names
  the character only where zsh's lexer made no token of it
  (modifier_error: `/`, `+`, `3` named, `#`, `-`, `|`, `$`, `\` not; in
  double quotes only `$`, backquotes and a backslash before `` $ \ ` " }``;
  never a byte zsh metafies, 0x83-0xa2; also for an unknown modifier
  after another, `${x:h:#c}`, and `:F` without its `:expr:`, which was a
  bad substitution on main).  In double quotes an
  array is cut, then joined (quoted_array_with_offset; modifiers after it
  are checked on the whole value and dropped, as zsh's).
  (OffsetsAndModifiers, QuotedArrayCutBeforeJoined)
- `#` is a length only before a name, a digit, `* @ ? $ -`, `#}` or
  `:-` (Me And My Squiggle): `${##""}`, `${##1}`, `${###<->}`, `${#:+x}`
  are `$#` with an operator, `${#!}` a bad substitution.
  (HashAsLengthOrCount)
- GLOB_SUBST leaves a quoted part of a `${x:-word}` operand literal; only
  `${~x}` makes it a pattern (ParamResult::glob 1 or 2).
  (GlobSubstKeepsOperandQuotes)
- Operands: the `=` operand of a result SH_WORD_SPLIT or `${=…}` splits
  (PREFORK_SINGLE) doesn't split a command substitution, so `${v:=$(cmd)}`
  assigns the output whole; `${==x:-$y}` has no SH_WORD_SPLIT in its
  operand (PREFORK_NOSHWORDSPLIT); IFS whitespace at a split operand's
  start and separators at its end cut it from the text beside it
  (MULTSUB_WS_AT_START/_AT_END: `x${:- foo }y` is three words), not where
  a quoted empty string is.  `${(A)=a=$x "c d"}` splits the words where
  unquoted (`a b 'c d'`), and the result isn't split again; a quoted
  subject's words are unquoted once split (`${(f)"$(true)"}` is none).
  The split operand's words are put by Scan::put_split_words, out of
  param_put's frame (the nested ${…} path is 32 bytes a level smaller).
  (OperandsUnderShWordSplit, SplitWordsOfQuotedText)
- Parameters: an empty scalar is one empty element of a tied array
  (colonsplit: `PATH=` leaves `$#path` 1, so does `FOO=` of a user tie);
  a special or tied array assigned a scalar stays an array (`path=`,
  `foo=` are `( '' )`); a new local of a special array given an empty
  value is empty (`local path=`).  Unsetting a side of a local tie
  leaves both locals unset, not removed (20g's leftover: `x=(1 2); f() {
  local -T Y x=(5); unset Y; x=(9); }` keeps `( 1 2 )`).  $SHLVL is
  special: unset, it stays, and is an exported integer again once
  assigned (an assignment to an unset special keeps its type), so
  D04's SHLVL tests after `unset SHLVL` see it exported; the implicit
  exec's decrement was already zsh's.  (TiesAndEmptyValues,
  ShlvlKeptWhenUnset)
- (z): a redirection before a command and its target keep command
  position (`> x (a)` gives `(` `a` `)`); a `$(…)` whose commands don't
  parse (Parser, recursively, with the shell's options; input that ends
  early is fine; in `"…"` too, where a `'` is a character; nothing in
  backquotes; comments in it only with (Z:c:) or (Z:C:), also for where
  the word's `$(…)` ends) ends the splitting, the rest one word; the
  comment scanner of (Z:c:) skips `$'…'`; RC_QUOTES is off for (z)'s
  lexer, so `'a''b'` stays as written; (Z:n:) takes a newline as no `;` though
  a command starts after it (LEXFLAGS_NEWLINE, in place of blanking the
  newlines, which reached into `$(…)`); the lexer for (z) gets the
  shell's options, and under LEX_ACTIVE (zsh's LEXFLAGS_ACTIVE) a quote
  CSH_JUNKIE_QUOTES ends at a newline ends the word there.  (ZSplitting)
- Also found: the 20g leftover `local PATH; typeset -U path` now gives
  zsh's `( '' )`.

**Left after 20h**
- 20g's leftovers, above (but for `local PATH; typeset -U path`, done).
- From 20g's approving review: a nested function that makes a local tie
  of an array then `typeset -g -T`'s a caller's local scalar to that
  array destroys the global pair at return (`typeset -T X x=(1 2); f() {
  local Y=a:b; g; }; g() { local -T Z x=(6); typeset -g -T Y x; }; f`:
  zsh keeps `[1 2] [1:2]`; the mTieShadows LIFO pop stops early; main
  kept the pair).  Re-tying an already tied array to another scalar
  leaves the old scalar tied (`typeset -T X x=(1 2); typeset -T Y x`:
  zsh unsets X; same on main).  `disable -a`/`-s` fail with "only
  builtins and functions can be disabled", and `-am`/`-sm` return 0
  where zsh returns 1 when nothing matches (same on main).
- Unsetting the array side of a local tie: zsh leaves the array a set,
  empty local (`f() { local X=a:b; typeset -T X x; unset x; typeset -p
  x; }` gives `typeset -a x=(  )`), jfsh an unset one.
- `local SHLVL=5` (a local of a special integer jfsh keeps as a plain
  parameter) is a scalar in jfsh, `-i10` in zsh; after `unset SHLVL;
  (( SHLVL++ ))` zsh shows `-i` (base lost), jfsh `-i10`.  zsh's unset
  special keeps its value for `+=` (though `$SHLVL` reads empty and
  arithmetic 0): `SHLVL=5; unset SHLVL; SHLVL+=1` gives 6, jfsh 1.
- Multibyte text in an offset or a modifier: `${x:1:éb}` is empty in zsh
  (`éb` a multibyte identifier, 0; jfsh's arithmetic has no multibyte
  identifiers), ``unrecognized modifier `\M-C'`` in jfsh; the character
  zsh names for a multibyte or high byte differs (`` `^…' `` for `é`,
  `` `\M-e' `` for a lone 0xa5, jfsh `` `\M-C' ``, `` `\M-%' ``).  (Done
  in 20q, but the control byte after zsh's `^`, see Left after 20q.)
- (z) of `$(case a in a) echo;; esac)` and of an array assignment with a
  `$(…)` that doesn't parse (`a=(1 $(|||) 2) b`) still differ from zsh,
  as on main.  (Done in 20l.)
- A quoted subject that isn't a substitution, `${(s.:.)"$x"}` or
  `${#"x"}`, is zsh's "bad substitution"; jfsh expands it.  A
  backslash-newline inside `${…}` before `(`/`{` (`${x:-$\⏎(cmd)}`) is
  left to the expander, which doesn't drop it.  `$(…)` whose commands
  don't parse is still an error only when run, not at parse time (zsh:
  `echo $(|||)` is a parse error of the line; done in 20l).
- With `--run-skipped`, C04 #27, #32, #34, #39, D06 #34 and Y01 #26 pass,
  also on main (C04's and Y01's are listed as dependent on tests the
  list skips; D06's is out of 20h's class): left listed.
- The rest of 20a's Left list (subscripts, command substitution, xtrace,
  options, V10/V11, C04 autoload paths, V01's module files, the compat
  corpus's leftovers) and 20c's; CI, benchmarks and packaging, as in the
  M20 plan.

**Phase 20i — done** (branch `jfsh-m20i-funcdef`): the functions and
autoload class of 20a's skip list.  zsh's Test/ suite: 1964 of 2110
passing (93%), 134 listed, 12 skipping themselves (1948 before);
C04funcdef (52) passes whole: 16 fewer listed (12 failing, 4 dependent).
Tests `FuncdefM20i.*` in `tests/funcdef_m20i_test.cpp`.
- command_not_found_handler (C04 #12, #13): not implemented at all.  A
  command not found (a name without a slash; not one that can't be run)
  runs it in the forked child with the command line as its arguments,
  $0 the command's name (FUNCTION_ARGZERO; $funcstack keeps the
  handler's), its status (or `exit`) the command's, without the EXIT
  trap (zsh's commandnotfound, _realexit); an autoloaded handler is
  loaded, a disabled one is passed over (Executor::run_not_found_handler).
  `exec name` (and `exec command -p name`) runs it in the shell, which
  then exits with its status; `command -p name` forks for it, the child saying "command not found"
  after the redirections (run_external's `lookup`).
  (FuncdefM20i.CommandNotFoundHandler,
  CommandNotFoundHandlerAfterCommandAndExec)
- The arguments of `() …` (C04 #18, #21): after the body zsh's parser
  leaves the lexer out of command position, so `(` starts a glob word
  (`() { echo $1 } (y|z)*`) and a process substitution is an argument,
  also after a short body `() (cat $1) <(…)`, where it ended the
  subshell's redirections with a parse error.  Which bodies: a subshell
  or group (par_cmd's zsh_construct), a loop's `done`/`}`/`end`, an
  `if`'s `fi` or else branch (Parser::mEndsArgPos, set at the end of
  each and read as soon as the compound is parsed); not `esac`, `]]`,
  `))`, `always`'s `}`, an `if`'s brace branch or a timed pipeline,
  where `(` stays a parse error as in zsh (a negated or coproc body zsh
  refuses after `()` outright: Left after 20j).  par_if no longer
  peeks past its `fi`.  `}(…)` is one word, as zsh's lexer reads it (so
  `() { echo $1 }(y|z)*` is zsh's parse error near `` `}(y|z)*' ``), at
  a word's start or inside one (`x=}(a)`, `x}(N)`); `}()` is still `}`
  and zsh's INOUTPAR, which a parse error names `` `()' ``
  (`f() { echo a; }()`).
  (AnonymousFunctionArguments)
- IGNORE_BRACES and IGNORE_CLOSE_BRACES (C04 #23): `}` is reserved only
  in command position (zsh's exalias), a word as an argument, a `for`
  word, an argument of `() …`, a redirection's target or a word in
  `[[ ]]`: `{ echo OK }` is unclosed.  A parse
  error names its token cut at a newline and after 20 bytes, `...`
  added (yyerror).  (CloseBraceAsWord, ParseErrorTokenCut)
- An autoload's file is parsed with the options of the call: under the
  sticky emulation it was marked in, if that is another (zsh's
  loadautofn runs inside doshfunc; KSH_AUTOLOAD was already looked at
  so).  (AutoloadParsedInStickyEmulation)
- A zsh-style autoload's first run reads as from its file (zsh's
  execautofn_basic sets scriptfilename), so functions it defines are
  from there (C04 #29), and the file's directory is made absolute with
  links resolved (dircache_set).  %x and %I in a function or an eval are
  its file and the line in it (zsh's funcstack->filename, lineno +
  flineno), not the script's (C04 #50): an anonymous function is from
  the file being read; a ksh-style autoload's file, run as its body, is
  from none (empty %x, `:0` in $funcsourcetrace), and the function it
  defined then runs in that frame with that function's file (zsh's
  execautofn_basic); a function defined in an eval counts its lines from
  the eval's (CompiledProgram::eval_line, also in $funcsourcetrace).
  (AutoloadFileNames)
- Autoload with a directory (C04 #31, #33, #35, #38): an absolute
  directory `autoload /dir/name` or `autoload -X /dir` named is the only
  place looked in unless -d (PM_CUR_FPATH; FpathSearch::Autoload); a
  relative `-X` directory is none; `autoload rel/x` is function `rel/x`
  (only `/…` is split, add_autoload_function).  -r and -R look the
  file up at once and remember its absolute directory (check_autoload);
  -R with none found is zsh's zerr, ending the command line.  whence -v
  names a stub's file when its directory is known (`autoload /dir/name`,
  -r).  (AutoloadNamedDirectories)
- FUNCNEST's error is named by the function at the caller's line (C04
  #45): doshfunc has set scriptname.  For an autoload still to be loaded
  (PM_UNDEFINED) zsh leaves scriptname the caller's and only sets $0
  (FUNCTION_ARGZERO), which names the error outside functions in a
  script (`al:4:`), not in `-c` (`zsh:1:`) or inside a function (`x:`);
  jfsh does the same.  (FuncnestErrorNamedByFunction)

**Left after 20i**
- 20h's leftovers, above.
- Out of command position zsh's lexer reads `(` as a word even before a
  blank (`() { echo $1 } ( y|z)*` is a glob in zsh, a parse error in
  jfsh, as for any argument); a parse error after a loop's `done` (or
  an `if`'s `fi`) names the whole word in zsh (`` `(y)' ``), jfsh its
  `(`.
- `autoload ''` lists its stub as `'' () {` in zsh, ` () {` in jfsh.
- PATH_DIRS isn't implemented for command lookup (`dir/name` searched
  along $PATH), so neither is zsh's command_not_found_handler for such a
  name (`setopt pathdirs; nosuchd/zz` runs the handler in zsh; jfsh says
  "no such file or directory", 127).
- `}<(x)` (a process substitution stuck to `}`) is one word in zsh
  (parse error near `` `}<(x)' ``), `}` and `<(x)` in jfsh.
- Without IGNORE_(CLOSE_)BRACES, `echo b >}` is zsh's ``parse error near
  `}'``, jfsh's ``expected target after `>'``; `[[ } == } ]]` errors
  near `==` in zsh, near `}` in jfsh (as on main).
- %x and %I of an autoload's first run under -d or -X: zsh's frame has
  the stub's file from before the load, so `fpath=($PWD/fk); autoload -d
  /nonexist/zs; zs` shows %x `/nonexist/zs` in zsh (whence -v then the
  real `…/fk/zs`), jfsh the real file; `zs() { autoload -X }; zs` shows
  %x `zsh` and %I 2 in zsh, jfsh the file and 1; `f() { autoload -X
  $PWD/fk }; functions -c f zs; zs` %I 2 in zsh, 1 in jfsh.  (jfsh loads
  before the call's frame is made; matching needs the pre-load file and
  the stub's line base kept for that frame.)
- `x=}()` is zsh's parse error near `` `()' ``, jfsh's near `` `}' ``
  (`echo a}()` is near `` `}' `` in both).
- zsh's %I in an eval decrements $LINENO as a side effect (prompt.c), so
  a later `%i` in the same prompt reads one less; jfsh doesn't.
- With `--run-skipped`, D06 #34 and Y01 #26 pass, also on main (Y01's is
  listed as dependent on tests the list skips; D06's is out of 20i's
  class): left listed.
- The rest of 20a's Left list (subscripts, command substitution, xtrace,
  options, V10/V11, V01's module files, the compat corpus's leftovers)
  and 20c's; CI, benchmarks and packaging, as in the M20 plan.

**Phase 20j — done** (branch `jfsh-m20j-options`): the options class of
20a's skip list.  zsh's Test/ suite: 1979 of 2110 passing (94%), 119
listed, 12 skipping themselves (1964 before); E01options (93) passes
whole: its 15 entries off the list (14 failing, IGNORE_CLOSE_BRACES
passing since 20i).  Tests `OptionsM20j.*` in
`tests/options_m20j_test.cpp`.
- BRACE_CCL (E01 #8): a set's characters start from NUL (brace_ccl
  skipped 0; zsh's xpandbraces walks all 256).  (BraceCclFromNul)
- `${$…}` (E01 #27): only `${`, `$(` and `$((` nest (zsh's paramsubst);
  jfsh read `${$x}` as `${${x}}`, where zsh has $$ followed by `x`, a bad
  substitution (`${$-x}`, `${$#}`, `${$=x}`, `${$[1]}` are $$ with an
  operator or subscript).  `${+…}` takes a name or a number, under (P) a
  nested `${…}`/`$(…)`, else it is a bad substitution (`${+$}`, `${+:-x}`,
  `${+}`); `[[ -v ]]` with a subscript reads `${name+1}` for it.
  (DollarAfterBraceIsThePid)
- NO_EXEC (E01 #27): jfsh skipped every list; as zsh's execcmd_exec it
  now goes on through them, expanding a simple command's words and
  redirections (Executor::noexec_cmd) without running anything: no
  arithmetic (`$((…))` gives nothing), no subscript evaluated (zsh's
  getindex and getarg: `${h[a.b]}`, `${a[1+]}` give nothing, no math), no
  assignment (`${x=…}`), no `${x?}` error, no globbing; a here-document's
  or here-string's text isn't expanded.  Assignments alone, compound
  commands and timed pipelines aren't looked at, but a compound
  command's redirections are expanded; command and process
  substitutions run, under NO_EXEC themselves.  An expansion error ends
  the line, status 1; otherwise $? stays, but for a command
  substitution's status.  (NoExecExpandsTheWords)
- KSH_TYPESET (E01 #40, #42): a word of typeset run as a builtin, or of
  any command under MAGIC_EQUAL_SUBST, is one word from an `=` after its
  start on (quoted or not, as zsh's stringsubst with asssub sets
  PREFORK_SINGLE): no splitting of `$(…)`, `${=x}`, an array joined;
  brace expansion still makes words (Scan::ksh_assign).
  (KshTypesetKeepsTheValueOneWord)
- PATH_DIRS (E01 #52): a name with a slash, not at its start nor after
  a leading `.` or `..`, is run as it is if it can be, else looked for
  along $PATH (not hashed), for whence, `=cmd` and `:c` too (zsh's
  execute and findcmd, Executor::find_command); not found it is "command
  not found", and command_not_found_handler runs for it.  (PathDirs)
- PRINT_EXIT_VALUE (E01 #58, #59): not implemented before.  Reading
  commands from stdin (SHIN_STDIN), a builtin's or function's non-zero
  status run in the shell (not a subshell) is told as `zsh: exit N`
  while its redirections last (zsh's execcmd_exec); an anonymous
  function's too, also in a subshell (execfuncdef); not after `exit`.
  In an interactive shell a job's non-zero status or any signal is
  reported by its status line (`zsh: exit 1     /usr/bin/false`, zsh's
  printjob), a ^C's newline before it; a pipeline whose last stage ran
  in the shell shows its one process's text
  (JobTable::format_foreground).  An anonymous function
  whose arguments fail to expand now ends the line as any command does
  (20i's leftover).  (PrintExitValue, PrintExitValueOfAJob)
- RESTRICTED (E01 #68): only `unsetopt restricted` was refused.  Now
  cd/pushd/popd, assigning, making local or unsetting the parameters zsh
  restricts (PATH, path, MODULE_PATH, module_path, UID, EUID, GID, EGID,
  USERNAME, HISTSIZE, SAVEHIST, IFS and restrictparam's SHELL, HISTFILE,
  LD_*; ParamTable::restricted; typeset only listing them, otherwise a
  zerrnam ending the line with status 0, and `typeset -m` passing them
  by, in listings too, but `+m`), a command
  named with a slash (in the child) or by `command -p`, `hash name=path`
  and `hash -d`, writing redirections and `exec cmd` (before its
  redirections) are refused with zsh's messages.  (Restricted)
- WARN_CREATE_GLOBAL, WARN_NESTED_VAR, `functions -W` (E01 #78, #80,
  #82, #83): not implemented before.  ParamTable::check_warn (zsh's
  check_warn_pm, nothing to pay with both options off) before an
  assignment (not one in front of a command or typeset's), `${x=…}`,
  arithmetic (`numeric`), read, for, select (and its $REPLY), print -v,
  printf -v and %n, getopts and strftime -s: a global made in a function (not in a
  subshell forked in it, ExecContext::fork_func_depth) or a parameter of
  an enclosing scope set (not an element of an existing one), named by
  the innermost function (an array assignment says `array`, also to an
  association; only `(AA)` says `associative array`).  `functions
  -W`/`+W` sets FN_WARN_NESTED,
  WARN_NESTED_VAR on in the function, off in those it calls but an
  anonymous one, as -T for XTRACE.  (WarnCreateGlobal,
  WarnNestedVarAndFunctionsW)
- LOCAL_LOOPS (E01 #88): not implemented before.  Under the caller's
  LOCAL_LOOPS (the options are back by then) a `break` or `continue` a
  function leaves ends with it, warned of ("`break' active at end of
  function scope", zsh's doshfunc).  (LocalLoops)
- RM_STAR_SILENT (E01 #91): not implemented before (and zpty's $REPLY
  was an integer, so `zpty -r -m s REPLY pat` failed with a math error).
  An interactive shell reading the terminal asks before `rm *` or `rm
  dir/*` with an unquoted `*`, rm named past the precommand modifiers
  (`command rm *`, `- rm *`; not under noglob, nor `builtin rm`, no
  such builtin), once all the words are expanded and before any of them
  is globbed, then globbed in order (Expander::rm_star_ask,
  Executor::check_rm_all: zsh's checkrmall and getquery, the count of
  files, RM_STAR_WAIT; what was typed ahead is dropped, then a key is
  read); a no ends the line.  ^C at the question is a no, nothing
  echoed and no newline; one during RM_STAR_WAIT's wait makes the answer
  a no too (zsh's errflag once the queued SIGINT runs), status 1.  zpty,
  ztcp and zsocket put the fd in $REPLY as text (zsh's
  setiparam_no_convert).  (RmStarAsks,
  RmStarWaitInterrupted, RmStarNotAskedOtherwise, ZptyReplyIsAScalar)

**Left after 20j**
- 20h's leftovers, above.
- Out of command position zsh's lexer reads `(` as a word even before a
  blank (`() { echo $1 } ( y|z)*` is a glob in zsh, a parse error in
  jfsh, as for any argument); a parse error after a loop's `done` or an
  `if`'s `fi` names the whole word in zsh (`` `(y)' ``), jfsh its `(`.
- zsh refuses a negated or coproc body after `()` outright: `() ! {
  echo a }` is its parse error near `` `!' ``, `() coproc { … }` near
  `` `coproc' ``; jfsh runs them.
- `autoload ''` lists its stub as `'' () {` in zsh, ` () {` in jfsh.
- command_not_found_handler's `$1` is argv[0] as given: `- nosuch` gives
  `-nosuch` in zsh and `exec -a foo nosuch` `foo`; jfsh passes `nosuch`.
- `}<(x)` (a process substitution stuck to `}`) is one word in zsh
  (parse error near `` `}<(x)' ``), `}` and `<(x)` in jfsh.
- Without IGNORE_(CLOSE_)BRACES, `echo b >}` is zsh's ``parse error near
  `}'``, jfsh's ``expected target after `>'``; `[[ } == } ]]` errors
  near `==` in zsh, near `}` in jfsh (as on main).
- %x and %I of an autoload's first run under -d or -X: zsh's frame has
  the stub's file from before the load, so `fpath=($PWD/fk); autoload -d
  /nonexist/zs; zs` shows %x `/nonexist/zs` in zsh (whence -v then the
  real `…/fk/zs`), jfsh the real file; `zs() { autoload -X }; zs` shows
  %x `zsh` and %I 2 in zsh, jfsh the file and 1; `f() { autoload -X
  $PWD/fk }; functions -c f zs; zs` %I 2 in zsh, 1 in jfsh.  (jfsh loads
  before the call's frame is made; matching needs the pre-load file and
  the stub's line base kept for that frame.)
- `x=}()` is zsh's parse error near `` `()' ``, jfsh's near `` `}' ``
  (`echo a}()` is near `` `}' `` in both).
- zsh's %I in an eval decrements $LINENO as a side effect (prompt.c), so
  a later `%i` in the same prompt reads one less; jfsh doesn't.
- Under NO_EXEC zsh's `${x?}` on an unset x stops the command's
  expansion silently (paramsubst returns NULL without an error), so a
  later error in the same command isn't reported; jfsh expands on.
- WARN_CREATE_GLOBAL and WARN_NESTED_VAR aren't checked for the module
  builtins that set parameters (zpty, sysread, zstat, zparseopts, ztcp
  …: zsh's setsparam warns there), nor for `typeset name[k]=v`.
- RESTRICTED: `jobs -Z` isn't implemented at all (zsh: "-Z is
  restricted"); ARGV0 isn't supported, so not refused either.  zsh's
  `PATH=x cmd` aborts (134) where jfsh fails the command with 1.
- A process substitution's child reports an error at line 1 of its
  text (`print\n: <(: ${$y})` says `:1:`; zsh `:2:`, the line it is on).
- With `--run-skipped`, D06 #34 and Y01 #26 pass, also on main (Y01's is
  listed as dependent on tests the list skips; D06's is out of 20j's
  class): left listed.
- The rest of 20a's Left list (subscripts, command substitution, xtrace,
  V10/V11, V01's module files, the compat corpus's leftovers) and 20c's;
  CI, benchmarks and packaging, as in the M20 plan.

**Phase 20k — done** (branch `jfsh-m20k-private`): the zsh/param/private
class of 20a's skip list.  zsh's Test/ suite: 1993 of 2110 passing (94%),
105 listed, 12 skipping themselves (1979 before); V10private (24, its
last test B02typeset again with the module loaded) passes whole: its 14
entries off the list.  Tests `PrivateM20k.*` in
`tests/private_m20k_test.cpp`.
- `local -P` (V10 #5, #17-#21): zsh's module takes `local` over while it
  is loaded (setup_ gives it bin_private and private's options), so
  `local -P` declares private parameters; jfsh said `bad option: -P`.
  builtin_local hands a ±P to builtin_private when the module is loaded
  (only a word with a P pays for the look).  private's options are its
  own (`AEFHLPRTUZahilmnprtux`: no -g, `bad option: -T` for ±T as
  bin_private says it; -n kept, the named references being zsh
  master's), its messages named `private` (they said `local`), at the top
  level too (typeset there, -P dropped).  (LocalMinusPIsPrivate)
- A private parameter is special (makeprivate's PM_SPECIAL; V10 #6): an
  assignment can't change its type.  `Param::scalar_special` counts
  PM_PRIVATE, so a scalar, integer or float one refuses an array (`a=(…)`,
  `a+=(…)`, `${(A)a::=…}`, a slice, `typeset -a a=(…)` and `local -a`
  with zsh's `can't assign array value to non-array special`); an array
  one takes a scalar as its one element and an association refuses it
  (`attempt to set slice of associative array`).  (PrivateKeepsItsType)
- `private h[k]` (V10 #7) is refused by typeset with private's name.  On
  the way: `typeset h[k]` with no value sets the element empty (zsh's
  assignsparam of ""), where jfsh said `inconsistent array element or
  slice assignment`.  (ElementsAreNotPrivate)
- `private -h` (V10 #10, #23): makeprivate refuses a special only when the
  new local is special, which -h prevents, so `private -h path`, `-h
  PATH` and `-h SECONDS` make plain privates; jfsh refused every special.
  `${(t)}` of a function's local that -h made plain (`local -h SECONDS`)
  is its own type, `scalar-local-hide` (it was the special's,
  `integer-local-special`).  (PrivateMayHideASpecial)
- Exported privates (V10 #14, #16): an exported private stays in the
  environment of the commands run by the functions it is hidden from
  (zsh keeps its environ entry while it lives); `make_envp` counts a
  caller's private parameters (`ParamTable::for_each(…, privates)`), a
  local further in still deciding.  (ExportedPrivateIsInTheEnvironment)
- V10 #11 (`private -p`, `private +`) passes with the options and name
  fixes above.  Lookups pay nothing new: the checks are flag bits in
  masks already tested, and `local` looks the module up only for a -P
  (or, for an option that isn't local's, an -m).
- From 20j's review: with an INT trap, ^C during RM_STAR_WAIT runs the
  trap right after ` [yn]? `, before the key is read, as zsh does (it ran
  after the answer).  (OptionsM20j.RmStarWaitTrapRunsAtTheQuestion)
- Review round 1: zsh keeps one environment entry per name, the last
  written, so an outer parameter assigned (or exported with a value) in a
  function a private is hidden from decides the entry, also once the
  private is seen again (`() { private G=x; () { G=mod; e }; e }` gives
  `mod` twice; the private's value was taken).  While privates live,
  `note_assigned` records the scope of the parameter written
  (`ParamTable::mEnvOwner`, cleared with the last private, a popped
  scope's entries dropped) and `make_envp` takes that one; with no
  private nothing is recorded.  (A hidden exported private with the
  outer one written makes zsh 5.9 abort at the scope's end: jfsh goes on
  with the last write.)  A bare `+` (or `-`) given to private stays
  (`private +` lists names only again).  A private keeps whatever type
  it has through typeset too (`private -a a; typeset -a a` is fine, `-F`
  of a private integer or `-i` of a float refused; it refused every type
  for an array or association).  A new local -h makes plain takes any
  type, also with an array value (`private -h -A path`, `local -h -i
  PS1`, `local -h -a SECONDS=(1 2)`; refused before, also on main).
  While the module is loaded `local` takes private's options: -m makes
  locals of what matches (zsh's `*name == 'l'`), `private -m` doesn't under
  GLOBAL_EXPORT.  private's options are checked as zsh's execbuiltin
  does, named as typed: a digit after a letter that takes no number is
  `bad option: -3` (`local -P3`), a number that isn't one a bad value
  (`local -L3P` is `bad width value: 3P`; P was taken out of the number).
  At the top level private warns `invalid local scope, using globals`
  under WARN_CREATE_GLOBAL.  Arithmetic gives a private array the value
  as its one element and leaves a private association as it is (zsh's
  setnparam on a special; it was `can't change parameter attribute`).
  The option words are read by one helper (`option_words`) and private's
  letters kept once (`PRIVATE_OPTIONS`).  (EnvironmentHasTheLastWrite,
  BarePlusStays, TypesOfPrivatesAndPlainLocals, PrivatesOptions,
  ArithmeticKeepsAPrivatesType)
- Review round 2: what a prefix assignment hid is assigned back when its
  scope ends (zsh's restore_params), so it is the name's last writer
  (`() { private G=pv; () { G=pre :; e }; e }` keeps the exported global
  for `e`; the private's absence had decided).  private's -p takes no
  number (`-p3` is `bad option: -3`), nor `local`'s while the module is
  loaded.  A private's type can't be taken away either (`typeset +i`,
  `+a`; +E of a -F one leaves it a float).  Every option letter given
  with both signs counts as last given (zsh's one sign per letter: `local
  +h -h -a SECONDS=(1 2)` is a plain array, `-u +u -l` lower case); a
  plain local made anew by a change of type, by assignment or typeset,
  loses -h (`local -h x; x=(a)` is `array-local`), and `${(t)}` of a
  function's local whose type isn't its special's is its own
  (`local -h SECONDS; SECONDS=(1 2)` is `array-local`).
  (EnvironmentHasTheLastWrite, TypeTakenAwayAndLastSign)

**Left after 20k**
- 20h's leftovers, above.
- Out of command position zsh's lexer reads `(` as a word even before a
  blank (`() { echo $1 } ( y|z)*` is a glob in zsh, a parse error in
  jfsh, as for any argument); a parse error after a loop's `done` or an
  `if`'s `fi` names the whole word in zsh (`` `(y)' ``), jfsh its `(`.
- zsh refuses a negated or coproc body after `()` outright: `() ! {
  echo a }` is its parse error near `` `!' ``, `() coproc { … }` near
  `` `coproc' ``; jfsh runs them.
- `autoload ''` lists its stub as `'' () {` in zsh, ` () {` in jfsh.
- command_not_found_handler's `$1` is argv[0] as given: `- nosuch` gives
  `-nosuch` in zsh and `exec -a foo nosuch` `foo`; jfsh passes `nosuch`.
- `}<(x)` (a process substitution stuck to `}`) is one word in zsh
  (parse error near `` `}<(x)' ``), `}` and `<(x)` in jfsh.
- Without IGNORE_(CLOSE_)BRACES, `echo b >}` is zsh's ``parse error near
  `}'``, jfsh's ``expected target after `>'``; `[[ } == } ]]` errors
  near `==` in zsh, near `}` in jfsh (as on main).
- %x and %I of an autoload's first run under -d or -X: zsh's frame has
  the stub's file from before the load, so `fpath=($PWD/fk); autoload -d
  /nonexist/zs; zs` shows %x `/nonexist/zs` in zsh (whence -v then the
  real `…/fk/zs`), jfsh the real file; `zs() { autoload -X }; zs` shows
  %x `zsh` and %I 2 in zsh, jfsh the file and 1; `f() { autoload -X
  $PWD/fk }; functions -c f zs; zs` %I 2 in zsh, 1 in jfsh.  (jfsh loads
  before the call's frame is made; matching needs the pre-load file and
  the stub's line base kept for that frame.)
- `x=}()` is zsh's parse error near `` `()' ``, jfsh's near `` `}' ``
  (`echo a}()` is near `` `}' `` in both).
- zsh's %I in an eval decrements $LINENO as a side effect (prompt.c), so
  a later `%i` in the same prompt reads one less; jfsh doesn't.
- Under NO_EXEC zsh's `${x?}` on an unset x stops the command's
  expansion silently (paramsubst returns NULL without an error), so a
  later error in the same command isn't reported; jfsh expands on.
- WARN_CREATE_GLOBAL and WARN_NESTED_VAR aren't checked for the module
  builtins that set parameters (zpty, sysread, zstat, zparseopts, ztcp
  …: zsh's setsparam warns there), nor for `typeset name[k]=v`.
- RESTRICTED: `jobs -Z` isn't implemented at all (zsh: "-Z is
  restricted"); ARGV0 isn't supported, so not refused either.  zsh's
  `PATH=x cmd` aborts (134) where jfsh fails the command with 1.
- A process substitution's child reports an error at line 1 of its
  text (`print\n: <(: ${$y})` says `:1:`; zsh `:2:`, the line it is on).
- With `--run-skipped`, D06 #34 and Y01 #26 pass, also on main (Y01's is
  listed as dependent on tests the list skips; D06's is out of 20j's
  class): left listed.
- Found in 20k, as on main: at the top level `typeset -h PS1` (-h not
  hiding the special there) gives `${(t)PS1}` `scalar-hide-special` in
  zsh, `scalar-special` in jfsh.  zsh 5.9 reads `private` as a typeset
  word only in what is parsed after the module is loaded (`zsh -c
  'zmodload zsh/param/private; () { private -a a=(1 2) }'` is a glob
  qualifier error there); jfsh always does (also 19d's note).
- zsh/param/private where zsh 5.9's own state goes wrong, left as jfsh
  has it: an exported private hidden while the outer parameter is written
  or exported (zsh aborts when the scope ends; before that `export G`
  without a value puts the outer value in the environment, jfsh keeps the
  private's); `f() { private a=p; g; print $a }` with g assigning the
  global `a=(x y)` shows the global's array in f in zsh (its pm->old
  chain loses the private), `p` in jfsh.  `private -n` and `local -n`
  are taken (zsh 5.9 has no -n; jfsh's references are zsh master's).
- Found in 20k's review, as on main: a typeset word's array value is
  checked before its options, so `local -hg -a SECONDS=(1)` is `can't
  change type of a special parameter` where zsh says `bad option: -g`;
  `local LANG` in a function gives `${(t)}` `scalar-local`, zsh
  `scalar-local-special`.
- The rest of 20a's Left list (subscripts, command substitution, xtrace,
  V11, V01's module files, the compat corpus's leftovers) and 20c's;
  CI, benchmarks and packaging, as in the M20 plan.

**Phase 20l — done** (branch `jfsh-m20l-subscript-cmdsubst`): the
subscript and command-substitution classes of 20a's skip list.  zsh's
Test/ suite: 2004 of 2110 passing (95%), 94 listed, 12 skipping
themselves (1993 before); D06subscript (36) and D08cmdsubst (25) pass
whole: their 11 entries off the list (D06 #34 passed already).  Tests
`SubscriptCmdsubstM20l.*` in `tests/subscript_cmdsubst_m20l_test.cpp`.
- The commands of a `$(…)` are parsed (D08 #19-#21), as zsh's skipcomm
  parses them (parse_event(OUTPAR)): a case pattern's `)`, a comment's
  or a here-document's no longer ends the substitution, which the lexer
  had found by counting parentheses.  The lexer reads a `$(` (also
  `<(`, `>(`, `=(`, and one inside `${…}`, `$((…))`, `"…"`, `name=(…)`
  or an assignment's subscript) with a nested Lexer and Parser on the
  same input, recording what they read (`RecordingInput`), so the word
  keeps the text as written, aliases unexpanded (the parser installs the
  hook, `Lexer::set_cmdsubst_parser`; the lexer reading a token is the
  one whose options and aliases count).  Only the outermost `$(…)`
  records (one nested in it stands as `$()` in the discarded word of its
  own lexer), and a nested lexer reads straight from the source when the
  lexers between have nothing pushed back (`InputSource::source()`), so
  each character is read through a fixed number of layers.  The input
  ending in it is incomplete (an interactive `echo $(case x in` reads
  on), and otherwise zsh's parse error, named from what encloses the `$(`
  (its text, which a comment may close, isn't scanned again): `echo
  $(echo a # x)` is ``parse error near `$(echo a # x)'``, `echo $(case x
  in` adds the parser's ``near `in'``, and `echo $(cat <<E⏎x⏎E)` (the
  end line with the `)` after it) never ends.  `((` (its lookahead for
  `))` and read_arith), the parts of `for ((…))` and the right side of a
  `[[ ]]` comparison read a `$(…)` as one too (`(( v = $(case …) ))` was
  two subshells running `v`).  At expansion `find_close` parses a `$(…)`
  whose text has a `case` word, a `#` starting a word or a `<<`
  (`cmdsubst_close`, the last 8 answers kept), and counts otherwise; a
  nested `$(` inside `(…)` is read as one.  The text keeps its comments
  (they were dropped).
- A `$(…)` whose commands don't parse is the line's parse error (the
  leftover of 20h): zsh's message, then what encloses the `$(`, never
  closed (`unmatched "`, `closing brace expected`, or `parse error near`
  the word, which takes the rest of the input as zsh's does: `echo
  $(|||); echo after` names `` `$(|||); echo after' ``); nothing of the
  line runs; an interactive line is complete.  In (z)'s words the rest of
  the text is the word, after an array's elements before it too
  (`a=(1 $(|||) 2) b` gives `a=(`, `1` and `$(|||) 2) b`, as zsh).
  Backquotes are still parsed when run, as zsh's are.
- After `&&` or `||` separators are skipped and the end of a list leaves
  the rest out, as zsh's par_sublist does: `(echo a &&)`, `{ b || }`,
  `$(true &&)`, `echo a &&` at the end of the input, `false && ; echo b`
  (which is `false && echo b`); jfsh refused them, and with `$(…)` now
  parsed that refused the whole line.  The line editor still reads on
  after `echo a &&`.
- Review round 1: the mutable namespace-scope names are UpperCamelCase
  (`CmdsubstParserHook`, `CurrentLexer`, `CmdsubstRecording`).
- An alias whose text is a group's closing word (`}`, `fi`, `};`) closes
  it after a separator too (D08 #25: `par_list` and `par_list1` expand
  aliases before looking for the end of the list).
- In arithmetic a `"` is a character, which the evaluator skips, and
  `\"` keeps its backslash (D08 #18: `$(( ##\" ))` is 34, the code of
  `"`; jfsh removed the quotes as in a word, so `##\` read a space).
- An association's subscript is read as zsh's getarg reads it (D06 #11,
  #15, #17-#19): quotes are characters and a backslash quotes only `$ \
  ` [ ] ( ) { }`, so `A[\*]` is the key `\*`, `A["e"]` the key `"e"`,
  `A[o\ p]` `o\ p`, `A[i\\j]` `i\j` (jfsh removed quoting as in a
  word); in double quotes `\"` is `"` (zsh's SCANPM_DQUOTED), also in the
  text of what is nested in it.  A new scan mode (`Mode::Subscript`)
  reads keys for lookups, `name[key]=` (`Expander::subscript`) and
  typeset's `'name[key]'=v`, which is expanded again as in zsh
  (`typeset 'h[$k]'=v` is $k's key).  A search's pattern takes a
  backslash left in the text as zshtokenize does: it quotes a pattern
  character after it and is itself one otherwise (`(r)one\"two` finds
  `one\"two`, also in double quotes).  ${${(P)n}[k]}'s rebuilt name no
  longer escapes the quotes of its subscripts.
- A subscript's end is found with its `"` a character, as zsh's
  parse_subscript does (`$A["]"]` is `$A["]` and `"]`).  An index stops
  at a character no expression takes, unread (zsh's mathevalarg:
  `MathOptions::arg`), so `$a[2\,3]` is a range again with the backslash
  kept, `$a[2@]` is `$a[2]`, and `a[\2]=X` and `$a['2']` are `operand
  expected` as in zsh (`illegal character` before); an escaped comma
  makes a range in an expansion too, an escaped bracket counts no depth.
- From 20k's review: a typeset test outside privates pinning the
  last-sign rule (`typeset +x -x a=5` exports; `typeset -x +x b`
  doesn't).  (TypesetLastSignWins)
- (IncompleteCommandSubstitution, CommandSubstitutionIsParsed,
  CommandSubstitutionThatDoesNotParse, AliasClosesAGroup,
  QuoteInArithmetic, KeysKeepTheirQuoting, DoubleQuotedKeys,
  SearchPatterns, SubscriptEndsAndIndexes,
  InputEndingInsideACommandSubstitution,
  CommandSubstitutionInArithmeticAndConditions,
  ConnectorBeforeTheEndOfAList)

**Left after 20l**
- 20h's leftovers, above, but for (z) of `$(case a in a) echo;; esac)`
  and of `a=(1 $(|||) 2) b`, and `$(…)` whose commands don't parse being
  an error only when run (done in 20l).
- Out of command position zsh's lexer reads `(` as a word even before a
  blank (`() { echo $1 } ( y|z)*` is a glob in zsh, a parse error in
  jfsh, as for any argument); a parse error after a loop's `done` or an
  `if`'s `fi` names the whole word in zsh (`` `(y)' ``), jfsh its `(`.
- zsh refuses a negated or coproc body after `()` outright: `() ! {
  echo a }` is its parse error near `` `!' ``, `() coproc { … }` near
  `` `coproc' ``; jfsh runs them.
- `autoload ''` lists its stub as `'' () {` in zsh, ` () {` in jfsh.
- command_not_found_handler's `$1` is argv[0] as given: `- nosuch` gives
  `-nosuch` in zsh and `exec -a foo nosuch` `foo`; jfsh passes `nosuch`.
- `}<(x)` (a process substitution stuck to `}`) is one word in zsh
  (parse error near `` `}<(x)' ``), `}` and `<(x)` in jfsh.
- Without IGNORE_(CLOSE_)BRACES, `echo b >}` is zsh's ``parse error near
  `}'``, jfsh's ``expected target after `>'``; `[[ } == } ]]` errors
  near `==` in zsh, near `}` in jfsh (as on main).
- %x and %I of an autoload's first run under -d or -X: zsh's frame has
  the stub's file from before the load, so `fpath=($PWD/fk); autoload -d
  /nonexist/zs; zs` shows %x `/nonexist/zs` in zsh (whence -v then the
  real `…/fk/zs`), jfsh the real file; `zs() { autoload -X }; zs` shows
  %x `zsh` and %I 2 in zsh, jfsh the file and 1; `f() { autoload -X
  $PWD/fk }; functions -c f zs; zs` %I 2 in zsh, 1 in jfsh.  (jfsh loads
  before the call's frame is made; matching needs the pre-load file and
  the stub's line base kept for that frame.)
- `x=}()` is zsh's parse error near `` `()' ``, jfsh's near `` `}' ``
  (`echo a}()` is near `` `}' `` in both).
- zsh's %I in an eval decrements $LINENO as a side effect (prompt.c), so
  a later `%i` in the same prompt reads one less; jfsh doesn't.
- Under NO_EXEC zsh's `${x?}` on an unset x stops the command's
  expansion silently (paramsubst returns NULL without an error), so a
  later error in the same command isn't reported; jfsh expands on.
- WARN_CREATE_GLOBAL and WARN_NESTED_VAR aren't checked for the module
  builtins that set parameters (zpty, sysread, zstat, zparseopts, ztcp
  …: zsh's setsparam warns there), nor for `typeset name[k]=v`.
- RESTRICTED: `jobs -Z` isn't implemented at all (zsh: "-Z is
  restricted"); ARGV0 isn't supported, so not refused either.  zsh's
  `PATH=x cmd` aborts (134) where jfsh fails the command with 1.
- A process substitution's child reports an error at line 1 of its
  text (`print\n: <(: ${$y})` says `:1:`; zsh `:2:`, the line it is on).
- With `--run-skipped`, Y01 #26 passes, also on main (listed as
  dependent on tests the list skips): left listed.
- Found in 20k, as on main: at the top level `typeset -h PS1` (-h not
  hiding the special there) gives `${(t)PS1}` `scalar-hide-special` in
  zsh, `scalar-special` in jfsh.  zsh 5.9 reads `private` as a typeset
  word only in what is parsed after the module is loaded (`zsh -c
  'zmodload zsh/param/private; () { private -a a=(1 2) }'` is a glob
  qualifier error there); jfsh always does (also 19d's note).
- zsh/param/private where zsh 5.9's own state goes wrong, left as jfsh
  has it: an exported private hidden while the outer parameter is written
  or exported (zsh aborts when the scope ends; before that `export G`
  without a value puts the outer value in the environment, jfsh keeps the
  private's); `f() { private a=p; g; print $a }` with g assigning the
  global `a=(x y)` shows the global's array in f in zsh (its pm->old
  chain loses the private), `p` in jfsh.  `private -n` and `local -n`
  are taken (zsh 5.9 has no -n; jfsh's references are zsh master's).
- Found in 20k's review, as on main: a typeset word's array value is
  checked before its options, so `local -hg -a SECONDS=(1)` is `can't
  change type of a special parameter` where zsh says `bad option: -g`;
  `local LANG` in a function gives `${(t)}` `scalar-local`, zsh
  `scalar-local-special`.  `f(){ local -h IFS; IFS=(a b); IFS=x; print
  -r ${(t)IFS} }` gives `scalar-local` in zsh, `scalar-local-special` in
  jfsh (a flag bit for "made plain by -h" would fix it).  `zmodload
  zsh/param/private; export G=glob; () { private G=pv; () { unset G;
  G=pre :; echo rc=$? } }` gives `rc=0` in zsh, `can't change parameter
  attribute` in jfsh.  A hidden IFS still drives word splitting: `f(){
  local -h IFS=x; a="1x2 3"; print -l $=a }` gives `1x2` and `3` in zsh,
  `1` and `2 3` in jfsh.
- Found in 20l: a `$(…)` that doesn't parse over several lines has its
  commands' error named by its own line in zsh (`echo $(|||) x` on line
  2 of 3: `:2:` then `:3:`), by the line the input ended on in jfsh (one
  `ShellError` has one line).  In an interactive shell without
  INTERACTIVE_COMMENTS a `#` in `$(…)` is a word in zsh, a comment in
  jfsh (as on main).  zsh reads `$((…))` as arithmetic first, where a
  `"` or `'` is a character (`$(( ##" ))` is 34), and as a command
  substitution when that fails (cmd_or_math); jfsh's lexer reads its
  quotes as quotes (`bad pattern`) and takes `$((` as arithmetic when the
  next character is `(` (done in 20n).  What a `$(…)`'s lexer read ahead
  from an alias's text past the `)` is dropped (zsh keeps it,
  INP_RAW_KEEP).  A `<(…)`, `>(…)` or `=(…)` among the elements of
  `name=(…)` is still read by counting parentheses (`f=(=(case a in a)
  echo z;; esac))` is a parse error in jfsh).  Parsing each `$(…)` costs:
  `jfsh -n` of 150k substitutions takes about twice main's time, 400
  nested `$(echo …)` 0.48s run (main 0.30s, zsh 0.55s).  `unset 'h[k]'`
  doesn't read its subscript as getarg does (not checked against zsh
  beyond `\[`).
- The rest of 20a's Left list (xtrace, V11, V01's module files, the
  compat corpus's leftovers) and 20c's; CI, benchmarks and packaging, as
  in the M20 plan.

**Phase 20m — done** (branch `jfsh-m20m-grammar-xtrace`): the grammar and
xtrace classes of 20a's skip list.  zsh's Test/ suite: 2017 of 2110
passing (96%), 81 listed, 12 skipping themselves (2004 before);
A01grammar (107) passes whole, E02xtrace but #6 (listed as platform:
zsh 5.9 fails it here too): their 12 entries off the list (E02 "Trace
output with sourcefile and line number" passed already), and E03 #7
(KSH_TYPESET), which passed already on main.  Tests `GrammarXtraceM20m.*`
in `tests/grammar_xtrace_m20m_test.cpp`.
- `!}` is `!` and `}` (A01 #15: `{!}` negates nothing, status 1), as
  zsh's lexer splits a word's last `}` off before it looks for a reserved
  word; jfsh ran a command `!`.
- `-` puts a `-` before argv[0] for any external command (A01 #17; only
  `exec -l` did), and `exec -a`'s value is argv[0] as it is: expanded but
  not globbed, as zsh's execcmd_getargs reads it (A01 #23: `exec -a foo*`
  was globbed), and an empty one too (it was ignored).  The name is a
  `ProgramName` (exec -a's value or the dash) that exec_replace and
  run_external's child apply, and command_not_found_handler's `$1` gets
  it (`- nosuch` gives `-nosuch`, `exec -a foo nosuch` `foo`: from 20l's
  Left list).
- select's menu is laid out as zsh's selectlist (A01 #50): columns down
  then across, as many as $COLUMNS allows, padded to the same width, at
  most $LINES - 2 rows at a time, an empty line showing the next rows
  (jfsh filled 80 columns across with two blanks between items).
- A `$(…)` whose text has a quote never closed, a comment's, is parsed
  at expansion too (A01 #79: `$(# it's⏎echo v)`): find_close gave up at
  the quote before it tried cmdsubst_close.
- In a case pattern `||` is two `|`s, an empty alternative between them
  (A01 #100: `a||b)`, `||b)`; zsh's lexer has no DBAR under incasepat);
  after `|` or `|&` a `;` is skipped as a newline is (A01 #102: `echo a |
  ; cat`, zsh's par_pline skips SEPER).
- xtrace of what a builtin runs goes to the stderr the builtin was traced
  to, from before its redirections (E02 #1: `. ./file 2>log` traced the
  file's commands into log): while a builtin runs with XTRACE on, the
  shell's fd 2 is dupped as zsh's xtrerr is (`xtrace_fd()` in warn.h,
  which every trace writes to), even through an `exec 2>file` in it; a
  function's body traces to its own fd 2 again (zsh's execshfunc).
- `function -T` (with `--` after it) defines a function traced as after
  `functions -T`, named or anonymous (E02 #7-#9: the flag was read and
  dropped): `WC_FUNCDEF_TRACED` in the definition's type.  A traced
  function that redefines itself stays traced (zsh's execfuncdef).
  `functions -W`'s flag no longer lists a function as `# traced`.
- From 20l's review:
  - the body of `name() cmd` (and `() cmd`) is the one command, as zsh's
    par_simple calls par_cmd: a `&&`, `||` or `|` after it is the
    definition's (`f() echo f && echo after` prints `after` at once),
    and `() ! { … }` and `() coproc { … }` are parse errors near the
    word (from 20l's Left list).  `function f cmd` keeps a sublist.
  - a `$(…)` is parsed when it runs, in the shell (zsh's getoutput):
    one that doesn't parse then is `parse error in command substitution`,
    which ends the command line with status 1 (`echo a; echo $(if); echo
    b` stops after `a`); the child runs the parsed program.
  - (z) of `for ((…))` keeps a `$(…)`'s `;` in its part.
  - `[[ a == $(…) ]]` whose `$(…)` doesn't parse is zsh's `parse error:
    condition expected: a`, after the commands' error (par_cond_2 calls
    par_cond_double when its third word is a LEXERR); for `<` and `>`
    and a first word that is an option, as before.
  - the blank line after slurp_nested_at.
- Review round 1:
  - an anonymous function's body traces to its own fd 2 too (`eval '() {
    echo an }' 2>log` puts `+(anon):0> echo an` in log).
  - `[[ a == "$(|||)" ]]` stays `unmatched "`: the condition error
    replaces only a word error that names the word.
  - a file autoloaded as just `function -T name { … }` is its body alone
    (zsh's stripkshdef drops do_tracing): load_autoload clears
    WC_FUNCDEF_TRACED there, so the function isn't traced (also from a
    .zwc).  Under -k or KSH_AUTOLOAD the file runs, and -T counts.
  - (z) of `for ((…))` reads its parts as zsh's lexer does: the first two
    each up to a `;` outside parentheses (`$((1;2))` is whole) and not
    after a backslash (`a=\;;`), a quote a character, the third the rest
    (`a=";` `"; (1;2); b`).
  - none of exec's option words is globbed: `exec -a*` gives argv[0] `*`
    (`Naming::MoreOption`: a word starting with `-` where exec's options
    may go, after `exec`, an option or -a's value, is expanded without
    GLOB; round 2 added the place after -a's value: `exec -a zz -c*`).
  - an exported $ARGV0 is the program's argv[0] (after exec -a's value,
    before `-`'s dash) and isn't passed on to it, but under RESTRICTED
    (zsh's execute: `ARGV0=zz sh -c 'echo $0'` gives `zz`); the
    command_not_found_handler gets it too.
  - an error that stops the EXIT trap (`$(if)`, `$((1/0))`, a readonly
    assignment) makes a `-c` string or a subshell that ran off its end
    exit 1, as zsh's errflag, still set as execlist leaves, does; after
    `exit N`, N (run_exit_trap's `error_fails`, from main's -c path and
    exit_child).  A script file, stdin (`-s`) or an interactive shell
    leaves through zexit with the status from before the trap (round 2:
    round 1 made them 1 too).
- Review round 2 (from the probes of the review):
  - a function's EXIT trap that an error stops (`$((1/0))`, `$(if)`) makes
    the function's status 1, as zsh's lastval after errflag (`f() { trap
    "echo \$((1/0))" EXIT; return 3; }; f` gives 1); the caller goes on.
  - xtrace shows each value a `for`/`foreach` variable takes, `name=value`
    unquoted (zsh's execfor: `+zsh:1> j=a b`).
- (BangBeforeAClosingBrace, ProgramNames, SelectMenuColumns,
  QuoteInACommentInACommandSubstitution, EmptyAlternativesAndSemicolons,
  XtraceOfWhatABuiltinRuns, FunctionDashT, ShortFunctionBodyIsOneCommand,
  CommandSubstitutionParsedWhenRun, ForPartsAndConditionErrors,
  AutoloadedFunctionDashTIsNotTraced, ErrorInTheExitTrap,
  XtraceOfForVariables)

**Left after 20m**
- 20l's leftovers, above, but for `() ! { … }` and `() coproc { … }`
  and command_not_found_handler's `$1` (done in 20m), and xtrace in the
  rest of 20a's Left list.
- From 20l's review: a `$(…)` whose `case` comes from an alias is cut at
  the case pattern's `)` at expansion (`alias zq_c='case'; eval 'echo
  $(zq_c a in a) echo g;; esac)'` gives zsh `g`, jfsh a parse error and
  the rest printed): find_close and cmdsubst_close look at the text
  without aliases.  zsh's word keeps the lexer's tokens, which mark the
  `)`; jfsh would have to record each `$(…)`'s end when the word is
  read.  A subscript holding `$(case …)` is read as zsh's
  parse_subscript reads it, counting parentheses, only where jfsh's
  find_close does (not checked further).
- A `<(…)`, `>(…)` or `=(…)` that doesn't parse when run is zsh's `parse
  error in process substitution`, which ends the command line; jfsh's
  child reports the commands' error and the command runs (`cat <(if);
  echo after` goes on).  (The same parse-in-the-parent as `$(…)`, in
  procsubst_in/out/eq and their redirection callers.)
- A parse error in a short `name()` body on its first line has no line
  number in zsh (par_simple leaves lineno at the body's 0: `(eval): parse
  error near `!'`); jfsh names the line.  `if true⏎then⏎ |⏎fi` is zsh's
  parse error near `fi`, jfsh's near `|` (as on main).
- select with $COLUMNS unset or 0 (a non-interactive zsh without a
  terminal): zsh lays the menu out for the width its terminal database
  gives (10-column cells for `one two three` here), jfsh for 80.
- E02 #6 (listed as platform): beyond zsh's own failure, a function name
  with a NUL is cut at it in jfsh's `which` and `functions` (`$'ba\0z'`
  prints `'ba`; zsh `$'ba\C-@z'`), and in the C locale (LC_ALL=C on the
  command) jfsh prints a name's UTF-8 bytes raw where zsh quotes them
  as `$'\M-…'` (text.cpp's name_text, not quotedzputs).
- With `--run-skipped`, V06 #1 (listed as platform: zsh 5.9 fails it
  here) passes in jfsh; left listed.
- An error in an arithmetic operand of `[[ ]]` (`-eq` and the like) at the
  top of a `-c` string: zsh's shell then exits 0 (`false; [[ 1 -eq
  $((1/0)) ]]`, also with `$(if)` or `"$(if)"`), jfsh 1, as on main; in
  an eval both give 1.  zsh's unknown exec flag message shows a pattern
  character as its token (`-\M-G` for `-*`), jfsh as written.
- Whether a word where exec's options may go is one is decided on the word
  as written (it starts with `-`), not on what it expands to: `x=-c; exec
  $x* /bin/echo hi` globs `$x*` in jfsh (as on main), where zsh expands
  it without globbing and refuses the flag.  Deciding after the
  expansion needs the word expanded without GLOB first and globbed only
  when it doesn't start with `-`.

**Phase 20n — done** (branch `jfsh-m20n-arith-execution`): the arithmetic
and execution classes of 20a's skip list.  zsh's Test/ suite: 2029 of
2110 passing (96%), 69 listed, 12 skipping themselves (2017 before);
C01arith (73) and A05execution (37) pass whole: their 10 entries off the
list, and A07 #1 (the `print -1` fix below covers it) and E03 #16 (it
passed already, since 20m's exported $ARGV0).  Tests `ArithExecutionM20n.*`
in `tests/arith_execution_m20n_test.cpp`.
- `$((` is read as zsh's cmd_or_math reads it (C01 #59, #62): its text up
  to a `)` outside parentheses, brackets, `${…}` and backquotes, as
  dquote_parse reads arithmetic (a quote a character but a `"` in `${…}`,
  a `)` or `]` closing nothing not arithmetic), is arithmetic when another
  `)` follows; otherwise the whole is a command substitution whose
  commands start with `(`, parsed (`$((case foo in foo) print OK;; esac))`,
  `$((echo a) | cat)`).  The lexer's read_dollar_paren (words, double
  quotes, `${…}`, conditions) and the expander's math_close (and
  find_close for a `$((`) decide alike; nested past the stack the
  parentheses are counted as before.  From 20l's Left list: `$(( ##" ))`
  is 34.
- A float parameter that is infinite or NaN reads `Inf`, `-Inf`, `NaN`
  (C01 #51: `(( b = 1e500 )); echo $b` gave `inf`), as zsh's convfloat.
- A word like `-2` is an argument, not options, for every builtin that
  parses its options with parse_options (C01 #69: `print $(( -2#101-16#f ))`
  was `bad option: -2`; A07 #1: `print $?` after a `return -1`),
  as zsh's execbuiltin without BINF_KEEPNUM; fc and zle's -digit callers
  had it already.
- Under POSIX_IDENTIFIERS a parameter that arithmetic creates is a
  scalar, in the format `[#base]` gives (C01 #67; zsh's setnparam).
- A `#!` line the system can't run is run by the shell as zsh's zexecve
  does (A05 #4, #5): an interpreter without a slash is looked for along
  $PATH (pathprog: any file there that is no directory), the rest of the
  line after its first space one argument, then the script and its
  arguments; the line ends at the newline less its trailing blanks; one
  not found, or a line with no newline (`exec format error`, 126), is
  `bad interpreter`.  The ENOEXEC case runs a `#!` interpreter as named.
- `wait`, `fg` … for `%%`, `%+`, `%-` (A05 #33, #34): jfsh's current and
  previous job numbers now go where zsh's curjob and prevjob do:
  - a current or previous number on a slot a running pipeline holds is
    `%%: no such job` (zsh's bin_fg: not in use, or STAT_NOPRINT); with
    no job named, `no current job` as before;
  - a function call (named or anonymous) or `{ … }` alone in a pipeline,
    not the outermost one, gives up its slot as it starts (zsh's
    execshfunc and execcursh: deletejob), so what runs in it takes its
    jobs' numbers from there; a simple sublist (an assignment, a function
    definition, an anonymous function without words or redirections)
    takes no slot, and none is the running pipeline's while it runs
    (execsimple: thisjob -1; JobTable::reserve_none);
  - a command waited for without a job (no job control) moves the marks
    off its slot as printjob deletes zsh's job for it (shuffle_marks);
  - in a subshell job 1, its own, is in use for setprevjob too, so a
    current number left on it is that job; `wait` for it returns 0 and
    deletes it (`wait %1` twice: 0, then `%1: no such job`), and `jobs
    %1`/`kill %1` find it, also without job control (zsh: 0, silent),
    but for a command the subshell runs itself (round 2).
- `repeat`'s count is its word expanded as one, quotes removed, then
  arithmetic (A05 #36: `repeat '?' echo y`; zsh's execrepeat: singsub,
  then mathevali).
- From 20m's review:
  - under -t an error that stops the EXIT trap exits 1 (zsh's loop then
    realexit), for a script, standard input and the interactive shell
    (main's -t path passes error_fails); after `exit N`, N.
  - tests pin a function's failing EXIT trap under ERR_EXIT (`set -e; f;
    echo no` stops with 1), ERR_RETURN, `f || echo or $?` (`or 1`) and
    `f && …` (status 1).
- Review round 1:
  - listings (`typeset -p`, `typeset`, `set`, `export -p`) print an
    infinite or NaN float as `inf`, `-inf`, `nan`, as convfloat's fprintf
    branch (param_value_text); its value as a string stays `Inf`.
  - nested `$((…) )` that are commands no longer cost a parse for each
    level around them (100 levels took 8 s): reading ahead to decide on a
    `$((`, one nested in it that is commands is read to its end counting
    parentheses (MathReadAhead; the text is parsed when it is read again),
    and the expander's find_close reads a `$((` that isn't arithmetic as
    any `$(…)`, parsing it only where its text may hide a `)` (a case
    pattern, a comment, a here-document).  (Reworked in round 2.)
  - vared reads a parameter's name from the front of its word as zsh's
    fetchvalue does: one with more after it is ``not an identifier:
    `-1'`` (`-1` is $- and `1`; a number is a positional parameter).
  - `jobs -1` is a job spec, `wait -1` and `wait 1-2` a pid as atoi reads
    digits and minuses (zsh's isanum), `popd -1` with an empty stack `no
    such entry in dir stack` (the entry is looked for first; `popd +0`
    changes to the current directory again).
  - a backslash before the end character of arithmetic (`)` in `$((…))`,
    `]` or a bracket in `$[…]`) goes when it is expanded, as zsh's Bnull
    (`$(( \) ))` is ``operand expected at `) '``, `$[ #\) ]` `unexpected
    ')'`; was `illegal character: \` and 41).
  - tests for a `#!` interpreter that is a script (ENOEXEC: run as named,
    `#!bin/…` from the current directory).
- Review round 2:
  - reading ahead, a nested `$((` that is commands is read on from where
    what read_math read stands as commands (shell_state: quotes,
    backquotes, `$'…'`, comments, its own nested substitutions skipped),
    not counted on from the middle of a quote (`$(( $(echo $((echo "a)";
    echo 3) | tail -1)) ))` was a parse error; zsh and main 3).  Where
    each such `$((` starts in the input (LexInput::pos) is kept while the
    outermost one is read (MathCommands), and when the text is parsed
    after all it is taken as commands at once, nothing given back to the
    input (each level read through the one around it: still quadratic).
    The expander keeps math_close's and find_close's answers for the
    `$((`s of the word one outermost call looks at (MathCloses), reads a
    nested `$((` through find_close, and looks for what may hide a `)`
    once for the word.  `echo $((echo …) )` nested: 200 levels 0.19 s
    (main 0.14 s), 400 0.49 s (0.28 s), `-n` of 800 0.04 s; 3000 levels
    are zsh's parse error at once (main: 0.71 s, an error in the
    substitution).
  - ArithEnd is set only while the arithmetic text is expanded, not while
    it is evaluated: a math function's `let`/`(( ))` reads its own
    backslashes (`let "z = #\\)"` in one gave an error).
  - `%1` doesn't name a subshell's own job while the subshell runs a
    command itself (zsh's getjob: `jobnum != thisjob`): a pipeline's stage
    (`jobs %1 | cat`: `%1: no such job`, 127) or a simple command put in
    the background (`jobs %1 &`; JobTable::reserve_own holds job 1 for
    it); `( jobs %1 ) | cat` and `{ jobs %1 } &` still find it.
  - vared leaves a name with a subscript after it (`a[1]`) to the lookup.
- (ArithmeticOrCommandSubstitution, InfinityAndNaNInParameters,
  NegativeNumbersAreArguments, PosixIdentifiersMakeScalars,
  ShebangInterpreterAlongThePath, WaitForJobsThatArentThere,
  RepeatCountIsAWordFirst, ErrorInAFunctionsExitTrap; a -t case in
  GrammarXtraceM20m.ErrorInTheExitTrap)

**Left after 20n**
- 20m's Left list, above, as it stands, and 20l's leftovers but for
  `$(( ##" ))` (done in 20n).
- Found in 20n: the continuation prompt inside `$((` is zsh's
  `mathsubst>`/`cmdsubst>` (%_), jfsh's `>` (D01's `%_` entry, listed).
  A parse error inside a multi-line `name=( … )` is named by the line its
  element started on in jfsh, by the line the error was found on in zsh
  (`codes=( 'a' '⏎sleep 1 & …' )`: zsh 15, jfsh 13; not checked further).
  Deeply nested arithmetic `$((…))` still costs time quadratic in the
  depth (as on main: 5000 levels 0.34 s, main 0.22 s); nested `$((…) )`
  that are commands, run, about twice main's time (400 levels 0.49 s,
  main 0.28 s), parsing about linear in the depth; nested `$(echo …)`
  parse quadratic in the depth (from 20l: 800 levels 1.5 s `-n`).  The
  job-slot model doesn't
  reset for a sourced file, whose pipelines zsh makes outermost again
  (execlist's pline_level = 0 under `.`; not checked against zsh).
- Found in 20n's review, as on main: `echo $((echo $((echo $((echo a)
  )) )) )` is zsh's `parse error near )'`, `a` in jfsh (two levels agree;
  a quirk of zsh's ungetting the text it read ahead, not followed).  `$((
  #\] ))` (a `]` closing nothing: commands) is zsh's ``parse error near
  `\n'`` before the line's, jfsh's near `(`.  `(( x = #\) ))` is zsh's
  `unexpected ')'`, a parse error near `=` in jfsh (the `((` lookahead
  counts the escaped parenthesis).  `popd word` (no `±N`) is a silent
  no-op with status 0 in zsh (cd_get_dest pushes the word and pops it),
  `bad argument` (or `directory stack empty`) in jfsh.  `typeset -F`
  lists the `-E` floats too in jfsh, only `-F` ones in zsh.
- Found in 20n's round 2 review, as on main: `read -1` is `bad option:
  -1` (zsh: `not an identifier: -1`, 1) and `limit -1` `bad option` (zsh:
  `no such resource: -1`): their own option loops don't stop at a digit.
  `x=; echo $(( ${x:-\)} ))` is `illegal character: \` (zsh: ``operand
  expected at `) '``: the backslash in `${…}`'s word inside arithmetic).
  `a=(1 2 3); echo $(( a[\)] ))` is a math error (zsh: `invalid
  subscript`).  `echo $(( $(echo $((echo 3) | case 3 in 3) cat;; esac))
  ))` is a parse error (zsh: 3): reading ahead, a nested `$((` that is
  commands is counted, not parsed, so a case pattern's `)` in it ends it.
  vared doesn't edit an element (`vared 'a[1]'`: `no such variable`; zsh
  edits it).  `(( zq_y = 4 \] 2 ))` (a `]` closing nothing) is a
  subshell in zsh (`command not found: zq_y`), arithmetic in jfsh (`((`'s
  lookahead counts only parentheses; with `(( x = #\) ))`, above).

**Phase 20o — done** (branch `jfsh-m20o-small-classes`): the small classes
of 20a's skip list (one or two entries each).  zsh's Test/suite: 2040 of
2110 passing, 58 listed, 12 skipping themselves (2029 before); A06assign,
B01cd, C02cond, D01prompt (but its two self-skips), E03posix, V04features
and V14system pass whole, D03procsubst but its #18 (passing where zsh 5.9
marks it failing, left listed): 11 entries off.  Tests `SmallClassesM20o.*`
in `tests/small_classes_m20o_test.cpp`.
- KSH_ARRAYS (A06 #37, #78): an array's name alone is its element 0, as
  zsh's assignsparam and getvalue: a scalar assigned, `+=`, read, a
  loop's, `${x::=v}` and arithmetic's go there and the array (special,
  tied or local too) stays; arithmetic reads element 0 (an association's
  first value); an association takes no scalar (`attempt to set
  associative array to scalar`, arithmetic leaves it).  In front of a
  command a scalar makes the parameter anew (addvars' unsetparam):
  `A="${A[*]}" cmd` exports the string.
- An array added to a range goes in by the range's end alone (A06 #66:
  `a[-1,-3]+=(x)` after 2; zsh's assignaparam with ASSPM_AUGMENT, then
  setarrvalue, quirks and all: `a[1,-5]+=(x)` replaces four, `a[3,0]+=(x)`
  pads).  A scalar's range likewise (round 1: `s=abcd; s[-1,-3]+=Y` is
  `abYcd`, `s[3,1]+=Y` `aYbcd`; an end that comes to 0 from the end takes
  the first character's place, `s[1,-5]+=Y` `Ybcd`).
- `cd -s` (B01 #4; was taken and ignored): every component must be a
  directory itself, the path through $PWD, else the name as given (zsh's
  cd_try_chdir and lchdir with `hard`): a link, dangling or not, is `not
  a directory`.
- `cd` and `pushd` alone without $HOME (B01 #5): a shell not run as zsh
  starts without one unless the environment gives one, and then says `HOME
  not set` (1), until $HOME is assigned or unset (zsh's `home` is null
  until then; ParamTable::home_null).  Run as zsh, by argv[0] or by
  the file run (a symlink named zsh, as the ztst runner's Src/zsh, under
  `ARGV0=sh`: _NSGetExecutablePath, AT_EXECFN), the shell calls itself
  zsh, as zsh always does.
- `[[ -v a[…] ]]` on an array (C02 #45, from 20j's Left list) is zsh's
  issetvar: the slice's end (a count from either end) within the array;
  `[@]` false (also an association's), `[*]` true; (i) and (I) end one
  past the index they give, (r) and (R) at it (so `a[(i)last]` is false);
  `a[0]` false but under KSH_ZERO_SUBSCRIPT.
- %_ and %^ (D01 #3), and `%(N_…)`: zsh's cmdstack while code runs
  (ExecContext::cmdstack, CmdPush): `if`/`elif` for a condition,
  `then`/`elif-then`/`else` for its branch, `for`, `while`, `until`,
  `repeat`, `select`, `case`, `cursh` for `{ }` and a try block,
  `always`, `cmdand`/`cmdor` after a `&&`/`||` pipeline run, `pipe` for
  each stage after the first, `cond` and `math` after their trace's
  prompt, `cmdsubst` in a `$(…)`, `<(…)`, `>(…)` or `=(…)`; a function,
  a file sourced or a trap's code (round 1: zsh's dotrap) starts with
  none.  PS4's in xtrace, `print -P`'s.
- `=(…)` at the start of a `${…}` operand or a `${x/p/r}` replacement is
  a process substitution (D03 #9; zsh's stringsubst on multsub's word),
  up to the first `)` not quoted; none is ``unterminated `=(...)'``;
  its quotes and backslashes quote nothing once parsed, as zsh's tokens.
- A process substitution's text is parsed in the shell at the line it is
  on (zsh's parsecmd): one that doesn't parse is `parse error in process
  substitution` and ends the command line (from 20m's Left list: `cat
  <(if); echo after`), and its commands count lines from there (D03 #20:
  `(eval):2: command not found`).
- A search of a parameter that isn't set finds nothing, no index (E03 #6:
  `$empty[(i)]` was 0).
- A local of a special that is read-only keeps it read-only (V04 #12:
  `typeset +h EPOCHSECONDS; local EPOCHSECONDS=x` is `read-only
  variable`; zsh's typeset_single), not only zsh's PM_READONLY_SPECIAL
  ones.
- zsystem flock -t sleeps its whole retry interval, a signal or not (V14
  #5: a background job's SIGCHLD cut usleep short; zsh's zsleep).
- From 20n's review, tests: `$')'` in a nested `$((` that is commands,
  `vared 'a[1]'`, `jobs %1` in a background command's substitution
  (ArithExecutionM20n).
- (KshArraysNameIsElementZero, ArrayAddedToARange, CdWithoutSymbolicLinks,
  CdWithoutHome, VCondOnArrayElements, PromptCmdStack,
  ProcessSubstitutionInEnclosedContext, SearchOfAnUnsetParameter,
  LocalOfAReadOnlySpecial, FlockSleepsTheWholeInterval)

**Left after 20o**
- The skip list's larger classes: V11 gdbm (7) and D07 multibyte (4).
- 20m's Left list, above, but for the process substitution that doesn't
  parse (done in 20o); 20l's leftovers but for `$(( ##" ))` (done in 20n);
  20n's Left list, above, as it stands but for:
  - D01's `%_`: done in 20o while code runs (PS4).  The parser's
    cmdstack (PS2's `%_` while a command is read: `mathsubst>`,
    `cmdsubst>`, `for>`, `quote>` …) is not kept: jfsh's continuation
    prompt shows `> `.  zsh pushes it in 38 places of its lexer and
    parser; jfsh's is_incomplete would have to give that stack for the
    point where the input ends.
- From 20n's approving review, as on main (job numbers in a backgrounded
  `( … )`/`{ … }` and `wait %%` in a subshell: done in 20w):
  - `;#` or a here-document holding `)` in a nested `$((` that is
    commands runs mis-split text where zsh gives a parse error;
  - parsing scripts dense with `$((` costs about 25% more than main
    (0.15 s vs 0.12 s for 30k lines); 20o's cmdstack costs about 2% in
    a 200k-iteration loop of if/elif/&&/||/case/{ }/while and a call
    (1.66-1.70 s, main 1.64-1.65 s), and parsing a process substitution
    in the shell 300 `read x < <(echo $i)` 0.28-0.29 s (main 0.27 s).
    (`x=1 &` done in 20s.)
- Found in 20o, as on main (xtrace of `case`, `~` without $HOME, `-v`
  and `${+…}` of an association's search, `A+=x f`: done in 20s; `cd -s`
  through $CDPATH and CDABLE_VARS: done in 20v): under KSH_ARRAYS `(( h =
  3 ))` of an association reads `$h` as its first value in jfsh's key
  order, zsh's hash order.
- 20o's review rounds: round 1 gave traps an empty cmdstack, sent a
  second bound with flags (`[[ -v a[2,(i)3] ]]`) back to `${+…}` (it was
  read as arithmetic), and placed a scalar range's `+=` by its end.

**Phase 20p — done** (branch `jfsh-m20p-gdbm`): the zsh/db/gdbm class of
20a's skip list.  zsh's Test/suite: 2047 of 2110 passing, 51 listed, 12
skipping themselves (2040 before); V11db_gdbm passes whole (29 of 29),
its 7 entries off.  Tests `GdbmM20p.*` in `tests/gdbm_m20p_test.cpp`
(skipped when built without a database library).
- The database is the file named (V11 #15): without GDBM (macOS has
  none here) the module used ndbm, which keeps `file.db`, so `rm -f
  $dbfile` left it and a read-only tie of the missing file worked.  Now
  libc's dbopen() hash (macOS, the BSDs; cmake's `JFSH_HAVE_DBOPEN`)
  comes before ndbm, in the very file named; a read-only open of a file
  that isn't there fails.  GDBM is opened with GDBM_SYNC, as zsh does,
  and its open error is gdbm_strerror's.
- `+=( k v … )` stores each pair (V11 #16): the tie's handlers were an
  array's, so `+=` made one list of the old values and the new words and
  replaced the database with it.  It is a hash's now (`set_hash`, zsh's
  gdbmhashsetfn, for `=( … )`, an odd count refused), so `+=` goes through
  `set_elem` (arrhashsetfn with ASSPM_AUGMENT).
- A tie made where a local is stays local (V11 #19, #20:
  `association-local-special`, zsh's createhash keeping the level; a
  private or hidden local stays so, round 1, so the scope's count of
  privates comes down when it ends); else
  it is global, also from a function.  The database goes with the
  parameter's last handler: `unset`, `zuntie` and the end of a local's
  scope untie it (zsh's gdbmhashunsetfn, gdbmuntie).  The global `tied()`
  map by name is gone: a tied parameter is known by its element getter
  (`DbFetch`, as zsh tests `pm->gsu.h`).  ParamTable::unset_at: a local
  that is unset drops its handlers unless it is a special's local (which
  puts the special's value back), so a local tie is untied there too.
- `$zgdbm_tied` (V11 #21, #22): the tied names, oldest first, a read-only
  array, not special (zsh's ROARRPARAMDEF: `array-readonly`, `typeset
  -ar zgdbm_tied=( … )`); `unset zgdbm_tied` is `read-only variable`.
  An unset of a read-only tie (ztie over one, zuntie without -u) is
  zsh's zerr in unsetparam_pm: the shell ends (ModulesM11's test changed
  to a subshell).
- A forked shell's store is seen (V11 #29: `eval "dbase[k]=v" | fun`).
  dbopen's hash keeps its header and bitmaps in memory and writes them
  back when closed, with no lock: a handle kept open would undo a child's
  stores (the parent's own later stores lost 300 of a child's in a
  probe).  So it is opened, by its absolute path, for each operation (a
  scan once, keys with their values; `=( … )` deletes and stores in one).
  Round 1: a read opens it read-only (a handle opened O_RDWR writes its
  possibly stale header back on close), and each operation holds a flock
  on the file, shared to read and exclusive to write, as GDBM's reader
  and writer locks; what a damaged file gives (a length no string takes)
  is caught and read as nothing.  A background job storing 3000 keys
  while the shell reads 6000 times had lost up to 300 of them and twice
  ended the shell (std::length_error); 30 runs since: 3001, status 0.
  Stores take about 65 µs, fetches 22 µs, a scan of 20000 keys 4 ms.
- (kv) scans come in jfsh's hash order, not the file's: a value of an
  association is an unordered_map everywhere (as for every association,
  see 20o's `(( h = 3 ))`); V11's scans sort with `(o)`.
- From 20o's review: a word added to an array's range goes by the range's
  end alone, as zsh's assignsparam (ASSPM_AUGMENT, kshappend): the element
  before an end N > 0, else the one N counts from the end, or none in
  front, made that element and the word and put back over its place
  (`a[3,1]+=x` `ax b c d`, `a[1,0]+=x` `ax a b c d`, `a[3,-6]+=x` `x a b c
  d`; KSH_ARRAYS `a[1,-5]+=x` `x a b c d`); a range that is the whole
  array (zsh's start 0, end -1: `a[1,-1]`, `a[0,-1]`) takes a new last
  element, onto element 0 under KSH_ARRAYS.  `+=` on an integer or float
  through its whole range adds (`integer j=5; j[1,-1]+=1` is 6; KSH_ARRAYS
  `j[0,-1]`); a range's bounds are evaluated once each, as getarg's
  (round 1: `integer i=0 j=5; j[i++,-1]+=1` gives i=1 j=6; the whole
  key had been evaluated with the comma operator as well), `+=` through
  `[0,0]` or `[0]` is a slice, and `j[2,0]=7` assigns (only `[0,0]` is
  an invalid range).  `[[ -v a[(i)\(] ]]` (parentheses that don't pair, zsh's
  parse_subscript) is `invalid subscript`, the line ends, status 0.
- (DatabaseIsTheFileNamed, AppendStoresEachPair, LocalTieGoesWithItsScope,
  ZgdbmTiedIsAReadOnlyArray, ForkedStoreIsSeen,
  BackgroundWriterWhileReading, PrivateTieStaysPrivate, WordAddedToAnArrayRange,
  NumberAddedThroughItsWholeRange, VWithUnpairedParenthesesIsInvalid)

**Left after 20p**
- The skip list's larger class: D07 multibyte (4).
- 20o's Left list, above, as it stands but for V11 (done in 20p).
- From 20o's approving review:
  - `+=` on a multibyte scalar's range is placed by characters in jfsh,
    by bytes in zsh 5.9, which splits a character (`s=aéçd; s[-2]+=x`:
    zsh `aé\xC3x\xA7d`, jfsh `aéçxd`).  jfsh's is deliberate.
  - The status a subshell ends with on a bad subscript in `[[ -v a[…] ]]`
    is the cond's would-be result in zsh (execsimple's lastval after
    errflag), which comes from how far getindex got: under KSH_ARRAYS
    every bad-math bound gives 0 (`( [[ -v a[1+] ]] )`, `a[2,1+]`,
    `a[-4,1+]`, but `a[(r)y,1+]` 1); without it 1 (but `a[1+,(i)y]` 0);
    `a[(i)y,1+]` (an index search starting a range) 0.  jfsh gives 1 for
    all.  (In an `eval` both agree.)
- Found in 20p: `local` of a tied hash in a function copies the tie (a
  special's local, as jfsh makes for every special with handlers); zsh's
  newspecial does too, but its copyparam reads and then replaces the
  database, untested.  (`j[(r)5,-1]+=1` and `j[1,(r)x]+=1`: done in
  20s.)  A `private` local tied stays private in jfsh; zsh's createhash
  on one is unchecked (no gdbm in /bin/zsh).  The tests run on dbopen
  here: the GDBM build is untested.
- (A word added through a range of two index searches, from 20p's
  review: done in 20s.)

**Phase 20q — done** (branch `jfsh-m20q-multibyte`): the multibyte class
of 20a's skip list.  zsh's Test/suite: 2051 of 2110 passing, 47 listed,
12 skipping themselves (2047 before); D07multibyte passes whole (50 of
50), its 4 entries off.  Tests `MultibyteM20q.*` in
`tests/multibyte_m20q_test.cpp`.
- Identifiers with letters past ASCII (D07 #12): under MULTIBYTE in a
  multibyte locale, without POSIX_IDENTIFIERS (`OptionState::
  wide_idents()`), a name may have letters and digits past ASCII, as
  zsh's itype_end with IIDENT (iswalnum; a byte that starts no character
  ends it).  One helper, `ident_end()` (core/utf8.h), with an ASCII fast
  path, is used by the lexer (`name=(`, `name[`, `{name}>`), the parser
  (assignments, loop names), `$name`, `${name}`, `${#name}`, `${+name}`,
  `${(P)…}`, `${a:^b}`, `(z)`'s assignments,
  `is_identifier()` (typeset, unset, read, vared, `functions -M`, cd's
  CDABLE_VARS, shift), a builtin's assigned names and arithmetic.
  Otherwise `hähä=3` is a command and `$hähä` is `$h` and `ähä`, as in
  zsh.  (The `(p)` flag's `$name` argument stays ASCII: zsh's
  untok_and_escape tests iident, which no byte past ASCII has; round 1.)
  An assignment checks its name again when it runs, as zsh's does: one
  parsed with wide identifiers, run after they went (`setopt
  posixidentifiers; zö=1` on one line, or `LC_ALL=C; zö=3`), is `not an
  identifier: zö` (`zö[1]` with its subscript), status 1, the line
  ended (round 1).  The shell had died on `(eval $expr)` with the D07
  test's word (its `|| exit 1` ran in the shell); #20 failed only after
  that, its locale lost with the shell (not a flake: 5 of 5 runs).
- `\u` and `\U` the locale has no character for (D07 #32): written as
  zsh's getkeystring writes them (`locale_append()`): UTF-8 in a UTF-8
  locale, the old five and six byte forms past U+1FFFFF (`\U7fffffff` is
  `fd bf bf bf bf bf`), else iconv() from UCS-4BE into nl_langinfo's
  codeset, as zsh on macOS (no `__STDC_ISO_10646__`): `\u20ac` is `a4` in
  ISO8859-15, `\u3042` `a4 a2` in eucJP, `\u0153` `oe` in ISO8859-1 (macOS's
  iconv transliterates), nothing past ASCII in C (round 1: cmake's
  `Iconv::Iconv`).  Else "character not in range": `$'…'`, the `(p)`
  flag's arguments and a subscript's `(ps:…:)` separator (reading or
  assigning; round 1) fail with status 1, `(g::)` too; print, echo and
  printf cut the word (printf's format, which is still reused for the
  arguments left: `printf '%s\u00e9|' a b` in C is `ab`, round 1) there and
  go on, and the line ends after the command with its status (zsh's
  zerr; `raise_lookup_error`).  The in-process tests that wrote
  `\u00e9` now set a UTF-8 LC_CTYPE.
- A byte that starts no character in a bracket (D07 #41): matched, and
  a bracket's member, as U+DC00 plus the byte (zsh's WCHAR_INVALID), so
  `$'\xcc'` doesn't match `[$'\ucc']` but `[$'\xcc']`.
- `[[:INCOMPLETE:]]` and `[[:INVALID:]]` (D07 #42): a byte that starts no
  character, the start of one cut off by the end (`utf8_incomplete()`,
  mbrtowc's -2: a lone `\xcc`, `\xe3\x83`, `\xf4\x8f`) or not (`\xe3A`,
  `\xed\xa0`); never under NO_MULTIBYTE or in C.  `Node::class_bad`,
  checked only for such a byte.
- From 20h's Left: `${x:1:éb}` is empty (the length an identifier, 0):
  an offset or length starts at anything but an ASCII letter (zsh's
  ialpha, not the locale's isalpha).  A byte zsh's messages name with
  `%c` (`illegal character`, `unrecognized modifier`) is `zerr_char()`:
  0x80 to 0xbf `\M-` and the character 0x40 above (`\xa5` `\M-e`), but
  0x83 to 0xa2, which zsh keeps metafied, `\M-C` (its Meta byte; round
  1), from 0xc0 `^` and the control character 0xc0 below.
- Found probing: `${(P)n}` leaves text after the name and its
  subscripts, as zsh's fetchvalue (`n='h!x'` is `$h`; `n=hähä` in C is
  `$h`); it had been unset.  Assigning through one (`${(P)n=V}`,
  `${(P)n::=V}`) takes the whole as the name, as zsh does: `not an
  identifier: h!x` (`a[2]x` too), status 1 (round 1).
- From round 1: only ASCII identifiers come from the environment, as
  zsh's createparamtable takes them before MULTIBYTE is set
  (`zq_é=…`, `zq_a-b=…`, `1zq=…` are no parameters and reach no child).
- From 20p's review: a scalar assigned through a reversed range keeps
  what comes after the range's end, as zsh's setstrvalue (`x=abcd;
  x[3,1]=X` `abXbcd`, `x[-1,0]=X` `abcXabcd`, `x[9,2]=X` `abcdXcd`).
  `struct Db` (db_gdbm.cpp) in format-cpp's order: constructors and the
  destructor, the methods, the data members last.
- (WideIdentifiers, IdentifiersStayAsciiOtherwise, PosixIdentifiersOption,
  UnicodeEscapeOutOfRange, InvalidByteInABracket,
  IncompleteAndInvalidClasses, OffsetsAndCharacterNames,
  IndirectLeavesTrailingText, ScalarThroughAReversedRange,
  AssignmentChecksTheNameAgain, IndirectAssignmentTakesTheWholeName,
  UnicodeEscapeInOtherCharsets, EnvironmentGivesOnlyAsciiIdentifiers)

**Phase 20r — done** (branch `jfsh-m20r-completion`): the completion
class of 20a's skip list.  zsh's Test/ suite: 2055 of 2110 passing, 43
listed, 12 skipping themselves (2051 before); Y01completion (27 of 27)
and Y02compmatch (58 of 58) pass whole, their 4 entries off (Y01 #26
was the one listed as dependent).  D03's test zsh 5.9 marks failing is
listed `zsh-fails:`, a category of its own in skip.txt's header, so no
`M20:` entry is left.  Tests `CompletionM20r.*` in
`tests/completion_m20r_test.cpp`.
- Y01 #25's association order is no hash order: typeset prints an
  association sorted by its keys (zsh's printparamvalue scans the table
  sorted, ztrcmp's byte order), as jfsh does.  Its keys came out wrong
  because a brace expansion's character range writes each character as
  zsh's xpandbraces does, through wcs_nicechar: `{$'\0'..$'\C-c'}` is
  `^@ ^A ^B ^C` (two characters each), `\t`, `\n`, `^?`, `\M-^_` for a
  C1 control (the expansion's text is never a pattern: `^A` under
  EXTENDED_GLOB is text).  A byte that starts no character is no range
  (`{~..$'\x81'}` stays, zsh's WEOF).  So the keys are `^@` … and sort
  after `\`, as Y01's listing shows them.
- The history character in quoting: in a shell started interactive with
  its commands from stdin (zsh's ZTF_INTERACT) and BANGHIST set, zsh's
  typtab makes `histchars[1]` special: typeset's quotedzputs puts a word
  with it in quotes (`typeset x='a!b'`, Y01's `[' ']='!'`), (q) and
  (qqq) escape it (`a\!b`, `"a\!b"`), (q-) and (q+) quote the word.
  (qqqq) escapes it whenever BANGHIST is set (not `!` always, as before:
  with `histchars='@^#'` it is `\@`).  `bang_char()` (builtins/util.h)
  reads the shell's state through a hook the executor sets, as warn.h's:
  the options, and the first of `$histchars` cached against
  `ParamTable::hist_generation()`, which counts what may change it (an
  assignment to or unset of either name, their setters, any scope begun
  or ended), so quoting a word looks nothing up while it stays (round 1:
  a lookup per word had made `typeset -p` of 300000 elements twice as
  slow).  Prefix assignments are left as on main, plain copies without
  the setter (rounds 2 to 4 tried keeping it, which broke readonly, the
  environment and unset); the cache sees them through the scope count
  and note_assigned.  The value is what the innermost `histchars` holds,
  skipping a local that has PM_HIDE and, while the global has PM_HIDE
  now, every local (the global itself stays special); rounds 5 and 6.
  zsh instead decides when the local is made whether it is special (from
  what it shadows and its own -h/+h), so some mixes differ: see Left.
  It is read whatever its own unset flag says when it is the special or
  a local of it (both names keep the value in its storage: `unset
  histchars; HISTCHARS=Q` quotes Q; round 6).  A caller quoting
  many words looks the character up once and passes it down (typeset's
  listings, the (q) flags); the special characters are a table there now,
  so `typeset -p` and (q) of 300000 elements run faster than on main
  (0.08 s against 0.15 s, 0.43 s against 0.47 s).  `unset` of an unset
  `HISTCHARS` leaves the value alone, as zsh's unsetparam_pm.
- List colours in a listing take no room: zsh/complist writes its codes
  apart from the text (zcputs).  ListColors carries each code between
  `LISTING_CODE_ON` and `LISTING_CODE_OFF` (editor.h); the refresh counts
  only the text when it cuts a line to the width (a line that had been
  cut 12 columns short with Y01's `<LC><NO><RC>`, its `<EC>` lost) and
  writes the codes without their marks; a code with a newline in it
  (Y01's `ec=<EC>\n`) is followed onto the next line.  A line that is
  still cut keeps the codes after the cut (its end code).
- Y02's two: zsh's fromcomp FC_INWORD and lastend.  An ambiguous
  completion run with the cursor at the word's end that leaves it inside
  the string it put in (`tst aB` Tab with `m:{a-zA-Z}={A-Za-z}` gives
  `tst a|BC`) makes the next completion, with only completion widgets
  between, start from that string's end (zsh's before_complete): PREFIX
  `aBC`, so the matcher's cline merge and the insert positions (5:7) are
  the first Tab's.  Any other widget (a cursor move) ends it, as zsh's
  invalidatelist: `tst aB` Tab ^F ^B Tab completes `a` before `BC`
  (unambiguous empty, insert_positions 4, as zsh).  No cline code
  changed: the port matched zsh once given the same PREFIX and SUFFIX.
- (BraceCharacterRangeShowsControls, HistoryCharacterQuotedWhenInteractive,
  ListingColourCodesTakeNoRoom, NextCompletionStartsAtTheInsertedEnd)

**Phase 20s — done** (branch `jfsh-m20s-small-leftovers`): the small
differences earlier M20 phases left in their Left lists.  zsh's Test/
suite: 2055 of 2110 passing, 43 listed, 12 skipping themselves, as after
20r (none of the skip list's entries was among these; jfsh's whole suite
2304 tests, 11 new).  Tests `SmallLeftoversM20s.*` in
`tests/small_leftovers_m20s_test.cpp`.
- A search of a set association is set whether it finds anything or not
  (zsh's fetchvalue keeps the association as the value): `${+h[(r)x]}`
  is 1 (`(i)`, `(k)` too), `${h[(r)x]-d}` empty, no `parameter not set`
  under NO_UNSET.  `[[ -v h[(R)x] ]]` is issetvar's: true when the search
  finds something, for R I K as for r i k (it was always true for those).
- In front of a command an array assigned, or a word added to an array
  (`A+=x f`, which stays an array), is not exported: zsh's addvars exports
  through ALLEXPORT, which only createparam and setstrvalue heed.
- xtrace of `case` (zsh's execcase): each arm tried is a line, `case word
  (pat | pat)` up to the alternative that matches, a group `(a|b)` joined
  by `|`, the pattern as quote_tokenized_output writes it (the existing
  trace_pattern; `=` escaped only at a pattern's start).  The line waits
  in the pending trace, so a message or a command substitution's trace
  shows in the middle of it, as zsh's stdio buffer does.  A group is now
  expanded whole before it is tried (`(a|$(cmd))` runs cmd when `a`
  matches, as zsh's one pattern), and a bad pattern in it is named whole
  (`bad pattern: b|[`).
- Under SH_FILE_EXPANSION (sh and ksh emulation, where $HOME may never be
  set) a `~` that gives nothing leaves no word (`print -l a ~ b`: two
  lines, `a=(~ q)` one element); zsh mode keeps the empty word, as zsh.
- Assignments or redirections alone followed by `&`, `&|` or `&!` (named
  `&|`) are a parse error, as zsh's par_simple: `x=1 &`, `>f &`, `cat |
  x=1 &`, `! x=1 &`.
- An (i)/(I) search starting a range in an assignment: zsh's getindex
  says `invalid subscript` but leaves the value at the index found, which
  the assignment goes through first (`a[(i)c,(i)d]+=x` is `a[(i)c]+=x`,
  `a b 3x d`; `=x`, `+=(x y)`, a scalar's, typeset's and `(( a[(i)c,2] =
  7 ))` too), then the error ends the line.  On a number it is `invalid
  subscript` with nothing assigned (zsh's `j[(i)5,(i)d]=7` makes j 0, not
  copied).  A number's range with a search as its second bound is no
  arithmetic (`j[1,(r)x]+=1` is a slice, `=1` assigns), and with an (r)
  or (R) search starting it the search finds a character of the number's
  text: from the first (or none going back) to -1 is the whole value
  (`integer j=5; j[(r)5,-1]+=1` is 6).
- `${(P)n}` reads one subscript, as zsh's fetchvalue (`n='a[2][2]'` is
  `${a[2]}`, the rest left); one never closed (`n='a[2'`) is `invalid
  subscript` for a parameter that is set (the line ends), nothing for one
  that isn't.
- The status after an error expanding a command's words (a bad
  substitution or modifier, bad math, `${x?}` in an interactive shell)
  stays as it was unless it was 0, a command substitution's in the words
  counting (zsh's zerr doesn't set lastval; execcmd_exec makes a 0 into
  1): `(zq_nocmd; print ${zq_a@})` exits 127.  Glob errors, redirections
  and assignments still give 1 (`Expander::glob_failed()`); typeset's
  assignments leave even 0, as zsh expands them past that point.
- zerr's `%c` (`zerr_char()`) writes a byte from 0xc0 as `^` and the
  byte 0xc0 below it as it is, a NUL too (`$(( 1 é ))` in C: `^` and
  0x03).  The error carries where that byte is (`ShellError::raw_tail`,
  bytes before the message's end: set by Arith's `bad_char` and
  `fail_from`, math_eval and `modifier_error`), and `zwarn(const
  ShellError&)` writes it as it is when a `^` and a control byte are
  there; the places that printed `zwarn(x.error().message)` print the
  error.  Any other path, or an error never told, goes through
  nicezputs: no state outside the error.  (Round 1 had an in-band mark,
  U+FFFF, that text from elsewhere could carry; round 2 a global that an
  untold error, `${(#)x}`'s, left for a later `cd` naming `^` and ESC.)
- In an array assignment `!` and `{` are words and `;` separates them, as
  zsh's par_nl_wordlist (`typeset -A h=(a !)`, `a=(x; y)`); a function's
  text writes `a=(x !)` (round 1).
- The history character is the innermost `$histchars` zsh holds special,
  which it decides when a local is made: the global, a local typeset made
  special (it has the special's handlers: not `local -h`, nor a local
  over a hidden one), or a prefix assignment's copy of one of those (a
  copy over a plain local is passed by with it; round 1: every copy had
  counted, `fm() { local -h histchars=Y; histchars=Z t }` escaped Z)
  (`ParamTable::lookup_special`, was lookup_unhidden, an
  `optref<const Param>`).  A local typeset makes over a prefix copy
  looks past the copies (`ParamTable::lookup_below_prefix`) to decide
  whether it is the special's, as zsh's copy of a special is special
  (round 2: `fr(){ histchars=Z fr2 }; fr2(){ local histchars=W; … }`
  took Z; also `SECONDS=100 f` with `local SECONDS` in f is `typeset
  -i10 SECONDS=0`, a plain empty scalar on main).  PM_HIDE set later
  (`typeset -g -h` on a special local) changes nothing, as in zsh.  The
  four cases of 20r's Left list match zsh, and 20r's r6/r7 probes are as
  on main or better.
- Timing (best CPU of 8): a 300000-pass loop of `case` with a group arm
  0.68 s (main 0.65 s: a group's patterns are now all expanded and kept;
  round 1 keeps the vector across arms and builds the text after the
  first alternative only for a `~` or `=` there), without one 0.65 s
  (main 0.64 s); a loop of simple commands and assignments 0.53 s (main
  0.52 s).
- Round 1 also: an expansion error in a group's later alternative traces
  the alternatives expanded before it (`case a (<msg>b|)`).
- (SearchOfAnAssociationIsSet, ArrayInFrontOfAFunctionNotExported,
  CaseIsTraced, TildeWithoutHome, AssignmentsAloneInTheBackground,
  RangeStartedByAnIndexSearch, IndirectSubscriptNeverClosed,
  StatusAfterABadSubstitution, ControlByteInAMessage,
  BangInAnArrayAssignment, HistoryCharacterOfLocalsAsMade)

**Phase 20t — done** (branch `jfsh-m20t-prefix-assign`): assignments in
front of a command, from the Left lists of 20r and 20s.  zsh's Test/
suite: 2055 of 2110 passing, 43 listed, 12 skipping themselves, as after
20s (jfsh's whole suite 2316 tests, 12 new).  Tests `PrefixAssignM20t.*` in
`tests/prefix_assign_m20t_test.cpp`.
- A special with a setter, or one side of a tie (a special's or a
  user's `typeset -T`), is assigned in place in front of a builtin or
  function and put back when the command's prefix scope ends, as zsh's
  save_params and restore_params: `ParamTable::save_in_place` records the
  getter's value and the flags before any assignment of the command is
  made (`HISTCHARS=@ histchars='#' cmd` puts back both), `restore_prefix`
  (from pop_scope) gives them back, in assignment order, through the
  setter of the innermost parameter of that name then.  Only the name
  assigned is put back, as zsh's: a tie's other side, exported by `tt+=b
  f`, stays exported; `MANPATH=/m f` leaves `manpath=( '' )`.  Other
  parameters keep 20r's copies.  So `HISTCHARS=@ f` has `$histchars` (and
  the character quoting uses) `@` in f, and an `unset histchars` there
  stays (the four other cases of 20r's Left list match); `PATH=/x f` shows
  `export -T PATH path=( /x )`; `FPATH=/x g` with `local fpath` in g reads
  the local; `tt+=b f` is `export -T TT tt=( a b )`, TT in the
  environment; `RANDOM=5 f` is seeded, `SECONDS=50 f` counts from 50,
  `OPTIND=3 f` is reset for f; `PROMPT=yy f` shows in `$PS1`.  A special
  array assigned in place stays an array and isn't exported
  (`pipestatus=5 f`).  The 20r failures don't come back: a read-only
  `$histchars` doesn't stop `HISTCHARS=@`, the environment of each name
  changes only when it is assigned (`histchars`/`HISTCHARS` share_string),
  and the order the scope ends in doesn't matter.  As zsh's export_param,
  an exported special's getter runs once it is assigned and the
  environment keeps that value (`ParamTable::pin_env`; `RANDOM=5 env` is
  18499).
- What is saved is the getter's value even of a name that is unset (zsh's
  copyparam), with its unset flag: `unset HISTCHARS; histchars=%;
  HISTCHARS=@ :` leaves `%` (round 1).  A tie's scalar saves the words of
  the array its setter writes (`tied_array`) and puts them back as they
  are, nothing when they are unchanged, instead of a join and a split
  (round 1: `PATH=$PATH f` with 42 entries had been 65% slower).
- A tie's scalar assigned goes by its own -U, not its array's (zsh's
  colonarrsetfn and tiedarrsetfn; `ParamTable::set_array`'s `unique`):
  `typeset -U path; PATH=/usr/bin:$PATH cmd` keeps both, as `PATH=/c:/c`
  alone now does (round 1; main deduplicated the latter, and the copies
  hid it in front of a command).
- A tie's scalar writes its array whatever the array's flags, as zsh's
  colonarrsetfn and tiedarrsetfn: `readonly path; PATH=/x cmd` runs cmd
  with `/x` (round 2: the setter had refused in place, which main's copy
  hid), and `readonly path; PATH=/x` alone now assigns, as zsh (main left
  the value).  The empty word put back for an empty array is a special's
  alone (zsh's colonsplit): a user's tie has its words back as they were
  (round 2: `typeset -T TT tt; TT=x :` had left `$#tt` 1).
- Two prefix assignments of a plain name around a local (`x=5 eval 'x=6
  local x'`): the outer one's restore unsets whatever is innermost, the
  global the inner one made too, as zsh's removelist (round 1).
- A local typeset makes over a prefix assignment's copy of a parameter
  outside the function (`x=5 local x`, `IFS=: eval 'local IFS'`) is a new
  local, as zsh's assignment in place leaves it (`release_copy`): the copy
  goes; for one of zsh's specials its value goes to what it stood for,
  which keeps it once the function is done, and the local has the old
  value back when the command is (`f(){ IFS=: local IFS; … }` leaves IFS
  `:`; `PATH=/x local PATH=/usr/bin` leaves `/x`); a plain one that stood
  for nothing makes the global (`typeset x=5` after f) and the local is
  unset then (`typeset -p x` in f prints nothing, status 0); one that
  stood for a parameter has the local go then (`typeset -g x=1`).  `local
  -F SECONDS` under `SECONDS=100 g` is allowed (no copy any more).
- Under KSH_ARRAYS a word assigned in front of a function makes the
  parameter anew, an exported scalar, also where it is the function's
  under POSIX_BUILTINS (`A=(1); A+=x f` is `export A=x` there and after;
  `emulate sh`, `emulate ksh`, `typeset -i A=3; A+=1 f` is `export A=1`);
  a special is unset first and stays special (`path+=/x f` is `path=( /x
  )`), as zsh's addvars.
- `exec x=1 &`, `command x=1 &`, `noglob x=1 &`, `{fd}>/dev/null &` already
  matched zsh in `-c`, script and `-i` mode: `command not found: x=1` (or
  `fd`), status 127 for `wait $!`; 20s's Left entry said otherwise.
- Probes: the 20r/20s rounds' (r3–r7, h11–h14) and corpora against main:
  1669 lines and files, 29 fixed, no regression; a generated corpus of 63
  names in 18 prefix forms (1134 lines): 190 fixed, 51 changed (zsh's
  values jfsh doesn't keep, fpath defaults, random numbers), no
  regression.  The review probes (rv/a1–a11, b1–b5; rv2/c1–c5): 220 and
  106 as zsh, the one regression each the nested-copies case left (see
  Left), the other differences zsh's crashes, timing, random numbers or
  as on main.
- Timing (best CPU of 8, 200000 passes, `env -i PATH=/usr/bin:/bin`):
  `x=1 :` 0.20 s (main 0.20), `x=1 f` 0.32 s (0.32); 100000 of `IFS=: :;
  SECONDS=1 f` 0.29 s (0.26), `PATH=$PATH f` 0.24 s (0.22); with a $PATH
  of 42 entries `PATH=$PATH f` 1.34 s (1.12) and `PATH=$PATH :` 1.28 s
  (1.06): the assignment splits the words into the array in place, as
  zsh's setter, where main's copy kept the string.  An assignment's
  lookup runs no getter (assign_one, `set_scalar`'s `assign_lookup`):
  the value is replaced.
- (LocalOverACopy, LocalOverATiedSpecial, HistoryCharactersAssignedInPlace,
  HistoryCharacterQuotedInPlace, KshArraysMakeAScalar,
  TiedPairAssignedInPlace, SpecialsWithSettersInPlace,
  ReadOnlyArrayOfATie, EmptyArrayOfATiePutBack,
  TiedScalarGoesByItsOwnUnique, UnsetNameAndNestedCopiesPutBack,
  AssignmentWordsInTheBackground)

**Phase 20u — done** (branch `jfsh-m20u-subscript-errors`): the
subscript and math-error items of the Left lists after 20s and 20t.  zsh's
Test/ suite: 2055 of 2110 passing, 43 listed, 12 skipping themselves, as
after 20t (jfsh's whole suite 2331 tests, 15 new).  Tests
`SubscriptErrorsM20u.*` in `tests/subscript_errors_m20u_test.cpp`.
- A name to assign to takes one subscript and nothing after it (zsh's
  isident): `${a[2][2]::=Q}`, and through (P) `n='a[2][2]'`, is `not an
  identifier: a[2][2]`, nothing assigned (main assigned `a[2]`).
- A subscript never closed in `${…}` is `invalid subscript` (zsh's
  getindex), not `bad substitution`: `${a[1,}`, `${a[}`, `"${a[1}"`,
  `${#a[1,}`, `${+a[1}`, `${${a}[1}`, `${u[1,}`.  An empty one in a (P)
  name (`n='a[]'`) is too, for a parameter that is set (parse_subscript
  takes it for none); `${a[]}` written in place is still `bad math
  expression: empty string`.
- zsh's paramsubst goes on to the operator after an error fetching the
  value (errflag is set, but nothing checks it there), and decides from
  the value, as for any other: an index's arithmetic that fails (any of
  mathevalarg's errors: a bad base, the recursion limit, an unknown
  function, a read-only variable, an empty index) is read as 0, as zsh's
  getarg goes on, the later ones then 0 unevaluated (`Scan::zero_math`,
  the error held in `Expander::held_index_error` and cleared on every way
  out; on only when an assignment operator follows a name's subscripts,
  not a (P) name's, not for a special or positional parameter or a number,
  whose assignment zsh reads otherwise, nor under (t), nor under (A) for a
  scalar, nor for a later subscript on an array value before `=`, where
  zsh's [0] is set); `=` then assigns when the value is unset, `:=` when
  unset or empty, `::=` always.  An invalid subscript (an (i) search
  starting a range, a (P) name never closed or empty: `invalid_sub`) leaves a
  value only `::=` assigns over.  The fetch's error is told, then the
  assignment's, and the line ends either way: `${a[1+]::=y}` and
  `${a[1+]=y}` (a[0] is unset) say it twice; under KSH_ARRAYS, or on a
  scalar's (w) words, or for `${a[-4,-1+]:=y}` (one empty element, below)
  the value is set and `=`/`:=` say it once; `${a[2][1+]:=y}` goes on to
  `not an identifier: a[2][1+]`; `${a[(i)c,(i)d]::=y}` assigns `a[3]` and
  says `invalid subscript` twice; `n='a[2'; ${(P)n::=v}` says `invalid
  subscript` then `not an identifier: a[2`.  An empty subscript is no
  name to assign to (`not an identifier: u[]`), unsaid after an error
  fetching it.  The element assignment's empty index is mathevalarg's
  `bad math expression: empty string` (`a[$e]=y`; main said `assignment to
  invalid subscript range`).  The subscript `::=` assigns through keeps its
  flags as written, as `name[sub]=word` (note_written_subscript):
  `${a[(i)c]::=y}`, `${a[2,(i)d]::=y}`, `${h[(e)k]::=w}` (main took the
  flags for math or a key's text).  (Round 1 tagged the failure's site
  and round 2's review found it assigning where zsh's value is set.)
- A range of an array that starts before it, or past its end and is more
  than one long, is one empty element, as zsh's getarrvalue, under
  KSH_ARRAYS too (`a=(x b c)`: `"${(@)a[-4,1]}"` and `"${(@)a[5,6]}"` are
  one empty word, `${#a[5,6]}` 1, and `${a[-4,0]:=y}` assigns nothing;
  main gave none).  `[0]` and `[0,0]` of a parameter (a scalar's, an
  array's range) are unset, as zsh's VALFLAG_EMPTY, unless KSH_ARRAYS or
  KSH_ZERO_SUBSCRIPT count them (`s=abc; ${s[0]=y}` is `assignment to
  invalid subscript range`); a later subscript's [0] is set.  A search of
  an association that makes a range (`${+h[(i)c,(i)d]}`) is set, as any
  search of one.  A table of 14 by 11 ranges of an array and a scalar,
  with and without KSH_ARRAYS, matches zsh (main: 98 cells differ).
- `${(A)a[2]::=y z}` puts the words into that element or slice, as
  `a[2]=(y z)` (main replaced the whole array, losing the rest).  As
  zsh's multsub and arrasg, an (A) operand is a list of words when an
  unquoted array, command substitution or split value made it (isarr),
  also through a nested `${…}` whose operand gave none (`${s:-$e}`,
  `${u-$e}`, round 5's review), none if they are all empty (`f=("");
  ${(A)g::=$f}`, `${(A)g::=$(true)}`, a split of blanks `${=s}`: `( )`),
  else one word, an empty one too
  (`${(A)a[2]::=}` is `x '' c`, `${(A)a::=}` `( '' )`, `$f""`, `"$f"`,
  `$s`, `$f$s` `( '' )`): `Field::array_landed` marks the fields such a
  value lands in (a scalar after it clears it), and `Value::no_word` is an
  operand of only marked empty unquoted ones (round 4 had marked only
  empty arrays, and `${(A)g::=$(cmd)}` with no output gave `( '' )`).
- A scalar's (or number's) index past its end, as an (r) search that
  finds nothing gives, is set and empty (`${+s[(r)x]}` is 1, so
  `${n[(r)x]=y}` assigns nothing; main: unset, and round 3's flags kept
  in the assignment had assigned `n=0`); an (R)'s 0 is not set.
- [[ -v ]] reads the subscript as it is (`Expander::subscripted`, the
  value through apply_subscript, a special association's key through
  element_view), not `${…}` text made of it: a `}`, `"` or `)` in an (r),
  (R), (i), (I), (k) or (K) pattern; a bound of a scalar's or array's range
  is expanded as a subscript (its quotes stay: `a['1']` is zsh's bad math)
  and evaluated as zsh's mathevalarg, so a byte from 0xc0 ends it with no
  error (`[[ -v a[1X] ]]` is 0).  About 25% faster on a loop of -v tests.
- An (r) or (R) search starting a number's range reads its (n:N:) and
  (b:N:) (`integer j=525; j[(Rn:2:)5,-1]+=1` is 526).
- Math errors where zsh's matheval or mathevali keeps going: the value is
  the one read before text left over (`1 @` is 1, `last_math_value()`),
  else 0.  `let '1 @'` is status 0 (the expressions after an error are
  0); `[[ 1X -eq 1 ]]` 1 and `[[ 1 -eq 1X ]]` 0 (the right side after a
  bad left one is 0), the line ending.  shift, return, exit, break and
  continue tell the error as zerr (no builtin's name, the byte written as
  %c does, through ShellError::raw_tail) and end the line; return and
  exit still go with the value (`exit '5 @'` exits 5, the EXIT trap seeing
  5), break and continue too (`for …; do break '1 @'; done` is status 0:
  zsh's loops look at breaks before errflag: loop_done now consumes a
  level after an error, and `take_broke_on_error()` tells loop_status;
  also a `break` in a while's condition, round 1).  An `exit` or `return`
  with a bad count in a -c string still runs the EXIT trap (round 1:
  exec_parsed had marked it run, as for other errors).  zformat's ternary, zsh/example's
  `-len` and [[ -t ]] tell the error and end the line (`math_eval_told`;
  a later one in the same line is silent and 0).
- The next pipeline of a && / || chain after an error makes a 0 status 1
  (zsh's execcmd_exec under errflag), as it did after a failed autoload:
  `[[ 1 -eq '1 @' ]] && print y` is 1 (`Executor::line_error`).
- Every word's substitutions come before any word's braces, `~`, `=` and
  globbing (zsh's prefork, then globlist): `f; print * ${x@}` in a
  directory where `*` matches nothing is the bad substitution with f's
  status, `print x* $(touch xq)` lists xq; a glob's error waits for the
  later words' `~` and `=` errors (`print * ~nouser` is the user's).
  Words are scanned ahead only when a word with a pattern character, `~`
  or `=` written outside quotes and substitutions (or, under GLOB_SUBST,
  any substitution, or one starting `${~`) comes before one that
  substitutes (`scan_ahead`, `may_glob`, a judgement on the text as
  written; round 1 had scanned ahead for any later `$`).  Words it judges
  not to glob are globbed in turn (see Left).
- `~-` and `cd -` are the shell's own previous directory
  (`ExecContext::oldpwd`, zsh's oldpwd: the starting directory, then the
  one each change of directory left), not $OLDPWD, which is only set from
  it: assigning, unsetting or making it local changes neither.  A change
  of directory exports $PWD and $OLDPWD again (zsh's set_pwd_env: `unset
  OLDPWD; cd /` shows `export OLDPWD=…`), and a read-only one is `read-only
  variable: OLDPWD`, ending the line.
- Probes: the corpora of 20s and 20t, tests/compat, 20s's error corpus
  and a new one of 103 lines (p20u/corp/errs2.txt) against main: 3706
  lines and files, 59 fixed, no regression (the changed and flagged ones
  are random numbers, timing, gdbm and the binary's name); the new corpus
  matches zsh in every line.  The review corpus (2376): 6 changed, none
  a regression: timing, gdbm, job races, the order of a process
  substitution's trace line, and zz8.zsh, 300 nested `$((echo`, whose
  error now is zsh's `parse error near )` (plus a second line) where
  main's stack ran out first, the depth following frame sizes.  The
  findings of round 1 (an `exit` with a bad count skipping the EXIT trap
  in -c, a second error after an empty subscript, `${a[1,2+]=y}` told
  twice, a `break` in a while's condition) and round 2 (`=`/`:=` assigning
  after a failed index where zsh's value is set: KSH_ARRAYS, (w), a range
  before the array; a later or (P) subscript's error; an empty index in
  the assignment) were regressions against main, fixed.
- Timing (best CPU of 8 or 10, `env -i PATH=/usr/bin:/bin`): 200000
  passes of three [[ -v ]] tests 0.44 s (main 0.61 s), with searches
  0.58 s (0.72);
  `:` 0.144 s (0.143), `: a` 0.161 s (0.159), `: $i` 0.202 s (0.199),
  `: a b c $i d` 0.271 s (0.265), `: $a $b $c` 0.278 s (0.271): 1-2.5%
  that stays with the words_into changes even on the one-pass path (the
  original words_into in the same build is at par).  Round 6, best of
  12: `: $a[1] ${a[-1]}` ×300000 0.493 s (main 0.469, +5%), `: $e x$f "$f"
  ${f:-d}` ×200000 +4-5%, `: ${s[2]}` ×300000 +3-4%, `: $i` +2-3%, `: $a
  $a $a` +1%, and without a command word's expansion `x=${a[2]}
  y=${a[(i)z]} z=${a[2,3]}` ×200000 +0.7%: 1-6%, most of it per word in
  words_into.  Looked for: removing the zero_math scope, the held-error
  checks and the `=` scan changes nothing measurable, nor does Landed;
  the words_into rewrite with its pass ahead (now only when a word before
  the last substituting one may glob outside quotes and substitutions:
  `may_glob`, `$a[1]`'s brackets are none) is 2-3% against main's loop in
  the same build; the rest is spread thin (malloc +0.9% of samples, no
  one function), not found.
- (OneSubscriptToAssignTo, EmptyOrUnclosedSubscript,
  AssignmentAfterAFetchError, RangeOutsideAnArray,
  WhatGoesOnToTheAssignment, SetTestReadsTheSubscriptAsItIs,
  SearchFlagsOnANumbersRange, LetKeepsTheValueBeforeLeftOverText,
  NumericConditionAfterAMathError, ShiftReturnExitMathErrors,
  BreakWithAMathError, ExitTrapAfterABadCount, ModuleMathErrorsAreTold,
  SubstitutionsBeforeGlobbing, PreviousDirectoryIsTheShells)

**Phase 20v — done** (branch `jfsh-m20v-dirs`): the shell's own idea of
its directory and the directory builtins, from the Left lists after 20o and
20u.  zsh's Test/ suite: 2055 of 2110 passing, 43 listed, 12 skipping
themselves, as after 20u (jfsh's whole suite 2345 tests, 14 new).  Tests
`DirsM20v.*` in `tests/dirs_m20v_test.cpp`.
- The shell keeps its own current directory (`ParamTable::pwd`, zsh's
  `pwd`; ExecContext::oldpwd, 20u's, is the previous one): set at startup
  (the home directory, else the environment's $PWD when it names this
  directory, else the real path) and by each change of directory; `~+`,
  `~N`, a relative cd, `cd old new`, pwd, dirs, the prompt's %~ %/ %d %c
  and %(/…)/%(~…) tests, `jobs -d`, $jobdirs, `rm *`'s count and the `_`
  a program is given read it, not $PWD, which is only set from it:
  `PWD=/x; print ~+; cd .` keeps the shell's (main read $PWD, or the real
  path where $PWD named another directory), as do `unset PWD`, `local
  PWD`, `PWD=(a b)`.  A table no shell started with (the test fixture)
  reads the real directory the first time.
- cd, chdir, pushd and popd are zsh's bin_cd with cd_get_dest,
  cd_do_chdir, cd_able_vars, cd_try_chdir, cd_new_pwd, fixdir and lchdir
  ported (`ChangeDir` in builtins/dirs.cpp, the stack a list with the
  shell's directory pushed on top while it runs), which fixed:
  - `pushd -` (and `popd -`): the shell's previous directory (main: `no
    such file or directory: -`).
  - fixdir: `x/..` goes only when x is a directory, else the path is
    tried as written (`cd nope/..`, `cd f/..`, `cd a/nope/../b`: `no such
    file or directory`; main cleaned them as text), and `..` there, or
    with the shell's directory `.`, chases links; a directory removed
    under the shell keeps its logical path for `cd .`, and `cd ..` from
    it lands on the real parent (main went to `/`).
  - `cd -s` through a $CDPATH entry walks that entry's path without links
    too, and through CDABLE_VARS; the error names the argument (`CDPATH=
    /tmp/p20v; cd -s a`: `not a directory: a`), the errno being the
    first one not ENOENT, as zsh's.
  - CDABLE_VARS takes the name before the first `/`: `v=/tmp/p20v; cd v/a`,
    `hash -d nd=…; cd nd/`, `cd root` (`permission denied`).
  - The options are zsh's per builtin (cd, chdir and pushd `qsPL`, popd
    `q`), a word with another letter being the first argument: `popd -s`
    and `popd -P` change to the same directory as `popd x` does (status
    0); popd takes one argument (`too many arguments`); -P wins over -L
    whatever their order (`cd -LP`).
  - The stack after a failure, as zsh leaves it: a failed popd drops the
    entry, a failed `pushd` alone the entry it tried (the current
    directory takes its place), a failed `cd +N` leaves it.  `cd +0`
    drops the top entry without AUTO_PUSHD; `cd ''` and `cd` with an empty
    $HOME change to the same directory (OLDPWD set, chpwd run); `dirs -c
    x` sets the stack to `x`, `dirs -v`/`-p` with arguments print it;
    `pwd -rL` and `-LP` are physical.
  - `~N`, `~+N`, `~-N` swap + and - under PUSHD_MINUS, `~N` takes at most
    two digits (`~123` is a user), and one past the stack is left as
    written without NOMATCH (zsh's dstackent).
  - DIRSTACKSIZE is evaluated as zsh's getiparam does (`DIRSTACKSIZE=2+2`
    keeps three entries; main read 2), an error told and ending the line.
  - Paths longer than PATH_MAX (round 1's review): a change of directory
    goes a piece at a time when chdir() says ENAMETOOLONG (zsh's zchdir),
    and the real directory, where getcwd() fails, is found by walking up
    from it, each parent searched for the inode below (zsh's zgetdir;
    `walk_up_cwd`: the entries whose d_ino is the inode looked at first,
    as zsh does, then every entry, as a firmlink's d_ino (/Users, /private,
    /opt in / on macOS) isn't the directory's; 2000 `cd $n; cd ..` 1456
    characters deep take 2.94 s, zsh 3.06, round 2's review having found
    the scan of every entry 12-15% slower), so the shell's directory
    follows: six directories of 200 characters deep `cd ..` leaves 1005
    characters of $PWD as in zsh (round 1 had kept the old directory while the real one
    went on down; main refused past PATH_MAX), `pwd -P` works there, and
    `cd` to an absolute path of 1800 characters works.
  - `cd -s` failing in a directory that can be searched but not read
    (chmod 300 or 100) goes back there: the directory is opened with
    O_SEARCH, else gone back to by the shell's path (zsh's restoredir);
    when neither works (`chmod 000 .`), `lost current directory: …:
    changed to …`, the home directory or `/` (an empty $HOME) becoming the
    shell's, and the line ends with nothing more told (zsh's errflag: no
    `cd:` error after it, round 2's review), the errno named being the
    walk's, or for a part that isn't a directory the one left before it
    (`permission denied` from opening `.`), as zsh's (round 1's review:
    the shell stayed where the walk stopped).
- An unquoted `(` ends a tilde's name, as zsh's isend: `~+(:A)`, `~(:t)`,
  `~-(:t)`, `~1(:A)` apply the glob qualifier (main and round 1: `no
  matches found`).
- Probes: a directory corpus of 344 lines (p20v/corp/d1-d9.txt and
  e1.txt, -c and,
  for d5, -i, each in a new tree with links, run by p20v/corp/dp.py)
  matches zsh in every line but two (main: 95 differ): `HOME=$T/r
  PWD=$T/l zsh -fc 'print $PWD'` from T/r, where zsh tries the password
  file's home before $PWD and jfsh $HOME, and AUTO_CD (both in Left).
  The corpora of the earlier phases still on disk (937 files under p20h
  to p20u, tests/compat, 20t's and 20u's lists: 991 files, 2701 files and
  lines; most of 20s's and 20u's scratch lists are gone) against main: 17
  changed (16 after round 1), none a regression: the names of temporary
  directories in messages, timing, random numbers, a job race.  Round 1's
  review: 222 probes of its own (scratchpad p1-p7.txt) match zsh but for
  the startup item in Left and the environment's order (Left after 20t).
- Timing (best CPU of 8, `env -i PATH=/usr/bin:/bin`): 50000 `cd l/a; cd
  ../..` 0.53 s (main 0.71, zsh 0.61), `cd -q r; cd -q ..` 0.38 (0.58,
  0.47), `pushd -q r; popd -q` 0.34 (0.48, 0.43): main read $PWD and
  stat()ed it and `.` on every call; 100000 `print -P '%~ %/ %1~'` 0.31
  (0.32), `: ~+` 0.108 (0.112).
- (PushdMinusIsThePreviousDirectory, TheShellsOwnDirectory,
  ALogicalParentMustBeADirectory, ARemovedDirectory, CdSNamesTheArgument,
  CdableVarsWithAPath, PopdPushdAndCdEdgeCases, DirsAndPwdOptions,
  TildeStackEntries, AnUnreadableDirectory, PathsLongerThanPathMax,
  ReadersOfTheShellsDirectory, GlobQualifierAfterATilde,
  LostCurrentDirectory; Prompt.* and
  Subst.TildeExpansion now set the shell's directory, not $PWD)

**Phase 20w — done** (branch `jfsh-m20w-small-leftovers`): a second sweep
of small differences from the Left lists (20s was the first).  zsh's
Test/ suite: 2055 of 2110 passing, 43 listed, 12 skipping themselves, as
after 20v (jfsh's whole suite 2355 tests, 10 new).  Tests
`SmallLeftoversM20w.*` in `tests/small_leftovers_m20w_test.cpp`.
- `case` after an error (20s's Left), as zsh's execcase under errflag: a
  bad pattern or an error in a pattern's (or the word's) expansion no
  longer ends the case.  The arm's later alternatives and the later arms
  are traced and tried as written (`trace_written`, zsh's
  quote_tokenized_output of the lexer's text: `"a\ b"`, `\\*`,
  `$(echo\ hi)`, `$(\(1+2\))`), what a failed substitution left of its
  word being the text before it (`errored_text`: `x${x:y:z}y` is `x`, a
  group `b|x`; `~nouser` and `=nope|b` whole); nothing is expanded, and an
  arm matches only as plain text (`errored_match`: zsh's patmatch stops
  under errflag, a pure string compares), its body not run.  The status
  is then 0 unless an arm matched, which leaves it as it was, but for an
  empty body, 0 (zsh's execlist of an empty list); main made it 0 always
  (`false; case a in ([) ;; (a) print;; esac` is 1 interactively), and
  `${x?}` there 1 (zsh: 0).
- A case pattern `(\<tab>)` (20s's Left): zsh's par_case drops the blanks
  before a `(…)`'s `|` and `)` quoted or not, so the `\` left quotes
  nothing and the alternative matches the empty string; jfsh's parser
  already left the `\` (and `functions` prints it, as zsh does), the
  expansion now drops it.  `\<space>` the same; `\<newline>` is a line
  continuation, as before; without the parentheses (`x\ )`) nothing
  changes, as in zsh.
- AUTO_CD (20v's Left), zsh's execcmd and cancd/cancd2: in a shell reading
  commands from standard input, a word alone without redirections that is
  no function, builtin or command (a hashed one that can't be run is
  dropped first; `..` and words with a `/` aren't looked up) but a
  searchable directory, logically from the shell's directory (fixdir),
  else through $cdpath (not for `./x`, `../x`), else CDABLE_VARS, runs
  `cd -- dir` (traced so), printing where it went for $cdpath and
  CDABLE_VARS (zsh's doprintdir -1: ExecContext::autocd_prints, which
  that cd alone reads; builtins/dirs.cpp's cd_able_vars is now shared); a
  relative word that can be run is not a directory to it.  The builtin
  runs, not a function named cd (zsh's builtintab lookup), and with cd
  disabled the command `cd` is looked for; $_ stays the word typed.
  After `command`, `noglob`, `-` and `exec` too; not after `builtin`, nor
  in a -c string (round 1's review: a cd function ran, the next cd
  printed its directory, $_ was the directory).
- ERR_EXIT after an error that ends the line (20v's Left): zsh's execlist
  still looks at the status under errflag, so an interactive shell, an
  `eval` or a function goes no further: it exits with the status, without
  the ZERR or EXIT trap or zshexit (realexit; `errexit_on_error`), also
  after `lost current directory`.  In a && / || chain the line's error
  is followed through it, each pipeline reached "running" (a 0 status
  made 1), a `&&` after a failure skipping the next: `echo ${x?} || true`
  exits, `echo ${x?} && true` doesn't, and `[[ -q x ]] || echo` keeps its
  2.  `!` doesn't invert after an error (`! echo ${x?}` is 1, as zsh's
  execpline), nor does ERR_EXIT act there; assignments alone after
  `${x?}` have zsh's errflag, 5, as their status (`x=${y?}` exits 5
  interactively; execsimple's), but 1 with an array among them
  (`a=(${y?})`, `x=${y?} a=(1)`: execcmd_exec's, round 1's review).
- zsh's this_noerrexit (found while doing the above): once a compound
  command (`{ }`, if, a loop, case) or a `!` before the last pipeline has
  run, ZERR, ERR_EXIT and ERR_RETURN stay off until the list's next
  sublist starts, also past an `eval`, a sourced file or a function that
  ran one last (unless it returned with `return`), a trap keeping its
  own: `setopt errexit; { true } && false`, `eval '! true'`, `f() { ! true
  }; f`, `true | { true } && false` go on (main exited).
  `mThisNoErrexit`, cleared in exec_list, set by a `!` in exec_sublist
  and by the constructs as they end (exec_compound's SetOnExit), as zsh's
  execcursh, execif, execwhile, execcase, execfor, execselect and
  execrepeat: not by a for or select that returns before its body (a list
  written empty, `for x in; do`, or for select one that expands to
  nothing), nor by an error in their words or count, nor by the `{ … }` of
  a function with redirections (zsh's body itself, known by its place,
  redir_body_at, so a DEBUG trap's `{ }` doesn't take it: round 2's
  review); this replaces the
  guess from the command's type (failure_counts), round 1's review.
- `read -t` (20u's Left): its number is an arithmetic expression (zsh's
  matheval: `read -t '1 @'` is `bad math expression: illegal character:
  @`, ending the line; `-t 1+1`, `-t 0+.1` wait), a negative one no wait;
  -k's is a number, read by zstrtol (`number expected after -k: 1 @`,
  `number truncated after 19 digits`).  Both are taken as zsh's
  execbuiltin takes an optional numeric argument: the rest of the word
  when it starts with a digit (`-t1x` is a math error, main's `bad option:
  -x`), else the next word when that does (`-t .1` leaves `.1` a name);
  a `-` and a digit is no option (`read -t -1 x`: `not an identifier:
  -1`).
- A glob qualifier right after `=(…)` or `<(…)`/`>(…)` (20v's Left) is part
  of the word, as zsh's lexer reads it: `print =(echo hi)(:t)`, `cat
  <(echo)(N)` (main: `no matches found: (:t)`, the parser had two words).
  Where one can't be used (`[[ -f =(echo hi)(:a) ]]`) the message names
  the word from it to its end, as zsh's.  A `}` ending a word is no token
  of its own before a process substitution (`echo a}<(b)`, (z) of
  `{a}>(b)`: `{` `a}>(b)`), as zsh's lexer has it.
- The jobs of a subshell (20o's Left, from 20n's review; 20v's): a lone
  `( … ) &` or `{ … } &` is the forked subshell's own job 1, as zsh's
  clearjobtab in the child, so its jobs count from 2 (main: 3); a `( … )`
  the shell becomes as its last command (zsh's ESUB_FAKE, `jfsh -c '( …
  )'`) has its background jobs mark the current and previous job, so
  `wait %%` works there (zsh's subsh stays unset, but not inside a forked
  one: `( true; ( … ) ); true`, round 2's review); a forked one doesn't,
  as before (the Left entry's `+` was only zsh's fake subshell).  `jobs
  -d` lists the subshell's own job as zsh's printjob does a job without
  processes, `(pwd : dir)` alone (where the subshell started: zsh's
  setjobpwd gives it the directory a first cd leaves), also for `jobs -d
  %1` (not a bare `1`), until a `wait` deletes it; the next job then
  takes number 1 (round 2's review).  Without a `%` a job spec is a
  command's name, as zsh's getjob has it: `jobs 1`, `disown 1` are `job
  not found: 1` (main took the number).  The numbering inside a `( … )`
  that isn't backgrounded already agreed.
- (z) of `{fd}>x` (20q's Left): `{fd}` and the operator are two words, as
  zsh's lexer gives them (`echo {fd}>>x` is `echo` `{fd}` `>>` `x`), and in
  command position a word's `{` is one of its own (`{` `fd` `}` `>` `x`,
  `{a b}` is `{` `a` `b` `}`); not a redirection's target (`<five>
  {six}`), nor under IGNORE_BRACES, nor `{b}<(c)`.
- ModulesM11Review.LookaheadEndsAndCommandSubstitutions takes the two
  messages of `a[x&]=1` (one from a background job) in either order.
- Probes: 279 lines of this phase's (scratch p20w/t/all.txt, 558 runs, -c
  and -i) match zsh but for the new Left items below and noise (pids,
  temporary names); 41 interactive AUTO_CD lines (p20w/t/ac3.zsh, ac5.zsh)
  and the case blank files match.  20v's directory corpus (344 lines, d1-d9, e1,
  d5 interactive) now differs in one line only, the startup item in Left
  (AUTO_CD's matches).  The corpora still on disk (1010 files and lines:
  p20h to p20u, tests/compat, 20t's and 20u's lists) against main: 19
  changed, none a regression: 3 fixed ((z) of `{fd}>`, a nesting-depth
  message), the rest temporary names, timing and random numbers (after
  round 1 the same, p20n/r1/jb1.zsh's job race flipping as on main).
- Timing (best CPU of 15, `env -i PATH=/usr/bin:/bin`, 200000 passes):
  a case of four arms 0.459 s (main 0.457, zsh 0.471), one with a group
  0.501 (0.497, 0.458); 300000 `true; : $i; f` 0.735 (0.734); a && / ||
  / `{ }` / `!` chain 0.536 (0.535); `true; :` under AUTO_CD 0.358
  (0.354).
- (CaseTraceGoesOnAfterAnError, CaseStatusAfterAnError,
  CasePatternBackslashBlank, AutoCd, ErrExitAfterALineError, ThisNoErrexit,
  ReadTimeoutIsArithmetic, GlobQualifierAfterProcessSubstitution,
  JobsInASubshell, ZSplitOfAnFdRedirection)

**Phase 20x — done** (branch `jfsh-m20x-cmdstack-parse`): parser and lexer
leftovers from the Left lists, the parser's cmdstack first.  zsh's Test/
suite: 2055 of 2110 passing, 43 listed, 12 skipping themselves, as after
20w (jfsh's whole suite 2366 tests, 11 new).  Tests `ParserLeftoversM20x.*`
in `tests/parser_leftovers_m20x_test.cpp`.
- PS2's `%_` and `%^` (20o's Left): the cmdstack while a command is read,
  ported from zsh's cmdpush and cmdpop in lex.c and parse.c.  The CS_*
  names moved to `core/cmdstate.h`; `ReadCmd` (lexer.h) pushes an entry
  for as long as it lasts on `ReadCmdStack`, which is set only while
  `incomplete_cmd_stack` reads (a plain global: thread_local cost 1-2% of
  parsing, as each word reads it).  The parser pushes as zsh's does:
  `&&`/`||` and `|`/`|&` one entry each (cmdand, cmdor, pipe, errpipe),
  for, foreach, select, case, while, until, repeat, `(` (subsh), `{`
  (cursh, becoming always after `} always {`), `function` and `name()`
  and `()` (function, once the `)` is taken: `echo (` is none), `[[`
  (cond), and par_if's if, then, elif,
  elif-then and else; the lexer for quotes (quote for '…' and $'…',
  dquote, bquote), `$(`, `<(`, `>(`, `=(` (cmdsubst), `$((` read as
  arithmetic and `$[` (mathsubst), `((` (math), `${` (braceparam, a `{`
  in it brace), `name=(` (array) and here-document bodies (heredoc,
  heredocd for `<<-`).  `incomplete_cmd_stack` parses the line (and a
  newline, where zsh's lexer asks for more) from a source that keeps the
  stack as it is when the input first runs out; the interactive loop sets
  ExecContext::cmdstack to it while PS2 is shown (CmdStackScope), so ZLE
  and `zsh -i < file` both show `if>`, `then for dquote mathsubst>`,
  `pipe while heredoc>`, `cmdsubst if>`, `braceparam braceparam dquote
  cmdsubst>` as zsh does.  PS4's `%_` while code runs (20o) is unchanged.
  The interactive loop's one parse of the buffered lines gives both
  answers (`incomplete_cmd_stack` replaced is_incomplete there: nothing
  when complete; read with the line's newline, and a line that then
  doesn't parse read again without it as is_incomplete reads it, so
  `echo a (` still goes on: round 2's review), through
  StringInputSource::on_end; a 4000-line
  here-document read by `-f -i` costs 0.76 s user as on main (round 1's
  review: two parses, 1.6 s).
- A process substitution whose commands don't parse at all (20m's Left,
  done in 20o for one run; this is the one the lexer meets): `echo a
  <(echo a; fi) b`, `cat < <(fi)`, `echo >(fi) x`, `echo =(fi) x` take
  the rest of the input as `$(…)` does, with its two errors (`parse error
  near `fi'`, then the word cut at 20 bytes); main gave only the second,
  uncut (or `expected target after `<'`).  par_redir's
  `procsubst_error` takes the lexer's noted error.
- A nested `$((` that is commands (20o's Left, from 20n's review): read
  ahead inside another `$((`, its end was found by counting from the
  text read, where a `;#` comment (shell_state took `#` as one only
  after a blank) or a here-document could hold the `)`; text with one
  (shell_state's `hidden`, count_on's may_hide_paren for what is counted
  on) is now
  parsed as zsh's skipcomm parses it, the rest still counted (parsing
  every level would be exponential in the nesting: 20n's 400- to
  3000-level probes), so `echo $(( $(echo $((echo 3;#)⏎) | tail -1) ))`
  and the here-document form are zsh's parse error (main ran them).
- `}`, `{name}` or one digit right before `<(…)` or `>(…)` starts a word
  (20w's Left): `echo }<(echo y)` is `}/dev/fd/N` (main: parse error),
  `echo {a}<(echo b)`, `{a}>(cat)`, `2<(echo)` words (main: `redirection
  … is not supported yet`), (z) of `{ a }<(b)` three words, `{ echo a
  }<(echo y)` an error near `}<(echo y)`; `{a}< file`, `2< file` stay
  redirections.
- An array's separators are checked as the assignment is parsed (20s's
  Left): `f() { a=(x;;y) }` is `parse error near `;;'` (`&`, `|`, `<`,
  `>` too), as zsh's par_nl_wordlist; main defined the function.  Only a
  value with one of `;&|<>` is lexed again; the error names the bad
  token's own line (`a=(x;;⏎y⏎z)` is `:1:`, round 1's review) by zsh's
  name for it (`&!` as `&|`, `2>` as `>`).
- A list ends at a token no command starts with (`|`, `|&`, `&&`, `||`;
  not `&`, par_simple's error), as zsh's par_list, and so does a sublist
  after `&&` or `||` (zsh's par_sublist2, round 1's review); what encloses
  it decides, so `if true⏎then⏎ |⏎fi` is zsh's `parse error near `fi'` on
  line 4 (par_if reads past the `|`; 20m's Left) and `if true; then a &&
  || b; fi` near `b`, other constructs still naming the `|` or `||`.
- A redirection without its target is zsh's `parse error near` what came
  instead (`echo > ;` near `;`), at the end of the input the operator
  without its fd (`echo 2>` near `>`) by zsh's token for the spelling
  (`>&!` near `&>|`, `&>>` near `>>&`, `&>>!` near `>>&|`); main said
  `expected target after `2>'`.  `[[ -n <(fi) ]]` gives the commands'
  error first, as other process substitutions do (error_near takes
  procsubst_error's path).
- A short `name()` (or `()`) body that no command starts (`f() ! true`,
  `f() fi`, `f() |`, `f() nocorrect`): zsh's par_simple has its lineno
  counting from the `()`, so the error has no line on the body's first
  line (`(eval): parse error near `!'`), else the line within the body
  (20m's Left); a `{ … }` function body around it adds its own line
  (`lineno += oldlineno` before its YYERROR), as `f() {⏎cat x()⏎}` is
  `:2:` (Parser::body_error, mBodyLine).  So do `f() ;` (the end of the
  input) and the body's own first redirection when it fails (`f() >`,
  `f() nocorrect >`; not `f() >x >` nor one inside a command of the
  body: mLeadRedirPending, mLeadRedirFailed), round 1's and 2's reviews;
  an array error in its first command counts so too (`f() x=(a;;b)`).
  Definitions nested in each other follow zsh's lineno arithmetic (rounds
  3 and 4 of the review): each body whose par_cmd returns (its command a
  compound, or after redirections, or a short body defined in it that
  returned), each `{ … }` body and each `function` body adds its line
  less its parent's, so `f() ( g() ! )`, `f() >x g() !` and `f() g() >x
  h() !` are `:1:`; a `name()` or `()` whose `{ … }` body fails makes the
  short body it is the command of count from its own `()` (`f() g() {
  > }` and `g() f() () { fi }` have no line, `h() f() {⏎fi⏎}` is `:1:`),
  but not a `function` one nor one inside a command (`f() g() function
  h { fi }` is `:1:`).  Each body's state is a BodyFrame of its own
  (Parser::mBody while it is read: its first command's par_simple takes
  `lead_pending` and notes a failed first redirection or redirections
  first), and a definition's failure reaches that command only through
  the BodyOutcome par_function_body is given (its own `{ … }` failure,
  or a par_cmd that returned); only mBodyLine, the error's own state,
  lives on.  par_simple's array check is kept out of line, so the `$(…)`
  nesting depth that parses is main's.
- `in` is a command word (`in`, `f() in`), as zsh reserves it only where
  par_for and par_case look for it (found doing the above; main: parse
  error).
- Probes: 100 PS2 cases (p20x/ps2, `zsh -f -i`, and through ZLE on a
  pty) match zsh's prompts; the process substitution, lexing, array, `if`
  and short body probes (p20x/ps, p20x/tc, p20x/m3, about 120 lines)
  match but for the new Left items.  Corpora against main (p20h to p20w
  and their review sets, tests/compat: 3965 runs): 28 fixed, no
  regression, 90 changed only by temporary names, timing and job order
  (rounds before the final one had `$((echo` nesting probes time out,
  parsing every level, and a `$(…)` nesting depth 15% lower from
  par_simple's frame: both fixed).  20v's directory corpus (344 lines):
  the startup item only, as after 20w.  zsh's 1275 Completion and
  Functions files parse (`-n`) as on main.
- Timing (best CPU of 9, `env -i PATH=/usr/bin:/bin`): 100000 one-line
  function definitions 0.323 s (main 0.322), 120000 lines of if, for,
  pipes, case and `$((…))` 0.737 (0.734), a 200000-pass loop of
  if/elif/&&/||/case/{ } 0.852 (0.853), 20n's zq_perf2 0.177 (0.177).
  20o's 25% for `$((`-dense scripts (pre-20n 0.12 s, now 0.16-0.18) is
  the parsing of a `$((cmd) | …)`'s commands, as zsh's skipcomm does,
  which pre-20n counted: `$( (echo a) | cat)` costs the same (0.10 s for
  30000 definitions), so nothing is left to take out without counting.
- (CmdStackWhereTheInputEnds, CmdStackSaysWhetherTheInputIsComplete,
  RedirectionWithoutATarget, Ps2ShowsTheCmdStack,
  ProcessSubstitutionThatDoesntParse,
  NestedMathCommandsWithACommentOrHereDocument,
  ProcessSubstitutionAfterABraceOrDigit, ArraySeparatorsCheckedWhenParsed,
  IfReadsPastATokenThatEndsTheList, ShortFunctionBodyErrorLine,
  InIsACommandWord)

**Phase 20y — done** (branch `jfsh-m20y-expansion-leftovers`): the
expansion leftovers 20u found.  zsh's Test/ suite: 2055 of 2110 passing,
43 listed, 12 skipping themselves, as after 20x (jfsh's whole suite 2376
tests, 10 new).  Tests `ExpansionLeftoversM20y.*` in
`tests/expansion_leftovers_m20y_test.cpp`.
- A split of nothing is zsh's empty scalar, not an empty array (sepsplit
  of "" and a (z) of no words clear isarr): as an (A) operand one empty
  word, `( '' )`.  `${=x}` and SH_WORD_SPLIT of an empty scalar, or of
  an array joined to one (`f=("")`, `f=()`), at put and in nested_value;
  (s), (f), (z) and (@s) in the flags' split (`none_made`: no word left
  of one piece or none, or a (z)'s; in double quotes too);
  `${(A)=d::=}`, `${(A)=d::=$s}` and SH_WORD_SPLIT's `${(A)d::=$s}`,
  whose operand is one field no array or split landed in (operand's
  `words_out` keeps the empty ones an array landed in, so `$s $(true)`
  is still none).  Also `x${^${(s:,:)e}}` and `${(s:,:)^e}x` are `x`,
  `${(l:3::-:s:,:)e}` is `---`.  With $IFS empty too, but for an empty
  array, which isn't joined (zsh's nojoin: `IFS=; f=(); ${(A)g::=${=f}}`
  is `( )`; round 1's review).  A split of blanks stays none (zsh's two
  empty words); RC_EXPAND_PARAM's and GLOB_SUBST's `$f` already matched.
- may_glob (scan_ahead's test for the two-pass words_into) sees what zsh
  globs after every word's substitutions: `~` after a `${`'s flags or
  `^`/`=` (`${^~p}`, `${=~p}`, `${(j: :)~p}`), an operand of `-`, `+`,
  `=` or `?` that may glob (`${u:-a*}`, `${x:+a*}`, `${u:-"a"*}`),
  modifiers whose text may (`${x:s/1/a*/}`, `:gs`; round 1's review), a
  nested `${…}`'s (`${${u:-a*}}`), brace_may_glob reading the name and
  subscripts once; `\"` in double quotes (dquote_end), `\'` in `$'…'`, a
  `$(…)`'s quotes (skip_close, find_close's reading without its
  parsing), and KSH_ARRAYS' `$a[12]` (no subscript there).  When unsure
  it says yes; round 1's review found no other word it says no to in 318
  fuzzed words, but it is a scan of the text, not zsh's tokens.  Its
  first test is a table of the active characters, not find_first_of, and
  a `$name[…]` subscript is skipped inline: the first version cost 2-4%
  in loops of subscripted words (25 ns a word).
- `${(s: :)${u:-a*}}` globs: an operand's word split by (s) or (f) keeps
  its marks (keep_split_marks also takes an operand's one word, not with
  (z), which untokenizes).  A pattern removal or substitution (`#`, `%`,
  `/`, `:#`) and (e), (Q), (%), (g) or (z) (untokenizes()) drop an
  operand's words, as zsh's untokenize: `${${u:-a*}#x}`, `${(Q)u:-a*}`
  and `${(e)u:-a*}` are `a*` (main globbed them; rounds 1 and 2 of the
  review found the split forms globbing).
- `${+name OP word}` is `${name OP word}` for `-`, `+`, `=`, `?`, `#`,
  `%`, `/`, their `:` forms and `:#`, `:/`, `:|`, `:*`, `:^` (round 1)
  (`${+b=y}` assigns and is `y`); after a `:` modifier or offset the 1
  or 0 is what they work on (`${+b:h}` is `.`), as zsh's chkset
  (plus_value, out of line).  `${#c=yy}` already worked (tests only).
  zero_math no longer excludes `+` and `#`, so `${+a[1+]=y}` tells the
  error twice.  Under KSH_ARRAYS (P) of an array's name with other text
  after it (`a*`, `a:`, `a#`), not a subscript, is its first element, as
  without (indirect; round 3's review: `${(P)^${(P)+n-a*}:h}` reached it,
  `${(P)^${:-a*}:h}` was main's `. . .`, zsh's `.`).
- Empty subscripts: a written or expanded `a[]` is `not an identifier:
  a[]` (expand_subscript, refused once the value is expanded, so
  `a[]=$(cmd)` runs cmd, as `a[(]=…` now does (bad_subscript, a
  predicate: round 1); typeset, local and export with status 1, after
  their readonly, local and type checks (`integer a[$e]=y` is
  `inconsistent array element or slice assignment`, `typeset -a a[$e]=y`
  and `-A`'s with a scalar `inconsistent type for assignment`, which
  main got wrong), the typeset word's subscript left for the builtin;
  `(( a[]=5 ))` and `let` through math's resolve); `h[]=y` no longer
  assigns the empty key.  An empty bound or index is mathevalarg's
  `empty string` (`a[$e,2]=y`, `a[2,]=y`, a number's `i[$e]=y` and
  `i[,2]=3`, which assigned).
- An element assignment whose index's arithmetic fails is told, the
  index read as 0, a later bound 0 unevaluated, and goes on
  (assign_element's told_zero): `a[2,1+]=y` is `a[2,0]=y` (`x y b c`),
  `a[-4,-1+]=y` puts `y` first, KSH_ARRAYS' `a[1+]=q` the first,
  `s[(w)1+]=z` the first word, an (n:N:) or (b:N:) that fails is 0
  (`a[(n:1+:r)x]=y`); [0] assigns nothing, but makes an unset name an
  empty array.  The line then ends silently.  A number's range or (w)
  index that fails sets it to 0 (its value read as arithmetic under
  errflag), a plain index or `+=` leaves it; numbers are now assignable
  after a fetch error, so `${n[1,2+]:=7}` tells it twice and sets 0,
  `${n[1+]::=7}` leaves 5.
- `${a[1+]?msg}` and `${a[1+]:?}` (zero_math for `?` too): the value
  unset, a non-interactive shell exits, the message unsaid; set, the
  line ends.
- An error expanding a subscript (`${a[$((1+))]=y}`, `${a[${b[1+]}]=y}`,
  `${a[${b[1+]=1}]=y}`) or a search's (n:N:)/(b:N:) is held as the
  index's under zero_math, and the assignment tells it again (zsh:
  twice, four times for the last); `${a[(n:1+:r)x]::=y}` assigns a[1].
- After an error fetching the value an assignment's operand is the word
  as written (zsh's multsub does nothing under errflag): `'q r'` with
  its quotes, `$(cmd)x` unrun, `~/x`; split by (A)= its first piece up
  to a blank after its start.
- words_into does every word's braces, `~` and `=` before any globbing
  on the two-pass path, which a may-glob word before a later one
  starting with `~` or `=` (anywhere in it for an assignment or
  MAGIC_EQUAL_SUBST) now takes: `print *(e:cmd:) =nosuchcmd` runs no
  `cmd`.  Its per-word finish became per-field lambdas (braces, files,
  emit) the one-pass path calls in turn (two separate passes cost 3% in
  a loop of literal words). A `~` with no $HOME stays an empty word.
- Probes (p20y/probes_all.txt, 213 lines, zsh, main and the branch): 206
  match zsh, 138 of them changed from main; the 7 others are as on main
  and listed under Found in 20u below.  Corpora against main: p20h to
  p20w and tests/compat (3965 runs, five times) no regression, 85 to 88
  changed only by temporary names, timing and job order (one run's
  driver.zsh `REGRESSION` was a stale `/tmp/zsh.ztst.$$` directory of an
  earlier run, gone on a rerun; the last run's bt.zsh one xtrace's
  interleaving, the same on four reruns); 20v's directory corpus (991
  lines) as on main; p20u's own 52 files not in that corpus the same.
  Round 1's and 2's review probes (rv1/p*.txt, rv2/q*.txt and fuzz
  sets, about 1700 lines) and round 3's (rv3): none regress; the
  differences left are as on main (Found in 20y).
- Timing (best CPU of 11 over 200000 passes, `env -i PATH=/usr/bin:/bin`,
  against main, after round 1): `: $a[1] ${a[-1]}` +1.2%, `: $e x$f "$f"
  ${f:-d}` -0.4%, `print $a $b` -0.1 to +2.7%, `: ${s[2]}` -1.5 to
  +0.7%, `: a* $x` (20000) -2.6%, `: $a $a $a` +1.4%, a function call
  +1.1%, eight literal words +0.7%, four `${a[-1]}` +0.6%, `:
  ${(s:,:)x} ${=x}` +1.9 to 4.3% (the one loop that stays above the
  ±1-2% these loops vary by between runs of one binary: the flags'
  split path).  20u's 1-5% is not won back.
- (EmptySplitIsOneEmptyWord, GlobsWaitForLaterSubstitutions,
  SplitOperandWordsGlob, PlusAndLengthTakeAnOperator, EmptySubscripts,
  FailedIndexStillAssigns, NumberAfterAFailedIndex,
  QuestionAndNestedErrorsGoOn, OperandAsWrittenAfterAFetchError,
  GlobQualifiersWaitForTildeAndEquals)

**Phase 20z — done** (branch `jfsh-m20z-exit-paths`): the shell's exit
paths, as zsh 5.9's zexit and realexit.  zsh's Test/ suite: 2055 of 2110
passing, 43 listed, 12 skipping themselves, as after 20y (jfsh's whole
suite 2392 tests, 16 new; round 5's cases added to them).  Tests `ExitPathsM20z.*` in
`tests/exit_paths_m20z_test.cpp`.
- zexit from inside a function (`${x?}` and `${a[1+]?}` in a shell that
  isn't interactive, a hangup, and by the same path a $TMOUT that ran
  out: exit_at_once) runs
  the EXIT trap in force there as the function ends, in its scope (its
  locals, $0 and arguments), with $? the exit status, once the error is
  told; then zshexit, which sees that status.  The traps of the functions
  around it and the shell's never run (SignalTable::drop_exit_traps
  empties the frames' saved ones); POSIX_TRAPS's, not hidden in
  functions, does.  An `exit N` in that trap gives the status; a
  `return` there (zsh's retflag, left set) or `${x?}` keeps zshexit from
  running.  A subshell runs none (zsh's _exit).  An interactive login
  shell hung up in a function saves its history and reads its logout
  files first (LoopState::zexit_prelude, finish's first half).  A hangup
  now leaves at once (exit_now): `always` blocks don't run.
- ERR_EXIT, and ERR_RETURN where there is nothing to return from (no
  function, no sourced file, not interactive), leave by zsh's realexit:
  the EXIT trap in force where the command failed runs (a function's own,
  none in a function that hid the shell's, none inside another trap),
  then nothing more: no zshexit, no logout files, no history saved, no
  jobs hung up (LoopState::real_exit, the old skip_zshexit; also -t, a
  fatal POSIX_BUILTINS error and ERR_EXIT after a line error, which
  until now still read the logout files and saved the history).  An
  `exit` in that trap at the top is zsh's zexit (zshexit sees its
  status, the logout files and history follow); in a function it waits
  for the function and the shell still leaves by realexit.  Under
  ERR_EXIT inside the shell's own EXIT trap the status stays the exit's
  in a script or on standard input (the trap runs inside zexit); a -c
  string that ran off its end runs the trap before zexit, and leaves
  with the failure's status (round 4).
- An `exec` whose command can't be run (not found, not executable, the
  exec failing) leaves the shell, interactive too, with its status (127,
  126), the history saved first and no EXIT trap or zshexit (zsh's
  execute(): _exit); main went on in an interactive shell and ran both
  traps and zshexit otherwise.
- An error in the shell's EXIT trap no longer stops zshexit, which sees
  $? 1 (zsh's dotrapargs); `${x?}` there still does.  An `exit` that
  unwinds functions leaves them with status 0, so $? in the logout files
  is 0 (zsh's deferred exit), not the exit's.
- A script or standard input whose later line fails to parse exits with
  the status before it when that isn't 0 (127 after a command not
  found), else 1; an interactive shell keeps it in $? (zsh's loop).  A
  -c string (parsed whole), a sourced file (`.` 126) and `eval` (1) were
  already right.
- The interactive `. ./s` whose s runs `echo ${y?b}` (20w's note): zsh
  doesn't exit, but the error (ERRFLAG_HARD, which source() leaves set)
  ends the command line around `.`, in functions, loops and eval too, $?
  126, so input that ends there leaves with 126.  jfsh went on with the
  rest of the line.  An `always` block clears it (exectry keeps only
  ERRFLAG_ERROR: ExecContext::hard_only).  Under ERR_EXIT an error in a
  sourced file whose own ERR_EXIT was off (`. ./s && false`, `if . ./s`)
  ends the file only, `.` 126, the shell going on (main exited 1).
- From round 1's review:
  - A hangup (or $TMOUT) at the prompt no longer counts as a trap's
    `exit` while the editor reads (exit_in_editor): the logout files and
    zshexit run, as zsh's zexit(SIGHUP, ZEXIT_SIGNAL) (main ran only the
    EXIT trap when a login shell's terminal closed).
  - $? in the logout files after a hangup is what it was when the signal
    came (LoopState::logout_status), but for one that came while the top
    level waited for a job, which sees the job's status (`sleep 5` closed
    on is 129; inside `{ }`, `if` or a function the status before): main
    gave 1 inside constructs and 0 after `(exit 3); kill -HUP $$`.  (A
    first version that took the job's status in exec_sublist cost 2% in
    a loop of `false`.)
  - A hangup or $TMOUT in a function in a subshell runs that function's
    EXIT trap (zexit; only `${x?}` there is _exit), without the prelude.
    Once the shell is leaving, `${x?}` in a function (one zshexit calls)
    runs no EXIT trap of its function (zsh's zexit only returns).
  - A TRAPEXIT function's `return N` (N not 0) keeps zshexit from running
    (zsh's forced trap return sets errflag); a -c string or a subshell
    that ran off its end leaves with N (`TRAPEXIT() { return 3 }; true`
    exits 3 as -c); a script or standard input keeps its status (round 4).
  - `${x?}` inside an `always` block (directly or in a sourced file)
    still ends the line after it (exectry keeps ERRFLAG_HARD); main and
    the first version went on.  The try block's own `${x?}` is gone after
    the block (exectry sets errflag to 0 and puts back only ERRFLAG_ERROR
    and ERRFLAG_INT): with TRY_BLOCK_ERROR=0 the line goes on, `${x?}` in
    an `eval`'s or a sourced file's try block ends just that (round 2's
    review: round 1's version kept it, and `eval '{ : ${x?m} } always {
    :; }; print ein'; print after $?`, `after 1` in zsh, was wrong on main
    too).
  - A subshell (`( … )`, `$( … )`, a pipeline stage, `&`) that leaves by
    zexit (`exit`, a top-level `return`, a hangup) runs zshexit after its
    EXIT trap, as zsh's zexit there does, seeing the status from before
    the trap; an `exit` in the hook gives the status (exit_child).  Not
    one that runs off its end, `${x?}` (_exit) or realexit.  So `x=$(… ||
    exit 1)` in a shell with a zshexit hook runs it, and under ERR_EXIT
    `(exit 4)` prints `zx 4 ex 4` (main: `ex 4 zx 4`, the first version
    `ex 4`).  (Round 2's review.)
  - LoopState's ints grouped before its bools (120 bytes, not 128).
- From round 4's review: the -c string that ran off its end, against a
  script and standard input (zsh runs the -c string's EXIT trap in
  execstring, before zexit, with shell_exiting 0; the others inside it).
  - ERR_EXIT or ERR_RETURN in that trap leaves with the failure's status
    (round 3 gave the exit's, 0); a script and stdin keep the exit's.
  - A TRAPEXIT function's `return N` gives N only there (and in a
    subshell): a script or stdin keeps its status (round 3 gave N).
  - An `exit`, a top-level `return` or `${x?}` in that trap is zexit for
    real: zshexit sees its status (`exit 5` 5, `return 3` 3, `${x?}` 1;
    main and round 3 0, or no zshexit after `${x?}`); an `exit` in a
    TRAPEXIT function there waits for it and leaves by realexit, no
    zshexit (main and round 3 ran it); a subshell that trap forks leaves
    by zexit with its zshexit (shell_exiting is 0 there, as in zsh).
    These were in Found in 20z.
  - Another signal pending when ERR_EXIT acts runs its trap first
    (`usr1 3 ex 3`, main `ex 3`): tested.
  - Probes of the exit paths (p20z/probes_3m.txt, 450 runs: every -c
    probe in all three modes) match zsh but for the TRAPUSR1 item in
    Found in 20z.  (Round 5's fuzz3 found more: see below.)
- From round 6's review: style only (scope_exit_trap returns a ScopeExit,
  the three-mode test's struct packed); a failed `exec` in a function the
  EXIT trap calls and `return` in a script's EXIT trap around `always`
  recorded in Found in 20z (as on main), and the subshell-status item's
  explanation corrected (entersubsh zeroes exit_val).
- From round 5's review (rv5's fuzz3 puts generated code in the EXIT
  trap):
  - Only the `return` builtin ends an EXIT trap with a forced trap return
    (zsh's trap_return; ExecContext::return_depth): ERR_RETURN ending a
    TRAPEXIT function no longer skips zshexit or gives a -c string its
    status (round 4 counted it).
  - A hangup in a -c string's EXIT trap (run before zexit) is zexit, not
    an `exit` that waits for a TRAPEXIT function: zshexit runs and sees
    1, a function in the trap ends with it (its own trap runs), and the
    trap ends (round 4 ran no zshexit; main gave 0, and went on).
  - An `exit` in an ordinary function a -c string's command-string trap
    calls waits for it too (no zshexit), not one in the trap's own
    commands after it (`f; exit 7` `zx 7`).
  - An error (not a failed command) under ERR_RETURN at the top is
    ERR_EXIT, as on_command_error has it: in the shell's EXIT trap it
    leaves by realexit, no zshexit (round 4 ran it with 1).  And once the
    shell is leaving, realexit after an error keeps the exit's status
    (`trap 'set -e; echo $((1/0))' EXIT; exit 2` exits 2, main 1).
  - `${x?}` in a function a -c string's EXIT trap calls runs that
    function's own EXIT trap (scope_exit_trap no longer stops at
    mExitTrapRan).
  - A hangup once the shell is leaving (in a script's or stdin's EXIT
    trap, or zshexit) only returns, as zsh's nested zexit (retflag):
    `always` blocks still run (round 4 left at once; main matched).
  - ERR_EXIT in a function the EXIT trap calls still only returns from it
    (as on main, Found in 20z); the realexit it started is undone with
    it, so the shell leaves as it was going to, with zshexit (a fuzz3
    regression of the first version of this round).
  - fuzz3 (rv5/fuzz3m.py: -c, stdin and a script file), seeds 9303, 9404,
    9505, 9606 and 9707, 200 programs each, 3000 runs: 2758 as zsh, 211
    as main, 31 differing from both, no regression.  The differences are
    the Found in 20z items (subshells taking exit_val while the shell is
    leaving, ERR_EXIT in a function the trap calls) and programs the
    generator garbled into parse errors that zsh rejects and jfsh, as
    main, runs.  (The first versions of this round's fixes each left a
    fuzz3 regression, fixed here: the realexit undo, kept for a failed
    command only, and the hangup while leaving.)
- From round 3's review:
  - A signal pending when ERR_EXIT acts (a hangup that came while the
    shell waited for a command, `set -e` with the terminal closed) is
    handled first (err_exit): its zexit wins, zshexit runs and the EXIT
    trap sees 1, not the job's 129 (round 2 left by realexit, silently;
    main matched zsh).
  - A subshell's zshexit follows what its EXIT trap left, as finish
    does: none after `${x?}` there, $? 1 after another error (round 2
    ran it after `${x?}` too, and with the exit status).  Only the trap's
    own error counts (Executor::exit_trap_erred): one from before the
    exit, held over an `always` block (`( { : $((1/0)) } always { exit 4
    } )`), leaves zshexit's $? 4, in finish too.
  - The pty tests reap their shells on every path (Pty's destructor kills
    and waits; hang_up kills the session after 5 s); two full runs left
    no `jfsh --norouter` process behind.
  - hard_only is cleared, saved and restored wherever hard_error is
    (the REPL, eval, zle's completion and expansion widgets, the
    subshell and fork paths).
  - Tests for the job-control side of realexit (no "you have running
    jobs", no SIGHUP to jobs, in a pty), a hangup at the prompt and
    $TMOUT in a function.
- Probes (p20z/probes_all.txt, 204 lines, zsh, main and the branch): 201
  match zsh, 129 of them changed from main; the 3 others are as on main
  (Found in 20z).  (Round 1 took zsh's `zx 4` from a `(exit 4)`
  subshell for a second zshexit: round 2's subshell zexit matches it.)
  Round 1's review sets (rv1/p1-p14, 275 lines) and pty harnesses
  (ptyhup, ptytmout, ptyrun, p20z/ptyhup2.py, ptytm.py): what differs is
  listed there.  The tests' 45 runs in their environment
  (p20z/tcases.json) match zsh but for zsh's PROMPT_SP output and the
  first of those 3.
- Corpora against main (main built at 5999bb6): p20h to p20w and
  tests/compat (3965 runs, twice, twice again after round 1, once after
  rounds 2 to 5) no regression (round 5's one `REGRESSION`, timeit.zsh,
  prints timings), 9 to 10 fixed (scripts
  whose last line doesn't parse keep the status before it, ERR_EXIT
  without zshexit), 87 changed only by temporary names, timing and job
  order (the second run's bt.zsh `REGRESSION` one xtrace's interleaving
  of a pipeline, the same on four reruns); 20v's directory corpus (991
  lines) all as zsh.
- Timing (best CPU of 21 over 200000 passes, against main, after round
  5; main against itself varies by 0.5%, by 1.5% for `$( : )`): a
  function call +0.1%, `:` +0.5%, `false` +1.0%, `x=$i` +1.3 to 1.7%, a
  function returning 1 +0.3%, `x=$( : )` (3000 passes) -0.6%.  (ExecContext
  keeps its layout: return_depth sits in padding; `x=$i` runs none of
  this round's code, and was +0.2 to 0.6% in rounds 3 and 4.)  (A first version,
  with ERR_EXIT's leaving written out in on_command_error and ERR_RETURN's
  case worked out before the ERR_EXIT test, measured 1-2% slower in each
  of these loops, `:` too; err_exit is now out of line and the options
  are tested as before.)
- (FunctionExitTrapRunsAsTheShellLeaves, HangupLeavesAtOnce,
  ErrExitLeavesThroughRealexit, FailedExecLeavesAtOnce,
  ZshexitAfterAnErrorInTheExitTrap, RealexitSkipsLogoutFilesAndHistory,
  ParseErrorKeepsTheStatusBefore, HardErrorInASourcedFileEndsTheLine,
  ErrExitAfterAnErrorInASourcedFile, RealexitLeavesJobsAlone,
  HangupAtThePromptRunsLogoutFiles, TmoutInAFunction,
  AlwaysDropsTheTryBlocksHardError, ZshexitInASubshellLeavingByExit,
  HangupDuringAWaitBeatsErrExit, ExitTrapOfACStringThatRanOff)

**Phase 20aa — done** (branch `jfsh-m20aa-expansion-leftovers`): the
expansion leftovers 20y found.  zsh's Test/ suite: 2055 of 2110 passing,
43 listed, 12 skipping themselves, as after 20z (jfsh's whole suite 2416
tests, 23 new; one fails, not from this phase:
Modules.StrftimeTextMustFitZshsBuffer, whose output is the main binary's
and /bin/zsh's on this macOS, its strftime taking no `%400d`).  Tests `ExpansionLeftoversM20aa.*` in
`tests/expansion_leftovers_m20aa_test.cpp`.
- An operand's tokens (zsh's multsub keeps them in the text; jfsh's are
  the marks of Value::words):
  - After a `-` or `+` operand GLOB_SUBST no longer applies (zsh's
    `globsubst = 0`, `${~…}` aside): `${(Q)u:-a*}`, `${(e)u:-a*}`,
    `${(z)u:-a*}`, `${(%)u:-a*}` and `${(Q)+ea:-a* b?}` are `a*`.  (A)
    with no assignment, and (u) leaving one word of several, make an
    array of one element, which zsh puts in the word untokenized: under
    GLOB_SUBST (even `${(A)~p}`) `${(A)p#x}` and `${(u)a}` are `a*` (not
    a nested ${…}'s text, which GLOB_SUBST made tokens already).
  - Under SH_WORD_SPLIT (or `${=…}`) an operand with flags or a length is
    split into its words at once (operand_split, zsh's PREFORK_SHWORDSPLIT
    with spbreak 0 after): `${#u:-x a*}` is 2, `${(j:,:)u:-a* b?}` joins
    the words (and globs: join_value keeps marks), `${(q)u:-x\ a*}` is one
    word; its braces, `~` and `=cmd` come right after that split
    (prefork_words, taken out of operand()).  One word is a scalar:
    `${#1:-two}` under `emulate sh` is 3, `${${u:-abc}[1]}` `a` (main
    1 element; round 1's review).  A blank at either end still cuts it
    from the text beside it (Value::ws_start, ws_end: `pre${(U)u:- a b
    }post` is four words).  $IFS's multibyte characters split whole
    (FieldSeps, put_split_words' too).  A nested one's words
    (split_operand_words in nested_value) keep their marks through an
    outer split, sort or length: `${(o)${u:-"x y" a*}}`, `${#${u:-"x y"
    a*}}`.
  - Their quotes are gone one level out, and only there (round 2's
    review: they outlived it): nested_value drops `quoted` and the places
    of quoted empty words, so a word a modifier empties is none
    (`a=(${${f:-"Makefile"}:e})` has no element, nor `a=(${${:-""}})`,
    which main gave one), and from then on a split cuts them at every
    $IFS character (unquoted_words, split_unquoted_words):
    `${${=${EDITOR:-"vim -u NONE"}}[1]}` is `vim`.
  - Whether one word is an array for an outer ${…} is zsh's LF_ARRAY,
    kept as subst.c sets and clears it (param_rest's `list`, read from
    there after round 3's review: the first version took any (z) of one
    word for a scalar, so `${${(z)$(echo git)}[1]}` was `g`): a value is
    one if it was an array, a `$(…)` or `$((…))`, or an operand or quoted
    subject where one landed last (Scan::list_landed), a SH_WORD_SPLIT
    value of several pieces included (`x=" abc"; ${#u:-$x}` is 1 under
    `emulate sh`); a join, (s), (f),
    `${=x}` and SH_WORD_SPLIT keep only two or more pieces one; (z) makes
    several one and takes nothing back; (A) always does.  So `x=abc;
    ${${(s:,:)x}[1]}` is `a` and `EDITOR=vim; ${${=EDITOR}[1]}` `v` (main:
    the word), `${${(z)words}[1]}`, `${#${(z)@}}` and `"${${(@z)a}[1]}"`
    count words, `${#u:-$(echo abc)}` is 1.  With (A) KSH_ARRAYS takes the
    whole array.  Under SH_WORD_SPLIT (z) lexes the words $IFS made, so a
    newline is no `;`.
  - A quoted empty word of an operand that is an array is zsh's Nularg
    (nul_elems, mark_nul_words): it stays a word one level out, sorts
    last, isn't quoted with (q), and pads as a character.  One an
    operand's braces made is a plain one its flags see, which goes in the
    end (`a=(${u:-{a,,b}})` has two, main's three).  A nested value
    is always set, as in zsh's multsub (`${${nosuch}-x}` is empty), but
    for a (P)'s.  Under (P) an operand's words are joined.
  - One word of a quoted list, `"${a[@]}"` or `"$@"`, is an array's, but
    goes when an operator empties it, as a scalar's (quoted_words: round
    4's review; the version before kept it as an empty argument, so
    `l=(abc); list=(${(M)"${l[@]}":#[0-9]*})` had an element).  (k) and
    (v) are a parameter's: `${(k)${a}[(r)g*]}` is the element.
  - `[@]` of a scalar leaves it one: `${#x[@]}` counts its characters.
  - (o), (O) and (u) take the words along (`${(os: :)${u:-x a*}}` is `a1
    a2 x`).
  - Quoting leaves the tokens alone (quote_words: zsh's quotestring): (q),
    (qq), (qqq), (q-), (q+), (b), (D) and `:q` of `${u:-a*}` glob (`'a*'`
    for (qq) is `no matches found`), a :s replacement's too.  `<` and `>`
    are tokens only in a numeric glob (is_token): `${(q)u:-<user@host>}`
    is `\<user@host\>`.  A token passes through the quoting as a letter
    found neither in the word nor in the result, which (D) may put a
    directory's name in (quote_word; round 1's review).  (l:n:) and
    (r:n:) keep the marks of the text they keep (pad_words).
  - A modifier keeps the marks of the part of the word it keeps, told by
    the modifier, not by comparing texts (kept_from): a prefix's for :h
    and :r, a suffix's for :t and :e, all for :u and :l, the word's after
    the directory :a puts before it; :A, :P and :Q leave text.
    `${${u:-a*/'a*'}:t}` is `a*`, `${${u:-"a*"/a*}:t}` globs.  A :s keeps
    those of the text it leaves (subst_one's `act`): `${${u:-a*}:s/a/b/}`
    and `${x:s/1/a*/:s/a/b/}` glob `b*`.
  - GLOB_SUBST makes a nested operand's whole text active, and a :s
    result's, once the flags are done (put_value; zsh's shtokenize):
    `${${u:-'a*'}}` globs.
  - A separator matches no token of the operand's word, an unquoted `-` of
    one that isn't split included: `${(s:*:)${u:-a*b}}` is `a*b`,
    `${(s:-:)${D:-2024-01-02}}` one word.
- In double quotes too a nested split of nothing is the empty scalar:
  `"${#${(@s:,:)x}}"` is 0, `"${(@)${(s:,:)e}:-q}"` `q`.
- (P) of an unset name reads on for a name (zsh's second fetchvalue),
  which takes a `-`, `#` or `?` after it ($-, $#, $?), the value staying
  unset; then the operators, on the name itself: `${(P)+u-x}` and
  `${(P)u#x}` are `bad substitution`, `${(P)u##*/}` and `${(P)u--}`
  empty, `${(P)u#:-x}` `x`, `${(P)u??}` `u?: parameter not set`,
  `${(P)u:=q}` sets u (round 1's review: the first version refused any
  text after the character).
- Subscripts zsh's parse_subscript can't read (empty, or parentheses that
  don't pair, quoted or not): `getopts a 'o[]'` (its name assigned as
  read's is, a subscript in it now an element) and `let 'a[(]=5'` say
  `not an identifier`, `${a[(]}`, `${a[")"]::=y}` and math's read of a set
  one (`$(( a[] ))`, `(( a[]+=5 ))`) `invalid subscript`.
- An assignment's index is read as zsh's parsestr reads it, a backslash
  before a bracket kept (`a[\(]=y` is ``operand expected at `\('``, also
  in `${a[\(]::=y}`; a key's still quotes it), and its value is expanded
  before its subscript (addvars): `a[$((1+))]=$(cmd)` runs cmd, `a=(1 2
  3); i=1; a[$((i++))]=$i` is `1 2 3`.  A typeset argument's name still
  comes first, as zsh's.
- A scalar's (w) range starts at the word and ends at the second bound's
  character (zsh's getindex; its own (w) flags end it at that word's end),
  and KSH_ARRAYS counts words from 0: `s="a b c"; s[(w)1,2]=z` is `zb c`,
  `s[(w)2,0]=z` `a za b c`, `s[2,(w)3]=z` `az`; of an empty scalar it
  starts at 0.
- Under KSH_ARRAYS an empty array named alone is unset, as its missing
  first element (zsh's VALFLAG_EMPTY): `${+a}` is 0, `${a-unset}` and
  `${(P)x-unset}` `unset`, `[[ -v a ]]` is false (an association's always, as
  zsh's issetvar has it), and NO_UNSET refuses it.
- Probes against zsh, main and the branch (p20aa/mine.txt, 440 lines):
  433 match zsh, 250 of them fixed.  Fuzzed operands, temporary names
  normalised: fuzz1.txt (flags, options, modifiers; 986 lines) 985 match;
  fuzz3.txt (:s and chains; 1500) 1458; fuzz4.txt (3300: lengths and
  indexes under `emulate sh` and ksh, `<` and `>`, (P) of unset names,
  named directories, mixed-quoted path components, edge blanks) 3146, 676
  fixed; fuzz5.txt (4502: `$(…)`, $@, arrays, scalars and operands of no,
  one and several words under each splitting flag, then indexed, counted,
  modified and used plainly, quoted and not) 4449, 1,058 fixed; 320 lines
  of subscripts, 20y's sets (4356) and 17,418 lines of one- and two-flag
  idioms: none regress.
- table.txt (table.py) is every one of 36 subjects (scalar and array,
  `[@]`, `[*]`, $@, $*, (@), (k), operands, `$(…)`, quoted, unquoted and
  nested) by 42 operations, for eight values (one, none, an empty one,
  several), with and without SH_WORD_SPLIT, each in an array assignment,
  as arguments, in `for`, quoted and assigned: 24,192 lines, 20,557 match,
  1,151 fixed, 37 regress, all in the items of Found in 20aa
  named for them below (padding an emptied element, a list's one empty
  word, an assignment's operand) but two, `"${(@)"${u:-${o[@]}}":#g*}"`
  with `o=("" git)`, where zsh has one empty argument and jfsh none.
  270 are wrong in another way than main's, none worse in practice (round
  5's review: 156 with fewer wrong outputs, 57 zsh's `bad substitution`,
  32 that print $0, 25 others).
  Round 4's quoted-subject fuzz (rv4, 79,010 lines): 74,212 match, 3,147
  fixed, 40 regress, of the same kinds and the `(( n = ${#:-…} ))` one.
- The nested fuzz (gen.py to gen4.py, 13 sets, 113,000 lines): 107,607
  match, 5,760 fixed, 11 regress (listed below) but for temporary names,
  323 wrong in another way than main.  (Each round's sets showed none of
  what the next round found: a set shows only what it tries.)
- ASan + UBSan: the suite and about 135,000 probe lines, no report in
  this code (one in bin_ztcp: see Testing, below).
- The real-world corpus (label realworld, oh-my-zsh, prezto,
  powerlevel10k, starship): 6 of 6.  Corpora against main: p20h to p20w
  and tests/compat (1017 of the 1051 files: 34 were in a temporary
  directory since removed) no regression, 87 changed only by temporary
  names, timing and job order.
- Timing (best CPU of 11 over 200000 passes, `env -i PATH=/usr/bin:/bin`,
  against main; runs vary by 1-2%): `: $a[1] ${a[-1]}` +2.0%, `: $e x$f
  "$f" ${f:-d}` +1.9%, `: $i` +0.5%, a function call +1.8%, `a[2]=$i`
  +1.9%, `: ${(s:,:)x} ${=x}` +2.5%, `: ${u:-a b}` +1.2%, `: ${x:t}
  ${x:r}` +1.8%, `: ${${(f)x}[1]}` +2.8%, `: ${${u:-a.b}:r}` +2.8%,
  under SH_WORD_SPLIT `: ${#u:-abc}` +5.2%; `h[$k]=1; : $h[$k]` +2.5%, a
  getopts loop +0.5%, `${${u:-$a}:t}` of 3,000 words +7.7% (+18% before
  modify_words worked in place), `${${u:-$x}:u}` of 200 KB +11.7%.
  `${x:-${x:-…}}` nests 1.6% less deep before `substitutions nested too
  deeply` (1644 to 1617), `${a[${a[…]}]}` 3.3% (1848 to 1787),
  `${(L)${…}}` as deep.
- (OperandsIgnoreGlobSubst, ShWordSplitOperandIsWords, ReorderedWordsGlob,
  QuotingKeepsTokens, SubstitutedWordsKeepTokens, SeparatorIsNoToken,
  QuotedSplitOfNothing, IndirectUnsetNameReadAgain,
  SubscriptsZshCannotRead, OneWordOperandIsAScalar,
  AngleBracketsAreText, TokensBesideADirectoryName, QuotesGoWithTheNesting,
  EmptiedNestedWordsGo, OneElementArrays, OneWordArrayOrScalar,
  QuotedEmptyWordsOfOperands, OneWordOfAQuotedList,
  ModifiersKeepTheRightMarks, EdgeBlanksAndWideSeparators,
  ValueBeforeSubscript, ScalarWordRanges, KshEmptyArrayIsUnset)

**Phase 20bb — done** (branch `jfsh-m20bb-expansion-leftovers`): the
expansion leftovers 20aa found.  zsh's Test/ suite: 2055 of 2110 passing,
43 listed, 12 skipping themselves, as after 20aa (jfsh's whole suite 2460
tests, 44 new; one fails, as on main:
Modules.StrftimeTextMustFitZshsBuffer).  Tests `ExpansionLeftoversM20bb.*`
in `tests/expansion_leftovers_m20bb_test.cpp`.
- An empty word of a quoted list, `"${a[@]}"`, is zsh's Nularg wherever the
  list goes, one alone too: Value::nul_elems for a list's, nul_scalar for
  one taken out of it.  (Before, quoted_elems kept every empty word of a
  list of several, and none of one.)
  - What works on the text makes it a plain empty word, which goes: `#`,
    `%`, `/`, `:#`, `:|`, `:e`, (V), (Q), (%), (e) (Value::drop_nuls).
    `o=(git gut); a=(${(M)"${o[@]}":#[0-9]*})` has no element, `o=(git ""
    ab); ${"${o[@]}"#git}` one.
  - Till then it is a word: `one=(""); ${"${one[@]}"[@]}`, `${${:-"${one
    [@]}"}:0:1}`, `${(U)"${one[@]}"}`, `${^"${one[@]}"}` are one empty
    word; (q), (q-), (q+) and (D) leave it bare, (o) puts it last, padding
    and a length count it as a character (`${#u:-"$e"}` is 1, so is
    `"${#u:-$e}"`).  An `=` or (@s) split keeps it between separators;
    the whole value one is plain (zsh's sepsplit).
  - Subscripts and offsets take the marks along (take_elements, take_text):
    `${${u:-ba*}[2,3]}` and `${${u:-ba*}:1}` glob `a*`; :a follows them
    through the `.` and `..` it drops (chabspath's `from`).
- An array left with no elements is one empty scalar to the padding, as it
  was to (q): `one=(git); ${(r:3:)one:#g*}` is three blanks.  Not with (@),
  `[@]`, ${^…} or an $IFS split of nothing.  To an outer ${…} it is an
  array of one: `${#${(q)u:-"${a[@]}"}}` is 1.  (A) with no assignment, and
  (u) leaving one word, put their element in the word with no padding and
  no (e).
- A length goes on to the flags: `${(qq)#x}` is `'3'`, `${(l:4::0:)#a}`
  `0003`; (#) comes before it.
- In double quotes an operand's list stays apart, as zsh joins before the
  operators: `"${u:-${a[@]}}"`, `"${1+$@}"` are as many words as the list
  (`"${1+"$@"}"` was one on main).  The empty pieces of a split there go
  (Value::dq_pieces), and an operand of no words is an empty one to an outer
  ${…}.  `"${x:^b}"` gives separate words for a scalar x too.
- A scalar's second bound reads its own flags (scalar_end, word_span):
  `${s[(w)1,(w)2]}`, `${s[1,(f)2]}`, `${s[(w)2,(r)x]}`, and counts from 0
  under KSH_ARRAYS.  A search from a scalar's end starts past its last
  character: `${s[(R)*]}` is empty, `${s[(I)*]}` the length + 1.
- An assignment's value, `[[ ]]` and case:
  - An operand's words keep their marks there too: `[[ ab = ${u:-a*} ]]`
    and `case ab in ${u:-a*})` match (main: no match, with no option set);
    `${u:-'a*'}`, `${(Q)u:-a*}` don't, under GLOB_SUBST either; `x=${(q)u:
    -a*}` is `a*`; GLOB_ASSIGN globs `x=${u:-a*}`; `${x##${u:-a*}}` removes.
  - A nested ${…} is no longer part of the one word (OwnLevel, zsh's
    multsub with PREFORK_SUBEXP alone), so it splits under SH_WORD_SPLIT:
    `v=${${#:-vim -u NONE}}` is 3, `v=${${u:-$o}[1]}` a word.
- A subscript is double-quoted text, as zsh's parse_subscript makes it
  (Mode::Subscript's substitutions are expanded with `dq`, as an index's
  were), so nothing in it globs, becomes a token or splits, at any depth
  (round 1's review: the first version made tokens there, `h[${(q)${~x}}]=1`
  storing `a*`, and split, `a[${#:-${${x}%c}}]=Q` under SH_WORD_SPLIT
  setting a[2]).  A backslash before a bracket, a parenthesis or a brace goes,
  in an operand or a replacement there too (Scan::in_sub):
  `h[${u:-\[q\]}]`, `${h[${k/b/\[q\]}]}`.  A :s replacement's `$y` is expanded
  there (`h[${x:s/b/$y/}]`), as it isn't in double quotes, what it gives
  being text under GLOB_SUBST too (Scan::no_globsubst; on main one of a
  scalar's ran under `eval`); ${(z)=x} splits before it lexes, and lexes
  each piece, as unquoted (a newline is no `;` of the key), but for an
  operand's quoted words (`${(z)=u-"${a[@]}"}`).  A (~j) separator
  is still active after `:-word`, an offset, `:^`, `:|`, `:*` or a modifier
  there, so that a (q), (b) or :q leaves it (join_dq's `tokens`;
  `${a[(r)${(~j:|:)b:q}]}`), not after a pattern's operator.  The text of an
  array's or a hash's search is tokens whatever SH_GLOB says
  (Scan::glob_values): `emulate sh; ${a[(r)${(~j:|:)b}]}`, and `x='a|b';
  ${a[(r)$x]}`, which main had wrong.
  What main had wrong there is right too: `h[${${x}}]`, `a[${#${x}}]` under
  SH_WORD_SPLIT, and `${a[(r)${u:-$o}]}` joins $o.  The name in an argument
  of the reserved word typeset isn't: it is a word, whose quotes go (`typeset
  h["a b"]=1` sets the key `a b`).
- A `[@]` or (@) list in the operand of ${=x:-…} in double quotes stays
  several words (dq_split_operand): `"${#${=u:-${b[@]}}}"` is $b's count.
  (main: 1, but in a subscript.)  The blanks at the operand's ends are no
  words of it but Value::ws_start and ws_end (zsh's MULTSUB_WS_AT_START and
  _END), as unquoted: they cut the word, `"${=u:- x }"` being three, and
  don't count, join or get quoted.
  - (z) in double quotes lexes each element of a list kept apart, an
    operand's or `[@]`'s, and each piece that ${=…} split, on its own (zsh's
    bufferwords per element), not the text joined with $IFS's first
    character (round 6's review: `IFS=$'\n'; set -- print RUN; eval
    "${(z)=1+$@}"` ran RUN in the version of round 5, not on main nor in
    zsh).  What main had wrong there is right too: `eval "${(z)@}"` ran RUN,
    `x=$'a\nb'; "${(z)=x}"` was `a ; b` (zsh's `a b`), and `${a[${#${(z)=x}
    }]}` read another element than `a[${#${(z)=x}}]=` set.
  - ${=a} with $IFS empty or unset keeps $a's elements apart from the start
    in double quotes too (zsh's nojoin): `IFS=; "${#${=a:#x}}"` is a count.
  - In a scalar assignment nothing is cut off at the word's ends: `v=${=u:-
    x }` is `x` (main ` x `).  Where the text stays one word otherwise, zsh's
    singsub takes the first word the cut leaves (Scan::singsub, first_word):
    `[[ "${(z)=u:-a }" == a ]]`, `case`, here-strings and here-documents, a
    replacement or a pattern, typeset's value (round 7's review: round 7 put a
    separator there, `a `); `[[ "p${=u:- a }q" = p ]]`, `cat <<< "${=u:- a }"`
    is empty (main had the whole text).  A command line's assignment joins it.
  - With a (P) to come the operand of ${(P)=x:-…} or ${(P)=x:+…} isn't split
    (zsh's PREFORK_SPLIT only `if (!aspar)`, and spbreak is 0 after it):
    `"${(P)=u:-a }"` is `a ` (round 7's review: round 7 split it, `a` and an
    empty word), `"${(P)=u:-a  b}"` keeps both blanks (main one), and unquoted
    `p${(P)=u:- a }q` is one word, `p a q` (main three).  What its expansions
    give still splits (PREFORK_SHWORDSPLIT): `y=' d e '; ${(P)=u:-$y}` is `d e`.
  - Zipped with an empty array, a scalar, or an array the quotes join, is one
    empty word (zsh's empty array after the `isarr` it set, made a scalar):
    `a=(); x=b; cmd=("${x:^a}")` has one element, as on main (round 7's
    review: none since round 3 of this phase), `"${b:^a}"` too (none on main);
    a list kept apart, (A) and ${^…} none.  Its length is 0 (round 8's review:
    round 8 counted the word, `(( ${#b:^a} == 0 ))` false).
  - SH_WORD_SPLIT doesn't keep a :s replacement's `$p` as text in a subscript,
    where it splits nothing: `setopt shwordsplit; h[${b:s/x/$p/}]=1` (main's
    key was `$p`).  An (A) value's one element goes in as it is, the `$p`
    text, as in zsh (main expanded it without the option).
- A subscript's flags are read in one place (SubscriptFlags), for both
  bounds, searches and words: `${s[(e)2,3]}` is an ordinary range.
- Tokens as text: (qqqq) prints a token's byte (token_byte: `${(qqqq)u:
  -a*}` is `$'a\207'`), and so do :A, :P and a (q+) that puts quotes.  Not a
  `-` under :A and :P: zsh spoils the name there (`${${1:-my-dir}:A}` ends
  in `my\233dir`, even where my-dir exists), and jfsh keeps it.
  :s finds no token (`${${u:-a-b}:s/-/x/}` is `a-b`).  What GLOB_SUBST or
  ${~…} made active in a nested value is tokens one level out (value_tokens):
  under GLOB_SUBST `${(q)${a}:u}` and `${${p}:s/b/*/:q}` glob, and a `~`
  or `=cmd` is expanded there: `x='~/a'; ${${~x}:h}`.  Under ${~…} an (e)'s
  own text is active but not what its substitutions give: `x='$y'; y='a*';
  ${(e)~x}` is `a*` (main globbed).
  - A value's backslash and the character after it are text there, which
    quoting always escapes (Field::put_tokens, stays_active).  zsh keeps the
    backslash as a Bnullkeep and leaves the next character bare, so that
    `emulate sh; x='\|touch M'; eval print -r -- ${(q)${(q)x}}` runs `touch`
    there; on purpose not here (round 2's review: the first version ported
    that).  In a pattern it is one to match under SH_GLOB, as on main:
    `emulate sh; p='a\(b'` matches `a\(b`, and `${~p}` without it `a(b`.
    What zsh leaves live with no backslash before it is live here too, where
    main escaped it: `setopt globsubst; x='|cmd'; eval print -r -- ${(q)${x}}`
    runs `cmd`, in zsh and now in jfsh (`${(q)x}`, not nested, never does).
    Under SH_GLOB `(`, `)`, `|` and `<` of a value are text, a (~j)
    separator's too (join_value; round 3's review: `emulate sh; a=(x cmd);
    eval "print -r -- ${(q)${(~j:|:)u:-"${a[@]}"}}"` ran cmd), and so is a
    (~j) separator of an operand in double quotes, where zsh has `no matches
    found`.  What a :s's replacement or an operand wrote stays active there
    (value_tokens), but after a
    backslash: `emulate sh; ${(b)${x:s/M/|/}}`.
  - An (e) beside (q), (b), (D) or :q over an operand or a nested value, where
    the value has active characters or GLOB_SUBST or ${~…} is on, keeps the
    backslashes they wrote (keep_escapes): `setopt globsubst; x='\;b';
    ${(qe)u:-$x}` is `\\\;b` here, `\\;b` in zsh and main, whose `;` an `eval`
    runs; `emulate sh; x='\g*'; eval print -r -- ${(qe)${x}}` is `\g*`.
  - To a glob or a pattern a value's backslash before a character that is
    text is a backslash (Field::as_pattern): `setopt shglob globsubst;
    x='x\|g*'; print $x` finds nothing (main listed `g*`).
  - Of several words under (e), one with a `$(` or a backquote not closed in
    it ends them, as in zsh: `setopt shwordsplit; x='p $(print a b)';
    ${${(e)x}}` is `p`.  (main left the pieces as text, code to an `eval`.)
- A `~` at the start of the pattern of `#`, `%`, `/` and `:#` is expanded:
  `${PWD#~/}`, `${x/#~/H}` (main looked for a `~`).
- ${${(P)…}…} always goes on with the name the inner (P) gives, its operand
  or operators included: `x=a/v; ${${(P):-x}:t}` is `v`, `n=xb; ${${(P)n%b}}`
  $x, `${${(P):-^a}:t}` `bad substitution`.  (Only before a `[` or with (k)
  on main; with an outer (P) still so.)
- (t) of an association without a subscript is its type under KSH_ARRAYS
  (main gave its first value).
- (t) of an unset name is no value: `${(t)nosuch-x}` is `x`, and NO_UNSET
  refuses `${(t)nosuch}` (found by this phase's fuzz).
- xtrace shows an assignment's subscript as written (`a[$i]=3`), and
  typeset's element as a word (`typeset 'a[2]'=3`).  A read-only parameter
  is refused before a scalar assignment's subscript is expanded, in
  `${a[…]::=w}` the second time.
- Probes against zsh, main (f96b7af) and the branch (p20bb/final.sh, one run
  of round 7's binary, jfsh 17d35a1b; round 7's review's fixes are checked by
  the sets under Round 7's review, below, not by all of these): 582,404 lines, 560,991 match, 32,886 of them fixed, 46
  match on main only (54 before round 6's fixes, 36 of those each time, the
  others a temporary name's letters, or the order of a hash); and the injection
  sets, below.  What the 36 are is under Found in 20bb: most are several flags
  deep, not all.
  - New: brief.txt (the list's 23 one-liners) 22; 543 lines by hand
    (q1.txt to q29.txt, i15.txt, rv1f/e1, fl and ty.txt) 490; gen.py's random
    lines, quoted lists and operands of no, one, several and empty words by
    operators and up to three flags, as arguments, in `for`, quoted,
    assigned, in `[[ ]]`, case, `(( ))` and subscripts, under SH_WORD_SPLIT,
    GLOB_SUBST, KSH_ARRAYS, RC_EXPAND_PARAM, `emulate sh` and $IFS changes:
    n1 to n4 (48,000) 47,060, 2,857 fixed, n5 (12,816 with GLOB_SUBST or
    `~`) 12,555, 772 fixed; table2.txt (table2.py: 14 subjects by 56
    operations by 6 values, plain, under GLOB_SUBST and under KSH_ARRAYS,
    each in seven contexts: 13,752) 13,566, 2,894 fixed, none regress;
    emu.txt (emu.py: the other sets under `emulate sh` and `emulate ksh`,
    54,374) 52,450, 4,801 fixed, 6 regress.
  - In subscripts: table2s.txt (table2.py sub, the same grid plain, under
    GLOB_SUBST and under SH_WORD_SPLIT: a key set, added to, read quoted and
    not, searches, an index and a math one; 14,112) 13,959, 9,039 fixed;
    rv1f/nb.txt (nb.py: 46 values and indexes by 41 places a subscript is
    read, `::=`, typeset, read, let, getopts, unset, `[[ -v ]]`, slices,
    ranges, (w) and (n:…:) included, by 6 option sets; 28,560) 27,936, 1,058
    fixed; neither regresses.
  - Round 1's review (rv1, 78,648): 76,305, 4,337 fixed, 20 regress, all in
    s1.txt (values full of `$(…)`, quotes and globs).
  - Round 2's (rv2: h, h2, sh, sh2, adj, m, m2, p, esc, pat, g1 to g3,
    36,730): 31,783, 477 fixed, none regress.  pat.txt is patterns made of
    quoted values, esc.txt escapes in subscripts.
  - Round 3's (rv3/h.py) and sib.txt (rv3/sib.py: 60 places the expansion
    itself makes text active, (~j), (~s), (~l) and (~r), :s, `~`, GLOB_SUBST,
    by 11 quotings, 8 option sets and 7 values, and as patterns), 146,759
    lines: 128,355, 14,825 fixed, 292 regress.  In the 45,000 lines of random
    flags (i1, i2, i2h, i3) only the branch runs a word of the value on 9 and
    globs on 4, in values zsh leaves as active but stops at: a quote or a `|`
    that doesn't parse, or no match.  One more
    globs in sib.txt, `setopt globsubst; x='\g*'; ${(~l:9::|:)u:-$x}`.
  - Round 4's (rv4: grid.txt, values by places by quotings by option sets;
    idiom.txt, (~j) and (j) where scripts use them; is, sibs, real and the
    like), 45,967: 42,160, 3,391 fixed, 10 regress.  Only the branch runs a
    value on none, and globs on 2, of the two kinds above.  On 437 it runs
    one as main does, where zsh stops with `no matches found`: an array's
    (~j) in double quotes (Found in 20bb).
  - Round 5's (rv5: s, s2 and z.txt, searches and keys of a (~j), (z) and
    :s by value and option; hand, q, m, sc, cut, gs, dqs, cl, z2.txt by hand;
    idiom.txt), 44,227: 39,833, 5,342 fixed, 126 regress, in SH_GLOB's
    searches of a scalar, an unmatched `)`, or `${(zq)=x}` (Found in 20bb).
  - rv5/sub.py, expansions in subscripts: (j), (~j), (s), (f), (z), (@), (o),
    (u), (M), (q), (b), (Q), (L), (U) and more, alone or by two, on arrays,
    a hash, scalars, `$@` and a list with an empty element, with none, one
    or two modifiers or operators, plain and nested once, in 13 contexts (the
    searches (r) (R) (i) (I) and (k), keys read, written, `+=` and unset,
    and indexes); sub.py 2 the other places that look at double quotes
    (operands with quotes, `[]`, zips and set operators, (e) (P) (V) (%) (D)
    (g), lengths); under no option, SH_GLOB, GLOB_SUBST, SH_WORD_SPLIT and
    KSH_ARRAYS: 12,092,145 cases, 11,365,241 match, 1,540,859 fixed, 2,313
    match on main only.  Of these, under no option 4 cases of sub.py (`$0`)
    and 158 of sub.py 2, all hash order, a NUL from (#), :s with a `$` and
    (q) (Found in 20bb); the rest an option's: SH_GLOB's searches of a scalar
    and a group with an empty alternative, SH_WORD_SPLIT's (~j) key, and
    KSH_ARRAYS' first element of a hash, which is hash order.
  - The injection sets (inj.py: values with `| > < ; & ( ) $ \`, a backquote,
    a newline and quotes, through (q) (qq) (q-) (q+) (b) (e) (Q) (D) :q :s,
    (~j), (~s), (~l), (~r), :^, offsets, ${=x:-…}, (z)= and `~`, one or
    several deep, then `eval`, in arguments, assignments, arrays and keys,
    with no option, GLOB_SUBST, SH_WORD_SPLIT, KSH_ARRAYS, SH_GLOB, `emulate
    sh` and `emulate ksh`; inj, inj5 to inj7, caret.txt and round 2's inj,
    inj2 to inj4; 249,823 lines, each in a directory of its own, the payload a
    function that logs its arguments): 208,223 match, 29,174 fixed, 2,552
    match on main only: nearly all where zsh runs the value, or has no match
    or a bad glob, and jfsh prints it escaped.  Only the branch runs a value
    on 11, all of the forms round 5 added (the previous binary runs them
    too): a written (~j) separator or GLOB_SUBST makes a `|`, `(` or `=(`
    active in zsh as here, and zsh stops at a pattern, a quote or a parse
    error, `x='\[g]f1'; eval "print -r -- ${(qe)${(~j:|:)a:^a}}"`.  It runs
    another one than zsh and main on 80, and globs on none.
  - 20aa's: table.txt (24,192) 22,015, 1,426 fixed, none regress, 1,920 of
    the rest zsh's `bad substitution` for `${"$o"}`; the nested fuzz
    (113,000) 109,802, 2,197 fixed; rv4 (79,111) 75,822, 1,528 fixed; rv5
    (44,217) 43,659, 927 fixed; fuzz3.txt (1,500) 1,461.
  - Round 7's review's fixes, on round 8's binary (jfsh 7f8a520d): p20bb/r8/
    grid8.py, every case of zips (by subject, flag, `=` and `^`), (P) by
    operand operator and word, and operands' cuts, in 30 places (arguments,
    quoted, assigned, `[[ ]]`, case, here-strings and documents, keys,
    typeset, replacements, `eval`), under no option and four others: 745,240
    lines, 728,428 match (round 7's 689,931), 577 match on main only (round
    7's 17,851), none worse than round 7's, and only the branch runs a value on
    none.  The injection sets: 208,230 match (7 more than round 7), 2,548 on
    main only, the same 11 run by the branch alone and 80 another; rv5's sets
    as round 7; rv6's and rv7's probes (7,801) none worse; r7/grid.py seed 8
    (240,000) 230,428 match, 202 on main only, none run by the branch alone;
    ztst and the real-world corpus as before.  Not rerun on it: the rest of
    final.sh (rv1 to rv4, sub.py, the corpora, n1 to n5 and the like).
  - Round 8's review's fix (a zip's length), on the final binary (jfsh
    01a3ade4): p20bb/r8/grid8z.py, the zips of grid8.py with and without
    ${#…}, in 34 places, lengths in `$(( ))`, `(( ))` and subscripts among
    them: 688,160 lines, 685,318 match (round 7's 683,979, round 8's 682,008),
    5 match on main only, none worse than either but by the order of a
    pipeline's messages, and only the branch runs a value on none.  The
    injection sets 208,224 match, 2,555 on main only (the lines that differ
    from round 8's run differ by the order of messages, or from run to run),
    the same 11 run by the branch alone and 80 another; rv6's and rv7's
    probes as round 8's.
  - Round 6's fixes: p20bb/r7/grid.py, random samples of 36 flags ((z) in most)
    with and without `=`, `^` or `~`, by subjects and operands of every
    operator, 13 arrays, 7 settings of $IFS and 7 option sets, in 29 places
    (arguments, quoted, assigned, `[[ ]]`, keys, indexes, searches, lengths,
    nested, `eval`): the final binary's sample (seed 6) is 359,910 lines,
    345,356 match, 36,763 fixed, 264 match on main only: nearly all (zq) and the
    like, $IFS empty or unset, GLOB_SUBST or RC_EXPAND_PARAM (Found in 20bb).
    Only the branch runs a value on 2 (round 5's version on 76), where the
    `eval` is of unescaped text and zsh has a `bad substitution`.
- ASan + UBSan (p20bb/asan, before round 6's fixes; after them the Expansion,
  Subst and Param tests and 4,039 lines of r7, no report): the suite and
  335,191 probe lines (rv5's and the grid's included), no report but bin_ztcp's (see Testing, below).  Nine tests
  of the suite failed there, the same nine as in round 1's build, six of them
  20aa's too: timed ones, one that waits for a screen, and what main fails.
  So did the six real-world ones, in so slow a build.
- The real-world corpus (label realworld): 6 of 6.  Corpora against main (the
  1017 files of 20aa): none worse, 89 changed, by temporary names, timing,
  the order of stderr and of jobs' lines and the runners' own counts,
  but p20n/zz8.zsh, whose
  nested `$((` main calls too deep and the branch, as zsh, a parse error.
- Timing (best CPU of 11 over 200000 passes, `env -i PATH=/usr/bin:/bin`,
  against main; runs vary by 1-2%): `: $a[1] ${a[-1]}` +1.8%, `: $e x$f "$f"
  ${f:-d}` +2.3%, `: $i` +2.1%, a function call -0.3%, `a[2]=$i` +0.3%, `:
  ${(s:,:)x} ${=x}` +0.8%, `: ${u:-a b}` +1.0%, `: ${x:t} ${x:r}` +2.7%, `:
  ${${(f)x}[1]}` +2.9%, `: ${x[2]} ${x[2,4]} ${x:1:2}` +2.6%, `: "${a[@]}"
  ${"${a[@]}"#x}` +0.1%, `v=${u:-abc}; [[ abc = ${u:-abc} ]]` +4.8% (an
  operand's marks, kept there now), `a[2]=$i; a[$i]=x` +4.2%, `h[$k]=1; :
  $h[$k]` +1.6%.  `${x:-${x:-…}}` nests to 1580 (main 1617), `${a[${a[…]}]}`
  to 1781 (1787), `${(L)${…}}` to 7146 (7252).
- (EmptiedQuotedListsGo, QuotedEmptyElementsStay,
  EmptiedArrayIsAnEmptyScalar, LengthThenFlags, OperandListInDoubleQuotes,
  WordBoundsOfARange, EndOfAScalarMatchesEmpty, OperandIsAPattern,
  AssignmentKeepsTokens, NestedSplitsInAnAssignment, TokensPrintTheirBytes,
  SubscriptsKeepTokens, TokensAreNotSubstituted, NestedNameReadOn,
  TraceShowsTheSubscriptAsWritten, ReadOnlyBeforeTheSubscript,
  AOneElementIsNotPadded, GlobSubstTokensAreLeftByQuoting,
  SubscriptsAreDoubleQuotedText, SubscriptEscapesAtAnyDepth,
  ReplacementInASubscript, QuotedDataIsNeverRun, BackslashInAPatternValue,
  QuotingEscapesWhereZshDoesNot, JoinSeparatorNeverRuns,
  BackslashOfAValueDoesNotGlob, SearchTextIgnoresShGlob,
  LexedKeyIsSplitFirst, JoinSeparatorStaysBeforeQuoting,
  ListInASplitOperand, ReplacementInAKeyIsText, TildeInAPattern, EvalEndsAtACutWord,
  TypesetNameIsAWord,
  EvalUnderTildeKeepsItsResults, SubscriptFlagsOfBothBounds,
  TypeOfAnUnsetNameIsUnset, LexedElementsStayApart,
  ReplacementUnderShWordSplitInAKey, CutsAtTheEndsOfAQuotedOperand,
  EmptyIfsKeepsElementsApart, ZipWithNothing, NameOperandIsNotSplit,
  CutsInOneWord.  Two of ExpansionM13Review's changed:
  Round22EvalOverCutSubstRunsNothing with the operands in double quotes, where
  zsh prints a lone `"`, and Round25EvalOverZOfCutPiecesRunsNothing with the
  words an (e) now ends at a cut one, as zsh prints)

**Phase 20cc — done** (branch `jfsh-m20cc-regressions`): the regressions
20bb left (its Left list's, right on main before 20bb), and what their
neighbourhoods showed.  zsh's Test/ suite as after 20bb: 2055 of 2110
passing, 43 listed, 12 skipping themselves (jfsh's whole suite 2524 tests, 61
of them these, one new in 20bb's, one in 20j's and one in the editor's; one
fails, as on main:
Modules.StrftimeTextMustFitZshsBuffer).  Tests
`ExpansionRegressionsM20cc.*` in `tests/expansion_regressions_m20cc_test.cpp`.
- A nested value split at an $IFS character that isn't blank keeps the empty
  pieces between separators as words (zsh's spacesplit gives them as
  nulstring; nested_value): `setopt shwordsplit; IFS=,; o=(git "" ab);
  v=${${"${o[@]}"##*}:-1}` is `,,`, and `IFS=,; x=a,,b; ${#${=x}}` 3 (main
  2).  With $IFS set and empty a nested array split stays its elements (zsh's
  nojoin), its tokens' words too (put_split_words): `IFS=; n=(g h);
  a=(${=${~n}})` is two, `a=(${${n}})` under SH_WORD_SPLIT too (main one).
  Not a ${(@)^…}'s, which zsh joins (round 4's review: `IFS=; setopt
  shwordsplit; b=(${${(@)^a}})` is one word).
- (P):
  - A (k) or (v) is the named parameter's, not the subscript's (zsh fetches
    the name, then the parameter with them): `${(Pv)h[(i)g*]}` is $git
    (main and 20bb read the value of h's key, an error when it was `a b`).
  - An unset name with a character read on (`b1#`, `b1-`) is no name to
    assign to in an inner (P) too: `${${(P)b1#=ls}}` is `not an
    identifier: b1#`.
  - An inner (P)'s assignment goes to the parameter its value names (zsh's
    idbeg) and gives the outer one its value: `u=r; ${${(P)u::=x}}` sets r
    (20bb assigned u; main set r but read on with `x`), `u='r '` is `not an
    identifier: r `.  Its subject a nested ${…} too: `${${(P)${u}::=x}}`
    (round 1's review; 20bb: `not an identifier: `).
  - In double quotes a list of no words, `${o[@]}` with o empty, is no name
    for (P) but an empty array (zsh's multsub returning 1 clears aspar), not
    joined: `"${${(PA)^${o[@]}:^n}}"` is one empty word (20bb: `parameter
    name reference used with array`), `"${(PA)^${o[@]}:^n}"` none.
- What an operand's (s) or (f) left unsplit, or a quoted value, is text to
  the split of ${=x:-…} or SH_WORD_SPLIT's there, GLOB_SUBST or not (zsh's
  multsub splits the text as written; Scan::seps_written, value_seps_text):
  `setopt globsubst; l=$'k m\nR b'; v=${(j:;:)=u:-${(f)l}}` is `k m;R b`,
  `${=u:-${(f)l}}` two words (main four).
- (A)= with $IFS empty or unset keeps its words apart in double quotes (zsh's
  nojoin), but where the word stays one: `IFS=; a=(x y);
  b=("${(A)=u::=${a[@]}}")` has two elements (main one).
- Under ${^…} an operand of no words in double quotes is one empty word
  after (z) or (P), whose value is a new one: `setopt rcexpandparam; a=();
  b=("${(z)u:-${a[@]}}")` has one element.
- Double quotes beside nothing but (A) or (u) values of one empty element
  make no word (paramsubst takes them off; Scan::dq_lone): `e=;
  a=("${(A)e}")` and `"${(A)e}${(A)e}"` have none, `${#:-"${(A)nosuch}"}`
  is 0; `x"${(A)e}"`, `"${(A)e}x"` and `""${(A)e}` stay words.
- A command line's assignment of double-quoted text an operand's end cuts
  assigns the words as an array (zsh's addvars with more than one node;
  Expander::assign_words): `v="${=u:-a }"` is `(a '')`, `v="x${=u:- a }y"`
  `(x a y)`, `a[2]="${=u:-a }"` a slice, `typeset -A h; h[k]="${(z)=u:-a }"`
  `attempt to set slice of associative array` (main and 20bb joined the
  words).  typeset's values and unquoted cuts stay singsub's first word.
  The scalar of the user's tie refuses it, as zsh's assignaparam, `P=(a b)`
  too (round 1's review; main took it): `typeset -T P p; P="${=u:-a }"` is
  `P: attempt to assign array value to non-array` (refuses_array); a
  read-only one is `read-only variable: P` first (round 2's review).
- (q), (b) and (Q) work before (z) lexes, as zsh's order has them
  (quote_value, unquote_value), a separator's empty word staying empty
  and an operand's tokens unquoted: `x='a (b|c)'; "${(zq)=x}"` is two words
  (20bb six), `${(zq)x}` one (main two), `${(Qz)x}` of `a 'b c'` three.
  Not where a (~j), (~l) or (~r) separator is an operand's text, which zsh's
  (q) leaves as a token (Value::live_sep): there (z) still lexes first, as on
  main (round 4's review: `a=('$x' b); ${(zq)u-${(~j:|:)a}}` was one word
  `\$x\|b`, now main's `\$x \| b`, zsh's `\$x | b`).  Any other pattern
  character is quoted first (round 5's review: `a=('a*' '(b|c)');
  "${(zq)u:-${a[@]}}"` was six words, zsh's and main's two).
  With $IFS unset an assignment keeps (zq)='s split operand apart (nojoin):
  `a=(print RUN); unset IFS; v=${(zq)=x:+${a[@]}}` is `print RUN` (round
  1's review: `print\ RUN`).
- What GLOB_SUBST or ${~…} makes tokens of a value is zsh's shtokenize now
  (Field::put_tokens), after round 5's review; before, a value's backslash
  was marked by two flags with the (e)'s rule on top.  A backslash before one
  of `*?[]()|^#~=<>-!\` is a token (its Bnullkeep, KEPT_BACKSLASH_CHARS) and
  what it quotes text; under SH_GLOB not before `(`, `)`, `|` or `<`, where it
  is text; a `>` is a token, a `<` of a numeric glob only.
  - The backslash quotings, (q), (b), (D) and :q, leave the tokens bare
    however often the value is quoted (quote_value, Value::bare_tokens); (qq),
    (qqq) and (q-) too, inside their quotes; (q+) and (qqqq) write their
    bytes, as zsh's do.  (U), (o), (@), (j), (l), a subscript and a :s keep
    them.  `#`, `%`, `/`, (e), (V), (%), (z) and (Q) work on plain text, so
    they are text after those.  A backslash is told a token from text where
    the value is made (Field::settle), not after a join or a cut, which may
    put another character after it.
  - An (e) takes one backslash of each two, and that before a `$` or a
    backquote, but none of a pair where GLOB_SUBST or ${~…} makes its own
    level's value tokens, unquoted (keep_escapes; not an operand under
    GLOB_SUBST alone, zsh's globsubst = 0 there): zsh tokenizes the text
    again there.  The subject itself too: `x='a\b'; ${(qe)~x}` is `a\\b`.  Past
    the first `$` it unescaped the token backslashes are text (zsh's
    remnulargs; Field::escaped_dollar).
  - So round 5's findings are zsh's: `emulate sh; x='a\|touch R'; eval print
    -r -- ${(e)${(qe)${x}}}` prints `a\|touch R` (that build and 20bb ran
    touch; SH_GLOB's `|` is no token, so its backslash is a plain one), and
    `x='a\&>R'; eval print -r -- ${(qe)${(qe)${~x}}}` `a\&>R` (that build and
    main wrote R).  And `x='a\>M'; eval print -r -- ${(qe)${~x}}` prints
    zsh's `a>M` (20bb `a\>M`, main writes M).
  - It also runs what zsh runs where main, 20bb and the earlier rounds print
    text: `x='a>R'; eval print -r -- ${(qe)${~x}}` writes R, as in zsh, whose
    (q) leaves the `>` bare; likewise
    `x='a\>R'; ${(qe)${${(qe)${~x}}#a}}`.
  - Kept, not as zsh: where the quoted value goes into the word itself, with
    no (e) or the like after the quoting, a bare `>`, or a character that is
    syntax to an `eval` (a blank, `;&|<>(){}$`, a quote or backquote) and that
    a token backslash leaves without one of its own, gets a backslash
    (escape_bare), as `eval` of a quoted value should run nothing of it:
    `x='a>R'; eval print -r -- ${(q)${~x}}` prints `a>R`, where zsh writes R,
    and `${(q)${~x}}` of `a\>b` is `a\\\>b`, zsh's `a\\>b`.  ${(q-)…} and
    ${(q+)…} of `a>b` are `a\>b`, zsh's `a>b` (main and 20bb `'a>b'`).
    Round 7's review: that backslash is no part of the pattern the word is
    (Field::added, unescaped), nor of `no matches found`, and `*?[]#^` get
    none, so a glob takes what zsh's does: `emulate sh; x='[\]a]*'; rm -f --
    ${(q)${x}}`, or through `v=${(q)${x}}`, removed `abc` and `]q` since 20bb.
    So did ${(q)${~x}} of `[!a]*` the files it is to leave, its `!` read as a
    member of the set: that `!` is a token now (is_token), and one an operand
    writes, `${u:-[!a]*}`, zsh's text (main negated there).
  - (q), (D), :q and (q-) quote a `~` anywhere under EXTENDED_GLOB, as
    zsh's do (main left it bare; `x='\~*'; print -r -- ${(q)${~x}}` would
    take `~z`), but not one that is a token: a modifier or an offset leaves an
    operand's or nested value's `~` and `=` tokens, as zsh's (drop_tokens),
    so `x='a*~a1'; ${${~x}:s/a/a/}` globs, and `${${~x}:q}` of `a~b` is `a~b`.
  - Where such a value lands in a word or a pattern (round 6's review;
    Field::quote_pairs, put_word), its token backslash quotes the character
    after it and any other backslash is a character, one at its end too but in
    a subscript's search, whose text zsh tokenizes again (round 7's review:
    `a=('C:*' 'C:\x'); d='C:\'; ${a[(r)$d*]}` is `C:*`):
    `emulate sh; p='foo\*'; x='foo*bar'; ${x#${pat:-$p}}` is `bar` and `rm -f
    -- ${1:-$p}` of `g\**` takes `g*1`, however deep the ${u:-…} (round 5's
    build took `g\*2`); `x='C:\\dir'; case $x in ${(q)${x}})` matches, with
    (b) and :q too (round 5's build didn't).  So `x='g\1'; [[ g1 = ${~x} ]]`
    is false and `x='a\b*'; print ${~x}` finds `a\bz`, not `abz`, as in zsh
    (main and all the builds before took `abz`).  In a `[…]` the token
    backslash is a member too (as_pattern): `x='[\]a]*'` matches `\b`.
  - In a pattern (${x#…}, :#, case, [[ ]]) nothing is escape_bare()d, as no
    `eval` reads it (Scan::in_pattern): `x='a\$H'; [[ $x ==
    ${~${(b)${x}}} ]]`.
  - A separator is found where its characters are tokens as the value's are
    (zsh's sepsplit compares bytes; find_sep, sep_token), in place of two
    rules for some characters: `${(~s:*:)${~x}}` splits at a pattern `*`,
    `${(s:*:)${~x}}` at none, and under SH_GLOB `${(~s:|:)x}` at the value's
    `|`, so that `emulate sh; x='\\|touch M'; eval print -r --
    ${(qe)${(~s:|:)x}}` prints `\ touch M` (round 5's build ran touch).
  - GLOB_ASSIGN's `no matches found` shows the pattern as written, and a
    character the token backslash quotes makes no word a pattern
    (has_unlit_glob): `v=p; v+=${u:-$~x}` of `b\*` is `pb\*`.
  - A bad operand pattern is shown as written (round 7's review): `setopt
    globsubst; x='a\-b'; ${t:#(${x:+$x}#}` is `bad pattern: (a\-b#`.
  - Of an operand to be split only a `-` it wrote itself is text to a (~s)
    separator, not a value's (writes_dash; round 7's review): `setopt
    globsubst; y='&-&'; ${(~s:-:)=u-$y}` is two words.
  - An (e) of a value with a `$(`, `$[` or backquote not closed in it is empty
    and runs nothing (unclosed_substitution; zsh's subst_parse_str fails):
    `x='a` z'; v=${(e)x}` ran z on main too.
- Found by round 7's review, on main too:
  - An unclosed KSH_GLOB group is a bad pattern (zsh's patcompswitch): `setopt
    kshglob; ${x##*(a}` never returned, as the parser's `*` never took the
    character.  Under SH_GLOB the `(` is text, and so is one written in the
    pattern of ${x%…}, ${x#…}, ${x/…} or ${x:#…} (`emulate ksh; x=foo.c;
    ${x%@(.c|.h)}` is `foo.c`, where main took the `.c` off); one in a default
    by round 9's rule, below.
  - A failed glob of an external command's words fails the command, with 1,
    and the list goes on (zsh globs them in the child it forks): `rm zz*;
    print next`; `rm zz* || …`, a loop, a function and ERR_EXIT see that
    status.  A builtin's or a function's ends the list as before, and so does
    a glob that is to name the command (`zz* a`) or `exec`'s
    (expand_command's fail_glob, by fork_kind).
  - A split's empty pieces stay until the word is made, so that one at its end
    keeps what follows apart: `x='a,'; ${(s:,:)x}y` is `a` and `y`, `x=',a';
    x${(s:,:)x}y` `x` and `ay`; (o), (l) and the like have them too.  Not a
    nested ${…}'s, whose list is made there (Scan::in_nested).
  - The pieces of a split operand take their marks from where each was cut,
    not from the first place their text is found, which an empty piece put
    out (split_marks_to_words): `rm -f -- q${(~s:*:)x:+*\*}[ab]*` globbed the
    quoted `*`.
  - Under EXTENDED_GLOB a `~` that starts a pattern, or a component of one,
    excludes from an empty pattern, which no file has (parse_seq, glob()'s
    exclusion): `~*` took a file `~b`, and `d/~b*` was `d/`, so that `rm -rf
    d/~b*` removed d.
  - :Q drops a last backslash and leaves a text whose quote is never closed,
    as (Q) (unquote_text).
- Found by round 8's review:
  - The search for a written `-` (writes_dash, round 7's) never returned on a
    `${…` that find_close() can't close, as `{}` in a default's default makes
    it: `emulate sh; echo "${a:-${b:-{}}}"` is `{}`.  The phase's other scan
    loops all go on; 120,000 lines of unclosed delimiters (r9/genu.py,
    genv.py) have none that hangs or dies of a signal.
  - Answering `n` to the `rm *` query ends the line again, lists, loops and
    functions with it (fail(), not fail_glob()).
  - Under SH_GLOB a `(`, `)` or `|` written in a default inside another's
    pattern is text, at any depth, which 20bb broke: `emulate sh; x='k|v';
    "${x%%${SEP:-|}*}"` is `k`.
  - The `!` of a KSH_GLOB `!(…)` an operand writes is active (but not after a
    `[`): `setopt kshglob; set -- ${1:-x.!(o)}`; where the group is text
    (round 9's rule, below) it is too.
  - A file glob's exclusions are split off only at a `~` outside groups and
    brackets, unquoted and with something but `~`, `|` or `)` after it (zsh's
    patcompswitch; next_exclusion): `*~*\~` and `*~(*~)` leave `a~` out,
    `*~\~b` a file `~b`, and `*~*~` takes all but `a~`.
  - After a failed glob of an external command's words `$_` is the last of
    them expanded, not as written nor globbed (Expander::last_word).
  - Under CSH_NULL_GLOB each word before the command is globbed on its own,
    as zsh's: `zz* print a` prints `a`; `no match` is for the words after it,
    or when there is none, but not when there are only redirections.
  - A `<`, `>` or `!` an operand to be split writes separates where $IFS has
    it, unquoted and outside parentheses, as zsh's multsub does and as before
    round 6 (`<`, `>`) and round 8 (`!`), which made them text (keeps_tokens):
    `emulate sh; IFS='<'; for i in ${u:-a<b}` runs for `a` and `b`.
- Found by round 9's review (its probes had been one-liners, `emulate sh; …`,
  which hid it): whether a `(`, `)` or `|` written in a `${…}` is text is
  settled where zsh's lexer reads it (gettokstr: `(sub || in_brace_param) &&
  isset(SHGLOB)`), by SH_GLOB as the command is parsed, not as it runs.  A
  CompiledProgram keeps the option (sh_glob; function bodies the program's
  they are in), Executor::exec makes the running one's
  ExecContext::prog_sh_glob, and Scan::scan has one test of it (sh_text) for
  every operand, which replaces text_groups:
  - In a script, after a line `emulate sh` (`--emulate sh`, as `sh`, in
    `emulate sh -c`, a sourced or autoloaded file, an `eval`): `case a in
    ${s:-a|b})` and `[[ a == ${s:-a|b} ]]` don't match (20bb broke that), and
    after `emulate ksh` `rm -f ${1:-!(ab)}` removes nothing, where main and
    round 9's build removed all but `ab`.  In one command with it
    (`emulate ksh; rm -f ${1:-!(ab)}`), or a function parsed before it or
    with `emulate -L sh` in it, they are patterns, in `case` where main was
    wrong too.
  - A `$(…)`, a backquote's and a `<(…)`'s text is parsed when it runs, a
    trap's when it is set, `functions -c`'s copy is as its original.
  - The pattern of ${x#…}, ${x%…}, ${x/…} and ${x:#…}, and the defaults in it,
    is lexed again as it is expanded (parse_subst_string), so there SH_GLOB
    counts as it is then (Scan::operand_pattern).
  - A word the line editor expands is read then (zle.cpp).
- Found by round 10's review: a search's pattern took the first `]` as the
  end of a bracket expression, a `[:class:]`'s too, so that the `)` of
  `[[:space:])]` closed nothing and the pattern matched nothing (since round
  5): `s='foo) bar'; p='[[:space:])]'; s[1,(i)$p]=''` emptied s.  Searches
  now ask the pattern parser (pattern::bracket_end, in the public
  jfsh/glob/pattern_syntax.h).  The phase's other scan of brackets,
  Field::as_pattern(), took a quoted `:]` as the end of a `[:`: `${x:#[[:)]
  "[[:space:])]"}` was a bad pattern; now zsh's rule (its first `:`, before an
  unquoted `]`).
- Found by round 11's review: an assignment took a search that ends a
  scalar's range for one that starts it, so that since round 5 an alternative
  or exclusion at its pattern's top level had to match to the value's end:
  `s='usr/lib:bin'; p='/|:'; s[1,(i)$p]=''` left `bin`, not `lib:bin`.  As
  zsh's getarg with a2 it ends where the first (R, I, K: the last) start of
  the value does that `*pattern` matches; reads and assignments share
  subscript_search_end().  So also, where main was wrong: `s='xfoobar';
  s[1,(i)foo]=Q` is `Qbar` (main `Qoobar`), `${s[1,(ie)?]}` looks for a `?`,
  SH_GLOB counts in a read, and under KSH_ARRAYS an assignment's second
  bound that finds nothing ends the range at 0, scalar or array:
  `s[0,(R)z]=X` puts X in front (main took the first character off).  The ends are found in one run
  (CompiledPattern::prefix_ends).  An assignment's (w) search has no `*`
  after its pattern again.  A search's `[` that nothing closes is no longer
  read to the end each time (BracketEnds): 8,000 of them took 0.19 s.
- Found by round 12: a scalar's range from 0 that ends before the first
  character was unset since 20bb, whose scalar_end() gave its end counted from
  the start, 0, the one that makes `[0,0]` unset: `setopt nounset; s=x;
  "${s[0,-2]}"` ended the script, `s=; ${s[0,-1]-u}` was `u`.  Set and empty
  again, as in zsh and on main.  And KSH_ZERO_SUBSCRIPT takes an end of 0 for
  1 only where the start is 0, a failed search's too (zsh's getindex), as
  main did after a (w).
- Searches:
  - A scalar's pattern is the text with `*` after it, matching the whole
    rest (zsh's getarg; search_pattern()'s SearchPattern::whole, where there
    is an alternative or exclusion at the top level, else a match of the
    start as before):
    `s='a foo x'; ${s[(i)foo|x]}` is 7 (main and 20bb 3), `emulate sh;
    p='foo|x'; ${s[(i)$p]}` 6 (main 7, 20bb 2); assignments `s[(i)$p]=Q` too.
  - A pattern with a `)` that closes nothing matches nothing (zsh's
    patcompile fails; unclosed_paren): `a=(x ')x'); p='x|)x'; ${a[(I)$p]}` is
    0 (20bb 2, and 1 under `emulate sh` where main had 0).  Under SH_GLOB a
    `(` or `<` is a character, a `)` one too but where an alternative starts
    (zsh's patcompile has no groups then; sh_glob_pattern): `setopt shglob;
    p='foo|x|'; ${a[(r)($p)]}` finds nothing, `$(RUN M)` matches itself.
  - In a subscript a (~j) separator stays active after a :s whose
    replacement has a `$` (has_active_subst made the word all text): `a=(xa
    y); b=(xa y); ${a[(r)${(~j:|:q)b:s/x/$p/}]}` finds `y`, as zsh and main.
- Of the regressions in 20bb's list, `${#${(A)=u::=$l}}` could not be made
  to count characters in any form tried (only with $IFS empty in double
  quotes, where main is wrong too); the :Q one-blank and the `"` in an index
  were main's by accident (Left, below).
- Round 1's review: SubscriptSearch's members reordered (40 bytes to 32) and
  set by designated initialisers; one search_pattern() (SearchPattern: the
  text, `none`, `whole`) for ${…} and the executor's element assignments,
  with SH_GLOB's rule, the unclosed `)` and a scalar's `*`;
  indirect_name_end() for indirect() and an inner (P)'s assignment.
- Probes against zsh, main (f96b7af, main-jfsh) and 20bb (01a3ade4,
  jfsh-20bb), after round 2's review, on the final build (jfsh be24b519),
  harness in p20cc/ (pr.py, g/, inj/, the reviews' rv1/ and rv2/):
  p20bb/r8/grid8.py, half of it (parts 0 to 3 of 8, 372,620 lines): 368,854
  match (20bb 363,932), 4,922 fixed, none worse, 11 on main only, the branch
  runs a value on none (round 1's whole run: 738,195 of 745,240, 20bb 728,429,
  none worse, 15 on main only); grid8z.py in round 1 (688,160): 685,900 (20bb
  685,320), none worse, 4 on main only; r7/grid.py seed 8, 240,000: 234,335
  match (20bb 230,428), 64 on main only (20bb 202), none run by the branch
  alone, 6 worse than 20bb: five a (zq) of a (~j) separator in double quotes,
  one `${(A)=~u:-${(s:b:)l} pp}` (Found in 20cc); rv5's sets (44,227, round 1)
  40,678 (20bb 39,833), none worse, 9 on main only; rv6's 339 and rv7's 7,801
  (round 1) none worse; the reviews' rv1/c*.txt (511) 464 match, rv2's t*.txt
  and c_all.txt (804) 649, k1.txt (2,340) 1,930, none worse but by the order
  of two messages, k1's 80 on main only the extra backslash under GLOB_SUBST
  (Found in 20cc); the keep_escapes matrix (954 lines: values with `\`, `;`, a
  blank, `*`, `|`, `>`, `<`, `&` by forms, quoting and options) none worse,
  279 fixed. The injection sets (249,823): 209,061 match (20bb 208,224), 1,901
  on main only (20bb 2,555), 6 run by the branch alone (all six run by 20bb
  too; 20bb's 11), 29 run another (20bb 80), globs on none; round 2's
  redirection set (inj/redir.txt, 31,854: values with `\<`, `\>`, `\<>`,
  `\>>`, `\&` and `\ \>`) 21,819 match, none run by the branch alone, one
  another than 20bb (the key above, as on main), globs on none; of the lines
  that differ from zsh none is worse than 20bb but by the order of messages,
  PIDs or a temporary name. The p20cc/t*.txt generators (about 5,800 lines,
  round 1) none worse. ztst and the real-world corpus (6 of 6) as before. Of
  the 20bb probe totals' lines right on main only: grid8's 577 are now 15
  (unquoted (@) cuts in an assignment, a (PA) assignment's name), grid8z's 4
  the KSH_ARRAYS (P) zip, r7's 64 (A)= lengths with a cut, RC_EXPAND_PARAM's
  (e) of a quoted list, (z) of `(b|c)` and the like, the fuzz lines
  (p20bb/regs_*.txt) the :Q blanks, deep (P) over `//` or (s) and a temporary
  name's letters (Found in 20cc).
  Round 3's review, on the final build (jfsh 579ad235): the reviews'
  rv3/p1.txt to p4.txt with r4 and r5 (5,703 lines, files made counted): none
  writes a file where zsh and 20bb don't but `setopt shwordsplit; x='a\;touch
  R'; ${(qe)${(q)~x}}` (main too, Found in 20cc), none worse than 20bb but 8
  of p2 that print text where zsh, main and 20bb run (`${(e)${(qe)${~x}}}` of
  `a\\\>R`); rv2's t*.txt and c_all.txt (804) 649 match, k1.txt (2,340) 1,930,
  none worse; the keep_escapes matrix (954) none worse. The injection sets on
  zsh, main, 20bb and the build (inj/injx.py): 209,011 match (20bb 208,154),
  1,903 on main only; the build runs a value where zsh and 20bb run nothing on
  none; where main runs nothing on 1,975, zsh runs on 1,969 of them, the other
  6 the 20bb lines run by the branch alone (above), which 20bb runs too. The
  redirection set (31,854): 21,820 match (20bb 21,267); the build runs where
  zsh and 20bb don't on 12, all run by main too (the separators in double
  quotes, Found in 20cc); where main doesn't on 33, all run by zsh.  (Round
  4's review found that build's clear at `#`, `%` and `/`: rv4/g2 had 119
  lines writing a file where zsh and 20bb don't, which these sets missed.)
  Round 4's review, on the final build (jfsh 487cd3b3; the reviews' grids ran
  on aa71fe59, which differs only in what (z) quotes in double quotes, a form
  no line of them has): rv4/g1.txt (16,416 lines, files made counted) 8,375
  match; the build writes a file where zsh and 20bb write none on 5, all
  written by main (Found in 20cc: (Qe) or a second (e) over two backslash
  quotings), and where main writes none on 135, zsh on 93 of them, 20bb on all
  (the GLOB_SUBST extra backslash, Found in 20cc); 250 lines worse than 20bb,
  none by writing a file zsh doesn't; g2.txt (17,388) 9,290 match, where zsh
  and 20bb write none 12, all written by main (10 the (Qe) over :s and :q, 2 a
  (o) under SH_WORD_SPLIT where zsh runs touch and fails), where main writes
  none 86 (zsh 8, 20bb all), none worse than 20bb; g3.txt (1,880) 1,065 match,
  none writing a file where zsh and 20bb don't, where main doesn't 11 (zsh and
  20bb all), 56 worse than 20bb, all text where zsh runs or an order of
  messages; rv3/p2.txt (2,400) 1,194 match, one writes where zsh and 20bb
  don't (`setopt shwordsplit; x='a\;touch R'; ${(qe)${(q)~x}}`, main too), 6
  where main doesn't (zsh and 20bb all), 8 worse than 20bb, none by writing;
  p4.txt (1,280) 712 match, none worse than 20bb, 2 where main doesn't (zsh
  and 20bb). The injection sets (249,823): 208,988 match (20bb 208,150), 1,911
  on main only; the build runs where zsh and 20bb run nothing on none, where
  main runs nothing on 1,975 (zsh 1,969, the other 6 the 20bb lines above,
  which 20bb runs). The redirection set (31,854): 21,813 match (20bb 21,267);
  where zsh and 20bb run nothing 12, all run by main (Found in 20cc), where
  main runs nothing 33, all run by zsh. r7/grid.py seed 41 (239,940): 234,164
  match, 42 on main only, none worse than 20bb (round 4's review: 2 lines of
  ${(@)^…} with $IFS empty, now joined), none run by the branch alone.
  Round 5's review found lines acting where zsh and 20bb print text
  (rv5/nz_text.txt, 218; its build, jfsh 6ee7b68e, and the final one match
  zsh on all of them, round 4's on none).  Round 6's review found that build
  wrong where such a value lands in a pattern, a glob or a (~s) split
  (rv6/in/, `rm` taking another file and `eval` running a value).
  Round 7's review found the build after it (4fa904c1) quadratic in splitting
  a long value, wrong in searches for a value ending in a backslash, and its
  added backslash (20bb's too) making a glob take other files.
  After that, on the final build (jfsh 6f154f6f; p20cc/r8/cmp.py, files made
  and commands tried counted; the sets of r8/chunks, 856,913 lines), matches
  of the final build, round 7's (4fa904c1), 20bb and main: rv7's gen.py and
  gen2.py (40,000) 38,086, 37,591, 36,401 and 35,615; rv5's g5 (55,720)
  55,689, 55,690, 27,547 and 31,970, g6 (16,632) 16,622, 16,622, 2,537 and
  6,042, gz (10,920) 10,511, 10,511, 6,940 and 6,890; rv4's g1 to g3 (35,684)
  35,522, 35,522, 17,382 and 20,706; the redirection set (31,854) 25,736,
  25,405, 21,249 and 20,621; the injection sets (249,823) 225,438, 219,339,
  208,547 and 182,220; rv6's fz1 (60,000) 59,106, 58,956, 57,712 and 56,718,
  pt (40,000) 39,433, 39,296, 38,955 and 38,450; the values landing in
  patterns, globs and assignments (49,476) 49,320, 48,466, 45,401 and 43,961;
  rv7's s5 (40,000) 38,481, 38,092, 37,614 and 37,490.  Two parts in forty of
  grid8 (37,262) 36,808, none worse than 20bb; the real-world corpus as zsh.
  25 lines are worse than round 7's build: 19 differ by a PID, a directory's
  name or a background job's order, four are the (q) of an operand's quotes
  below, one a (D)'s `~` under (l), one a bad pattern's message.  126 act
  where zsh and 20bb don't, all as round 7's build: 55 an (AA) and 42 a trace
  read back (Found in 20cc), 12 where zsh crashes on a (q+), 15 where it stops
  at a `||` or `|` jfsh has as text, two a backquote in a :s.  grid8's rest,
  grid8z and r7/grid.py were not rerun on this build.
  Round 8's review found that build (6f154f6f) looping for ever on a `{}` in a
  default's default, going on after a refused `rm *`, and the rest above.
  After that, on the last build but one (jfsh 5f033996; p20cc/r9/cmp.py), the same
  856,913 lines: 808,671 match (round 8's build 808,591, round 7's 784,537,
  20bb 670,304, main 646,989).  5 are worse than round 8's build, four by the
  order of a background job's output, one by a directory's name; 319 worse
  than main, all but those as round 8's build; none acts that it didn't, 126
  where zsh and 20bb don't, as above.  Round 8's review's sets (rv8/in,
  r9/c9.py; 99,442 lines) 93,881 (round 8's 93,593, round 7's 91,436, 20bb
  85,007, main 81,380): 78 worse than main, 67 of them the trace of a (q)
  (Found in 20cc), two a `<` or `!` in $IFS (fixed since), one of `w`'s
  clock and 8 deep ones; one worse than round 8's build, that clock, and one
  that never returns, `until /bin/echo zz(; do …` (Found in 20cc).  The
  real-world corpus as zsh (6 of 6); grid8, grid8z and r7/grid.py were not
  rerun on this build.
  Round 9's review's build (jfsh a6f8ad29) differs from it only in the `<`, `>` and `!`
  of an operand in $IFS (above). Rerun on it, and compared line by line with
  the one before (p20cc/r9/cmpx.py, c9.py): the sets of r8/chunks on
  splitting, redirections, eval and injection (rv7's gen.py and gen2.py, r7's
  seps and land.txt, r8's land, the redirection and injection sets, g1, g2 and
  g5; 512,780 lines) 478,345 match (478,349 before), 5 worse, all the order of
  a background job's output, none newly acting; round 8's review's sets as
  before, set by set. 26,000 new lines of operands with `<`, `>`, `!`, `|`,
  `&`, `;`, `-` and `:` in $IFS (r9/geni.py): 21,801 match (the build before
  20,344, 20bb 21,144, main 20,329). 31 are worse than the build before, 8 of
  them the order of a background job's output; the others print what 20bb or
  main prints, and all but one (a numeric glob in the operand) do so with an
  ordinary separator in the character's place too (differences main or 20bb
  has, which the unsplit word hid). 37 act where it and zsh didn't, all but 4
  as main or 20bb, those 4 where zsh stops at a syntax error. Not rerun on it:
  r8/chunks' other sets and the real-world corpus.
  Round 10's review's build (jfsh 1dd5c564, round 9's SH_GLOB rule): every
  set of r8/chunks (856,913 lines) 808,668 match; 4 are worse than the build before,
  all its harness's directory names or a background job's order, none newly
  acting. Round 8's and round 9's reviews' sets (rv8/in, rv9/in but its
  unclosed ones) and r9/geni.py's 26,000: worse than the build before only by
  PIDs, directory names or a background job's order; rv9/in/lex.txt (384
  lines, two-line scripts too) all match, where 50 were worse than main. What
  no round had run, the sets' lines as script files with their `emulate sh`,
  `emulate ksh` or `setopt shglob` on a line of its own (p20cc/r10/xform.py,
  c10.py -m s; 47,839 lines, a spread sample of some 226,000): 44,189 match
  (the build before 43,544, round 8's 42,993, 20bb 36,575, main 35,889). 5 are
  worse than the build before: a PID, a clock, two of a background job's
  order, and `[[ -n ${${(qs:|:)=~u:-|}:Q} ]]` after `emulate sh`, now as with
  any other separator (Found in 20cc). 54 are worse than main, 47 of them as
  the build before. 6 act where it and zsh didn't: a group's text splits at a
  `|` in $IFS now, or stays code to an `eval` (4 with a (s) or ${^…} that zsh
  reads otherwise or refuses). The real-world corpus as zsh (6 of 6). Not run
  on it: the unclosed-delimiter fuzz, grid8, grid8z and r7/grid.py.
  Round 11's review's build (jfsh 045f20a4, the bracket expressions of
  searches).  Round 10's review's search fuzz (rv10/gens.py, 6,000 scripts) 5,330 match (the
  build before 5,246, 20bb 5,301, main 5,253), none worse than any of them.
  p20cc/r11/gen2.py's: 9,000 searches with every flag, read and assigned, on
  scalars, arrays and associations, and 5,000 more as sh, as ksh and on
  stdin: of these 24,000 runs 14 are worse than main alone (k and K, which
  main never found, a search with (w) as a second bound, a `)` under
  SH_GLOB), 5 worse than 20bb (4 a `[[:nope:])]`, in Found in 20cc, 1 a
  search ending an assignment's range, fixed since), and 3 worse than the
  build before, which had matched nothing.  18,000 bracket expressions in
  ${x#…} and the like, `case`, `[[ ]]`, defaults and globs, and 3,000 in each
  of those three ways: none worse than any of them.  Reruns, line by line against the build before:
  rv8/in (103,050 lines) 97,279 match, rv9/in and r9/geni.py's 63,584,
  55,702, r10/x1.txt's 24,100 as script files 22,142, and the 58 sets of
  r8/chunks that search in a subscript or have a `[:class:]` (420,839
  lines) 406,906; worse only by a PID, a background job's order or a
  directory's name, none newly acting.  Not rerun on it: r8/chunks' 44 other
  sets, the rest of the script files, the real-world corpus and the timing.
  The last build (jfsh 890c1abf, the ends of a scalar's range). New subscript
  fuzzes, each reading, assigning X, '' and += to the same subscript and
  unsetting it: p20cc/r12/genn.py 8,000 scripts, 5,500 match (the build before
  4,743, 20bb 4,703, main 4,415), none worse than any of them; r12/gen12.py,
  with (w) too, 8,000, 5,135 (4,436, 4,415, 4,177), 3 worse than the build
  before, 1 than main, none than 20bb; as sh, ksh and on stdin 3,000 each,
  none worse. What still differs is mostly unset, (w), and scripts zsh doesn't
  parse. Rounds 10's and 11's reviews' sets and generators on new seeds
  (60,445 scripts, 3,000 of them as sh, ksh and on stdin too): 5 worse than
  the build before, 6 than 20bb, 12 than main, nearly all a (w) or (f) search,
  a class that isn't one, a malformed bracket expression, or (k) and (K),
  which main never found. Second bounds with a (#i) and the like, 12,000 read
  and assigned: 11,986 match. p20cc/r12/grid.py: single subscripts and ranges
  from -5 to 5, searches and words among them, of scalars, arrays, unset names
  and an association's elements, in 11 forms (`-`, `:-`, `+`, `:+`, `${+…}`,
  `${#…}`, under NO_UNSET, `=`, `:=`, `?`), quoted and not, in 5 modes:
  391,522 of 397,320 match (the build before 390,184, 20bb 389,713, main
  377,583), none worse than any of them. Reruns: rv8/in 97,284 of 103,050
  match, rv9/in and r9/geni.py's 55,696 of 63,584, the 56 sets of r8/chunks
  with a range, a default or NO_UNSET on a subscript 464,393 of 498,113; worse
  than the build before only by a background job's output racing the shell's
  end, none newly acting in rv8 and rv9. Not rerun: r10/x1.txt, the other sets
  of r8/chunks, the rest of the script files and the real-world corpus.
- Timing (best of 5, CPU, against main's and 20bb's binaries): the bench.sh
  set is 3 to 11% above main and 3 to 8% above 20bb, `: $i` 5% (round 7's
  build about 1%), and within 2% of round 8's build.  By round 8's review's profile the cause is not the
  larger Field but Field::has_unlit_glob() and the vec<Field> destructor, which
  the compiler no longer inlines in subst.cpp.  Round 10's review's build is
  5 to 10% above main, 3 to 9% above 20bb and within 1% of round 9's review's;
  the last one 4 to 10%, 3 to 9% and within 1.3% of that.  A search that ends
  a range of 10,000 characters takes as long as main's or less, read or
  assigned (`[[:punct:]]` read 0.01 s, main 0.60), but for an assignment with
  (#a1), which takes zsh's 2.1 s, as main's reads do.  `${${u:-$a}:t}` of 3,000
  elements -4 to +6% (round 7's build +12 to 16%), `${u:-$x}` of a 2,000
  character value -27%, but `${${u:-$x}%b}` of it +24%, as since round 5.
  Splitting takes linear time: `${(f)u:-$x}` of p20cc/r8/quad.zsh 0.03 s,
  20bb's too, where round 7's build took 1.0.
- (NonBlankSeparatorsLeaveWords, EmptyIfsKeepsNestedElementsApart,
  IndirectKeysAndValuesAreTheNamed, UnsetNameReadOnIsNoName,
  InnerIndirectAssignsTheNamedParameter, SplitOperandPiecesStayText,
  EmptyIfsArrayAssignmentStaysApart, LexedOrIndirectEmptyOperandIsAWord,
  EmptyListIsNoNameForIndirect, LoneEmptyElementIsNoWord,
  EvalKeepsEscapesOnlyWhereTheyCount, ZLexesWhatIsQuoted,
  ScalarSearchMatchesTheRest, UnclosedParenMatchesNothing,
  ShGlobSearchHasNoGroups, JoinSeparatorAfterACodeReplacement,
  CutQuotedValueAssignsAnArray, EvalAfterAnEvalUnderGlobSubst,
  QuotedTokensAreZshs, QuotedTokensThroughOtherLevels,
  GlobSubstEvalTakesNoBackslash, ZLexesAQuotedOperand,
  ZLexesActiveSeparatorsFirst, SplitsAndEvalsOfRoundFour,
  QuotesAroundTokensAsZshs, BareTokensAreEscapedInTheWord,
  JoinedWordsKeepTheirBackslashes, BackslashAtAWordsEndIsText,
  BackslashAfterAnEscapedDollarIsText, LandedOperandBackslashQuotes,
  LandedOperandBackslashGlobs, QuotedValueMatchesItself,
  TokenSeparatorsAsZshs, SeparatorsMatchTokensOnly,
  GlobAssignNamesThePattern, TokenBackslashIsASetsMember,
  UnclosedSubstitutionFailsTheE, SplittingALongValueIsLinear,
  SearchPatternEndsInABackslash, BadPatternIsShownAsWritten,
  EscapedTokensGlobAsZshs, UnclosedKshGroups, DashOfAValueSeparates,
  SplitsEmptyEndsKeepTheWordsApart, SplitPiecesKeepTheirQuoting,
  ModifiersKeepAnExclusionsTilde, LeadingTildeExcludesFromNothing,
  ExternalCommandsGlobError, NestedDefaultNeverClosed,
  NestedDefaultOfAPatternIsText, DefaultKeepsAKshNegation,
  ExclusionsSplitAsZshs, LastWordAfterAFailedGlob, CshNullGlobBeforeTheCommand,
  RedirectionCharactersOfIfsSplitAnOperand,
  DefaultsGroupsAreTextWhereShGlobWasOn,
  DefaultsGroupsAreAsTheirProgramWasParsed,
  SearchForABracketWithAClassAndAParenthesis, SearchEndsAScalarsRange,
  RangeEndingBeforeTheFirstCharacterIsSet,
  QuotedClassEndInABracket;
  OptionsM20j's RmStarRefusedEndsTheLine;
  EditorM16c's ExpandWordOfADefaultUnderShGlob;
  ExpansionLeftoversM20bb's EvalAfterQuotingAsZshs)

**Phase 20dd — done** (branch `jfsh-m20dd-words-patterns`): words with an
unclosed `(`, SH_GLOB as it was at parsing, bracket expressions, and searches
that bound a range, of 20cc's Left list and one item of 20bb's.  jfsh's whole
suite is 2557 tests, 33 of them these; one fails, as on main:
Modules.StrftimeTextMustFitZshsBuffer (and at times a timed one:
AsyncTrapM19b.ReadTimeoutGoesOnAfterTheChldTrap, CompletionM15Review's
ArithmeticCompletesNames, TrapsM14Review.WaitForAJobForgottenMeanwhile, whose
script gives its other answer in 27 of 150 runs of zsh).
Tests `WordsPatternsM20dd.*` in
`tests/words_patterns_m20dd_test.cpp`, expected values from zsh.
- Lexer: a word whose `(` is never closed ends at a `;`, `&`, `<`, `>`, a
  newline or the input's end, as zsh's gettokstr (LX2_BREAK); the open groups
  are counted while the word is read (read_word's `parens`), not slurped.
  `/bin/echo zz(; print r` prints `r`, and `until /bin/echo zz(; do print B;
  break; done` ends.  (z) and an interactive line follow: `echo a(b` asks for
  more input, `echo zz(; print r` runs at once.  Under SH_GLOB the `(` of
  that loop is a parse error in both shells when `setopt shglob` is a line of
  its own; 20cc's note that zsh reads it as text there was wrong.
- SH_GLOB as it was when the program was parsed:
  - A parenthesized case pattern skips `$(…)`, backquotes, `${…}` and `[…]`
    to find its own parentheses and `|`: `case a in (${s:-a|b}) …`.
  - A `|` of a default parsed with SH_GLOB off doesn't separate at $IFS
    (`emulate -L ksh` in a function).
  - A .zwc's body has a flag for it (BODY_SH_GLOB; ZWC_FORMAT 3).  Older
    files are passed over by source, autoload and the like, and
    `zcompile -t` says `wrong version`.
- Patterns: a `)` nothing opens ends a search's pattern under SH_GLOB after a
  bracket expression, `*` or `?` too; `[:nope:]` in a set is skipped;
  `[[:INVALID:]]` isn't one of the classes a scalar's range finds in one run;
  an operand's pattern and `functions -Mm` look for an unclosed `(` outside
  bracket expressions as zsh ends them (unclosed_group); an exclusion with a
  malformed bracket expression finds nothing.
- Values: `"${(A)${a[@]}}"` of empty elements is a word where the join leaves
  no text, one element or, with an empty $IFS, more; the empty pieces
  of a split are quoted before they go (`${${(qs:,:)=~u:-,}:Q}`); a backslash
  before a bracket stays in an (e) search's text, and (k) and (K) match an
  association's keys as patterns with (e) too.
- Subscripts: reads and assignments share one reckoning of a range
  (subscript_range, assign_scalar_range), after zsh's getindex and
  getstrvalue: (w), (f) and (s:x:) searches look at words in an assignment
  and as a second bound; a failed (R) under KSH_ARRAYS ends a range before
  the first element, and starts none (`s[(R)z]=X` is `assignment to invalid
  subscript range`); an empty scalar or a word that isn't there under (w).
  Found on the way: a range's bounds are expanded apart (`p='a,';
  s[(r)$p,2]=Q` was a math error); `s=foo.tar.gz; s[(I)b]=Q`, whose index is
  0, puts text as zsh's does; unset of a scalar's element by a search, and
  `invalid subscript` for one with unbalanced parentheses.  From round 1's
  review:
  - A second bound left out is told and read as 0, and the assignment made
    (`eval 's[(w)2,]=Q'`); an (i) or (I) first bound assigns at the index it
    gives whatever commas follow; `${(k)a[(r)b,2]}` is `invalid subscript`.
  - An index's error is forgotten where zsh parses a later bound for a
    special character in it (parsed_bound: `a[1+,(r)2*]=Q` assigns, with
    status 0), and while it stands nothing matches a scalar's characters
    (`s[$e,(R)b]=Q` changes nothing); an unset name is left an empty array.
  - A backslash before no pattern character is one, in an assignment's search
    as in a read's (tokenized_search).
  - A search in a typeset -u, -l, -L, -R or -Z scalar goes through the value
    as it is held, as arithmetic takes it: `typeset -Z5 s=42; ${s[(i)4]}`
    is 1.
  - A second comma after a range is no subscript: `$s[1,2,3]` is $s and the
    text `[1,2,3]`, `${s[1,2,3]}` a bad substitution.
  - Under KSH_ARRAYS `(( a[(r)x] = 7 ))` assigns to the element found.
  - unset leaves an array alone where the range starts past its end.
  From round 2's: a `}` that ends the input in an open group is the word's
  in (z) (`*(.}`), and in an assignment always (`x=a(b}`); a range that
  starts with flags and has a second comma is the whole value in arithmetic
  too, read or assigned (`$(( s[(r)1,2,3] ))`); and the `>(` of `<1-3>(` is
  no process substitution in the lexer's errors (`x=a<1-3>(b`).
  From round 3's: `unset 'name[sub]'` expands and reads its subscript as an
  assignment does (expand_subscript and assign_element, for zsh's bin_unset
  and getindex): `$n`, `$(…)` (run once) and searches in arrays and scalars,
  text to the `]` that ends it (math_text_end), otherwise `invalid
  subscript`; ranges from a negative element but the last leave an array
  alone; two commas are the whole value; a read-only one is refused after its
  subscript is read; an integer's or a float's is `invalid element for
  unset`, and `[1]` an invalid parameter name; the status is the last one's.
  An association's key stays as written.  And, for any subscript: a comma a
  second bound expands to ends its number (`r=2,3; s[1,$r]=Q`), and a search
  whose pattern expands to a `(` never closed finds nothing.
- (Tests) The whole test binary runs in one process: 2,470 tests, one
  failing, the one above.  The seven of 20cc's list, and those of
  small_leftovers_m20w_test.cpp and parser_leftovers_m20x_test.cpp that run
  the binary, Computil.Compfiles, SubstReview.SplittingOperandWords and
  PromptM9Review.ConditionalsAndTheirTests go back to the directory they
  began in (InDir).  The fixture's Shell also takes off zsh/nearcolor's
  hooks and curses' SIGTERM handler; three tests leave no fd open; and
  zsh/computil forgets its tags when it is loaded, as zsh's setup_ does.
- Compared three ways (zsh, main, this), counting the scripts (or lines of
  output) where main was right and this isn't, all on the final build:
  hand-made scripts from a file, by -c and from stdin (291 each way) and 1,502
  more, 1 (the second below, taken out of its script); generated ones of
  splits, quoting, patterns and nested array values (17,000), 1; subscripts
  read and assigned (7 seeds, 35,000 lines), none; the same in eval, the
  variable printed after (5 seeds, 75,000), none; (A) and its neighbours, and
  bounds with commas and errors (53,900), none; the reviewer's range lines
  (192,000), 6, four of them multibyte (i) indices; 20cc's generators
  (gen12, rv12's, genn, gen2: 13,500) and 9,000 lines of its r10, 2; its grid
  of index forms (397,320), none, 396,240 of them right to main's 391,522.
  All were run again after round 3's, the same.  `unset` (subscript forms
  over scalars, arrays, associations and numbers, 78,400 lines) is right in
  96%, on main 51%; 2 lines are worse: a read-only array's range that is
  empty isn't told, and a multibyte (i) index as below.
  Arithmetic on flagged subscripts (32,000 lines) is worse in 22.
  Each case is under Found in 20dd.
- Time: the 16 loops of bench.sh are within 2% of main's (and 23, with
  searches, assignments, case and eval, were within 4% before the review);
  words of 80,000 characters of unclosed groups and `[[:` lex and match in
  linear time (20 ms, main 2.7 s for `[[:`).

**Phase 20ee — done** (branch `jfsh-m20ee-math-subscripts`): subscripts in
arithmetic, and the subscript items beside them, of 20bb's, 20cc's and 20dd's
lists.  jfsh's whole suite is 2581 tests, 24 of them these; one
fails, as on main: Modules.StrftimeTextMustFitZshsBuffer (and at times a
timed one: Found in 20ee has two; InteractiveM19b.PipedSuperjobs, which fails
2 of 60 copies run at once, on main too).
Tests `MathSubscriptsM20ee.*` in `tests/math_subscripts_m20ee_test.cpp`,
expected values from zsh (but where a function unsets the parameter in use,
which can crash zsh: those are jfsh's own).
- Arithmetic reads and writes a flagged or searched subscript through the
  reckoning assignments and reads use (subscript_element, for the hook
  `$(( ))` alone had), so an index's own searches work in every context:
  `$a[a[(i)two]]`, `${a[1,a[(i)two]]}`, `a[a[(i)two]]=Q`, `unset
  'a[a[(i)two]]'`, with KSH_ARRAYS too.
  - An empty range before a second comma assigns nothing (`(( s[(R)z,0,1] =
    7 ))` is `assignment to invalid subscript range`), and a pattern's comma
    from an expansion is part of it (`$(( s[(w)1,(re)"$p"] ))`).
  - (r), (R), (k) and (K) elements and ranges are assigned, with every
    operator; an association's flags come off its key (`(( h[(e)$k]++ ))`).
  - A backslash before a bracket in a key quotes it (`(( h[\[q\]]=3 ))`).
  - The errors of an index are told and forgotten where zsh's getindex does
    so: the value is 0 and the assignment goes on, or it stops.
  - `((` whose text doesn't pair is two subshells, as zsh's lexer has it.
- The `$` in a subscript of a text only arithmetic reads is expanded there
  (`[[ 'a[$i]' -eq 5 ]]`, `let 'h[$k]=3'`, a variable's value, an integer's
  assignment), each substitution run once, and none after an (i) or (I) or a
  second comma, whose text zsh doesn't read either.  Compared with a command
  that leaves a line in a file, over values of variables, `read` and
  associations (4,085 cases under each of five option sets, 1,664 more, and
  16,000 of the reviewer's): nothing runs more often than in zsh, but for the
  cases main has too and the self-referring values under Found in 20ee.  So do
  the texts that builtins and special parameters read as arithmetic (119
  places, one by one).
- The number of (n:…:) and (b:…:) is evaluated as written, once, nothing in it
  run, and its error forgotten where zsh forgets it.
- What is read ahead to see whether a `((` or `$((` is arithmetic goes back as
  it was, its backslash-newlines kept and its lines numbered as they were; one
  that a string ends right after (`eval '((echo a; echo "(") ; echo z)'`) is
  commands.
- A math function in a subscript that unsets the parameter in use, or makes
  it another type, no longer leaves a freed one in unset, assignments and
  arithmetic: it is looked up again (4,900 combinations, none crashing, under
  libgmalloc too; zsh crashes on 389).
- An assignment with a second comma is of the whole value (`a[2,3,1]=x`), as
  arithmetic's and unset's; an escaped bracket no longer hides a range's comma
  (`${a[s[(i)\]],3]}`); a comma an index expands to ends the arithmetic
  itself, whose errors show the whole text; `-v` of a subscript with two
  commas is false.
- `${(t)h[k]}` under KSH_ARRAYS is a character of the type; `typeset
  "h[$x]=1"` whose subscript ends early is `not an identifier`; `unset '*[1]'`
  is an invalid parameter name.
- Time: `unset "h[$k]"` erases in place (60,000 keys one by one 0.14 s, zsh
  0.09 s, before 6 s), and `${(z)x}` of 160,000 `}` in an open group takes 5
  ms (286 ms).  Loops of arithmetic, elements and expansions are within 4% of main (bench.sh's 16
  within 3%), and an (i) search in arithmetic takes 10-20% less.  (z) of
  a long text measured 2-17% slower from run to run, at the same cycles.
- Compared three ways (zsh, main, this), on the final build: generated
  arithmetic on subscripts (4 seeds, 78,400 lines), 2 lines worse than main;
  the same in typeset, let, read and [[ ]] (2 seeds, 39,200), 36 by their
  message (most the `h[(]` below) and up to 12 by the order of output;
  `((` and `$((` of random text (7,500, each as a script, most in eval and in
  a function too), one (a `((` whose end zsh doesn't find, below); the
  reviewers' subscript idioms (6,000), none; 20dd's generators of unset, assignment, substitution
  and ranges, nothing worse but the order of an association's keys and of
  messages; 20dd's final.sh and its grid of 397,320 forms, nothing worse than
  main.  Lines of nothing but `((` parse 10% slower (30,000 in 66 ms).

**Phase 20ff — done** (branch `jfsh-m20ff-words-leaving`): the words of
external commands, and leaving the shell, of 20cc's and 20z's lists.  jfsh's
whole suite is 2608 tests, 27 of them these; one fails, as on main:
Modules.StrftimeTextMustFitZshsBuffer (and at times a timed one:
AsyncTrapM19b.ReadTimeoutGoesOnAfterTheChldTrap and
TrapsM14Review.WaitForAJobForgottenMeanwhile, whose scripts fail now and then
in zsh and main too, are two more).
Tests `WordsM20ff.*` and `LeavingM20ff.*` in
`tests/words_leaving_m20ff_test.cpp`, each script as a file, a -c string and
standard input, expected values from zsh but in the four tests marked as
jfsh's own.
- A command's glob words wait until all its words are expanded and it is known
  where it runs (Expander::hold_globs, glob_held), as in zsh's execcmd_exec.
  - Those of an external command are globbed in its child when that can be
    seen: a qualifier may run code (`e`, `+`, `[`), `time` prints the
    command's times, or the shell is leaving.  So `/bin/echo ab*(e:'x=5':)`
    leaves no x, and `exit 4` or `${x?}` there ends just the child.  Other
    globs are matched in the shell, as before, the command spawned.
  - $_ is the last word as it was before globbing, for functions and builtins
    too; `builtin nosuch zz*` globs nothing; what the globs before a
    command's name matched doesn't count for CSH_NULL_GLOB, and a modifier
    that only appears once they are gone takes no options (`zz* command -v
    print`).
  - Once the shell is leaving, an `exit` or `return` in a qualifier only gives
    the status and the command still runs (zsh's zexit returns);
    `builtin command cmd` forks as `command cmd` does.
  - A glob that fails in preexec ends the hook, and the line typed runs; an
    interrupt or `${x?}` there still drops it.
- Leaving, as zsh's zexit, realexit and _realexit:
  - A subshell, `$(…)`, stage or job that runs to its end while the shell is
    leaving (zshexit, the EXIT trap of a script or stdin, or an `exit`
    unwinding a function) returns 0, `exit N` its N.  Not in a function's
    EXIT trap or a signal's trap otherwise, nor in the EXIT trap of a -c
    string that ran off its end, which zsh runs before it leaves.  A cleanup
    trap that tests `( cmd )` sees success there, as in zsh.
  - ERR_EXIT and a failed `exec` in a function that the EXIT trap calls leave
    at once; `return`, `exit` and `${x?}` in that trap run the `always` blocks
    around them; an `exit` in a zshexit hook only sets the status.
  - An `exit` in a TRAPxxx function is an error to the `always` blocks around
    it ($TRY_BLOCK_ERROR 1); past an `eval`, `.` or `(( ))` $? in the EXIT
    traps of the functions around is the status that leaves.  A TRAPEXIT's
    `return N` ends the line around the functions.
  - Only a `return N` of the trap function's own, not one in a function or
    file it called nor ERR_RETURN, ends the line (dotrapargs' trap_state),
    nor a trap's that ran inside a trap string (but in a CHLD trap, as 19e
    has it).  It stays forced when ERR_RETURN then ends an `always` block
    around it (`TRAPINT() { { return 130 } always { cleanup } }`), as an
    `exit` there stays pending; N may be negative; a `&&` after a function
    that a trap's return ended makes a status 0 a 1; a failure under errflag
    runs no ZERR, nor does the `eval` or `.` around it (execlist's
    donetrap); a function's EXIT trap leaves this_noerrexit as it was
    (execsave), so ERR_RETURN still sees the function's status.
  - `${x?}` in a subshell is _exit there too: no `always` block runs.
  - A hangup during a pipeline leaves at once.
- A job's text is its own when code ran while its words were expanded
  (`sleep 3 >a[b](e:'x=1':)`): it was read from a program already freed.
- On purpose not as zsh, so that no cleanup is lost: every zshexit hook runs,
  once.  zsh runs only the first after an `exit` in a function (doshfunc's
  test of exit_pending ends the caller of the hooks), and skips the first
  after a `return` that ended the EXIT trap or a TRAPxxx's `return N` that
  ended the script's line (retflag is still set), a TRAPEXIT's at the top
  among them (`f() { TRAPEXIT() { return 4 }; : }; f`; in an `eval`, a
  sourced file or a function all run).  The exit status is then the last
  hook's `exit`.  One test of 20z has the value changed for it
  (ExitPathsM20z.FunctionExitTrapRunsAsTheShellLeaves).
- Nor here, for the same reason: when a function's TRAPEXIT that does
  `return N` ends the line, the EXIT traps still to run do run, once, with
  $? N: the shell's in a -c string, a subshell's, and those of the functions
  around it (`trap 'rm f' EXIT; f() { TRAPEXIT() { return 4 }; : }; f`).
  zsh's errflag drops them.  The line itself ends with N, as in zsh.
- Nor here: an `exit` in a TRAPxxx function (`TRAPINT() { exit 130 }`) that
  interrupted functions runs their EXIT traps, innermost first, then the
  shell's, once each, as `trap 'exit 130' INT` does in both.  zsh's errflag
  drops the functions'.  (Under `set -e` a command that failed in one of these
  traps left at once, without the traps after it; since 20gg it ends just
  that trap.)
- Compared three ways (zsh, main, this) on the final build, worse than main
  only where the hooks above run (but for a race: whether a stage that kills
  the shell with USR1 still prints, in zsh too):
  - leaving routes, traps and hooks, and what runs in them (2,244 scripts in
    six forms: file, -c, stdin, eval, `.`, a function): of 13,464 runs 10,587
    match, 8,122 already on main, and 104 are worse.
  - signals, ZERR, DEBUG and functions' EXIT traps by action and place (1,972
    in the six forms): of 11,832, 9,337 match (8,871) and 3 are worse.  (In
    both the functions' EXIT traps after a TRAPxxx's `exit`, above, are why
    fewer match.)
  - command, qualifier and option (4,592 scripts): 4,536 match (3,351), none
    is worse.
  - what a trap or hook ends with, by option, caller and place, with an EXIT
    trap around it (7,371 runs): 6,922 match and none is worse; the shell's
    EXIT trap runs once wherever it does in zsh or did on main (66 runs of
    main's lost it).  The same with ERR_RETURN, `always` blocks and cleanup
    functions that fail (9,828): 8,915 match, 10 are worse, by an EXIT trap
    that runs where zsh's errflag drops it.  No EXIT trap of a shell or
    function runs twice, or not at all where main ran it.
  - 20z's probes: 202 of 204 and 444 of 450; the scope's 58 scripts, 57
    (each miss by the hooks or by the traps after a TRAPxxx's `exit`).
  - 127 lines typed at a pty (`rm *`, preexec): 117 match (109), none is
    worse, and no `n` deleted anything.
- Time against main (medians, and best runs): loops of /usr/bin/true with no
  glob -0.1% (-0.6%), a glob -1.5% (-0.9%), a qualifier without code -0.6%
  (-0.9%), one with code, now forked first, +1.7% (+0.9%).  Builtins, function
  calls and `eval` take 0-3% more; `$(…)`, subshells and pipelines are within
  2.4% either way (the same binary under another path differs by up to 10%).

**Phase 20gg — done** (branch `jfsh-m20gg-leaving-xtrace`): leaving the shell,
xtrace, and small expansion cases, of 20ff's, 20bb's, 20cc's and 20ee's
lists.  jfsh's whole suite is 2643 tests, 35 of them these; one fails, as on
main: Modules.StrftimeTextMustFitZshsBuffer.
Tests `LeavingXtraceM20gg.*` in `tests/leaving_xtrace_m20gg_test.cpp`, each
script as a file, a -c string and standard input, expected values from zsh but
in the four tests, and one case of another, marked as jfsh's own.
- Leaving, as zsh's doshfunc, exectry, execwhile and dotrapargs:
  - While an `exit` unwinds functions, a command that fails under ERR_RETURN or
    ERR_EXIT in one of their EXIT traps ends just that trap; the exit held goes
    on with its status, through the traps, `always` blocks and hooks around
    (Executor::end_held_trap).  So also after a TRAPxxx's `exit`, and in
    subshells and `$(…)`.
  - A loop around a function that a trap's `return N` ended ends with 1, in a
    `for`, `select`, `repeat`, `while` or `until`.  But the function's
    caller is open to ERR_EXIT and ERR_RETURN again, whatever the trap's
    command stood in (zsh's doshfunc drops retflag and this_noerrexit):
    under ERR_EXIT the shell leaves with N at once (no `always` block runs),
    under ERR_RETURN the caller returns too, and the loops keep N
    (Executor::trap_return_failed). After the trap a `&&` or `||` chain goes
    on as zsh's does under errflag and retflag.
  - ERR_RETURN acts before a `&&` or `||` in a function that runs in a
    condition (`f() { { false; print q } || print o }; f || print G` is `G`;
    wrong on main too), but not after a `!` in the same chain, which turns it
    off for the rest (`! cmd && { … }`; zsh's noerrexit).
  - A chain goes on after a member that returned (by `return` or ERR_RETURN)
    or left a loop, as zsh's execlist and execsimple do: a `!` inverts the
    status (`f() { return 3 || ! cmd }` is 0, and cmd doesn't run), an
    assignment, `[[ ]]`, `(( ))` or definition alone runs, an anonymous
    function takes the `return`, and ERR_EXIT, ERR_RETURN and ZERR look at
    the status of the last (Executor::exec_left_chain).  So also in the
    condition of an `if` or `while` (`while continue && ! cmd` never ended).
  - A trap's `return N` outlives the functions an `always` block calls
    (exectry's retflag), so that the loops around keep N.  What arrives once
    it has set errflag runs no trap (dotrap): a second Ctrl-C, or a TERM after
    it.  A `break` or `continue` under way waits while any trap runs.
    ERR_EXIT, ERR_RETURN and ZERR act on a failed `{ … } always { break }`
    too, and ERR_RETURN at a script's top on a trap's `return N` that ends an
    `always` block.
  - `repeat` and `for (( ))` start with $? 0.
  - `return`, `break` and `continue` in an `always` block don't take back the
    `exit` of its try list, nor a `break` there its `return`.
  - A `break` or `continue` in a function that leaves its caller's loop runs
    the function's EXIT trap first (lost before, on main too).
  - After `n` to `rm d/*`'s question $_ is `d/*`; `builtin command print x`
    works under POSIX_BUILTINS, and is traced; `A=1 builtin command env` has A.
  - An external command's redirection whose target can assign (`>${y:=ff}`,
    `>$((n++))`: a substitution with a `=`, `++` or `--` in its text) is
    expanded in its child, forked first once the shell has hashed the command;
    any other in the shell, as before (`>$(cmd)` too, whose child is its own),
    with no more forks.
- xtrace, as zsh's addvars and execcmd_exec:
  - The prompt and `name=` are written before a value is expanded, the value
    after it, then the subscript is evaluated; what they run is traced in
    between, and what was pending is repeated by a child that inherits it
    (`+> x=+> print 2⏎+> x=2 y=3`).
  - A command is traced once its redirections stand, to the stderr it had
    before them, an external one by its child; none if one fails.  A
    message told meanwhile no longer splits its line.  A builtin or function
    in a pipeline's stage or a job, which keeps no copies of the descriptors
    it redirects, has one of its stderr made first when it is traced
    (`v=$(cmd 2>&1 | head -1)` isn't given the trace); what its assignments,
    an `eval` or a `.` there trace goes to that copy too (main sent it to the
    redirected stderr).
  - `local x=a y`, typeset, export, readonly, integer and float in the order
    written, with their options and arrays; one quoting everywhere; `[` as it
    is; an autoloaded function's call before it loads;
    a math function's body under its shell function's name; `%_` in `[[ ]]`;
    `<sourcetrace>` under SOURCE_TRACE, on the file's line 1; XTRACE is off
    while PS4 is expanded (a traced `$(…)` in it ran into itself).
- Expansion:
  - (zqq) and (zqqq) quote the empty pieces of a `=` split, (zq) and (zq-)
    leave them out.
  - (q), (q-), (D) and :q quote a `~` or `=` after a `=` or `:` under
    MAGIC_EQUAL_SUBST.
  - (Pk), (Pv) and (Pkv) with a subscript in the name; `${"$x"}` and
    `${(f)"${x}b"}` are `bad substitution`, but not `${"":-d}` and the like;
    `${^}`, `${~}` and `${=}` empty.
  - An empty number of a search's (n::) or (b::) is an error.  A subscript
    isn't expanded where zsh fails before it: an array's value for an
    association's element (`h[$(cmd)]=(…)`, `read -A`), a read-only scalar's
    (`read 'r[$(cmd)]'`), a glob qualifier's with parentheses that don't pair
    (`*(N[$v])`).
  - $ARGC is read-only, as an integer special; `nocorrect () { … }` runs an
    anonymous function.
- On purpose not as zsh, so that no cleanup is lost:
  - In a function's EXIT trap that an `exit` runs, zsh ends the trap once a
    function it called returns (exit_pending again): `f() { trap 'g; rm f'
    EXIT; exit 3 }` skips the `rm`.  Here the trap goes on.
  - A plain command that fails there under ERR_EXIT or ERR_RETURN, or a
    cleanup function under ERR_EXIT, loses the traps around it and the shell's
    own in zsh (and on main), but here ends just its trap.
  - As zsh, all the same: after a failed `exec` there no other trap or hook
    runs, after a `${x?}` the functions around run theirs, but not the shell.
- On purpose not as zsh: of `x='a\>R'` the trace of `[[ x == ${(q)${~x}} ]]` is
  `a\\\>R`, zsh's has a backslash more and is no longer the same test when
  read again (`eval` of it is a parse error, or expands what was quoted).
- Compared three ways (zsh, main, this):
  - leaving routes, EXIT, signal and ZERR traps, hooks, 17 kinds of loops and
    blocks around, 7 option sets (4,000 scripts): 3,189 match (3,051 on
    main); 34 are worse, 29 of them only by traps or hooks that zsh and main
    lose and 5 by what such a trap then does (`exit 4`, `${x?}`).  No trap or
    hook that main ran is lost, but where main ran a loop again that an `exit`
    should have ended, and none runs twice in one shell.
  - a TRAPxxx's `return N` in every construct, in functions called from loops,
    `||`, `eval` and sourced files, under ERR_EXIT, ERR_RETURN, both and
    neither: of 660 runs 650 match (474), of 9,450 all (7,022), of 1,404 more
    1,398 (933); none of these is worse.  With EXIT traps and hooks too, 9,000
    random ones: 8,273 match; 73 are worse, by traps or hooks that zsh and
    main lose.  With a real Ctrl-C (1,000): 904 match; 63 are worse, all by
    the EXIT trap.  Two or three signals at once (1,800): 1,245 match (821),
    none is worse.
  - what goes on after a `return`, `break`, `continue` or ERR_RETURN: chains of
    2 and 3 members of every kind (6,528): all match (5,944); 35,840 with `!`,
    options and callers: all match (27,639); 23,840 inside loops, conditions
    and `always`: 23,520 match (16,850).  None is worse.
  - random scripts of functions, chains, loops, `always`, `eval` and sourced
    files, two thirds of them under ERR_EXIT or ERR_RETURN, the last seeds:
    8,000 without traps, 7,925 match (7,313), none is worse; 8,000 with
    TRAPxxx or ZERR traps, 7,800 match (6,895), none is worse; 5,000 with EXIT
    traps and zshexit, 3,928 match (3,633), 172 are worse, all by those only.
    Of some 95,000 with other seeds two kinds of worse ones are left: a script
    that calls itself without end stops at another depth, and an `always`
    block at a script's top that zsh doesn't run (under Found in 20gg).
    Round 4's review, with generators of its own, found 11 more that are
    worse, all signals' traps within several nested constructs (the same
    place).
  - a loop and a function around `f`, `f || g`, `! f` and nine more that a
    TRAPINT, TRAPQUIT or TRAPUSR1 `return` ends, under ERR_EXIT and ERR_RETURN
    (3,240 runs, leaving out the traps zsh doesn't run): 3,228 match (2,083),
    none is worse.
  - 20ff's generators (leaving, signals, ZERR, held globs: about 14,000
    runs): none is worse, but by traps or hooks that zsh and main lose.
  - random traced scripts, stderr compared (2,500): 2,475 match (970), none is
    worse; by hand, 522 runs: 483 match (186), none is worse but for the order
    in which two processes write.
  - fd 2 (and others) redirected in some 30 ways, for some 60 kinds of
    command, first, in the middle, last, in a job, a subshell, `$(…)`,
    `<(…)`, `=(…)`, a coprocess or a block, under XTRACE: what stdout and the
    files hold and the status (2,000 scripts): 1,849 match (1,350), none is
    worse.  The others differ as main does (messages of redirections that
    fail), or are under Found in 20gg.
  - the expansions above with other flags, operands and options (3,000
    scripts of three each): 2,290 match (1,741), none is worse; another 3,000
    had the one line under Found in 20gg.
  - the 56 cases of this phase's scope: 49 match (30); the rest are out of
    its scope, on purpose, or under Found.
  - some 19,000 runs through an ASan and UBSan build: no report.
- Time against main (medians of alternating runs, tracing off): external
  commands +0.3% (runs before: -0.7 to +2.3%), with redirections +0.3 to
  +0.8%, `$(…)` +0.2%, builtins +0.1%, assignments -1.0 to +0.1%, function
  calls -4.1 to +0.5%, loops and `always` -1.0 to -0.3%, `[[ ]]` +1.7%,
  `eval` 0.0%, (q) +1.7%, `${x%y}` +1.5%.  In
  instructions, which don't vary: `[[ $x == a ]]` +0.3%, `: $x $x $x` +0.2%,
  `${x%c}` +0.1%, a function call +0.3% (every `$x` costs some 20 more,
  for the check whether it stands for an element, 90 before it was inlined).

**Left after 20gg**
- The skip list has no `M20:` entry left.  V01zmodload (`harness:`), the
  platform and self-skipping entries stay, and D03's `zsh-fails:` one.
- 20m's Left list, above, but for the error line of a short `name()` body
  and `if true⏎then⏎ |⏎fi` (done in 20x); its `$(…)` whose `case` comes
  from an alias stays (see Found in 20x).
- 20o's Left list, above, but for the parser's cmdstack (PS2's `%_`) and
  `;#` or a here-document holding `)` in a nested `$((` that is commands
  (done in 20x); the 25% cost of parsing `$((`-dense scripts is explained
  under 20x's timings.
- 20p's Left list, as it stands (its items from 20o's review, the
  `local` of a tied hash, the GDBM build untested).
- From 20p's review: once a dbopen-tied file is deleted, stores fail
  silently and reads are empty (each operation opens the path); zsh's
  GDBM keeps the unlinked inode.  Keeping an fd for the lock and opening
  the database through it would need dbopen() on a descriptor.
- Found in 20q ((z) of `{fd}>x`: done in 20w):
  - modules' `zsh_isident` (zselect, sysread, strftime -s, zcurses) and
    completion's names still take any byte past ASCII as a letter.
- Found in 20r:
  - A listing line wider than the screen wraps in zsh (complist writes
    it whole); jfsh cuts it at the width (keeping its colour codes).
  - zsh 5.9 on macOS is built with ENABLE_UNICODE9: what prints is
    wcwidth9's (`u9_iswprint`), not iswprint.  U+2028 is `\u2028` in
    zsh's nicechar (`${(V)…}`, a brace range), as is itself in jfsh.
  - Under NO_MULTIBYTE in a UTF-8 locale zsh's character range of high
    bytes gives odd text (`{$'\xe9'..$'\xea'}` is `^) ^*`); jfsh's
    is `\M-i \M-j`.
  - The completion system's own quoting (`comp_quote`) always escapes
    `!`: with BANGHIST unset zsh inserts `qx!y` for a file `qx!y`, jfsh
    `qx\!y` (as zsh with it set).  It could ask `bang_char()`, but the
    in-process rigs aren't interactive shells reading stdin.
  - zsh's FC_LINE (REC_EXACT with AUTO_MENU: the word inserted is not
    taken as an exact match next time) is not done.
  - From 20r's review: zsh doesn't build its typtab again when
    LOCAL_OPTIONS puts BANGHIST back at a function's end, so after
    `f() { setopt localoptions; unsetopt banghist }; f` in an interactive
    shell on stdin its (q) no longer escapes `!` while (qqqq) still does;
    jfsh escapes it in both (a quirk, not copied).
- Found in 20s (xtrace of `case` after an error and a case pattern
  `\<tab>`: done in 20w; `a=(x;;y)` in a function's body: done in 20x):
  - A group arm of `case` is expanded whole before it is tried, which
    costs about 3-4% in a loop of group arms; a lazy path (no `$`, `` ` ``,
    `~` or `=` in the group, not tracing) could stop at the first match,
    but would then not compile, and report, a bad pattern after it.
  - The status after an error in typeset's assignments with the reserved
    word disabled (`disable -r typeset`) is 0 in zsh, 1 in jfsh (the
    words are then a builtin's, expanded as typeset's).
- Found in 20t:
  - A user's tie assigned in front of a command (`tt+=b f`, `TT+=c f`):
    zsh 5.9 crashes, or drops the tie on restore (TT a plain `a:b`, tt
    left as the command left it, empty when untouched: `typeset -T TT tt;
    tt=(a b); TT=x f; print $#tt` is 0); jfsh puts the value back on the
    name assigned, the tie as it was (zsh's intent), the other side still
    exported, as zsh's restore leaves a special's (`2 a b a:b` there).
    Main matched zsh when f empties tt (`f(){ tt=() }`: 0), by accident:
    its copy never touched tt.
  - A user's tie over a read-only array assigned in front of a function or
    builtin (`typeset -T TT tt=(a); readonly tt; TT=x f`, `TT=x :`): zsh
    5.9's restore fails with `read-only variable: tt`, ending the line, TT
    left `x`; jfsh puts `a` back silently (as main did).
  - `_=u cmd`: zsh sets `$_` to the command's last word before it runs;
    jfsh's `$_` in it is `u` (put back after it now; main kept `u`).
  - A local made over a prefix assignment's copy of one of zsh's
    specials jfsh doesn't keep (COLUMNS, LINES, WORDCHARS, FUNCNEST,
    KEYTIMEOUT) is unset in jfsh after the command; zsh's is the special,
    with its value (main said `no such variable`).  A local `SHLVL` there
    shows `-ix` where zsh's is `-i10 -x` (jfsh's local SHLVL is plain).
  - The environment's order: zsh's environ has names in the order first
    exported (`HISTCHARS=@ histchars=% env` lists HISTCHARS first); jfsh's
    is its table's, as on main.
  - Two prefix assignments of a name around a local when the name has a
    global (`x=0; f(){ x=5 eval 'x=6 local x; typeset -p x' }`): zsh's
    inner restore puts back the outer one's value (`typeset -g x=5`),
    jfsh shows the global (`x=0`; main gave zsh's, the local acting on
    the copy).  The local's release would need the outer copy's value
    put where the local was, at its level, which the outer restore must
    then unset; left (from round 1's review).
  - From round 1's review (contrived): `f(){ SECONDS=100 local -F
    SECONDS=3 }; f; print ${SECONDS%.*}` is 0 in zsh, 100 in jfsh;
    `RANDOM=5 local RANDOM` draws a different number of times;
    `${parameters[IFS]}` under `IFS=: f` is `scalar-export-special` in
    zsh, `scalar-export` in jfsh (IFS is a plain parameter in jfsh);
    `trap 'print $PATH' EXIT; PATH=/x eval 'exit 2'` prints `/x` in zsh,
    the value put back in jfsh, as on main; `path=(/y) env` still finds
    env, its path looked up before the assignment, as on main.
  - `export SECONDS; SECONDS=5 f`: zsh's environment has the value its
    restore set (0) until the next assignment; jfsh's reads the clock
    again (as main's, whose value was older).
- Found in 20u (may_glob's words, `${(s: :)${u:-a*}}`, the failed-index
  assignments, nested errors in a subscript and a search's (n:N:), the
  empty-index forms, `${a[1+]?msg}`, `${+name=word}`, `::=` under errflag,
  the one-empty-word results and `*(e:…:)` before a failing `~` or `=`:
  done in 20y):
  - Perf: the two-pass words_into and the per-`${…}` checks (zero_math,
    the held error, `[0]` and the (r) set test, Landed) cost, best of 10
    CPU over 200000 passes (round 7's review): `: $a[1] ${a[-1]}` +3.9%,
    `: $e x$f "$f" ${f:-d}` +4.8%, `: ${s[2]}` +1.7%, `: $i` +1.3%, `: $a
    $a $a` +2.5%, `print $a $b` +0.8%, a function call +0.4%, scripts of
    30000 lines +1.1 to 1.3%; spread over both, no single cause found
    (accepted; 20y's timings above).
  - `${a[0]=${a[1+]}}` and `${a[2]::=q${a[1+]}r}`: an error in the
    operand's own expansion; zsh assigns what was expanded before it (the
    rest of multsub's prefork skipped: `q`), the assignment's own error
    then told (`assignment to invalid subscript range`); jfsh ends at the
    operand's error (as on main).  The Scan would have to stop at the
    error and hand back the fields made so far.
  - `${(A)s[1+]=y}` on a scalar: zsh tells the error again (the outcome is
    the same); jfsh once.
  - After a failed first bound of a range whose second has an expansion
    (`a=(x b c); b=2; ${a[1+,$b]=y}`, `${a[1+,"2"]::=y}`), zsh's -c line
    goes on with status 0, the error told once (the second bound's
    expansion loses errflag, and `"2"` then assigns a[1,2]); jfsh tells it
    twice and ends the line (main: once, ending it).
- Found in 20v (AUTO_CD, ERR_EXIT after a line error, `=(…)(:t)` and
  `jobs -d` in a subshell: done in 20w):
  - At startup zsh takes the password file's home directory (getpwuid)
    for its directory when it names the current one, before $PWD; jfsh
    takes $HOME, to save the 1 ms getpwuid costs, so the two differ only
    when $HOME isn't that home and both it and $PWD name this directory
    by different paths (`HOME=$PWD/ zsh -fc 'print $PWD'` drops the
    slash in zsh, which never read $HOME there; jfsh keeps it).
  - A path longer than PATH_MAX changed to a piece at a time (zchdir)
    from a directory that can't be opened (`chmod 000 .`): when a later
    piece fails the shell stays part of the way along while its own
    directory still names the old one, as zsh's does (no way back without
    a descriptor; lost_directory could be used, but zsh doesn't).
- Found in 20w (ERR_EXIT's realexit and the interactive `. ./s` that
  runs `${y?b}`: done in 20z):
  - A group arm of `case` that matches before a bad alternative (`case a
    in (a|[) ;; esac`): zsh compiles the group as one pattern, `bad
    pattern: a|[`; jfsh compiles each alternative as it tries it and
    matches `a` (as on main).  Checking every alternative would cost the
    lookups of those after the match in each loop of group arms.
  - From round 1's review, as on main (`echo {a}<(echo b)`: done in 20x):
    - `time { sleep 0.1 & jobs; wait } & wait` numbers the job `[3]`,
      zsh `[2]` (the timed job's slot in the child).
    - `echo hi | read -t x` (or `-t 0`, `-tr`, `-t 0-1`): zsh finds the
      line there, jfsh's poll, made before the first stage writes, finds
      nothing (status 1); a timing difference, not the parsing.
    - `read -k 0` reads nothing with status 1 in zsh, 0 in jfsh; `-k` past
      what an int holds runs zsh out of memory (jfsh reads nothing).
  - From round 2's review, none a regression (`echo }<(echo y)` and (z)
    of `{ a }<(b)`: done in 20x):
    - With `disable cd`, AUTO_CD through $cdpath leaves zsh's doprintdir
      set, so the next `cd ~` prints its directory; a zsh leak, not copied.
    - `read -t 9223372036854775808` and `-t 1e400`: zsh's timeout
      overflows and it reads nothing, status 1; jfsh reads, status 0.
- Found in 20x, as on main (a script's status after a later line's parse
  error: done in 20z):
  - A `$(…)` whose `case` comes from an alias (20m's Left) is still cut
    at the case pattern's `)` when expanded.  jfsh keeps a word as its
    text and the expansion finds each `$(…)`'s end again (find_close,
    cmdsubst_close, array_elements) without aliases; zsh's word keeps the
    lexer's Outpar token.  Recording the ends as the lexer reads the word
    needs data beside the wordcode's strings, carried through function
    text, subscripts and array elements (a redesign); parsing with the
    aliases in force at expansion would scan each `$(…)` run for alias
    names and still be wrong after an `unalias`.
  - Each line read interactively parses the whole command buffered so
    far again (as main's is_incomplete did): quadratic in a long command,
    a 4000-line here-document 0.76 s where zsh's lexer, reading on, takes
    0.02 s.  Parsing only the new line would need the lexer's and
    parser's state kept between lines.
  - An interactive line is parsed without its newline, so an error at
    its end names the last token where zsh's names `\n` (`echo >`,
    `{a}>`, `while false; do echo >` near `>`), and `case a in⏎a|⏎` asks
    for more (PS2, `%_` `case`) where zsh's lexer gives `parse error near
    `\n'` at once; `echo a (⏎` reads on in both but gives `parse error
    near `\n'` where zsh's is `bad pattern: (⏎…`.  Parsing (and running)
    the line with its newline touches the history text, $LINENO and every
    caller of the loop's parse.
  - A `$(…)` or `<(…)` whose commands don't parse: in a script zsh names
    the failing token's line for the first error and the line it stopped
    reading at for the word's; jfsh names the last line read for both
    (`:3:` twice where zsh gives `:1:` and `:3:`).  In a function's body
    zsh counts the first from the body (none on its first line) and the
    word's from the file (`f() { echo <(fi) ; }`: `parse error near fi'`
    without a line, then `:1:`; `f() {⏎echo <(fi) ; }`: `:1:` and `:2:`);
    jfsh's one error has one line, the body's count for both.  A short
    `f() ((` at the end of a script: zsh's error names the line within
    the body (1), jfsh the file's (3).
  - `[[ x == <(fi) ]]`: zsh's second message is `condition expected: x`;
    jfsh's pattern operand reads the word, so it is run (`process
    substitution <(fi) cannot be used here`).  `echo {a}<>(echo y)`: zsh's
    `missing end of string`, jfsh's `parse error near `('` (main's
    `expected target after `{a}<>'`).
  - Error lines of definitions nested in short bodies that are left
    (round 3's review; `h() >x ( :; )⏎f() () fi`: done in round 4):
    `f() [[ a == > ]]` is zsh's `condition expected: a` and parses in
    jfsh (as main); `a=(x () y)` ends the array word at the `()`'s `)`
    (`near (`, zsh's `near ()`), as main.
  - From round 5's review, as main: an alias that expands to `{` after
    `()` (`alias B={⏎f() g() B⏎fi⏎}` in a script) is read as a short
    body holding a `{ … }` command, so the error counts from the file
    (`:3:`, zsh's `:1:`); zsh's lexer expands the alias before par_simple
    tests for a brace body.
  - `nocorrect () { echo hi }` and `f() nocorrect () echo x` are a parse
    error near `()` in jfsh; zsh runs them (as main).
  - Contrived error lines with no main baseline: `d0() { :; }⏎d1() {
    :; }⏎function s : ok⏎{⏎p()⏎}; }` is zsh's `:4:`, jfsh's `:5:`
    (main's `:6:`).  (`() () () x=(a;;b)`, `>x f() () x=(a;;b)`, `f() ()
    g() { > }` and `m()⏎() h() { case a in a)⏎>x }; ;; esac;⏎}`, which
    round 4's review found, match zsh after its BodyFrame rework.)
  - `f ( )` (a blank in the parentheses) at the end of a -c string: zsh
    reads `( )` as a glob word and runs `f` (`unknown file attribute`);
    jfsh takes a function definition without a body, as on main, its
    error now without a line (as zsh's `f()`).
  - `y=$(( $(echo 2 # c ) ) + 1 ))` with lines after it: zsh's messages
    name `z=$(( $()` and the `y=` word; jfsh one, naming `( $(echo 2 # c
    ) ) +...`.
  - `a=(x (y;z))`: zsh's `parse error near `)'`; jfsh reads `(y;z)` as a
    glob group word (`unknown file attribute: y`).
  - 20n's zq_h1.zsh (five nested `$((` that are commands, the first with
    a here-document holding `)`): zsh parses the first and names the
    second's word, then fails the first when run; jfsh names the first's
    word (main ran it: `bad pattern`).
- Found in 20y: done in 20aa (a function's EXIT trap as `${u?msg}` or a
  failed index exits the shell: in 20z).
- Found in 20aa (20bb did the rest):
  - Chains of :s, :q and flags that quote: 38 of p20aa/fuzz3.txt's 1500
    lines still differ, one only by a temporary name and 36 where a stage
    after the :s (case, quoting, (D), padding, a split, (u), (o)) works on a
    replacement's `$x`: `${(U)${u:-a*}:s/a/$x/}`.  zsh expands it once those
    are done; jfsh leaves it as text on purpose (see subst_literal), so as
    never to run a command zsh would not: expanding it last needs the
    `$(…)`'s marks kept through each of them.
  - `(( a[(]=5 )); cmd` is zsh's parse error (``near `$?'``), jfsh's `not an
    identifier` (alone, `(( a[(]=5 ))` matches).  Once its `((` finds no end
    both read `( ( … ) )`; zsh's lexer then takes `a[(]=5 )); cmd` as one
    word, a glob group left open, jfsh's ends the word at the subscript's
    `]`.  Reading words as zsh does there is the lexer's word loop, not an
    arithmetic matter.
  - Of the lines main before 20aa had right (the fuzz's variables:
    `a=(a1 "x y" "" b1)`, `p="a*"`), two are left: `emulate ksh;
    ${(u)${(ou)${(zA)${(s::)h[-1]}}:h}:-$((1+2))}` (zsh 3, jfsh `.`) and
    `${(q-)~${(@q)${=u:-<x>$a:h}:s/a/b/}[(r)a*]-k=v:gs/a/X/}`.
- Found in 20bb, as on main but where said:
  - :A and :P keep an operand's `-` (above), on purpose.
  - Several Nulargs joined into one text stay characters in zsh:
    `o=(git "" ab); "${(l:4::.:)"${o[@]}"}"` is ` ab` (one blank), jfsh's
    `  ab`; (qqqq) and a (q+) that quotes print them (`$'git \241 ab'`), and
    (g) one alone.  Only the last one, or a count per scalar, could tell.
  - `h[${u:-"a b"}]=1` (a `"` and a blank or `$` in the key of a word that
    assigns) is zsh's `parse error`; jfsh stores `a b`.
  - `[[ x == ${(AA)V::=k $y} ]]`: zsh has one word there and says `bad set of
    key/value pairs`, (A) an array of one; jfsh assigns two, as on main.
  - `${${u:-a=b}:s/=/x/}` and `~`: zsh finds no token there either; jfsh's
    `=` and `~` are text by then.  `${${u:-a-b}[(i)-]}` likewise.
  - `${x:^n}` unquoted with x empty (`o=(""); ${${u:-$o}:^n}`) is nothing in
    zsh, ` git` here; `o=(); ${(q)^${u:-"${o[@]}"}}` is nothing in zsh, `''`
    here.
  - (~l) and (~r) make their padding active in zsh, here only over an
    operand's words (pad_words): `x=a; ${(q)${(~l:4::|:)x}}` is `\|\|\|a`,
    zsh's `|||a`.
  - `setopt shwordsplit; h[${(q)${(~j:|:)u:-${a[@]}}}]=1` escapes the `|` of
    the key, which is active in zsh (and here without the option), so the
    key, or an index counted from it, differs; a search's stays active.
  - What zsh's glob of a word in double quotes stops: a (~j) separator of an
    array is active there too, so `a=(x cmd); eval "print -r --
    ${(q)${(~j:|:)a}}"` is `no matches found` in zsh, and runs cmd here and on
    main (an operand's separator is text, above).
  - A :s whose replacement has a `$` in a subscript, with (q) or `=` there:
    the `$` isn't expanded (as on main): `h[${(~j:|:q)b:s/x/$p/}]=1`'s key is
    `\$pa|y`, zsh's `|y`; `a[${#${=n:s/x/$p/}}]=Q` sets another element than
    zsh, and than main.
  - (z) works before (D), (V), (U), (L), (C), (g) and (%) here, after them
    in zsh (20cc moved (q), (b) and (Q) before it).  `a=('a*' '(b|c)'); eval
    "${(zU)=u-"${a[@]}"}"` is `no matches found: A*` in zsh, a parse error
    here.  `unset IFS; v=${(zq)=1+${(z)=l}}` keeps the elements apart in
    zsh (`k m RUN b`), one word quoted here.
  - A :s replacement's `$` in an index that is read isn't expanded: `p=1;
    x=x; ${a[${x:s/x/$p/}]}` is $a's first in zsh, a math error here.
  - A cut at an operand's end beside another: `"${=u:-a }${=u:- b}"` is two
    words in zsh, three here.
  - `IFS=; b=(1 2); "${=b:^a}"` with a empty is no word in zsh, one here and
    on main.
  - `print ( b | c )`, a group of patterns with blanks in it as an argument, is
    `no matches found` in zsh, a parse error here.
  - `setopt globsubst; p='a\xb'; case 'a\xb' in $p)` matches in zsh, not in
    jfsh.
  - Left of the regressions (right on main) 20cc took: main was right by
    accident on these, as it joined or counted otherwise.
    - `o=("" ""); "${(j::)${:-"${o[@]}"}:Q}"` is one blank in zsh (two or
      three Nulargs alike), nothing here; main joined with a blank (two
      blanks of three).
    - `a[${#:-${"${x}"[(r)q]}}]=Q`, a `"` inside a written index: zsh counts
      the subscripted value as 0 (in double quotes 1), jfsh 1 there; main
      counted every such operand 0, `a[${#:-""}]=Q` too, where zsh sets a[1].
    - The (A) value's length `IFS=; l='a b'; "${#${(A)=u::=$l}}"` is 1 in zsh
      (nojoin), 3 here and on main.
- Found in 20cc, as on main but where said (globbing an external command's
  words, `$_`, CSH_NULL_GLOB, `builtin nosuch zz*`, a glob failing in
  preexec: done in 20ff):
  - Where a split operand's written separators count (main and 20bb the same):
    zsh splits at none in unquoted parentheses, but jfsh only at a `<`, `>` or
    `!` not there (`emulate sh; IFS=','; set -- ${u:-(a,b)}` is one word in
    zsh, two here), nor at the `<`, `-` and `>` of a numeric glob (`IFS='<';
    ${=u:-<1-5>}`), which jfsh splits; and one in a default inside another
    (`${=u:-${v:-a,b}}` with `IFS=,` is `a,b` in zsh, with `<` for the `,`
    even `closing brace expected`) splits here.
  - `emulate ksh; IFS='!'; g ${u:-*(!(ab))}` is one glob in zsh, split at the
    `!` here and on main.
  - `${…}` with an unclosed `{` in a backquoted command within double quotes,
    ``"${a:-`echo ${b:-{}`}"``, is `{` in zsh, `closing brace expected` here.
  - A command line's assignment of a cut double-quoted value is an array
    (above); zsh keeps a Nularg in its empty element (`v="${=u:-a }";
    ${#v[2]}` is 1, `typeset -p` shows nothing there), jfsh an empty one.
    Unquoted, zsh cuts there too with (@): `b=(1 2); v=p${(@)=u:- ${b[@]}
    }q` is `(p '1 2' q)` in zsh, `p1 2q` here (as 20bb; main `p 1 2 q`).
  - `${(A)=u:-${(s:b:)l} pp}` with `IFS=$'\n'`: zsh's two words are the (s)
    pieces, the empty last one glued to ` pp`; jfsh drops an (s) piece's
    empty word before the text beside it joins (one word, as on main).
    20bb's two under GLOB_SUBST came from splitting the value's newline,
    which 20cc made text (seps_written).
  - ${(P)…} of a zip under KSH_ARRAYS: `a=(); ${${(P)=a:^b}}` is empty in
    zsh, $b's first here (as 20bb).
  - Two inner (P)s with an assignment: `u=r; v=u; ${${(P)${(P)v}::=x}}`
    assigns u in zsh, r here (main r too, and prints `x`).
  - (q+) over tokens (r6/): zsh reads past its text there, and crashes (72
    lines of rv5/g5.txt and rv4/g1.txt, `setopt globsubst; x='a\;touch R'; eval
    print -r -- ${(qe)${(q+)${(q)${x}}}}`) or prints the text and more of it (80).
    jfsh writes the bytes once; on 14 of the crashing lines,
    12 of g1 and 2 of g5, its `eval` tries the command, as zsh's does with (q-)
    for the (q+), where 20bb prints text.  So does main for some of these:
    `${(qe)${(q+)${(qe)${x}}}}` and `${(e)${(q+)${(qe)${x}}}:q}` of that x
    are text on main too (with a (q) innermost it tries the command).
  - (q) and (b) of an operand with quotes beside a value's `\*`: zsh quotes
    the `*` too, `x='\*'; v=${(q)u:-"b"$~x}` is `b\\\*`, `b\\*` here (and in
    both without the quotes).
  - Of a split operand that writes a `-` and has a value's too, `y='a-b';
    ${(~s:-:)=u-$~y-q}` splits at the value's in zsh, at none here.
  - GLOB_SUBST over a (b) or (q) of a value with three backslashes: `setopt
    globsubst; p='\\\*'; [[ '\*' = ${(b)${p}} ]]` is true in zsh, where two
    token backslashes together count for one; here it matches `\\*`.
  - A `!` in a value or operand matches a (s) or (~s) separator's either way
    (`x='a!b'; ${(s:!:)${~x}}` is `a!b` in zsh, two words here and on main).
  - (e) over (Q) of a `$(` split at blanks: `setopt globsubst shwordsplit;
    x='x\$(touch R)'; eval print -r -- ${(e)${(Q)${(qe)${x}}}}` prints nothing
    in zsh, 20bb and round 4's build, `bad pattern: x$(touch` here and on main.
  - A :s replacement's `$` inside a value's backquotes isn't expanded, as on
    main: `emulate sh; x='\`touch M\`'; v=${(qe)${x:s/M/$x/}}; eval "print -r --
    $v"` runs another `touch` than zsh's does (20bb prints text).
  - Run as in zsh, against main (round 4's review): `setopt globsubst;
    x='a\>R'; eval print -r -- ${(e)${(qe)${x}}}` writes R, also through `y=`,
    `typeset y=`, `a=(…)`, `h[k]=`, `eval $(<<<…)`, `${:-…}` and a function
    (rv4/g3 11 lines).
  - Run as in zsh, against main (round 3's review): an (e) after (b) of a
    value whose `$(` the backslash quoted, `x='a\$(touch N)'; print -r --
    ${(be)${~x}}`, runs `touch N` in the expansion, as in zsh and 20bb (main
    prints `a\$\(touch N\)`); so do `setopt globsubst; ${(be)${x}}`,
    `y=${(be)${:-${~x}}}`, `setopt shwordsplit; ${(qe)${(Q)~x}}` and
    `${(qe)${~x:Q}}`; and `setopt globsubst; x='a\;touch R'; eval print -r --
    ${(be)${x}}` runs `touch R`, as zsh and 20bb (main prints `a;touch R`).
    Run as on main, where zsh stops: in double quotes or a key, under
    GLOB_SUBST, a value's redirection beside a (~l), (~r) or (~j) separator,
    `x='a\>M'; setopt globsubst; eval "v=${(qe)${(~r:9::|:)x}}"`, is zsh's
    parse error and 20bb's text, main and here a redirection (9 lines of
    round 2's redirection set).
  - zsh's (q) quotes an empty array under ${^…} as no word: `a=();
    "${(q)^u:-${a[@]}}"` is none in zsh, `''` here and on main.
  - Deep ones still differing as in 20bb (r7/grid.py and fuzz3): nested (P)
    over a (s), `//` or `#` value (`${(l:4:)${(P)${(s: :)m[*]//[^a-z]/-}[1]}:u}`,
    `${${(@s:,:P)~"${(c)${u:-~/a*}//[a-z]/}"#git}:a}`), (e) of `="${a[@]}"`
    under RC_EXPAND_PARAM with empty elements, lengths of (A)= values with a
    cut in subscripts, (z) of `(b|c)` elements in double quotes, the key of
    `h[${(zj:;:)=u:-"" ""}]`.
- Found in 20dd, as on main but where said:
  - `unset`'s subscript, where zsh removes a part and this nothing (as main,
    which had no expansion there): under KSH_ARRAYS a `$((1+))` that fails
    (`a[$((1+))]`) reads on as 0 in zsh (`setopt ksharrays; s=abc; unset
    's[$((1+))]'` leaves `bc` there and on main, `abc` here), as does an
    empty word index (`s[(w)$e]`) with or without it; `a=(); unset
    'a[(I)x]'` leaves one empty element there.  With `r=2,3`, a first bound
    `$r` before a second with flags (`s[$r,(r)b]`) is 2 in zsh, 3 here, in
    assignments too.  An empty subscript, or a bare `s[`, after a name that
    failed (`unset 'h[1' 's['`) isn't told in zsh.
  - Also worse than main, all contrived: `${(k)a[(n:1+:r)2,3]}` of an array
    says `invalid subscript`, not the number's error; `emulate ksh; typeset
    -A h; "${h[(ws:,:)0,]}"` tells an error for the bound left out, where an
    empty association reads none; and `x=a(b=(` or `x=a(b=(  print -r -- E`
    at the end of a file is a parse error here, accepted there (WordError
    takes any `=(` for a process substitution, zsh only one that starts a
    word); a range of an integer with an error in a bound isn't assigned
    here (`integer s; s[(R)\[,1,(Ib:2:)x]=Q`).
  - A range read with a failed index before a bound zsh parses goes on, with
    status 0 (`${s[(f)1+,(r)*b]}`), as assignments do now; here it is an
    error, worse than main in `: ${s[(f)b~a,(rn:$n:)*b]:=W}`.
  - With an empty $IFS and several empty elements zsh joins their Nulargs,
    and what works on that text sees them: `a=('' ''); "${(A)${a[@]}:-u}"`
    is empty there, `u` here; `"${(A)${a[@]}:+z}"` is `z` there, empty here;
    (Q), (P) and (As:,:) differ too.
  - `local r=(#x)`: the `#x)` starts a comment in zsh, which reads the array on
    to a later `)`; here it is a word.  A function with that and
    `echo a (a;b) (a b)` after it is so no parse error in zsh nor on main
    (which took any `(a;b)` for a word), but is one here.
  - A value's `)` that closes nothing is a bad pattern in zsh, matched as text
    here: `p='1|b)'; [[ x = ${~p} ]]`, `p='b)'; ${x:#${~p}}`; so is a value's
    unclosed `(` in [[ ]] and case (`[[ $s == ${~:-(a} ]]`).  Of p1.txt's
    3,000 lines one is worse than main so: `setopt kshglob;
    p=')[[:space:](][^[:nope:]a]1'; ${a:#${~p}}` was a bad pattern there for
    its `(` in the bracket expression.
  - A `)` in a bracket expression inside a group closes the group for zsh's
    lexer, and what is left is a bad pattern: `${x/(b|a[)]c)/Q}`, `case b in
    (a[)]|b)`; here it is a member, as on main (but `case a in (a(b[)])
    print m;; esac` is a parse error here, no match on main, a bad pattern
    in zsh).  One line of 2,500 is worse
    than main (`${x/(*[[:space:])]|b)[]a][[:digit:](|]/Q}`, a bad pattern
    there for its last bracket expression).
  - An (i) or (I) index in a scalar with multibyte characters: zsh's
    assignment takes the character count for bytes and can cut a character in
    half (`s='é b ü'; s[(i)c]+=Q`); jfsh keeps characters, on purpose.  Main
    gave zsh's text by chance for `s='aéb ü c'; eval 's[(in:2:)\ ,3]=x'`.
  - `set -A s; "${s[0,2][@]:-u}"` is empty in zsh, `u` here.
  - `${${a[@]}[(r)]+s}` and an association's search with a bad pattern
    (which zsh tells once a key), and (Z:c:)'s comment in a group.
  - `setopt shglob; s[(r)$p]=Q` is a parse error in zsh, as `case '' in ()`
    is; jfsh takes both.  So `emulate sh; a[$#a,(r)$p]=(X Y)`, whose `$#a`
    is `0a` there, tells the index's error and assigns, where zsh reads
    nothing of it and main stopped at the error: one line of rv12's 3,000
    is worse than main.
  - `"${(@)"$a"}"` and `"${(A)"$a"}"` of an empty $a are no word in some of
    zsh's contexts, one here.
  - After an unclosed group's word, `echo zz(a|b & print s`, zsh's message
    comes before the job's number; here after it.
- Found in 20ee, as on main but where said:
  - A subscript's error where zsh goes on with another value: a lone operand
    is read after the error is looked at, so with `integer s=4` the index of
    `a[s[1+]]=Q` is 4 with the error told, 0 here (both have status 1).  With
    KSH_ARRAYS main took $s for `a[s[h[(i)k],9]]=Q` too, not seeing the
    error: worse than main there.
  - Worse than main, when a function in a subscript changes the parameter's
    type (62 of 4,900 lines): `f() { unset a; a=xy; (( 0 )) }; unset
    'a[f()]'` is an error in zsh, silent here; `f() { a=; (( 0 )) }; ((
    a[(rn:f():)?] = 7 ))` assigns there, an error here; `integer s=5; f() {
    unset s; s=xy; (( 1 )) }; printf -v 's[f()]' x` leaves `xy` there, `x`
    here.
  - Under SH_GLOB `a[(i)2]=Q` and `a[s[(i)x]]=Q` are parse errors in zsh,
    taken here.  The second failed on main and assigns now.
  - Worse than main, as zsh but for the status: the error of a flag's number
    (`$n` there is `$$` and an `n`) that zsh tells and forgets at the second
    bound, `$a[(n:$n:r)2,(r)?]`, fails the command here (main took $n's value).
    (n:…:)'s number is read before (b:…:)'s, whichever is first, and not at
    all without a search (`$a[(n:$n:)1]`, `h[(n::e)k]=1`, errors in zsh;
    nothing it would hold is run in either).
  - A `[[ ]]` whose left side is a search with a bad (n:…:) number tells the
    error and leaves status 0, zsh 1: `s=2341; ( [[ 's[(in:1+:)x]' -eq 5 ]] );
    print $?`, as on main.  With `(in:$i:)` and `-eq 1` main's was 1: worse
    than main in the status there.  The line is given up in each.
  - An element whose own text reads the element (`a[1]='a[f($(cmd))]'; ((
    a[1] ))`) runs the command 255 times before the recursion ends, zsh 254
    (128 for `a[1]='a[a[$(cmd)]]'`).
  - `LINES`, `KEYTIMEOUT`, `LISTMAX` and `FUNCNEST` are integers in zsh, whose
    values are evaluated as they are assigned; plain parameters here.
    $FUNCNEST's text is evaluated at each call.
  - A `((` that zsh reads to the end of the input finding no end
    (`(( ${x ))`, or a `[` with no pair and a quoted `)`) is a parse error
    there; here one that a `))` ends by its parentheses is evaluated, an error
    of arithmetic with the lines after it run.
  - TYPESET_TO_UNSET, on in sh and ksh: `typeset -A h; (( h[k] = 3 ))` stores
    nothing in zsh, a quirk; here the key.
  - zsh runs the substitutions of an association's key twice for `op=` and
    `++` of a quoted text (`let 'h[$(cmd)]++'`); here once.
  - A read-only association takes a new key in zsh's arithmetic; refused
    here.
  - `eval '(( h[(]=1 ))'` is `not an identifier: h[(]` here, a parse error in
    zsh and main (status 1 in each, nothing assigned).
  - `(( h[\)\(]=1 ))` and `(( h[\(]=1 ))` are commands in both, but zsh takes
    `h[(]=1` for an assignment with status 0 where here it is a parse error
    (worse than main in the status; nothing is assigned in any).
  - (Traps) A foreground pipeline runs a CHLD trap now and then: `trap 'echo
    c' CHLD; repeat 40; do true | true; sleep .01 | cat; done` prints a `c`
    for 23 of 480 (main 28, zsh none), under load.  So at times
    TrapsM14Review.ChldTrapForStagesOfAPipelineRunInTheShell fails.
  - `i[0,0,3]+=7` of an integer adds in both, and zsh also tells an error.
  - Under NO_UNSET, `y=$(( nn[(w)…]-- ))` has status 1 here, 0 in zsh.
  - `let 'a[…]'` after an index's error that zsh told has status 1 here, 0 in
    some of zsh's (`let 's[(in:$n:)z]'`).
  - The order of an association's keys and values (`(( ++h[(I)*] ))`'s
    message), and `typeset -i10 SHLVL` for zsh's `-i`.
- Found in 20ff, as on main but where said:
  - While the shell is leaving, a stage `{ /usr/bin/false; } | cat` has
    $pipestatus `1 0` here, `0 0` in zsh.
  - A subshell inside a trap that sets an EXIT trap of its own runs it here,
    as main does; zsh only after an `exit`, and not at all while the shell is
    leaving (`trap '( trap "rm f" EXIT; : )' EXIT`).  Left on purpose: a
    cleanup would be lost.  So for a TRAPEXIT in such a subshell; one that a
    `$(…)` inherits runs in zsh, not here.
  - $? is sometimes -2 or -3 in zsh in what an `exit` in a ZERR or DEBUG trap
    runs, the negative status dotrapargs uses; here the last command's.
  - With a DEBUG trap that exits, a zshexit hook's commands run the trap too
    (main ran no hook there): of `q() { exit 4 }; trap 'q; print t' DEBUG` the
    `print t` then runs here, not in zsh, and an EXIT trap that such a DEBUG
    trap sets runs again after the hook (twice on main too, once in zsh; in a
    function twice in zsh as well).
  - With `set -e`, an `exit` in a TRAPxxx function for INT, ZERR or EXIT inside
    a function leaves zsh with neither the EXIT trap nor zshexit; here both
    run, as on main.
  - `TRAPUSR1() { ( kill -USR1 $sysparams[pid] ) }` runs itself again in each
    subshell without end (don't try it without a watchdog); once in zsh.
  - `kill -TERM` of itself ends an interactive shell reading stdin; zsh
    ignores it.
  - `command zz*` or `builtin zz*` whose glob fails, last in a subshell, is
    status 1 here, 0 in zsh; `command {a,b}*` where one of the two fails
    differs in what is told.
- Found in 20gg, as on main but where said:
  - From round 4's review:
    - A member that runs after a `return 0` in a chain and fails with an
      error leaves a subshell around the function with 0, zsh's with 1:
      `readonly R=1; f() { return 0 && R=2 }; ( f )`, and under `set -u`
      `return 0 && [[ -n $nope ]]` (exec_left_chain hands back the status
      without storing it in return_val; main gives 0 with no message).
    - A loop whose condition ran `return N` hands back 0, so a `!` around it
      gives 1, zsh 0: `f() { ! while return 3; do :; done }`.  exec_while
      should give return_val (exec_left_chain works around it).
    - A `{ … } always { … }` reached in a chain after a `return` or `break`
      doesn't run its `always` block, zsh's does (exectry clears retflag):
      `f() { return 0 && { x=1 } always { x=6 } }` leaves x alone.
    - Worse than main: 11 random scripts in which a TRAPxxx's `return N` or a
      ZERR trap acts within several nested constructs.  Several give N where
      zsh and main give 1; after a WINCH trap's return in a `wait` one gives
      156 for 0; in a USR2 list trap one has another $?.
  - Traces that differ from zsh's:
    - After an assignment whose value ran a traced function, zsh repeats PS4
      before an external command's words (its doneps4).
    - `h=([k]=v)` has marker bytes there (`$'\M-"'`), and the `]=` of
      `typeset -A k=([a]=b)` goes to stderr by itself.  Not copied.
    - `private z=1` is `'z=1'` in zsh; a builtin given a bad option isn't
      traced there; command_not_found_handler's body isn't (its stderr's
      copy is closed).
    - `typeset x=$(a) $(b)`: plain words are expanded before the assignments
      here, as they stand in zsh, so what they run is traced in another order.
    - Where pending text is repeated by an external command with redirections
      inside a `$(…)`, or by `x=$( ( … ) 2>&1 )`; a quote under RC_QUOTES.
    - `[[ "a b" -eq 1 && x ]]`: after the math error zsh takes 0 and goes on to
      the right side, which can print; here it stops.
  - `f() { /bin/echo a >${y:?no}; print after }; f; print more`: the child
    alone fails in zsh; here the shell, which expands the target, goes on
    in f but ends the script after it.
  - A redirection that fails after the command's stderr was redirected
    (`print b 2>r1 >/nosuch/y`) says so in r1; zsh, which puts the
    descriptors back first, on the shell's stderr (or, for a command it
    forked, nowhere).
  - `${""x}` is `${x}` in zsh, whose quotes just vanish (so are `${""1}`,
    `${""$}` and `${''}`), `bad substitution` here; `${""-d}` and `${""#x}`
    are read as `${-d}` and `${#x}` there, as operators on nothing here.
  - `coproc x=1 <<<h; cat <&p` never ends: the assignment with a redirection
    alone, as a coprocess, keeps its pipe open.
  - Two signals that arrive together, or while one's trap waits: zsh runs
    the traps in the order the signals came, here by their numbers.  So after
    TERM, then INT, both traps with `return N`, N is TERM's there, INT's here.
  - `{ false } always { … }` at a script's top under ERR_RETURN, or ended by a
    trap's `return N`: zsh leaves without the `always` block, which runs here.
    Kept, as no cleanup is lost.
  - `until break && ! cmd; do …; done` is 1 in zsh, 0 here.
  - Under LOCAL_LOOPS a `break` or `continue` that can't leave its function is
    told in another order, or once more, in some chains.
  - After a real Ctrl-C in the word of a `case`, `for` or `[[ a -eq b ]]` that a
    TRAPINT's `return N` then ends, the status is mostly 0 or 1 in zsh, N or
    130 here; `b || ! x=3 >file` after b's trap returned gives 2 there.
  - With the shell's stderr closed (`exec 2>&-; set -x`) zsh leaves with 1,
    for the traces it couldn't write.
  - A loop around `vared` that a TRAPINT's `return N` ended: `while` and
    `repeat` give 1 in zsh (its editor drops breaks, and those loops look at
    errflag first), N here.
  - `set -e; zshexit() { false; print z }` runs `print z` in zsh when the
    `exit` came in the condition of an if, `!`, `&&` or `||` (noerrexit is
    still set); here the hook ends at the `false`.
  - A function's TRAPEXIT that a `$(…)` in it inherits runs there too in zsh.
  - `typeset -x ARGC; f 1 2`: a command in f has ARGC=0 in its environment in
    zsh, 2 here; `local -h ARGC=5` hides the special there, not here.
  - `"${"${(Pk)n}"}"` with `n='a[(r)*b]'` is the value in zsh, the index here:
    worse than main, which had the value everywhere; without the outer quotes
    or `${ }` zsh has the index too.
  - `${#a[(R)x]}` of an empty array is 1 in zsh (0 in double quotes, and the
    value empty in both): no one place here to take it from.
  - `[[ -v h[(n:$(cmd):r)1] ]]` runs cmd in zsh as here, and says `empty
    string`; the status of the -c line is then 0 there, 1 here.
- Found in 20z, as on main (what subshells return and how functions, `always`
  blocks and hooks end while the shell leaves, `exit` in a TRAPxxx function,
  a hangup during `f | cat`: done in 20ff):
  - From round 3's review:
    - zsh's exectry returns `lastval ? lastval : errflag`: after a
      `${x?}` in an always block with nothing failing before it, the
      status is ERRFLAG_HARD's value, 4 (`{ { : } always { : ${x?a} } }
      always { TRY_BLOCK_ERROR=0 }; print after $?` is `after 4`, and
      `eval '{ : } always { : ${x?a} }'` leaves 4); jfsh's is 1 (main's
      0).  An artefact of zsh's flags, not copied.
    - `trap 'trap "echo inner" EXIT; exit 2' EXIT` as a -c string that
      ran off its end: zsh's real zexit from the trap runs the new EXIT
      trap (`inner`); jfsh runs one EXIT trap only (as main).
  - From round 2's review:
    - `( : ${u?x} )` as a -c string's last command (run in place of the
      shell): zsh runs zshexit there (`zx 1`), jfsh doesn't.
  - From round 1's review, as on main:
    - After `${x?}` in a trap run at the interactive prompt (`trap ':
      ${y?b}' USR1; kill -USR1 $$`), the line ends in both; $? is then 0 in
      zsh, 1 in jfsh (now also when the trap's `${x?}` is in a sourced
      file, which main went on after; zsh then names the file's line 2
      when the trap is a command string, a quirk).
    - `f() { exit 3 }; { f } always { :; }` in a login shell: $? in the
      logout files is 0 in zsh, 3 in jfsh.
  - In a pty (a login shell, `+o globalrcs`), zsh at an idle ZLE prompt
    with TMOUT set timed out (status 14) in some runs and not within 9 s
    in others, and never without ZLE; jfsh with ZLE always does, as main.
    Not looked into (zsh's idle test reads the terminal's access time).

### R. System 1 router and LLM agent (jfsh-specific track)

**Routing**
- **Ordering:** route **after** a cheap local check, so lines that obviously run are not
  sent to a model:
  - the first word is a builtin, function, alias or `PATH` executable;
  - or the line contains shell syntax (pipes, redirections, assignments).
  The Python side already has a "known-command cascade"; mirror it.
- **Heuristic router:** stop shelling out to `zsh -n` through `system()` (bugs B42, B66). Once
  jfsh's own parser works, use `Parser` in syntax-check mode.
- **Recovery and failure handling:**
  - a manual override: a prefix to force each verdict (e.g. `,question` → agent and
    `\cmd` → run, or a configurable key binding);
  - "did you mean to ask the agent?" recovery when a RUN-routed line fails with exit 127;
  - backoff or a circuit breaker when jeff-server or JEV is down (bug B43).
- **Builtins:** `jfsh-router [on|off|status|threshold N|backend jeff|jev|heuristic]` and
  an `explain` mode that prints the verdict and confidence for a line without running it.

**Agent**
- **Streaming:** finish streaming for Anthropic (SSE) and Ollama (NDJSON)
  [anthropic/stream], [ollama/stream]. `parse_sse_chunk` and `parse_ndjson_chunk` are
  implemented and tested; only the curl write-callback plumbing is left. Copy the OpenAI
  backend's `StreamState`/`LineSplitter` pattern.
- **Shell context:** give the agent `$PWD`, the last command, its exit status and
  (opt-in) its last N lines of output, plus `uname`, `$SHELL` and the history tail.
- **Proposing commands:** the agent may answer with a command. Show it highlighted and
  ask `Run? [y/N/e(dit)]`; on edit, push it into the editor buffer. Never run commands
  without confirmation. Record an agent-run command in history as the command itself.
- **Builtins:**
  - `agent reset` (clear the conversation), `agent model NAME` and `agent provider NAME`;
  - `agent history`;
  - reading provider config from `~/.config/jfsh/agent.toml` as well as the environment.
- **Requests:** send the configured `temperature`, `top_p` and `seed` (bug B47) and the
  OpenRouter attribution headers (bug B48).
- **Timeouts:** use a connect timeout plus an inactivity timeout for streams instead of
  a 30-second total timeout (bug B46).
- **Ctrl-C** while streaming aborts the request (`CURLOPT_XFERINFOFUNCTION` checking a
  flag) and keeps the shell alive.
- Call `curl_global_init` once at startup.

### Testing

- Parser tests that assert bytecode for every construct: `tests/parser_test.cpp` covers
  what M1 parses; extend it as constructs land.
- Executor tests that run scripts through `exec_string` and capture stdout/stderr/exit
  status: `tests/exec_test.cpp` has the in-process helper (`Shell::run`, fds 1 and 2
  redirected to temp files); extend it per milestone.
- A zsh compatibility corpus: `tests/compat/*.zsh` scripts run under both `zsh` and
  `jfsh`, with their outputs compared. Generate expected outputs from zsh in CI.
  Since 20a: `tests/compat_test.cpp` runs them against zsh 5.9's recorded output
  (`make compat-regen` records it), and `tests/ztst_runner.cpp` runs zsh 5.9's own
  `Test/*.ztst` (vendored in `tests/ztst/zsh-5.9/`) with the skip list
  `tests/ztst/skip.txt`; both in `make test-jfsh`, alone with `make test-jfsh-compat`.
- Interactive tests: drive the editor through a pty (`forkpty`) and assert on screen
  output. Since M9, `tests/editor_test.cpp` does this in process (an `Editor` on a pty
  plus a small terminal emulator) and `tests/interactive_test.cpp` with the binary.
- The two former `DISABLED_` tests (`GlobPatternMatch.BracketExpressions`,
  `Lexer.SubstitutionsStayOneWord`) are enabled since M3.
- `tests/compound_test.cpp` covers M4 end to end, and `tests/cond_test.cpp` and
  `tests/math_test.cpp` cover M5; their expected outputs were checked against zsh 5.9
  (`zsh -f`).
- `tests/jobs_test.cpp` covers M6 in-process; `tests/interactive_test.cpp` runs the
  `jfsh` binary in a pty (`forkpty`) and drives Ctrl-Z, Ctrl-C, `fg`/`bg`, job notices,
  traps at the prompt and the exit checks with keystrokes. Expected output is zsh 5.9's
  (`zsh -f -i`). That is the start of the "interactive tests" item above.
- The suite passed under ASan + UBSan + LeakSanitizer on Linux when M6 landed (scratch
  build with `-fsanitize=address,undefined`, clang 20).
- `tests/shell_fixture.h` holds the in-process `Shell`/`TempDir` helpers shared by
  `exec_test.cpp`, `subst_test.cpp` and `compound_test.cpp`.
- Run the suite under ASan/UBSan in CI. jfsh's Debug build has no sanitizer flags yet,
  although the top-level build does. (The suite passed under ASan + UBSan + LeakSanitizer
  when M1 landed, using a scratch build with `-fsanitize=address,undefined`.)
- When M9 landed the whole suite (448 tests) passed under ASan + UBSan on macOS (Apple
  clang, Debug, scratch build). Homebrew's clang 23 couldn't build it on that machine
  (its libc++ headers don't find the SDK's), and g++ has no ASan on macOS.
- On macOS under ASan + UBSan (checked when M5 landed), every test passes except
  `Subst.ProcessSubstitutionIsLeftToTheExecutor`, and that one only in a full run: alone,
  or with any single other test left out, it passes, and it passes in the plain Debug
  build. When it fails, the shell's forked children die with SIGKILL before they run
  (`cat` exits 137, `<(…)` and `$(…)` produce nothing), with no sanitizer report. It is not
  an fd leak, zombies, the working directory or ASan's quarantine size; the cause is still
  unknown.
- In 20aa (2416 tests, macOS, Apple clang, ASan + UBSan, `-O1`): one report, in none of that
  phase's code: net_tcp.cpp's bin_ztcp reads gethostbyname()'s h_addr_list, whose pointers
  macOS leaves unaligned (lines 226 and 229, ModulesM11Review.ZtcpMessages).  The other tests
  that fail there do so for the build: the two Benchmarks and, at its 15 seconds,
  A05execution #23 and #27 by time (with `--timeout 120` all of A05 passes), and RunHelp by
  a sanitizer's warning on stderr.  The shell needs more stack there: a test's thread has
  512 KB, which the instrumented frames use up (`substitutions nested too deeply`), so the
  build included p20aa/bigstack.h, and ran under `ulimit -s 65000` with
  `detect_stack_use_after_return=0` (stack_low() reads the frame's address).
  ProcessSubstitutionIsLeftToTheExecutor passed.

---

## Part 2 — Bugs in the current implementation

Severity:
- **Critical:** breaks basic use, or will as soon as the code is wired up.
- **High:** wrong results or a crash in a reachable path.
- **Medium:** incorrect but survivable.
- **Low:** cosmetic or a latent issue.

### Critical

| ID | Location | Bug | Evidence |
|---|---|---|---|
| B4 | `src/core/jobs.cpp:18` | On an empty table, `find_free_slot()` returns `mTable.size()` (0), so the first job gets id 0. Id 0 means "free slot", so that job is invisible to `get()`, `for_each()`, notifications and `reap()`. | **confirmed**: first `alloc` → id 0, `get(0)` = missing |

### High

| ID | Location | Bug | Evidence |
|---|---|---|---|
| B10 | `src/lexer/lexer.cpp:192` | Fd-number prefixes are not part of the redirection: `2>&1` lexes as word `2`, redir `>&`, word `1`, so `2` becomes a command argument. | code reading |
| B13 | `src/core/params.cpp:83` | Shell assignments now go through `set_scalar`, which updates the right scope and enforces readonly. The lower-level `assign()` still writes into the innermost scope, ignores `PM_READONLY`, and with `flags` 0 makes the parameter `PM_SCALAR` even for an integer or array value; `typeset`/`local`/`export` (M7) must not use it for plain updates. | code reading |
| B66 | `src/router/router.cpp:22`, `src/main.cpp:670` | A router check that couldn't run is read as "not shell", so ordinary commands go to the agent. When fds run out (an interactive shell at `ulimit -n` 12–13 with fds 3–9 in use), `HeuristicRouter`'s `system("zsh -n -c …")` fails (-1, or 127 from the shell it started), and every result other than 0 becomes `Agent`. At 12, `sleep .1 &` prints `jfsh: agent error: model 'llama3' not found`. At 13 the agent's libressl prints `Auto configuration failed` and calls `exit(1)`, which ends the interactive shell; zsh survives. Fix: route to `Run` when the check could not run (`system` returning -1, or 127 / a signal from the child) and when a model backend errors, and only route to `Agent` on a real "not shell" verdict. B42's in-process `Parser` check would remove the fork altogether. | M19a review round 6 (pty probe, `scratchpad/rv19f/pp3.py`) |
| B44 | `src/main.cpp:134`, `src/agent/provider.cpp:30` | `ProviderConfig::from_env()` picks the default model **before** `--provider` is applied, so `--provider anthropic` with no `--llm-model` sends `llama3` to Anthropic. An unknown `JFSH_PROVIDER` leaves the kind at its default silently. | code reading |

### Medium

| ID | Location | Bug | Evidence |
|---|---|---|---|
| B42 | `src/router/router.cpp:20` | `HeuristicRouter` runs `system("zsh -n -c …")` for **every** line, which costs a fork plus exec of `/bin/sh` and `zsh`. If zsh isn't installed, `system` returns 127 and **every line is routed to the LLM**. `zsh -n` also accepts most natural language (`what is ls`), so only lines that happen to be invalid syntax, such as an unbalanced apostrophe in `what's ls`, reach the agent. | code reading |
| B43 | `src/router/jeff.cpp:83`, `src/router/jev.cpp:111` | When the service is down, each line waits for the full timeout (1 s for jeff, 10 s for JEV), prints a warning and falls back. There's no backoff, so the shell becomes unusable. JEV also sends `Authorization: Bearer ` with an empty key. | code reading |
| B45 | `src/agent/provider.cpp:35`, `include/jfsh/agent/provider.h:43` | The default Anthropic model `claude-opus-4-7` (in `from_env()` and the `default_anthropic` default argument) is outdated; it should probably be `claude-opus-5-5`. | code reading |
| B46 | `include/jfsh/agent/provider.h:37` | `timeout_ms = 30000` is applied as `CURLOPT_TIMEOUT_MS`, a **total** transfer limit, so any streamed answer longer than 30 s is cut off. | code reading |
| B47 | `include/jfsh/agent/provider.h:25` | `temperature`, `top_p` and `seed` in `ModelParams` are never sent to any provider. | code reading |
| B48 | `include/jfsh/agent/openrouter.h:24` | The `HTTP-Referer`/`X-Title` headers the header comment promises are never sent. `OpenAIBackend::http_post` supports `extra_headers` (`src/agent/openai.cpp:92`), but `OpenRouterBackend` never passes any, and `chat_stream` makes its own curl request (`openai.cpp:187`) with no way to add headers, so both paths need it. | code reading |
| B59 | `src/lexer/lexer.cpp:126`, `:192` | Redirection lexing is incomplete. `read_token` routes `&>` to `read_redir('&')`, but it has already consumed the `>`, so `&>file` lexes as a bare `&` redirection and `&>>` as `&>` followed by `>`. `>&-`/`<&-` lex as `>&` plus a word `-`, and `>>\|` is split. Conversely, any `<`/`>` followed by `<`, `>`, `\|`, `&` or `-` is kept as one token, so invalid pairs like `<-`, `><` and `>-` are accepted. | code reading |

### Low

| ID | Location | Bug |
|---|---|---|
| B49 | `src/agent/agent.cpp` | The non-streaming path of `Agent::handle` prints a newline even when the request failed. |
| B51 | `include/jfsh/core/param.h:63` | It uses `std::unique_ptr` without `#include <memory>` and only compiles through `types.h`. |
| B56 | `cmake/CompilerOptions.cmake` | Release builds use `-march=native`, so binaries only run on CPUs like the build machine's. simdjson already dispatches at runtime. `-Wno-unused-parameter` is still on "for the stub phase". |
| B57 | `src/main.cpp` | `curl_global_init` is never called, and the HTTP code relies on `curl_easy_init`'s implicit, non-thread-safe init. |

### Fixed

| ID | Fixed by |
|---|---|
| B53 | M10: `ExecContext` owns the `ModuleManager`; a module not compiled in is looked for as `NAME.so` in `$module_path` (default `JFSH_MODULE_DIR`). |
| B5 | M9: with APPEND_HISTORY only the entries not yet in `HISTFILE` are appended. |
| B25 | M9: the editor moves by UTF-8 character and measures widths with `wcwidth()` (`src/core/utf8.cpp`). |
| B26 | M9: the prompt is expanded once per line; each refresh redraws from the prompt's first row, wrapping rows itself. |
| B27 | M9: the terminal width is read on every refresh, and the editor redraws after a SIGWINCH. |
| B28 | M9: completion replaces the word at the cursor, found by a shell-aware tokenizer; the engine is wired in. |
| B34 | M9: numeric prompt arguments (`%1~`, `%2d`, `%-1/`, `%3c`, `%2m`). |
| B35 | M9: `%F{…}`/`%K{…}` take names, 0–255 and `#rrggbb`; `%B %U %S` work; unknown escapes expand to nothing. |
| B36 | M9: `%~` replaces `$HOME` only at a component boundary. |
| B37 | M9: `%h`/`%!` are the history number (`$HISTCMD`). |
| B39 | M9: the history file's EXTENDED_HISTORY lines and `\`-continued multi-line entries are read; `sync()` reads only what is new. |
| B40 | M9: HIST_NO_STORE drops `history`/`fc -l` lines and no longer skips the duplicate checks. |
| B52 | M9: command completion lists executables only, each once, sorted; file completion hides dotfiles unless asked and adds `/` to directories. |
| B54 | M9: without a terminal the prompt goes to stderr. |
| B55 | M9: re-checked on macOS: no duplicate-library warnings once `jfsh_tests` stopped naming `jfsh_history` (which `jfsh_exec` brings). |
| B58 | M9: HIST_IGNORE_ALL_DUPS drops the older copy and keeps the new one. |
| B61 | M9: the prompt reads `$HOME` and `$PWD` from the shell's parameters. |
| B6 | M7: `HistoryManager::lookup(0)` finds nothing instead of reading past the end. |
| B32 | M8: `parse_invocation` rejects unknown options, `-c`/`-o` with no argument, and unknown `--router`/`--provider` values. |
| B38 | M8: the interactive loop reloads `PS1`/`PROMPT` and friends before every prompt. |
| B19 | M7: every builtin is real, or prints `not implemented` and returns 1. |
| B20 | M7: `cd` reports errors as zsh does and keeps `$PWD`/`$OLDPWD`. |
| B21 | M7: `zpty` is registered (as `not implemented`). |
| B50 | M7: the option table is generated from zsh 5.9; `Options.TableIsInIndexOrder` checks every row sits at its index. |
| B63 | M7: the signal self-pipe sat on fds 3/4, so `exec 3<file` closed its read end and the next SIGCHLD killed the shell with SIGPIPE; it now lives on fds ≥ 10. |
| B64 | M7: a redirection whose new fd landed on the target number itself (`3<<<x` with fd 3 closed) closed it again; it is moved off first. |
| B65 | M7: a reserved word as a redirection target (`< in`) and `cmd & ;` were parse errors. |
| B1 | M0/M1: parser and executor share the prefix layout documented in `wordcode.h`. |
| B2 | M0: `exec_string` lexes, parses and executes. |
| B3 | `StringInputSource`/`FileInputSource::unget(-1)` are no-ops; regression test `Lexer.TrailingOperatorAtEofTerminates`. |
| B4 | M2: `JobTable::find_free_slot` reserves slot 0 so the first `alloc` returns id 1. |
| B9 | `Parser::parse` fails on leftover tokens and on an empty error message. |
| B10 | M2: the lexer bakes the one-digit fd prefix into the `TK_REDIR` token (`2>`, `0<`, `2>&1`); `12>f` is the word 12 and `>f`, as in zsh. |
| B11 | M4: `{ … }` is a brace group run in the current shell; function definitions are `name ()` / `function name`. |
| B12 | External commands use `execve` with `make_envp()`, which now emits each name once with its innermost value. |
| B22 | M2/M6: one handler for every caught signal sets a bit in a lock-free atomic pending set and writes a byte to the self-pipe; the executor drains it, reaps and runs traps between commands (`Executor::handle_signals`). |
| B14 | M6: foreground jobs under job control are waited for with `WUNTRACED`; a stopped one is recorded as a job and the shell takes the terminal back. |
| B16 | M6: setting a trap installs the handler (`SignalManager::install`), and traps run between commands; SIGKILL/SIGSTOP are recorded but not installed. |
| B17 | M6: `SignalManager::kill_job` refuses `pgid <= 1`; jobs without a process group of their own are signalled pid by pid. |
| B23 | M6: an interactive shell has its own process group and the terminal, and catches or ignores the job-control signals, so Ctrl-C stops the command (and the command line), not jfsh. |
| B24 | M6: Ctrl-C in the line editor drops the line (at PS2, the whole command). |
| B29 | M6: the editor ends the read on EOF, a read error or a hung-up terminal instead of looping. |
| B33 | M6: ERR_EXIT is applied by the executor, with zsh's exemptions; the REPL no longer exits on every failed line. |
| B41 | M6: removing a job promotes the previous one, killed processes give `Signalled`, `exit_status` honours PIPEFAIL, and changed jobs are reported whatever their flags. |
| B8 | M3: the lexer keeps `$(…)`, `${…}`, `$((…))`, backquotes, `$'…'`, brace expansions, `(…)` glob groups, `<lo-hi>` and `name=(…)` inside one word. |
| B30 | M3: `CompiledPattern` implements `[…]`, escapes and groups; `glob_expand` walks every `/`-separated segment. |
| B62 | M3: `Lexer::read_heredoc` threw away the rest of the line after `<<EOF`, newline included, so `cat <<EOF \| x` lost `\| x` and the command after the body became extra arguments. Bodies are now read when the lexer reaches the newline. |
| B60 | M2: `par_redir` consumes the target word and emits `WC_REDIR + WC_STRING`, so redirections no longer turn their target into an argument. |
| B7 | M4: wherever the parser expects words (`for … in` lists, `case` patterns and subjects, `repeat` counts, anonymous function arguments, command arguments), it takes a reserved word as a word, so keywords only act in command position. |
| B18 | M4: `break N` / `continue N` unwind N loops through `ExecContext::break_level` and `continuing`; `loop_depth` reports a `break` outside any loop. |
| B15 | M5: `OptionState::find` tries the exact name first and only then strips `no`, reporting the negation through an out-parameter. |
| B31 | M4: stdin mode gathers lines until `is_incomplete()` says the command is whole, so constructs that span lines work and a line longer than the 4096-byte buffer is no longer split into two commands. |
