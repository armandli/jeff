# Filename generation: patterns, qualifiers, options.
mkdir g && cd g
mkdir -p sub/deep dir2
touch a.c b.c c.h .hidden sub/x.c sub/deep/y.c README
ln -s a.c link.c
print *.c
print *
print .*
print **/*.c
print ?.[ch]
print [ab].c
print *(/)
print *(.)
print *(@)
print *(.L0)
print *.c(:r)
print *(Om[1,2]) >/dev/null
print *(oN) >/dev/null
print nomatch*(N) end
setopt extendedglob
print ^*.c
print *.(c|h)
print (#i)readme
print **/*.c~sub/*
print sub/**/y.c
print *(#q.)
unsetopt extendedglob
setopt globdots; print *; unsetopt globdots
setopt nullglob; print none*; unsetopt nullglob
setopt nomatch; ( print none* ) 2>&1
setopt nonomatch; print none*; unsetopt nonomatch
setopt cshnullglob; print none* *.h; unsetopt cshnullglob
setopt markdirs; print s*; unsetopt markdirs
print ${(o)$(print *.c)}
a=(*.c); print ${#a}
print -l sub/*(/:t)
noglob print *
