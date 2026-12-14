// M18: the bundled prompt themes.  promptinit, `prompt -l`, and for every
// theme `prompt -l` lists: `prompt THEME` succeeds, its precmd hooks run,
// and the prompts it sets ($PS1, $RPS1, $PS2) are zsh 5.9's, byte for
// byte; rendering each with `print -P` gives no error, but where zsh gives
// one (adam2 without `8bit` puts a backquote in a PROMPT_SUBST prompt).
// `prompt restore`, theme arguments (`adam2 8bit`, `bart blue red`) and an
// unknown theme too.  The script is run by the jfsh binary in `/`, in the
// C locale, with COLUMNS=80.

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::TempDir;
namespace sf = s::filesystem;

// Runs the jfsh binary with `args` in `/` and a plain environment;
// stdout and stderr together.
str jfsh(const vec<str>& args) {
  TempDir io;
  sf::path out_path = io.path / "out";
  pid_t pid = ::fork();
  if (pid == 0) {
    int in  = ::open("/dev/null", O_RDONLY);
    int out = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ::dup2(in, 0);
    ::dup2(out, 1);
    ::dup2(out, 2);
    if (::chdir("/") != 0) _exit(126);
    vec<str> all{"jfsh", "--norouter", "--no-zsh-compat-rc", "-f"};
    all.insert(all.end(), args.begin(), args.end());
    vec<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    // (A LOGNAME, so oliver's prompt doesn't depend on the account.)
    vec<str> envs{"PATH=/usr/bin:/bin", "LC_ALL=C", "TERM=dumb", "COLUMNS=80", "HOME=/h",
                  "PS1=%# ", "LOGNAME=tester"};
    vec<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(JFSH_BINARY, argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  s::ifstream f{out_path};
  return str(s::istreambuf_iterator<char>(f), {});
}

str replace_all(str text, strv from, strv to) {
  for (s::size_t at = 0; (at = text.find(from, at)) != str::npos; at += to.size())
    text.replace(at, from.size(), to);
  return text;
}

// The script.
const char* const SCRIPT = R"zsh(autoload -Uz promptinit
promptinit
prompt -l
for t in $prompt_themes; do
  prompt $t
  print -r -- "== $t $? $prompt_opts"
  for f in $precmd_functions; do $f; done
  print -r -- "$PS1|$RPS1|$PS2"
  for p in "$PS1" "$RPS1" "$PS2"; do print -P -- $p >/dev/null; done
  prompt restore
done
print -r -- "== restored $precmd_functions|$PS1|$RPS1|$PS2|$prompt_opts"
prompt adam2 8bit
for f in $precmd_functions; do $f; done
print -r -- "== adam2 8bit $PS1"
prompt bart blue red
for f in $precmd_functions; do $f; done
print -r -- "== bart blue red $PS1"
prompt nosuchtheme | head -1
)zsh";

// zsh 5.9's output (`zsh -f`, LC_ALL=C, COLUMNS=80, PS1='%# ', LOGNAME=tester),
// @F the script, @M clint's $MACHTYPE/$OSTYPE/$(uname -r), and @- and @= adam2's
// padding of - or \304 (as wide as user@host leaves).
const char* const EXPECTED =
    "Currently available prompt themes:\n"
    "adam1 adam2 bart bigfade clint default elite2 elite fade fire off oliver pws redhat rest"
    "ore suse walters zefram\n"
    "== adam1 0 \n"
    "%K{blue}%n@%m%k %B%F{cyan}%(4~|...|)%3~%F{white} %# %b%f%k||%K{blue}%n@%m%k %B%F{cyan}%("
    "4~|...|)%3~%F{white} %_> %b%f%k\n"
    "== adam2 0 \n"
    "%B%F{cyan}.%b%F{cyan}-%B%F{black}(%B%F{green}%~%B%F{black})%b%F{cyan}@-%B%F{black}(%b%F{"
    "cyan}%n%B%F{cyan}@%b%F{cyan}%m"
    "%B%F{black})%b%F{cyan}-\n"
    "%{\015%}%B%F{cyan}\\`-%b%F{cyan}-%B%F{white}%B%F{white}%(!.#.>) %b%f%k||%B%F{cyan}\\`-%b"
    "%F{cyan}-%B%F{white}%{\033[A\015%}%B%F{cyan}|%b%F{cyan}-%{\033[B%}%B%F{white}%_> %b%f%k"
    "\n"
    "@F:9: parse error\n"
    "@F:9: parse error\n"
    "== bart 0 \n"
    "%79>..>%{%F{red}%}%m%b%f%k%9(v. . %{%F{blue}%}%(?.[.%20(?.[%U.%S[))%7v%(?.].%20(?.%u].]%"
    "s))%b%f%k )%{%F{default}%}%8~%b%f%k%<<%8v%64(l. . %{%F{default}%}%D%b%f%k)%72(l.. %{%F{r"
    "ed}%}%@%b%f%k)%9(v.\n"
    "%{%F{blue}%}%(?.[.%20(?.[%U.%S[))%7v%(?.].%20(?.%u].]%s))%b%f%k.)\n"
    "%# ||\n"
    "== bigfade 0 \n"
    "%B%F{blue}\333\262\261\260%B%F{white}%K{blue}%n@%m%b%k%f%F{blue}%K{black}\260\261\262"
    "\333%b%f%k%F{blue}%K{black}\333\262\261\260%B%F{white}%K{black} %D{%a %b %d} %D{%I:%M:%S"
    "%P}\n"
    "%{\015%}%B%F{yellow}%K{black}%d>%b%f%k ||%B%F{blue}\333\262\261\260%b%F{blue}%K{black}"
    "\260\261\262\333%F{blue}%K{black}\333\262\261\260%B%F{blue}>%b%f%k \n"
    "== clint 0 \n"
    "%F{red}[%F{cyan}%D{%a %y/%m/%d %R %Z}%F{red}]%F{red}[%F{green}%l%F{red}]%F{red}[%F{cyan}"
    "@M%F{red}]%F{red}[%F{cyan}5.9%F{red}]\n"
    "%F{red}<%F{green}%n@%m%F{white}:%F{yellow}%~%F{red}>\n"
    "%fzsh%(2L./1.) %B%h%b %(?..[%?%1v] )%(2v.%U%2v%u.)%f%B%#%b ||%(4_.\\.)%3_> %E\n"
    "== default 0 \n"
    "%m%# ||%_> \n"
    "== elite2 0 \n"
    "%B%F{black}\332%b%F{cyan}\304%B%F{cyan}(%b%F{cyan}%n%B%F{black}@%b%F{cyan}%m%B%F{cyan})%"
    "b%F{cyan}\304%B%F{cyan}(%b%F{cyan}%!%B%F{black}/%b%F{cyan}%y%B%F{cyan})%b%F{cyan}\304%B%"
    "F{cyan}(%b%F{cyan}%D{%I:%M%P}%B%F{black}:%b%F{cyan}%D{%m/%d/%y}%B%F{cyan})%b%F{cyan}\304"
    "%B%F{black}-%b%f\n"
    "%{\015%}%B%F{black}\300%b%F{cyan}\304%B%F{cyan}(%b%F{cyan}%#%B%F{black}:%b%F{cyan}%~%B%F"
    "{cyan})%b%F{cyan}\304%B%F{black}-%b%f ||%B%F{cyan}\304%b%F{cyan}\304%B%F{black}-%b%f \n"
    "== elite 0 \n"
    "%F{red}\332\304%F{blue}(%F{red}%n%F{blue}@%F{red}%m%F{blue})%F{red}-%F{blue}(%F{red}%D{%"
    "I:%M%P}%F{blue}-:-%F{red}%D{%m}%F{blue}%F{red}/%D{%d}%F{blue})%F{red}\304-%F{blue}\371%F"
    "{red}-\371\371%F{blue}\372\n"
    "%{\015%}%F{red}\300\304%F{blue}(%F{red}%1~%F{blue})%F{red}\304\371%F{blue}\372%f||> \n"
    "== fade 0 \n"
    "%F{green}%B%K{green}\333\262\261\260%F{white}%K{green}%B%n@%m%b%F{green}%K{black}\333"
    "\262\261\260%F{white}%K{black}%B %D{%a %b %d} %D{%I:%M:%S%P} \n"
    "%{\015%}%F{green}%K{black}%B%~/%b%k%f ||%F{green}%K{black}\333\262\261\260%f%k>\n"
    "== fire 0 \n"
    "%B%F{yellow}%K{yellow}%{\333\262\261\260%}%B%F{white}%K{yellow}%n@%m%b%F{red}%K{yellow}%"
    "{\260\261\262\333%}%b%F{red}%K{black}%{\333\262\261\260%}%B%F{white}%K{black} %D{%a %b %"
    "d} %D{%I:%M:%S%P} \n"
    "%{\015%}%B%F{yellow}%K{black}%~/%b%f%k ||%B%F{yellow}%K{yellow}%{\333\262\261\260%}%b%F{"
    "red}%K{yellow}%{\260\261\262\333%}%b%F{red}%K{black}%{\333\262\261\260%}%B%F{yellow}%K{b"
    "lack}>%b%f%k \n"
    "== off 0 \n"
    "%# ||> \n"
    "== oliver 0 \n"
    "%B%F{default}%n %m:%~%$((COLUMNS-12))(l.\n"
    "%{\015%}. )[%h%1(j.%%%j.)%0(?..:%?)]%# %b%f%k||\n"
    "== pws 0 \n"
    "%K{white}%F{red}%(?..(%?%))%K{black}%F{white}%B%(2L.+.)%(1j.[%j].)%F{yellow}%(t.Ding!.%D"
    "{%L:%M})%f%k%b%# ||\n"
    "== redhat 0 \n"
    "[%n@%m %1~]%(#.#.$) ||> \n"
    "== restore 0 \n"
    "%# ||\n"
    "== suse 0 \n"
    "%n@%m:%~/ > ||> \n"
    "== walters 0 \n"
    "%(?..[%?] )%n@%m:%~> ||\n"
    "== zefram 0 \n"
    "[%(2L.%L/.)5.9]%(?..%B{%v}%b)%n%(2v.%B@%b.@)%m:%B%~%b%(!.#.>) ||%(4_:... :)%3_> \n"
    "== restored |%# |||\n"
    "== adam2 8bit %B%F{cyan}\332%b%F{cyan}\304%B%F{black}(%B%F{green}%~%B%F{black})%b%F{cyan"
    "}@=%B%F{black}(%b%F{cya"
    "n}%n%B%F{cyan}@%b%F{cyan}%m%B%F{black})%b%F{cyan}\304\n"
    "%{\015%}%B%F{cyan}\300\304%b%F{cyan}\304%B%F{white}%B%F{white}%(!.#.>) %b%f%k\n"
    "prompt_bart_precmd:18: no such file or directory: \n"
    "== bart blue red %79>..>%{%F{blue}%}%m%b%f%k%9(v. . %{%F{red}%}%(?.[.%20(?.[%U.%S[))%7v%"
    "(?.].%20(?.%u].]%s))%b%f%k )%{%F{default}%}%8~%b%f%k%<<%8v%64(l. . %{%F{default}%}%D%b%f"
    "%k)%72(l.. %{%F{blue}%}%@%b%f%k)%9(v.\n"
    "%{%F{red}%}%(?.[.%20(?.[%U.%S[))%7v%(?.].%20(?.%u].]%s))%b%f%k.)\n"
    "%B%F{cyan}\300\304%b%F{cyan}\304%B%F{white}%B%F{white}%(!.#.>) %b%f%k\n"
    "Usage: prompt <options>\n";

}  // namespace

TEST(PromptThemes, EveryThemeSetsZshsPrompts) {
  TempDir dir;
  auto script = dir.file("themes.zsh", SCRIPT, sf::perms::owner_read | sf::perms::owner_write);
  str machine = jfsh({"-c", "print -rn -- $MACHTYPE/$OSTYPE/$(uname -r)"});
  // adam2 pads its first line to COLUMNS, with %n@%m on it.
  int pad = 72 - static_cast<int>(jfsh({"-c", "print -rn -- ${(%):-%n@%m}"}).size());
  if (pad <= 0) GTEST_SKIP() << "user@host too long for adam2's padding";
  str expected = replace_all(replace_all(EXPECTED, "@F", script.string()), "@M", machine);
  expected = replace_all(replace_all(expected, "@-", str(static_cast<s::size_t>(pad), '-')), "@=",
                         str(static_cast<s::size_t>(pad), '\304'));
  EXPECT_EQ(jfsh({script.string()}), expected);
}

}  // namespace jfsh
