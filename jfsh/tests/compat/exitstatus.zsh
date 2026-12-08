# The script's own exit status: an exit trap sees it, and `exit' in a
# function or a subshell, a failed last command and ERR_EXIT give it.
f() { return 4 }
f; print "f: $?"
( exit 5 ); print "subshell: $?"
( false ); print "false in a subshell: $?"
( setopt errexit; false; print not reached ); print "errexit: $?"
g() { exit 6 }
( g ); print "exit in a function: $?"
trap 'print "exit trap sees $?"' EXIT
print -u2 "leaving with 3"
exit 3
