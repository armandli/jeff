# Aliases: regular, global, suffix, expansion rules.
alias hi='print hello'
hi there
alias -g G='| tr a-z A-Z'
print shout G
alias -s txt='print suffix:'
print content > file.txt
file.txt
alias recur='recur2'; alias recur2='print recursion-ok'
recur
alias space='print with-space '; alias word='expanded'
space word
\hi 2>/dev/null || print "quoted alias not expanded"
alias
unalias hi
alias hi 2>&1 || print "unaliased"
alias -L G
unalias -m '*'
alias | wc -l | tr -d ' '
