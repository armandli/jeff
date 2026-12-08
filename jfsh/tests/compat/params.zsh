# Parameters: scalars, arrays, associations, types, special parameters.
s=hello
a=(one two three)
typeset -A h
h=(k1 v1 k2 v2)
integer i=42
float f=1.5
print $s ${#s} $a ${#a} $a[2] $a[-1] ${a[2,3]}
print ${(k)h} ${(v)h} ${(kv)h} ${h[k1]} ${#h}
print ${(o)${(k)h}}
print $i $f $(( i * f ))
print ${(t)s} ${(t)a} ${(t)h} ${(t)i} ${(t)f}
typeset -p s a i
typeset -p h
a+=(four)
s+=world
print $a $s
a[2]=TWO
a[5]=five
print "${(j:,:)a}"
unset 'a[5]'
print ${#a}
typeset -U u=(b a b c a)
print $u
typeset -l lower=MiXeD
typeset -u upper=MiXeD
print $lower $upper
typeset -Z 5 zero=42
typeset -L 4 left=abcdefg
typeset -R 6 right=abc
print "[$zero][$left][$right]"
readonly ro=1
(ro=2) 2>/dev/null || print "readonly refused"
f() { local s=local; typeset -g g=global; print "in f: $s" }
f
print "after f: $s $g"
set -- p1 p2 p3
print $# $1 ${@[2]} $* ${argv[3]}
shift
print $@
print ${+s} ${+nosuch} ${#}
print ${s:-default} ${nosuch:-default} ${nosuch:=assigned} $nosuch
print ${s:+alt} ${nosuch2:+alt}x
typeset -T PATHLIKE pathlike
pathlike=(/a /b)
print $PATHLIKE
PATHLIKE=/c:/d
print $pathlike
