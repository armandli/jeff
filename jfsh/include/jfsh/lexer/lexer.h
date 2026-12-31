#ifndef JFSH_LEXER_LEXER_H
#define JFSH_LEXER_LEXER_H
// jfsh/lexer/lexer.h — shell lexer (tokenizer).
//
// Mirrors zsh's lex.c: gettok() / gettokstr() / zshlex().

#include <cstdint>

#include <algorithm>
#include <optional>
#include <bitset>
#include <string>
#include <utility>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/cmdstate.h>
#include <jfsh/core/options.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct AliasTable;
struct Lexer;

// zsh's cmdstack as the text is read, for PS2's %_: the constructs the
// lexer and the parser are inside (CmdState bytes, innermost last), kept
// only while this is set (a prompt's reading), as they push to zsh's.
// (Not thread_local, which costs 1-2% of parsing as each word reads it:
// jfsh parses on one thread.)
inline str* ReadCmdStack = nullptr;

// Entries pushed on ReadCmdStack while this lasts: it goes back to its
// size before when this goes (zsh's cmdpop), whatever was pushed since.
// (Only that size is kept, small in the lexer's and parser's recursion;
// NONE when the stack isn't kept.)
struct ReadCmd {
  ReadCmd() noexcept
    : mSize{ReadCmdStack ? static_cast<s::uint32_t>(ReadCmdStack->size()) : NONE} {}
  explicit ReadCmd(CmdState cs) : ReadCmd() { push(cs); }
  ~ReadCmd() {
    if (mSize != NONE) ReadCmdStack->resize(mSize);
  }
  ReadCmd(const ReadCmd&) = delete;
  ReadCmd& operator=(const ReadCmd&) = delete;

  void push(CmdState cs) {
    if (mSize != NONE) ReadCmdStack->push_back(static_cast<char>(cs));
  }
  // The last entry pushed here goes.
  void pop() noexcept {
    if (mSize != NONE and ReadCmdStack->size() > mSize) ReadCmdStack->pop_back();
  }
  // The last entry pushed here becomes `cs` (zsh's cmdpop and cmdpush).
  void set(CmdState cs) noexcept {
    if (mSize != NONE and ReadCmdStack->size() > mSize)
      ReadCmdStack->back() = static_cast<char>(cs);
  }

private:
  static constexpr s::uint32_t NONE = ~s::uint32_t{0};
  s::uint32_t mSize;
};

// A word is kept as its text, and what expands it finds the end of each
// `$(…)` in it again.  Where an alias had a part in that end (`alias
// c1='case x in'; print $(c1 x) print hit;; esac)`) the text alone gives
// another, so the lexer keeps the texts of those `$(…)`; zsh's words keep
// its lexer's tokens.  In `text`, what comes after a `$(`, the index of its
// `)` when it is one of them, else npos.
s::size_t aliased_close(strv text) noexcept;
// The words being expanded were read where a `#` starts no comment, in their
// `$(…)`s neither: the running program's CompiledProgram::uncommented.
inline bool WordsUncommented = false;
// What an unquoted `{` in a `${…}` of theirs is: a token, which takes a `}`, or
// text, where the program was read under IGNORE_BRACES
// (CompiledProgram::literal_braces) or in a value, whose `$(…)`s have braces.
enum class BraceText : s::uint8_t { TOKEN, IN_VALUE, IN_PROGRAM };
inline BraceText OperandBraces = BraceText::TOKEN;
// While it lasts, what is expanded is a value's text (`${(e)v}`, a prompt's, a
// here-document's), read with comments; what Lexer::note_value adds for
// aliased_close goes with it.
struct ValueText {
  ValueText() noexcept;
  ~ValueText();
  ValueText(const ValueText&) = delete;
  ValueText& operator=(const ValueText&) = delete;

private:
  s::size_t mNoted;
  bool      mUncommented;
  BraceText mBraces;
};
// Counts the aliases the parser expands.
inline s::uint64_t AliasesExpanded = 0;

// While reading waits for its next line, what runs then (a widget, a trap)
// lexes on its own: this puts the state of the reading that is under way
// aside, and back when it goes.
struct LexSuspend {
  LexSuspend() noexcept;
  ~LexSuspend();
  LexSuspend(const LexSuspend&) = delete;
  LexSuspend& operator=(const LexSuspend&) = delete;

private:
  str*   mCmdStack;
  Lexer* mLexer;
  void*  mMathCommands;
  bool   mRecording;
  bool   mReadAhead;
};

enum class TokType : s::uint16_t {
  TK_NULL = 0,
  TK_EOF,
  TK_NEWLINE,
  TK_SEMI,         // ;
  TK_DSEMI,        // ;;
  TK_SEMIAMP,      // ;&
  TK_SEMIBAR,      // ;|  (fallthrough)
  TK_AMP,          // &
  TK_AMPAMP,       // &&
  TK_PIPE,         // |
  TK_PIPEPIPE,     // ||
  TK_PIPEAMP,      // |& (stderr + stdout pipe)
  TK_BANG,         // !
  TK_LPAREN,       // (
  TK_RPAREN,       // )
  TK_DLPAREN,      // ((
  TK_DRPAREN,      // ))  (unused: see Lexer::read_arith)
  TK_LBRACE,       // {
  TK_RBRACE,       // }
  TK_REDIR,        // any < > << >> <> >| >& &> <<< <( >( =( etc.
  TK_WORD,         // an unquoted or quoted word
  TK_STRING,       // here-document delimiter
  TK_IF, TK_THEN, TK_ELIF, TK_ELSE, TK_FI,
  TK_FOR, TK_IN, TK_DO, TK_DONE,
  TK_WHILE, TK_UNTIL,
  TK_CASE, TK_ESAC,
  TK_SELECT,
  TK_REPEAT,
  TK_FOREACH, TK_END,
  TK_FUNCTION,
  TK_TIME,
  TK_COPROC,
  TK_ALWAYS,
  // A quote CSH_JUNKIE_QUOTES left unmatched; its text is the quote.
  TK_LEXERR,
  TK_MAX,
};

struct LexToken {
  TokType type = TokType::TK_NULL;
  str     text;
  int     line = 0;
  // Aliases whose text the token was read from (so they don't expand
  // again inside it), and whether it follows an alias whose text ends in a
  // blank, which makes it eligible for alias expansion too.
  sptr<const vec<str>> aliases = {};
  bool                 after_alias_blank = false;
  // A TK_LPAREN directly followed by `)`: zsh's INOUTPAR, `()` as opposed
  // to `( )`.
  bool                 inout = false;

  bool is_word()    const noexcept { return type == TokType::TK_WORD; }
  bool is_newline() const noexcept { return type == TokType::TK_NEWLINE; }
  bool is_eof()     const noexcept { return type == TokType::TK_EOF; }
};

// `<(…)`, `>(…)` or `=(…)`: process substitution, which the lexer returns
// as a redirection token holding the whole command.
inline bool is_procsubst(strv text) noexcept {
  return text.size() >= 2 and text.back() == ')'
     and (text.starts_with("<(") or text.starts_with(">(")
          or text.starts_with("=("));
}

// The operator of a redirection token without the fd or `{name}` in front of
// it (`2>`, `{fd}>`), as zsh's lexer has it and its errors name it.
inline strv redir_op(strv text) noexcept {
  s::size_t from = 0;
  if (text.starts_with('{'))
    from = text.find('}') + 1;   // (0 for a lone `{`)
  else
    while (from < text.size() and text[from] >= '0' and text[from] <= '9') ++from;
  return from < text.size() ? text.substr(from) : text;
}

// Reserved words are only reserved in command position; anywhere else
// (`echo done`, `git log --until …`) they are ordinary words.
inline bool is_reserved_word(TokType t) noexcept {
  return (t >= TokType::TK_IF and t <= TokType::TK_ALWAYS) or t == TokType::TK_BANG;
}

// A suffix alias among a token's aliases: its suffix after a NUL, which no
// regular alias's name holds (zsh's names are C strings).
inline constexpr char SUFFIX_KEY_MARK = '\0';

enum LexFlags : s::uint32_t {
  LEX_NORMAL       = 0,
  LEX_SKIPCOMMENTS = 1 << 0,
  LEX_CASEMOD      = 1 << 1,
  // zsh's LEXFLAGS_ACTIVE, (z)'s lexing: a quote CSH_JUNKIE_QUOTES ends
  // unmatched at a newline is no error, its word ends there.
  LEX_ACTIVE       = 1 << 2,
  LEX_DOCSTRING    = 1 << 3,
  LEX_COND         = 1 << 4,   // inside [[ ]]: `<` `>` are words, `((` is two `(`
  // A case pattern: a leading `(…)` group, blanks and all, is part of the
  // word, as zsh's lexer reads one in incasepat.
  LEX_CASEPAT      = 1 << 5,
  // After a command's first word: `(` starts a glob group word, blanks and
  // all (`echo (a|b).c`, `ls ( a | b )`), unless `)` follows (`f () …`).
  LEX_ARGPAREN     = 1 << 6,
  // An argument that is an assignment (typeset's), where `x=(…)` is an
  // array and `x==(…)` a process substitution, as before the command word.
  LEX_ASSIGNARG    = 1 << 7,
  // After `for`: a `((` starts its parts.
  LEX_FORPARTS     = 1 << 8,
  // The text is that of words the shell read before: a `$(…)` in it ends
  // where it did then (aliased_close).
  LEX_STORED       = 1 << 9,
};

struct InputSource {
  virtual ~InputSource() = default;
  virtual int  next_char() = 0;
  virtual void unget(int c) = 0;
  virtual int  line() const noexcept { return 0; }
  // How far into its text reading has got (for word spans); 0 when the
  // source can't say.
  virtual s::size_t pos() const noexcept { return 0; }
  // It is read line by line: past the text there is, reading asks for the
  // next line (not after stop(), nor once there was none).
  virtual bool asks_more() const noexcept { return false; }
  // All of the text there is so far has been read.
  virtual bool at_text_end() const noexcept { return false; }
  // Reading ends with the text there is (zsh's lexstop, after an error).
  virtual void stop() noexcept {}
  virtual bool stopped() const noexcept { return false; }
  // What reading from it reads from now: a LexInput with nothing pushed
  // back passes reading to its own source, so a lexer nested in another
  // (a `$(…)`'s) needn't go through each one in between.
  virtual InputSource& source() noexcept { return *this; }
};

// The lexer's input: the source, with alias text pushed in front of it.
// A pushed text is dropped once read past; characters put back go back
// where they came from.
struct LexInput : InputSource {
  explicit LexInput(InputSource& raw) : mRaw{raw} {}

  int  next_char() override;
  void unget(int c) override;
  // (Text pushed back is on the lines it was read from.)
  int  line() const noexcept override { return mRaw.line() - mUnreadLines; }
  bool asks_more() const noexcept override { return mRaw.asks_more(); }
  bool at_text_end() const noexcept override {
    for (const auto& p : mPushed)
      if (p.pos < p.text.size()) return false;
    return mRaw.at_text_end();
  }
  void stop() noexcept override { mRaw.stop(); }
  bool stopped() const noexcept override { return mRaw.stopped(); }
  // The source's position less what was read ahead and pushed back but
  // not read again (alias text has no position of its own).
  s::size_t pos() const noexcept override;
  InputSource& source() noexcept override {
    return mPushed.empty() and mTakes == 0 ? mRaw.source() : *this;
  }

  // While it lasts, what is read is kept as it was, less what is given
  // back: a reader that looks ahead can put back the very characters.
  struct Take {
    explicit Take(LexInput& src) noexcept : mSrc{src}, mFrom{src.mTaken.size()} { ++src.mTakes; }
    ~Take() {
      if (--mSrc.mTakes == 0) mSrc.mTaken.clear();
    }
    Take(const Take&) = delete;
    Take& operator=(const Take&) = delete;

    strv text() const noexcept { return strv(mSrc.mTaken).substr(mFrom); }
    void push_back() { mSrc.push_back_text(str(text())); }

  private:
    LexInput&   mSrc;
    s::size_t   mFrom;
  };

  // `blank_end`: once read past, the next word is an alias candidate.
  void push(str text, sptr<const vec<str>> names, bool alias = true, bool blank_end = false);
  // Puts back text the lexer read ahead; unlike an alias's text, a blank
  // at its end doesn't make the next word an alias candidate.  `names`: the
  // aliases it came from, where not all of it is still being read.
  void push_back_text(str text, sptr<const vec<str>> names = {});
  // The aliases of the text being read now; null when reading the source.
  const sptr<const vec<str>>& current_aliases() const noexcept;
  // The source text read ahead and given back but not read again, taken
  // off (alias text is dropped).
  str take_unread();
  // An alias text ending in a blank was read past since the last call.
  bool take_blank_flag() noexcept { return s::exchange(mBlankDone, false); }
  // The next word read is an alias candidate, as after such a text.
  void set_blank_flag() noexcept { mBlankDone = true; }
  // The last character read came from an alias's text, not the source.
  bool in_alias() const noexcept { return mInAlias; }
  // Such a text is being read: a word after it may be an alias candidate.
  bool blank_end_ahead() const noexcept {
    return s::any_of(mPushed.begin(), mPushed.end(), [](const Pushed& p) { return p.blank_end; });
  }

private:
  struct Pushed {
    // Source text given back, not an alias's.
    bool source() const noexcept { return not alias and not names; }

    str                  text;
    s::size_t            pos = 0;
    sptr<const vec<str>> names;
    bool                 alias = true;
    // Read past, it makes the next word an alias candidate (zsh's
    // inpoptop: the alias's own text ends in a space).
    bool                 blank_end = false;
  };
  // Where recent characters came from (input or alias text), for unget:
  // a ring of the last SIZE.  Text read ahead further than a character or
  // two (a subscript) is given back whole with push_back_text instead.
  struct RawHistory {
    static constexpr s::size_t SIZE = 2048;
    void push(bool raw) noexcept {
      bits[(head + count) % SIZE] = raw;
      if (count < SIZE) ++count;
      else head = (head + 1) % SIZE;
    }
    // The newest, taken off; true (the input) when there is none.
    bool pop() noexcept {
      if (count == 0) return true;
      --count;
      return bits[(head + count) % SIZE];
    }
    s::bitset<SIZE> bits;
    s::size_t       head = 0, count = 0;
  };

  InputSource&  mRaw;
  vec<Pushed>   mPushed;
  int           mTakes       = 0;   // the Takes there are
  int           mUnreadLines = 0;   // newlines in the source text given back
  str           mTaken;             // see Take
  RawHistory    mFromRaw;
  bool          mBlankDone = false;
  bool          mInAlias   = false;
};

// The length of NAME in a word `NAME=value` or `NAME+=value`, npos when it
// is no assignment.
s::size_t assignment_name_len(strv w, bool& append, bool wide);

struct Lexer {
  explicit Lexer(InputSource& src) : mSrc{src} {}
  ~Lexer();

  // Turns reserved word `word` off for the whole shell, as `disable -r`
  // does: zsh's init_builtins does it for `repeat` when the shell starts in
  // an emulation other than zsh.
  static void disable_reserved_word(strv word);
  static void enable_reserved_word(strv word);
  static bool reserved_word_disabled(strv word) noexcept;

  // The shell's options, read as the text is lexed and parsed (SH_GLOB,
  // CSH_JUNKIE_QUOTES, CSH_JUNKIE_LOOPS, …); without them zsh's defaults.
  void set_options(const OptionState* opts) noexcept { mOpts = opts; }
  const OptionState* options() const noexcept { return mOpts; }
  bool option(OptIndex o) const noexcept;
  // OptionState::wide_idents() of those options.
  bool wide_idents() const noexcept;

  LexToken         next_token();
  const LexToken&  peek();
  void             consume();
  // The type of the token consume() took last.
  TokType          consumed() const noexcept { return mConsumed; }
  int              line() const noexcept { return mSrc.line(); }
  // Where in the source the next character is read, less what was read
  // ahead and put back.
  s::size_t        pos() const noexcept { return mSrc.pos(); }

  void     push_state(LexFlags flags) {
    mStateStack.push_back(mFlags);
    mFlags = flags;
  }
  void     pop_state() {
    if (not mStateStack.empty()) {
      mFlags = mStateStack.back();
      mStateStack.pop_back();
    }
  }
  LexFlags state() const noexcept { return mFlags; }

  // All of the input there is has been read as tokens (the one peeked is
  // the last): the next one needs another line.
  bool at_text_end() const noexcept { return mSrc.at_text_end(); }
  bool stopped() const noexcept { return mSrc.stopped(); }

  // Puts a token back so the next peek or next_token returns it; nothing
  // may be peeked already.
  void unread(LexToken tok) { mPeeked = s::move(tok); }
  // Records each token's [begin, end) in the source into `spans`.
  void record_spans(vec<s::pair<s::size_t, s::size_t>>* spans) { mSpans = spans; }
  vec<s::pair<s::size_t, s::size_t>>* spans() const noexcept { return mSpans; }
  // Puts `text` back in front of the input, to be read as tokens again.
  void push_back_text(str text, sptr<const vec<str>> names = {}) {
    mSrc.push_back_text(s::move(text), s::move(names));
  }
  // The input is a file or standard input, read line by line: a word an
  // error ends ends with its line, not with all of the input.
  void set_by_line() noexcept { mByLine = true; }
  // Reads a peeked word that starts with `(` again under the current
  // flags: one peeked as a case pattern can be a subshell instead.
  void relex_peeked() {
    if (mPeeked and mPeeked->type == TokType::TK_WORD and not mPeeked->text.empty()
        and mPeeked->text[0] == '(') {
      mSrc.push_back_text(s::move(mPeeked->text));
      mPeeked.reset();
    }
  }

  void set_alias_expansion(bool on) noexcept { mAliasExpand = on; }
  bool alias_expansion() const noexcept { return mAliasExpand; }
  // Reads a value that is to be expanded (`${(e)v}`, a prompt's text), only so
  // that aliased_close() knows where the `$(…)`s in it end while the ValueText
  // there is lasts.
  void note_value(strv text);
  bool reads_value() const noexcept { return mValue; }
  // Whether a `#` starts no comment in a `$(…)` or an array either (of the words
  // outside them LEX_SKIPCOMMENTS says so).
  void set_no_comments(bool on) noexcept { mNoComments = on; }
  bool no_comments() const noexcept { return mNoComments; }
  // The aliases the parser expands, for the commands of a `$(…)`.
  void set_aliases(const AliasTable* aliases) noexcept { mAliases = aliases; }
  const AliasTable* aliases() const noexcept { return mAliases; }
  // It reads for a parser: peek() expands the aliases that apply to a token
  // wherever it is (zsh's exalias), global ones and any after an alias whose
  // text ends in a space.
  void set_expands(bool on) noexcept { mExpands = on; }
  // When the next token is an alias that applies (`cmdpos`: in command
  // position, so any may, and a suffix alias for a word ending in .ext), puts
  // the alias's text in its place and returns true.
  bool expand_alias(bool cmdpos);

  // How the commands of a `$(…)` parsed.
  enum class Cmdsubst : s::uint8_t { PARSED, BAD, ENDED };
  // Parses the commands of a `$(…)` read from `src` with `outer`'s
  // options and aliases (`comments`: recognizing comments) up to the `)`
  // that ends them, as zsh's skipcomm does (parse_event(OUTPAR)), with
  // `unread` what was read past the `)`; ENDED when the input ended first.
  // The parser installs it; without one the text is read as it nests.
  // For BAD, `error` is the parser's; for ENDED, its lexer's, if any.
  // `nested`: it is that of a `$(…)` inside this one.
  using CmdsubstParser = Cmdsubst (*)(const Lexer& outer, InputSource& src, bool comments,
                                      str& unread, ShellError& error, bool& nested);
  static void set_cmdsubst_parser(CmdsubstParser fn) noexcept;
  // The source text read ahead and given back but not read again, taken
  // off.
  str take_unread() { return mSrc.take_unread(); }

  // Reads `text` before the rest of the input: the expansion of alias
  // `names.back()`, with `names` the aliases being expanded, which don't
  // expand again inside it.  Nothing may be peeked.  Unless a blank
  // follows in the input, a space after the text keeps its last word apart
  // from what follows; that space, unlike one ending the text, doesn't
  // make the next word an alias candidate (zsh's checkalias and inpoptop);
  // `blank_end` (the alias's text ends in a space) does.  `keep_blank`:
  // the word expanded was a candidate for following such a text, and so
  // is the text's first word (zsh resets inalmore only for a word not
  // expanded).
  void push_alias(str text, sptr<const vec<str>> names, bool blank_end, bool keep_blank) {
    int c = mSrc.next_char();
    mSrc.unget(c);
    if (c != -1 and c != ' ' and c != '\t') mSrc.push(" ", names, false);
    mSrc.push(s::move(text), s::move(names), true, blank_end);
    if (keep_blank) mSrc.set_blank_flag();
  }

  // After a `((` token (and with nothing peeked past it): the raw text up
  // to the `))` that closes it, with nested parentheses kept.  nullopt when
  // the input ends first.
  // At the end of the input it notes zsh's error, `parse error near` the
  // text (with `for_parts`, `for ((…))`'s, its last part).
  opt<str> read_arith(bool for_parts = false);

  // Inside [[ ]], after a `=`, `==`, `!=` or `=~` token (and with nothing
  // peeked past it): the pattern or regex operand as written.  Unlike a
  // word, it keeps parentheses and `|` inside them (`(a|b)*`), and ends at
  // a blank, or at a `)` or `|` outside parentheses.  nullopt at the end of
  // the input.
  // `prefix` is what was read of it already (a `(` the lexer took as a
  // token).
  opt<str> read_cond_pattern(str prefix = {});

  // Here-documents: the parser registers each delimiter as it parses the
  // redirection; the lexer reads the bodies, in order, when it reaches the
  // end of that line, and take_heredocs() hands them over.
  void register_heredoc(str delim, bool strip_tabs, bool expand) {
    mHeredocQueue.push_back({s::move(delim), strip_tabs, expand});
    mHadHeredoc = true;
  }
  // A here-document was registered (word spans: zsh's hend doesn't
  // reduce such a line).
  bool had_heredoc() const noexcept { return mHadHeredoc; }
  vec<str> take_heredocs();

  // The input ended inside a quote, after a trailing backslash, or before
  // a here-document's delimiter line: more input would continue it.
  // (No more input ends a word whose `$(…)` doesn't parse.)
  bool incomplete() const noexcept { return mIncomplete and not mCmdsubstFailed; }
  // zsh's error for the word the input ended inside (`unmatched "`,
  // `closing brace expected`, …), with the line it ended on; none when it
  // ended in no such word (a here-document, a backslash-newline).
  const opt<ShellError>& word_error() const noexcept { return mWordError; }
  // That error is a `$(…)`'s whose commands don't parse, which ends the
  // input (zsh's skipcomm): no more input would continue it.
  bool cmdsubst_failed() const noexcept { return mCmdsubstFailed; }
  // It is in another `$(…)`: a script on standard input ends there, as
  // zsh's lexer doesn't start again after it.
  bool nested_cmdsubst_failed() const noexcept { return mNestedFailed; }
  // That error is a `$(…)`'s, whose word it names last.
  bool cmdsubst_noted() const noexcept { return mCmdsubstNoted; }
  // Notes `error`, of the `$(…)` that word `text` has at `open` (past its
  // `$(`), whose commands don't parse (`failed`, as cmdsubst_failed() says)
  // or that the input ends inside.
  void note_cmdsubst_error(const ShellError& error, strv text, s::size_t open, bool failed,
                           bool nested);
  // Inside a function definition's body zsh counts that error's line from
  // the line the body starts on (par_funcdef sets lineno to 0); -1 outside.
  int  func_line() const noexcept { return mFuncLine; }
  void set_func_line(int line) noexcept { mFuncLine = line; }
  opt<s::size_t> plain_command(strv t, s::size_t i) const;
  // Of the elements of an array, `value`, the first token that can't be
  // one, on its line of the value: a parse error.
  opt<LexToken> array_error(strv value) const;
  // Whether `tok`, read as an argument, can stand in an array.
  bool in_array(const LexToken& tok) const noexcept;
  // The text of the last token consumed ("\n" for a newline), which zsh
  // names in a parse error at the end of the input; empty before any.
  const str& last_text() const noexcept { return mLastText; }
  // How many tokens were read, but for those of aliases' texts.
  int token_count() const noexcept { return mTokCount; }

protected:
  LexToken read_token();
  LexToken read_token_raw();
  // `prefix` is word text already read (a process substitution that
  // more of the word follows); `parens` the groups open in it.
  LexToken read_word(int first_char, str prefix = {}, int parens = 0);
  LexToken read_redir(int first_char);
  opt<str> read_cond_word(str prefix);
  bool     read_array(str& text);
  LexToken read_heredoc_delimiter();
  LexToken newline_token();
  void     read_heredoc_bodies();
  bool     heredoc_unclosed(strv body);
  bool     is_keyword(strv s) const noexcept;
  // An assignment can be read where the lexer is: not as an argument, in a
  // condition or as a pattern.
  bool     assign_pos() const noexcept {
    return not (mFlags & (LEX_ARGPAREN | LEX_COND | LEX_CASEPAT)) or (mFlags & LEX_ASSIGNARG);
  }
  void     note_word_error(strv text);
  // The input ended in a word's quote, `$(`, `<(`, `${` … (`(`) or array (`=`).
  void     note_unclosed(char what) noexcept { mIncomplete = true; mUnclosed = what; }

private:
  struct HeredocSpec {
    str  delim;
    bool strip_tabs;
    bool expand;
  };

  LexInput          mSrc;
  opt<LexToken>     mPeeked;
  opt<ShellError>   mWordError;
  str               mLastText;
  // Captured as each token starts (see read_token).
  sptr<const vec<str>> mTokAliases;
  // When set, each token's [begin, end) in the source is added to it.
  vec<s::pair<s::size_t, s::size_t>>* mSpans = nullptr;
  s::size_t            mTokBegin = 0;
  const OptionState*   mOpts     = nullptr;
  const AliasTable*    mAliases  = nullptr;
  vec<LexFlags>        mStateStack;
  vec<HeredocSpec>     mHeredocQueue;
  vec<str>             mHeredocBodies;
  int                  mFuncLine = -1;
  int                  mTokCount = 0;
  LexFlags             mFlags    = LEX_NORMAL;
  TokType              mConsumed      = TokType::TK_NULL;
  bool                 mTokAfterBlank = false;
  bool                 mHadHeredoc    = false;
  bool                 mHeredocBad    = false;   // (its error is mWordError)
  bool                 mTokInAlias    = false;   // it began in alias text
  bool                 mAliasExpand   = true;
  bool                 mExpands       = false;   // see set_expands
  bool                 mArraySpans    = false;   // read_array added the word's spans
  bool                 mNoComments    = false;
  bool                 mValue         = false;   // see note_value
  bool                 mIncomplete    = false;
  char                 mUnclosed      = 0;       // a word's open quote, `(` or array (`=`)
  bool                 mByLine        = false;
  bool                 mArithEnds     = false;   // the input ends in the last `((`
  bool                 mCmdsubstFailed = false;
  bool                 mCmdsubstNoted  = false;
  bool                 mNestedFailed   = false;
  bool                 mLastInout     = false;   // the last token was the `(` of `()`
};

}  // namespace jfsh

#endif  // JFSH_LEXER_LEXER_H
