# Functions: scoping, recursion, return values, autoload, $0, funcstack.
counter=0
outer() { local v=outer; inner; print "outer sees v=$v" }
inner() { print "inner sees v=$v"; v=changed }
outer
fact() { (( $1 <= 1 )) && { print 1; return }; print $(( $1 * $(fact $(( $1 - 1 ))) )) }
fact 10
ret() { return $1 }
ret 7; print "status $?"
names() { print $0 ${funcstack[1]} ${#funcstack} }
names
wrapper() { names }
wrapper
args() { print "count=$# first=$1 all=$@" }
args "a b" c
mkdir fn.d
print 'print "autoloaded with $#"' > fn.d/auto1
print 'auto2() { print "auto2 body" }' > fn.d/auto2
fpath=($PWD/fn.d $fpath)
autoload -Uz auto1 auto2
auto1 x y
auto2
functions auto2
dyn() { typeset -g created=yes }
dyn; print $created
lo() { setopt localoptions noglob; print * }
lo; [[ -o glob ]] && print "glob restored"
tr() { local -a arr=(1 2); local -A as=(k v); print ${(t)arr} ${(t)as} }
tr
nested() { inner2() { print "defined inside" }; inner2 }
nested; inner2
unfunction inner2
(( $+functions[inner2] )) || print "inner2 gone"
recurse() { (( $1 > 0 )) && recurse $(( $1 - 1 )); print -n "$1 " }
recurse 3; print
f1() { print "first" }
functions -c f1 f1copy 2>/dev/null && f1copy
which f1
