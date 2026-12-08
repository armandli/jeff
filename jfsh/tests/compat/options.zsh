# Options and emulation: setopt/unsetopt, localoptions, emulate.
setopt | grep -c . >/dev/null
[[ -o shwordsplit ]] || print "no shwordsplit"
v='a b c'
for w in $v; do print -n "[$w]"; done; print
setopt shwordsplit
for w in $v; do print -n "[$w]"; done; print
unsetopt shwordsplit
setopt ksharrays; a=(x y z); print ${a[0]} ${a}; unsetopt ksharrays
a=(x y z); print ${a[1]}
f() { emulate -L sh; v='1 2'; set -- $v; print $# }
f
[[ -o shwordsplit ]] || print "emulate -L restored"
emulate ksh -c 'a=(p q); print ${a[1]}'
emulate sh -c 'print $((010))'
print $(( 010 ))
setopt octalzeroes; print $(( 010 )); unsetopt octalzeroes
setopt no_unset; ( print $undefined_var ) 2>&1; unsetopt no_unset
setopt extendedglob; [[ abc == a(#c1,2)bc ]] && print counted; unsetopt extendedglob
print ${options[extendedglob]} ${options[glob]}
setopt rematchpcre 2>/dev/null; unsetopt rematchpcre
setopt cbases; print $(( [#16] 255 )); unsetopt cbases
setopt nobanghist histsubstpattern 2>/dev/null
unsetopt aliases; alias zz='print alias'; zz 2>/dev/null || print "aliases off"
setopt aliases
setopt posixbuiltins; command -v print >/dev/null && print posix; unsetopt posixbuiltins
setopt 2>/dev/null | grep -q interactive || print "not interactive"
