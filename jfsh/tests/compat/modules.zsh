# Module builtins: zparseopts, zstyle, zsh/parameter, zsh/datetime, zformat.
zmodload zsh/zutil
set -- -a -b val --long=x rest
zparseopts -D -E a=fa b:=fb -long:=fl
print -r -- "$fa | $fb | $fl | $@"
zstyle ':ctx:*' style value
zstyle ':ctx:sub' style specific
zstyle -s ':ctx:sub' style out; print $out
zstyle -s ':ctx:other' style out; print $out
zstyle -a ':ctx:*' style arr; print $arr
zstyle -t ':ctx:none' style || print "no style"
zformat -f res 'a%xb%y' x:1 y:2; print $res
zformat -a lines ' - ' alpha:first b:second; print -l $lines
zmodload zsh/parameter
f() { print ${funcstack[1]} ${+functions[f]} }
f
print ${+builtins[print]} ${+commands[sh]} ${parameters[PATH]}
zmodload zsh/datetime
strftime '%Y-%m-%d %H:%M:%S' 0 | read d; TZ=UTC strftime '%Y-%m-%d' 86400
zmodload zsh/stat 2>/dev/null
zmodload -e zsh/zutil && print loaded
zmodload zsh/mathfunc; print $(( rand48(seed) >= 0 )) $(( log10(1000) ))
