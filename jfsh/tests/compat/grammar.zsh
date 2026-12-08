# Grammar: lists, pipelines, compound commands, short forms, functions.
print -r -- start
true && print and-ok || print and-bad
false || print or-ok
! false && print negated
{ print brace; print group } | cat
(print subshell; exit 3); print "subshell status $?"
if [[ -n x ]]; then print if-then; elif false; then print no; else print no; fi
if false; then print no; elif true; then print elif; fi
for i in a b c; do print -n "$i "; done; print
for (( i = 0; i < 3; i++ )) print -n "$i "; print
for i j in 1 2 3 4; do print "$i-$j"; done
integer n=0
while (( n < 3 )); do (( n++ )); done; print "while $n"
until (( n == 0 )); do (( n-- )); done; print "until $n"
repeat 3 print -n x; print
case foo.c in
  (*.h) print header ;;
  (*.c|*.cc) print source ;&
  (fall) print fell-through ;;
  (*) print other ;;
esac
case bar in
  b*) print first ;|
  *r) print second ;;
esac
select x in a b; do print never; done </dev/null
print "select done: ${x:-unset}"
if [[ a = a ]] { print short-if }
for i (1 2) { print short-for $i }
while false; do :; done; print "empty while $?"
f() { print "f called with $# args: $*"; return 4 }
f 1 2 3; print "f returned $?"
function g { local x=inner; print $x }
g
h() print one-liner
h
() { print anonymous $1 } arg
print $(( 3 + 4 )) $[ 2 * 5 ]
print "${:-nested ${:-words}}"
x=1; { x=2 } always { print "always x=$x" }
coproc { read line; print "co: $line" }
print -p hello
read -p reply; print "$reply"
print -r -- end
