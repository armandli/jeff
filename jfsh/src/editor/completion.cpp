// The completion engine and the editor's completion widgets.  Parts are
// derived from zsh 5.9's Src/Zle: check_param and makecomplist's
// $IPREFIX/$ISUFFIX (compcore.c), get_comp_string's subscript and addx
// rules, docomplete's expansion test, cmphaswilds and checkparams
// (zle_tricky.c), ztat, file_type, matchcmp, bld_all_str and do_single's
// parameter suffix (compresult.c, compcore.c, utils.c).
// zsh's copyright and licence:
//
// Copyright (c) 1992-1997 Paul Falstad
// All rights reserved.
//
// Permission is hereby granted, without written agreement and without
// license or royalty fees, to use, copy, modify, and distribute this
// software and to distribute modified versions of this software for any
// purpose, provided that the above copyright notice and the following two
// paragraphs appear in all copies of this software.
//
// In no event shall Paul Falstad or the Zsh Development Group be liable to
// any party for direct, indirect, special, incidental, or consequential
// damages arising out of the use of this software and its documentation,
// even if Paul Falstad and the Zsh Development Group have been advised of
// the possibility of such damage.
//
// Paul Falstad and the Zsh Development Group specifically disclaim any
// warranties, including, but not limited to, the implied warranties of
// merchantability and fitness for a particular purpose.  The software
// provided hereunder is on an "as is" basis, and Paul Falstad and the Zsh
// Development Group have no obligation to provide maintenance, support,
// updates, enhancements, or modifications.

#include <jfsh/editor/completion.h>

#include <cstring>
#include <cwctype>
#include <dirent.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/core/aliases.h>
#include <jfsh/core/sort.h>
#include <jfsh/core/utf8.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/editor.h>
#include <jfsh/glob/glob.h>

namespace jfsh {

namespace {

bool is_ident(strv s) {
  if (s.empty() or s::isdigit(static_cast<unsigned char>(s[0]))) return false;
  for (char c : s)
    if (not (s::isalnum(static_cast<unsigned char>(c)) or c == '_')) return false;
  return true;
}

// Reserved words that start a command, as zsh's $words sees them.
bool starts_command(strv w) {
  static const uset<str> words = {
    "if", "then", "else", "elif", "do", "while", "until", "!", "{", "time", "coproc",
    "nocorrect"};
  return words.contains(str(w));
}

// Where an assignment word's name (an identifier, digits or none) and
// its subscript end in the word as typed; npos when the subscript is
// still open.  (A longer word gives the same end, once it is in both.)
// The scan resumes from `st` and reads the subscript to `upto` at most,
// so a word read a character at a time is read once.
struct NameScan {
  s::size_t k = 0, end = strv::npos;
  int depth = 0;
  char q = 0;
  bool started = false, in_sub = false;
};

s::size_t assignment_name_end(strv w, NameScan& st, s::size_t upto) {
  if (not st.started) {
    st.started = true;
    s::size_t k = 0;
    if (k < w.size() and s::isdigit(static_cast<unsigned char>(w[k]))) {
      while (k < w.size() and s::isdigit(static_cast<unsigned char>(w[k]))) ++k;
    } else {
      while (k < w.size() and (s::isalnum(static_cast<unsigned char>(w[k])) or w[k] == '_')) ++k;
    }
    st.k = k;
    if (k < w.size() and w[k] == '[') st.in_sub = true;
    else st.end = k;
  }
  // (Quoted and escaped brackets in the subscript are text.)
  for (upto = s::min(upto, w.size()); st.in_sub and st.k < upto; ++st.k) {
    char c = w[st.k];
    if (st.q) {
      if (c == st.q) st.q = 0;
      else if (c == '\\' and st.q == '"') ++st.k;
    } else if (c == '\\') {
      ++st.k;
    } else if (c == '\'' or c == '"') {
      st.q = c;
    } else if (c == '[') {
      ++st.depth;
    } else if (c == ']' and --st.depth == 0) {
      st.in_sub = false;
      st.end = st.k + 1;
    }
  }
  return st.end;
}

s::size_t assignment_name_end(strv w) {
  NameScan st;
  return assignment_name_end(w, st, w.size());
}

// Where the `=` of an assignment word is (zsh's lexer: ENVSTRING, or
// ENVARRAY with a `(` after it): a name, a subscript, a `+`, then `=`;
// something before the `=`.  npos when it is none.  `k` is where the
// name and subscript end (assignment_name_end's).
s::size_t assignment_eq(strv w, s::size_t k) {
  if (k == strv::npos or k > w.size()) return strv::npos;
  if (k < w.size() and w[k] == '+') ++k;
  // (A bare `=word` is `=cmd`'s, no assignment.)
  return k > 0 and k < w.size() and w[k] == '=' ? k : strv::npos;
}

s::size_t assignment_eq(strv w) { return assignment_eq(w, assignment_name_end(w)); }

// zsh's TYPESET tokens: their `name=value` arguments are assignments.
bool is_typeset(strv w) {
  static const uset<str> words = {
    "typeset", "local", "export", "readonly", "declare", "integer", "float", "private"};
  return words.contains(str(w));
}

// Words after which the next word is a command again.
bool keeps_command_position(strv w) {
  static const uset<str> words = {
    "if", "then", "else", "elif", "do", "while", "until", "!", "{", "time",
    "exec", "noglob", "nocorrect", "command", "builtin", "-", "sudo", "doas",
    "nohup", "nice", "env", "xargs", "coproc"};
  return words.contains(str(w));
}

// zsh's ztat: stat (or lstat) `path`, and failing that the path with its
// backslashes taken out (compadd -f's words may be quoted).
bool ztat(const str& path, struct stat& st, bool link) {
  auto get = [&](const str& p) {
    return (link ? ::lstat(p.c_str(), &st) : ::stat(p.c_str(), &st)) == 0;
  };
  if (get(path)) return true;
  str plain;
  for (s::size_t i = 0; i < path.size(); ++i) {
    if (path[i] == '\\' and i + 1 < path.size()) ++i;
    plain += path[i];
  }
  return plain != path and get(plain);
}

// zsh's file_type: the LIST_TYPES mark of a file mode, 0 for none.
char file_type(mode_t mode) {
  if (S_ISBLK(mode))  return '#';
  if (S_ISCHR(mode))  return '%';
  if (S_ISDIR(mode))  return '/';
  if (S_ISFIFO(mode)) return '|';
  if (S_ISLNK(mode))  return '@';
  if (S_ISREG(mode))  return (mode & (S_IXUSR | S_IXGRP | S_IXOTH)) ? '*' : 0;
  if (S_ISSOCK(mode)) return '=';
  return '?';
}

// What zsh's lexer makes of each byte of a word, as the completion code
// looks at it: 'p' a plain (unquoted, unescaped) character, '$' and '`' an
// unquoted `$` or backquote (String, Tick), 'Q' and 'q' those in double
// quotes (Qstring, Qtick), 0 anything quoted, escaped or quoting.
vec<char> word_tokens(strv w) {
  vec<char> t(w.size() + 2, 0);
  char q = 0;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (q == '\'') {
      if (c == '\'') q = 0;
    } else if (q == '$') {   // $'...'
      if (c == '\\') ++i;
      else if (c == '\'') q = 0;
    } else if (c == '\\') {
      ++i;
    } else if (c == '\'' and q != '"') {
      q = '\'';
    } else if (c == '"') {
      q = q == '"' ? 0 : '"';
    } else if (c == '$' and q != '"' and i + 1 < w.size() and w[i + 1] == '\'') {
      q = '$';
      ++i;
    } else if (c == '$' or c == '`') {
      t[i] = q == '"' ? (c == '$' ? 'Q' : 'q') : c;
    } else if (not q) {
      t[i] = 'p';
    }
  }
  return t;
}

// zsh's test for a subscript in a word (get_comp_string): a `[` outside
// quotes that isn't closed before the end of `w`, the text of the word
// before the cursor; `[`s starting a command don't count.  `name` gets the
// name before the last such `[`; `math` says it is a `$[` (arithmetic).
bool open_bracket(strv w, bool cmd_pos, str& name, bool& math) {
  auto ident = [](char ch) { return s::isalnum(static_cast<unsigned char>(ch)) or ch == '_'; };
  vec<char> t = word_tokens(w);
  s::size_t i = 0;
  if (cmd_pos) while (i < w.size() and w[i] == '[') ++i;
  int depth = 0;
  s::size_t nnb = 0, nb = 0, ne = 0;
  if (not w.empty() and not ident(w[0])) nnb = 1;
  for (; i < w.size(); ++i) {
    char c = w[i];
    if (t[i] != 'p') {   // quoted, escaped or a token: no name goes on over it
      if (t[i] != 0 or c == '\\') nnb = i + 1;
      continue;
    }
    if (c == '[') {
      ++depth;
      nb = nnb;
      ne = i;
      math = i > 0 and t[i - 1] == '$';
    } else if (depth and c == ']') {
      --depth;
    } else if (not ident(c)) {
      nnb = i + 1;
    }
  }
  if (depth == 0) return false;
  name = nb < ne ? str(w.substr(nb, ne - nb)) : str{};
  return true;
}

// The parameter expression around the cursor in a word, as zsh's
// check_param finds it: `ispar` 1 for $name, 2 for ${name (and for one
// whose flags or modifiers the cursor is in); `in_name` when the cursor
// is in the name itself, which is then word[b, e).
struct ParamWord {
  s::size_t b = 0, e = 0;
  int       ispar   = 0;
  bool      in_name = false;
};

// zsh's skipparens on `w` from `at`: -1 when w[at] isn't `open`, else the
// depth left at the end (0: closed, `at` just after the close).
// With `text` an `open` counts only after a `$` (a `{` under IGNORE_BRACES).
int skip_parens(strv w, char open, char close, s::size_t& at, bool text = false) {
  if (at >= w.size() or w[at] != open) return -1;
  int level = 1;
  for (++at; at < w.size() and level; ++at) {
    if (w[at] == open and (not text or w[at - 1] == '$')) ++level;
    else if (w[at] == close) --level;
  }
  return level;
}

ParamWord check_param(strv w, s::size_t offs) {
  ParamWord out;
  // Which `$` are expansions (zsh's String and Qstring tokens).
  vec<char> kind = word_tokens(w);
  auto dollar = [&](s::size_t i) {
    return i < w.size() and (kind[i] == '$' or kind[i] == 'Q');
  };
  if (w.empty()) return out;
  s::size_t p = s::min(offs, w.size() - 1);
  bool found = false;
  for (;; --p) {
    if (dollar(p) and p < offs) {
      found = true;
      break;
    }
    if (p == 0) break;
  }
  if (not found) return out;
  // $$ and runs of them.
  while (p > 0 and dollar(p - 1)) --p;
  while (dollar(p + 1) and dollar(p + 2)) p += 2;
  // $(…), $[…], and a `$'` in double quotes, are no parameters.
  if (p + 1 < w.size() and (w[p + 1] == '(' or w[p + 1] == '[' or w[p + 1] == '\'')) return out;
  s::size_t b = p + 1;
  int br = 1;
  if (b < w.size() and w[b] == '{') {
    // The cursor after the closing brace: no parameter.
    s::size_t tb = b;
    if (skip_parens(w, '{', '}', tb) == 0 and tb <= offs) return out;
    ++b;
    ++br;
    // In the flags: just say it is a brace parameter.
    s::size_t fb = b;
    if (skip_parens(w, '(', ')', fb) > 0 or fb > offs) {
      out.ispar = 2;
      return out;
    }
    if (fb != b and w[b] == '(') b = fb;
  }
  while (b < w.size() and (w[b] == '^' or w[b] == '=' or w[b] == '~')) ++b;
  if (b < w.size() and (w[b] == '#' or w[b] == '+')) ++b;
  s::size_t e = b;
  while (e < w.size() and w[e] == '"') ++e;
  b = e;
  auto ident = [](char ch) { return s::isalnum(static_cast<unsigned char>(ch)) or ch == '_'; };
  // (zsh's list has `-` too, but its lexer makes a word's `-` the Dash
  // token, which the list doesn't match: `$-` is no name here.)
  if (e < w.size() and strchr("?*$!@", w[e])) {
    ++e;
  } else if (e < w.size() and s::isdigit(static_cast<unsigned char>(w[e]))) {
    while (e < w.size() and s::isdigit(static_cast<unsigned char>(w[e]))) ++e;
  } else {
    while (e < w.size() and ident(w[e])) ++e;
  }
  if (offs <= e and offs >= b) {
    out.ispar   = br >= 2 ? 2 : 1;
    out.in_name = true;
    out.b = b;
    out.e = e;
  } else if (offs > e and e < w.size() and w[e] == ':') {
    // In the modifiers, as far as zsh can guess.
    out.ispar = br >= 2 ? 2 : 1;
  }
  return out;
}

str home_of(const ParamTable& params, strv user) {
  if (user.empty()) {
    auto p = params.lookup("HOME");
    return p and p->get().is_set() ? p->get().scalar() : str{};
  }
  struct passwd* pw = ::getpwnam(str(user).c_str());
  return pw ? str(pw->pw_dir) : str{};
}

// A command word's alias expanded, as zsh's lexer does while completion
// reads the line (get_comp_string): `alias ls='ls -G'` gives _ls the
// words `ls -G`.  The words as typed and unquoted; the first expands
// again unless it names an alias already expanded.  None for no alias, or
// a text that holds more than plain words and separators (a redirection,
// a substitution), which is left as it was.
opt<vec<s::pair<str, str>>> alias_words(const CompletionSources& src, const str& name) {
  if (not src.alias) return s::nullopt;
  vec<s::pair<str, str>> out;
  vec<str> seen;
  str first = name;
  while (s::find(seen.begin(), seen.end(), first) == seen.end()) {
    auto text = src.alias(first);
    if (not text) break;
    seen.push_back(first);
    vec<s::pair<str, str>> words;
    str raw, plain;
    bool in_word = false;
    char q = 0;
    for (s::size_t i = 0; i < text->size(); ++i) {
      char c = (*text)[i];
      if (q) {
        raw += c;
        if (c == q) {
          q = 0;
        } else if (c == '\\' and q == '"' and i + 1 < text->size()) {
          raw += (*text)[++i];
          plain += (*text)[i];
        } else {
          plain += c;
        }
        continue;
      }
      if (c == ' ' or c == '\t') {
        if (in_word) words.emplace_back(s::move(raw), s::move(plain));
        raw.clear();
        plain.clear();
        in_word = false;
        continue;
      }
      // A separator starts the command again (`alias x='cd /; ls'`).
      if (strchr(";&|\n", c)) {
        if (in_word) words.emplace_back(s::move(raw), s::move(plain));
        words.clear();
        raw.clear();
        plain.clear();
        in_word = false;
        continue;
      }
      if (strchr("<>()`", c) or (c == '$' and i + 1 < text->size() and (*text)[i + 1] == '('))
        return s::nullopt;
      in_word = true;
      raw += c;
      if (c == '\'' or c == '"') {
        q = c;
      } else if (c == '\\' and i + 1 < text->size()) {
        raw += (*text)[++i];
        plain += (*text)[i];
      } else {
        plain += c;
      }
    }
    if (q) return s::nullopt;
    if (in_word) words.emplace_back(s::move(raw), s::move(plain));
    if (words.empty()) return s::nullopt;
    if (not out.empty()) out.erase(out.begin());
    out.insert(out.begin(), words.begin(), words.end());
    first = out.front().first == out.front().second ? out.front().first : str{};
    if (first.empty()) break;
  }
  if (out.empty()) return s::nullopt;
  return out;
}

// The name (identifier characters) around the cursor: [b, e).
s::pair<s::size_t, s::size_t> name_at(strv line, s::size_t cursor) {
  auto ident = [](char ch) { return s::isalnum(static_cast<unsigned char>(ch)) or ch == '_'; };
  s::size_t b = s::min(cursor, line.size()), e = b;
  while (b > 0 and ident(line[b - 1])) --b;
  while (e < line.size() and ident(line[e])) ++e;
  return {b, e};
}

}  // namespace

CompContext CompletionEngine::build_context(strv line, s::size_t cursor) const {
  CompContext ctx;
  cursor = s::min(cursor, line.size());
  ctx.line   = str(line);
  ctx.cursor = cursor;

  vec<str> args;
  // zsh's $words: the words as typed, assignments and redirections left
  // out; and the elements of a `name=(…)` array being assigned.
  vec<str> words, elements;
  // The assignments in command position before the word (zsh's clwords
  // keep them until the command word comes).
  vec<str> assigns;
  str array_param;
  // The array is a typeset's argument (`local a=(…`): its name is one of
  // the words, as zsh's lexer gives it.
  bool array_typeset = false;
  bool cmd_pos = true, redir = false, in_word = false;
  int braces = 0;   // ${ … not closed yet in the word
  int parens = 0;   // ( … of a pattern (`*(.`, `(a|b)`) not closed yet in the word
  char quote = 0;
  bool dollar_quote = false;   // the ' quote is a $'…': backslashes escape
  str cur, redirect;
  s::size_t word_start = cursor;

  // A $( … ), <( … ), >( … ), =( … ) or `…` holds a command line of its
  // own; at its end the word it is in goes on, as zsh's lexer reads it.
  // A subshell's ( … ) ends its command.  Each one open keeps the state
  // to put back.
  struct Frame {
    vec<str>  args, words, elements, assigns;
    str       array_param, cur, redirect;
    s::size_t word_start = 0;
    s::size_t from = 0;   // where the text not in `cur` starts
    int       braces = 0, parens = 0;
    char      kind = 0;   // '$' a substitution, '`' a backquoted one, '(' a subshell
    char      quote = 0;
    bool      array_typeset = false, cmd_pos = false, redir = false, in_word = false;
    bool      cond_open = false, after_precmd = false;
    s::size_t name_scan_from = strv::npos;
    NameScan  name_scan;
  };
  vec<Frame> frames;
  // Where a `(` opened a subshell in command position: a `((` there is
  // zsh's cmd_or_math, arithmetic or a subshell in a subshell.  And where
  // a `(` came right after `for` (its arithmetic form).
  vec<s::size_t> cmd_parens, for_parens;
  // Command position as zsh's lexer has it (incmdpos): after a separator,
  // a reserved word or `()`, not after a `)` (OUTPAR) or a precommand
  // such as `sudo` (only the completion's command position goes on).
  bool lex_cmd = true;
  // A [[ … ]] is open: its `(` and `)` are tokens, and its `]]` ends it.
  bool cond_open = false;
  // A precommand (`sudo`, `noglob`, …) came: the words after it are no
  // assignments or typesets for zsh's lexer, though a command follows.
  bool after_precmd = false;

  auto end_word = [&](s::size_t at) {
    if (not in_word) return;
    // An assignment before the command keeps it, as zsh's lexer does; so
    // do a redirection's target and a closing fi, done, esac or `}`.
    static const uset<str> closers = {"fi", "done", "esac", "}"};
    strv typed = line.substr(word_start, at - word_start);
    bool assigning = not after_precmd and assignment_eq(typed) != strv::npos;
    bool was_lex = lex_cmd;
    // The unquoted `]]` closing a [[ (DOUTBRACK): a command can follow.
    if (cond_open and typed == "]]") {
      cond_open = false;
      lex_cmd = true;
    } else if (not redir and not closers.contains(cur)) {
      lex_cmd = ((cmd_pos or lex_cmd) and starts_command(cur)) or (cmd_pos and assigning);
    }
    // (A `[[` only where the lexer is in command position: not after sudo.)
    if (cmd_pos and was_lex and not redir and typed == "[[") cond_open = true;
    if (cmd_pos and not redir and keeps_command_position(cur) and not starts_command(cur))
      after_precmd = true;
    str raw(line.substr(word_start, at - word_start));
    if (not array_param.empty()) {
      elements.push_back(s::move(raw));
    } else if (redir) {
      redir = false;   // a redirection's target isn't an argument
    } else if (cmd_pos) {
      if (keeps_command_position(cur)) {
        args.clear();
        assigns.clear();
        if (starts_command(cur)) words.clear();
        else                     words.push_back(s::move(raw));
      } else if (not assigning) {
        // An alias, unquoted where the lexer reads a command, gives its
        // words.
        auto expanded = was_lex and raw == cur ? alias_words(mSources, cur) : s::nullopt;
        if (expanded) {
          for (auto& [text, unquoted] : *expanded) {
            args.push_back(s::move(unquoted));
            words.push_back(s::move(text));
          }
        } else {
          args.push_back(cur);
          words.push_back(s::move(raw));
        }
        assigns.clear();
        cmd_pos = false;
      } else {
        assigns.push_back(s::move(raw));
      }
    } else {
      args.push_back(cur);
      words.push_back(s::move(raw));
    }
    cur.clear();
    in_word = false;
    braces = 0;
    parens = 0;
  };
  auto new_command = [&] {
    lex_cmd = true;
    cond_open = false;
    after_precmd = false;
    in_word = false;
    braces = 0;
    parens = 0;
    assigns.clear();
    cur.clear();
    args.clear();
    words.clear();
    cmd_pos = true;
    redir = false;
    redirect.clear();
  };
  auto start_word = [&](s::size_t at) {
    if (not in_word) {
      in_word = true;
      word_start = at;
    }
  };

  // The scan of the word name_end_in last asked about.
  s::size_t name_scan_from = strv::npos;
  NameScan  name_scan;

  // A substitution (or subshell) starting at `from`: its command line.
  auto open_sub = [&](char kind, s::size_t from) {
    frames.push_back(Frame{s::move(args), s::move(words), s::move(elements), s::move(assigns),
                           s::move(array_param), s::move(cur), s::move(redirect), word_start,
                           from, braces, parens, kind, quote, array_typeset, cmd_pos, redir,
                           in_word, cond_open, after_precmd, name_scan_from, name_scan});
    name_scan_from = strv::npos;
    quote = 0;
    array_param.clear();
    elements.clear();
    new_command();
  };
  // Its end at `to`: a subshell ends its command, a substitution goes on
  // in the word it is in.
  auto close_sub = [&](s::size_t to) {
    Frame f = s::move(frames.back());
    frames.pop_back();
    if (f.kind == '(') {
      new_command();
      return;
    }
    args           = s::move(f.args);
    words          = s::move(f.words);
    elements       = s::move(f.elements);
    assigns        = s::move(f.assigns);
    array_param    = s::move(f.array_param);
    array_typeset  = f.array_typeset;
    redirect       = s::move(f.redirect);
    cur            = s::move(f.cur) + str(line.substr(f.from, to - f.from));
    word_start     = f.word_start;
    braces         = f.braces;
    parens         = f.parens;
    quote          = f.quote;
    cmd_pos        = f.cmd_pos;
    redir          = f.redir;
    cond_open      = f.cond_open;
    after_precmd   = f.after_precmd;
    name_scan_from = f.name_scan_from;
    name_scan      = f.name_scan;
    in_word        = true;
  };

  // Where the word at `from` has its assignment name and subscript end
  // (from the word's start), in its first `len` characters: the scan
  // goes on where the last one for the word stopped, as its `(`s ask.
  // (A substitution keeps the scan of the word it is in.)
  auto name_end_in = [&](s::size_t from, s::size_t len) {
    if (from != name_scan_from) {
      name_scan_from = from;
      name_scan      = NameScan{};
    }
    s::size_t end = assignment_name_end(strv(line).substr(from, cursor - from), name_scan, len);
    return end <= len ? end : strv::npos;
  };

  s::size_t i = 0;
  while (i < cursor) {
    char c = line[i];
    if (quote == '\'') {
      if (dollar_quote and c == '\\' and i + 1 < cursor) {
        cur += line[i + 1];
        i += 2;
        continue;
      }
      if (c == '\'') quote = 0;
      else cur += c;
      ++i;
      continue;
    }
    if (quote == '"') {
      if (c == '"') quote = 0;
      else if (c == '\\' and i + 1 < cursor and strchr("\"\\$`", line[i + 1])) { cur += line[i + 1]; ++i; }
      else if (c == '$' and i + 1 < cursor and line[i + 1] == '('
               and (i + 2 >= cursor or line[i + 2] != '(')) {
        // $( … ) in double quotes: unquoted until its `)`.
        open_sub('$', i);
        i += 2;
        continue;
      } else if (c == '`') {
        open_sub('`', i);
        ++i;
        continue;
      }
      else cur += c;
      ++i;
      continue;
    }
    if (c == '\\') {
      start_word(i);
      if (i + 1 < cursor) cur += line[i + 1];
      i += 2;
      continue;
    }
    if (c == '\'' or c == '"') {
      dollar_quote = c == '\'' and in_word and cur.ends_with('$');
      start_word(i);
      quote = c;
      ++i;
      continue;
    }
    // Blanks in a ${ … } or a word's ( … ) are the word's, as zsh's lexer
    // reads them.
    if ((c == ' ' or c == '\t') and braces == 0 and parens == 0) {
      end_word(i);
      ++i;
      continue;
    }
    // $( … ), and =( … ) at a word's start (in a ${ … } too).
    if (c == '(' and in_word and not cur.empty() and (cur.back() == '$' or cur == "=")) {
      open_sub('$', i);
      ++i;
      continue;
    }
    if (c == ')' and parens == 0 and braces == 0 and array_param.empty() and not frames.empty()
        and frames.back().kind == '$') {
      close_sub(i + 1);
      ++i;
      continue;
    }
    if (c == '`') {
      if (not frames.empty() and frames.back().kind == '`') {
        close_sub(i + 1);
      } else {
        start_word(i);
        open_sub('`', i);
      }
      ++i;
      continue;
    }
    if (c == '{' and in_word and cur.ends_with('$')) ++braces;
    else if (c == '}' and braces > 0) --braces;
    if (braces > 0) {   // ${(flags)…: all one word
      cur += c;
      ++i;
      continue;
    }
    bool typeset_arg = not cmd_pos and not args.empty() and is_typeset(args[0])
                   and not after_precmd;
    // name=( … ), name+=( … ), name[sub]=( … ) (zsh's ENVARRAY).
    strv typed = in_word ? strv(line).substr(word_start, i - word_start) : strv{};
    // An assignment's value starting `=( … )` (`a==(…`, `a[1]+==(…`).
    if (c == '(' and in_word and ((cmd_pos and not after_precmd) or typeset_arg)
        and array_param.empty() and typed.ends_with("==")
        and assignment_eq(typed.substr(0, typed.size() - 1),
                          name_end_in(word_start, typed.size() - 1))
              == typed.size() - 2) {
      open_sub('$', i);
      ++i;
      continue;
    }
    if (c == '(' and in_word and ((cmd_pos and not after_precmd) or typeset_arg)
        and array_param.empty() and typed.ends_with('=')
        and assignment_eq(typed, name_end_in(word_start, typed.size())) == typed.size() - 1) {
      array_param = cur.substr(0, cur.size() - 1);
      array_typeset = typeset_arg;
      elements.clear();
      if (typeset_arg) elements.push_back(array_param);
      cur.clear();
      in_word = false;
      ++i;
      continue;
    }
    // A `(` in a word, or starting one that isn't a command, is the
    // word's (a glob qualifier or a group, as zsh's lexer has it), and so
    // are the `|` and `)` in it.
    if (c == '(' and i + 1 < cursor and line[i + 1] == ')') {
      // `()` (zsh's INOUTPAR, wherever it is: `f ()`, `function f ()`):
      // a function's definition, its body a command.
      end_word(i);
      new_command();
      i += 2;
      continue;
    }
    // In a [[ … ]] a `(` or `)` between words is a token of its own.
    if ((c == '(' or (c == ')' and parens == 0)) and not in_word and cond_open) {
      ++i;
      continue;
    }
    if (c == ')' and parens == 0 and cond_open) {
      end_word(i);
      ++i;
      continue;
    }
    // Where zsh's lexer is in command position (or after `repeat N`) a `(`
    // opens a subshell (or cmd_or_math).
    bool cmd_next = lex_cmd or (args.size() == 2 and args[0] == "repeat" and not in_word);
    if (c == '(' and not in_word and args.size() == 1 and args[0] == "for") for_parens.push_back(i);
    // (An array's element and a redirection's target are words too.)
    if (c == '(' and (in_word or not cmd_next or not array_param.empty() or redir)) {
      start_word(i);
      cur += c;
      ++parens;
      ++i;
      continue;
    }
    if ((c == ')' or c == '|') and parens > 0) {
      if (c == ')') --parens;
      cur += c;
      ++i;
      continue;
    }
    if (c == ')' and not array_param.empty()) {
      // After it a command can come (zsh's par_simple sets incmdpos); a
      // typeset's array ends its arguments' command position too.
      end_word(i);
      array_param.clear();
      if (array_typeset) new_command();
      lex_cmd = cmd_pos;
      ++i;
      continue;
    }
    // In an open [[ … ]] `&&` and `||` are its operators, no command's end.
    if (cond_open and (c == '&' or c == '|') and i + 1 < cursor and line[i + 1] == c) {
      end_word(i);
      i += 2;
      continue;
    }
    // &> and &>> redirect; &| and &! end a command as & does.
    bool amp_redir = c == '&' and i + 1 < cursor and line[i + 1] == '>';
    if (not amp_redir and (c == '\n' or c == ';' or c == '&' or c == '|' or c == '(' or c == ')')) {
      array_param.clear();
      if (c == '(' and cmd_next) cmd_parens.push_back(i);
      if (c == '(') open_sub('(', i);
      else if (c == ')' and not frames.empty()) close_sub(i + 1);
      else new_command();
      if (c == ')') lex_cmd = false;   // OUTPAR: zsh's incmdpos is 0 after it
      ++i;
      continue;
    }
    // <( … ) and >( … ): a word, or in one (`--file=<(…`, `2>(…`).
    if ((c == '<' or c == '>') and i + 1 < cursor and line[i + 1] == '(') {
      start_word(i);
      open_sub('$', i);
      i += 2;
      continue;
    }
    if (c == '<' or c == '>' or amp_redir) {
      s::size_t op = i;
      if (amp_redir) ++i;
      if (in_word and not cur.empty() and cur.find_first_not_of("0123456789") == str::npos) {
        op = word_start;
        cur.clear();
        in_word = false;
      } else {
        end_word(i);
      }
      // The operator as zsh's gettok reads it: what follows it (a `<(` or
      // `>(` too, as in `<<(` and `>>(`) is the next token.
      auto at = [&](s::size_t k) { return k < cursor ? line[k] : '\0'; };
      auto bang = [&](s::size_t k) { return at(k) == '!' or at(k) == '|'; };
      ++i;
      if (amp_redir) {   // &>, &>>, each with an optional ! or |
        if (at(i) == '>') ++i;
        if (bang(i)) ++i;
      } else if (c == '<') {   // <, <>, <&, <<, <<<, <<-
        if (at(i) == '>' or at(i) == '&') ++i;
        else if (at(i) == '<' and (at(i + 1) == '<' or at(i + 1) == '-')) i += 2;
        else if (at(i) == '<' and at(i + 1) != '(') ++i;
      } else if (at(i) == '&') {   // >&, >&! and >&|
        ++i;
        if (bang(i)) ++i;
      } else if (bang(i)) {   // >! and >|
        ++i;
      } else if (at(i) == '>' and at(i + 1) == '&') {   // >>&, >>&! and >>&|
        i += 2;
        if (bang(i)) ++i;
      } else if (at(i) == '>' and bang(i + 1)) {   // >>! and >>|
        i += 2;
      } else if (at(i) == '>' and at(i + 1) != '(') {   // >>
        ++i;
      }
      redir = true;
      redirect = str(line.substr(op, i - op));
      // As zsh's tokstrings name the operators.
      static const umap<str, str> names = {
        {">!", ">|"}, {">>!", ">>|"}, {"&>>", ">>&"}, {"&>!", ">&|"}, {"&>|", ">&|"},
        {"&>>!", ">>&|"}, {"&>>|", ">>&|"}, {">&!", ">&|"}, {">>&!", ">>&|"}};
      if (auto it = names.find(redirect); it != names.end()) redirect = it->second;
      continue;
    }
    start_word(i);
    cur += c;
    ++i;
  }
  if (not in_word) word_start = cursor;

  // The rest of the word, after the cursor.
  s::size_t end = cursor;
  char q = quote;
  int depth = parens;
  while (end < line.size()) {
    char c = line[end];
    if (q) {
      if (c == q) q = 0;
      ++end;
      continue;
    }
    if (c == '(' and (in_word or depth > 0)) ++depth;
    else if (depth > 0 and (c == ')' or c == '|')) {
      if (c == ')') --depth;
      ++end;
      continue;
    }
    else if (((c == ' ' or c == '\t') and depth == 0) or c == '\n' or strchr(";&|<>()`", c)) break;
    // The `"` closing the quotes a "$( … ) is in.
    if (c == '"' and not frames.empty() and frames.back().quote == '"') break;
    if (c == '\'' or c == '"') q = c;
    if (c == '\\') ++end;
    ++end;
  }
  ctx.word_start = word_start;
  ctx.word_end   = s::min(end, line.size());
  ctx.word       = str(line.substr(word_start, cursor - word_start));
  ctx.prefix     = cur;
  ctx.suffix     = str(line.substr(cursor, ctx.word_end - cursor));
  ctx.quote      = quote;
  ctx.redirection      = redir;
  ctx.command_position = cmd_pos and not redir and array_param.empty();
  ctx.args        = array_param.empty() ? args : vec<str>{};
  ctx.current_arg = static_cast<int>(ctx.args.size());
  ctx.args.push_back(cur);
  ctx.command     = ctx.args.size() > 1 ? ctx.args[0] : str{};
  ctx.backtick    = s::any_of(frames.begin(), frames.end(),
                              [](const Frame& f) { return f.kind == '`'; });
  ctx.comp_start  = word_start;

  // zsh's context for $compstate, and the words a function sees.
  str whole(line.substr(word_start, ctx.word_end - word_start));
  if (not array_param.empty()) {
    // zsh leaves the first element out; after a typeset the words are
    // its arguments, the array's name and elements among them.
    if (array_typeset) {
      vec<str> all(words.begin() + (words.empty() ? 0 : 1), words.end());
      all.insert(all.end(), elements.begin(), elements.end());
      words = s::move(all);
    } else {
      words.assign(elements.begin() + (elements.empty() ? 0 : 1), elements.end());
    }
    ctx.context   = "array_value";
    ctx.parameter = array_param;
  } else if (redir) {
    ctx.context  = "redirect";
    ctx.redirect = redirect;
  } else if (cond_open) {
    ctx.context = "condition";
  }
  words.push_back(whole);
  ctx.current = static_cast<int>(words.size());
  // The words after the cursor, to the end of the command; a redirection
  // and its target are left out.
  bool skip = false;
  for (s::size_t at = ctx.word_end; at < line.size();) {
    char c = line[at];
    if (c == ' ' or c == '\t') {
      ++at;
      continue;
    }
    if (strchr(";&|()\n`", c)) break;
    if (c == '<' or c == '>') {
      while (at < line.size() and strchr("<>&|!", line[at])) ++at;
      skip = true;
      continue;
    }
    s::size_t from = at;
    char wq = 0;
    while (at < line.size()) {
      char d = line[at];
      if (wq) {
        if (d == wq) wq = 0;
      } else if (d == ' ' or d == '\t' or strchr(";&|()<>\n`", d)) {
        break;
      } else if (d == '\'' or d == '"') {
        wq = d;
      } else if (d == '\\') {
        ++at;
      }
      ++at;
    }
    strv w = line.substr(from, at - from);
    // 2>err: the fd number goes with the redirection.
    bool fd = w.find_first_not_of("0123456789") == strv::npos and at < line.size()
          and (line[at] == '<' or line[at] == '>');
    if (not skip and not fd) words.emplace_back(w);
    skip = false;
  }
  ctx.words = s::move(words);

  // Whether zsh's addx put an `x` at the cursor: it ends the word.
  char next = cursor < line.size() ? line[cursor] : '\0';
  bool addedx = next == '\0' or next == '\n'
            or ((next == ' ' or next == '\t') and (cursor == 0 or line[cursor - 1] != '\\'))
            or strchr(")`};|&><", next) or (quote and (next == '"' or next == '\''));

  // A typeset's `name=value` argument is an assignment too (zsh's lexer
  // gives ENVSTRING after TYPESET): the words are its arguments.
  // (Not in open quotes: zsh's context is the command's then.)
  bool typeset_value = not ctx.command_position and not redir and array_param.empty()
                   and ctx.args.size() > 1 and is_typeset(ctx.args[0]) and not after_precmd
                   and quote == 0;
  strv typed = strv(line).substr(word_start, cursor - word_start);
  // name=, name+=, name[sub]= and name[sub]+= (in the word as typed; a
  // name of digits or none too), not after a precommand.
  auto eq = (ctx.command_position and not after_precmd) or typeset_value ? assignment_eq(typed)
                                                                         : strv::npos;
  if (eq != strv::npos) {
    ctx.context    = "value";
    ctx.parameter  = str(typed.substr(0, typed.find_first_of("[+=")));
    ctx.comp_start = word_start + eq + 1;
    if (typeset_value) {
      // The typeset's arguments, this whole word among them.
      ctx.words.erase(ctx.words.begin());
      ctx.current = static_cast<int>(ctx.current) - 1;
    } else if (not assigns.empty()) {
      // After other assignments, they are the words, the first left
      // out (zsh's clwords from 1).
      vec<str> all(assigns.begin() + 1, assigns.end());
      all.push_back(whole);
      ctx.words   = s::move(all);
      ctx.current = static_cast<int>(assigns.size());
    } else {
      ctx.words   = {str(line.substr(ctx.comp_start, ctx.word_end - ctx.comp_start))};
      ctx.current = 1;
    }
  } else if ((ctx.command_position or typeset_value) and quote == 0) {
    // name[sub: the subscript.
    s::size_t k = 0;
    while (k < cur.size() and (s::isalnum(static_cast<unsigned char>(cur[k])) or cur[k] == '_'))
      ++k;
    if (k > 0 and is_ident(strv(cur).substr(0, k)) and k < cur.size()) {
      auto close = typed.find(']', k);
      if (cur[k] == '[' and close == strv::npos and not typeset_value and addedx) {
        ctx.context    = "subscript";
        ctx.parameter  = cur.substr(0, k);
        ctx.comp_start = word_start + k + 1;
        ctx.words.clear();
        ctx.current    = 0;
      }
    }
  }

  // Arithmetic (an (( or $(( not closed yet), or a subscript: a `[` not
  // closed before the cursor in the word, outside quotes (zsh's
  // get_comp_string: "we simply assume that we are in a subscript if we
  // are in brackets").
  strv before = strv(line).substr(0, cursor);
  // The first `((` that is arithmetic and still open at the cursor, read
  // from the left as zsh's lexer does: a `$((` (a `"$((` too), a `((`
  // after `for`, or one where a command starts (zsh's cmd_or_math, only
  // where incmdpos holds).  Any other `((` is a word's text (a case
  // pattern's too: zsh's incasepat).  Its parentheses are arithmetic's
  // while the depth stays above 1; where a command starts a `)` back at
  // depth 1 not followed by another makes it a subshell's (`((ls) ; …`).
  // Only after the last command substitution still open: what is before
  // it is the outer command's (a $(( … is arithmetic, no substitution).
  auto arith = [&](s::size_t at) {
    return line[at] == '(' and at + 1 < line.size() and line[at + 1] == '(';
  };
  s::size_t from = 0;
  for (const Frame& f : frames)
    if (f.kind != '(' and not arith(f.from)) from = s::max(from, f.from + 1);
  vec<char> tok = word_tokens(before);
  s::size_t open = strv::npos;
  bool in_dq = false;   // a "$(( … : its parentheses are quoted text then
  for (s::size_t k = from + 1; k < before.size() and open == strv::npos; ++k) {
    if (before[k] != '(' or before[k - 1] != '(') continue;
    in_dq = k >= 2 and tok[k - 2] == 'Q';
    if (not (tok[k] == 'p' and tok[k - 1] == 'p') and not in_dq) continue;
    bool command_start = s::binary_search(cmd_parens.begin(), cmd_parens.end(), k - 1);
    bool dollar = in_dq or (k >= 2 and tok[k - 2] == '$');
    bool after_for = s::binary_search(for_parens.begin(), for_parens.end(), k - 1);
    if (not command_start and not dollar and not after_for) continue;
    bool still = true;
    s::size_t at = k + 1;
    for (s::size_t level = 2; still and at < before.size(); ++at) {
      if (tok[at] != 'p' and not in_dq) continue;
      if (before[at] == '(') ++level;
      else if (before[at] == ')' and --level < 2
               and (level == 0
                    or (command_start and (at + 1 >= before.size() or before[at + 1] != ')'))))
        still = false;
    }
    if (still) open = k - 1;
    else k = at - 1;   // on after where it ended
  }
  bool math = open != strv::npos;
  str varname;
  // zsh looks for the brackets only when it put an `x` at the cursor
  // (addx: the cursor ends the word); otherwise an assignment's value is
  // taken as a subscript from the start of the line (its zlemetacs_qsub
  // is 0 then), with the parameter's name.  (`addedx` is worked out above.)
  bool dollar_bracket = false;
  bool sub = false;
  bool value_sub = false;   // that case: zsh's scan back runs to the line's start
  if (not math and ctx.context == "value" and not addedx) {
    sub = value_sub = true;
    varname = ctx.parameter;
  } else if (not math and ctx.context != "subscript"
             and open_bracket(line.substr(ctx.comp_start, cursor - ctx.comp_start),
                              ctx.command_position and ctx.context != "value", varname,
                              dollar_bracket)
             and (addedx or dollar_bracket)) {
    // ($[ is the lexer's arithmetic, found wherever the cursor is.)
    sub = not dollar_bracket;
    math = dollar_bracket;
  }
  if (math or sub) {
    // In a function, the word is from the `[` or the `((` back from the
    // cursor to what closes it.
    s::size_t wb = cursor;
    int lev = 0;
    bool found = false;
    for (wb = cursor == 0 ? 0 : cursor - 1; wb > 0 and not found; --wb) {
      char c = line[wb];
      if (c == ']' or c == ')') {
        ++lev;
      } else if (c == '[') {
        found = lev-- == 0;
      } else if (c == '(') {
        found = lev == 0 and line[wb - 1] == '(';
        if (lev) --lev;
      }
      if (found) break;
    }
    s::size_t we = ctx.word_end;
    if (found) {
      s::size_t p = wb;
      if (skip_parens(line, line[wb], line[wb] == '[' ? ']' : ')', p) == 0) we = p - 1;
      ++wb;
    } else {
      // None: the word as it is, but for the assignment's value zsh takes
      // from the line's start (its scan stops at 0, then steps on one).
      wb = value_sub ? s::min<s::size_t>(1, cursor) : ctx.comp_start;
    }
    if (wb > 2 and line[wb - 1] == '[') {
      // The name before that `[`.
      s::size_t n = wb - 1;
      while (n > 0 and (s::isalnum(static_cast<unsigned char>(line[n - 1])) or line[n - 1] == '_'))
        --n;
      if (n < wb - 1) {
        varname = str(line.substr(n, wb - 1 - n));
        sub = true;
      }
    }
    ctx.context    = sub ? "subscript" : "math";
    ctx.parameter  = sub ? varname : str{};
    ctx.comp_start = s::min(wb, cursor);
    ctx.word_end   = s::max(we, cursor);
    // A parameter at the cursor is completed as one (zsh tests for it
    // first): the words stay the command's.
    strv region = strv(line).substr(ctx.comp_start, ctx.word_end - ctx.comp_start);
    if (check_param(region, cursor - ctx.comp_start).ispar == 0) {
      ctx.words.clear();
      ctx.current = 0;
    } else if (math and open != strv::npos) {
      // The arithmetic is (part of) a word of the command it is in: a
      // $(( … )) one of its words, a (( … )) the text in it.
      auto f = s::find_if(frames.begin(), frames.end(),
                          [&](const Frame& fr) { return fr.kind == '$' and fr.from == open; });
      if (f != frames.end()) {
        ctx.words = f->words;
        ctx.words.emplace_back(line.substr(f->word_start, ctx.word_end - f->word_start));
      } else if (open == 0 or line[open - 1] != '$') {
        ctx.words = {str(line.substr(open + 2, ctx.word_end - open - 2))};
      }
      // (A "$(( … in double quotes is no command line: its words stand.)
      ctx.current = static_cast<int>(ctx.words.size());
    }
  }
  return ctx;
}

str comp_quote(strv w, char quote, bool at_start) {
  str out;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (quote == '\'') {
      if (c == '\'') out += "'\\''";
      else           out += c;
    } else if (quote == '"') {
      if (strchr("\"\\$`", c)) out += '\\';
      out += c;
    } else {
      if (strchr(" \t\\'\"$&;|()<>*?[]!{}`^#", c) or (i == 0 and at_start and strchr("~=", c)))
        out += '\\';
      if (c == '\n') out += "$'\\n'";
      else           out += c;
    }
  }
  return out;
}

str comp_unquote(strv w, char quote) {
  str out;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (quote == '\'') {
      out += c;
    } else if (c == '\\' and i + 1 < w.size()
               and (quote != '"' or strchr("\"\\$`", w[i + 1]))) {
      out += w[++i];
    } else {
      out += c;
    }
  }
  return out;
}

void CompletionEngine::tidy(vec<CompCandidate>& v) {
  s::erase_if(v, [](const CompCandidate& c) { return c.word.empty(); });
  s::stable_sort(v.begin(), v.end(), [](const CompCandidate& a, const CompCandidate& b) {
    return a.word < b.word;
  });
  v.erase(s::unique(v.begin(), v.end(),
                    [](const CompCandidate& a, const CompCandidate& b) { return a.word == b.word; }),
          v.end());
  // In the order zsh lists them: its matches are quoted, and compared as
  // its sort compares them (zstrcmp, backslashes ignored).
  s::stable_sort(v.begin(), v.end(), [](const CompCandidate& a, const CompCandidate& b) {
    return zstrcmp(comp_quote(a.word, 0), comp_quote(b.word, 0), false, true) < 0;
  });
}

vec<CompCandidate> CompletionEngine::complete_files(strv prefix, bool dirs_only, bool exec_only,
                                                    strv pattern) const {
  vec<CompCandidate> out;
  auto slash = prefix.rfind('/');
  str dir_part = slash == strv::npos ? str{} : str(prefix.substr(0, slash + 1));
  str name     = str(slash == strv::npos ? prefix : prefix.substr(slash + 1));
  str dir = dir_part.empty() ? str(".") : dir_part;
  if (dir.starts_with('~')) {
    auto end = dir.find('/');
    str home = home_of(mParams, strv(dir).substr(1, end == str::npos ? str::npos : end - 1));
    if (not home.empty()) dir = home + (end == str::npos ? str{} : dir.substr(end));
  }
  opt<CompiledPattern> pat;
  if (not pattern.empty()) pat = CompiledPattern::compile(pattern);
  DIR* d = ::opendir(dir.c_str());
  if (not d) return out;
  while (struct dirent* ent = ::readdir(d)) {
    strv n(ent->d_name);
    if (n == "." or n == "..") continue;
    if (not n.starts_with(name)) continue;
    if (n.starts_with('.') and not name.starts_with('.')) continue;
    str full = (dir.ends_with('/') ? dir : dir + "/") + str(n);
    struct stat st{}, lst{};
    bool ok   = ::stat(full.c_str(), &st) == 0;
    bool link = ::lstat(full.c_str(), &lst) == 0 and S_ISLNK(lst.st_mode);
    bool is_dir = ok and S_ISDIR(st.st_mode);
    bool is_exe = ok and S_ISREG(st.st_mode) and ::access(full.c_str(), X_OK) == 0;
    if (dirs_only and not is_dir) continue;
    if (exec_only and not is_dir and not is_exe) continue;
    if (pat and not is_dir and not pat->matches(n)) continue;
    CompCandidate c;
    c.word   = str(n);
    c.suffix = is_dir ? "/" : " ";
    c.type   = is_dir ? '/' : link ? '@' : is_exe ? '*'
             : (ok and S_ISFIFO(st.st_mode)) ? '|' : (ok and S_ISSOCK(st.st_mode)) ? '=' : 0;
    out.push_back(s::move(c));
  }
  ::closedir(d);
  tidy(out);
  return out;
}

vec<CompCandidate> CompletionEngine::complete_commands(strv prefix) {
  vec<CompCandidate> out;
  auto add = [&](const str& n) {
    if (not strv(n).starts_with(prefix)) return;
    CompCandidate c;
    c.word = n;
    out.push_back(s::move(c));
  };
  if (mSources.command_names)
    for (const auto& n : mSources.command_names()) add(n);

  // B52: executables only, each name once, sorted.
  auto p = mParams.lookup("PATH");
  str path = p and p->get().is_set() ? p->get().scalar() : str{};
  if (path != mPathCacheKey) {
    mPathCache.clear();
    mPathCacheKey = path;
  }
  vec<str> dirs;
  for (s::size_t at = 0; at <= path.size();) {
    auto colon = path.find(':', at);
    str dir = path.substr(at, colon == str::npos ? str::npos : colon - at);
    dirs.push_back(dir.empty() ? "." : dir);
    if (colon == str::npos) break;
    at = colon + 1;
  }
  if (mPathCache.size() != dirs.size()) {
    mPathCache.assign(dirs.size(), DirCache{});
  }
  for (s::size_t k = 0; k < dirs.size(); ++k) {
    DirCache& dc = mPathCache[k];
    struct stat st{};
    if (::stat(dirs[k].c_str(), &st) != 0) continue;
    if (dc.dir != dirs[k] or dc.mtime != st.st_mtime) {
      dc.dir   = dirs[k];
      dc.mtime = st.st_mtime;
      dc.names.clear();
      if (DIR* d = ::opendir(dirs[k].c_str())) {
        while (struct dirent* ent = ::readdir(d)) {
          strv n(ent->d_name);
          if (n == "." or n == "..") continue;
          str full = dirs[k] + "/" + str(n);
          struct stat fst{};
          if (::stat(full.c_str(), &fst) == 0 and S_ISREG(fst.st_mode)
              and ::access(full.c_str(), X_OK) == 0)
            dc.names.emplace_back(n);
        }
        ::closedir(d);
      }
    }
    for (const auto& n : dc.names) add(n);
  }
  tidy(out);
  return out;
}

vec<CompCandidate> CompletionEngine::complete_parameters(strv prefix) const {
  vec<CompCandidate> out;
  mParams.for_each([&](const Param& p) {
    if (not p.is_set() or not is_ident(p.name) or not strv(p.name).starts_with(prefix)) return;
    CompCandidate c;
    c.word   = p.name;
    c.suffix = "";
    out.push_back(s::move(c));
  });
  tidy(out);
  return out;
}

vec<CompCandidate> CompletionEngine::complete_users(strv prefix) const {
  vec<CompCandidate> out;
  ::setpwent();
  while (struct passwd* pw = ::getpwent()) {
    strv n(pw->pw_name);
    if (n.starts_with('_') and not prefix.starts_with('_')) continue;
    if (not n.starts_with(prefix)) continue;
    CompCandidate c;
    c.word   = str(n);
    c.suffix = "/";
    out.push_back(s::move(c));
  }
  ::endpwent();
  tidy(out);
  return out;
}

bool CompletionEngine::names_only(const CompContext& ctx) const {
  if (ctx.context == "math") return true;
  if (ctx.context != "subscript") return false;
  auto p = mParams.lookup(ctx.parameter);
  return not p or not p->get().is_hash();
}

CompletionResult CompletionEngine::complete(strv line, s::size_t cursor, const CompRequest& req) {
  CompContext ctx = build_context(line, cursor);
  CompletionResult r;
  r.end   = ctx.cursor;
  r.quote = ctx.quote;
  strv raw = ctx.word;
  // With the cursor inside the word (COMPLETE_IN_WORD) the word is
  // prefix*suffix: the matches end in the rest of the word, and a single
  // one replaces all of it (zsh's builtin completion).
  str rest = comp_unquote(ctx.suffix, ctx.quote);
  if (ctx.quote and rest.ends_with(ctx.quote)) rest.pop_back();
  auto in_word = [&](CompletionResult& out) -> CompletionResult& {
    if (rest.empty()) return out;
    s::erase_if(out.matches, [&](const CompCandidate& m) {
      return m.word.size() < out.prefix.size() + rest.size() or not strv(m.word).ends_with(rest);
    });
    if (out.matches.size() == 1) {
      // The closing quote stays the line's (a match inserted whole puts
      // it back itself).
      out.end = ctx.word_end;
      if (ctx.quote and out.end > ctx.cursor and line[out.end - 1] == ctx.quote) --out.end;
    }
    return out;
  };

  // In arithmetic, and in a subscript not an association's, the word is
  // the name at the cursor, a parameter's that isn't exported (zsh's
  // get_comp_string for IN_MATH without a completion function, then
  // compctl's CC_PARAMS).
  // With the cursor inside the name (COMPLETE_IN_WORD) the matches end in
  // the rest of it, and a single one replaces all of it.
  if (names_only(ctx)) {
    auto [nb, ne] = name_at(line, ctx.cursor);
    strv tail = line.substr(ctx.cursor, ne - ctx.cursor);
    r.start  = nb;
    r.prefix = str(line.substr(nb, ctx.cursor - nb));
    r.quote  = 0;
    r.matches = complete_parameters(r.prefix);
    s::erase_if(r.matches, [&](const CompCandidate& m) {
      auto p = mParams.lookup(m.word);
      return (p and p->get().is_exported()) or m.word.size() < r.prefix.size() + tail.size()
          or not strv(m.word).ends_with(tail);
    });
    for (auto& m : r.matches) m.suffix = " ";
    if (r.matches.size() == 1) r.end = ne;
    return r;
  }

  // $name and ${name
  if (ctx.quote != '\'') {
    s::size_t k = raw.size();
    while (k > 0 and (s::isalnum(static_cast<unsigned char>(raw[k - 1])) or raw[k - 1] == '_')) --k;
    bool brace = k > 0 and raw[k - 1] == '{';
    s::size_t dollar = brace ? k - 1 : k;
    if (dollar > 0 and raw[dollar - 1] == '$' and (dollar < 2 or raw[dollar - 2] != '\\')) {
      r.start  = ctx.word_start + k;
      r.prefix = str(raw.substr(k));
      r.quote  = 0;
      r.matches = complete_parameters(r.prefix);
      // The suffix (`}`, a directory's slash, a space) is the editor's to
      // work out, as for a completion function's parameter names.  zsh's
      // test for a directory expands the word's text before the `$` too,
      // which fails with an open quote in it: no slash then.
      bool quoted = raw.substr(0, dollar - 1).find_first_of("\"'") != strv::npos;
      for (auto& m : r.matches) {
        m.param = brace ? 2 : 1;
        m.param_text_before = quoted;
      }
      return in_word(r);
    }
  }

  // Where the generated part starts: after the last /, or after the
  // quote that opened in the last component.
  auto component_start = [&] {
    s::size_t at = raw.rfind('/');
    at = at == strv::npos ? 0 : at + 1;
    if (ctx.quote) {
      for (s::size_t i = raw.size(); i-- > at;)
        if (raw[i] == ctx.quote) { at = i + 1; break; }
    }
    return ctx.word_start + at;
  };
  str name = ctx.prefix.substr(ctx.prefix.rfind('/') == str::npos ? 0 : ctx.prefix.rfind('/') + 1);

  // NAME=value (a typeset's too): the value is a file, from where
  // build_context found it begins in the word as typed.
  if (ctx.context == "value") {
    // The value, unquoted: the end of the unquoted word as long as the
    // typed value unquotes to.
    strv typed = line.substr(ctx.comp_start, ctx.cursor - ctx.comp_start);
    s::size_t len = 0;
    char q = 0;
    for (s::size_t k = 0; k < typed.size(); ++k) {   // as build_context unquotes
      char c = typed[k];
      if (q == '\'') {
        if (c == '\'') q = 0;
        else ++len;
      } else if (c == '\\'
                 and (q == 0 or (k + 1 < typed.size() and strchr("\"\\$`", typed[k + 1])))) {
        if (++k < typed.size()) ++len;
      } else if (c == '"' or (c == '\'' and q == 0)) {
        q = q == c ? 0 : c;
      } else {
        ++len;
      }
    }
    len = s::min(len, ctx.prefix.size());
    str value = ctx.prefix.substr(ctx.prefix.size() - len);
    r.start  = component_start();
    r.prefix = name;
    if (value.find('/') == str::npos) {
      r.start  = ctx.comp_start + (ctx.quote and typed.starts_with(ctx.quote) ? 1 : 0);
      r.prefix = value;
    }
    r.matches = complete_files(value);
    return in_word(r);
  }

  // A compdef'd command's arguments.
  if (not ctx.command_position and not ctx.redirection and not ctx.command.empty()) {
    if (auto c = mCompdefs.find(ctx.command);
        not mBuiltinDefs.contains(ctx.command) and c != mCompdefs.end() and mSources.call_function)
      return run_function(ctx, c->second, req);
    if (auto it = mBuiltinDefs.find(ctx.command); it != mBuiltinDefs.end()) {
      vec<CompCandidate> found = it->second(ctx);
      // Matches whose words carry a directory part replace the whole
      // word; the others just the last component.
      bool whole = s::any_of(found.begin(), found.end(),
                             [&](const CompCandidate& m) { return m.word.find('/') != str::npos; });
      r.start  = whole ? ctx.word_start + (ctx.quote and not raw.empty() and raw[0] == ctx.quote ? 1 : 0)
                       : component_start();
      r.prefix = whole ? ctx.prefix : name;
      s::erase_if(found, [&](const CompCandidate& m) { return not strv(m.word).starts_with(r.prefix); });
      tidy(found);
      r.matches = s::move(found);
      return in_word(r);
    }
  }

  // ~user
  if (ctx.prefix.starts_with('~') and ctx.prefix.find('/') == str::npos and not ctx.quote) {
    r.start  = ctx.word_start + 1;
    r.prefix = ctx.prefix.substr(1);
    r.matches = complete_users(r.prefix);
    return in_word(r);
  }

  r.start  = component_start();
  r.prefix = name;
  if (ctx.command_position) {
    if (ctx.prefix.find('/') != str::npos) {
      r.matches = complete_files(ctx.prefix, false, true);
    } else {
      r.matches = complete_commands(ctx.prefix);
    }
    return in_word(r);
  }
  static const uset<str> dir_commands = {"cd", "pushd", "rmdir", "chdir"};
  bool dirs = not ctx.redirection and dir_commands.contains(ctx.command);
  r.matches = complete_files(ctx.prefix, dirs);
  // In a condition: files and the parameters not exported (compctl's
  // IN_COND, CC_FILES|CC_PARAMS).
  if (ctx.context == "condition" and r.prefix == ctx.prefix) {
    for (auto& m : complete_parameters(ctx.prefix)) {
      auto p = mParams.lookup(m.word);
      if (p and p->get().is_exported()) continue;
      m.suffix = " ";
      r.matches.push_back(s::move(m));
    }
    tidy(r.matches);
  }
  return in_word(r);
}

// ---- Completion functions (zsh/complete) -----------------------------------------

namespace {

s::size_t common_prefix_len(strv a, strv b) {
  s::size_t k = 0;
  while (k < a.size() and k < b.size() and a[k] == b[k]) ++k;
  return k;
}

// The longest common prefix, not ending inside a UTF-8 character.
str common_prefix_of(const vec<str>& v) {
  if (v.empty()) return {};
  str p = v[0];
  for (const auto& w : v) p.resize(common_prefix_len(p, w));
  while (not p.empty() and (static_cast<unsigned char>(p.back()) & 0xc0) == 0x80) p.pop_back();
  if (not p.empty() and static_cast<unsigned char>(p.back()) >= 0xc0) p.pop_back();
  return p;
}

// The word without its quote characters (backslashes stay, as zsh keeps
// them in $PREFIX).
str strip_quotes(strv w) {
  str out;
  char q = 0;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (q) {
      if (c == q) q = 0;
      else        out += c;
    } else if (c == '\'' or c == '"') {
      q = c;
    } else {
      out += c;
      if (c == '\\' and i + 1 < w.size()) out += w[++i];
    }
  }
  return out;
}

}  // namespace

str CompState::text(const CompCandidate& m) const {
  bool at_start = m.ipre.empty() and m.apre.empty() and m.hpre.empty();
  str w = not m.qword.empty() ? m.qword : m.raw ? m.word : quoted(m.word, at_start);
  return m.ipre + m.apre + m.hpre + w + m.hsuf + m.asuf + m.isuf;
}

int CompState::add(const CompAddSpec& spec, const vec<str>& list, vec<bool>* matched,
                   vec<str>* internal) {
  // Groups with other sorting or duplicate rules are other groups.
  bool sorted = spec.sorted;
  int  dups   = spec.dups;
  s::size_t g = 0;
  while (g < groups.size()
         and not (groups[g].name == spec.group and groups[g].sorted == sorted
                  and groups[g].dups == dups and groups[g].by_match == spec.by_match
                  and groups[g].numeric == spec.numeric and groups[g].reverse == spec.reverse))
    ++g;
  if (g == groups.size() and not matched)
    groups.push_back(CompGroup{spec.group, {}, {}, dups, sorted, spec.by_match, spec.numeric,
                               spec.reverse});

  // The call's matchers apply to its words.
  MatchRun& mr = *run;
  mr.begin_add(spec.matcher, nmatches());
  struct EndAdd {
    MatchRun& m;
    ~EndAdd() { m.end_add(); }
  } end_add{mr};
  // compstate[list] as the matches are added says how they are laid out
  // (zsh's complistflags).
  auto lk = keys.find("list");
  struct MarkLayout {
    ~MarkLayout() {
      for (s::size_t k = first; k < m.size(); ++k) {
        m[k].packed = packed;
        m[k].rows   = rows;
      }
    }
    vec<CompCandidate>& m;
    s::size_t first;
    bool packed, rows;
  } mark{matches, matches.size(),
         lk != keys.end() and lk->second.find("packed") != str::npos,
         lk != keys.end() and lk->second.find("rows") != str::npos};
  bool domatch = not spec.no_match;
  if (not matched and (not list.empty() or spec.empties or spec.all)) {
    if (domatch) mr.hasmatched = true;
    else         mr.hasunmatched = true;
  }

  str lpre = prefix, lsuf = suffix;
  Cline *pline = nullptr, *sline = nullptr;
  bool none = false;   // -p or -s doesn't match: no word does
  if (domatch) {
    if (qiprefix.size() + iprefix.size() + lpre.size() != orig_lpre
        or qisuffix.size() + isuffix.size() + lsuf.size() != orig_lsuf)
      lenchanged = true;
    // A -P prefix already on the line (or the line a start of it) is not
    // matched.
    s::size_t k = common_prefix_len(spec.apre, lpre);
    if (not spec.apre.empty() and (k == spec.apre.size() or k == lpre.size())) lpre.erase(0, k);
    // -p and -s are matched with the line as far as it goes.
    if (const str& h = spec.hpre; not h.empty()) {
      int ml = mr.match_part(lpre, h, false, &pline);
      if (ml >= 0)                                               lpre.erase(0, s::size_t(ml));
      else if (lpre.size() <= h.size() and h.starts_with(lpre)) lpre.clear();
      else if (lpre.size() > h.size() and lpre.starts_with(h))  lpre.erase(0, h.size());
      else                                                       none = true;
    }
    if (const str& h = spec.hsuf; not h.empty()) {
      int ml = mr.match_part(lsuf, h, true, &sline);
      s::size_t cut = ml >= 0 ? s::size_t(ml) : h.size();
      if (ml >= 0 or (lsuf.size() > h.size() and lsuf.ends_with(h))) lsuf.resize(lsuf.size() - cut);
      else if (lsuf.size() <= h.size() and h.ends_with(lsuf))        lsuf.clear();
      else                                                           none = true;
    }
  }
  vec<CompiledPattern> ignore;
  for (const auto& p : spec.ignore)
    ignore.push_back(CompiledPattern::compile(p, false, spec.ignore_extended));
  // compstate[pattern_match]: a line with pattern characters is matched as
  // a pattern, a `*` at the cursor when it says `*` (zsh's comppatmatch).
  opt<CompiledPattern> line_pattern;
  if (auto pm = keys.find("pattern_match");
      domatch and pm != keys.end() and not pm->second.empty()) {
    str text = lpre + (pm->second[0] == '*' ? "*" : "") + lsuf;
    if (has_glob_chars(text, spec.extended))
      line_pattern = CompiledPattern::compile(text, false, spec.extended);
  }

  // A match the group has already (the last one with -1, none with -2)
  // is not added again.
  auto duplicate = [&](const CompCandidate& c) {
    if (dups == 2) return false;
    str t = text(c);
    for (auto it = matches.rbegin(); it != matches.rend(); ++it) {
      if (it->group != g or it->all) continue;
      if (it->word == c.word and it->empty == c.empty and text(*it) == t) return true;
      if (dups == 1) return false;
    }
    return false;
  };
  // An exact match is accepted if compstate[exact] says so when it is added.
  auto exact_key = keys.find("exact");
  bool accept_exact = rec_exact or (exact_key != keys.end() and not exact_key->second.empty());

  int added = 0;
  for (s::size_t i = 0; i < list.size() and not none; ++i) {
    const str& w = list[i];
    str qw = spec.raw ? w : quoted(w, spec.hpre.empty());
    Cline* lc = nullptr;
    bool isexact = false;
    opt<str> ms;
    if (line_pattern) {
      haspattern = true;
      if (line_pattern->matches(w)) {
        ms = qw;
        lc = mr.plain(qw);
      }
    } else if (domatch) {
      ms = mr.comp_match(lpre, lsuf, qw, &lc, &isexact);
    } else {
      ms = qw;
      lc = mr.plain(qw);
    }
    bool ok = ms.has_value();
    if (ok and s::any_of(ignore.begin(), ignore.end(),
                         [&](const CompiledPattern& p) { return p.matches(w); })) {
      ++ignored;
      ok = false;
    }
    if (matched) {
      matched->push_back(ok);
      if (ok and internal) internal->push_back(*ms);
      continue;
    }
    if (not ok) continue;
    CompCandidate c;
    c.word    = w;
    if (*ms != qw) c.qword = *ms;
    c.display = i < spec.display.size() ? spec.display[i] : str{};
    c.ipre    = (spec.no_match ? str{} : iprefix) + spec.ipre;
    c.apre    = spec.apre;
    c.hpre    = spec.hpre;
    c.hsuf    = spec.hsuf;
    c.asuf    = spec.asuf;
    c.isuf    = spec.isuf + (spec.no_match ? str{} : isuffix);
    c.raw     = spec.raw;
    c.hidden  = spec.hidden;
    c.line    = spec.lines and i < spec.display.size();
    c.group   = g;
    c.suffix  = spec.has_suffix ? str{} : spec.dir_suffix.empty() ? str(" ") : spec.dir_suffix;
    if (spec.files) {
      // As zsh's addmatch: the -W directory (or ./) and the word; the -p
      // prefix is not part of it (_path_files passes the path as both).
      str path = (spec.file_prefix.empty() ? str("./") : spec.file_prefix) + w;
      struct stat st{}, lst{};
      bool exists = ztat(path, st, false);
      bool listed = ztat(path, lst, true);
      bool dir    = exists and S_ISDIR(st.st_mode);
      // A hidden -s suffix follows the word (`mvd` + `/abx`): no slash or
      // space of its own then, as in zsh.
      if (not spec.has_suffix)
        c.suffix = not spec.hsuf.empty() ? str{} : dir ? "/" : exists ? " " : "";
      // The listing's mark is the link's own type (zsh's modec, lstat).
      c.type = listed and not w.ends_with('/') ? file_type(lst.st_mode) : 0;
      c.mode  = listed ? lst.st_mode : 0;
      c.fmode = exists ? st.st_mode : 0;
    }
    // compadd -e in a parameter's name (zsh's CMF_ISPAR with parpre).
    if (spec.param and param_name and not spec.has_suffix) c.param = param_name;
    c.remove_chars = spec.remove_chars;
    c.remove_func  = spec.remove_func;
    c.exact        = accept_exact and isexact;
    // Every match goes into the unambiguous string, duplicates too.
    mr.add(lc, qiprefix, c.ipre, c.apre, c.hpre, pline, c.hsuf, sline, c.isuf, qisuffix);
    mr.minmlen = s::min(mr.minmlen, static_cast<int>(ms->size() + c.hpre.size() + c.hsuf.size()));
    ++added;
    if (not duplicate(c)) matches.push_back(s::move(c));
  }
  if (matched) return 0;
  for (int k = 0; k < spec.empties; ++k) {
    CompCandidate c;
    c.empty   = true;
    c.suffix.clear();
    c.group   = g;
    auto at   = list.size() + static_cast<s::size_t>(k);
    c.display = at < spec.display.size() ? spec.display[at] : str{};
    if (not duplicate(c)) matches.push_back(s::move(c));
  }
  if (spec.all and s::none_of(matches.begin(), matches.end(),
                              [](const CompCandidate& c) { return c.all; })) {
    CompCandidate c;
    c.all   = true;
    c.group = g;
    c.suffix.clear();
    matches.push_back(s::move(c));
  }
  if (spec.explanation) {
    auto& ex = groups[g].explanations;
    if (s::find(ex.begin(), ex.end(), *spec.explanation) == ex.end())
      ex.push_back(*spec.explanation);
  }
  if (spec.message) groups[g].messages.push_back(*spec.message);
  return added;
}

s::int64_t CompState::nmatches() const { return static_cast<s::int64_t>(matches.size()); }

str CompState::unambiguous(s::size_t* cursor, vec<s::size_t>* positions) const {
  return run->unambiguous(cursor, positions);
}

bool CompState::accepts_exact() const {
  return s::any_of(matches.begin(), matches.end(), [](const CompCandidate& m) { return m.exact; });
}

opt<str> CompState::exact_string() const {
  for (const auto& m : matches) {
    if (m.empty or m.all) continue;
    // A -P prefix already on the line is not matched (as in add()).
    str line = prefix + suffix;
    s::size_t k = common_prefix_len(m.apre, line);
    if (not m.apre.empty() and (k == m.apre.size() or k == line.size())) line.erase(0, k);
    str w = not m.qword.empty() ? m.qword : m.raw ? m.word : quoted(m.word, m.hpre.empty());
    if (m.hpre + w + m.hsuf == line) return m.word;
  }
  return s::nullopt;
}

bool CompState::readonly_key(strv key) {
  static const uset<str> keys = {
    "nmatches", "unambiguous", "unambiguous_cursor", "unambiguous_positions",
    "insert_positions", "list_lines", "all_quotes", "ignored", "quote", "quoting"};
  return keys.contains(str(key));
}

opt<str> CompState::get(const str& key) const {
  if (key == "nmatches") return s::to_string(nmatches());
  if (key == "ignored")  return s::to_string(ignored);
  if (key == "unambiguous") return unambiguous();
  if (key == "unambiguous_cursor") {
    s::size_t at = 0;
    unambiguous(&at);
    return s::to_string(at + 1);
  }
  if (key == "unambiguous_positions" or key == "insert_positions") {
    vec<s::size_t> at;
    unambiguous(nullptr, &at);
    s::size_t from = key == "insert_positions" ? wb : 0;
    str out;
    for (auto p : at) out += (out.empty() ? "" : ":") + s::to_string(p + from);
    return out;
  }
  if (key == "quote") return quote ? opt<str>(str(1, quote)) : s::nullopt;
  if (key == "quoting") {
    if (not quote) return s::nullopt;
    return str(quote == '\'' ? "single" : quote == '"' ? "double" : "backtick");
  }
  if (key == "exact_string") {
    if (auto e = exact_string()) return e;
  }
  if (key == "exact" and not keys.contains("exact") and accepts_exact()) return str("accept");
  if (key == "list_lines") {
    // Rows of each group's columns, and its explanations and messages.
    int cols = s::max(1, columns);
    s::int64_t lines = 0;
    for (s::size_t g = 0; g < groups.size(); ++g) {
      int n = 0, width = 0;
      for (const auto& m : matches) {
        if (m.group != g or m.hidden) continue;
        if (m.line or m.all) {
          ++lines;
          continue;
        }
        ++n;
        width = s::max(width, text_width(m.display.empty() ? m.word : m.display));
      }
      int ncols = s::max(1, (cols + 1) / (width + 2));
      if (n > 0)
        lines += (n + ncols - 1) / ncols + static_cast<s::int64_t>(groups[g].explanations.size());
      lines += static_cast<s::int64_t>(groups[g].messages.size());
    }
    return s::to_string(lines);
  }
  auto it = keys.find(key);
  if (it == keys.end()) return s::nullopt;
  return it->second;
}

umap<str, str> CompState::view() const {
  umap<str, str> out;
  for (const auto& [k, v] : keys) out[k] = v;
  for (strv k : {"nmatches", "ignored", "unambiguous", "unambiguous_cursor",
                 "unambiguous_positions", "insert_positions", "list_lines", "exact_string",
                 "quote", "quoting", "exact"})
    if (auto v = get(str(k))) out[str(k)] = *v;
  return out;
}

CompState CompletionEngine::make_state(const CompContext& ctx, const CompRequest& req) const {
  CompState st;
  st.words   = ctx.words;
  st.current = ctx.current;
  st.quote   = ctx.quote ? ctx.quote : ctx.backtick ? '`' : 0;
  strv line(ctx.line);
  strv before = line.substr(ctx.comp_start, ctx.cursor - ctx.comp_start);
  strv after  = line.substr(ctx.cursor, ctx.word_end - ctx.cursor);
  st.keys      = req.keys;
  st.rec_exact = req.rec_exact;
  st.keys["context"] = ctx.context;
  if (not ctx.parameter.empty()) st.keys["parameter"] = ctx.parameter;
  if (not ctx.redirect.empty())  st.keys["redirect"]  = ctx.redirect;
  st.keys["all_quotes"] = ctx.quote ? str(1, ctx.quote) : str("\\");
  st.wb = ctx.comp_start;

  // $name, ${name: the name is completed, what is around it goes to
  // $IPREFIX and $ISUFFIX (zsh's check_param and makecomplist).  In
  // arithmetic and subscripts too: zsh tests for a parameter first.
  {
    ParamWord pw = check_param(str(before) + str(after), before.size());
    if (pw.ispar) {
      st.keys["context"] = pw.ispar == 2 ? "brace_parameter" : "parameter";
      st.keys.erase("parameter");
    }
    if (pw.in_name) {
      str word = str(before) + str(after);
      // The quote the word started with is the parameter's now: zsh
      // reports none.
      st.quote = 0;
      st.param_name = static_cast<char>(pw.ispar);
      st.keys["all_quotes"] = "\\";
      st.iprefix = word.substr(0, pw.b);
      st.prefix  = word.substr(pw.b, before.size() - pw.b);
      st.suffix  = word.substr(before.size(), pw.e - before.size());
      st.isuffix = word.substr(pw.e);
      return st;
    }
  }
  if (ctx.quote and before.starts_with(ctx.quote)) {
    st.qiprefix = str(1, ctx.quote);
    st.prefix   = str(before.substr(1));
    if (after.ends_with(ctx.quote)) {
      st.qisuffix = str(1, ctx.quote);
      after.remove_suffix(1);
    }
    st.suffix = str(after);
  } else {
    st.prefix = strip_quotes(before);
    st.suffix = strip_quotes(after);
  }
  if (ctx.context == "math") st.prefix = str(before);
  return st;
}

CompletionResult CompletionEngine::run_function(const CompContext& ctx, const str& fn,
                                                const CompRequest& req) {
  CompState st = make_state(ctx, req);
  st.orig_lpre = st.qiprefix.size() + st.iprefix.size() + st.prefix.size();
  st.orig_lsuf = st.qisuffix.size() + st.isuffix.size() + st.suffix.size();
  if (auto p = mParams.lookup("COLUMNS"); p and p->get().is_set())
    if (int n = s::atoi(p->get().scalar().c_str()); n > 0) st.columns = n;
  CompState* outer = mState;
  mState = &st;
  int status = mSources.call_function ? mSources.call_function(fn, st) : 0;
  mState = outer;

  CompletionResult r;
  r.function = true;
  r.status   = status;
  r.haspattern = st.haspattern;
  r.quote    = st.param_name ? 0 : ctx.quote;
  r.start    = s::min(ctx.comp_start + st.qiprefix.size(), ctx.word_end);
  r.end      = s::max(r.start, ctx.word_end - s::min(st.qisuffix.size(), ctx.word_end));
  r.prefix   = st.prefix;
  // The unambiguous string replaces the word between its quotes.
  s::size_t at = 0;
  str u = st.unambiguous(&at);
  r.keep_word = u.size() < ctx.word_end - ctx.comp_start and not st.lenchanged
            and not st.run->hasunmatched;
  if (u.starts_with(st.qiprefix)) {
    u.erase(0, st.qiprefix.size());
    at = at >= st.qiprefix.size() ? at - st.qiprefix.size() : 0;
  }
  if (not st.qisuffix.empty() and u.ends_with(st.qisuffix)) u.resize(u.size() - st.qisuffix.size());
  r.unambiguous        = s::move(u);
  r.unambiguous_cursor = s::min(at, r.unambiguous.size());
  for (const auto& [k, v] : st.view()) r.keys[k] = v;

  // The matches in listing order: group by group, each sorted unless it
  // was added with -V, with duplicates dropped as the group says.
  for (s::size_t g = 0; g < st.groups.size(); ++g) {
    const CompGroup& grp = st.groups[g];
    vec<CompCandidate> in;
    for (auto& m : st.matches)
      if (m.group == g) in.push_back(m);
    if (grp.sorted) {
      // zsh's matchcmp: matches with display strings first, those on
      // lines of their own first among them, then by the display string
      // (by the match without one, or with -o match); -o numeric and
      // reverse change how the strings compare.
      int dir = grp.reverse ? -1 : 1;
      s::stable_sort(in.begin(), in.end(), [&](const CompCandidate& a, const CompCandidate& b) {
        if (a.all != b.all) return a.all;
        int c = int(not b.display.empty()) - int(not a.display.empty());
        if (grp.by_match or (c == 0 and a.display.empty()))
          return dir * zstrcmp(a.word, b.word, grp.numeric, true) < 0;
        if (c) return c < 0;
        c = int(b.line) - int(a.line);
        if (c) return c < 0;
        return dir * zstrcmp(a.display, b.display, grp.numeric, true) < 0;
      });
    }
    vec<CompCandidate> kept;
    for (auto& m : in) {
      // (zsh's matcheq: the strings as they go into the line; a matcher
      // that takes the line's characters, `M:`, makes two the same.)
      auto same = [&](const CompCandidate& k) {
        return (k.word == m.word or not k.qword.empty() or not m.qword.empty())
           and st.text(k) == st.text(m);
      };
      bool dup = not m.all
             and (grp.dups == 1 ? not kept.empty() and same(kept.back())
                                : grp.dups == 0 and s::any_of(kept.begin(), kept.end(), same));
      if (dup) continue;
      m.group = r.groups.size();
      kept.push_back(s::move(m));
    }
    for (auto& m : kept) r.matches.push_back(s::move(m));
    r.groups.push_back(grp);
  }
  // The -C match comes first.
  s::stable_partition(r.matches.begin(), r.matches.end(),
                      [](const CompCandidate& m) { return m.all; });
  return r;
}

CompletionResult CompletionEngine::complete_with(strv line, s::size_t cursor, const str& fn,
                                                 const CompRequest& req) {
  return run_function(build_context(line, cursor), fn, req);
}

// ---- The editor's side ------------------------------------------------------------

namespace {

// A match as menu completion puts it in the line: the word with what
// compadd adds around it, and a directory's slash.
// What of a match's suffix goes in during menu completion: a directory's
// slash and a parameter's `}`, not the space.
str shown_suffix(const CompCandidate& m) {
  if (m.suffix == "/" or m.suffix == "}") return m.suffix;
  if (m.param and m.suffix.ends_with(' ')) return m.suffix.substr(0, m.suffix.size() - 1);
  if (m.param) return m.suffix;
  return {};
}

str menu_text(const CompletionResult& r, const CompCandidate& m) {
  if (m.all) {
    str out;
    for (const auto& o : r.matches) {
      if (o.empty or o.all) continue;
      if (not out.empty()) out += ' ';
      out += menu_text(r, o);
    }
    return out;
  }
  bool at_start = m.ipre.empty() and m.apre.empty() and m.hpre.empty();
  str w = not m.qword.empty() ? m.qword : m.raw ? m.word : comp_quote(m.word, r.quote, at_start);
  str text = m.ipre + m.apre + m.hpre + w + m.hsuf + m.asuf + m.isuf;
  // The quote the word is in is closed after it, but for a directory
  // (zsh's autoq).
  if (r.quote and m.suffix != "/") text += r.quote;
  return text + shown_suffix(m);
}

// Whether typing `key` ("" for a widget that inserts nothing) removes an
// auto-removable suffix whose characters are `spec` (compadd -r: a
// character class, "\-" for the widgets that insert nothing).
bool removes_suffix(strv spec, strv key) {
  bool negate = spec.starts_with('^');
  if (negate) spec.remove_prefix(1);
  bool nothing = false, found = false;
  unsigned char c = key.empty() ? 0 : static_cast<unsigned char>(key[0]);
  for (s::size_t i = 0; i < spec.size(); ++i) {
    unsigned char lo = static_cast<unsigned char>(spec[i]);
    if (lo == '\\' and i + 1 < spec.size()) {
      char e = spec[++i];
      if (e == '-') {
        nothing = true;
        continue;
      }
      lo = e == 't' ? '\t' : e == 'n' ? '\n' : e == 'e' ? '\x1b' : static_cast<unsigned char>(e);
    }
    unsigned char hi = lo;
    if (i + 2 < spec.size() and spec[i + 1] == '-') {
      hi = static_cast<unsigned char>(spec[i + 2]);
      i += 2;
    }
    if (not key.empty() and c >= lo and c <= hi) found = true;
  }
  if (key.empty()) return nothing;
  return negate ? not found : found;
}

// The match compstate[exact] (or REC_EXACT) accepted when it was added.
opt<s::size_t> exact_match(const CompletionResult& r) {
  for (s::size_t i = 0; i < r.matches.size(); ++i)
    if (r.matches[i].exact) return i;
  return s::nullopt;
}

}  // namespace

// auto-suffix-remove: the suffix goes as for a key that inserts nothing.
bool Editor::w_auto_suffix_remove() {
  auto sfx = s::exchange(mAutoSuffix, s::nullopt);
  if (not sfx or mBuf.cursor != sfx->end or sfx->end > mBuf.text.size()) return true;
  if (not sfx->func.empty()) {
    if (mZle.hooks.run_widget) mZle.hooks.run_widget(*this, mWidget, sfx->func,
                                                     {s::to_string(sfx->len)});
    mBuf.cursor = s::min(mBuf.cursor, mBuf.text.size());
    return true;
  }
  if (not removes_suffix(sfx->chars, {})) return true;
  mBuf.erase(sfx->end - sfx->len, sfx->len);
  mBuf.cursor = sfx->end - sfx->len;
  return true;
}

bool Editor::is_completion_widget(strv name) const {
  static const uset<str> builtin = {
    "expand-or-complete", "expand-or-complete-prefix", "complete-word", "menu-complete",
    "reverse-menu-complete", "menu-expand-or-complete", "list-choices", "delete-char-or-list"};
  str n(name.starts_with('.') ? name.substr(1) : name);
  return builtin.contains(n) or mZle.comp_widgets.contains(n);
}

void Editor::insert_match(const CompletionResult& r, s::size_t index, bool final) {
  const CompCandidate& m = r.matches[index];
  str text = menu_text(r, m);
  // The rest of the word after the cursor goes when the match replaces it.
  s::size_t end = r.end;
  if (final) {
    text.resize(text.size() - shown_suffix(m).size());
    text += m.suffix;
    if (r.quote and end < mBuf.text.size() and mBuf.text[end] == r.quote and m.suffix != "/") ++end;
  }
  mBuf.replace(r.start, end - r.start, text);
  mBuf.cursor = r.start + text.size();
  // compstate[to_end] set empty: the cursor stays after the match and its
  // -s and -S suffixes, before the ignored suffix and the space or slash
  // added (zsh's do_single with movetoend 0).
  if (auto te = r.keys.find("to_end"); final and not m.all and te != r.keys.end()
                                       and te->second.empty())
    mBuf.cursor -= s::min(mBuf.cursor - r.start, m.isuf.size() + m.suffix.size());
  mAutoSuffix = auto_suffix(m, final);
  if (mAutoSuffix and mAutoSuffix->len <= mBuf.cursor) mAutoSuffix->end = mBuf.cursor;
  else                                                  mAutoSuffix.reset();
}

opt<Editor::AutoSuffix> Editor::auto_suffix(const CompCandidate& m, bool final) const {
  // compadd -q, -r, -R: the suffix goes again if the next key says so.
  if (not m.remove_chars.empty() or not m.remove_func.empty()) {
    s::size_t len = not m.asuf.empty() ? m.asuf.size()
                  : final or m.suffix == "/" ? m.suffix.size() : 0;
    if (len == 0) return s::nullopt;
    return AutoSuffix{0, len, m.remove_chars, m.remove_func, {}, 0};
  }
  if (not m.asuf.empty()) return s::nullopt;
  if (m.param and (final or m.suffix != " ")) {
    // After a parameter's name the slash or space goes as for other
    // matches, and with AUTO_PARAM_KEYS the whole suffix goes when one of
    // :[ (and in braces #%?-+=) comes next (zsh's makeparamsuffix).
    str shown = final ? m.suffix : shown_suffix(m);
    if (shown.empty()) return s::nullopt;
    AutoSuffix a;
    a.len = 1;
    if (shown.ends_with('/'))
      a.chars = mOpts.get(OPT_AUTOREMOVESLASH) ? " \\t\\n;&|/\\-" : "";
    else if (shown.ends_with(' '))
      a.chars = " \\t\\n;&|\\-";
    else
      a.len = 0;
    if (mOpts.get(OPT_AUTOPARAMKEYS)) {
      a.key_chars = m.param == 2 ? ":[#%?-+=" : ":[";
      a.key_len   = shown.size();
    }
    if (a.len == 0 and a.key_len == 0) return s::nullopt;
    if (a.len == 0) a.len = a.key_len;
    return a;
  }
  // The space after a match, and (AUTO_REMOVE_SLASH) a directory's slash,
  // go when a blank, ; & | (a slash after a slash) or a widget that
  // inserts nothing comes next.
  if (m.suffix == "/" and mOpts.get(OPT_AUTOREMOVESLASH))
    return AutoSuffix{0, 1, " \\t\\n;&|/\\-", {}, {}, 0};
  if (m.suffix == " " and final) return AutoSuffix{0, 1, " \\t\\n;&|\\-", {}, {}, 0};
  return s::nullopt;
}

void Editor::remove_suffix(strv widget) {
  // A user widget leaves it to the widgets it calls.
  if (not mAutoSuffix or mZle.user_widgets.contains(str(widget))) return;
  auto sfx = s::exchange(mAutoSuffix, s::nullopt);
  strv base = widget.starts_with('.') ? widget.substr(1) : widget;
  // zsh's ZLE_KEEPSUFFIX widgets leave it: those that insert after it,
  // kill or delete, take an argument, mark, redisplay (backspace takes
  // the suffix as the character it deletes).
  SuffixRule rule = SuffixRule::Remove;
  if (auto m = mZle.module_widgets.find(str(base)); m != mZle.module_widgets.end())
    rule = m->second.suffix;
  else if (auto it = widget_table().find(str(base)); it != widget_table().end())
    rule = it->second.suffix;
  if (rule != SuffixRule::Remove) {
    if (rule == SuffixRule::Pending) mAutoSuffix = sfx;
    return;
  }
  if (is_completion_widget(widget) or mBuf.cursor != sfx->end or sfx->end > mBuf.text.size())
    return;
  if (not sfx->func.empty()) {
    if (mZle.hooks.run_widget) mZle.hooks.run_widget(*this, str(widget), sfx->func,
                                                     {s::to_string(sfx->len)});
    mBuf.cursor = s::min(mBuf.cursor, mBuf.text.size());
    return;
  }
  bool inserts = widget == "self-insert" or widget == ".self-insert";
  str key = inserts ? mKeys : str{};
  if (key.size() > 1 and key[0] == '\x1b') key.erase(0, 1);
  s::size_t len = sfx->len;
  if (not key.empty() and sfx->key_len and sfx->key_chars.find(key[0]) != str::npos)
    len = sfx->key_len;
  else if (not removes_suffix(sfx->chars, key))
    return;
  if (len > sfx->end) return;
  mBuf.erase(sfx->end - len, len);
  mBuf.cursor = sfx->end - len;
}

namespace {

// zsh/complist's colours for a listing (complist.c's getcols): what
// $ZLS_COLORS (or $ZLS_COLOURS; compsys's list-colors style) says, `:`
// separated: `no=0`, `di=1;31` … for the kinds of match and file,
// `*.ext=col` for an extension, `=pattern=col[=col…]` for matches a
// pattern matches (the colours after the first for its (#b) groups), each
// optionally for the groups `(pattern)` before it matches.
struct ListColors {
  enum : int {
    NO, FI, DI, LN, PI, SO, BD, CD, OR, MI, SU, SG, TW, OW, ST, EX,
    LC, RC, EC, TC, SP, MA, HI, DU, SA, NUM
  };
  struct Col { sptr<CompiledPattern> group; str col; };
  struct Pat { sptr<CompiledPattern> group; CompiledPattern pat; vec<str> cols; };
  struct Ext { sptr<CompiledPattern> group; str ext, col; };

  static opt<ListColors> parse(const ParamTable* params);
  static bool in(const sptr<CompiledPattern>& group, strv name) {
    return not group or name.empty() or group->matches(name);
  }

  // zsh's zcputs: lc, the first colour of `which` for the group, rc.
  str code(int which, strv group) const {
    for (const auto& c : files[which])
      if (in(c.group, group)) return wrap(c.col);
    return wrap("0");
  }
  str wrap(strv col) const {
    return mark(files[LC].front().col + str(col) + files[RC].front().col);
  }
  // zsh's zcoff.
  str off() const {
    return not files[EC].empty() ? mark(files[EC].front().col) : code(NO, {});
  }
  // A code as the listing carries it (editor.h).
  static str mark(strv code) {
    return str(LISTING_CODE_ON) + str(code) + str(LISTING_CODE_OFF);
  }
  // The colours for the match `text` (zsh's putmatchcol): a pattern's,
  // one for each character when it has more than one, else `no`.
  vec<str> match(strv group, strv text) const;
  // The colour for a file match (zsh's putfilecol).
  vec<str> file(strv group, strv name, s::uint32_t mode, int special) const;

  vec<Col> files[NUM];
  vec<Pat> pats;
  vec<Ext> exts;
  bool     follow_links = false;   // ln=target

 protected:
  // The first pattern's colours that matches `text`; none when none does.
  opt<vec<str>> by_pattern(strv group, strv text) const;
};

// zsh's getcolval: a value from `from` up to `:` (or `=` in a pattern's
// colours), its backslash and caret escapes made, and where it ends.
struct ColorValue {
  str       value;
  s::size_t next = 0;
};

ColorValue color_value(strv s, s::size_t from, bool multi) {
  str out;
  s::size_t i = from;
  for (; i < s.size() and s[i] != ':' and (not multi or s[i] != '='); ++i) {
    char c = s[i];
    if (c == '\\' and i + 1 < s.size()) {
      char e = s[++i];
      switch (e) {
        case 'a': out += '\a';
        break; case 'n': out += '\n';
        break; case 'b': out += '\b';
        break; case 't': out += '\t';
        break; case 'v': out += '\v';
        break; case 'f': out += '\f';
        break; case 'r': out += '\r';
        break; case 'e': out += '\x1b';
        break; case '_': out += ' ';
        break; case '?': out += '\x7f';
        break; default:
          if (e >= '0' and e <= '7') {
            int v = e - '0';
            for (int k = 0; k < 2 and i + 1 < s.size() and s[i + 1] >= '0' and s[i + 1] <= '7'; ++k)
              v = v * 8 + (s[++i] - '0');
            out += static_cast<char>(v);
          } else {
            out += e;
          }
      }
    } else if (c == '^' and i + 1 < s.size()) {
      char n = s[i + 1];
      if ((n >= '@' and n <= '_') or (n >= 'a' and n <= 'z')) {
        out += static_cast<char>(n & ~0x60);
      } else if (n == '?') {
        out += '\x7f';
      } else {
        out += c;
        out += n;
      }
      ++i;
    } else {
      out += c;
    }
  }
  return {s::move(out), i};
}

opt<ListColors> ListColors::parse(const ParamTable* params) {
  if (not params) return s::nullopt;
  opt<str> spec;
  for (strv name : {"ZLS_COLORS", "ZLS_COLOURS"}) {
    if (auto p = params->lookup(name); p and p->get().is_set()) {
      spec = p->get().scalar();
      break;
    }
  }
  if (not spec) return s::nullopt;
  static constexpr strv NAMES[NUM] = {
    "no", "fi", "di", "ln", "pi", "so", "bd", "cd", "or", "mi", "su", "sg", "tw",
    "ow", "st", "ex", "lc", "rc", "ec", "tc", "sp", "ma", "hi", "du", "sa"};
  static constexpr const char* DEFAULTS[NUM] = {
    "0", "0", "1;31", "1;36", "33", "1;35", "1;33", "1;33", nullptr, nullptr,
    "37;41", "30;43", "30;42", "34;42", "37;44", "1;32", "\x1b[", "m", nullptr, "0", "0",
    "7", nullptr, nullptr, "0"};
  ListColors lc;
  const str& t = *spec;
  for (s::size_t i = 0; i < t.size();) {
    if (t[i] == ':') {
      ++i;
      continue;
    }
    // (group): the definition is for the groups the pattern matches.
    sptr<CompiledPattern> group;
    if (t[i] == '(') {
      s::size_t p = i + 1;
      for (int l = 0; p < t.size() and (t[p] != ')' or l); ++p) {
        if (t[p] == '\\' and p + 1 < t.size()) ++p;
        else if (t[p] == '(') ++l;
        else if (t[p] == ')') --l;
      }
      if (p < t.size()) {
        group = s::make_shared<CompiledPattern>(
            CompiledPattern::compile(strv(t).substr(i, p + 1 - i), false, true));
        i = p + 1;
      }
    }
    if (i < t.size() and t[i] == '*') {
      s::size_t eq = t.find('=', i + 1);
      if (eq == str::npos) break;
      auto v = color_value(t, eq + 1, false);
      lc.exts.push_back(Ext{group, t.substr(i + 1, eq - i - 1), s::move(v.value)});
      i = v.next;
    } else if (i < t.size() and t[i] == '=') {
      s::size_t j = i + 1;
      for (int nest = 0; j < t.size() and (nest or t[j] != '='); ++j) {
        if (t[j] == '\\' and j + 1 < t.size()) ++j;
        else if (t[j] == '(') ++nest;
        else if (t[j] == ')') --nest;
      }
      if (j >= t.size()) break;
      strv pat = strv(t).substr(i + 1, j - i - 1);
      i = j + 1;
      vec<str> cols;
      for (;;) {
        auto v = color_value(t, i, true);
        cols.push_back(s::move(v.value));
        i = v.next;
        if (i >= t.size() or t[i] != '=') break;
        ++i;
      }
      auto prog = CompiledPattern::compile(pat, false, true);
      if (not prog.bad()) lc.pats.push_back(Pat{group, s::move(prog), s::move(cols)});
    } else {
      s::size_t eq = t.find('=', i);
      if (eq == str::npos) break;
      strv name = strv(t).substr(i, eq - i);
      i = eq + 1;
      auto at = s::find(s::begin(NAMES), s::end(NAMES), name);
      int k = static_cast<int>(at - s::begin(NAMES));
      if (k == LN and strv(t).substr(i).starts_with("target")
          and (i + 6 == t.size() or t[i + 6] == ':')) {
        lc.follow_links = true;
        i += 6;
        continue;
      }
      auto v = color_value(t, i, false);
      i = v.next;
      // (lc, rc and ec are for every group.)
      bool all = k == EC or k == LC or k == RC;
      if (k < NUM) lc.files[k].push_back(Col{all ? nullptr : group, s::move(v.value)});
    }
  }
  for (int k = 0; k < NUM; ++k)
    if (lc.files[k].empty() and DEFAULTS[k]) lc.files[k].push_back(Col{nullptr, DEFAULTS[k]});
  // An orphan link is coloured as a link, unless said.
  if (lc.files[OR].empty()) lc.files[OR] = lc.files[LN];
  return lc;
}

opt<vec<str>> ListColors::by_pattern(strv group, strv text) const {
  for (const auto& pc : pats) {
    PatternMatch info;
    if (not in(pc.group, group) or not pc.pat.matches(text, &info)) continue;
    if (pc.cols.size() < 2) return vec<str>{wrap(pc.cols.front())};
    // In-string colours (zsh's doiscol): the first for the match, each
    // next one for the (#b) group of its number, from where it starts to
    // where it ends, the later ones on top; a reset to `no` first at each
    // change.
    vec<int> which(text.size(), 0);
    for (s::size_t g = 0; g + 1 < pc.cols.size() and g < info.groups.size(); ++g) {
      auto [b, e] = info.groups[g];
      if (b == strv::npos or e == strv::npos or b > e) continue;
      for (s::size_t k = b; k < e and k < text.size(); ++k) which[k] = static_cast<int>(g + 1);
    }
    vec<str> out(text.size() + 1);
    int last = -1;
    for (s::size_t k = 0; k < text.size(); ++k) {
      if (which[k] == last) continue;
      out[k] = (k ? code(NO, {}) : str{}) + wrap(pc.cols[static_cast<s::size_t>(which[k])]);
      last = which[k];
    }
    return out;
  }
  return s::nullopt;
}

vec<str> ListColors::match(strv group, strv text) const {
  if (auto cols = by_pattern(group, text)) return s::move(*cols);
  return {code(NO, group)};
}

vec<str> ListColors::file(strv group, strv name, s::uint32_t m, int special) const {
  if (auto cols = by_pattern(group, name)) return s::move(*cols);
  int colour = special;
  if (colour < 0) {
    if (S_ISDIR(m))
      colour = m & S_IWOTH ? (m & S_ISVTX ? TW : OW) : m & S_ISVTX ? ST : DI;
    else if (S_ISLNK(m))                           colour = LN;
    else if (S_ISFIFO(m))                          colour = PI;
    else if (S_ISSOCK(m))                          colour = SO;
    else if (S_ISBLK(m))                           colour = BD;
    else if (S_ISCHR(m))                           colour = CD;
    else if (m & S_ISUID)                          colour = SU;
    else if (m & S_ISGID)                          colour = SG;
    else if (S_ISREG(m) and (m & (S_IXUSR | S_IXGRP | S_IXOTH))) colour = EX;
  }
  if (colour >= 0) return {code(colour, group)};
  for (const auto& e : exts)
    if (name.ends_with(e.ext) and in(e.group, group)) return {wrap(e.col)};
  return {code(FI, group)};
}

// `text` with the colours of `cols` (one for all, or one for each
// character where it changes).
str colored(const ListColors& lc, const vec<str>& cols, strv text) {
  if (cols.empty()) return str(text);
  if (cols.size() == 1) return cols.front() + str(text) + lc.off();
  str out;
  for (s::size_t k = 0; k < text.size(); ++k) {
    if (k < cols.size()) out += cols[k];
    out += text[k];
  }
  return out + lc.off();
}

}  // namespace

void Editor::list_matches(const CompletionResult& r, strv mode) {
  bool types    = mOpts.get(OPT_LISTTYPES);
  bool explains = mode.find("explanations") != strv::npos;
  bool messages = mode.find("messages") != strv::npos;
  bool all      = not explains and not messages;
  bool rows_first = mOpts.get(OPT_LISTROWSFIRST) or mode.find("rows") != strv::npos;
  bool listlist   = mode == "listlist";   // list-expand's
  int  cols = s::max(terminal_width(), 2);

  // What is listed, group by group: explanations and messages on lines
  // of their own, then the matches in columns, and -l ones one a line.
  // zsh/complist's colours, when it is loaded and $ZLS_COLORS is set.
  opt<ListColors> colors = mZle.complist ? ListColors::parse(mZle.params) : s::nullopt;
  struct Block {
    vec<str> heads;
    vec<str> items;
    vec<str> painted;   // the items with their colours, when there are colours
    vec<str> lines;
    str      group;     // the group's name, for the colours
    bool packed = true, rows = true;   // all its matches were added so
  };
  vec<Block> blocks;
  int n = 0;
  s::size_t ngroups = s::max<s::size_t>(r.groups.size(), 1);
  for (s::size_t g = 0; g < ngroups; ++g) {
    Block b;
    if (g < r.groups.size()) b.group = r.groups[g].name;
    for (const auto& m : r.matches) {
      if (m.group != g or m.hidden) continue;
      if (m.all) {
        // compadd -C's match, on a line of its own: the other matches,
        // as far as they fit (zsh's bld_all_str).
        int room = cols - 5;
        str joined;
        bool add = false;
        for (const auto& o : r.matches) {
          if (o.all or o.hidden or o.empty) continue;
          str t = not o.qword.empty() ? o.qword : o.raw ? o.word : comp_quote(o.word, r.quote);
          int need = static_cast<int>(t.size()) + (add ? 1 : 0);
          if (room >= need) {
            if (add) joined += ' ';
            joined += t;
            room -= need;
            add = true;
          } else {
            if (room > (add ? 1 : 0) + 2) {
              if (add) joined += ' ';
              joined += t.substr(0, static_cast<s::size_t>(room));
            }
            joined += "...";
            break;
          }
        }
        b.lines.push_back(s::move(joined));
        continue;
      }
      // Matches are listed quoted, as zsh keeps them (its m->str, quoted on
      // its own: a leading `=` is quoted after a -p prefix too).
      str shown = not m.display.empty() ? m.display
                : not m.qword.empty()    ? m.qword
                : m.raw                  ? m.word
                                         : comp_quote(m.word, r.quote);
      str body = shown;
      // The type's mark: with list-colors' ln=target the link's target's
      // (zsh's fmodec), none for a link to nothing.
      char mark = m.type;
      if (mark and colors and colors->follow_links and m.mode)
        mark = m.fmode ? file_type(static_cast<mode_t>(m.fmode)) : 0;
      if (types and mark) shown += mark;
      if (not m.description.empty()) shown += "  -- " + m.description;
      if (m.line) {
        b.lines.push_back(colors ? colored(*colors, colors->match(b.group, shown), shown)
                                 : s::move(shown));
        continue;
      }
      if (colors) {
        // A file by its type (lstat's, or stat's with ln=target; a link
        // to nothing is an orphan), the rest by the patterns; the type's
        // mark after it in the `tc` colour (zsh's clprintm).
        str painted;
        if (m.mode) {
          int special = m.fmode ? -1 : ListColors::OR;
          s::uint32_t fmode = colors->follow_links ? m.fmode : m.mode;
          painted = colored(*colors, colors->file(b.group, m.word, fmode, special), body);
          if (types and mark)
            painted += colors->code(ListColors::TC, b.group) + mark + colors->off();
          if (not m.description.empty()) painted += "  -- " + m.description;
        } else {
          painted = colored(*colors, colors->match(b.group, shown), shown);
        }
        b.painted.push_back(s::move(painted));
      }
      b.items.push_back(s::move(shown));
      // Without a function, compstate[list] (the options) says.
      b.packed = b.packed and (r.function ? m.packed : mode.find("packed") != strv::npos);
      b.rows   = b.rows and (r.function ? m.rows : rows_first);
    }
    bool has = not b.items.empty() or not b.lines.empty();
    if (g < r.groups.size()) {
      if (has and (all or explains))
        for (const auto& e : r.groups[g].explanations) b.heads.push_back(format_explanation(e));
      if (all or messages)
        for (const auto& e : r.groups[g].messages) b.heads.push_back(format_explanation(e));
    }
    if (not all) {
      b.items.clear();
      b.lines.clear();
    }
    n += static_cast<int>(b.items.size() + b.lines.size());
    if (not b.heads.empty() or not b.items.empty() or not b.lines.empty())
      blocks.push_back(s::move(b));
  }
  if (blocks.empty()) return;

  vec<str> out;
  // The columns as zsh's calclist() lays them out: each group in as many
  // columns of its widest match as fit, all as wide as the widest
  // group's; a packed group (compstate[list] `packed`) with columns each
  // as wide as its own widest entry, as many as fit.
  constexpr int CM_SPACE = 2;
  struct Lay {
    vec<int> lens, widths;
    int dcount = 0, cols = 0, width = 0, shortest = 0, lins = 0, totl = 0;
  };
  vec<Lay> lays(blocks.size());
  int max = 0;
  for (s::size_t k = 0; k < blocks.size(); ++k) {
    Lay& g = lays[k];
    int glong = 1, gshort = cols, totl = 0;
    for (const auto& it : blocks[k].items) {
      int l = text_width(it);
      g.lens.push_back(l);
      glong = s::max(glong, l);
      gshort = s::min(gshort, l);
      totl += l;
    }
    g.dcount = static_cast<int>(g.lens.size());
    g.totl = totl + g.dcount * CM_SPACE;
    g.width = glong + CM_SPACE;
    g.shortest = gshort + CM_SPACE;
    // (listlist's: the last column needs no blanks after it.)
    g.cols = s::min((listlist ? cols + CM_SPACE : cols) / g.width, g.dcount);
    if (g.cols) max = s::max(max, g.cols * g.width - CM_SPACE);
  }
  for (auto& g : lays) {
    if (g.cols) {
      g.lins = (g.dcount + g.cols - 1) / g.cols;
      if (g.cols > 1) g.width += (max - (g.width * g.cols - CM_SPACE)) / g.cols;
    } else {
      g.cols = 1;
      g.width = 0;
      for (int l : g.lens) g.lins += 1 + (l - 1) / cols;
    }
  }
  for (s::size_t k = 0; k < blocks.size(); ++k) {
    Lay& g = lays[k];
    if (not blocks[k].packed or not g.width) continue;
    vec<int> ws(static_cast<s::size_t>(cols), 0);
    int tlines = g.lins, tcols = g.cols, width = 0;
    for (tcols = cols / (g.shortest + CM_SPACE); tcols > g.cols; --tcols) {
      s::fill(ws.begin(), ws.end(), 0);
      width = 0;
      if (blocks[k].rows) {
        tlines = 1;
        for (int nth = 0, tcol = 0; width < cols and nth < g.dcount; ++nth, ++tcol) {
          if (tcol == tcols) {
            tcol = 0;
            ++tlines;
          }
          int len = g.lens[static_cast<s::size_t>(nth)] + (tcol == tcols - 1 ? 0 : CM_SPACE);
          auto& w = ws[static_cast<s::size_t>(tcol)];
          if (len > w) {
            width += len - w;
            w = len;
          }
        }
        if (width < cols) break;
      } else {
        tlines = s::max(1, (g.dcount + tcols - 1) / tcols);
        int tcol = 0;
        for (int nth = 0, tline = 0; width < cols and nth < g.dcount; ++nth, ++tline) {
          if (tline == tlines) {
            ++tcol;
            tline = 0;
          }
          if (tcol == tcols) {
            tcol = 0;
            ++tlines;
          }
          int len = g.lens[static_cast<s::size_t>(nth)] + (tcol == tcols - 1 ? 0 : CM_SPACE);
          auto& w = ws[static_cast<s::size_t>(tcol)];
          if (len > w) {
            width += len - w;
            w = len;
          }
        }
        if (width < cols) {
          if (++tcol < tcols) tcols = tcol;
          break;
        }
      }
    }
    if (tcols <= g.cols) tlines = g.lins;
    if (tlines != g.lins) {
      g.lins = tlines;
      g.cols = tcols;
      g.totl = width;
      g.widths.assign(ws.begin(), ws.begin() + tcols);
      max = s::max(max, width - CM_SPACE);
    }
  }
  for (auto& g : lays) {
    if (not g.widths.empty()) {
      int a = (max - g.totl + CM_SPACE) / g.cols;
      for (int& w : g.widths) w += a;
    } else if (g.width and g.cols > 1) {
      g.width += (max - (g.width * g.cols - CM_SPACE)) / g.cols;
    }
  }
  for (s::size_t k = 0; k < blocks.size(); ++k) {
    const Block& b = blocks[k];
    const Lay& g = lays[k];
    for (const auto& h : b.heads) out.push_back(h);
    for (const auto& l : b.lines) out.push_back(l);
    int left = g.dcount;
    int step = b.rows ? 1 : g.lins;
    for (int row = 0, p = 0; left > 0 and row < g.lins; ++row) {
      str line;
      int q = p;
      for (int mc = 0; mc < g.cols and left > 0; ++mc) {
        if (q >= g.dcount) break;
        const str& it = b.items[static_cast<s::size_t>(q)];
        int wid = g.widths.empty() ? g.width : g.widths[static_cast<s::size_t>(mc)];
        if (colors) {
          // The padding and the gap in the `sp` colour, the last column
          // padded too (zsh's clprintm).
          line += b.painted[static_cast<s::size_t>(q)];
          int pad = wid - text_width(it) - CM_SPACE;
          if (pad > 0)
            line += colors->code(ListColors::SP, b.group) + str(static_cast<s::size_t>(pad), ' ')
                  + colors->off();
          if (mc + 1 < g.cols and left > 1 and q + step < g.dcount)
            line += colors->code(ListColors::SP, b.group) + "  " + colors->off();
        } else {
          line += it;
          if (mc + 1 < g.cols)
            line += str(static_cast<s::size_t>(s::max(0, wid - text_width(it))), ' ');
        }
        --left;
        q += step;
      }
      while (not line.empty() and line.back() == ' ') line.pop_back();
      out.push_back(s::move(line));
      p += b.rows ? g.cols : 1;
    }
  }
  int nrows = static_cast<int>(out.size());

  // LISTMAX (or compstate[list_max]): how many matches to show without asking.
  str lm = r.keys.contains("list_max") ? r.keys.at("list_max") : mZle.param("LISTMAX");
  int listmax = lm.empty() ? 100 : s::atoi(lm.c_str());
  int height  = terminal_height();
  bool ask = (listmax > 0 and n > listmax) or (listmax == 0 and nrows + 1 >= height)
          or (listmax < 0 and nrows > -listmax);
  // zsh/complist with $LISTPROMPT (compsys's list-prompt style) asks no
  // question: it shows a listing taller than the screen a page at a time
  // instead (complistmatches' mscroll; the pages themselves are still to
  // come: it is shown whole).
  if (auto lp = mZle.params and mZle.complist ? mZle.params->lookup("LISTPROMPT") : s::nullopt;
      lp and lp->get().is_set())
    ask = false;
  if (ask) {
    // zsh's getzlequery, the cursor after the question: keys typed ahead
    // are a no (`n` is shown, they stay to be read); else Tab is a yes,
    // a control character a no, and the answer is shown; only y lists.
    mMessage = shell_name() + ": do you wish to see all " + s::to_string(n) + " possibilities ("
             + s::to_string(nrows) + " lines)? ";
    refresh();
    int down = mEndRow + 1 - mCursorRow;
    int col  = s::min(static_cast<int>(char_count(mMessage)), terminal_width() - 1);
    write_out("\x1b[" + s::to_string(down) + "B\r\x1b[" + s::to_string(col) + "C");
    int waiting = 0;
    bool yes = false;
    if (mPending.empty() and ::ioctl(mIn, FIONREAD, &waiting) == 0 and waiting > 0) {
      write_out("n");
    } else {
      str k;
      int c = read_byte(-1);
      if (c >= 0) {
        k += static_cast<char>(c);
        (void)read_rest_char(k);
      }
      s::size_t len = 0;
      char32_t wc = k.empty() ? 0 : utf8_decode(k, 0, len);
      if (wc == '\t')
        wc = 'y';
      else if (k.empty() or s::iswcntrl(static_cast<wint_t>(wc)))
        wc = 'n';
      else
        wc = static_cast<char32_t>(s::towlower(static_cast<wint_t>(wc)));
      if (wc != '\n') {
        str echo;
        utf8_append(echo, wc);
        write_out(echo);
      }
      yes = wc == 'y';
    }
    // Back to the line, where refresh expects the cursor.
    write_out("\x1b[" + s::to_string(down) + "A");
    mMessage.clear();
    if (not yes) {
      refresh();
      return;
    }
  }

  str rows;
  for (s::size_t k = 0; k < out.size(); ++k) {
    if (k > 0) rows += '\n';
    rows += out[k];
  }
  if (nrows + 1 > height) {
    // Too tall to keep below the line (zsh keeps a listing that fits
    // with the line on the screen): print it, and the prompt after.
    trash();
    str text;
    for (char c : listing_text(rows)) text += c == '\n' ? str("\r\n") : str(1, c);
    write_out(text + "\r\n");
    mListing.clear();
  } else {
    show_listing(s::move(rows));
  }
  mListed = true;
}

// zsh's printfmt for a listing's explanation or message: %B %b %S %s %U
// %u %F{…} %f %K{…} %k as the terminal's attributes (each `off` puts the
// others still on back), %{…%} as it is, %% a %.
str Editor::format_explanation(strv text) {
  str out;
  bool bold = false, standout = false, under = false;
  for (s::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '%' or i + 1 >= text.size()) {
      out += text[i];
      continue;
    }
    s::size_t d = i + 1;
    while (d < text.size() and s::isdigit(static_cast<unsigned char>(text[d]))) ++d;
    strv arg = text.substr(i + 1, d - i - 1);
    if (d >= text.size()) break;
    i = d;
    char c = text[i];
    bool off = false;
    switch (c) {
      case '%':
        out += '%';
      break; case 'B':
        bold = true;
        out += "\x1b[1m";
      break; case 'b':
        bold = false;
        off  = true;
        out += "\x1b[0m";
      break; case 'S':
        standout = true;
        out += "\x1b[7m";
      break; case 's':
        standout = false;
        off      = true;
        out += "\x1b[27m";
      break; case 'U':
        under = true;
        out += "\x1b[4m";
      break; case 'u':
        under = false;
        off   = true;
        out += "\x1b[24m";
      break; case 'F': case 'K': {
        str name(arg);
        if (i + 1 < text.size() and text[i + 1] == '{') {
          auto close = text.find('}', i + 2);
          name = str(text.substr(i + 2, close == strv::npos ? strv::npos : close - i - 2));
          i = close == strv::npos ? text.size() : close;
        }
        if (auto sgr = prompt_color(name, c == 'F')) out += *sgr;
      }
      break; case 'f':
        out += "\x1b[39m";
      break; case 'k':
        out += "\x1b[49m";
      break; case '{': {
        auto close = text.find("%}", i);
        out += str(text.substr(i + 1, close == strv::npos ? strv::npos : close - i - 1));
        i = close == strv::npos ? text.size() : close + 1;
      }
      break; default:
        out += '%';
        out += c;
    }
    if (off) {
      if (bold)     out += "\x1b[1m";
      if (standout) out += "\x1b[7m";
      if (under)    out += "\x1b[4m";
    }
  }
  return out;
}

bool Editor::do_complete(bool list_only, bool menu, bool reverse, const str& fn) {
  if (not mZle.completion) return false;
  bool completing = mLastCompleting;
  // Going round the menu.
  if (mMenuActive and not list_only and completing and not mMenu.empty()) {
    s::size_t n = mMenu.size();
    mMenuIndex = reverse ? (mMenuIndex + n - 1) % n : (mMenuIndex + 1) % n;
    const str& text = mMenu[mMenuIndex].first;
    mBuf.replace(mMenuStart, mMenuEnd - mMenuStart, text);
    mMenuEnd = mMenuStart + text.size();
    mBuf.cursor = mMenuEnd;
    mAutoSuffix.reset();
    if (auto& a = mMenu[mMenuIndex].second) {
      mAutoSuffix = *a;
      mAutoSuffix->end = mMenuEnd;
    }
    return true;
  }
  // BASH_AUTO_LIST: a completion that left the matches ambiguous makes
  // the next one only list them (zsh's completeword with lastambig 1).
  if (not completing) {
    mLastAmbig = 0;
    mInWord    = false;
  }
  bool bash_list = not list_only and mLastAmbig == 1 and mOpts.get(OPT_BASHAUTOLIST)
               and not menu and not mOpts.get(OPT_MENUCOMPLETE) and not mMenuActive;
  if (bash_list) list_only = true;
  // Back to the end of what the last completion put in, when it moved
  // the cursor into it from the word's end (zsh's before_complete).
  if (s::exchange(mInWord, false)) mBuf.cursor = s::min(mLastEnd, mBuf.text.size());
  s::size_t cursor = mBuf.cursor;
  auto ctx = mZle.completion->build_context(mBuf.text, cursor);
  // Without COMPLETE_IN_WORD the whole word is completed, from its end;
  // in arithmetic without a function the word is the name at the cursor.
  if (not mOpts.get(OPT_COMPLETEINWORD))
    cursor = fn.empty() and mZle.completion->names_only(ctx) ? name_at(mBuf.text, cursor).second
                                                             : ctx.word_end;
  bool again = completing and mCompleteLine == mBuf.text;

  // $compstate as a completion function finds it.
  CompRequest req;
  auto& k = req.keys;
  if (not list_only) {
    // (Under BASH_AUTO_LIST the menu starts only after the Tab that
    // listed: zsh's before_complete, lastambig 2.)
    bool automenu = again and (not mOpts.get(OPT_BASHAUTOLIST) or mLastAmbig == 2);
    k["insert"] = menu or mOpts.get(OPT_MENUCOMPLETE) ? "menu"
                : not mOpts.get(OPT_AUTOMENU)        ? "unambiguous"
                : automenu                           ? "automenu"
                                                     : "automenu-unambiguous";
  }
  str list = list_only ? "list"
           : not mOpts.get(OPT_AUTOLIST) or mOpts.get(OPT_BASHAUTOLIST) ? ""
           : mOpts.get(OPT_LISTAMBIGUOUS) ? "ambiguous" : "autolist";
  if (not list.empty() and mOpts.get(OPT_LISTPACKED))   list += " packed";
  if (not list.empty() and mOpts.get(OPT_LISTROWSFIRST)) list += " rows";
  k["list"] = list;
  // Tab with nothing but blanks before it on the line: a completion
  // function decides whether a tab goes in (zsh's usetab, wouldinstab:
  // `tab ` before $compstate[insert]).
  if (not fn.empty() and mKeys == "\t") {
    s::size_t b = line_start(mBuf.cursor);
    if (strv(mBuf.text).substr(b, mBuf.cursor - b).find_first_not_of(" \t") == strv::npos)
      k["insert"] = "tab " + k["insert"];
  }
  if (again and mLastResult) k["old_list"] = mListed ? "shown" : "yes";
  if (completing and mMenuActive) k["old_insert"] = s::to_string(mMenuIndex + 1);
  if (mOpts.get(OPT_ALWAYSLASTPROMPT)) k["last_prompt"] = "yes";
  k["pattern_insert"] = "menu";
  if (mOpts.get(OPT_GLOBCOMPLETE)) k["pattern_match"] = "*";
  str lm = mZle.param("LISTMAX");
  k["list_max"] = lm.empty() ? "100" : lm;
  k["restore"]  = "auto";
  k["to_end"]   = mOpts.get(OPT_ALWAYSTOEND) or mBuf.cursor >= ctx.word_end ? "match" : "single";
  k["vared"]    = mVaredName;
  req.rec_exact = mOpts.get(OPT_RECEXACT);

  CompletionResult r = fn.empty() ? mZle.completion->complete(mBuf.text, cursor, req)
                                  : mZle.completion->complete_with(mBuf.text, cursor, fn, req);
  if (not r.function) r.keys = req.keys;
  if (r.keys["old_list"] == "keep" and mLastResult) {
    auto keys = s::move(r.keys);
    int status = r.status;
    r = *mLastResult;
    r.keys   = s::move(keys);
    r.status = status;
  }
  // zsh's completecall: the widget's status is the function's when that
  // isn't 0, else the completion's.
  bool ok = apply_completion(r, reverse);
  if (bash_list) mLastAmbig = 2;
  mWidgetStatus = r.status;
  return ok and r.status == 0;
}

// A parameter's name: `}` after it in braces, then a slash if its value
// is a directory (AUTO_PARAM_SLASH), else a space (zsh's do_single).  Only
// for a match that goes into the line, as do_single works it out: the
// directory test reads the parameter and stats its value.  With text
// before the `$` (a double quote) zsh's test expands that too and finds no
// directory.
void Editor::param_suffix(CompCandidate& m) const {
  if (not m.param) return;
  bool dir = false;
  if (mOpts.get(OPT_AUTOPARAMSLASH) and mZle.params and not m.param_text_before
      and (m.ipre.empty() or m.ipre[0] == '$')) {
    auto p = mZle.params->lookup(m.word);
    struct stat sb{};
    dir = p and p->get().is_set() and p->get().is_scalar()
      and ::stat(p->get().scalar().c_str(), &sb) == 0 and S_ISDIR(sb.st_mode);
  }
  m.suffix = str(m.param == 2 ? "}" : "") + (dir ? "/" : " ");
}

bool Editor::apply_completion(CompletionResult& r, bool reverse) {
  vec<s::size_t> real;   // the matches that can go into the line
  for (s::size_t i = 0; i < r.matches.size(); ++i)
    if (not r.matches[i].empty) real.push_back(i);
  bool unique = real.size() == 1 and r.matches.size() == 1;
  opt<str> insert;
  if (auto it = r.keys.find("insert"); it != r.keys.end() and not it->second.empty())
    insert = it->second;
  // Matches found by matching the line as a pattern go in by menu
  // completion while compstate[pattern_insert] is `menu` (zsh's default);
  // otherwise the common prefix goes in, as for other matches.
  if (r.haspattern and insert and insert->find("unambiguous") != str::npos
      and r.keys["pattern_insert"] == "menu" and real.size() > 1)
    insert = "menu";
  str list = r.keys["list"];
  mLastResult = s::make_unique<CompletionResult>(r);

  if (insert and insert->starts_with("tab")) {
    // Just the key that ran the widget, as self-insert would, matches or
    // none.
    str key = mKeys.empty() ? str("\t") : mKeys.substr(mKeys.size() - 1);
    mBuf.insert(key);
    return true;
  }
  if (real.empty()) {
    if (not list.empty()) list_matches(r, list);
    return false;
  }
  str before = mBuf.text.substr(r.start, r.end - r.start);
  if (not r.function) {
    // The builtin completers: the common prefix of the words, quoted as
    // the word is, when it adds to what is there.
    vec<str> words;
    for (s::size_t i : real) words.push_back(r.matches[i].word);
    str lcp = common_prefix_of(words);
    r.unambiguous = lcp.size() > r.prefix.size() ? comp_quote(lcp, r.quote) : before;
    r.unambiguous_cursor = r.unambiguous.size();
  }
  bool inserted = false, started_menu = false;
  bool single = false;   // one match went in (zsh's do_single)
  str ins = insert.value_or("");
  // A number: that match (wrapping round; a negative one inserts nothing,
  // as in zsh 5.9), as menu completion would unless it ends in a space.
  char* rest = nullptr;
  long num = ins.empty() ? 0 : s::strtol(ins.c_str(), &rest, 10);
  bool numeric = not ins.empty() and rest != ins.c_str() and (*rest == '\0' or str(rest) == " ");
  if (ins.empty()) {
    // Leave the line alone.
  } else if (ins == "all") {
    for (s::size_t i : real) param_suffix(r.matches[i]);
    str text;
    for (s::size_t i : real) {
      if (r.matches[i].all) continue;
      text += menu_text(r, r.matches[i]) + " ";
    }
    mBuf.replace(r.start, r.end - r.start, text);
    mBuf.cursor = r.start + text.size();
    inserted = single = true;
  } else if (numeric) {
    single = true;
    if (num >= 0) {
      long n = static_cast<long>(real.size());
      long at = ((num - 1) % n + n) % n;
      param_suffix(r.matches[real[static_cast<s::size_t>(at)]]);
      insert_match(r, real[static_cast<s::size_t>(at)], *rest == ' ');
      inserted = true;
    }
  } else if (unique) {
    param_suffix(r.matches[real[0]]);
    insert_match(r, real[0], true);
    inserted = single = true;
  } else if (auto e = exact_match(r); e) {
    // compstate[exact] (REC_EXACT): the match that is the word on the
    // line is taken, though others start with it.
    param_suffix(r.matches[*e]);
    insert_match(r, *e, true);
    inserted = unique = single = true;
  } else if (ins.starts_with("menu")
             or (ins.starts_with("automenu") and ins != "automenu-unambiguous")) {
    mMenu.clear();
    for (s::size_t i : real) param_suffix(r.matches[i]);
    for (s::size_t i : real) {
      const CompCandidate& m = r.matches[i];
      mMenu.emplace_back(menu_text(r, m), auto_suffix(m, false));
    }
    auto colon = ins.find(':');
    // menu:N starts at match N.
    s::size_t first = colon == str::npos
                    ? 0 : static_cast<s::size_t>(s::max(1, s::atoi(ins.c_str() + colon + 1)) - 1);
    mMenuIndex = reverse and colon == str::npos ? mMenu.size() - 1 : first % mMenu.size();
    mMenuStart = r.start;
    insert_match(r, real[mMenuIndex], false);
    mMenuEnd    = mBuf.cursor;
    mMenuActive = true;
    started_menu = true;
  } else if ((r.unambiguous != before or r.function) and not r.keep_word) {
    // (The same text: the cursor still goes where the matches differ.)
    bool atend = mBuf.cursor == r.end;
    if (r.unambiguous != before) {
      mBuf.replace(r.start, r.end - r.start, r.unambiguous);
      inserted = true;
    }
    mBuf.cursor = r.start + s::min(r.unambiguous_cursor, r.unambiguous.size());
    mLastEnd = r.start + r.unambiguous.size();
    mInWord  = atend and mBuf.cursor != mLastEnd;
  }

  // Listing, as $compstate[list] says.
  bool force = list.find("force") != str::npos;
  bool many  = real.size() > 1 or force;
  bool show  = false;
  if (list.empty())                       show = false;
  else if (started_menu)                  show = not mListed;
  else if (list.starts_with("list"))      show = true;   // asked for: even one match
  else if (list.starts_with("autolist"))  show = many and not (unique and inserted);
  else if (list.starts_with("ambiguous")) show = many and not inserted;
  if (unique and inserted and not force) show = false;
  // compstate[insert] emptied: the list alone, whatever the matches
  // (zsh's docompletion with !useline && uselist).
  bool uselist = list.starts_with("list") or list.starts_with("auto")
              or list.starts_with("ambig");
  if (ins.empty() and uselist) show = true;
  if (show) list_matches(r, list);
  // zsh's do_ambiguous: matches still ambiguous fail under LIST_BEEP (the
  // bell, a status of 1), a menu started too, unless LIST_AMBIGUOUS lets
  // a prefix that went in stand alone or the old list is kept.
  bool listamb = list.starts_with("ambiguous")
              or (list.empty() and mOpts.get(OPT_BASHAUTOLIST) and mOpts.get(OPT_LISTAMBIGUOUS));
  bool ambiguous = not ins.empty() and not single;
  bool fail = ambiguous and not (listamb and inserted) and mOpts.get(OPT_LISTBEEP)
          and r.keys["old_list"] != "keep";
  if (not show and not inserted and not started_menu and not fail) beep();
  // A Tab that left matches ambiguous makes the next one start the menu
  // (zsh's lastambig), unless LIST_AMBIGUOUS took the prefix it added.
  mCompleteLine = inserted and (single or listamb) ? str{} : mBuf.text;
  // zsh's lastambig as BASH_AUTO_LIST reads it: AUTO_MENU's when the
  // function emptied compstate[insert] (BASH_AUTO_LIST's when nothing was
  // to be listed either), 1 for matches left ambiguous, 0 once one went
  // in or LIST_AMBIGUOUS took a prefix.
  if (ins.empty())  mLastAmbig = uselist ? mOpts.get(OPT_AUTOMENU)
                                         : mOpts.get(OPT_BASHAUTOLIST);
  else if (single)  mLastAmbig = 0;
  else              mLastAmbig = listamb and inserted ? 0 : 1;
  return not fail;
}

// jfsh/autosuggest's completion strategy: the first match, as menu
// completion would put it in (zsh-autosuggestions inserts match 1), for
// the word the line ends in.
opt<str> Editor::completion_suggestion() {
  if (not mZle.completion) return s::nullopt;
  CompRequest req;
  req.keys["insert"] = "1";
  req.keys["list"]   = "";
  CompletionResult r = mZle.completion->complete(mBuf.text, mBuf.text.size(), req);
  for (const auto& m : r.matches) {
    if (m.empty or m.all or r.start > mBuf.text.size()) continue;
    return mBuf.text.substr(0, r.start) + menu_text(r, m)
         + mBuf.text.substr(s::min(r.end, mBuf.text.size()));
  }
  return s::nullopt;
}

bool Editor::history_before_completion() {
  if (mMenuActive and mLastCompleting and not mMenu.empty()) return false;
  return expand_history_refs();
}

bool Editor::complete_widget(strv builtin, const str& fn) {
  strv w = builtin.starts_with('.') ? builtin.substr(1) : builtin;
  if (w == "delete-char-or-list" and mBuf.cursor < mBuf.text.size()) return w_delete_char();
  if (history_before_completion()) return true;
  str saved = s::exchange(mWidgetStyle, str(builtin));
  bool list = w == "list-choices" or w == "delete-char-or-list";
  bool menu = w == "menu-complete" or w == "menu-expand-or-complete"
           or w == "reverse-menu-complete";
  bool expands = w == "expand-or-complete" or w == "expand-or-complete-prefix"
              or w == "menu-expand-or-complete";
  bool ok = (expands and try_expand(fn))
         or do_complete(list, menu, w == "reverse-menu-complete", fn);
  mWidgetStyle = s::move(saved);
  return ok;
}

// zsh's usetab: Tab alone, with nothing but blanks before the cursor on
// its line, inserts itself instead of completing (not in a zle -C
// widget, where compfunc decides).
bool Editor::use_tab() const {
  if (mKeys != "\t" or mZle.comp_widgets.contains(mWidget)) return false;
  s::size_t b = line_start(mBuf.cursor);
  return strv(mBuf.text).substr(b, mBuf.cursor - b).find_first_not_of(" \t") == strv::npos;
}

bool Editor::try_expand(const str& fn, ExpandKind kind) {
  if (not mZle.hooks.expand_word or not mZle.completion) return false;
  // Going round a menu: the next match (zsh's docomplete, menucmp first).
  if (kind == ExpandKind::OrComplete and mMenuActive and mLastCompleting and not mMenu.empty())
    return false;
  // The word as the lexer has it (zsh's get_comp_string): in a $( … ) or
  // `…` not closed before the cursor, the one in there.
  auto ctx = mZle.completion->build_context(mBuf.text, mBuf.cursor);
  // In arithmetic (or a subscript not an association's) without a
  // completion function the word is just the name at the cursor, no `$`
  // in it: nothing to expand (zsh's get_comp_string for IN_MATH, then
  // docomplete finds no String).
  if (fn.empty() and mZle.completion->names_only(ctx)) return false;
  s::size_t wb = ctx.word_start, we = ctx.word_end;
  if (ctx.context == "value" and ctx.comp_start > wb and ctx.comp_start <= mBuf.cursor)
    wb = ctx.comp_start;
  // With a function the word in arithmetic or a subscript starts after
  // the `((` or `[` (zsh's get_comp_string): `$a[$x` expands the `$x`.
  if (ctx.context == "math" or ctx.context == "subscript") wb = ctx.comp_start;
  if (wb >= we or mBuf.cursor < wb) return false;
  strv w = strv(mBuf.text).substr(wb, we - wb);
  s::size_t offs = s::min(mBuf.cursor - wb, w.size());
  vec<char> tok = word_tokens(w);
  auto ident = [](char ch) { return s::isalnum(static_cast<unsigned char>(ch)) or ch == '_'; };
  // A `$[`, `$((` or `$name[` not closed: zsh's expansion fails on it
  // ("invalid subscript", a parse error), and the line stays.
  for (s::size_t i = 0; i + 1 < w.size(); ++i) {
    if (tok[i] != '$' and tok[i] != 'Q') continue;
    s::size_t t = i + 1;
    if (w[t] == '(' and (t + 1 >= w.size() or w[t + 1] != '(')) continue;
    while (t < w.size() and ident(w[t])) ++t;
    if (t < w.size() and (w[t] == '[' or (w[t] == '(' and t == i + 1))
        and skip_parens(w, w[t], w[t] == '[' ? ']' : ')', t) != 0)
      return false;
  }
  // zsh's checkparams: the only parameter whose name starts so, and set;
  // with others, only an exact one under REC_EXACT.
  auto checkparams = [&](strv name) {
    if (not mZle.params) return false;
    // A special that is one character ($? $! $$ $# $* $@): the only
    // parameter of its name, and always set.
    if (name.size() == 1 and not ident(name[0])) return strchr("?!$#*@", name[0]) != nullptr;
    int n = 0;
    bool exact = false;
    mZle.params->for_each([&](const Param& p) {
      if (strv(p.name).starts_with(name)) {
        ++n;
        if (p.name.size() == name.size()) exact = true;
      }
    });
    if (n == 1) {
      auto p = mZle.params->lookup(str(name));
      return p.has_value() and p->get().is_set();
    }
    return exact and mOpts.get(OPT_RECEXACT);
  };
  enum class Lst : int { ExpandComplete, Expand, Complete };
  // expand-word and list-expand expand whatever the word is (zsh's
  // COMP_EXPAND, COMP_LIST_EXPAND).
  Lst lst = kind == ExpandKind::OrComplete ? Lst::ExpandComplete : Lst::Expand;
  s::size_t at = 0;
  if (lst == Lst::ExpandComplete) {
    do {
      while (at < w.size() and tok[at] != '$') ++at;
      if (at < w.size() and at + 1 <= w.size()
          and (at + 1 == w.size() or (w[at + 1] != '(' and w[at + 1] != '['))) {
        ++at;
        if (at < w.size() and w[at] == '{') {
          s::size_t t = at;
          if (skip_parens(w, '{', '}', t, mOpts.get(OPT_IGNOREBRACES)) == 0 and t == offs)
            lst = Lst::Expand;
          at = t;
        } else {
          while (at < w.size() and (w[at] == '^' or w[at] == '=' or w[at] == '~')) ++at;
          if (at < w.size() and (w[at] == '#' or w[at] == '+')
              and not (at + 1 < w.size() and w[at + 1] == '$'))
            ++at;
          s::size_t t = at;
          if (at < w.size() and strchr("?*$!@", w[at])) ++at;   // (`-` is Dash)
          else if (at < w.size() and s::isdigit(static_cast<unsigned char>(w[at])))
            while (at < w.size() and s::isdigit(static_cast<unsigned char>(w[at]))) ++at;
          else
            while (at < w.size() and ident(w[at])) ++at;
          if (offs == at and t < w.size()
              and (s::isdigit(static_cast<unsigned char>(w[t]))
                   or checkparams(w.substr(t, at - t))))
            lst = Lst::Expand;
        }
        if (lst != Lst::Expand) lst = Lst::Complete;
      } else {
        break;
      }
    } while (at < offs);
  }
  if (lst == Lst::ExpandComplete) {
    // Command substitution, or a `$` anywhere: expansion.
    bool any = s::any_of(tok.begin(), tok.end(), [](char c) { return c and c != 'p'; });
    lst = any ? Lst::Expand : Lst::Complete;
  }
  // zsh's cmphaswilds: a wildcard (not GLOB_COMPLETE's to match with).
  if (lst != Lst::Expand and not mOpts.get(OPT_GLOBCOMPLETE)) {
    bool ext = mOpts.get(OPT_EXTENDEDGLOB);
    s::size_t i = 0;
    if (w.size() == 1 and (w[0] == '[' or w[0] == ']')) i = w.size();
    if (w.starts_with("%?")) i = 2;
    if (w.starts_with("~[")) {
      auto close = w.find(']', 2);
      if (close != strv::npos) i = close + 1;
    }
    bool wild = false;
    while (i < w.size() and not wild) {
      char c = w[i];
      if (tok[i] == '$' or tok[i] == 'Q') {
        ++i;
        if (i < w.size() and w[i] == '{') {
          s::size_t t = i;
          skip_parens(w, '{', '}', t, mOpts.get(OPT_IGNOREBRACES));
          i = t;
        } else if (i < w.size() and (tok[i] == '$' or tok[i] == 'Q')) {
          ++i;
        } else {
          while (i < w.size() and (w[i] == '^' or w[i] == '=' or w[i] == '~')) ++i;
          if (i < w.size() and w[i] == '#') ++i;
          if (i < w.size() and (w[i] == '*' or w[i] == '?')) ++i;
        }
        continue;
      }
      if (tok[i] == 'p') {
        s::size_t t = i;
        if (((c == '#' or c == '^') and ext) or c == '*' or c == '|' or c == '?'
            or (c == '[' and skip_parens(w, '[', ']', t) == 0)
            or (c == '<' and (t = i, skip_parens(w, '<', '>', t) == 0))
            or (c == '{' and not mOpts.get(OPT_IGNOREBRACES)
                and (t = i, skip_parens(w, '{', '}', t) == 0))
            or (c == '(' and i + 1 < w.size() and w[i + 1] == ':'
                and (t = i, skip_parens(w, '(', ')', t) == 0)))
          wild = true;
      }
      ++i;
    }
    if (wild) lst = Lst::Expand;
  }
  if (lst != Lst::Expand) return false;
  auto r = mZle.hooks.expand_word(str(w));
  if (not r or r->empty() or (*r)[0].empty()) return false;
  // Nothing expanded: the word as it was, unquoted.
  if (r->size() == 1 and (*r)[0] == comp_unquote(strip_quotes(w), 0)) return false;
  if (kind == ExpandKind::List) {
    // Only the list: the line stays (zsh's listlist).
    list_names(*r);
    return true;
  }
  str text;
  for (s::size_t i = 0; i < r->size(); ++i) {
    text += comp_quote((*r)[i], 0);
    if (r->size() > 1) text += ' ';
  }
  mBuf.replace(wb, we - wb, text);
  mBuf.cursor = wb + text.size();
  mAutoSuffix.reset();
  return true;
}

// zsh's expandword: the word's expansion, or a beep.
bool Editor::w_expand_word() {
  if (use_tab()) return w_self_insert();
  if (history_before_completion()) return true;
  return try_expand({}, ExpandKind::Word);
}

// zsh's listexpand: what the word expands to, listed.
bool Editor::w_list_expand() {
  if (history_before_completion()) return true;
  return try_expand({}, ExpandKind::List);
}

// zsh's spellword (docomplete with COMP_SPELL): the word at the cursor
// put back corrected (spckword) and without its quotes, the cursor after
// it; false when the correction is the word.
bool Editor::w_spell_word() {
  if (not mZle.completion or not mZle.hooks.spell_word) return false;
  if (history_before_completion()) return true;
  auto ctx = mZle.completion->build_context(mBuf.text, mBuf.cursor);
  s::size_t wb = ctx.word_start, we = ctx.word_end;
  if (ctx.context == "value" and ctx.comp_start > wb and ctx.comp_start <= mBuf.cursor)
    wb = ctx.comp_start;
  if (wb > we or mBuf.cursor < wb) return false;
  strv w = strv(mBuf.text).substr(wb, we - wb);
  str word = comp_unquote(strip_quotes(w), 0);
  // A `~`, `$` or `=` the lexer takes as one (not quoted).
  char lead = not w.empty() and strchr("~$=", w[0]) ? w[0] : '\0';
  str x = mZle.hooks.spell_word(word, ctx.command_position, lead);
  mBuf.replace(wb, we - wb, x);
  mBuf.cursor = wb + x.size();
  return x != word;
}

bool Editor::w_expand_or_complete() {
  if (use_tab()) return w_self_insert();
  if (history_before_completion()) return true;
  if (try_expand({})) return true;
  return do_complete(false, false);
}

bool Editor::w_complete_word() {
  if (use_tab()) return w_self_insert();
  return history_before_completion() or do_complete(false, false);
}

bool Editor::w_menu_complete() {
  if (use_tab()) return w_self_insert();
  return history_before_completion() or do_complete(false, true);
}
bool Editor::w_reverse_menu_complete() {
  return history_before_completion() or do_complete(false, true, true);
}
bool Editor::w_list_choices() { return history_before_completion() or do_complete(true, false); }

}  // namespace jfsh
