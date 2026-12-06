#ifndef JFSH_EXEC_INVOCATION_H
#define JFSH_EXEC_INVOCATION_H
// jfsh/exec/invocation.h — the shell's command line, parsed as zsh parses
// its own (init.c parseargs), plus jfsh's router and agent options.
//
//   jfsh [±options…] [-c command [arg0 [args…]]]
//   jfsh [±options…] [-s] [args…]
//   jfsh [±options…] script [args…]
//
// Options are single letters in clusters (`-xe`, `+x`), `-o name`/`+o name`
// (or `-oname`), `--name`/`--no-name` and `+-name` for any shell option,
// `--emulate name` first of all, `-b` to end them after this argument, and
// `--`, `-`, `+` or `+-` to end them.  `-c` takes the first argument after
// the options as the command; the arguments after that become $0 and the
// positional parameters (all of them positional with `-s`).

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct Invocation {
  opt<str> command;            // -c: the command string
  opt<str> script;             // the script file, when not -c or -s (may be "")
  str      arg0;               // $0
  str      argzero;            // $ZSH_ARGZERO: the -c name or script as given, else argv[0]
                               // (zsh's posixzero)
  vec<str> positional;         // $1 …

  // Every other option, in the order given.
  vec<s::pair<OptIndex, bool>> options;

  // jfsh's own long options.
  str router;                  // --router jeff|jev|heuristic
  str jeff_url;                // --jeff-url URL
  str typesafe_key;            // --typesafe-key KEY
  str jev_model;               // --jev-model NAME
  str provider;                // --provider openai|anthropic|ollama|openrouter
  str api_key;                 // --api-key KEY
  str llm_model;               // --llm-model NAME

  // The emulation, as zsh picks it: by the first letter of argv[0]'s last
  // element (after a login `-` and an `r`; `su` stands for $SHELL): c, k,
  // s or b, else zsh; or by `--emulate NAME`.  main() applies it before
  // anything else.
  OptionState::Emulation emulation = OptionState::Emulation::ZSH;
  // RESTRICTED, set once the startup files have been read (zsh's
  // init_misc): by -r, or by a name starting with `r` (`rzsh`).
  bool restricted      = false;
  bool restricted_name = false;

  // Options the invocation decides; each is set only when asked for, so the
  // caller can fall back to what the terminal says.
  opt<bool> interactive;       // -i, +i, -o interactive
  opt<bool> monitor;           // -m, +m
  opt<bool> zle;               // -Z, +Z
  bool login         = false;  // -l, --login, or an $0 starting with '-'
  bool shinstdin     = false;  // -s, or no command and no script
  bool single        = false;  // -t: run one command (SINGLE_COMMAND)
  bool rcs           = true;   // -f / -o norcs: read no startup files but (z|jf)shenv
  bool global_rcs    = true;   // -d / -o noglobalrcs: skip the /etc files
  bool zsh_compat_rc = true;   // --no-zsh-compat-rc: don't read zsh's startup files
  bool help          = false;  // --help
  bool version       = false;  // --version
  bool norouter      = false;  // --norouter
};

// Parses argv (argv[0] included), as zsh's parseopts and parseargs.  An
// unknown option, `-c` or `-o` with nothing after it, or an unknown router or
// provider is an error.  Its message is the whole line, named as zsh's zerr
// names it then: argv[0], or `jfsh` once `-c` has been seen.
Result<Invocation> parse_invocation(const vec<str>& argv);

// The usage text for --help.
str invocation_usage(strv prog);

}  // namespace jfsh

#endif  // JFSH_EXEC_INVOCATION_H
