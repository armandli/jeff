# Exit statuses: pipelines, pipestatus, errexit, subshells, command not found.
true | false; print "pipe status $? pipestatus ${pipestatus[@]}"
false | true; print "pipe status $? pipestatus ${pipestatus[@]}"
setopt pipefail
false | true; print "pipefail status $?"
unsetopt pipefail
( exit 42 ); print $?
$(exit 3); print "cmdsubst status $?"
x=$(false); print "assign status $?"
nosuchcommand_xyz 2>/dev/null; print "not found $?"
./nofile 2>/dev/null; print "no file $?"
(set -e; false; print "not printed"); print "errexit subshell $?"
(setopt errexit; if false; then :; fi; print "if keeps errexit off")
(setopt errreturn; f() { false; print "not reached" }; f; print "f status $?")
! true; print "negation $?"
{ false } always { print "always status $?" }
print "after always $?"
f() { return 300 }; f; print "return 300 -> $?"
(exit -1); print "exit -1 -> $?"
sh -c 'exit 7'; print "sh exit $?"
sh -c 'kill -TERM $$'; print "killed $?"
wait; print "wait none $?"
sleep 0 & wait $!; print "background $?"
false & wait $!; print "background false $?"
