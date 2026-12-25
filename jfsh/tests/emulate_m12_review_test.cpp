// Tests for the M12 review (branch jfsh-m12-review): the emulate builtin,
// sticky emulation, invocation by name, and the emulation options' code
// paths, each expected value taken from zsh 5.9.  Uses the in-process
// Shell fixture (run_script where the options change how later lines are
// read), and the binary for what depends on how the shell was started.

#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>

#include <jfsh/exec/loop.h>
#include <shell_fixture.h>

namespace jfsh::test {

namespace {

str out(Shell& sh, strv src) { return sh.run(src).out; }

#ifdef JFSH_BINARY
struct Proc {
  int rc;
  str out;
};

// Runs the jfsh binary with argv[0] `name` (the emulation and the login
// `-` come from it), `args`, and an environment of `env` only; stdout and
// stderr together.
Proc run_named(const str& name, const vec<str>& args, const vec<str>& env = {}) {
  TempDir io;
  sf::path out_path = io.path / "out";
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open("/dev/null", O_RDONLY);
    int fd  = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(fd, 1);
    ::dup2(fd, 2);
    // (Not the system's zsh files: /etc/zprofile sets $PATH on macOS.)
    vec<char*> argv{const_cast<char*>(name.c_str()), const_cast<char*>("--no-zsh-compat-rc")};
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    vec<str> envs = env;
    envs.emplace_back("PATH=/usr/bin:/bin");
    vec<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  s::ifstream f{out_path};
  return {WIFEXITED(st) ? WEXITSTATUS(st) : -1, str(s::istreambuf_iterator<char>(f), {})};
}
#endif

}  // namespace

// ---------------------------------------------------------------------------
// The emulate builtin (zsh's bin_emulate)
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, ModeComesFromTheFirstLetter) {
  Shell sh;
  // zsh's emulate(): c, k, s or b, after an `r`; anything else is zsh.
  auto r = sh.run("emulate perl; emulate; emulate rksh; emulate; emulate rcsh; emulate;"
                  " emulate bourne; emulate; emulate ''; emulate; emulate -- sh; emulate");
  EXPECT_EQ(r.out, "zsh\nksh\ncsh\nsh\nzsh\nsh\n");
  EXPECT_EQ(r.err, "");
}

TEST(EmulateM12Review, ErrorsAreZshs) {
  Shell sh;
  auto r = sh.run("emulate -L; emulate -R; emulate -x; emulate -l zsh -c x;"
                  " emulate -L sh -c true; emulate sh x; emulate sh -c; emulate sh -o;"
                  " emulate sh -o nosuch; emulate sh --extendedglob; emulate sh -b -c x;"
                  " echo end");
  EXPECT_EQ(r.out, "end\n");
  EXPECT_EQ(r.err,
            "jfsh:emulate:1: not enough arguments\n"
            "jfsh:emulate:1: not enough arguments\n"
            "jfsh:emulate:1: bad option: -x\n"
            "jfsh:emulate:1: too many arguments for -l\n"
            "jfsh:emulate:1: option -L incompatible with -c\n"
            "jfsh:emulate:1: unknown argument x\n"
            "jfsh:emulate:1: string expected after -c\n"
            "jfsh:emulate:1: string expected after -o\n"
            "jfsh:emulate:1: no such option: nosuch\n"
            "jfsh:emulate:1: bad option string: '--extendedglob'\n"
            "jfsh:emulate:1: unknown argument -c\n");
}

TEST(EmulateM12Review, DashLListsTheEmulationOptions) {
  Shell sh;
  // Each option the emulation sets (-R: all but the special ones), `no`
  // when off, in name order; -L adds the three local ones.
  EXPECT_EQ(out(sh, "emulate -l sh | head -6"),
            "aliases\naliasfuncdef\nnoallexport\nappendcreate\nnoautocd\nnobadpattern\n");
  EXPECT_EQ(out(sh, "emulate -l sh | wc -l | tr -d ' '; emulate -lR sh | wc -l | tr -d ' '"),
            "81\n177\n");
  EXPECT_EQ(out(sh, "emulate -lL ksh | grep '^local'"),
            "localoptions\nlocalpatterns\nlocaltraps\n");
  EXPECT_EQ(out(sh, "emulate -l"), "zsh\n");
}

TEST(EmulateM12Review, DashLSwitchesTheEmulationButNoOption) {
  Shell sh;
  // As zsh's: the emulation changes, the options stay, so `setopt` lists
  // what differs from sh's defaults.
  EXPECT_EQ(out(sh, "emulate -l sh >/dev/null; emulate; [[ -o shwordsplit ]] || echo same;"
                    " setopt | head -3"),
            "sh\nsame\nnoaliasfuncdef\nnoappendcreate\nbadpattern\n");
}

TEST(EmulateM12Review, OptionsAfterTheModeAndDashC) {
  Shell sh;
  EXPECT_EQ(out(sh, "emulate sh -o extendedglob +o glob -c '[[ -o extendedglob ]] && echo eg;"
                    " [[ -o glob ]] || echo noglob; [[ -o shwordsplit ]] && echo sws';"
                    " [[ -o extendedglob ]] || echo back"),
            "eg\nnoglob\nsws\nback\n");
  // Without -c they stay, as the emulation does.
  EXPECT_EQ(out(sh, "emulate zsh -o extendedglob; [[ -o extendedglob ]] && echo eg"), "eg\n");
  // Letters are read as the current emulation reads them: under sh the
  // new $- shows only sh's.
  Shell sh2;
  EXPECT_EQ(out(sh2, "emulate sh -y -9 -c 'echo $-'; emulate ksh -y -c 'echo $-'"), "b\nb\n");
  // `-c cmd` runs as eval: $0, and the status.
  EXPECT_EQ(sh2.run("emulate sh -c 'false'").rc, 1);
}

TEST(EmulateM12Review, CantChangeOptionWarnsAndGoesOn) {
  Shell sh;
  auto r = sh.run("emulate sh -i -c 'echo ran'; emulate sh -c 'setopt vi; echo $?';"
                  " setopt vi; [[ -o emacs ]] || echo noemacs; setopt emacs;"
                  " [[ -o vi ]] || echo novi");
  EXPECT_EQ(r.out, "ran\n1\nnoemacs\nnovi\n");
  EXPECT_EQ(r.err, "jfsh:emulate:1: can't change option: -i\n"
                   "jfsh:setopt:1: can't change option: vi\n");
}

TEST(EmulateM12Review, PlainEmulateResetsOnlyTheEmulationOptions) {
  Shell sh;
  // XTRACE isn't an emulation option; -R resets RCS and HASH_DIRS too.
  EXPECT_EQ(out(sh, "setopt xtrace extendedglob; emulate zsh 2>/dev/null;"
                    " [[ -o xtrace ]] && echo x 2>/dev/null; [[ -o extendedglob ]] || echo noeg;"
                    " unsetopt xtrace 2>/dev/null"),
            "x\nnoeg\n");
  EXPECT_EQ(out(sh, "unsetopt rcs hashdirs; emulate -R zsh; setopt"), "");
}

// ---------------------------------------------------------------------------
// Sticky emulation (zsh's doshfunc), after Test/B07emulate.ztst
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, StickyFunctionRunsInItsEmulation) {
  Shell sh;
  auto r = sh.run_script(
      "isset() { print -n \"${1}: \"; if [[ -o $1 ]]; then print yes; else print no; fi; }\n"
      "showopts() { isset shwordsplit; isset banghist; }\n"
      "emulate -R sh -c 'shshowopts() { showopts; }'\n"
      "showopts\n"
      "shshowopts\n"
      "showopts\n");
  EXPECT_EQ(r.out, "shwordsplit: no\nbanghist: yes\n"
                   "shwordsplit: yes\nbanghist: no\n"
                   "shwordsplit: no\nbanghist: yes\n");
}

TEST(EmulateM12Review, StickyEmulationIsNotEnteredAgain) {
  Shell sh;
  // The same sticky emulation lets options pass between its functions.
  auto r = sh.run_script(
      "isalp() { if [[ -o alwayslastprompt ]]; then print on; else print off; fi; }\n"
      "emulate sh -c 'shfunc_inner() { setopt alwayslastprompt; }'\n"
      "emulate csh -c 'cshfunc_inner() { setopt alwayslastprompt; }'\n"
      "emulate sh -c 'shfunc_outer() {\n"
      "  unsetopt alwayslastprompt; shfunc_inner; isalp\n"
      "  unsetopt alwayslastprompt; cshfunc_inner; isalp\n"
      "}'\n"
      "shfunc_outer\n");
  EXPECT_EQ(r.out, "on\noff\n");
}

TEST(EmulateM12Review, StickyOptionsAreTheOnesGivenWithTheMode) {
  Shell sh;
  auto r = sh.run_script(
      "emulate zsh -o extendedglob -c 'func_inner() { setopt nobareglobqual }'\n"
      "emulate zsh -o extendedglob -o cbases -c 'func_outer() {\n"
      "  func_inner\n"
      "  [[ -o bareglobqual ]] && print bareglobqual is still on\n"
      "  [[ -o extendedglob ]] && print extendedglob is on, too\n"
      "}'\n"
      "[[ -o extendedglob ]] || print extendedglob is initially off\n"
      "func_outer\n");
  EXPECT_EQ(r.out, "extendedglob is initially off\nbareglobqual is still on\n"
                   "extendedglob is on, too\n");
}

TEST(EmulateM12Review, StickyAutoloadReadsItsFileUnderTheEmulation) {
  Shell sh;
  TempDir dir;
  dir.file("af", "echo body; af() { [[ -o shwordsplit ]] && echo sws; }\n",
           sf::perms::owner_all);
  // Marked under ksh emulation, the file loads in ksh style (KSH_AUTOLOAD):
  // it runs, then the function it defined, each time in ksh emulation.
  auto r = sh.run("fpath=(" + dir.path.string() + "); emulate ksh -c 'autoload -U af'; af; af");
  EXPECT_EQ(r.out, "body\nsws\nsws\n");
}

TEST(EmulateM12Review, FunctionsKeepSomeOptionsToThemselves) {
  Shell sh;
  // XTRACE, PRINT_EXIT_VALUE, LOCAL_LOOPS, WARN_NESTED_VAR go back on
  // return; PRINT_EXIT_VALUE is off inside.
  EXPECT_EQ(out(sh, "f() { setopt xtrace printexitvalue localloops warnnestedvar; };"
                    " f 2>/dev/null; setopt"),
            "");
  EXPECT_EQ(out(sh, "setopt printexitvalue; f() { [[ -o printexitvalue ]] && echo on || echo off;"
                    " }; f; unsetopt printexitvalue"),
            "off\n");
  // `emulate sh` turns LOCAL_OPTIONS off, so nothing is put back.
  EXPECT_EQ(out(sh, "f() { setopt localoptions; emulate sh; }; f; emulate; emulate zsh"), "sh\n");
}

// ---------------------------------------------------------------------------
// Traps: POSIX_TRAPS, and LOCAL_TRAPS as it is when the trap is set
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, PosixTrapsExitTrapIsTheShells) {
  Shell sh;
  auto r = sh.run("setopt posixtraps; trap 'echo top' EXIT; f() { trap - EXIT; }; f; trap;"
                  " echo after; unsetopt posixtraps");
  EXPECT_EQ(r.out, "after\n");
  // Without it the function's EXIT trap runs when it returns, and the
  // caller's is hidden while it runs.
  EXPECT_EQ(out(sh, "trap 'echo top' EXIT; f() { trap; trap 'echo in-f' EXIT; }; f; echo after;"
                    " trap - EXIT"),
            "in-f\nafter\n");
}

TEST(EmulateM12Review, PosixTrapsBareReturnEndsOnlyTheTrap) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt posixtraps; trap 'false; return' USR1;"
                    " f() { kill -USR1 $$; echo reached $?; }; true; f; trap - USR1"),
            "reached 0\n");
  EXPECT_EQ(out(sh, "unsetopt posixtraps; trap 'false; return' USR1;"
                    " f() { kill -USR1 $$; echo reached; }; f; echo rc=$?; trap - USR1"),
            "rc=0\n");
}

TEST(EmulateM12Review, LocalTrapsCountsWhenTheTrapIsSet) {
  Shell sh;
  // zsh's removetrap: one set without LOCAL_TRAPS isn't saved even if the
  // option comes on later; a trap set at the same level isn't saved again.
  EXPECT_EQ(out(sh, "f() { trap 'echo int' INT; setopt localoptions localtraps; }; f; trap;"
                    " trap - INT"),
            "trap -- 'echo int' INT\n");
  EXPECT_EQ(out(sh, "f() { trap 'echo int' INT; }; f;"
                    " g() { setopt localoptions localtraps; trap '' INT; }; g; trap; trap - INT"),
            "trap -- '' INT\n");
  EXPECT_EQ(out(sh, "trap 'echo x' USR1; g() { setopt localoptions localtraps; trap '' USR1; };"
                    " g; trap; trap - USR1"),
            "trap -- 'echo x' USR1\n");
}

TEST(EmulateM12Review, TrapsAsyncRunsTheTrapWhileWaiting) {
  Shell sh;
  // The trap runs as the signal comes, not when the command is done.
  EXPECT_EQ(out(sh, "setopt trapsasync; trap 'echo usr1 $((SECONDS < 1.5))' USR1;"
                    " typeset -F SECONDS=0; ( sleep 0.1; kill -USR1 $$ ) & /bin/sleep 2;"
                    " trap - USR1; unsetopt trapsasync"),
            "usr1 1\n");
}

// ---------------------------------------------------------------------------
// Globbing and quoting
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, CshNullGlobFailsOnlyWhenNothingMatched) {
  Shell sh;
  TempDir dir;
  dir.file("m1", "", sf::perms::owner_all);
  str cd = "builtin cd " + dir.path.string() + "; ";
  auto r = sh.run("(" + cd + "setopt cshnullglob; echo nomatch* m*; echo nomatch*; echo after)");
  EXPECT_EQ(r.out, "m1\n");
  EXPECT_EQ(r.err, "jfsh:1: no match\n");
  // It wins over NO_NOMATCH.
  EXPECT_EQ(sh.run("(" + cd + "setopt cshnullglob nonomatch; x=(nomatch*); echo ${#x})").err,
            "jfsh:1: no match\n");
}

TEST(EmulateM12Review, CshJunkieQuotesEndAtANewline) {
  Shell sh;
  auto r = sh.run_script("setopt cshjunkiequotes\necho 'a\nb'\necho after\n");
  EXPECT_EQ(r.out, "");
  EXPECT_NE(r.err.find("unmatched '"), str::npos);
  Shell sh2;
  r = sh2.run_script("setopt cshjunkiequotes\necho \"a\\\nb\"\necho 'c\\\nd'\n");
  EXPECT_EQ(r.out, "a\nb\nc\nd\n");
  Shell sh3;
  r = sh3.run_script("setopt cshjunkiequotes\necho `echo a\nb`\n");
  EXPECT_NE(r.err.find("unmatched `"), str::npos);
}

TEST(EmulateM12Review, CshJunkieLoopsAndShortLoops) {
  Shell sh;
  auto r = sh.run_script("setopt cshjunkieloops\nfor i in a b; echo $i; end\n"
                         "repeat 2; echo r; end\n");
  EXPECT_EQ(r.out, "a\nb\nr\nr\n");
  // Without SHORT_LOOPS a body needs `do` (sh emulation turns it off).
  Shell sh2;
  r = sh2.run_script("emulate sh\nfor i in a; echo $i\n");
  EXPECT_NE(r.err.find("parse error near `echo'"), str::npos);
}

TEST(EmulateM12Review, ShGlobParenthesesAreNoPatterns) {
  Shell sh;
  auto r = sh.run_script("setopt shglob\necho (a|b)\necho x\n");
  EXPECT_EQ(r.out, "");
  EXPECT_NE(r.err.find("parse error near `('"), str::npos);
  Shell sh2;
  TempDir dir;
  InDir in{dir.path};
  dir.file("ab", "", sf::perms::owner_all);
  dir.file("a1b", "", sf::perms::owner_all);
  r = sh2.run_script("builtin cd " + dir.path.string()
                     + "\nsetopt shglob globsubst\nx='(ab|cd)'; echo $x\n"
                       "f() { echo fn; }; f\necho a<1-2>b\n");
  EXPECT_EQ(r.out, "(ab|cd)\nfn\n");
  EXPECT_EQ(r.err, "jfsh:5: no matches found: a<1-2>b\n");
}

TEST(EmulateM12Review, PosixAliasesSkipReservedWords) {
  Shell sh;
  auto r = sh.run_script("setopt posixaliases\nalias if=echo\nif true; then echo y; fi\n"
                         "alias '[['='echo br'\n[[ a ]] && echo cond\n");
  EXPECT_EQ(r.out, "y\ncond\n");
}

TEST(EmulateM12Review, ShFileExpansionComesFirst) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt shfileexpansion; HOME=/h; x=1; v='~/x'; a=(p q);"
                    " echo ~${x} ${~v} ~$a ~/q"),
            "~1 ~/x ~p q /h/q\n");
}

TEST(EmulateM12Review, NoNomatchLeavesAnUnknownUser) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt nonomatch; echo ~nosuchuser_m12 x"), "~nosuchuser_m12 x\n");
}

// ---------------------------------------------------------------------------
// POSIX_* options
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, PosixCdTakesNoStackEntries) {
  Shell sh;
  TempDir dir;
  sf::create_directories(dir.path / "-1");
  sf::create_directories(dir.path / "a" / "sub");
  sf::create_directories(dir.path / "sub");
  str cd = "builtin cd " + dir.path.string() + "; ";
  EXPECT_EQ(out(sh, "(" + cd + "setopt posixcd; cd -1 && echo ${PWD:t})"), "-1\n");
  // CDPATH before the current directory, and the result printed.
  EXPECT_EQ(out(sh, "(" + cd + "setopt posixcd; CDPATH=$PWD/a; cd sub | sed 's,.*/a/,a/,')"),
            "a/sub\n");
  EXPECT_EQ(out(sh, "(" + cd + "CDPATH=$PWD/a; cd sub; echo ${PWD:h:t}/${PWD:t})"),
            dir.path.filename().string() + "/sub\n");
}

TEST(EmulateM12Review, PosixBuiltinsCommandAndAssignments) {
  Shell sh;
  auto r = sh.run("setopt posixbuiltins; f() { echo f; }; command f");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.err, "jfsh:1: command not found: f\n");
  // Assignments before a function stay, exported.
  EXPECT_EQ(out(sh, "fn() { :; }; x=3 fn; echo ${x-unset}; env | grep ^x="), "3\nx=3\n");
  // `export x` of a name not set leaves it unset; -p is ignored with names.
  EXPECT_EQ(out(sh, "export y; echo ${y-unset}; export -p z; echo $?"), "unset\n0\n");
  // Unsetting what isn't there is no error; job messages are left out.
  r = sh.run("unset -f nosuch_m12; echo $?; wait %9; echo $?");
  EXPECT_EQ(r.out, "0\n127\n");
  EXPECT_EQ(r.err, "");
  // getopts moves on after a bad option.
  EXPECT_EQ(sh.run("getopts a: o -x; echo $OPTIND $o").out, "2 ?\n");
  // After `command` a special builtin's error doesn't end the line.
  r = sh.run("command trap x NOSIG; echo after $?");
  EXPECT_EQ(r.out, "after 1\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, PosixBuiltinsSpecialErrorsAreFatal) {
  for (const char* cmd : {". /nonexist_m12", "source /nonexist_m12", ": > /nonexist_m12/x",
                          "exec 3>/nonexist_m12/x", "set -o nosuch"}) {
    auto p = run_named("jfsh", {"-f", "-c", str("setopt posixbuiltins; ") + cmd + "; echo after"});
    EXPECT_EQ(p.rc, 1) << cmd;
    EXPECT_EQ(p.out.find("after"), str::npos) << cmd;
  }
  auto p = run_named("jfsh", {"-f", "-c", "setopt posixbuiltins; command . /nonexist_m12;"
                                          " echo after $?"});
  EXPECT_NE(p.out.find("after 127"), str::npos);
}
#endif

TEST(EmulateM12Review, PosixStringsEndAtANul) {
  Shell sh;
  // But for one written \u or \U.
  EXPECT_EQ(out(sh, "setopt posixstrings; x=$'a\\0b'; y=$'a\\x00b'; z=$'a\\u0000b';"
                    " echo ${#x} ${#y} ${#z}"),
            "1 1 3\n");
}

TEST(EmulateM12Review, PosixIdentifiersAndLengths) {
  Shell sh;
  EXPECT_EQ(out(sh, "set -- ab b; a=(1 2 3); echo $#1 $#* $#a $#?"), "2 2 3 1\n");
  EXPECT_EQ(out(sh, "setopt posixidentifiers; set -- ab b; echo $#1 $#a"), "21 2a\n");
}

// ---------------------------------------------------------------------------
// ksh and sh emulation specifics
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, KshArraysSubscriptsAndModifiersNeedBraces) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt ksharrays nonomatch; a=(x y z); x=/a/b; echo $a[1] ${a[1]} $x:h"
                    " ${x:h}; unset 'a[0]'; echo ${(q)a[@]}"),
            "x[1] y /a/b:h /a\n'' y z\n");
}

TEST(EmulateM12Review, EmulationSpecificExpansions) {
  Shell sh;
  // ksh: a leading ! is (k); sh: NaN and Inf are names.
  EXPECT_EQ(out(sh, "emulate ksh; typeset -A h; h=(a 1 b 2); echo ${!h[@]}; emulate zsh"),
            "a b\n");
  EXPECT_EQ(out(sh, "emulate sh; NaN=4; echo $((NaN + 1)); emulate zsh; echo $((Inf > 1))"),
            "5\n1\n");
}

TEST(EmulateM12Review, ShForksTheLastPipelineStage) {
  Shell sh;
  EXPECT_EQ(out(sh, "emulate sh; v=old; echo x | read v; echo $v; emulate ksh;"
                    " echo y | read v; echo $v; emulate zsh"),
            "old\ny\n");
}

TEST(EmulateM12Review, ShStartupFiles) {
  TempDir dir;
  sf::path sys = dir.path / "etc", home = dir.path / "home";
  sf::create_directories(sys);
  sf::create_directories(home);
  s::ofstream{sys / "profile"} << "order+=(/profile)\n";
  s::ofstream{sys / "jfshenv"} << "order+=(/jfshenv)\n";
  s::ofstream{home / ".profile"} << "order+=(.profile)\n";
  s::ofstream{home / ".jfshrc"} << "order+=(.jfshrc)\n";
  s::ofstream{home / "envfile"} << "order+=(env)\n";
  auto start = [&](bool login, bool interactive) {
    Shell sh;
    sh.opts.apply_emulation(OptionState::Emulation::SH, true);
    sh.opts.assign(OPT_LOGIN, login);
    sh.opts.assign(OPT_INTERACTIVE, interactive);
    // $ZDOTDIR isn't looked at; $ENV is expanded.
    sh.params.assign("ZDOTDIR", "/nonexistent", PM_SCALAR);
    sh.params.assign("HOME", home.string(), PM_SCALAR);
    sh.params.assign("ENV", "$HOME/envfile", PM_SCALAR);
    StartupConfig cfg{sys.string(), false};
    sh.call([&] { run_startup_files(sh.exec, cfg); return 0; });
    return out(sh, "echo ${order[@]}");   // (KSH_ARRAYS)
  };
  EXPECT_EQ(start(false, false), "\n");
  EXPECT_EQ(start(true, false), "/profile .profile\n");
  EXPECT_EQ(start(false, true), "env\n");
  EXPECT_EQ(start(true, true), "/profile .profile env\n");
}

// ---------------------------------------------------------------------------
// Invocation (zsh's zsh_main, parseargs, setupvals, init_misc)
// ---------------------------------------------------------------------------

#ifdef JFSH_BINARY
TEST(EmulateM12Review, InvocationNames) {
  auto emu = [](const str& name, const vec<str>& env = {}) {
    return run_named(name, {"-c", "emulate; echo $-"}, env).out;
  };
  EXPECT_EQ(emu("sh"), "sh\n\n");
  EXPECT_EQ(emu("ksh"), "ksh\n\n");
  EXPECT_EQ(emu("csh"), "csh\n69Xu\n");
  EXPECT_EQ(emu("bash"), "sh\n\n");
  EXPECT_EQ(emu("/usr/bin/ssh"), "sh\n\n");
  EXPECT_EQ(emu("foo"), "zsh\n569X\n");
  // An `r` first makes the shell restricted too.
  EXPECT_EQ(emu("rksh"), "ksh\nr\n");
  EXPECT_EQ(emu("rzsh"), "zsh\n569Xr\n");
  // A login `-`; `su` stands for $SHELL.
  EXPECT_EQ(run_named("-sh", {"-f", "-c", "emulate; [[ -o login ]] && echo login"}).out,
            "sh\nlogin\n");
  EXPECT_EQ(emu("su", {"SHELL=/bin/ksh"}), "ksh\n\n");
}

TEST(EmulateM12Review, InvocationOptionsUseTheEmulationsLetters) {
  // `sh -f` is NO_GLOB; -b before any option ends them.
  EXPECT_EQ(run_named("sh", {"-f", "-c", "[[ -o glob ]] || echo noglob; [[ -o rcs ]] && echo rcs"})
                .out,
            "noglob\nrcs\n");
  auto p = run_named("sh", {"-b", "-c", "echo x"});
  EXPECT_EQ(p.rc, 127);
  EXPECT_NE(p.out.find("can't open input file: -c"), str::npos);
  EXPECT_EQ(run_named("jfsh", {"--emulate", "ksh", "-f", "-c", "emulate"}).out, "ksh\n");
}

TEST(EmulateM12Review, InvocationParameters) {
  // sh and ksh: no zsh-only specials, plain colon lists, sh's $IFS, no
  // `repeat`; $HOME only from the environment.
  EXPECT_EQ(run_named("sh", {"-c", "echo ${path-unset} ${pipestatus-unset} ${argv-unset}"
                                   " ${ARGC-unset} ${+PROMPT} ${+HISTCHARS} ${+MANPATH}"})
                .out,
            "unset unset unset unset 0 0 0\n");
  EXPECT_EQ(run_named("sh", {"-c", "CDPATH=/a:/b; echo ${cdpath-unset}; typeset -p IFS"}).out,
            "unset\ntypeset IFS=$' \\t\\n'\n");
  EXPECT_EQ(run_named("jfsh", {"-f", "-c", "typeset -p IFS"}).out,
            "typeset IFS=$' \\t\\n\\C-@'\n");
  EXPECT_EQ(run_named("sh", {"-c", "echo ${HOME-unset}"}).out, "unset\n");
  EXPECT_NE(run_named("jfsh", {"-f", "-c", "echo ${HOME-unset}"}).out, "unset\n");
  EXPECT_EQ(run_named("sh", {"-c", "repeat() { echo fn $*; }; repeat 3 x"}).out, "fn 3 x\n");
}
#endif

// ---------------------------------------------------------------------------
// Round 1
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, ShFileExpansionEqualsAndMagicEqualSubst) {
  Shell sh;
  // `=cmd` runs to the end of the word, its name as written; not found is
  // an error only under NOMATCH.
  auto r = sh.run("setopt shfileexpansion; echo =ls/x");
  EXPECT_EQ(r.err, "jfsh:1: ls/x not found\n");
  EXPECT_EQ(sh.run("setopt shfileexpansion; x=ls; echo =$x").err, "jfsh:1: $x not found\n");
  EXPECT_EQ(out(sh, "setopt shfileexpansion nonomatch; echo =nosuchcmd_m12"),
            "=nosuchcmd_m12\n");
  EXPECT_EQ(out(sh, "setopt nonomatch; echo =nosuchcmd_m12"), "=nosuchcmd_m12\n");
  // With MAGIC_EQUAL_SUBST after the `=` and each `:` too.
  EXPECT_EQ(out(sh, "setopt shfileexpansion magicequalsubst nomatch; HOME=/h;"
                    " echo x=~/a y=a:~/b"),
            "x=/h/a y=a:/h/b\n");
}

TEST(EmulateM12Review, ErrExitActsAfterAFunctionThatHadItOff) {
  // zsh's donetrap: only a ZERR trap that ran keeps the caller's check off.
  Shell sh;
  auto r = sh.run("emulate sh -c 'f() { false; }'; setopt errexit; f; echo after");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 1);
  Shell sh2;
  r = sh2.run("f() { setopt localoptions; unsetopt errexit; false; }; setopt errexit; f;"
              " echo after");
  EXPECT_EQ(r.out, "");
  Shell sh3;
  EXPECT_EQ(out(sh3, "trap 'echo zerr' ZERR; f() { false; }; f; echo x"), "zerr\nx\n");
}

TEST(EmulateM12Review, EvalHasAFrameOnlyUnderEvalLineno) {
  Shell sh;
  EXPECT_EQ(out(sh, "emulate ksh -c 'echo \"[${funcstack[@]}]\"'"), "[]\n");
  EXPECT_EQ(out(sh, "emulate sh -c 'f() { echo ${funcstack[@]}; }; f'"), "f\n");
  EXPECT_EQ(out(sh, "eval 'echo $funcstack'"), "(eval)\n");
  // Without it the lines keep the number they are on.
  EXPECT_EQ(sh.run_script("setopt noevallineno\n\neval 'echo $LINENO\necho $LINENO'\n").out,
            "3\n3\n");
}

TEST(EmulateM12Review, ShGlobInConditionsAndCasePatterns) {
  Shell sh;
  auto r = sh.run("setopt shglob; eval '[[ a == (a|b) ]] && echo m || echo n'");
  EXPECT_EQ(r.out, "");
  EXPECT_NE(r.err.find("parse error: condition expected: a"), str::npos);
  r = sh.run("setopt shglob; eval 'case a in (a|b)) echo y;; esac'");
  EXPECT_NE(r.err.find("parse error near `)'"), str::npos);
  EXPECT_EQ(out(sh, "setopt shglob; eval 'case b in (a|b) echo c;; esac'"), "c\n");
}

TEST(EmulateM12Review, PosixExportAndReadonlyListings) {
  Shell sh;
  // zsh's PRINT_POSIX_EXPORT / PRINT_POSIX_READONLY: `export NAME=value`,
  // a name alone when unset, no arrays.
  EXPECT_EQ(out(sh, "setopt posixbuiltins; readonly a=(1 2); typeset -ri n=3; readonly y;"
                    " export x; readonly -p | grep -v '^readonly [A-Z_]*=';"
                    " export -p | grep -w 'x$'"),
            "readonly n=3\nreadonly y\nexport x\n");
}

TEST(EmulateM12Review, KshArraysHashIsOneValue) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt ksharrays; typeset -A h; h[a]=1; echo ${(k)h} ${h} ${(kv)h}"),
            "1 1 1\n");
  // Under ksh emulation the value for the key 0.
  EXPECT_EQ(out(sh, "emulate ksh; typeset -A g; g[a]=1; echo \"[$g]\"; g[0]=z; echo $g"),
            "[]\nz\n");
}

TEST(EmulateM12Review, FunctionsCompileAStaticPatternOnce) {
  Shell sh;
  // zsh's evalcond keeps it in the function's program, options and all.
  EXPECT_EQ(out(sh, "f() { [[ $1 == (a|b) ]] && echo m || echo n; }; f a; setopt shglob; f a;"
                    " g() { [[ $1 == (a|b) ]] && echo m || echo n; }; g a"),
            "m\nm\nn\n");
}

TEST(EmulateM12Review, ErrReturnInATrapEndsOnlyTheTrap) {
  for (const char* o : {"posixtraps", "noposixtraps"}) {
    Shell sh;
    EXPECT_EQ(out(sh, str("setopt ") + o + "; trap 'false; echo x' USR1; setopt errreturn;"
                      " f() { kill -USR1 $$; echo after-kill; }; f; echo end $?"),
              "after-kill\nend 0\n")
        << o;
  }
}

TEST(EmulateM12Review, ExecOptionErrors) {
  Shell sh;
  auto r = sh.run("exec -a; echo still");
  EXPECT_EQ(r.err, "jfsh:1: exec requires a command to execute\n");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(sh.run("exec -a x; echo still").err, "jfsh:1: exec flag -a requires a parameter\n");
  EXPECT_EQ(sh.run("exec -q ls; echo still").err, "jfsh:1: unknown exec flag -q\n");
}

TEST(EmulateM12Review, UnmatchedQuoteNamesTheLineItBegan) {
  Shell sh;
  auto r = sh.run_script("setopt cshjunkiequotes\necho 'a\nb'\n");
  EXPECT_EQ(r.err, "jfsh:2: unmatched '\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, InvocationRound1) {
  // A $ENV that fails to expand leaves its error for the command.
  auto p = run_named("sh", {"-i", "-c", "echo hi"}, {"HOME=/nonexistent", "ENV=${x?bad}"});
  EXPECT_EQ(p.out, "");
  EXPECT_EQ(p.rc, 1);
  // -h is the emulation's letter: HIST_IGNORE_DUPS, none for sh.
  EXPECT_EQ(run_named("jfsh", {"-f", "-h", "-c", "echo $-"}).out, "569Xfh\n");
  EXPECT_NE(run_named("sh", {"-h", "-c", "echo $-"}).out.find("bad option: -h"), str::npos);
  // Under POSIX_BUILTINS exec's own errors are fatal.
  p = run_named("jfsh", {"-f", "-c", "setopt posixbuiltins; exec -a; echo still"});
  EXPECT_EQ(p.rc, 1);
  EXPECT_EQ(p.out.find("still"), str::npos);
}
#endif

// ---------------------------------------------------------------------------
// Round 2
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, ErrReturnStopsOnceZerrHasRun) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt errreturn; trap 'echo ZERR' ZERR; f() { false; echo no; };"
                    " g() { f; echo g; }; g; echo end $?; trap - ZERR; unsetopt errreturn"),
            "ZERR\ng\nend 0\n");
  // Without a ZERR trap the failure returns through every caller, and at
  // the top of a script ERR_RETURN acts as ERR_EXIT.
  Shell sh2;
  auto r = sh2.run("setopt errreturn; f() { false; echo no; }; g() { f; echo g; }; g;"
                   " echo end $?");
  EXPECT_EQ(r.out, "");
  EXPECT_EQ(r.rc, 1);
}

TEST(EmulateM12Review, CasePatternsAreKeptPerPosition) {
  Shell sh;
  EXPECT_EQ(out(sh, "f() { case ab in (a|x)b) echo y;; *) echo n;; esac; }; f; setopt shglob;"
                    " f; unsetopt shglob"),
            "y\ny\n");
  EXPECT_EQ(out(sh, "setopt extendedglob; f() { case ab in ^x*) echo y;; *) echo n;; esac; };"
                    " f; unsetopt extendedglob; f"),
            "y\ny\n");
  // One with something to expand is compiled each time.
  EXPECT_EQ(out(sh, "f() { case ab in $~1) echo y;; *) echo n;; esac; }; f 'a*'; f x"),
            "y\nn\n");
}

TEST(EmulateM12Review, FunctionsFromParametersAndFilesKeepPatterns) {
  Shell sh;
  EXPECT_EQ(out(sh, "functions[f]='[[ ab = (a|x)b ]] && echo y || echo n'; f; setopt shglob; f;"
                    " unsetopt shglob"),
            "y\ny\n");
  TempDir dir;
  dir.file("ff", "[[ ab = (a|x)b ]] && echo y || echo n\n", sf::perms::owner_all);
  EXPECT_EQ(out(sh, "fpath=(" + dir.path.string() + "); autoload ff; ff; setopt shglob; ff"),
            "y\ny\n");
}

TEST(EmulateM12Review, ShFileExpansionInOperands) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt shfileexpansion; HOME=/hh; x=1;"
                    " echo ${:-~} ${:-~/a} ${y:-~} ${x:+~} \"${:-~}\""),
            "/hh /hh/a /hh /hh ~\n");
}

TEST(EmulateM12Review, ExecDashAWinsOverDashL) {
  Shell sh;
  EXPECT_EQ(out(sh, "(exec -a foo -l /bin/sh -c 'echo $0'); (exec -l -a bar /bin/sh -c 'echo $0')"),
            "foo\nbar\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, InvocationRound2) {
  // `su` stands for $SHELL once, even when that is `su` again.
  EXPECT_EQ(run_named("su", {"-f", "-c", "emulate"}, {"SHELL=/x/su"}).out, "sh\n");
  // Under sh `repeat` is no reserved word and the specials aren't tied.
  EXPECT_EQ(run_named("sh", {"-c", "type repeat; echo ${(t)PATH}"}).out,
            "repeat not found\nscalar-export-special\n");
}
#endif

// ---------------------------------------------------------------------------
// Round 3
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, TrapsKeepTheirPatterns) {
  Shell sh;
  EXPECT_EQ(out(sh, "trap '[[ x = (x|y) ]] && echo y || echo n' USR1; kill -USR1 $$;"
                    " setopt shglob; kill -USR1 $$; trap - USR1; unsetopt shglob"),
            "y\ny\n");
}

TEST(EmulateM12Review, ShFileExpansionInSplitOperands) {
  Shell sh;
  // A split operand gets `~` in each of its words (multsub's PREFORK_SPLIT).
  EXPECT_EQ(out(sh, "emulate sh; HOME=/hh; unset x; for f in ${x:-~/.a ~/.b}; do echo $f; done;"
                    " emulate zsh"),
            "/hh/.a\n/hh/.b\n");
  EXPECT_EQ(out(sh, "setopt shfileexpansion; HOME=/hh; echo ${=x:-~ ~/a} ${x:-~ b}"),
            "/hh /hh/a ~ b\n");
}

TEST(EmulateM12Review, ZerrAfterAReturnAndInAlways) {
  Shell sh;
  // A `return N` fails at the function's own level.
  EXPECT_EQ(out(sh, "setopt errreturn; trap 'echo Z ${funcstack[2]:-top}' ZERR; f() { return 3; };"
                    " g() { f; echo ga; }; g; echo top $?; trap - ZERR; unsetopt errreturn"),
            "Z g\nga\ntop 0\n");
  // `{ … } always { … }` failing counts (zsh's exectry).
  EXPECT_EQ(out(sh, "setopt errreturn; trap 'echo Z ${funcstack[2]:-top}' ZERR; f() { false; };"
                    " g() { { f } always { true }; echo ga; }; g; echo top $?; trap - ZERR;"
                    " unsetopt errreturn"),
            "Z g\nZ top\ntop 1\n");
}

TEST(EmulateM12Review, ShGlobDoubleParenCasePattern) {
  Shell sh;
  auto r = sh.run_script("setopt shglob\ncase a in ((a|b)) echo y;; esac\n");
  EXPECT_NE(r.err.find("parse error near `a|b'"), str::npos);
}

TEST(EmulateM12Review, EvalContext) {
  Shell sh;
  EXPECT_EQ(out(sh, "echo $ZSH_EVAL_CONTEXT; f() { eval 'echo $ZSH_EVAL_CONTEXT'; }; f;"
                    " echo $(echo $ZSH_EVAL_CONTEXT); trap 'echo $ZSH_EVAL_CONTEXT' USR1;"
                    " kill -USR1 $$; trap - USR1; echo ${(t)ZSH_EVAL_CONTEXT}"),
            "toplevel\ntoplevel:shfunc:eval\ntoplevel:cmdsubst\ntoplevel:trap\n"
            "scalar-readonly-tied-special\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, InvocationRound3) {
  // An `sh`'s colon lists exist, empty; its $MANPATH is no special.
  EXPECT_EQ(run_named("sh", {"-c", "typeset -p CDPATH; echo ${+FIGNORE} ${+PSVAR} ${+MAILPATH}"
                                   " ${(t)ZSH_EVAL_CONTEXT} $ZSH_EVAL_CONTEXT"})
                .out,
            "typeset CDPATH=''\n1 1 1 scalar-readonly-special cmdarg\n");
  EXPECT_EQ(run_named("sh", {"-c", "echo ${(t)MANPATH}"}, {"MANPATH=/m"}).out, "scalar-export\n");
}
#endif

// ---------------------------------------------------------------------------
// Round 4
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, TopLevelReturnIsExit) {
  // Outside a function and a sourced file `return` is zexit: no ZERR, no
  // `always`.
  for (const char* src : {"trap 'echo Z' ZERR; return 3",
                          "trap 'echo Z' ZERR; if true; then return 3; fi",
                          "trap 'echo Z' ZERR; eval 'return 3'",
                          "trap 'echo Z' ZERR; { return 3 } always { echo al }"}) {
    Shell sh;
    auto r = sh.run(src);
    EXPECT_EQ(r.out, "") << src;
    EXPECT_EQ(sh.ctx.exit_val, 3) << src;
  }
  Shell sh;
  EXPECT_EQ(out(sh, "trap 'echo Z' ZERR; (return 3); echo $?; trap - ZERR"), "Z\n3\n");
}

TEST(EmulateM12Review, ZerrTrapsReturnStatus) {
  Shell sh;
  EXPECT_EQ(out(sh, "setopt errreturn; trap 'echo Z; return 5' ZERR;"
                    " f() { false; echo cont $?; }; f; echo $?; trap - ZERR; unsetopt errreturn"),
            "Z\n5\n");
  EXPECT_EQ(out(sh, "setopt errreturn; trap 'echo Z; return 5' ZERR;"
                    " f() { g; echo f $?; }; g() { false; echo g; }; f; trap - ZERR;"
                    " unsetopt errreturn"),
            "Z\nf 5\n");
  Shell sh2;
  auto r = sh2.run("setopt errexit; trap 'echo Z; return 0' ZERR; f() { false; echo c; }; f;"
                   " echo $?");
  EXPECT_EQ(r.out, "Z\n0\n");
}

TEST(EmulateM12Review, NegatedReturn) {
  Shell sh;
  EXPECT_EQ(out(sh, "trap 'echo Z' ZERR; f() { ! return 3; }; f; echo $?; trap - ZERR"), "0\n");
}

TEST(EmulateM12Review, EvalContextOfExitTrapsAndAutoloads) {
  Shell sh;
  EXPECT_EQ(out(sh, "f() { trap 'echo $ZSH_EVAL_CONTEXT' EXIT; }; f;"
                    " g() { echo $ZSH_EVAL_CONTEXT; }; h() { trap g EXIT; }; h"),
            "toplevel:trap\ntoplevel:trap:shfunc\n");
  TempDir dir;
  sf::create_directories(dir.path / "a");
  sf::create_directories(dir.path / "k");
  s::ofstream{dir.path / "a" / "af"} << "echo $ZSH_EVAL_CONTEXT\n";
  s::ofstream{dir.path / "k" / "kf"} << "echo body $ZSH_EVAL_CONTEXT; "
                                         "kf() { echo $ZSH_EVAL_CONTEXT; }\n";
  EXPECT_EQ(out(sh, "fpath=(" + dir.path.string() + "/a); autoload af; af; af"),
            "toplevel:shfunc:loadautofunc\ntoplevel:shfunc\n");
  EXPECT_EQ(out(sh, "fpath=(" + dir.path.string() + "/k); autoload -k kf; kf; kf"),
            "body toplevel:shfunc:evalautofunc\ntoplevel:shfunc:loadautofunc\ntoplevel:shfunc\n");
  // Loaded by `autoload +X`, its first call is an ordinary one.
  EXPECT_EQ(out(sh, "unfunction af; fpath=(" + dir.path.string() + "/a); autoload +X af; af"),
            "toplevel:shfunc\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, ExitTrapContext) {
  EXPECT_EQ(run_named("jfsh", {"-f", "-c", "trap 'echo $ZSH_EVAL_CONTEXT' EXIT"}).out,
            "cmdarg:trap\n");
  auto p = run_named("jfsh", {"-f", "-c", "trap 'exit 3' USR1; echo a $(kill -USR1 $$; echo 4) b"});
  EXPECT_EQ(p.out, "");
  EXPECT_EQ(p.rc, 3);
}
#endif

// ---------------------------------------------------------------------------
// Round 5
// ---------------------------------------------------------------------------

TEST(EmulateM12Review, AutoloadMinusXRunsInEval) {
  // zsh's eval_autoload goes through `eval '"$@"'`.
  TempDir dir;
  sf::create_directories(dir.path / "a");
  s::ofstream{dir.path / "a" / "af"} << "echo $ZSH_EVAL_CONTEXT : $funcstack\n";
  Shell sh;
  EXPECT_EQ(out(sh, "fpath=(" + dir.path.string() + "/a); af() { autoload -X; }; af; af"),
            "toplevel:shfunc:eval:shfunc:loadautofunc : af (eval) af\ntoplevel:shfunc : af\n");
}

TEST(EmulateM12Review, AutoloadMinusXEvalFrameLine) {
  // The `(eval)` frame is at its line 1, as zsh's.
  TempDir dir;
  sf::create_directories(dir.path / "a");
  s::ofstream{dir.path / "a" / "af"} << "echo $functrace\n";
  Shell sh;
  EXPECT_EQ(out(sh, "fpath=(" + dir.path.string() + "/a); af() { autoload -X; }\naf"),
            "(eval):1 af:0 jfsh:2\n");
}

#ifdef JFSH_BINARY
TEST(EmulateM12Review, TrapsInPrefixAssignments) {
  // A trap that ran while the assignments in front of a builtin were
  // expanded: as one in its words.
  struct Case { const char* src; const char* out; int rc; };
  for (const Case& c : {
         Case{"trap 'exit 3' USR1; x=$(kill -USR1 $$) echo cmd; echo no", "", 3},
         Case{"trap 'exit 3' USR1; x=$(kill -USR1 $$) print cmd; echo no", "", 3},
         Case{"trap 'return 3' USR1; x=$(kill -USR1 $$) echo cmd; echo no", "", 3},
         Case{"trap 'return 3' USR1; f() { x=$(kill -USR1 $$) echo cmd; echo no; }; f;"
              " echo after $?", "cmd\nafter 0\n", 0},
         Case{"trap 'return 3' USR1; f() { x=$(kill -USR1 $$) /bin/echo ext; echo no; }; f;"
              " echo after $?", "ext\nafter 3\n", 0},
         Case{"TRAPUSR1() { return 1; }; x=$(kill -USR1 $$) echo cmd; echo after $?", "", 1}}) {
    auto p = run_named("jfsh", {"-f", "-c", c.src});
    EXPECT_EQ(p.out, c.out) << c.src;
    EXPECT_EQ(p.rc, c.rc) << c.src;
  }
}

TEST(EmulateM12Review, TrapReturnsInSourcedFilesAndTypeset) {
  // In a sourced file a trap's `return` is as in a function: the command
  // runs and the file returns its status.  `.` ends the return with its
  // file.  typeset's assignments: the function returns typeset's status.
  TempDir dir;
  str s1 = (dir.path / "s1.zsh").string(), s2 = (dir.path / "s2.zsh").string();
  str s3 = (dir.path / "s3.zsh").string(), t = (dir.path / "t.zsh").string();
  s::ofstream{s1} << "x=$(kill -USR1 $$) echo s1; echo s2\n";
  s::ofstream{s2} << "echo $(kill -USR1 $$) s1; echo s2\n";
  s::ofstream{s3} << "echo s1; echo s2; return 9\n";
  s::ofstream{t} << ". " << s1 << "; echo t2\n";
  struct Case { str src; const char* out; };
  str trap = "trap 'return 5' USR1; ";
  for (const Case& c : {
         Case{trap + ". " + s1 + "; echo after $?", "s1\nafter 0\n"},
         Case{trap + ". " + s2 + "; echo after $?", "s1\nafter 0\n"},
         Case{trap + ". " + t + "; echo after $?", "s1\nt2\nafter 0\n"},
         Case{trap + "f() { x=$(kill -USR1 $$) . " + s3 + "; echo after; }; f; echo st $?",
              "after\nst 0\n"},
         Case{trap + "f() { . " + s3 + " $(kill -USR1 $$); echo after; }; f; echo st $?",
              "after\nst 0\n"},
         Case{trap + "f() { local y=$(kill -USR1 $$); echo after $?; }; f; echo st $?",
              "st 0\n"},
         Case{trap + "f() { export y=$(kill -USR1 $$; echo v) z=1; echo after; }; f;"
                     " echo st $? $y $z", "st 0 v 1\n"},
         Case{trap + "f() { x=$(kill -USR1 $$) autoload -X; echo after; }; f; echo st $?;"
                     " functions f", "st 0\nf () {\n\t# undefined\n\tbuiltin autoload -X\n}\n"}}) {
    auto p = run_named("jfsh", {"-f", "-c", c.src});
    EXPECT_EQ(p.out, c.out) << c.src;
    EXPECT_EQ(p.rc, 0) << c.src;
  }
  // In the words of `.`, `source` and `eval`: nothing runs, and the status
  // is the substitution's.  In a sourced file's loops, `case`, `[[ ]]` and
  // `(( ))`: the file returns the command's status.
  str s4 = (dir.path / "s4.zsh").string(), s5 = (dir.path / "s5.zsh").string();
  s::ofstream{s4} << "echo in; echo after $?\n";
  s::ofstream{s5} << "x=$(kill -USR1 $$) . " << s4 << "; echo after $?\n";
  str kill3 = "$(kill -USR1 $$; exit 3)";
  str file  = (dir.path / "s6.zsh").string();
  auto in_file = [&](const str& text) {
    return "print -r '" + text + "' > " + file + "; . " + file + " </dev/null; echo st $?";
  };
  for (const Case& c : {
         Case{trap + "f() { false; . " + s4 + " " + kill3 + "; echo inf $?; }; f; echo st $?",
              "inf 3\nst 0\n"},
         Case{trap + "f() { x=" + kill3 + " source " + s4 + "; echo inf $?; }; f; echo st $?",
              "inf 3\nst 0\n"},
         Case{trap + "setopt posixbuiltins; . " + s5 + "; echo st $?", "after 0\nst 0\n"},
         Case{trap + "f() { x=" + kill3 + " eval 'echo ev'; echo inf $?; }; f; echo st $?",
              "st 3\n"},
         Case{trap + "f() { eval 'echo ev' " + kill3 + "; echo inf $?; }; f; echo st $?",
              "st 3\n"},
         Case{trap + in_file("for i in a $(kill -USR1 $$) b; do echo $i; done; echo after $?"),
              "st 0\n"},
         Case{trap + in_file("case $(kill -USR1 $$) in *) echo c;; esac; echo after $?"),
              "st 0\n"},
         Case{trap + in_file("[[ -n $(kill -USR1 $$; echo x) ]]; echo after $?"), "st 0\n"},
         Case{trap + in_file("(( $(kill -USR1 $$; echo 0) )); echo after $?"), "st 1\n"},
         // (select's menu and prompt go to stderr, which run_named keeps.)
         Case{trap + in_file("select i in a $(kill -USR1 $$); do break; done; echo after $?"),
              "1) a  \n?# \nst 0\n"}}) {
    auto p = run_named("jfsh", {"-f", "-c", c.src});
    EXPECT_EQ(p.out, c.out) << c.src;
    EXPECT_EQ(p.rc, 0) << c.src;
  }
  // Dropped without running anything (a function, an anonymous one, `.`),
  // the return still ends the loops around it, as zsh's `breaks = loops`.
  str s7 = (dir.path / "s7.zsh").string(), s8 = (dir.path / "s8.zsh").string();
  s::ofstream{s7} << "echo in\n";
  s::ofstream{s8} << "for i in 1 2; do . " << s7 << " " << kill3
                  << "; echo body $i $?; done; echo s1 $?\n";
  str dot = ". " + s7 + " " + kill3;
  for (const Case& c : {
         Case{trap + "g() { echo g; }; f() { for i in 1 2; do g " + kill3 + "; echo body $i $?;"
                     " done; echo inf $?; }; f; echo st $?", "inf 3\nst 0\n"},
         Case{trap + "f() { for i in 1 2; do " + dot + "; echo body $i $?; done; echo inf $?; };"
                     " f; echo st $?", "inf 3\nst 0\n"},
         Case{trap + "f() { while true; do " + dot + "; echo body $?; break; done;"
                     " echo inf $?; }; f; echo st $?", "inf 3\nst 0\n"},
         Case{trap + "f() { for j in a b; do for i in 1 2; do " + dot + "; echo body $i $?;"
                     " done; echo outer $j; done; echo inf $?; }; f; echo st $?",
              "inf 3\nst 0\n"},
         Case{trap + "f() { repeat 2 { " + dot + "; echo body $?; }; echo inf $?; }; f;"
                     " echo st $?", "inf 3\nst 0\n"},
         Case{trap + "f() { for i in 1 2; do x=" + kill3 + " . " + s7 + "; echo body $i $?;"
                     " done; echo inf $?; }; f; echo st $?", "inf 3\nst 0\n"},
         Case{trap + ". " + s8 + "; echo top $?", "s1 3\ntop 0\n"},
         // An anonymous function is as a named one.
         Case{trap + "f() { () { echo anon; } $(kill -USR1 $$); echo after $?; }; f;"
                     " echo st $?", "after 0\nst 0\n"},
         Case{trap + "f() { function { echo anon; } $(kill -USR1 $$); echo after $?; }; f;"
                     " echo st $?", "after 0\nst 0\n"},
         Case{trap + "f() { () { echo anon; } $(kill -USR1 $$); echo after $?; };"
                     " for j in 1 2; do f; echo outer; done; echo end", "end\n"},
         // select shows its menu and takes one choice, but runs no body.
         Case{trap + "f() { select x in $(kill -USR1 $$)a b; do echo body $x; done"
                     " <<< $'2\\n1\\n'; echo after $?; }; f; echo \"st $? x=$x REPLY=$REPLY\"",
              "1) a  2) b  \n?# st 0 x=b REPLY=2\n"},
         Case{trap + in_file("select x in $(kill -USR1 $$)a; do echo $x; break; done <<< 1;"
                             " echo after $?"), "1) a  \n?# st 0\n"}}) {
    auto p = run_named("jfsh", {"-f", "-c", c.src});
    EXPECT_EQ(p.out, c.out) << c.src;
    EXPECT_EQ(p.rc, 0) << c.src;
  }
  // At the top a trap's `return` is an `exit`: select shows nothing.
  auto p = run_named("jfsh", {"-f", "-c", trap + "select x in $(kill -USR1 $$)a; do echo $x;"
                                                   " done <<< 1; echo after $?"});
  EXPECT_EQ(p.out, "");
  EXPECT_EQ(p.rc, 5);
}
#endif

}  // namespace jfsh::test
