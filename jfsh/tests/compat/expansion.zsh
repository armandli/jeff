# Parameter expansion flags, modifiers and nested expansion.
s='Hello World'
p=/usr/local/lib/libfoo.so.1
a=(banana apple cherry apple)
print ${s:l} ${s:u} ${(U)s} ${(L)s} ${(C)s:l}
print ${p:h} ${p:t} ${p:r} ${p:e} ${p:h:h} ${p:t:r}
print ${s#He} ${s##*o} ${s%o*} ${s%%o*}
print ${s/o/0} ${s//o/0} ${s/#Hello/Bye} ${s/%World/All}
print ${s:0:5} ${s:6} ${s: -5} ${s:2:-2}
print ${#s} ${(c)#a} ${(w)#s}
print ${(o)a} ${(O)a} ${(u)a} ${(on)${:-10 9 100}}
print ${(j:-:)a} ${(s:o:)s}
print -l ${(f)"$(print 'line1\nline2')"}
print ${a[(i)apple]} ${a[(I)apple]} ${a[(r)c*]} ${a[(R)a*]}
print ${a:#apple} ${(M)a:#a*}
print ${a/a/A} ${a//a/A}
print ${(l:8::.:)s[1,3]} ${(r:8::.:)s[1,3]}
print ${(P)${:-s}}
v=s; print ${(P)v} ${(e):-'$s'}
print ${(%):-%%} "${(V)$(print -n '\t')}"
print ${${s#Hello }:u}
print ${(z):-'a b "c d" e'}
print ${(Q)${(z):-"'x y'"}}
print ${s[(w)2]} ${s[(ws:l:)1]}
print ${(S)s#l*o}
print ${s:s/l/L/} ${s:gs/l/L/}
b=(1 2 3 4); print ${a:^b} ${a:^^b}
x=(a b); y=(1 2)
print ${^x}-${^y} ${x}-${y}
print {a,b}{1,2} {1..5} {05..10..2} {a..e}
setopt braceccl; print {abc}; unsetopt braceccl
touch e1 e2; print ${~:-e*} ${:-e*} ~+/e1(:t)
print =cat >/dev/null && print equals-ok
print ${:-word}${s[1]}
