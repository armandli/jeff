# Builtins: print, printf, echo, read, getopts, eval, set, shift, whence.
print -l one two
print -n no-newline; print
print -c a b c d
print -a -C 2 1 2 3 4
print -f '%s=%d\n' x 1 y 2
print -P '%%literal'
print -D /tmp >/dev/null
print -o c b a; print -O c b a
print -u2 to-stderr 2>&1
echo -e 'esc\tape' -n
echo -n 'no nl'; echo
printf '%5s|%-5s|%05d|%x|%o|%e|%.2f\n' ab cd 42 255 8 1234.5 3.14159
printf '%s\n' a b c
printf '%b\n' 'back\tslash'
printf '%q\n' 'a b'
printf -v var '%03d' 7; print $var
read -r line <<< 'read me'; print $line
read -A arr <<< 'w1 w2 w3'; print ${#arr} $arr[2]
IFS=: read -r f1 f2 <<< 'x:y:z'; print $f1 / $f2
read -u0 -k 2 two <<< 'abcdef'; print $two
read -d , upto <<< 'first,second'; print $upto
print -r -- 'a\b' | read -r raw; print -r -- $raw
while getopts ab:c opt -a -b val -c rest; do print "opt=$opt arg=${OPTARG:-}"; done
print OPTIND=$OPTIND
eval 'ev=evaluated'; print $ev
set -- x y z; print $#; shift 2; print $1
set -A setarr 3 2 1; print $setarr
whence print nonexistent; whence -w sh; print "whence status $?"
whence -w print if 
type -w alias 2>/dev/null
alias ll='ls -l'; alias ll; unalias ll; alias ll || print "no alias"
hash -d named=/tmp; print ~named; unhash -d named
true; print $?; false; print $?
builtin print via-builtin
command print via-command
exec 3>&1; print -u3 fd3; exec 3>&-
dirs -c; pushd -q /; popd -q; print "dirstack ${#dirstack}"
emulate -L zsh 2>/dev/null; print emulate-ok
let x=3+4; print $x
