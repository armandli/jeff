#ifndef JFSH_PARSER_PARSER_H
#define JFSH_PARSER_PARSER_H
// jfsh/parser/parser.h — shell parser.
//
// Mirrors zsh's parse.c: par_list() → par_sublist() → par_pline() →
// par_cmd() → par_simple().  Consumes tokens from the Lexer and emits
// a CompiledProgram (WordCode bytecode + string table).

#include <cstddef>
#include <cstdint>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <jfsh/core/alias_table.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/wordcode.h>
#include <jfsh/lexer/lexer.h>

namespace jfsh {

struct Parser {
  explicit Parser(Lexer& lex) : mLex{lex} {}

  Result<ProgRef> parse();
  Result<ProgRef> parse_string(strv src);
  // One top-level line: the lists up to a newline (or the end of the
  // input), so what it defines (aliases) is in force for the next line.
  // An empty program at the end of the input; `at_eof()` then says so.
  Result<ProgRef> parse_line();
  // The same for an interactive shell: all of the lines there are (the
  // editor may give several at once), and those they need to be complete,
  // for which reading asks (InputSource::asks_more()).
  Result<ProgRef> parse_input();
  // After an error in it: the first word of the command is one already, so
  // that zsh's lexer went no further.
  bool failed_at_first() const noexcept;
  bool at_eof() { return mLex.peek().is_eof(); }

  // Aliases to expand while parsing; none when null.
  void set_aliases(const AliasTable* aliases) noexcept {
    mLex.set_aliases(aliases);
    mLex.set_expands(aliases != nullptr);
  }
  // The commands of a `$(…)`, up to the `)` that ends them (read, not
  // taken).
  Lexer::Cmdsubst parse_cmdsubst();

  int  line()      const noexcept { return mLex.line(); }
  bool has_error() const noexcept { return not mError.message.empty(); }

  // The parse failed only because the input ended too early.
  bool incomplete() const noexcept { return mIncomplete; }

  const ShellError& error() const noexcept { return mError; }

protected:
  // The largest skip the wordcode holds (a sublist's, the narrowest).
  static constexpr s::size_t MAX_SKIP = (s::size_t{1} << (WC_DATA - WC_SUBLIST_FLAG_BITS)) - 1;

  s::size_t emit(WordCode w);
  WordCode  words_after(s::size_t addr);
  s::size_t emit_str(str s);
  void        patch(s::size_t addr, WordCode w) { mProg->prog[addr] = w; }
  // Drops the code emitted from `addr` on (zsh's `ecused--`).
  void        truncate(s::size_t addr) {
    mProg->prog.resize(addr);
    mProg->line_map.resize(addr);
  }

  // parse_input is at the newline of the last line there is.
  bool at_last_line();
  bool par_list();
  bool par_list1();
  bool par_sublist();
  bool par_sublist2();
  // `timed_first`: the pipeline starts with a `time` timing nothing
  // (`time | cat`), these the sublist flags of its WC_TIMED.
  bool par_pline(WordCode timed_first = 0);
  bool par_cmd();
  opt<bool> par_compound();
  // `time [!] pipeline` as a command (zsh's par_time), a pipeline's stage:
  // WC_TIMED and a sublist with `flags`.  The pipeline is left out at a
  // `|` or the end of the list; `consume`: the `time` (and `!`) are next.
  bool par_time(bool consume, WordCode flags = 0);
  bool par_simple();
  bool par_if();
  bool par_while();
  bool par_for();
  bool par_foreach();
  bool par_case();
  bool par_select();
  bool par_repeat();
  bool par_subsh();
  // `opened`: the `{` was taken already (split_open_brace).
  bool par_cursh(bool opened = false);
  bool par_funcdef();
  // What a function body that failed tells the command it is (zsh's
  // par_simple and par_cmd, which count lineno back or don't).
  struct BodyOutcome {
    bool brace_failed = false;   // a `{ … }` body: par_simple's YYERROR
    bool returned     = false;   // a short body whose par_cmd returned
  };
  // A function body being read: the state of a short body's first command
  // (its par_simple takes `lead_pending`), and the outcome of a definition
  // that is that command.
  struct BodyFrame {
    BodyOutcome child;
    bool        lead_pending      = false;
    bool        lead_redir_failed = false;   // its first redirection failed
    bool        redirs_first      = false;   // redirections came first
  };
  bool par_anon_function(bool keyword, WordCode traced = 0, BodyOutcome* outcome = nullptr);
  bool split_open_brace();
  bool eat_open_brace();
  void split_array_span(strv text, s::size_t open);
  void split_for_cond_span(strv text);
  // Redirections parsed before a named function's definition (`>f
  // function g { … }`, `>f g() …`), taken out of the program: zsh's
  // execcmd_exec gives them to the function, after its `}` (redir_prog).
  struct LeadRedirs {
    vec<WordCode>    code;
    vec<s::uint32_t> lines;
  };
  // The code from `from` on (redirections only), taken out.
  LeadRedirs take_lead_redirs(s::size_t from);
  void       put_lead_redirs(const LeadRedirs& lead);
  bool par_funcdef_body(vec<str> names, bool keyword = false, const LeadRedirs* lead = nullptr,
                        WordCode traced = 0, BodyOutcome* outcome = nullptr);
  // `{ list }`, or any single command (`f() echo hi`); after `function`
  // (`keyword`) a list of one sublist or none.  `anon`: the redirections
  // after `}` are the call's; for a named function they become part of
  // the body (`*wrapped` says so), after those in `lead`.
  // `outcome`: where a failure is told to the command the definition is
  // (a short body's first command; none elsewhere).
  bool par_function_body(bool keyword, bool anon, bool* wrapped = nullptr,
                         const LeadRedirs* lead = nullptr, BodyOutcome* outcome = nullptr);
  // `parent_line`: the line the body around this one starts on (0 outside
  // any), from which its lineno counts.
  bool par_function_body_inner(bool keyword, bool anon, const LeadRedirs* lead,
                               int parent_line, BodyOutcome* outcome);
  bool wrap_body_redirs(s::size_t start, const LeadRedirs* lead);
  bool par_cond();
  bool par_cond_expr();
  bool par_cond_primary();
  // An operand inside [[ ]]: a word, a reserved word used as one, a `}`
  // the options ignore or a process substitution, but not the closing
  // `]]`.
  bool at_cond_word() noexcept {
    return (at_list_word() or at_close_brace_word() or at(TokType::TK_LBRACE))
       and not (at(TokType::TK_WORD) and mLex.peek().text == "]]");
  }
  // One after the first: an unquoted `<` or `>` there is an operator.
  bool at_cond_operand() noexcept {
    return at_cond_word()
       and not (at(TokType::TK_WORD) and (mLex.peek().text == "<" or mLex.peek().text == ">"));
  }
  // Puts a header in front of the instructions from `start` on.
  void insert(s::size_t start, WordCode w) {
    auto at = static_cast<s::ptrdiff_t>(start);
    mProg->prog.insert(mProg->prog.begin() + at, w);
    mProg->line_map.insert(mProg->line_map.begin() + at,
                           static_cast<s::uint32_t>(mLex.line()));
    for (auto& m : mRedirMoves) {
      if (m.start >= start) ++m.start;
      if (m.mid >= start) ++m.mid;
      if (m.end >= start) ++m.end;
    }
  }
  bool par_arith();
  bool par_redir();
  // `name=value`, `name+=value`, `name=(…)` and `name+=(…)` words are all
  // recognized in par_simple; the lexer keeps an array value in one word.
  // TODO(parser/assign): subscripted assignments `name[i]=value`.
  bool par_assign() { return unsupported("subscripted assignment"); }

  // A nested program: list* WC_END.
  bool par_body();
  // `do list done`, `{ list }`, `list end` for foreach (`csh`) or under
  // CSH_JUNKIE_LOOPS, or with SHORT_LOOPS a single sublist.
  bool par_loop_body(bool repeat = false, bool csh = false, bool is_for = false);
  // One sublist wrapped as a body (`function f cmd`, `for x (a b) cmd`).
  bool par_sublist_body();
  // One command wrapped as a body (`f() cmd`).
  bool par_command_body();
  // `for`/`select` after the keyword: names, then the value list.
  bool par_loop_names(vec<str>& names, bool one);
  bool par_for_words(s::size_t head, WordCode op, bool csh = false);
  // Redirections after a compound command that starts at `start`, moved in
  // front of it once the whole input is parsed (apply_redir_moves), so
  // nesting doesn't move the same words again at each level.  `arg_pos`:
  // read out of command position (mEndsArgPos); `args`: the compound is
  // the body of `() …`, whose arguments may follow.
  bool par_trailing_redirs(s::size_t start, const LeadRedirs* lead = nullptr,
                           bool arg_pos = false, bool args = false);
  // Marks the compound just parsed as ending out of command position.
  // (In the body of `() …`, for a `( )` or `{ }`: elsewhere the next token,
  // read here, is where a command may start, `cmdpos`.)
  bool ends_arg_pos(bool cmdpos = false) {
    mEndsArgPos = true;
    ends_cmd_pos(cmdpos);
    return true;
  }
  // The word that closes a compound command was read: whether zsh's lexer has
  // the next token in command position (its incmdpos), so that an alias there
  // is expanded (`{ … } A` with `alias A=always`).  It stays so after each
  // redirection that follows.
  void ends_cmd_pos(bool cmdpos) {
    mEndsCmdPos = cmdpos;
    while (cmdpos and expand_alias()) {}
  }
  // The `{name}` of a `{name}>file` where it is a word, not a redirection's
  // fd: the `>` is left to be read.
  str take_fd_word();
  void apply_redir_moves();
  void emit_words(vec<str> words);

  // When the next token, in command position, is an alias, replaces it with
  // the alias's text and returns true.  (Those that apply anywhere the lexer
  // expands as it reads the token.)
  bool expand_alias() { return mLex.expand_alias(true); }

  // Skips the separators where a command may start, expanding aliases there:
  // an alias's text may begin with one (`alias S=';'; S print a`).
  void skip_separators() {
    do {
      while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
    } while (expand_alias());
  }

  const LexToken& cur() { return mLex.peek(); }
  bool   eat(TokType t) {
    if (at(t)) { mLex.consume(); return true; }
    return false;
  }
  bool   at(TokType t) const noexcept { return mLex.peek().type == t; }
  bool   at_list_terminator() const noexcept;
  // That, or a token no command starts with (`|`, `&&` …), where
  // zsh's par_list ends the list and what encloses it decides: `if a; then
  // |; fi` is an error near `fi` (par_if reads past the `|`).
  bool   at_list_stop() const noexcept;
  bool   at_command_end() const noexcept;
  // A word, or a reserved word used as one (`for x in do done`).
  bool   at_word() const noexcept;
  // A word of a `for` list: a process substitution is one too.
  bool   at_list_word() const noexcept;
  // A `}` under IGNORE_BRACES or IGNORE_CLOSE_BRACES, where it is a word
  // out of command position (zsh's exalias reserves it only there).
  bool   at_close_brace_word() const noexcept;
  bool   expect(TokType t);                     // eat it, or a parse error
  void   skip_newlines() {
    while (at(TokType::TK_NEWLINE)) mLex.consume();
  }
  void   error(str msg) {
    mError = ShellError{ErrorKind::ParseError, s::move(msg), mLex.line()};
  }
  bool   error_near(const LexToken& tok);       // always returns false
  // The error of a short `name()` body that no command starts: zsh's
  // par_simple counts the lines from the `()` there (lineno 0), so it
  // names the line in the body, none on the first (always false).
  bool   body_error(const LexToken& tok);
  // zsh's COND_ERROR, whose line counts from the function body it is in
  // (always false).
  bool   cond_error(str msg);
  // A `<(`, `>(` or `=(` token the lexer couldn't close (always false).
  bool   procsubst_error(const LexToken& tok);
  bool   unsupported(strv what) {
    error(str(what) + " is not supported yet");
    return false;
  }

private:
  Lexer&           mLex;
  bool             mIncomplete = false;
  bool             mLineMode = false;   // parse_line: stop at a newline
  bool             mAllLines = false;   // parse_input: at the last one there is
  bool             mTooLarge = false;   // a skip too long for the wordcode
  // The command just parsed was null: a `nocorrect` with no command after
  // it, which zsh's par_simple returns as nothing (no code, no error), for
  // the pipeline, sublist and list around it to decide.
  bool             mNull = false;
  ShellError       mError;
  CompiledProgram* mProg = nullptr;
  // The function body being read (par_function_body_inner's own).
  BodyFrame*       mBody = nullptr;
  // par_simple's leading redirections for `>f function g { … }`, taken by
  // par_funcdef (put back for an anonymous function).
  LeadRedirs       mLeadRedirs;
  vec<s::size_t> mPendingHeredocs;   // strs indices awaiting bodies
  // Redirections at [mid, end) that go in front of the command at start.
  struct RedirMove {
    s::size_t start, mid, end;
  };
  vec<RedirMove> mRedirMoves;
  // zsh's cmplx: what was parsed since the enclosing sublist began has a
  // command word, a redirection, a subshell, select, `|`, `!` or `&`.
  bool             mCmplx = false;
  bool             mArray = false;   // an array was read, a word that is several
  // Inside a `time`'s pipeline another `time` is a word (zsh's
  // inpartime): `time time` runs the time command.
  bool             mInTime = false;
  bool             mBodyRedirs = false;   // a function body took redirections
  // The error's line counts from a short `name()` body's (zsh's lineno 0
  // there): the bodies around it add theirs as zsh's restore lineno.
  bool             mBodyLine = false;
  // The next command is the body of `() …`, not a `{ … }` (zsh's par_cmd
  // with zsh_construct).
  bool             mAnonBody = false;
  // The compound command just parsed ended out of command position: zsh's
  // parser sets incmdpos to 0 before reading past a loop's `done`, `}` or
  // `end`, an `if`'s `fi` or else branch, and the `)` or `}` of the body of
  // `() …`.  (Read and cleared as soon as the compound is parsed.)
  bool             mEndsArgPos = false;
  bool             mEndsCmdPos = false;   // see ends_cmd_pos
  bool             mArgsFollow = false;   // the command is the body of `() …`
};

// In `text`, a `$(…)`'s commands with what follows them: the index of the
// `)` that ends them, as the lexer found it (they are parsed: a case
// pattern's `)` or a comment's doesn't end them); npos when they don't
// parse.
s::size_t cmdsubst_close(strv text, bool uncommented, bool literal_braces);

// A here-document's delimiter as the end line is matched: `raw` (the word
// after `<<`) without its quotes; `quoted` says whether it had any, which
// makes the body literal.
str heredoc_delimiter(strv raw, bool& quoted);

// The [begin, end) of each word of a line, as zsh's history keeps chwords
// for histreduceblanks (an array assignment's `name=(`, elements and `)`
// each one; a comment goes with the newline after it; an alias's name is a
// word, the words of its text none).  Nothing when the line has a
// here-document or doesn't parse, which zsh's hend keeps as typed: its
// lexer didn't reach the end of the line there.
opt<vec<s::pair<s::size_t, s::size_t>>> word_spans(strv text, bool comments,
                                                   const AliasTable* aliases = nullptr);

// Human-readable listing of the bytecode, one instruction per line
// (src/parser/text.cpp).  Used by tests and for debugging.
str disassemble(const CompiledProgram& prog);

// One-line source text, as job listings show it (src/parser/text.cpp):
// the pipeline (WC_PIPE) at `pc`, or for a sublist chain (WC_SUBLIST) its
// last pipeline, as zsh's getjobtext: words as written, compound commands
// on one line (`( a; b; )`, `if a; then; b; fi`), function bodies left out.
str      pipeline_text(const CompiledProgram& prog, s::size_t pc);
vec<str> pipeline_stage_texts(const CompiledProgram& prog, s::size_t pc);
str      sublist_text(const CompiledProgram& prog, s::size_t pc);
// A whole program on one line the same way (preexec's $2).
str      job_text(const CompiledProgram& prog);

// A function definition as `functions` prints it (src/parser/text.cpp):
// `names () {`, the body one command per line indented by tabs (or
// `indent` for each level: functions -x, whence -x), `}`.
str function_text(strv names, const CompiledProgram& body, strv indent = "\t");
// A whole program as zsh's getpermtext gives it (`trap` lists a trap's
// command so): one command per line, compound commands spread out as in a
// function body, without indentation at the top.
str program_text(const CompiledProgram& prog);
// The sublist chain (WC_SUBLIST) at `pc` in the same form: zsh's
// $ZSH_DEBUG_CMD.
str list_text(const CompiledProgram& prog, s::size_t pc);

}  // namespace jfsh

#endif  // JFSH_PARSER_PARSER_H
