// M20 phase 20s: the small differences from zsh 5.9 earlier M20 phases
// left (TODO.md's Left lists): searches of an association, an array added
// to in front of a function, xtrace of `case`, `~` with no $HOME under
// SH_FILE_EXPANSION, assignments alone in the background, a range started
// by an index search, `${(P)n}` with a subscript never closed, the status
// after a bad substitution, zerr's %c, a bare `!` in an array assignment
// and the history character of locals.  Expected values from zsh 5.9
// (`zsh -f`, `zsh -f -i` for the history character).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>

namespace jfsh {
namespace {

using test::Shell;

void expect(Shell& sh, strv script, strv out, strv err = {}) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// A search of a set association is set whether it finds anything or not
// (zsh's fetchvalue keeps the association as the value): `${+h[(r)x]}` is
// 1.  `[[ -v ]]` is issetvar's: true when the search finds something.
TEST(SmallLeftoversM20s, SearchOfAnAssociationIsSet) {
  Shell sh;
  expect(sh,
         "typeset -A h=(a 1 b 2) e\n"
         "for s in '(r)x' '(r)1' '(R)x' '(R)1' '(i)x' '(i)a' '(I)x' '(k)x' '(K)x' \\\n"
         "    '(e)x' '(e)a'; do\n"
         "  eval \"[[ -v h[$s] ]]; print -rn -- \\\"$s:\\$?\\${+h[$s]}\\${+e[$s]} \\\"\"\n"
         "done; print\n"
         "print -r -- \"<${h[(r)x]-d}> <${h[(R)x]-d}> <${h[(i)x]-d}> <${h[(k)x]+s}>\"\n"
         "typeset -A o=(a ''); [[ -v o[(r)] ]]; print $?",
         "(r)x:111 (r)1:011 (R)x:111 (R)1:011 (i)x:111 (i)a:011 (I)x:111 (k)x:111 (K)x:111 "
         "(e)x:100 (e)a:010 \n"
         "<> <> <> <s>\n"
         "0\n");
  expect(sh, "typeset -A h=(a 1); setopt nounset; print -r -- \"<${h[(r)x]}>\"", "<>\n");
}

// In front of a command an array assigned, or a word added to an array,
// is not exported (zsh's ALLEXPORT in addvars only reaches createparam and
// setstrvalue).
TEST(SmallLeftoversM20s, ArrayInFrontOfAFunctionNotExported) {
  Shell sh;
  expect(sh,
         "f() { typeset -p A }\n"
         "A=(1); A+=x f; A=(1); A+=(y) f; A=(y) f; typeset -A H; g() { typeset -p H }; H=(a b) g\n"
         "typeset -p A\n"
         "A=(1); A+=x env | grep -c '^A='\n"
         "B=1; h() { typeset -p B }; B+=x h\n"
         "integer I=1; i() { typeset -p I }; I+=2 i",
         "typeset -g -a A=( 1 x )\n"
         "typeset -g -a A=( 1 y )\n"
         "typeset -g -a A=( y )\n"
         "typeset -g -A H=( [a]=b )\n"
         "typeset -a A=( 1 )\n"
         "0\n"
         "export B=1x\n"
         "export -i I=3\n");
}

// xtrace shows each arm tried, as zsh's execcase: `case word (pat | pat)`
// up to the one that matches, a group's alternatives joined by `|`, the
// pattern as quote_tokenized_output writes it.
TEST(SmallLeftoversM20s, CaseIsTraced) {
  Shell sh;
  expect(sh,
         "PS4='+ '; set -x\n"
         "case a in (a) :; esac\n"
         "x='b c'; case $x in (a|b) ;; (b*) ;; esac\n"
         "case \"$x\" in a) ;; \"b c\") ;& z) ;; esac\n"
         "case x in ([xy]) ;| (*) ;; esac\n"
         "case 'a\"b' in (*\\\"*) ;; esac\n"
         "case '' in ('') ;; esac\n"
         "case a in x|y|a) ;; esac\n"
         "case a in (x | y | a) ;; esac\n"
         "case \"a b\" in (q\\ \"*\"\\$\\(x\\)) ;; (\\=a|=b|<1-2>|a~b|^c|\\#|\\\\) ;; esac",
         "",
         "+ case a (a)\n"
         "+ :\n"
         "+ x='b c' \n"
         "+ case b c (a|b)\n"
         "+ case b c (b*)\n"
         "+ case b c (a)\n"
         "+ case b c (b\\ c)\n"
         "+ case x ([xy])\n"
         "+ case x (*)\n"
         "+ case a\"b (*\"*)\n"
         "+ case  ()\n"
         "+ case a (x | y | a)\n"
         "+ case a (x|y|a)\n"
         "+ case a b (q\\ \\*\\$\\(x\\))\n"
         "+ case a b (\\=a|=b|<1-2>|a~b|^c|\\#|\\\\)\n");
  // A bad pattern's message comes in the middle of the line; a group is
  // named whole, and expanded whole before it is tried.
  // (A shell each, made in turn: the messages name the newest's line.)
  {
    Shell bad;
    expect(bad, "PS4='+ '; set -x; case a in ([) ;; esac", "",
           "+ case a ([jfsh:1: bad pattern: [\n)\n");
  }
  {
    Shell group;
    expect(group, "PS4='+ '; set -x; case a in (b|[) ;; esac", "",
           "+ case a (b|[jfsh:1: bad pattern: b|[\n)\n");
  }
  {
    Shell later;
    expect(later, "PS4='+ '; set -x; case a in (b|${x@}) ;; esac", "",
           "+ case a (jfsh:1: bad substitution\nb|)\n");
  }
  Shell whole;
  expect(whole, "i=0; case a in (a|$((i++))) ;; esac; print $i", "1\n");
}

// Under SH_FILE_EXPANSION a `~` that gives nothing ($HOME empty, or never
// set) leaves no word; without it the empty word stays.
TEST(SmallLeftoversM20s, TildeWithoutHome) {
  Shell sh;
  expect(sh,
         "unset HOME; setopt shfileexpansion; print -l a ~ b; a=(~ q); typeset -p a\n"
         "x=~; typeset -p x; unsetopt shfileexpansion; print -l a ~ b",
         "a\nb\ntypeset -a a=( q )\ntypeset x=''\na\n\nb\n");
  expect(sh, "HOME=; setopt shfileexpansion; print -l a ~ b ~/x ~\"\"", "a\nb\n/x\n~\n");
}

// Assignments or redirections alone don't go in the background: zsh's
// par_simple finds the `&` where the command word would be.
TEST(SmallLeftoversM20s, AssignmentsAloneInTheBackground) {
  Shell sh;
  expect(sh,
         "for c in 'x=1 &' 'x=1 &|' 'x=1 &!' '>/dev/null &' 'x=(a) 2>&1 &'"
         " 'cat </dev/null | x=1 &' '! x=1 &' 'nocorrect x=1 &'; do\n"
         "  eval \"$c\"; print $?\n"
         "done\n"
         "{ y=1 } & wait; print ${y-unset}",
         "1\n1\n1\n1\n1\n1\n1\n1\nunset\n",
         "(eval):1: parse error near `&'\n(eval):1: parse error near `&|'\n"
         "(eval):1: parse error near `&|'\n(eval):1: parse error near `&'\n"
         "(eval):1: parse error near `&'\n(eval):1: parse error near `&'\n"
         "(eval):1: parse error near `&'\n(eval):1: parse error near `&'\n");
}

// An (i)/(I) search can't start a range: zsh's getindex says so, but the
// assignment goes through the index found (`a[(i)c]+=x`), then the error
// ends the line.  On a number nothing is assigned here (zsh's 0 for `=`
// isn't copied); a second bound that is a search is no arithmetic, and
// an (r) or (R) search starting the range searches the number's text.
TEST(SmallLeftoversM20s, RangeStartedByAnIndexSearch) {
  Shell sh;
  expect(sh,
         "a=(a b c d); eval 'a[(i)c,(i)d]+=x'; print -r -- $a $?\n"
         "a=(a b c d); eval 'a[(i)c,(i)d]=x'; print -r -- $a\n"
         "a=(a b c d); eval 'a[(i)b,(i)d]+=(x y)'; print -r -- $a\n"
         "a=(a b c d); eval 'a[(I)z,(i)d]+=x'; print -r -- $a\n"
         "a=(a b c d); eval 'a[(i)z,(i)d]+=x'; print -r -- $a\n"
         "s=abcd; eval 's[(i)c,(i)d]+=x'; print -r -- $s\n"
         "a=(a b c d); eval 'a[(i)c,(i)d]+=x; print not'; print -r -- $a $?\n"
         "a=(a b c d); eval 'typeset \"a[(i)c,(i)d]=y\"'; print -r -- $a\n"
         "setopt ksharrays; a=(a b c d); eval 'a[(i)c,(i)d]+=x'; print -r -- ${a[@]}\n"
         "unsetopt ksharrays",
         "a b 3x d 1\na b x d\na b x y c d\n0x a b c d\na b c d 5x\nabcxd\na b 3x d 1\n"
         "a b y d\na b 2x d\n",
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n");
  expect(sh, "a=(a b c d); (( a[(i)c,2] = 7 )); print -r -- $a $?", "a b 7 d 2\n",
         "jfsh:1: invalid subscript\n");
  expect(sh,
         "integer j=5; eval 'j[(i)5,(i)d]+=1'; print $j\n"
         "eval 'j[1,(r)x]+=1'; print $j; eval 'j[1,(r)x]=1'; print $j\n"
         "j=5; eval 'j[2,(i)x]=3'; print $j\n"
         // An (r) or (R) search starting the range finds a character of
         // the number's text: from the first (none, going back) is whole.
         "j=5; eval 'j[(r)5,-1]+=1'; eval 'j[(R)7,-1]+=1'; print $j\n"
         "j=55; eval 'j[(R)5,-1]+=1'; print $j",
         "5\n5\n1\n3\n7\n55\n",
         "(eval):1: invalid subscript\n"
         "(eval):1: attempt to add to slice of a numeric variable\n"
         "(eval):1: attempt to add to slice of a numeric variable\n");
}

// `${(P)n}` reads one subscript, as zsh's fetchvalue; one never closed is
// an invalid subscript of a parameter that is set.
TEST(SmallLeftoversM20s, IndirectSubscriptNeverClosed) {
  Shell sh;
  expect(sh,
         "a=(xy yz z); s=abc; typeset -A h=(a b)\n"
         "for n in 'a[2' 'a[(i)y' 'a[' 's[2' 'h[a' 'u[2'; do\n"
         "  eval 'print -r -- \"<${(P)n}>\"'; print $?\n"
         "done\n"
         "n='a[2][2]'; print -r -- ${(P)n}; n='s[2,3][2]'; print -r -- ${(P)n}\n"
         "n='s[2]['; print -r -- ${(P)n}\n"
         "n='a[2'; eval 'print ${(P)+n}'; print $?",
         "1\n1\n1\n1\n1\n<>\n0\nyz\nbc\nb\n1\n",
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n"
         "(eval):1: invalid subscript\n(eval):1: invalid subscript\n");
}

// An error expanding a command's words leaves a status that isn't 0 as it
// is (a command substitution's in them too): zsh's zerr doesn't set it,
// and execcmd_exec only makes a 0 into 1.  Globbing, redirections and
// assignments set 1; typeset's assignments leave even 0.
TEST(SmallLeftoversM20s, StatusAfterABadSubstitution) {
  Shell sh;
  expect(sh,
         "f() { return 3 }\n"
         "(f; print ${zq_a@}); print $?\n"
         "(f; print ${x:Z}); print $?\n"
         "(f; print $(( 1/0 ))); print $?\n"
         "(f; ls ${zq_a@}); print $?\n"
         "(true; print $(exit 4)${zq_a@}); print $?\n"
         "(true; print ${zq_a@}); print $?\n"
         "(f; print *(Q)); print $?\n"
         "(f; print > ${zq_a@}); print $?\n"
         "(f; x=${zq_a@}); print $?\n"
         "(f; typeset x=${zq_a@}); print $?\n"
         "(true; typeset x=${zq_a@}); print $?\n"
         "f; eval 'print ${zq_a@}'; print $?",
         "3\n3\n3\n3\n4\n1\n1\n1\n1\n3\n0\n3\n",
         "jfsh:2: bad substitution\njfsh:3: unrecognized modifier `Z'\n"
         "jfsh:4: division by zero\njfsh:5: bad substitution\njfsh:6: bad substitution\n"
         "jfsh:7: bad substitution\njfsh:8: unknown file attribute: Q\n"
         "jfsh:9: bad substitution\njfsh:10: bad substitution\njfsh:11: bad substitution\n"
         "jfsh:12: bad substitution\n(eval):1: bad substitution\n");
}

// zerr's %c writes a byte from 0xc0 as `^` and the byte 0xc0 below it as
// it is (zsh 5.9), not through nicezputs.
TEST(SmallLeftoversM20s, ControlByteInAMessage) {
  Shell sh;
  expect(sh, "print $(( 1 \xc3 ))", "", "jfsh:1: bad math expression: illegal character: ^\x03\n");
  expect(sh, "print $(( 1 \xc0 ))", "",
         str("jfsh:1: bad math expression: illegal character: ^") + '\0' + "\n");
  // Other bytes are as before: `\M-` and the character 0x40 above.
  expect(sh, "print $(( 1 \xa5 ))", "", "jfsh:1: bad math expression: illegal character: \\M-e\n");
  // Only the byte %c gave, which the error carries: an error never told
  // (`${(#)x}`'s) leaves nothing for a later message, and text from
  // elsewhere goes through nicezputs, U+FFFF and a control byte after it
  // too.
  expect(sh, "x=1\xdb; : ${(#)x}; cd $'^\\ec'", "",
         "jfsh:cd:1: no such file or directory: ^^[c\n");
  test::Utf8Ctype utf8;
  expect(sh, "x=$'\\uffff\\e[31mR'; print -r -- ${(V)x}; cd \"$x\"", "\\uffff^[[31mR\n",
         "jfsh:cd:1: no such file or directory: \\uffff^[[31mR\n");
  expect(sh, "$'\\uffff\\x01cmd'", "", "jfsh:1: command not found: \\uffff^Acmd\n");
}

// In an array assignment `!` and `{` are words, a newline or `;`
// separates them (zsh's par_nl_wordlist).
TEST(SmallLeftoversM20s, BangInAnArrayAssignment) {
  Shell sh;
  expect(sh,
         "typeset -A h=(a !); typeset -p h\n"
         "a=(! x ! y !); typeset -p a\n"
         "a=(x; y\n!); typeset -p a\n"
         "a+=({); typeset -p a",
         "typeset -A h=( [a]=! )\n"
         "typeset -a a=( ! x ! y ! )\n"
         "typeset -a a=( x y ! )\n"
         "typeset -a a=( x y ! '{' )\n");
  expect(sh, "f() { a=(x; !); typeset -a d=(x;y) }; functions f",
         "f () {\n\ta=(x !) \n\ttypeset -a d=(x y) \n}\n");
}

// The history character is the innermost $histchars zsh holds special,
// which it decides when a local is made: the global, a local of the
// special (not `local -h`, nor one over a hidden parameter), or a prefix
// assignment's copy of one of those.  Flags changed later don't count.
TEST(SmallLeftoversM20s, HistoryCharacterOfLocalsAsMade) {
  Shell in;
  in.opts.assign(OPT_INTERACTIVE, true);
  in.opts.assign(OPT_SHINSTDIN, true);
  expect(in,
         "setopt banghist\n"
         "t() { local s='a!b@cXdYeZ'; print -r -- \"$1 ${(q)s}\" }\n"
         // A hidden global, `local +h`: the local is special.
         "typeset -h histchars; histchars=X\n"
         "fa() { local +h histchars=Y; t a1 }; fa; t a2\n"
         "typeset +h histchars; histchars='!^#'\n"
         // `local -h`, and a local over it: neither is special.
         "histchars=X; fb2() { local histchars=Z; t b2 }\n"
         "fb() { local -h histchars=Y; t b1; fb2 }; fb; histchars='!^#'\n"
         "fc2() { local +h histchars=Z; t c2 }; fc1() { local -h histchars=Y; fc2 }; fc1\n"
         // `typeset -g -h` hides the local made special, which stays so;
         // a local over it is plain.
         "histchars=X\n"
         "fd() { local histchars=Y; typeset -g -h histchars; t d1; fd2 }\n"
         "fd2() { local histchars=Z; t d2 }; fd; t d3\n"
         "fj() { local histchars=Y; typeset -gh histchars; histchars=Z; t i1 }; fj\n"
         "typeset +h histchars; histchars='!^#'\n"
         // A prefix assignment's copy is special when what it shadows is.
         "fm() { local -h histchars=Y; histchars=Z t m1 }; fm\n"
         "fu() { local -h histchars=Y; fu2 }; fu2() { histchars=Z t m2 }; fu\n"
         "typeset -h histchars; histchars=X\n"
         "histchars=Z t p1; fq() { local histchars=Y; histchars=Z t p2 }; fq\n"
         "fr() { local +h histchars=Y; histchars=Z t p3 }; fr\n"
         "typeset +h histchars; histchars='!^#'\n"
         // A local made over a prefix assignment's copy is the special's.
         "u() { local s='aZbW'; print -r -- \"$1 ${(q)s}\" }\n"
         "fr1() { histchars=Z fr2 }; fr2() { local histchars=W; u r1 }; fr1\n"
         "fm3() { local histchars=Y; histchars=Z fm4 }\n"
         "fm4() { typeset +h histchars; histchars=W u m3 }; fm3\n"
         "fp1() { histchars=Z fp2 }; fp2() { typeset +h histchars; histchars=W u p4 }; fp1",
         "a1 a!b@cXd\\YeZ\na2 a!b@c\\XdYeZ\nb1 a!b@c\\XdYeZ\nb2 a!b@c\\XdYeZ\n"
         "c2 a\\!b@cXdYeZ\nd1 a!b@cXd\\YeZ\nd2 a!b@cXd\\YeZ\nd3 a!b@c\\XdYeZ\n"
         "i1 a!b@cXdYe\\Z\nm1 a\\!b@cXdYeZ\nm2 a\\!b@cXdYeZ\np1 a!b@cXdYe\\Z\n"
         "p2 a!b@c\\XdYeZ\np3 a!b@cXdYe\\Z\nr1 aZb\\W\nm3 aZb\\W\np4 aZb\\W\n");
  // (So is $SECONDS': an integer.)
  expect(in, "fs1() { SECONDS=100 fs2 }; fs2() { local SECONDS; typeset -p SECONDS }; fs1",
         "typeset -i10 SECONDS=0\n");
}

}  // namespace
}  // namespace jfsh
