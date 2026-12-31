#include <jfsh/editor/syntax.h>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/lexer/input.h>
#include <jfsh/lexer/lexer.h>

// Syntax highlighting (jfsh/highlight, M16e): the kinds of
// zsh-syntax-highlighting's main highlighter, read with jfsh's lexer.

namespace jfsh {

namespace {

constexpr strv SYN_KEYS[] = {
  "unknown-token",
  "reserved-word",
  "alias",
  "suffix-alias",
  "global-alias",
  "builtin",
  "function",
  "command",
  "precommand",
  "commandseparator",
  "hashed-command",
  "autodirectory",
  "path",
  "path_prefix",
  "globbing",
  "history-expansion",
  "command-substitution",
  "command-substitution-delimiter",
  "process-substitution",
  "process-substitution-delimiter",
  "arithmetic-expansion",
  "single-hyphen-option",
  "double-hyphen-option",
  "back-quoted-argument",
  "back-quoted-argument-unclosed",
  "back-quoted-argument-delimiter",
  "single-quoted-argument",
  "single-quoted-argument-unclosed",
  "double-quoted-argument",
  "double-quoted-argument-unclosed",
  "dollar-quoted-argument",
  "dollar-quoted-argument-unclosed",
  "rc-quote",
  "dollar-double-quoted-argument",
  "back-double-quoted-argument",
  "back-dollar-quoted-argument",
  "assign",
  "redirection",
  "comment",
  "arg0",
  "default",
};
static_assert(sizeof SYN_KEYS / sizeof SYN_KEYS[0] == static_cast<s::size_t>(Syn::Count));

bool is_blank(char c) { return c == ' ' or c == '\t' or c == '\n'; }

bool is_name_char(char c) {
  return s::isalnum(static_cast<unsigned char>(c)) or c == '_';
}

// Where the `close` that ends what opened at `i` (just past the opening
// `(`, `{` or backquote) is, quotes and nested pairs skipped; npos when it
// isn't closed.  With `text` only a `${` opens another (IGNORE_BRACES).
s::size_t match_close(strv w, s::size_t i, char open, char close, bool text = false) {
  int depth = 0;
  while (i < w.size()) {
    char c = w[i];
    if (c == '\\') {
      i += 2;
      continue;
    }
    if (c == close and depth == 0) return i;
    if (open != close and c == open and (not text or w[i - 1] == '$')) {
      ++depth;
    } else if (open != close and c == close) {
      --depth;
    } else if (c == '\'' and open != '`') {
      auto e = w.find('\'', i + 1);
      if (e == strv::npos) return strv::npos;
      i = e;
    } else if (c == '"') {
      // (A `"` inside: its own `$(…)` may hold the close's character.)
      ++i;
      while (i < w.size() and w[i] != '"') {
        if (w[i] == '\\') ++i;
        else if (w[i] == '$' and i + 1 < w.size() and w[i + 1] == '(') {
          auto e = match_close(w, i + 2, '(', ')');
          if (e == strv::npos) return strv::npos;
          i = e;
        }
        ++i;
      }
      if (i >= w.size()) return strv::npos;
    }
    ++i;
  }
  return strv::npos;
}

// The lexer's input, noting how far it was read (a read at the end
// counts as one past it: more text would change what was read).
struct TrackedInput : StringInputSource {
  using StringInputSource::StringInputSource;

  int next_char() override {
    int c = StringInputSource::next_char();
    read_to = s::max(read_to, c == -1 ? pos() + 1 : pos());
    return c;
  }

  s::size_t read_to = 0;
};

// Reads a line (or a `$( … )`'s text) and records its spans.
struct Scanner {
  using State = SyntaxHighlighter::State;

  // Reads `text` from `from` with `st`, the spans offset by `base`;
  // records restarts when `restarts` is given.
  void scan(strv text, s::size_t from, State st, s::size_t base,
            vec<SyntaxHighlighter::Restart>* restarts);

  void add(s::size_t b, s::size_t e, Syn kind) {
    if (e > b and kind != Syn::Default)
      out.push_back({static_cast<s::uint32_t>(b), static_cast<s::uint32_t>(e), kind});
  }
  // The quotes, substitutions and history references in word `w`, which
  // starts at `at`.
  void inside(strv w, s::size_t at);
  // `$( … )` and the like: the delimiters, the text between read as
  // commands.
  void substitution(strv w, s::size_t at, s::size_t open_len, s::size_t close, Syn delim);
  // An argument (or a redirection's target): options, paths, globs.
  void argument(strv w, s::size_t at, bool last);
  // A word (or a reserved word, `type`) at `at`, as `st` says it reads;
  // `last`: the line ends with it; `next`: the first character after the
  // blanks after it.
  void word(TokType type, strv raw, s::size_t at, bool last, char next, State& st);
  bool plain(strv w) const {
    return w.find_first_of("'\"`$\\") == strv::npos;
  }
  bool option(OptIndex o) const { return env.opts and env.opts->get(o); }

  Syn command_kind(strv w) {
    auto [it, fresh] = answers.commands.try_emplace(str(w), Syn::Default);
    if (fresh and env.command_kind) it->second = env.command_kind(it->first);
    return it->second;
  }
  Syn path_kind(strv w, bool last) {
    // (The line's last word may be the start of a name: asked each time.)
    if (last) return env.path_kind(str(w), true);
    auto [it, fresh] = answers.paths.try_emplace(str(w), Syn::Default);
    if (fresh) it->second = env.path_kind(it->first, false);
    return it->second;
  }

  const SyntaxEnv&              env;
  vec<SynSpan>&                 out;
  SyntaxHighlighter::Answers&   answers;
  s::size_t                     text_end = 0;   // the whole line's length, for `last`
  // At each restart recorded: true when the rest is known (the last
  // line's, after the change), which ends the reading.
  func<bool(s::size_t at, const State& st)> resync = {};
};

void Scanner::substitution(strv w, s::size_t at, s::size_t open_len, s::size_t close, Syn delim) {
  add(at, at + open_len, delim);
  s::size_t inner_end = close == strv::npos ? w.size() : close;
  if (inner_end > open_len) {
    Scanner sub{env, out, answers, 0};
    strv inner = w.substr(open_len, inner_end - open_len);
    sub.text_end = inner.size() + 1;   // (no word in it is the line's last)
    sub.scan(inner, 0, State{}, at + open_len, nullptr);
  }
  if (close != strv::npos) add(at + close, at + close + 1, delim);
}

void Scanner::inside(strv w, s::size_t at) {
  bool bang = option(OPT_BANGHIST);
  auto history = [&](s::size_t i) -> s::size_t {
    // `!!`, `!$`, `!-2`, `!foo`: the event and what selects it.
    if (not bang or i + 1 >= w.size() or is_blank(w[i + 1]) or w[i + 1] == '='
        or w[i + 1] == '(' or w[i + 1] == '"')
      return 0;
    s::size_t j = i + 1;
    if (strv("!$^*#").find(w[j]) != strv::npos) {
      ++j;
    } else {
      while (j < w.size() and (is_name_char(w[j]) or w[j] == '-' or w[j] == '.' or w[j] == '/'))
        ++j;
    }
    return j > i + 1 ? j - i : 0;
  };
  for (s::size_t i = 0; i < w.size();) {
    char c = w[i];
    if (c == '\\') {
      i += 2;
      continue;
    }
    if (c == '\'') {
      auto e = w.find('\'', i + 1);
      if (e == strv::npos) {
        add(at + i, at + w.size(), Syn::SingleQuotedArgumentUnclosed);
        return;
      }
      add(at + i, at + e + 1, Syn::SingleQuotedArgument);
      // RC_QUOTES: `''` inside is a quote.
      if (option(OPT_RCQUOTES))
        for (s::size_t k = i + 1; k + 1 < e; ++k)
          if (w[k] == '\'' and w[k + 1] == '\'') add(at + k, at + k + 2, Syn::RcQuote);
      i = e + 1;
      continue;
    }
    if (c == '$' and i + 1 < w.size() and w[i + 1] == '\'') {
      s::size_t j = i + 2;
      s::size_t first = out.size();
      add(at + i, at + w.size(), Syn::DollarQuotedArgumentUnclosed);
      bool closed = false;
      while (j < w.size()) {
        if (w[j] == '\\' and j + 1 < w.size()) {
          add(at + j, at + j + 2, Syn::BackDollarQuotedArgument);
          j += 2;
          continue;
        }
        if (w[j] == '\'') {
          closed = true;
          break;
        }
        ++j;
      }
      if (closed) {
        out[first] = {static_cast<s::uint32_t>(at + i), static_cast<s::uint32_t>(at + j + 1),
                      Syn::DollarQuotedArgument};
        i = j + 1;
        continue;
      }
      return;
    }
    if (c == '$' and w.substr(i).starts_with("$((")) {
      auto e = match_close(w, i + 3, '(', ')');
      if (e != strv::npos and e + 1 < w.size() and w[e + 1] == ')') {
        add(at + i, at + e + 2, Syn::ArithmeticExpansion);
        i = e + 2;
        continue;
      }
    }
    if (c == '$' and i + 1 < w.size() and w[i + 1] == '(') {
      auto e = match_close(w, i + 2, '(', ')');
      strv sub = w.substr(i);
      substitution(sub, at + i, 2, e == strv::npos ? strv::npos : e - i,
                   Syn::CommandSubstitutionDelimiter);
      if (e == strv::npos) return;
      i = e + 1;
      continue;
    }
    if (c == '$' and i + 1 < w.size() and (w[i + 1] == '{' or w[i + 1] == '[')) {
      auto e = match_close(w, i + 2, w[i + 1], w[i + 1] == '{' ? '}' : ']',
                           w[i + 1] == '{' and option(OPT_IGNOREBRACES));
      if (e == strv::npos) return;
      i = e + 1;
      continue;
    }
    if (c == '`') {
      auto e = match_close(w, i + 1, '`', '`');
      if (e == strv::npos) {
        add(at + i, at + w.size(), Syn::BackQuotedArgumentUnclosed);
        add(at + i, at + i + 1, Syn::BackQuotedArgumentDelimiter);
        return;
      }
      add(at + i, at + e + 1, Syn::BackQuotedArgument);
      add(at + i, at + i + 1, Syn::BackQuotedArgumentDelimiter);
      add(at + e, at + e + 1, Syn::BackQuotedArgumentDelimiter);
      i = e + 1;
      continue;
    }
    if ((c == '<' or c == '>') and i + 1 < w.size() and w[i + 1] == '(') {
      auto e = match_close(w, i + 2, '(', ')');
      strv sub = w.substr(i);
      substitution(sub, at + i, 2, e == strv::npos ? strv::npos : e - i,
                   Syn::ProcessSubstitutionDelimiter);
      if (e == strv::npos) return;
      i = e + 1;
      continue;
    }
    if (c == '!') {
      if (s::size_t n = history(i)) {
        add(at + i, at + i + n, Syn::HistoryExpansion);
        i += n;
        continue;
      }
    }
    if (c == '"') {
      s::size_t first = out.size();
      add(at + i, at + w.size(), Syn::DoubleQuotedArgumentUnclosed);
      s::size_t j = i + 1;
      bool closed = false;
      while (j < w.size()) {
        char d = w[j];
        if (d == '"') {
          closed = true;
          break;
        }
        if (d == '\\' and j + 1 < w.size()) {
          if (strv("\"\\$`").find(w[j + 1]) != strv::npos)
            add(at + j, at + j + 2, Syn::BackDoubleQuotedArgument);
          j += 2;
          continue;
        }
        if (d == '$' and j + 1 < w.size() and w[j + 1] == '(') {
          if (w.substr(j).starts_with("$((")) {
            auto a = match_close(w, j + 3, '(', ')');
            if (a != strv::npos and a + 1 < w.size() and w[a + 1] == ')') {
              add(at + j, at + a + 2, Syn::ArithmeticExpansion);
              j = a + 2;
              continue;
            }
          }
          auto e = match_close(w, j + 2, '(', ')');
          substitution(w.substr(j), at + j, 2, e == strv::npos ? strv::npos : e - j,
                       Syn::CommandSubstitutionDelimiter);
          if (e == strv::npos) {
            j = w.size();
            break;
          }
          j = e + 1;
          continue;
        }
        if (d == '$' and j + 1 < w.size() and (w[j + 1] == '{' or w[j + 1] == '[')) {
          auto e = match_close(w, j + 2, w[j + 1], w[j + 1] == '{' ? '}' : ']',
                               w[j + 1] == '{' and option(OPT_IGNOREBRACES));
          s::size_t end = e == strv::npos ? w.size() : e + 1;
          add(at + j, at + end, Syn::DollarDoubleQuotedArgument);
          j = end;
          continue;
        }
        if (d == '$' and j + 1 < w.size()
            and (is_name_char(w[j + 1]) or strv("@*#?$!-").find(w[j + 1]) != strv::npos)) {
          s::size_t k = j + 1;
          if (is_name_char(w[k])) {
            while (k < w.size() and is_name_char(w[k])) ++k;
          } else {
            ++k;
          }
          add(at + j, at + k, Syn::DollarDoubleQuotedArgument);
          j = k;
          continue;
        }
        if (d == '`') {
          auto e = match_close(w, j + 1, '`', '`');
          s::size_t end = e == strv::npos ? w.size() : e + 1;
          add(at + j, at + end, Syn::BackQuotedArgument);
          add(at + j, at + j + 1, Syn::BackQuotedArgumentDelimiter);
          if (e != strv::npos) add(at + e, at + e + 1, Syn::BackQuotedArgumentDelimiter);
          j = end;
          continue;
        }
        if (d == '!') {
          if (s::size_t n = history(j)) {
            add(at + j, at + j + n, Syn::HistoryExpansion);
            j += n;
            continue;
          }
        }
        ++j;
      }
      if (not closed) return;
      out[first] = {static_cast<s::uint32_t>(at + i), static_cast<s::uint32_t>(at + j + 1),
                    Syn::DoubleQuotedArgument};
      i = j + 1;
      continue;
    }
    ++i;
  }
}

void Scanner::argument(strv w, s::size_t at, bool last) {
  if (w.size() > 2 and w.starts_with("--")) {
    add(at, at + w.size(), Syn::DoubleHyphenOption);
  } else if (w.size() > 1 and w[0] == '-') {
    add(at, at + w.size(), Syn::SingleHyphenOption);
  } else if (plain(w) and env.global_alias and env.global_alias(str(w))) {
    add(at, at + w.size(), Syn::GlobalAlias);
    return;
  } else if (plain(w) and w.find_first_of("*?[") != strv::npos
             and (not env.opts or env.opts->get(OPT_GLOB))) {
    add(at, at + w.size(), Syn::Globbing);
  } else if (plain(w) and env.path_kind) {
    add(at, at + w.size(), path_kind(w, last));
  }
  inside(w, at);
}

void Scanner::word(TokType type, strv raw, s::size_t at, bool last, char next, State& st) {
  using T = TokType;
  const s::size_t end = at + raw.size();
  if (st.redir) {
    argument(raw, at, last);
    st.redir = st.heredoc = false;
    return;
  }
  bool keyword = type != T::TK_WORD and type != T::TK_STRING;
  if (keyword and (st.command or (type == T::TK_IN and (st.expect == State::ForIn
                                                        or st.expect == State::CaseIn))
                   or (type == T::TK_DO and st.expect == State::ForIn)
                   or (type == T::TK_ESAC and st.expect == State::CasePattern))) {
    add(at, end, Syn::ReservedWord);
    st.precmd = false;
    switch (type) {
      case T::TK_FOR: case T::TK_SELECT: case T::TK_FOREACH:
        st.command = false;
        st.expect  = State::ForVar;

      break; case T::TK_CASE:
        st.command = false;
        st.expect  = State::CaseWord;

      break; case T::TK_IN:
        st.command = false;
        st.expect  = st.expect == State::CaseIn ? State::CasePattern : State::ForWords;

      break; case T::TK_REPEAT:
        st.command = false;
        st.expect  = State::RepeatCount;

      break; case T::TK_FUNCTION:
        st.command = false;
        st.expect  = State::FuncName;

      break; case T::TK_FI: case T::TK_DONE: case T::TK_ESAC: case T::TK_END:
        st.command = false;
        st.expect  = State::None;

      break; default:   // if, then, else, elif, do, while, until, time, coproc, always
        st.command = true;
        st.expect  = State::None;
    }
    return;
  }
  switch (st.expect) {
    case State::ForVar:
      st.expect = State::ForIn;
      return;

    case State::CaseWord:
      argument(raw, at, last);
      st.expect = State::CaseIn;
      return;

    case State::CasePattern: {
      // An arm's pattern in zsh's optional parentheses, `(a|b) cmd`,
      // unless a `)` or `|` follows: then the group is the pattern's
      // (par_case).
      auto close = raw.starts_with('(') ? match_close(raw, 1, '(', ')') : strv::npos;
      if (close == raw.size() - 1 and next != ')' and next != '|') {
        add(at, at + 1, Syn::ReservedWord);
        inside(raw.substr(1, close - 1), at + 1);
        add(at + close, end, Syn::ReservedWord);
        st.expect  = State::None;
        st.command = true;
        return;
      }
      inside(raw, at);
      return;
    }

    case State::FuncName:
      add(at, end, Syn::Function);
      st.expect  = State::None;
      st.command = true;
      return;

    case State::RepeatCount:
      argument(raw, at, last);
      st.expect  = State::None;
      st.command = true;
      return;

    case State::ForIn:
      // `for x y z in …`: more names.
      return;

    default:
      break;
  }
  if (st.cond) {
    if (raw == "]]") {
      add(at, end, Syn::ReservedWord);
      st.cond    = false;
      st.command = false;
    } else {
      argument(raw, at, last);
    }
    return;
  }
  if (not st.command) {
    argument(raw, at, last);
    return;
  }
  // In command position: an assignment, `[[`, or the command word.
  s::size_t k = 0;
  while (k < raw.size() and is_name_char(raw[k])) ++k;
  if (k > 0 and k < raw.size() and raw[k] == '[') {
    auto close = match_close(raw, k + 1, '[', ']');
    k = close == strv::npos ? 0 : close + 1;
  }
  if (k < raw.size() and raw[k] == '+') ++k;
  if (k > 0 and not s::isdigit(static_cast<unsigned char>(raw[0])) and k < raw.size()
      and raw[k] == '=') {
    add(at, end, Syn::Assign);
    strv value = raw.substr(k + 1);
    s::size_t vat = at + k + 1;
    if (value.starts_with('(')) {
      auto close = match_close(value, 1, '(', ')');
      s::size_t vend = close == strv::npos ? value.size() : close;
      inside(value.substr(1, vend - 1), vat + 1);
    } else {
      inside(value, vat);
    }
    return;
  }
  if (raw == "[[") {
    add(at, end, Syn::ReservedWord);
    st.cond    = true;
    st.command = false;
    return;
  }
  if (st.precmd and raw.size() > 1 and raw[0] == '-') {
    add(at, end, raw.starts_with("--") ? Syn::DoubleHyphenOption : Syn::SingleHyphenOption);
    return;
  }
  Syn kind = plain(raw) ? command_kind(raw) : Syn::Default;
  st.cmd_span = kind == Syn::Default ? -1 : static_cast<s::int32_t>(out.size());
  add(at, end, kind);
  if (not plain(raw)) inside(raw, at);
  st.precmd  = kind == Syn::Precommand;
  st.command = st.precmd;
}

void Scanner::scan(strv text, s::size_t from, State st, s::size_t base,
                   vec<SyntaxHighlighter::Restart>* restarts) {
  TrackedInput in{str(text)};
  in.seek(from);
  Lexer lex{in};
  lex.set_options(env.opts);
  lex.set_alias_expansion(false);
  vec<s::pair<s::size_t, s::size_t>> spans;
  lex.record_spans(&spans);
  const bool comments = option(OPT_INTERACTIVECOMMENTS);
  bool heredoc_pending = false;
  s::size_t last_end = from;
  for (;;) {
    LexFlags flags = comments ? LEX_SKIPCOMMENTS : LEX_NORMAL;
    if (st.cond)
      flags = static_cast<LexFlags>(flags | LEX_COND);
    else if (st.expect == State::CasePattern)
      flags = static_cast<LexFlags>(flags | LEX_CASEPAT);
    else if (not st.command and not st.redir and st.expect != State::ForVar
             and st.expect != State::ForIn and st.expect != State::ForList)
      flags = static_cast<LexFlags>(flags | LEX_ARGPAREN);
    // (The command word, for a `()` straight after it.)
    s::int32_t cmd_span = s::exchange(st.cmd_span, -1);
    lex.push_state(flags);
    s::size_t nspans = spans.size();
    LexToken tok = lex.next_token();
    lex.pop_state();
    if (tok.is_eof() or spans.size() == nspans) {
      // A comment the line ends in.
      s::size_t p = last_end;
      while (p < text.size() and (text[p] == ' ' or text[p] == '\t')) ++p;
      if (comments and p < text.size() and text[p] == '#')
        add(base + p, base + text.size(), Syn::Comment);
      return;
    }
    auto [b, e] = spans.back();
    e = s::min(e, text.size());
    last_end = e;
    strv raw = text.substr(b, e - b);
    s::size_t at = base + b;
    auto separator = [&](Syn kind) {
      add(at, base + e, kind);
      st.redir = st.heredoc = false;
      st.precmd = false;
    };
    using T = TokType;
    switch (tok.type) {
      case T::TK_NEWLINE:
        if (raw.starts_with('#')) add(at, base + e - 1, Syn::Comment);
        st.command = not st.cond;
        st.redir = st.heredoc = st.precmd = false;
        if (st.expect != State::CasePattern) st.expect = State::None;
        heredoc_pending = false;

      break; case T::TK_PIPE:
        // (Between a case arm's patterns: part of them.)
        if (st.expect == State::CasePattern) break;
        separator(Syn::CommandSeparator);
        if (not st.cond) {
          st.command = true;
          st.expect  = State::None;
        }

      break; case T::TK_SEMI: case T::TK_AMP: case T::TK_AMPAMP:
      case T::TK_PIPEPIPE: case T::TK_PIPEAMP:
        separator(Syn::CommandSeparator);
        if (not st.cond) {
          st.command = true;
          if (st.expect != State::CasePattern) st.expect = State::None;
        }

      break; case T::TK_DSEMI: case T::TK_SEMIAMP: case T::TK_SEMIBAR:
        separator(Syn::CommandSeparator);
        st.command = false;
        st.expect  = State::CasePattern;

      break; case T::TK_BANG:
        add(at, base + e, st.command ? Syn::ReservedWord : Syn::Default);

      break; case T::TK_LPAREN:
        if (st.expect == State::CasePattern) {
          add(at, base + e, Syn::ReservedWord);
        } else if (st.expect == State::ForIn) {
          // `for x (a b) cmd`: the words in parentheses.
          add(at, base + e, Syn::ReservedWord);
          st.expect = State::ForList;
        } else if (st.cond) {
          // (grouping)
        } else if (st.command) {
          add(at, base + e, Syn::ReservedWord);
        } else if (tok.inout and cmd_span >= 0) {
          // `name ()`: a function's definition.
          out[static_cast<s::size_t>(cmd_span)].kind = Syn::Function;
          add(at, base + e, Syn::ReservedWord);
          st.command = true;
        } else {
          add(at, base + e, Syn::UnknownToken);
        }

      break; case T::TK_RPAREN:
        if (st.expect == State::CasePattern or st.expect == State::ForList) {
          add(at, base + e, Syn::ReservedWord);
          st.expect  = State::None;
          st.command = true;
        } else if (not st.cond) {
          // (After `()`, the body follows.)
          bool inout = b > 0 and text[b - 1] == '(';
          add(at, base + e, Syn::ReservedWord);
          st.command = inout;
        }

      break; case T::TK_DLPAREN: {
        bool cmd = st.command or st.expect == State::ForVar;
        auto arith = lex.read_arith(st.expect == State::ForVar);
        s::size_t end = s::min(lex.pos(), text.size());
        last_end = end;
        if (cmd) {
          add(at, at + 2, Syn::ReservedWord);
          if (arith and end >= b + 4) add(base + end - 2, base + end, Syn::ReservedWord);
        } else {
          add(at, base + end, Syn::ArithmeticExpansion);
        }
        // (After `for ((…))` comes `do`, or a command in the short form.)
        st.command = st.expect == State::ForVar;
        st.expect  = State::None;
      }

      break; case T::TK_LBRACE:
        if (st.command) add(at, base + e, Syn::ReservedWord);
        else            argument(raw, at, false);

      break; case T::TK_RBRACE:
        if (st.command or st.expect == State::None) {
          add(at, base + e, Syn::ReservedWord);
          st.command = false;
        }

      break; case T::TK_REDIR: {
        s::size_t paren = raw.find('(');
        if (paren != strv::npos and paren > 0 and paren < 3) {
          // `<( … )`, `>( … )`, `=( … )`.
          auto close = match_close(raw, paren + 1, '(', ')');
          substitution(raw, at, paren + 1, close, Syn::ProcessSubstitutionDelimiter);
          break;
        }
        add(at, base + e, Syn::Redirection);
        st.redir = true;
        // A here-document: its delimiter comes next, its text on the lines
        // after this one, which the lexer leaves out.
        st.heredoc      = raw.find("<<") != strv::npos and raw.find("<<<") == strv::npos;
        st.heredoc_dash = raw.ends_with("<<-");
      }

      break; case T::TK_LEXERR:
        add(at, base + e, Syn::UnknownToken);

      break; default:
        if (st.redir and st.heredoc) {
          str delim;
          bool quoted = false;
          for (char c : raw) {
            if (c == '\'' or c == '"' or c == '\\') quoted = true;
            else delim += c;
          }
          lex.register_heredoc(delim, st.heredoc_dash, not quoted);
          heredoc_pending = true;
        }
        s::size_t n = e;
        while (n < text.size() and (text[n] == ' ' or text[n] == '\t')) ++n;
        word(tok.type, raw, at, base + e >= text_end, n < text.size() ? text[n] : '\0', st);
    }
    // A command starts here: where a changed line can be read again from,
    // unless the lexer had read further than the separator's next
    // character (inside a `((` that turned out to be subshells: what it
    // decides depends on what follows, and it reads that text again).
    if (restarts and st.command and not heredoc_pending and not st.cond
        and in.read_to <= e + 1
        and st.expect == State::None
        and (tok.type == T::TK_NEWLINE or tok.type == T::TK_SEMI or tok.type == T::TK_AMP
             or tok.type == T::TK_AMPAMP or tok.type == T::TK_PIPE
             or tok.type == T::TK_PIPEPIPE or tok.type == T::TK_PIPEAMP)) {
      State saved = st;
      restarts->push_back({e, out.size(), saved});
      if (resync and resync(e, saved)) return;
    }
  }
}

}  // namespace

strv syn_key(Syn kind) noexcept {
  return SYN_KEYS[static_cast<s::size_t>(kind)];
}

Syn syn_fallback(Syn kind) noexcept {
  switch (kind) {
    case Syn::Alias: case Syn::SuffixAlias: case Syn::Builtin: case Syn::Function:
    case Syn::Command: case Syn::Precommand: case Syn::HashedCommand: case Syn::Autodirectory:
      return Syn::Arg0;
    case Syn::GlobalAlias:                  return Syn::DollarDoubleQuotedArgument;
    case Syn::PathPrefix:                   return Syn::Path;
    case Syn::SingleQuotedArgumentUnclosed: return Syn::SingleQuotedArgument;
    case Syn::DoubleQuotedArgumentUnclosed: return Syn::DoubleQuotedArgument;
    case Syn::DollarQuotedArgumentUnclosed: return Syn::DollarQuotedArgument;
    case Syn::BackQuotedArgumentUnclosed:   return Syn::BackQuotedArgument;
    case Syn::CommandSubstitutionDelimiter: return Syn::CommandSubstitution;
    case Syn::ProcessSubstitutionDelimiter: return Syn::ProcessSubstitution;
    case Syn::BackQuotedArgumentDelimiter:  return Syn::BackQuotedArgument;
    default:                                return Syn::Default;
  }
}

const vec<s::pair<strv, strv>>& syn_default_styles() {
  // zsh-syntax-highlighting's main highlighter's defaults.
  static const vec<s::pair<strv, strv>> styles = {
    {"default", "none"},
    {"unknown-token", "fg=red,bold"},
    {"reserved-word", "fg=yellow"},
    {"suffix-alias", "fg=green,underline"},
    {"global-alias", "fg=cyan"},
    {"precommand", "fg=green,underline"},
    {"commandseparator", "none"},
    {"autodirectory", "fg=green,underline"},
    {"path", "underline"},
    {"globbing", "fg=blue"},
    {"history-expansion", "fg=blue"},
    {"command-substitution", "none"},
    {"command-substitution-delimiter", "fg=magenta"},
    {"process-substitution", "none"},
    {"process-substitution-delimiter", "fg=magenta"},
    {"single-hyphen-option", "none"},
    {"double-hyphen-option", "none"},
    {"back-quoted-argument", "none"},
    {"back-quoted-argument-delimiter", "fg=magenta"},
    {"single-quoted-argument", "fg=yellow"},
    {"double-quoted-argument", "fg=yellow"},
    {"dollar-quoted-argument", "fg=yellow"},
    {"rc-quote", "fg=cyan"},
    {"dollar-double-quoted-argument", "fg=cyan"},
    {"back-double-quoted-argument", "fg=cyan"},
    {"back-dollar-quoted-argument", "fg=cyan"},
    {"assign", "none"},
    {"redirection", "fg=yellow"},
    {"comment", "fg=black,bold"},
    {"arg0", "fg=green"},
  };
  return styles;
}

void SyntaxHighlighter::reset() {
  mAnswers = {};
  mText.clear();
  mSpans.clear();
  mRestarts.clear();
  mValid = false;
}

const vec<SynSpan>& SyntaxHighlighter::highlight(strv text, const SyntaxEnv& env) {
  if (mValid and text == mText) {
    mScanFrom = mScanEnd = text.size();
    return mSpans;
  }
  // What changed: bytes [p, old size - suffix) of the last line became
  // [p, new size - suffix).  Reading starts at the last command start
  // before p (the token before a start looks one character past it, so
  // that one must be the same too), and stops at the first start after
  // the change where the last reading had one in the same state: the
  // rest is the last line's, moved.
  s::size_t p = 0, suffix = 0;
  if (mValid) {
    s::size_t n = s::min(text.size(), mText.size());
    while (p < n and text[p] == mText[p]) ++p;
    while (suffix < n - p and text[text.size() - 1 - suffix] == mText[mText.size() - 1 - suffix])
      ++suffix;
  } else {
    mSpans.clear();
    mRestarts.clear();
  }
  vec<SynSpan> old_spans    = s::move(mSpans);
  vec<Restart> old_restarts = s::move(mRestarts);
  auto keep = s::lower_bound(old_restarts.begin(), old_restarts.end(), p,
                             [](const Restart& r, s::size_t at) { return r.at < at; });
  Restart from;
  if (keep != old_restarts.begin()) from = *(keep - 1);
  mRestarts.assign(old_restarts.begin(), keep);
  mSpans.assign(old_spans.begin(), old_spans.begin() + static_cast<s::ptrdiff_t>(from.nspans));
  mScanFrom = from.at;

  const s::size_t unchanged = text.size() - suffix;   // the new text's from here
  const auto delta = static_cast<s::ptrdiff_t>(text.size())
                   - static_cast<s::ptrdiff_t>(mText.size());
  opt<s::size_t> tail;   // the old restart the reading met
  Scanner sc{env, mSpans, mAnswers, text.size()};
  if (mValid) {
    sc.resync = [&](s::size_t at, const State& st) {
      if (at < unchanged) return false;
      auto old_at = static_cast<s::size_t>(static_cast<s::ptrdiff_t>(at) - delta);
      auto it = s::lower_bound(keep, old_restarts.end(), old_at,
                               [](const Restart& r, s::size_t a) { return r.at < a; });
      if (it == old_restarts.end() or it->at != old_at or not (it->st == st)) return false;
      tail = static_cast<s::size_t>(it - old_restarts.begin());
      return true;
    };
  }
  sc.scan(text, from.at, from.st, 0, &mRestarts);
  if (tail) {
    const Restart& met = old_restarts[*tail];
    const s::size_t base = mSpans.size();
    for (s::size_t i = met.nspans; i < old_spans.size(); ++i) {
      SynSpan sp = old_spans[i];
      sp.start = static_cast<s::uint32_t>(sp.start + delta);
      sp.end   = static_cast<s::uint32_t>(sp.end + delta);
      mSpans.push_back(sp);
    }
    for (s::size_t i = *tail + 1; i < old_restarts.size(); ++i) {
      Restart r = old_restarts[i];
      r.at     = static_cast<s::size_t>(static_cast<s::ptrdiff_t>(r.at) + delta);
      r.nspans = r.nspans - met.nspans + base;
      mRestarts.push_back(r);
    }
    mScanEnd = static_cast<s::size_t>(static_cast<s::ptrdiff_t>(met.at) + delta);
  } else {
    mScanEnd = text.size();
  }
  mText  = str(text);
  mValid = true;
  return mSpans;
}

}  // namespace jfsh
