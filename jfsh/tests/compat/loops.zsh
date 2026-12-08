# Loop control: break/continue with levels, nested loops, loops in pipelines.
for i in 1 2 3; do
  for j in a b c; do
    [[ $j == b ]] && continue
    [[ $i == 2 ]] && continue 2
    [[ $i == 3 ]] && break 2
    print -n "$i$j "
  done
done; print
i=0
while true; do (( ++i > 5 )) && break; (( i % 2 )) && continue; print -n "$i "; done; print
for x in a b c; do print $x; done | sort -r | tr '\n' ' '; print
print 1 2 3 | while read a b c; do print "$c $b $a"; done
n=0; print x | while read l; do n=1; done; print "n after pipe loop: $n"
for ((i=10; i>0; i-=3)); do print -n "$i "; done; print
foreach f (p q) print $f; end
integer k=0; repeat 4 (( k += 2 )); print $k
for i in {1..3}; do (( i == 2 )) && break; print loop $i; done
