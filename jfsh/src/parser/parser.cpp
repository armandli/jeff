// Parser::par_cond_primary in this file (the word rules of `[[ ]]`
// conditions) is derived from zsh 5.9's par_cond_2, par_cond_double,
// par_cond_triple and par_cond_multi (Src/parse.c), and par_if,
// par_for_words, par_loop_body, par_case's braces and par_funcdef's words
// from its par_if, par_for, par_while, par_case and par_funcdef, and the
// cmdstack entries pushed while parsing (ReadCmd) from the cmdpush calls of
// its par_sublist, par_pline, par_cmd, par_if, par_subsh and par_simple;
// the rest of the file is not.  zsh's copyright and licence:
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

#include <jfsh/parser/parser.h>

#include <cctype>
#include <cstdlib>
#include <cstring>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/utf8.h>
#include <jfsh/glob/pattern_syntax.h>
#include <jfsh/lexer/input.h>

namespace jfsh {

static bool is_reserved_word(TokType t) noexcept;
static s::pair<int, str> split_redir_token(const str& text);

Result<ProgRef> Parser::parse() {
  auto prog = s::make_shared<CompiledProgram>();
  prog->sh_glob = mLex.option(OPT_SHGLOB);
  mProg  = prog.get();
  mError = {};
  mIncomplete = false;
  mNull = false;
  mBodyLine = false;
  mBody = nullptr;
  mRedirMoves.clear();
  mTooLarge = false;
  bool ok = par_list();
  if (ok and (not at(TokType::TK_EOF) or mLex.word_error())) ok = error_near(mLex.peek());
  if (ok and mTooLarge) {
    error("program too large");
    ok = false;
  }
  if (not ok and mError.message.empty()) error_near(mLex.peek());
  if (not ok) {
    mProg = nullptr;
    mPendingHeredocs.clear();
    return s::unexpected(mError);
  }
  auto bodies = mLex.take_heredocs();
  for (s::size_t i = 0; i < mPendingHeredocs.size() and i < bodies.size(); ++i)
    prog->strs[mPendingHeredocs[i]] += bodies[i];
  mPendingHeredocs.clear();
  apply_redir_moves();
  emit(make_wc(WC_END, 0));
  mProg = nullptr;
  return prog;
}

Lexer::Cmdsubst Parser::parse_cmdsubst() {
  auto prog = s::make_shared<CompiledProgram>();
  mProg = prog.get();
  bool listed = par_list();
  bool ok = listed and at(TokType::TK_RPAREN) and not mLex.word_error() and not mTooLarge;
  mProg = nullptr;
  mPendingHeredocs.clear();
  if (ok) return Lexer::Cmdsubst::PARSED;
  // One nested in it that doesn't parse took the rest of the input, or
  // the input ended: the error of a command the input ended in (`parse
  // error near `in'`) or of a word (`unmatched "`), or of the nested one,
  // but for naming its word, which only the outermost does.
  bool failed = mLex.cmdsubst_failed();
  if (failed or mIncomplete or mLex.incomplete() or mLex.peek().is_eof()) {
    if (mLex.cmdsubst_noted()) {
      mError = *mLex.word_error();
      auto nl = mError.message.rfind('\n');
      s::size_t from = nl == str::npos ? 0 : nl + 1;
      if (strv(mError.message).substr(from).starts_with("parse error near"))
        mError.message.resize(nl == str::npos ? 0 : nl);
      if (mError.inner_line >= 0) mError.code = s::exchange(mError.inner_line, -1);
    } else if (listed or mError.message.empty()) {
      mError = mLex.word_error() ? *mLex.word_error() : ShellError{};
    }
    return failed ? Lexer::Cmdsubst::BAD : Lexer::Cmdsubst::ENDED;
  }
  if (mError.message.empty()) error_near(mLex.peek());
  return Lexer::Cmdsubst::BAD;
}

namespace {

Lexer::Cmdsubst parse_cmdsubst(const Lexer& outer, InputSource& src, bool comments,
                               str& unread, ShellError& error, bool& nested) {
  Lexer lex{src};
  lex.set_options(outer.options());
  lex.set_alias_expansion(outer.alias_expansion());
  if (comments) lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex};
  parser.set_aliases(outer.aliases());
  auto r = parser.parse_cmdsubst();
  unread = lex.take_unread();
  if (r != Lexer::Cmdsubst::PARSED) error = parser.error();
  nested = lex.cmdsubst_failed();
  return r;
}

// Installed for every lexer, so that it reads a `$(…)` as zsh does.
const bool CMDSUBST_PARSER_SET = (Lexer::set_cmdsubst_parser(&parse_cmdsubst), true);

}  // namespace

namespace {

// The lexer reads with `flag` too while this lasts.
struct LexScope {
  LexScope(Lexer& lexer, LexFlags flag) : lex{lexer} {
    lex.push_state(static_cast<LexFlags>(lex.state() | flag));
  }
  ~LexScope() { lex.pop_state(); }
  LexScope(const LexScope&) = delete;
  LexScope& operator=(const LexScope&) = delete;

  Lexer& lex;
};

}  // namespace

s::size_t cmdsubst_close(strv text) {
  // The same text is looked at again each time its word is expanded (a
  // loop's): the last few answers are kept.
  struct Known {
    str       text;
    s::size_t close;
  };
  static constexpr s::size_t KEPT = 8;
  thread_local vec<Known> known;
  thread_local s::size_t next = 0;
  for (const auto& k : known)
    if (k.text == text) return k.close;
  StringInputSource in{str(text)};
  Lexer lex{in};
  lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex};
  s::size_t close = parser.parse_cmdsubst() == Lexer::Cmdsubst::PARSED ? lex.pos() - 1 : strv::npos;
  if (known.size() < KEPT) known.push_back({str(text), close});
  else known[next++ % KEPT] = {str(text), close};
  return close;
}

Result<ProgRef> Parser::parse_line() {
  auto prog = s::make_shared<CompiledProgram>();
  prog->sh_glob = mLex.option(OPT_SHGLOB);
  mProg  = prog.get();
  mError = {};
  mIncomplete = false;
  mNull = false;
  mBodyLine = false;
  mBody = nullptr;
  mRedirMoves.clear();
  mLineMode = true;
  mTooLarge = false;
  // A line of only `;` is an empty command, as in zsh.
  while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  bool ok = at(TokType::TK_EOF) or par_list1();
  mLineMode = false;
  if (ok and ((not at(TokType::TK_EOF) and not at(TokType::TK_NEWLINE)) or mLex.word_error()))
    ok = error_near(mLex.peek());
  if (ok and mTooLarge) {
    error("program too large");
    ok = false;
  }
  if (not ok and mError.message.empty()) error_near(mLex.peek());
  if (not ok) {
    mProg = nullptr;
    mPendingHeredocs.clear();
    return s::unexpected(mError);
  }
  // The newline that ended the line reads the here-document bodies.
  if (at(TokType::TK_NEWLINE)) mLex.consume();
  auto bodies = mLex.take_heredocs();
  for (s::size_t i = 0; i < mPendingHeredocs.size() and i < bodies.size(); ++i)
    prog->strs[mPendingHeredocs[i]] += bodies[i];
  mPendingHeredocs.clear();
  apply_redir_moves();
  emit(make_wc(WC_END, 0));
  mProg = nullptr;
  return prog;
}

namespace {

// A suffix alias among a token's aliases: its suffix after a NUL, which no
// regular alias's name holds (zsh's names are C strings).
constexpr char SUFFIX_KEY_MARK = '\0';
str suffix_alias_key(const str& suffix) { return str(1, SUFFIX_KEY_MARK) + suffix; }

}  // namespace

bool Parser::expand_alias(bool cmdpos, bool after_blank) {
  if (not mAliases or not mLex.alias_expansion()) return false;
  const LexToken& tok = mLex.peek();
  // A word (a reserved one or `!` too) is looked up in command position;
  // a separator or pipe, which zsh's lexer looks up by its text, only as a
  // global alias or after an alias ending in a space (zsh's exalias).
  bool word = tok.type == TokType::TK_WORD or is_reserved_word(tok.type)
           or tok.type == TokType::TK_LBRACE or tok.type == TokType::TK_RBRACE
           or tok.type == TokType::TK_BANG;
  bool op = (tok.type >= TokType::TK_SEMI and tok.type <= TokType::TK_PIPEAMP)
         or tok.type == TokType::TK_LPAREN or tok.type == TokType::TK_RPAREN;
  if (not word and not op) return false;
  if (op) {
    cmdpos = false;
    after_blank = tok.after_alias_blank;
  }
  // A `()` (zsh's INOUTPAR, a `(` with its `)` straight after) is one
  // token, looked up as `()`.
  bool inout = tok.type == TokType::TK_LPAREN and tok.inout;
  strv name = inout ? strv("()") : strv(tok.text);
  if (name.empty()) return false;
  // In command position zsh's lexer reads a `{` starting a word as a word
  // of its own (gettokstr), so an alias for `{` applies to `{cmd`.
  str brace_rest;
  if (cmdpos and tok.type == TokType::TK_WORD and name.size() > 1 and name[0] == '{'
      and not mLex.option(OPT_IGNOREBRACES) and mAliases->regular.contains("{")) {
    brace_rest = name.substr(1);
    name = "{";
  }
  // Under POSIX_ALIASES only a plain, unquoted word that isn't a reserved
  // word is looked up (zsh's checkalias and its reswdtab).
  if (mLex.option(OPT_POSIXALIASES)) {
    static constexpr strv RESERVED[] = {
      "!", "[[", "{", "}", "case", "coproc", "declare", "do", "done", "elif", "else", "end",
      "esac", "export", "fi", "float", "for", "foreach", "function", "if", "integer", "local",
      "nocorrect", "readonly", "repeat", "select", "then", "time", "typeset", "until", "while",
    };
    if (not word or tok.type != TokType::TK_WORD or name.find_first_of("'\"\\$`") != strv::npos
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
  } else if (cmdpos and not mAliases->suffix.empty()) {
    // `file.ext` runs as `text file.ext`.
    s::size_t slash = name.rfind('/');
    s::size_t dot   = name.rfind('.');
    if (dot == strv::npos or dot == 0 or (slash != strv::npos and dot < slash + 2)
        or dot + 1 == name.size())
      return false;
    auto sfx = mAliases->suffix.find(str(name.substr(dot + 1)));
    if (sfx == mAliases->suffix.end() or in_use(suffix_alias_key(sfx->first))) return false;
    key       = suffix_alias_key(sfx->first);
    text      = sfx->second + " " + str(name);
    blank_end = sfx->second.ends_with(' ');
  } else {
    return false;
  }
  auto names = s::make_shared<vec<str>>(tok.aliases ? *tok.aliases : vec<str>{});
  names->push_back(s::move(key));
  // (A word expanded after an alias ending in a space passes that on to
  // its text's first word.)
  bool keep_blank = after_blank or (cmdpos and tok.after_alias_blank);
  mLex.consume();
  if (inout) mLex.consume();   // the `)`
  mLex.push_back_text(s::move(brace_rest));
  mLex.push_alias(s::move(text), s::move(names), blank_end, keep_blank);
  return true;
}

bool is_incomplete(strv src, bool comments, const AliasTable* aliases,
                   const OptionState* opts) {
  StringInputSource in{str(src)};
  Lexer lex{in};
  if (opts) lex.set_options(opts);
  if (comments) lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex, PARSE_MORE};
  parser.set_aliases(aliases);
  auto prog = parser.parse();
  return lex.incomplete() or lex.nested_cmdsubst_failed() or (not prog and parser.incomplete());
}

opt<str> incomplete_cmd_stack(strv src, bool comments, const AliasTable* aliases,
                              const OptionState* opts) {
  // One parse: whether `text` needs more, and the stack as it is where
  // the input first runs out.  Nothing when it is complete.
  auto read = [&](str text, bool& failed) -> opt<str> {
    str stack;
    StringInputSource in{s::move(text)};
    opt<str> at_end;
    in.on_end([&] {
      if (not at_end) at_end = stack;
    });
    Lexer lex{in};
    if (opts) lex.set_options(opts);
    if (comments) lex.push_state(LEX_SKIPCOMMENTS);
    Parser parser{lex, PARSE_MORE};
    parser.set_aliases(aliases);
    struct Kept {
      str* saved;
      ~Kept() { ReadCmdStack = saved; }
    } kept{s::exchange(ReadCmdStack, &stack)};
    auto prog = parser.parse();
    failed = not prog;
    if (not lex.incomplete() and (prog or not parser.incomplete())) return s::nullopt;
    return at_end.value_or(str{});
  };
  // With the newline that ends the line, past which zsh's lexer asks for
  // more; a line that then doesn't parse is read as is_incomplete reads
  // it (`echo a (` goes on, as zsh's lexer reads a `(` on).
  bool failed = false;
  if (auto stack = read(str(src) + '\n', failed)) return stack;
  if (not failed) return s::nullopt;
  return read(str(src), failed);
}

Result<ProgRef> Parser::parse_string(strv src) {
  StringInputSource in{str(src)};
  Lexer lex{in};
  lex.set_options(mLex.options());
  lex.push_state(LEX_SKIPCOMMENTS);
  Parser p{lex, mFlags};
  return p.parse();
}

s::size_t Parser::emit(WordCode w) {
  s::size_t pos = mProg->prog.size();
  mProg->prog.push_back(w);
  mProg->line_map.push_back(static_cast<s::uint32_t>(mLex.line()));
  return pos;
}

s::size_t Parser::emit_str(str s) {
  s::size_t idx = mProg->strs.size();
  mProg->strs.push_back(s::move(s));
  emit(make_wc(WC_STRING, static_cast<WordCode>(idx)));
  return idx;
}

// Words emitted since the instruction at addr: a construct's skip.  The
// narrowest skip field is a sublist's; every other skip is at most one more
// than the sublist around it, so one too long for that makes the program
// too large (parse() refuses it rather than miscompile it).
WordCode Parser::words_after(s::size_t addr) {
  s::size_t n = mProg->prog.size() - addr - 1;
  if (n > MAX_SKIP) mTooLarge = true;
  return static_cast<WordCode>(n);
}

// Reserved words are only reserved in command position; anywhere else
// (`echo done`, `git log --until …`) they are ordinary words.
static bool is_reserved_word(TokType t) noexcept {
  return (t >= TokType::TK_IF and t <= TokType::TK_ALWAYS)
      or t == TokType::TK_BANG;
}

bool Parser::at_word() const noexcept {
  return at(TokType::TK_WORD) or is_reserved_word(mLex.peek().type);
}

bool Parser::expect(TokType t) {
  if (eat(t)) return true;
  return error_near(mLex.peek());
}

// `<(…)`, `>(…)` or `=(…)`: process substitution, which the lexer returns
// as a redirection token holding the whole command.
static bool is_procsubst(strv text) noexcept {
  return text.size() >= 2 and text.back() == ')'
     and (text.starts_with("<(") or text.starts_with(">(")
          or text.starts_with("=("));
}

bool Parser::at_list_word() const noexcept {
  return at_word() or (at(TokType::TK_REDIR) and is_procsubst(mLex.peek().text));
}

bool Parser::at_close_brace_word() const noexcept {
  return at(TokType::TK_RBRACE)
     and (mLex.option(OPT_IGNOREBRACES) or mLex.option(OPT_IGNORECLOSEBRACES));
}

// Tokens that end a list: end of input, or the closing word of whatever
// compound command the list is the body of.
bool Parser::at_list_terminator() const noexcept {
  switch (mLex.peek().type) {
    case TokType::TK_EOF:
    case TokType::TK_RBRACE:  case TokType::TK_RPAREN:
    case TokType::TK_THEN:    case TokType::TK_ELIF:
    case TokType::TK_ELSE:    case TokType::TK_FI:
    case TokType::TK_DO:      case TokType::TK_DONE:
    case TokType::TK_ESAC:    case TokType::TK_DSEMI:
    case TokType::TK_END:
    case TokType::TK_SEMIAMP: case TokType::TK_SEMIBAR:
      return true;
    default:
      return false;
  }
}

// A token no command starts with: zsh's par_cmd finds nothing there.
static bool starts_no_command(TokType t) noexcept {
  switch (t) {
    case TokType::TK_BANG:    case TokType::TK_COPROC:   case TokType::TK_PIPE:
    case TokType::TK_PIPEAMP: case TokType::TK_AMPAMP:   case TokType::TK_PIPEPIPE:
    case TokType::TK_AMP:     case TokType::TK_DSEMI:    case TokType::TK_SEMIAMP:
    case TokType::TK_SEMIBAR: case TokType::TK_RPAREN:   case TokType::TK_THEN:
    case TokType::TK_ELIF:    case TokType::TK_ELSE:     case TokType::TK_FI:
    case TokType::TK_DO:      case TokType::TK_DONE:     case TokType::TK_ESAC:
    case TokType::TK_RBRACE:  case TokType::TK_EOF:
      return true;
    default:
      return false;
  }
}

bool Parser::at_list_stop() const noexcept {
  switch (mLex.peek().type) {
    // (Not `&`: zsh's par_simple has it as its error.)
    case TokType::TK_PIPE: case TokType::TK_PIPEAMP: case TokType::TK_AMPAMP:
    case TokType::TK_PIPEPIPE:
      return true;
    default:
      return at_list_terminator();
  }
}

// Where `w` has its first `(` that isn't quoted or in a `$(…)`, `${…}` or
// `$((…))`: npos for none.
static s::size_t unquoted_paren(strv w) {
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\') {
      ++i;
    } else if (c == '\'') {
      i = s::min(w.find('\'', i + 1), w.size());
    } else if (c == '"') {
      for (++i; i < w.size() and w[i] != '"'; ++i)
        if (w[i] == '\\') ++i;
    } else if (c == '$' and i + 1 < w.size() and (w[i + 1] == '(' or w[i + 1] == '{')) {
      char open = w[i + 1], close = open == '(' ? ')' : '}';
      int depth = 0;
      for (++i; i < w.size(); ++i) {
        if (w[i] == open) ++depth;
        else if (w[i] == close and --depth == 0) break;
      }
    } else if (c == '(') {
      return i;
    }
  }
  return strv::npos;
}

bool Parser::procsubst_error(const LexToken& tok) {
  // Commands that don't parse took the rest of the input: their error and
  // the word's, as the lexer noted them (zsh's skipcomm).
  if (mLex.cmdsubst_noted() and mLex.word_error()) {
    mError = *mLex.word_error();
    return false;
  }
  error("parse error near `" + tok.text + "'");
  return false;
}

bool Parser::body_error(const LexToken& tok) {
  error_near(tok);
  mError.code = mLex.line() - mLex.func_line();
  mBodyLine = true;
  return false;
}

bool Parser::cond_error(str msg) {
  error(s::move(msg));
  mError.code -= s::max(mLex.func_line(), 0);
  return false;
}

// The error at a token: its text up to a newline, cut at 20 bytes (zsh's yyerror).
static str near_message(strv text) {
  s::size_t n = s::min({text.find('\n'), text.size(), s::size_t{20}});
  if (n == 0) return "parse error";
  return "parse error near `" + str(text.substr(0, n)) + (n == 20 ? "...'" : "'");
}

bool Parser::error_near(const LexToken& tok) {
  // A process substitution whose commands don't parse (`[[ -n <(fi) ]]`):
  // their error and the word's, as procsubst_error.
  if (tok.type == TokType::TK_REDIR and tok.text.size() >= 2 and tok.text[1] == '('
      and mLex.cmdsubst_failed())
    return procsubst_error(tok);
  mIncomplete = tok.is_eof() and not mLex.cmdsubst_failed();
  // The input ended inside a word: the lexer's error for it.
  if (tok.is_eof() and mLex.word_error()) {
    mError = *mLex.word_error();
    return false;
  }
  if (tok.type == TokType::TK_LEXERR and tok.text.empty() and mLex.word_error()) {
    mError = *mLex.word_error();   // (a here-document's: heredoc_unclosed)
    return false;
  }
  if (tok.type == TokType::TK_LEXERR) {
    // Named by the line the quote began on.
    mError = ShellError{ErrorKind::ParseError, "unmatched " + tok.text, tok.line};
    return false;
  }
  auto near = [&](strv text) { error(near_message(text)); };
  // At the end of the input zsh names the last token it read.
  if (tok.is_eof() and not mLex.last_text().empty()) near(mLex.last_text());
  else if (tok.is_eof())     error("parse error: unexpected end of input");
  else if (tok.is_newline()) error("parse error near `\\n'");
  // (`()`, zsh's INOUTPAR, is one token.)
  else                       near(tok.type == TokType::TK_LPAREN and tok.inout ? "()" : tok.text);
  return false;
}

// An empty list is allowed (`f() { }`); at the top level the token that
// stopped it is then reported by parse().
bool Parser::par_list() {
  // `then; cmd`, `do; done`: separators may start a list.
  while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  while (expand_alias(true)) {}
  if (at_list_stop()) return true;
  // A list that is only a null command is an empty one.
  bool ok = par_list1();
  mNull = false;
  return ok;
}

bool Parser::par_body() {
  if (not par_list()) return false;
  emit(make_wc(WC_END, 0));
  return true;
}

void Parser::emit_words(vec<str> words) {
  emit(make_wc(WC_WORDS, static_cast<WordCode>(words.size())));
  for (auto& w : words) emit_str(s::move(w));
}

// list := WC_LIST(flags, skip) sublist, repeated for each `;`, `&` or
// newline-separated element.
bool Parser::par_list1() {
  // parse_line stops at a newline outside any construct.
  bool top = mLineMode;
  mLineMode = false;
  opt<s::size_t> prev;   // the list element before this one
  for (;;) {
    s::size_t head = emit(make_wc_list(0, 0));
    if (not par_sublist()) return false;
    if (mNull) {
      // A null sublist ends the list where it is, its separator left for
      // the construct around to take (zsh's par_list); a script's line
      // (zsh's par_event) has no room for one.
      truncate(head);
      if (top) {
        mNull = false;
        return error_near(mLex.peek());
      }
      if (prev) {
        mNull = false;
        WordCode w = mProg->prog[*prev];
        patch(*prev, make_wc_list(wc_list_flags(w) | WC_LIST_END, wc_list_skip(w)));
      }
      return true;
    }
    WordCode flags = 0;
    bool     more  = false;
    if (top and at(TokType::TK_NEWLINE)) {
      patch(head, make_wc_list(flags | WC_LIST_END, words_after(head)));
      return true;
    }
    if (at(TokType::TK_SEMI) or at(TokType::TK_AMP) or at(TokType::TK_NEWLINE)) {
      if (at(TokType::TK_AMP)) {
        flags |= WC_LIST_ASYNC;
        if (mLex.peek().text != "&") flags |= WC_LIST_DISOWN;
      }
      mLex.consume();
      // `cmd & ;` and `a; ; b` are allowed, as in zsh: an empty command.
      while (eat(TokType::TK_SEMI)) {}
      if (top and at(TokType::TK_NEWLINE)) {
        patch(head, make_wc_list(flags | WC_LIST_END, words_after(head)));
        return true;
      }
      while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
      // In command position an alias may make the closing word (`}`, `fi`).
      while (expand_alias(true)) {}
      more = not at_list_stop();
    }
    if (not more) flags |= WC_LIST_END;
    patch(head, make_wc_list(flags, words_after(head)));
    if (not more) return true;
    prev = head;
  }
}

// sublist := WC_SUBLIST(connector | NOT, skip) pipeline, chained by && / ||.
bool Parser::par_sublist() {
  opt<s::size_t> prev;   // the element before a `&&` / `||`
  ReadCmd chain;         // one entry for each
  for (;;) {
    s::size_t head = emit(make_wc_sublist(0, 0));
    // Each element's own cmplx (zsh's par_sublist2), passed on to what
    // encloses it.
    bool outer_cmplx = s::exchange(mCmplx, false);
    // (An alias for `!`, `coproc` or `time` is expanded before they are.)
    while (expand_alias(true)) {}
    // `coproc` or `!` (zsh's par_sublist2), not both.
    WordCode flags = eat(TokType::TK_COPROC) ? WC_SUBLIST_COPROC
                   : eat(TokType::TK_BANG)   ? WC_SUBLIST_NOT : 0;
    if ((flags & WC_SUBLIST_COPROC) and at(TokType::TK_BANG)) return error_near(mLex.peek());
    // `time [!] pipeline` (zsh's par_time), the pipeline maybe left out;
    // a `time` before a `|` times nothing, the first stage of the pipeline.
    // After `coproc` it is the coprocess's command (WC_TIMED), which times
    // its pipeline itself; `time coproc pipeline` times the coprocess from
    // the shell (zsh's par_time reads a sublist2).
    WordCode timed_first = 0;
    if (not mInTime and not (flags & WC_SUBLIST_COPROC) and eat(TokType::TK_TIME)) {
      WordCode t = WC_SUBLIST_TIMED;
      if (flags == 0 and eat(TokType::TK_COPROC)) {
        flags = WC_SUBLIST_COPROC | WC_SUBLIST_TIME_COPROC;
        if (at(TokType::TK_BANG)) return error_near(mLex.peek());
      } else if (eat(TokType::TK_BANG)) {
        t |= WC_SUBLIST_TIMED_NOT;
      }
      if (not (flags & WC_SUBLIST_COPROC) and (at(TokType::TK_PIPE) or at(TokType::TK_PIPEAMP)))
        timed_first = t;
      else
        flags |= t;
    }
    if (flags & (WC_SUBLIST_NOT | WC_SUBLIST_TIMED | WC_SUBLIST_COPROC)) mCmplx = true;
    // (A timed pipeline isn't the body of `() …` itself, as zsh's par_time.)
    if (flags or timed_first) mAnonBody = false;
    // After `time` the end of the list (a newline too) leaves the pipeline
    // out.
    // So does one after `!` or `coproc` (zsh's par_sublist2).
    bool no_pline = (flags & (WC_SUBLIST_TIMED | WC_SUBLIST_NOT | WC_SUBLIST_COPROC))
                    and (at_list_terminator() or at(TokType::TK_SEMI) or at(TokType::TK_NEWLINE)
                         or at(TokType::TK_AMPAMP) or at(TokType::TK_PIPEPIPE));
    {
      struct InTime {
        bool& flag;
        bool  saved;
        ~InTime() { flag = saved; }
      } in_time{mInTime, s::exchange(mInTime, mInTime or (flags & WC_SUBLIST_TIMED))};
      if (no_pline) mNull = true;
      else if (not par_pline(timed_first)) return false;
    }
    bool cmplx = mCmplx;
    mCmplx = outer_cmplx or cmplx;
    if (mNull and (flags & WC_SUBLIST_COPROC)) {
      // `coproc` and `time coproc` with nothing after them: a pipeline of
      // no stages, which runs nothing (the coprocess there is stays).
      mNull = false;
      emit(make_wc_pipe(0, 0));
    } else if (mNull and (flags & WC_SUBLIST_TIMED_NOT)) {
      // `time !` times an empty command, negated (status 1).
      mNull = false;
      emit(make_wc_pipe(1, 0));
      emit(make_wc(WC_SIMPLE, 0));
    } else if (mNull and (flags & WC_SUBLIST_TIMED)) {
      // `time` alone times the shell: a pipeline of no stages.
      mNull = false;
      emit(make_wc_pipe(0, 0));
    } else if (mNull) {
      if (flags & WC_SUBLIST_NOT) {
        // `! nocorrect` keeps its sublist, an empty command negated
        // (status 1), as zsh's par_sublist2.
        mNull = false;
        emit(make_wc_pipe(1, 0));
        emit(make_wc(WC_SIMPLE, 0));
      } else {
        // Nothing: `a && <null>` is `a`; alone, no sublist (mNull stays).
        truncate(head);
        if (prev) {
          mNull = false;
          WordCode w = mProg->prog[*prev];
          patch(*prev, make_wc_sublist((wc_sublist_flags(w) & ~WC_SUBLIST_TYPE) | WC_SUBLIST_END,
                                       wc_sublist_skip(w)));
        }
        return true;
      }
    }
    WordCode skip = words_after(head);
    if      (at(TokType::TK_AMPAMP))   flags |= WC_SUBLIST_AND;
    else if (at(TokType::TK_PIPEPIPE)) flags |= WC_SUBLIST_OR;
    // Before `&` it is run as a job (zsh's par_sublist sets cmplx).
    if (at(TokType::TK_AMP)) mCmplx = cmplx = true;
    if (not cmplx) flags |= WC_SUBLIST_SIMPLE;
    patch(head, make_wc_sublist(flags, skip));
    if ((flags & WC_SUBLIST_TYPE) == WC_SUBLIST_END) return true;
    prev = head;
    chain.push((flags & WC_SUBLIST_TYPE) == WC_SUBLIST_OR ? CS_CMDOR : CS_CMDAND);
    mLex.consume();
    // zsh's par_sublist skips separators after `&&` and `||` (`false && ;
    // echo b` is `false && echo b`), and the end of the list there leaves
    // the rest out (`(echo a &&)`, `$(true ||)`); at the end of the input
    // more may come.
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
    while (expand_alias(true)) {}
    // (So does a token no command starts with, which zsh's par_sublist2
    // leaves to what encloses the list: `if a; then b && || c; fi`.)
    if (at_list_stop() and not (at(TokType::TK_EOF) and (mFlags & PARSE_MORE))) {
      patch(head, make_wc_sublist((flags & ~WC_SUBLIST_TYPE) | WC_SUBLIST_END, skip));
      return true;
    }
  }
}

// pipeline := WC_PIPE(count|stderr_mask) command{n}
bool Parser::par_pline(WordCode timed_first) {
  s::size_t head = emit(make_wc_pipe(0, 0));
  WordCode n           = 0;
  WordCode stderr_mask = 0;
  ReadCmd  pipes;   // one entry for each `|`
  for (;;) {
    if (timed_first) {
      if (not par_time(false, s::exchange(timed_first, 0))) return false;
    } else if (not par_cmd()) {
      return false;
    }
    // A null command (zsh's par_pline): no pipeline, or after `|` an
    // error.
    if (mNull) {
      if (n > 0) {
        mNull = false;
        return error_near(mLex.peek());
      }
      truncate(head);
      return true;
    }
    ++n;
    if (not (at(TokType::TK_PIPE) or at(TokType::TK_PIPEAMP))) break;
    mCmplx = true;   // a pipeline (zsh's par_pline)
    if (at(TokType::TK_PIPEAMP) and n - 1 < WC_DATA - WC_PIPE_COUNT_BITS)
      stderr_mask |= (1u << (n - 1));
    pipes.push(at(TokType::TK_PIPEAMP) ? CS_ERRPIPE : CS_PIPE);
    mLex.consume();
    // (A `;` too, as zsh's par_pline skips SEPER: `echo a | ; cat`.)
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  }
  patch(head, make_wc_pipe(n, stderr_mask));
  return true;
}

bool Parser::par_cmd() {
  skip_newlines();
  while (expand_alias(true)) skip_newlines();
  s::size_t start = mProg->prog.size();
  // A command's words are emitted after the lexer has read past them, so
  // its first word is tagged with the line the command starts on ($LINENO).
  auto first_line = static_cast<s::uint32_t>(mLex.peek().line);
  auto tag_line = [&](bool parsed) {
    if (parsed and start < mProg->line_map.size()) mProg->line_map[start] = first_line;
    return parsed;
  };
  // (Inside a `time` it is a word.)
  bool anon_body = s::exchange(mAnonBody, false);
  if (at(TokType::TK_TIME)) {
    if (mInTime) return tag_line(par_simple());
    return tag_line(par_time(true) and par_trailing_redirs(start));
  }
  mEndsArgPos = false;
  if (auto ok = par_compound()) {
    bool arg_pos = s::exchange(mEndsArgPos, false);
    if (not *ok) return false;
    // The body of `() …`: a process substitution after it is the first
    // argument, a `(` too where zsh's lexer is out of command position.
    if (anon_body and arg_pos) return tag_line(par_trailing_redirs(start, nullptr, true));
    return tag_line(par_trailing_redirs(start, nullptr, false, anon_body));
  }
  return tag_line(par_simple());
}

// The compound command at the current token, without its trailing
// redirections; nothing (and nothing read) when it starts a simple one.
opt<bool> Parser::par_compound() {
  switch (mLex.peek().type) {
    case TokType::TK_IF:       return par_if();
    case TokType::TK_WHILE:
    case TokType::TK_UNTIL:    return par_while();
    case TokType::TK_FOR:      return par_for();
    case TokType::TK_FOREACH:  return par_foreach();
    case TokType::TK_CASE:     return par_case();
    case TokType::TK_SELECT:   return par_select();
    case TokType::TK_REPEAT:   return par_repeat();
    case TokType::TK_LPAREN:   return par_subsh();
    case TokType::TK_LBRACE:   return par_cursh();
    case TokType::TK_FUNCTION: return par_funcdef();
    case TokType::TK_DLPAREN:  return par_arith();
    case TokType::TK_WORD:
      // `{cmd …}`: in command position a `{` opens a group even with the
      // word stuck to it, as in zsh.
      if (split_open_brace()) return par_cursh(true);
      if (mLex.peek().text == "[[" and not Lexer::reserved_word_disabled("[[")) return par_cond();
      return s::nullopt;
    // (`{name}>file` too: the group runs `name`.)
    case TokType::TK_REDIR:
      if (split_open_brace()) return par_cursh(true);
      return s::nullopt;
    default:
      return s::nullopt;
  }
}

bool Parser::par_time(bool consume, WordCode flags) {
  if (consume) {
    mLex.consume();   // time
    flags = WC_SUBLIST_TIMED | (eat(TokType::TK_BANG) ? +WC_SUBLIST_TIMED_NOT : 0);
  }
  mCmplx = true;
  s::size_t head = emit(make_wc_cmd(WC_TIMED, 0, 0));
  s::size_t sub  = emit(make_wc_sublist(0, 0));
  bool empty = at_list_terminator() or at(TokType::TK_SEMI) or at(TokType::TK_NEWLINE)
               or at(TokType::TK_AMPAMP) or at(TokType::TK_PIPEPIPE) or at(TokType::TK_PIPE)
               or at(TokType::TK_PIPEAMP);
  if (not empty) {
    struct InTime {
      bool& flag;
      bool  saved;
      ~InTime() { flag = saved; }
    } in_time{mInTime, s::exchange(mInTime, true)};
    if (not par_pline()) return false;
    empty = s::exchange(mNull, false);
  }
  if (empty and (flags & WC_SUBLIST_TIMED_NOT)) {
    // `time !` times an empty command, negated.
    emit(make_wc_pipe(1, 0));
    emit(make_wc(WC_SIMPLE, 0));
  } else if (empty) {
    emit(make_wc_pipe(0, 0));   // the shell's times
  }
  patch(sub,  make_wc_sublist(flags | WC_SUBLIST_END, words_after(sub)));
  patch(head, make_wc_cmd(WC_TIMED, 0, words_after(head)));
  return true;
}

bool Parser::par_trailing_redirs(s::size_t start, const LeadRedirs* lead, bool arg_pos,
                                 bool args) {
  s::size_t mid = mProg->prog.size();
  if (lead) put_lead_redirs(*lead);
  // `arg_pos`: read out of command position, where `(` starts a word.
  // `args`: a process substitution ends the redirections (in zsh it is a
  // word, an argument of `() …`).
  auto at_redir = [&] {
    if (arg_pos) mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_ARGPAREN));
    bool redir = at(TokType::TK_REDIR)
             and not ((args or arg_pos) and is_procsubst(mLex.peek().text));
    if (arg_pos) mLex.pop_state();
    return redir;
  };
  while (at_redir()) {
    if (is_procsubst(mLex.peek().text)) return error_near(mLex.peek());
    // `{name}>…` is only a simple command's (zsh's par_simple): after a
    // compound command it is a word, or after a `}`, `)`, `esac`, `]]` or
    // `))`, where zsh's lexer is in command position, a `{`.
    if (mLex.peek().text.starts_with('{')) {
      LexToken near = mLex.peek();
      TokType  last = mLex.consumed();
      near.text = (last == TokType::TK_FI or last == TokType::TK_DONE or last == TokType::TK_END)
                ? near.text.substr(0, near.text.find('}') + 1) : "{";
      return error_near(near);
    }
    if (not par_redir()) return false;
  }
  if (mProg->prog.size() > mid) mRedirMoves.push_back({start, mid, mProg->prog.size()});
  return true;
}

Parser::LeadRedirs Parser::take_lead_redirs(s::size_t from) {
  LeadRedirs lead;
  lead.code.assign(mProg->prog.begin() + static_cast<s::ptrdiff_t>(from), mProg->prog.end());
  lead.lines.assign(mProg->line_map.begin() + static_cast<s::ptrdiff_t>(from),
                    mProg->line_map.end());
  truncate(from);
  return lead;
}

void Parser::put_lead_redirs(const LeadRedirs& lead) {
  mProg->prog.insert(mProg->prog.end(), lead.code.begin(), lead.code.end());
  mProg->line_map.insert(mProg->line_map.end(), lead.lines.begin(), lead.lines.end());
}

// Puts each command's trailing redirections in front of it, in one pass
// over the program.  The moves keep every construct's length, so the skip
// counts written while parsing stay right.
void Parser::apply_redir_moves() {
  if (mRedirMoves.empty()) return;
  auto& moves = mRedirMoves;
  s::stable_sort(moves.begin(), moves.end(),
                 [](const RedirMove& a, const RedirMove& b) { return a.start < b.start; });
  auto& prog  = mProg->prog;
  auto& lines = mProg->line_map;
  vec<s::size_t> skip_to(prog.size(), 0);   // a block's first word → its end
  for (const auto& m : moves) skip_to[m.mid] = m.end;
  vec<WordCode>    code;
  vec<s::uint32_t> where;
  code.reserve(prog.size());
  where.reserve(prog.size());
  s::size_t k = 0;
  for (s::size_t i = 0; i < prog.size();) {
    for (; k < moves.size() and moves[k].start == i; ++k)
      for (s::size_t j = moves[k].mid; j < moves[k].end; ++j) {
        code.push_back(prog[j]);
        where.push_back(lines[j]);
      }
    if (skip_to[i]) {
      i = skip_to[i];
      continue;
    }
    code.push_back(prog[i]);
    where.push_back(lines[i]);
    ++i;
  }
  prog  = s::move(code);
  lines = s::move(where);
  moves.clear();
}

// `NAME=value` or `NAME+=value` with an unquoted identifier before the `=`
// (with `wide` letters past ASCII too, OptionState::wide_idents()).
// Returns the length of NAME, or npos when the word is not an assignment.
// NAME is empty in `+=value` and in `[key]=value`, an error when run.
static s::size_t assignment_name_len(strv w, bool& append, bool wide) {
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

// Commands whose `name=value` arguments are assignments, expanded without
// splitting (`local x=$(cmd)`), as zsh's reserved-word typeset does.
static bool is_typeset_command(strv w) noexcept {
  return w == "typeset" or w == "local" or w == "declare" or w == "export"
      or w == "readonly" or w == "integer" or w == "float" or w == "private";
}

// An assignment word after its NAME (of length len): sets the WC_ASSIGN
// flags and the value, without the parentheses of an array.
static str assignment_value(strv word, s::size_t len,
                                    bool append, WordCode& flags) {
  str value(word.substr(len + (append ? 2 : 1)));
  flags = append ? WC_ASSIGN_APPEND : 0;
  if (value.size() >= 2 and value.front() == '(' and value.back() == ')') {
    flags |= WC_ASSIGN_ARRAY;
    value = value.substr(1, value.size() - 2);
  }
  return value;
}

// Whether an assignment's value runs a process substitution: an unquoted
// `<(` or `>(`, or `=(` at its start (zsh's par_simple looks for the Inang,
// OutangProc and Equals tokens before an Inpar).
static bool runs_procsubst(strv value) {
  if (value.starts_with("=(")) return true;
  char quote = 0;
  for (s::size_t i = 0; i + 1 < value.size(); ++i) {
    char c = value[i];
    if (quote) {
      if (c == '\\' and quote == '"') ++i;
      else if (c == quote) quote = 0;
      continue;
    }
    if (c == '\\') ++i;
    else if (c == '\'' or c == '"') quote = c;
    else if ((c == '<' or c == '>') and value[i + 1] == '(') return true;
  }
  return false;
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
[[gnu::noinline]] static opt<LexToken> array_value_error(strv value, const Lexer& outer) {
  // (Only a separator or redirection character, a `()`, a `}` or, under SH_GLOB,
  // a `{(` can make one.)
  if (value.find_first_of(";&|<>") == strv::npos and value.find("()") == strv::npos
      and not stray_brace(value)
      and not (outer.option(OPT_SHGLOB) and value.find("{(") != strv::npos))
    return s::nullopt;
  bool brace_word = outer.option(OPT_IGNOREBRACES) or outer.option(OPT_IGNORECLOSEBRACES);
  StringInputSource in{str(value)};
  Lexer lex{in};
  lex.set_options(outer.options());
  lex.set_aliases(outer.aliases());
  lex.push_state(static_cast<LexFlags>(LEX_SKIPCOMMENTS | LEX_ARGPAREN));
  for (LexToken tok; not (tok = lex.next_token()).is_eof();) {
    if (tok.is_newline() or tok.type == TokType::TK_SEMI or tok.type == TokType::TK_WORD
        or tok.type == TokType::TK_BANG or tok.type == TokType::TK_LBRACE
        or tok.type >= TokType::TK_IF or (brace_word and tok.type == TokType::TK_RBRACE))
      continue;
    if (tok.type == TokType::TK_REDIR and is_procsubst(tok.text)) continue;
    // (Named as zsh's lexer has the token: no fd, `&!` as `&|`, `()`.)
    if (tok.type == TokType::TK_REDIR) tok.text = split_redir_token(tok.text).second;
    else if (tok.text == "&!") tok.text = "&|";
    else if (tok.type == TokType::TK_LPAREN and tok.inout) tok.text = "()";
    return tok;
  }
  return s::nullopt;
}

// The tokens' spans of `text` from the lexer alone (array elements).
static vec<s::pair<s::size_t, s::size_t>> lexed_spans(strv text) {
  vec<s::pair<s::size_t, s::size_t>> spans;
  StringInputSource in{str(text)};
  Lexer lex{in};
  lex.record_spans(&spans);
  while (not lex.next_token().is_eof()) {}
  return spans;
}

// With word spans being recorded (history's HIST_REDUCE_BLANKS), an array
// assignment word, the last span, is split as zsh lexes it (ENVARRAY then
// par_nl_wordlist): `name=(`, each element, then `)`.
void Parser::split_array_span(strv text, s::size_t open) {
  auto* spans = mLex.spans();
  if (not spans or spans->empty()) return;
  auto [begin, end] = spans->back();
  // (Only a word read as written, not one an alias or a joined line made.)
  if (end - begin != text.size() or text.size() < open + 1) return;
  spans->back() = {begin, begin + open};
  for (auto [b, e] : lexed_spans(text.substr(open, text.size() - open - 1)))
    spans->emplace_back(begin + open + b, begin + open + e);
  spans->emplace_back(end - 1, end);
}

// At a `$(` in `text` (not `$((`): moves `i` to the `)` that ends it, its
// commands parsed as the lexer read them (a case pattern's `;;` and `)`
// are inside), and says so.
static bool skip_cmdsubst(strv text, s::size_t& i) {
  if (text[i] != '$' or i + 2 >= text.size() or text[i + 1] != '(' or text[i + 2] == '(')
    return false;
  s::size_t e = cmdsubst_close(text.substr(i + 2));
  if (e == strv::npos) return false;
  i += 2 + e;
  return true;
}

// Where the part of a `for (( a; b; c ))` that starts at `i` ends: at its `;`
// outside parentheses and `${…}`, as zsh's dquote_parse reads it, or the end;
// npos for an error, a bracket with no other in a "…" in a `${…}`.
static s::size_t for_part_end(strv text, s::size_t i) {
  int depth = 0, braces = 0;
  for (; i < text.size(); ++i) {
    if (skip_cmdsubst(text, i)) continue;
    char c = text[i], n = i + 1 < text.size() ? text[i + 1] : 0;
    if ((c == '\\' and n and strv("$\\`;}").find(n) != strv::npos) or (c == '$' and n == '{')) {
      if (n == '{') ++braces;
      ++i;
    } else if (braces > 0) {
      if (c == '}') --braces;
      if (c != '"') continue;
      int open[2]{};   // the parentheses and brackets
      while (++i < text.size() and text[i] != '"') {
        if (skip_cmdsubst(text, i)) continue;
        c = text[i];
        if (c == '\\' and strv("$\\`\"").find(text.substr(i + 1, 1)) != strv::npos) ++i;
        int& pairs = open[c == '[' or c == ']'];
        if (c == '(' or c == '[') ++pairs;
        else if ((c == ')' or c == ']') and --pairs < 0) return strv::npos;
      }
      if (i >= text.size() or open[0] or open[1]) return strv::npos;
    } else if (c == '(' or c == ')') {
      depth += c == '(' ? 1 : -1;
    } else if (c == ';' and depth == 0) {
      break;
    }
  }
  return s::min(i, text.size());
}

// The same for `for (( a; b; c ))`, which read_arith took as one span:
// zsh's lexer has `((`, each expression from its first non-blank up to its
// `;`, each `;`, and the last expression with the `))` after it.
void Parser::split_for_cond_span(strv text) {
  auto* spans = mLex.spans();
  if (not spans or spans->empty()) return;
  auto [begin, end] = spans->back();
  // (`((` text `))`, read as written.)
  if (end - begin != text.size() + 4) return;
  spans->back() = {begin, begin + 2};
  s::size_t at = begin + 2;
  for (s::size_t start = 0;;) {
    s::size_t i = s::min(for_part_end(text, start), text.size());
    strv part = text.substr(start, i - start);
    s::size_t lead = part.find_first_not_of(" \t\n");
    if (i == text.size()) {
      spans->emplace_back(lead == strv::npos ? end - 2 : at + start + lead, end);
      break;
    }
    // An expression runs up to its `;`, blanks before that and all.
    if (lead != strv::npos) spans->emplace_back(at + start + lead, at + i);
    spans->emplace_back(at + i, at + i + 1);
    start = i + 1;
  }
}

// simple := (assign | redir)* WC_SIMPLE(argc) WC_STRING{argc}
//         | (assign | redir)* WC_TYPESET(n) item{n}
// A word list followed by `()` is a function definition instead.
bool Parser::par_simple() {
  struct Item {
    str word;      // the name, for an assignment
    str value  = {};
    WordCode    flags  = 0;
    bool        assign = false;
  };
  vec<str>  words;
  vec<Item> items;   // typeset arguments, in order
  // zsh's `c`: cmplx before the words, which a function definition goes
  // back to (only nocorrect, an array or a redirection add to it).
  bool entry_cmplx = mCmplx;
  // The first command of a short `name()` body (BodyFrame).
  bool lead_cmd = mBody and s::exchange(mBody->lead_pending, false);
  s::size_t simple_start = mProg->prog.size();
  bool typeset = false;
  bool nocorrect = false;   // a `nocorrect` was taken
  int  nassign = 0;
  int  nredir  = 0;
  // The alias the command's words were first read from (zsh's hasalias).
  auto innermost = [](const LexToken& t) {
    return t.aliases and not t.aliases->empty() ? t.aliases->back() : str{};
  };
  str hasalias;
  // Before the command word zsh's lexer reads the `{` a word starts with
  // (`{a,b}`, the `{name}>` of a redirection) as a group's: out of place
  // after an assignment or `nocorrect` (after redirections alone it opens
  // the group, below).
  auto misplaced_brace = [&](const LexToken& t) {
    return (nassign > 0 or nocorrect) and words.empty() and not typeset and t.text.starts_with('{');
  };
  for (;;) {
    // After the command word `(` starts a glob group word.
    bool argpos = not words.empty();
    if (argpos)
      mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_ARGPAREN
                                            | (typeset ? LEX_ASSIGNARG : 0)));
    const auto& tok = mLex.peek();
    if (argpos) mLex.pop_state();
    if (hasalias.empty()) hasalias = innermost(tok);
    // Redirections may come before a compound command (zsh's par_cmd):
    // `>f { cmd }`, `2>/dev/null if …`; they stay in front of it.
    if (words.empty() and not typeset and nassign == 0 and not nocorrect and nredir > 0) {
      // (A short body's command: zsh's par_cmd read the redirections, and
      // returns whatever follows them.)
      if (lead_cmd) mBody->redirs_first = true;
      // (Those before a named function's definition are its own: par_funcdef
      // takes them.)
      if (tok.type == TokType::TK_FUNCTION) mLeadRedirs = take_lead_redirs(simple_start);
      s::size_t compound_at = mProg->prog.size();
      if (tok.type == TokType::TK_TIME and not mInTime)
        return par_time(true) and par_trailing_redirs(compound_at);
      if (auto ok = par_compound()) {
        mEndsArgPos = false;
        return *ok and par_trailing_redirs(compound_at);
      }
    }
    if (tok.type == TokType::TK_REDIR) {
      // Process substitution reads like a redirection to the lexer, but it
      // behaves like a WORD whose value is `/dev/fd/N` once the pipe is up.
      // Forward it through as an argument; the executor sets up the pipe
      // during word expansion and substitutes the path in-place.
      if (is_procsubst(tok.text)) {
        words.push_back(tok.text);
        if (typeset) items.push_back({tok.text});
        mLex.consume();
        continue;
      }
      if (misplaced_brace(tok)) return error_near({TokType::TK_LBRACE, "{", tok.line});
      if (not par_redir()) {
        // (The body's first redirection, before any word: zsh's par_cmd
        // reads it, and fails; `nocorrect` may come before it.)
        if (lead_cmd) mBody->lead_redir_failed = words.empty() and nassign == 0 and nredir == 0;
        return false;
      }
      ++nredir;
      continue;
    }
    // Aliases: the command word (after any assignments), a word after an
    // alias ending in a blank, and global aliases anywhere.
    bool after_blank = tok.after_alias_blank and not typeset;
    // `nocorrect` is a reserved word before the command word, any number
    // of times and among the assignments, as zsh's par_simple takes it.
    if (words.empty() and not typeset and tok.type == TokType::TK_WORD
        and tok.text == "nocorrect" and not Lexer::reserved_word_disabled("nocorrect")) {
      mLex.consume();
      nocorrect = true;
      mCmplx = true;
      continue;
    }
    if (expand_alias(words.empty(), after_blank)) continue;
    // `always` and `in` are no reserved words in zsh (par_subsh, par_for
    // and par_case look for the string): command words too.
    // Nor is `time` inside a `time` (mInTime).
    if (words.empty() and (tok.type == TokType::TK_ALWAYS or tok.type == TokType::TK_IN
                           or (mInTime and tok.type == TokType::TK_TIME))) {
      words.push_back(tok.text);
      if (typeset) items.push_back({tok.text});
      mLex.consume();
      continue;
    }
    if (tok.type == TokType::TK_WORD) {
      if (not mLex.option(OPT_IGNOREBRACES) and misplaced_brace(tok))
        return error_near({TokType::TK_LBRACE, "{", tok.line});
      bool append = false;
      s::size_t len = (words.empty() or typeset)
                    ? assignment_name_len(tok.text, append, mLex.wide_idents()) : strv::npos;
      if (typeset and len == 0) len = strv::npos;   // (typeset's own error)
      if (len != strv::npos) {
        WordCode flags = 0;
        str value = assignment_value(tok.text, len, append, flags);
        // An array, or a process substitution in the value, needs a job
        // (zsh's par_simple).
        if ((flags & WC_ASSIGN_ARRAY) or runs_procsubst(value)) mCmplx = true;
        // (Also one never closed, whose words are read all the same.)
        bool unclosed = not (flags & WC_ASSIGN_ARRAY) and value.starts_with('(')
                    and mLex.word_error();
        if ((flags & WC_ASSIGN_ARRAY) or unclosed) {
          if (auto bad = array_value_error(strv(value).substr(unclosed), mLex)) {
            // (On its own line: from the word's, past `name=(`, as zsh's
            // lexer reads the elements.)
            strv lead = strv(tok.text).substr(0, len + (append ? 2 : 1) + 1);
            error(near_message(bad->text));
            mError.code = tok.line + bad->line - 1
                        + static_cast<int>(s::count(lead.begin(), lead.end(), '\n'));
            // (In a short body's command, counted from the `()`.)
            if (lead_cmd and nredir == 0 and not nocorrect) {
              mError.code -= mLex.func_line();
              mBodyLine = true;
            }
            return false;
          }
          split_array_span(tok.text, len + (append ? 2 : 1) + 1);
        }
        if (typeset) {
          items.push_back({tok.text.substr(0, len), s::move(value), flags, true});
        } else {
          emit(make_wc(WC_ASSIGN, flags));
          emit_str(tok.text.substr(0, len));
          emit_str(s::move(value));
          ++nassign;
        }
      } else {
        if (words.empty() and is_typeset_command(tok.text)
            and not Lexer::reserved_word_disabled(tok.text))
          typeset = true;
        words.push_back(tok.text);
        if (typeset) items.push_back({tok.text});
      }
      mLex.consume();
      continue;
    }
    // After the command word a reserved word, or `{`, is an argument
    // (`echo done {`); `}` still ends a brace group, unless the options
    // ignore it there.
    if (not words.empty() and (is_reserved_word(tok.type) or tok.type == TokType::TK_LBRACE
                               or at_close_brace_word())) {
      words.push_back(tok.text);
      if (typeset) items.push_back({tok.text});
      mLex.consume();
      continue;
    }
    break;
  }
  // Assignments and redirections alone don't go in the background: zsh's
  // par_simple finds the `&` (`&|`, `&!`, named `&|`) where the command
  // word would be.
  if (words.empty() and (nassign > 0 or nredir > 0) and at(TokType::TK_AMP)) {
    LexToken near = mLex.peek();
    if (near.text == "&!") near.text = "&|";
    return error_near(near);
  }
  // `name ( )`; under SH_GLOB only `name()` (zsh's INOUTPAR), so the `(`
  // of `echo (a|b)` is the error.
  // Redirections before it are the function's (only redirections were
  // emitted so far: the words come at the end).
  if (at(TokType::TK_LPAREN) and not words.empty() and not typeset and nassign == 0
      and (mLex.peek().inout or not mLex.option(OPT_SHGLOB))) {
    // Without ALIAS_FUNC_DEF a name from an alias can't be defined unless
    // the `()` is the alias's too (zsh's par_simple).
    if (not hasalias.empty() and mLex.option(OPT_EXEC) and not mLex.option(OPT_ALIASFUNCDEF)
        and hasalias != innermost(mLex.peek())) {
      // (A suffix alias is named by its suffix.)
      strv shown = hasalias;
      if (shown.starts_with(SUFFIX_KEY_MARK)) shown.remove_prefix(1);
      error("defining function based on alias `" + str(shown) + "'\nparse error near `()'");
      return false;
    }
    mLex.consume();
    if (not expect(TokType::TK_RPAREN)) return false;
    ReadCmd cs{CS_FUNCDEF};   // (once it is a definition: zsh's INOUTPAR)
    mCmplx = entry_cmplx or nocorrect or nredir > 0;   // zsh's par_simple: *cmplx = c
    LeadRedirs lead = take_lead_redirs(simple_start);
    BodyOutcome child;
    if (par_funcdef_body(s::move(words), false, lead.code.empty() ? nullptr : &lead, 0,
                         lead_cmd ? &child : nullptr))
      return true;
    // (The body whose command this is learns how it failed.)
    if (lead_cmd) mBody->child = child;
    return false;
  }
  // After `nocorrect` an anonymous function (zsh's par_simple: no names).
  if (nocorrect and words.empty() and nassign == 0 and at(TokType::TK_LPAREN)
      and mLex.peek().inout) {
    mLex.consume();
    if (not expect(TokType::TK_RPAREN)) return false;
    ReadCmd cs{CS_FUNCDEF};
    return par_anon_function(false, 0);
  }
  if (words.empty() and nassign == 0 and nredir == 0) {
    if (not nocorrect) return error_near(mLex.peek());
    mNull = true;
    return true;
  }
  if (not words.empty()) mCmplx = true;   // a command word (zsh's par_simple)
  if (typeset) {
    emit(make_wc(WC_TYPESET, static_cast<WordCode>(items.size())));
    for (auto& item : items) {
      if (item.assign) {
        emit(make_wc(WC_ASSIGN, item.flags));
        emit_str(s::move(item.word));
        emit_str(s::move(item.value));
      } else {
        emit_str(s::move(item.word));
      }
    }
    return true;
  }
  emit(make_wc(WC_SIMPLE, static_cast<WordCode>(words.size())));
  for (auto& w : words) emit_str(s::move(w));
  return true;
}

// if := WC_IF(HEAD, skip) branch+, one branch for `if`, each `elif` and
// the `else`.  As zsh's par_if: a branch is `cond then list`, zsh's short
// form `cond { list }`, or under SHORT_LOOPS a single command after the
// condition (`if [[ -f x ]] print found`).  After a `}` comes `elif`,
// `else`, `fi` or a separator, which ends the `if` (`if c { a }` at the
// very end of the input is an error, as in zsh); `else { … }` follows a
// braced branch, any other `else` runs to `fi`.
bool Parser::par_if() {
  s::size_t head = emit(make_wc_cmd(WC_IF, WC_IF_HEAD, 0));
  bool usebrace = false;
  bool to_else  = false;
  bool closed   = false;   // ended by `fi`: nothing after it is read here
  auto separators = [&] { while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {} };
  // The branch read, as zsh's par_if pushes it: `if` or `elif` (or what
  // came instead), then `then`.
  ReadCmd cs;
  for (;;) {
    TokType xtok = mLex.peek().type;
    if (xtok == TokType::TK_LEXERR) return error_near(mLex.peek());
    cs.push(xtok == TokType::TK_IF ? CS_IF : CS_ELIF);
    if (xtok == TokType::TK_FI) {
      mLex.consume();
      closed = true;
      break;
    }
    mLex.consume();
    if (xtok == TokType::TK_ELSE) {
      to_else = true;
      break;
    }
    separators();
    // Anything else after a branch: zsh's par_if has read past it and
    // names the token after it.
    if (xtok != TokType::TK_IF and xtok != TokType::TK_ELIF) return error_near(mLex.peek());
    s::size_t branch = emit(make_wc_cmd(WC_IF, WC_IF_IF, 0));
    if (not par_body()) return false;  // condition
    if (at(TokType::TK_EOF)) return error_near(mLex.peek());
    // Separators a null command left (zsh's par_if skips them).
    separators();
    bool done = false;
    CmdState then = xtok == TokType::TK_IF ? CS_IFTHEN : CS_ELIFTHEN;
    if (eat(TokType::TK_THEN)) {
      usebrace = false;
      cs.set(then);
      if (not par_body()) return false;
    } else if (eat_open_brace()) {
      usebrace = true;
      cs.set(then);
      if (not par_body() or not expect(TokType::TK_RBRACE)) return false;
      done = at(TokType::TK_NEWLINE) or at(TokType::TK_SEMI);
    } else if (not mLex.option(OPT_SHORTLOOPS)) {
      return error_near(mLex.peek());
    } else {
      cs.set(then);
      if (not par_sublist_body()) return false;
      done = true;
    }
    patch(branch, make_wc_cmd(WC_IF, WC_IF_IF, words_after(branch)));
    if (done) break;
    cs.pop();
  }
  cs.pop();
  if (to_else or (not closed and at(TokType::TK_ELSE))) {
    // An `else` the single-command form stopped at is no branch's.
    if (not to_else) return error_near(mLex.peek());
    s::size_t other = emit(make_wc_cmd(WC_IF, WC_IF_ELSE, 0));
    cs.push(CS_ELSE);
    separators();
    if (usebrace and eat_open_brace()) {
      if (not par_body() or not expect(TokType::TK_RBRACE)) return false;
    } else if (not par_body() or not expect(TokType::TK_FI)) {
      return false;
    }
    patch(other, make_wc_cmd(WC_IF, WC_IF_ELSE, words_after(other)));
    closed = true;
  }
  patch(head, make_wc_cmd(WC_IF, WC_IF_HEAD, words_after(head)));
  mEndsArgPos = closed;
  return true;
}

// As zsh's par_for, par_while and par_repeat: after any separators, `do
// … done` or `{ … }`; else the body runs to `end` for `foreach` and under
// CSH_JUNKIE_LOOPS, else it is one sublist, which needs SHORT_LOOPS (for
// `repeat` SHORT_REPEAT does too).
bool Parser::par_loop_body(bool repeat, bool csh) {
  while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  if (eat(TokType::TK_DO))
    return par_body() and expect(TokType::TK_DONE) and ends_arg_pos();
  if (eat_open_brace())
    return par_body() and expect(TokType::TK_RBRACE) and ends_arg_pos();
  if (csh or mLex.option(OPT_CSHJUNKIELOOPS))
    return par_body() and expect(TokType::TK_END) and ends_arg_pos();
  if (not mLex.option(OPT_SHORTLOOPS) and not (repeat and mLex.option(OPT_SHORTREPEAT)))
    return error_near(mLex.peek());
  // (A `|` or `&&` there takes an empty command; `&` has none to run.)
  if (at(TokType::TK_AMP)) return error_near(mLex.peek());
  return par_sublist_body();
}

// Tokens no command starts with: zsh's par_cmd finds nothing there, and
// the list around takes them.
bool Parser::at_command_end() const noexcept {
  switch (mLex.peek().type) {
    case TokType::TK_NEWLINE: case TokType::TK_SEMI:     case TokType::TK_AMP:
    case TokType::TK_PIPE:    case TokType::TK_PIPEAMP:  case TokType::TK_AMPAMP:
    case TokType::TK_PIPEPIPE:
      return true;
    default:
      return at_list_terminator();
  }
}

// zsh's par_list1: one sublist, or nothing where no command starts (`for
// i in a b` at the end of the input is a loop with an empty body).
bool Parser::par_sublist_body() {
  if (at_command_end()) {
    if (at(TokType::TK_EOF) and (mFlags & PARSE_MORE)) return error_near(mLex.peek());
    emit(make_wc(WC_END, 0));
    return true;
  }
  s::size_t list = emit(make_wc_list(0, 0));
  if (not par_sublist()) return false;
  if (s::exchange(mNull, false)) {
    truncate(list);
    emit(make_wc(WC_END, 0));
    return true;
  }
  patch(list, make_wc_list(WC_LIST_END, words_after(list)));
  emit(make_wc(WC_END, 0));
  return true;
}

// list sublist pipe command END, the command one of its own: no `!`, no
// pipeline, nothing after it (`f() nocorrect` is an error in zsh).
bool Parser::par_command_body() {
  s::size_t list = emit(make_wc_list(0, 0));
  s::size_t sub  = emit(make_wc_sublist(0, 0));
  emit(make_wc_pipe(1, 0));
  mCmplx = false;
  if (not par_cmd()) return false;
  // (`f() nocorrect`: no command, zsh's par_cmd failing.)
  if (s::exchange(mNull, false)) return body_error(mLex.peek());
  WordCode simple = mCmplx ? 0 : WC_SUBLIST_SIMPLE;
  patch(sub, make_wc_sublist(WC_SUBLIST_END | simple, words_after(sub)));
  patch(list, make_wc_list(WC_LIST_END, words_after(list)));
  emit(make_wc(WC_END, 0));
  return true;
}

// while := WC_WHILE(WHILE|UNTIL, skip) body(cond) body
bool Parser::par_while() {
  WordCode type = at(TokType::TK_UNTIL) ? WC_WHILE_UNTIL : WC_WHILE_WHILE;
  ReadCmd cs{type == WC_WHILE_UNTIL ? CS_UNTIL : CS_WHILE};
  mLex.consume();
  s::size_t head = emit(make_wc_cmd(WC_WHILE, type, 0));
  if (not par_body()) return false;
  // Separators a null command left (zsh's par_while skips them).
  while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  if (not par_loop_body()) return false;
  patch(head, make_wc_cmd(WC_WHILE, type, words_after(head)));
  return true;
}

// A name `for`, `select` and `foreach` may set, as zsh's isident: an
// identifier (with `wide` letters past ASCII too) or a positional
// parameter's number.
static bool is_loop_name(strv w, bool wide) noexcept {
  if (w.empty()) return false;
  auto digit = [](char c) { return c >= '0' and c <= '9'; };
  if (s::all_of(w.begin(), w.end(), digit)) return true;
  return not digit(w[0]) and ident_end(w, 0, wide) == w.size();
}

// The names of a for, select (just one) or foreach loop; the first may be
// `in` (`for in in a b`).  A word that isn't a name is a parse error.
bool Parser::par_loop_names(vec<str>& names, bool one) {
  // (`always` is no reserved word in zsh.)
  while (at(TokType::TK_WORD) or at(TokType::TK_ALWAYS)
         or (names.empty() and at(TokType::TK_IN))) {
    if (not is_loop_name(mLex.peek().text, mLex.wide_idents())) return error_near(mLex.peek());
    names.push_back(mLex.peek().text);
    mLex.consume();
    if (one) break;
  }
  if (names.empty()) return error_near(mLex.peek());
  return true;
}

// The rest of `for`/`select`/`foreach` after the keyword (head already
// emitted), as zsh's par_for:
//   names in words ;    names ( words )    names [;]   (loops over "$@")
// A `(` after a newline doesn't open a list, and neither does `()`.
bool Parser::par_for_words(s::size_t head, WordCode op, bool csh) {
  vec<str> names;
  if (not par_loop_names(names, op == WC_SELECT)) return false;
  bool newline = false;
  while (eat(TokType::TK_NEWLINE)) newline = true;
  // Out of command position `{` is a word.
  auto word_text = [&] {
    return at(TokType::TK_LBRACE) ? str("{") : mLex.peek().text;
  };
  WordCode type = WC_FOR_IN;
  vec<str> values;
  if (eat(TokType::TK_IN)) {
    // The words are arguments: `(` starts a glob group word.
    auto word_ahead = [&] {
      mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_ARGPAREN));
      bool ok = at_list_word() or at(TokType::TK_LBRACE) or at_close_brace_word();
      mLex.pop_state();
      return ok;
    };
    while (word_ahead()) {
      values.push_back(word_text());
      mLex.consume();
    }
    if (not (eat(TokType::TK_SEMI) or eat(TokType::TK_NEWLINE)))
      return error_near(mLex.peek());
  } else if (not newline and at(TokType::TK_LPAREN) and not mLex.peek().inout) {
    mLex.consume();
    // zsh's par_nl_wordlist: separators may come between the words.
    // (Arguments too: `(` starts a glob group word.)
    LexScope args{mLex, LEX_ARGPAREN};
    auto separators = [&] { while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {} };
    for (separators(); not eat(TokType::TK_RPAREN); separators()) {
      if (not at_list_word() and not at(TokType::TK_LBRACE)) return error_near(mLex.peek());
      values.push_back(word_text());
      mLex.consume();
    }
  } else {
    type = WC_FOR_ARGS;
  }
  emit_words(s::move(names));
  if (type == WC_FOR_IN) emit_words(s::move(values));
  if (not par_loop_body(false, csh)) return false;
  patch(head, make_wc_cmd(op, type, words_after(head)));
  return true;
}

// foreach := `foreach name… ( words ) list end`, `foreach name… in words ;
// list end` or `foreach name… ; list end` (over "$@"), the csh-style loop,
// or with a `do`/`{` body; compiled as WC_FOR.
bool Parser::par_foreach() {
  ReadCmd cs{CS_FOREACH};
  mLex.consume();  // foreach
  s::size_t head = emit(make_wc_cmd(WC_FOR, WC_FOR_IN, 0));
  return par_for_words(head, WC_FOR, true);
}

// Splits the text of `for (( init; cond; step ))` at its top-level `;`s.
static bool split_for_cond(strv text, vec<str>& out) {
  for (s::size_t start = 0; start <= text.size();) {
    s::size_t end = for_part_end(text, start);
    if (end == strv::npos) return false;
    out.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  // Each part without the blanks it starts with, as zsh's lexer keeps it.
  for (auto& part : out) part.erase(0, s::min(part.find_first_not_of(" \t"), part.size()));
  return out.size() == 3;
}

// for  := WC_FOR(IN|ARGS, skip) words(names) [words(values)] body
// cfor := WC_FOR_COND(0, skip) WC_STRING{3} body
bool Parser::par_for() {
  ReadCmd cs{CS_FOR};
  mLex.consume();  // for
  if (at(TokType::TK_DLPAREN)) {
    mLex.consume();
    auto text = mLex.read_arith(/*for_parts=*/true);
    if (not text) return error_near(mLex.peek());
    split_for_cond_span(*text);
    vec<str> parts;
    if (not split_for_cond(*text, parts)) {
      error("parse error near `((" + *text + "))'");
      return false;
    }
    s::size_t head = emit(make_wc_cmd(WC_FOR_COND, 0, 0));
    for (auto& part : parts) emit_str(s::move(part));
    if (not par_loop_body()) return false;
    patch(head, make_wc_cmd(WC_FOR_COND, 0, words_after(head)));
    return true;
  }
  s::size_t head = emit(make_wc_cmd(WC_FOR, 0, 0));
  return par_for_words(head, WC_FOR);
}

// case := WC_CASE(HEAD, skip) WC_STRING(subject) arm*
// arm  := WC_CASE(BREAK|FALL|TESTNEXT, skip) words(patterns) body
// `(a | b)` read whole as a case pattern and followed by the commands:
// the alternatives inside, blanks around them dropped; null unless the
// parentheses enclose the whole word.  (zsh keeps it as one pattern: a `|`
// in a `${…}`, a command substitution or a bracket expression is that's.)
static opt<vec<str>> unparen_case_pattern(strv w) {
  vec<str> out;
  str cur;
  int depth = 0, braces = 0;   // the `{` open from a `${` on
  for (s::size_t i = 1; i + 1 < w.size(); ++i) {
    char c = w[i];
    if (s::size_t from = i; skip_cmdsubst(w, i)) {
      cur += w.substr(from, i - from + 1);
      continue;
    }
    if (c == '\\' and i + 2 < w.size()) {
      cur += c;
      cur += w[++i];
      continue;
    }
    if (c == '\'' or c == '"' or c == '`') {
      s::size_t e = i + 1;
      while (e + 1 < w.size() and w[e] != c) e += (c != '\'' and w[e] == '\\') ? 2 : 1;
      cur += w.substr(i, e - i + 1);
      i = e;
      continue;
    }
    if (c == '{' and (braces > 0 or w[i - 1] == '$')) ++braces;
    else if (c == '}' and braces > 0) --braces;
    if (braces > 0) {
      // (Blanks around its `|` go too, as zsh's par_case drops them.)
      bool bar = c == '|' and depth == 0;
      while (bar and (cur.back() == ' ' or cur.back() == '\t')) cur.pop_back();
      cur += c;
      while (bar and (w[i + 1] == ' ' or w[i + 1] == '\t')) ++i;
      continue;
    }
    if (c == '[') {
      if (s::size_t e = pattern::bracket_end(w.substr(0, w.size() - 1), i); e != strv::npos) {
        cur += w.substr(i, e - i);
        i = e - 1;
        continue;
      }
    }
    if (c == '(') ++depth;
    if (c == ')' and --depth < 0) return s::nullopt;
    if (c == '|' and depth == 0) {
      out.push_back(s::move(cur));
      cur.clear();
      continue;
    }
    cur += c;
  }
  if (depth != 0) return s::nullopt;
  out.push_back(s::move(cur));
  for (auto& p : out) {
    while (not p.empty() and (p.front() == ' ' or p.front() == '\t')) p.erase(0, 1);
    while (not p.empty() and (p.back() == ' ' or p.back() == '\t')) p.pop_back();
  }
  return out;
}

bool Parser::par_case() {
  ReadCmd cs{CS_CASE};
  mLex.consume();  // case
  // `case (word) in`: the parentheses are part of the word.
  mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_CASEPAT));
  bool word = at_list_word();
  mLex.pop_state();
  if (not word) return error_near(mLex.peek());
  str subject = mLex.peek().text;
  mLex.consume();
  // `case word; in` is allowed too, and `in;`; zsh's short form has the
  // arms in braces, `case word { … }`.
  while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  bool brace = eat_open_brace();
  if (not brace and not expect(TokType::TK_IN)) return false;
  s::size_t head = emit(make_wc_cmd(WC_CASE, WC_CASE_HEAD, 0));
  emit_str(s::move(subject));
  for (;;) {
    // The patterns are read with a leading `(…)` as part of a word:
    // `(a|b))` is the group as the pattern; `(a|b) cmd` the optional
    // parenthesis around a|b, as zsh's par_case decides.
    opt<LexScope> casepat;
    casepat.emplace(mLex, LEX_CASEPAT);
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
    // Where a pattern would be, either form ends at `esac` or `}`.
    if (eat(TokType::TK_ESAC) or eat(TokType::TK_RBRACE)) break;
    s::size_t arm = emit(make_wc_cmd(WC_CASE, WC_CASE_BREAK, 0));
    // Under SH_GLOB a `((` there is arithmetic, as zsh's gettok makes it:
    // its text is what is wrong.
    if (at(TokType::TK_DLPAREN)) {
      if (mLex.option(OPT_KSH_GLOB)) return error_near({TokType::TK_LPAREN, "(", mLex.peek().line});
      mLex.consume();
      auto text = mLex.read_arith();
      error("parse error near `" + (text ? *text : str("((")) + "'");
      return false;
    }
    // (`()` is zsh's INOUTPAR, never a pattern.)
    if (at(TokType::TK_LPAREN) and mLex.peek().inout) return error_near(mLex.peek());
    eat(TokType::TK_LPAREN);
    vec<str> patterns;
    bool closed = false;
    for (;;) {
      // An empty alternative (`|a|b)`, `a|)`) matches the empty string.
      if (at(TokType::TK_PIPE)) {
        patterns.emplace_back();
        mLex.consume();
        continue;
      }
      if (not at_word() and not patterns.empty() and at(TokType::TK_RPAREN)) {
        patterns.emplace_back();
        break;
      }
      // A `{` is a word there.
      if (not at_word() and not at(TokType::TK_LBRACE)) return error_near(mLex.peek());
      str w = at(TokType::TK_LBRACE) ? str("{") : mLex.peek().text;
      mLex.consume();
      // (After it a command may start, with an assignment: `(a) x=() ;;`.)
      auto command_ahead = [&] {
        LexScope assigns{mLex, LEX_ASSIGNARG};
        return not at(TokType::TK_RPAREN) and not at(TokType::TK_PIPE);
      };
      if (patterns.empty() and w.size() >= 2 and w[0] == '(' and w.back() == ')'
          and command_ahead()) {
        auto inner = unparen_case_pattern(w);
        if (not inner) return error_near(mLex.peek());
        patterns = s::move(*inner);
        closed = true;
        break;
      }
      patterns.push_back(s::move(w));
      if (not eat(TokType::TK_PIPE)) break;
    }
    if (not closed and not expect(TokType::TK_RPAREN)) return false;
    casepat.reset();
    // `(a) (cmd);;`: the body's `(` was peeked as a pattern.
    if (closed) mLex.relex_peeked();
    emit_words(s::move(patterns));
    if (not par_body()) return false;
    WordCode type = WC_CASE_BREAK;
    if      (eat(TokType::TK_SEMIAMP)) type = WC_CASE_FALL;
    else if (eat(TokType::TK_SEMIBAR)) type = WC_CASE_TESTNEXT;
    else if (not eat(TokType::TK_DSEMI)
             and not at(brace ? TokType::TK_RBRACE : TokType::TK_ESAC))
      return error_near(mLex.peek());
    if (closed) type |= WC_CASE_GROUPED;
    patch(arm, make_wc_cmd(WC_CASE, type, words_after(arm)));
  }
  patch(head, make_wc_cmd(WC_CASE, WC_CASE_HEAD, words_after(head)));
  return true;
}

// select := WC_SELECT(IN|ARGS, skip), laid out like for.
bool Parser::par_select() {
  ReadCmd cs{CS_SELECT};
  mLex.consume(); // select
  mCmplx = true;
  s::size_t head  = emit(make_wc_cmd(WC_SELECT, 0, 0));
  return par_for_words(head, WC_SELECT);
}

// repeat := WC_REPEAT(0, skip) WC_STRING(count) body
bool Parser::par_repeat() {
  ReadCmd cs{CS_REPEAT};
  mLex.consume();  // repeat
  s::size_t head = mProg->prog.size();
  {
    // Out of command position `{` is a word, and `(` starts one.
    LexScope count{mLex, LEX_ARGPAREN};
    if (not at_word() and not at(TokType::TK_LBRACE)) return error_near(mLex.peek());
    emit(make_wc_cmd(WC_REPEAT, 0, 0));
    emit_str(at(TokType::TK_LBRACE) ? str("{") : mLex.peek().text);
    mLex.consume();
  }
  if (not par_loop_body(true)) return false;
  patch(head, make_wc_cmd(WC_REPEAT, 0, words_after(head)));
  return true;
}

// subsh := WC_SUBSH(0, skip) body, or `() { … } args`, an anonymous
// function called at once: WC_FUNCDEF(ANON, skip) body words(args).
bool Parser::par_subsh() {
  // `()` is an anonymous function; `( )`, with a blank, an empty subshell.
  bool inout = mLex.peek().inout;
  ReadCmd cs{inout ? CS_FUNCDEF : CS_SUBSH};
  // (`()` as a short body's first command is its par_simple's in zsh.)
  bool lead_cmd = inout and mBody and s::exchange(mBody->lead_pending, false);
  mLex.consume();  // (
  if (inout and eat(TokType::TK_RPAREN)) {
    BodyOutcome child;
    if (par_anon_function(false, 0, lead_cmd ? &child : nullptr)) return true;
    if (lead_cmd) mBody->child = child;
    return false;
  }
  mCmplx = true;   // a subshell (zsh's par_cmd)
  s::size_t head = emit(make_wc_cmd(WC_SUBSH, 0, 0));
  if (not par_body() or not expect(TokType::TK_RPAREN)) return false;
  patch(head, make_wc_cmd(WC_SUBSH, 0, words_after(head)));
  return ends_arg_pos();
}

// cursh := WC_CURSH(0, skip) body
// try   := WC_TRY(0, skip) body body     `{ … } always { … }`
bool Parser::par_cursh(bool opened) {
  ReadCmd cs{CS_CURSH};
  if (not opened) mLex.consume(); // {
  s::size_t head  = emit(make_wc_cmd(WC_CURSH, 0, 0));
  if (not par_body() or not expect(TokType::TK_RBRACE)) return false;
  WordCode op = WC_CURSH;
  if (eat(TokType::TK_ALWAYS)) {
    op = WC_TRY;
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
    if (not eat_open_brace()) return error_near(mLex.peek());
    cs.set(CS_ALWAYS);
    if (not par_body()) return false;
    // zsh's par_subsh skips separators after the always block's list (a
    // null command leaves one), not after the first block's.
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
    if (not expect(TokType::TK_RBRACE)) return false;
  }
  patch(head, make_wc_cmd(op, 0, words_after(head)));
  mEndsArgPos = op == WC_CURSH;
  return true;
}

// `function name… [()] body`; `name… () body` comes through par_simple.
// `() { … } args` or `function { … } args`, called at once:
// WC_FUNCDEF(ANON, skip) body words(args).  After `()` redirections may
// come among the arguments (zsh's par_simple); they are the call's, as
// any command's, so they go in front of it.  `keyword`: written with
// `function`, whose body may be a short list.
bool Parser::par_anon_function(bool keyword, WordCode traced, BodyOutcome* outcome) {
  s::size_t head = emit(make_wc_cmd(WC_FUNCDEF, WC_FUNCDEF_ANON, 0));
  if (not par_function_body(keyword, true, nullptr, nullptr, outcome)) return false;
  vec<str>         args;
  vec<WordCode>    redirs;
  vec<s::uint32_t> redir_lines;
  // Out of command position: `(` starts a glob group word, `() { … } (a|b)*`
  // (zsh's par_funcdef and par_simple set incmdpos to 0).
  auto at_arg = [&] {
    mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_ARGPAREN));
    bool arg = at_list_word() or at(TokType::TK_LBRACE) or at_close_brace_word();
    mLex.pop_state();
    return arg;
  };
  for (;;) {
    // (A `{` is a word there, as in zsh: `() { … } a { b`; a `}` isn't,
    // but under IGNORE_CLOSE_BRACES.)
    if (at_arg()) {
      args.push_back(mLex.peek().text);
      mLex.consume();
      continue;
    }
    if (keyword or not at(TokType::TK_REDIR)) break;
    // Taken out again until the arguments are in place.
    s::size_t from = mProg->prog.size();
    if (not par_redir()) return false;
    auto at = static_cast<s::ptrdiff_t>(from);
    redirs.insert(redirs.end(), mProg->prog.begin() + at, mProg->prog.end());
    redir_lines.insert(redir_lines.end(), mProg->line_map.begin() + at, mProg->line_map.end());
    truncate(from);
  }
  if (not args.empty()) mCmplx = true;   // zsh's par_funcdef
  emit_words(s::move(args));
  patch(head, make_wc_cmd(WC_FUNCDEF, WC_FUNCDEF_ANON | traced, words_after(head)));
  if (not redirs.empty()) {
    s::size_t mid = mProg->prog.size();
    mProg->prog.insert(mProg->prog.end(), redirs.begin(), redirs.end());
    mProg->line_map.insert(mProg->line_map.end(), redir_lines.begin(), redir_lines.end());
    mRedirMoves.push_back({head, mid, mProg->prog.size()});
  }
  return true;
}

// As zsh's par_funcdef: a leading `-T` (trace the function; jfsh has no
// function tracing yet, M17) and then `--` are taken, every other word up
// to a lone `{` is a name (`function g {}` defines `g` and `{}`).
bool Parser::par_funcdef() {
  LeadRedirs lead = s::exchange(mLeadRedirs, {});
  ReadCmd cs{CS_FUNCDEF};
  mLex.consume();  // function
  WordCode traced = 0;
  vec<str> names;
  {
    // Out of command position `{(` starts a word.
    LexScope args{mLex, LEX_ARGPAREN};
    // `-T`, then `--`, before the names (zsh's par_funcdef).
    if (at(TokType::TK_WORD) and mLex.peek().text == "-T") {
      traced = WC_FUNCDEF_TRACED;
      mLex.consume();
    }
    if (at(TokType::TK_WORD) and mLex.peek().text == "--") mLex.consume();
    // (A process substitution too, refused when the names are expanded.)
    while (at_list_word() and not at(TokType::TK_LBRACE)) {
      names.push_back(mLex.peek().text);
      mLex.consume();
    }
  }
  // `()`; under SH_GLOB another `(` starts the body, a subshell.
  auto parens = [&] {
    if (not mLex.peek().inout and mLex.option(OPT_SHGLOB)) return true;
    return not eat(TokType::TK_LPAREN) or expect(TokType::TK_RPAREN);
  };
  if (names.empty()) {
    // `function { … }`, `function () { … }`: anonymous, the redirections
    // before it the call's.
    put_lead_redirs(lead);
    return parens() and par_anon_function(true, traced);
  }
  if (not parens()) return false;
  return par_funcdef_body(s::move(names), true, lead.code.empty() ? nullptr : &lead, traced);
}

// funcdef := WC_FUNCDEF(NAMED, skip) words(names) body, with
// WC_FUNCDEF_REDIRS in the type when the body is the `{ … } redirs` of
// `f() { … } redirs`.
bool Parser::par_funcdef_body(vec<str> names, bool keyword, const LeadRedirs* lead,
                              WordCode traced, BodyOutcome* outcome) {
  s::size_t head = emit(make_wc_cmd(WC_FUNCDEF, WC_FUNCDEF_NAMED, 0));
  emit_words(s::move(names));
  bool wrapped = false;
  if (not par_function_body(keyword, false, &wrapped, lead, outcome)) return false;
  // A `(` right after the body is zsh's parse error near it, as after
  // any command.
  if (at(TokType::TK_LPAREN)) return error_near(mLex.peek());
  WordCode type = (wrapped ? WC_FUNCDEF_NAMED | WC_FUNCDEF_REDIRS : WC_FUNCDEF_NAMED) | traced;
  patch(head, make_wc_cmd(WC_FUNCDEF, type, words_after(head)));
  return true;
}

// A word `{text` at the command's start: put back as `{` and the word
// `text` (`{}` as `{` and `}`), as zsh's lexer returns a lone `{` in
// command position.  False (nothing changed) for any other token.
bool Parser::split_open_brace() {
  const LexToken& t = mLex.peek();
  // (`{name}>file` too: the group runs `name`.)
  bool varid = t.type == TokType::TK_REDIR and t.text.starts_with('{');
  if ((t.type != TokType::TK_WORD and not varid) or t.text.size() < 2 or t.text[0] != '{')
    return false;
  // The rest is read again as tokens, so `{echo}`'s `}` closes the group.
  str rest = t.text.substr(1);
  mLex.consume();
  mLex.push_back_text(s::move(rest));
  return true;
}

// A `{` where a command could start: a lone one, or the start of a word
// (split_open_brace).
bool Parser::eat_open_brace() {
  return eat(TokType::TK_LBRACE) or split_open_brace();
}

// The body's own cmplx stays inside it, as zsh parses it with a cmplx of
// its own.
bool Parser::par_function_body(bool keyword, bool anon, bool* wrapped,
                               const LeadRedirs* lead, BodyOutcome* outcome) {
  bool outer_cmplx = mCmplx;
  bool outer_redirs = s::exchange(mBodyRedirs, false);
  int outer_line = mLex.func_line();
  mLex.set_func_line(mLex.line());
  bool ok = par_function_body_inner(keyword, anon, lead, s::max(outer_line, 0), outcome);
  mLex.set_func_line(outer_line);
  if (wrapped) *wrapped = mBodyRedirs;
  // Redirections after the body are the command's own (zsh's par_cmd).
  mCmplx = outer_cmplx or mBodyRedirs;
  mBodyRedirs = outer_redirs;
  return ok;
}

bool Parser::par_function_body_inner(bool keyword, bool anon, const LeadRedirs* lead,
                                     int parent_line, BodyOutcome* outcome) {
  // This body's own frame while it is read (the one around it after).
  BodyFrame frame;
  struct Current {
    BodyFrame*& at;
    BodyFrame*  saved;
    ~Current() { at = saved; }
  } current{mBody, s::exchange(mBody, &frame)};
  // As in zsh, separators may come before the body: `f(); echo hi`.  An
  // alias there can give its `{`.
  do {
    while (eat(TokType::TK_NEWLINE) or eat(TokType::TK_SEMI)) {}
  } while (expand_alias(true));
  if (eat_open_brace()) {
    s::size_t start = mProg->prog.size();
    if (not par_body() or not expect(TokType::TK_RBRACE)) {
      // A short body's error in it (mBodyLine) counts on from this body's
      // line (zsh's par_simple: `lineno += oldlineno` before YYERROR).
      if (mBodyLine) mError.code += mLex.func_line() - parent_line;
      if (outcome) outcome->brace_failed = true;   // (par_simple's YYERROR)
      return false;
    }
    return anon or wrap_body_redirs(start, lead);
  }
  // After `function` a short body is a list of one sublist or none,
  // under SHORT_LOOPS (zsh's par_funcdef); after `()` it is one command,
  // so a `&&` or `|` after it is the definition's (par_simple's par_cmd).
  // (An empty one no `&` can follow.)
  if (keyword and (not mLex.option(OPT_SHORTLOOPS) or at(TokType::TK_AMP)))
    return error_near(mLex.peek());
  if (not keyword) {
    // A token no command starts with (`f() ! true`): body_error.
    const LexToken& t = mLex.peek();
    if (starts_no_command(t.type) and not at_close_brace_word()) return body_error(t);
  }
  s::size_t start = mProg->prog.size();
  mAnonBody = anon and not keyword;
  // (The par_simple of the body's own first command takes it: `()` too,
  // which is zsh's par_simple's.)
  const LexToken& first = mLex.peek();
  bool simple = first.type == TokType::TK_REDIR
             or (first.type == TokType::TK_LPAREN and first.inout)
             or (first.type == TokType::TK_WORD and first.text != "[["
                 and not first.text.starts_with('{'));
  frame.lead_pending = not keyword and simple;
  bool parsed = keyword ? par_sublist_body() : par_command_body();
  mAnonBody = false;
  if (not parsed and keyword) {
    // zsh's par_funcdef: `lineno += oldlineno` before its YYERROR.
    if (mBodyLine) mError.code += mLex.func_line() - parent_line;
  } else if (not parsed) {
    if (frame.lead_redir_failed and not mBodyLine) {
      // The redirection it starts with fails (`f() >`, `f() nocorrect >`):
      // the error is counted from the `()` too.
      mError.code = mLex.line() - mLex.func_line();
      mBodyLine = true;
    } else if ((not simple or frame.redirs_first or frame.child.returned) and mBodyLine) {
      // One in a compound command the body is, after its redirections, or
      // in a short body it defines that returned: zsh's par_cmd returns,
      // and par_simple's `lineno += oldlineno` counts it on from here.
      mError.code += mLex.func_line() - parent_line;
      if (outcome) outcome->returned = true;
    } else if (simple and not frame.redirs_first and frame.child.brace_failed
               and not mBodyLine) {
      // A definition it is whose `{ … }` body failed: zsh's par_cmd fails
      // too, its lineno still counted from this `()`.
      mError.code -= mLex.func_line();
      mBodyLine = true;
    }
  }
  if (not parsed) return false;
  // Its command has no line of its own: it runs with the $LINENO of the
  // line that calls the function (zsh's par_simple gives it line 0).
  for (s::size_t k = start; k < mProg->prog.size(); ++k) {
    WordCode c = wc_code(mProg->prog[k]);
    if (c != WC_LIST and c != WC_SUBLIST and c != WC_PIPE) {
      mProg->line_map[k] = 0;
      break;
    }
  }
  // (`>f g() echo hi`: the body becomes `{ echo hi } > f`, as zsh's.)
  return not lead or anon or wrap_body_redirs(start, lead);
}

// `f() { … } > log`: redirections after the body belong to the function
// and apply on every call.  The body from `start` becomes the one command
// `{ … } > log` of a new body: list sublist pipe redirs WC_CURSH body END.
bool Parser::wrap_body_redirs(s::size_t start, const LeadRedirs* lead) {
  // A process substitution there is an argument of an anonymous
  // function: `() { … } =(cmd)`.
  if ((not at(TokType::TK_REDIR) or is_procsubst(mLex.peek().text)) and not lead) return true;
  mBodyRedirs = true;
  insert(start, make_wc_cmd(WC_CURSH, 0, 0));
  patch(start, make_wc_cmd(WC_CURSH, 0, words_after(start)));
  if (not par_trailing_redirs(start, lead)) return false;
  insert(start, make_wc_pipe(1, 0));
  insert(start, make_wc_sublist(0, 0));
  patch(start, make_wc_sublist(0, words_after(start)));
  insert(start, make_wc_list(0, 0));
  patch(start, make_wc_list(WC_LIST_END, words_after(start)));
  emit(make_wc(WC_END, 0));
  return true;
}

// `[[ cond ]]`, read with the lexer in LEX_COND state, so `<` and `>` are
// words.  Newlines may come between the parts.
//   or      := and (|| and)*
//   and     := not (&& not)*
//   not     := ! not | ( or ) | primary
bool Parser::par_cond() {
  ReadCmd cs{CS_COND};
  mLex.consume();  // [[
  mLex.push_state(static_cast<LexFlags>(mLex.state() | LEX_COND));
  bool ok = par_cond_expr();
  if (ok) {
    skip_newlines();
    if (at(TokType::TK_WORD) and mLex.peek().text == "]]") {
      mLex.pop_state();
      mLex.consume();
      return true;
    }
    ok = error_near(mLex.peek());
  }
  mLex.pop_state();
  return ok;
}

// cond := WC_COND(NOT, skip) cond | WC_COND(AND|OR, skip) cond cond | a
// primary.  Read without recursion, so neither a long chain nor deep
// nesting uses up the C++ stack: the primaries are emitted as they come,
// the operators wait on a stack (`&&` and `||` group to the right, as in
// zsh), and the tree they make is then laid out with each header in front
// of its operands.
bool Parser::par_cond_expr() {
  struct Node {
    WordCode  type;          // WC_COND_NOT, _AND, _OR, or _STR for a primary
    s::size_t begin, size;   // a primary's words; any node's size laid out
    s::size_t left = 0, right = 0;
  };
  vec<Node>      nodes;
  vec<s::size_t> operands;   // nodes waiting for their operator
  vec<char>      ops;        // `(`, `!`, `&` and `|`
  int depth = 0;             // `(`s on ops
  s::size_t start = mProg->prog.size();
  auto take = [&] {
    s::size_t n = operands.back();
    operands.pop_back();
    return n;
  };
  auto apply = [&] {
    char op = ops.back();
    ops.pop_back();
    Node n{op == '!' ? WC_COND_NOT : op == '&' ? WC_COND_AND : WC_COND_OR, 0, 1};
    if (op != '!') n.right = take();
    n.left = take();
    n.size += nodes[n.left].size + (op == '!' ? 0 : nodes[n.right].size);
    nodes.push_back(n);
    operands.push_back(nodes.size() - 1);
  };
  auto apply_nots = [&] { while (not ops.empty() and ops.back() == '!') apply(); };
  for (;;) {
    skip_newlines();
    if (eat(TokType::TK_BANG)) {
      ops.push_back('!');
      continue;
    }
    if (at(TokType::TK_LPAREN) and mLex.peek().inout) return error_near(mLex.peek());
    if (eat(TokType::TK_LPAREN)) {
      ops.push_back('(');
      ++depth;
      continue;
    }
    s::size_t begin = mProg->prog.size();
    if (not par_cond_primary()) return false;
    nodes.push_back({WC_COND_STR, begin, mProg->prog.size() - begin});
    operands.push_back(nodes.size() - 1);
    apply_nots();
    // An operator, or a `)`, or the end.
    skip_newlines();
    while (depth > 0 and eat(TokType::TK_RPAREN)) {
      while (ops.back() != '(') apply();
      ops.pop_back();
      --depth;
      apply_nots();
      skip_newlines();
    }
    if (eat(TokType::TK_AMPAMP)) {
      ops.push_back('&');
      continue;
    }
    if (eat(TokType::TK_PIPEPIPE)) {
      while (not ops.empty() and ops.back() == '&') apply();
      ops.push_back('|');
      continue;
    }
    if (depth > 0) return error_near(mLex.peek());
    break;
  }
  while (not ops.empty()) apply();
  if (nodes.size() == 1) return true;
  // Lay the tree out in prefix order; the primaries keep their order.
  vec<WordCode>    code;
  vec<s::uint32_t> lines;
  auto& prog = mProg->prog;
  auto& line_map = mProg->line_map;
  code.reserve(prog.size() - start + nodes.size());
  lines.reserve(code.capacity());
  vec<s::size_t> todo{operands.back()};
  while (not todo.empty()) {
    const Node& n = nodes[todo.back()];
    todo.pop_back();
    if (n.type == WC_COND_STR) {
      code.insert(code.end(), prog.begin() + static_cast<s::ptrdiff_t>(n.begin),
                  prog.begin() + static_cast<s::ptrdiff_t>(n.begin + n.size));
      lines.insert(lines.end(), line_map.begin() + static_cast<s::ptrdiff_t>(n.begin),
                   line_map.begin() + static_cast<s::ptrdiff_t>(n.begin + n.size));
      continue;
    }
    code.push_back(make_wc_cmd(WC_COND, n.type, static_cast<WordCode>(n.size - 1)));
    lines.push_back(line_map[start]);
    if (n.type != WC_COND_NOT) todo.push_back(n.right);
    todo.push_back(n.left);
  }
  prog.resize(start);
  line_map.resize(start);
  prog.insert(prog.end(), code.begin(), code.end());
  line_map.insert(line_map.end(), lines.begin(), lines.end());
  return true;
}

static bool is_cond_pattern_op(strv op) noexcept {
  return op == "=" or op == "==" or op == "!=" or op == "=~";
}

static bool is_cond_binary_op(strv op) noexcept {
  return is_cond_pattern_op(op) or op == "<" or op == ">"
      or op == "-nt" or op == "-ot" or op == "-ef" or op == "-eq" or op == "-ne"
      or op == "-lt" or op == "-le" or op == "-gt" or op == "-ge";
}

// primary := word | unop word | word binop word | -NAME args…, read as
// zsh's par_cond_2: by the number of words, with par_cond_double for two,
// par_cond_triple for three and par_cond_multi for more.  A two-character
// `-x` as the second word ends the primary (`[[ -n -a ]]`).
bool Parser::par_cond_primary() {
  if (at(TokType::TK_RBRACE) and not at_close_brace_word()) {   // (a word alone: `[[ } ]]`)
    mLex.consume();
    skip_newlines();
    emit(make_wc_cmd(WC_COND, WC_COND_STR, 1));
    emit_str("}");
    return true;
  }
  if (not at_cond_word() or mLex.peek().text == "<" or mLex.peek().text == ">")
    return error_near(mLex.peek());
  str w1 = mLex.peek().text;
  mLex.consume();
  skip_newlines();
  auto emit_mod = [&](str name, vec<str>& args) {
    emit(make_wc_cmd(WC_COND, WC_COND_MOD, static_cast<WordCode>(args.size() + 1)));
    emit_str(s::move(name));
    for (auto& a : args) emit_str(s::move(a));
    return true;
  };
  // A single word: true when it is not empty.  A `!` after it is no
  // operand (`[[ x ! ]]` is a parse error at the `!`), and a lone `-` is
  // par_cond_multi's error.
  if (not at_cond_word() or at(TokType::TK_BANG)) {
    if (w1 == "-") return cond_error("condition expected: -");
    // An unquoted `-x` alone is par_cond_multi's condition `-x` with no
    // arguments, which no module has: "unknown condition" when run.
    if (w1.size() == 2 and w1[0] == '-') {
      vec<str> none;
      return emit_mod(s::move(w1), none);
    }
    emit(make_wc_cmd(WC_COND, WC_COND_STR, 1));
    emit_str(s::move(w1));
    return true;
  }
  auto dash = [](strv w) { return w.size() > 1 and w[0] == '-'; };
  // Two words: `-x word`, or a module's `-NAME word`.
  auto two = [&](str a, str b) {
    if (not dash(a)) return cond_error("parse error: condition expected: " + a);
    if (a.size() == 2) {
      emit(make_wc_cmd(WC_COND, WC_COND_UNARY, 2));
      emit_str(s::move(a));
      emit_str(s::move(b));
      return true;
    }
    vec<str> args{s::move(b)};
    return emit_mod(s::move(a), args);
  };
  // A module condition's argument: a word, or a pattern starting with a
  // group (`-prefix 1 (f|ht)tp:`).
  auto mod_arg = [&](vec<str>& args) {
    if (at(TokType::TK_LPAREN)) {
      if (mLex.peek().inout) return error_near(mLex.peek());
      mLex.consume();
      auto pat = mLex.read_cond_pattern("(");
      if (not pat) return error_near(mLex.peek());
      args.push_back(s::move(*pat));
      skip_newlines();
      return true;
    }
    args.push_back(mLex.peek().text);
    mLex.consume();
    skip_newlines();
    return true;
  };
  str w2 = mLex.peek().text;
  mLex.consume();
  if (not is_cond_pattern_op(w2)) skip_newlines();
  // `a op b`: a comparison, a pattern match or an infix module condition
  // (`-nt`, `-pcre-match`, …; unknown ones fail when run).
  bool infix = is_cond_binary_op(w2) or (dash(w2) and w2.size() > 2);
  if (not infix) {
    if (w2.size() == 2 and w2[0] == '-') return two(s::move(w1), s::move(w2));
    if (not at_cond_operand() and not (dash(w1) and at(TokType::TK_LPAREN)))
      return two(s::move(w1), s::move(w2));
    if (not dash(w1)) {
      // zsh names the operator it wanted with three words, the first
      // word with more.
      mLex.consume();
      skip_newlines();
      return cond_error("condition expected: " + (at_cond_operand() ? w1 : w2));
    }
    vec<str> args{s::move(w2)};
    while (at_cond_operand() or at(TokType::TK_LPAREN))
      if (not mod_arg(args)) return false;
    return emit_mod(s::move(w1), args);
  }
  str w3;
  if (is_cond_pattern_op(w2)) {
    auto pat = mLex.read_cond_pattern();
    // Under SH_GLOB a `(` is no part of a pattern: the condition's own at its
    // start, else (without KSH_GLOB) the end of the word (zsh's gettok).
    if (pat and mLex.option(OPT_SHGLOB)) {
      if (auto at = unquoted_paren(*pat); at == 0) {
        return cond_error("parse error: condition expected: " + w1);
      } else if (at != str::npos and not mLex.option(OPT_KSH_GLOB)) {
        error("parse error near `('");
        return false;
      }
    }
    // (A `}` alone is a token.)
    bool brace = pat and *pat == "}" and not mLex.option(OPT_IGNOREBRACES)
             and not mLex.option(OPT_IGNORECLOSEBRACES);
    if (not pat or *pat == "]]" or brace) {
      if (pat) mLex.unread({brace ? TokType::TK_RBRACE : TokType::TK_WORD, *pat, mLex.line()});
      if (at(TokType::TK_EOF)) return error_near(mLex.peek());
      return two(s::move(w1), s::move(w2));
    }
    w3 = s::move(*pat);
  } else if (at(TokType::TK_LPAREN) and w2 != "<" and w2 != ">"
             and not mLex.option(OPT_SHGLOB)) {
    // An arithmetic operand in parentheses: [[ $n -gt ((x + 4)) ]].
    mLex.consume();
    auto pat = mLex.read_cond_pattern("(");
    if (not pat) return error_near(mLex.peek());
    w3 = s::move(*pat);
  } else if (not at_cond_operand()) {
    if (w2 == "<" or w2 == ">") return error_near(mLex.peek());
    return two(s::move(w1), s::move(w2));
  } else {
    w3 = mLex.peek().text;
    mLex.consume();
  }
  // A `$(…)` there that doesn't parse is no word, so zsh's par_cond_2
  // wants a condition of w1 (`[[ a == $(|||) ]]`): its error after the
  // commands' in place of the one naming the word.  (Not where the word
  // is something else never closed: `"$(|||)"` is `unmatched "`.)
  if (mLex.cmdsubst_noted() and mLex.word_error() and not dash(w1) and w2 != "<"
      and w2 != ">") {
    ShellError e = *mLex.word_error();
    auto nl = e.message.rfind('\n');
    s::size_t last = nl == str::npos ? 0 : nl + 1;
    if (strv(e.message).substr(last).starts_with("parse error near")) {
      e.message.resize(last);
      e.message += "parse error: condition expected: " + w1;
      e.code -= s::max(mLex.func_line(), 0);
      mError = s::move(e);
      return false;
    }
  }
  skip_newlines();
  if (at_cond_operand() and w2 != "<" and w2 != ">") {
    // Four or more words: only a module condition takes them (zsh reads
    // them all first).
    if (not dash(w1)) {
      while (at_cond_operand()) {
        mLex.consume();
        skip_newlines();
      }
      return cond_error("condition expected: " + w1);
    }
    vec<str> args{s::move(w2), s::move(w3)};
    while (at_cond_operand() or at(TokType::TK_LPAREN))
      if (not mod_arg(args)) return false;
    return emit_mod(s::move(w1), args);
  }
  emit(make_wc_cmd(WC_COND, WC_COND_BINARY, 3));
  emit_str(s::move(w2));
  emit_str(s::move(w1));
  emit_str(s::move(w3));
  return true;
}

// arith := WC_ARITH(0, 1) WC_STRING(expr)
bool Parser::par_arith() {
  mLex.consume();  // ((
  auto text = mLex.read_arith();
  if (not text) return error_near(mLex.peek());
  emit(make_wc_cmd(WC_ARITH, 0, 1));
  emit_str(s::move(*text));
  return true;
}

// Split a redirection token `text` (produced by the lexer) into an optional
// leading fd prefix (as an int, or -1 when absent) and the operator string.
// `2>&1` → (2, ">&"), `>>` → (-1, ">>"), `3<` → (3, "<").  The special form
// `2>&1` keeps `1` as a separate argument the caller reads next — this
// helper only detects the fd BEFORE the operator, not after.
static s::pair<int, str> split_redir_token(const str& text) {
  if (not text.empty() and text[0] == '{') {
    auto close = text.find('}');
    return {-1, text.substr(close + 1)};
  }
  s::size_t i = 0;
  while (i < text.size()
         and s::isdigit(static_cast<unsigned char>(text[i]))) ++i;
  if (i == 0) return {-1, text};
  if (i >= text.size()) return {-1, text};
  int fd = s::atoi(text.substr(0, i).c_str());
  return {fd, text.substr(i)};
}

static bool op_to_redir_type(strv op, RedirType& out) noexcept {
  if (op == "<")   { out = REDIR_READ;       return true; }
  if (op == ">")   { out = REDIR_WRITE;      return true; }
  if (op == ">>")  { out = REDIR_APPEND;     return true; }
  if (op == ">|")  { out = REDIR_CLOBBER;    return true; }
  if (op == "<>")  { out = REDIR_READWRITE;  return true; }
  if (op == "<<")  { out = REDIR_HEREDOC;    return true; }
  if (op == "<<-") { out = REDIR_HEREDOCD;   return true; }
  if (op == "<<<") { out = REDIR_HERESTR;    return true; }
  if (op == ">&")  { out = REDIR_MERGE;      return true; }
  if (op == "<&")  { out = REDIR_IN_DUP;     return true; }
  if (op == "&>")  { out = REDIR_MERGEOUT;   return true; }
  if (op == "&>>" or op == ">>&") { out = REDIR_APPEND_ERR; return true; }
  if (op == ">>|") { out = REDIR_APPEND_CLOBBER; return true; }
  if (op == "&>|" or op == ">&|") { out = REDIR_MERGEOUT_CLOBBER; return true; }
  if (op == "&>>|" or op == ">>&|") { out = REDIR_APPEND_ERR_CLOBBER; return true; }
  return false;
}

opt<vec<s::pair<s::size_t, s::size_t>>> word_spans(strv text, bool comments,
                                                   const AliasTable* aliases) {
  vec<s::pair<s::size_t, s::size_t>> spans;
  StringInputSource in{str(text)};
  Lexer lex{in};
  if (comments) lex.push_state(LEX_SKIPCOMMENTS);
  lex.record_spans(&spans);
  // Parsed as the shell parses the line, with its aliases, so here-documents
  // and array assignments are read as zsh's lexer reads them.
  Parser parser{lex};
  parser.set_aliases(aliases);
  if (not parser.parse() or lex.had_heredoc()) return s::nullopt;
  return spans;
}

// Quote removal on a here-doc delimiter, reporting whether any quoting
// was there (which makes the body literal).  Inside '…' everything is
// literal; inside "…" a backslash escapes only " $ ` and \; elsewhere
// it escapes any character; $'…' is decoded (zsh's quotesubst); nothing
// is expanded.  `'EOF'` → EOF, `E\\OF` → E\OF.
str heredoc_delimiter(strv raw, bool& quoted) {
  str out;
  quoted = false;
  char in = 0;   // the quote we are inside of, if any
  for (s::size_t i = 0; i < raw.size(); ++i) {
    char c = raw[i];
    if (in == '\'') {
      if (c == '\'') in = 0;
      else            out += c;
    } else if (c == '\\' and i + 1 < raw.size()
               and (in != '"' or s::strchr("\"$`\\", raw[i + 1]))) {
      quoted = true;
      out += raw[++i];
    } else if (in == '"') {
      if (c == '"') in = 0;
      else          out += c;
    } else if (c == '$' and i + 1 < raw.size() and raw[i + 1] == '\'') {
      quoted = true;
      s::size_t e = i + 2;
      while (e < raw.size() and raw[e] != '\'') e += raw[e] == '\\' ? 2 : 1;
      out += c_escapes(raw.substr(i + 2, s::min(e, raw.size()) - i - 2));
      i = e;
    } else if (c == '\'' or c == '"') {
      quoted = true;
      in = c;
    } else {
      out += c;
    }
  }
  return out;
}

bool Parser::par_redir() {
  mCmplx = true;   // zsh's par_cmd and par_simple
  // (A process substitution in its own place is a word: par_simple and
  // par_trailing_redirs take it before calling this.)
  LexToken op_tok = mLex.next_token();
  // Its target is out of command position: `(` starts a glob group word.
  LexScope target_scope{mLex, LEX_ARGPAREN};
  // `<(cmd` that the input ends inside, or whose commands don't parse.
  if (op_tok.text.size() >= 2 and op_tok.text[1] == '(') return procsubst_error(op_tok);
  auto [fd, op] = split_redir_token(op_tok.text);
  RedirType type;
  if (not op_to_redir_type(op, type))
    return unsupported("redirection `" + op_tok.text + "'");
  // `{name}>…`: the name goes in front of the target.
  str varid;
  if (op_tok.text[0] == '{') {
    varid = op_tok.text.substr(1, op_tok.text.find('}') - 1);
    varid += '\0';
  }

  // `>&-` and `<&-` close the fd, 1 and 0 by default.
  if (type == REDIR_MERGE or type == REDIR_IN_DUP) {
    const auto& tgt = mLex.peek();
    if (tgt.type == TokType::TK_WORD and tgt.text == "-") {
      mLex.consume();
      bool in = type == REDIR_IN_DUP;
      if (fd < 0) fd = in ? 0 : 1;
      emit(make_wc_redir(REDIR_CLOSE, fd, false, not varid.empty()));
      emit_str(varid + (in ? "<" : ">"));   // how it was written, for the text
      return true;
    }
  }

  // As zsh's par_redir: after `<`, `>`, `>|` and `<>` a process
  // substitution as the target joins the given fd to its pipe (`< <(cmd)`,
  // `2> >(cmd)`, `<> <(cmd)` reads); `> <(cmd)` and `< >(cmd)` are parse
  // errors.  Any other `=(cmd)`, `<(cmd)` or `>(cmd)` target (`>>
  // >(cmd)`, `&> >(cmd)`, `< =(cmd)`, `<<< <(cmd)`) is a word the
  // expansion runs: a path, opened as a file.
  bool pipe_op = type == REDIR_READ or type == REDIR_WRITE or type == REDIR_CLOBBER
              or type == REDIR_READWRITE;
  if (mLex.peek().type == TokType::TK_REDIR and is_procsubst(mLex.peek().text)
      and type != REDIR_HEREDOC and type != REDIR_HEREDOCD) {
    const str& t = mLex.peek().text;
    if (not pipe_op or t[0] == '=') {
      emit(make_wc_redir(type, fd, false, not varid.empty()));
      emit_str(varid + t);
      mLex.consume();
      return true;
    }
    bool out = t[0] == '>';
    bool reads = type == REDIR_READ or type == REDIR_READWRITE;
    if ((out and type == REDIR_READ) or (not out and not reads)) return error_near(mLex.peek());
    emit(make_wc_redir(out ? REDIR_PROC_OUT : REDIR_PROC_IN, fd, false, not varid.empty()));
    emit_str(varid + t.substr(2, t.size() - 3));
    mLex.consume();
    return true;
  }

  // Normal redirs: expect a WORD target.
  const auto& tgt = mLex.peek();
  if (tgt.type != TokType::TK_WORD and not is_reserved_word(tgt.type)
      and tgt.type != TokType::TK_LBRACE and not at_close_brace_word()) {
    if (tgt.type == TokType::TK_REDIR and tgt.text.size() >= 2 and tgt.text[1] == '(')
      return procsubst_error(tgt);
    // zsh's par_redir: a parse error near what came instead, at the end
    // of the input the operator (without its fd).
    if (not tgt.is_eof() or mLex.word_error()) return error_near(tgt);
    // (zsh's lexer gives one token for these spellings, named so.)
    strv named = op == ">&|" ? "&>|" : op == "&>>" ? ">>&" : op == "&>>|" ? ">>&|" : strv(op);
    error("parse error near `" + str(named) + "'");
    return false;
  }
  str target = tgt.text;
  // `< <(cmd)x`: zsh's par_redir has a pipe it can't set up when run;
  // with the wrong direction, a parse error.
  if (pipe_op and target.size() > 2 and target[1] == '('
      and (target[0] == '<' or target[0] == '>')
      and ((target[0] == '>' and type == REDIR_READ)
           or (target[0] == '<' and type != REDIR_READ and type != REDIR_READWRITE)))
    return error_near(tgt);
  mLex.consume();

  if (type == REDIR_HEREDOC or type == REDIR_HEREDOCD) {
    bool quoted = false;
    str delim = heredoc_delimiter(target, quoted);
    // (zsh's gethere strips `<<-`'s tabs from the delimiter too.)
    if (type == REDIR_HEREDOCD) delim.erase(0, delim.find_first_not_of('\t'));
    mLex.register_heredoc(delim, type == REDIR_HEREDOCD, not quoted);
    // The lexer reads the body once it reaches the end of this line;
    // parse() adds it after the delimiter as written (split_heredoc).
    emit(make_wc_redir(type, fd, quoted, not varid.empty()));
    mPendingHeredocs.push_back(emit_str(varid + target + '\0'));
    return true;
  }

  emit(make_wc_redir(type, fd, false, not varid.empty()));
  emit_str(varid + target);
  return true;
}

}  // namespace jfsh
