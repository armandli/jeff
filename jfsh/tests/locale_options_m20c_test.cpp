// M20 phase 20c: what zsh 5.9's test suite skipped for (jfsh/tests/ztst/
// skip.txt), checked against zsh 5.9 (`zsh -f`): $LANG, $LC_ALL and $LC_*
// set the locale (core/locale.h) and what is multibyte follows it,
// `$(<file)` reads the file itself, ALL_EXPORT, RC_QUOTES, and typeset's
// -m making locals (`typeset +g -m`, `typeset -h -m`).

#include <clocale>
#include <cstdio>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <jfsh/core/aliases.h>
#include <jfsh/exec/executor.h>
#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;
using test::TempDir;

void expect(strv script, strv out, strv err = "", int rc = 0) {
  Shell sh;
  auto r = sh.run_script(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  EXPECT_EQ(r.rc, rc) << script;
}

// A UTF-8 locale's name, or empty when the system has none of these.
str utf8_locale() {
  str saved = s::setlocale(LC_CTYPE, nullptr);
  str found;
  for (const char* name : {"en_US.UTF-8", "C.UTF-8", "en_US.utf8"})
    if (s::setlocale(LC_CTYPE, name)) {
      found = name;
      break;
    }
  s::setlocale(LC_CTYPE, saved.c_str());
  return found;
}

// `script` with each @U replaced by the UTF-8 locale's name.
str with_locale(strv script, const str& name) {
  str out;
  for (s::size_t i = 0; i < script.size(); ++i) {
    if (script.substr(i, 2) == "@U") {
      out += name;
      ++i;
    } else {
      out += script[i];
    }
  }
  return out;
}

// Assigning, unsetting and making local $LANG, $LC_ALL and $LC_CTYPE sets
// the locale as zsh's setters do (params.c's setlang, lc_allsetfn,
// lcsetfn, endparamscope): ${#x} counts characters once it is UTF-8.
TEST(LocaleM20c, AssignmentsSetTheLocale) {
  str u = utf8_locale();
  if (u.empty()) GTEST_SKIP() << "no UTF-8 locale";
  // (The test process starts in the C locale.)
  expect(with_locale("print ${#${:-é}}\n"
                     "LANG=@U; print ${#${:-é}}\n"
                     "LC_CTYPE=C; print ${#${:-é}}\n"
                     "unset LC_CTYPE; print ${#${:-é}}\n"
                     "LC_ALL=C; print ${#${:-é}}\n"
                     "LC_ALL=; print ${#${:-é}}\n"
                     "f() { local LANG=C; print f ${#${:-é}}; }; f; print ${#${:-é}}\n"
                     "g() { local LC_ALL=C; print g ${#${:-é}}; }; g; print ${#${:-é}}\n"
                     "h() { print h ${#1}; }; LANG=C h é; print ${#${:-é}}\n"
                     "LANG=bogus; print ${#${:-é}}\n"
                     "k() { local LANG; print k ${#${:-é}} \"[$LANG]\"; }; LANG=@U; k\n"
                     "print ${#${:-é}}\n"
                     "unset LANG; print ${#${:-é}}", u),
         "2\n1\n2\n1\n2\n1\nf 2\n1\ng 2\n1\nh 2\n1\n1\nk 2 []\n1\n2\n");
  // Each setter runs as its change is made, with the value then: at the
  // end of a scope with the value restored (scanendscope, an unset one
  // with LANG unset changing nothing), within one command too (review
  // round 1).
  expect(with_locale("f() { local LANG=@U; print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                     "f() { local LANG=@U; :; }; f; print ${#${:-é}}\n"
                     "f() { local LC_CTYPE=@U }; f; print ${#${:-é}}\n"
                     "LC_CTYPE=C\n"
                     "f() { local LC_ALL=@U }; f; print ${#${:-é}}\n"
                     "unset LC_CTYPE LC_ALL\n"
                     "h(){ print ${#1}; }; LANG=@U h é; print ${#${:-é}}\n"
                     "LANG=@U print ${#${:-é}}; print ${#${:-é}}\n"
                     "f() { LANG=@U print ${#1}; print ${#1} }; f é\n"
                     "LANG=@U x=${#${:-é}}; print $x\n"
                     "print ${LANG::=@U} ${#${:-é}}\n"
                     "LANG=C; f() { typeset -h LANG=@U; print ${#${:-é}}; }; f; print ${#${:-é}}",
                     u),
         "1\n2\n2\n1\n2\n1\n2\n2\n2\n2\n2\n1\n" + u + " 1\n2\n2\n");
}

// What is multibyte goes by the locale set: patterns, case, read's -d and
// -k, print -X's columns, flag delimiters, [[:IDENT:]] under
// POSIX_IDENTIFIERS; a byte past ASCII is no letter of a name ($\xe9).
TEST(LocaleM20c, MultibyteFollowsTheLocale) {
  str u = utf8_locale();
  if (u.empty()) GTEST_SKIP() << "no UTF-8 locale";
  expect(with_locale("LANG=@U\n"
                     "[[ é = ? ]] && print one; print ${(U):-é}\n"
                     "[[ é = [[:alpha:]] ]] && print alpha\n"
                     "printf 'first£second£' | { read -d £ one; read -d £ two; print $one $two; }\n"
                     "print -n «»x | { read -k2 -u0 two; print $two; }\n"
                     "print -X8 -r -- $'one\\tＺＳＨ\\tthree'\n"
                     "foo=bar; print ${(r£5££X£)foo} ${(l«6««Y«)foo}\n"
                     "[[ é = [[:IDENT:]] ]] && print ident\n"
                     "setopt posix_identifiers; [[ é = [[:IDENT:]] ]] || print not-ident", u),
         "one\nÉ\nalpha\nfirst second\n«»\none     ＺＳＨ  three\nbarXX YYYbar\n"
         "ident\nnot-ident\n");
  expect(with_locale("LANG=@U; print -r -- x$\xe9" "y", u), "x$\xe9" "y\n");
  // (printf's %q with no argument left gives nothing.)
  expect("printf '%q%q|\\n' ab", "ab|\n");
}

// `$(<file)` reads the file itself, as zsh's getoutput: no $READNULLCMD
// or $NULLCMD; a file it can't open is a warning and status 1.  Anything
// else with the redirection (`$(<a <b)`) runs as a command.
TEST(CommandSubstM20c, ReadsTheFile) {
  TempDir tmp;
  str dir = tmp.path.string();
  // (In a subshell: the fixture's shell is this process.)
  expect("(cd " + dir + " || exit\n"
         "printf 'hello\\nworld\\n\\n' > f.txt\n"
         "READNULLCMD=false; print -r -- \"$(<f.txt)\"\n"
         "unset NULLCMD READNULLCMD; print -r -- $(< f.txt ) \"$(0<f.txt)\"\n"
         "false; print -r -- $(<f.txt) $?\n"
         "x=$(<nope); print st=$?\n"
         "false; x=$(<f.txt); print st=$?\n"
         "f=f.txt; print -r -- ${(f)\"$(<$f)\"}\n"
         "print -r -- \"[$(<f.txt <f.txt)]\")",
         "hello\nworld\nhello world hello\nworld\nhello world 1\nst=1\nst=0\nhello world\n[]\n",
         "jfsh:6: no such file or directory: nope\njfsh:9: redirection with no command\n");
}

// ALL_EXPORT exports what an assignment makes or sets (zsh's createparam
// and assignstrvalue): typeset's too, a local, an array or association
// (marked, not in the environment), +x or not.
TEST(OptionsM20c, AllExport) {
  expect("setopt allexport\n"
         "x=1; typeset y=2; integer i=3; a=(1 2); typeset -A h; h=(k v)\n"
         "f() { local l=1; print ${(t)l}; }; f\n"
         "read r <<<hi; (( m = 4 )); : ${z::=3}\n"
         "print ${(t)x} ${(t)y} ${(t)i} ${(t)a} ${(t)h} ${(t)r} ${(t)m} ${(t)z}\n"
         "typeset +x nx=1; print ${(t)nx}\n"
         "env | grep -E '^(x|y|i|r|z|m)=' | sort | tr '\\n' ' '; print\n"
         "unsetopt allexport\n"
         "w=1; print ${(t)w}; x=5; print ${(t)x}",
         "scalar-local-export\n"
         "scalar-export scalar-export integer-export array-export association-export "
         "scalar-export integer-export scalar-export\n"
         "scalar-export\ni=3 m=4 r=hi x=1 y=2 z=3 \nscalar\nscalar-export\n");
  expect("setopt allexport; typeset +x q; print ${(t)q}; typeset -a +x arr=(1); print ${(t)arr}\n"
         "typeset -x e; typeset +x e; print ${(t)e}; e=2; print ${(t)e}",
         "scalar-export\narray-export\nscalar\nscalar-export\n");
  // What typeset makes exported with no value is in the environment only
  // once assigned, or typeset again (zsh's export_param; review round 1).
  expect("setopt allexport; typeset y; f() { local -x z; env | grep -c '^z=' }; f\n"
         "unsetopt allexport\n"
         "typeset -x v; typeset -ix i; env | grep -cE '^(y|v|i)='\n"
         "y+=a; typeset -x v; env | grep -E '^(y|v)=' | sort\n"
         "typeset -xT Y yy; env | grep -c '^Y='; yy=(a b); env | grep '^Y='",
         "0\n0\nv=\ny=a\n0\nY=a:b\n");
}

// RC_QUOTES: `''` inside '…' is a quote, as zsh's lexer reads it (so
// under eval, in ${…}, case and [[ ]] too); not inside "…" or $'…'.
TEST(OptionsM20c, RcQuotes) {
  expect("setopt rcquotes\n"
         "print -r 'a''b' 'don''t' x'y''z'w \"a''b\" $'a''b' '''' ''''''\n"
         "eval \"print -r 'x''y'\"\n"
         "a='it''s'; print -r $a ${:-'p''q'} \"${:-'p''q'}\"\n"
         "case \"a'b\" in 'a''b') print match;; esac\n"
         "[[ \"a'b\" = 'a''b' ]] && print cmatch\n"
         "print -r $(print -r 'su''b') `print -r 'bq''x'`\n"
         "unsetopt rcquotes\n"
         "print -r 'a''b'",
         "a'b don't xy'zw a''b ab ' ''\nx'y\nit's p'q 'p''q'\nmatch\ncmatch\nsu'b bq'x\nab\n");
  expect("setopt rcquotes; eval \"print 'a''\"", "", "(eval):1: unmatched '\n", 1);
  // A `$(…)`'s commands are parsed under the option, its here-documents
  // not quoted; a case pattern in parentheses is a word; (qq) quotes with
  // `''` (review round 1).
  expect("setopt rcquotes\n"
         "x=$(cat <<E\n"
         "'a''b'\n"
         "E\n"
         ")\n"
         "print -r -- $x\n"
         "case \"a'b\" in ('a''b') print ok;; esac\n"
         "case \"a'b\" in (x|'a''b') print ok2;; esac\n"
         "print -r -- \"$(print -r 'q''r')\" ${(qq):-\"a'b\"}",
         "'a''b'\nok\nok2\nq'r 'a''b'\n");
}

// typeset -m with +g makes a local of each parameter that matches (zsh's
// PM_LOCAL), -h too; `pattern=value` assigns them; without +g, an
// attribute or a value it shows them (with -g not).
TEST(TypesetM20c, PatternLocals) {
  expect("foo=global; fob=2\n"
         "fn3() { typeset -m 'fo*'; typeset -g -m 'fo*'; print -r \"[${(t)foo}]\" }; fn3\n"
         "fn6() { typeset +g -m 'fo*'; print -r \"[${(t)foo}] [$foo] [${(t)fob}]\" }; fn6\n"
         "fn7() { typeset +g -m 'fo*=x'; print -r \"[${(t)foo}] [$foo] [${(t)fob}]\" }; fn7\n"
         "fn9() { typeset +g -x -m 'fob'; print -r \"[${(t)fob}] [$fob]\" }; fn9\n"
         "print -r \"[${(t)fob}] $foo $fob\"\n"
         "typeset -m 'fo*=z'; print $foo $fob",
         "fob=2\nfoo=global\n[scalar]\n[scalar-local] [] [scalar-local]\n"
         "[scalar-local] [x] [scalar-local]\n[scalar-local-export] []\n[scalar] global 2\nz z\n");
  // B02typeset's stress test: with NO_GLOB, -h +g makes every parameter a
  // local, so unset -m clears the locals and the globals stay.
  expect("setopt noglob; scalar=scalar; array=(a r r a y)\n"
         "stress() { typeset -h +g -m [[:alpha:]_]*; unset -m [[:alpha:]_]*; "
         "typeset +m [[:alpha:]_]* }\n"
         "stress; print $scalar $array",
         "scalar a r r a y\n");
  // A bad pattern is a warning and status 1, the others go on; +g +m
  // lists nothing (review round 1).
  expect("foo=1; typeset -m '[' 'fo*'; print $?\n"
         "f() { typeset +g -m '[' }; f; print $?\n"
         "typeset -m 'fo*=a' '[=b'; print $? $foo\n"
         "f() { local fl=1; typeset +g +m 'f*' }; f",
         "foo=1\n1\n1\n1 a\n",
         "jfsh:typeset:1: bad pattern : [\nf:typeset: bad pattern : [\n"
         "jfsh:typeset:3: bad pattern : [\n");
}

// The jfsh binary takes its locale from the environment, as zsh's
// setlocale(LC_ALL, ""), and an unset LANG leaves it as the environment
// had it (zsh runs the setter before the variable leaves its environment).
TEST(LocaleM20c, FromTheEnvironment) {
  str u = utf8_locale();
  if (u.empty()) GTEST_SKIP() << "no UTF-8 locale";
  auto run = [&](const str& script) {
    str cmd = "env -i PATH=/usr/bin:/bin LANG=" + u + " " JFSH_BINARY " -f -c '" + script
            + "' 2>&1";
    s::FILE* p = ::popen(cmd.c_str(), "r");
    if (not p) return str("popen failed");
    str out;
    char buf[256];
    for (s::size_t n; (n = s::fread(buf, 1, sizeof buf, p)) > 0;) out.append(buf, n);
    EXPECT_EQ(::pclose(p), 0) << script;
    return out;
  };
  EXPECT_EQ(run("print ${#${:-é}}; unset LANG; print ${#${:-é}}; LC_ALL=; print ${#${:-é}}; "
                "LANG=; print ${#${:-é}}"),
            "1\n1\n1\n2\n");
  // A local hides the exported LANG from the environment the setter
  // reads (zsh's createparam runs delenv first; review round 2).
  EXPECT_EQ(run("f() { local LANG; print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "f() { local LANG=; print ${#${:-é}}; }; f; print ${#${:-é}}"),
            "2\n1\n2\n1\n");
  // A function's hidden local (-h, or under a global typeset -h) is a
  // plain parameter: no setter as it is made, assigned, unset or ends
  // (review round 3).
  EXPECT_EQ(run("f() { typeset -h LANG; print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "f() { typeset -h LANG=C; print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "f() { local -h LANG; LANG=C; print ${#${:-é}}; LANG=" + u + "; "
                "print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "f() { typeset -h LC_ALL=C; print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "f() { local -h LC_CTYPE=C; print ${#${:-é}}; unset LC_CTYPE; "
                "print ${#${:-é}}; }; f; print ${#${:-é}}\n"
                "typeset -h LANG; f() { local LANG=C; print ${#${:-é}}; }; f; print ${#${:-é}}"),
            "1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n");
  // A prefix assignment is special as what it shadows is: over a hidden
  // local it runs no setter, as it is made or as it ends, and the locale
  // after the function is the environment's (review round 4).
  EXPECT_EQ(run("g() { print -n ${#${:-é}}\" \"; }\n"
                "f() { local -h LANG; LANG=C true; }; f; print ${#${:-é}}\n"
                "f() { local -h LANG=C; LANG=C true; }; f; print ${#${:-é}}\n"
                "f() { local -h LANG; LANG=C g; print -n ${#${:-é}}\" \"; }; "
                "f; print ${#${:-é}}\n"
                "f() { local -h LANG; LANG=C print -n ${#${:-é}}\" \"; "
                "print -n ${#${:-é}}\" \"; }; "
                "f; print ${#${:-é}}\n"
                "f() { local -h LANG; LANG=C eval \"print -n \\${#\\${:-é}}\\\" \\\"\"; "
                "print -n ${#${:-é}}\" \"; }; f; print ${#${:-é}}\n"
                "f() { local -h LC_ALL; LC_ALL=C g; print -n ${#${:-é}}\" \"; }; "
                "f; print ${#${:-é}}\n"
                "f() { local LANG=C; LANG=" + u + " g; print -n ${#${:-é}}\" \"; }; f; "
                "print ${#${:-é}}"),
            "1\n1\n1 1 1\n1 1 1\n1 1 1\n1 1 1\n1 2 1\n");
}

}  // namespace
}  // namespace jfsh
