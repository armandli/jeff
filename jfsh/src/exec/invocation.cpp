// parse_invocation in this file is derived from zsh 5.9's parseopts and
// parseargs in Src/init.c.  zsh's copyright and licence:
//
// The Z Shell is copyright (c) 1992-2017 Paul Falstad, Richard Coleman,
// Zoltán Hidvégi, Andrew Main, Peter Stephenson, Sven Wischnowsky, and
// others.  All rights reserved.  Individual authors, whether or not
// specifically named, retain copyright in all changes; in what follows, they
// are referred to as `the Zsh Development Group'.  This is for convenience
// only and this body has no legal status.  The Z shell is distributed under
// the following licence; any provisions made in individual files take
// precedence.
//
// Permission is hereby granted, without written agreement and without
// licence or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following
// two paragraphs appear in all copies of this software.
//
// In no event shall the Zsh Development Group be liable to any party for
// direct, indirect, special, incidental, or consequential damages arising out
// of the use of this software and its documentation, even if the Zsh
// Development Group have been advised of the possibility of such damage.
//
// The Zsh Development Group specifically disclaim any warranties, including,
// but not limited to, the implied warranties of merchantability and fitness
// for a particular purpose.  The software provided hereunder is on an "as is"
// basis, and the Zsh Development Group have no obligation to provide
// maintenance, support, updates, enhancements, or modifications.

// Parsing the shell's command line: zsh's parseargs/parseopts, with jfsh's
// router and agent options added as long options.

#include <jfsh/exec/invocation.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

#include <jfsh/core/aliases.h>

namespace jfsh {

namespace {

// Records an option the invocation sets: the ones that decide how the shell
// starts go in their own fields, the rest in `options`.
void record(Invocation& inv, OptIndex idx, bool on) {
  switch (idx) {
    case OPT_INTERACTIVE: inv.interactive = on;

    break; case OPT_MONITOR: inv.monitor = on;

    break; case OPT_ZLE: inv.zle = on;

    break; case OPT_LOGIN: inv.login = on;

    break; case OPT_SHINSTDIN: inv.shinstdin = on;

    break; case OPT_SINGLECOMMAND: inv.single = on;

    break; case OPT_RCS: inv.rcs = on;

    break; case OPT_GLOBALRCS: inv.global_rcs = on;

    break; case OPT_RESTRICTED: inv.restricted = on;

    break; default: inv.options.emplace_back(idx, on);
  }
}

// `-o name`, `--name`: names follow setopt's rules (case, `_` and a `no`
// prefix don't matter).  Returns false for no such option.
bool named(Invocation& inv, strv name, bool on) {
  bool negated = false;
  auto info = OptionState::find(name, &negated);
  if (not info) return false;
  record(inv, info->get().index, on != negated);
  return true;
}

// jfsh's long options that take a value.
constexpr s::array<strv, 7> VALUE_OPTS = {
  "router", "jeff-url", "typesafe-key", "jev-model", "provider", "api-key", "llm-model",
};

// Sets a value option; the error message, if the value is no good.
opt<str> value_opt(Invocation& inv, strv name, str value) {
  if (name == "router") {
    if (value != "jeff" and value != "jev" and value != "heuristic")
      return "--router: unknown router: " + value + " (jeff, jev or heuristic)";
    inv.router = s::move(value);
  } else if (name == "provider") {
    if (value != "openai" and value != "anthropic" and value != "ollama" and value != "openrouter")
      return "--provider: unknown provider: " + value
           + " (openai, anthropic, ollama or openrouter)";
    inv.provider = s::move(value);
  } else if (name == "jeff-url")     { inv.jeff_url     = s::move(value); }
  else if (name == "typesafe-key")   { inv.typesafe_key = s::move(value); }
  else if (name == "jev-model")      { inv.jev_model    = s::move(value); }
  else if (name == "api-key")        { inv.api_key      = s::move(value); }
  else if (name == "llm-model")      { inv.llm_model    = s::move(value); }
  return s::nullopt;
}

}  // namespace

Result<Invocation> parse_invocation(const vec<str>& argv) {
  Invocation inv;
  inv.arg0  = argv.empty() ? str("jfsh") : argv[0];
  inv.argzero = inv.arg0;
  inv.login = not inv.arg0.empty() and inv.arg0[0] == '-';

  // The emulation, from the name the shell was started by, as zsh_main
  // reads it: the last element of argv[0] without a login `-`; `su` stands
  // for $SHELL (the shell su ran).  A name starting with `r` (after that
  // `-`) makes the shell restricted (zsh's init_misc).
  str own_name;   // what the shell calls itself (zsh's "zsh")
  {
    str  name = inv.arg0;
    bool took_shell = false;   // $SHELL is taken once (zsh's arg0 != sh)
    for (;;) {
      if (auto slash = name.rfind('/'); slash != str::npos) name.erase(0, slash + 1);
      if (not name.empty() and name[0] == '-') name.erase(0, 1);
      if (not took_shell) own_name = name;
      if (name != "su" or took_shell) break;
      const char* shell = s::getenv("SHELL");
      if (not shell or not *shell) break;
      name       = shell;
      took_shell = true;
    }
    inv.emulation  = OptionState::emulation_named(name);
    inv.restricted_name = not name.empty() and name[0] == 'r';
  }

  // Errors are zerr's: named by $0, or by the shell once -c is seen (zsh's
  // scriptname "zsh").
  opt<str> cmd_flag;   // the cluster from its `c` on, for the message
  auto fail = [&](str msg) {
    str who = not cmd_flag ? inv.arg0 : own_name == "zsh" ? own_name : str("jfsh");
    return s::unexpected(ShellError{ErrorKind::ExecError, who + ": " + msg});
  };

  // Single letters are those of the emulation (zsh's parseopts_setemulate
  // comes first), so `sh -f` is NO_GLOB.
  // Set at the first option (zsh's parseopts_setemulate), which --emulate
  // must come before.
  opt<OptionState> letters;
  auto setemulate = [&] {
    if (letters) return;
    letters.emplace();
    letters->apply_emulation(inv.emulation, true);
  };
  auto letter_for = [&](char c) {
    setemulate();
    return letters->letter(c);
  };
  bool option_break = false;  // -b: options end with this argument
  s::size_t i = 1;
  // Options, as zsh's parseopts: each argument starting with `-` or `+`.  A
  // lone `-` or `+` is taken as `--`.
  while (not option_break and i < argv.size()
         and (argv[i].starts_with('-') or argv[i].starts_with('+'))) {
    str  a  = argv[i].size() == 1 ? str("--") : argv[i];
    bool on = argv[i][0] == '-';
    for (s::size_t j = 1; j < a.size(); ++j) {
      char c = a[j];
      if (c == '-') {
        // A `-` that ends the argument ends the options (`--`, `+-`, `-x-`).
        if (j + 1 == a.size()) {
          ++i;
          goto done;
        }
        // A long option: right after the first `-` or `+` only.
        if (j != 1) return fail("bad option string: '" + argv[i] + "'");
        str name = a.substr(2);
        if (name == "version") { inv.version = true; return inv; }
        if (name == "help")    { inv.help    = true; return inv; }
        if (name == "emulate") {
          if (++i >= argv.size()) return fail("--emulate: argument required");
          if (letters) return fail("--emulate: must precede other options");
          inv.emulation = OptionState::emulation_named(argv[i]);
          break;
        }
        // jfsh's own; `--name=value` or `--name value` for those with a value.
        str value;
        auto eq = name.find('=');
        strv key = strv(name).substr(0, eq);
        if (s::find(VALUE_OPTS.begin(), VALUE_OPTS.end(), key) != VALUE_OPTS.end()) {
          if (eq != str::npos) {
            value = name.substr(eq + 1);
          } else {
            if (i + 1 >= argv.size()) return fail("--" + str(key) + ": argument expected");
            value = argv[++i];
          }
          if (auto err = value_opt(inv, key, s::move(value))) return fail(*err);
          break;
        }
        if (name == "norouter")         { inv.norouter      = true;  break; }
        if (name == "zsh-compat-rc")    { inv.zsh_compat_rc = true;  break; }
        if (name == "no-zsh-compat-rc") { inv.zsh_compat_rc = false; break; }
        // `-` characters are allowed in long option names.
        s::replace(name.begin(), name.end(), '-', '_');
        setemulate();
        if (not named(inv, name, on)) return fail("no such option: " + name);
        break;
      }
      // -b ends the options after this word, unless the emulation's
      // letters make it sh's NOTIFY: as zsh's parseopts, the emulation's
      // options aren't in force before the first option has been read.
      if (c == 'b' and (not letters or not letter_for('b'))) {
        setemulate();
        option_break = true;
      } else if (c == 'c') {
        setemulate();
        cmd_flag = a.substr(j);
      } else if (c == 'o') {
        setemulate();
        str name = a.substr(j + 1);
        if (name.empty()) {
          if (++i >= argv.size()) return fail("string expected after -o");
          name = argv[i];
        }
        if (not named(inv, name, on)) return fail("no such option: " + name);
        break;
      } else if (s::isspace(static_cast<unsigned char>(c))) {
        // Blanks may end an argument, and nothing else may follow them.
        if (a.find_first_not_of(" \t\n\v\f\r", j) != str::npos)
          return fail("bad option string: '" + argv[i] + "'");
        break;
      } else {
        setemulate();
        auto l = letter_for(c);
        if (not l) return fail(str("bad option: -") + c);
        record(inv, l->index, on != l->negated);
      }
    }
    ++i;
  }
done:
  if (cmd_flag) {
    if (i >= argv.size()) return fail("string expected after -" + *cmd_flag);
    inv.command = argv[i++];
  }

  // What is left: with -s, all positional parameters; else the first is $0
  // after -c, or the script to read.  Without either, commands come from
  // standard input.
  vec<str> rest(argv.begin() + static_cast<s::ptrdiff_t>(s::min(i, argv.size())), argv.end());
  if (not rest.empty() and not inv.shinstdin) {
    // (A script becomes $0 once the startup files have been read.)
    if (inv.command) inv.arg0   = rest[0];
    else             inv.script = rest[0];
    inv.argzero = rest[0];
    rest.erase(rest.begin());
  } else if (rest.empty() and not inv.command) {
    inv.shinstdin = true;
  }
  inv.positional = s::move(rest);
  return inv;
}

str invocation_usage(strv prog) {
  return "Usage: " + str(prog)
      + " [±options] [-c command [arg0 [args…]] | -s [args…] | script [args…]]\n"
      "Shell options (as zsh):\n"
      "  -c                  take the first argument as the command to run\n"
      "  -s                  read commands from standard input\n"
      "  -i                  force an interactive shell\n"
      "  -l, --login         act as a login shell\n"
      "  -f                  read no startup files but zshenv and jfshenv (NO_RCS)\n"
      "  -o NAME, +o NAME    set or unset an option; also --NAME, --no-NAME\n"
      "  -LETTER, +LETTER    set or unset the option with that letter (-x, -e, …)\n"
      "  --no-zsh-compat-rc  read jfsh's startup files only, not zsh's (~/.zshrc, …)\n"
      "  --help              print these options and exit\n"
      "  --version           print the version and exit\n"
      "System 1 router and LLM agent:\n"
      "  --norouter          disable AI routing (all commands run as shell)\n"
      "  --router R          System 1 router: jeff|jev|heuristic\n"
      "  --jeff-url URL      jeff-server base URL (default: http://127.0.0.1:8765)\n"
      "  --typesafe-key K    TypeSafe API key for JEV router\n"
      "  --jev-model M       JEV model name (default: jev-latest)\n"
      "  --provider P        LLM provider: openai|anthropic|ollama|openrouter\n"
      "  --api-key K         LLM API key\n"
      "  --llm-model M       LLM model name\n";
}

}  // namespace jfsh
