// M20 phase 20t: assignments in front of a command (TODO.md's Left lists).
// A special with a setter, or one side of a tie, is assigned in place and
// put back when the command is done (zsh's save_params and
// restore_params); a local made over a prefix assignment's copy of a
// parameter outside the function is made over that parameter, as zsh's;
// under KSH_ARRAYS a word in front of a function makes a new scalar.
// Expected values from zsh 5.9 (`zsh -f`, `zsh -f -i` for the history
// character); where zsh 5.9 crashes (a user's tie after the command) its
// intended values.

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(Shell& sh, strv script, strv out, strv err = {}) {
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
}

// `script` run by the jfsh binary as a file, as a shell started with
// nothing but $PATH (/usr/bin:/bin) and $HOME, its tied specials and all:
// what it writes, stderr with stdout.
void expect_run(strv script, strv out) {
  TempDir t;
  auto file = t.file("zq_m20t", script, test::sf::perms::owner_all);
  Shell sh;
  auto r = sh.run("(cd " + t.path.string() + " && env -i PATH=/usr/bin:/bin HOME=/h "
                  + str(JFSH_BINARY) + " --norouter -f " + file.filename().string() + " 2>&1)");
  EXPECT_EQ(r.out, out) << script;
}

// A local made over a prefix assignment's copy of a parameter outside the
// function is the function's: zsh assigned that parameter in place.  A
// special keeps the value once the local is gone, the local having the
// old one back when the command is done; a plain one that stood for
// nothing is a global, the local unset then; one that stood for a
// parameter has the local go then.
TEST(PrefixAssignM20t, LocalOverACopy) {
  expect_run("f() { IFS=: eval 'local IFS; typeset -p IFS'; typeset -p IFS }; f; typeset -p IFS\n"
             "IFS=$' \\t\\n\\0'\n"
             "g() { SECONDS=5 eval 'local SECONDS; typeset -p SECONDS' }; g; print ${SECONDS%%.*}\n"
             "h() { PATH=/x local PATH=/usr/bin; print -r -- $PATH }; h; print -r -- $PATH\n"
             "PATH=/usr/bin:/bin\n"
             "k() { x=5 local x; typeset -p x; print $? }; k; typeset -p x; unset x\n"
             "m() { x=5 eval 'local x=3; typeset -p x'; typeset -p x }; m; typeset -p x; unset x\n"
             "x=1; n() { x=5 local x; typeset -p x; x=7 }; n; typeset -p x\n"
             "HOME=/h; o() { HOME=/q local HOME; print -r -- $HOME }; o; print -r -- $HOME",
             "typeset IFS=''\n"
             "typeset IFS=$' \\t\\n\\C-@'\n"
             "typeset IFS=:\n"
             "typeset -i10 SECONDS=0\n"
             "5\n"
             "/usr/bin:/bin\n"
             "/x\n"
             "0\n"
             "typeset x=5\n"
             "typeset x=3\n"
             "typeset x=5\n"
             "typeset -g x=1\n"
             "typeset x=7\n"
             "/h\n"
             "/q\n");
}

// The other side of a tie assigned in front of a command is read through
// a local made of it ($FPATH of a local $fpath); a special's local takes
// any type the special does.
TEST(PrefixAssignM20t, LocalOverATiedSpecial) {
  expect_run("fpath=(/a /b); manpath=(/m)\n"
             "g() { local fpath manpath; typeset -p FPATH MANPATH }\n"
             "f() { FPATH=/x MANPATH=/y g }; f\n"
             "typeset -T TT tt=(a); g2() { local tt; typeset -p TT tt }; f2() { TT=/x g2 }; f2\n"
             "s() { local -F SECONDS; print ok }; SECONDS=100 s",
             "export -T FPATH fpath=(  )\n"
             "export -T MANPATH manpath=(  )\n"
             "export -T TT tt=''\n"
             "typeset tt=''\n"
             "ok\n");
}

// $histchars and $HISTCHARS are one value: either assigned in front of a
// command is seen through both, and what the command unset of them stays
// so (zsh puts back the name assigned alone).  Each name's environment
// entry changes only when it is assigned.
TEST(PrefixAssignM20t, HistoryCharactersAssignedInPlace) {
  Shell sh;
  expect(sh,
         "f() { print -r -- $histchars }; HISTCHARS=@ f; print -r -- $histchars\n"
         "u() { unset histchars; print -r -- \"${histchars-u} ${HISTCHARS-u}\" }\n"
         "HISTCHARS=@ u; print -r -- \"$histchars $HISTCHARS\"; histchars='!^#'\n"
         "unset histchars; h() { histchars=% }; HISTCHARS=@ h\n"
         "print -r -- \"${histchars-u} ${HISTCHARS-u}\"\n"
         "k() { unset HISTCHARS; HISTCHARS=V; print -r -- $histchars }; HISTCHARS=@ k\n"
         "print -r -- $histchars\n"
         "HISTCHARS=@ histchars='#' :; print -r -- $histchars\n"
         "(readonly histchars; r() { print -r -- $histchars }; HISTCHARS=@ r\n"
         " print -r -- $histchars)\n"
         "e() { env | grep -i '^histchars=' | sort }; HISTCHARS=@ histchars=% e\n"
         "(export HISTCHARS histchars; histchars=%; env | grep -i '^histchars=' | sort)",
         "@\n!^#\n"
         "u !^#\n !^#\n"
         "!^# !^#\n"
         "V\n!^#\n"
         "!^#\n"
         "@\n!^#\n"
         "HISTCHARS=@\nhistchars=%\n"
         "HISTCHARS=!^#\nhistchars=%\n");
}

// The history character quoting uses in a shell interactive on its
// stdin is the one assigned in place.
TEST(PrefixAssignM20t, HistoryCharacterQuotedInPlace) {
  Shell in;
  in.opts.assign(OPT_INTERACTIVE, true);
  in.opts.assign(OPT_SHINSTDIN, true);
  expect(in,
         "setopt banghist; x='a!b@cQdVe%f'\n"
         "f() { print -r -- A ${(q)x} $histchars }; HISTCHARS=@ f; print -r -- A2 ${(q)x}\n"
         "u() { unset histchars; print -r -- B ${(q)x} \"${histchars-u} ${HISTCHARS-u}\" }\n"
         "HISTCHARS=@ u; print -r -- B2 ${(q)x} \"$histchars $HISTCHARS\"; histchars='!^#'\n"
         "unset histchars; h() { histchars=% }; HISTCHARS=@ h\n"
         "print -r -- C ${(q)x} \"${histchars-u} ${HISTCHARS-u}\"; histchars='!^#'\n"
         "g() { unset histchars; HISTCHARS=Q; print -r -- D ${(q)x} }; histchars=@ g\n"
         "print -r -- D2 ${(q)x}\n"
         "k() { unset HISTCHARS; HISTCHARS=V; print -r -- E ${(q)x} $histchars }; HISTCHARS=@ k\n"
         "print -r -- E2 ${(q)x} $histchars\n"
         "HISTCHARS=@ histchars='%' eval 'print -r -- F ${(q)x}'; print -r -- F2 ${(q)x}\n"
         "(readonly histchars; r() { print -r -- G ${(q)x} $histchars }; HISTCHARS=@ r\n"
         " print -r -- G2 ${(q)x})",
         "A a!b\\@cQdVe%f @\nA2 a\\!b@cQdVe%f\n"
         "B a\\!b@cQdVe%f u !^#\nB2 a\\!b@cQdVe%f  !^#\n"
         "C a\\!b@cQdVe%f !^# !^#\n"
         "D a!b@c\\QdVe%f\nD2 a\\!b@cQdVe%f\n"
         "E a!b@cQd\\Ve%f V\nE2 a\\!b@cQdVe%f !^#\n"
         "F a!b@cQdVe\\%f\nF2 a\\!b@cQdVe%f\n"
         "G a!b\\@cQdVe%f @\nG2 a\\!b@cQdVe%f\n");
}

// Under KSH_ARRAYS a word assigned in front of a function makes the
// parameter anew, an exported scalar (zsh's addvars unsets it first),
// also where the function keeps it (POSIX_BUILTINS); a special is unset
// and stays special.
TEST(PrefixAssignM20t, KshArraysMakeAScalar) {
  expect_run("f() { typeset -p A }\n"
             "(setopt posixbuiltins ksharrays; A=(1); A+=x f; typeset -p A)\n"
             "(emulate sh; A=(1); A+=x f; typeset -p A)\n"
             "(emulate ksh; A=(1); A=y f; typeset -p A)\n"
             "(setopt posixbuiltins ksharrays; typeset -i A=3; A+=1 f)\n"
             "(setopt ksharrays; g() { typeset -p path }; path+=/x g)\n"
             "(setopt posixbuiltins ksharrays; g() { :; }; path+=/x g; typeset -p path)",
             "export A=x\nexport A=x\n"
             "export A=x\nexport A=x\n"
             "export A=y\nexport A=y\n"
             "export A=1\n"
             "typeset -g -aT PATH path=( /x )\n"
             "typeset -aT PATH path=( /x )\n");
}

// A tie is assigned in place: both sides show the value, a word assigned
// to either exports the scalar (which stays exported, as zsh's restore
// puts back the name assigned alone), an array assigned doesn't.
TEST(PrefixAssignM20t, TiedPairAssignedInPlace) {
  Shell sh;
  expect(sh,
         "typeset -T TT tt; tt=(a); f() { typeset -p TT tt; env | grep '^TT=' }\n"
         "tt+=b f; typeset -p TT tt",
         "export -T TT tt=( a b )\n"
         "typeset -g -aT TT tt=( a b )\n"
         "TT=a:b\n"
         "export -T TT tt=( a )\n"
         "typeset -aT TT tt=( a )\n");
  Shell sh2;
  expect(sh2,
         "typeset -T TT tt; tt=(a); f() { typeset -p TT tt; env | grep '^TT=' }\n"
         "TT=q:r f; tt=(q) f\n"
         "typeset -T -U UU uu=(a); i() { typeset -p UU uu }; UU=b:b i",
         "export -T TT tt=( q r )\n"
         "typeset -g -aT TT tt=( q r )\n"
         "TT=q:r\n"
         "typeset -g -T TT tt=( q )\n"
         "typeset -g -aT TT tt=( q )\n"
         "export -UT UU uu=( b )\n"
         "typeset -g -aUT UU uu=( b )\n");
  expect_run("g() { typeset -p PATH path }; PATH=/x:/y g; path=(/z) g; typeset -p PATH\n"
             "fpath=(/a); h() { typeset -p fpath FPATH; env | grep '^FPATH=' }\n"
             "fpath+=/x h; FPATH=/y h; typeset -p FPATH",
             "export -T PATH path=( /x /y )\n"
             "typeset -g -aT PATH path=( /x /y )\n"
             "export -T PATH path=( /z )\n"
             "typeset -g -aT PATH path=( /z )\n"
             "export -T PATH path=( /usr/bin /bin )\n"
             "typeset -g -aT FPATH fpath=( /a /x )\n"
             "export -T FPATH fpath=( /a /x )\n"
             "FPATH=/a:/x\n"
             "typeset -g -aT FPATH fpath=( /y )\n"
             "export -T FPATH fpath=( /y )\n"
             "FPATH=/y\n"
             "export -T FPATH fpath=( /a )\n");
}

// A special's setter runs in front of a command and again after it: $RANDOM
// is seeded (and drawn from once as it is exported, the environment
// keeping that value), $SECONDS counts from the value, $OPTIND is reset for
// the function, a special array stays one and isn't exported.
TEST(PrefixAssignM20t, SpecialsWithSettersInPlace) {
  Shell sh;
  // (The numbers are rand()'s, the C library's: seed 5's first three draws
  // are taken first and the rest said in terms of them.)
  auto r = sh.run("RANDOM=5; print $RANDOM; print $RANDOM $RANDOM");
  auto nl = r.out.find('\n');
  ASSERT_NE(nl, str::npos);
  str first = r.out.substr(0, nl), next = r.out.substr(nl + 1);
  expect(sh,
         "f() { print $RANDOM $RANDOM }; RANDOM=5 f; RANDOM=5 f\n"
         "RANDOM=5 env | grep '^RANDOM='\n"
         "g() { typeset -p OPTIND }; OPTIND=3 g; typeset -p OPTIND\n"
         "h() { print ${SECONDS%%.*} }; SECONDS=50 h; (( SECONDS < 50 )) && print back\n"
         "p() { typeset -p pipestatus argv; env | grep -c '^pipestatus=' }; pipestatus=5 argv=q p\n"
         "q() { print -r -- $PS1 }; PROMPT=yy q",
         next + next + "RANDOM=" + first + "\n"
         "export -i10 OPTIND=1\ntypeset -i10 OPTIND=1\n"
         "50\nback\n"
         "typeset -g -a pipestatus=( 5 )\ntypeset -g -a argv=(  )\n0\n"
         "yy\n");
}

// A tie's scalar assigned writes its array whatever the array's flags
// (zsh's colonarrsetfn): a read-only array takes the value, in front of a
// command or not.  (zsh 5.9 fails putting a user's tie back over a
// read-only array: its message is left out.)
TEST(PrefixAssignM20t, ReadOnlyArrayOfATie) {
  expect_run("(readonly path; PATH=/x /usr/bin/printenv PATH)\n"
             "(readonly path; f() { print -r -- $PATH }; PATH=/x f; print -r -- $PATH)\n"
             "(readonly fpath; g() { print -r -- $FPATH }; FPATH=/x g)\n"
             "(typeset -T TT tt=(a); readonly tt; TT=x /usr/bin/printenv TT)\n"
             "(typeset -T TT tt=(a); readonly tt; h() { print -r -- $TT }; TT=x h) 2>/dev/null\n"
             "(readonly path; PATH=/y:/z; print -r -- $path)\n"
             "(typeset -T TT tt=(a); readonly tt; TT=/w; print -r -- $TT $tt)\n",
             "/x\n/x\n/usr/bin:/bin\n/x\nx\nx\n/y /z\n/w /w\n");
}

// A user's tie has its array's words back as they were, none for an empty
// one; a special's empty array is one empty word (zsh's colonsplit).
TEST(PrefixAssignM20t, EmptyArrayOfATiePutBack) {
  expect_run("typeset -T TT tt; TT=x :; print $#tt\n"
             "f() { :; }; TT=x f; print $#tt\n"
             "typeset -T LD_X ld_x; g() { printenv LD_X }; LD_X=/a:/b g; print ${+LD_X} ${#ld_x}\n"
             "path=(); h() { print $#path }; PATH=/x h; print $#path; PATH=/usr/bin:/bin\n",
             "0\n0\n/a:/b\n1 0\n1\n1\n");
}

// A tie's scalar assigned (in front of a command or not) goes by its own
// -U, not its array's (zsh's colonarrsetfn and tiedarrsetfn).
TEST(PrefixAssignM20t, TiedScalarGoesByItsOwnUnique) {
  expect_run("typeset -U path; PATH=/usr/bin:$PATH /usr/bin/printenv PATH\n"
             "f() { print -r -- $PATH }; PATH=/usr/bin:$PATH f\n"
             "PATH=/usr/bin:$PATH command /usr/bin/printenv PATH\n"
             "PATH=/c:/c; print -r -- $PATH; PATH=/usr/bin:/bin\n"
             "typeset -U fpath; g() { print -r -- $FPATH }; FPATH=/c:/c g\n"
             "FPATH=/c:/c; print -r -- $FPATH\n"
             "typeset -U MANPATH; MANPATH=/m:/m; print -r -- $MANPATH\n",
             "/usr/bin:/usr/bin:/bin\n/usr/bin:/usr/bin:/bin\n/usr/bin:/usr/bin:/bin\n"
             "/c:/c\n/c:/c\n/c:/c\n/m\n");
}

// What is put back is the getter's value even of a name that was unset
// (zsh's copyparam): the other name of its storage keeps its value.  Two
// prefix assignments of a name around a local: the outer one unsets the
// global the inner one's local had (zsh's removelist).
TEST(PrefixAssignM20t, UnsetNameAndNestedCopiesPutBack) {
  expect_run("unset HISTCHARS; histchars=%; HISTCHARS=@ :; print -r -- $histchars ${HISTCHARS-u}\n"
             "histchars='!^#'; unset PROMPT; PS1=%; PROMPT=@ :; print -r -- $PS1\n"
             "unset HISTCHARS; f() { local histchars=%; HISTCHARS=@ :; print -r -- $histchars }\n"
             "f\n"
             "g() { x=5 eval 'x=6 local x; typeset -p x'; typeset -p x }; g; typeset -p x\n"
             "print $?\n",
             "% u\n%\n%\ntypeset -g x=5\n"
             "g:typeset: no such variable: x\nzq_m20t:typeset:5: no such variable: x\n1\n");
}

// Only assignment words (or a redirection) and `&`: a command `x=1` (or
// `fd`) not found, in the background (zsh's par_simple takes the word
// after exec, command or noglob as the command).
TEST(PrefixAssignM20t, AssignmentWordsInTheBackground) {
  expect_run("exec x=1 & wait $!; print $?\ncommand x=1 & wait $!; print $?\n"
             "noglob x=1 & wait $!; print $?\n{fd}>/dev/null & wait $!; print $?\n",
             "zq_m20t:1: command not found: x=1\n127\nzq_m20t:2: command not found: x=1\n127\n"
             "zq_m20t:3: command not found: x=1\n127\nzq_m20t:4: command not found: fd\n127\n");
}

}  // namespace
}  // namespace jfsh
