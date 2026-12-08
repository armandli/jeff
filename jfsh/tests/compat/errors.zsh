# Error messages, with line numbers, on stderr; the script goes on.
nosuchcommand_abc
print "status $?"
eval 'print ${bad'
print "after bad substitution $?"
eval 'print ${x:q:q:Q:z}' 
cd /nonexistent/dir
print "cd status $?"
typeset -i notnum=abc
print "notnum=$notnum"
( print $(( 1 / 0 )) )
print "after division $?"
readonly ro=1
( ro=2 )
print "after readonly $?"
( print ${unset_var?custom message} )
print "after ?: $?"
( print ${unset_var2?} )
f() { print ${(%)} }
setopt nounset; ( print $also_unset ); unsetopt nounset
print "end"
