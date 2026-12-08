# Traps: EXIT, ERR, ZERR, signals, TRAPxxx functions, local traps.
trap 'print "exit trap runs"' EXIT
trap 'print "usr1 caught"' USR1
kill -USR1 $$
print "after usr1"
TRAPUSR2() { print "TRAPUSR2 caught $(( $1 > 0 ))" }
kill -USR2 $$
f() {
  trap 'print "function exit trap"' EXIT
  print "in f"
}
f
g() {
  setopt localtraps
  trap 'print "local usr1"' USR1
  kill -USR1 $$
}
g
kill -USR1 $$
trap 'print "zerr: status $?"' ZERR
false
true
trap - ZERR
trap 'print debug' DEBUG; trap - DEBUG
trap 'print "int trap"' INT
trap
trap - INT USR1
unfunction TRAPUSR2
( trap 'print "subshell exit"' EXIT; print "in subshell" )
print "still here"
h() { trap 'return 5' USR1; kill -USR1 $$; print "not reached" }
h; print "h returned $?"
