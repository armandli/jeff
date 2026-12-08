# Redirection: files, fds, here-documents, here-strings, multios.
print one > out.txt
print two >> out.txt
cat < out.txt
print err 2> err.txt >&2
cat err.txt
{ print stdout; print stderr >&2 } 2>&1 | sort
cat <<EOD
here $((1 + 1)) ${PWD:+set}
	tab kept
EOD
cat <<-'EOD'
	quoted $not ${expanded}
	EOD
cat <<< "here string"
exec {fd}>fd.txt
print -u $fd "to allocated fd"
exec {fd}>&-
cat fd.txt
setopt multios
print multi > m1.txt > m2.txt
cat m1.txt m2.txt
print both | tee t.txt >/dev/null; cat t.txt
: > empty.txt; print -r -- "[$(<empty.txt)]"
print -r -- "$(<out.txt)"
setopt noclobber
( print again > out.txt ) 2>&1
print forced >| out.txt; cat out.txt
unsetopt noclobber
exec 4<out.txt; read -u 4 first; exec 4<&-; print "read via fd: $first"
print to-null > /dev/null
( print sub-out; print sub-err >&2 ) > sub.txt 2>&1; cat sub.txt
print -r -- "$(cat <(print procsubst))"
diff <(print a) <(print a) && print same
