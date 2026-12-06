#ifndef JFSH_EDITOR_SYNTAX_H
#define JFSH_EDITOR_SYNTAX_H
// jfsh/editor/syntax.h — syntax highlighting of the line being edited
// (jfsh/highlight, M16e).
//
// zsh has no highlighter of its own; this is jfsh's take on
// zsh-syntax-highlighting's `main` highlighter.  The line is read with
// jfsh's lexer and each piece of it gets one of that highlighter's kinds,
// named by its $ZSH_HIGHLIGHT_STYLES keys (command, builtin, path,
// single-quoted-argument, …).  The editor turns the spans into
// $region_highlight entries (src/editor/assist.cpp).
//
// The highlighter keeps the last line's spans and where each command
// after a separator started: a changed line is read again only from the
// last such start before the first byte that changed.

#include <cstdint>

#include <utility>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>

namespace jfsh {

// zsh-syntax-highlighting's kinds of text, by its $ZSH_HIGHLIGHT_STYLES
// keys (syn_key()).
enum class Syn : s::uint8_t {
  UnknownToken,
  ReservedWord,
  Alias,
  SuffixAlias,
  GlobalAlias,
  Builtin,
  Function,
  Command,
  Precommand,
  CommandSeparator,
  HashedCommand,
  Autodirectory,
  Path,
  PathPrefix,
  Globbing,
  HistoryExpansion,
  CommandSubstitution,
  CommandSubstitutionDelimiter,
  ProcessSubstitution,
  ProcessSubstitutionDelimiter,
  ArithmeticExpansion,
  SingleHyphenOption,
  DoubleHyphenOption,
  BackQuotedArgument,
  BackQuotedArgumentUnclosed,
  BackQuotedArgumentDelimiter,
  SingleQuotedArgument,
  SingleQuotedArgumentUnclosed,
  DoubleQuotedArgument,
  DoubleQuotedArgumentUnclosed,
  DollarQuotedArgument,
  DollarQuotedArgumentUnclosed,
  RcQuote,
  DollarDoubleQuotedArgument,
  BackDoubleQuotedArgument,
  BackDollarQuotedArgument,
  Assign,
  Redirection,
  Comment,
  Arg0,
  Default,
  Count,
};

// The $ZSH_HIGHLIGHT_STYLES key of `kind`, and the kind whose style it
// takes when it has none of its own (zsh-syntax-highlighting's
// fallback_of: `command` → `arg0`, `…-unclosed` → `…`); Default for none.
strv syn_key(Syn kind) noexcept;
Syn  syn_fallback(Syn kind) noexcept;
// zsh-syntax-highlighting's default styles: `key=style` pairs.
const vec<s::pair<strv, strv>>& syn_default_styles();

// A piece of the line and its kind, in bytes.  A span inside another one
// (a quoted string in an argument) comes after it.
struct SynSpan {
  s::uint32_t start = 0, end = 0;
  Syn         kind  = Syn::Default;

  bool operator==(const SynSpan&) const = default;
};

// What the highlighter asks the shell about words.
struct SyntaxEnv {
  // The kind of a plain command word (no quotes or expansions): Alias,
  // SuffixAlias, GlobalAlias, ReservedWord, Function, Builtin, Precommand,
  // HashedCommand, Command, Autodirectory or UnknownToken.
  func<Syn(const str& word)>  command_kind;
  // A plain word in any position that is a global alias.
  func<bool(const str& word)> global_alias;
  // A plain argument: Path when it names a file, PathPrefix when it is the
  // start of one (`last`: the line's last word), else Default.
  func<Syn(const str& word, bool last)> path_kind;
  const OptionState* opts = nullptr;
};

struct SyntaxHighlighter {
  // What the reading carries from token to token.
  struct State {
    // What the next word is, after a reserved word.
    enum Expect : s::uint8_t {
      None, ForVar, ForIn, ForWords, ForList, CaseWord, CaseIn, CasePattern, FuncName,
      RepeatCount,
    };
    s::int32_t cmd_span     = -1;      // the span of the command word just read
    Expect     expect       = None;
    bool       command      = true;    // in command position
    bool       cond         = false;   // in [[ … ]]
    bool       precmd       = false;   // after a precommand: options keep the position
    bool       redir        = false;   // the next word is a redirection's target
    bool       heredoc      = false;   // a here-document's delimiter (`<<-`: heredoc_dash)
    bool       heredoc_dash = false;

    bool operator==(const State&) const = default;
  };
  // Where a command starts after a separator, and the spans before it.
  struct Restart {
    s::size_t at = 0, nspans = 0;
    State     st;
  };
  // What the shell said about words this line, asked once each.
  struct Answers {
    umap<str, Syn> commands, paths;
  };

  // The spans of `text` with `env`; only what follows the last command
  // start before the first byte that changed since the last call is read
  // again.
  const vec<SynSpan>& highlight(strv text, const SyntaxEnv& env);
  // Forgets the last line and the answers (a new line: the shell's
  // tables may have changed).
  void reset();
  // Where the last highlight() started and stopped reading (for tests
  // and timing).
  s::size_t last_scan_from() const noexcept { return mScanFrom; }
  s::size_t last_scan_end()  const noexcept { return mScanEnd; }
  const vec<SynSpan>& spans() const noexcept { return mSpans; }

private:
  Answers      mAnswers;
  str          mText;
  vec<SynSpan> mSpans;
  vec<Restart> mRestarts;
  s::size_t    mScanFrom = 0, mScanEnd = 0;
  bool         mValid    = false;
};

}  // namespace jfsh

#endif  // JFSH_EDITOR_SYNTAX_H
