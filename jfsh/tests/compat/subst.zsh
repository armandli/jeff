# Command and process substitution, word splitting of results.
print $(print a b) "$(print a b)"
print -l $(print 'x\ny')
print -l "$(print 'x\ny')"
print `print backquoted`
v=$(print 'trailing\n\n\n'); print "[$v]"
print $(( $(print 3) + 4 ))
print ${$(print nested):u}
print -l ${(f)"$(printf 'l1\nl2\n')"}
cat <(print from-procsubst)
print =(print tempfile) | grep -c . >/dev/null && print tmpfile-ok
cat =(print content-of-tempfile)
print > >(cat) to-output-procsubst; wait
IFS=: ; v=$(print a:b:c); print -l $v; unset IFS
a=($(print one two three)); print ${#a}
print "$(print "inner \"quotes\"")"
x=$(exit 4) ; print "status $?"
print $(print $(print $(print deep)))
