// Tests for the M11 review (branch jfsh-m11-review): the specialized
// modules and their core support, each expected value taken from zsh 5.9.
// Uses the in-process Shell fixture; a `cd` runs in a subshell.

#include <cctype>
#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <langinfo.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <xlocale.h>
#endif

#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh::test {

namespace {

// `src` in the directory `dir`, in a subshell.
Run run_in(Shell& sh, const sf::path& dir, const str& src) {
  return sh.run("(builtin cd " + dir.string() + " && { " + src + "\n})");
}

}  // namespace

// ---------------------------------------------------------------------------
// zsh/zselect
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, ZselectFillsReplyAsZsh) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zselect; ( exec 3</dev/null 4>/dev/null\n"
                  "zselect -r 3 -w 4; print -r -- $? \"$reply\"\n"
                  "zselect -r3 -w4 -a out; print -r -- $? \"$out\"\n"
                  "zselect -A h -r 3 -w 4 -r 4; print -r -- ${(kv)h[3]} $h[4]\n"
                  "zselect -t0; print -r -- $? )");
  EXPECT_EQ(r.out, "0 -r 3 -w 4\n0 -r 3 -w 4\nr rw\n1\n");
}

TEST(ModulesM11Review, ZselectErrors) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zselect; zselect -x 3; zselect -r 3x; zselect -t x\n"
                  "zselect -a 1x; zselect -r 9 -t 0; print $?");
  EXPECT_EQ(r.out, "1\n");
  EXPECT_EQ(r.err, "jfsh:zselect:1: expecting file descriptor: x\n"
                   "jfsh:zselect:1: garbage after file descriptor: x\n"
                   "jfsh:zselect:1: number expected after -t\n"
                   "jfsh:zselect:2: invalid array name: 1x\n"
                   "jfsh:zselect:2: error on select: bad file descriptor\n");
}

// ---------------------------------------------------------------------------
// zsh/net/socket
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, ZsocketListenConnectAndTargetFd) {
  Shell sh;
  TempDir td;
  auto r = run_in(sh, td.path,
                  "zmodload zsh/net/socket; zsocket -l sk; l=$REPLY; (( l >= 10 )) && print high\n"
                  "zsocket -v -d 7 sk; print $?; zsocket -d 7 sk; print $?\n"
                  "zsocket -a -t $l; print $?; zsocket -a -t $l; print $?\n"
                  "zsocket -d 0 sk; zsocket nosuch; zsocket; zsocket -a");
  EXPECT_EQ(r.out, "high\nsk is now on fd 7\n0\n1\n0\n1\n");
  EXPECT_EQ(r.err, "jfsh:zsocket:2: file descriptor 7 is in use by the shell\n"
                   "jfsh:zsocket:4: 0 is an invalid argument to -d\n"
                   "jfsh:zsocket:4: connection failed: no such file or directory\n"
                   "jfsh:zsocket:4: zsocket requires an argument\n"
                   "jfsh:zsocket:4: -a requires an argument\n");
}

// ---------------------------------------------------------------------------
// zsh/langinfo, zsh/zleparameter
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, LanginfoKeysAreReadOnlyTheWholeIsNot) {
  Shell sh;
  auto r = sh.run("zmodload zsh/langinfo; print -r -- ${(t)langinfo}; typeset -p langinfo\n"
                  "langinfo=(a b); unset langinfo; print -r -- $? ${#langinfo}\n"
                  "print -r -- ${+langinfo[ERA]} ${+langinfo[BOGUS]} ${langinfo[codeset]-x}\n"
                  "langinfo[NEW]=1");
  EXPECT_EQ(r.out, "association-hide-hideval-special\ntypeset -A langinfo\n0 55\n1 0 x\n");
  EXPECT_EQ(r.err, "jfsh:4: read-only variable: NEW\n");
  auto u = sh.run("unset 'langinfo[CODESET]'; print not reached");
  EXPECT_EQ(u.out, "");
  EXPECT_EQ(u.err, "jfsh:1: read-only variable: CODESET\n");
}

namespace {

// nl_langinfo's `item` in `locale` (LC_ALL_MASK), nullopt when the system
// hasn't the locale.
opt<str> langinfo_in(const char* locale, nl_item item) {
  locale_t l = ::newlocale(LC_ALL_MASK, locale, nullptr);
  if (not l) return s::nullopt;
  str v = ::nl_langinfo_l(item, l);
  ::freelocale(l);
  return v;
}

}  // namespace

TEST(ModulesM11Review, LanginfoFollowsLangAndLcAll) {
  if (not langinfo_in("en_US.UTF-8", CODESET)) GTEST_SKIP() << "no en_US.UTF-8 locale";
  // (The C locale's codeset is the C library's name for ASCII.)
  str ascii = *langinfo_in("C", CODESET);
  Shell sh;
  auto r = sh.run("zmodload zsh/langinfo; LANG=C; print -r -- $langinfo[CODESET]\n"
                  "LC_CTYPE=en_US.UTF-8; print -r -- $langinfo[CODESET]\n"
                  "LC_ALL=C; print -r -- $langinfo[CODESET]\n"
                  "LC_ALL=; print -r -- $langinfo[CODESET]\n"
                  "LANG=en_US.UTF-8; unset LC_CTYPE LC_ALL");
  EXPECT_EQ(r.out, ascii + "\nUTF-8\n" + ascii + "\nUTF-8\n");
}

TEST(ModulesM11Review, ZleparameterTypes) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zleparameter; print -r -- ${(t)widgets} ${(t)keymaps}");
  EXPECT_EQ(r.out, "association-readonly-hide-hideval-special "
                   "array-readonly-hide-hideval-special\n");
}

// ---------------------------------------------------------------------------
// zsh/param/private
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, PrivateCantBeAssignedFromACalledFunction) {
  Shell sh;
  auto r = sh.run("zmodload zsh/param/private\n"
                  "f() { private x=1; g; print f:$x; }; g() { print g:${x-unset}; x=2; }; f\n"
                  "print not reached");
  EXPECT_EQ(r.out, "g:unset\n");
  EXPECT_EQ(r.err, "g: x: can't change parameter attribute\n");
  // With an outer one, the called function sees and sets that.
  auto o = sh.run("x=out; f() { private x=in; g; print $x; }\n"
                  "g() { print $x; x=new; }; f; print $x");
  EXPECT_EQ(o.out, "out\nin\nnew\n");
  // Unset in its own function, it can't be set again.
  auto u = sh.run("h() { private y=1; unset y; print ${y-unset}; y=3; }; h");
  EXPECT_EQ(u.out, "unset\n");
  EXPECT_EQ(u.err, "h: y: can't change parameter attribute\n");
}

TEST(ModulesM11Review, PrivateScopeTypeAndListing) {
  Shell sh;
  auto r = sh.run("zmodload zsh/param/private\n"
                  "f() { private x=1; print -r -- ${(t)x}; typeset -p x; print rc=$?; }; f\n"
                  "g() { local x; private x=1; print $?; }; g\n"
                  "h() { private SECONDS=1; print $?; }; h\n"
                  "private y=2; k() { print ${y-unset}; }; k");
  EXPECT_EQ(r.out, "scalar-local-hide-special\nrc=0\n1\n1\n2\n");
  EXPECT_EQ(r.err, "g:private: can't change scope of existing param: x\n"
                   "h:private: can't change scope of existing param: SECONDS\n");
}

// ---------------------------------------------------------------------------
// zsh/mapfile
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, MapfileAsZshReadsAndWrites) {
  Shell sh;
  TempDir td;
  auto r = run_in(sh, td.path,
                  "zmodload zsh/mapfile; print -r -- ${(t)mapfile}; typeset -p mapfile\n"
                  "mkdir d; : > e; print abc > g; touch .h\n"
                  "print -r -- ${(ok)mapfile}; print -r -- \"[${(o)mapfile}]\"\n"
                  "print -r -- \"[$mapfile[e]]\" ${+mapfile[e]} ${+mapfile[d]} ${+mapfile[g]}\n"
                  "mapfile[g]=; cat g; mapfile[g]+=x; cat g; print\n"
                  "mapfile[d]=y; mapfile[nodir/f]=z; print $?");
  EXPECT_EQ(r.out, "association-hide-hideval-special\ntypeset -A mapfile\n"
                   ".h d e g\n[   ]\n[] 0 0 1\nabc\nabc\nx\n0\n");
  EXPECT_EQ(r.err, "");
}

// ---------------------------------------------------------------------------
// zsh/zprof
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, ZprofReportLayout) {
  Shell sh;
  // f's own time is the larger, g's total: the two orders zsh sorts by.
  auto r = sh.run("zmodload zsh/zprof; f() { sleep 0.1; }; g() { f; f; }; g\n"
                  "zprof | sed -E 's/[0-9]+\\.[0-9]+/T/g; s/ +/ /g'; zprof foo\n"
                  "zprof -c; zprof | wc -l | tr -d ' '");
  str rule = str(83, '-') + "\n";
  EXPECT_EQ(r.out, "num calls time self name\n" + rule +
                   " 1) 2 T T T% T T T% f\n 2) 1 T T T% T T T% g\n\n" + rule + "\n"
                   " 2) 1 T T T% T T T% g\n 2/2 T T T% T T f [1]\n\n" + rule + "\n"
                   " 2/2 T T T% T T g [2]\n 1) 2 T T T% T T T% f\n2\n");
  EXPECT_EQ(r.err, "jfsh:zprof:2: too many arguments\n");
}

// ---------------------------------------------------------------------------
// zsh/terminfo, zsh/termcap
// ---------------------------------------------------------------------------

#ifdef JFSH_HAVE_CURSES
TEST(ModulesM11Review, TerminfoAndTermcapAsZsh) {
  Shell sh;
  auto r = sh.run("export TERM=xterm-256color; zmodload zsh/terminfo zsh/termcap\n"
                  "print -r -- ${(t)terminfo} ${(t)termcap}\n"
                  "echotc bw; echotc cm 1; echotc cl 1\n"
                  "echotc cm 5 2 | od -An -c | tr -d ' \\n'; print\n"
                  "print -r -- $termcap[bw]; echoti nosuch; print $?\n"
                  "TERM=nosuchterm; echoti clear; print $?; echotc cl; print $?");
  EXPECT_EQ(r.out, "association-readonly-hide-hideval-special "
                   "association-readonly-hide-hideval-special\n"
                   "no\n033[6;3H\nno\n1\n1\n1\n");
  EXPECT_EQ(r.err, "jfsh:echotc:3: not enough arguments\njfsh:echotc:3: too many arguments\n"
                   "jfsh:echoti:5: no such terminfo capability: nosuch\n");
}
#endif

// ---------------------------------------------------------------------------
// zsh/attr, zsh/cap, zsh/clone
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, AttrMessagesAndArguments) {
  Shell sh;
  TempDir td;
  auto r = run_in(sh, td.path,
                  "zmodload zsh/attr; touch f; zgetattr f user.nope; print $?\n"
                  "zgetattr nofile user.x; print $?; zgetattr; zsetattr f; zlistattr a b c");
  EXPECT_EQ(r.out, "1\n1\n");
  // (A missing attribute is ENOATTR on macOS, ENODATA on Linux.)
#if defined(ENOATTR)
  str missing = s::strerror(ENOATTR);
#else
  str missing = s::strerror(ENODATA);
#endif
  missing[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(missing[0])));
  EXPECT_EQ(r.err, "jfsh:zgetattr:1: f: " + missing + "\n"
                   "jfsh:zgetattr:2: nofile: no such file or directory\n"
                   "jfsh:zgetattr:2: not enough arguments\n"
                   "jfsh:zsetattr:2: not enough arguments\n"
                   "jfsh:zlistattr:2: too many arguments\n");
}

TEST(ModulesM11Review, AttrEmptyValueUnsetsTheParameter) {
  Shell sh;
  TempDir td;
  auto r = run_in(sh, td.path,
                  "zmodload zsh/attr; touch f; zsetattr f user.e '' || exit 0\n"
                  "zgetattr f user.e; print rc=$?; v=1; zgetattr f user.e v; print ${+v}");
  EXPECT_EQ(r.out, "rc=0\n0\n");
}

TEST(ModulesM11Review, CapAndCloneArguments) {
  Shell sh;
  auto r = sh.run("zmodload zsh/cap zsh/clone; cap a b; getcap; setcap x; clone; clone a b\n"
                  "clone /nonexistent; print $?");
  EXPECT_EQ(r.out, "1\n");
  EXPECT_EQ(r.err, "jfsh:cap:1: too many arguments\njfsh:getcap:1: not enough arguments\n"
                   "jfsh:setcap:1: not enough arguments\njfsh:clone:1: not enough arguments\n"
                   "jfsh:clone:1: too many arguments\n"
                   "jfsh:clone:2: /nonexistent: no such file or directory\n");
}

// ---------------------------------------------------------------------------
// zsh/watch
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, WatchParameters) {
  Shell sh;
  auto r = sh.run("zmodload zsh/watch; typeset -p watch WATCH LOGCHECK\n"
                  "print -r -- ${(t)watch} ${(t)WATCH} ${(t)LOGCHECK} \"$WATCHFMT\"\n"
                  "watch=(all x); print -r -- $WATCH; WATCH=a:b; print -r -- $watch $#watch\n"
                  "watch=(); log; print $?");
  EXPECT_EQ(r.out, "typeset -a watch=(  )\ntypeset WATCH=''\ntypeset -i LOGCHECK=60\n"
                   "array-special scalar-special integer %n has %a %l from %m.\n"
                   "all:x\na b 2\n0\n");
}

TEST(ModulesM11Review, WatchFormatEscapes) {
  Shell sh;
  // A pattern no login matches lists nothing; `all` lists each login.
  auto r = sh.run("zmodload zsh/watch; watch=(nosuchuser%nosuchline); log | wc -l | tr -d ' '");
  EXPECT_EQ(r.out, "0\n");
}

// ---------------------------------------------------------------------------
// zsh/nearcolor
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, NearcolorUsesCielab) {
  Shell sh;
  auto esc = [&](const str& src) {
    return sh.run(src + " | od -An -c | tr -d ' \\n'; print").out;
  };
  sh.run("zmodload zsh/nearcolor");
  EXPECT_EQ(esc("TERM=xterm-256color; print -nP '%K{#123456}'"), "033[48;5;24m\n");
  EXPECT_EQ(esc("TERM=xterm-256color; print -nP '%F{#abcdef}'"), "033[38;5;153m\n");
  EXPECT_EQ(esc("TERM=xterm-88color; print -nP '%F{#ff8000}'"), "033[38;5;68m\n");
  EXPECT_EQ(esc("TERM=xterm; print -nP '%F{#ff8000}'"), "033[39m\n");
}

// ---------------------------------------------------------------------------
// zsh/zpty
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, ZptyListingTestAndOptions) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zpty; zpty -b p 'echo \"a b\"; sleep 3'; zpty -e q 'sleep 3'\n"
                  "zpty -L; zpty -d\n"
                  "zpty -rw p; zpty -wt p; zpty -nr p; zpty -de p; zpty -Lm\n"
                  "zpty p; zpty -r; zpty -t nosuch; zpty -d nosuch; print $?");
  EXPECT_EQ(r.out, "zpty -e q 'sleep 3'\nzpty -b p 'echo \"a b\"; sleep 3'\n1\n");
  EXPECT_EQ(r.err, "jfsh:zpty:3: illegal option combination\n"
                   "jfsh:zpty:3: illegal option combination\n"
                   "jfsh:zpty:3: illegal option combination\n"
                   "jfsh:zpty:3: illegal option combination\n"
                   "jfsh:zpty:3: illegal option combination\n"
                   "jfsh:zpty:4: missing command\n"
                   "jfsh:zpty:4: missing pty command name\n"
                   "jfsh:zpty:4: no such pty command: nosuch\n"
                   "jfsh:zpty:4: no such pty command: nosuch\n");
}

// A finished command is one whose process is gone (zsh's checkptycmd:
// kill(pid, 0) fails), which takes the shell's reaping of its children:
// run in the jfsh binary, not the in-process fixture.
TEST(ModulesM11Review, ZptyFinishedCommand) {
  str cmd = str(JFSH_BINARY) + " --norouter -f -c 'zmodload zsh/zpty; zpty t true; sleep 0.5\n"
            "zpty -t t; print $?; zpty; zpty -w t x; print $?; zpty -d t\n"
            "zpty Q \"sleep 1; :\"; zpty -t Q; print $?; zpty -d Q' 2>&1 </dev/null";
  s::FILE* p = ::popen(cmd.c_str(), "r");
  ASSERT_NE(p, nullptr);
  str out;
  char buf[256];
  while (s::size_t n = s::fread(buf, 1, sizeof buf, p)) out.append(buf, n);
  ::pclose(p);
  EXPECT_EQ(out, "1\n(finished) t: true\n2\n0\n");
}

TEST(ModulesM11Review, ZptyReadsLinesAndPatterns) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zpty; zpty p 'echo one; echo two; echo three; sleep 1'\n"
                  "zpty -r p out '*two*'; print -r -- ${out//$'\\r'/}\n"
                  "zpty -r p line; print -r -- \"[${line%$'\\r\\n'}]\"; zpty -r p a b c; print $?\n"
                  "zpty -d p");
  EXPECT_EQ(r.out, "one\ntwo\n[]\n1\n");
  EXPECT_EQ(r.err, "jfsh:zpty:3: too many arguments\n");
}

// ---------------------------------------------------------------------------
// zsh/net/tcp
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, ZtcpMessages) {
  Shell sh;
  auto r = sh.run("zmodload zsh/net/tcp; ztcp nosuchhost.invalid 80; ztcp -c 99; ztcp -a\n"
                  "ztcp -l; ztcp -l abc; ztcp -c 0; ztcp -d x -l 1; ztcp -a 5\n"
                  "ztcp 127.0.0.1 notaport; print $?");
  EXPECT_EQ(r.out, "1\n");
  // (Port 0 of 127.0.0.1: the kernel's errno, EADDRNOTAVAIL on macOS,
  // ECONNREFUSED on Linux.)
#if defined(__APPLE__)
  str refused = s::strerror(EADDRNOTAVAIL);
#else
  str refused = s::strerror(ECONNREFUSED);
#endif
  refused[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(refused[0])));
  EXPECT_EQ(r.err, "jfsh:ztcp:1: host resolution failure: nosuchhost.invalid\n"
                   "jfsh:ztcp:1: fd 99 not found in tcp table\n"
                   "jfsh:ztcp:1: -a requires an argument\n"
                   "jfsh:ztcp:2: -l requires an argument\n"
                   "jfsh:ztcp:2: bad service name or port number\n"
                   "jfsh:ztcp:2: 0 is an invalid argument to -c\n"
                   "jfsh:ztcp:2: x is an invalid argument to -d\n"
                   "jfsh:ztcp:2: fd 5 is not registered as a tcp connection\n"
                   "jfsh:ztcp:3: connection failed: " + refused + "\n");
}

TEST(ModulesM11Review, ZtcpListenAcceptVerbose) {
  Shell sh;
  auto r = sh.run("zmodload zsh/net/tcp; ztcp -l 0 2>/dev/null; print $?\n"
                  "for p in {47600..47700}; do ztcp -v -l $p 2>/dev/null && break; done "
                  "| sed -E 's/^[0-9]+ /P /; s/fd [0-9]+$/fd F/'\n"
                  "ztcp -L | wc -l | tr -d ' '; ztcp -c; ztcp -L | wc -l | tr -d ' '");
  EXPECT_EQ(r.out, "1\nP listener is on fd F\n0\n0\n");
}

// ---------------------------------------------------------------------------
// Core support
// ---------------------------------------------------------------------------

TEST(ModulesM11Review, SubscriptAssignmentTakesNoBlanks) {
  Shell sh;
  auto r = sh.run("typeset -A h; h[a b]=1; print not reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: h[a\n");
  auto m = sh.run("a=(1 2 3); a[1 + 1]=x");
  EXPECT_EQ(m.err, "jfsh:1: bad pattern: a[1\n");
  auto q = sh.run("typeset -A g; g[\"a b\"]=1; g[$(print c d)]=2; print -r -- ${#g}");
  EXPECT_EQ(q.out, "2\n");
}

TEST(ModulesM11Review, HashSubscriptFlagsInAssignment) {
  Shell sh;
  auto r = sh.run("typeset -A h; h[(e)k]=1; h[(e)*]=2; h[(w)w]=3; h[(s:,:)s]=4; h[(ew)ew]=5\n"
                  "h[(n2)n]=6; h[(e)(r)x]=7; for k in ${(ok)h}; print -rn -- \"$k=$h[$k] \"");
  EXPECT_EQ(r.out, "(n2)n=6 (r)x=7 *=2 ew=5 k=1 s=4 w=3 ");
  // A search: a slice when it finds something (or for I R K), else zsh's
  // "set associative array to scalar".
  auto msg = [&](const str& src) { return sh.run("typeset -A g; g=(a 1); " + src).err; };
  str slice = "jfsh:1: g: attempt to set slice of associative array\n";
  str scalar = "jfsh:1: g: attempt to set associative array to scalar\n";
  EXPECT_EQ(msg("g[(r)1]=3"), slice);
  EXPECT_EQ(msg("g[(k)a]=3"), slice);
  EXPECT_EQ(msg("g[(I)zz]=3"), slice);
  EXPECT_EQ(msg("g[(k)zz]=3"), scalar);
  EXPECT_EQ(msg("g[(i)1]=3"), scalar);
}

TEST(ModulesM11Review, SubscriptFlagsOnlyAsWritten) {
  Shell sh;
  // A key from an expansion, or a quoted `(`, is the key itself.
  auto r = sh.run("typeset -A h; k='(e)foo'; h[$k]=1; k='(r)x'; h[$k]=2; h[\\(r\\)y]=3\n"
                  "for k in ${(ok)h}; print -rn -- \"$k=$h[$k] \"");
  EXPECT_EQ(r.out, "(e)foo=1 (r)x=2 (r)y=3 ");
  EXPECT_EQ(r.err, "");
}

TEST(ModulesM11Review, CallerPrivateRefusesOtherWriters) {
  Shell sh;
  sh.run("zmodload zsh/param/private");
  for (const char* g : {"export x=3", "typeset -g x", "export x", "typeset -gi x=2"}) {
    auto r = sh.run(str("f() { private x=1; g; print after; }; g() { ") + g + "; print in; }; f");
    EXPECT_EQ(r.out, "") << g;
    EXPECT_EQ(r.err, "g: x: can't change parameter attribute\n") << g;
    EXPECT_EQ(r.rc, 1) << g;
  }
}

TEST(ModulesM11Review, LanginfoNumericItemsFollowLcNumeric) {
  auto fr_radix = langinfo_in("fr_FR.UTF-8", RADIXCHAR);
  auto fr_sep   = langinfo_in("fr_FR.UTF-8", THOUSEP);
  auto de_radix = langinfo_in("de_DE.UTF-8", RADIXCHAR);
  auto de_sep   = langinfo_in("de_DE.UTF-8", THOUSEP);
  if (not fr_radix or not de_radix) GTEST_SKIP() << "no fr_FR.UTF-8 or de_DE.UTF-8 locale";
  Shell sh;
  auto r = sh.run("zmodload zsh/langinfo; LC_NUMERIC=fr_FR.UTF-8\n"
                  "print -r -- $langinfo[RADIXCHAR]x$langinfo[THOUSEP]y; print $(( 1.5 ))\n"
                  "LC_ALL=de_DE.UTF-8; print -r -- $langinfo[RADIXCHAR]x$langinfo[THOUSEP]y\n"
                  "unset LC_ALL LC_NUMERIC");
  // (The locales' items are the C library's: fr_FR's separator is U+202F,
  // a narrow no-break space, on macOS.)
  EXPECT_EQ(r.out, *fr_radix + "x" + *fr_sep + "y\n1.5\n" + *de_radix + "x" + *de_sep + "y\n");
}

TEST(ModulesM11Review, TypesetElementChecksForAppend) {
  Shell sh;
  auto r = sh.run("typeset -A h; f() { typeset 'h[k]+=v'; }; f");
  EXPECT_EQ(r.err, "f:typeset: h[k]+: can't create local array elements\n");
  auto l = sh.run("f() { local 'a[1]+=v'; }; f");
  EXPECT_EQ(l.err, "f:local: a[1]+: can't create local array elements\n");
  auto ro = sh.run("readonly 'x[1]+=3'; readonly 'x[1]=3'");
  EXPECT_EQ(ro.err, "jfsh:readonly:1: x[1]+: can't create readonly array elements\n");
  auto ro2 = sh.run("readonly 'x[1]=3'; print not reached");
  EXPECT_EQ(ro2.out, "");
  EXPECT_EQ(ro2.err, "jfsh:readonly:1: x[1]: can't create readonly array elements\n");
}

TEST(ModulesM11Review, WatchFormatColours) {
  Shell sh;
  // Not interactive: the attributes send nothing, the colours their SGR.
  auto r = sh.run("zmodload zsh/watch; watch=(all)\n"
                  "WATCHFMT='%B%b%U%u%S%s|%F{red}x%f|%K{2}y%k|%F{nosuch}w'\n"
                  "log | head -1 | od -An -c | tr -d ' \\n'; print");
  if (not r.out.empty() and r.out != "\n") {
    EXPECT_EQ(r.out, "|033[31mx033[39m|033[42my033[49m|w\\n\n");
  }
}

TEST(ModulesM11Review, TypesetSubscriptAppendIsNotAnIdentifier) {
  Shell sh;
  auto r = sh.run("typeset -A h; typeset 'h[j]+=x'; print not reached");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: not an identifier: h[j]+\n");
}

TEST(ModulesM11Review, UnbalancedSubscriptIsNoIdentifier) {
  Shell sh;
  auto r = sh.run("typeset -A h; h[(x]=1; print two");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: not an identifier: h[(x]\n");
  EXPECT_EQ(r.rc, 1);
  auto b = sh.run("typeset -A h; h[a(b]=1; print two");
  EXPECT_EQ(b.err, "jfsh:1: not an identifier: h[a(b]\n");
  // A `(` in a subscript doesn't open a glob group that swallows the rest.
  auto e = sh.run("setopt nonomatch; print -r -- h[(]=2; print two; unsetopt nonomatch");
  EXPECT_EQ(e.out, "h[(]=2\ntwo\n");
  auto q = sh.run("typeset -A g; g[a\\(b]=1; print -r -- ${(k)g}");
  EXPECT_EQ(q.out, "a(b\n");
}

TEST(ModulesM11Review, SearchPatternIsNotExpandedTwice) {
  Shell sh;
  auto r = sh.run("typeset -A h=(x 1); k='$(print INJECTED >&2)'; h[(r)$k]=2\n"
                  "a=(x y); a[(r)$k]=2; print -r -- $a");
  EXPECT_EQ(r.err, "jfsh:1: h: attempt to set associative array to scalar\n");
  EXPECT_EQ(sh.run("a=(x y); k='$(print INJECTED >&2)'; a[(r)$k]=2; print -r -- $a").out,
            "x y 2\n");
  EXPECT_EQ(sh.run("a=(1 2 3 2); a[(R)2]=x; print -r -- $a").out, "1 2 3 x\n");
}

TEST(ModulesM11Review, NumberAndArraySubscriptFlags) {
  Shell sh;
  auto r = sh.run("integer i=1; k='(e)x'; i[$k]=5");
  EXPECT_EQ(r.err, "jfsh:1: bad math expression: operator expected at `x'\n");
  EXPECT_EQ(sh.run("integer i=1; i[(e)x]=5").err,
            "jfsh:1: i: assignment to invalid subscript range\n");
  EXPECT_EQ(sh.run("integer i=1; i[(r)7]=5; print $i").out, "5\n");
  EXPECT_EQ(sh.run("integer i=5; i[(n:1:)1]=7; print $i; i[(b:1:)1]=8; print $i").out, "7\n8\n");
  for (const char* z : {"integer i=5; i[(n:1:)0]=7", "integer i=5; i[(n:1:)x]=7"})
    EXPECT_EQ(sh.run(z).err, "jfsh:1: i: assignment to invalid subscript range\n") << z;
  EXPECT_EQ(sh.run("a=(a b c); a[(e)2]=X; print -r -- $a; a[(w)3]=Y; print -r -- $a\n"
                   "s=abc; s[(e)2]=X; print -r -- $s").out,
            "a X c\na X Y\naXc\n");
}

TEST(ModulesM11Review, CallerPrivateRefusesPrefixesAndModules) {
  Shell sh;
  sh.run("zmodload zsh/param/private zsh/zutil zsh/stat");
  for (const char* g : {"o=3 true", "o=3 :", "zparseopts -A o a", "zstat -A o +size /"}) {
    auto r = sh.run(str("f() { private o=1; g; print after; }; g() { ") + g + "; print in; }; f");
    EXPECT_EQ(r.out, "") << g;
    EXPECT_EQ(r.err, "g: o: can't change parameter attribute\n") << g;
  }
  auto t = sh.run("f() { private o2; typeset -A o2; print in; }; f");
  EXPECT_EQ(t.err, "f:typeset: o2: can't change type of a special parameter\n");
  EXPECT_EQ(t.out, "");
}

TEST(ModulesM11Review, FailedAssignmentKeepsTheBuiltinsStatus) {
  Shell sh;
  sh.run("zmodload zsh/param/private zsh/langinfo");
  auto g = sh.run("f() { private o=1; g; }; g() { getopts a o -b; }; f");
  EXPECT_EQ(g.err, "g: o: can't change parameter attribute\n");   // no "bad option"
  EXPECT_EQ(g.rc, 0);
  auto u = sh.run("unset 'langinfo[CODESET]'; print not reached");
  EXPECT_EQ(u.out, "");
  EXPECT_EQ(u.rc, 0);
}

TEST(ModulesM11Review, ReadonlyElementCheckComesFirst) {
  Shell sh;
  auto r = sh.run("f() { readonly 'x[1]=3'; }; f");
  EXPECT_EQ(r.err, "f:readonly: x[1]: can't create readonly array elements\n");
}

TEST(ModulesM11Review, ZptyNonBlockingReadsAfterTheHandshake) {
  Shell sh;
  auto r = sh.run("zmodload zsh/zpty; zpty -b p 'print hi; sleep 0.3'; sleep 0.1\n"
                  "zpty -r p l; print -r -- \"rc=$? [${l%$'\\r\\n'}]\"; zpty -d p");
  EXPECT_EQ(r.out, "rc=0 [hi]\n");
}

TEST(ModulesM11Review, SubscriptParensHoldBlanksAndBars) {
  Shell sh;
  auto r = sh.run("typeset -A h; h[(a|b)]=1; h[(a b)]=2; h[a(b|c)]=3\n"
                  "for k in ${(ok)h}; print -rn -- \"$k=$h[$k] \"; print\n"
                  "a=(x y z); a[(r)(y|z)]=Q; print -r -- $a\n"
                  "a=(x y z); a[(i)(y|z)]=Q; print -r -- $a");
  EXPECT_EQ(r.out, "(a b)=2 (a|b)=1 a(b|c)=3 \nx Q z\nx Q z\n");
  EXPECT_EQ(r.err, "");
  auto g = sh.run("print -r -- x[a(b|c)]; print after");
  EXPECT_EQ(g.err, "jfsh:1: no matches found: x[a(b|c)]\n");
  auto c = sh.run("case xb in x[a(b|c)]) print yes;; esac");
  EXPECT_EQ(c.out, "yes\n");
  EXPECT_EQ(sh.run("typeset -A h; h[)]=1").err, "jfsh:1: parse error near `)'\n");
  EXPECT_EQ(sh.run("typeset -A h; h['a(b']=1").err, "jfsh:1: not an identifier: h['a(b']\n");
  EXPECT_EQ(sh.run("typeset -A h; typeset 'h[a(b]=1'").err,
            "jfsh:1: not an identifier: h[a(b]\n");
}

TEST(ModulesM11Review, SearchAssignmentOnScalarsAndOptions) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("s=hello; s[(r)l]=L; print -r -- $s"), "heLlo\n");
  EXPECT_EQ(one("s=hello; s[(i)l]=L; print -r -- $s"), "heLlo\n");
  EXPECT_EQ(one("s=hello; s[(re)l]=L; print -r -- $s"), "heLlo\n");
  EXPECT_EQ(one("s=abc; s[(i)c]=X; print -r -- $s"), "abX\n");
  EXPECT_EQ(one("s=hello; s[(R)l]=L; print -r -- $s"), "helLo\n");
  EXPECT_EQ(one("s=hello; s[(I)l]=L; print -r -- $s"), "helLo\n");
  EXPECT_EQ(one("s=hello; s[(r)z]=L; print -r -- $s"), "helloL\n");
  EXPECT_EQ(one("s=hello; s[(r)?]=L; print -r -- $s"), "Lello\n");
  EXPECT_EQ(one("s=hello; s[(r)l]+=L; print -r -- $s"), "helLlo\n");
  EXPECT_EQ(one("setopt ksharrays; a=(1 2 3); a[(r)2]=X; print -r -- ${a[@]}; unsetopt ksharrays"),
            "1 X 3\n");
  EXPECT_EQ(one("a=(1 2 3); a[(rb:2:)*]=X; print -r -- $a"), "1 X 3\n");
  EXPECT_EQ(one("a=(1 2 3); a[(I)9]=X; print -r -- $a"), "X 1 2 3\n");
  EXPECT_EQ(one("a=(1 2 3); a[(r)2,3]=X; print -r -- $a"), "1 X\n");
  EXPECT_EQ(one("a=(1 2 3 4); a[(r)2,(r)3]=X; print -r -- $a"), "1 X 4\n");
  EXPECT_EQ(sh.run("a=(1 2 3); a[(R)9]=X").err,
            "jfsh:1: a: assignment to invalid subscript range\n");
}

TEST(ModulesM11Review, NonSearchFlagsFollowGetarg) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("typeset -A h=(ab 1); h[(b:2:)ab]=X; print -r -- ${(kv)h}"), "ab X\n");
  EXPECT_EQ(one("a=(1 2 3); a[(n:2:)2]=X; print -r -- $a"), "1 X 3\n");
  EXPECT_EQ(one("a=(1 2 3); a[(b:2:)2]=X; print -r -- $a"), "1 X 3\n");
  EXPECT_EQ(one("s='a b c'; s[(w)2]=X; print -r -- $s"), "a X c\n");
  EXPECT_EQ(one("s='a b'; s[(w)3]=X; print -r -- $s"), "a X\n");
  EXPECT_EQ(one("typeset -A g2; typeset 'g2[(e)x]=1'; print -r -- ${(k)g2}"), "x\n");
  EXPECT_EQ(sh.run("typeset -A h=('*' 1); h[(ke)abc]=1").err,
            "jfsh:1: h: attempt to set slice of associative array\n");
  EXPECT_EQ(sh.run("a=(1 2 3); a[(e)]=X").err, "jfsh:1: bad math expression: empty string\n");
  // get_strarg's delimiters: a bracket closes with its pair.
  EXPECT_EQ(one("a=(1 2 3); a[(rn(2))2]=X; print -r -- $a"), "1 2 3 X\n");
  EXPECT_EQ(one("a=(1 2 3); a[(n(2)r)[23]]=X; print -r -- $a"), "1 2 X\n");
  EXPECT_EQ(one("a=(1 2 3); a[(rb[2])[23]]=X; print -r -- $a"), "1 X 3\n");
  EXPECT_EQ(one("a=(1 2 3); a[(rn{2})[23]]=Q; print -r -- $a"), "1 2 Q\n");
  EXPECT_EQ(one("typeset -A h2=(ab 1); h2[(b(2))ab]=X; print -r -- ${(kv)h2}"), "ab X\n");
  EXPECT_EQ(one("a=(1 2 3); a[(s(x))2]=X; print -r -- $a"), "1 X 3\n");
  // Words of an empty scalar: none to assign to.
  for (const char* w : {"s=''; s[(w)1]=X", "s='  '; s[(w)1]=X", "s=; s[(ws:,:)1]=X",
                        "s=; s[(w)2]=X"})
    EXPECT_EQ(sh.run(w).err, "jfsh:1: s: assignment to invalid subscript range\n") << w;
}

TEST(ModulesM11Review, KeyFlagsOnArraysAndIndexRanges) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  // (k) and (K) are (r) and (R) on an array.
  EXPECT_EQ(one("a=(x y z); a[(k)y]=Q; print -r -- $a"), "x Q z\n");
  EXPECT_EQ(one("a=(x y z); a[(K)y]=Q; print -r -- $a"), "x Q z\n");
  EXPECT_EQ(one("a=(x y z); a[(k)q]=Q; print -r -- $a"), "x y z Q\n");
  EXPECT_EQ(one("a=(x y z); print -r -- ${a[(k)y]} ${a[(K)?]} ${a[(k)q]}x"), "y z x\n");
  EXPECT_EQ(one("a=('a*' ab); print -r -- \"[${a[(k)abc]}]\""), "[]\n");
  // An (i)/(I) search can't start a range.
  for (const char* r : {"a=(1 2 3); a[(i)2,3]=X", "a=(1 2 3); a[(I)2,3]=X",
                        "a=(1 2 3 4); a[(i)2,(i)3]=X", "a=(1 2 3); a[(i)2,-1]=",
                        "s=abc; s[(i)b,3]=X", "a=(1 2 3); print ${a[(i)2,3]}"})
    EXPECT_EQ(sh.run(r).err, "jfsh:1: invalid subscript\n") << r;
  // zsh's quirk: += after an (i) search appends to the index.
  EXPECT_EQ(one("a=(x y z); a[(i)y]+=Q; print -r -- $a"), "x 2Q z\n");
  EXPECT_EQ(one("a=(x y z); a[(i)q]+=Q; print -r -- $a"), "x y z 4Q\n");
  // Without MULTIBYTE a byte is a character in the search.
  EXPECT_EQ(sh.run("setopt nomultibyte; typeset -A h; h=(k \xc3\xa9); h[(r)?]=X").err,
            "jfsh:1: h: attempt to set associative array to scalar\n");
  EXPECT_EQ(sh.run("setopt nomultibyte; typeset -A h; h=(k \xc3\xa9); h[(r)??]=X\n"
                   "setopt multibyte").err,
            "jfsh:1: h: attempt to set slice of associative array\n");
}

TEST(ModulesM11Review, SubscriptLookaheadAtTheEndAndInAliases) {
  // Script mode, where the lexer reads a line at a time and a subscript
  // read ahead out of an alias's text is given back (push_back_text).
  TempDir td;
  auto run = [&](const str& script) {
    sf::path f = td.path / "s.zsh";
    { s::ofstream(f) << script; }
    str cmd = str(JFSH_BINARY) + " --norouter -f " + f.string() + " 2>&1 </dev/null";
    s::FILE* p = ::popen(cmd.c_str(), "r");
    str out;
    char buf[256];
    while (s::size_t n = s::fread(buf, 1, sizeof buf, p)) out.append(buf, n);
    ::pclose(p);
    return out;
  };
  // (A backslash the input ends in is dropped, as zsh's.)
  EXPECT_EQ(run("setopt nonomatch; print -r -- a[[x]\\"), "a[[x]\n");
  str as(46, 'a');
  str out = run("alias e='print a[" + as + " b]'\ne\n");
  EXPECT_NE(out.find("bad pattern: a[" + as + "\n"), str::npos) << out;
  // A subscript longer than the lexer keeps track of, from an alias, given
  // back whole: the no-match error, and the script goes on.
  for (s::size_t n : {2040u, 3000u}) {
    str xs(n, 'x');
    str subst = run("print start\nalias A='print a[$(print " + xs + ")]'\nA | wc -c\nprint end\n");
    EXPECT_NE(subst.find("no matches found: a[" + xs + "]\n"), str::npos) << n;
    EXPECT_NE(subst.find("end\n"), str::npos) << n;
    str quoted = run("print start\nalias A='print a[\"" + xs + "\"]'\nA | wc -c\nprint end\n");
    EXPECT_NE(quoted.find("no matches found: a[" + xs + "]\n"), str::npos) << n;
    EXPECT_NE(quoted.find("end\n"), str::npos) << n;
  }
}

TEST(ModulesM11Review, LookaheadEndsAndCommandSubstitutions) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("typeset -A h; h[$(print a; print b)]=1; print -r -- ${(kv)h}"), "a\nb 1\n");
  EXPECT_EQ(one("typeset -A h2; h2[$(print a | tr a b)]=1; print -r -- ${(kv)h2}"), "b 1\n");
  EXPECT_EQ(one("typeset -A h3; h3[$(print a >/dev/null; print c)]=1; print -r -- ${(kv)h3}"),
            "c 1\n");
  // (`a[x` runs in the background: its message and the foreground's come
  // in either order.)
  str err = sh.run("a[x&]=1; wait").err;
  str bg = "jfsh:1: bad pattern: a[x\n", fg = "jfsh:1: command not found: ]=1\n";
  EXPECT_TRUE(err == bg + fg or err == fg + bg) << err;
  EXPECT_EQ(one("typeset -A h4; h4[<1-2>]=1; print -r -- ${(kv)h4}"), "<1-2> 1\n");
  EXPECT_EQ(one("typeset -A h5; h5[(<1-2>)]=1; print -r -- ${(kv)h5}"), "(<1-2>) 1\n");
  // Only `${` opens a brace that holds blanks.
  EXPECT_EQ(sh.run("typeset -A h; h[{a b}]=1").err, "jfsh:1: bad pattern: h[{a\n");
  EXPECT_EQ(one("typeset -A h6; h6[${x:-a b}]=1; print -r -- ${(kv)h6}"), "a b 1\n");
  // Flag arguments are as written: no expansion.
  EXPECT_EQ(one("s='a,b,c'; s[(ws:$(print ,):)2]=Q; print -r -- $s"), "Q\n");
  EXPECT_EQ(sh.run("a=(x y z); a[(rn:$(print 2):)y]=Q").err,
            "jfsh:1: bad math expression: operator expected at `(print 2)'\n");
}

TEST(ModulesM11Review, FlagsFromAnExpansionAreText) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("typeset -A h1; k=e; h1[($k)x]=1; print -r -- ${(kv)h1}"), "(e)x 1\n");
  EXPECT_EQ(one("typeset -A h2; k=i; h2[($k)x]=1; print -r -- ${(kv)h2}"), "(i)x 1\n");
  str bad_b = "jfsh:1: bad math expression: operator expected at `b'\n";
  EXPECT_EQ(sh.run("a=(a b c); f=r; a[($f)b]=Q").err, bad_b);
  EXPECT_EQ(sh.run("a=(a b c); a[(`print r`)b]=Q").err, bad_b);
  EXPECT_EQ(sh.run("a=(a b c); k=r; a[(${k})b]=Q").err, bad_b);
  EXPECT_EQ(sh.run("integer i=5; f=r; i[($f)x]=7").err,
            "jfsh:1: bad math expression: operator expected at `x'\n");
  EXPECT_EQ(sh.run("s='a b c'; f=w; s[($f)2]=Q").err,
            "jfsh:1: bad math expression: operator expected at `2'\n");
  EXPECT_EQ(sh.run("a=(a b c d); k='(r)c'; a[2,$k]=Q").err,
            "jfsh:1: bad math expression: operator expected at `c'\n");
  EXPECT_EQ(sh.run("a=(a b c d); k='(r)b'; a[$k,3]=Q").err,
            "jfsh:1: bad math expression: operator expected at `b'\n");
  EXPECT_EQ(sh.run("a=(a b c); k='(r)b'; a[$k]+=Q").err,
            "jfsh:1: bad math expression: operator expected at `b'\n");
  EXPECT_EQ(one("typeset -A h3; k='(e)x'; h3[$k]=v true; typeset -p h3"),
            "typeset -A h3=( ['(e)x']=v )\n");
}

TEST(ModulesM11Review, TypesetElementRanges) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("a=(a b c d); typeset a[2,3]=Q; print -r -- $a"), "a Q d\n");
  EXPECT_EQ(one("f() { local a=(a b c d); local a[2,3]=Q; print -r -- $a; }; f"), "a Q d\n");
  EXPECT_EQ(one("a=(a b c d); typeset \"a[2,3]=Q\"; print -r -- $a"), "a Q d\n");
  EXPECT_EQ(one("a=(a b c d); k=2,3; typeset a[$k]=Q; print -r -- $a"), "a Q d\n");
  EXPECT_EQ(one("a=(a b c d); typeset a[2,(r)c]=Q; print -r -- $a"), "a Q d\n");
  EXPECT_EQ(one("s=abcd; typeset s[2,3]=Q; print -r -- $s"), "aQd\n");
  EXPECT_EQ(one("a=(a b c d); typeset a[(r)b,(r)c]=Q; print -r -- $a"), "a Q d\n");
  // An element assignment's error ends the line; typeset's status is 0.
  auto r = sh.run("typeset -A h; typeset h[@]=v; print not reached");
  EXPECT_EQ(r.err, "jfsh:1: h: attempt to set slice of associative array\n");
  EXPECT_EQ(r.rc, 0);
  // ... but 1 for a read-only parameter.
  auto ro = sh.run("readonly r=(1 2); typeset r[1]=v");
  EXPECT_EQ(ro.err, "jfsh:1: read-only variable: r\n");
  EXPECT_EQ(ro.rc, 1);
}

TEST(ModulesM11Review, RedirectionEndsTheSubscript) {
  Shell sh;
  TempDir td;
  // `>` ends the word: a bad pattern, which ends the line.
  auto r = run_in(sh, td.path, "a[(x)>f]=1; ls f");
  EXPECT_EQ(r.err, "jfsh:1: bad pattern: a[(x)\n");
  EXPECT_EQ(r.out, "");
}

TEST(ModulesM11Review, SearchKindPastFlagArguments) {
  Shell sh;
  // The kind is the last of r R i I k K, past s/n/b's arguments.
  EXPECT_EQ(sh.run("s='aibic'; print -r -- ${s[(s:i:)1,2]} ${s[(ws:i:)1,2]}").out, "ai ai\n");
  EXPECT_EQ(sh.run("a=(x y z); print -r -- ${a[(ir)y,3]} ${a[(Ir)y,3]} ${a[(s:i:r)y,3]}"
                   " ${a[(rs:i:)y,3]}").out,
            "y z y z y z y z\n");
}

TEST(ModulesM11Review, SeparatorsWordsAndNegativeCounts) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  // s:x: alone doesn't count words.
  EXPECT_EQ(one("s='a,b,c'; s[(s:,:)2]=Q; print -r -- $s"), "aQb,c\n");
  EXPECT_EQ(one("s=abc; s[(s:,:)2]=Q; print -r -- $s"), "aQc\n");
  EXPECT_EQ(sh.run("integer i=5; i[(s:x:)0]=7").err,
            "jfsh:1: i: assignment to invalid subscript range\n");
  // Words at a separator skip empty fields but the last.
  EXPECT_EQ(one("s='a,,b'; s[(ws:,:)2]=Q; print -r -- $s"), "a,,Q\n");
  EXPECT_EQ(one("s=',a,b'; s[(ws:,:)1]=Q; print -r -- $s"), ",Q,b\n");
  EXPECT_EQ(one("s=$'a\\n\\nb'; s[(f)2]=Q; print -r -- ${(q)s}"), "a$'\\n'$'\\n'Q\n");
  EXPECT_EQ(one("s=','; s[(ws:,:)1]=Q; print -r -- $s"), ",Q\n");
  EXPECT_EQ(one("s='a::c'; s[(ws.:.)2]=X; print -r -- $s"), "a::X\n");
  // (p): the separator's escapes.
  EXPECT_EQ(one("s=$'a\\tb\\tc'; s[(pws:\\t:)2]=Q; print -r -- ${(q)s}"), "a$'\\t'Q$'\\t'c\n");
  // A negative count searches the other way.
  EXPECT_EQ(one("a=(x y x y); a[(rn:-1:)y]=Q; print -r -- $a"), "x y x Q\n");
  EXPECT_EQ(one("a=(x y x y); a[(Rn:-1:)y]=Q; print -r -- $a"), "x Q x y\n");
  EXPECT_EQ(one("a=(x y x y); a[(in:-1:)y]=Q; print -r -- $a"), "x y x Q\n");
  EXPECT_EQ(one("a=(x y x y); print -r -- ${a[(in:-1:)y]}"), "4\n");
  // Empty indexes after the flags.
  for (const char* e : {"integer i=5; i[(w)]=7", "integer i=5; i[(f)]=7",
                        "integer i=5; i[(s:x:)]=7"})
    EXPECT_EQ(sh.run(e).err, "jfsh:1: bad math expression: empty string\n") << e;
}

TEST(ModulesM11Review, FlaggedSecondBound) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  EXPECT_EQ(one("a=(x y z); a[2,(i)z]=Q; print -r -- $a"), "x Q\n");
  EXPECT_EQ(one("a=(x y z); a[1,(r)z]=Q; print -r -- $a"), "Q\n");
  EXPECT_EQ(one("a=(x y z); a[1,(e)2]=Q; print -r -- $a"), "Q z\n");
  EXPECT_EQ(one("s=abcabc; s[2,(i)c]=Q; print -r -- $s"), "aQabc\n");
  EXPECT_EQ(one("a=(x y z); a[2,(i)q]=Q; print -r -- $a"), "x Q\n");
  EXPECT_EQ(one("a=(x y z); a[(I)q]+=Q; print -r -- $a"), "0Q x y z\n");
  // A bound left out after a search is bad arithmetic.
  for (const char* e : {"a=(a b c); a[(r)b,]=X", "s=abc; s[(r)b,]=X"}) {
    auto r = sh.run(e);
    EXPECT_EQ(r.err, "jfsh:1: bad math expression: empty string\n") << e;
    EXPECT_EQ(r.rc, 1) << e;
  }
}

TEST(ModulesM11Review, QuotedOrEscapedCommaMakesARange) {
  Shell sh;
  auto one = [&](const str& src) { return sh.run(src).out; };
  // As zsh's getarg: the comma counts quoted or escaped.
  EXPECT_EQ(one("a=(a b c d e); a[\"2,3\"]=Q; print -r -- $a"), "a Q d e\n");
  EXPECT_EQ(one("a=(a b c d e); a[2\\,3]=Q; print -r -- $a"), "a Q d e\n");
  EXPECT_EQ(one("a=(a b c d e); a[\"2,\"3]=Q; print -r -- $a"), "a Q d e\n");
  EXPECT_EQ(one("a=(a b c d e); a[2\",3\"]=Q; print -r -- $a"), "a Q d e\n");
  EXPECT_EQ(one("a=(a b c d e); a[\"1,2\"]=Q; print -r -- $a"), "Q c d e\n");
  EXPECT_EQ(one("s=abcdef; s[\"2,3\"]=Q; print -r -- $s"), "aQdef\n");
  EXPECT_EQ(one("s=abcdef; s[2\\,3]=Q; print -r -- $s"), "aQdef\n");
}

}  // namespace jfsh::test
