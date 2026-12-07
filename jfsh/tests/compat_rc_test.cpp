// M18: .zshrc compatibility.  A corpus of real-world .zshrc lines
// (oh-my-zsh, prezto, starship, powerlevel10k), written to a file with
// lines that print the state they leave, is run by the jfsh binary as a
// script (`jfsh -f`, in `/`, the C locale); each expected output is zsh
// 5.9's (`zsh -f` on the same file).  The corpus also parses (`-n`) and
// zsh-compat-check finds nothing in it; the checker's own findings and
// usage are tested on files of their own.

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::TempDir;
namespace sf = s::filesystem;

struct Proc {
  int rc;
  str out;   // stdout and stderr
};

// Runs the jfsh binary with `args` in `/`, with a plain environment and
// `env` added (in place of the plain one's PATH and the like).
Proc jfsh(const vec<str>& args, const vec<str>& env = {}) {
  TempDir io;
  sf::path out_path = io.path / "out";
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open("/dev/null", O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(out, 2);
    if (::chdir("/") != 0) _exit(126);
    vec<str> all{"jfsh", "--norouter", "--no-zsh-compat-rc"};
    all.insert(all.end(), args.begin(), args.end());
    vec<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    vec<str> envs = env;
    for (str def : {"PATH=/usr/bin:/bin", "LC_ALL=C", "TERM=dumb"}) {
      str key = def.substr(0, def.find('=') + 1);
      if (s::none_of(env.begin(), env.end(), [&](const str& e) { return e.starts_with(key); }))
        envs.push_back(def);
    }
    vec<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  s::ifstream f{out_path};
  return {WIFEXITED(st) ? WEXITSTATUS(st) : -1, str(s::istreambuf_iterator<char>(f), {})};
}

// zsh-compat-check run by the jfsh binary.
Proc compat_check(const vec<str>& args, const vec<str>& env = {}) {
  vec<str> all{"-f", JFSH_COMPAT_CHECK, "-s", JFSH_BINARY};
  all.insert(all.end(), args.begin(), args.end());
  return jfsh(all, env);
}

// The .zshrc lines, the lines that print what they set, and zsh's output.
struct Corpus {
  const char* rc;
  const char* check;
  const char* expected;
};

// oh-my-zsh: a default ~/.zshrc, then what oh-my-zsh.sh, its lib/ files
// (history, key bindings, completion, theme-and-appearance, git) and the
// robbyrussell theme do.
const Corpus OHMYZSH{
    R"zsh(HOME=/h HOST=myhost.example.com
export ZSH="$HOME/.oh-my-zsh"
ZSH_THEME="robbyrussell"
CASE_SENSITIVE="true"
HIST_STAMPS="mm/dd/yyyy"
zstyle ':omz:update' mode reminder
zstyle ':omz:update' frequency 13
plugins=(git z sudo)
fpath=($ZSH/functions $ZSH/completions $fpath)
autoload -U compaudit compinit zrecompile
autoload -Uz is-at-least
SHORT_HOST=${HOST/.*/}
ZSH_COMPDUMP="${ZDOTDIR:-$HOME}/.zcompdump-${SHORT_HOST}-${ZSH_VERSION}"
is_plugin() {
  local base_dir=$1
  local name=$2
  builtin test -f $base_dir/plugins/$name/$name.plugin.zsh \
    || builtin test -f $base_dir/plugins/$name/_$name
}
for plugin ($plugins); do
  is_plugin "$ZSH" "$plugin" || loaded+=("missing:$plugin")
done
setopt extended_history hist_expire_dups_first hist_ignore_dups hist_ignore_space hist_verif)zsh"
    R"zsh(y share_history
[ -z "$HISTFILE" ] && HISTFILE="$HOME/.zsh_history"
[ "$HISTSIZE" -lt 50000 ] && HISTSIZE=50000
[ "$SAVEHIST" -lt 10000 ] && SAVEHIST=10000
setopt auto_cd auto_pushd pushd_ignore_dups pushdminus
alias -g ...='../..'
alias -g ....='../../..'
alias -- -='cd -'
alias md='mkdir -p'
alias rd=rmdir
function d () {
  if [[ -n $1 ]]; then dirs "$@"; else dirs -v | head -n 10; fi
}
compdef _dirs d 2>/dev/null
zstyle ':completion:*:*:*:*:*' menu select
zstyle ':completion:*' matcher-list 'm:{[:lower:][:upper:]}={[:upper:][:lower:]}' 'r:|=*' 'l)zsh"
    R"zsh(:|=* r:|=*'
zstyle ':completion:*:*:kill:*:processes' list-colors '=(#b) #([0-9]#) ([0-9a-z-]#)*=01;34=0)zsh"
    R"zsh(=01'
zstyle ':completion:*' use-cache yes
zstyle ':completion:*' cache-path $ZSH_CACHE_DIR
autoload -U colors && colors
setopt prompt_subst
bindkey -e
autoload -U up-line-or-beginning-search
zle -N up-line-or-beginning-search
bindkey "^[[A" up-line-or-beginning-search
bindkey '^r' history-incremental-search-backward
bindkey -s '\el' 'ls\n'
autoload -U edit-command-line
zle -N edit-command-line
bindkey '\C-x\C-e' edit-command-line
function git_current_branch() {
  local ref
  ref=$(__git_prompt_git symbolic-ref --quiet HEAD 2> /dev/null)
  local ret=$?
  if [[ $ret != 0 ]]; then
    [[ $ret == 128 ]] && return
    ref=$(__git_prompt_git rev-parse --short HEAD 2> /dev/null) || return
  fi
  echo ${ref#refs/heads/}
}
__git_prompt_git() { echo refs/heads/main }
function git_prompt_info() {
  local ref=$(git_current_branch)
  echo "${ZSH_THEME_GIT_PROMPT_PREFIX}${ref}${ZSH_THEME_GIT_PROMPT_SUFFIX}"
}
PROMPT="%(?:%{$fg_bold[green]%}%1{➜%} :%{$fg_bold[red]%}%1{➜%} ) %{$fg[cyan]%}%c%{$reset_col)zsh"
    R"zsh(or%}"
PROMPT+=' $(git_prompt_info)'
ZSH_THEME_GIT_PROMPT_PREFIX="%{$fg_bold[blue]%}git:(%{$fg[red]%}"
ZSH_THEME_GIT_PROMPT_SUFFIX="%{$reset_color%} "
)zsh",
    R"zsh(print -r -- $ZSH $ZSH_THEME $plugins $SHORT_HOST:t $loaded
print -r -- ${ZSH_COMPDUMP:t:r}
print -r -- $fpath[1,2]
print -r -- ${(ok)functions[(I)(is_plugin|d|git_*|is-at-least|compinit)]}
print -r -- ${${(f)"$(setopt)"}[(r)*(hist|pushd|auto|share|prompt)*]}
setopt | grep -vE '^(norcs|nohashdirs)$' | grep -E 'hist|pushd|autocd|share|promptsubst' | s)zsh"
    R"zsh(ort | tr '\n' ' '; echo
print -r -- $HISTFILE $HISTSIZE $SAVEHIST
alias | grep -E "^(-|md|rd)=" ; alias -g | sort
zstyle -L ':omz:*'; zstyle -s ':completion:*:*:*:*:*' menu v; print -r -- $v
zstyle -a ':completion:*' matcher-list m; print -r -- $#m ${(qq)m[2]}
bindkey '^[[A'; bindkey '^r'; bindkey '\el'; bindkey '^X^E'
print -r -- ${(V)fg[red]} ${(V)reset_color}
print -r -- $(git_current_branch)
print -rP -- "$(git_prompt_info)" | od -c | head -3
(exit 1); print -rP -- $PROMPT | od -c | head -4
)zsh",
    R"zsh(/h/.oh-my-zsh robbyrussell git z sudo myhost missing:git missing:z missing:sudo
.zcompdump-myhost-5
/h/.oh-my-zsh/functions /h/.oh-my-zsh/completions
compinit d git_current_branch git_prompt_info is-at-least is_plugin
autocd
autocd autopushd extendedhistory histexpiredupsfirst histignoredups histignorespace histveri)zsh"
    R"zsh(fy promptsubst pushdignoredups pushdminus sharehistory)zsh" " \n"
    R"zsh(/h/.zsh_history 50000 10000
-='cd -'
md='mkdir -p'
rd=rmdir
....=../../..
...=../..
zstyle :omz:update frequency 13
zstyle :omz:update mode reminder
select
3 'r:|=*'
"^[[A" up-line-or-beginning-search
"^R" history-incremental-search-backward
"^[l" "ls^J"
"^X^E" edit-command-line
^[[31m ^[[00m
main
0000000  033   [   0   1   ;   3   4   m   g   i   t   :   ( 033   [   3
0000020    1   m   m   a   i   n 033   [   0   0   m      \n)zsh" "            \n"
    R"zsh(0000035
0000000  033   [   0   1   ;   3   1   m 342 236 234         033   [   3
0000020    6   m   / 033   [   0   0   m     033   [   0   1   ;   3   4
0000040    m   g   i   t   :   ( 033   [   3   1   m   m   a   i   n 033
0000060    [   0   0   m      \n)zsh" "                                        \n"
    R"zsh()zsh"};

// prezto: ~/.zpreztorc, init.zsh's pmodload, and its environment,
// history, directory, completion and editor modules.
const Corpus PREZTO{
    R"zsh(HOME=/h
zstyle ':prezto:*:*' color 'yes'
zstyle ':prezto:load' pmodule \
  'environment' \
  'terminal' \
  'editor' \
  'history' \
  'directory' \
  'utility' \
  'completion' \
  'prompt'
zstyle ':prezto:module:editor' key-bindings 'emacs'
zstyle ':prezto:module:prompt' theme 'sorin'
zstyle ':prezto:module:terminal' auto-title 'yes'
if [[ -s "${ZDOTDIR:-$HOME}/.zprezto/init.zsh" ]]; then
  source "${ZDOTDIR:-$HOME}/.zprezto/init.zsh"
fi
# init.zsh
autoload -Uz is-at-least && if ! is-at-least 4.3.11; then
  printf "prezto: old shell detected\n" >&2
fi
function pmodload {
  local -a pmodules pmodule_dirs locations
  local pmodule pmodule_location pfunction
  zstyle -a ':prezto:load' pmodule-dirs 'pmodule_dirs'
  pmodules=("$argv[@]")
  for pmodule in "$pmodules[@]"; do
    if zstyle -t ":prezto:module:$pmodule" loaded 'yes' 'no'; then
      continue
    fi
    locations=(${pmodule:+${ZPREZTODIR}/modules/$pmodule(-/FN)})
    zstyle ":prezto:module:$pmodule" loaded 'no'
  done
}
typeset -gU cdpath fpath mailpath path
path=(/usr/local/{bin,sbin} /usr/bin /bin /usr/bin $path[1,0])
export EDITOR='nano'
export VISUAL='nano'
export PAGER='less'
export LESS='-g -i -M -R -S -w -X -z-4'
if [[ -z "$LANG" ]]; then export LANG='en_US.UTF-8'; fi
zstyle -a ':prezto:load' pmodule 'pmodules'
pmodload "$pmodules[@]"
unset pmodules
zstyle -s ':prezto:module:prompt' theme 'prompt_argv'
setopt BANG_HIST EXTENDED_HISTORY SHARE_HISTORY HIST_EXPIRE_DUPS_FIRST HIST_IGNORE_DUPS HIST)zsh"
    R"zsh(_IGNORE_ALL_DUPS HIST_FIND_NO_DUPS HIST_IGNORE_SPACE HIST_SAVE_NO_DUPS HIST_VERIFY)zsh"
    R"zsh( HIST_BEEP
HISTFILE="${HISTFILE:-${ZDOTDIR:-$HOME}/.zsh_history}"
HISTSIZE=10000
SAVEHIST=10000
setopt AUTO_CD AUTO_PUSHD PUSHD_IGNORE_DUPS PUSHD_SILENT PUSHD_TO_HOME CDABLE_VARS MULTIOS E)zsh"
    R"zsh(XTENDED_GLOB
unsetopt CLOBBER
setopt COMPLETE_IN_WORD ALWAYS_TO_END PATH_DIRS AUTO_MENU AUTO_LIST AUTO_PARAM_SLASH EXTENDE)zsh"
    R"zsh(D_GLOB
unsetopt MENU_COMPLETE FLOW_CONTROL
zstyle ':completion::complete:*' use-cache on
zstyle ':completion:*:corrections' format ' %F{green}-- %d (errors: %e) --%f'
zstyle ':completion:*' format ' %F{yellow}-- %d --%f'
zstyle ':completion:*' group-name ''
zstyle -e ':completion:*:approximate:*' max-errors 'reply=($((($#PREFIX+$#SUFFIX)/3>7?7:($#P)zsh"
    R"zsh(REFIX+$#SUFFIX)/3))numeric)'
typeset -gA key_info
key_info=(
  'Control'      '\C-'
  'ControlLeft'  '\e[1;5D \e[5D \e\e[D \eOd'
  'Escape'       '\e'
  'Meta'         '\M-'
  'Backspace'    "^?"
  'Delete'       "^[[3~"
  'Up'           "$terminfo[kcuu1]"
)
for key in "${(s: :)key_info[ControlLeft]}"; do
  bindkey -M emacs "$key" emacs-backward-word
done
autoload -Uz promptinit && promptinit
prompt 'off'
)zsh",
    R"zsh(zstyle -L ':prezto:*'
print -r -- $prompt_argv $pmodules ${+pmodules}
print -r -- $path
typeset -p cdpath fpath mailpath path | sed 's/=(.*//'
print -r -- $EDITOR $LESS $HISTFILE $HISTSIZE
setopt | grep -vE '^(norcs|nohashdirs|interactive|monitor|shinstdin|zle|login)$' | sort | tr)zsh"
    R"zsh( '\n' ' '; echo
zstyle -s ':completion:*:corrections' format v; print -r -- $v
PREFIX=abcdefghij SUFFIX=x; zstyle -e ':completion:*:approximate:*' max-errors 'reply=($((($)zsh"
    R"zsh(#PREFIX+$#SUFFIX)/3>7?7:($#PREFIX+$#SUFFIX)/3))numeric)'; zstyle -a ':completion:*)zsh"
    R"zsh(:approximate:*' max-errors r; print -r -- $r
print -r -- ${(okv)key_info[(I)(Control*|Escape|Meta)]}
bindkey -M emacs '\e[1;5D'; bindkey -M emacs '\eOd'
print -r -- "[$PS1]" "[$RPS1]" $prompt_theme
)zsh",
    R"zsh(zstyle :prezto:module:terminal auto-title yes
zstyle ':prezto:*:*' color yes
zstyle :prezto:module:editor key-bindings emacs
zstyle :prezto:module:environment loaded no
zstyle :prezto:module:terminal loaded no
zstyle :prezto:module:editor loaded no
zstyle :prezto:module:history loaded no
zstyle :prezto:module:directory loaded no
zstyle :prezto:module:utility loaded no
zstyle :prezto:module:completion loaded no
zstyle :prezto:module:prompt loaded no
zstyle :prezto:load pmodule environment terminal editor history directory utility completion)zsh"
    R"zsh( prompt
zstyle :prezto:module:prompt theme sorin
sorin 0
/usr/local/bin /usr/local/sbin /usr/bin /bin
typeset -aUT CDPATH cdpath
typeset -aUT FPATH fpath
typeset -aUT MAILPATH mailpath
typeset -aUT PATH path
nano -g -i -M -R -S -w -X -z-4 /h/.zsh_history 10000
alwaystoend autocd autopushd cdablevars completeinword extendedglob extendedhistory histexpi)zsh"
    R"zsh(redupsfirst histfindnodups histignorealldups histignoredups histignorespace histsa)zsh"
    R"zsh(venodups histverify noclobber noflowcontrol pathdirs pushdignoredups pushdsilent p)zsh"
    R"zsh(ushdtohome sharehistory)zsh" " \n"
    R"zsh( %F{green}-- %d (errors: %e) --%f
3numeric
Control ControlLeft Escape Meta \C- \M- \e \e[1;5D \e[5D \e\e[D \eOd
"^[[1;5D" emacs-backward-word
"^[Od" emacs-backward-word
[%# ] [] off
)zsh"};

// starship: what `starship init zsh --print-full-init` prints (the
// binary is never run).
const Corpus STARSHIP{
    R"zsh(HOME=/h
# what `starship init zsh --print-full-init` prints, with the binary path
# made up (nothing here runs it)
zmodload zsh/parameter
zmodload zsh/mathfunc
zmodload zsh/datetime
__starship_get_time() {
    (( STARSHIP_CAPTURED_TIME = int(rint(EPOCHREALTIME * 1000)) ))
}
prompt_starship_precmd() {
    STARSHIP_CMD_STATUS=$? STARSHIP_PIPE_STATUS=(${pipestatus[@]})
    if (( ${+STARSHIP_START_TIME} )); then
        __starship_get_time && (( STARSHIP_DURATION = STARSHIP_CAPTURED_TIME - STARSHIP_STAR)zsh"
    R"zsh(T_TIME ))
        unset STARSHIP_START_TIME
    else
        unset STARSHIP_DURATION STARSHIP_CMD_STATUS STARSHIP_PIPE_STATUS
    fi
    STARSHIP_JOBS_COUNT=${#jobstates}
}
prompt_starship_preexec() {
    __starship_get_time && STARSHIP_START_TIME=$STARSHIP_CAPTURED_TIME
}
autoload -Uz add-zsh-hook
add-zsh-hook precmd prompt_starship_precmd
add-zsh-hook preexec prompt_starship_preexec
__starship_get_time && STARSHIP_START_TIME=$STARSHIP_CAPTURED_TIME
starship_zle-keymap-select() {
    zle reset-prompt
}
__starship_preserved_zle_keymap_select=${widgets[zle-keymap-select]#user:}
if [[ -z $__starship_preserved_zle_keymap_select ]]; then
    zle -N zle-keymap-select starship_zle-keymap-select;
else
    starship_zle-keymap-select-wrapped() {
        $__starship_preserved_zle_keymap_select "$@";
        starship_zle-keymap-select "$@";
    }
    zle -N zle-keymap-select starship_zle-keymap-select-wrapped;
fi
export STARSHIP_SHELL="zsh"
STARSHIP_SESSION_KEY="$RANDOM$RANDOM$RANDOM$RANDOM$RANDOM";
STARSHIP_SESSION_KEY=${STARSHIP_SESSION_KEY:0:16};
VIRTUAL_ENV_DISABLE_PROMPT=1
setopt promptsubst
PROMPT='$('/opt/starship/bin/starship' prompt --terminal-width="$COLUMNS" --keymap="${KEYMAP)zsh"
    R"zsh(:-}" --status="$STARSHIP_CMD_STATUS" --pipestatus="${STARSHIP_PIPE_STATUS[*]}" --c)zsh"
    R"zsh(md-duration="${STARSHIP_DURATION:-}" --jobs="$STARSHIP_JOBS_COUNT")'
RPROMPT='$('/opt/starship/bin/starship' prompt --right --terminal-width="$COLUMNS" --keymap=)zsh"
    R"zsh("${KEYMAP:-}" --status="$STARSHIP_CMD_STATUS" --pipestatus="${STARSHIP_PIPE_STATUS)zsh"
    R"zsh([*]}" --cmd-duration="${STARSHIP_DURATION:-}" --jobs="$STARSHIP_JOBS_COUNT")'
PROMPT2="$('/opt/starship/bin/starship' prompt --continuation 2>/dev/null)"
)zsh",
    R"zsh(print -r -- $precmd_functions / $preexec_functions
print -r -- $STARSHIP_SHELL ${#STARSHIP_SESSION_KEY} $VIRTUAL_ENV_DISABLE_PROMPT ${+STARSHIP)zsh"
    R"zsh(_START_TIME} ${(t)STARSHIP_CAPTURED_TIME}
print -r -- $widgets[zle-keymap-select]
[[ -o promptsubst ]] && echo promptsubst
print -r -- ${PROMPT[1,40]} "[$PROMPT2]"
(exit 3); true | false | true; prompt_starship_precmd; print -r -- ${+STARSHIP_DURATION} $ST)zsh"
    R"zsh(ARSHIP_CMD_STATUS $STARSHIP_PIPE_STATUS $STARSHIP_JOBS_COUNT ${+STARSHIP_START_TIM)zsh"
    R"zsh(E}
prompt_starship_preexec; print -r -- ${+STARSHIP_START_TIME}
(exit 2); prompt_starship_precmd; print -r -- ${+STARSHIP_DURATION} $STARSHIP_CMD_STATUS $ST)zsh"
    R"zsh(ARSHIP_PIPE_STATUS
add-zsh-hook -d precmd prompt_starship_precmd; print -r -- "[$precmd_functions]"
add-zsh-hook -D preexec 'prompt_*'; print -r -- "[$preexec_functions]" ${+preexec_functions}
)zsh",
    R"zsh(prompt_starship_precmd / prompt_starship_preexec
zsh 16 1 1 integer
user:starship_zle-keymap-select
promptsubst
$(/opt/starship/bin/starship prompt --te []
1 0 0 1 0 0 0
1
1 2 2
[]
[] 0
)zsh"};

// powerlevel10k: the instant-prompt preamble of ~/.zshrc, ~/.p10k.zsh as
// `p10k configure` writes it, and the instant prompt's own setup.
const Corpus POWERLEVEL10K{
    R"zsh(HOME=/h
XDG_CACHE_HOME=/nonexistent/cache
# Enable Powerlevel10k instant prompt. Should stay close to the top of ~/.zshrc.
if [[ -r "${XDG_CACHE_HOME:-$HOME/.cache}/p10k-instant-prompt-${(%):-%n}.zsh" ]]; then
  source "${XDG_CACHE_HOME:-$HOME/.cache}/p10k-instant-prompt-${(%):-%n}.zsh"
fi
instant="${XDG_CACHE_HOME:-$HOME/.cache}/p10k-instant-prompt-${(%):-%n}.zsh"
# From ~/.p10k.zsh, as `p10k configure` writes it.
'builtin' 'local' '-a' 'p10k_config_opts'
[[ ! -o 'aliases'         ]] || p10k_config_opts+=('aliases')
[[ ! -o 'sh_glob'         ]] || p10k_config_opts+=('sh_glob')
[[ ! -o 'no_brace_expand' ]] || p10k_config_opts+=('no_brace_expand')
'builtin' 'setopt' 'no_aliases' 'no_sh_glob' 'brace_expand'
() {
  emulate -L zsh -o extended_glob
  unset -m '(POWERLEVEL9K_*|DEFAULT_USER)~POWERLEVEL9K_GITSTATUS_DIR'
  autoload -Uz is-at-least && is-at-least 5.1 || return
  typeset -g POWERLEVEL9K_LEFT_PROMPT_ELEMENTS=(
    os_icon
    dir
    vcs
    newline
    prompt_char
  )
  typeset -g POWERLEVEL9K_RIGHT_PROMPT_ELEMENTS=(
    status command_execution_time background_jobs
  )
  typeset -g POWERLEVEL9K_MODE=nerdfont-complete
  typeset -g POWERLEVEL9K_ICON_PADDING=none
  typeset -g POWERLEVEL9K_PROMPT_ADD_NEWLINE=true
  typeset -g POWERLEVEL9K_MULTILINE_FIRST_PROMPT_PREFIX='%242F╭─'
  typeset -g POWERLEVEL9K_DIR_CLASSES=()
  typeset -g POWERLEVEL9K_VCS_BRANCH_ICON=' '
  typeset -g POWERLEVEL9K_SHORTEN_STRATEGY=truncate_to_unique
  local anchor_files=(.bzr .citc .git .hg .node-version go.mod package.json)
  typeset -g POWERLEVEL9K_SHORTEN_FOLDER_MARKER="(${(j:|:)anchor_files})"
  typeset -g POWERLEVEL9K_STATUS_ERROR_SIGNAL=true
  typeset -g POWERLEVEL9K_COMMAND_EXECUTION_TIME_THRESHOLD=3
  typeset -g POWERLEVEL9K_INSTANT_PROMPT=verbose
  typeset -g POWERLEVEL9K_DISABLE_HOT_RELOAD=true
  (( ! $+functions[p10k] )) || p10k reload
}
typeset -g POWERLEVEL9K_CONFIG_FILE=${${(%):-%x}:a}
(( ${#p10k_config_opts} )) && setopt ${p10k_config_opts[@]}
'builtin' 'unset' 'p10k_config_opts'
# The instant prompt's own preamble: zsh/langinfo and terminfo checks.
zmodload zsh/langinfo zsh/terminfo zsh/system 2>/dev/null
[[ $langinfo[CODESET] == (utf|UTF)(-|)8 ]] && p9k_utf8=1
typeset -gi __p9k_instant_prompt_active=0
typeset -gr __p9k_instant_prompt_dump_file=${XDG_CACHE_HOME:-~/.cache}/p10k-dump-${(%):-%n}.)zsh"
    R"zsh(zsh
zstyle ':p10k:*' gitstatus-dir /nonexistent
)zsh",
    R"zsh([[ $instant == /nonexistent/cache/p10k-instant-prompt-${(%):-%n}.zsh ]] && echo in)zsh"
    R"zsh(stant-path
print -r -- ${(t)p10k_config_opts} ${+p10k_config_opts}
[[ -o aliases ]] && echo aliases; [[ -o braceexpand ]] && echo braceexpand
print -r -- $POWERLEVEL9K_LEFT_PROMPT_ELEMENTS / $POWERLEVEL9K_RIGHT_PROMPT_ELEMENTS
print -r -- $POWERLEVEL9K_MODE $POWERLEVEL9K_SHORTEN_FOLDER_MARKER $POWERLEVEL9K_VCS_BRANCH_)zsh"
    R"zsh(ICON ${(t)POWERLEVEL9K_DIR_CLASSES}
print -r -- ${+POWERLEVEL9K_CONFIG_FILE} ${(t)__p9k_instant_prompt_active} ${(t)__p9k_instan)zsh"
    R"zsh(t_prompt_dump_file} ${__p9k_instant_prompt_dump_file:h}
print -r -- ${(k)parameters[(I)POWERLEVEL9K_*]} | tr ' ' '\n' | sort | tr '\n' ' '; echo
print -r -- ${+anchor_files} ${(t)langinfo} ${+terminfo}
)zsh",
    R"zsh(instant-path
0
aliases
braceexpand
os_icon dir vcs newline prompt_char / status command_execution_time background_jobs
nerdfont-complete (.bzr|.citc|.git|.hg|.node-version|go.mod|package.json)   array
1 integer scalar-readonly /nonexistent/cache
POWERLEVEL9K_COMMAND_EXECUTION_TIME_THRESHOLD POWERLEVEL9K_CONFIG_FILE POWERLEVEL9K_DIR_CLAS)zsh"
    R"zsh(SES POWERLEVEL9K_DISABLE_HOT_RELOAD POWERLEVEL9K_ICON_PADDING POWERLEVEL9K_INSTANT)zsh"
    R"zsh(_PROMPT POWERLEVEL9K_LEFT_PROMPT_ELEMENTS POWERLEVEL9K_MODE POWERLEVEL9K_MULTILINE)zsh"
    R"zsh(_FIRST_PROMPT_PREFIX POWERLEVEL9K_PROMPT_ADD_NEWLINE POWERLEVEL9K_RIGHT_PROMPT_ELE)zsh"
    R"zsh(MENTS POWERLEVEL9K_SHORTEN_FOLDER_MARKER POWERLEVEL9K_SHORTEN_STRATEGY POWERLEVEL9)zsh"
    R"zsh(K_STATUS_ERROR_SIGNAL POWERLEVEL9K_VCS_BRANCH_ICON)zsh" " \n"
    R"zsh(0 association-hide-hideval-special 1
)zsh"};

void expect_corpus(const Corpus& c) {
  TempDir dir;
  auto file = dir.file("zshrc", str(c.rc) + c.check,
                       sf::perms::owner_read | sf::perms::owner_write);
  auto p = jfsh({"-f", file.string()});
  EXPECT_EQ(p.out, c.expected);
  EXPECT_EQ(p.rc, 0);
}

}  // namespace

TEST(CompatRc, OhMyZsh)       { expect_corpus(OHMYZSH); }
TEST(CompatRc, Prezto)        { expect_corpus(PREZTO); }
TEST(CompatRc, Starship)      { expect_corpus(STARSHIP); }
TEST(CompatRc, Powerlevel10k) { expect_corpus(POWERLEVEL10K); }

// Each corpus parses on its own (`jfsh -n`), and zsh-compat-check finds
// nothing jfsh doesn't support in it.
TEST(CompatRc, CorpusParsesAndPassesTheCheck) {
  TempDir dir;
  int n = 0;
  for (const Corpus* c : {&OHMYZSH, &PREZTO, &STARSHIP, &POWERLEVEL10K}) {
    auto file = dir.file("rc" + s::to_string(++n), c->rc,
                         sf::perms::owner_read | sf::perms::owner_write);
    auto p = jfsh({"-n", "-f", file.string()});
    EXPECT_EQ(p.out, "") << n;
    EXPECT_EQ(p.rc, 0) << n;
    auto q = compat_check({file.string()});
    EXPECT_EQ(q.out, "zsh-compat-check: 1 file(s): nothing jfsh doesn't support\n") << n;
    EXPECT_EQ(q.rc, 0) << n;
  }
}

// What jfsh lacks: coproc and its I/O, named references, zsh's .zwc files
// (and zcompile, which writes jfsh's over them), options with no effect
// yet, unknown options and modules, and what doesn't parse.  Comments are
// skipped.
TEST(CompatRc, CompatCheckFindings) {
  TempDir dir;
  auto file = dir.file("rc", "# coproc in a comment\n"
                             "setopt autocd correct HIST_IGNORE_DUPS no_such_thing  # coproc\n"
                             "unsetopt NO_CORRECT_ALL\n"
                             "set -o traps_async\n"
                             "coproc cat\n"
                             "print -p hello\n"
                             "read -rp answer\n"
                             "typeset -n ref=x\n"
                             "zcompile ~/.zshrc\n"
                             "source ~/.p10k.zsh.zwc\n"
                             "zmodload zsh/datetime zsh/nosuchmod 2>/dev/null\n"
                             // A `#` in quotes is no comment; each command
                             // counts; turning an option off is fine.
                             "echo \"a # b\"; unsetopt correct; setopt posixjobs\n"
                             "setopt no_auto_resume; set +o correct; unsetopt noautoresume\n",
                       sf::perms::owner_read | sf::perms::owner_write);
  str f = file.string();
  auto p = compat_check({f});
  EXPECT_EQ(p.out,
            f + ":2: no effect: CORRECT: commands are not spelling-corrected yet\n"
          + f + ":2: unsupported: setopt no_such_thing: no such option\n"
          + f + ":3: no effect: CORRECT_ALL: arguments are not spelling-corrected yet\n"
          + f + ":4: no effect: TRAPS_ASYNC: traps still run after the foreground command\n"
          + f + ":5: unsupported: coproc: coprocesses are not supported yet\n"
          + f + ":6: unsupported: print -p: coprocess I/O needs coproc\n"
          + f + ":7: unsupported: read -p: coprocess I/O needs coproc\n"
          + f + ":8: unsupported: typeset -n: named references are not supported yet\n"
          + f + ":9: no effect: zcompile: jfsh writes its own .zwc format, replacing zsh's file "
                "of that name (zsh reads the source until it compiles again)\n"
          + f + ":10: no effect: .zwc: only jfsh's own zcompile's files are read, zsh's are "
                "passed over\n"
          + f + ":11: unsupported: zmodload zsh/nosuchmod: no such module\n"
          + f + ":12: no effect: POSIX_JOBS: not done yet\n"
          + f + ":13: no effect: AUTO_RESUME: not done yet\n"
          + f + ":5: unsupported: parse error near `coproc'\n"
            "zsh-compat-check: 1 file(s): 14 finding(s), 7 unsupported, 7 with no effect\n");
  EXPECT_EQ(p.rc, 1);
  p = compat_check({"-q", f});
  EXPECT_EQ(p.out, "zsh-compat-check: 1 file(s): 14 finding(s), 7 unsupported, 7 with no effect\n");
}

// With no file, the zsh startup files in $ZDOTDIR; a file that can't be
// read is status 2; -h and a bad option.
TEST(CompatRc, CompatCheckUsage) {
  TempDir dir;
  dir.file(".zshrc", "coproc cat\n", sf::perms::owner_read | sf::perms::owner_write);
  dir.file(".zshenv", "export X=1\n", sf::perms::owner_read | sf::perms::owner_write);
  str d = dir.path.string();
  auto p = compat_check({"-q"}, {"ZDOTDIR=" + d});
  EXPECT_EQ(p.out, "zsh-compat-check: 2 file(s): 2 finding(s), 2 unsupported, 0 with no effect\n");
  EXPECT_EQ(p.rc, 1);
  p = compat_check({"-q", d + "/.zshenv", d + "/none"});
  EXPECT_EQ(p.out, "zsh-compat-check: can't read " + d + "/none\n"
                   "zsh-compat-check: 1 file(s): nothing jfsh doesn't support\n");
  EXPECT_EQ(p.rc, 2);
  p = compat_check({}, {"ZDOTDIR=" + d + "/none"});
  EXPECT_EQ(p.out, "zsh-compat-check: no zsh startup files in " + d + "/none\n");
  EXPECT_EQ(p.rc, 0);
  EXPECT_EQ(compat_check({"-h"}).out, "usage: zsh-compat-check [-q] [-s shell] [file ...]\n");
  p = compat_check({"-x"});
  EXPECT_EQ(p.out, "zsh-compat-check: bad option: -x\n");
  EXPECT_EQ(p.rc, 2);
}

// Found running the corpus (M18), each as zsh 5.9 does it.

// A script's top level runs preexec before each command, as zsh's loop
// does for a script or standard input ($1 empty: there is no history);
// not -c, nor a sourced file's commands.  Its status is the command's.
TEST(CompatRc, PreexecInAScript) {
  TempDir dir;
  auto sourced = dir.file("s.zsh", "echo sourced\n",
                          sf::perms::owner_read | sf::perms::owner_write);
  str body = "preexec() { print -r -- \"pre[$1][$2] $?\" }\n(exit 3)\necho a; echo b\n"
             "if true; then\n  echo c\nfi\n. " + sourced.string() + "\nreturn 4; echo after\n";
  auto script = dir.file("pe.zsh", body, sf::perms::owner_read | sf::perms::owner_write);
  str expected = "pre[][( exit 3; )] 0\npre[][echo a; echo b] 3\na\nb\n"
                 "pre[][if true; then; echo c; fi] 0\nc\n"
                 "pre[][. " + sourced.string() + "] 0\nsourced\n"
                 "pre[][return 4; echo after] 0\n";
  auto p = jfsh({"-f", script.string()});
  EXPECT_EQ(p.out, expected);
  EXPECT_EQ(p.rc, 4);
  p = jfsh({"-f", "-c", "preexec() { echo pre }; echo a; . " + sourced.string()});
  EXPECT_EQ(p.out, "a\nsourced\n");
  // $2 is zsh's job text: an assignment that ends a command keeps its
  // blank (gettext2).
  auto assigns = dir.file("as.zsh", "preexec() { print -r -- \"[$2]\" }\nx=$(echo sub)\n"
                          "a+=(p2); p() { : }\nx=1 && local y=2\n",
                          sf::perms::owner_read | sf::perms::owner_write);
  p = jfsh({"-f", assigns.string()});
  EXPECT_EQ(p.out, "[x=$(echo sub) ]\n[a+=(p2) ; p () { ... }]\n[x=1  && local y=2 ]\n");
  // `exit` in preexec ends the script before the command.
  auto exits = dir.file("ex.zsh", "preexec() { exit 7 }\necho no\n",
                        sf::perms::owner_read | sf::perms::owner_write);
  p = jfsh({"-f", exits.string()});
  EXPECT_EQ(p.out, "");
  EXPECT_EQ(p.rc, 7);
}

// PROMPT_SUBST: a prompt that doesn't parse (an unclosed backquote or
// `$(`, where a backslash quotes nothing) is not substituted, after
// "parse error"; and $? in it is the command's, whatever its substitutions
// leave (zsh's promptexpand).
TEST(CompatRc, PromptSubstParseErrorsAndStatus) {
  test::Shell sh;
  auto r = sh.run("setopt promptsubst; f() { return 4 }; (exit 3); print -P \"\\$(f)%? \\$?\"; "
                  "x=1; print -P \"a \\$x \\`echo\"; print -P \"\\$x \\$(echo b\"; "
                  "print -P 'a\\`-b'; print -P 'a\\`echo b\\`c'");
  EXPECT_EQ(r.out, "3 4\na $x `echo\n$x $(echo b\na`-b\nabc\n");
  EXPECT_EQ(r.err, "jfsh:1: parse error\njfsh:1: parse error\njfsh:1: parse error\n");
}

// (i) and (I) on an association give the values with (v), both with (kv),
// as zsh's getarg (prezto's key_info loop).
TEST(CompatRc, HashSubscriptFlagsWithKv) {
  test::Shell sh;
  auto r = sh.run("typeset -A h=(a 1 b 2 c 3); print -r -- ${(kv)h[(I)[ab]]} / "
                  "${(kv)h[(i)b]} / ${(v)h[(i)b]} / ${(k)h[(i)b]} / ${(kv)h[(i)z]}.");
  EXPECT_EQ(r.out, "a 1 b 2 / b 2 / 2 / b / .\n");
}

// zstyle -e code that deletes its own style (promptinit's `prompt
// restore`) still runs to its end.
TEST(CompatRc, ZstyleEvalDeletingItself) {
  test::Shell sh;
  auto r = sh.run("g() { local -a po; zstyle -e :x r 'zstyle -d :x r; po=( c ); reply=(yes)'; "
                  "zstyle -t :x r && echo t; echo \"[$po]\"; zstyle -L :x }; g");
  EXPECT_EQ(r.out, "t\n[c]\n");
}

// vcs_info in a git repository (the shipped VCS_Info functions), with
// the zstyles themes and frameworks set; add-zsh-hook and
// add-zle-hook-widget compose their arrays and styles.  As zsh 5.9.
TEST(CompatRc, VcsInfoAndHooks) {
  if (::access("/usr/bin/git", X_OK) != 0) GTEST_SKIP() << "no git";
  TempDir dir;
  str repo = (dir.path / "repo").string();
  str git = "git -c user.name=t -c user.email=t@t -c init.defaultBranch=main ";
  ASSERT_EQ(s::system(("mkdir " + repo + " && cd " + repo + " && " + git + "init -q && "
                       "echo x > f && " + git + "add f && " + git + "commit -qm i && "
                       + git + "branch feat && echo y >> f").c_str()), 0);
  auto script = dir.file("vcs.zsh",
      "cd $1\n"
      "autoload -Uz vcs_info\n"
      "vcs_info; print -r -- \"[$vcs_info_msg_0_]\"\n"
      "zstyle ':vcs_info:*' enable git\n"
      "zstyle ':vcs_info:git:*' formats '%s:%b:%r' '%S'\n"
      "zstyle ':vcs_info:git:*' check-for-changes true\n"
      "zstyle ':vcs_info:git:*' unstagedstr '*'\n"
      "vcs_info; print -r -- \"[$vcs_info_msg_0_] [$vcs_info_msg_1_]\"\n"
      "zstyle ':vcs_info:git:*' formats '%b%u'\n"
      "vcs_info; print -r -- \"[$vcs_info_msg_0_]\"\n"
      "git checkout -q feat; vcs_info; print -r -- \"[$vcs_info_msg_0_]\"\n"
      "mkdir sub; cd sub; zstyle ':vcs_info:git:*' formats '%S'\n"
      "vcs_info; print -r -- \"[$vcs_info_msg_0_]\"\n"
      "cd /; vcs_info; print -r -- \"[$vcs_info_msg_0_]\" ${+vcs_info_msg_0_}\n"
      "autoload -Uz add-zsh-hook add-zle-hook-widget\n"
      "h() { }; add-zsh-hook precmd h; add-zsh-hook precmd vcs_info; add-zsh-hook chpwd h\n"
      "print -r -- $precmd_functions / $chpwd_functions\n"
      "add-zsh-hook -d precmd h; add-zsh-hook -D chpwd 'h*'\n"
      "print -r -- $precmd_functions / ${+chpwd_functions}\n"
      "add-zsh-hook bogus h; print -r -- $?\n"
      "zmodload zsh/zle\n"   // (a script has no editor: add-zle-hook-widget wants one)
      "f() { }; g() { }; add-zle-hook-widget line-init f; add-zle-hook-widget line-init g\n"
      "add-zle-hook-widget -L; zle -lL zle-line-init\n"
      "add-zle-hook-widget -d line-init f; add-zle-hook-widget -L\n",
      sf::perms::owner_read | sf::perms::owner_write);
  auto p = jfsh({"-f", script.string(), repo});
  EXPECT_EQ(p.out, "[ (git)-[main]-]\n[git:main:repo] [.]\n[main*]\n[feat*]\n[sub]\n[] 1\n"
                   "h vcs_info / h\nvcs_info / 0\n"
                   "Usage: add-zsh-hook hook function\nValid hooks are:\n"
                   "  chpwd precmd preexec periodic zshaddhistory zshexit zsh_directory_name\n"
                   "1\nzstyle zle-line-init widgets 1:f 2:g\n"
                   "zle -N zle-line-init azhw:zle-line-init\n"
                   "zstyle zle-line-init widgets 2:g\n");
}

// The run-help function (`unalias run-help` first, as zsh's manual says):
// a builtin's manual page, a reserved word's, an alias followed, $HELPDIR's
// files, and run-help-git and run-help-sudo given the rest of the line from
// the buffer stack (getln).  `man`, `git` and `sudo` are scripts that say
// how they were called.  As zsh 5.9.
TEST(CompatRc, RunHelp) {
  TempDir dir;
  sf::create_directories(dir.path / "bin");
  sf::create_directories(dir.path / "hd");
  for (const char* cmd : {"man", "git", "sudo"})
    dir.file(str("bin/") + cmd, str("#!/bin/sh\necho \"") + cmd + ": $*\"\n", sf::perms::owner_all);
  dir.file("hd/cd", "help for cd\n", sf::perms::owner_read | sf::perms::owner_write);
  auto script = dir.file("rh.zsh",
      "unalias run-help\n"
      "autoload -Uz run-help run-help-git run-help-sudo\n"
      "HELPDIR=/nonexistent\n"
      "for c in zstyle if bindkey setopt compinit nosuch; do\n"
      "  run-help $c\n"
      "done\n"
      "alias ll='nosuch -l'\n"
      "run-help ll\n"
      "run-help -l\n"
      "HELPDIR=$1/hd PAGER='print -r -- page:' run-help cd\n"
      "HELPDIR=$1/hd run-help -l\n"
      "print -z 'git -C x commit -m y'; run-help git\n"
      "read -z left; print -r -- \"[$left]\"\n"
      "print -z 'sudo -u root git log'; run-help sudo\n",
      sf::perms::owner_read | sf::perms::owner_write);
  str d = dir.path.string();
  auto p = jfsh({"-f", script.string(), d}, {"PATH=" + d + "/bin"});
  EXPECT_EQ(p.out, "zstyle is a shell builtin\nman: zshmodules\n"
                   "if is a reserved word\nman: zshmisc\n"
                   "bindkey is a shell builtin\nman: zshzle\n"
                   "setopt is a shell builtin\nman: zshoptions\n"
                   "compinit not found\nman: compinit\n"
                   "nosuch not found\nman: nosuch\n"
                   "ll is an alias for nosuch -l\nnosuch not found\nman: nosuch\n"
                   "There is no list of special help topics available at this time.\n"
                   "page: " + d + "/hd/cd\n"
                   "Here is a list of topics for which special help is available:\n\ncd\n"
                   "git is " + d + "/bin/git\ngit: help x\n[git -C x commit -m y]\n"
                   "sudo is " + d + "/bin/sudo\nroot not found\nman: root\n");
}

// %N(l…) counts the column on the terminal's line: the prompt wraps at
// $COLUMNS (zsh's countprompt), which bart's right-hand time relies on.
TEST(CompatRc, PromptLengthTestWrapsAtColumns) {
  test::Shell sh;
  auto r = sh.run("COLUMNS=80; x=${(l:100::x:)}; y=${(l:80::y:)}; "
                  "print -P \"$x%30(l.A.B)\" \"$x%20(l.A.B)\" \"$y%1(l.A.B)\" \"$y%0(l.A.B)\" "
                  "\"$x%-30(l.A.B)\" | tr -d xy");
  EXPECT_EQ(r.out, "B A B A A\n");
}

}  // namespace jfsh
