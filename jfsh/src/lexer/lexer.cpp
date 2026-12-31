// The SH_GLOB and CSH_JUNKIE_QUOTES rules of read_word are derived from
// zsh 5.9's gettokstr and dquote_parse in Src/lex.c, and the cmdstack
// entries pushed as words are read (ReadCmd) from their cmdpush calls and
// those of cmd_or_math, skipcomm and gethere's caller.  zsh's copyright
// and licence:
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

#include <jfsh/lexer/lexer.h>

#include <cctype>
#include <cstring>

#include <algorithm>
#include <utility>
#include <vector>

#include <jfsh/core/alias_table.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/stack.h>
#include <jfsh/core/utf8.h>
#include <jfsh/lexer/input.h>

namespace jfsh {

static const struct { const char* word; TokType type; } KEYWORDS[] = {
  {"if",       TokType::TK_IF},
  {"then",     TokType::TK_THEN},
  {"elif",     TokType::TK_ELIF},
  {"else",     TokType::TK_ELSE},
  {"fi",       TokType::TK_FI},
  {"for",      TokType::TK_FOR},
  {"in",       TokType::TK_IN},
  {"do",       TokType::TK_DO},
  {"done",     TokType::TK_DONE},
  {"while",    TokType::TK_WHILE},
  {"until",    TokType::TK_UNTIL},
  {"case",     TokType::TK_CASE},
  {"esac",     TokType::TK_ESAC},
  {"select",   TokType::TK_SELECT},
  {"repeat",   TokType::TK_REPEAT},
  {"foreach",  TokType::TK_FOREACH},
  {"end",      TokType::TK_END},
  {"function", TokType::TK_FUNCTION},
  {"time",     TokType::TK_TIME},
  {"coproc",   TokType::TK_COPROC},
  {"always",   TokType::TK_ALWAYS},
  {nullptr,    TokType::TK_NULL},
};

Lexer::~Lexer() = default;

// ---- Input with alias text --------------------------------------------------

int LexInput::next_char() {
  while (not mPushed.empty()) {
    auto& top = mPushed.back();
    if (top.pos < top.text.size()) {
      mInAlias = top.alias or top.names;
      mFromRaw.push(false);
      char c = top.text[top.pos++];
      if (c == '\n' and top.source()) --mUnreadLines;
      if (mTakes) mTaken += c;
      return static_cast<unsigned char>(c);
    }
    if (top.blank_end) mBlankDone = true;
    mPushed.pop_back();
  }
  mInAlias = false;
  mFromRaw.push(true);
  if (mTakes == 0) return mRaw.next_char();
  int c = mRaw.next_char();
  if (c != -1) mTaken += static_cast<char>(c);
  return c;
}

void LexInput::unget(int c) {
  bool raw = mFromRaw.pop();
  if (c == -1) return;
  if (mTakes and not mTaken.empty()) mTaken.pop_back();
  if (not raw and not mPushed.empty() and mPushed.back().pos > 0) {
    --mPushed.back().pos;
    if (c == '\n' and mPushed.back().source()) ++mUnreadLines;
    return;
  }
  if (not raw) {   // its text was dropped already: push the character back
    mPushed.push_back({str(1, static_cast<char>(c)), 0, current_aliases()});
    if (c == '\n' and mPushed.back().source()) ++mUnreadLines;
    return;
  }
  mRaw.unget(c);
}

s::size_t LexInput::pos() const noexcept {
  // (Only source text read ahead counts: an alias's text has no place in
  // the source.)
  s::size_t unread = 0;
  for (const auto& p : mPushed)
    if (p.source()) unread += p.text.size() - p.pos;
  s::size_t raw = mRaw.pos();
  return raw >= unread ? raw - unread : 0;
}

void LexInput::push(str text, sptr<const vec<str>> names, bool alias, bool blank_end) {
  mPushed.push_back({s::move(text), 0, s::move(names), alias, blank_end});
}

void LexInput::push_back_text(str text, sptr<const vec<str>> names) {
  if (text.empty()) return;
  if (mTakes) mTaken.resize(mTaken.size() - s::min(text.size(), mTaken.size()));
  if (not names) names = current_aliases();
  if (not names) mUnreadLines += static_cast<int>(s::count(text.begin(), text.end(), '\n'));
  mPushed.push_back({s::move(text), 0, s::move(names), false});
}

const sptr<const vec<str>>& LexInput::current_aliases() const noexcept {
  static const sptr<const vec<str>> none;
  return mPushed.empty() ? none : mPushed.back().names;
}

str LexInput::take_unread() {
  str text;
  for (auto it = mPushed.rbegin(); it != mPushed.rend(); ++it)
    if (it->source()) text.append(it->text, it->pos);
  mPushed.clear();
  mUnreadLines = 0;
  return text;
}

// Characters that end an unquoted word.
static bool is_word_break(int c) noexcept {
  return c == ' ' or c == '\t' or c == '\n' or c == ';' or c == '&'
      or c == '|' or c == '(' or c == ')' or c == '<' or c == '>';
}

static bool slurp_nested(LexInput& src, str& text, char open,
                         char close, bool comments = false, bool dq = false,
                         bool rc = false);

// Whether the next character is `c`; nothing is consumed.
static bool next_is(InputSource& src, int c) {
  int n = src.next_char();
  src.unget(n);
  return n == c;
}

// `<(` or `>(` comes next: a process substitution.
static bool procsubst_follows(InputSource& src) {
  int n = src.next_char();
  if (n != '<' and n != '>') {
    src.unget(n);
    return false;
  }
  int m = src.next_char();
  src.unget(m);
  src.unget(n);
  return m == '(';
}

// A `(` that starts a group comes next: `(` not followed by `)`, which
// would make zsh's INOUTPAR.  (`}(x)` is one word in zsh; `}()` is `}`.)
static bool group_follows(InputSource& src) {
  int n = src.next_char();
  if (n != '(') {
    src.unget(n);
    return false;
  }
  int m = src.next_char();
  src.unget(m);
  src.unget(n);
  return m != ')';
}

// After the `'` that closes a '…' (already in `text`): with `rc`
// (RC_QUOTES, zsh's gettokstr) a `'` right after it is one inside the
// string, kept as `'\''` so that the word expands as written.  True when
// it was, and the string goes on.
static bool rc_quote(InputSource& src, str& text, bool rc) {
  if (not rc or not next_is(src, '\'')) return false;
  (void)src.next_char();
  text += "\\''";
  return true;
}

// Appends a backquoted command substitution up to and including its closing
// backquote.  A backslash keeps the next character.
// False when the input ends first.  With `csh_quotes` (CSH_JUNKIE_QUOTES)
// a newline ends it too, unmatched (false; the newline is left), unless
// escaped, when it stays without its backslash.
static bool slurp_backquote(InputSource& src, str& text, bool csh_quotes = false) {
  ReadCmd cs{CS_BQUOTE};
  for (int c; (c = src.next_char()) != -1;) {
    if (c == '\n' and csh_quotes) {
      src.unget(c);
      return false;
    }
    text += static_cast<char>(c);
    if (c == '`') return true;
    if (c == '\\') {
      int n = src.next_char();
      if (n == -1) return false;
      if (n == '\n' and csh_quotes) text.pop_back();
      text += static_cast<char>(n);
    }
  }
  return false;
}

// After an unquoted `$` or `$(`: a backslash-newline there is dropped,
// as zsh's gettokstr and cmd_or_math_sub read it (`$\<newline>(cmd)`);
// true when there was one.  Anything else is given back.
static bool drop_continuation(LexInput& src) {
  int c = src.next_char();
  if (c != '\\') {
    src.unget(c);
    return false;
  }
  int n = src.next_char();
  if (n == '\n') return true;
  str back(1, '\\');
  if (n != -1) back += static_cast<char>(n);
  src.push_back_text(s::move(back));
  return false;
}

namespace {

Lexer::CmdsubstParser CmdsubstParserHook = nullptr;

// The lexer reading a token now: a `$(…)` in it is parsed with its
// options and aliases.
thread_local Lexer* CurrentLexer = nullptr;

// A `$(…)` is being read into a word: one nested in it is in that text
// already, and is read without recording it again.
thread_local bool CmdsubstRecording = false;

// Makes a lexer the current one while it reads.
struct ActiveLexer {
  explicit ActiveLexer(Lexer* lex) : saved{s::exchange(CurrentLexer, lex)} {}
  ~ActiveLexer() { CurrentLexer = saved; }
  ActiveLexer(const ActiveLexer&) = delete;
  ActiveLexer& operator=(const ActiveLexer&) = delete;

  Lexer* saved;
};

// The source of a `$(…)`'s own lexer: what it reads is added to the word.
struct RecordingInput : InputSource {
  RecordingInput(InputSource& src, str& text) : mSrc{src}, mText{text} {}

  int next_char() override {
    int c = mSrc.next_char();
    if (c != -1) mText += static_cast<char>(c);
    return c;
  }
  void unget(int c) override {
    if (c != -1) mText.pop_back();
    mSrc.unget(c);
  }
  int       line() const noexcept override { return mSrc.line(); }
  s::size_t pos() const noexcept override { return mSrc.pos(); }
  bool      asks_more() const noexcept override { return mSrc.asks_more(); }
  bool      at_text_end() const noexcept override { return mSrc.at_text_end(); }
  bool      stopped() const noexcept override { return mSrc.stopped(); }
  void      stop() noexcept override { mSrc.stop(); }

private:
  InputSource& mSrc;
  str&         mText;
};

}  // namespace

void Lexer::set_cmdsubst_parser(CmdsubstParser fn) noexcept { CmdsubstParserHook = fn; }

// The texts aliased_close() knows, each from after the `$(` to the `)`.
static vec<str>& aliased_cmdsubsts() {
  static vec<str> texts;
  return texts;
}

// Those of values, while a ValueText lasts.
static vec<str>& value_cmdsubsts() {
  static vec<str> texts;
  return texts;
}

ValueText::ValueText() noexcept
  : mNoted{value_cmdsubsts().size()}, mUncommented{s::exchange(WordsUncommented, false)},
    mBraces{s::exchange(OperandBraces, s::max(OperandBraces, BraceText::IN_VALUE))} {}

ValueText::~ValueText() {
  value_cmdsubsts().resize(mNoted);
  WordsUncommented = mUncommented;
  OperandBraces = mBraces;
}

static s::size_t close_in(const vec<str>& texts, strv text) noexcept {
  for (const auto& t : texts)
    if (text.starts_with(t)) return t.size() - 1;
  return strv::npos;
}

s::size_t aliased_close(strv text) noexcept {
  s::size_t close = close_in(aliased_cmdsubsts(), text);
  return close == strv::npos ? close_in(value_cmdsubsts(), text) : close;
}

// Keeps `body`, a `$(…)`'s text past the `$(` whose commands have aliases,
// if without them it ends elsewhere or doesn't parse.
static void note_aliased(strv body, const Lexer& outer) {
  auto& texts = outer.reads_value() ? value_cmdsubsts() : aliased_cmdsubsts();
  if (close_in(texts, body) == body.size() - 1) return;
  LexSuspend suspended;
  CmdsubstRecording = true;   // (put back by it)
  StringInputSource in{str(body)};
  Lexer plain{in};
  plain.set_options(outer.options());
  plain.set_no_comments(outer.no_comments());
  str unread;
  ShellError error;
  bool nested = false;
  if (CmdsubstParserHook(plain, in, not outer.no_comments(), unread, error, nested)
        != Lexer::Cmdsubst::PARSED
      or in.pos() - unread.size() != body.size())
    texts.emplace_back(body);
}

// The same `$(…)` in a word read again: its text and `)`, appended, or
// nothing read.
static bool read_aliased(LexInput& src, str& text) {
  s::size_t longest = 0;
  for (const auto* texts : {&aliased_cmdsubsts(), &value_cmdsubsts()})
    for (const auto& t : *texts) longest = s::max(longest, t.size());
  str ahead;
  for (int c; ahead.size() < longest and (c = src.next_char()) != -1;)
    ahead += static_cast<char>(c);
  s::size_t close = aliased_close(ahead);
  s::size_t used = close == strv::npos ? 0 : close + 1;
  text.append(ahead, 0, used);
  src.push_back_text(ahead.substr(used));
  return used > 0;
}

// After `$(` (in `text`, the word so far): its commands and the `)`,
// appended.  False when the input ends first.  zsh parses the commands
// (skipcomm), so a case pattern's `)`, a comment's or a here-document's
// doesn't end them, nor does an alias's text; the text is kept as written.
// Commands that don't parse take the rest of the input into the word, as
// zsh's do, and are the line's parse error (not in (z)'s words); so is
// input that ends inside them, where no more can come.
// Only the outermost `$(…)` records its text: in one nested in it (whose
// word is parsed, never kept) it stands as `()`, so that each character is
// added to one string however deep the nesting.
static bool read_cmdsubst(LexInput& src, str& text, bool comments) {
  ReadCmd cs{CS_CMDSUBST};
  if (CurrentLexer and CurrentLexer->no_comments()) comments = false;
  if (not CmdsubstParserHook or not CurrentLexer or stack_low())
    return slurp_nested(src, text, '(', ')', comments);
  s::size_t start = text.size();
  str unread;
  ShellError error;
  bool nested = false;
  Lexer& lex = *CurrentLexer;
  if ((lex.state() & LEX_STORED) and read_aliased(src, text)) return true;
  auto r = Lexer::Cmdsubst::PARSED;
  if (CmdsubstRecording) {
    r = CmdsubstParserHook(lex, src.source(), comments, unread, error, nested);
    if (r == Lexer::Cmdsubst::PARSED) text += ')';
  } else {
    struct Recording {
      ~Recording() { CmdsubstRecording = false; }
    } recording;
    CmdsubstRecording = true;
    RecordingInput rec{src.source(), text};
    s::uint64_t aliases = AliasesExpanded;
    r = CmdsubstParserHook(lex, rec, comments, unread, error, nested);
    text.resize(text.size() - s::min(unread.size(), text.size() - start));
    if (AliasesExpanded != aliases and r == Lexer::Cmdsubst::PARSED)
      note_aliased(strv(text).substr(start), lex);
  }
  src.push_back_text(s::move(unread));
  if (r == Lexer::Cmdsubst::BAD) {
    // (Read line by line, that is the rest of the line.)
    src.stop();
    bool keep = not CmdsubstRecording;
    for (int c; (c = src.next_char()) != -1;)
      if (keep) text += static_cast<char>(c);
  }
  if (r != Lexer::Cmdsubst::PARSED and not (lex.state() & LEX_ACTIVE))
    lex.note_cmdsubst_error(error, text, start, r == Lexer::Cmdsubst::BAD, nested);
  return r != Lexer::Cmdsubst::ENDED;
}

static bool slurp_dquote(LexInput& src, str& text, bool pairs = false);
static bool read_numeric_range(InputSource& src, str& text);
static bool slurp_nested_at(LexInput& src, str& text, char open, char close,
                            bool comments, bool dq, bool rc, int depth = 1,
                            bool array = false);
static bool read_dollar_paren(LexInput& src, str& text, bool comments);

// zsh's dquote_parse for arithmetic (`endchar` `)` after `$((`, `]` after
// `$[`): appends what it reads up to the `endchar` that ends it, outside
// parentheses, brackets, `${…}` and backquotes, which it appends too.  A
// quote is a character (but a `"` in `${…}`), and so is a `)` or `]` with
// none open, which makes it no arithmetic: 1 then, -1 when the input ends
// first, else 0.
// `spans` gets where each `$(…)` and `$[…]` nested in it is in what was read
// (its LexInput::Take's text).  With `for_parts`, `for ((…))`'s, brackets pair
// in the `"…"` in a `${…}` too.
using TextSpans = vec<s::pair<s::size_t, s::size_t>>;
struct SpansRead {
  const LexInput::Take& take;
  TextSpans             spans;
};

static int read_math(LexInput& src, str& text, char endchar, SpansRead* spans = nullptr,
                     bool for_parts = false) {
  int pct = 0, brct = 0, bct = 0;
  bool tick = false;
  ReadCmd braces;   // each `${` open (zsh's CS_BRACEPAR)
  ReadCmd quote;    // a backquote open
  for (;;) {
    int c = src.next_char();
    if (c == -1) return -1;
    text += static_cast<char>(c);
    if (c == endchar and bct == 0 and pct == 0 and brct == 0 and not tick) return 0;
    switch (c) {
      case '\\': {
        // A backslash-newline goes; a backslash keeps `$`, `\`, `endchar`,
        // `` ` `` (`}` in `${…}`, and a bracket in `$[…]`); any other
        // character after it is read as it would be without it.
        int n = src.next_char();
        if (n == -1) return -1;
        if (n == '\n') {
          text.pop_back();
        } else if (n == '$' or n == '\\' or n == endchar or n == '`'
                   or (n == '}' and not tick and bct > 0)
                   or (endchar == ']' and strv("[](){}").find(static_cast<char>(n))
                                              != strv::npos)) {
          text += static_cast<char>(n);
        } else {
          src.unget(n);
        }
        break;
      }
      case '$': {
        if (tick) break;
        int n = src.next_char();
        s::size_t from = spans ? spans->take.text().size() - 2 : 0;
        if (n == '(') {
          text += '(';
          if (not read_dollar_paren(src, text, true)) return -1;
          if (spans) spans->spans.emplace_back(from, spans->take.text().size());
        } else if (n == '[') {
          text += '[';
          ReadCmd sub{CS_MATHSUBST};
          // (Nested too deeply for the stack, the brackets are counted.)
          if (stack_low()) {
            if (not slurp_nested_at(src, text, '[', ']', false, false, false)) return -1;
          } else if (int r = read_math(src, text, ']', spans); r != 0) {
            return r;
          }
          if (spans) spans->spans.emplace_back(from, spans->take.text().size());
        } else if (n == '{') {
          text += '{';
          ++bct;
          braces.push(CS_BRACEPAR);
        } else if (n == '$') {
          text += '$';
        } else {
          src.unget(n);
        }
        break;
      }
      case '}':
        if (not tick and bct > 0) {
          --bct;
          braces.pop();
        }
        break;
      case '`':
        tick = not tick;
        if (tick) quote.push(CS_BQUOTE);
        else      quote.pop();
        break;
      case '(':
        if (bct == 0) ++pct;
        break;
      case ')':
        if (bct == 0 and pct-- == 0) return 1;
        break;
      case '[':
        if (bct == 0) ++brct;
        break;
      case ']':
        if (bct == 0 and brct-- == 0) return 1;
        break;
      case '"':
        if (not tick and bct > 0 and not slurp_dquote(src, text, for_parts)) return -1;
        break;
      default:
        break;
    }
  }
}

// Reading ahead to see whether a `$((` is arithmetic (MathReadAhead): one
// nested in it that is commands is read on to its end counting
// parentheses, from where what it read stands as commands (shell_state:
// quotes and all), and where its text starts in the input (LexInput::pos)
// is kept in MathCommands while the outermost one is read, so that when
// that text is read again, parsed, it is taken as commands at once,
// nothing given back to the input: each level is read a few times, not
// once for each level around it.  One whose text a comment or a
// here-document may hide a `)` in is parsed (zsh's skipcomm) instead.
static thread_local bool MathReadAhead = false;

namespace {
struct MathCommands {
  s::size_t        floor = 0;   // where the outermost one's text starts
  uset<s::size_t>  at;
};
}  // namespace
static thread_local MathCommands* MathCommandsSeen = nullptr;

LexSuspend::LexSuspend() noexcept
  : mCmdStack{s::exchange(ReadCmdStack, nullptr)}, mLexer{s::exchange(CurrentLexer, nullptr)},
    mMathCommands{s::exchange(MathCommandsSeen, nullptr)},
    mRecording{s::exchange(CmdsubstRecording, false)},
    mReadAhead{s::exchange(MathReadAhead, false)} {}

LexSuspend::~LexSuspend() {
  ReadCmdStack      = mCmdStack;
  CurrentLexer      = mLexer;
  MathCommandsSeen  = static_cast<MathCommands*>(mMathCommands);
  CmdsubstRecording = mRecording;
  MathReadAhead     = mReadAhead;
}

// How the text a `$((` read ahead (from its `(`) stands when it is read
// as commands, as slurp_nested_at reads them: the parentheses open (the
// `$(`'s own counted), the quote it ends inside (`'`, `"`, `` ` ``, `$`
// for `$'…'`, `#` for a comment), where it closes when it does (npos if
// not), and whether a comment, a here-document's `<<` or a `case` came
// first; the
// `$(…)` and `$[…]` in `spans` are skipped whole.
namespace {
struct ShellState {
  s::size_t closed = strv::npos;
  int       depth  = 1;
  char      quote  = 0;
  bool      hidden = false;   // a comment, `<<` or `case` before it closes
};
}  // namespace

// Whether the word `case` is at t[i], in front of its subject: its arms'
// `)`s close nothing.
static bool case_word(strv t, s::size_t i) {
  return t.substr(i).starts_with("case") and i + 4 < t.size()
     and strv(" \t\n\\").find(t[i + 4]) != strv::npos
     and (i == 0 or strv(" \t\n;&|({`").find(t[i - 1]) != strv::npos);
}

static ShellState shell_state(strv t, const TextSpans& spans) {
  ShellState st;
  s::size_t next_span = 0;
  for (s::size_t i = 0; i < t.size(); ++i) {
    while (next_span < spans.size() and spans[next_span].first < i) ++next_span;
    if (next_span < spans.size() and spans[next_span].first == i and st.quote != '\''
        and st.quote != '$' and st.quote != '#') {
      i = spans[next_span++].second - 1;
      continue;
    }
    char c = t[i];
    switch (st.quote) {
      case '\'':
        if (c == '\'') st.quote = 0;
        continue;
      case '$': case '"': case '`':
        if (c == '\\') ++i;
        else if (c == (st.quote == '$' ? '\'' : st.quote)) st.quote = 0;
        continue;
      case '#':
        if (c == '\n') st.quote = 0;
        continue;
      default:
        break;
    }
    if (c == '\\') {
      ++i;
    } else if (c == '\'' or c == '"' or c == '`') {
      st.quote = c;
    } else if (c == '$' and i + 1 < t.size() and t[i + 1] == '\'') {
      st.quote = '$';
      ++i;
    } else if (c == '#' and i > 0 and strv(" \t\n;&|").find(t[i - 1]) != strv::npos) {
      // (A word starts after a blank or a separator: `cmd;#)`.)
      st.quote  = '#';
      st.hidden = true;
    } else if (c == '<' and i + 1 < t.size() and t[i + 1] == '<') {
      st.hidden = true;
      ++i;
    } else if (c == 'c' and case_word(t, i)) {
      st.hidden = true;
    } else if (c == '(') {
      ++st.depth;
    } else if (c == ')' and --st.depth == 0) {
      st.closed = i;
      return st;
    }
  }
  return st;
}

// Reads on to the end of the quote shell_state found open; false when the
// input ends first.
static bool finish_quote(LexInput& src, str& text, char quote) {
  if (quote == '"') return slurp_dquote(src, text);
  if (quote == '`') return slurp_backquote(src, text);
  if (quote == 0) return true;
  for (int c; (c = src.next_char()) != -1;) {
    text += static_cast<char>(c);
    if (quote == '\'' and c == '\'') return true;
    if (quote == '$' and c == '\'') return true;
    if (quote == '$' and c == '\\') {
      int e = src.next_char();
      if (e == -1) return false;
      text += static_cast<char>(e);
    }
  }
  return false;
}

// Whether commands text read on after `before` (counted, not parsed) may
// hide a `)` from the count: a comment (a `#` starting a word), a
// here-document or a `case`.  (Quotes aren't looked at: such text is only
// parsed.)
static bool may_hide_paren(char before, strv t) {
  for (s::size_t i = 0; i < t.size(); ++i) {
    char prev = i > 0 ? t[i - 1] : before;
    if (t[i] == '#' and strv(" \t\n;&|").find(prev) != strv::npos) return true;
    if (t[i] == '<' and prev == '<') return true;
    if (t[i] == 'c' and case_word(t, i)) return true;
  }
  return false;
}

// The text of a `$((` read ahead that is commands and doesn't close in
// `ahead`: counted on (the quote shell_state found open finished first)
// and appended to `ahead`.  Whether the input ended first, or nothing when
// the text read on may hide a `)` (it must be parsed then).  Not inlined:
// read_dollar_paren's frame is in the recursion of nested `$((`.
[[gnu::noinline]] static opt<bool> count_on(LexInput& src, str& ahead, const ShellState& st) {
  ReadCmd cmd{CS_CMDSUBST};
  char before = ahead.back();
  s::size_t from = ahead.size();
  bool ended = not (finish_quote(src, ahead, st.quote)
                    and slurp_nested_at(src, ahead, '(', ')', false, false, false, st.depth));
  if (not ended and may_hide_paren(before, strv(ahead).substr(from))) return s::nullopt;
  return ended;
}

// After `$(` (in `text`): a `$((` is arithmetic when, read as zsh's
// cmd_or_math reads it, a `)` that ends its text is followed by another;
// otherwise it is a command substitution whose commands start with `(`
// (`$((echo a) | cat)`, `$((case a in a) echo;; esac))`).  Appends the
// arithmetic or the commands, and their `)`; false when the input ends
// first.
static bool read_dollar_paren(LexInput& src, str& text, bool comments) {
  if (not next_is(src, '(')) return read_cmdsubst(src, text, comments);
  // (Nested too deeply for the stack, the parentheses are counted, as for
  // all of them before.)
  if (stack_low()) return slurp_nested_at(src, text, '(', ')', false, false, false);
  // (Where its text starts, the `(` not read yet; text from an alias's
  // has no place of its own in the input.)
  s::size_t at = src.pos();
  MathCommands outermost;
  bool first = not MathCommandsSeen;
  if (first) {
    outermost.floor = at;
    MathCommandsSeen = &outermost;
  }
  struct Seen {
    bool first;
    ~Seen() { if (first) MathCommandsSeen = nullptr; }
  } seen{first};
  bool known = not src.in_alias() and at > MathCommandsSeen->floor;
  if (known and MathCommandsSeen->at.contains(at)) {
    // (Read again, so that nothing is given back to the input: each level
    // would read through the one around it.)
    if (MathReadAhead) return slurp_nested_at(src, text, '(', ')', true, false, false);
    return read_cmdsubst(src, text, comments);
  }
  // (What it read goes back, or into the commands, as it was: read_math's
  // text has no backslash-newlines.)
  LexInput::Take take{src};
  str ahead(1, static_cast<char>(src.next_char()));
  {
    int r;
    SpansRead spans{take, {}};
    {
      ReadCmd math{CS_MATHSUBST};   // (zsh's cmd_or_math)
      struct Ahead {
        bool saved = s::exchange(MathReadAhead, true);
        ~Ahead() { MathReadAhead = saved; }
      } ahead_scope;
      r = read_math(src, ahead, ')', ahead_scope.saved ? &spans : nullptr);
    }
    if (r < 0) {
      text += ahead;
      return false;
    }
    if (r == 0) {
      int c = src.next_char();
      if (c == ')') {
        text += ahead;
        text += ')';
        return true;
      }
      src.unget(c);
    }
    if (not MathReadAhead) {
      if (known) MathCommandsSeen->at.insert(at);
    } else if (ShellState st = shell_state(take.text(), spans.spans); not st.hidden) {
      ahead = take.text();
      // Read ahead: it ends where the text read closes, read as commands
      // (quotes and all), else counted on from where it stands; its nested
      // substitutions are not read again.
      if (st.closed != strv::npos) {
        if (known) MathCommandsSeen->at.insert(at);
        src.push_back_text(ahead.substr(st.closed + 1));
        text.append(ahead, 0, st.closed + 1);
        return true;
      }
      if (auto ended = count_on(src, ahead, st)) {
        if (known) MathCommandsSeen->at.insert(at);
        text += ahead;
        return not *ended;
      }
    }
  }
  take.push_back();
  return read_cmdsubst(src, text, comments);
}

// The bracket that closes `$(`, `${` or `$[`.
static char close_of(int open) {
  return open == '(' ? ')' : open == '{' ? '}' : ']';
}

// What zsh's cmdstack says while the text after `$(`, `${` or `$[` is read.
static CmdState subst_state(int open) {
  return open == '(' ? CS_CMDSUBST : open == '{' ? CS_BRACEPAR : CS_MATHSUBST;
}

// Appends a double-quoted string up to and including its closing quote.
// Substitutions inside it are slurped whole so a `"` in `$(…)` doesn't end it.
// False when the input ends first or nesting runs the stack low.
// With `pairs` one that has a bracket without its pair is an error; read line
// by line, it ends with its line then.
static bool slurp_dquote(LexInput& src, str& text, bool pairs) {
  ReadCmd cs{CS_DQUOTE};
  int parens = 0, brackets = 0;
  for (int c; (c = src.next_char()) != -1;) {
    text += static_cast<char>(c);
    if (c == '"') return true;
    if (pairs) {
      if (c == '(' or c == ')') parens += c == '(' ? 1 : -1;
      if (c == '[' or c == ']') brackets += c == '[' ? 1 : -1;
      if (c == '\n' and (parens < 0 or brackets < 0) and src.asks_more()) {
        src.stop();
        return false;
      }
    }
    if (c == '\\') {
      int n = src.next_char();
      if (n == -1) return false;
      text += static_cast<char>(n);
    } else if (c == '`') {
      slurp_backquote(src, text);
    } else if (c == '$') {
      int n = src.next_char();
      if (n == '(') {
        text += '(';
        if (not read_dollar_paren(src, text, true)) return false;
      } else if (n == '{' or n == '[') {
        text += static_cast<char>(n);
        ReadCmd sub{subst_state(n)};
        if (not slurp_nested(src, text, static_cast<char>(n), close_of(n), false, n == '{'))
          return false;
      } else if (n == '$') {   // (`$$(` opens nothing)
        text += '$';
      } else {
        src.unget(n);
      }
    }
  }
  return false;
}

// Appends text up to and including the `close` that balances an `open` the
// caller has already consumed.  Quotes, backslashes, backquotes and nested
// `$(…)`/`${…}`/`$[…]` are tracked so their contents can't close it early.
// False when the input ends first, or when nesting runs the stack low.
// With `comments` (the elements of `name=(…)`, the commands of `$(…)`), a
// comment inside is dropped: its quotes and braces don't count.
// With `dq` (a ${…} in double quotes) a `{` inside doesn't pair with a
// `}` and a `'` is an ordinary character, as in zsh: "${x:-a{b\}c}".
// With `rc` (RC_QUOTES) `''` in '…' is kept as `'\''` (rc_quote), but not
// inside a `$(…)`, whose commands are parsed again under the option.
// With `array` (the elements of `name=(…)`) a `;`, `&`, `<` or `>` ends the
// word it is in, and so the groups open in it, as in Lexer::read_word.
static bool slurp_nested(LexInput& src, str& text, char open,
                         char close, bool comments, bool dq, bool rc) {
  // Nesting that would run the stack out ends the word, unclosed.
  if (stack_low()) return false;
  return slurp_nested_at(src, text, open, close, comments, dq, rc);
}

static bool slurp_nested_at(LexInput& src, str& text, char open,
                            char close, bool comments, bool dq, bool rc, int depth,
                            bool array) {
  ReadCmd braces;   // a `{` in `${…}` (zsh's CS_BRACE)
  // (Under IGNORE_BRACES it is text out of quotes too.)
  const bool pairs = open != '{'
                  or not (dq or (CurrentLexer and CurrentLexer->option(OPT_IGNOREBRACES)));
  // Read line by line, an array goes no further than the line with an error:
  // it is looked for at a newline, and before a quote or substitution that
  // may go on over lines.  (Up to `checked`, where a word starts, there is
  // none; a word is looked at again only where it opens another group.)
  s::size_t checked  = array and src.asks_more() ? text.size() : str::npos;
  s::size_t word     = checked;   // the last word's start, outside groups
  int       deepest  = 0;         // of the groups open at the last check
  bool      suspect  = false;     // a character of an error's since then
  auto look = [&] {
    suspect = false;
    deepest = depth;
    if (not CurrentLexer or not CurrentLexer->array_error(strv(text).substr(checked))) {
      checked = word;
      return;
    }
    src.stop();
    checked = str::npos;
  };
  for (int c; (c = src.next_char()) != -1;) {
    if (c == '#' and comments and not text.empty() and not (array and depth > 1)
        and (text.back() == ' ' or text.back() == '\t' or text.back() == '\n'
             or (array and text.back() == ';'))) {
      while ((c = src.next_char()) != -1 and c != '\n') {}
      if (c == -1) return false;
    }
    if (array and (c == ';' or c == '&' or c == '<' or c == '>')) {
      suspect = checked != str::npos;
      if (c == '<' and read_numeric_range(src, text)) continue;
      text += static_cast<char>(c);
      if ((c == '<' or c == '>') and next_is(src, '(')) {
        text += static_cast<char>(src.next_char());
        if (not read_cmdsubst(src, text, true)) return false;
      } else {
        depth = 1;
      }
      continue;
    }
    // (A word's `=(cmd)`.)
    if (array and c == '(' and depth == 1 and text.ends_with('=')
        and strv(" \t\n;(").find(text[text.size() - 2]) != strv::npos) {
      text += '(';
      if (not read_cmdsubst(src, text, true)) return false;
      continue;
    }
    text += static_cast<char>(c);
    if (checked != str::npos) {
      bool blank = depth == 1 and (c == ' ' or c == '\t' or c == '\n');
      if (blank) {
        word    = text.size();
        deepest = 0;
      }
      if (c == '|' or c == '}') suspect = true;
      else if ((depth == 1 or depth > deepest)
               and (c == '\n' or (suspect and strv("'\"`$").find(static_cast<char>(c))
                                              != strv::npos))) look();
    }
    if (c == '\\') {
      int n = src.next_char();
      if (n == -1) return false;
      text += static_cast<char>(n);
      // (The line's end too; in a word that goes on, only for a suspect.)
      if (n == '\n' and checked != str::npos and (depth == 1 or depth > deepest)
          and (suspect or word == text.size() - 2)) look();
    } else if (c == '\'' and not dq) {
      ReadCmd quote{CS_QUOTE};
      for (int q; (q = src.next_char()) != -1;) {
        text += static_cast<char>(q);
        if (q == '\'' and not rc_quote(src, text, rc)) break;
      }
    } else if (c == '"') {
      if (not slurp_dquote(src, text)) return false;
    } else if (c == '`') {
      slurp_backquote(src, text);
    } else if (c == '$') {
      int n = src.next_char();
      // (A `$((` is counted where the stack runs low, and reading ahead.)
      if (n == '(' and not (open == '(' and (stack_low() or MathReadAhead)
                            and next_is(src, '('))) {
        text += '(';
        if (not read_dollar_paren(src, text, true)) return false;
      } else if ((n == '(' or n == '{' or n == '[') and (n != open or dq)) {
        text += static_cast<char>(n);
        ReadCmd sub{subst_state(n)};
        if (not slurp_nested(src, text, static_cast<char>(n), close_of(n), false,
                             dq and n == '{', rc and n != '('))
          return false;
      } else if (n == '{' and open == '{' and not dq) {
        // A `${` in `${…}`, counted as the brace it opens is.
        text += '{';
        ++depth;
        braces.push(CS_BRACEPAR);
      } else if (n == '$' and dq) {   // (`$$(` opens nothing)
        text += '$';
      } else if (n == '\'' and not dq) {
        // $'…', where `\'` doesn't end it.
        text += '\'';
        ReadCmd quote{CS_QUOTE};
        for (int q; (q = src.next_char()) != -1;) {
          text += static_cast<char>(q);
          if (q == '\'') break;
          if (q == '\\') {
            int e = src.next_char();
            if (e == -1) break;
            text += static_cast<char>(e);
          }
        }
      } else {
        src.unget(n);
      }
    } else if (c == open and pairs) {
      ++depth;
      if (open == '{') braces.push(CS_BRACE);
    } else if (c == close) {
      if (--depth == 0) return true;
      if (open == '{') braces.pop();
    }
  }
  return false;
}

// After a `<` inside a word: reads the rest of a zsh numeric glob `<lo-hi>`
// (either bound optional) into `text`.  On anything else nothing is
// consumed and false is returned.
static bool read_numeric_range(InputSource& src, str& text) {
  str seen;
  bool dash = false;
  for (;;) {
    int c = src.next_char();
    if (c != -1) seen += static_cast<char>(c);
    if (c != -1 and s::isdigit(c)) continue;
    if (c == '-' and not dash) { dash = true; continue; }
    if (c == '>' and dash) {
      text += '<';
      text += seen;
      return true;
    }
    if (c == -1) src.unget(-1);
    for (auto it = seen.rbegin(); it != seen.rend(); ++it)
      src.unget(static_cast<unsigned char>(*it));
    return false;
  }
}

// Whether a `<n-m>` comes next.
static bool numeric_range_follows(InputSource& src) {
  str range;
  if (not next_is(src, '<')) return false;
  (void)src.next_char();
  bool found = read_numeric_range(src, range);
  for (; not range.empty(); range.pop_back()) src.unget(static_cast<unsigned char>(range.back()));
  if (not found) src.unget('<');
  return found;
}

// After `name` and a `[` just read: the rest of a subscript up to its `]`,
// when `=` or `+=` follows it, appended to `text` with the brackets.
// Otherwise everything read is given back and nothing is appended.  As
// zsh's lexer counts them (bct, pct): inside parentheses (or `${…}`,
// quotes, `$(…)`) a blank or `|` belongs to the subscript, outside them it
// ends the word, so it is no assignment (`h[a b]=1` is a bad pattern,
// `h[(a b)]=1` sets the key); `;`, `&`, `>` and `<` end it anywhere.
// `open` gets the parentheses still open in it (`h[(]=x y)`): the value
// goes on through them, as in any word of zsh's gettokstr, but for an
// array's (`h[(]=(1 2)`), a token of its own.
static bool read_assign_subscript(LexInput& src, str& text, int& open, bool sh_glob) {
  str seen = "[";
  int depth = 1, parens = 0, braces = 0;
  char quote = 0;
  int c = 0;
  while (depth > 0 and (c = src.next_char()) != -1) {
    if (quote) {
      seen += static_cast<char>(c);
      if (c == quote) quote = 0;
      else if (c == '\\' and quote == '"') {
        int e = src.next_char();
        if (e == -1) { c = -1; break; }
        seen += static_cast<char>(e);
      }
      continue;
    }
    // `;`, `&`, `>` and a `<` that starts no <n-m> range end the word even
    // inside parentheses (zsh's lexer then reports the `)`); blanks, `|`
    // and `)` only outside them.
    // A `(` does under SH_GLOB.
    if (braces == 0 and (c == ';' or c == '&' or c == '>' or c == '\n')) break;
    if (braces == 0 and c == '(' and sh_glob) break;
    if (braces == 0 and c == '<') {
      int d = src.next_char();
      src.unget(d);
      if (not ((d >= '0' and d <= '9') or d == '-' or d == '>')) break;
    }
    if (parens == 0 and braces == 0 and (c == ' ' or c == '\t' or c == '|' or c == ')')) break;
    seen += static_cast<char>(c);
    // `$(…)`: the whole command substitution, as the word lexer takes it
    // (`$(case a in a) …;; esac)`).
    if (c == '$') {
      int d = src.next_char();
      if (d == '(') {
        seen += '(';
        // (Read after the word so far, which an error names.)
        str word = text + seen;
        bool ok = read_dollar_paren(src, word, true);
        seen = word.substr(text.size());
        if (not ok) { c = -1; break; }
        continue;
      }
      // Only `${` opens a brace that holds blanks (zsh counts no other).
      if (d == '{') {
        seen += '{';
        ++braces;
        continue;
      }
      if (d == '[') {
        seen += '[';
        if (read_math(src, seen, ']') != 0) { c = -1; break; }
        continue;
      }
      src.unget(d);
      continue;
    }
    if (c == '\\') {
      int e = src.next_char();
      if (e == -1) { c = -1; break; }
      seen += static_cast<char>(e);
    } else if (c == '\'' or c == '"' or c == '`') {
      quote = static_cast<char>(c);
    } else if (c == '(') {
      ++parens;
    } else if (c == ')') {
      --parens;
    } else if (c == '}' and braces > 0) {
      --braces;
    } else if (braces == 0 and c == '[') {
      ++depth;
    } else if (braces == 0 and c == ']') {
      --depth;   // (inside parentheses too: `h[(]=1` ends there)
    }
  }
  int n = depth == 0 ? src.next_char() : c;
  if (depth == 0 and (n == '=' or n == '+')) {
    text += seen;
    str ahead(1, static_cast<char>(n));
    if (parens > 0) {
      if (n == '+' and next_is(src, '=')) ahead += static_cast<char>(src.next_char());
      if (not ahead.ends_with('=') or not next_is(src, '(')) open = parens;
    }
    src.push_back_text(s::move(ahead));
    return true;
  }
  // Given back whole, however long (a character at a time, where each came
  // from — the input or an alias's text — would be needed for all of it).
  if (n != -1) seen += static_cast<char>(n);
  else src.unget(-1);
  src.push_back_text(seen.substr(1));
  return false;
}

s::size_t assignment_name_len(strv w, bool& append, bool wide) {
  append = w.starts_with("+=");
  if (append) return 0;
  if (w.empty()) return strv::npos;
  s::size_t i = 1;
  if (s::isdigit(static_cast<unsigned char>(w[0]))) {
    // `2=value`: a positional parameter.
    while (i < w.size() and s::isdigit(static_cast<unsigned char>(w[i]))) ++i;
    append = i + 1 < w.size() and w[i] == '+' and w[i + 1] == '=';
    if (append) return i;
    return i < w.size() and w[i] == '=' ? i : strv::npos;
  }
  i = ident_end(w, 0, wide);
  if (i == 0 and w[0] != '[') return strv::npos;
  // `NAME[subscript]=value`: one element of an array or association.
  if (i < w.size() and w[i] == '[') {
    int depth = 0;
    s::size_t k = i;
    for (; k < w.size(); ++k) {
      if (w[k] == '\\' and k + 1 < w.size()) { ++k; continue; }
      if (w[k] == '[') ++depth;
      else if (w[k] == ']' and --depth == 0) break;
    }
    if (k >= w.size()) return strv::npos;
    i = k + 1;
  }
  append = false;
  if (i + 1 < w.size() and w[i] == '+' and w[i + 1] == '=') {
    append = true;
    return i;
  }
  return (i < w.size() and w[i] == '=') ? i : strv::npos;
}

// `{name}` in front of a redirection operator: identifier characters
// (zsh's IIDENT), a leading digit too (`{9}` sets $9; `{1a}` is "not an
// identifier" when it runs).
static bool is_varid(strv w, bool wide) noexcept {
  if (w.size() < 3 or w.front() != '{' or w.back() != '}') return false;
  return ident_end(w, 1, wide) == w.size() - 1;
}

// `NAME=` or `NAME+=`: the start of an assignment, where a following `(`
// opens an array value instead of ending the word.  With `wide`, NAME may
// have letters past ASCII (OptionState::wide_idents()).
// (An empty name's `+=` too, as zsh's lexer has it: an error when run.)
static bool is_assignment_prefix(strv w, bool wide) noexcept {
  if (w == "+=") return true;
  if (w.empty() or w.back() != '=') return false;
  w.remove_suffix(1);
  if (not w.empty() and w.back() == '+') w.remove_suffix(1);
  // `name[sub]=`: one element or a slice.
  if (not w.empty() and w.back() == ']')
    if (auto lb = w.find('['); lb != strv::npos and lb > 0) w = w.substr(0, lb);
  if (w.empty()) return false;
  // (`2=(…)`: positional parameters.)
  if (s::isdigit(static_cast<unsigned char>(w[0])))
    return w.find_first_not_of("0123456789") == strv::npos;
  return ident_end(w, 0, wide) == w.size();
}

namespace {

// yyerror's message for text the input ended in: `parse error near` it,
// up to a newline and 20 characters at most.
str parse_error_near(strv w) {
  s::size_t n = 0;
  while (n != 20 and n < w.size() and w[n] != '\n') ++n;
  if (n == 20) return "parse error near `" + str(w.substr(0, 20)) + "...'";
  if (n == 0) return "parse error";
  return "parse error near `" + str(w.substr(0, n)) + "'";
}

// zsh's errors for a word the input ends inside (lex.c: gettokstr,
// dquote_parse, skipcomm): `unmatched "` (or ' or `) for a quote, `closing
// brace expected` for `${`, and `parse error near` the word (yyerror's
// first 20 characters) for `$(`, `$((`, `$[`, `<(` and a group.  An error
// inside a command substitution is followed by its own.
struct WordError {
  // `case_pattern`: a group the input ends in is an error, as in a case
  // pattern; elsewhere zsh's pattern code reports it later.  `whole`: the
  // word `text` starts, which a `parse error near` names (the rest of the
  // input after a `$(…)` that doesn't parse: `text` ends at its `$(`).
  // `assigns`: `x=(` can start an array there (assign_pos).
  WordError(strv text, bool case_pattern, bool wide_idents, bool assigns, strv whole = {})
    : t(text), w(whole.empty() ? text : whole), groups(case_pattern), wide(wide_idents),
      arrays(assigns) {}

  // The messages; empty when the word ended in no construct (a trailing
  // backslash), or when it nests too deeply to look into.
  vec<str> scan() {
    if (array_start()) {
      array();
    } else {
      while (i < t.size())
        if (not unquoted_char()) break;
    }
    if (deep) msgs.clear();
    return msgs;
  }

  strv        t;
  strv        w;
  vec<str>    msgs;
  s::size_t   i      = 0;
  s::size_t   wstart = 0;   // where the word being read starts
  bool        groups = false;
  bool        deep   = false;   // the stack ran low
  bool        wide   = true;    // OptionState::wide_idents()
  bool        arrays = true;

protected:
  bool at_end() const noexcept { return i >= t.size(); }
  bool next(char c) const noexcept { return i < t.size() and t[i] == c; }

  str near() const { return parse_error_near(w.substr(wstart)); }
  bool fail(str msg) {
    msgs.push_back(s::move(msg));
    return false;
  }
  // Nesting that would run the stack out: give up.
  bool too_deep() {
    if (stack_low()) deep = true;
    return deep;
  }

  // `NAME=(` or `NAME+=(` (with a subscript): an array value.
  bool array_start() {
    // (Its subscript may have parentheses too.)
    s::size_t p = arrays ? t.find("=(") : strv::npos;
    while (p != strv::npos and not is_assignment_prefix(t.substr(0, p + 1), wide))
      p = t.find("=(", p + 1);
    if (p == strv::npos) return false;
    i = p + 2;
    return true;
  }
  // The elements: a construct the input ends in names the element; else
  // zsh's parser names the last element, a newline after it, or the name
  // with none.
  void array() {
    s::size_t last = strv::npos;
    bool newline = false;
    while (not at_end()) {
      char c = t[i];
      if (c == ' ' or c == '\t' or c == '\n') {
        newline = newline or c == '\n';
        ++i;
        continue;
      }
      wstart = last = i;
      newline = false;
      // (A `}` of its own is no element: the error is there.)
      if (c == '}' and (i + 1 == t.size() or strv(" \t\n").find(t[i + 1]) != strv::npos)) break;
      while (not at_end() and t[i] != ' ' and t[i] != '\t' and t[i] != '\n' and t[i] != ')')
        if (not unquoted_char()) return;
      if (next(')')) return;
    }
    if (newline) {
      msgs.push_back("parse error near `\\n'");
      return;
    }
    if (last == strv::npos) {
      s::size_t eq = t.find('=');
      if (t[eq - 1] == '+') --eq;
      if (auto lb = t.find('['); lb < eq) eq = lb;
      wstart = 0;
      t = w = t.substr(0, eq);
    } else {
      wstart = last;
    }
    msgs.push_back(near());
  }

  // One character (or construct) outside quotes; false at an error.
  bool unquoted_char() {
    char c = t[i++];
    switch (c) {
      case '\\': ++i; return true;
      case '\'': return single(false);
      case '"':  return dquote();
      case '`':  return backquote();
      case '(':  return group();
      case '<': case '>': case '=':
        if (c == '<' and numeric_range()) return true;
        if (next('(') and (c != '=' or word_start(i - 1))) {
          ++i;
          return cmdsub();
        }
        return true;
      case '$': return dollar(false);
      default:   return true;
    }
  }

  // Whether a word, or an assignment's value, starts at t[at]: only there
  // is `=(` a process substitution (zsh's intpos).
  bool word_start(s::size_t at) const {
    if (at <= wstart or strv(" \t\n;&|(").find(t[at - 1]) != strv::npos) return true;
    return arrays and t[at - 1] == '='
       and is_assignment_prefix(t.substr(wstart, at - wstart), wide);
  }

  // After a `<`: the rest of a `<n-m>`, whose `>` starts no `>(…)`.
  bool numeric_range() {
    s::size_t p = t.find_first_not_of("0123456789", i);
    if (p == strv::npos or t[p] != '-') return false;
    p = t.find_first_not_of("0123456789", p + 1);
    if (p == strv::npos or t[p] != '>') return false;
    i = p + 1;
    return true;
  }

  // After a `$`: what it starts.
  bool dollar(bool in_dquote) {
    if (too_deep()) return false;
    if (next('(')) {
      ++i;
      if (next('(')) {
        ++i;
        return arith('(', ')', 2);
      }
      return cmdsub();
    }
    if (next('{')) {
      ++i;
      return brace();
    }
    if (next('[')) {
      ++i;
      return arith('[', ']', 1);
    }
    if (not in_dquote and next('\'')) {
      ++i;
      return single(true);
    }
    if (in_dquote and next('$')) ++i;   // (`$$(` opens nothing)
    if (not in_dquote and next('"')) {
      ++i;
      return dquote();
    }
    return true;
  }

  bool single(bool escapes) {
    while (not at_end()) {
      char c = t[i++];
      if (escapes and c == '\\') ++i;
      else if (c == '\'') return true;
    }
    return fail("unmatched '");
  }

  bool backquote() {
    while (not at_end()) {
      char c = t[i++];
      if (c == '\\') ++i;
      else if (c == '`') return true;
    }
    return fail("unmatched `");
  }

  // A construct that failed gives way to `error`: its own message goes,
  // what came from inside a command substitution in it stays.
  bool replace_last(str error) {
    if (not msgs.empty()) msgs.pop_back();
    return fail(s::move(error));
  }

  // Whatever ends inside "…" is an unmatched `"`.
  bool dquote() {
    if (too_deep()) return false;
    while (not at_end()) {
      char c = t[i++];
      bool ok = true;
      if (c == '\\')     ++i;
      else if (c == '"') return true;
      else if (c == '`') ok = backquote();
      else if (c == '$') ok = dollar(true);
      if (not ok) return replace_last("unmatched \"");
    }
    return fail("unmatched \"");
  }

  // `$((…))` and `$[…]`: zsh reads them as text, counting the brackets
  // outside `${…}` (as read_math does; a backslash keeps few of them).
  bool arith(char open, char close, int depth) {
    int braces = 0;
    while (not at_end()) {
      char c = t[i++];
      if (c == '\\') {
        if (next('$') or next('\\') or next('`') or next(close) or (braces > 0 and next('}'))
            or (open == '[' and not at_end() and strv("[](){}").find(t[i]) != strv::npos))
          ++i;
      } else if (c == '$' and next('{')) {
        ++i;
        ++braces;
      } else if (braces > 0) {
        if (c == '}') --braces;
      } else if (c == open) {
        ++depth;
      }
      else if (c == close and --depth == 0) return true;
    }
    return fail(near());
  }

  // `$(…)`, `<(…)`, `=(…)`: zsh lexes the command in it (skipcomm), whose
  // own error comes first.
  bool cmdsub() {
    for (int depth = 1; not at_end();) {
      char c = t[i];
      if (c == '(') {
        ++i;
        ++depth;
      } else if (c == ')') {
        ++i;
        if (--depth == 0) return true;
      } else if (not unquoted_char()) {
        return fail(near());
      }
    }
    return fail(near());
  }

  // A group in a word (a case pattern, `(a|b)`).
  bool group() {
    if (too_deep()) return false;
    for (int depth = 1; not at_end();) {
      char c = t[i];
      if (c == '(') {
        ++i;
        ++depth;
      } else if (c == ')') {
        ++i;
        if (--depth == 0) return true;
      } else if (not unquoted_char()) {
        return false;
      }
    }
    return groups ? fail(near()) : true;
  }

  // `${…}`: read in the word, quotes and all; a command substitution in
  // it that the input ends in leaves just the brace's error.
  bool brace() {
    for (int depth = 1; not at_end();) {
      char c = t[i];
      if (c == '{') {
        ++i;
        ++depth;
      } else if (c == '}') {
        ++i;
        if (--depth == 0) return true;
      } else if (c == '$' and i + 1 < t.size() and t[i + 1] == '(') {
        ++i;
        if (not dollar(false)) return replace_last("closing brace expected");
      } else if (c == '(' or c == ')') {
        ++i;   // flags, `${(z)x}`
      } else if (not unquoted_char()) {
        return false;
      }
    }
    return fail("closing brace expected");
  }
};

}  // namespace

void Lexer::note_cmdsubst_error(const ShellError& error, strv text, s::size_t open,
                                bool failed, bool nested) {
  if (mWordError) return;
  mNestedFailed   = failed and nested;
  mCmdsubstFailed = failed;
  mCmdsubstNoted  = true;
  // What encloses the `$(` is never closed either (zsh's lexer stops):
  // `unmatched "`, `closing brace expected`, or the word it is in.  (The
  // text from the `$(` on isn't scanned again: a comment there may hold
  // its `)`.)
  str all = error.message;
  for (auto& m : WordError{text.substr(0, open), false, wide_idents(), assign_pos(), text}.scan()) {
    if (not all.empty()) all += '\n';
    all += m;
  }
  mWordError = ShellError{ErrorKind::ParseError, s::move(all), mSrc.line()};
  if (failed) {
    // The commands' own error is on its line, counted from the function
    // body it is in; the word's where reading stopped (which isn't).
    int inner = error.inner_line >= 0 ? error.inner_line : error.code;
    if (mByLine) mWordError->code = s::min(inner + 1, mWordError->code);
    mWordError->inner_line = inner - s::max(mFuncLine, 0);
  } else if (mFuncLine >= 0) {
    mWordError->code -= mFuncLine;
  }
}

void Lexer::note_word_error(strv text) {
  if (mWordError) return;
  bool groups = (mFlags & (LEX_CASEPAT | LEX_COND)) != 0;
  WordError word{text, groups, wide_idents(), assign_pos()};
  vec<str> msgs = word.scan();
  if (msgs.empty()) {
    // (An open group or a trailing backslash is no error here.  With anything
    // else open the word is never run as if it was whole: the scan can take
    // a `)` or quote in a `$(…)`'s commands for an end.)
    if (not mUnclosed or (word.deep and not stopped())) return;
    // (An array's error names its last element, or a newline after it.)
    if (mUnclosed == '=') {
      text = text.substr(0, text.find_last_not_of(" \t") + 1);
      text.remove_prefix(text.find_last_of(" \t\n", text.size() - 2) + 1);
    }
    if (mUnclosed == '=' and text.ends_with('\n')) msgs.push_back("parse error near `\\n'");
    else if (mUnclosed == '=' or mUnclosed == '(')  msgs.push_back(parse_error_near(text));
    else                                            msgs.push_back(str("unmatched ") + mUnclosed);
  }
  str all;
  for (const auto& m : msgs) {
    if (not all.empty()) all += '\n';
    all += m;
  }
  int line = mSrc.line() - (mFuncLine >= 0 ? mFuncLine : 0);
  mWordError = ShellError{ErrorKind::ParseError, s::move(all), line};
}

namespace {

vec<str>& disabled_reserved_words() {
  static vec<str> words;
  return words;
}

}  // namespace

bool Lexer::option(OptIndex o) const noexcept {
  static const OptionState defaults;
  return (mOpts ? *mOpts : defaults).get(o);
}

bool Lexer::wide_idents() const noexcept {
  static const OptionState defaults;
  return (mOpts ? *mOpts : defaults).wide_idents();
}

void Lexer::disable_reserved_word(strv word) {
  auto& words = disabled_reserved_words();
  if (s::find(words.begin(), words.end(), word) == words.end()) words.emplace_back(word);
}

void Lexer::enable_reserved_word(strv word) {
  auto& words = disabled_reserved_words();
  s::erase(words, word);
}

bool Lexer::reserved_word_disabled(strv word) noexcept {
  const auto& off = disabled_reserved_words();
  return s::find(off.begin(), off.end(), word) != off.end();
}

bool Lexer::is_keyword(strv s) const noexcept {
  if (reserved_word_disabled(s)) return false;
  for (auto* k = KEYWORDS; k->word; ++k)
    if (s == k->word) return true;
  return false;
}

LexToken Lexer::next_token() {
  (void)peek();
  LexToken t = s::move(*mPeeked);
  mPeeked.reset();
  // `()` is one token to zsh, so its errors name it whole.
  if (not t.is_eof())
    mLastText = t.is_newline() ? "\\n"
              : t.type == TokType::TK_RPAREN and mLastInout ? "()"
              : t.type == TokType::TK_REDIR ? str(redir_op(t.text)) : t.text;
  mLastInout = t.type == TokType::TK_LPAREN and t.inout;
  return t;
}

const LexToken& Lexer::peek() {
  while (not mPeeked) {
    mPeeked = read_token();
    if (mExpands and (mAliases->globals or mPeeked->after_alias_blank)) (void)expand_alias(false);
  }
  return *mPeeked;
}

// zsh's exalias and checkalias.
bool Lexer::expand_alias(bool cmdpos) {
  if (not mExpands or not mAliasExpand) return false;
  const LexToken& tok = mPeeked ? *mPeeked : peek();
  bool after_blank = tok.after_alias_blank;
  // A word (a reserved one or `!` too) is looked up in command position;
  // a separator or pipe, by its text, only as a global alias or after an
  // alias ending in a space.
  bool word = tok.type == TokType::TK_WORD or is_reserved_word(tok.type)
           or tok.type == TokType::TK_LBRACE or tok.type == TokType::TK_RBRACE;
  bool op = (tok.type >= TokType::TK_SEMI and tok.type <= TokType::TK_PIPEAMP)
         or tok.type == TokType::TK_LPAREN or tok.type == TokType::TK_RPAREN;
  if (not word and not cmdpos and after_blank and not is_procsubst(tok.text))
    mSrc.set_blank_flag();   // (inalmore stays up to a word)
  if (not word and not op) return false;
  if (op) cmdpos = false;
  // A `()` (zsh's INOUTPAR, a `(` with its `)` straight after) is one
  // token, looked up as `()`.
  bool inout = tok.type == TokType::TK_LPAREN and tok.inout;
  strv name = inout ? strv("()") : strv(tok.text);
  if (name.empty()) return false;
  // In command position zsh's lexer reads a `{` starting a word as a word
  // of its own (gettokstr), so an alias for `{` applies to `{cmd`.
  str brace_rest;
  if (cmdpos and tok.type == TokType::TK_WORD and name.size() > 1 and name[0] == '{'
      and not option(OPT_IGNOREBRACES) and mAliases->regular.contains("{")) {
    brace_rest = name.substr(1);
    name = "{";
  }
  // Under POSIX_ALIASES only a plain, unquoted word that isn't a reserved
  // word is looked up (zsh's checkalias and its reswdtab).
  if (option(OPT_POSIXALIASES)) {
    static constexpr strv RESERVED[] = {
      "!", "[[", "{", "}", "case", "coproc", "declare", "do", "done", "elif", "else", "end",
      "esac", "export", "fi", "float", "for", "foreach", "function", "if", "integer", "local",
      "nocorrect", "readonly", "repeat", "select", "then", "time", "typeset", "until", "while",
    };
    // (Nor one with a character its lexer keeps as a token.)
    if (not word or name[0] == '-' or name.find_first_of("'\"\\$`#^*~={[]?") != strv::npos
        or s::find(s::begin(RESERVED), s::end(RESERVED), name) != s::end(RESERVED))
      return false;
  }
  auto in_use = [&](strv n) {
    return tok.aliases and s::find(tok.aliases->begin(), tok.aliases->end(), n)
                           != tok.aliases->end();
  };
  str key;
  str text;
  bool blank_end = false;   // the alias's own text ends in a space
  if (auto it = mAliases->regular.find(str(name));
      it != mAliases->regular.end() and (cmdpos or after_blank or it->second.global)
      and not in_use(name)) {
    key       = name;
    text      = it->second.text;
    blank_end = text.ends_with(' ');
  } else if (bool append = false; cmdpos and not mAliases->suffix.empty()
             and assignment_name_len(name, append, wide_idents()) == strv::npos) {
    // `file.ext` runs as `text file.ext`.
    s::size_t slash = name.rfind('/');
    s::size_t dot   = name.rfind('.');
    if (dot == strv::npos or dot == 0 or (slash != strv::npos and dot < slash + 2)
        or dot + 1 == name.size())
      return false;
    auto sfx = mAliases->suffix.find(str(name.substr(dot + 1)));
    if (sfx == mAliases->suffix.end()) return false;
    key = SUFFIX_KEY_MARK + sfx->first;
    if (in_use(key)) return false;
    text      = sfx->second + " " + str(name);
    blank_end = sfx->second.ends_with(' ');
  } else {
    return false;
  }
  ++AliasesExpanded;
  auto names = s::make_shared<vec<str>>(tok.aliases ? *tok.aliases : vec<str>{});
  names->push_back(s::move(key));
  consume();
  if (inout) mConsumed = read_token().type;   // the `)`
  mSrc.push_back_text(s::move(brace_rest));
  // (A word expanded after an alias ending in a space passes that on to
  // its text's first word.)
  push_alias(s::move(text), s::move(names), blank_end, after_blank);
  return true;
}

void Lexer::consume() { mConsumed = next_token().type; }

vec<str> Lexer::take_heredocs() {
  // Input that ends before the bodies (`cat <<EOF` alone) gets empty ones.
  if (not mHeredocQueue.empty()) mIncomplete = true;
  mHeredocBodies.resize(mHeredocBodies.size() + mHeredocQueue.size());
  mHeredocQueue.clear();
  return s::exchange(mHeredocBodies, {});
}

// Reads the body of every pending here-document, starting on the line after
// the one that registered them, as zsh's gethere: `<<-` strips the tabs
// starting each line; with an unquoted delimiter a backslash-newline joins
// two lines (the second keeping its tabs) and a backslash keeps the
// character after it from doing so.
void Lexer::read_heredoc_bodies() {
  for (auto& spec : mHeredocQueue) {
    ReadCmd cs{spec.strip_tabs ? CS_HEREDOCD : CS_HEREDOC};
    str body;
    str line;
    bool line_start = true;
    for (;;) {
      int c = mSrc.next_char();
      if (line_start and spec.strip_tabs and c == '\t') continue;
      line_start = false;
      if (spec.expand and c == '\\') {
        c = mSrc.next_char();
        if (c == '\n') continue;
        line += '\\';
      }
      if (c != '\n' and c != -1) {
        line += static_cast<char>(c);
        continue;
      }
      if (line == spec.delim) break;
      if (c == -1) {
        // The input ended without the end line (a last line without its
        // newline counts).
        mIncomplete = true;
        body += line;
        break;
      }
      body += line + '\n';
      line.clear();
      line_start = true;
    }
    if (spec.expand and not mHeredocBad and not (mFlags & LEX_ACTIVE))
      mHeredocBad = heredoc_unclosed(body);
    mHeredocBodies.push_back(s::move(body));
  }
  mHeredocQueue.clear();
}

// The place after the `)` of a `$(` whose text starts at t[i], where it is a
// command of plain words, none a reserved word or an alias, which always parses.
opt<s::size_t> Lexer::plain_command(strv t, s::size_t i) const {
  if (mAliases and not mAliases->suffix.empty()) return s::nullopt;
  auto name_char = [](char c) { return c == '_' or s::isalnum(static_cast<unsigned char>(c)); };
  s::size_t word = i;
  for (s::size_t k = i; k < t.size(); ++k) {
    char c = t[k];
    if (c == ' ' or c == ')') {
      if (k > word) {
        strv w = t.substr(word, k - word);
        if (is_keyword(w) or (mAliases and mAliases->regular.contains(str(w)))) return s::nullopt;
      }
      word = k + 1;
      if (c == ')') return word;
    } else if (not (c == '$' and k + 1 < t.size() and name_char(t[k + 1]))
               and not name_char(c) and strv("-./,:%+@").find(c) == strv::npos) {
      return s::nullopt;
    }
  }
  return s::nullopt;
}

namespace {

// Reads a here-document's text as zsh's parsestr does, by dquote_parse, to
// find a `$(`, `$((`, `$[` or backquote never closed.
struct HeredocText {
  // The text to its end, or in quotes in a `${…}` to the `"` that ends them.
  bool closed(bool quoted) {
    int  braces = 0;
    bool tick   = false;
    while (i < t.size()) {
      switch (t[i++]) {
        case '\\':
          // (Any other character is read as it would be without it.)
          if (i < t.size() and (strv("$\\`\n").find(t[i]) != strv::npos
                                or (t[i] == '}' and braces > 0 and not tick)
                                or (t[i] == '"' and quoted)))
            ++i;

        break; case '`':
          tick = not tick;

        break; case '}':
          if (braces > 0 and not tick) --braces;

        break; case '"':
          if (tick) break;
          if (braces == 0) {
            if (quoted) return true;
          } else if (stack_low() or not closed(true)) {
            return false;
          }

        break; case '$':
          if (tick or i == t.size()) break;
          if (t[i] == '{') ++braces;
          // (`$$` is the process's number, whatever comes after it.)
          if (t[i] == '{' or t[i] == '$') ++i;
          else if ((t[i] == '(' or t[i] == '[') and not substitution(t[i++])) return false;

        break; default:
          break;   // any other character is text
      }
    }
    return not quoted and not tick;
  }

  // One after its `$(` or `$[`, read as in a word.
  bool substitution(char open) {
    if (open == '(')
      if (auto end = lex.plain_command(t, i)) {
        i = *end;
        return true;
      }
    if (not raw) raw.emplace(str(t));
    raw->seek(i);
    LexInput src{*raw};
    str text;
    bool ok = open == '(' ? read_dollar_paren(src, text, true) : read_math(src, text, ']') == 0;
    i = src.pos();
    return ok and not lex.word_error();
  }

  Lexer&                 lex;
  strv                   t;
  s::size_t              i = 0;
  opt<StringInputSource> raw;
};

}  // namespace

// Whether a `$(…)`, `$((…))`, `$[…]` or backquote in a here-document's text
// isn't closed, or has commands that don't parse: zsh reads the text as in
// double quotes (gethere's parsestr), and the line is a parse error.  So is a
// `"` never closed in a `${…}`.  (The `${…}` it leaves to the expansion.)
bool Lexer::heredoc_unclosed(strv body) {
  if (body.find('`') == strv::npos and body.find("$(") == strv::npos
      and body.find("$[") == strv::npos
      and (body.find("${") == strv::npos or body.find('"') == strv::npos))
    return false;
  // (Reading a `$(…)` notes its error as the line's word's.)
  auto word = s::exchange(mWordError, s::nullopt);
  bool failed = mCmdsubstFailed, noted = mCmdsubstNoted, nested = mNestedFailed;
  auto* seen = s::exchange(MathCommandsSeen, nullptr);
  // (Comments are read in it at a prompt too.)
  bool no_comments = s::exchange(mNoComments, false);
  bool closed = HeredocText{*this, body, 0, s::nullopt}.closed(false);
  mNoComments = no_comments;
  MathCommandsSeen = seen;
  if (closed) {
    mWordError = s::move(word);
    return false;
  }
  // (What the commands' own error said comes first.)
  str error;
  if (mWordError) error = mWordError->message.substr(0, mWordError->message.rfind('\n') + 1);
  mWordError = ShellError{ErrorKind::ParseError, error + "parse error",
                          mSrc.line() - s::max(mFuncLine, 0)};
  mCmdsubstFailed = failed;
  mCmdsubstNoted  = noted;
  mNestedFailed   = nested;
  return true;
}

void Lexer::note_value(strv text) {
  ActiveLexer active{this};
  mValue = true;
  (void)HeredocText{*this, text, 0, s::nullopt}.closed(false);
}

// Where the `${…}` whose text starts at text[i] ends, of flags, plain characters,
// nested `${…}` and quotes that hold whole ones: npos where only the lexer can say.
static s::size_t plain_brace_end(strv text, s::size_t i) noexcept {
  int depth = 1, quoted = 0;   // quoted: the depth the open `"` is at
  for (; i < text.size(); ++i) {
    char c = text[i];
    if (c == '}') {
      if (depth == quoted) return strv::npos;
      if (--depth == 0) return i;
    } else if (c == '$' and i + 1 < text.size() and text[i + 1] == '{') {
      ++depth;
      ++i;
    } else if (c == '"') {
      if (quoted != 0 and quoted != depth) return strv::npos;
      quoted = quoted == 0 ? depth : 0;
    } else if (c == '{' or c == '\'' or c == '\\' or c == '`'
               or (c == '$' and i + 1 < text.size() and text[i + 1] == '(')) {
      return strv::npos;
    }
  }
  return strv::npos;
}

// Whether `text` may have a `}` that is a token, one that closes no `{` of its
// word: true too where quotes or parentheses leave that to the lexer, which reads
// the text again.
static bool stray_brace(strv text) {
  s::size_t last = text.rfind('}');
  if (last == strv::npos) return false;
  int  depth = 0;
  bool quoted = false;   // in "…"
  bool group = false;    // a `(` so far
  for (s::size_t i = 0; i <= last; ++i) {
    char c = text[i], n = i + 1 < text.size() ? text[i + 1] : '\0';
    if (c == '$' and n == '{') {
      i = plain_brace_end(text, i + 2);
      if (i == strv::npos) return true;
    } else if (c == '`' or (c == '$' and (n == '(' or n == '\''))) {
      return true;
    } else if (c == '\\') {
      ++i;
    } else if (c == '"') {
      quoted = not quoted;
    } else if (quoted) {
      continue;
    } else if (c == '\'') {
      i = text.find('\'', i + 1);
      if (i == strv::npos) return true;
    } else if (c == '(') {
      group = true;
    } else if (c == '#' and (i == 0 or strv(" \t\n;").find(text[i - 1]) != strv::npos)) {
      return true;   // (a comment)
    } else if (c == ' ' or c == '\t' or c == '\n') {
      depth = 0;
    } else if (c == '{') {
      if (group) return true;
      ++depth;
    } else if (c == '}') {
      if (group or depth-- == 0) return true;
    }
  }
  return false;
}

// An array's elements as zsh's par_nl_wordlist reads them: words (a
// process substitution, `!` and `{` too) between newlines and `;`s; the
// first other token (`;;`, `&`, `|`, a `}`, a redirection), whose `parse error
// near` it is, or nothing; its line counts from the value's first.  (The
// expansion reads them so again, Expander::array_elements.)  Not inlined:
// par_simple's frame is in the recursion of nested `$(…)`.
opt<LexToken> Lexer::array_error(strv value) const {
  // (Only a separator or redirection character, a `()`, a `}` or, under SH_GLOB,
  // a `(` can make one.)
  if (value.find_first_of(";&|<>") == strv::npos and value.find("()") == strv::npos
      and not stray_brace(value)
      and not (option(OPT_SHGLOB) and value.find('(') != strv::npos))
    return s::nullopt;
  StringInputSource in{str(value)};
  Lexer lex{in};
  lex.set_options(options());
  lex.set_aliases(mAliases);
  lex.push_state(mNoComments ? LEX_ARGPAREN
                             : static_cast<LexFlags>(LEX_SKIPCOMMENTS | LEX_ARGPAREN));
  lex.mNoComments = mNoComments;
  for (LexToken tok; not (tok = lex.next_token()).is_eof();) {
    if (not in_array(tok)) return tok;
  }
  return s::nullopt;
}

bool Lexer::in_array(const LexToken& tok) const noexcept {
  switch (tok.type) {
    case TokType::TK_NEWLINE: case TokType::TK_SEMI:
    case TokType::TK_WORD:    case TokType::TK_LBRACE:
      return true;

    case TokType::TK_RBRACE:
      return option(OPT_IGNOREBRACES) or option(OPT_IGNORECLOSEBRACES);

    case TokType::TK_REDIR:
      return is_procsubst(tok.text);

    default:
      return is_reserved_word(tok.type);
  }
}

// The elements of an array, `text` its `name=(`, and their `)`, read token by
// token where there are global aliases (or in one that ends in a blank, `alias
// s='a=( '`), as zsh's par_nl_wordlist does: an alias's text may open a quote
// or a comment, or have the `)`.  The text is as written but for the aliases.
// False where the input ends in it, or at a token no array has, which
// array_error() finds.
[[gnu::noinline]] bool Lexer::read_array(str& text) {
  struct Outer {   // the state of the token this is a part of
    explicit Outer(Lexer& lexer)
      : lex{lexer}, begin{lexer.mTokBegin}, aliases{s::move(lexer.mTokAliases)},
        after_blank{lexer.mTokAfterBlank}, in_alias{lexer.mTokInAlias} {}
    ~Outer() {
      lex.mTokBegin      = begin;
      lex.mTokAliases    = s::move(aliases);
      lex.mTokAfterBlank = after_blank;
      lex.mTokInAlias    = in_alias;
    }
    Outer(const Outer&) = delete;
    Outer& operator=(const Outer&) = delete;

    Lexer&               lex;
    s::size_t            begin;
    sptr<const vec<str>> aliases;
    bool                 after_blank, in_alias;
  } outer{*this};
  if (mSpans and not outer.in_alias) mSpans->emplace_back(mTokBegin, mSrc.pos());
  push_state(mNoComments ? LEX_ARGPAREN
                         : static_cast<LexFlags>(LEX_SKIPCOMMENTS | LEX_ARGPAREN));
  LexInput::Take take{mSrc};
  bool closed = false;
  while (not closed) {
    s::size_t from = take.text().size();
    mPeeked = read_token();
    if (expand_alias(false)) {
      text += ' ';
      continue;
    }
    LexToken tok = next_token();
    if (tok.is_eof()) break;
    if (strv raw = take.text().substr(from); tok.is_newline())     text += '\n';
    else if (raw.ends_with(tok.text))                               text += raw;
    else                                                            text += ' ' + tok.text;
    closed = tok.type == TokType::TK_RPAREN;
    if (not closed and not in_array(tok)) {
      if (tok.type == TokType::TK_LPAREN and tok.inout) text += ')';   // (one token)
      mSrc.stop();
      break;
    }
  }
  pop_state();
  mArraySpans = true;   // (each token above has added its own)
  return closed;
}

LexToken Lexer::newline_token() {
  int ln = mSrc.line();
  if (not mHeredocQueue.empty()) read_heredoc_bodies();
  if (s::exchange(mHeredocBad, false)) return {TokType::TK_LEXERR, {}, ln};
  return {TokType::TK_NEWLINE, "\n", ln};
}

// Records, as a token starts, the aliases it is read from.
LexToken Lexer::read_token() {
  ActiveLexer active{this};
  mTokAliases.reset();
  mTokAfterBlank = false;
  // A word the input ends inside: zsh's error for it (note_word_error).
  bool was_incomplete = s::exchange(mIncomplete, false);
  LexToken tok = read_token_raw();
  if (mIncomplete and (tok.type == TokType::TK_WORD or tok.type == TokType::TK_REDIR))
    note_word_error(tok.text);
  mIncomplete = mIncomplete or was_incomplete;
  // A token from an alias's text adds no word to the line (zsh's ihwend
  // drops a word that put nothing in chline).
  if (not tok.is_eof() and not mTokInAlias) {
    ++mTokCount;
    if (mSpans and not mArraySpans) mSpans->emplace_back(mTokBegin, mSrc.pos());
  }
  mArraySpans = false;
  tok.aliases           = s::move(mTokAliases);
  tok.after_alias_blank = mTokAfterBlank;
  return tok;
}

LexToken Lexer::read_token_raw() {
  for (;;) {
    int c = mSrc.next_char();
    if (c == -1) return {TokType::TK_EOF, {}, mSrc.line()};
    mTokInAlias = mSrc.in_alias();
    if (mSpans) mTokBegin = mSrc.pos() - 1;
    if (c == '#' and (mFlags & LEX_SKIPCOMMENTS)) {
      while ((c = mSrc.next_char()) != -1 and c != '\n') {}
      if (c == '\n') return newline_token();
      return {TokType::TK_EOF, {}, mSrc.line()};
    }
    if (c == '\n') return newline_token();
    if (c == ' ' or c == '\t') continue;
    // A backslash-newline between words joins the lines, also with the
    // next line still to come.
    if (c == '\\') {
      int n = mSrc.next_char();
      if (n == '\n') {
        if (not next_is(mSrc, -1)) continue;
        mIncomplete = true;
        return {TokType::TK_EOF, {}, mSrc.line()};
      }
      mSrc.unget(n);
    }
    mTokAliases    = mSrc.current_aliases();
    mTokAfterBlank = mSrc.take_blank_flag();
    switch (c) {
      case ';': {
        int n = mSrc.next_char();
        if (n == ';') return {TokType::TK_DSEMI,   ";;", mSrc.line()};
        if (n == '&') return {TokType::TK_SEMIAMP, ";&", mSrc.line()};
        if (n == '|') return {TokType::TK_SEMIBAR, ";|", mSrc.line()};
        mSrc.unget(n);
        return {TokType::TK_SEMI, ";", mSrc.line()};
      }
      case '&': {
        int n = mSrc.next_char();
        if (n == '&') return {TokType::TK_AMPAMP,   "&&", mSrc.line()};
        if (n == '>') { mSrc.unget(n); return read_redir('&'); }
        // `&|` and `&!` run the list in the background, disowned.
        if (n == '|' or n == '!') return {TokType::TK_AMP, n == '|' ? "&|" : "&!", mSrc.line()};
        mSrc.unget(n);
        return {TokType::TK_AMP, "&", mSrc.line()};
      }
      case '|': {
        int n = mSrc.next_char();
        // (Two `|`s in a case pattern, an empty alternative: `a||b)`.)
        if (n == '|' and not (mFlags & LEX_CASEPAT))
          return {TokType::TK_PIPEPIPE, "||", mSrc.line()};
        if (n == '&') return {TokType::TK_PIPEAMP,  "|&", mSrc.line()};
        mSrc.unget(n);
        return {TokType::TK_PIPE, "|", mSrc.line()};
      }
      // `!` is a token only on its own; `!=` or `!x` is a word.
      case '!': {
        int n = mSrc.next_char();
        mSrc.unget(n);
        // `!(…)` is one word (a pattern), in a condition too.
        bool group = n == '(' and (not option(OPT_SHGLOB) or option(OPT_KSH_GLOB));
        if (not group and (n == -1 or is_word_break(n)) and not reserved_word_disabled("!"))
          return {TokType::TK_BANG, "!", mSrc.line()};
        if (n != '}') return read_word(c);
        // `!}` is `!` and the `}` (zsh's lexer splits a word's last `}`
        // off before it looks for a reserved word): `{!}`.
        LexToken t = read_word(c);
        if (t.type == TokType::TK_WORD and t.text == "!" and not reserved_word_disabled("!"))
          t.type = TokType::TK_BANG;
        return t;
      }
      // `{` and `}` are reserved only as words of their own; otherwise they
      // start a word (`{a,b}`, `{1..3}`, `{}`) for brace expansion.
      case '{':
      case '}': {
        int n = mSrc.next_char();
        mSrc.unget(n);
        // (`}(x)` is one word, as in zsh: a `(` there starts a group; so
        // is `}<(x)`, a process substitution going on the word.  `{(x)` is
        // one out of command position, or under IGNORE_BRACES.)
        bool arg = ((mFlags & (LEX_ARGPAREN | LEX_CASEPAT)) or option(OPT_IGNOREBRACES))
               and (not option(OPT_SHGLOB) or option(OPT_KSH_GLOB));
        bool group = c == '}'
                 ? group_follows(mSrc) or ((n == '<' or n == '>') and procsubst_follows(mSrc))
                 : arg and group_follows(mSrc);
        if ((n == -1 or (is_word_break(n) and not group))
            and not reserved_word_disabled(c == '{' ? "{" : "}"))
          return c == '{' ? LexToken{TokType::TK_LBRACE, "{", mSrc.line()}
                          : LexToken{TokType::TK_RBRACE, "}", mSrc.line()};
        return read_word(c);
      }
      case '(': {
        // Under SH_GLOB no pattern or argument starts with a group (zsh's
        // gettok returns INPAR): a case pattern's `(` is the arm's own.
        bool group = (mFlags & (LEX_CASEPAT | LEX_ARGPAREN)) and not option(OPT_SHGLOB);
        // (Blanks and newlines may come first; `()` is INOUTPAR anywhere.)
        if (group and not next_is(mSrc, ')')) return read_word(mSrc.next_char(), "(", 1);
        int n = mSrc.next_char();
        if (n == '(' and not (mFlags & LEX_COND)) {
          // `((` is arithmetic when, read as its text, it ends at a `))`;
          // otherwise, as zsh's cmd_or_math decides, it is two subshells:
          // `((( a )) && b)`, `((a) | b)`, and one with a bracket that has no
          // pair, for a backslash here quotes none (`(( a[\[]=1 ))`).
          LexInput::Take take{mSrc};
          bool math = true;
          mArithEnds = false;
          {
            ReadCmd cs{CS_MATH};   // (zsh's cmd_or_math)
            str read;
            int bad = read_math(mSrc, read, ')', nullptr, (mFlags & LEX_FORPARTS) != 0);
            if (bad == 0) {
              int c = mSrc.next_char();
              math = c == ')';
            } else {
              math = mArithEnds = bad < 0;
            }
          }
          take.push_back();
          if (math) return {TokType::TK_DLPAREN, "((", mSrc.line()};
          mSrc.push_back_text("(");
          return {TokType::TK_LPAREN, "(", mSrc.line()};
        }
        mSrc.unget(n);
        LexToken t{TokType::TK_LPAREN, "(", mSrc.line()};
        t.inout = n == ')';
        return t;
      }
      // `))` is two tokens, so `(a; (b))` closes both subshells; the end of
      // an arithmetic `(( … ))` is found by read_arith instead.
      case ')': return {TokType::TK_RPAREN, ")", mSrc.line()};
      case '<':
      case '>': {
        // `<3->` starting a word is a numeric glob, not a redirection
        // (zsh's isnumglob).
        if (c == '<') {
          str text;
          if (read_numeric_range(mSrc, text)) {
            int after = mSrc.next_char();
            if (after == '(' or (after != -1 and not is_word_break(after)))
              return read_word(after, s::move(text));
            mSrc.unget(after);
            return {TokType::TK_WORD, s::move(text), mSrc.line()};
          }
        }
        LexToken tok = read_redir(c);
        // A lone `<` or `>` inside [[ ]] compares strings.
        if ((mFlags & LEX_COND) and tok.text.size() == 1) tok.type = TokType::TK_WORD;
        // A process substitution with more of the word after it
        // (`<(cmd)x`, a glob qualifier `<(cmd)(:t)`) is a word.
        if (tok.text.size() > 2 and tok.text[1] == '(') {
          if (group_follows(mSrc)) return read_word(mSrc.next_char(), s::move(tok.text));
          int after = mSrc.next_char();
          if (after != -1 and not is_word_break(after)) return read_word(after, s::move(tok.text));
          mSrc.unget(after);
        }
        return tok;
      }
      default:  return read_word(c);
    }
  }
}

opt<str> Lexer::read_arith(bool for_parts) {
  ActiveLexer active{this};
  ReadCmd cs{CS_MATH};
  str text;
  // (Its line isn't counted from a function body.)
  auto fail = [&](strv rest) -> opt<str> {
    if (rest.empty()) rest = "((";   // nothing in it but blanks
    if (not mWordError)
      mWordError = ShellError{ErrorKind::ParseError, parse_error_near(rest), mSrc.line()};
    return s::nullopt;
  };
  // (`(( 1 )`: the `)` it ended at.)
  auto at_end = [&](bool close = false) -> opt<str> {
    strv rest = close ? strv(")") : strv(text);
    auto blank = [](char c) { return c == ' ' or c == '\t' or c == '\n'; };
    if (for_parts) {
      // Its last part that has any text (zsh lexes them one by one).
      while (not rest.empty() and (blank(rest.back()) or rest.back() == ';'))
        rest.remove_suffix(1);
      if (auto semi = rest.rfind(';'); semi != strv::npos) rest.remove_prefix(semi + 1);
      while (not rest.empty() and blank(rest[0])) rest.remove_prefix(1);
    }
    return fail(rest);
  };
  if (s::exchange(mArithEnds, false)) {
    // Something in it (a `${`) that the input ends inside took its `))`.
    if (for_parts) {
      // The part it is in: zsh's lexer reads them one by one.
      // One with nothing in it names the last that has something.
      str last;
      auto trim = [&] { text.erase(0, s::min(text.find_first_not_of(" \t\n"), text.size())); };
      while (read_math(mSrc, text, ';') == 0) {
        trim();
        text.pop_back();
        if (not text.empty()) last = text;
        text.clear();
      }
      trim();
      if (text.empty()) text = s::move(last);
    }
    for (int c; (c = mSrc.next_char()) != -1;) text += static_cast<char>(c);
    return fail(text);
  }
  // (Read as read_token_raw did to find that it is arithmetic.)
  if (read_math(mSrc, text, ')') < 0) return at_end();
  int close = mSrc.next_char();
  if (close == -1) return at_end(true);
  text.pop_back();
  // `(( … ))` is one word, from the `((` token on (zsh's DINPAR).
  if (mSpans and not mSpans->empty() and not mTokInAlias) mSpans->back().second = mSrc.pos();
  return text;
}

opt<str> Lexer::read_cond_pattern(str prefix) {
  if (not prefix.empty()) return read_cond_word(s::move(prefix));
  for (;;) {
    auto text = read_cond_word({});
    if (not text or not mExpands or not (mAliases->globals or mTokAfterBlank)) return text;
    mPeeked = LexToken{TokType::TK_WORD, *text, mSrc.line(), mTokAliases, mTokAfterBlank};
    if (not expand_alias(false)) {
      mPeeked.reset();
      return text;
    }
  }
}

opt<str> Lexer::read_cond_word(str prefix) {
  ActiveLexer active{this};
  bool rc = option(OPT_RCQUOTES);
  int c = mSrc.next_char();
  // Blanks, newlines (as between any parts of a condition), a comment and a
  // backslash-newline, before it.
  for (;;) {
    if (c == ' ' or c == '\t' or (c == '\n' and prefix.empty())) {
      c = mSrc.next_char();
    } else if (c == '\\' and prefix.empty() and next_is(mSrc, '\n')) {
      mSrc.next_char();
      c = mSrc.next_char();
    } else if (c == '#' and prefix.empty() and (mFlags & LEX_SKIPCOMMENTS)) {
      while ((c = mSrc.next_char()) != -1 and c != '\n') {}
    } else {
      break;
    }
  }
  if (c == -1) return s::nullopt;
  // (`2>` is a token of its own: see read_word.)
  if (prefix.empty() and s::isdigit(static_cast<unsigned char>(c))) {
    int  n  = mSrc.next_char();
    bool op = (n == '<' or n == '>') and not next_is(mSrc, '(');
    mSrc.unget(n);
    if (op and not (n == '<' and numeric_range_follows(mSrc))) {
      mSrc.unget(c);
      return s::nullopt;
    }
  }
  // Its span: a word of its own, or with a `(` taken as a token before it.
  bool joined = not prefix.empty();
  s::size_t begin = mSrc.pos() - 1;
  bool from_alias = mSrc.in_alias();
  mTokAliases    = mSrc.current_aliases();
  mTokAfterBlank = mSrc.take_blank_flag();
  str text = s::move(prefix);
  int depth = text.empty() ? 0 : 1;
  int braces = 0;               // unquoted `{` not closed yet
  bool stray_brace = false;     // it ends in a `}` that closes none
  for (; c != -1; c = mSrc.next_char()) {
    if (depth == 0 and (c == ' ' or c == '\t' or c == '\n' or c == ')' or c == '|'
                        or c == ';' or c == '&')) {
      mSrc.unget(c);
      break;
    }
    // (`()` is a token of its own, even in a group.)
    if (c == '(' and next_is(mSrc, ')')) {
      mSrc.unget(c);
      break;
    }
    // (These end the word in a group too, as in read_word.  At its start
    // `=(` is a process substitution.)
    bool procsubst = c == '=' and text.empty() and next_is(mSrc, '(');
    if (c == ';' or c == '&' or c == '<' or c == '>' or procsubst) {
      if (c == '<' and read_numeric_range(mSrc, text)) {
        stray_brace = false;
        continue;
      }
      if (c == ';' or c == '&' or not next_is(mSrc, '(')) {
        mSrc.unget(c);
        break;
      }
      text += static_cast<char>(c);
      text += static_cast<char>(mSrc.next_char());
      if (not read_cmdsubst(mSrc, text, true)) { note_unclosed('('); break; }
      stray_brace = false;
      continue;
    }
    text += static_cast<char>(c);
    stray_brace = false;
    if (c == '(') {
      ++depth;
    } else if (c == ')') {
      --depth;
    } else if (c == '{') {
      ++braces;
    } else if (c == '}') {
      if (braces > 0) --braces;
      else            stray_brace = text.size() > 1;
    } else if (c == '\\') {
      int n = mSrc.next_char();
      if (n == -1) { mIncomplete = true; break; }
      text += static_cast<char>(n);
    } else if (c == '\'') {
      int q;
      do {
        while ((q = mSrc.next_char()) != -1 and q != '\'') text += static_cast<char>(q);
        if (q != -1) text += '\'';
      } while (q != -1 and rc_quote(mSrc, text, rc));
      if (q == -1) { note_unclosed('\''); break; }
    } else if (c == '"') {
      if (not slurp_dquote(mSrc, text)) { note_unclosed('"'); break; }
    } else if (c == '`') {
      if (not slurp_backquote(mSrc, text)) { note_unclosed('`'); break; }
    } else if (c == '$') {
      int n = mSrc.next_char();
      if (n == '(' or n == '{') {
        text += static_cast<char>(n);
        bool closed = n == '(' ? read_dollar_paren(mSrc, text, true)
                               : slurp_nested(mSrc, text, static_cast<char>(n), close_of(n),
                                              false, false, rc);
        if (not closed) {
          note_unclosed('(');
          break;
        }
      } else {
        mSrc.unget(n);
      }
    }
  }
  if (text.empty()) return s::nullopt;
  // (A token of its own, as in read_word.)
  if (stray_brace and depth == 0 and not option(OPT_IGNOREBRACES)) {
    text.pop_back();
    mSrc.unget('}');
  }
  if (c == -1 and depth > 0) mIncomplete = true;
  if (mIncomplete) note_word_error(text);
  if (mSpans and not from_alias) {
    if (joined and not mSpans->empty()) mSpans->back().second = mSrc.pos();
    else                               mSpans->emplace_back(begin, mSrc.pos());
  }
  return text;
}

LexToken Lexer::read_word(int first_char, str prefix, int parens) {
  bool rc = option(OPT_RCQUOTES);
  str  text      = s::move(prefix);
  int  c         = first_char;
  int  ln        = mSrc.line();
  bool in_single = false;
  bool in_double = false;
  bool all_digits_so_far =
      text.empty() and s::isdigit(static_cast<unsigned char>(first_char)) != 0;
  int  braces = 0;   // unquoted `{` of the word not closed yet
  ReadCmd quotes;    // the quote the word is in
  // CSH_JUNKIE_QUOTES: a quote doesn't run over a newline, unless the
  // newline is escaped (zsh's gettokstr and dquote_parse).
  bool csh_quotes = option(OPT_CSHJUNKIEQUOTES);
  // (Under LEX_ACTIVE the word so far, ending before the newline.)
  auto unmatched  = [&](char q) {
    if (mFlags & LEX_ACTIVE) return LexToken{TokType::TK_WORD, text, ln};
    return LexToken{TokType::TK_LEXERR, str(1, q), ln};
  };
  // A `{name}` in front of a redirection; a word under IGNORE_BRACES.
  auto varid = [&](strv w) {
    return is_varid(w, wide_idents()) and not option(OPT_IGNOREBRACES);
  };
  // The word's first `=` out of quotes, in `text`.
  s::size_t eq_at = str::npos;
  const bool assigning = assign_pos();
  for (;;) {
    if (c == -1) break;
    if (c == '\n' and (in_single or in_double) and csh_quotes) {
      if (not in_single or text.empty() or text.back() != '\\') {
        mSrc.unget(c);
        return unmatched(in_single ? '\'' : '"');
      }
      text.pop_back();   // an escaped newline in '…' is the newline
    }
    if (not in_single and not in_double) {
      // Fd prefix: `2>`, `0<foo` etc.  When the word so far is one digit
      // and the next character is a redirection operator, hand the whole
      // lot over to read_redir and bake the fd into the token text.  As in
      // zsh, `12>f` is the word `12` and a redirection.  So is
      // `{name}>file`: the fd goes into $name.  A process substitution
      // after them is part of the word (`2<(cmd)`, `{a}<(cmd)`): zsh's
      // lexer reads `<(` on in a word.  `2<1-3>` is one word, a pattern
      // (its isnumglob).
      auto number_glob = [&] {
        mSrc.unget(c);
        bool found = numeric_range_follows(mSrc);
        mSrc.next_char();
        return found;
      };
      if ((c == '<' or c == '>')
          and ((all_digits_so_far and text.size() == 1
                and not (c == '<' and number_glob()))
               or (not (mFlags & LEX_COND) and varid(text)))
          and not next_is(mSrc, '(')) {
        LexToken redir = read_redir(c);
        // (No redirections in [[ ]]: `2>` is its `>`, as zsh's par_cond_2
        // doesn't look at the fd.)
        if (mFlags & LEX_COND) {
          if (redir.text.size() == 1) redir.type = TokType::TK_WORD;
          return redir;
        }
        redir.text = text + redir.text;
        return redir;
      }
      // Blanks may come between (zsh's par_simple takes a `{name}` word
      // before a redirection with no fd); `{name} <(cmd)` is a word and a
      // process substitution.
      if ((c == ' ' or c == '\t') and not (mFlags & LEX_COND) and varid(text)) {
        str ahead(1, static_cast<char>(c));
        int n = mSrc.next_char();
        while (n == ' ' or n == '\t') {
          ahead += static_cast<char>(n);
          n = mSrc.next_char();
        }
        int after = (n == '<' or n == '>' or n == '&') ? mSrc.next_char() : -1;
        bool redir = ((n == '<' or n == '>') and after != '(') or (n == '&' and after == '>');
        if (after != -1) mSrc.unget(after);
        if (redir) {
          LexToken r = read_redir(n);
          r.text = text + r.text;
          return r;
        }
        if (n != -1) ahead += static_cast<char>(n);
        mSrc.push_back_text(s::move(ahead));
        break;
      }
      // (`{name}&>file` too.)
      if (c == '&' and not (mFlags & LEX_COND) and varid(text)) {
        int n = mSrc.next_char();
        mSrc.unget(n);
        if (n == '>') {
          LexToken redir = read_redir(c);
          redir.text = text + redir.text;
          return redir;
        }
      }
      // `=(` at the start of a word is zsh's =(cmd) substitution: a token
      // of its own, unless more of the word follows (`=(cmd)x`, a glob
      // qualifier `=(cmd)(:t)`).
      if (text == "=" and c == '(') {
        text += '(';
        if (not read_cmdsubst(mSrc, text, true)) note_unclosed('(');
        bool group = group_follows(mSrc);
        c = mSrc.next_char();
        if (c == -1 or (is_word_break(c) and not group)) {
          mSrc.unget(c);
          return {TokType::TK_REDIR, text, ln};
        }
        all_digits_so_far = false;
        continue;
      }
      // So is one that is an assignment's value (`x==(cmd)`).
      if (c == '(' and parens == 0 and assigning and text.ends_with("==")
          and is_assignment_prefix(strv(text).substr(0, text.size() - 1), wide_idents())) {
        text += '(';
        if (not read_cmdsubst(mSrc, text, true)) note_unclosed('(');
        c = mSrc.next_char();
        continue;
      }
      // `<(…)` or `>(…)` after other text is a process substitution in
      // the word (`--file=<(cmd)`, in `[[ ]]` too), which the expansion
      // runs in place.
      if ((c == '<' or c == '>') and not text.empty()) {
        int n = mSrc.next_char();
        if (n == '(') {
          text += static_cast<char>(c);
          text += '(';
          if (not read_cmdsubst(mSrc, text, true)) note_unclosed('(');
          all_digits_so_far = false;
          c = mSrc.next_char();
          continue;
        }
        mSrc.unget(n);
      }
      // `name[sub]=value`: the subscript up to its `]`, as one piece.
      if (c == '[' and parens == 0 and text != "+"
          and is_assignment_prefix(text + '=', wide_idents())
          and not (mFlags & LEX_COND)
          and read_assign_subscript(mSrc, text, parens,
                                    option(OPT_SHGLOB) and not option(OPT_KSH_GLOB))) {
        all_digits_so_far = false;
        c = mSrc.next_char();
        continue;
      }
      // `name=(…)` is an array assignment, and inside a word `(…)` is a
      // glob group or qualifier (`*.(c|h)`, `*(.)`).  `name()` is left
      // alone: it is a function definition.
      // Under SH_GLOB (without KSH_GLOB) a `(` ends the word instead
      // (zsh's gettokstr).
      if (c == '(' and not text.empty()) {
        if (parens == 0 and assigning and is_assignment_prefix(text, wide_idents())) {
          // An array assignment the input ends in goes on on the next line.
          text += '(';
          // (A comment right after it, `x=(# …`.)
          if ((mFlags & LEX_SKIPCOMMENTS) and next_is(mSrc, '#')) {
            for (c = mSrc.next_char(); c != -1 and c != '\n';) c = mSrc.next_char();
            mSrc.unget(c);
          }
          ReadCmd cs{CS_ARRAY};
          bool aliased = mExpands and mAliasExpand
                     and (mAliases->globals or mSrc.blank_end_ahead());
          if (stack_low() or not (aliased ? read_array(text)
                                          : slurp_nested_at(mSrc, text, '(', ')', not mNoComments,
                                                            false, rc, 1, true)))
            note_unclosed('=');
          // Its `)` ends the word whatever follows (`a=(x)b=y`): zsh's
          // ENVARRAY and OUTPAR.
          return {TokType::TK_WORD, text, ln};
        }
        if ((not option(OPT_SHGLOB) or option(OPT_KSH_GLOB)) and not next_is(mSrc, ')')) {
          ++parens;
          text += '(';
          all_digits_so_far = false;
          c = mSrc.next_char();
          continue;
        }
      }
      if (c == '<' and not text.empty() and read_numeric_range(mSrc, text)) {
        all_digits_so_far = false;
        c = mSrc.next_char();
        continue;
      }
      // In a group blanks, newlines and `|` are the word's; `;`, `&`, `<`
      // and `>` end the word there too, the group left open (LX2_BREAK).
      bool in_group = parens > 0 and strv(" \t\n|)").find(static_cast<char>(c)) != strv::npos;
      if (in_group and c == ')') --parens;
      if (is_word_break(c) and not in_group) {
        mSrc.unget(c);
        break;
      }
    }
    if (not in_single) {
      // Substitutions are one unit of the word, whatever they contain.
      if (c == '$') {
        // (zsh's lexer drops every one after it, the first in
        // LX2_STRING, the rest as all others.)
        while (not in_double and drop_continuation(mSrc)) {}
        int n = mSrc.next_char();
        if (n == '(' or n == '{' or n == '[') {
          text += '$';
          text += static_cast<char>(n);
          if (n == '(' and not in_double) (void)drop_continuation(mSrc);
          // (In (z)'s words, LEX_ACTIVE, comments only with (Z:c:).)
          bool comments = not (mFlags & LEX_ACTIVE) or (mFlags & LEX_SKIPCOMMENTS);
          ReadCmd sub;   // (read_dollar_paren pushes its own)
          if (n != '(') sub.push(subst_state(n));
          if (n == '(' ? not read_dollar_paren(mSrc, text, comments)
                       : not slurp_nested(mSrc, text, static_cast<char>(n), close_of(n), false,
                                          in_double and n == '{', rc))
            note_unclosed('(');
          all_digits_so_far = false;
          c = mSrc.next_char();
          continue;
        }
        if (n == '$' and in_double) {   // (`"$$("` opens nothing)
          text += "$$";
          all_digits_so_far = false;
          c = mSrc.next_char();
          continue;
        }
        if (n == '\'' and not in_double) {
          // $'…' — C-style escapes; `\'` does not end it.
          text += "$'";
          ReadCmd quote{CS_QUOTE};
          bool closed = false;
          for (int q; (q = mSrc.next_char()) != -1;) {
            if (q == '\n' and csh_quotes) {
              mSrc.unget(q);
              return unmatched('\'');
            }
            text += static_cast<char>(q);
            if (q == '\'') {
              closed = true;
              break;
            }
            if (q == '\\') {
              int e = mSrc.next_char();
              if (e == -1) break;
              text += static_cast<char>(e);
            }
          }
          // Unclosed, it goes on over the next line (zsh's `dquote>`).
          if (not closed) note_unclosed('\'');
          all_digits_so_far = false;
          c = mSrc.next_char();
          continue;
        }
        mSrc.unget(n);
      } else if (c == '`') {
        text += '`';
        // Unclosed, it goes on over the next line (zsh's `bquote>`).
        if (not slurp_backquote(mSrc, text, csh_quotes)) {
          if (csh_quotes) return unmatched('`');
          note_unclosed('`');
        }
        all_digits_so_far = false;
        c = mSrc.next_char();
        continue;
      }
    }
    if (not s::isdigit(static_cast<unsigned char>(c))) all_digits_so_far = false;
    // A `}` that closes no `{` of the word and ends it is a token of its
    // own, so `echo x}` ends the brace group it is in, as in zsh (and `[[ a <
    // b} ]]` is an error).  (Not under IGNORE_BRACES.)
    if (not in_single and not in_double and not option(OPT_IGNOREBRACES)) {
      if (c == '{') ++braces;
      if (c == '=' and eq_at == str::npos) eq_at = text.size();
      if (c == '}') {
        if (braces > 0) {
          --braces;
        } else if (not text.empty()) {
          int n = mSrc.next_char();
          mSrc.unget(n);
          // (Not before a group: `a}(x)` is one word, as `}(x)` is; nor
          // before a process substitution, which goes on the word: `a}<(x)`.)
          // It always stays in an assignment (zsh's ENVSTRING), and in a
          // group's word before what goes on there, and at the input's end
          // for (z).
          bool stays = (assigning and eq_at != str::npos
                        and is_assignment_prefix(strv(text).substr(0, eq_at + 1), wide_idents()))
              or (parens > 0
                  and ((n == -1 ? (mFlags & LEX_ACTIVE) != 0
                                : strv(" \t\n|)").find(static_cast<char>(n)) != strv::npos)
                       or numeric_range_follows(mSrc)));
          if (not stays and (n == -1 or (is_word_break(n) and not group_follows(mSrc)
                                            and not procsubst_follows(mSrc)))) {
            mSrc.unget(c);
            // (`}}` is two of them.)
            if (text == "}" and not reserved_word_disabled("}"))
              return {TokType::TK_RBRACE, text, ln};
            break;
          }
        }
      }
    }
    if (c == '\'' and not in_double) {
      // RC_QUOTES: `''` inside '…' is a quote in it.
      if (in_single and rc and next_is(mSrc, '\'')) {
        (void)mSrc.next_char();
        text += "'\\''";
        c = mSrc.next_char();
        continue;
      }
      in_single = not in_single;
      if (in_single) quotes.push(CS_QUOTE);
      else           quotes.pop();
    }
    if (c == '"' and not in_single) {
      in_double = not in_double;
      if (in_double) quotes.push(CS_DQUOTE);
      else           quotes.pop();
    }
    if (c == '\\' and not in_single) {
      text += static_cast<char>(c);
      c = mSrc.next_char();
      // In "…" an escaped newline is one (CSH_JUNKIE_QUOTES).
      if (c == '\n' and in_double and csh_quotes) text.pop_back();
      // At the end of the input the backslash is dropped, as zsh's; a
      // word of it alone stays, empty (`echo a \` gives `a` and an empty word).
      if (c == -1) {
        mIncomplete = true;
        text.pop_back();
        if (text.empty()) text = "''";
      } else {
        text += static_cast<char>(c);
      }
      // A backslash-newline at the end of the input: the word goes on on
      // the next line.
      int n = mSrc.next_char();
      if (c == '\n' and n == -1) mIncomplete = true;
      c = n;
      continue;
    }
    text += static_cast<char>(c);
    c = mSrc.next_char();
  }
  if (in_single or in_double)         note_unclosed(in_single ? '\'' : '"');
  else if (parens > 0 and c == -1)    mIncomplete = true;
  if (not text.empty() and is_keyword(text)) {
    for (auto* k = KEYWORDS; k->word; ++k)
      if (text == k->word) return {k->type, text, ln};
  }
  return {TokType::TK_WORD, text, ln};
}

// The operators: `<`, `<<`, `<<-`, `<<<`, `<>`, `<&`, `<(…)`, `>`, `>>`,
// `>&`, `>>&`, `>(…)`, `&>` and `&>>`.  Those that write may end in `|` or
// `!` (`>|`, `>>!`, `&>|`, `>&!`), which ignores NO_CLOBBER; the token
// spells both `|`.
LexToken Lexer::read_redir(int first_char) {
  str text(1, static_cast<char>(first_char));
  auto take = [&](char want) {
    int n = mSrc.next_char();
    if (n == want) { text += want; return true; }
    mSrc.unget(n);
    return false;
  };
  auto clobber = [&] {
    int n = mSrc.next_char();
    if (n == '|' or n == '!') text += '|';
    else                      mSrc.unget(n);
  };
  if (first_char == '&') {
    take('>');
    take('>');
    clobber();
  } else if (first_char == '<') {
    if (take('<')) {
      // `<<(cmd)` is `<` and `<(cmd)`, as zsh's gettok reads it.
      int n = mSrc.next_char();
      if (n == '(') {
        mSrc.push_back_text("<(");
        return {TokType::TK_REDIR, "<", mSrc.line()};
      }
      mSrc.unget(n);
      if (not take('-')) take('<');
    } else if (not take('>') and not take('&') and take('(')) {
      if (not read_cmdsubst(mSrc, text, true)) note_unclosed('(');
    }
  } else if (take('(')) {
    if (not read_cmdsubst(mSrc, text, true)) note_unclosed('(');
  } else if (take('>')) {
    // `>>(cmd)` is `>` and `>(cmd)`, as zsh's gettok reads it.
    int n = mSrc.next_char();
    if (n == '(') {
      mSrc.push_back_text(">(");
      return {TokType::TK_REDIR, ">", mSrc.line()};
    }
    mSrc.unget(n);
    take('&');
    clobber();
  } else {
    take('&');
    clobber();
  }
  return {TokType::TK_REDIR, text, mSrc.line()};
}

}  // namespace jfsh
