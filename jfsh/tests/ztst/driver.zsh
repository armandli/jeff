#!/bin/zsh -f
# The shell side of jfsh's ztst runner (../ztst_runner.cpp).
#
# Ported from zsh 5.9's Test/ztst.zsh (zsh-5.9/Test/ztst.zsh, zsh's
# MIT-style licence in zsh-5.9/LICENCE; ztst.zsh has no author line, it is
# "the zsh test harness" by the zsh development group).  ztst.zsh both
# reads a .ztst file and runs its chunks in the one shell under test.  Here
# the runner reads the file (its port of ZTST_getsect, ZTST_getchunk,
# ZTST_getredir and ZTST_test's parsing) and this script, run by the shell
# under test as `../Src/zsh +Z -f .../Test/jfsh-driver.zsh FILE`, keeps
# ztst.zsh's set-up, its ZTST_execchunk, ZTST_prep/ZTST_clean, ZTST_test's
# substitutions (the `q' flag) and its pattern diff (`*>', `*?'), so test
# code sees the state, the function nesting and the locals it would see
# under ztst.zsh.
#
# The runner talks to it over two pipes, given as fds 3 (requests) and 4
# (replies) and moved above 9 at once.  Each request is one line:
#   prep | clean                  run ZTST_tmp/ztst.code as ZTST_prep or
#                                 ZTST_clean would run one chunk
#   test FLAGS OUT ERR QIN        run it as ZTST_test does: FLAGS the
#                                 status line's letters ("-" for none),
#                                 OUT/ERR "d" or "p" (diff or pattern),
#                                 QIN 1 when ztst.in holds `<' text still
#                                 to be substituted (with no newline after)
# and each reply one line: `done STATUS SKIP UNIMPL OUTCMP ERRCMP', where
# SKIP and UNIMPL are 1 when ZTST_skip or ZTST_unimplemented were set
# (their text in ztst.skip), and OUTCMP/ERRCMP are the pattern
# comparisons' results (0 match, 1 differ, - not done here: the runner
# compares "d" files itself, byte for byte, as `diff -a' would).  The
# expected-output files are left substituted for the runner to read.

# Produce verbose messages if non-zero.
: ${ZTST_verbose:=0}
: ${ZTST_continue:=1}

# We require all options to be reset, not just emulation options.
emulate -R zsh

# Ensure the locale does not screw up sorting.
[[ -n $LC_ALL ]] && LC_ALL=C
[[ -n $LC_CTYPE ]] && LC_CTYPE=C
[[ -n $LC_COLLATE ]] && LC_COLLATE=C
[[ -n $LC_NUMERIC ]] && LC_NUMERIC=C
[[ -n $LC_MESSAGES ]] && LC_MESSAGES=C
[[ -n $LANG ]] && LANG=C
export LANG

# Don't propagate variables that are set by default in the shell.
typeset +x WORDCHARS

[[ -d Modules/zsh ]] && module_path=( $PWD/Modules )

zmodload zsh/parameter

# Options set in test code (i.e. by default all standard options)
ZTST_testopts=(${(kv)options})

setopt extendedglob nonomatch
while [[ $1 = [-+]* ]]; do
  set $1
  shift
done
# Options set in main script
ZTST_mainopts=(${(kv)options})

ZTST_testdir=$PWD
ZTST_testname=$1

integer ZTST_testfailed=0

tail() {
  emulate -L zsh

  if [[ -z $TAIL_SUPPORTS_MINUS_N ]]; then
    local test
    test=$(echo "foo\nbar" | command tail -n 1 2>/dev/null)
    if [[ $test = bar ]]; then
      TAIL_SUPPORTS_MINUS_N=1
    else
      TAIL_SUPPORTS_MINUS_N=0
    fi
  fi

  integer argi=${argv[(i)-<->]}

  if [[ $argi -le $# && $TAIL_SUPPORTS_MINUS_N = 1 ]]; then
    argv[$argi]=(-n ${argv[$argi][2,-1]})
  fi

  command tail "$argv[@]"
}

if [[ $0 = */* ]]; then
  ZTST_srcdir=${0%/*}
else
  ZTST_srcdir=$PWD
fi
[[ $ZTST_srcdir = /* ]] || ZTST_srcdir="$ZTST_testdir/$ZTST_srcdir"

fpath=( $ZTST_srcdir/../Functions/*~*/CVS(/)
        $ZTST_srcdir/../Completion
        $ZTST_srcdir/../Completion/*/*~*/CVS(/) )

: ${TMPPREFIX:=/tmp/zsh}
ZTST_tmp=${TMPPREFIX}.ztst.$$
if ! rm -f $ZTST_tmp || ! mkdir -p $ZTST_tmp || ! chmod go-w $ZTST_tmp; then
  print "Can't create $ZTST_tmp for exclusive use." >&2
  exit 1
fi
ZTST_in=${ZTST_tmp}/ztst.in
ZTST_out=${ZTST_tmp}/ztst.out
ZTST_err=${ZTST_tmp}/ztst.err
ZTST_tout=${ZTST_tmp}/ztst.tout
ZTST_terr=${ZTST_tmp}/ztst.terr

ZTST_cleanup() {
  cd $ZTST_testdir
  rm -rf $ZTST_testdir/dummy.tmp $ZTST_testdir/*.tmp(N) ${ZTST_tmp}
}

rm -rf dummy.tmp *.tmp

ZTST_verbose() {
  local lev=$1
  shift
  if [[ -n $ZTST_verbose && $ZTST_verbose -ge $lev ]]; then
    print -r -u $ZTST_fd -- $*
  fi
}
ZTST_hashmark() {
  (( SECONDS > COLUMNS+1 && (SECONDS -= COLUMNS) ))
}

# ztst.zsh's ZTST_fd (its stdout) and ZTST_input (the test file); here the
# input is the runner's request pipe and ZTST_output the reply pipe.
exec {ZTST_fd}>&1
exec {ZTST_input}<&3 3<&-
exec {ZTST_output}>&4 4>&-

# $(<file) for the driver's own reads, through /bin/cat: jfsh runs
# $READNULLCMD for $(<file) (as for `<file' alone, where zsh reads the file
# itself), which a test setting READNULLCMD (E01options) would otherwise
# turn on the driver.  Like $(<file) it keeps NULs and drops the trailing
# newlines.
ZTST_slurp() {
  eval "$1=\$(/bin/cat -- \$2)"
}

ZTST_execchunk() {
  setopt localloops # don't let continue & break propagate out
  options=($ZTST_testopts)
  () {
      unsetopt localloops
      eval "$ZTST_code"
  }
  ZTST_status=$?
  # careful... ksh_arrays may be in effect.
  ZTST_testopts=(${(kv)options[*]})
  options=(${ZTST_mainopts[*]})
  ZTST_verbose 2 "ZTST_execchunk: status $ZTST_status"
  return $ZTST_status
}

# One chunk of %prep or %clean; the runner stops the section on a failure
# or once ZTST_unimplemented is set, as ZTST_prep's loop does.
ZTST_prep ZTST_clean () {
  ZTST_execchunk >/dev/null
}

# ztst.zsh's ZTST_diff, pattern half; its `d' half is the runner's.
ZTST_diff() {
  emulate -L zsh
  setopt extendedglob

  local -a diff_lines1 diff_lines2
  integer failed i l
  local p

  local diff_text1 diff_text2
  ZTST_slurp diff_text1 $argv[-2]
  ZTST_slurp diff_text2 $argv[-1]
  diff_lines1=("${(f@)diff_text1}")
  diff_lines2=("${(f@)diff_text2}")
  if (( ${#diff_lines1} != ${#diff_lines2} )); then
    failed=1
    print -r "Pattern match failed, line mismatch (${#diff_lines1}/${#diff_lines2}):"
  else
    for (( i = 1; i <= ${#diff_lines1}; i++ )); do
      if [[ ${diff_lines2[i]} != ${~diff_lines1[i]} ]]; then
        failed=1
        print -r "Pattern match failed, line $i:"
        break
      fi
    done
  fi
  if (( failed )); then
    for (( l = 1; l <= ${#diff_lines1}; ++l )); do
      if (( l == i )); then
        p="-"
      else
        p=" "
      fi
      print -r -- "$p<${diff_lines1[l]}"
    done
    for (( l = 1; l <= ${#diff_lines2}; ++l )); do
      if (( l == i )); then
        p="+"
      else
        p=" "
      fi
      print -r -- "$p>${diff_lines2[l]}"
    done
    return 1
  fi
  return 0
}

# One %test chunk: the part of ZTST_test from running the code on.
# ZTST_test's locals are kept, since test code sees them.
ZTST_test() {
  local last match mbegin mend found substlines
  local diff_out=$2 diff_err=$3
  local ZTST_skip
  integer expected_to_fail ZTST_failures
  local ZTST_redir ZTST_outcmp=- ZTST_errcmp=-

  ZTST_flags=${1#-}
  if [[ $4 = 1 ]]; then
    # `<' text read under a `q' flag: ZTST_getredir's substitution.
    IFS= read -r -d '' ZTST_redir <$ZTST_in
    print -r -- "${(e)ZTST_redir}" >$ZTST_in
  fi

  ZTST_execchunk <$ZTST_in >$ZTST_tout 2>$ZTST_terr

  if [[ -n $ZTST_skip ]]; then
    print -r -- $ZTST_skip >$ZTST_tmp/ztst.skip
    print -u $ZTST_output -- "done $ZTST_status 1 ${${ZTST_unimplemented:+1}:-0} - -"
    return
  fi

  if [[ $ZTST_flags = *q* && -s $ZTST_out ]]; then
    ZTST_slurp substlines $ZTST_out
    rm -rf $ZTST_out
    print -r -- "${(e)substlines}" >$ZTST_out
  fi
  if [[ $diff_out = p && $ZTST_flags != *d* ]]; then
    ZTST_diff -u $ZTST_out $ZTST_tout >$ZTST_tmp/ztst.outdiff
    ZTST_outcmp=$?
  fi
  if [[ $ZTST_flags = *q* && -s $ZTST_err ]]; then
    ZTST_slurp substlines $ZTST_err
    rm -rf $ZTST_err
    print -r -- "${(e)substlines}" >$ZTST_err
  fi
  if [[ $diff_err = p && $ZTST_flags != *D* ]]; then
    ZTST_diff -u $ZTST_err $ZTST_terr >$ZTST_tmp/ztst.errdiff
    ZTST_errcmp=$?
  fi
  print -u $ZTST_output -- \
    "done $ZTST_status 0 ${${ZTST_unimplemented:+1}:-0} $ZTST_outcmp $ZTST_errcmp"
}

print -u $ZTST_output -- "ready $ZTST_tmp"

ZTST_unimplemented=
while read -r -u $ZTST_input ZTST_request; do
  case $ZTST_request in
    (prep|clean)
      ZTST_slurp ZTST_code $ZTST_tmp/ztst.code
      ZTST_$ZTST_request
      ZTST_status=$?
      [[ -n $ZTST_unimplemented ]] &&
        print -r -- $ZTST_unimplemented >$ZTST_tmp/ztst.skip
      print -u $ZTST_output -- \
        "done $ZTST_status 0 ${${ZTST_unimplemented:+1}:-0} - -"
      ;;
    (test\ *)
      ZTST_slurp ZTST_code $ZTST_tmp/ztst.code
      ZTST_test ${=ZTST_request#test }
      ;;
    (*)
      break
      ;;
  esac
done
ZTST_cleanup
exit 0
