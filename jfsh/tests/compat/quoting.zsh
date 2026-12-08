# Quoting: single, double, $'...', backslashes, (q) flags.
v='a b'
print -r -- 'single $v' "double $v" $'dollar\tsingle\x41' "back\\slash" \$v
print -r -- "nested \"quotes\" and 'single'" 'it'\''s'
print -r -- ${(q)v} ${(qq)v} ${(qqq)v} ${(qqqq)v} ${(q-)v} ${(q+)v}
w=$'tab\there'
print -r -- ${(q)w} ${(qqqq)w}
print -r -- "$(print 'inner "quoted"')"
print -r -- "`print backtick`"
print -r -- "${v// /_}" "${(Q)${(q)v}}"
a=('x y' z)
print -r -- "${a[@]}" | cat
printf '[%s]\n' "${a[@]}" "$a[1]" "${a}"
print -r -- "\$HOME is not expanded" '\n stays'
print -r -- \a\b\c "\a\b\c"
print -rl -- "a
b"
