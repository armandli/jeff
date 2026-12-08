# Conditions: [[ ]], test/[, string, numeric, file and pattern tests.
dir=work.d
mkdir $dir; print text > $dir/file; : > $dir/empty
check() { if eval "$1"; then print "yes: $1"; else print "no: $1"; fi }
check '[[ abc == a* ]]'
check '[[ abc != a* ]]'
check '[[ abc = (a|b)bc ]]'
check '[[ -z "" && -n x ]]'
check '[[ a < b ]]'
check '[[ 10 -lt 9 ]]'
check '[[ 10 -ge 10 ]]'
check '[[ -d $dir && -f $dir/file && -s $dir/file && ! -s $dir/empty ]]'
check '[[ -e $dir/nope ]]'
check '[[ $dir/file -nt $dir/nope ]]'
check '[[ abc =~ ^a(b)c$ ]] && print $MATCH $match[1]'
check '[[ -o extendedglob ]]'
check '[[ -v dir ]]'
check '[[ -v nosuch ]]'
check '[ "$dir" = work.d ]'
check 'test 3 -eq 3 -a 4 -gt 1'
check '[ ! -f $dir ]'
check '[[ ( a == a || b == c ) && ! x == y ]]'
setopt extendedglob
check '[[ foo123 == foo<1-200> ]]'
check '[[ FOO == (#i)foo ]]'
check '[[ foo.txt == ^*.c ]]'
check '[[ foo.c == *.c~f* ]]'
