# Arithmetic: integers, floats, bases, operators, functions from zsh/mathfunc.
print $(( 7 / 2 )) $(( 7 % 3 )) $(( -7 / 2 )) $(( 2 ** 10 )) $(( 1 << 4 ))
print $(( 7.0 / 2 )) $(( 1e3 )) $(( 10 / 3.0 ))
print $(( 0x1f )) $(( 0b101 )) $(( 8#17 )) $(( 36#z ))
print $(( [#16] 255 )) $(( [#2] 5 )) $(( [##8] 64 ))
integer x=5
(( x += 3, x *= 2 ))
print $x $(( x++ )) $x $(( ++x )) $(( x-- )) $x
print $(( x > 10 ? 1 : 0 )) $(( !0 )) $(( ~0 )) $(( 6 & 3 )) $(( 6 | 3 )) $(( 6 ^ 3 ))
print $(( 1 && 0 )) $(( 0 || 2 )) $(( 3 <= 3 )) $(( 4 != 4 ))
y=3
print $(( y * y )) $(( $y + 1 )) $(( y ** 0.5 > 1.7 ))
(( z = 10 )); print $z
float fl=3.14159
print $fl $(( fl * 2 ))
typeset -F 2 f2=2.5; print $f2
typeset -E 3 e3=12345.678; print $e3
typeset -i 16 hex=255; print $hex
zmodload zsh/mathfunc
print $(( int(sqrt(16)) )) $(( abs(-3) )) $(( floor(2.7) )) $(( ceil(2.1) ))
print $(( 2#1010 + 0 ))
(( 0 )); print "status of (( 0 )): $?"
(( 5 )); print "status of (( 5 )): $?"
let 'v = 6 * 7'; print $v
print $(( 9223372036854775807 ))
print $(( #y )) $(( ##a ))
a=(1 2 3); print $(( a[2] * 10 )) $(( ${#a} ))
