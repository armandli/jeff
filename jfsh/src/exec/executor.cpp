// Parts of this file are derived from zsh 5.9's Src/exec.c: the option and
// sticky emulation handling of doshfunc, the POSIX_BUILTINS `fatal` rule
// of execcmd_exec, execlist's ERR_EXIT and ZERR (donetrap), and the xtrace
// of execcond, execarith, quote_tokenized_output and (from Src/cond.c and
// Src/loop.c) evalcond, tracemodcond and execfor.  zsh's copyright and
// licence:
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

#include <jfsh/exec/executor.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#if not defined(__APPLE__) and not defined(__FreeBSD__)
#include <stdio_ext.h>
#endif

#include <algorithm>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <utility>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/cond.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/read_file.h>
#include <jfsh/core/stack.h>
#include <jfsh/core/utf8.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/completion.h>
#include <jfsh/editor/editor.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/loop.h>
#include <jfsh/exec/subst.h>
#include <jfsh/exec/zwc.h>
#include <jfsh/glob/glob.h>
#include <jfsh/history/history.h>
#include <jfsh/lexer/input.h>
#include <jfsh/parser/parser.h>

namespace jfsh {

static BuiltinTable Builtins;

// The shell whose state the messages' prefixes come from (warn.h).
static ExecContext* WarnCtx = nullptr;

static WarnState warn_state() {
  const ExecContext& c = *WarnCtx;
  return {c.script_name.empty() ? strv(c.arg0) : strv(c.script_name), c.lineno,
          c.opts.get(OPT_SHINSTDIN), c.func_depth > 0};
}

// zsh's bangchar for quoting (util.h), from the same shell.  Quoting
// asks for it per word: the first of $histchars is looked up again only
// when the table says $histchars or $HISTCHARS may have changed (an
// assignment, an unset, a scope begun or ended: a prefix assignment's
// copy of a plain local has no setter).  The cache is dropped whenever an
// Executor comes or goes (a shell made where the last one was is another).
static struct {
  const ExecContext* ctx = nullptr;
  s::uint64_t        gen = 0;
  char               c   = '!';
} BangCache;

static BangChar bang_state() {
  const ExecContext& c = *WarnCtx;
  if (not c.opts.get(OPT_BANGHIST)) return {};
  auto& k = BangCache;
  if (k.ctx != &c or k.gen != c.params.hist_generation()) {
    // (The value kept, not the getter's: that reads a hidden local.)
    k.c = '!';   // unset: the defaults
    // (The special's storage holds the value for both names, whatever its
    // own unset flag says: `unset histchars; HISTCHARS=Q` is Q.)
    if (auto h = c.params.lookup_special("histchars");
        h and (h->get().is_set() or h->get().handlers)) {
      str v = h->get().scalar();
      k.c = v.empty() ? '\0' : v[0];
    }
    k.ctx = &c;
    k.gen = c.params.hist_generation();
  }
  if (not k.c) return {};
  return {k.c, c.opts.get(OPT_INTERACTIVE) and c.opts.get(OPT_SHINSTDIN)};
}

Executor::Executor(ExecContext& ctx) : mCtx(ctx) {
  mCtx.executor = this;
  mPrevWarnCtx = s::exchange(WarnCtx, &mCtx);
  set_warn_state(warn_state);
  set_bang_char(bang_state);
  BangCache.ctx = nullptr;
  static bool initialized = false;
  if (not initialized) {
    Builtins.register_all();
    initialized = true;
  }
  mCtx.modules.attach(mCtx, [](strv name) { return Builtins.find(name).has_value(); });
  install_special_params(mCtx);
  if (not mCtx.zle) {
    mOwnZle        = s::make_unique<Zle>();
    mOwnCompletion = s::make_unique<CompletionEngine>(mCtx.params);
    mOwnZle->completion = mOwnCompletion.get();
    mCtx.zle = mOwnZle.get();
  }
  install_zle_hooks(*this);
  // LOCAL_TRAPS and POSIX_TRAPS decide what a trap set in a function
  // saves; SH_GLOB how patterns read.
  mCtx.signals.traps().attach_options(&mCtx.opts);
  set_pattern_options(&mCtx.opts);
  set_pattern_params(&mCtx.params);
  set_pattern_disables(&mCtx.pattern_disables);
  // A timed or watched job that wasn't done when its pipeline returned.
  mCtx.jobs.on_remove = [this](Job& j) {
    JobTiming t{s::move(j.timing), 0, (j.flags & JOB_TIMED) != 0};
    report_job_times(t, true);
  };
  // A superjob's own processes are done (zsh's handle_sub): the shell that
  // goes on after them is continued, with the terminal first when the job
  // is in the foreground, or, when one was killed, killed the same way.
  mCtx.jobs.on_sub_done = [this](Job& j, int killed_by) {
    Pid shell = j.procs.back().pid;
    if (killed_by) {
      if (j.procs.size() > 1) (void)SignalManager::kill_job(j.pgid, killed_by);
      ::kill(shell, SIGCONT);
      ::kill(shell, killed_by);
      return;
    }
    if (j.job_id == mCtx.waiting_jid) mCtx.signals.give_terminal(j.pgid);
    ::kill(shell, SIGCONT);
  };
}

Executor::~Executor() {
  mCtx.jobs.on_remove = nullptr;
  mCtx.jobs.on_sub_done = nullptr;
  if (mCtx.zle == mOwnZle.get()) mCtx.zle = nullptr;
  BangCache.ctx = nullptr;
  if (WarnCtx == &mCtx) {
    WarnCtx = mPrevWarnCtx;
    if (not WarnCtx) {
      set_warn_state(nullptr);
      set_bang_char(nullptr);
    }
  }
  mCtx.signals.traps().attach_options(nullptr);
  set_pattern_options(nullptr);
  set_pattern_params(nullptr);
  set_pattern_disables(nullptr);
}

int Executor::exec(const CompiledProgram& prog, bool exiting) {
  if (prog.empty()) return 0;
  ExecState es;
  es.prog = &prog;
  es.pc   = 0;
  bool outer = s::exchange(mCtx.prog_sh_glob, prog.sh_glob);
  bool uncommented = s::exchange(WordsUncommented, prog.uncommented);
  auto braces = s::exchange(OperandBraces, prog.literal_braces ? BraceText::IN_PROGRAM
                                                        : BraceText::TOKEN);
  int rc = exec_list(es, exiting ? EF_EXITING : EF_NONE);
  mCtx.prog_sh_glob = outer;
  WordsUncommented = uncommented;
  OperandBraces = braces;
  return rc;
}

// Comments are always recognized in scripts, sourced files, eval and -c
// strings, but in what an interactive shell reads as its commands only
// with INTERACTIVE_COMMENTS (zsh's lexer: `!interact || unset(SHINSTDIN)
// || strin`).  The lexer and parser read the options as they go.
static void set_comments(Lexer& lex, const OptionState& opts, bool shell_input) {
  lex.set_options(&opts);
  bool comments = not shell_input or not opts.interactive() or opts.get(OPT_INTERACTIVECOMMENTS);
  if (comments) lex.push_state(LEX_SKIPCOMMENTS);
  lex.set_no_comments(not comments);
}

Result<ProgRef> Executor::parse_string(strv src, int first_line, bool shell_input) {
  StringInputSource in{str(src), first_line};
  Lexer lex{in};
  set_comments(lex, mCtx.opts, shell_input);
  Parser parser{lex};
  if (mCtx.opts.get(OPT_ALIASES)) parser.set_aliases(&mCtx.aliases);
  return parser.parse();
}

void Executor::note_aliases_in(strv text) {
  if (mCtx.aliases.regular.empty() or not mCtx.opts.get(OPT_ALIASES)
      or text.find("$(") == strv::npos)
    return;
  StringInputSource in{str{}};
  Lexer lex{in};
  lex.set_options(&mCtx.opts);
  lex.set_aliases(&mCtx.aliases);
  lex.note_value(text);
}

Result<ProgRef> Executor::parse_input(StringInputSource& in, bool& first_bad) {
  Lexer lex{in};
  set_comments(lex, mCtx.opts, true);
  Parser parser{lex};
  if (mCtx.opts.get(OPT_ALIASES)) parser.set_aliases(&mCtx.aliases);
  auto prog = parser.parse_input();
  first_bad = not prog and parser.failed_at_first();
  return prog;
}

// Each line of the message (an error inside a command substitution, then
// the substitution's) has the prefix.
void Executor::report_parse_error(const ShellError& e) {
  str text;
  for (s::size_t at = 0; at <= e.message.size();) {
    s::size_t nl = s::min(e.message.find('\n', at), e.message.size());
    text += warn_prefix(nl < e.message.size() and e.inner_line >= 0 ? e.inner_line : e.code);
    text.append(e.message, at, nl - at).push_back('\n');
    at = nl + 1;
  }
  s::fputs(text.c_str(), stderr);
}

int Executor::parse_failed(const ShellError& e, bool by_line) {
  // A script or standard input that a later line fails to parse in ends
  // with the status before it when that isn't 0 (zsh's main loop: "a fatal
  // error exits non-zero").
  report_parse_error(e);
  mParseFailed = true;
  mStatusBeforeParseError = mCtx.last_exit;
  bool keep = by_line and mStringDepth == 1 and mCtx.last_exit != 0 and not mCtx.opts.interactive();
  if (not keep) mCtx.last_exit = 1;
  return mCtx.last_exit;
}

int Executor::exec_string(strv src, bool by_line, int first_line, bool shell_input,
                          bool exiting) {
  if (by_line) {
    StringInputSource in{str(src), first_line};
    return exec_lines(in, shell_input);
  }
  auto prog = parse_string(src, first_line, shell_input);
  if (not prog) return parse_failed(prog.error(), false);
  return exec_parsed(**prog, exiting);
}

int Executor::exec_lines(StringInputSource& in, bool shell_input) {
  StringDepth depth{*this};
  // VERBOSE: each line is shown as it is read (zsh's inputline).
  in.on_line([this](strv line) {
    if (not mCtx.opts.get(OPT_VERBOSE)) return;
    s::fwrite(line.data(), 1, line.size(), stderr);
    s::fflush(stderr);
  });
  Lexer lex{in};
  lex.set_by_line();
  set_comments(lex, mCtx.opts, shell_input);
  Parser parser{lex};
  // Read line by line, one command is run, with no line after it asked for.
  bool one = in.asks_more();
  int rc = one ? mCtx.last_exit : 0;
  auto set_aliases = [&] {
    parser.set_aliases(mCtx.opts.get(OPT_ALIASES) ? &mCtx.aliases : nullptr);
  };
  set_aliases();
  for (;;) {
    auto prog = parser.parse_line();
    if (not prog) {
      // (After an error in a `$(…)` in another zsh's lexer doesn't start again.)
      if (lex.nested_cmdsubst_failed()) in.end();
      return parse_failed(prog.error(), true);
    }
    bool ran = (*prog)->prog.size() > 1;
    if (ran and mStringDepth == 1 and mTopCommandHook) {
      mTopCommandHook(**prog);
      // (An error in preexec doesn't stop the command: zsh's loop.)
      mCtx.aborting = false;
      if (mCtx.exiting) break;
    }
    if (ran) rc = exec(**prog);
    // CONTINUE_ON_ERROR: an error in a script (not a -c string, nor a file
    // it sources) ends only its command line, as zsh's main loop goes on
    // where it would have exited; `${x?}` and an interrupt still end it.
    if (mCtx.aborting and mStringDepth == 1 and mCtx.func_depth == 0
        and not mCtx.opts.interactive() and mCtx.opts.get(OPT_CONTINUEONERROR)
        and not mCtx.exiting and not mCtx.hard_error and not mCtx.interrupt) {
      mCtx.aborting = mCtx.abort_line = false;
      mCtx.end_trap_abort();
    }
    // Between commands $LINENO is where reading has got to, as zsh's
    // lexer counts it (an EXIT trap at the end sees the line after).
    if (not (mCtx.exiting and mCtx.exit_now)) mCtx.lineno = static_cast<s::uint32_t>(in.line());
    if (mCtx.returning and mCtx.return_line and mCtx.func_depth == 0 and mStringDepth == 1) {
      mCtx.returning = mCtx.return_line = false;
      rc = mCtx.last_exit = mCtx.return_val;
    }
    // -t (SINGLE_COMMAND): the script or standard input ends after its
    // first command, as zsh's top-level loop does.
    if (ran and mStringDepth == 1 and mCtx.opts.get(OPT_SINGLECOMMAND) and not mCtx.exiting) {
      mCtx.exiting  = true;
      mCtx.exit_val = rc;
      mCtx.loop.real_exit = true;
    }
    // The line may have turned ALIASES on or off for the next.
    set_aliases();
    if ((one ? lex.at_text_end() : parser.at_eof()) or interrupted()) break;
  }
  // A script that an error or a trap ended with status 0 (`kill` raising
  // a TRAPUSR1 that returned 1, `print -v 1x`) ends with 1; a -c string
  // keeps 0, as in zsh (its main loop's "fatal error exits non-zero").
  if (mCtx.aborting and mCtx.last_exit == 0 and mStringDepth == 1
      and not mCtx.opts.interactive())
    rc = mCtx.last_exit = 1;
  return end_string(rc);
}

int Executor::exec_parsed(const CompiledProgram& prog, bool exiting) {
  StringDepth depth{*this};
  int rc = exec(prog, exiting);
  // A -c string that an error or an interrupt ended (not `${x?}`) leaves
  // zsh's errflag set, and dotrapargs then runs no EXIT trap.  (A script's
  // loop clears it first.)
  // An `exit` or `return` that told an error of its count (zsh's zexit
  // from bin_break) still runs it.
  // So it does after a function's TRAPEXIT did `return N`, where zsh drops
  // it: a cleanup isn't lost.
  if (mStringDepth == 1 and mCtx.aborting and not mCtx.hard_error and not mCtx.exiting
      and not mCtx.trap_exit_failed and not mCtx.opts.interactive())
    mExitTrapRan = true;
  return end_string(rc);
}

int Executor::end_string(int rc) {
  // `return` outside a function ends the script or -c string, as in zsh;
  // one in an `eval` there goes on to end it (or the sourced file).
  // (An eval without EVAL_LINENO has no frame: its string's depth says.)
  bool in_eval = mStringDepth > 1
                 and ((not mCtx.funcstack.empty() and mCtx.funcstack.back().name == "(eval)")
                      or mStringDepth == mBareEvalDepth);
  if (mCtx.returning and mCtx.func_depth == 0 and not in_eval) {
    if (mStringDepth == 1) mTopReturn = true;
    mCtx.returning = mCtx.return_line = false;
    rc = mCtx.last_exit = mCtx.return_val;
  }
  // An aborted command line ends here: a non-interactive shell exits.  (An
  // interactive one goes back to the prompt; the REPL clears the flag.)
  if (mCtx.aborting and mStringDepth == 1 and mCtx.func_depth == 0
      and not mCtx.opts.interactive()) {
    mCtx.aborting = false;
    mEndedByTrapExit = mCtx.trap_exit_failed and not mCtx.exiting;
    mCtx.end_trap_abort();
    if (not mCtx.exiting) mCtx.exit_val = mCtx.last_exit;
    mCtx.exiting  = true;
  }
  return rc;
}

// Around a trap: an error in it ends the trap, not the code it interrupted,
// as in zsh; an interrupt (`interrupt`) goes on unwinding.
struct TrapErrorScope {
  explicit TrapErrorScope(ExecContext& c) : ctx(c), was_aborting(c.aborting) {
    if (not was_aborting) ctx.interrupt = false;
  }
  ~TrapErrorScope() { end(); }
  // Once: the destructor finds nothing left to do.
  void end() {
    // (`${x?}`, zsh's ERRFLAG_HARD, ends the line around the trap too.)
    if (not s::exchange(was_aborting, true) and ctx.aborting
        and not ctx.interrupt and not ctx.hard_error) {
      ctx.aborting = ctx.abort_line = false;
      ctx.end_trap_abort();
    }
  }
  TrapErrorScope(const TrapErrorScope&) = delete;
  TrapErrorScope& operator=(const TrapErrorScope&) = delete;

  ExecContext& ctx;
  bool         was_aborting;
};

// Copies the words of prog[begin, end) into a program of their own, with
// the strings they use renumbered.  A function body outlives the program
// that defined it.
static ProgRef extract_body(const CompiledProgram& prog, s::size_t begin,
                            s::size_t end) {
  auto body = s::make_shared<CompiledProgram>();
  body->sh_glob = prog.sh_glob;
  body->uncommented = prog.uncommented;
  body->literal_braces = prog.literal_braces;
  for (s::size_t pc = begin; pc < end; ++pc) {
    WordCode w = prog.prog[pc];
    if (wc_code(w) == WC_STRING) {
      body->strs.push_back(prog.strs[wc_data(w)]);
      w = make_wc(WC_STRING, static_cast<WordCode>(body->strs.size() - 1));
    }
    body->prog.push_back(w);
    body->line_map.push_back(pc < prog.line_map.size() ? prog.line_map[pc] : 0);
  }
  return body;
}

// The pc just past a body (list* WC_END) that starts at pc.
static s::size_t body_end(const CompiledProgram& prog, s::size_t pc) {
  while (pc < prog.prog.size() and wc_code(prog.prog[pc]) == WC_LIST)
    pc += 1 + wc_list_skip(prog.prog[pc]);
  return pc + 1;
}

// words := WC_WORDS(n) WC_STRING{n}
static vec<str> fetch_words(ExecState& es) {
  WordCode n = wc_data(es.fetch());
  vec<str> words;
  words.reserve(n);
  for (WordCode i = 0; i < n; ++i) words.emplace_back(es.fetch_str());
  return words;
}

static Redirection fetch_redir(ExecState& es) {
  WordCode w = es.fetch();
  Redirection r;
  r.type    = wc_redir_type(w);
  r.fd      = wc_redir_has_fd(w) ? wc_redir_fd(w) : -1;
  r.literal = wc_redir_literal(w);
  r.target  = str(es.fetch_str());
  if (wc_redir_varid(w)) {
    auto [name, target] = split_redir_varid(r.target);
    r.varid  = str(name);
    r.target = str(target);
  }
  if (r.type == REDIR_HEREDOC or r.type == REDIR_HEREDOCD)
    r.target = str(split_heredoc(r.target).second);
  return r;
}

// The first top-level comma of a subscript as written, from `from`:
// outside parentheses, brackets and braces (`$(…)`, `${…}` too).  As zsh's
// getarg finds it, a quoted or escaped one counts (`a["2,3"]=Q`).  npos
// when there is none.
static s::size_t written_comma(strv sub, s::size_t from) {
  int depth = 0;
  for (s::size_t i = from; i < sub.size(); ++i) {
    char c = sub[i];
    if (escaped_bracket(sub, i)) {
      ++i;
    } else if (c == '(' or c == '['
               or (c == '{' and ((depth > 0 and OperandBraces == BraceText::TOKEN)
                                or (i > from and sub[i - 1] == '$')))) {
      ++depth;
    } else if ((c == ')' or c == ']' or c == '}') and depth > 0) {
      --depth;
    } else if (c == ',' and depth == 0) {
      return i;
    }
  }
  return strv::npos;
}

bool parsed_bound(strv text) noexcept {
  return text.find_first_of("#$^*()=|{}[]`<>?~;&\n\t \\'\"") != strv::npos;
}

s::size_t note_written_subscript(Assignment& a, strv written) {
  s::size_t flags_len = written.starts_with('(') ? written_flags_length(written) : 0;
  // Flags only as written: `h[($k)x]` has none, whatever $k holds.
  a.subscript_flags = flags_len > 0;
  a.subscript_whole = written == "@" or written == "*";
  auto comma = written_comma(written, flags_len);
  a.subscript_comma = comma != strv::npos;
  a.subscript_commas = a.subscript_comma and written_comma(written, comma + 1) != strv::npos;
  // A second bound with written flags of its own (`a[2,(i)z]`).
  strv hi = a.subscript_comma ? written.substr(comma + 1) : strv{};
  if (a.subscript_commas) hi = hi.substr(0, written_comma(hi, 0));
  s::size_t hi_flags = hi.starts_with('(') ? written_flags_length(hi) : 0;
  a.subscript_hi_flags = hi_flags > 0;
  a.subscript_special = parsed_bound(written.substr(flags_len, comma - flags_len));
  a.subscript_hi_special = parsed_bound(hi.substr(hi_flags));
  a.subscript_key_special = parsed_bound(written.substr(flags_len));
  return flags_len;
}

// Whether `name[sub]` (a.name as written) names no parameter: zsh's
// parse_subscript takes neither an empty subscript (`a[]=y`) nor one with
// unbalanced parentheses (escaped ones don't count; `$(…)` and `${…}` are
// skipped; quoted parentheses count, as zsh's).
bool bad_subscript(strv name) {
  auto lb = name.find('[');
  if (lb == strv::npos or name.back() != ']') return false;
  strv raw = name.substr(lb + 1, name.size() - lb - 2);
  if (raw.empty()) return true;
  int parens = 0;
  for (s::size_t i = 0; i < raw.size() and parens >= 0; ++i) {
    char c = raw[i];
    if (c == '\\') {
      ++i;
    } else if (c == '$' and i + 1 < raw.size() and (raw[i + 1] == '(' or raw[i + 1] == '{')) {
      char open = raw[++i], close = open == '(' ? ')' : '}';
      for (int nest = 1; nest > 0 and ++i < raw.size();) {
        char d = raw[i];
        if (d == '\\') {
          ++i;
        } else if (d == '\'') {
          while (++i < raw.size() and raw[i] != '\'') {}
        } else if (d == '"' or d == '`') {
          while (++i < raw.size() and raw[i] != d)
            if (raw[i] == '\\') ++i;
        } else if (d == open and (d != '{' or OperandBraces == BraceText::TOKEN
                                  or raw[i - 1] == '$')) {
          ++nest;
        } else if (d == close) {
          --nest;
        }
      }
    } else if (c == '(') {
      ++parens;
    } else if (c == ')') {
      --parens;
    }
  }
  return parens != 0;
}

static str trace_value(const Assignment& a);

// Expands an assignment's value in place: a scalar without splitting, an
// array like command arguments.
// `typeset`: a typeset argument's, whose name is expanded first.
// `traced`: xtrace gets the value once it is expanded, before the subscript
// is.
static Result<void> expand_assignment(Expander& ex, Assignment& a, bool glob_assign = false,
                                      bool typeset = false, bool traced = false) {
  // The value is expanded first, then the subscript (zsh's addvars
  // preforks the value, assignsparam's getarg reads the subscript):
  // `a[$((1+))]=$(cmd)` runs cmd.  A name that is no identifier (`a[]`,
  // `a[(]`) is refused then.
  // So is an empty one (`+=x`; zsh names an array's `+`), `[k]=x` too.
  bool bad = a.name.empty() or a.name.starts_with('[') or bad_subscript(a.name);
  if (typeset and not bad)
    if (auto sub = expand_subscript(ex, a, false, true); not sub) return sub;
  if (a.array) {
    a.keyed.clear();
    auto el = ex.array_elements(a.value, &a.keyed);
    if (not el) return s::unexpected(el.error());
    a.elements = s::move(*el);
  } else {
    auto v = ex.scalar(a.value, /*assignment=*/true, glob_assign);
    if (not v) return s::unexpected(v.error());
    a.value = s::move(*v);
    if (auto& m = ex.glob_assign()) {
      a.glob_assigned = true;
      if (m->size() > 1) {
        a.array    = true;
        a.elements = *m;
      }
    } else if (auto& w = ex.assign_words()) {
      a.array    = true;
      a.elements = *w;
    }
  }
  if (traced) xtrace_pending() += trace_value(a) + ' ';
  if (bad)
    return s::unexpected(ShellError{ErrorKind::ExecError, "not an identifier: "
                                    + (a.name.empty() and a.array ? str("+") : a.name)});
  if (typeset) return {};
  return expand_subscript(ex, a, true);
}

static bool EndsAsChild = false;   // the process leaves through exit_child

static str errno_text(int err);
static str trace_assign(const Assignment& a);
static int trace_fd(const SavedFds& saved);
static void write_trace(str line, int fd);
static str trace_pattern(strv pat, bool start);
static strv errored_text(strv w);
static bool ends_in_lone_backslash(strv w);
static bool errored_match(strv w, strv subject);
static str trace_written(strv w);
static bool posix_special(const BuiltinDef& def);
static bool is_executable_file(const str& path);
static Result<str> search_path(strv name, const vec<str>& dirs, HashTable<str>* hash);

// The fds above 9 that the shell opened for itself (pipes, saved fds),
// with the file each was open on, so that a number reused for something
// else no longer counts: `>&N` refuses them, as zsh refuses its own.
static umap<int, s::pair<dev_t, ino_t>> ShellFds;

// The fds `{name}>file` (or a module's sysopen) opened for the user (zsh's
// FDT_EXTERNAL): under NO_CLOBBER a parameter holding one isn't given
// another.
static uset<int> ExternalFds;

// While a command is traced: xtrace goes to a copy of the stderr it had
// before its redirections (zsh's newxtrerr), a stream of its own, so the
// messages told meanwhile don't wait for a line being traced.
struct TraceTo {
  TraceTo() = default;
  ~TraceTo() { close(); }
  TraceTo(const TraceTo&) = delete;
  TraceTo& operator=(const TraceTo&) = delete;

  void open(int from);
  void close() noexcept;

  int fd = -1;
};

static void note_shell_fd(int fd) {
  struct stat st{};
  if (fd >= 10 and ::fstat(fd, &st) == 0) ShellFds[fd] = {st.st_dev, st.st_ino};
  ExternalFds.erase(fd);
}

static void forget_shell_fd(int fd) { ShellFds.erase(fd); }

void TraceTo::open(int from) {
  if (xtrace_fd() >= 0) return;
  flush_xtrace_pending();
  fd = ::fcntl(from, F_DUPFD_CLOEXEC, 10);
  if (fd < 0) return;
  note_shell_fd(fd);
  xtrace_fd() = fd;
}

void TraceTo::close() noexcept {
  if (fd < 0) return;
  flush_xtrace_pending();
  xtrace_fd() = -1;
  forget_shell_fd(fd);
  ::close(s::exchange(fd, -1));
}

void Executor::note_user_fd(int fd) {
  forget_shell_fd(fd);
  ExternalFds.insert(fd);
}

// The fd in a `{name}>&-` parameter, as zsh reads it: zstrtol in base 0
// (blanks, a sign, 0x…), or `base#number`.  No fd when it isn't one;
// `bad_base` is a base outside 2..36, which zsh's zstrtol reports.
struct VaridFd {
  opt<s::int64_t> fd;
  int             bad_base = 0;
};

static VaridFd varid_fd(strv v) {
  auto digits_to = [&](s::size_t from, s::size_t end) {
    return end > from and s::isalnum(static_cast<unsigned char>(v[end - 1]));
  };
  ParsedLong r = zstrtol(v, 0, 0);
  if (not digits_to(0, r.end)) return {};
  if (r.end == v.size()) return {r.value};
  if (v[r.end] != '#' or v[0] == '0') return {};
  ParsedLong n = zstrtol(v, r.end + 1, static_cast<int>(r.value));
  if (n.bad_base) return {s::nullopt, n.base};
  if (not digits_to(r.end + 1, n.end) or n.end != v.size()) return {};
  return {n.value};
}

static int move_high(int fd);

int Executor::open_shell_input(const char* path) {
  return keep_shell_input(::open(path, O_RDONLY | O_NOCTTY | O_CLOEXEC));
}

int Executor::keep_shell_input(int fd) {
  int saved = errno;
  fd = move_high(fd);
  errno = saved;
  return fd;
}

void Executor::close_shell_input(int fd) {
  if (fd < 0) return;
  forget_shell_fd(fd);
  ::close(fd);
}

void Executor::keep_shell_fd(int fd) { note_shell_fd(fd); }

static bool is_shell_fd(int fd) {
  auto it = ShellFds.find(fd);
  struct stat st{};
  return it != ShellFds.end() and ::fstat(fd, &st) == 0
     and it->second == s::pair{st.st_dev, st.st_ino};
}

// (What is there but isn't a command isn't found: zsh's search_defpath.)
Result<str> Executor::find_default_command(const str& name) {
  // The system's own idea of it, as zsh's DEFAULT_PATH.
  static const vec<str> dirs = [] {
    str path(::confstr(_CS_PATH, nullptr, 0), '\0');   // (counts the final null)
    ::confstr(_CS_PATH, path.data(), path.size());
    vec<str> v;
    s::istringstream in(path.substr(0, path.find('\0')));
    for (str dir; s::getline(in, dir, ':');) v.push_back(dir);
    return v.empty() ? vec<str>{"/bin", "/usr/bin"} : v;
  }();
  auto path = search_path(name, dirs, nullptr);
  if (path) return path;
  return s::unexpected(ShellError{ErrorKind::FileNotFound, "command not found: " + name});
}

// Moves `fd` to a number ≥ 10, close-on-exec, out of the way of the fds
// redirections and pipeline stages name.  Returns the new fd, or -1 (with
// errno, and `fd` closed).
static int move_high(int fd) {
  if (fd < 0) return fd;
  if (fd >= 10) {
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    note_shell_fd(fd);
    return fd;
  }
  int high = ::fcntl(fd, F_DUPFD_CLOEXEC, 10);
  // Under a low open-file limit an fd from 3 up stays where it is (one
  // below 3 would be lost to a stage's dup2 onto it).
  if (high < 0 and (errno == EMFILE or errno == EINVAL) and fd >= 3) {
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
  }
  int err  = errno;
  ::close(fd);
  note_shell_fd(high);
  errno = err;
  return high;
}

// pipe(), with both ends moved by move_high: when the shell's own fd 0 or
// 1 is closed, pipe() hands out that number, and a stage's dup2 onto it
// would then lose the other end.
static bool pipe_high(int p[2]) {
  int raw[2];
  if (::pipe(raw) != 0) return false;
  p[0] = move_high(raw[0]);
  p[1] = move_high(raw[1]);
  if (p[0] >= 0 and p[1] >= 0) return true;
  if (p[0] >= 0) ::close(p[0]);
  if (p[1] >= 0) ::close(p[1]);
  return false;
}

// zsh's POSIX-special builtins (BINF_PSPECIAL): the special ones and the
// typeset variants, whose prefix assignments stay under POSIX_BUILTINS.
static bool posix_special(const BuiltinDef& def) {
  return def.flags & (BINF_SPECIAL | BINF_TYPESET);
}

// Flushes stdout; what can't be written is dropped, not written to
// another fd later.  The errno of the failure, or 0.
static int flush_stdout() noexcept {
  if (s::fflush(stdout) == 0) return 0;
  int err = errno;
#if defined(__APPLE__) or defined(__FreeBSD__)
  ::fpurge(stdout);
#else
  ::__fpurge(stdout);
#endif
  s::clearerr(stdout);
  return err;
}

// Under POSIX_BUILTINS an error in a special builtin or `exec`, or in their
// redirections, not run through `command` (`special`), exits a shell that
// isn't interactive, with 1 (zsh's execcmd_exec, its `fatal`).  Returns 1.
int Executor::exec_failed(bool special) {
  // (Not where a `${x:?…}` is ending it, as zsh's zexit, whose EXIT trap runs.)
  if (special and mCtx.opts.get(OPT_POSIXBUILTINS) and not mCtx.opts.interactive()
      and not mCtx.exiting) {
    // (zsh's exit(1) there: no EXIT trap, no zshexit.)
    real_exit(mCtx.last_exit = 1);
  }
  return 1;
}

// AUTO_CD, as zsh's execcmd: a word alone (no redirections) that names no
// function, builtin or command, but a directory (autocd_dir), becomes `cd
// -- dir`.  A hashed command that can't be run is dropped from the table
// first, as zsh does.  `functions`: a function may be the command.
bool Executor::autocd(vec<str>& args, bool functions) {
  const str& w = args[0];
  if (w.empty()) return false;
  if (functions and not mCtx.disabled_functions.contains(w)
      and (mCtx.functions.contains(w) or mCtx.autoloads.contains(w)))
    return false;
  if (not mCtx.disabled_builtins.contains(w) and is_builtin(w)) return false;
  if (w.find('/') == str::npos and w != "..") {
    auto& hash = command_hash();
    if (auto it = hash.find(w); it != hash.end() and not is_executable_file(it->second))
      hash.erase(it);
    if (find_command(w)) return false;
  }
  auto dir = autocd_dir(w, mCtx, mCtx.autocd_prints);
  if (not dir) return false;
  args = {"cd", "--", s::move(*dir)};
  return true;
}

// A builtin or function after `exec` runs in the shell, which then exits
// with its status, without the EXIT trap or zshexit (zsh's fake exec:
// entersubsh(ESUB_FAKE), then realexit; an interactive shell saves its
// history first).  An `exit`, or a `return` at the top, that it ran
// ends the shell the usual way.
int Executor::exec_simple(vec<str> args,
                          vec<Assignment>  assigns,
                          vec<Redirection> redirs,
                          ExecFlags flags,
                          vec<Assignment>  typeset_args,
                          bool simple) {
  bool outer = s::exchange(mFakeExec, false);
  bool outer_child = s::exchange(mGlobChild, false);
  int rc = exec_simple_command(args, assigns, redirs, flags, typeset_args, simple);
  // The child forked to glob the command's words, when it didn't become the
  // command: an error, or an `exit` in a qualifier's code.
  if (s::exchange(mGlobChild, outer_child)) {
    if (mCtx.aborting) mCtx.returning = false;   // (the error's status)
    exit_child(rc);
  }
  if (s::exchange(mFakeExec, outer) and not mCtx.exiting
      and not (mCtx.returning and mCtx.func_depth == 0)) {
    if (::getpid() == mCtx.shell_pid and mCtx.opts.interactive() and mCtx.loop.save_history)
      mCtx.loop.save_history();
    s::fflush(nullptr);
    ::_exit(real_status(rc) & 0xff);
  }
  return rc;
}

// Whether exec's option word `w` takes the next word: -a without its
// value in the same word.
static bool exec_option_takes_word(strv w) {
  return w.back() == 'a' and w.find('a') == w.size() - 1;
}

int Executor::exec_simple_command(vec<str>&         args,
                                  vec<Assignment>&  assigns,
                                  vec<Redirection>& redirs,
                                  ExecFlags         flags,
                                  vec<Assignment>&  typeset_args,
                                  bool              simple) {
  bool typeset_cmd = s::exchange(mTypesetCmd, false);
  // The command is a job's or a pipeline stage's forked for it alone.
  bool forked_self = s::exchange(mForkedSimple, false);
  opt<int> subst_status;
  // `noglob cmd`: the words are not globbed; also after `exec` (and its
  // options) or `builtin`, as zsh's execcmd_getargs reads the precommand
  // modifiers before it globs.
  // A modifier's name taken by a function (but after `builtin`) or a
  // disabled builtin is the command's name.
  bool noglob = false;
  bool functions = true;              // a function may take a modifier's name
  s::size_t builtins = str::npos;     // where the `builtin`s before this word start
  for (s::size_t k = 0; k < args.size();) {
    if (not is_precommand(args[k], functions)) break;
    functions = args[k] != "builtin";
    s::size_t from = builtins == str::npos ? k : builtins;
    builtins = args[k] != "builtin" ? str::npos : from;
    if (args[k] == "noglob") {
      // (As zsh's, it clears what a `builtin` before it chose.)
      args.erase(args.begin() + static_cast<s::ptrdiff_t>(from),
                 args.begin() + static_cast<s::ptrdiff_t>(k + 1));
      noglob = true;
      for (auto& a : typeset_args)
        a.position -= a.position > k ? k + 1 - from : a.position > from ? a.position - from : 0;
      k = from;
    } else if (args[k] == "builtin" or args[k] == "-") {
      ++k;
    } else if (args[k] == "exec") {
      for (++k; k < args.size() and args[k].size() > 1 and args[k][0] == '-'; ++k) {
        if (args[k] == "--") { ++k; break; }
        // -a takes the next word unless its value is in the same one.
        if (exec_option_takes_word(args[k])) ++k;
      }
      if (mCtx.opts.get(OPT_POSIXBUILTINS)) break;   // (as parse_precommands)
    } else {
      break;
    }
  }
  bool globbing = mCtx.opts.get(OPT_GLOB);
  if (noglob) mCtx.opts.unset(OPT_GLOB);
  // The process substitutions' fds and files last as long as the command:
  // as the last stage of a pipeline, a forked one's `=(…)` files wait
  // until exec_pline has waited for it.
  ProcSubstResources psubst;
  struct PSubstGuard {
    ~PSubstGuard() {
      exec->mPsubst = outer;
      PipeLast* last = exec->mPipeLast;
      if (pipe_last and last and last->pid > 0) {
        last->tmp_files.insert(last->tmp_files.end(), res->tmp_files.begin(),
                               res->tmp_files.end());
        res->tmp_files.clear();
      }
      exec->procsubst_release(*res);
    }

    Executor* exec;
    ProcSubstResources* res;
    ProcSubstResources* outer;
    bool pipe_last;
  } psubst_guard{this, &psubst, s::exchange(mPsubst, &psubst), (flags & EF_PIPELAST) != 0};
  // typeset's assignments go back between the words they were among.
  vec<s::size_t> counts;
  bool fatal = true;
  auto substs_before = mProcSubsts;
  bool had_words = not args.empty();
  CommandInfo info;
  info.flags = flags;
  info.globbing = globbing;
  bool expanded = expand_command(args, redirs, subst_status, fatal,
                                 typeset_args.empty() ? nullptr : &counts,
                                 had_words or assigns.empty(), noglob, not assigns.empty(),
                                 &info, typeset_cmd);
  flags = info.flags;
  if (info.child > 0) return wait_command(info.child);
  for (auto& a : typeset_args) {
    s::size_t n = 0;
    for (s::size_t k = 0; k < a.position and k < counts.size(); ++k) n += counts[k];
    a.position = n;
  }
  if (noglob) mCtx.opts.assign(OPT_GLOB, globbing);
  // A failed expansion (`${x?msg}`, NO_UNSET, `$((1/0))`) ends the command
  // line, as zsh's errflag does: a non-interactive shell exits.
  if (not expanded) {
    if (fatal) mCtx.aborting = mCtx.abort_line = true;
    // An error in a word keeps a status that isn't 0, a command
    // substitution's before it too (zsh's `if (!lastval) lastval = 1`:
    // zerr doesn't set it); else, as for globbing, 1.  (The status a
    // forked pipeline stage exits with.)
    // (Without the name of its command, `command zz*` is 0 all the same.)
    if (info.no_name) return mCtx.last_exit = 0;
    int st = s::exchange(mWordsFailed, false) ? subst_status.value_or(mCtx.last_exit) : 1;
    return mCtx.last_exit = st ? st : 1;
  }
  // What a trap did during an expansion (`$(kill -USR1 $$)`), checked after
  // the words and again after the assignments in front of a builtin or
  // function (expanded later).  A `return`: at the top the command doesn't
  // run; in a function or a sourced file it runs, and the function (or
  // file) returns its status, as zsh's retflag.  An `exit` (or a top-level
  // `return`, which is one): the command doesn't run.  One that ended the
  // line (a TRAPxxx that failed): the command doesn't run, as zsh's errflag.
  auto trap_stops = [&]() -> opt<int> {
    if (mCtx.returning and s::exchange(mTrapReturned, false)) {
      if (not in_function_or_file()) return mCtx.last_exit;
      mReturnAfterCommand = true;
    }
    if (mCtx.exiting and mCtx.exit_now) return mCtx.exit_val;
    if (mCtx.aborting) {
      if (mCtx.trap_status) mCtx.last_exit = 1;
      // A failed autoload in a word: zsh's execcmd_exec makes a 0 status 1.
      if (mCtx.lookup_failing() and mCtx.last_exit == 0) mCtx.last_exit = 1;
      return mCtx.last_exit;
    }
    return s::nullopt;
  };
  if (auto stop = trap_stops()) return *stop;
  // The prefix scope of a builtin or function, popped when the command is
  // done.
  struct ScopeGuard {
    ParamTable* params = nullptr;
    ~ScopeGuard() { if (params) params->pop_scope(); }
  } prefix_scope;
  // typeset's `name=value` arguments: a scalar is passed as `name=value`; an
  // array is passed as `name`, and given its elements once the builtin has
  // declared it.  As in zsh they are expanded once the command's
  // redirections are applied and the assignments in front of it are made
  // (`x=1 typeset y=$x`): see finish_typeset below.
  vec<Assignment> typeset_arrays;
  vec<s::size_t>  typeset_array_tail;   // their words, counted from the end
  // Where each is among the arguments, and how xtrace shows it.
  vec<s::pair<s::size_t, str>> typeset_traced;
  int typeset_failed = 1;   // the status when they fail
  auto expand_typeset_args = [&] {
    Expander ex{*this, mCtx};
    s::size_t placed = 0;
    for (auto& a : typeset_args) {
      // An empty subscript stays for the builtin to refuse (after its
      // readonly and local checks).
      bool no_sub = a.name.ends_with("[]") and a.name.find('[') == a.name.size() - 2;
      if (no_sub) a.name.resize(a.name.size() - 2);
      auto r = expand_assignment(ex, a, false, true);
      if (no_sub) a.name += "[]";
      if (not r) {
        zwarn(r.error());
        // As any expansion error, this ends the command line, the status
        // left as it is, even 0 (zsh expands them past execcmd_exec's
        // `if (!lastval) lastval = 1`, see mWordsFailed).
        mCtx.aborting = true;
        typeset_failed = ex.subst_status().value_or(mCtx.last_exit);
        if (a.name.starts_with('[')) typeset_failed = 1;   // (no name)
        return false;
      }
      // A TRAPxxx that failed in a `$( … )`: typeset doesn't run, with
      // status 0, as zsh's.
      if (mCtx.aborting and mCtx.trap_status) {
        typeset_failed = mCtx.last_exit = 0;
        return false;
      }
      // Earlier ones were put in before it.
      auto at = args.begin()
              + static_cast<s::ptrdiff_t>(s::min(a.position + placed++, args.size()));
      if (mCtx.opts.xtrace())
        typeset_traced.emplace_back(static_cast<s::size_t>(at - args.begin()), trace_assign(a));
      if (a.array) {
        // A special scalar can't take an array: a new local of the name
        // would change its type (zsh's typeset_single).
        // (Not a new local -h makes plain: `local -h -a SECONDS=(1 2)`.)
        auto plain_local = [&] {
          if (mCtx.func_depth == 0 or args.empty() or mCtx.params.lookup_local(a.name))
            return false;
          bool hide = false;
          for (s::size_t i = 1; i < args.size(); ++i) {
            const str& o = args[i];
            if (o.size() < 2 or (o[0] != '-' and o[0] != '+') or o == "--") break;
            if (o[0] == '-' and o.find('g') != str::npos) return false;
            if (o.find('h') != str::npos) hide = o[0] == '-';
          }
          return hide;
        };
        if (auto p = mCtx.params.lookup(a.name);
            p and p->get().scalar_special() and not a.append and not plain_local()) {
          // (Not over a private one: zsh's makeprivate made it special.)
          bool local = mCtx.func_depth > 0 and not args.empty()
                   and not (p->get().flags & PM_PRIVATE)
                   and (args[0] == "local" or not mCtx.params.lookup_local(a.name));
          zwarnnamf(args.empty() ? strv("typeset") : strv(args[0]), "%s: %s",
                    a.name.c_str(), local ? "can't change type of a special parameter"
                    : "can't assign array value to non-array special");
          mCtx.aborting = true;
          return false;
        }
        // `typeset a+=(…)` is refused by typeset (`a+` is no name), as in
        // zsh; `typeset a[2,3]=(…)` is a slice.
        str name = a.subscript ? a.name + "[" + *a.subscript + "]" : a.name;
        at = args.insert(at, a.append ? name + "+" : name);
        typeset_array_tail.push_back(static_cast<s::size_t>(at - args.begin()));
        typeset_arrays.push_back(s::move(a));
      } else {
        // An element keeps its (expanded) subscript: typeset decides.
        str name = a.subscript ? a.name + "[" + *a.subscript + "]" : a.name;
        args.insert(at, name + (a.append ? "+=" : "=") + a.value);
      }
    }
    for (auto& k : typeset_array_tail) k = args.size() - k;
    return true;
  };

  Precommands pc = parse_precommands(args, noglob, info.options_to);
  args.erase(args.begin(), args.begin() + static_cast<s::ptrdiff_t>(pc.first));
  if (not pc.error.empty()) {
    zwarn(pc.error);
    mCtx.aborting = true;
    return pc.error_fatal ? exec_failed(not pc.via_command) : 1;
  }
  using Only = Precommands::Only;
  Only  only        = pc.only;
  // The builtin was named among the words as written, not where an earlier
  // word gave nothing or kept a token, nor by redirections alone ($NULLCMD,
  // `:`): only then are its errors a special builtin's (zsh's
  // execcmd_exec takes cflags from the first look at the words only).
  bool  named       = not args.empty() and pc.first < info.options_to;
  bool  prefixed    = pc.prefixed;
  bool  bare_prefix = pc.bare_prefix;
  bool  replace     = pc.replace;
  bool  clear_env   = pc.clear_env;
  bool  command_p   = pc.command_p;
  bool  via_command = pc.via_command;
  ProgramName name = s::move(pc.name);
  // A command of nothing but redirections runs $NULLCMD (cat) with them,
  // or $READNULLCMD (more) for a lone `<file`; under SH_NULLCMD it is `:`.
  // With CSH_NULLCMD, an empty $NULLCMD or after a precommand modifier it
  // is an error, which ends the command line, as in zsh.
  // (Its words made it $_: expand_command.)
  if (args.empty() and replace and not redirs.empty()) mCtx.underscore.clear();
  // (fork_kind decided it, with the same null_command, before the
  // redirections were expanded: they weren't.)
  if (info.kind == ForkKind::NoCommand) {
    zwarnf("redirection with no command");
    mCtx.aborting = true;
    return 1;
  }
  if (info.kind == ForkKind::NoBuiltin) {   // its redirections weren't expanded
    zwarnf("no such builtin: %s", args[0].c_str());
    return 1;
  }
  if (args.empty() and not redirs.empty() and assigns.empty() and not replace) {
    auto cmd = null_command(redirs, prefixed);
    if (not cmd) {   // (fork_kind said so already; kept for safety)
      zwarnf("redirection with no command");
      mCtx.aborting = true;
      return 1;
    }
    args.push_back(s::move(*cmd));
    mCtx.underscore = args.back();
  }
  if (bare_prefix) return 0;
  // (What AUTO_CD found the directory through goes to the cd it runs and
  // no further.)
  struct ClearAutocd {
    ~ClearAutocd() { if (on) ctx.autocd_prints = false; }
    ExecContext& ctx;
    bool         on = false;
  } clear_autocd{mCtx};
  if (args.size() == 1 and redirs.empty() and only != Only::Builtin
      and mCtx.opts.get(OPT_AUTOCD) and mCtx.opts.get(OPT_SHINSTDIN)
      and autocd(args, only == Only::Any and not via_command and not typeset_cmd)) {
    // zsh's execcmd takes the builtin itself, not a function; a disabled
    // one leaves the command to be looked for.
    only = mCtx.disabled_builtins.contains("cd") ? Only::External : Only::Builtin;
    clear_autocd.on = true;
  }

  // xtrace shows the words without the precommand modifiers, just before
  // the command runs: once its redirections are made (when one fails there
  // is none) and the assignments in front, whose values it shows.
  bool tracing = mCtx.opts.xtrace();
  str  traced;
  if (tracing and not args.empty()) {
    // (zsh's execbuiltin writes the builtin's own name as it is.)
    traced = args[0] == "[" and not mCtx.disabled_builtins.contains("[") ? args[0]
                                                                        : shell_quote(args[0]);
    for (s::size_t i = 1; i < args.size(); ++i) traced += ' ' + shell_quote(args[i]);
  }
  // A command's child traces it.
  const str* child_trace = tracing ? &traced : nullptr;
  // Expands typeset's arguments and adds them to the trace, which (without
  // assignments in front) is printed here, to `fd`; not to -1, when the
  // child prints it.
  auto finish_typeset = [&](int fd) {
    if (typeset_args.empty()) return true;
    if (not expand_typeset_args()) return false;
    if (not tracing) return true;
    // The arguments in their order.  Those after the first assignment are
    // assignments too, for zsh, if only of a name.
    traced.clear();
    auto shown = typeset_traced.begin();
    for (s::size_t i = 0; i < args.size(); ++i) {
      if (i > 0) traced += ' ';
      strv w = args[i];
      if (shown != typeset_traced.end() and shown->first == i) {
        traced += (shown++)->second;
      } else if (auto eq = w.find('='); shown != typeset_traced.begin() and eq != strv::npos) {
        traced += shell_quote(w.substr(0, eq)) + '=' + shell_quote(w.substr(eq + 1));
      } else {
        traced += shell_quote(w);
      }
    }
    if (assigns.empty() and fd >= 0) trace_text(traced, fd);
    return true;
  };
  opt<ShellError> missing;   // `exec`'s command isn't in the default path
  // `command -p`: the name is looked up in the system's default $PATH, but
  // under POSIX_BUILTINS a builtin runs as after `command` (zsh's
  // use_defpath is only for execute()).
  if (command_p and not args.empty() and args[0].find('/') == str::npos
      and (only == Only::External or replace or mCtx.disabled_builtins.contains(args[0])
           or not is_builtin(args[0]))) {
    auto path = find_default_command(args[0]);
    if (mCtx.opts.get(OPT_RESTRICTED))
      path = s::unexpected(ShellError{ErrorKind::ExecError, args[0] + ": restricted"});
    if (not path and not replace) {
      // Not even a builtin: the child says so, after the redirections,
      // or runs command_not_found_handler (zsh's execute()).
      if (not finish_typeset(child_trace ? -1 : STDERR_FILENO)) return typeset_failed;
      return run_external(args, assigns, redirs, flags, child_trace, &path, &name);
    }
    // (`exec command -p name`: exec_replace says so, and leaves the shell.)
    if (path) args[0] = *path;
    else      missing = s::move(path.error());
  }

  // With no command word (`exec` alone, or assignments) the redirections
  // apply to the current shell and the assignments update shell
  // parameters.  Both happen in-process: the redirections first, so a
  // failed one assigns nothing, as in zsh.
  if (args.empty()) {
    SavedFds saved;
    if (not redirs.empty()) {
      s::fflush(nullptr);
      if (not apply_redirects(redirs, saved, flags))
        return exec_failed(replace and not via_command);
    }
    TraceTo trace_to;
    if (tracing and not redirs.empty()) trace_to.open(trace_fd(saved));
    // In front of `exec` with redirections they last only for it, as zsh
    // has them (but under POSIX_BUILTINS); alone, or with just
    // redirections, they stay.
    bool temporary = replace and not redirs.empty() and not assigns.empty()
                 and not mCtx.opts.get(OPT_POSIXBUILTINS);
    if (temporary) mCtx.params.push_scope(/*prefix=*/true);
    opt<int> assign_status;
    auto assigned = apply_assigns(assigns, temporary ? AssignTo::Prefix : AssignTo::Shell,
                                  assign_status, tracing);
    int rc = assigned.rc;
    if (temporary) mCtx.params.pop_scope();
    // Assignments alone clear $_ (also `_=x`) when run by zsh's execsimple
    // (a simple sublist) or with redirections (execcmd_exec); otherwise
    // execcmd_exec returns before setunderscore and leaves it.
    if (not had_words and (not redirs.empty() or simple)) mCtx.underscore.clear();
    if (assign_status) subst_status = assign_status;
    // A TRAPxxx that failed in `x=$( … )`: 1, or 2 for SIGINT and SIGQUIT,
    // as execsimple's `lv = errflag ? errflag : cmdoutval` (execcmd_exec's is
    // 1 for both).
    if (mCtx.aborting and mCtx.trap_status)
      subst_status = mCtx.last_exit = mCtx.trap_failed or not simple ? 1 : 2;
    // The line's end: not for `exec` with redirections, nor when `${x?}`
    // leaves the shell there and then.
    if (tracing and not (replace and not redirs.empty())
        and not (mCtx.hard_error and not mCtx.opts.interactive()))
      write_trace({}, trace_fd(saved));
    trace_to.close();
    flush_xtrace_pending();
    if (replace) saved.commit();
    s::fflush(nullptr);
    // A failed expansion or a readonly name ends the command line (not a
    // failure zsh only warns of).  After `${x?}` the status is zsh's
    // errflag, ERRFLAG_ERROR|ERRFLAG_HARD, but with an array among them
    // (zsh's execcmd_exec, not execsimple) 1.
    if (rc != 0 and not assigned.warned) {
      mCtx.aborting = true;
      bool any_array = s::any_of(assigns.begin(), assigns.end(),
                                 [](const Assignment& a) { return a.array; });
      if (mCtx.hard_error and not any_array) rc = 5;
    }
    // (After failures zsh only warns of, the status is in subst_status.)
    if (assigned.warned) rc = 0;
    // An error that ended the line while the values were expanded (zsh's
    // `lastval = errflag ? errflag : cmdoutval`: an autoloaded parameter
    // its module didn't define) is 1, before `x=$(cmd)`'s status.
    if (rc == 0 and mCtx.lookup_failing()) rc = 1;
    // `x=$(cmd)` has cmd's status.
    if (rc == 0 and subst_status) rc = *subst_status;
    return rc;
  }

  // `exec` of a builtin or a function (not under POSIX_BUILTINS, where
  // exec runs only external commands): run in the shell, which exits
  // after (exec_simple) once it has been called; a failed redirection
  // leaves the shell going on, as zsh's execerr.
  bool fake_exec = false;
  // Under RESTRICTED nothing replaces the shell, before any redirection
  // (zsh's execcmd_exec, a zerr).
  if (replace and mCtx.opts.get(OPT_RESTRICTED)) {
    zwarnnam("exec", args[0] + ": restricted");
    mCtx.aborting = true;
    return mCtx.last_exit = 1;
  }
  if (replace and not mCtx.opts.get(OPT_POSIXBUILTINS) and only != Only::External) {
    bool builtin = is_builtin(args[0]) and not mCtx.disabled_builtins.contains(args[0]);
    bool function = only == Only::Any and not via_command
        and not mCtx.disabled_functions.contains(args[0])
        and (mCtx.functions.contains(args[0]) or mCtx.autoloads.contains(args[0]));
    if (builtin or function) {
      replace   = false;
      fake_exec = true;
    }
  }
  if (replace) {
    s::fflush(nullptr);
    SavedFds saved;
    if (not redirs.empty() and not apply_redirects(redirs, saved, flags))
      return exec_failed(not via_command);
    if (not finish_typeset(child_trace ? -1 : trace_fd(saved))) return typeset_failed;
    int rc = exec_replace(args, s::move(assigns), name, clear_env, child_trace,
                          trace_fd(saved), missing ? &*missing : nullptr);
    saved.commit();
    return rc;
  }
  if (only == Only::External) {
    if (not finish_typeset(child_trace ? -1 : STDERR_FILENO)) return typeset_failed;
    return run_external(args, assigns, redirs, flags, child_trace, nullptr, &name);
  }

  // Loading a function may run code or fail: its call is traced before.
  auto traced_load = [&] {
    if (not tracing or not assigns.empty() or not typeset_args.empty()) return;
    trace_text(traced);
    tracing = false;
  };
  // Functions come before builtins; an autoloaded one is loaded on its
  // first call.  Aliases were expanded by the parser.  After `command`
  // (POSIX_BUILTINS) functions aren't looked for, nor for a reserved
  // word typeset, which runs its builtin even when that is disabled
  // (zsh's WC_TYPESET).
  ProgRef fn_body;
  if (only == Only::Any and not via_command and not typeset_cmd
      and not mCtx.disabled_functions.contains(args[0])) {
    auto fn = mCtx.functions.find(args[0]);
    if (fn == mCtx.functions.end() and mCtx.autoloads.contains(args[0])) {
      if (mCtx.autoloads[args[0]].failed) {
        // Its `autoload +X` failed: a function with an empty body (zsh's
        // dummy_eprog), never stored, called as any other.
        static const ProgRef empty = s::make_shared<CompiledProgram>();
        fn_body = empty;
      } else if (traced_load(); not load_autoload_as_call(args[0])) {
        // After `exec` the shell leaves with that status (zsh's realexit).
        if (fake_exec) mFakeExec = true;
        return 1;
      } else {
        fn = mCtx.functions.find(args[0]);
      }
    }
    if (fn != mCtx.functions.end()) fn_body = fn->second;
  }
  bool disabled = mCtx.disabled_builtins.contains(args[0]) and not typeset_cmd;
  auto def = not fn_body and not disabled ? Builtins.find(args[0]) : s::nullopt;
  // A loaded module may have contributed the builtin; fall through to that
  // before trying an external command.
  const BuiltinDef* mod_def = nullptr;
  if (not def and not fn_body and not disabled) {
    // An autoloaded builtin: its module comes in now (zsh's resolvebuiltin).
    bool marked = false;
    mod_def = mCtx.modules.resolve_builtin(args[0], &marked);
    if (not mod_def and marked) return 1;
    // An error booting the module (zsh/zle's read-only
    // $zle_bracketed_paste): the builtin doesn't run, status 1.
    if (marked and mCtx.aborting) return 1;
  }
  const BuiltinDef* defp = def ? &def->get() : mod_def;
  if (only == Only::Builtin and not defp) {
    zwarnf("no such builtin: %s", args[0].c_str());
    return 1;
  }
  if (not fn_body and not defp) {
    if (not finish_typeset(child_trace ? -1 : STDERR_FILENO)) return typeset_failed;
    return run_external(args, assigns, redirs, flags, child_trace, nullptr, &name);
  }

  auto posix_fatal = [&] {
    (void)exec_failed(named and not fn_body and defp and posix_special(*defp)
                      and not via_command);
  };
  // What a line that ran this command had traced so far goes first (zsh's
  // execcmd_exec flushes xtrerr).
  flush_xtrace_pending();
  SavedFds saved;
  // In a forked child the command ends (EF_NOFORK): nothing to put back,
  // as zsh's forked child saves nothing.
  saved.permanent = flags & EF_NOFORK;
  // What the assignments, typeset's arguments and a builtin itself run (`.`,
  // eval) traces where the command is traced, even after an `exec 2>file`
  // (zsh's execcmd_exec dups stderr to xtrerr before the redirections).
  TraceTo trace_to;
  if (tracing and saved.permanent and not redirs.empty()) trace_to.open(trace_fd(saved));
  if (not redirs.empty()) {
    // Push pending buffered output through the ORIGINAL fds before we
    // rewire them; otherwise the output lands in the wrong place after
    // SavedFds restores (bug: stdio buffers survive dup2).
    s::fflush(nullptr);
    if (not apply_redirects(redirs, saved, flags)) {
      posix_fatal();
      return 1;
    }
  }
  // Assignments in front of a function are exported to what it runs.  zsh
  // keeps those in front of a special builtin (or a typeset variant) or a
  // function (exported) only under POSIX_BUILTINS, without `command`;
  // otherwise they last while the command runs.  Without any, no scope is
  // pushed, so `local` declares in the caller's scope.
  bool is_fn  = fn_body != nullptr;
  bool global = not via_command and (is_fn or posix_special(*defp))
            and mCtx.opts.get(OPT_POSIXBUILTINS);
  if (not assigns.empty() and not global) {
    mCtx.params.push_scope(/*prefix=*/true);
    prefix_scope.params = &mCtx.params;
  }
  int rc = 0;
  if (tracing and (not is_fn or not assigns.empty())) trace_to.open(trace_fd(saved));
  if (not assigns.empty()) {
    opt<int> assign_status;
    auto assigned = apply_assigns(assigns,
        is_fn ? AssignTo::Exported : global ? AssignTo::Shell : AssignTo::Prefix,
        assign_status, tracing);
    // (A failure zsh only warns of: the command runs.)
    rc = assigned.warned ? 0 : assigned.rc;
    // A failed autoload in them: the builtin or function doesn't run, 1.
    if (rc == 0 and mCtx.lookup_failing()) rc = 1;
    // A readonly name in front of a builtin or function ends the command
    // line, as zsh's errflag does.
    if (rc != 0) {
      mCtx.aborting = true;
      // A subshell `${x?}` ends there and then (zsh's _exit) says nothing.
      if (mCtx.hard_error and mCtx.zsh_subshell > 0) xtrace_pending().clear();
      // (In front of a special builtin under POSIX_BUILTINS, fatal: zsh's
      // execcmd_exec at `done`.)
      posix_fatal();
      return rc;
    }
    if (auto stop = trap_stops()) return *stop;
    if (not finish_typeset(trace_fd(saved))) {
      if (not saved.permanent) posix_fatal();
      return typeset_failed;
    }
    // As zsh: PS4 and the assignments, then PS4 again before the words.
    if (tracing)
      trace_text(traced, trace_fd(saved));
  } else if (typeset_args.empty()) {
    if (tracing) trace_text(traced, trace_fd(saved));
  } else if (not finish_typeset(trace_fd(saved))) {
    // (Not in a forked child, whose status is as before.)
    if (not saved.permanent) posix_fatal();
    return typeset_failed;
  }
  // A trap's `return` while typeset's assignments were expanded: in a
  // function the builtin's status is the function's (zsh's retflag).
  if (take_trap_return()) mReturnAfterCommand = true;
  if (rc == 0) {
    if (is_fn and s::exchange(mReturnAfterCommand, false)) {
      // A trap's `return` came during its words: as zsh's doshfunc clears
      // retflag, the function doesn't run and the caller goes on, with the
      // substitution's status; the loops around it end.
      mCtx.returning = false;
      end_loops(mCtx.loop_depth);
      rc = mCtx.last_exit;
    } else if (is_fn) {
      ProgRef body = fn_body;  // the function may redefine itself
      if (fake_exec) mFakeExec = true;
      // Its body traces to its fd 2, and so does what follows it in a
      // builtin that traced elsewhere (zsh's execshfunc sets xtrerr).
      trace_to.close();
      xtrace_fd() = -1;
      free_command_slot();
      rc = call_function(body, args, nullptr, nullptr, &saved);
    } else {
      mTrapReturned = false;
      mTrapAbort.reset();
      mCtx.signal_in_builtin = false;
      bool was_aborting = mCtx.aborting;
      // A module's builtin may unload its own module (`zmodload -u` from a
      // `zstyle -e` value): a copy keeps its state until it returns.
      auto failures = mCtx.params.lookup_failures;
      if (fake_exec) mFakeExec = true;
      vec<ExecContext::TypesetArray> arrays;
      for (s::size_t k = 0; k < typeset_arrays.size(); ++k)
        arrays.push_back({&typeset_arrays[k], typeset_array_tail[k]});
      auto outer_arrays = s::exchange(mCtx.typeset_arrays, s::move(arrays));
      rc = mod_def ? BuiltinFn(defp->fn)(args, mCtx) : defp->fn(args, mCtx);
      mCtx.typeset_arrays = s::move(outer_arrays);
      // Output that couldn't be written to stdout (print's to a closed
      // one, or what stdio holds): as zsh's execcmd_exec, warned after
      // each builtin not given its own fd 1 (a builtin forked as a job or
      // a pipeline stage has none: zsh saves no fds there), until fd 1
      // can be written again; its status is kept.
      bool own_fd1 = not forked_self
                 and s::any_of(saved.entries.begin(), saved.entries.end(),
                               [](const SavedFds::Entry& x) { return x.dst == STDOUT_FILENO; });
      if (own_fd1) {
        mCtx.stdout_error = {};
      } else {
        if (int e = flush_stdout()) mCtx.note_stdout_error(e);
        if (not mCtx.stdout_still_failing()) mCtx.stdout_error = {};
        if (mCtx.stdout_error.err)
          zwarnf("write error: %s", errno_text(mCtx.stdout_error.err).c_str());
      }
      // A failed autoload of a parameter it set (`read exnosuch`): the
      // assignment failed, so the builtin did (zsh's setsparam returns NULL).
      if (rc == 0 and mCtx.params.lookup_failures != failures and mCtx.lookup_failing()) rc = 1;
      // The trap ran inside the builtin: one `read` handled, a signal that
      // cut `wait` short, or one `kill` sent the shell itself.
      bool own    = s::exchange(mCtx.signal_in_builtin, false);
      bool inside = own or mTrapAbort.has_value();
      // A signal the builtin brought on (`kill -USR1 $$`) is handled before
      // its status replaces $?, as in zsh.  (One the builtin handled itself,
      // as `read` does, has its trap's effects applied here too.)
      // (As a pipeline's last stage it leaves the end of another stage to the
      // wait for the pipeline, where that runs no CHLD trap: zsh has SIGCHLD
      // blocked till then, or till the first command of another signal's
      // trap is done: mChildIntoTrap.)
      bool last = (flags & EF_PIPELAST) != 0;
      if (last ? mCtx.signals.pending_besides(SIGCHLD) : mCtx.signals.has_pending()) {
        bool chld = last and mCtx.signals.pending(SIGCHLD);
        if (chld) mCtx.signals.clear_pending(SIGCHLD);
        bool was_chld = s::exchange(mChildIntoTrap, chld);
        bool was_self = s::exchange(mSelfSignal, own);
        handle_signals();
        mSelfSignal = was_self;
        // (No trap ran.)
        if (s::exchange(mChildIntoTrap, was_chld) and chld) mCtx.signals.note(SIGCHLD);
      }
      // zsh waits for a builtin's process substitutions, which is where its
      // signal queue runs (drop_trap_signals).
      if (mProcSubsts != substs_before) drop_trap_signals();
      // A trap's `return` makes the function return with the builtin's
      // status; a TRAPINT that returned non-zero gives its status, as
      // zsh's dotrapargs (other signals keep the builtin's; a script
      // makes a 0 of it 1, see exec_string).
      // (At an interactive shell's top the line ends with it too.)
      bool top_line = mCtx.opts.interactive() and mStringDepth == 1;
      if (mTrapReturned and (in_function_or_file() or top_line))
        mCtx.return_val = rc;
      if (mTrapAbort) {
        // As zsh: when the trap ran inside the builtin, the builtin's status
        // comes after the trap's (`kill -USR1 $$` 0, `read` 1, `wait`
        // 128 + the signal); a signal that just arrived meanwhile leaves the
        // trap's, and so do SIGINT and SIGQUIT.
        if (not inside or mTrapAbort->first == SIGINT or mTrapAbort->first == SIGQUIT)
          rc = mTrapAbort->second;
        mCtx.last_exit = rc;
      } else if (inside and mCtx.aborting and not was_aborting and not line_error()) {
        // A trap the builtin brought on that ended the line otherwise (an
        // interrupt, not its error in a try list), or the shell's own SIGINT:
        // that status stays.
        rc = mCtx.last_exit;
        // `kill -INT $$`: no ^C was echoed, so no newline is owed.
        if (own) mCtx.intr_echoed = false;
      }
      bool erred = mCtx.aborting and not was_aborting and not mCtx.interrupt;
      // (A forked child leaves with the builtin's status, 127 for `.` of no
      // file: zsh's _realexit comes before `done`.)
      if (erred and not forked_self) posix_fatal();
      // After `command` (POSIX_BUILTINS) the builtin's error doesn't end
      // the line (zsh's execcmd_exec clears ERRFLAG_ERROR), a hard one
      // (`${x?}`) aside.
      if (via_command and erred and not mCtx.hard_error) mCtx.aborting = mCtx.abort_line = false;
      mTrapReturned = false;
      mTrapAbort.reset();
    }
  }
  s::fflush(nullptr);
  // (While its redirections last, as zsh's execcmd_exec.)
  if (rc != 0 and not mCtx.exiting) print_exit_value(rc, false);
  return rc;
}

void Executor::print_exit_value(int rc, bool subshell_too) {
  if (not mCtx.opts.get(OPT_PRINTEXITVALUE) or not mCtx.opts.get(OPT_SHINSTDIN)) return;
  if (mCtx.zsh_subshell != 0 and not subshell_too) return;
  s::fprintf(stderr, "%s: exit %d\n", shell_name().c_str(), rc);
  s::fflush(stderr);
}

// $LINENO for the command at es.pc: its line in the script, -c string,
// sourced file or eval text, or in a function counted from the line the
// definition starts on (line 0), as zsh's par_funcdef numbers the body.
static opt<s::uint32_t> line_at(const ExecState& es) noexcept {
  const auto& lines = es.prog->line_map;
  if (es.pc >= lines.size()) return s::nullopt;
  s::uint32_t l = lines[es.pc];
  if (l == 0) return s::nullopt;   // a command with no line (see above)
  if (es.prog->line_base == 0) return l;
  return l >= es.prog->line_base ? l - es.prog->line_base : 0;
}

// Whether the pipeline at `pc` (a WC_PIPE) is a single simple command
// whose first word begins with `%`: a job named as a command.
static bool job_word_first(const CompiledProgram& prog, s::size_t pc) {
  if (wc_pipe_count(prog.prog[pc]) != 1) return false;
  s::size_t i = pc + 1;
  for (; i < prog.prog.size(); ) {
    WordCode op = wc_code(prog.prog[i]);
    if (op == WC_ASSIGN)     i += 3;
    else if (op == WC_REDIR) i += 2;
    else break;
  }
  if (i + 1 >= prog.prog.size()) return false;
  WordCode head = prog.prog[i];
  if ((wc_code(head) != WC_SIMPLE and wc_code(head) != WC_TYPESET) or wc_data(head) == 0
      or wc_code(prog.prog[i + 1]) == WC_ASSIGN)
    return false;
  return prog.strs[wc_data(prog.prog[i + 1])].starts_with('%');
}

// Whether the command at I is just an assignment (or several).
static bool is_assignment(const CompiledProgram& prog, s::size_t i) noexcept {
  if (i >= prog.prog.size() or wc_code(prog.prog[i]) != WC_ASSIGN) return false;
  while (i < prog.prog.size() and wc_code(prog.prog[i]) == WC_ASSIGN) i += 3;
  return i < prog.prog.size() and wc_code(prog.prog[i]) == WC_SIMPLE
     and wc_data(prog.prog[i]) == 0;
}

int Executor::exec_list(ExecState& es, ExecFlags flags) {
  // $LINENO is put back once the list is done, as zsh's execlist does;
  // not after an `exit` that leaves at once (zsh exits from inside it, so
  // the EXIT trap sees the line of the `exit`).
  struct KeepLineno {
    ExecContext& ctx;
    s::uint32_t  lineno;
    ~KeepLineno() {
      if (not (ctx.exiting and ctx.exit_now)) ctx.lineno = lineno;
    }
  } keep_lineno{mCtx, mCtx.lineno};
  // With a `return` or `break` under way (see exec_left_chain) nothing runs,
  // and $? stays, but for an empty list.
  if ((mCtx.returning or mCtx.break_level > 0) and not es.at_end()
      and wc_code(es.peek()) == WC_LIST)
    return mCtx.last_exit;
  int rc = 0;
  while (not es.at_end()) {
    WordCode w = es.fetch();
    if (wc_code(w) != WC_LIST) break;  // WC_END
    s::size_t end = es.pc + wc_list_skip(w);
    mThisNoErrexit = false;
    // DEBUG runs before each command, with its text in $ZSH_DEBUG_CMD,
    // or after it under NO_DEBUG_BEFORE_CMD, as in zsh; $LINENO is the
    // command's line by then (execlist's lnp1).
    if (mTrapDepth == 0 and mCtx.opts.get(OPT_DEBUGBEFORECMD)
        and mCtx.signals.traps().trapped(SIGDEBUG)) {
      ExecState first{es.prog, es.pc};
      while (not first.at_end() and (wc_code(first.peek()) == WC_SUBLIST
                                     or wc_code(first.peek()) == WC_PIPE))
        ++first.pc;
      if (mEvalTrapFuncDepth != mCtx.func_depth)
        if (auto line = line_at(first)) mCtx.lineno = *line;
      (void)mCtx.params.set_scalar("ZSH_DEBUG_CMD", list_text(*es.prog, es.pc));
      bool skip = run_debug_trap();
      (void)mCtx.params.unset("ZSH_DEBUG_CMD");
      // A trap that set ERR_EXIT skips the command, as zsh's donedebug.
      if (skip and not interrupted()) {
        es.pc = end;
        continue;
      }
    }
    if (interrupted()) return mCtx.exiting ? mCtx.exit_val : rc;
    if (wc_list_flags(w) & WC_LIST_ASYNC) {
      bool        jc   = job_control();
      // `&|` / `&!`: in the background, but not a job of the shell's.
      bool        disown = wc_list_flags(w) & WC_LIST_DISOWN;
      // A lone pipeline (no && || !) is exec'd by the child itself, so the
      // job's pid is the command's own.
      WordCode    sl   = es.peek();
      bool        lone = (wc_sublist_flags(sl) & (WC_SUBLIST_TYPE | WC_SUBLIST_NOT
                                                  | WC_SUBLIST_TIMED | WC_SUBLIST_TIMED_NOT))
                         == WC_SUBLIST_END;
      // A && / || chain runs in the shell, only its last pipeline in the
      // background (zsh's execlist gives just that one Z_ASYNC): `cd /tmp
      // && cmd &` changes the shell's directory.  So does `coproc cmd &`
      // (whose coprocess is the shell's; `&|` doesn't disown it, as zsh's
      // coproc doesn't heed it); `time coproc cmd &` is a timed job forked
      // whole, as zsh's WC_TIMED command.  `! cmd &` drops the `!`.
      WordCode slf = wc_sublist_flags(sl);
      bool chain  = (slf & WC_SUBLIST_TYPE) != WC_SUBLIST_END;
      bool coproc = (slf & WC_SUBLIST_COPROC) and not (slf & WC_SUBLIST_TIMED);
      bool negated = (slf & WC_SUBLIST_NOT) and not (slf & WC_SUBLIST_COPROC);
      // `%1 &` is `bg %1` and `%1 &|` `disown %1`, with AUTO_CONTINUE
      // on for it, run here (zsh's execcmd_exec); $? is 0 after it.
      if (lone and job_word_first(*es.prog, es.pc + 1)) {
        mJobVerb = disown ? "disown" : "bg";
        bool autocont = mCtx.opts.get(OPT_AUTOCONTINUE);
        if (disown) mCtx.opts.assign(OPT_AUTOCONTINUE, true);
        (void)exec_sublist(es, static_cast<ExecFlags>(flags & ~EF_EXITING));
        mCtx.opts.assign(OPT_AUTOCONTINUE, autocont);
        if (not disown) mCtx.jobs.spawned_nothing();
        rc = mCtx.last_exit = 0;   // as for any job put in the background
        es.pc = end;
        if (mCtx.exiting) return mCtx.exit_val;
        continue;
      }
      if (chain or coproc or negated) {
        rc = mCtx.last_exit = exec_sublist(es, static_cast<ExecFlags>(
                                                 (flags & ~EF_EXITING) | EF_ASYNC
                                                 | (disown ? +EF_DISOWN : 0)));
        es.pc = end;
        if (mCtx.exiting) return mCtx.exit_val;
        continue;
      }
      // A lone pipeline's stages are forked straight from the shell, so
      // $! is the last one, as in zsh.
      if (lone and wc_pipe_count(es.prog->prog[es.pc + 1]) > 1) {
        ++es.pc;
        exec_pline(es, static_cast<ExecFlags>(EF_ASYNC | (disown ? +EF_DISOWN : 0)));
        rc = mCtx.last_exit = 0;
        es.pc = end;
        if (mCtx.exiting) return mCtx.exit_val;
        continue;
      }
      str text = sublist_text(*es.prog, es.pc);
      pid_t pid = fork_child(0, false, ChildKind::Subshell);
      if (pid < 0) {
        rc = mCtx.last_exit = 1;
      } else if (pid == 0) {
        if (jc and mCtx.opts.get(OPT_BGNICE)) {
          errno = 0;
          [[maybe_unused]] int r = ::nice(5);
        }
        // Without job control a background job must not see Ctrl-C: as
        // in zsh, it gets `trap '' INT QUIT`.
        if (not jc) {
          mCtx.signals.set_trap(SIGINT,  TrapAction::Ignore);
          mCtx.signals.set_trap(SIGQUIT, TrapAction::Ignore);
        }
        // The job's own failure doesn't set off ZERR or ERR_EXIT, as in
        // zsh (`false &`); what it runs inside still does.
        ExecState se{es.prog, es.pc};
        // A simple command alone is forked for itself, as zsh's.
        if (lone) {
          s::size_t pc = es.pc + 2;   // past WC_SUBLIST and WC_PIPE
          const auto& code = es.prog->prog;
          while (pc < code.size() and wc_code(code[pc]) != WC_SIMPLE
                 and wc_code(code[pc]) != WC_TYPESET)
            if (wc_code(code[pc]) == WC_ASSIGN)     pc += 3;
            else if (wc_code(code[pc]) == WC_REDIR) pc += 2;
            else                                    break;
          mForkedSimple = pc < code.size() and (wc_code(code[pc]) == WC_SIMPLE
                                                or wc_code(code[pc]) == WC_TYPESET);
          // So is any lone sublist (`( … )`, `{ … }`, `if … fi`): the
          // subshell's own job 1 (zsh's clearjobtab in the child), its jobs
          // from 2.
          mOwnJob = true;
        }
        // (A timed one's too: `time`, a command, is job 1.)
        if (slf & WC_SUBLIST_TIMED) mOwnJob = true;
        bool simple = mForkedSimple or (lone and wc_code(es.prog->prog[es.pc + 2]) == WC_FUNCDEF);
        rc = exec_sublist(se, static_cast<ExecFlags>(
                                  EF_NOERRCHECK | EF_EXITING | (lone ? +EF_NOFORK : 0)));
        if (simple) forget_exit_trap();
        exit_child(rc);
      } else if (disown) {
        mCtx.parent_jobs.clear();
        mCtx.jobs_copied = false;
        mCtx.last_bg_pid = pid;
        rc = mCtx.last_exit = 0;
      } else {
        // A subshell's own job: `jobs` lists its jobs from now on, not the
        // parent's (zsh's clearoldjobtab).
        mCtx.parent_jobs.clear();
        mCtx.jobs_copied = false;
        // (Its own slot, held while the marks move, as zsh's execpline
        // holds it for spawnjob.)
        int slot = mCtx.jobs.reserve();
        int jid = mCtx.jobs.alloc(pid, JOB_ASYNC | JOB_NOTIFY | (jc ? +JOB_PGRP : 0),
                                  text, true, slot);
        note_job_pwd(jid);
        mCtx.jobs.release(slot);
        Process p;
        p.pid    = pid;
        p.text   = text;
        p.status = ProcStatus::Running;
        mCtx.jobs.add_process(jid, s::move(p));
        // $REPORTTIME: reported when it is removed.
        if (reporting()) {
          watch_child(pid);
          mCtx.jobs.get(jid)->get().timing.emplace_back(pid, text);
        }
        mCtx.last_bg_pid = pid;
        // On the terminal, with job control only, as zsh (`[1] 4242`); not
        // in a subshell (POSIX_JOBS's `( … )`).
        if (job_control() and mCtx.zsh_subshell == 0)
          write_tty("[" + s::to_string(jid) + "] " + s::to_string(pid) + "\n");
        rc = mCtx.last_exit = 0;
      }
    } else {
      // Only the last list of an exiting one is (zsh's execlist).
      bool last = (flags & EF_EXITING) and (wc_list_flags(w) & WC_LIST_END);
      rc = exec_sublist(es, static_cast<ExecFlags>((flags & ~EF_EXITING)
                                                   | (last ? +EF_EXITING : 0)));
    }
    es.pc = end;
    if (mCtx.exiting) return mCtx.exit_val;
    // (After the command, so the `trap … DEBUG` that sets it runs it too.)
    if (not mCtx.opts.get(OPT_DEBUGBEFORECMD) and mTrapDepth == 0
        and mCtx.signals.traps().trapped(SIGDEBUG) and not interrupted())
      run_debug_trap();
    if (interrupted()) {
      // More was to run: an `always` block that ended in the error wasn't
      // the last command (exit_child).
      if (not es.at_end() and wc_code(es.peek()) == WC_LIST) mTryEndedChild = false;
      return rc;
    }
  }
  return rc;
}

bool Executor::trap_returned_in_words() noexcept {
  if (not take_trap_return()) return false;
  mCtx.return_val = 0;
  return true;
}

bool Executor::loop_done() noexcept {
  if (mCtx.aborting and mCtx.break_level > 0 and not mCtx.exiting) {
    // zsh's `breaks--`, then a `continue` that leaves no level falls to
    // the error (status 1).
    mBrokeOnError = --mCtx.break_level > 0 or not mCtx.continuing;
    if (mCtx.break_level == 0) mCtx.continuing = false;
    return true;
  }
  if (mCtx.exiting or mCtx.returning or mCtx.aborting) {
    // (A `break` that an `always` block added to it.)
    if (mCtx.break_level > 0 and --mCtx.break_level == 0) mCtx.continuing = false;
    return true;
  }
  if (mCtx.break_level == 0) return false;
  if (--mCtx.break_level > 0 or not mCtx.continuing) return true;
  mCtx.continuing = false;
  return false;
}

// Whether `at` is the `{ … }` that is a function's body with redirections
// (`f() { … } >x`), zsh's function body itself rather than an execcursh:
// the first command of such a body.
static bool redir_body_at(const CompiledProgram& prog, s::size_t at) {
  if (not prog.redir_body) return false;
  s::size_t pc = 3;   // past WC_LIST, WC_SUBLIST and WC_PIPE
  while (pc < prog.prog.size() and wc_code(prog.prog[pc]) == WC_REDIR) pc += 2;
  return pc == at;
}

// Sets `flag` as it goes, when `on` (see exec_compound).
struct SetOnExit {
  ~SetOnExit() { if (on) flag = true; }
  bool& flag;
  bool  on = true;
};

void Executor::on_command_error(int rc) {
  // ZERR and ERR_EXIT are off anywhere inside a condition or a && / ||
  // chain; ERR_RETURN only minds the command's own place, so without a
  // ZERR trap a failure returns through each caller.  Once a ZERR trap has
  // run for the failure (zsh's donetrap), none of the three acts again for
  // it in the callers; ERR_EXIT still acts after a function whose options
  // had it off.
  bool done   = mCtx.err_reported;
  bool exempt = mCtx.noerrexit > 0 or done or mCtx.in_startup;
  // Neither ZERR nor DEBUG runs inside another trap (but zsh's donetrap is
  // set all the same, for the callers there).
  bool zerr = not exempt and mCtx.signals.traps().trapped(SIGZERR);
  if (zerr) mCtx.err_reported = true;
  if (zerr and mTrapDepth == 0) {
    // A `return N` in hand waits while the trap runs (zsh's dotrapargs
    // saves retflag).
    bool held     = s::exchange(mCtx.returning, false);
    int  held_val = mCtx.return_val;
    run_trap(SIGZERR);
    if (mCtx.returning) {
      // The trap's `return N`: N is the status from now on (zsh's lastval
      // after dotrap), for ERR_EXIT too.
      rc = mCtx.return_val;
    } else if (held) {
      mCtx.returning  = true;
      mCtx.return_val = held_val;
    }
  }
  if (mCtx.exiting) return;
  if (not exempt and mCtx.opts.errexit()) {
    if (rc != 0) err_exit(rc);
  } else if (mCtx.opts.get(OPT_ERRRETURN) and mCtx.noerrreturn == 0 and not done
             and not (mCtx.in_startup and mCtx.func_depth == 0)) {
    // Where there is nothing to return from (no function, no sourced
    // file, not interactive) it is ERR_EXIT (zsh's execlist).
    if (mCtx.func_depth == 0 and mCtx.source_depth == 0 and not mCtx.opts.interactive()) {
      if (rc != 0) err_exit(rc);
      return;
    }
    if (not mCtx.returning) mCtx.return_val = rc;
    mCtx.returning = true;
  }
}

[[gnu::noinline]] void Executor::err_exit(int rc) {
  // A signal that came while the command ran (a hangup during the wait)
  // goes first: zsh's handler ran zexit then, before execlist saw the
  // status.
  if (mCtx.signals.has_pending()) {
    handle_signals();
    if (mCtx.exiting) return;
  }
  if (end_held_trap()) return;
  // zsh's execlist: dotrap(SIGEXIT) in the scope running (not inside
  // another trap), then realexit.  An `exit` in that trap at the top is
  // zsh's zexit (zshexit, the logout files and the history follow); in a
  // function it waits for the function (exit_pending) and the shell still
  // leaves by realexit.  Once the shell is leaving its status stays.
  ScopeExit left{rc};
  if (mTrapDepth == 0) left = scope_exit_trap(rc, not mCtx.loop.shell_exiting);
  int  st     = left.status;
  bool exited = left.exited;
  // (A -c string that ran off its end runs its EXIT trap before zexit,
  // in execstring, with shell_exiting off: there the trap's status is the
  // shell's.)
  mCtx.exit_val = exited ? st : real_status(st);
  // (`${x?}` in it is a zexit anywhere.)
  if (left.stopped or (exited and mCtx.func_depth == 0)) {
    mCtx.exiting = mCtx.exit_now = true;
    mExitTrapRan = true;
  } else {
    real_exit(mCtx.exit_val);
  }
}

// Not as zsh, whose realexit loses the EXIT traps still to run (but for a
// cleanup function that just returns non-zero, which its exit_pending ends
// first): the `exit` held goes on.
bool Executor::end_held_trap() noexcept {
  if (not mExitHeld) return false;
  mCtx.exiting = mCtx.exit_now = mHeldTrapEnded = true;
  return true;
}

// An error ended the line (in an interactive shell, or one an `eval`
// or a function goes on after): zsh's execlist still looks at the status
// for ERR_EXIT, but under its errflag no ZERR or EXIT trap runs and the
// shell leaves at once (realexit: no zshexit either).  ERR_RETURN returns from
// the function or file the `eval` is in.
void Executor::errexit_on_error(int rc) {
  if (mCtx.in_startup) return;
  bool err_return = mCtx.opts.get(OPT_ERRRETURN) and mCtx.noerrreturn == 0;
  // (Where there is nothing to return from it is ERR_EXIT, as in
  // on_command_error.)
  bool returns = err_return and (in_function_or_file() or mCtx.opts.interactive());
  if (mCtx.noerrexit > 0 or not (mCtx.opts.errexit() or (err_return and not returns))) {
    if (returns and not mCtx.returning) {
      mCtx.returning  = true;
      mCtx.return_val = rc;
    }
    return;
  }
  if (end_held_trap()) return;
  // Once the shell is leaving its status stays (zsh's realexit: exit_val).
  real_exit(real_status(rc));
}

// A failing sublist ends under the error a TRAPxxx's `return N` left.  zsh's
// dotrapargs sets errflag, retflag (trap_returning) and lastval N; the function
// it ended drops retflag and this_noerrexit (doshfunc), so its caller's
// execlist acts on N as on any failure: ERR_EXIT leaves the shell with it,
// ERR_RETURN sets retflag again, with which the loops around keep N (without
// it they give errflag's 1).  Not if ZERR was trapped for it (donetrap).
void Executor::trap_return_failed(int rc) noexcept {
  if (not mCtx.aborting or not mCtx.trap_status or mCtx.exiting or mCtx.err_reported) return;
  bool err_return = mCtx.opts.get(OPT_ERRRETURN);
  if (err_return and mCtx.noerrreturn == 0
      and (in_function_or_file() or mCtx.opts.interactive())) {
    mCtx.trap_returning = true;
    err_return = false;
  }
  if ((mCtx.opts.errexit() or err_return) and mCtx.noerrexit == 0 and not end_held_trap()) {
    mCtx.exiting = mCtx.exit_now = true;
    mCtx.exit_val = real_status(rc);
    mTrapExitStatus = rc;   // $? in the EXIT traps of the functions it leaves
  }
}

// A sublist has the status `rc` a trap that ended in an error left.  With ZERR
// trapped zsh's dotrap, under that errflag, doesn't run it, but it counts as
// run (donetrap): then nor does ERR_RETURN act.
void Executor::trap_error_failed(int rc) {
  if (mCtx.noerrexit == 0 and mCtx.signals.traps().trapped(SIGZERR)) mCtx.err_reported = true;
  else on_command_error(rc);
}

// Runs a chain of pipelines joined by && / ||.  A pipeline whose connector
// rules it out is skipped, but the chain goes on: in `false && a || b`, `a`
// is skipped and `b` runs.
int Executor::exec_sublist(ExecState& es, ExecFlags flags) {
  int  rc      = 0;
  bool skip    = false;
  bool negated = false;   // a `!` has run in it
  // A failed autoload's mark lasts as long as the error it came with: a
  // command run with no error pending starts without it.
  if (not mCtx.aborting) mCtx.lookup_error = false;
  // After each pipeline run before a `&&` or `||`, %_ has one more
  // `cmdand` or `cmdor` for the rest of the sublist (zsh's execlist).
  CmdStackMark mark{mCtx.cmdstack};
  for (;;) {
    WordCode  w    = es.fetch();  // WC_SUBLIST
    WordCode  f    = wc_sublist_flags(w);
    s::size_t end  = es.pc + wc_sublist_skip(w);
    WordCode  type = f & WC_SUBLIST_TYPE;
    // In the background (exec_list's EF_ASYNC) only the last pipeline is,
    // without its `!` (zsh's execlist); the others run here.
    bool async = (flags & EF_ASYNC) and type == WC_SUBLIST_END;
    if (not skip and (f & WC_SUBLIST_COPROC)) {
      mCtx.last_exit = rc = exec_coproc(es, f & WC_SUBLIST_TIMED);
    } else if (not skip and async) {
      mTimeNext = f & WC_SUBLIST_TIMED;
      exec_pline(es, static_cast<ExecFlags>(EF_ASYNC | (flags & EF_DISOWN)));
      mCtx.last_exit = rc = 0;
    } else if (not skip) {
      // Only the last pipeline of a && / || chain, not negated, can set
      // off ZERR and ERR_EXIT; everything the others run is exempt.
      // (`time ! cmd` negates inside the timed command: no exemption.)
      bool exempt = type != WC_SUBLIST_END or (f & WC_SUBLIST_NOT);
      mCtx.err_reported = false;
      // ERR_RETURN goes on acting before a && or || in a function that runs
      // where ERR_EXIT is already off, as doshfunc turns only the first back
      // on and execlist then leaves both alone; but a `!` turns both off for
      // the rest of the sublist.
      negated = negated or (f & WC_SUBLIST_NOT);
      bool no_return = mCtx.noerrexit == 0 ? exempt : negated;
      if (exempt) ++mCtx.noerrexit;
      if (no_return) ++mCtx.noerrreturn;
      // ZERR, ERR_EXIT and ERR_RETURN stay off for the rest of the list's
      // sublist after a compound command (zsh's this_noerrexit, which
      // exec_compound's constructs set as they end: `{ true } && false`,
      // `eval '! true'`) or once a `!` before its last pipeline starts;
      // each list run inside starts it again.
      if (type == WC_SUBLIST_END and (f & WC_SUBLIST_NOT)) mThisNoErrexit = true;
      mSimpleSublist = f & WC_SUBLIST_SIMPLE;
      mTimeNext = f & WC_SUBLIST_TIMED;
      // The last pipeline of an exiting list, not negated nor timed, may
      // run in place of the shell (zsh's execpline with last1).
      bool exiting = (flags & EF_EXITING) and type == WC_SUBLIST_END
                     and not (f & (WC_SUBLIST_NOT | WC_SUBLIST_TIMED | WC_SUBLIST_TIMED_NOT));
      mTrapErred = false;
      rc = exec_pline(es, static_cast<ExecFlags>((flags & ~(EF_NOERRCHECK | EF_EXITING
                                                            | EF_ASYNC | EF_DISOWN))
                                                 | (exiting ? +EF_EXITING : 0)));
      // (A signal that came while it ran has its trap run as exempt, and
      // before a failure is acted on, as zsh runs it when the wait ends.)
      // (Under TRAPS_ASYNC one that ended in an error has run in the wait.)
      bool erred = mTrapErred and mCtx.opts.get(OPT_TRAPSASYNC);
      if ((exempt or rc != 0) and mCtx.signals.has_pending()) {
        bool returned = mCtx.returning;
        mTrapErred = false;
        // (The trap's $?, unless one that ran during the wait has set it.)
        if (not (mCtx.aborting and mCtx.trap_status)) mCtx.last_exit = rc;
        handle_signals();
        // (One that ended in an error leaves 1.)
        rc = mCtx.returning and not returned ? mCtx.return_val : mCtx.last_exit;
        erred = erred or mTrapErred;
      }
      if (exempt) end_exempt();
      if (no_return) --mCtx.noerrreturn;
      // `time ! pipeline`, inside the `time`.
      if ((f & WC_SUBLIST_TIMED_NOT) and not mCtx.lookup_failing()) {
        rc = (rc == 0) ? 1 : 0;
        if (mCtx.returning) mCtx.return_val = rc;
      }
      // The `time` is zsh's command of its own: $pipestatus is its status.
      if ((f & WC_SUBLIST_TIMED) and not mCtx.line_suspended) mCtx.pipestatus.assign(1, rc);
      // A TRAPxxx's abort leaves its status, or whatever came after it, in
      // $?: what an enclosing { }, if, loop or function returns doesn't
      // replace it, as zsh's lastval.
      if (mCtx.aborting and mCtx.trap_status) rc = mCtx.last_exit;
      // zsh inverts only without an error pending (`! [[ -n $x ]]` after a
      // failed autoload is 1, `! echo ${x?}` 1).
      if ((f & WC_SUBLIST_NOT) and not mCtx.lookup_failing() and not line_error()
          and not (mCtx.aborting and mCtx.trap_status)) {
        rc = (rc == 0) ? 1 : 0;
        // `! return 3` returns 0 (zsh's execpline inverts lastval).
        if (mCtx.returning) mCtx.return_val = rc;
      }
      // (Of the last, only mThisNoErrexit says: a function, an eval or an
      // `always` block that ran commands of its own has dropped the `!`.)
      if (type == WC_SUBLIST_END) exempt = false;
      mCtx.last_exit = rc;
      // A `return N` is a failure too, at the function's own level (zsh's
      // execlist looks at lastval after it).
      // (So is one with a `break` of an `always` block under way.)
      bool stopped = mCtx.exiting or mCtx.aborting;
      if (rc != 0 and not exempt and not mThisNoErrexit and not (flags & EF_NOERRCHECK)) {
        if (not stopped) {
          if (erred) trap_error_failed(rc);
          else       on_command_error(rc);
        } else {
          // (See trap_error_failed.)
          bool ran = mCtx.err_reported or (erred and mCtx.noerrexit == 0
                                           and mCtx.signals.traps().trapped(SIGZERR));
          if (line_error() and not ran) errexit_on_error(rc);
          trap_return_failed(rc);
          // (Under errflag zsh's dotrap runs no ZERR, but execlist has set
          // donetrap: nor does an `eval` or `.` around for this failure.)
          if (mCtx.aborting and not mCtx.exiting and not mCtx.line_suspended
              and mCtx.noerrexit == 0 and mCtx.signals.traps().trapped(SIGZERR))
            mCtx.err_reported = true;
        }
      }
    }
    es.pc = end;
    if (mCtx.signals.has_pending()) {
      bool returned = mCtx.returning;
      mTrapErred = false;
      handle_signals();
      if (mCtx.returning and not returned) {
        rc = mCtx.last_exit = mCtx.return_val;
      } else if (rc == 0 and mTrapErred and not mCtx.exiting) {
        // The trap ended in an error: the command has failed.  (In a try
        // list, which it ends, no ZERR runs for it, as above.)
        rc = mCtx.last_exit;
        if (type == WC_SUBLIST_END and not mThisNoErrexit and not (flags & EF_NOERRCHECK)) {
          if (not mCtx.aborting)
            trap_error_failed(rc);
          else if (mCtx.noerrexit == 0 and mCtx.signals.traps().trapped(SIGZERR))
            mCtx.err_reported = true;
          else if (line_error())
            errexit_on_error(rc);
        }
      } else if (mTrapDepth > 0 and type == WC_SUBLIST_END and mCtx.last_exit != 0
                 and not mThisNoErrexit and not (flags & EF_NOERRCHECK)) {
        trap_return_failed(mCtx.last_exit);   // (in another trap's command)
      }
      // (For exec_always; ERR_EXIT has acted in run_trap.)
      mTopTrapReturn = mCtx.trap_returning and type == WC_SUBLIST_END and not mThisNoErrexit
                       and mCtx.noerrexit == 0 and not in_function_or_file();
    }
    if (mCtx.aborting and mCtx.trap_status) rc = mCtx.last_exit;   // as above
    if (type != WC_SUBLIST_END and not mCtx.exiting and not mCtx.aborting
        and (mCtx.returning or mCtx.break_level > 0)) {
      rc   = exec_left_chain(es, type, rc, flags, negated);
      end  = es.pc;
      skip = false;   // (the member it ended with has run)
    }
    // With an error pending in a && / || chain (a failed autoload, `[[ 1
    // -eq '1 @' ]]`'s math) the line ends, but zsh's execlist goes on
    // through the chain first: each pipeline it reaches "runs" failing
    // (execcmd_exec under errflag makes a 0 status 1), so a `&&` after one
    // skips the next, a `||` reaches it.  ERR_EXIT then looks at the status
    // if the last one is reached (not after a `!`, nor after a compound
    // command).
    // After a TRAPxxx's `return N` too, but until the function it ended is
    // done (zsh's retflag) a pipeline leaves the status alone (execpline2);
    // one that is just an assignment or a compound command gives 1
    // (execsimple).  So too after a `return` in the chain.
    bool trap_error = mCtx.aborting and mCtx.trap_failed and not mCtx.exiting;
    bool trap_int = mCtx.aborting and mCtx.interrupt and mCtx.trap_status and not mCtx.exiting;
    if (type != WC_SUBLIST_END
        and (mCtx.lookup_failing() or line_error() or trap_error or trap_int)) {
      int       st = rc;
      WordCode  t  = type;
      bool      left = mCtx.returning and not trap_error and not trap_int;
      for (s::size_t pc = end;;) {
        bool     reached = (t == WC_SUBLIST_AND) == (st == 0);
        WordCode w2 = es.prog->prog[pc], f2 = wc_sublist_flags(w2);
        bool     trapped = trap_error or trap_int;
        // (`! x=3` isn't simple, but gives errflag's 1 once the function is
        // done.)
        if (reached and (trapped or left)
            and ((f2 & WC_SUBLIST_SIMPLE)
                 or ((f2 & WC_SUBLIST_NOT) and not mCtx.trap_returning
                     and is_assignment(*es.prog, pc + 2))))
          st = 1;
        else if (reached and st == 0 and not left and not (trapped and mCtx.trap_returning))
          st = 1;
        t = f2 & WC_SUBLIST_TYPE;
        if (t == WC_SUBLIST_END) {
          if (reached and (f2 & WC_SUBLIST_NOT)) mThisNoErrexit = true;   // as above
          if (reached and st != 0 and not mThisNoErrexit) {
            trap_return_failed(st);
            bool error = line_error();
            if (error) errexit_on_error(st);
            if ((error or trapped) and not mCtx.exiting and mCtx.noerrexit == 0
                and mCtx.signals.traps().trapped(SIGZERR))
              mCtx.err_reported = true;   // as above
          }
          break;
        }
        pc += 1 + wc_sublist_skip(w2);
      }
      if (mCtx.returning) mCtx.return_val = st;
      return mCtx.last_exit = st;
    }
    if (type == WC_SUBLIST_END or interrupted()) return rc;
    if (not skip)
      mCtx.cmdstack.push_back(static_cast<char>(type == WC_SUBLIST_AND ? CS_CMDAND : CS_CMDOR));
    skip = (type == WC_SUBLIST_AND) ? rc != 0 : rc == 0;
  }
}

// The rest of a && / || chain once a member returned (ERR_RETURN too) or broke
// out of a loop; `type` connects it.  zsh's execlist goes on through it, though
// under retflag or breaks nothing runs in it: a pipeline leaves the status
// alone (execpline2), but a `!` still inverts it, and an assignment, `[[ ]]`,
// `(( ))` or definition alone does run, as does a compound command that holds
// nothing else (execsimple): its lists don't, but a loop's words are expanded
// and `always` blocks run.  ERR_EXIT and ERR_RETURN then look at the status if
// the last one is reached.  An anonymous function takes the return (doshfunc
// drops retflag) without running, a loop the break: `type` then says how the
// chain goes on from it.  `negated`: a `!` has run in the chain.
int Executor::exec_left_chain(ExecState& es, WordCode& type, int rc, ExecFlags flags,
                              bool negated) {
  mCtx.last_exit = rc;   // (what a list that doesn't run leaves)
  for (;;) {
    bool      reached = (type == WC_SUBLIST_AND) == (rc == 0);
    WordCode  w       = es.fetch(), f = wc_sublist_flags(w);
    s::size_t end     = es.pc + wc_sublist_skip(w);
    type = f & WC_SUBLIST_TYPE;
    if (reached and (f & WC_SUBLIST_NOT)) {
      rc = rc == 0 ? 1 : 0;
      negated = true;
    } else if (reached and (f & WC_SUBLIST_SIMPLE)) {
      WordCode head = es.prog->prog[es.pc + 1];
      // (With the flags as they are: nothing runs in its `$(…)` either.)
      bool trap_return = s::exchange(mTrapReturned, false);
      bool returning   = mCtx.returning;
      bool no_errexit  = mThisNoErrexit;
      int  was         = rc;
      bool exempt      = type != WC_SUBLIST_END;   // as in exec_sublist
      bool no_return   = mCtx.noerrexit == 0 ? exempt : negated;
      if (exempt) ++mCtx.noerrexit;
      if (no_return) ++mCtx.noerrreturn;
      mSimpleSublist = true;
      rc = exec_pline(es, EF_NONE);
      if (exempt) end_exempt();
      if (no_return) --mCtx.noerrreturn;
      mTrapReturned = trap_return;
      // An anonymous function's body doesn't run, and leaves things as
      // they were (but takes a `return`: see call_function).
      if (wc_code(head) == WC_FUNCDEF and (wc_cmd_type(head) & WC_FUNCDEF_ANON)
          and not mCtx.exiting and not mCtx.aborting) {
        rc = was;
        if (not returning) mThisNoErrexit = no_errexit;
      }
      // (`return` had set breaks to leave every loop, and that stays.)
      if (returning and not mCtx.returning and mCtx.break_level == 0)
        mCtx.break_level = mCtx.loop_depth;
    }
    mCtx.last_exit = rc;
    if (mCtx.returning) mCtx.return_val = rc;
    es.pc = end;
    if (mCtx.exiting) return rc;
    if (type != WC_SUBLIST_END) {
      if (mCtx.aborting or not interrupted()) return rc;
      continue;
    }
    if (reached and (f & WC_SUBLIST_NOT)) mThisNoErrexit = true;
    if (reached and rc != 0 and not mThisNoErrexit and not (flags & EF_NOERRCHECK)) {
      if (not mCtx.aborting) on_command_error(rc);
      else if (line_error()) errexit_on_error(rc);
    }
    return rc;
  }
}

// Takes the running pipeline's job slot (zsh's initjob in execpline), for its
// job.  A simple sublist (an assignment, a function definition, an anonymous
// function) runs as zsh's execsimple: with no job, and no slot of the
// pipeline being run meanwhile (thisjob -1).
[[gnu::noinline]] void Executor::hold_slot() {
  mSlots.push_back(mSimpleSublist                ? mCtx.jobs.reserve_none()
                   : s::exchange(mOwnJob, false) ? mCtx.jobs.reserve_own()
                                                 : mCtx.jobs.reserve());
}

void Executor::release_slot() noexcept {
  mCtx.jobs.release(mSlots.back());
  mSlots.pop_back();
}

// Runs a pipeline.  As in zsh, every stage but the last is forked and the
// last runs in the shell, its stdin the last pipe, so `echo x | read v`
// sets v; an external command or subshell there forks into the
// pipeline's job (EF_PIPELAST).  In the background (EF_ASYNC, a lone
// pipeline before `&`) every stage forks from the shell, and $! is the
// last one.
int Executor::exec_pline(ExecState& es, ExecFlags flags) {
  bool timed = s::exchange(mTimeNext, false);
  // (A function calling itself has this frame each time: what it needn't hold
  // is out of line.)
  struct Running {
    explicit Running(Executor& e) : ex{e} {
      ++ex.mPlineDepth;
      ex.hold_slot();
    }
    ~Running() {
      ex.release_slot();
      --ex.mPlineDepth;
    }
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;

    Executor& ex;
  } running{*this};
  if (mPlineDepth == 1) {
    mTopProg  = es.prog;
    mTopPc    = es.pc;
    mTopTimed = timed;
  }
  int rc = timed or reporting() ? exec_reported_pline(es, flags, timed)
                                 : exec_pline_stages(es, flags);
  // The shell fork_rest forked leaves once the top pipeline is done: with
  // 0, as zsh's execpline _exits, unless it ran `exit`.
  if (mRestChild and mPlineDepth == 1) {
    s::fflush(nullptr);
    _exit(mCtx.exiting ? mCtx.exit_val : 0);
  }
  return rc;
}

int Executor::exec_reported_pline(ExecState& es, ExecFlags flags, bool timed) {
  // A second job slot: `time` is a command, in whose place zsh's exectime
  // runs the pipeline.  (Not under job control, where the numbers of stopped
  // jobs would move.)
  struct Slot {
    ~Slot() { if (ex) ex->release_slot(); }
    Executor* ex;
  } slot{timed and not job_control() ? this : nullptr};
  if (slot.ex) mSlots.push_back(mCtx.jobs.reserve());
  int rc = 0;
  // What `time ( cmd ) 2>file` runs is traced to the stderr it had.
  TraceTo trace_to;
  if (timed and mCtx.opts.xtrace()) trace_to.open(STDERR_FILENO);
  // Under NO_EXEC a timed pipeline isn't looked at (zsh's exectime isn't
  // run); the caller goes past it.
  if (timed and not mCtx.opts.get(OPT_EXEC)) return mCtx.last_exit;
  if (timed and wc_pipe_count(es.peek()) == 0) {
    // `time` alone times the shell.
    es.fetch();
    print_shell_times(mCtx.params);
  } else {
    mJobTimings.push_back(JobTiming{{}, mPlineDepth, timed});
    rc = exec_pline_stages(es, flags);
    // (A shell fork_rest forked has none: the job's are its parent's.)
    if (not mJobTimings.empty()) {
      JobTiming t = s::move(mJobTimings.back());
      mJobTimings.pop_back();
      report_job_times(t);
    }
  }
  return rc;
}

void Executor::free_command_slot() noexcept {
  int slot = held_slot();
  auto outermost = s::find_if(mSlots.begin(), mSlots.end(), [](int k) { return k != 0; });
  // (Not in a pipeline's last stage, zsh's list_pipe, nor with a job in it.)
  if (slot == 0 or &*outermost == &mSlots.back() or mPipeLast or mCtx.jobs.get(slot)) return;
  mCtx.jobs.release(slot);
}

bool Executor::stops_inside() const noexcept {
  return job_control() and not mRestChild and mCtx.zsh_subshell == 0
     and (mPlineDepth > 1 or mTopTimed);
}

opt<bool> Executor::fork_rest(int jid) {
  // The job's text once it is the shell's: the top pipeline's last stage
  // (zsh's list_pipe_text), with its `time`.
  str text;
  if (mTopProg) {
    auto texts = pipeline_stage_texts(*mTopProg, mTopPc);
    if (not texts.empty()) text = s::move(texts.back());
    if (mTopTimed) text = "time " + text;
  }
  int synch[2];
  if (::pipe(synch) != 0) return s::nullopt;
  s::fflush(nullptr);
  sigset_t all, old;
  sigfillset(&all);
  ::sigprocmask(SIG_BLOCK, &all, &old);
  pid_t pid = ::fork();
  if (pid < 0) {
    ::sigprocmask(SIG_SETMASK, &old, nullptr);
    ::close(synch[0]);
    ::close(synch[1]);
    return s::nullopt;
  }
  if (pid == 0) {
    // A group of its own, stopped until the job is done; then on as a
    // subshell with no job control, nor the job (zsh's entersubsh with
    // ESUB_ASYNC, then INTERACTIVE off).
    ::setpgid(0, 0);
    ::close(synch[0]);
    // (It goes on through the waits it was forked in, which end as it
    // unwinds: their count stays.)
    int waits = mFgWaits;
    enter_child(ChildKind::Subshell);
    mFgWaits = waits;
    mCtx.parent_jobs.clear();
    mCtx.jobs_copied = false;
    mCtx.pipeline_pgid = 0;
    mCtx.pipeline_jid  = 0;
    mCtx.opts.assign(OPT_INTERACTIVE, false);
    mCtx.opts.assign(OPT_ZLE, false);
    mRestChild = true;
    ::close(synch[1]);
    ::kill(::getpid(), SIGSTOP);
    return false;
  }
  ::setpgid(pid, pid);
  ::sigprocmask(SIG_SETMASK, &old, nullptr);
  ::close(synch[1]);
  char c;
  while (::read(synch[0], &c, 1) < 0 and errno == EINTR) {}
  ::close(synch[0]);
  {
    Job& j = mCtx.jobs.get(jid)->get();
    j.super_pid  = pid;
    j.super_text = s::move(text);
  }
  // A pipeline whose last stage the shell ran: its other processes go
  // with the shell, stopped meanwhile (zsh's list_pipe_job), and it is no
  // job of its own any more.
  auto outermost = s::find_if(mSlots.begin(), mSlots.end(), [](int k) { return k != 0; });
  int top = outermost == mSlots.end() ? 0 : *outermost;
  bool piped = false;
  if (mCtx.pipeline_jid and mCtx.pipeline_jid != jid) {
    if (auto outer = mCtx.jobs.get(mCtx.pipeline_jid)) {
      Job& o = outer->get();
      // (Stopping them moves the marks as zsh's update_job does: the
      // previous one onto the job's own slot, below.)
      piped = s::any_of(o.procs.begin(), o.procs.end(),
                        [](const Process& p) { return not p.done(); });
      if (piped) (void)SignalManager::kill_job(o.pgid, SIGSTOP);
      vec<Process> procs = s::move(o.procs);
      o.procs.clear();
      mCtx.jobs.remove(mCtx.pipeline_jid, false);
      mCtx.jobs.get(jid)->get().super_procs = s::move(procs);
    }
  }
  // The job takes the top pipeline's slot, as zsh's superjob is that
  // pipeline's job; with stages still running, zsh's previous mark rests
  // on the job's own slot (its subjob), so `fg` and `bg` show it with `-`.
  if (top and mCtx.jobs.move_to_super(jid, top) == top and piped)
    mCtx.jobs.previous_is_subjob(top);
  return true;
}

int Executor::exec_coproc(ExecState& es, bool timed) {
  // `coproc` alone runs nothing.
  if (wc_pipe_count(es.peek()) == 0) {
    es.fetch();
    return 0;
  }
  // The previous coprocess's pipes go first, so it sees the end of its
  // input (a command it runs closed its copies on exec).
  mCtx.close_coproc();
  mTimeNext = timed;
  int from[2], to[2];   // the coprocess's output, and its input
  bool made = pipe_high(from);
  if (made and not pipe_high(to)) {
    ::close(from[0]);
    ::close(from[1]);
    made = false;
  }
  // Without its pipes it is an ordinary background job (zsh's mpipe
  // failing clears WC_SUBLIST_COPROC).
  if (not made) {
    zwarnf("pipe failed: %s", errno_text(errno).c_str());
    exec_pline(es, EF_ASYNC);
    return 0;
  }
  // Not the shell's own fds: `{fd}>&-` may close them (zsh's FDT_UNUSED),
  // though `>&fd` still refuses them.
  for (int fd : {from[0], from[1], to[0], to[1]}) forget_shell_fd(fd);
  mCtx.coproc_in  = from[0];
  mCtx.coproc_out = to[1];
  mAsyncIn  = to[0];
  mAsyncOut = from[1];
  exec_pline(es, EF_ASYNC);
  return 0;
}

bool Executor::reporting() const {
  // (The thresholds are read when the job is done, as zsh's.)
  for (strv name : {"REPORTTIME", "REPORTMEMORY"})
    if (auto p = mCtx.params.lookup(name); p and p->get().is_set()) return true;
  return false;
}

s::int64_t Executor::report_threshold(strv name) {
  auto p = mCtx.params.lookup(name);
  if (not p or not p->get().is_set()) return -1;
  if (p->get().is_integer()) return p->get().integer();
  // A string is an expression (zsh's getintvalue); an error is reported
  // and counts as 0.
  auto v = math_eval(p->get().scalar(), mCtx.params, math_options(mCtx),
                     &mCtx.modules.math_funcs());
  if (not v) zwarn(v.error());
  return v ? v->as_int() : 0;
}

void Executor::note_job_process(Pid pid, str text, bool stage) {
  if (not timing_job()) return;
  JobTiming& t = mJobTimings.back();
  // zsh names a command forked from the shell only in a timed job or
  // under job control, and never in a function (execcmd's `!sfcontext`;
  // a trap's string has none).
  if (not stage and (not (t.timed or job_control()) or mCtx.func_depth > 0)) text.clear();
  watch_child(pid);
  t.procs.emplace_back(pid, s::move(text));
}

void Executor::report_job_times(JobTiming& t, bool removed) {
  if (t.procs.empty()) return;
  // A job not done yet (stopped, or in the background) is reported when it
  // is removed, as zsh's update_job does.
  bool done = s::all_of(t.procs.begin(), t.procs.end(),
                        [](const auto& p) { return child_ended(p.first); });
  if (not done and not removed) {
    for (int id : mCtx.jobs.ids()) {
      Job& j = mCtx.jobs.get(id)->get();
      if (s::any_of(j.procs.begin(), j.procs.end(),
                    [&](const Process& p) { return p.pid == t.procs.front().first; })) {
        j.timing = s::move(t.procs);
        if (t.timed) j.flags |= JOB_TIMED;
        return;
      }
    }
  }
  vec<s::pair<ChildUsage, str*>> used;
  for (auto& [pid, text] : t.procs)
    if (auto u = take_child_usage(pid); u and u->ended) used.emplace_back(*u, &text);
  if (used.empty()) return;
  bool report = t.timed;
  if (not report and removed and mEditing) return;
  // zsh's should_report_time: the first process's whole seconds of CPU
  // time against $REPORTTIME, its largest size against $REPORTMEMORY.
  const struct rusage& first = used.front().first.ru;
  if (not report)
    if (s::int64_t rt = report_threshold("REPORTTIME"); rt >= 0) {
      rt -= first.ru_utime.tv_sec + first.ru_stime.tv_sec;
      if (first.ru_utime.tv_usec + first.ru_stime.tv_usec >= 1000000) --rt;
      report = rt <= 0;
    }
  if (not report)
    if (s::int64_t rm = report_threshold("REPORTMEMORY"); rm >= 0)
      report = first.ru_maxrss / 1024 > rm;
  if (not report) return;
  for (auto& [u, text] : used) print_times(mCtx.params, u.end - u.start, u.ru, *text);
}

namespace {

// A foreground wait of the executor's own (begin/end_foreground_wait).
struct ForegroundWait {
  ForegroundWait(Executor& e, s::uint32_t from) : ex(e), held(e.begin_foreground_wait(from)) {}
  ~ForegroundWait() { ex.end_foreground_wait(held); }
  ForegroundWait(const ForegroundWait&) = delete;
  ForegroundWait& operator=(const ForegroundWait&) = delete;

  Executor& ex;
  bool      held;   // it holds SIGINT
};

}  // namespace

int Executor::exec_pline_stages(ExecState& es, ExecFlags flags) {
  s::size_t pipe_pc = es.pc;
  WordCode w     = es.fetch();  // WC_PIPE
  WordCode n     = wc_pipe_count(w);
  if (n == 0) return 0;
  // Put back at the end: code run meanwhile (a word's, a trap's) has a
  // program of its own, which is freed.
  struct PipeScope {
    explicit PipeScope(Executor& e) : ex(e), prog(e.mPipeProg), pc(e.mPipePc) {}
    ~PipeScope() { ex.mPipeProg = prog; ex.mPipePc = pc; }
    PipeScope(const PipeScope&) = delete;
    PipeScope& operator=(const PipeScope&) = delete;

    Executor&              ex;
    const CompiledProgram* prog;
    s::size_t              pc;
  } pipe_scope{*this};
  mPipeProg = es.prog;
  mPipePc   = pipe_pc;
  bool async  = flags & EF_ASYNC;
  bool disown = flags & EF_DISOWN;
  flags = static_cast<ExecFlags>(flags & ~(EF_ASYNC | EF_DISOWN | EF_PIPELAST | EF_STAGEOUT
                                           | EF_STAGEERR | EF_STAGEIN));
  if (n == 1 and not async) {
    // A simple sublist runs as zsh's execsimple, which sets no
    // $pipestatus; anything else runs as a job, whose status it is.
    bool simple = mSimpleSublist;
    int rc = exec_cmd(es, flags);
    // (A job stopped inside keeps its own: fork_rest.)
    if (not simple and not mCtx.line_suspended) mCtx.pipestatus.assign(1, rc);
    return rc;
  }
  bool jc = job_control();

  // Pre-decode every stage's bytecode slice so we can fork them from the
  // parent without re-entering the parser.  Each stage knows its own
  // start and end pc in the compiled program, and whether it has
  // redirections of its own.
  struct Stage {
    s::size_t start;
    s::size_t end;
    bool stderr_too;
    bool redirected;
    bool simple;   // a simple command (or typeset), not a compound one
  };
  vec<Stage> stages;
  stages.reserve(n);
  for (s::uint32_t i = 0; i < n; ++i) {
    s::size_t start = es.pc;
    bool redirected = false;
    bool simple = false;
    // Walk this stage: redirections and assignments, then WC_SIMPLE or
    // WC_TYPESET and its words, or a compound command, which its header's
    // skip jumps over.
    while (es.pc < es.prog->prog.size()) {
      WordCode op = wc_code(es.peek());
      if (op == WC_ASSIGN) { es.pc += 3; }
      else if (op == WC_REDIR) { es.pc += 2; redirected = true; }
      else if (op == WC_SIMPLE) {
        WordCode argc = wc_data(es.fetch());
        es.pc += argc;
        simple = true;
        break;
      } else if (op == WC_TYPESET) {
        simple = true;
        WordCode nitems = wc_data(es.fetch());
        for (WordCode a = 0; a < nitems; ++a)
          es.pc += wc_code(es.peek()) == WC_ASSIGN ? 3u : 1u;
        break;
      } else {
        WordCode skip = wc_cmd_skip(es.fetch());
        es.pc += skip;
        break;
      }
    }
    stages.push_back({start, es.pc, i + 1 < n ? wc_pipe_stderr(w, i) : false,
                      redirected, simple});
  }

  // Build n-1 pipes; in the background the ends may be a coprocess's.
  vec<int> rfds(n, -1), wfds(n, -1);
  if (async) {
    rfds[0]     = s::exchange(mAsyncIn, -1);
    wfds[n - 1] = s::exchange(mAsyncOut, -1);
  }
  auto close_pipes = [&] {
    for (int& fd : rfds) if (fd >= 0) { ::close(fd); fd = -1; }
    for (int& fd : wfds) if (fd >= 0) { ::close(fd); fd = -1; }
  };
  for (s::uint32_t i = 0; i + 1 < n; ++i) {
    int p[2];
    if (not pipe_high(p)) {
      zwarnf("pipe: %s", errno_text(errno).c_str());
      close_pipes();
      return 1;
    }
    rfds[i + 1] = p[0];
    wfds[i]     = p[1];
  }

  // Under sh emulation the last stage forks too (zsh's execcmd_exec,
  // last1 == 2): `echo x | read v` leaves v alone.
  bool fork_last = not async and mCtx.opts.emulation() == OptionState::Emulation::SH;
  s::uint32_t forked = async or fork_last ? n : n - 1;
  vec<pid_t> pids;
  pid_t pgid = 0;
  s::uint32_t from = mCtx.signals.next_arrival();   // (of the wait below)
  for (s::uint32_t i = 0; i < forked; ++i) {
    pid_t pid = fork_child(pgid, not async, async ? ChildKind::Subshell : ChildKind::Stage);
    if (pid < 0) {
      close_pipes();
      // The stages already started still have to be waited for.
      for (pid_t p : pids) {
        int st;
        while (::waitpid(p, &st, 0) < 0 and errno == EINTR) {}
      }
      return 1;
    }
    if (pid == 0) {
      // The stage's child is done with its command (zsh's last1 = forked).
      auto stage_flags = static_cast<ExecFlags>(flags | EF_NOFORK | EF_EXITING);
      TraceTo stage_trace;   // a command before `|&` is traced to the stderr it had
      if (async and jc and mCtx.opts.get(OPT_BGNICE)) {
        errno = 0;
        [[maybe_unused]] int r = ::nice(5);
      }
      if (async and not jc) {
        // Without job control a background job must not see Ctrl-C.
        mCtx.signals.set_trap(SIGINT,  TrapAction::Ignore);
        mCtx.signals.set_trap(SIGQUIT, TrapAction::Ignore);
      }
      if (rfds[i] >= 0) {
        ::dup2(rfds[i], 0);
        // (Under MULTIOS `<file` adds to the pipe.)
        if (stages[i].redirected) stage_flags = static_cast<ExecFlags>(stage_flags | EF_STAGEIN);
      }
      if (wfds[i] >= 0) {
        ::dup2(wfds[i], 1);
        // The pipe takes part in the stage's own redirections (MULTIOS:
        // `echo x >f | cat` writes to both), and `|&` comes after them.
        if (stages[i].redirected) {
          stage_flags = static_cast<ExecFlags>(stage_flags | EF_STAGEOUT
                                               | (stages[i].stderr_too ? +EF_STAGEERR : 0));
        } else if (stages[i].stderr_too) {
          if (stages[i].simple and mCtx.opts.xtrace()) stage_trace.open(STDERR_FILENO);
          ::dup2(wfds[i], 2);
        }
      }
      close_pipes();
      // Each stage after the first runs inside one more `pipe` (zsh's
      // execpline2).
      mCtx.cmdstack.append(i, static_cast<char>(CS_PIPE));
      ExecState se{es.prog, stages[i].start};
      mStageChild = not async;
      // (Where the shell is done after the pipeline, its last stage isn't
      // forked in zsh, last1 == 1.)
      bool in_shell = i + 1 == n and not async and flags & EF_EXITING;
      mForkedSimple = stages[i].simple and not in_shell;
      bool def = wc_code(es.prog->prog[stages[i].start]) == WC_FUNCDEF;
      int  rc  = exec_cmd(se, stage_flags);
      // (An error that ends the stage gives its status, as one that ends a list.)
      if (mCtx.aborting) mCtx.last_exit = rc;
      if (stages[i].simple or def) forget_exit_trap();
      exit_child(rc);
    }
    if (i == 0) pgid = jc ? mChildPgid : pid;
    pids.push_back(pid);
  }
  for (s::uint32_t i = 0; i < n; ++i) {
    if (wfds[i] >= 0) ::close(wfds[i]);
    if (rfds[i] >= 0 and (async or fork_last or i + 1 < n)) ::close(rfds[i]);
  }

  // The forked stages make a job, so their statuses are recorded however
  // they are reaped.
  // As in zsh, a stage before `|&` shows as `cmd 2>&1`.
  auto texts = pipeline_stage_texts(*es.prog, pipe_pc);
  // In a function the last stage of a foreground pipeline has no text
  // (zsh's execcmd names it only outside one, `!sfcontext`): `sleep 1 | `.
  if (not async and mCtx.func_depth > 0 and not texts.empty()) texts.back().clear();
  str text;
  for (s::size_t i = 0; i < texts.size(); ++i) {
    if (i + 1 < texts.size() and wc_pipe_stderr(w, static_cast<s::uint32_t>(i)))
      texts[i] += " 2>&1";
    if (i) text += " | ";
    text += texts[i];
  }
  if (timing_job())
    for (s::size_t i = 0; i < pids.size(); ++i)
      note_job_process(pids[i], i < texts.size() ? texts[i] : str{}, true);
  auto add_process = [&](int jid, s::size_t i, pid_t pid) {
    Process p;
    p.pid    = pid;
    p.text   = i < texts.size() ? texts[i] : str{};
    p.status = ProcStatus::Running;
    mCtx.jobs.add_process(jid, s::move(p));
  };
  if (async and disown) {
    mCtx.parent_jobs.clear();
    mCtx.jobs_copied = false;
    mCtx.last_bg_pid = pids.back();
    return 0;
  }
  if (async) {
    mCtx.parent_jobs.clear();   // as for any job in the background
    mCtx.jobs_copied = false;
    int jid = mCtx.jobs.alloc(pgid, JOB_ASYNC | JOB_NOTIFY | (jc ? +JOB_PGRP : 0),
                              s::move(text), true, held_slot());
    note_job_pwd(jid);
    for (s::size_t i = 0; i < pids.size(); ++i) add_process(jid, i, pids[i]);
    mCtx.last_bg_pid = pids.back();
    if (job_control() and mCtx.zsh_subshell == 0) {
      str line = "[" + s::to_string(jid) + "]";
      for (pid_t p : pids) line += " " + s::to_string(p);
      write_tty(line + "\n");
    }
    return 0;
  }
  bool timed = timing_job() and mJobTimings.back().timed;
  int jid = mCtx.jobs.alloc(pgid, (jc ? +JOB_PGRP : 0) | (timed ? +JOB_TIMED : 0), s::move(text),
                            false, held_slot());
  note_job_pwd(jid);
  for (s::size_t i = 0; i < pids.size(); ++i) add_process(jid, i, pids[i]);

  // The last stage, in the shell with its stdin from the last pipe.
  PipeLast last;
  if (timing_job() and not texts.empty()) last.text = texts.back();
  int last_rc = 0;
  if (not fork_last) {
    SavedFds in;
    in.save(0);
    ::dup2(rfds[n - 1], 0);
    ::close(rfds[n - 1]);
    PipeLast* outer      = s::exchange(mPipeLast, &last);
    Pid       outer_pgid = s::exchange(mCtx.pipeline_pgid, jc ? pgid : 0);
    int       outer_jid  = s::exchange(mCtx.pipeline_jid, jc ? jid : 0);
    // While its last stage runs other commands in the shell, the job is
    // not the one waited for: its stages' ends run the CHLD trap (zsh's
    // job != thisjob), until the wait for them below.
    if (auto j = mCtx.jobs.get(jid)) j->get().flags |= JOB_CURSH;
    CmdStackMark mark{mCtx.cmdstack};
    mCtx.cmdstack.append(n - 1, static_cast<char>(CS_PIPE));
    ExecState se{es.prog, stages[n - 1].start};
    last_rc = exec_cmd(se, static_cast<ExecFlags>((flags & ~(EF_NOFORK | EF_EXITING))
                                                  | EF_PIPELAST
                                                  | (stages[n - 1].redirected ? +EF_STAGEIN : 0)));
    s::fflush(nullptr);
    mPipeLast          = outer;
    mCtx.pipeline_pgid = outer_pgid;
    mCtx.pipeline_jid  = outer_jid;
    if (auto j = mCtx.jobs.get(jid)) j->get().flags &= ~JOB_CURSH;
  }
  // `exit` there doesn't wait for the other stages, as in zsh.
  if (mCtx.exiting) {
    mCtx.jobs.remove(jid);
    return last_rc;
  }
  // A job stopped in the last stage took the other stages with the rest
  // of the command into a job of its own (fork_rest), in this slot.
  if (auto j = mCtx.jobs.get(jid); not j or j->get().super_pid > 0) return last_rc;
  bool in_shell = last.pid < 0 and not fork_last;
  if (not in_shell and not fork_last) add_process(jid, n - 1, last.pid);
  struct Unlink {
    ~Unlink() { for (const auto& f : files) ::unlink(f.c_str()); }

    vec<str>& files;
  } unlink_after{last.tmp_files};

  int rc = 0;
  bool was_aborting = mCtx.aborting;
  // (A last stage the shell ran itself had the signals till then.)
  if (in_shell) from = mCtx.signals.next_arrival();
  if (jc) {
    rc = wait_foreground_job(mCtx, jid, true, from);
    if (mCtx.jobs.get(jid)) return rc;   // stopped: it stays a job
  } else if (auto found = mCtx.jobs.get(jid)) {
    auto& job = found->get();
    ForegroundWait waiting{*this, from};
    for (auto& p : job.procs) {
      int status = 0;
      while (not p.done()) {
        mCtx.signals.let_kept_through(true);
        pid_t got = mCtx.signals.wait_or_signal(p.pid, &status, 0);
        mCtx.signals.let_kept_through(false);
        if (got > 0) {
          mCtx.jobs.update(got, status);
        } else if (errno != EINTR) {
          // Reaped already, as the job's record says.
          if (not p.done()) p.status = ProcStatus::Done;
        } else {
          while_waiting(jid);
          // An `exit` in a trap run meanwhile leaves at once (zsh's zexit),
          // but in a function only once it unwinds (exit_pending).
          if (mCtx.exiting and mCtx.func_depth == 0) return mCtx.exit_val;
          // Hung up: the shell goes at once (as wait_command has it).
          if (mCtx.signals.pending(SIGHUP) and not mCtx.signals.traps().trapped(SIGHUP)
              and mCtx.signals.traps().get(SIGHUP).action != TrapAction::Ignore) {
            mCtx.jobs.remove(jid);
            return 128 + SIGHUP;
          }
          // (A trap that removed the job lost its status, as
          // wait_foreground_job's.)
          if (auto now = mCtx.jobs.get(jid); not now or &now->get() != &job) {
            drop_trap_signals();
            return mCtx.last_exit;
          }
        }
      }
    }
    mCtx.pipestatus.clear();
    for (const auto& p : job.procs) mCtx.pipestatus.push_back(p.exit_code);
    mCtx.jobs.remove(jid);
    drop_trap_signals();
  }
  if (in_shell) mCtx.pipestatus.push_back(last_rc);
  // PIPEFAIL: the rightmost stage that failed.
  rc = mCtx.pipestatus.back();
  if (mCtx.opts.get(OPT_PIPEFAIL))
    for (int st : mCtx.pipestatus) if (st != 0) rc = st;
  // (As in wait_command, for a trap that ended in an error meanwhile.)
  if (mCtx.aborting and not was_aborting and not mCtx.interrupt
      and mCtx.opts.get(OPT_TRAPSASYNC))
    return mCtx.last_exit;
  return rc;
}

int Executor::exec_cmd(ExecState& es, ExecFlags flags) {
  // Whether the sublist this command makes up was parsed as simple; any
  // other command reached from here (a pipeline stage) is not.
  bool simple = s::exchange(mSimpleSublist, false);
  if (es.at_end()) return 0;
  // A command with no line of its own (the body of a short `f() cmd`)
  // keeps the line it was run from, as does a trap's own code.
  if (mEvalTrapFuncDepth != mCtx.func_depth)
    if (auto line = line_at(es)) mCtx.lineno = *line;
  // Process substitutions in the command's words (`for f in <(cmd)`) last
  // until it is done; those made outside any command go with the
  // outermost one.
  ProcSubstResources psubst;
  struct PSubstScope {
    ~PSubstScope() {
      exec->mPsubst = outer;
      exec->procsubst_release(*res);
      if (not outer) exec->procsubst_release(exec->mLooseSubst);
    }

    Executor* exec;
    ProcSubstResources* res;
    ProcSubstResources* outer;
  } psubst_scope{this, &psubst, s::exchange(mPsubst, &psubst)};
  if (not mCtx.opts.get(OPT_EXEC)) return noexec_cmd(es, simple);
  // Redirections in front of a compound command belong to it; a simple
  // command goes on with an assignment or its words.
  s::size_t pc = es.pc;
  while (wc_code(es.prog->prog[pc]) == WC_REDIR) pc += 2;
  switch (wc_code(es.prog->prog[pc])) {
    case WC_ASSIGN: case WC_SIMPLE: case WC_TYPESET:
      return exec_simple_cmd(es, flags, simple);
    default: break;
  }
  if (pc == es.pc) return exec_compound(es, flags, simple);

  vec<Redirection> redirs;
  while (wc_code(es.peek()) == WC_REDIR) redirs.push_back(fetch_redir(es));
  vec<str>        no_args;
  opt<int>        subst_status;
  bool fatal = true;
  // A failed expansion ends the command line, as for a simple command;
  // a subshell's redirections zsh expands in its child, so there it fails
  // just the subshell (even `${x?}`), with 1, and the line goes on.
  if (not expand_command(no_args, redirs, subst_status, fatal)) {
    if (wc_code(es.peek()) == WC_SUBSH) {
      mCtx.aborting = mCtx.abort_line = mCtx.hard_error = mCtx.lookup_error = false;
      mCtx.hard_only = false;
      mCtx.exiting = mCtx.exit_now = false;
      return mCtx.last_exit = 1;
    }
    if (fatal) mCtx.aborting = mCtx.abort_line = true;
    return mCtx.last_exit = 1;
  }
  // An error that ended the line in a redirection (an autoloaded parameter
  // its module didn't define): the command doesn't run, status 1.
  if (mCtx.aborting) return mCtx.last_exit = 1;
  SavedFds saved;
  saved.permanent = flags & EF_NOFORK;   // (as above)
  s::fflush(nullptr);
  bool own = mCaller and redir_body_at(*es.prog, es.pc);
  if (not apply_redirects(redirs, saved,
                          own ? static_cast<ExecFlags>(flags | EF_FUNCREDIRS) : flags)) {
    // (The caller's failure: see call_function.)
    if (own) mThisNoErrexit = mCaller->failed = true;
    return 1;
  }
  if (saved.permanent) saved.leave();
  // An EXIT trap the last command of a subshell sets is run inside it, as in
  // zsh's execlist.  (One set before it writes to where the subshell does, as
  // in the shell itself: `trap 'cat log' EXIT; { …; exit 3 } >log`.)
  const auto& traps = mCtx.signals.traps();
  bool last = (flags & EF_EXITING) and EndsAsChild and not traps.trapped(SIGEXIT);
  int rc = exec_compound(es, flags, simple);
  s::fflush(nullptr);
  if (last and traps.trapped(SIGEXIT)) saved.leave();
  return rc;
}

int Executor::noexec_cmd(ExecState& es, bool simple) {
  vec<Redirection> redirs;
  vec<str>         words;
  bool             assigns = false;
  for (;;) {
    WordCode op = wc_code(es.peek());
    if      (op == WC_ASSIGN) { es.pc += 3; assigns = true; }
    else if (op == WC_REDIR)  redirs.push_back(fetch_redir(es));
    else break;
  }
  // A here-document's or here-string's text isn't expanded (zsh's
  // execcmd_exec passes REDIR_HERESTR by).
  s::erase_if(redirs, [](const Redirection& r) {
    return r.type == REDIR_HEREDOC or r.type == REDIR_HEREDOCD or r.type == REDIR_HERESTR;
  });
  WordCode head = es.fetch();
  bool compound = wc_code(head) != WC_SIMPLE and wc_code(head) != WC_TYPESET;
  if (not compound) {
    // (typeset's assignments are not expanded, as no assignment is.)
    for (WordCode i = 0; i < wc_data(head); ++i) {
      if (wc_code(es.peek()) == WC_ASSIGN) es.pc += 3;
      else                                 words.emplace_back(es.fetch_str());
    }
  } else {
    // A compound command doesn't run; its redirections are expanded.
    es.pc += wc_cmd_skip(head);
    // (One that is all of a simple sublist gives 0: zsh's execsimple.)
    if (redirs.empty()) return simple ? 0 : mCtx.last_exit;
  }
  // Assignments alone: zsh's execsimple, status 0.
  if (words.empty() and redirs.empty()) return 0;
  opt<int> subst_status;
  bool fatal = true;
  if (not expand_command(words, redirs, subst_status, fatal, nullptr, not compound)) {
    if (fatal) mCtx.aborting = mCtx.abort_line = true;
    return mCtx.last_exit = 1;
  }
  // $? is left alone but by a command substitution, and where there is no
  // command: assignments, or words that were all empty.
  if (words.empty() and not compound and (assigns or (redirs.empty() and not subst_status)))
    return 0;
  return subst_status ? mCtx.last_exit = *subst_status : mCtx.last_exit;
}

int Executor::exec_compound(ExecState& es, ExecFlags flags, bool simple) {
  WordCode head = es.fetch();
  // A compound command has no words: run as a job (zsh's execcmd_exec) it
  // empties $_ from its start; a simple sublist (WC_SUBLIST_SIMPLE, zsh's
  // execsimple) leaves it.  A function definition sees to its own.
  if (wc_code(head) != WC_FUNCDEF and not simple) mCtx.underscore.clear();
  if (not simple) flush_xtrace_pending();   // (zsh's execcmd_exec)
  // The shell is done after it (EF_EXITING): the list a `{ }`, if, case,
  // for or `always` runs last is too (zsh's do_exec).
  bool exiting = flags & EF_EXITING;
  // ZERR, ERR_EXIT and ERR_RETURN stay off for the rest of the list's
  // sublist after a `{ }`, if, case, while, or a for, select or repeat that
  // got past its words (zsh's this_noerrexit, set as they end).
  SetOnExit no_errexit{mThisNoErrexit, wc_code(head) == WC_IF or wc_code(head) == WC_WHILE
                                         or wc_code(head) == WC_CASE
                                         or (wc_code(head) == WC_CURSH
                                             and not redir_body_at(*es.prog, es.pc - 1))};
  switch (wc_code(head)) {
    case WC_IF:       return exec_if(es, head, exiting);
    case WC_WHILE:    return exec_while(es, head);
    case WC_FOR: {
      int rc = exec_for(es, head, exiting);
      return loop_status(rc, take_broke_on_error(), true);
    }
    case WC_FOR_COND: {
      int rc = exec_for_cond(es, head);
      return loop_status(rc, take_broke_on_error(), true);
    }
    case WC_CASE:     return exec_case(es, head, exiting);
    case WC_SELECT:   return exec_select(es, head);
    case WC_REPEAT: {
      int rc = exec_repeat(es, head);
      return loop_status(rc, take_broke_on_error());
    }
    case WC_SUBSH:    return exec_subsh(es, head, flags);
    case WC_FUNCDEF:  return exec_funcdef(es, head, simple);
    case WC_COND: {
      // A `[[ ]]` run meanwhile (a math function, a trap) has its own.
      bool outer = s::exchange(mCondNoJob, simple);
      int rc = exec_cond(es, head);
      mCondNoJob = outer;
      return rc;
    }
    case WC_ARITH:    return exec_arith(es, head);
    case WC_TRY:      return exec_always(es, head, exiting);
    case WC_TIMED: {
      // `a | time b`: the timed sublist, whose failure is the pipeline's
      // (zsh's exectime runs execpline, not execlist).
      s::size_t end = es.pc + wc_cmd_skip(head);
      int rc = exec_sublist(es, EF_NOERRCHECK);
      es.pc = end;
      return rc;
    }
    case WC_CURSH: {
      s::size_t end = es.pc + wc_cmd_skip(head);
      free_command_slot();
      CmdPush cs(mCtx.cmdstack, CS_CURSH);
      int rc = exec_list(es, exiting ? EF_EXITING : EF_NONE);
      es.pc = end;
      return rc;
    }
    default:          return 0;
  }
}

// simple := (assign | redir)* WC_SIMPLE(argc) WC_STRING{argc}
//         | (assign | redir)* WC_TYPESET(n) item{n}
int Executor::exec_simple_cmd(ExecState& es, ExecFlags flags, bool simple) {
  auto fetch_assign = [&] {
    WordCode f = wc_data(es.fetch());
    Assignment a;
    a.name   = str(es.fetch_str());
    a.value  = str(es.fetch_str());
    a.append = f & WC_ASSIGN_APPEND;
    a.array  = f & WC_ASSIGN_ARRAY;
    return a;
  };
  vec<Assignment> assigns;
  vec<Redirection> redirs;
  for (;;) {
    WordCode op = wc_code(es.peek());
    if      (op == WC_ASSIGN) assigns.push_back(fetch_assign());
    else if (op == WC_REDIR)  redirs.push_back(fetch_redir(es));
    else break;
  }
  WordCode head = es.fetch();  // WC_SIMPLE or WC_TYPESET
  WordCode argc = wc_data(head);
  vec<str>        words;
  vec<Assignment> typeset_args;
  words.reserve(argc);
  for (WordCode i = 0; i < argc; ++i) {
    if (wc_code(es.peek()) == WC_ASSIGN) {
      typeset_args.push_back(fetch_assign());
      typeset_args.back().position = words.size();
    } else {
      words.emplace_back(es.fetch_str());
    }
  }
  // A first word starting with `%` names a job: `%1` is `fg %1` (`bg` or
  // `disown` before `&` or `&|`, which exec_list runs here), as zsh's
  // execcmd_exec.  AUTO_RESUME: a lone word with no redirection that
  // begins the text of a job's first command resumes it (zsh's
  // findjobnam), not in a pipeline or a forked job.
  str job_verb = s::exchange(mJobVerb, {});
  s::size_t before = words.size();
  if (not words.empty() and words[0].starts_with('%')) {
    words.insert(words.begin(), job_verb.empty() ? str("fg") : job_verb);
  } else if (mCtx.opts.get(OPT_AUTORESUME) and wc_code(head) == WC_SIMPLE
             and words.size() == 1 and redirs.empty()
             and not (flags & (EF_PIPELAST | EF_NOFORK))) {
    scan_jobs();
    if (mCtx.jobs.named(words[0])) words.insert(words.begin(), "fg");
  }
  for (auto& a : typeset_args) a.position += words.size() - before;
  mTypesetCmd = wc_code(head) == WC_TYPESET;
  int rc = exec_simple(s::move(words), s::move(assigns), s::move(redirs),
                       flags, s::move(typeset_args), simple);
  // A trap returned during its expansion: the function returns its status
  // (an assignment's too).
  bool assign_only = take_trap_return();
  if (s::exchange(mReturnAfterCommand, false) or assign_only) {
    mCtx.returning  = true;
    mCtx.return_val = rc;
  }
  return rc;
}

// if := WC_IF(HEAD, skip) branch+; the first branch whose condition
// succeeds runs.  With none, the status is 0.
int Executor::exec_if(ExecState& es, WordCode head, bool exiting) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  int rc = 0;
  bool elif = false;   // past the first condition: %_ is `elif`, `elif-then`
  while (es.pc < end) {
    WordCode branch = es.fetch();
    s::size_t next = es.pc + wc_cmd_skip(branch);
    // (The conditions aren't the last thing the shell does; the
    // branches can be.)
    ExecFlags body = exiting ? EF_EXITING : EF_NONE;
    if (wc_cmd_type(branch) == WC_IF_ELSE) {
      CmdPush cs(mCtx.cmdstack, CS_ELSE);
      rc = exec_list(es, body);
      break;
    }
    ++mCtx.noerrexit;
    ++mCtx.noerrreturn;
    int status;
    {
      CmdPush cs(mCtx.cmdstack, elif ? CS_ELIF : CS_IF);
      status = exec_list(es, EF_NONE);
    }
    end_exempt();
    --mCtx.noerrreturn;
    if (interrupted()) {
      rc = status;
      // After a `break && ! cmd` nothing runs in the other branches either:
      // an `else` leaves the status, without one it is 0.
      if (rc != 0 and not mCtx.returning and not mCtx.aborting and not mCtx.exiting) {
        while (next < end and wc_cmd_type(es.prog->prog[next]) != WC_IF_ELSE)
          next += 1 + wc_cmd_skip(es.prog->prog[next]);
        if (next >= end) rc = 0;
      }
      break;
    }
    if (status == 0) {
      CmdPush cs(mCtx.cmdstack, elif ? CS_ELIFTHEN : CS_IFTHEN);
      rc = exec_list(es, body);
      break;
    }
    elif = true;
    es.pc = next;
  }
  es.pc = end;
  return rc;
}

// while := WC_WHILE(WHILE|UNTIL, skip) body(cond) body.  The status is the
// last body's, or 0 when the body never ran.
int Executor::exec_while(ExecState& es, WordCode head) {
  s::size_t end   = es.pc + wc_cmd_skip(head);
  s::size_t cond  = es.pc;
  bool      until = wc_cmd_type(head) == WC_WHILE_UNTIL;
  int rc = 0;
  CmdPush cs(mCtx.cmdstack, until ? CS_UNTIL : CS_WHILE);
  ++mCtx.loop_depth;
  for (;;) {
    es.pc = cond;
    ++mCtx.noerrexit;
    ++mCtx.noerrreturn;
    int status = exec_list(es, EF_NONE);
    end_exempt();
    --mCtx.noerrreturn;
    // As zsh's execwhile: an error in the condition, when the condition's
    // status says stop, leaves the last body's status (0 on the first
    // pass); when it says go on, the body the error skips ends with 1.
    if (mCtx.aborting and (not mCtx.interrupt or mCtx.trap_status)) {
      // A `break` that came with the error leaves with the status as it
      // is (zsh's execwhile looks at breaks first).
      if (not mCtx.trap_status and mCtx.break_level > 0 and loop_done()
          and take_broke_on_error())
        break;
      // (A trap's `return N` in the condition itself is zsh's retflag, which
      // leaves N, as a `return` in an always block after it does; one that a
      // function took leaves just the error.)
      if (not mCtx.trap_status or not (mCtx.trap_returning or mCtx.returning))
        mCtx.last_exit = ((status == 0) == until) ? rc : 1;
      rc = mCtx.last_exit;
      break;
    }
    if (interrupted()) {
      // A `return` leaves its status; so does a `break` or `continue` when the
      // status says go on, through the body that doesn't run.  (`while continue
      // && ! cmd` says stop.)
      bool stop = (status == 0) == until;
      if (mCtx.returning or not stop) rc = status;
      bool done = loop_done();
      (void)take_broke_on_error();
      if (done or stop) break;
      continue;
    }
    if ((status == 0) == until) break;
    rc = exec_list(es, EF_NONE);
    bool done = loop_done();
    rc = loop_status(rc, take_broke_on_error());
    if (done) break;
  }
  --mCtx.loop_depth;
  es.pc = end;
  return rc;
}

bool Executor::loop_values(ExecState& es, WordCode head,
                           vec<str>& names,
                           vec<str>& values, bool* written_none) {
  names = fetch_words(es);
  if (wc_cmd_type(head) == WC_FOR_ARGS) {
    values = mCtx.positional;
    return true;
  }
  auto raw = fetch_words(es);
  if (written_none) *written_none = raw.empty();
  Expander ex{*this, mCtx};
  auto expanded = ex.words(raw);
  if (not expanded) {
    zwarn(expanded.error());
    mCtx.aborting = mCtx.abort_line = true;
    return false;
  }
  values = s::move(*expanded);
  return true;
}

// for := WC_FOR(IN|ARGS, skip) words(names) [words(values)] body.  With
// several names each pass takes that many values; missing ones are empty.
int Executor::exec_for(ExecState& es, WordCode head, bool exiting) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  vec<str> names, values;
  bool written_none = false;
  if (not loop_values(es, head, names, values, &written_none)) {
    es.pc = end;
    return 1;
  }
  // (zsh's execfor returns before its this_noerrexit for a list written
  // empty.)
  if (written_none) {
    es.pc = end;
    return 0;
  }
  SetOnExit no_errexit{mThisNoErrexit};   // see exec_compound
  if (trap_returned_in_words()) {
    es.pc = end;
    return 0;
  }
  s::size_t body = es.pc;
  int rc = 0;
  CmdPush cs(mCtx.cmdstack, CS_FOR);
  ++mCtx.loop_depth;
  for (s::size_t i = 0; i < values.size(); i += names.size()) {
    bool ok = true;
    for (s::size_t k = 0; k < names.size() and ok; ++k) {
      const str& value = i + k < values.size() ? values[i + k] : str{};
      // Traced as `name=value`, unquoted (zsh's execfor).
      if (mCtx.opts.xtrace()) trace_text(names[k] + "=" + value);
      ok = loop_var(names[k], value);
    }
    if (not ok) {
      rc = 1;
      break;
    }
    es.pc = body;
    // The last pass may be the shell's last command (zsh's execfor).
    bool last = exiting and i + names.size() >= values.size();
    rc = exec_list(es, last ? EF_EXITING : EF_NONE);
    if (loop_done()) break;
  }
  --mCtx.loop_depth;
  es.pc = end;
  return rc;
}

static bool is_blank(strv s) noexcept {
  return s.find_first_not_of(" \t\n") == strv::npos;
}

// cfor := WC_FOR_COND(0, skip) WC_STRING(init) WC_STRING(cond)
// WC_STRING(step) body.  An empty condition is true.
int Executor::exec_for_cond(ExecState& es, WordCode head) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  str init(es.fetch_str());
  str cond(es.fetch_str());
  str step(es.fetch_str());
  s::size_t body = es.pc;
  Expander ex{*this, mCtx};
  bool tracing = mCtx.opts.xtrace();
  // Under XTRACE each part is shown with its substitutions done before it
  // is evaluated, as zsh's execfor: the initialiser and the step even when
  // empty, the condition only with something in it.
  auto eval = [&](const str& raw, bool& value, bool always) {
    value = true;
    str expr = raw;
    if (tracing) {
      if (auto t = ex.heredoc(raw)) expr = s::move(*t);
      if (not always) expr.erase(0, s::min(expr.find_first_not_of(" \t"), expr.size()));
      if (always or not expr.empty()) write_trace(trace_prompt() + expr, STDERR_FILENO);
    }
    if (is_blank(expr)) return true;
    auto v = ex.math(expr);
    if (not v) {
      // As in zsh, an arithmetic error ends the command line.
      zwarn(v.error());
      mCtx.aborting = mCtx.abort_line = true;
      return false;
    }
    value = v->truthy();
    return true;
  };
  int rc = 0;
  bool value = false;
  if (not eval(init, value, true)) {
    es.pc = end;
    return 1;
  }
  SetOnExit no_errexit{mThisNoErrexit};   // see exec_compound
  if (trap_returned_in_words()) {
    es.pc = end;
    return 0;
  }
  mCtx.last_exit = 0;   // (as exec_repeat's)
  CmdPush cs(mCtx.cmdstack, CS_FOR);
  ++mCtx.loop_depth;
  for (;;) {
    if (not eval(cond, value, false)) {
      rc = 1;
      break;
    }
    // (A `$(…)` in the condition or the step leaves its status: zsh's lastval.)
    rc = mCtx.last_exit;
    if (not value) break;
    es.pc = body;
    mCtx.last_exit = rc = exec_list(es, EF_NONE);
    if (loop_done()) break;
    if (not eval(step, value, true)) {
      rc = 1;
      break;
    }
  }
  --mCtx.loop_depth;
  es.pc = end;
  return rc;
}

// Patterns are compiled once per text and options, as a loop runs the same
// `case` or `[[ = ]]` again and again.  The reference lasts until the next
// call.
const CompiledPattern& Executor::cached_pattern(const str& pat) {
  bool ext = mCtx.opts.extended_glob(), mb = mCtx.opts.multibyte();
  str  key = str{ext ? 'e' : '-', mb ? 'm' : '-', mCtx.opts.get(OPT_SHGLOB) ? 's' : '-',
                 mCtx.opts.get(OPT_KSH_GLOB) ? 'k' : '-'}
            + (mCtx.pattern_disables ? s::to_string(mCtx.pattern_disables) : str{}) + ':' + pat;
  auto found = mPatterns.find(key);
  if (found == mPatterns.end()) {
    if (mPatterns.size() >= 4096) mPatterns.clear();
    found = mPatterns.emplace(s::move(key), CompiledPattern::compile(pat, false, ext, mb)).first;
  }
  return found->second;
}

// A pattern of `prog` at position `at`, written `raw`, expanded `pat`: in
// a function's body one with nothing to expand is compiled the first time
// and kept (zsh's prog->pats); any other is compiled as cached_pattern does.
const CompiledPattern& Executor::kept_pattern(const CompiledProgram& prog, s::size_t at,
                                              strv raw, const str& pat) {
  if (not prog.keeps_patterns or at >= prog.prog.size()) return cached_pattern(pat);
  // What a position that has expansions holds, so it is looked at once.
  static const auto Expands = s::make_shared<const CompiledPattern>();
  auto key = static_cast<s::uint32_t>(at);
  auto it  = s::lower_bound(prog.patterns.begin(), prog.patterns.end(), key,
                            [](const auto& e, s::uint32_t k) { return e.first < k; });
  if (it == prog.patterns.end() or it->first != key) {
    bool plain = raw.find_first_of("$`'\"\\") == strv::npos and not raw.starts_with('~')
                 and not raw.starts_with('=');
    it = prog.patterns.insert(
        it, {key, plain ? s::make_shared<const CompiledPattern>(cached_pattern(pat)) : Expands});
  }
  return it->second == Expands ? cached_pattern(pat) : *it->second;
}

// case := WC_CASE(HEAD, skip) WC_STRING(subject) arm*.  After a matching
// arm, `;;` ends the case, `;&` runs the next arm's body unconditionally
// and `;|` goes on testing the arms after it.
int Executor::exec_case(ExecState& es, WordCode head, bool exiting) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  Expander ex{*this, mCtx};
  // An error in the word or a pattern ends the line, but zsh's execcase
  // goes on under its errflag: nothing more is expanded or run, while the
  // arms are still tried as written (errored_text, errored_match) and
  // traced.  The status is then 0 unless an arm matched, which leaves it
  // as it was.  True when the shell leaves at once (`${x?}` in a script):
  // nothing more is done.
  bool erred = false, matched = false;
  auto fail = [&](const ShellError& e) {
    zwarn(e);
    erred = true;
    mCtx.aborting = mCtx.abort_line = true;
    return mCtx.exit_now;
  };
  auto finish = [&] {
    es.pc = end;
    if (mCtx.exit_now) return 1;
    if (not matched) mCtx.last_exit = 0;
    return mCtx.last_exit;
  };
  strv written = es.fetch_str();
  auto subject = ex.scalar(written);
  str  word;
  if (subject) {
    word = s::move(*subject);
    // A TRAPxxx that failed in the word ends the line with status 0 (zsh's
    // execcase doesn't check errflag); a trap's `return` there makes the
    // function return 0.
    if ((mCtx.aborting and mCtx.trap_failed) or trap_returned_in_words()) {
      es.pc = end;
      return mCtx.last_exit = 0;
    }
    // An autoloaded parameter its module didn't define ends the line with
    // 0 (zsh's execcase: no pattern matches under errflag, so lastval is
    // 0).
    if (mCtx.lookup_failing()) {
      es.pc = end;
      return mCtx.last_exit = 0;
    }
  } else {
    if (fail(subject.error())) return finish();
    word = errored_text(written);
  }
  int  rc   = 0;
  bool fall = false;
  CmdPush cs(mCtx.cmdstack, CS_CASE);
  vec<str> group;   // a group's alternatives' patterns (kept for each arm)
  str      rest;    // the text after a group's first alternative
  while (es.pc < end) {
    WordCode arm = es.fetch();
    s::size_t next = es.pc + wc_cmd_skip(arm);
    bool match = fall;
    s::size_t words_at = es.pc;
    vec<str> alts = fetch_words(es);
    // `(a|b)`: zsh's one pattern for the group (see Expander::pattern),
    // expanded whole before it is tried.
    bool grouped = (wc_cmd_type(arm) & WC_CASE_GROUPED) and alts.size() > 1;
    // zsh's par_case drops the blanks before a `(…)`'s `|` and `)`, quoted
    // or not: a `\` left there quotes nothing (`(\<tab>)` matches the empty
    // string), so it goes before the alternative is expanded.
    bool closed = wc_cmd_type(arm) & WC_CASE_GROUPED;
    auto expand = [&](s::size_t k) {
      strv w = alts[k];
      if (closed and w.ends_with('\\') and ends_in_lone_backslash(w)) w.remove_suffix(1);
      return w;
    };
    // Under XTRACE each arm tried is a line, as zsh's execcase: `case
    // word (pat | pat)`, a group's alternatives joined by `|`, up to the
    // one that matches; it waits in the pending trace meanwhile (so a
    // message from a pattern shows in the middle of it).
    bool tracing = not match and mCtx.opts.xtrace();
    if (tracing) xtrace_pending() += trace_prompt() + "case " + word + " (";
    // What is left of a pattern after an error (all of it once one was
    // told before it), traced and tried as zsh's execcase does then.
    auto errored = [&](strv text, bool failed, bool sep) {
      strv left = failed ? errored_text(text) : text;
      if (tracing) xtrace_pending() += (sep ? " | " : "") + trace_written(left);
      match = errored_match(left, word);
    };
    group.clear();
    if (grouped and not match) {
      bool failed = false;
      if (not erred) {
        // (Only a `~` or `=cmd` at its start reads the text after the
        // first alternative; any other just needs some.)
        rest = "|";
        if (alts[0].starts_with('~') or alts[0].starts_with('=')) {
          rest.clear();
          for (s::size_t j = 1; j < alts.size(); ++j) (rest += j > 1 ? "|" : "") += expand(j);
        }
        for (s::size_t k = 0; k < alts.size(); ++k) {
          auto pat = k == 0 ? ex.pattern(expand(k), rest) : ex.pattern(expand(k), {}, false);
          if (not pat) {
            if (fail(pat.error())) return finish();
            failed = true;
            break;
          }
          group.push_back(s::move(*pat));
        }
      }
      if (erred) {
        // zsh's group is one pattern: what its expansion left of it.
        str all;
        for (s::size_t k = 0; k < alts.size(); ++k) all += (k ? "|" : "") + alts[k];
        errored(all, failed, false);
      } else {
        for (s::size_t k = 0; tracing and k < group.size(); ++k)
          xtrace_pending() += (k ? "|" : "") + trace_pattern(group[k], k == 0);
      }
    }
    for (s::size_t k = 0; k < alts.size() and not match and not (grouped and erred); ++k) {
      if (erred) {
        errored(alts[k], false, k);
        continue;
      }
      s::size_t at = words_at + 1 + k;
      strv raw = expand(k);
      str one;
      if (not grouped) {
        auto pat = ex.pattern(raw);
        if (not pat) {
          if (fail(pat.error())) return finish();
          errored(alts[k], true, k);
          continue;
        }
        if (tracing) xtrace_pending() += (k ? " | " : "") + trace_pattern(*pat, true);
        one = s::move(*pat);
      }
      const str& pat = grouped ? group[k] : one;
      const CompiledPattern* cp = &kept_pattern(*es.prog, at, raw, pat);
      PatternMatch pm;
      match = cp->matches(word, &pm);
      bool bad = cp->bad();
      CompiledPattern held;   // (looking at another pattern can drop *cp)
      // zsh compiles a group whole, before it is tried: those after the one
      // that matches are looked at just then, where they can be bad.
      for (s::size_t j = k + 1; grouped and match and not bad and j < group.size(); ++j) {
        if (group[j].find_first_of("[]()#^~") == str::npos) continue;
        if (cp != &held) held = *s::exchange(cp, &held);
        bad = kept_pattern(*es.prog, words_at + 1 + j, expand(j), group[j]).bad();
      }
      if (bad and grouped) {
        // (Values may open a group in one and close it in another.)
        str whole;
        for (const auto& g : group) (whole += &g == group.data() ? "" : "|") += g;
        held  = cached_pattern(whole);
        cp    = &held;
        bad   = held.bad();
        match = held.matches(word, &pm);
        k     = group.size();
      }
      if (bad) {
        match = false;
        // As in zsh: the command line ends, with status 0.  A group is
        // named whole.
        str shown = glob_unescape(pat);
        if (grouped) {
          shown.clear();
          for (s::size_t j = 0; j < group.size(); ++j)
            shown += (j ? "|" : "") + glob_unescape(group[j]);
        }
        zwarnf("bad pattern: %s", shown.c_str());
        erred = true;
        mCtx.aborting = mCtx.abort_line = true;
        continue;
      }
      if (match)
        set_match_params(mCtx.params, *cp, word, 0, word.size(), pm,
                         mCtx.opts.get(OPT_KSH_ARRAYS));
    }
    if (tracing) write_trace(")", STDERR_FILENO);
    if (not match) {
      es.pc = next;
      continue;
    }
    matched = true;
    // Only an arm ended by `;;` can be the shell's last (zsh's execcase).
    // After an error the body isn't run (zsh's execlist under errflag),
    // but an empty one still makes the status 0.
    bool last = exiting and wc_case_end(arm) == WC_CASE_BREAK;
    if (not erred) rc = exec_list(es, last ? EF_EXITING : EF_NONE);
    else if (wc_code(es.prog->prog[es.pc]) != WC_LIST) mCtx.last_exit = 0;
    if ((interrupted() and not erred) or wc_case_end(arm) == WC_CASE_BREAK) break;
    fall  = wc_case_end(arm) == WC_CASE_FALL;
    es.pc = next;
  }
  if (erred) return finish();
  es.pc = end;
  return rc;
}

namespace {

// What select reads its choices through: zsh's fdopen(dup(0)) and
// fgets(buf, 256): a buffer of the file's block size, filled as stdio
// fills it, so a select takes more of a pipe than its line (a select
// nested in it, or a `read` in its body, finds that gone), and a line
// of 255 bytes or more comes in pieces.  Closing it puts a seekable
// file's offset back to the end of what was used, as fclose does.
struct SelectInput {
  SelectInput() : fd(::dup(STDIN_FILENO)) {
    struct stat st{};
    if (fd >= 0 and ::fstat(fd, &st) == 0 and st.st_blksize > 0)
      size = static_cast<s::size_t>(st.st_blksize);
  }
  ~SelectInput() {
    if (fd < 0) return;
    if (s::size_t left = buf.size() - at; left > 0)
      (void)::lseek(fd, -static_cast<off_t>(left), SEEK_CUR);
    ::close(fd);
  }
  SelectInput(const SelectInput&) = delete;
  SelectInput& operator=(const SelectInput&) = delete;

  // fgets: up to a newline (kept off) or 255 bytes; nullopt at the end.
  opt<str> line() {
    str out;
    while (out.size() < 255) {
      if (at == buf.size() and not fill()) break;
      char c = buf[at++];
      if (c == '\n') return out;
      out += c;
    }
    if (out.empty() and at == buf.size() and eof) return s::nullopt;
    return out;
  }

  str       buf;
  s::size_t at   = 0;
  s::size_t size = 1024;   // BUFSIZ
  int       fd;
  bool      eof  = false;

protected:
  bool fill() {
    if (fd < 0) eof = true;   // no stdin to dup: its end at once
    if (eof) return false;
    buf.resize(size);
    at = 0;
    for (;;) {
      ssize_t n = ::read(fd, buf.data(), size);
      if (n < 0 and errno == EINTR) continue;
      buf.resize(n > 0 ? static_cast<s::size_t>(n) : 0);
      eof = n <= 0;
      return n > 0;
    }
  }
};

}  // namespace

// select := WC_SELECT(IN|ARGS, skip), laid out like for.  Prints the menu
// and $PS3 on stderr, reads a line into $REPLY and sets the name to the
// chosen value (empty for anything else); an empty line shows the menu
// again.  Ends at end of input or on `break`.
int Executor::exec_select(ExecState& es, WordCode head) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  vec<str> names, values;
  if (not loop_values(es, head, names, values)) {
    es.pc = end;
    return 1;
  }
  // A failed autoload in the words: 1, the line ends (zsh's execselect).
  if (mCtx.lookup_failing()) {
    es.pc = end;
    return mCtx.last_exit = 1;
  }
  // A trap's `return` in the words: zsh still shows the menu and reads one
  // choice, but runs no body (retflag), and the function returns 0.
  bool returned = trap_returned_in_words();
  // (At the top, where it is an `exit`, nothing is shown.)
  if ((mCtx.returning and not returned) or (mCtx.exiting and mCtx.exit_now)) {
    es.pc = end;
    return mCtx.last_exit;
  }
  s::size_t body = es.pc;
  int rc = 0;
  if (values.empty()) {
    es.pc = end;
    return 0;
  }
  SetOnExit no_errexit{mThisNoErrexit};   // see exec_compound
  // The menu in columns down then across, as wide as $COLUMNS allows and
  // $LINES - 2 rows at a time from row `start`; the row to go on from, 0
  // when all are shown (zsh's selectlist).
  auto show_menu = [&](s::size_t start) {
    auto number = [&](strv name, long dflt) {
      auto p = mCtx.params.lookup(name);
      long n = p and p->get().is_set() ? s::strtol(p->get().scalar().c_str(), nullptr, 10) : 0;
      return n > 0 ? static_cast<s::size_t>(n) : static_cast<s::size_t>(dflt);
    };
    s::size_t columns = number("COLUMNS", 80), lines = number("LINES", 24);
    s::size_t longest = 1, count = values.size();
    for (const str& v : values) longest = s::max(longest, v.size());
    ++longest;
    for (s::size_t n = count; n; n /= 10) ++longest;
    s::size_t across = (columns - 1) / (longest + 3), width = 0;
    if (across == 0) across = 1;
    else             width  = (columns - 1) / across;
    s::size_t rows = (count + across - 1) / across;
    // (zsh compares with an unsigned difference: LINES=1 has no limit.)
    s::size_t page = static_cast<s::size_t>(static_cast<long>(lines) - 2);
    str menu;
    s::size_t row = start;
    for (; row != rows and row - start < page; ++row) {
      for (s::size_t i = row; i < count; i += rows) {
        str item = s::to_string(i + 1) + ") " + values[i];
        menu += item;
        if (item.size() < width) menu.append(width - item.size(), ' ');
      }
      menu += '\n';
    }
    s::fputs(menu.c_str(), stderr);
    return row < rows ? row : 0;
  };
  CmdPush cs(mCtx.cmdstack, CS_SELECT);
  ++mCtx.loop_depth;
  s::size_t more = show_menu(0);
  bool menu = false;
  SelectInput input;
  for (;;) {
    if (menu) more = show_menu(more);
    auto ps3 = mCtx.params.lookup("PS3");
    str prompt = expand_prompt((ps3 and ps3->get().is_set()) ? ps3->get().scalar() : "?# ");
    s::fprintf(stderr, "%s", prompt.c_str());
    s::fflush(stderr);
    auto line = input.line();
    if (not line) {
      // At the end of the input $REPLY is emptied (zsh's execselect).
      mCtx.params.check_warn("REPLY", "scalar");   // (zsh's setsparam)
      (void)mCtx.params.set_scalar("REPLY", str{});
      s::fputc('\n', stderr);
      break;
    }
    menu = line->empty();
    if (menu) continue;
    mCtx.params.check_warn("REPLY", "scalar");
    (void)mCtx.params.set_scalar("REPLY", *line);
    // The number at the start, as atoi reads it (`1x` is 1).
    long n = s::strtol(line->c_str(), nullptr, 10);
    str choice = (n >= 1
                  and static_cast<s::size_t>(n) <= values.size())
                       ? values[static_cast<s::size_t>(n) - 1] : str{};
    // A failed assignment is zsh's zerr: the line ends, the status stays.
    if (not assign_var(names[0], s::move(choice), true) or returned) break;
    es.pc = body;
    rc = exec_list(es, EF_NONE);
    // (The status is the body's even after an error, a trap's too.)
    bool done = loop_done();
    (void)take_broke_on_error();
    if (done) break;
  }
  --mCtx.loop_depth;
  es.pc = end;
  return rc;
}

// repeat := WC_REPEAT(0, skip) WC_STRING(count) body; the count is an
// arithmetic expression, the word expanded as one first, quotes removed
// (zsh's execrepeat: singsub, then mathevali: `repeat '?'` is $? times).
int Executor::exec_repeat(ExecState& es, WordCode head) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  Expander ex{*this, mCtx};
  auto text = ex.scalar(es.fetch_str());
  Result<MathNum> count = text ? ex.eval_math(*text) : s::unexpected(text.error());
  if (not count) {
    zwarn(count.error());
    mCtx.aborting = mCtx.abort_line = true;
    es.pc = end;
    return 1;
  }
  SetOnExit no_errexit{mThisNoErrexit};   // see exec_compound
  if (trap_returned_in_words()) {
    es.pc = end;
    return 0;
  }
  s::size_t body = es.pc;
  int rc = 0;
  mCtx.last_exit = 0;   // (zsh's execrepeat: also the body's first $?)
  CmdPush cs(mCtx.cmdstack, CS_REPEAT);
  ++mCtx.loop_depth;
  for (s::int64_t i = 0, n = count->as_int(); i < n; ++i) {
    es.pc = body;
    rc = exec_list(es, EF_NONE);
    if (loop_done()) break;
  }
  --mCtx.loop_depth;
  es.pc = end;
  return rc;
}

// subsh := WC_SUBSH(0, skip) body, run in a forked copy of the shell.
// With EF_NOFORK (already in a child of its own: a pipeline stage, a lone
// background job) the body runs in that child without another fork; as
// the last thing the shell does (EF_EXITING) with no trap set, in the
// shell itself, which becomes the subshell (zsh's fake exec).  Either way
// the body is the last the process runs.
int Executor::exec_subsh(ExecState& es, WordCode head, ExecFlags flags) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  bool in_place = (flags & EF_EXITING) and not (flags & EF_NOFORK) and runs_in_place();
  // POSIX_JOBS: a `( … )` forked in the foreground keeps job control.
  mKeepJobControl = mCtx.opts.get(OPT_POSIXJOBS) and job_control() and not in_place
                and not (flags & EF_NOFORK);
  pid_t pid = (flags & EF_NOFORK) or in_place ? 0 : fork_command(flags, ChildKind::Subshell);
  mKeepJobControl = false;
  if (pid < 0) {
    es.pc = end;
    return 1;
  }
  if (in_place) enter_child(ChildKind::Subshell, false, true);
  // A foreground pipeline's stage kept every trap; as the subshell it is,
  // it resets them now.
  if (pid == 0 and s::exchange(mStageChild, false)) enter_child(ChildKind::Subshell, true);
  if (pid == 0) exit_child(exec_list(es, EF_EXITING));
  es.pc = end;
  return wait_command(pid);
}

// funcdef := WC_FUNCDEF(NAMED, skip) words(names) body: copies the body
// out and stores it under each name.  WC_FUNCDEF(ANON, skip) body
// words(args) calls the body at once with the args.
int Executor::exec_funcdef(ExecState& es, WordCode head, bool simple) {
  s::size_t end = es.pc + wc_cmd_skip(head);
  // The line the definition starts on is line 0 of the body's $LINENO.
  s::uint32_t def_line = es.pc > 0 and es.pc - 1 < es.prog->line_map.size()
                       ? es.prog->line_map[es.pc - 1] : 0;
  // In an eval its lines count from the eval's (execfuncdef's
  // funcstack->flineno + lineno).
  s::uint32_t eval_line =
      not mCtx.funcstack.empty() and mCtx.funcstack.back().kind == ExecContext::Frame::Eval
      ? mCtx.funcstack.back().fline : 0;
  // `function -T`: traced as after `functions -T`.
  s::uint8_t traced = (wc_cmd_type(head) & WC_FUNCDEF_TRACED) ? FN_TRACED_LOCAL : 0;
  if (wc_cmd_type(head) & WC_FUNCDEF_ANON) {
    s::size_t begin = es.pc;
    es.pc = body_end(*es.prog, begin);
    ProgRef body = extract_body(*es.prog, begin, es.pc);
    body->trace     = traced;
    body->line_base = def_line;
    body->eval_line = eval_line;
    body->sticky    = mCtx.sticky;
    auto raw = fetch_words(es);
    es.pc = end;
    Expander ex{*this, mCtx};
    auto args = ex.words(raw);
    if (not args) {
      // The command line ends, as for any command's words.
      zwarn(args.error());
      mCtx.aborting = mCtx.abort_line = true;
      return 1;
    }
    // A trap's `return` in its arguments: as for a named function, it
    // doesn't run and the caller goes on, the loops around it ending.
    if (take_trap_return()) {
      mCtx.returning = false;
      end_loops(mCtx.loop_depth);
      return mCtx.last_exit;
    }
    // $_ is its last argument, as for any command.
    mCtx.underscore = args->empty() ? str{} : args->back();
    args->insert(args->begin(), "(anon)");
    // Traced as a command of that name with its arguments, as zsh's.
    if (mCtx.opts.xtrace()) {
      str line;
      for (const auto& w : *args) line += (line.empty() ? "" : " ") + shell_quote(w);
      trace_text(line);
    }
    xtrace_fd() = -1;   // its body traces to its fd 2, as a function's does
    free_command_slot();   // (zsh runs it through execshfunc too)
    int rc = call_function(body, *args);
    // PRINT_EXIT_VALUE, as zsh's execfuncdef (in a subshell too).
    if (rc != 0 and not mCtx.exiting) print_exit_value(rc, true);
    return rc;
  }
  // The names are expanded as words, as zsh's execfuncdef does: `'if'()`
  // defines `if`, `$n()` the value of $n.
  auto raw = fetch_words(es);
  Expander ex{*this, mCtx};
  if (simple) ex.process_substitution_needs_job();
  auto names = ex.words(raw);
  if (not names) {
    zwarn(names.error());
    mCtx.aborting = mCtx.abort_line = true;
    es.pc = end;
    return 1;
  }
  ProgRef body = extract_body(*es.prog, es.pc, end);
  body->line_base = def_line;
  body->eval_line = eval_line;
  body->sticky    = mCtx.sticky;   // zsh's shfunc_set_sticky
  body->keeps_patterns = true;
  body->redir_body = (wc_cmd_type(head) & WC_FUNCDEF_REDIRS) != 0;
  body->trace = traced;
  // A traced function that redefines itself stays traced (zsh's
  // execfuncdef).
  const ExecContext::Frame* running =
      mCtx.funcstack.empty() or mCtx.funcstack.back().kind != ExecContext::Frame::Function
      ? nullptr : &mCtx.funcstack.back();
  for (auto& name : *names) {
    if (running and running->name == name)
      if (auto old = mCtx.functions.find(name); old != mCtx.functions.end())
        body->trace = static_cast<s::uint8_t>(
            body->trace | (old->second->trace & (FN_TRACED | FN_TRACED_LOCAL)));
    // TRAPINT() { … } is the trap for SIGINT, and so on.
    if (name.starts_with("TRAP"))
      if (auto sig = SignalTable::name_to_sig(strv(name).substr(4));
          sig and not s::isdigit(static_cast<unsigned char>(name[4])))
        mCtx.signals.set_trap(*sig, TrapAction::Function, {}, body);
    mCtx.autoloads.erase(name);
    mCtx.function_files[name] = mCtx.source_name.empty() ? mCtx.arg0 : mCtx.source_name;
    mCtx.functions[s::move(name)] = body;
  }
  mCtx.underscore.clear();
  es.pc = end;
  return 0;
}

// cond := WC_COND(type, skip) …, a `[[ ]]` tree (see wordcode.h).  The
// status is 0 when true, 1 when false, 2 on an error and 3 for `-o` with
// no such option.  Operands are expanded without splitting or globbing;
// the right side of = == != is a pattern, of =~ an extended regex, and
// -eq … -ge compare arithmetic expressions.

// Under XTRACE, as zsh's execcond and evalcond: PS4 and `[[` wait in the
// pending trace (xtrace_pending), each part evaluated is added as it is,
// operands expanded, and ` ]]` ends the line; a message on the way shows
// in the middle of it, as in zsh.
int Executor::exec_cond(ExecState& es, WordCode head) {
  int rc = 0;
  // (Pushed after the trace's prompt, as zsh's execcond.)
  opt<CmdPush> cs;
  if (mCondTrace or not mCtx.opts.xtrace()) {
    // (The left of a `&&` or `||` is in the same `[[`.)
    if (not mCtx.cmdstack.ends_with(static_cast<char>(CS_COND)))
      cs.emplace(mCtx.cmdstack, CS_COND);
    rc = exec_cond_node(es, head);
  } else {
    xtrace_pending() += trace_prompt() + "[[";
    cs.emplace(mCtx.cmdstack, CS_COND);
    mCondTrace = true;
    rc = exec_cond_node(es, head);
    mCondTrace = false;
    // An error that exits the shell at once (`${x?}`) leaves the line as
    // it is, as zsh's zexit does.
    if (mCtx.exit_now) xtrace_pending().clear();
    else write_trace(" ]]", STDERR_FILENO);
  }
  // A TRAPxxx that failed in a word leaves the test's status, the failed
  // substitution expanding to nothing, as zsh's.  A trap's `return` there:
  // the function returns the test's status.
  if (mCtx.aborting and mCtx.trap_status) mCtx.last_exit = rc;
  if (take_trap_return())
    mCtx.return_val = rc;
  return rc;
}

// The right side of = == != as xtrace shows it, zsh's
// quote_tokenized_output: what is active in the pattern as it is, a
// quoted special character (or blank) escaped, a quoted tab, newline or
// carriage return as `$'\t'`, and so on.
// `start`: the pattern starts there (a group's later alternative doesn't).
static str trace_pattern(strv pat, bool start) {
  str out;
  for (s::size_t i = 0; i < pat.size(); ++i) {
    char c = pat[i];
    bool quoted = c == '\\' and i + 1 < pat.size();
    if (quoted) c = pat[++i];
    else if (c != ' ' and c != '\t' and c != '\n' and c != '\r' and c != '$'
             and not (c == '=' and i == 0 and start)) {
      out += c;
      continue;
    }
    switch (c) {
      case '\t': out += "$'\\t'"; continue;
      case '\n': out += "$'\\n'"; continue;
      case '\r': out += "$'\\r'"; continue;
      case '\\': case '<': case '>': case '(': case '|': case ')': case '^':
      case '#': case '~': case '[': case ']': case '*': case '?': case '$':
      case ' ':
        out += '\\';

      break; case '=':
        if (i <= 1 and start) out += '\\';

      break; default: break;
    }
    out += c;
  }
  return out;
}

// Whether a word ends in a `\` that quotes nothing (an odd number of them
// at its end).
static bool ends_in_lone_backslash(strv w) {
  s::size_t n = 0;
  while (n < w.size() and w[w.size() - 1 - n] == '\\') ++n;
  return n % 2 == 1;
}

// What zsh's substitution leaves of a word as written when it fails: it
// cuts the text at the first substitution (`$`, `` ` ``) not in single
// quotes, so `x${a[1+]}y` is `x`; a word with none (`~nouser`, `=nope`)
// is left whole.
static strv errored_text(strv w) {
  bool dq = false;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\') ++i;
    else if (c == '"') dq = not dq;
    else if (c == '\'' and not dq) {
      auto q = w.find('\'', i + 1);
      if (q == strv::npos) break;
      i = q;
    } else if (c == '$' or c == '`') return w.substr(0, i);
  }
  return w;
}

// Whether a pattern as written matches the word under zsh's errflag: its
// patmatch then stops at once, so only a pure string (no active pattern
// character or substitution) can match, as the same text.
static bool errored_match(strv w, strv subject) {
  str  text;
  bool dq = false;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\' and i + 1 == w.size()) break;
    if (c == '\\') {
      char n = w[++i];
      if (n == '\n') continue;
      if (dq and n != '$' and n != '`' and n != '"' and n != '\\') text += c;
      text += n;
    } else if (c == '"') {
      dq = not dq;
    } else if (dq) {
      if (c == '$' or c == '`') return false;
      text += c;
    } else if (c == '\'') {
      auto q = w.find('\'', i + 1);
      if (q == strv::npos) return false;
      text.append(w.substr(i + 1, q - i - 1));
      i = q;
    } else if (strv("*?[]()|<>^#~$`{}").find(c) != strv::npos or (c == '=' and i == 0)) {
      return false;
    } else {
      text += c;
    }
  }
  return text == subject;
}

// A character zsh's quote_tokenized_output writes as it is not active.
static void trace_literal(str& out, char c) {
  if (c == '\t' or c == '\n' or c == '\r') {
    out += c == '\t' ? "$'\\t'" : c == '\n' ? "$'\\n'" : "$'\\r'";
    return;
  }
  if (strv("\\<>(|)^#~[]*?$ ").find(c) != strv::npos) out += '\\';
  out += c;
}

// The index of the `)` closing the `(` at w[i], quotes skipped (or the
// end).
static s::size_t paren_close(strv w, s::size_t i) {
  int depth = 0;
  for (; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\') ++i;
    else if (c == '\'' or c == '"') {
      auto q = w.find(c, i + 1);
      if (q == strv::npos) return w.size();
      i = q;
    } else if (c == '(') ++depth;
    else if (c == ')' and --depth == 0) return i;
  }
  return w.size();
}

// A pattern as written as zsh's quote_tokenized_output shows it when its
// singsub, under errflag, left it as the lexer made it: zsh's tokens (the
// quotes, `\`, `$`, `` ` `` and the active pattern characters) as written,
// other special characters escaped, a command or math substitution's text
// within its parentheses (`$((1+2))` is `$(\(1+2\))`) and $'…''s as quoted.
static str trace_written(strv w) {
  str  out;
  bool dq = false;
  // `…`'s text from w[at], the first `` ` ``, or $(…)'s, from its `(`:
  // as quoted.  Where it ends.
  auto tick = [&](s::size_t at) {
    out += '`';
    for (++at; at < w.size() and w[at] != '`'; ++at) {
      if (w[at] == '\\' and at + 1 < w.size()) trace_literal(out, w[at++]);
      trace_literal(out, w[at]);
    }
    if (at < w.size()) out += '`';
    return at;
  };
  auto cmd = [&](s::size_t at) {
    s::size_t close = paren_close(w, at);
    out += '(';
    for (s::size_t j = at + 1; j < close; ++j) trace_literal(out, w[j]);
    if (close < w.size()) out += ')';
    return close;
  };
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (c == '\\') {
      // (One that quotes nothing, left by par_case, is zsh's Bnull.)
      if (i + 1 == w.size()) {
        out += c;
        break;
      }
      char n = w[++i];
      if (n == '\n') continue;
      if (dq and n != '$' and n != '`' and n != '"' and n != '\\') {
        trace_literal(out, c);
        --i;
        continue;
      }
      out += '\\';
      trace_literal(out, n);
    } else if (c == '"') {
      dq = not dq;
      out += c;
    } else if (c == '$') {
      out += c;
      if (i + 1 < w.size() and w[i + 1] == '(') i = cmd(i + 1);
      else if (not dq and i + 1 < w.size() and w[i + 1] == '\'') {
        out += '\'';
        for (i += 2; i < w.size() and w[i] != '\''; ++i) {
          if (w[i] == '\\' and i + 1 < w.size()) trace_literal(out, w[i++]);
          trace_literal(out, w[i]);
        }
        if (i < w.size()) out += '\'';
      }
    } else if (c == '`') {
      i = tick(i);
    } else if (dq) {
      trace_literal(out, c);
    } else if (c == '\'') {
      out += c;
      for (++i; i < w.size() and w[i] != '\''; ++i) trace_literal(out, w[i]);
      if (i < w.size()) out += c;
    } else if (c == ' ' or c == '\t' or c == '\n') {
      trace_literal(out, c);
    } else {
      out += c;
    }
  }
  return out;
}

// A module condition's name as zsh's tracemodcond prints it: still
// tokenized, each `-` its Dash token (0x9b).
static str trace_mod_name(strv name) {
  str out(name);
  s::replace(out.begin(), out.end(), '-', '\x9b');
  return out;
}

// `!`, `&&` and `||` go down their right side in a loop, so a long chain
// (laid out to the right by the parser) needs no recursion; a left
// operand that is a chain of its own, from parentheses, recurses.
int Executor::exec_cond_node(ExecState& es, WordCode head) {
  s::size_t end  = es.pc + wc_cmd_skip(head);
  bool      flip = false;   // under an odd number of `!`
  int       rc   = 0;
  auto note = [&](strv s) { if (mCondTrace) xtrace_pending() += s; };
  for (;;) {
    WordCode type = wc_cmd_type(head);
    if (type == WC_COND_NOT) {
      note(" !");
      flip = not flip;
      head = es.fetch();
      continue;
    }
    if (type != WC_COND_AND and type != WC_COND_OR) {
      rc = exec_cond_leaf(es, head);
      break;
    }
    if (stack_low()) {
      zwarnf("condition nested too deeply");
      mCtx.aborting = mCtx.abort_line = true;
      rc = 2;
      break;
    }
    bool is_and = type == WC_COND_AND;
    rc = exec_cond(es, es.fetch());
    // Only the status counts, also after an error or a `return`: zsh's
    // evalcond has no errflag check there (cond.c); `||` goes on after
    // `-o` with no such option (3) as after a false test.
    if (not (is_and ? rc == 0 : rc == 1 or rc == 3) or mCtx.exit_now) break;
    note(is_and ? " &&" : " ||");
    head = es.fetch();
  }
  es.pc = end;
  return flip and rc < 2 ? 1 - rc : rc;
}

// A `[[ ]]` pattern word as written, quoted characters escaped and the
// quotes dropped, nothing expanded.
static str pattern_as_written(strv w) {
  str  out;
  char quote = 0;
  for (s::size_t i = 0; i < w.size(); ++i) {
    char c = w[i];
    if (quote) {
      if (c == quote) quote = 0;
      else {
        if (quote == '"' and c == '\\' and i + 1 < w.size()) c = w[++i];
        out += '\\';
        out += c;
      }
    } else if (c == '\'' or c == '"') {
      quote = c;
    } else if (c == '\\' and i + 1 < w.size()) {
      out += c;
      out += w[++i];
    } else {
      out += c;
    }
  }
  return out;
}

// The word up to its first `$` or backquote that isn't quoted.
static strv before_substitution(strv w) {
  bool dq = false;
  for (s::size_t i = 0; i < w.size(); ++i) {
    if (w[i] == '\\') ++i;
    else if (w[i] == '"') dq = not dq;
    else if (w[i] == '\'' and not dq) i = s::min(w.find('\'', i + 1), w.size());
    else if (w[i] == '$' or w[i] == '`') return w.substr(0, i);
  }
  return w;
}

// An operand of `[[ ]]` whose expansion fails is told and ends the line,
// but the condition goes on with the word as written, up to its first
// substitution (zsh's cond_subst: prefork cut it there); not so when it
// leaves the shell at once (`${x?}`).
Result<str> Executor::cond_operand(Result<str> r, strv word, bool pattern) {
  if (r or mCtx.exit_now) return r;
  zwarn(r.error());
  mCtx.aborting = mCtx.abort_line = true;
  mCondNoJobFailed = r.error().kind == ErrorKind::ProcSubstNoJob
                 and r.error().message.starts_with("process substitution <");
  word = before_substitution(word);
  return pattern ? pattern_as_written(word) : str(word);
}

// A primary of `[[ ]]`: a string, a unary or binary test, or a module's
// condition.
int Executor::exec_cond_leaf(ExecState& es, WordCode head) {
  s::size_t leaf_at = es.pc;
  s::size_t end = es.pc + wc_cmd_skip(head);
  Expander ex{*this, mCtx};
  if (mCondNoJob) ex.process_substitution_needs_job();
  ex.pattern_process_substitution();
  // After an error zsh's prefork expands nothing, so the rest of the
  // condition sees its words as written (cond.c's singsub under errflag):
  // a string keeps its quotes, a pattern drops them.
  auto as_written = [&] { return mCtx.aborting; };
  auto scalar = [&](strv w) -> Result<str> {
    if (as_written()) return str(w);
    // A word ending in a (#q…) qualifier list is globbed, its matches
    // joined (zsh's cond_subst).
    // The list's `(`, `#` and `)` must be unquoted.
    if (mCtx.opts.extended_glob() and w.ends_with(')') and w.rfind("(#q") != strv::npos
        and ends_in_hash_q(pattern_as_written(w))) {
      auto m = ex.words(vec<str>{str(w)});
      if (not m) return cond_operand(s::unexpected(m.error()), w, false);
      str out;
      for (s::size_t k = 0; k < m->size(); ++k) out += (k ? " " : "") + (*m)[k];
      return out;
    }
    return cond_operand(ex.scalar(w), w, false);
  };
  auto pattern = [&](strv w) -> Result<str> {
    if (as_written()) return pattern_as_written(w);
    return cond_operand(ex.pattern(w), w, true);
  };
  // Status 2 is an error that ends the command line, as zsh's execcond
  // makes it.
  auto finish = [&](int rc) {
    es.pc = end;
    if (rc == 2) mCtx.aborting = mCtx.abort_line = true;
    return rc;
  };
  // A failed expansion that leaves the shell at once.
  auto fail = [&](const ShellError& e) {
    zwarn(e);
    mCtx.aborting = mCtx.abort_line = true;
    return finish(1);
  };
  // zsh's evalcond under XTRACE: each part after a blank, the operands
  // expanded (a module's condition shows its words as written).
  auto note = [&](strv s) { if (mCondTrace) xtrace_pending() += s; };
  switch (wc_cmd_type(head)) {
    case WC_COND_STR: {
      // `[[ word ]]` is zsh's `-n word`.
      auto word = scalar(es.fetch_str());
      if (not word) return fail(word.error());
      note(" -n " + shell_quote(*word));
      return finish(word->empty() ? 1 : 0);
    }
    case WC_COND_UNARY: {
      str op(es.fetch_str());
      auto arg = scalar(es.fetch_str());
      if (not arg) return fail(arg.error());
      note(" " + op + " " + shell_quote(*arg));
      return finish(cond_unary(op, *arg, mCtx, ""));
    }
    case WC_COND_MOD: {
      str op(es.fetch_str());
      vec<strv> raw;
      for (WordCode k = 1; k < wc_cmd_skip(head); ++k) raw.push_back(es.fetch_str());
      // A module's prefix condition (zsh's COND_MOD), its module autoloaded.
      const CondDef* cd = op.size() > 1 and op[0] == '-'
                              ? mCtx.modules.find_cond(strv(op).substr(1), false) : nullptr;
      auto argc = static_cast<int>(raw.size());
      if (not cd or argc < cd->min_args or (cd->max_args >= 0 and argc > cd->max_args)) {
        zwarnf("unknown condition: %s", op.c_str());
        return finish(2);
      }
      note(" " + trace_mod_name(op));
      for (strv w : raw) note(" " + str(w));
      vec<str> args;
      for (strv w : raw) {
        // Patterns keep their quoting, as zsh hands them over tokenized.
        auto arg = pattern(w);
        if (not arg) return fail(arg.error());
        args.push_back(s::move(*arg));
      }
      return finish(cd->prefix_fn(args, mCtx));
    }
    default: break;
  }
  str op(es.fetch_str());
  strv lhs_word = es.fetch_str();
  strv rhs_word = es.fetch_str();
  if (cond_is_numeric(op)) {
    // The operands are words, expanded and then evaluated.  As in zsh, an
    // error ends the command line, the failed side counting as the value
    // read before text left over (`1@` is 1, zsh's matheval), else 0, and
    // the right side after a failed left one as 0, in the comparison that
    // gives the status.
    strv words[2] = {lhs_word, rhs_word};
    str  texts[2];
    for (int k = 0; k < 2; ++k) {
      auto text = scalar(words[k]);
      if (not text) return fail(text.error());
      texts[k] = s::move(*text);
    }
    note(" " + shell_quote(texts[0]) + " " + op + " " + shell_quote(texts[1]));
    MathNum side[2];
    for (int k = 0; k < 2 and not mCtx.aborting; ++k) {
      auto v = ex.eval_math(texts[k]);
      if (v) {
        side[k] = *v;
        continue;
      }
      zwarn(v.error());
      side[k] = last_math_value();
      mCtx.aborting = mCtx.abort_line = true;
      break;
    }
    // After a failed TRAPxxx, zsh's matheval gives 0 for every operand
    // while errflag is set.
    if (mCtx.aborting and mCtx.trap_failed) side[0] = side[1] = MathNum{};
    return finish(cond_numeric(op, side[0], side[1]));
  }
  // `=~` is zsh/regex's -regex-match, or under RE_MATCH_PCRE zsh/pcre's
  // -pcre-match (zsh's COND_REGEX), and `a -NAME b` a module's infix
  // condition: shown as written, before their words are expanded.
  bool regex = op == "=~";
  const CondDef* module = nullptr;
  str mod_name;
  if (regex) {
    bool pcre = mCtx.opts.get(OPT_REMATCHPCRE);
    str name = pcre ? "pcre-match" : "regex-match";
    (void)mCtx.modules.ensure_feature(pcre ? "zsh/pcre" : "zsh/regex", "C:", &name);
    module = mCtx.modules.find_cond(name, true);
    if (not module) {
      zwarnf("-%s not available for regex", name.c_str());
      mCtx.aborting = mCtx.abort_line = true;
      return finish(2);
    }
    mod_name = "-" + name;
  } else if (op.size() > 1 and op[0] == '-' and op != "-nt" and op != "-ot" and op != "-ef") {
    module = mCtx.modules.find_cond(strv(op).substr(1), true);
    if (not module) {
      zwarnf("unknown condition: %s", op.c_str());
      return finish(2);
    }
    mod_name = trace_mod_name(op);
  }
  if (module) note(" " + str(lhs_word) + " " + mod_name + " " + str(rhs_word));
  auto lhs = scalar(lhs_word);
  if (not lhs) return fail(lhs.error());
  if (op == "=" or op == "==" or op == "!=") {
    // zsh expands the pattern once for the trace, after the left side and
    // the operator are shown, and again to match it.
    if (mCondTrace) {
      note(" " + shell_quote(*lhs) + " " + op + " ");
      bool before = mCtx.aborting;
      auto shown = pattern(rhs_word);
      if (not shown) return fail(shown.error());
      // zsh shows the word as it is when its expansion fails.
      bool failed = mCtx.aborting and not before;
      note(failed ? str(before_substitution(rhs_word)) : trace_pattern(*shown, true));
    }
    mCondNoJobFailed = false;
    auto pat = pattern(rhs_word);
    if (not pat) return fail(pat.error());
    // A pattern that failed at a `<(` is no pattern: 2, as zsh's patcompile
    // takes that token for a numeric glob's.
    if (s::exchange(mCondNoJobFailed, false)) return finish(2);
    // After a failed TRAPxxx, zsh's patmatch stops at errflag before any
    // glob operator matches: only a plain string can be equal.
    if (as_written()) {
      bool equal = not has_glob_chars(*pat, mCtx.opts.extended_glob())
                   and glob_unescape(*pat) == *lhs;
      return finish(equal == (op != "!=") ? 0 : 1);
    }
    const CompiledPattern& cp = kept_pattern(*es.prog, leaf_at, rhs_word, *pat);
    if (cp.bad()) {
      zwarnf("bad pattern: %s", glob_unescape(*pat).c_str());
      mCtx.aborting = mCtx.abort_line = true;
      return finish(2);
    }
    PatternMatch pm;
    bool match = cp.matches(*lhs, &pm);
    if (match)
      set_match_params(mCtx.params, cp, *lhs, 0, lhs->size(), pm, mCtx.opts.get(OPT_KSH_ARRAYS));
    return finish(match == (op != "!=") ? 0 : 1);
  }
  auto rhs = scalar(rhs_word);
  if (not rhs) return fail(rhs.error());
  // zsh/regex and zsh/pcre: $MATCH and the rest, or $BASH_REMATCH.
  if (regex) return finish(module->fn(*lhs, *rhs, mCtx) == 0 ? 0 : 1);
  if (module) return finish(module->fn(*lhs, *rhs, mCtx));
  note(" " + shell_quote(*lhs) + " " + op + " " + shell_quote(*rhs));
  if (op == "<")  return finish(*lhs < *rhs ? 0 : 1);
  if (op == ">")  return finish(*lhs > *rhs ? 0 : 1);
  return finish(cond_file_binary(op, *lhs, *rhs));
}

// arith := WC_ARITH(0, 1) WC_STRING(expr).  Status 0 when the value is
// non-zero, 1 when it is zero, 2 on an error.
int Executor::exec_arith(ExecState& es, WordCode) {
  Expander ex{*this, mCtx};
  strv expr = es.fetch_str();
  str traced;
  // As zsh's execarith under XTRACE: PS4 and `((` wait in the pending
  // trace while the substitutions run, then the expression with them done
  // follows, then any error evaluating it, then ` ))`.
  struct EndTrace {
    ~EndTrace() {
      if (not on) return;
      if (ctx.exit_now) xtrace_pending().clear();
      else write_trace(" ))", STDERR_FILENO);
    }
    const ExecContext& ctx;
    bool on;
  } end_trace{mCtx, mCtx.opts.xtrace()};
  if (end_trace.on) xtrace_pending() += trace_prompt() + "((";
  CmdPush cs(mCtx.cmdstack, CS_MATH);   // after the prompt (zsh's execarith)
  if (end_trace.on) {
    auto t = ex.heredoc(expr);
    if (not t) {
      zwarn(t.error());
      return 2;
    }
    traced = s::move(*t);
    xtrace_pending() += " " + traced;
    expr = traced;
  }
  auto v = ex.math(expr, end_trace.on ? '\0' : ')');
  // An autoloaded parameter that wasn't defined: the message, then the
  // status 2 and the line goes on (zsh's execarith clears errflag).
  if (mCtx.take_lookup_error()) return mCtx.last_exit = 2;
  // A TRAPxxx that failed during the expansion: 2.  zsh's execarith clears
  // the error but not the trap's retflag, so the function returns 2, and
  // at the top just the line ends (the EXIT trap still runs).
  if (mCtx.aborting and mCtx.trap_failed) {
    mCtx.returning = mCtx.return_line = mCtx.trap_returning;
    mCtx.aborting  = mCtx.abort_line = false;
    mCtx.end_trap_abort();
    if (mCtx.returning) mCtx.return_val = 2;
    return mCtx.last_exit = 2;
  }
  if (mCtx.aborting and mCtx.trap_status) return mCtx.last_exit = 2;
  if (mCtx.exiting) trap_exit_ends(2);
  // A trap's `return` there: the function returns the test's status.
  if (take_trap_return())
    mCtx.return_val = v ? (v->truthy() ? 0 : 1) : 2;
  if (not v) {
    zwarn(v.error());
    return 2;
  }
  return v->truthy() ? 0 : 1;
}

// try := WC_TRY(0, skip) body body(always).  The always block runs however
// the first one ended, as zsh's exectry: a break, continue, return or exit
// pending from the first block is held while it runs and then goes on,
// unless the always block started one of the same kind (or an exit in place
// of a return).  An error that ended the first block is held too, as
// $TRY_BLOCK_ERROR: the always block may clear it to go on.  The status is
// the first block's, also for a `return` in the always block.  An exit that
// leaves at once (exit_now) skips the block.
int Executor::exec_always(ExecState& es, WordCode head, bool exiting) {
  s::size_t end    = es.pc + wc_cmd_skip(head);
  s::size_t always = body_end(*es.prog, es.pc);
  mCtx.interrupt = false;
  int rc;
  {
    CmdPush cs(mCtx.cmdstack, CS_CURSH);
    ++mTryDepth;
    rc = exec_list(es, EF_NONE);
    --mTryDepth;
  }
  es.pc = end;
  if (mCtx.exiting and mCtx.exit_now) return rc;
  // (An error, maybe a trap's, ended it: zsh's endval is what $? was, or
  // errflag, 1, or 2 for an interrupt.)
  if (mCtx.aborting) rc = mCtx.last_exit != 0 ? mCtx.last_exit : mCtx.interrupt ? 2 : 1;
  auto held = s::tuple{mCtx.break_level, mCtx.continuing, mCtx.returning,
                       mCtx.return_val, mCtx.exiting, mCtx.exit_val,
                       mCtx.return_depth, mCtx.return_forced, mCtx.return_line};
  auto saved_try  = s::pair{mCtx.try_error, mCtx.try_interrupt};
  bool abort_line = mCtx.abort_line, interrupt = mCtx.aborting and mCtx.interrupt;
  bool trap_abort = mCtx.aborting and mCtx.trap_returning;
  bool rebroken   = mCtx.trap_rebroken;
  auto trap_error = s::pair{mCtx.trap_status, mCtx.trap_failed};
  bool exit_failed = mCtx.trap_exit_failed, lookup_error = mCtx.lookup_error;
  bool trap_exit  = s::exchange(mTrapExit, false) and mCtx.exiting;
  // zsh's exectry clears errflag for the block and puts back only
  // ERRFLAG_ERROR and ERRFLAG_INT: the try block's `${x?}` (ERRFLAG_HARD)
  // is gone after it, and with only that left (`. file` that ended in
  // one) there is no error to hold.
  bool hard_only = mCtx.hard_error and mCtx.hard_only;
  mCtx.hard_error = mCtx.hard_only = false;
  mCtx.try_error     = trap_exit or (mCtx.aborting and not interrupt and not hard_only) ? 1 : 0;
  mCtx.try_interrupt = interrupt ? 1 : 0;
  mCtx.aborting    = mCtx.abort_line = mCtx.interrupt = false;
  // (An error of the block's own is no trap's: ERR_EXIT acts on it.  But at a
  // script's top under ERR_RETURN, where zsh has left without the block, the
  // trap's status stays.)
  if (rebroken or mCtx.func_depth > 0 or not mCtx.opts.get(OPT_ERRRETURN)) mCtx.end_trap_abort();
  mCtx.break_level = 0;
  mCtx.continuing  = false;
  mCtx.returning   = false;
  mCtx.exiting     = false;
  mCtx.return_depth = -1;
  mCtx.trap_returning = mTopTrapReturn = false;
  es.pc = always;
  {
    CmdPush cs(mCtx.cmdstack, CS_ALWAYS);
    exec_list(es, exiting ? EF_EXITING : EF_NONE);
  }
  es.pc = end;
  // At a script's top ERR_RETURN is ERR_EXIT: a trap's `return N` that ends
  // the block leaves with N.  (One that ends the try list doesn't leave
  // before the block has run, as it does in zsh.)  Else its error is dropped
  // with the block's others, but the code goes on returning (retflag).
  bool block_returned = mCtx.trap_returning and not mCtx.returning;
  if (mCtx.trap_returning and mTopTrapReturn) trap_return_failed(mCtx.last_exit);
  // As in zsh, an error in the always block itself is dropped unless the
  // first block's still stands; so is an interrupt.  Not a `${x?}` of the
  // block's own (ERRFLAG_HARD, which exectry leaves): it still ends the line.
  bool block_hard = mCtx.hard_error;
  // (An `exit` in a TRAPxxx function goes on as it was, but for whether
  // the `always` blocks around see its error.)
  bool still_erring = mCtx.try_error != 0;
  if (trap_exit) mCtx.try_error = 0;
  mCtx.aborting   = mCtx.try_error != 0 or mCtx.try_interrupt != 0 or block_hard;
  mCtx.hard_only  = block_hard and mCtx.try_error == 0;
  mCtx.abort_line = mCtx.aborting and abort_line;
  if (not mCtx.aborting) {
    mCtx.end_trap_abort();
  } else {
    mCtx.trap_exit_failed = mCtx.trap_exit_failed or exit_failed;
    mCtx.lookup_error     = mCtx.lookup_error or lookup_error;
    if (trap_abort) {
      mCtx.trap_returning = true;
      mCtx.trap_rebroken  = rebroken or mCtx.break_level > 0;
    } else if (block_returned) {   // (retflag stays, beside the try list's error)
      mCtx.trap_returning = true;
    }
    // (Not one a trap in the block set: its error is dropped.)
    if (trap_error.first or interrupt)
      s::tie(mCtx.trap_status, mCtx.trap_failed) = trap_error;
  }
  mCtx.interrupt  = mCtx.try_interrupt != 0;
  s::tie(mCtx.try_error, mCtx.try_interrupt) = saved_try;
  // A pending `exit` goes on whatever the block did (zsh's exit_pending: the
  // function's end takes it up again), and so does a `return` after a
  // `break` or `continue` there (exectry puts back retflag, breaks and
  // contflag each by itself).
  if (not mCtx.exiting and (s::get<4>(held) or not mCtx.returning)) {
    s::tie(mCtx.returning, mCtx.return_val, mCtx.exiting, mCtx.exit_val,
           mCtx.return_depth, mCtx.return_forced, mCtx.return_line)
        = s::tuple{s::get<2>(held), s::get<3>(held), s::get<4>(held), s::get<5>(held),
                   s::get<6>(held), s::get<7>(held), s::get<8>(held)};
    if (trap_exit) mTrapExit = still_erring;
  } else if (mCtx.returning and s::get<2>(held) and s::get<7>(held)
             and s::get<6>(held) == mCtx.func_depth) {
    // A trap's `return N` stays forced (zsh's TRAP_STATE_FORCE_RETURN)
    // when ERR_RETURN ended the block.
    s::tie(mCtx.return_depth, mCtx.return_forced) = s::pair{mCtx.func_depth, true};
  } else if (not mCtx.returning) {
    mCtx.return_depth = s::get<6>(held);
  }
  if (mCtx.break_level == 0) mCtx.break_level = s::get<0>(held);
  if (not mCtx.continuing)   mCtx.continuing  = s::get<1>(held);
  // A TRAPxxx that failed in the first block also set zsh's retflag, which
  // a TRY_BLOCK_ERROR=0 doesn't clear: the code goes on returning.
  if ((trap_abort or block_returned) and not mCtx.aborting and not mCtx.exiting)
    mCtx.returning = mCtx.return_line = true;   // a script's top: just the line
  if (mCtx.returning) mCtx.return_val = rc;
  mCtx.last_exit = rc;   // the try list's status, as zsh's exectry
  mTryEndedChild = mCtx.aborting;
  return rc;
}

// ---------------------------------------------------------------------------
// SavedFds: RAII restore of fds overwritten by builtin redirections.
// ---------------------------------------------------------------------------

// Helpers that `restore` put off.  Only a forked child, or the shell once it
// has become a last `( … )` itself, waits for them, as it ends (exit_child);
// the shell never does, so it only counts them.
static vec<Pid>  LateHelpers;
static s::size_t LateCount   = 0;       // all put off so far
// The redirections of the command a forked child is done with (SavedFds::leave).
static SavedFds  ChildFds;

static void put_off(Pid pid) {
  ++LateCount;
  if (EndsAsChild) LateHelpers.push_back(pid);
}

// The number the shell's fds stay below.
static int fd_scan_end() noexcept {
  long top = ::sysconf(_SC_OPEN_MAX);
  return top < 0 or top > 4096 ? 4096 : static_cast<int>(top);
}

// The process's open fds (with the one that lists them); all numbers where
// there is no /dev/fd.
static vec<int> open_fds() {
  vec<int> fds;
  if (DIR* dir = ::opendir("/dev/fd")) {
    while (const dirent* e = ::readdir(dir))
      if (s::isdigit(static_cast<unsigned char>(e->d_name[0]))) fds.push_back(s::atoi(e->d_name));
    ::closedir(dir);
  }
  if (fds.empty())
    for (int fd = 0, top = fd_scan_end(); fd < top; ++fd) fds.push_back(fd);
  return fds;
}

static void wait_helper(Pid pid) noexcept {
  int status;
  while (::waitpid(pid, &status, 0) < 0 and errno == EINTR) {}
}

bool SavedFds::save(int dst) {
  Signals.vacate(dst);
  for (const auto& e : entries) if (e.dst == dst) return true;
  if (permanent) {
    entries.push_back({dst, -1});
    return true;
  }
  int backup = fcntl(dst, F_DUPFD_CLOEXEC, 10);
  if (backup < 0 and errno == EBADF) {
    // dst is not currently open; remember so we can close it on restore.
    entries.push_back({dst, -1});
    return true;
  }
  if (backup < 0) return false;
  note_shell_fd(backup);
  entries.push_back({dst, backup});
  return true;
}

void SavedFds::leave() noexcept {
  if (ChildFds.tees.empty()) ChildFds.late_before = late_before;
  // (Nothing more is put back then: the copies are closed too.)
  for (const auto& e : entries) {
    ChildFds.entries.push_back({e.dst, -1});
    if (e.backup >= 0) ChildFds.entries.push_back({e.backup, -1});
  }
  ChildFds.tees.insert(ChildFds.tees.end(), tees.begin(), tees.end());
  entries.clear();
  tees.clear();
}

void SavedFds::commit() noexcept {
  for (const auto& e : entries)
    if (e.backup >= 0) ::close(e.backup);
  entries.clear();
  tees.clear();
}

void SavedFds::restore() noexcept {
  // Output a builtin left in stdio goes where it was redirected; when that
  // fails (`type echo >&-`) it is dropped, not written to the restored fd
  // later.
  if (not entries.empty()) (void)flush_stdout();
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    // A signal pipe moved there meanwhile (below 10 under a low limit)
    // stays: the user's fd of that number counts as closed.  Under a
    // backup it moves out of the way.
    if (it->backup < 0) {
      if (not Signals.is_self_pipe(it->dst)) ::close(it->dst);
    } else {
      Signals.vacate(it->dst);
      ::dup2(it->backup, it->dst);
      ::close(it->backup);
    }
  }
  entries.clear();
  if (tees.empty()) return;
  // As zsh waits for its multio processes: the next command sees all the
  // output in the files.  A child that is done with its command (permanent;
  // zsh's doesn't wait) puts it off for any other pipe it has too, as a
  // helper can depend on that one (a coprocess's, `exec 5> >(…)`).  So can it
  // on a helper put off while the command ran.
  bool late = LateCount > late_before;
  for (int fd : open_fds()) {
    struct stat st{};
    if (::fstat(fd, &st) != 0 or not (S_ISFIFO(st.st_mode) or S_ISSOCK(st.st_mode))) continue;
    if (permanent and fd > STDERR_FILENO and not Signals.is_self_pipe(fd)) late = true;
    auto held = s::partition(tees.begin(), tees.end(), [&](const Helper& h) {
      return h.ino != st.st_ino or h.dev != st.st_dev;
    });
    for (auto it = held; it != tees.end(); ++it) put_off(it->pid);
    tees.erase(held, tees.end());
  }
  for (const Helper& h : tees)
    if (late) put_off(h.pid);
    else      wait_helper(h.pid);
  tees.clear();
}

void SavedFds::add_helper(Pid pid, int pipe) {
  struct stat st{};
  (void)::fstat(pipe, &st);
  if (tees.empty()) late_before = LateCount;
  tees.push_back({st.st_ino, st.st_dev, pid});
}

// The last thing a forked child does: waits for the helpers `restore` left,
// once no fd is open that could keep them from ending.
static void wait_helpers() noexcept {
  if (LateHelpers.empty()) return;
  for (int fd = 0, top = fd_scan_end(); fd < top; ++fd) ::close(fd);
  for (Pid pid : LateHelpers) wait_helper(pid);
}

// The fd a redirection operator applies to by default: 0 for those that
// read, 1 for the rest.
static int default_fd(RedirType t) noexcept {
  switch (t) {
    case REDIR_READ: case REDIR_READWRITE: case REDIR_HEREDOC:
    case REDIR_HEREDOCD: case REDIR_HERESTR: case REDIR_IN_DUP:
    case REDIR_PROC_IN:
      return 0;

    break; default:
      return 1;
  }
}

// The fd named by the target of `>&N` / `<&N`, none when it is not a
// number.  As in zsh, a number too big for an int wraps.
static opt<int> parse_fd_target(const str& s) {
  if (s.empty()) return s::nullopt;
  s::uint64_t v = 0;
  for (char c : s) {
    if (not s::isdigit(static_cast<unsigned char>(c))) return s::nullopt;
    v = v * 10 + static_cast<s::uint64_t>(c - '0');
  }
  return static_cast<int>(static_cast<s::uint32_t>(v));
}

// Writes all of `n` bytes; false on an error.
static bool write_all(int fd, const char* p, s::size_t n) {
  while (n > 0) {
    ssize_t w = ::write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += w;
    n -= static_cast<s::size_t>(w);
  }
  return true;
}

// $TMPPREFIX, the start of zsh's temp file names.
static str tmp_prefix(const ExecContext& ctx) {
  if (auto p = ctx.params.lookup("TMPPREFIX"); p and p->get().is_set()) return p->get().scalar();
  return "/tmp/zsh";
}

// A here-document's or here-string's text, in a temp file named after
// $TMPPREFIX that is open for reading and already removed (zsh's
// getherestr and gettempfile): like zsh's it can be read again from the
// start, and a `select` that reads ahead puts back what it didn't use.
// -1 (errno set) when no file can be made.
static int heredoc_body_fd(strv body, const str& prefix) {
  str tmpl = prefix + "XXXXXX";
  int fd = ::mkstemp(tmpl.data());
  if (fd < 0) return -1;
  // Readable by the shell whatever the umask (zsh's gettempfile).
  ::fchmod(fd, S_IRUSR | S_IWUSR);
  bool ok = write_all(fd, body.data(), body.size());
  int err = errno;
  ::close(fd);
  int in = ok ? ::open(tmpl.c_str(), O_RDONLY | O_NOCTTY) : -1;
  if (not ok) errno = err;
  ::unlink(tmpl.c_str());
  return in;
}

// The fd of a process substitution's pipe as the command gets it, as
// /dev/fd/N: open across exec.
static int keep_open(int fd) {
  ::fcntl(fd, F_SETFD, 0);
  forget_shell_fd(fd);
  return fd;
}

// In a process substitution's child: without job control, `<(…)` and
// `=(…)` read nothing from the command's stdin, as zsh's async subshells
// do.
static void stdin_from_null() {
  int fd = ::open("/dev/null", O_RDONLY);
  if (fd < 0) return;
  if (fd != 0) {
    ::dup2(fd, 0);
    ::close(fd);
  }
}

// Fork a subshell that runs `src` with its stdout piped to a fresh fd.
// Returns the read end for the parent to pass as /dev/fd/N.  On failure
// returns -1.  Used for <(cmd).
int Executor::procsubst_in(const CompiledProgram& prog, Pid* child, const vec<int>& others) {
  ++mProcSubsts;
  int pfd[2];
  if (not pipe_high(pfd)) return -1;
  s::fflush(nullptr);
  if (mPsubst and not mPsubst->from) mPsubst->from = mCtx.signals.next_arrival();
  pid_t pid = ::fork();
  if (pid < 0) { ::close(pfd[0]); ::close(pfd[1]); return -1; }
  if (pid == 0) {
    bool jc = job_control();
    enter_child(ChildKind::Subshell);
    // As any asynchronous child without job control, zsh's `<( … )`
    // doesn't see Ctrl-C.
    if (not jc) {
      mCtx.signals.set_trap(SIGINT,  TrapAction::Ignore);
      mCtx.signals.set_trap(SIGQUIT, TrapAction::Ignore);
    }
    for (int fd : others) ::close(fd);
    ::close(pfd[0]);
    ::dup2(pfd[1], 1);
    ::close(pfd[1]);
    if (not jc) stdin_from_null();
    mCtx.eval_context.emplace_back("outsubst");   // $ZSH_EVAL_CONTEXT
    mCtx.cmdstack.push_back(static_cast<char>(CS_CMDSUBST));
    exit_child(exec_parsed(prog, true));
  }
  if (child) *child = pid;
  ::close(pfd[1]);
  return keep_open(pfd[0]);
}

// Fork a subshell that runs `src` with its stdin piped from a fresh fd.
// Returns the write end for the parent to pass as /dev/fd/N.
int Executor::procsubst_out(const CompiledProgram& prog, Pid* child, const vec<int>& others) {
  ++mProcSubsts;
  int pfd[2];
  if (not pipe_high(pfd)) return -1;
  s::fflush(nullptr);
  if (mPsubst and not mPsubst->from) mPsubst->from = mCtx.signals.next_arrival();
  pid_t pid = ::fork();
  if (pid < 0) { ::close(pfd[0]); ::close(pfd[1]); return -1; }
  if (pid == 0) {
    bool jc = job_control();
    enter_child(ChildKind::Subshell);
    // As `<( … )`, an asynchronous child that doesn't see Ctrl-C.
    if (not jc) {
      mCtx.signals.set_trap(SIGINT,  TrapAction::Ignore);
      mCtx.signals.set_trap(SIGQUIT, TrapAction::Ignore);
    }
    for (int fd : others) ::close(fd);
    ::close(pfd[1]);
    ::dup2(pfd[0], 0);
    ::close(pfd[0]);
    mCtx.eval_context.emplace_back("insubst");   // $ZSH_EVAL_CONTEXT
    mCtx.cmdstack.push_back(static_cast<char>(CS_CMDSUBST));
    exit_child(exec_parsed(prog, true));
  }
  if (child) *child = pid;
  ::close(pfd[0]);
  return keep_open(pfd[1]);
}

// Run `src` with its stdout captured into a fresh temp file and return
// the file's path, named after $TMPPREFIX as zsh's are.  Used for =(cmd).
str Executor::procsubst_eq(const CompiledProgram& prog) {
  str tmpl = tmp_prefix(mCtx) + "XXXXXX";
  int fd = move_high(::mkstemp(tmpl.data()));
  if (fd < 0) return {};
  s::fflush(nullptr);
  pid_t pid = ::fork();
  if (pid < 0) { ::close(fd); ::unlink(tmpl.c_str()); return {}; }
  if (pid == 0) {
    bool jc = job_control();
    enter_child(ChildKind::Subshell);
    ::dup2(fd, 1);
    ::close(fd);
    if (not jc) stdin_from_null();
    mCtx.eval_context.emplace_back("equalsubst");   // $ZSH_EVAL_CONTEXT
    mCtx.cmdstack.push_back(static_cast<char>(CS_CMDSUBST));
    exit_child(exec_parsed(prog, true));
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 and errno == EINTR) {}
  ::close(fd);
  return tmpl;
}

// Forks the MULTIOS helper, as zsh's closemn: for an output (`input`
// false) a tee, copying what arrives on `pipe` to every fd of `fds` until
// no writer of `pipe` is left; for an input a cat, copying each of `fds`
// in turn to `pipe`.  Every other fd is closed in it, so it keeps no pipe
// open.  Returns the pid, or -1.
static pid_t spawn_multio(int pipe, const vec<int>& fds, bool input) {
  s::fflush(nullptr);
  pid_t pid = ::fork();
  if (pid != 0) return pid;
  Signals.child_reset(ChildKind::Other);
  for (int fd = 0, top = fd_scan_end(); fd < top; ++fd)
    if (fd != pipe and s::find(fds.begin(), fds.end(), fd) == fds.end()) ::close(fd);
  char buf[4096];
  auto copy = [&](int from, auto&& write) {
    for (;;) {
      ssize_t n = ::read(from, buf, sizeof buf);
      if (n < 0 and errno == EINTR) continue;
      if (n <= 0) break;
      write(static_cast<s::size_t>(n));
    }
  };
  if (input) {
    for (int fd : fds) copy(fd, [&](s::size_t n) { write_all(pipe, buf, n); });
  } else {
    copy(pipe, [&](s::size_t n) { for (int fd : fds) write_all(fd, buf, n); });
  }
  _exit(0);
}

// Opens the file of a redirection that writes, as zsh does.  Without
// CLOBBER (and not forced by `>|`), `>` creates the file but opens an
// existing one only when it is not a regular file (a device, a fifo) or,
// with CLOBBER_EMPTY, an empty one; `>>` creates nothing unless
// APPEND_CREATE is set.  -1 with errno on failure.
static int open_output(const OptionState& opts, const str& path, bool append,
                       bool force) {
  int  base    = O_WRONLY | O_NOCTTY | O_CLOEXEC;
  bool clobber = force or opts.get(OPT_CLOBBER);
  if (append) {
    if (clobber or opts.get(OPT_APPENDCREATE)) base |= O_CREAT;
    return ::open(path.c_str(), base | O_APPEND, 0666);
  }
  if (clobber) return ::open(path.c_str(), base | O_CREAT | O_TRUNC, 0666);
  int fd = ::open(path.c_str(), base | O_CREAT | O_EXCL, 0666);
  if (fd >= 0) return fd;
  int err = errno;
  fd = ::open(path.c_str(), base);
  if (fd >= 0) {
    struct stat st{};
    if (::fstat(fd, &st) == 0
        and (not S_ISREG(st.st_mode) or (opts.get(OPT_CLOBBEREMPTY) and st.st_size == 0)))
      return fd;
    ::close(fd);
  }
  errno = err;
  return -1;
}

// The redirections are made in order, as zsh's execcmd does.  Under
// MULTIOS the second output redirection to an fd splits it: the fd
// becomes a pipe to a tee that writes to what the fd went to before and
// to the new target, and later ones add targets.  The tee is forked once
// the redirections are done, or before another redirection reads from
// the fd (`>a 2>&1 >b`: the error output goes to a only).  The second
// input redirection splits it the same way, the fd then a pipe from a cat
// of the sources in order; an input after an output to the fd (or the
// other way round) is zsh's "file mode mismatch".
static Result<vec<Redirection>> expand_redirection(Expander& ex, const OptionState& opts,
                                                   Redirection r);

bool Executor::apply_redirects(const vec<Redirection>& redirs,
                               SavedFds& saved, ExecFlags flags) {
  flush_xtrace_pending();   // to the stderr it was meant for
  bool multios = mCtx.opts.get(OPT_MULTIOS);
  // fds redirected (zsh's mfds): once split, the tee's targets or the
  // cat's sources, and the helper's end of the pipe.
  struct Stream { vec<int> fds; int pipe = -1; bool input = false; };
  s::map<int, Stream> streams;
  // In a pipeline stage, the pipe is fd 1's first output (or fd 0's first
  // input), and `|&` is a `2>&1` after the command's own redirections.
  if ((flags & EF_STAGEOUT) and multios) streams[1];
  if ((flags & EF_STAGEIN) and multios) streams[0].input = true;
  vec<Redirection> stage_err;
  if (flags & EF_STAGEERR) stage_err.push_back({REDIR_MERGE, 2, "1"});

  // Forks the tee or cat of fd's stream, if it was split.
  auto finish = [&](int fd) {
    auto it = streams.find(fd);
    if (it == streams.end() or it->second.pipe < 0) return true;
    Stream& m = it->second;
    bool  input = m.input;
    pid_t pid = spawn_multio(m.pipe, m.fds, input);
    ::close(m.pipe);
    for (int o : m.fds) ::close(o);
    m = Stream{{}, -1, input};
    if (pid < 0) {
      zwarnf("fork failed: %s", errno_text(errno).c_str());
      return false;
    }
    // (A child done with this command doesn't wait for its cat, which reads
    // on: a coprocess's input, the pipe of a stage.)
    if (not (input and (flags & EF_NOFORK))) saved.add_helper(pid, fd);
    return true;
  };
  // The `>(…)` and `<(…)` of the redirections are all started before any is
  // made (zsh's spawnpipes): in `>file > >(cmd)` cmd writes to the stdout
  // from before them, not to the tee it reads from.
  struct Spawned {
    int  fd   = -1;
    int  err  = 0;
    Pid  pid  = -1;
    bool read = true;   // its command parsed
  };
  vec<Spawned> spawned;
  vec<int> spawned_pipes;
  s::size_t next_spawned = 0;
  // A failed redirection drops the streams not yet handed to a tee.
  auto abandon = [&] {
    for (; next_spawned < spawned.size(); ++next_spawned)
      if (spawned[next_spawned].fd >= 0) ::close(spawned[next_spawned].fd);
    for (auto& [fd, m] : streams) {
      if (m.pipe >= 0) ::close(m.pipe);
      for (int o : m.fds) ::close(o);
    }
    return false;
  };
  // What a redirection that can't be made says goes to the stderr the
  // command had before them (zsh's fixfds first).  (Not a forked command's,
  // which has none to go back to: zsh says nothing there.)  A function's own
  // are told of as by its caller, whose call's redirections go too.
  auto tell = [&](const str& what) {
    auto back = [](const SavedFds& from) {
      for (const auto& e : from.entries)
        if (e.dst == STDERR_FILENO and e.backup >= 0) ::dup2(e.backup, STDERR_FILENO);
    };
    back(saved);
    if (not (flags & EF_FUNCREDIRS)) return zwarn(what);
    if (mCaller->redirected) back(*mCaller->redirected);
    ScriptNameScope named{mCtx, *mCaller->name};
    auto lineno = s::exchange(mCtx.lineno, mCtx.funcstack.back().line);
    --mCtx.func_depth;
    zwarn(what);
    ++mCtx.func_depth;
    mCtx.lineno = lineno;
  };
  auto report = [&](const str& what) {
    tell(errno_text(errno) + ": " + what);
    return abandon();
  };
  // Opening a fifo blocks until the other end is opened, and a signal
  // interrupts it.  As zsh does, the signal is handled and, for one
  // without a trap (a job ending), the open tried again; a trapped one,
  // Ctrl-C or an exit makes the redirection fail without a message.
  bool interrupted = false;
  auto retry = [&](auto open) {
    int fd;
    while ((fd = open()) < 0 and errno == EINTR) {
      bool trapped = mCtx.signals.pending_trapped() != 0;
      handle_signals();
      if (trapped or mCtx.exiting or mCtx.aborting) {
        interrupted = true;
        errno = EINTR;
        break;
      }
    }
    return fd;
  };
  auto failed_open = [&](const Redirection& r) {
    if (interrupted) return abandon();
    if (r.shown.empty()) return report(r.target);
    // (zsh opens the name with its tokens' bytes in it.)
    bool append = r.type == REDIR_APPEND or r.type == REDIR_APPEND_ERR;
    errno = r.type == REDIR_READ or (append and not mCtx.opts.get(OPT_CLOBBER)
                                     and not mCtx.opts.get(OPT_APPENDCREATE))
          ? ENOENT : EILSEQ;
    return report(r.shown);
  };
  // dst couldn't be copied to put it back after: left alone (zsh's
  // addfd's zerr).
  auto cant_save = [&](int dst) {
    zwarnf("cannot duplicate fd %d: %s", dst, errno_text(errno).c_str());
    mCtx.aborting = true;
    return abandon();
  };
  // Makes the new `fd` the command's `dst`; under MULTIOS it joins dst's
  // stream.  As zsh's addfd: dst is copied away first and `fd` (opened
  // wherever) then put on it, so no fd above 9 goes to it in between;
  // only one kept for a MULTIOS stream moves above 9.
  auto place = [&](int fd, int dst, bool output) {
    if (fd < 0) return report("dup");
    auto it = streams.find(dst);
    if (it != streams.end()) {
      Stream& m = it->second;
      if (m.input == output) {
        ::close(fd);
        zwarnf("file mode mismatch on fd %d", dst);
        mCtx.aborting = true;
        return abandon();
      }
      fd = move_high(fd);
      if (fd < 0) return report("dup");
      if (m.pipe < 0) {
        int p[2];
        if (not pipe_high(p)) {
          ::close(fd);
          return report("pipe");
        }
        if (not saved.save(dst)) {
          for (int e : {fd, p[0], p[1]}) ::close(e);
          return cant_save(dst);
        }
        int cur = move_high(::dup(dst));   // (kept below 10 under a low limit)
        if (cur >= 0) m.fds.push_back(cur);
        // The command's end: the read end for an input.
        int mine = p[output ? 1 : 0];
        m.pipe = p[output ? 0 : 1];
        ::dup2(mine, dst);
        ::close(mine);
      }
      m.fds.push_back(fd);
      return true;
    }
    if (not finish(dst)) {
      ::close(fd);
      return abandon();
    }
    streams.erase(dst);
    if (fd == dst) {
      // dst was closed: the open took its number.
      saved.mark_closed(dst);
      ::fcntl(dst, F_SETFD, 0);
    } else {
      if (not saved.save(dst)) {
        ::close(fd);
        return cant_save(dst);
      }
      int rc = ::dup2(fd, dst);
      ::close(fd);
      if (rc < 0) return report("dup2");
    }
    if (multios) streams[dst].input = not output;
    return true;
  };
  // `N>&M` and `N<&M`: M, which must not be one of the shell's own fds,
  // is duplicated onto N.
  // The shell's own fds (zsh's FDT_INTERNAL): those it moved high, the
  // self-pipe, its terminal, and the pipes of `spawned` not yet placed.
  auto internal = [&](int fd) {
    for (s::size_t i = next_spawned; i < spawned.size(); ++i)
      if (spawned[i].fd == fd) return true;
    const auto& sig = mCtx.signals;
    return is_shell_fd(fd) or fd == sig.wake_fd() or fd == sig.self_pipe_write_fd()
        or fd == sig.tty_fd() or (mCtx.zle and fd == mCtx.zle->tty_out);
  };
  // (Nor may it be the coprocess's: zsh's execcmd_exec.)
  auto dup_fd = [&](int src, int dst, bool output) {
    if (not finish(src)) return abandon();
    bool user = src >= 0 and not internal(src) and src != mCtx.coproc_in
                and src != mCtx.coproc_out;
    errno = EBADF;
    int fd = user ? ::fcntl(src, F_DUPFD_CLOEXEC, 10) : -1;
    if (fd < 0) {
      tell(s::to_string(src) + ": " + errno_text(errno));
      return abandon();
    }
    return place(fd, dst, output);
  };
  // (A lock `zsystem flock` holds on it is no longer counted: zsh's
  // zclose.)
  auto close_fd = [&](int dst) {
    if (not finish(dst)) return abandon();
    streams.erase(dst);
    // (One that can't be copied is closed all the same, for good: zsh's
    // REDIR_CLOSE.)
    (void)saved.save(dst);
    ::close(dst);
    s::erase(mCtx.flock_fds, dst);
    mCtx.coproc_fd_closed(dst);
    return true;
  };
  // `>&p` and `<&p`: a copy of the coprocess's input or output pipe.
  auto coproc_dup = [&](bool output) {
    int src = output ? mCtx.coproc_out : mCtx.coproc_in;
    int fd  = src >= 0 ? ::fcntl(src, F_DUPFD_CLOEXEC, 10) : -1;
    if (fd < 0) {
      if (src < 0) errno = EBADF;
      tell(str("coprocess: ") + errno_text(errno));
    }
    return fd;
  };
  // `&>file`, `>&file`, `N>&file`: the file goes to N (1 by default) and
  // to 2.
  auto both = [&](const Redirection& r, int dst, bool append, bool force) {
    int fd = retry([&] { return open_output(mCtx.opts, r.target, append, force); });
    if (fd < 0) return failed_open(r);
    int fd2 = ::fcntl(fd, F_DUPFD_CLOEXEC, 10);
    if (fd2 < 0) {
      ::close(fd);
      return report("dup");
    }
    if (not place(fd, dst, true)) {
      ::close(fd2);
      return false;
    }
    return place(fd2, 2, true);
  };

  auto spawn = [&](const Redirection& r) {
    Spawned p;
    if (auto prog = parse_procsubst(r.target, true)) {
      p.fd  = r.type == REDIR_PROC_IN ? procsubst_in(*prog, &p.pid, spawned_pipes)
                                      : procsubst_out(*prog, &p.pid, spawned_pipes);
      p.err = errno;
      if (p.fd >= 0) spawned_pipes.push_back(p.fd);
    } else {
      p.read = false;
    }
    spawned.push_back(p);
  };
  // The next one, in its redirection's turn; none (told of) if it failed.
  auto take_spawned = [&]() -> opt<Spawned> {
    Spawned p = spawned[next_spawned++];
    if (p.fd >= 0) return p;
    if (not p.read) {
      mCtx.aborting = mCtx.abort_line = true;
      abandon();
    } else {
      errno = p.err;
      report("process substitution");
    }
    return s::nullopt;
  };

  // `{name}>…`: a new fd of 10 or more, left open after the command, its
  // number in $name; `{name}>&-` closes the fd $name holds.
  auto with_varid = [&](const Redirection& r) {
    bool closing = r.type == REDIR_CLOSE
                or ((r.type == REDIR_MERGE or r.type == REDIR_IN_DUP) and r.target == "-");
    auto p = mCtx.params.lookup(r.varid);
    bool readonly = p and (p->get().flags & PM_READONLY);
    if (closing) {
      if (readonly) {
        zwarnf("can't close file descriptor from readonly parameter %s", r.varid.c_str());
        return abandon();
      }
      str v = p and p->get().is_set() ? p->get().scalar() : str{};
      // `{1}>&-` names a positional parameter (powerlevel10k's
      // _p9k_do_dump closes the fd its zle -F handler is given).
      if (not r.varid.empty() and s::all_of(r.varid.begin(), r.varid.end(), [](char c) {
            return s::isdigit(static_cast<unsigned char>(c)) != 0;
          })) {
        auto n = s::strtoul(r.varid.c_str(), nullptr, 10);
        v = n >= 1 and n <= mCtx.positional.size() ? mCtx.positional[n - 1] : str{};
      }
      VaridFd big = varid_fd(v);
      if (big.bad_base) {
        zwarnf("invalid base (must be 2 to 36 inclusive): %d", big.bad_base);
        mCtx.aborting = true;
        return abandon();
      }
      if (not big.fd) {
        zwarnf("parameter %s does not contain a file descriptor",
               r.varid.c_str());
        return abandon();
      }
      int fd = static_cast<int>(*big.fd);
      if (fd >= 10 and internal(fd)) {
        zwarnf("file descriptor %d used by shell, not closed", fd);
        return abandon();
      }
      // A close that fails is only reported (zsh's "failed to close").  (An
      // end of the signal pipe there, below 10 under a low limit, moves
      // first: the user's fd of that number is closed, i.e. none.)
      Signals.vacate(fd);
      if (::close(fd) != 0)
        zwarnf("failed to close file descriptor %d: %s", fd,
               errno_text(errno).c_str());
      s::erase(mCtx.flock_fds, fd);
      ExternalFds.erase(fd);
      mCtx.coproc_fd_closed(fd);
      return true;
    }
    // zsh's checkclobberparam: not a read-only parameter, nor under
    // NO_CLOBBER one holding an fd an earlier `{name}` opened.  (A file
    // read or opened read-write is then also told of with errno 0, as
    // zsh's message for a failed open.)
    auto refused = [&](const str& why) {
      zwarn(why);
      if (r.type == REDIR_READ or r.type == REDIR_READWRITE)
        zwarnf("%s: %s", errno_text(0).c_str(), r.target.c_str());
      return abandon();
    };
    if (readonly)
      return refused("can't allocate file descriptor to readonly parameter " + r.varid);
    if (not mCtx.opts.get(OPT_CLOBBER) and p and p->get().is_set()) {
      str v = p->get().scalar();
      ParsedLong n = zstrtol(v, 0, 10);
      if (n.end == v.size() and not v.empty() and s::isdigit(static_cast<unsigned char>(v.back()))
          and n.value >= 0 and ExternalFds.contains(static_cast<int>(n.value)))
        return refused("can't clobber parameter " + r.varid + " containing file descriptor "
                       + s::to_string(n.value));
    }
    int fd  = -1;
    // `{name}&>file`: fd 2 gets a copy, made first (zsh's dfil).
    int err = -1;
    auto open_both = [&](bool append, bool force) {
      fd = retry([&] { return open_output(mCtx.opts, r.target, append, force); });
      if (fd >= 0) err = ::fcntl(fd, F_DUPFD_CLOEXEC, 10);
    };
    switch (r.type) {
      case REDIR_READ:
        fd = retry([&] { return ::open(r.target.c_str(), O_RDONLY | O_NOCTTY); });
      break; case REDIR_READWRITE:
        fd = retry([&] { return ::open(r.target.c_str(), O_RDWR | O_CREAT | O_NOCTTY, 0666); });
      break; case REDIR_WRITE: case REDIR_CLOBBER: case REDIR_APPEND: case REDIR_APPEND_CLOBBER: {
        bool append = r.type == REDIR_APPEND or r.type == REDIR_APPEND_CLOBBER;
        bool force  = r.type == REDIR_CLOBBER or r.type == REDIR_APPEND_CLOBBER;
        fd = retry([&] { return open_output(mCtx.opts, r.target, append, force); });
      }
      break; case REDIR_MERGE: case REDIR_IN_DUP: {
        if (r.target == "p") {
          fd = coproc_dup(r.type == REDIR_MERGE);
          if (fd < 0) return abandon();
          break;
        }
        auto src = parse_fd_target(r.target);
        // `{name}>&file` is `{name}&>file`.
        if (not src and r.type == REDIR_MERGE) {
          open_both(false, false);
          break;
        }
        if (not src) {
          zwarnf("file number expected");
          mCtx.aborting = true;
          return abandon();
        }
        errno = EBADF;
        bool user = not internal(*src) and *src != mCtx.coproc_in and *src != mCtx.coproc_out;
        fd = user ? ::fcntl(*src, F_DUPFD, 10) : -1;
        if (fd < 0) {
          tell(s::to_string(*src) + ": " + errno_text(errno));
          return abandon();
        }
      }
      break; case REDIR_MERGEOUT: case REDIR_MERGEOUT_CLOBBER:
      case REDIR_APPEND_ERR: case REDIR_APPEND_ERR_CLOBBER:
        open_both(r.type == REDIR_APPEND_ERR or r.type == REDIR_APPEND_ERR_CLOBBER,
                  r.type == REDIR_MERGEOUT_CLOBBER or r.type == REDIR_APPEND_ERR_CLOBBER);
      break; case REDIR_HERESTR: case REDIR_HEREDOC: case REDIR_HEREDOCD:
        fd = heredoc_body_fd(r.type == REDIR_HERESTR ? r.target + '\n' : r.target,
                             tmp_prefix(mCtx));
        if (fd < 0) {
          zwarnf("can't create temp file for here document: %s", errno_text(errno).c_str());
          return abandon();
        }
      // `{fd}< <(cmd)`: the pipe stays open after the command, and its
      // process isn't waited for.
      break; case REDIR_PROC_IN: case REDIR_PROC_OUT: {
        auto proc = take_spawned();
        if (not proc) return false;
        fd = proc->fd;
      }
      break; default:
        zwarnf("redirection type %d not supported", static_cast<int>(r.type));
        return abandon();
    }
    if (fd < 0) return failed_open(r);
    int high = fd >= 10 ? fd : ::fcntl(fd, F_DUPFD, 10);
    int moved_errno = errno;
    if (high != fd) ::close(fd);
    errno = moved_errno;
    if (high < 0) {
      // zsh's addfd: a zerr, which ends the line.
      zwarnf("cannot moved fd %d: %s", fd, errno_text(errno).c_str());
      mCtx.aborting = true;
      if (err >= 0) ::close(err);
      return abandon();
    }
    ::fcntl(high, F_SETFD, 0);
    note_user_fd(high);   // the user's now
    // (zsh's setiparam: an integer when the parameter is new, or was an
    // array or association.)
    auto old   = mCtx.params.lookup_raw(r.varid);
    bool fresh = not old or old->get().is_array() or old->get().is_hash();
    bool set   = assign_var(r.varid, s::to_string(high));
    if (set and fresh)
      if (auto np = mCtx.params.lookup_raw(r.varid)) np->get().set(static_cast<s::int64_t>(high));
    if (not set) {
      ::close(high);
      if (err >= 0) ::close(err);
      ExternalFds.erase(high);
      return abandon();
    }
    return err < 0 or place(err, 2, true);
  };

  auto apply = [&](const Redirection& r) {
    // zsh's IS_WRITE_FILE: a file opened for writing.
    if (mCtx.opts.get(OPT_RESTRICTED)
        and (r.type == REDIR_WRITE or r.type == REDIR_CLOBBER or r.type == REDIR_APPEND
             or r.type == REDIR_APPEND_CLOBBER or r.type == REDIR_READWRITE
             or r.type == REDIR_MERGEOUT or r.type == REDIR_MERGEOUT_CLOBBER
             or r.type == REDIR_APPEND_ERR or r.type == REDIR_APPEND_ERR_CLOBBER
             or (r.type == REDIR_MERGE and r.target != "-" and r.target != "p"
                 and not parse_fd_target(r.target)))) {
      zwarn("writing redirection not allowed in restricted mode");
      return abandon();
    }
    if (not r.varid.empty()) return with_varid(r);
    int dst = r.fd >= 0 ? r.fd : default_fd(r.type);
    switch (r.type) {
      case REDIR_READ: {
        int fd = retry([&] { return ::open(r.target.c_str(), O_RDONLY | O_NOCTTY | O_CLOEXEC); });
        if (fd < 0) return failed_open(r);
        return place(fd, dst, false);
      }

      break; case REDIR_READWRITE: {
        int fd = retry([&] {
          return ::open(r.target.c_str(), O_RDWR | O_CREAT | O_NOCTTY | O_CLOEXEC, 0666);
        });
        if (fd < 0) return failed_open(r);
        return place(fd, dst, false);
      }

      break; case REDIR_WRITE: case REDIR_CLOBBER:
      case REDIR_APPEND: case REDIR_APPEND_CLOBBER: {
        bool append = r.type == REDIR_APPEND or r.type == REDIR_APPEND_CLOBBER;
        bool force  = r.type == REDIR_CLOBBER or r.type == REDIR_APPEND_CLOBBER;
        int fd = retry([&] { return open_output(mCtx.opts, r.target, append, force); });
        if (fd < 0) return failed_open(r);
        return place(fd, dst, true);
      }

      break; case REDIR_MERGEOUT:
        return both(r, dst, false, false);

      break; case REDIR_MERGEOUT_CLOBBER:
        return both(r, dst, false, true);

      break; case REDIR_APPEND_ERR:
        return both(r, dst, true, false);

      break; case REDIR_APPEND_ERR_CLOBBER:
        return both(r, dst, true, true);

      break; case REDIR_MERGE: case REDIR_IN_DUP: {
        bool output = r.type == REDIR_MERGE;
        if (r.target == "-") return close_fd(dst);
        if (r.target == "p") {
          int fd = coproc_dup(output);
          if (fd < 0) return abandon();
          return place(fd, dst, output);
        }
        if (auto src = parse_fd_target(r.target)) return dup_fd(*src, dst, output);
        // `>&file` writes the file, as `&>file`.
        if (output) return both(r, dst, false, false);
        zwarnf("file number expected");
        mCtx.aborting = true;
        return abandon();
      }

      break; case REDIR_CLOSE:
        return close_fd(dst);

      break; case REDIR_HEREDOC: case REDIR_HEREDOCD: case REDIR_HERESTR: {
        str body = r.target;
        if (r.type == REDIR_HERESTR) body += '\n';
        int fd = heredoc_body_fd(body, tmp_prefix(mCtx));
        if (fd < 0) {
          zwarnf("can't create temp file for here document: %s", errno_text(errno).c_str());
          return abandon();
        }
        return place(fd, dst, false);
      }

      // The command's job waits for the process (zsh's getpipe makes it
      // an auxiliary process of the job), unless `exec` keeps the
      // redirection: restore waits for it with the tees.
      break; case REDIR_PROC_IN: case REDIR_PROC_OUT: {
        auto p = take_spawned();
        if (not p) return false;
        saved.add_helper(p->pid, p->fd);
        return place(p->fd, dst, r.type == REDIR_PROC_OUT);
      }

      break; default:
        zwarnf("redirection type %d not supported",
               static_cast<int>(r.type));
        return abandon();
    }
    return false;
  };
  for (const auto& r : redirs)
    if (r.type == REDIR_PROC_IN or r.type == REDIR_PROC_OUT) spawn(r);
  vec<Redirection> tail;   // as expand_command's
  for (const auto& r : redirs) {
    if (not r.expand_late) {
      if (not apply(r)) return false;
      continue;
    }
    Expander ex{*this, mCtx};
    Redirection copy = r;
    copy.expand_late = false;
    auto expanded = expand_redirection(ex, mCtx.opts, s::move(copy));
    if (not expanded) {
      // As an error expanding it beforehand: the line ends, but for a
      // here-document's (expand_command's `fatal`).
      zwarn(expanded.error());
      if (r.type != REDIR_HEREDOC and r.type != REDIR_HEREDOCD and r.type != REDIR_HERESTR)
        mCtx.aborting = mCtx.abort_line = true;
      return abandon();
    }
    if (expanded->size() > 1) {
      tail.insert(tail.end(), expanded->begin(), expanded->end());
      continue;
    }
    for (const auto& e : *expanded)
      if (not apply(e)) return false;
  }
  for (const auto& r : tail)
    if (not apply(r)) return false;
  for (const auto& r : stage_err)
    if (not apply(r)) return false;
  for (auto& [fd, m] : streams)
    if (not finish(fd)) return abandon();
  return true;
}

ProgRef Executor::parse_procsubst(strv src, bool tell) {
  auto prog = parse_string(src, static_cast<int>(mCtx.lineno));
  if (prog) return s::move(*prog);
  report_parse_error(prog.error());
  if (tell) zwarn("parse error in process substitution");
  return nullptr;
}

str Executor::procsubst(char kind, const CompiledProgram& body) {
  ProcSubstResources& res = mPsubst ? *mPsubst : mLooseSubst;
  if (kind == '=') {
    str path = procsubst_eq(body);
    if (not path.empty()) res.tmp_files.push_back(path);
    return path;
  }
  // zsh's getproc makes a `>(cmd)` an auxiliary process of the command's
  // job, which waits for it; a `<(cmd)` it leaves alone.
  Pid pid = -1;
  int fd = kind == '<' ? procsubst_in(body) : procsubst_out(body, &pid);
  if (fd < 0) return {};
  res.open_fds.push_back(fd);
  if (pid > 0) res.wait_pids.push_back(pid);
  return "/dev/fd/" + s::to_string(fd);
}

void Executor::procsubst_release(ProcSubstResources& res) noexcept {
  for (int fd : res.open_fds) ::close(fd);
  for (const auto& p : res.tmp_files) ::unlink(p.c_str());
  for (Pid pid : res.wait_pids) {
    int status;
    while (::waitpid(pid, &status, 0) < 0 and errno == EINTR) {}
  }
  res.open_fds.clear();
  res.tmp_files.clear();
  res.wait_pids.clear();
}


// A redirection's target expanded (a here-document's body unless quoted):
// one redirection, or several of the same kind for a target that expands
// to several words under MULTIOS, which then fans them out.
static Result<vec<Redirection>> expand_redirection(Expander& ex, const OptionState& opts,
                                                   Redirection r) {
  vec<Redirection> out;
  switch (r.type) {
    case REDIR_HEREDOC: case REDIR_HEREDOCD:
      if (not r.literal) {
        auto body = ex.heredoc(r.target);
        if (not body) return s::unexpected(body.error());
        r.target = s::move(*body);
      }
      out.push_back(s::move(r));
    break; case REDIR_HERESTR: {
      auto v = ex.scalar(r.target);
      if (not v) return s::unexpected(v.error());
      r.target = s::move(*v);
      out.push_back(s::move(r));
    }
    break; case REDIR_CLOSE: case REDIR_PROC_IN: case REDIR_PROC_OUT:
      out.push_back(s::move(r));
    break; default: {
      // An fd's number, `-` or `p` (`2>&1`), which nothing expands in.
      const str& t = r.target;
      if (not t.empty() and (t == "-" or t == "p"
                             or t.find_first_not_of("0123456789") == str::npos)) {
        out.push_back(s::move(r));
        break;
      }
      // `< <(cmd)x`: the pipe zsh's getpipe can't make of it.
      if ((r.type == REDIR_READ or r.type == REDIR_WRITE or r.type == REDIR_CLOBBER
           or r.type == REDIR_READWRITE)
          and (r.target.starts_with("<(") or r.target.starts_with(">(")))
        return s::unexpected(ShellError{ErrorKind::ExecError,
                                        "invalid syntax for process substitution in redirection"});
      // Without MULTIOS the target is one word, as for a scalar: no
      // splitting, braces or globbing (`> a*` writes `a*`).
      if (not opts.get(OPT_MULTIOS)) {
        auto v = ex.scalar(r.target);
        if (not v) return s::unexpected(v.error());
        r.target = s::move(*v);
        out.push_back(s::move(r));
        break;
      }
      auto targets = ex.words(s::span<const str>(&r.target, 1));
      if (not targets) return s::unexpected(targets.error());
      // No words at all (`f${^empty}`) leave what stands before the first
      // expansion, as zsh's do: a file's name, or one that fails to open,
      // empty or with zsh's tokens in it (here empty too).
      if (targets->empty()) {
        str name = r.target.substr(0, r.target.find_first_of("$`"));
        if (name.find_first_of("\\'\"~<>(){[]*?^#=|-") != str::npos)
          r.shown = s::exchange(name, {});
        if (r.shown == "\"") r.shown.clear();
        targets->push_back(s::move(name));
        if (r.type == REDIR_MERGE) r.type = REDIR_MERGEOUT;
        if (r.type == REDIR_IN_DUP) targets->back().clear();   // (no number)
      } else if (targets->size() > 1) {
        // `>& $files` writes them all; `<&` takes one number.
        if (r.type == REDIR_MERGE) r.type = REDIR_MERGEOUT;
        if (r.type == REDIR_IN_DUP) targets->assign(1, {});
      }
      for (auto& target : *targets) {
        Redirection copy = r;
        copy.target = s::move(target);
        out.push_back(s::move(copy));
      }
    }
  }
  return out;
}

// Whether expanding `text` may set a parameter or leave the shell, by how it is
// written: a substitution (or arithmetic) with a `=`, `++` or `--` in it, or a
// `${` and a `?`.
static bool may_assign(strv text) noexcept {
  return text.find_first_of("$`") != strv::npos
     and (text.find('=') != strv::npos or text.find("++") != strv::npos
          or text.find("--") != strv::npos
          or (text.find('?') != strv::npos and text.find("${") != strv::npos));
}

// Word expansion for one simple command (see include/jfsh/exec/subst.h).
// A redirection target that expands to several words becomes several
// redirections of the same kind, which MULTIOS then fans out.
bool Executor::expand_command(vec<str>& args,
                              vec<Redirection>& redirs,
                              opt<int>&         subst_status,
                              bool&             fatal,
                              vec<s::size_t>*   counts,
                              bool              may_fork,
                              bool              noglob,
                              bool              has_assigns,
                              CommandInfo*      info,
                              bool              typeset_cmd) {
  Expander ex{*this, mCtx};
  // zsh forks for an external command (and for redirections alone, run
  // through $NULLCMD) before it expands the redirections, so an error there
  // (`> ${x?}`, a failed autoload) fails just that command, with 1, in the
  // child: the shell's line goes on.
  bool forked = false;
  auto fail = [&](const ShellError& e) {
    zwarn(e);
    subst_status = ex.subst_status();
    if (forked) {
      fatal = false;
      mCtx.aborting = mCtx.abort_line = mCtx.hard_error = mCtx.lookup_error = false;
      mCtx.hard_only = false;
      mCtx.exiting = mCtx.exit_now = false;
      return false;
    }
    // In a here-document or here-string even ${x?} fails just the command
    // (zsh 5.9), so the shell doesn't exit for it.
    if (not fatal and mCtx.exit_now) mCtx.exiting = mCtx.exit_now = false;
    return false;
  };
  // An error expanding a word (not globbing it) leaves the status as it
  // is unless it is 0 (zsh's execcmd_exec; see mWordsFailed).
  mWordsFailed = false;
  // The arguments are expanded first, then the redirection targets; the
  // assignments come last, as they are made (apply_assigns).  Once the
  // words so far name the command (past the precommand modifiers), the
  // rest of a BINF_MAGICEQUALS builtin's are expanded as typeset's (zsh's
  // magic_assign in execcmd_exec).
  // As there, a word looked at as the command (or a modifier) that gives
  // no words, or keeps a token (an active glob character, a literal `-`),
  // ends the search, the command not one of those.  The words are expanded
  // one at a time until it is named, then all the rest at once.
  bool             named = false;
  vec<str>         all;
  vec<bool>        tokens;    // each word of `all`: kept a token
  vec<s::size_t>   empties;   // where a word gave no words
  s::size_t        options_to = str::npos;   // see parse_precommands
  all.reserve(args.size());
  auto fail_words = [&](const ShellError& e) {
    mWordsFailed = not ex.glob_failed();
    return fail(e);
  };
  // The glob where the command's name should be failed, after `command`, and
  // there is no word after it.
  auto no_name = [&](const Precommands& pc) {
    if (info and pc.via_command and redirs.empty() and not ex.glob_not_last())
      info->no_name = true;
  };
  // (The reserved word typeset's, each on its own, as zsh's; and never as
  // MAGIC_EQUAL_SUBST's.)
  if (not counts) ex.csh_list_begin();
  if (typeset_cmd) {
    named = true;
    ex.typeset_words(false);
  }
  s::size_t i = 0;
  // exec's option words and -a's value aren't globbed (zsh's
  // execcmd_getargs): the word is -a's value, or may be an option.
  bool value = false, option = false;
  for (; i < args.size() and (counts or not named); ++i) {
    s::size_t before = all.size();
    bool unglobbed = value or (option and args[i].size() > 1 and args[i][0] == '-');
    bool globbing = unglobbed and mCtx.opts.get(OPT_GLOB);
    if (globbing) mCtx.opts.unset(OPT_GLOB);
    int csh_before = counts ? 0 : ex.csh_list_begin();
    auto r = ex.words_into(s::span<const str>(&args[i], 1), all, false, named ? nullptr : &tokens);
    if (globbing) mCtx.opts.set(OPT_GLOB);
    if (not r) {
      if (named or not ex.glob_failed()) return fail_words(r.error());
      // (zsh has expanded all the words before it globs one.)
      Precommands pc = parse_precommands(all, noglob, options_to);
      if (pc.via_command and i + 1 < args.size()) {
        s::size_t names = all.size();
        ex.hold_globs(true);
        if (auto more = ex.words_into(s::span<const str>(args).subspan(i + 1), all); not more)
          return fail_words(more.error());
        if (all.size() > names or ex.held_at() != str::npos) return fail(r.error());
      }
      no_name(pc);
      return fail(r.error());
    }
    if (not counts and all.size() == before) ex.csh_list_begin(csh_before | ex.csh_list_begin());
    if (counts) counts->push_back(all.size() - before);
    if (named) continue;
    if (all.size() == before) empties.push_back(before);
    auto naming = name_command(all, tokens, empties, options_to);
    value  = naming == Naming::MoreValue;
    option = naming == Naming::MoreOption;
    if (naming == Naming::More or value or option) continue;
    if (naming == Naming::ExecNoCommand or naming == Naming::ExecNoParameter)
      return fail(ShellError{ErrorKind::ExecError, naming == Naming::ExecNoCommand
                                                       ? "exec requires a command to execute"
                                                       : "exec flag -a requires a parameter"});
    named = true;
    if (naming == Naming::Magic) ex.typeset_words(true);
  }
  // `rm *` asks first (zsh's execcmd_exec): rm named past the precommand
  // modifiers, its words expanded, before they are globbed.  (Under noglob
  // there is no `*` token to ask about.)
  // (A `-` keeps a token, so the command may still be among the rest:
  // their `*`s are kept until it is known.)
  bool rm = false;
  if (named and not noglob and mCtx.opts.interactive() and mCtx.opts.get(OPT_SHINSTDIN)
      and not mCtx.opts.get(OPT_RMSTARSILENT)) {
    Precommands pc = parse_precommands(all, noglob, options_to);
    rm = pc.first >= all.size()
      or (all[pc.first] == "rm" and pc.only != Precommands::Only::Builtin);
  }
  // The words after the command's name are globbed once it is known where
  // it runs, and $_ is set.
  bool hold = info and not counts;
  if (i < args.size()) {
    ex.hold_globs(hold and (rm or (mCtx.opts.get(OPT_GLOB) and mCtx.opts.get(OPT_EXEC))));
    if (auto r = ex.words_into(s::span<const str>(args).subspan(i), all); not r)
      return fail_words(r.error());
    ex.hold_globs(false);
  }
  // (But for those where the command, or a modifier, is still to come.)
  bool literal = false;   // after a `noglob` found there
  while (ex.held_at() != str::npos) {
    Precommands pc = parse_precommands(all, noglob, options_to);
    literal = pc.noglob or not pc.error.empty();
    if (literal or ex.held_at() > pc.first) break;
    s::size_t before = all.size();
    int csh_before = ex.csh_list_begin();
    if (auto r = ex.glob_held(all, true); not r) {
      no_name(pc);
      return fail(r.error());
    }
    if (all.size() == before) ex.csh_list_begin(csh_before | ex.csh_list_begin());
  }
  if (rm) {
    Precommands pc = parse_precommands(all, noglob, options_to);
    // (Not `builtin rm`, no such builtin.  A no ends the line, silently.)
    if (pc.first < all.size() and all[pc.first] == "rm"
        and pc.only != Precommands::Only::Builtin) {
      mCtx.underscore = ex.last_word(all);
      if (not ex.rm_star_ask()) return fail(ShellError{ErrorKind::ExecError, {}});
    }
  }
  ex.typeset_words(s::nullopt);
  bool globs     = ex.held_at() != str::npos;
  bool modifiers = not all.empty() and is_precommand(all[0], true);
  // (Without globs, redirections or modifiers nothing here depends on where
  // it runs.)
  auto kind = ForkKind::Shell;
  if (may_fork and not mCtx.aborting and (globs or modifiers or not redirs.empty())) {
    kind = fork_kind(all, redirs, noglob, options_to);
    // (Assignments make an empty command zsh's nullexec instead.)
    if (kind == ForkKind::NoCommand and has_assigns) kind = ForkKind::Shell;
  }
  // $_ is the command's last word from now on, after the precommand
  // modifiers and before it is globbed (zsh's setunderscore); words that
  // expand to nothing leave it, and so does no such builtin.
  bool command = globs or not all.empty();
  bool counted = not command;
  if (modifiers) {
    Precommands pc = parse_precommands(all, noglob, options_to);
    command = pc.error.empty() and (globs or pc.first < all.size());
    counted = not command and not (pc.bare_prefix and pc.via_command);
  }
  // (CSH_NULL_GLOB: what the globs before the command found counts only
  // when there is none, and no `command`.)
  if (not counted and not counts) ex.csh_list_begin();
  if (command and info and not mCtx.aborting and kind != ForkKind::NoBuiltin)
    mCtx.underscore = ex.last_word(all);
  if (info) {
    info->kind       = kind;
    info->options_to = options_to;
  }
  // Forks the child that globs the words, or expands the redirections, and
  // then becomes the command; false in the shell, which only waits for it.
  auto fork_first = [&](const vec<str>& words) -> Result<bool> {
    // (The shell looks the command up, and hashes it.)
    Precommands pc = parse_precommands(words, noglob, options_to);
    if (not pc.command_p and pc.only != Precommands::Only::Builtin and pc.first < words.size())
      (void)find_command(words[pc.first]);
    s::fflush(nullptr);
    pid_t pid = fork_command(info->flags, ChildKind::Stage);
    if (pid < 0) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
    if (pid > 0) {
      info->child = pid;
      return false;
    }
    mGlobChild  = true;
    mPipeLast   = nullptr;
    info->flags = static_cast<ExecFlags>((info->flags & ~EF_PIPELAST) | EF_NOFORK);
    mPsubst->tmp_files.clear();   // (the shell removes them)
    mPsubst->wait_pids.clear();
    return true;
  };
  if (globs) {
    literal = literal or kind == ForkKind::NoBuiltin or mCtx.aborting or mCtx.exiting;
    // zsh forks before it globs the words of an external command.  It shows
    // where that runs code, prints times, or gives a status of its own (as
    // the shell leaves: exit_child); else they are globbed here, an error
    // failing just the command.
    if (kind == ForkKind::Forks and not literal and not external_in_place(info->flags)
        and (ex.held_runs_code() or timing_job() or leaving())) {
      auto child = fork_first(all);
      if (not child) return fail(child.error());
      if (not *child) return true;
    }
    forked = kind == ForkKind::Forks and not mGlobChild;
    auto r = ex.glob_held(all, false, literal);
    // An `exit` in the code, once the shell is leaving, only gives the
    // status (zsh's zexit) and the command still runs; the child execs it.
    if (mGlobChild and mCtx.exiting and not mCtx.exit_now) mCtx.exiting = false;
    if (mCtx.exiting) forked = false;   // (the code's `exit` is this process's)
    if (not r) return fail(r.error());
    if (mCtx.exiting and mCtx.exit_now) return true;
  }
  // (No word at all, but redirections: zsh runs $NULLCMD with them.)
  if (auto r = ex.csh_list_end(); not r and not (all.empty() and not redirs.empty()))
    return fail(r.error());
  forked = false;
  args = s::move(all);

  if (may_fork and not mCtx.aborting and not redirs.empty()) {
    // No command to run, or no such builtin: exec_simple reports it, and
    // no redirection is expanded, as in zsh's execcmd_exec.
    if (kind == ForkKind::NoCommand or kind == ForkKind::NoBuiltin) return true;
    // zsh's child expands the redirections.  It shows where one assigns
    // (`>${x:=f}`, `>$((n++))`) or leaves the shell (`>${x?}`); the others
    // are expanded here, an error failing just the command.
    if (kind == ForkKind::Forks and info and not mGlobChild and not mCtx.exiting
        and s::any_of(redirs.begin(), redirs.end(),
                      [](const Redirection& r) { return may_assign(r.target); })
        and not external_in_place(info->flags)) {
      auto child = fork_first(args);
      if (not child) return fail(child.error());
      if (not *child) return true;
    }
    forked = kind == ForkKind::Forks and not mGlobChild;
  }
  // zsh writes out what is traced so far before it expands them (in the
  // child of a command that has one).
  if (not redirs.empty() and (kind != ForkKind::Forks or mGlobChild)) flush_xtrace_pending();
  bool failing_before = mCtx.lookup_failing();
  vec<Redirection> out;
  out.reserve(redirs.size());
  // A target that gave several words (MULTIOS) has its redirections put
  // after all the others, as zsh's xpandredir appends them to the list.
  vec<Redirection> tail;
  // After a `{name}` redirection the rest are expanded as they are applied,
  // so they see the fd it puts in $name (`exec {fd}>f 2>&$fd`), as zsh
  // expands each as it applies it.
  bool late = false;
  // (`noglob` is for the words; the caller puts GLOB back.)
  if (noglob and info) mCtx.opts.assign(OPT_GLOB, info->globbing);
  for (auto& r : redirs) {
    if (late and r.type != REDIR_CLOSE and r.type != REDIR_PROC_IN and r.type != REDIR_PROC_OUT) {
      r.expand_late = true;
      out.push_back(s::move(r));
      continue;
    }
    late = late or not r.varid.empty();
    bool heredoc = r.type == REDIR_HEREDOC or r.type == REDIR_HEREDOCD or r.type == REDIR_HERESTR;
    auto expanded = expand_redirection(ex, mCtx.opts, s::move(r));
    if (not expanded) {
      if (heredoc) fatal = false;
      return fail(expanded.error());
    }
    for (auto& e : *expanded) (expanded->size() > 1 ? tail : out).push_back(s::move(e));
  }
  for (auto& e : tail) out.push_back(s::move(e));
  redirs = s::move(out);
  subst_status = ex.subst_status();
  if (forked and mCtx.take_lookup_error()) {
    fatal = false;
    return false;
  }
  // In a redirection of a command run in the shell: zsh's execcmd_exec
  // sets lastval to 1 at that stage, whatever it was.
  if (not failing_before and mCtx.lookup_failing()) mCtx.last_exit = 1;
  return true;
}

bool Executor::check_rm_all(str dir) {
  int tty = mCtx.signals.tty_fd();
  if (tty < 0) return true;
  const str& here = mCtx.params.pwd();
  if (dir.empty())               dir = here;
  else if (not dir.starts_with('/')) dir = (here == "/" ? str{} : here) + "/" + dir;
  // Up to 101 names, the dot files only under GLOB_DOTS.
  constexpr int max_count = 100;
  int count = 0;
  if (DIR* d = ::opendir(dir.c_str())) {
    bool dots = mCtx.opts.get(OPT_GLOBDOTS);
    while (dirent* e = ::readdir(d)) {
      strv n = e->d_name;
      if (n == "." or n == ".." or (not dots and n.starts_with('.'))) continue;
      if (++count > max_count) break;
    }
    ::closedir(d);
  }
  auto put = [tty](strv text) {
    for (s::size_t done = 0; done < text.size();) {
      auto n = ::write(tty, text.data() + done, text.size() - done);
      if (n < 0 and errno == EINTR) continue;
      if (n <= 0) return;
      done += static_cast<s::size_t>(n);
    }
  };
  auto beep = [&] { if (mCtx.opts.get(OPT_BEEP)) put("\a"); };
  // A signal that came meanwhile is handled; an interrupt (or anything
  // else that ends the line) cancels the query.
  auto cancelled = [&] {
    if (mCtx.signals.has_pending()) handle_signals();
    return interrupted();
  };
  str msg = shell_name() + ": sure you want to delete ";
  if (count > max_count) msg += "more than " + s::to_string(max_count) + " files in ";
  else if (count == 1)   msg += "the only file in ";
  else if (count > 0)    msg += "all " + s::to_string(count) + " files in ";
  else                   msg += "all the files in ";   // (no knowing what the glob gives)
  put(msg + nice_format(dir));
  if (mCtx.opts.get(OPT_RMSTARWAIT)) {
    put("? (waiting ten seconds)");
    beep();
    ::sleep(10);
    put("\n");
  }
  put(" [yn]? ");
  beep();
  // A trap for a signal that came during the wait runs now, before the key
  // is read (zsh's queued signals, let go at the question).
  if (mCtx.signals.has_pending()) handle_signals();
  // zsh's getquery("ny", 1): what was typed ahead goes (noquery's purge),
  // then one key, unechoed.
  termios saved{};
  bool have = ::tcgetattr(tty, &saved) == 0;
  if (have) {
    termios raw = saved;
    raw.c_lflag &= static_cast<tcflag_t>(~(ECHO | ICANON));
    raw.c_cc[VMIN]  = 1;
    raw.c_cc[VTIME] = 0;
    ::tcsetattr(tty, TCSANOW, &raw);
  }
  int ahead = 0;
  ::ioctl(tty, FIONREAD, &ahead);
  for (char x; ahead > 0 and ::read(tty, &x, 1) == 1; --ahead) {}
  char c = 'n';
  for (char x;;) {
    auto n = ::read(tty, &x, 1);
    if (n < 0 and errno == EINTR) {
      // ^C ends the query, a no, nothing echoed (zsh's read1char gives -1).
      if (cancelled()) break;
      continue;
    }
    if (n != 1) break;
    if (x == 'Y') x = 'y';
    else if (x == 'N') x = 'n';
    if (x == '\n') x = 'n';
    if (x == 'y' or x == 'n') {
      c = x;
      put(strv(&c, 1));
      put("\n");
      break;
    }
    beep();
  }
  if (have) ::tcsetattr(tty, TCSANOW, &saved);
  // One that came before (during RM_STAR_WAIT) ends the line after the
  // answer, whatever it was (zsh's errflag once the queued signal runs).
  if (cancelled()) {
    // No newline is owed for the ^C: the answer's was it, or (cut short
    // at the question) zsh writes none, PROMPT_SP marking the line.
    mCtx.intr_echoed = false;
    return false;
  }
  return c == 'y';
}

// zsh's execcmd_exec reading the precommand modifiers of the words so far
// (`builtin`, `-`, `noglob`, `exec` with its options, `command`; each but
// `builtin` and `command` clearing what those chose): More until they name
// the command, Magic for a builtin zsh marks BINF_MAGICEQUALS (its other
// words PREFORK_TYPESET), else Plain.  A word read as the command (or a
// modifier) that kept a token (`tokens`), or a word that gave no words
// where one is read (`empties`), ends it, Plain.
Executor::Naming Executor::name_command(const vec<str>& w, const vec<bool>& tokens,
                                        const vec<s::size_t>& empties,
                                        s::size_t& stop) const {
  static constexpr s::array<strv, 10> names{"alias", "declare", "export", "float", "hash",
                                             "integer", "local", "private", "readonly",
                                             "typeset"};
  auto magic = [](strv x) { return s::find(names.begin(), names.end(), x) != names.end(); };
  auto builtin = [&](const str& name) {
    return is_builtin(name) and not mCtx.disabled_builtins.contains(name);
  };
  bool only_builtin = false;   // after `builtin`
  bool external     = false;   // after `command` (but under POSIX_BUILTINS)
  bool via_command  = false;
  s::size_t k = 0;
  auto ended = [&] {
    stop = k;
    return Naming::Plain;
  };
  for (;;) {
    if (s::find(empties.begin(), empties.end(), k) != empties.end()) return ended();
    if (k >= w.size()) return Naming::More;
    const str& x = w[k];
    if (k < tokens.size() and tokens[k]) return ended();
    bool modifier = x == "builtin" or x == "-" or x == "noglob" or x == "exec" or x == "command";
    if (not modifier and not magic(x)) return Naming::Plain;   // the common case
    if (not only_builtin and not via_command and not mCtx.disabled_functions.contains(x)
        and (mCtx.functions.contains(x) or mCtx.autoloads.contains(x)))
      return Naming::Plain;
    if (external or not (x == "-" or builtin(x))) return Naming::Plain;
    if (not modifier) return magic(x) ? Naming::Magic : Naming::Plain;
    only_builtin = via_command = external = false;
    ++k;
    if (x == "builtin") {
      only_builtin = true;
    } else if (x == "exec") {
      // Its options (-a may take a word) are read here, never as the
      // command; under POSIX_BUILTINS nothing after it is.  A word that
      // gave nothing right after it ends them; one after an option (or
      // -a's value) is zsh's error.
      auto empty = [&](s::size_t at) {
        return s::find(empties.begin(), empties.end(), at) != empties.end();
      };
      if (empty(k)) return ended();
      if (k == w.size()) return Naming::MoreOption;
      bool dashes = false;   // `--` ended them
      for (; k < w.size() and w[k].size() > 1 and w[k][0] == '-'; ++k) {
        bool takes = w[k] != "--" and exec_option_takes_word(w[k]);
        if (empty(k + 1)) return Naming::ExecNoCommand;
        if (w[k] == "--") {
          ++k;
          dashes = true;
          break;
        }
        if (takes and ++k < w.size() and empty(k + 1)) return Naming::ExecNoParameter;
        if (takes and k == w.size()) return Naming::MoreValue;
      }
      // (Options still to come, after an option or -a's value; not after
      // `--`.)
      if (k == w.size()) return dashes ? Naming::More : Naming::MoreOption;
      if (k > w.size()) return Naming::More;
      if (mCtx.opts.get(OPT_POSIXBUILTINS)) return Naming::Plain;
    } else if (x == "command") {
      for (; k < w.size() and w[k].size() > 1 and w[k][0] == '-'; ++k) {
        if (w[k] == "--") { ++k; break; }
        if (w[k].find_first_not_of("p", 1) != str::npos) return Naming::Plain;
      }
      via_command = true;
      external    = not mCtx.opts.get(OPT_POSIXBUILTINS);
    }
  }
}

// Whether `w` is read as a precommand modifier, as zsh's execcmd_exec
// finds them: in the builtin table, so not when disabled, and after the
// shell functions (`functions`: but after `builtin` and `command`).
bool Executor::is_precommand(const str& w, bool functions) const {
  if (w != "builtin" and w != "-" and w != "noglob" and w != "exec" and w != "command")
    return false;
  if (mCtx.disabled_builtins.contains(w)) return false;
  return not functions or mCtx.disabled_functions.contains(w)
      or not (mCtx.functions.contains(w) or mCtx.autoloads.contains(w));
}

// The precommand modifiers in front of `args` (expanded); `first` is the
// index of the word after them:
// `builtin` and `command` pick what the name may be; `exec` replaces the
// shell (or, alone, makes the redirections permanent); `-` and `noglob`
// change nothing here.  One parser for expand_command's
// fork_kind and exec_simple, so both see the same command.
Executor::Precommands Executor::parse_precommands(const vec<str>& args, bool noglob,
                                                  s::size_t options_to) const {
  Precommands pc;
  pc.prefixed = noglob;
  using Only = Precommands::Only;
  s::size_t& at = pc.first;   // the word being read
  bool functions = true;   // a function may take a modifier's name
  while (at < args.size()) {
    const str& w = args[at];
    if (not is_precommand(w, functions)) break;
    functions = w != "builtin" and w != "command";
    bool options = at < options_to;
    if (w == "builtin" and pc.only == Only::Any) {
      ++at;
      pc.prefixed = true;
      pc.bare_prefix = at == args.size();
      if (pc.bare_prefix) break;
      // (`builtin command cmd` is `command cmd`, as any modifier after it:
      // zsh's execcmd_exec clears BINF_BUILTIN.)
      if (is_precommand(args[at], false)) continue;
      pc.only = Only::Builtin;
      break;
    }
    if (w == "command" and pc.only == Only::Any) {
      pc.via_command = true;
      pc.prefixed = true;
      s::size_t i = at + 1;
      bool lookup = false;
      bool default_path = false;
      for (; options and i < args.size() and args[i].size() > 1 and args[i][0] == '-'; ++i) {
        if (args[i] == "--") { ++i; break; }
        // A word with another letter is the command, as in zsh.
        if (args[i].find_first_not_of("pvV", 1) != str::npos) break;
        for (char f : strv(args[i]).substr(1)) {
          if (f == 'p') default_path = true;
          else          lookup = true;
        }
      }
      // `command -v name`: describe it, as whence does.
      if (lookup) break;
      at = i;
      pc.bare_prefix = at == args.size();
      if (pc.bare_prefix) break;
      pc.command_p = default_path;
      pc.only = mCtx.opts.get(OPT_POSIXBUILTINS) ? Only::Any : Only::External;
      continue;
    }
    // After `command` (but under POSIX_BUILTINS), `exec` is a command
    // name, as in zsh.
    if (w == "exec" and not pc.replace and pc.only != Only::External) {
      // As zsh's execcmd_exec: each option word needs a word after it,
      // and -a's value one after that.  Those errors are zerr's, fatal
      // under POSIX_BUILTINS; an unknown flag is too, but never fatal.
      s::size_t i = at + 1;
      bool dash = false;   // -l: the name with a `-`, unless -a gives one
      while (options and i < args.size() and args[i].size() > 1 and args[i][0] == '-') {
        if (i + 1 >= args.size()) {
          pc.error = "exec requires a command to execute";
          pc.error_fatal = true;
          return pc;
        }
        if (args[i] == "--") { ++i; break; }
        strv letters = strv(args[i++]);
        for (s::size_t k = 1; k < letters.size(); ++k) {
          char f = letters[k];
          if (f == 'c') {
            pc.clear_env = true;
          } else if (f == 'l') {
            dash = true;
          } else if (f == 'a') {
            if (k + 1 < letters.size()) {
              pc.name.value = str(letters.substr(k + 1));
              break;
            }
            if (i + 1 >= args.size()) {
              pc.error = "exec flag -a requires a parameter";
              pc.error_fatal = true;
              return pc;
            }
            pc.name.value = args[i++];
          } else {
            pc.error = str("unknown exec flag -") + f;
            return pc;
          }
        }
      }
      if (dash) pc.name.dash = true;
      at = i;
      pc.replace = true;
      // (POSIX's exec takes no builtin, so no other modifier either: `exec
      // command -p cmd` runs the program `command`.)
      if (mCtx.opts.get(OPT_POSIXBUILTINS)) break;
      continue;
    }
    // `noglob` and `-` not after `command` either (but under
    // POSIX_BUILTINS).  (`nocorrect` is a reserved word only where the
    // parser takes it.)
    if (w == "noglob" and pc.only != Only::External) {
      ++at;
      pc.prefixed = pc.noglob = true;
      continue;
    }
    if (w == "-" and pc.only != Only::External) {
      pc.name.dash = true;
      ++at;
      pc.prefixed = true;
      continue;
    }
    break;
  }
  return pc;
}

// What a command of only `redirs` runs, as zsh's execcmd_exec: nothing
// after a precommand modifier, under CSH_NULLCMD or with $NULLCMD empty
// ("redirection with no command"); `:` under SH_NULLCMD; $READNULLCMD for
// a lone `<`; else $NULLCMD.
opt<str> Executor::null_command(const vec<Redirection>& redirs, bool prefixed) const {
  auto value = [&](strv name) {
    auto p = mCtx.params.lookup_raw(name);
    return p and p->get().is_set() ? p->get().scalar() : str{};
  };
  str nullcmd = value("NULLCMD");
  if (prefixed or mCtx.opts.get(OPT_CSHNULLCMD) or nullcmd.empty()) return s::nullopt;
  if (mCtx.opts.get(OPT_SHNULLCMD)) return str(":");
  str readnullcmd = value("READNULLCMD");
  if (not readnullcmd.empty() and redirs.size() == 1 and redirs[0].type == REDIR_READ)
    return readnullcmd;
  return nullcmd;
}

// Where zsh's execcmd_exec runs `args` (expanded) with `redirs`, which it
// expands only after this is decided: in the shell, in a forked child (an
// external command, or $NULLCMD/$READNULLCMD naming one for redirections
// alone), or nowhere: "redirection with no command", or `builtin` with a
// name that isn't one ("no such builtin").  The precommand modifiers are
// read by parse_precommands, as exec_simple reads them.
Executor::ForkKind Executor::fork_kind(const vec<str>& all, const vec<Redirection>& redirs,
                                       bool noglob, s::size_t options_to) const {
  Precommands pc = parse_precommands(all, noglob, options_to);
  if (not pc.error.empty()) return ForkKind::Shell;
  auto args = s::span<const str>(all).subspan(pc.first);
  using Only = Precommands::Only;
  auto in_shell = [&](const str& name, Only only) {
    bool builtin = is_builtin(name) and not mCtx.disabled_builtins.contains(name);
    if (only == Only::External) return false;
    if (only == Only::Builtin)  return builtin;
    return builtin or (not mCtx.disabled_functions.contains(name)
                       and (mCtx.functions.contains(name) or mCtx.autoloads.contains(name)));
  };
  if (args.empty()) {
    if (redirs.empty() or pc.replace) return ForkKind::Shell;
    auto cmd = null_command(redirs, pc.prefixed);
    if (not cmd) return ForkKind::NoCommand;
    return in_shell(*cmd, Only::Any) ? ForkKind::Shell : ForkKind::Forks;
  }
  // `command -v`, exec: in the shell.
  if (pc.replace or (pc.via_command and pc.only == Only::Any and args[0] == "command"))
    return ForkKind::Shell;
  if (pc.only == Only::Builtin)   // also after `command` (POSIX_BUILTINS)
    return in_shell(args[0], Only::Builtin) ? ForkKind::Shell : ForkKind::NoBuiltin;
  // After `command` a function isn't looked for: under POSIX_BUILTINS a
  // builtin runs in the shell, anything else is external.
  if (pc.via_command)
    return in_shell(args[0], pc.only == Only::Any ? Only::Builtin : Only::External)
           ? ForkKind::Shell : ForkKind::Forks;
  return in_shell(args[0], pc.only) ? ForkKind::Shell : ForkKind::Forks;
}

// `name=value` on an integer or float parameter keeps its type: the value
// is an arithmetic expression, and `name+=value` adds it, as in zsh.
static Result<void> set_numeric(ExecContext& ctx, const Param& was, const Assignment& a) {
  if (was.is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + a.name});
  bool declared = was.is_declared();   // ($SHLVL keeps its type unset)
  int last_base = -1;
  MathOptions mo = math_options(ctx);
  mo.last_base = &last_base;
  auto v = math_eval(a.value, ctx.params, mo, &ctx.modules.math_funcs());
  if (not v) return s::unexpected(v.error());
  MathNum n = *v;
  // (The arithmetic may have unset it, or made it another.)
  auto found = ctx.params.lookup(a.name);
  if (not found or (declared and not found->get().is_declared())
      or not (found->get().is_integer() or found->get().is_float()))
    return ctx.params.set_scalar(a.name, format_math(n));
  Param& p = found->get();
  if (a.append) {
    MathNum old = p.is_float() ? MathNum::of(p.floatv()) : MathNum::of(p.integer());
    // Integer += wraps on overflow, as in zsh.
    using U = s::uint64_t;
    n = (old.is_float or n.is_float)
            ? MathNum::of(old.as_float() + n.as_float())
            : MathNum::of(static_cast<s::int64_t>(static_cast<U>(old.i) + static_cast<U>(n.i)));
  }
  // $SECONDS, $RANDOM, …: their setter decides what the value means.
  if (p.handlers) return ctx.params.set_scalar(a.name, s::to_string(n.as_int()));
  // typeset -L/-R/-Z with no width take the first value's length, as
  // written (zsh's assignstrvalue).
  if ((p.flags & PM_PADDED) and p.width == 0 and not a.append)
    p.width = static_cast<int>(a.value.size());
  ctx.params.unpin_env(p.name);
  if (p.is_float()) {
    p.set(n.as_float());
  } else {
    p.set(n.as_int());
    // As zsh's setstrvalue: an integer with no base takes the constants'.
    if (p.base == 0 and last_base >= 2) p.base = last_base;
  }
  return {};
}

// One key of an association: through a special's handlers, or the table.
static Result<void> assign_hash_element(Param& p, const Assignment& a, const str& key) {
  if (p.handlers and p.handlers->readonly_elem and p.handlers->readonly_elem(key))
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + key});
  if (p.handlers and p.handlers->set_elem) {
    str value = a.value;
    if (a.append and p.handlers->get_elem)
      value = p.handlers->get_elem(key).value_or("") + value;
    p.handlers->set_elem(key, s::move(value));
    return {};
  }
  if (p.is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError,
        "read-only variable: " + a.name});
  if (auto* h = p.hash_ptr(); h and p.is_set()) {
    str& slot = (*h)[key];
    slot = a.append ? slot + a.value : a.value;
    return {};
  }
  auto h = p.hash();
  h[key] = a.append ? h[key] + a.value : a.value;
  p.set(s::move(h));
  return {};
}

// Subscript flags as written (`(rb:2:)pat`), as zsh's getarg reads them:
// a search kind, (e), word splitting (w, s:x:), and the arguments of n and
// b.  A flag whose argument has no closing delimiter makes the whole
// subscript the key itself (`(n2)x`).
struct WrittenFlags {
  str        sep;
  opt<str>   nth_expr, begin_expr;
  strv       rest;           // the subscript after the flags
  char       kind  = 0;      // r R i I k K, or 0
  bool       exact = false;
  bool       words = false;    // w or f: the scalar's words
  bool       sep_given = false;
  bool       escapes = false;  // p
  bool       literal = false;
  bool       bad     = false;  // (p)'s \u or \U not in the locale's set
};

static WrittenFlags written_flags(strv key) {
  WrittenFlags f;
  s::size_t i = 1;
  while (i < key.size() and key[i] != ')') {
    char c = key[i++];
    if (c == 'n' or c == 'b' or c == 's') {
      if (i >= key.size()) { f.literal = true; return f; }
      // zsh's get_strarg: an opening bracket closes with its pair.
      char open = key[i++];
      char delim = open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}'
                 : open == '<' ? '>' : open;
      auto end = key.find(delim, i);
      if (end == strv::npos) {
        f.literal = true;
        return f;
      }
      str text(key.substr(i, end - i));
      if (c == 's') f.sep = s::move(text);
      else          (c == 'n' ? f.nth_expr : f.begin_expr) = s::move(text);
      if (c == 's') f.sep_given = true;
      i = end + 1;
    } else if (strv("rRiIkK").find(c) != strv::npos) {
      f.kind = c;
    } else if (c == 'e') {
      f.exact = true;
    } else if (c == 'w') {
      f.words = true;
    } else if (c == 'f') {
      f.words = true;   // words split at newlines
      f.sep = "\n";
      f.sep_given = true;
    } else if (c == 'p') {
      f.escapes = true;
    } else {
      f.literal = true;   // no flag: the subscript is the key itself
      return f;
    }
  }
  if (i >= key.size()) {
    f.literal = true;     // no closing parenthesis
    return f;
  }
  // (p): the separator's escapes are read as print reads them.
  if (f.escapes and f.sep_given) f.sep = unescape_sep(f.sep, &f.bad);
  f.rest = i < key.size() ? key.substr(i + 1) : strv{};
  return f;
}
// Whether the brackets and parentheses of a subscript that is assigned to
// pair up, those in its `$(…)` and `${…}` too, quoted or not (zsh's getarg,
// which finds no end otherwise), but for escaped ones and those of a "…"
// inside a `${…}`.  A backslash escapes just a `)` in `$((…))`, none of them
// in `$(…)`.
static bool subscript_pairs_up(strv raw) {
  int brackets = 0, parens = 0, braces = 0;
  int sub = 0;   // the parentheses open in the `$(` it is in
  bool dq = false, math = false;
  for (s::size_t k = 0; k < raw.size(); ++k) {
    char c = raw[k];
    if (c == '\\') {
      strv n = raw.substr(k + 1, 1);
      if (sub == 0 or (math and n == ")") or strv("[]()").find(n) == strv::npos) ++k;
    }
    else if (c == '"' and braces > 0) dq = not dq;
    else if (dq) continue;
    else if (c == '$' and sub == 0 and raw.substr(k + 1, 1) == "(") {
      sub = ++parens;
      math = raw.substr(++k + 1, 1) == "(";
    }
    else if (c == '$' and k + 1 < raw.size() and raw[k + 1] == '{') ++braces, ++k;
    else if (c == '}' and braces > 0) --braces;
    else if (c == '[' or c == ']') brackets += c == '[' ? 1 : -1;
    else if (c == '(' or c == ')') parens += c == '(' ? 1 : -1;
    if (parens < sub) sub = 0;
  }
  return brackets == 0 and parens == 0;
}
Result<void> expand_subscript(Expander& ex, Assignment& a, bool index, bool word) {
  if (auto lb = a.name.find('['); lb != str::npos and a.name.back() == ']') {
    strv raw = strv(a.name).substr(lb + 1, a.name.size() - lb - 2);
    // Flags as written stay as written (no quote removal in a separator,
    // `(pws:\t:)`); the rest is expanded, its quotes kept (zsh's getarg).
    s::size_t flags_len = note_written_subscript(a, raw);
    // zsh's assignsparam looks at the parameter before its subscript: a
    // read-only one's isn't expanded; nor is an association's by
    // assignaparam, which has no slice of one to set.
    bool runs = not a.unset and raw.find_first_of("$`") != strv::npos;
    auto p = runs ? ex.ctx().params.lookup_raw(strv(a.name).substr(0, lb)) : s::nullopt;
    if (p and not a.array and p->get().is_readonly())
      return s::unexpected(ShellError{ErrorKind::ExecError,
                                      "read-only variable: " + p->get().name});
    if (p and a.array and p->get().is_hash())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          p->get().name + ": attempt to set slice of associative array"});
    if (runs and not word and not subscript_pairs_up(raw)) {
      bool hash = p and p->get().is_hash();
      return s::unexpected(ShellError{ErrorKind::ExecError, a.name.substr(0, lb)
          + (hash ? ": attempt to set slice of associative array"
                  : ": assignment to invalid subscript range")});
    }
    // (An index's backslash before a bracket stays, a key's quotes it.)
    bool math = false;
    if (not word and raw.find('\\') != strv::npos) {
      auto param = ex.ctx().params.lookup(strv(a.name).substr(0, lb));
      math = not (param and param->get().is_hash());
    }
    // A range's bounds are expanded apart: a comma or a parenthesis from
    // the first one's expansion is part of it.
    s::size_t comma = a.subscript_comma ? written_comma(raw, flags_len) : strv::npos;
    // What is after another comma, or an (i) or (I) search, isn't read.  (An
    // association's key is all one.)
    if (comma != strv::npos) {
      auto param = ex.ctx().params.lookup_noget(strv(a.name).substr(0, lb));
      WrittenFlags f = flags_len ? written_flags(raw) : WrittenFlags{};
      if (param and param->get().is_hash()) comma = strv::npos;
      else if (f.kind == 'i' or f.kind == 'I') raw = raw.substr(0, comma + 1);
      else if (a.subscript_commas)             raw = raw.substr(0, written_comma(raw, comma + 1));
    }
    if (not index) comma = strv::npos;
    str key;
    if (not word and p and p->get().is_hash() and quotes_in_braces(raw)) {
      auto k = requoted_key(raw.substr(flags_len));
      if (not k) return s::unexpected(k.error());
      key = str(raw.substr(0, flags_len)) + *k;
      raw = key;
    }
    auto sub = ex.subscript(raw.substr(flags_len, comma == strv::npos ? comma : comma - flags_len),
                            math, word);
    if (not sub) return s::unexpected(sub.error());
    a.subscript = str(raw.substr(0, flags_len)) + s::move(*sub);
    if (comma != strv::npos) {
      strv second = raw.substr(comma + 1), hi_flags;
      // (The second bound's flags stay as written too.)
      hi_flags = second.substr(0, a.subscript_hi_flags ? written_flags_length(second) : 0);
      second.remove_prefix(hi_flags.size());
      auto hi = ex.subscript(second, math, word);
      if (not hi) return s::unexpected(hi.error());
      a.subscript_at = a.subscript->size();
      *a.subscript += "," + str(hi_flags) + *hi;
    }
    a.name.resize(lb);
  }
  return {};
}


// How much of `key` its written flags take: none when it has none, or when
// one is malformed (the whole is then the key).
s::size_t written_flags_length(strv key) {
  if (not key.starts_with('(')) return 0;
  WrittenFlags f = written_flags(key);
  return f.literal ? 0 : key.size() - f.rest.size();
}

// Whether the subscript as written starts with flags.
// (Assignment::subscript_flags says so; the expanded rest is never read
// as flags.)
static bool has_written_flags(const Assignment& a, strv key) {
  return a.subscript_flags and key.starts_with('(');
}

// h[(flags)key]=v, as zsh's getarg for an association: the flags drop off
// and the rest is the key; a search (r R k K i I) picks elements, which
// can't be assigned: "slice" when it finds one (or for R K I), else "set
// associative array to scalar".  The pattern is the expanded text, never
// expanded again.
static Result<str> hash_flags_key(ExecContext& ctx, const Assignment& a, strv key,
                                  const WrittenFlags& f) {
  if (f.literal) return str(key);
  if (not f.kind) return str(f.rest);
  bool match = f.kind == 'R' or f.kind == 'K' or f.kind == 'I';
  if (not match) {
    bool ext = ctx.opts.extended_glob(), mb = ctx.opts.multibyte();
    auto pat = CompiledPattern::compile(f.rest, false, ext, mb);
    auto test = [&](strv text) { return f.exact ? text == f.rest : pat.matches(text); };
    auto raw = ctx.params.lookup(a.name);
    static const umap<str, str> NONE;
    const umap<str, str>& h = raw and raw->get().is_hash() ? raw->get().hash_ref() : NONE;
    for (const auto& [k, v] : h) {
      // (k): each key is a pattern for the subscript, (e) or not.
      if ((f.kind == 'r' and test(v)) or (f.kind == 'i' and test(k))
          or (f.kind == 'k' and CompiledPattern::compile(k, false, ext, mb).matches(f.rest))) {
        match = true;
        break;
      }
    }
  }
  return s::unexpected(ShellError{ErrorKind::ExecError, a.name + (match
      ? ": attempt to set slice of associative array"
      : ": attempt to set associative array to scalar")});
}

// The elements `a`'s words with `[key]=value` pairs make over `base`
// (zsh's assignaparam with ASSPM_KEY_VALUE on an array): a key is the
// index of its value (from 0 under KSH_ARRAYS), the next word goes after
// it, the elements left out are empty.
static Result<vec<str>> keyed_elements(ExecContext& ctx, const Assignment& a, vec<str> base) {
  bool ksh = ctx.opts.get(OPT_KSH_ARRAYS);
  const vec<str>& words = a.elements;
  vec<opt<str>> full(s::make_move_iterator(base.begin()), s::make_move_iterator(base.end()));
  s::size_t next = 0;
  auto k = a.keyed.begin();   // the next pair, in the order of the words
  for (s::size_t i = 0; i < words.size(); ++i) {
    if (k == a.keyed.end() or k->at != i) {
      if (next >= full.size()) full.resize(next + 1);
      full[next++] = words[i];
      continue;
    }
    auto n = math_eval(words[i], ctx.params, math_options(ctx), &ctx.modules.math_funcs());
    if (not n) return s::unexpected(n.error());
    s::int64_t at = n->as_int();
    if (at < 0 or (not ksh and at == 0))
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "bad subscript for direct array assignment: " + words[i]});
    if (not ksh) --at;
    // Past 2^28 elements (set_slice's limit) it would take gigabytes:
    // zsh's message for an array it can't allocate.
    if (at >= s::int64_t{1} << 28)
      return s::unexpected(ShellError{ErrorKind::ExecError, "array too large"});
    auto slot = static_cast<s::size_t>(at);
    if (slot >= full.size()) full.resize(slot + 1);
    const str& value = words[++i];
    full[slot] = k->append and full[slot] ? *full[slot] + value : value;
    next = slot + 1;
    ++k;
  }
  vec<str> out;
  for (auto& e : full) out.push_back(e ? s::move(*e) : str{});
  return out;
}

// The array a subscript's range is taken of when there is none.
static const vec<str> NO_WORDS;

// Reads a subscript's bounds, expanded, for assign_element and
// subscript_element.  An index whose arithmetic fails is told and read as 0,
// a later bound then 0 unevaluated, as zsh's getarg under errflag, unless
// that is one zsh parses (parsed_bound), which forgets the error.
struct BoundMath {
  explicit BoundMath(ExecContext& c, bool held = false) : ctx(c), mo(math_options(c)), hold(held) {
    mo.arg = true;
  }

  s::int64_t index(strv text) {
    if (told) return 0;
    // (MathOptions::arg stops at its first top-level comma: `i=2,3; a[$i]=x`
    // sets a[2].)
    // An index is an expression (zsh's mathevalarg): none is an error.
    auto n = text.empty()
        ? Result<MathNum>(s::unexpected(ShellError{ErrorKind::ExecError,
                                                   "bad math expression: empty string"}))
        : math_eval(text, ctx.params, mo, &ctx.modules.math_funcs());
    if (n) return n->as_int();
    fail(s::move(n.error()));
    return 0;
  }

  // (Only the first counts.)
  void fail(ShellError why) {
    if (told) return;
    told = true;
    if (hold) error = s::move(why);
    else      zwarn(why);
  }

  void forget() {
    told = false;
    if (not error) return;
    zwarn(*error);
    error.reset();
  }

  // The bound `text` after its flags `g`, `special` when it is a
  // parsed_bound(), of a `scalar` or an array.  (While an error stands zsh's
  // patterns match nothing: a search of a scalar's characters, whose text
  // always has a `*` added.)
  SubscriptBound bound(const WrittenFlags* g, strv text, bool special, bool scalar) {
    SubscriptBound b = flags(g, scalar);
    if (special) forget();
    read(b, text, scalar);
    return b;
  }

  // Its flags, whose numbers are read before its text is expanded.
  SubscriptBound flags(const WrittenFlags* g, bool scalar) {
    SubscriptBound b;
    b.find  = g and g->kind;
    b.words = g and g->words and scalar;
    if (g and g->sep_given) b.sep = g->sep;
    if (b.find) {
      b.search.kind  = g->kind;
      b.search.exact = g->exact;
    }
    if (g) numbers(*g, &b.search);
    return b;
  }

  // The numbers of flags, which zsh's getarg reads without a search too.
  void numbers(const WrittenFlags& g, SubscriptSearch* q = nullptr) {
    SubscriptSearch unused;
    if (g.literal) return;
    if (not q) q = &unused;
    if (g.nth_expr) q->nth = index(*g.nth_expr);
    if (g.begin_expr) q->begin = index(*g.begin_expr);
  }

  void read(SubscriptBound& b, strv text, bool scalar) {
    if (b.find) {
      b.text = b.search.exact ? str(text) : tokenized_search(text);
      b.search.none = told and scalar and not b.words;
    } else {
      b.index = index(text);
    }
  }

  ExecContext& ctx;
  MathOptions  mo;
  // Of arithmetic: the error stays here, for the caller to tell.
  opt<ShellError> error;
  bool hold = false;
  bool told = false;   // an error stands
};

// The words `(w)` counts are split at $IFS.
static str subscript_ifs(ExecContext& ctx) {
  auto ifs = ctx.params.lookup("IFS");
  return ifs ? ifs->get().scalar() : str(" \t\n");
}

SubscriptElement subscript_element(ExecContext& ctx, strv name, strv sub, bool write) {
  SubscriptElement e;
  Assignment a;   // (its shape as written)
  Expander ex(*ctx.executor, ctx);
  s::size_t flags_len = note_written_subscript(a, sub);
  WrittenFlags f = flags_len ? written_flags(sub) : WrittenFlags{}, g;
  auto p = ctx.params.lookup(name);
  if (p and p->get().is_hash()) {
    // Flags drop off a key; a search picks elements, which arithmetic reads
    // as ${h[…]} does and assigns to none of (zsh's setnumvalue).
    e.kind = f.kind ? SubscriptElement::Kind::Found : SubscriptElement::Kind::Key;
    if (f.kind and not write) {
      // (The flags' numbers are arithmetic as written: `(n:$(cmd):r)` is an
      // error, and runs nothing.)
      str search(sub);
      if (not f.bad and f.nth_expr) {
        BoundMath math{ctx, true};
        search = str("(") + f.kind + (f.exact ? "e" : "") + "n:"
               + s::to_string(math.index(*f.nth_expr)) + ":)" + str(f.rest);
        if (parsed_bound(f.rest)) math.forget();
        if (math.error) {
          e.error = s::move(math.error);
          return e;
        }
      }
      auto found = ex.subscripted(name, search);
      if (not found) e.error = s::move(found.error());
      else if (*found)
        for (const auto& w : **found) e.text += (&w == &(*found)->front() ? "" : " ") + w;
      return e;
    }
    strv raw = sub.substr(flags_len);
    BoundMath math{ctx, true};
    math.numbers(f);
    if (parsed_bound(raw)) math.forget();
    e.error = s::move(math.error);
    Result<str> text;
    if (quotes_in_braces(raw)) {
      text = requoted_key(raw);
      if (text) text = ex.subscript(*text);
    } else {
      text = ex.subscript(raw);
    }
    if (text) {
      e.text = s::move(*text);
    } else {   // (assigned nowhere)
      e.kind = SubscriptElement::Kind::Found;
      e.error = s::move(text.error());
    }
    return e;
  }
  // Each bound is expanded once the one before it is read (`a[i++,$i]`).
  BoundMath math{ctx, true};
  bool backslash = sub.find('\\') != strv::npos;
  bool scalar = p and p->get().is_declared() and not p->get().is_array();
  auto bound = [&](const WrittenFlags& flags, strv text, bool special) {
    SubscriptBound b = math.flags(&flags, scalar);
    if (special) math.forget();
    if (flags.bad) math.fail({ErrorKind::ExecError, "character not in range"});
    auto r = ex.subscript(text, backslash);
    if (not r) math.fail(s::move(r.error()));
    math.read(b, r ? *r : str{}, scalar);
    return b;
  };
  strv lo_text = sub.substr(flags_len), hi_text;
  s::size_t comma = a.subscript_comma ? written_comma(sub, flags_len) : strv::npos;
  if (comma != strv::npos) {
    lo_text = sub.substr(flags_len, comma - flags_len);
    hi_text = sub.substr(comma + 1);
    hi_text = hi_text.substr(0, written_comma(hi_text, 0));
    if (a.subscript_hi_flags) {
      g = written_flags(hi_text);
      hi_text = g.rest;
    }
  }
  SubscriptBound lo = bound(f, lo_text, a.subscript_special), hi;
  // An (i) or (I) search is an index, which can't start a range; it is
  // assigned to all the same (zsh's getindex).
  bool index = f.kind == 'i' or f.kind == 'I', range = comma != strv::npos and not index;
  if (range) hi = bound(g, hi_text, a.subscript_hi_special);
  else if (comma != strv::npos) math.fail({ErrorKind::ExecError, "invalid subscript"});
  e.error = s::move(math.error);
  // (The arithmetic may have unset it, or made it another.)
  p = ctx.params.lookup(name);
  bool set = p and p->get().is_declared();
  scalar = set and not p->get().is_array();
  const str* held = scalar ? s::get_if<str>(&p->get().value) : nullptr;
  str made = scalar and not held ? p->get().scalar() : str{};
  e.range = subscript_range(scalar ? nullptr : set ? &p->get().array_ref() : &NO_WORDS,
                            held ? strv(*held) : strv(made), lo, range ? &hi : nullptr, ctx.opts,
                            ctx.opts.extended_glob(), subscript_ifs(ctx));
  // (After another comma zsh's getindex takes no subscript.)
  if (a.subscript_commas and range) {
    e.range.start = 0;
    e.range.end = -1;
  }
  return e;
}

// `name[sub]=value` (or `+=`, or `=(…)` for an array slice): one element
// of an associative array — through the handlers of a special one such as
// $mapfile — or of an ordinary array, which grows to fit.  On a scalar the
// subscript picks a character.
static Result<void> assign_element(ExecContext& ctx, const Assignment& a) {
  // An index's value, or, when its arithmetic failed, 0 once the error is
  // told: the assignment goes on, the line ending after it (`told`), unless
  // a bound after it is one zsh parses (parsed_bound), which forgets it.
  bool told = false;
  auto told_zero = [&]<typename T>(Result<T> r) -> T {
    if (r) return *r;
    zwarn(r.error());
    told = true;
    return T{};
  };
  // One of zsh's scalar specials jfsh keeps as a plain parameter, unset
  // (a special's node, $RPROMPT's, keeps its shared string):
  // zsh's node is a scalar, so `LANG[2]=x` sets characters, not elements.
  if (zsh_special_unset_at_start(a.name))
    if (auto p = ctx.params.lookup(a.name);
        not p or (not p->get().is_declared() and not (p->get().flags & PM_SPECIAL)))
      if (auto r = ctx.params.set_scalar(a.name, str{}); not r) return r;
  // `a[i]=([k]=v …)`: the elements the pairs make, put in there.
  if (a.array and not a.keyed.empty()) {
    // (With `+=` they are made over the whole array's elements, as zsh's
    // augment, and replace the element or slice.)
    auto cur = a.append ? ctx.params.lookup(a.name) : s::nullopt;
    auto elements = keyed_elements(ctx, a, cur and cur->get().is_array() ? cur->get().array()
                                                                        : vec<str>{});
    if (not elements) return s::unexpected(elements.error());
    Assignment plain = a;
    plain.elements = s::move(*elements);
    plain.keyed.clear();
    plain.append = false;
    return assign_element(ctx, plain);
  }
  const str& key = *a.subscript;
  // zsh's getkeystring fails the subscript: "character not in range".
  bool flagged = has_written_flags(a, key);
  WrittenFlags flags = flagged ? written_flags(key) : WrittenFlags{};
  if (flags.bad)
    return s::unexpected(ShellError{ErrorKind::ExecError, "character not in range"});
  auto failures = ctx.params.lookup_failures;
  auto raw = ctx.params.lookup_noget(a.name);
  // A module that came without the parameter: the message, and the element
  // is set on a new one (zsh's getindex clears errflag).
  if (ctx.params.lookup_failures != failures) (void)ctx.take_lookup_error();
  if (raw and raw->get().is_hash()) {
    Param& p = raw->get();
    if (a.array or a.subscript_whole)
      return s::unexpected(ShellError{ErrorKind::ExecError,
          a.name + ": attempt to set slice of associative array"});
    // Flags only as written (`h[(e)k]`), not from an expansion (`h[$k]`).
    if (not flagged) return assign_hash_element(p, a, key);
    auto stripped = hash_flags_key(ctx, a, key, flags);
    if (not stripped) return s::unexpected(stripped.error());
    BoundMath math{ctx};
    math.numbers(flags);
    if (a.subscript_key_special) math.forget();
    auto r = assign_hash_element(p, a, *stripped);
    // (An error told there ends the line once the key is assigned.)
    if (r and math.told) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
    return r;
  }
  // (unset reads the subscript first: set_scalar and set_slice refuse it.)
  if (auto p = ctx.params.lookup(a.name); p and p->get().is_readonly() and not a.unset) {
    return s::unexpected(ShellError{ErrorKind::ExecError,
        "read-only variable: " + a.name});
  } else if (a.subscript_whole) {
    // `name[@]=…` is the whole parameter, whatever its type.
    bool set = p and p->get().is_declared();
    if (set and not p->get().is_array() and a.array)
      return s::unexpected(ShellError{ErrorKind::ExecError,
          a.name + ": attempt to assign array value to non-array"});
    Assignment whole = a;
    whole.subscript.reset();
    if (set and (p->get().is_integer() or p->get().is_float()))
      return set_numeric(ctx, p->get(), whole);
    if (set and not p->get().is_array())
      return ctx.params.set_scalar(a.name, a.value, a.append);
    if (a.unset and p->get().array_ref().empty()) return {};
    return ctx.params.set_array(a.name, a.array ? a.elements : vec<str>{a.value}, a.append);
  } else if (p and p->get().is_declared() and (p->get().is_integer() or p->get().is_float())) {
    // As in zsh, a number has no elements: the whole value is assigned,
    // once its subscript has been checked (`k=@; i[$k]=5` and `i[0]=5` fail).
    // As zsh's getindex on a number: a search or a word flag (w f s)
    // leaves it alone; otherwise the index (after the flags, or all of a
    // malformed subscript) must not be 0.
    const WrittenFlags& f = flags;
    bool plain = not flagged or f.literal;
    if (not plain and not f.kind and f.rest.find_first_not_of(" \t\n") == strv::npos)
      return s::unexpected(ShellError{ErrorKind::ExecError, "bad math expression: empty string"});
    MathOptions mo = math_options(ctx);
    mo.arg = true;
    auto eval = [&](strv text) {
      return math_eval(text, ctx.params, mo, &ctx.modules.math_funcs());
    };
    // An index through told_zero (an empty one is mathevalarg's error);
    // `zeroed(true)` then sets the number to 0.
    auto eval_told = [&](strv text) {
      if (not text.empty()) return told_zero(eval(text));
      ShellError empty{ErrorKind::ExecError, "bad math expression: empty string"};
      return told_zero(Result<MathNum>(s::unexpected(s::move(empty))));
    };
    // (The arithmetic may have unset the number, or made it another.)
    auto set_all = [&](const Assignment& whole) -> Result<void> {
      auto q = ctx.params.lookup(a.name);
      if (q and q->get().is_declared() and (q->get().is_integer() or q->get().is_float()))
        return set_numeric(ctx, q->get(), whole);
      return ctx.params.set_scalar(a.name, whole.value);
    };
    auto zeroed = [&](bool set) -> Result<void> {
      if (set and not a.append and not a.array) {
        Assignment zero = a;
        zero.subscript.reset();
        zero.value = "0";
        if (auto r = set_all(zero); not r) return r;
      }
      return s::unexpected(ShellError{ErrorKind::ExecError, {}});
    };
    bool zero_ok = ctx.opts.get(OPT_KSH_ARRAYS) or ctx.opts.get(OPT_KSH_ZERO_SUBSCRIPT);
    // `+=` adds to the number only through a range that is the whole
    // value, as zsh's getindex leaves it (start 0, end -1): `j[1,-1]`,
    // `j[0,-1]` (KSH_ARRAYS: `j[0,-1]`).
    bool whole_range = false;
    // (Flags that neither search nor count words change nothing.)
    bool bare = plain or not (f.kind or f.words);
    strv text = plain ? strv(key) : f.rest;
    s::size_t comma = bare and a.subscript_comma ? subscript_comma_at(text) : strv::npos;
    // An (i)/(I) search can't start a range (zsh's getindex; the number
    // is left as it is here).
    if (not plain and (f.kind == 'i' or f.kind == 'I') and a.subscript_comma
        and subscript_comma_at(f.rest) != str::npos)
      return s::unexpected(ShellError{ErrorKind::ExecError, "invalid subscript"});
    if (comma != str::npos and a.subscript_hi_flags
        and written_flags_length(text.substr(comma + 1)) > 0) {
      // A second bound that is a search (`j[1,(r)x]`) finds an index in
      // the number's text, never -1: a slice, which `=` assigns whole.
      auto lo = eval(text.substr(0, comma));
      if (not lo) return s::unexpected(lo.error());
      if (ctx.lookup_failing()) return {};
    } else if (comma != str::npos) {
      // A range: each bound once, as getarg reads them (`j[i++,-1]`).
      // One whose arithmetic fails is told and read as 0 (the second then
      // unevaluated), and the assignment goes on, its value read as
      // arithmetic under the error: 0 (`j[2,1+]=7`).  [0,0] assigns
      // nothing.
      auto lo = eval_told(text.substr(0, comma));
      auto hi = told ? MathNum{} : eval_told(text.substr(comma + 1));
      if (told) return zeroed(lo.as_int() != 0 or hi.as_int() != 0);
      if (ctx.lookup_failing()) return {};
      bool ksh = ctx.opts.get(OPT_KSH_ARRAYS);
      // (Through `[0,0,…]` it is added, then told: zsh's getindex takes no
      // subscript after another comma, but has marked it empty.)
      if (a.append and a.subscript_commas and lo.as_int() == 0 and hi.as_int() == 0
          and not zero_ok) {
        Assignment sum = a;
        sum.subscript.reset();
        if (auto r = set_all(sum); not r) return r;
        return s::unexpected(ShellError{ErrorKind::ExecError,
            a.name + ": assignment to invalid subscript range"});
      }
      whole_range = a.subscript_commas
                 or (hi.as_int() == -1
                     and (lo.as_int() == 0 or (lo.as_int() == 1 and not ksh)));
      // (`+=` through `[0,0]` is a slice, below.)
      if (not a.append and lo.as_int() == 0 and hi.as_int() == 0 and not zero_ok)
        return s::unexpected(ShellError{ErrorKind::ExecError,
            a.name + ": assignment to invalid subscript range"});
    } else if (not plain and (f.kind == 'r' or f.kind == 'R') and a.subscript_comma
               and subscript_comma_at(f.rest) != strv::npos) {
      // `j[(r)5,-1]`: the search finds a character of the number's text
      // (zsh's getarg, KSH_ARRAYS or not), and from the first (0 for none
      // going back) to -1 is the whole value.
      s::size_t k = subscript_comma_at(f.rest);
      strv pattern = f.rest.substr(0, k), hi_text = f.rest.substr(k + 1);
      SearchPattern search = f.exact ? SearchPattern{str(pattern)}
                                     : search_pattern(pattern, true, ctx.opts,
                                                      ctx.opts.extended_glob());
      str digits = p->get().scalar();
      SubscriptSearch q{.kind = f.kind, .exact = f.exact, .none = search.none,
                        .whole = search.whole};
      // Its (n:N:) and (b:N:), read with the flags (zsh's getarg).
      if (f.nth_expr) {
        auto nth = eval(*f.nth_expr);
        if (not nth) return s::unexpected(nth.error());
        q.nth = nth->as_int();
      }
      if (f.begin_expr) {
        auto beg = eval(*f.begin_expr);
        if (not beg) return s::unexpected(beg.error());
        q.begin = beg->as_int();
      }
      bool mb = ctx.opts.multibyte();
      auto pat = CompiledPattern::compile(search.text, false, ctx.opts.extended_glob(), mb);
      s::int64_t found = subscript_search(q, nullptr, digits, pattern, pat, mb);
      opt<s::int64_t> hi;
      if (written_flags_length(hi_text) == 0) {
        auto h = eval(hi_text);
        if (not h) return s::unexpected(h.error());
        hi = h->as_int();
      }
      if (ctx.lookup_failing()) return {};
      whole_range = hi == -1 and found <= 1;
    } else if (not plain and f.words and not f.kind) {
      // (w): the index is read for its errors (`j[(w)1+]=7` sets 0).
      eval_told(f.rest.substr(0, subscript_comma_at(f.rest)));
      if (told) return zeroed(true);
    } else if (bare) {
      if (text.empty())   // mathevalarg's (`i[$e]=5`)
        return s::unexpected(ShellError{ErrorKind::ExecError, "bad math expression: empty string"});
      auto n = eval(text);
      if (not n) return s::unexpected(n.error());
      // A setter in it that failed ($UID's) ended the line already.
      if (ctx.lookup_failing()) return {};
      // (`+=` there is a slice, below: zsh's getindex leaves it empty.)
      if (n->as_int() == 0 and (flagged or not zero_ok) and not a.append)
        return s::unexpected(ShellError{ErrorKind::ExecError,
            a.name + ": assignment to invalid subscript range"});
    }
    if (a.array)
      return s::unexpected(ShellError{ErrorKind::ExecError,
          a.name + ": attempt to assign array value to non-array"});
    if (a.append and not whole_range)
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "attempt to add to slice of a numeric variable"});
    Assignment whole = a;
    whole.subscript.reset();
    return set_all(whole);
  }
  // An array for a set scalar's element is refused before its subscript
  // is read (zsh's assignaparam order: `a=''; a[(r)q]=(P Q)`).
  if (a.array)
    if (auto p = ctx.params.lookup(a.name);
        p and p->get().is_declared() and not p->get().is_array())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          a.name + ": attempt to assign array value to non-array"});
  s::int64_t first, last;
  // (An index whose arithmetic fails is told and read as 0, and the
  // assignment goes on: `a[2,1+]=y` puts y in before a[2].)
  BoundMath math{ctx};
  // Flags as written: a search (r R i I) picks the element, as
  // ${a[(i)pat]} finds it; the others drop off with their arguments,
  // leaving the index (on a scalar, w and s:x: count words).
  strv idx = key;
  WrittenFlags f;
  if (has_written_flags(a, key)) {
    f = written_flags(key);
    if (not f.literal) idx = f.rest;
    if (not f.literal and not f.kind and idx.find_first_not_of(" \t\n") == strv::npos)
      return s::unexpected(ShellError{ErrorKind::ExecError, "bad math expression: empty string"});
  }
  bool ksh = ctx.opts.get(OPT_KSH_ARRAYS);
  auto p = ctx.params.lookup(a.name);
  bool scalar = p and p->get().is_declared() and not p->get().is_array();
  bool array = p and p->get().is_declared() and p->get().is_array();
  // Looks the parameter up again after a subscript's arithmetic, whose math
  // functions may have unset it, or made it another: unset then leaves what
  // is there (`gone`), an assignment goes to that.
  bool gone = false;
  auto look_again = [&]() -> Result<void> {
    bool was_scalar = scalar, was_array = array;
    p = ctx.params.lookup(a.name);
    bool set = p and p->get().is_declared(), hash = set and p->get().is_hash();
    array  = set and p->get().is_array();
    scalar = set and not array and not hash;
    gone = a.unset and (scalar != was_scalar or array != was_array);
    if (hash and not gone)
      return s::unexpected(ShellError{ErrorKind::ExecError,
          a.name + ": attempt to set slice of associative array"});
    return {};
  };
  // An unset name is made an empty array before its subscript is read (zsh's
  // assignsparam): what an index that can't be assigned leaves.
  auto made_first = [&]() -> Result<void> {
    if (a.unset or (p and p->get().is_declared())) return {};
    return ctx.params.set_array(a.name, {}, false);
  };
  // A top-level comma written in the subscript ends the first bound.
  auto split_comma = [&](strv text) {
    auto k = not a.subscript_comma ? strv::npos
           : a.subscript_at ? a.subscript_at - static_cast<s::size_t>(text.data() - key.data())
           : subscript_comma_at(text);
    if (k == strv::npos) return s::pair<strv, opt<strv>>{text, s::nullopt};
    return s::pair<strv, opt<strv>>{text.substr(0, k), text.substr(k + 1)};
  };
  auto [lo_text, hi_text] = split_comma(idx);
  // A range's second bound may have flags of its own (`a[2,(i)z]`).
  WrittenFlags g;
  if (hi_text and a.subscript_hi_flags and hi_text->starts_with('(')) {
    g = written_flags(*hi_text);
    if (not g.literal) hi_text = g.rest;
  }
  auto counts = [&](const WrittenFlags& b) {
    return not b.literal and (b.kind or (b.words and scalar));
  };
  // (Its positions are no longer as written, KSH_ARRAYS from 0.)
  bool ranged = counts(f) or counts(g), by_index = false;
  if (ranged) {
    // An (i)/(I) search gives an index, which can't start a range: zsh's
    // getindex says so, but leaves the value at the index found, which
    // the assignment still goes through (`a[(i)c,(i)d]+=x` in an eval
    // is `a[(i)c]+=x`, `3x`), before the error ends the line.
    bool index = counts(f) and (f.kind == 'i' or f.kind == 'I');
    if (hi_text and index and not a.unset) {
      Assignment single = a;
      single.subscript = key.substr(0, key.size() - f.rest.size()) + str(lo_text);
      single.subscript_comma = single.subscript_commas = single.subscript_hi_flags = false;
      single.subscript_at = 0;
      if (auto r = assign_element(ctx, single); not r) return r;
    }
    if (hi_text and index) {
      if (a.unset) math.bound(&f, lo_text, a.subscript_special, scalar);   // (its flags' errors)
      return s::unexpected(ShellError{ErrorKind::ExecError,
                                      math.told ? str{} : "invalid subscript"});
    }
    SubscriptBound lo = math.bound(&f, lo_text, a.subscript_special, scalar), hi;
    if (hi_text and a.subscript_commas)
      hi_text = hi_text->substr(0, subscript_comma_at(*hi_text));
    if (hi_text) hi = math.bound(&g, *hi_text, a.subscript_hi_special, scalar);
    if (ctx.lookup_failing()) return {};
    if (auto r = look_again(); not r or gone) return r;
    // The scalar's own text when it holds one (no copy), else its value.
    const str* held = scalar ? s::get_if<str>(&p->get().value) : nullptr;
    str made = scalar and not held ? p->get().scalar() : str{};
    strv text = held ? strv(*held) : strv(made);
    auto range = subscript_range(scalar ? nullptr : array ? &p->get().array_ref() : &NO_WORDS, text,
                                 lo, hi_text ? &hi : nullptr, ctx.opts, ctx.opts.extended_glob(),
                                 subscript_ifs(ctx));
    // (After another comma zsh's getindex takes no subscript.)
    if (a.subscript_commas) { range.start = 0; range.end = -1; }
    if (range.empty) {
      if (auto r = made_first(); not r) return r;
      return s::unexpected(ShellError{ErrorKind::ExecError, math.told ? str{}
          : a.name + ": assignment to invalid subscript range"});
    }
    if (scalar) {
      // (A part assigned gives typeset -L/-R/-Z no width, as set_slice.)
      int width = p->get().width;
      auto r = ctx.params.set_scalar(a.name, assign_scalar_range(text, range, a.value, a.append,
                                                                 ctx.opts));
      if (auto q = ctx.params.lookup(a.name)) q->get().width = width;
      if (math.told and (r or a.unset)) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
      return r;
    }
    first = range.start < 0 ? range.start : range.start + 1;
    last  = range.end;
    by_index = range.index;
    if (by_index) {
      if (not ksh) {
        if (range.start > 0) --first;
        --last;
      }
      // zsh's quirk: a[(i)pat]+=v appends to the index the search gave, not
      // to the element (`x 2Q z`, `0Q x y z`).
      if (a.append and not a.array) {
        auto r = ctx.params.set_slice(a.name, first, last, {s::to_string(range.start) + a.value},
                                      false, false, ctx.opts.multibyte());
        if (r and math.told) return s::unexpected(ShellError{ErrorKind::ExecError, {}});
        return r;
      }
    }
  } else {
    // Only a comma written in the subscript makes a range (`a[2,3]=x`).
    // A bound left out (`a[2,]=x`, `a[$e,2]=x`) is mathevalarg's empty
    // string.
    math.numbers(f);
    if (a.subscript_special) math.forget();
    first = last = math.index(lo_text);
    if (hi_text) {
      math.numbers(g);
      if (a.subscript_hi_special) math.forget();
      // (After another comma zsh's getindex takes no subscript.)
      bool whole = a.subscript_commas;
      last = math.index(*hi_text);
      if (whole and (first != 0 or last != 0 or ksh or ctx.opts.get(OPT_KSH_ZERO_SUBSCRIPT))) {
        first = ksh ? 0 : 1;
        last = -1;
      }
    }
    if (auto r = look_again(); not r or gone) return r;
  }
  // KSH_ARRAYS subscripts start at 0; KSH_ZERO_SUBSCRIPT takes a[0] for a[1].
  if (ranged) {
    // (Counted already.)
  } else if (ksh) {
    // Wrapping as zsh's does (INT64_MAX + 1 ends up an invalid 0), without
    // signed overflow.
    auto up = [](s::int64_t i) {
      return i >= 0 ? static_cast<s::int64_t>(static_cast<s::uint64_t>(i) + 1) : i;
    };
    first = up(first);
    last  = up(last);
  } else if (first == 0 and last == 0 and ctx.opts.get(OPT_KSH_ZERO_SUBSCRIPT)) {
    first = last = 1;
  }
  // A setter in the subscript that failed ($UID's) ended the line already.
  if (ctx.lookup_failing()) return {};
  // (After a failed index, [0] assigns nothing, its error unsaid.)
  ShellError silent{ErrorKind::ExecError, {}};
  if (first == 0 and last == 0) {
    if (auto r = made_first(); not r) return r;
    if (math.told) return s::unexpected(silent);
  }
  // unset leaves an array alone from past its end (zsh's bin_unset, which
  // takes an (i) or (I) index for one from 1 under KSH_ARRAYS too), and from
  // an element counted from the end but the last: its arrlen_gt takes the
  // start as unsigned.
  if (a.unset and array and not (first == 0 and last == 0)) {
    auto size = static_cast<s::int64_t>(p->get().array_ref().size());
    if (first < -1 or first > size + (ksh and by_index)
        or (first == 0 and size == 0 and not by_index)) {
      if (math.told) return s::unexpected(silent);
      return {};
    }
  }
  // A word added through a range that is the whole array (zsh's start 0,
  // end -1: `a[1,-1]+=x`) is a new last element, as `a+=x`; under
  // KSH_ARRAYS it goes onto the first element.
  if (a.append and not a.array and (first == 0 or first == 1) and last == -1 and p
      and p->get().is_declared() and p->get().is_array()) {
    if (not ksh) return ctx.params.set_array(a.name, {a.value}, true);
    last = 1;
  }
  auto r = ctx.params.set_slice(a.name, first, last,
                                a.array ? a.elements : vec<str>{a.value}, a.append, a.array,
                                ctx.opts.multibyte());
  if (math.told and (r or a.unset)) return s::unexpected(silent);
  return r;
}

bool refuses_array(ExecContext& ctx, strv name) {
  auto p = ctx.params.lookup_raw(name);
  // The scalar side of the user's tie refuses one (zsh's assignaparam),
  // after it is found read-only.
  if (p and (p->get().flags & (PM_TIED | PM_SPECIAL)) == PM_TIED and p->get().is_scalar()
      and not p->get().is_readonly())
    return true;
  strv type = zsh_special_type(name);
  if (type != "scalar" and type != "integer") return false;
  // (A special jfsh has refuses it itself: ParamTable::set_array.)
  if (p and (p->get().flags & PM_SPECIAL)) return false;
  return zsh_special_param(p ? &p->get() : nullptr, name);
}

// `2=(a b)`: the words in the place of $2, or after it with `+=`, as a
// slice of $argv (zsh's argvparam).
static void set_positional_array(ExecContext& ctx, s::size_t n, const Assignment& a) {
  auto& argv = ctx.positional;
  if (argv.size() < n - 1 + a.append) argv.resize(n - 1 + a.append);
  auto at = argv.begin() + static_cast<s::ptrdiff_t>(n - 1 + a.append);
  if (not a.append and at != argv.end()) at = argv.erase(at);
  argv.insert(at, a.elements.begin(), a.elements.end());
}

Result<void> set_array_value(ExecContext& ctx, strv name, const Assignment& a) {
  if (not name.empty() and name.find_first_not_of("0123456789") == strv::npos)
    if (s::size_t n = s::strtoul(str(name).c_str(), nullptr, 10); n > 0) {
      // (keyed_elements' limit.)
      if (n >= s::size_t{1} << 28)
        return s::unexpected(ShellError{ErrorKind::ExecError, "array too large"});
      Assignment words = a;
      if (not a.keyed.empty()) {
        auto elements = keyed_elements(ctx, a, {});
        if (not elements) return s::unexpected(elements.error());
        words.elements = s::move(*elements);
      }
      set_positional_array(ctx, n, words);
      return {};
    }
  if (refuses_array(ctx, name))
    return s::unexpected(ShellError{ErrorKind::ExecError,
        str(name) + ": attempt to assign array value to non-array"});
  if (a.keyed.empty()) return ctx.params.set_array(name, a.elements, a.append);
  // (Through named references, its value read through its getter.)
  auto found = ctx.params.lookup(name);
  // (One TYPESET_TO_UNSET left unset has its type.)
  const Param* p = found and (found->get().is_set() or found->get().is_defaulted())
                 ? &found->get() : nullptr;
  const vec<str>& words = a.elements;
  vec<str> out;
  if (p and p->is_hash()) {
    // Each word a key or its value (zsh's assignaparam), the pairs taken
    // in order: `[k]+=v` adds to what the key has by then.
    if (a.keyed.size() * 2 != words.size())
      return s::unexpected(ShellError{ErrorKind::ExecError,
          "bad [key]=value syntax for associative array"});
    umap<str, str> now;
    const umap<str, str> none;
    const umap<str, str>& before = a.append ? p->hash_ref() : none;
    for (const auto& k : a.keyed) {
      const str& key = words[k.at];
      str value = words[k.at + 1];
      if (k.append) {
        auto n = now.find(key);
        auto b = before.find(key);
        value = (n != now.end() ? n->second : b != before.end() ? b->second : str{}) + value;
      }
      now[key] = value;
      out.push_back(key);
      out.push_back(s::move(value));
    }
    return ctx.params.set_array(name, s::move(out), a.append);
  }
  if (a.append and p) out = p->is_array() ? p->array() : vec<str>{p->scalar()};
  auto full = keyed_elements(ctx, a, s::move(out));
  if (not full) return s::unexpected(full.error());
  return ctx.params.set_array(name, s::move(*full), false);
}

// One assignment, expanded: `name=value` on an integer or float is
// arithmetic, `name+=value` on an array appends an element, as in zsh.
static Result<void> assign_one(ExecContext& ctx, const Assignment& a) {
  // A name with letters past ASCII, parsed while identifiers could have
  // them, assigned after that changed (`setopt posixidentifiers; zö=1` on
  // one line): zsh's assignment checks the name again.
  if (s::any_of(a.name.begin(), a.name.end(), [](char c) { return c & 0x80; })
      and not is_identifier(a.name, ctx.opts.wide_idents()))
    return s::unexpected(ShellError{ErrorKind::ExecError, "not an identifier: " + a.name
                                    + (a.subscript ? "[" + *a.subscript + "]" : str{})});
  if (auto e = ctx.params.restricted(a.name)) return s::unexpected(*e);
  // A named reference to a positional parameter sets that one.
  if (auto r = ctx.params.lookup_ref(a.name); r and r->get().is_nameref()) {
    if (auto t = ctx.params.assign_target(a.name); t.positional()) {
      // (An array only by its own name.)
      if (a.array)
        return s::unexpected(ShellError{ErrorKind::ExecError,
            t.name + ": attempt to assign array value to non-array"});
      Assignment to = a;
      to.name = t.name;
      return assign_one(ctx, to);
    }
  }
  // `2=x` sets a positional parameter (`0=x` sets $0).
  if (not a.name.empty() and s::isdigit(static_cast<unsigned char>(a.name[0]))) {
    s::size_t n = s::strtoul(a.name.c_str(), nullptr, 10);
    if (a.array and not a.subscript and n > 0)
      return set_array_value(ctx, a.name, a);
    if (a.array or a.subscript)
      return s::unexpected(ShellError{ErrorKind::ExecError,
                                      a.name + ": attempt to assign array value to non-array"});
    // ($0 itself is a parameter: read-only, or a local that hides it.)
    if (a.name == "0") return ctx.params.set_scalar(a.name, a.value, a.append);
    if (n == 0) {
      ctx.arg0 = a.append ? ctx.arg0 + a.value : a.value;
      return {};
    }
    if (ctx.positional.size() < n) ctx.positional.resize(n);
    str& slot = ctx.positional[n - 1];
    slot = a.append ? slot + a.value : a.value;
    return {};
  }
  if (a.subscript) return assign_element(ctx, a);
  // GLOB_ASSIGN makes the parameter anew (zsh's unsetparam), its type
  // and all.
  // (zsh's addvars unsets `name` itself, so `x+=q*` is the matches alone;
  // an element takes them as an array, a[2]=q* splicing them in.)
  if (a.glob_assigned) (void)ctx.params.unset(a.name);
  // (A special scalar refuses an array: ParamTable::set_array.)
  if (a.array) return set_array_value(ctx, a.name, a);
  // A module's mark: the module comes in once (zsh's assignsparam).  One
  // that came without the parameter is the error, and nothing is assigned;
  // a mark whose module didn't load takes the value itself, as zsh's does
  // (and names the module it will try next).
  if (auto raw = ctx.params.lookup_raw(a.name); raw and (raw->get().flags & PM_AUTOLOAD)) {
    auto failures = ctx.params.lookup_failures;
    (void)ctx.params.lookup_noget(a.name);
    if (ctx.params.lookup_failures != failures) return {};
    if (auto mark = ctx.params.lookup_raw(a.name); mark and (mark->get().flags & PM_AUTOLOAD)) {
      Param& m = mark->get();
      m.value = a.append ? m.scalar() + a.value : a.value;
      return {};
    }
  }
  // (One TYPESET_TO_UNSET left unset keeps its type, as does a special:
  // `unset SHLVL; SHLVL=2` is an integer.)
  // (The getter runs for a number alone, which `+=` adds to.)
  if (auto p = ctx.params.lookup_noget(a.name);
      p and (p->get().is_set() or p->get().is_defaulted() or (p->get().flags & PM_SPECIAL))) {
    Param& old = p->get();
    if (old.is_integer() or old.is_float())
      return set_numeric(ctx, ctx.params.lookup(a.name)->get(), a);
    // (Under KSH_ARRAYS `+=` adds to element 0: ParamTable::set_scalar.)
    if (a.append and old.is_array() and not ctx.opts.get(OPT_KSH_ARRAYS))
      return ctx.params.set_array(a.name, {a.value}, true);
  }
  return ctx.params.set_scalar(a.name, a.value, a.append);
}

// A special with a setter, or one side of a tie, is assigned in place in
// front of a command and put back when it is done, as zsh's save_params
// and restore_params: the other names of its storage ($histchars and
// $HISTCHARS, a tie's other side) and the locals made over it see the
// value.  Not $UID and its kin (prefix_param), nor what an earlier
// assignment of the command made in its scope.
static bool assigned_in_place(const ParamTable& params, const Param& o) {
  if (o.name == "UID" or o.name == "EUID" or o.name == "GID" or o.name == "EGID") return false;
  if (params.in_current_scope(o)) return false;
  return (o.flags & PM_TIED)
      or ((o.flags & PM_SPECIAL) and o.handlers
          and (o.handlers->set_scalar or o.handlers->set_array));
}

// In front of a command, `name` is first copied into the command's own
// scope with the outer parameter's value, type and attributes (not
// readonly: an assignment to that fails), so assigning to the copy acts
// as on the original and the original comes back afterwards.
// An array assigned, or a word added to an array (which stays one), is
// not exported: zsh's addvars exports through ALLEXPORT, which only
// createparam and setstrvalue heed.
static Result<void> prefix_param(ParamTable& params, const Assignment& a, bool exported,
                                 bool fresh) {
  const str& name = a.name;
  // A caller's private parameter can't be shadowed either.
  if (params.private_blocks(name))
    return s::unexpected(ShellError{ErrorKind::ExecError,
                                    name + ": can't change parameter attribute"});
  if (auto e = params.restricted(name)) return s::unexpected(*e);
  auto outer = params.lookup(name);
  if (outer and outer->get().is_readonly())
    return s::unexpected(ShellError{ErrorKind::ExecError, "read-only variable: " + name});
  // $UID and its kin are the process's own: the copy keeps their setter,
  // so the assignment changes the ID (a failure stops the command), as
  // zsh's does.
  bool own_id = name == "UID" or name == "EUID" or name == "GID" or name == "EGID";
  Param* p = nullptr;
  bool keeps_array = false;   // a special array assigned in place stays one
  // (`fresh`: a new scalar stands for an ordinary parameter instead; a
  // special is unset, as zsh's addvars does under KSH_ARRAYS, and stays.)
  bool ksh_unset = fresh and outer and (outer->get().flags & PM_SPECIAL);
  if (ksh_unset) fresh = false;
  if (outer and not fresh and assigned_in_place(params, outer->get())
      and params.save_in_place(outer->get())) {
    if (ksh_unset) (void)params.unset(name);
    p = &outer->get();
    keeps_array = p->is_array();
    // An assignment of a word to a tie's array exports the scalar (zsh's
    // arrfixenv under the ALLEXPORT addvars sets).
    if (exported and not a.array and p->is_array())
      if (auto partner = params.tied_partner(name))
        if (auto sp = params.lookup_raw(*partner)) sp->get().flags |= PM_EXPORTED;
  } else if (outer and fresh and params.local_scope() == params.current_scope()) {
    // With no scope of its own (a function under POSIX_BUILTINS) the
    // parameter itself is unset and made anew (a local stays, unset).
    (void)params.unset(name);
    if (auto again = params.lookup(name)) {
      p = &again->get();
      p->value = str{};
      p->flags = PM_SCALAR | PM_UNSET | (p->flags & (PM_LOCAL | PM_PRIVATE | PM_HIDE));
    } else {
      Param g;
      g.name = name;
      params.put_global(s::move(g));
      p = &params.lookup_raw(name)->get();
    }
  } else if (outer and params.in_current_scope(outer->get())) {
    if (ksh_unset and params.local_scope() == params.current_scope()) (void)params.unset(name);
    p = &outer->get();   // made by an earlier assignment of this command
  } else if (outer and fresh) {
    p = &params.assign(name, str{}, PM_SCALAR | PM_UNSET | (outer->get().flags & PM_LOCAL));
    p->scope = outer->get().scope;
  } else if (outer) {
    const Param& o = outer->get();
    int level = o.scope;
    s::uint32_t drop = PM_READONLY | PM_PRIVATE | PM_TIED | (own_id ? 0u : +PM_SPECIAL);
    ParamValue value = o.value;
    uptr<ParamHandlers> handlers;
    if (own_id and o.handlers) handlers = s::make_unique<ParamHandlers>(*o.handlers);
    p = &params.assign(name, s::move(value), o.flags & ~drop);
    if (handlers) p->handlers = s::move(handlers);
    p->base = o.base;
    p->width = o.width;
    // It stands for the original, so `typeset -p` in a function says -g
    // just when it would for that one.
    p->scope = level;
  } else {
    p = &params.assign(name, str{}, PM_SCALAR | PM_UNSET);
    p->scope = 0;
  }
  if (exported and not a.array and not (a.append and p->is_array()) and not keeps_array)
    p->flags |= PM_EXPORTED;
  return {};
}

Result<void> Executor::assign_expanded(const Assignment& a) { return assign_one(mCtx, a); }

namespace {

// zsh's isident for a name a builtin assigns: a positional parameter's
// number or an identifier (with `wide` letters past ASCII too), or an
// element, `name[sub]` with balanced brackets ending the word.
enum class NameKind : s::uint8_t { Bad, Plain, Element };

NameKind assigned_name(strv name, bool wide) {
  auto digit = [](char c) { return s::isdigit(static_cast<unsigned char>(c)) != 0; };
  if (not name.empty()
      and (s::all_of(name.begin(), name.end(), digit) or is_identifier(name, wide)))
    return NameKind::Plain;
  auto lb = name.find('[');
  if (lb == strv::npos or lb == 0 or name.back() != ']' or lb + 2 >= name.size()
      or not is_identifier(name.substr(0, lb), wide))
    return NameKind::Bad;
  int depth = 0;
  for (s::size_t i = lb; i < name.size(); ++i) {
    if (name[i] == '\\') ++i;
    else if (name[i] == '[') ++depth;
    else if (name[i] == ']' and --depth == 0 and i + 1 != name.size()) return NameKind::Bad;
  }
  return depth == 0 ? NameKind::Element : NameKind::Bad;
}

}  // namespace

// The kind of parameter zsh's check_warn_pm names for an assignment
// (assignaparam's "array" for an association too).
static const char* assign_kind(const Assignment& a) { return a.array ? "array" : "scalar"; }

bool Executor::assign_named(Assignment a, bool warn) {
  // An element's subscript is expanded, as zsh's getarg does (oh-my-zsh's
  // `read -u $fd "_OMZ_ASYNC_PIDS[$handler]"`, powerlevel10k's `sysread
  // 'buf[$#buf+1]'`).
  auto kind = assigned_name(a.name, mCtx.opts.wide_idents());
  if (kind == NameKind::Bad) {
    zwarnf("not an identifier: %s", a.name.c_str());
    mCtx.aborting = true;
    return false;
  }
  Result<void> r;
  if (kind == NameKind::Element and bad_subscript(a.name)) {
    r = s::unexpected(ShellError{ErrorKind::ExecError, "not an identifier: " + a.name});
  } else if (kind == NameKind::Element) {
    Expander ex{*this, mCtx};
    r = expand_subscript(ex, a);
  }
  if (r and warn and mCtx.params.warns())
    mCtx.params.check_warn(a.name, assign_kind(a), not a.subscript);
  if (r) r = assign_one(mCtx, a);
  if (not r) {
    mCtx.assign_failed(r.error());
    return false;
  }
  return true;
}

bool Executor::assign_var(str name, str value, bool warn) {
  Assignment a;
  a.name  = s::move(name);
  a.value = s::move(value);
  return assign_named(s::move(a), warn);
}

bool Executor::assign_array_var(str name, vec<str> values, bool warn) {
  Assignment a;
  a.name     = s::move(name);
  a.elements = s::move(values);
  a.array    = true;
  return assign_named(s::move(a), warn);
}

bool Executor::loop_var(const str& name, str value) {
  auto raw = mCtx.params.lookup_ref(name);
  if (not raw or not raw->get().is_nameref()) return assign_var(name, s::move(value), true);
  Param& ref = raw->get();
  str msg;
  if (ref.is_readonly()) {
    msg = "read-only reference: " + name;
  } else if (not ParamTable::valid_ref_name(value, ref.flags & PM_UPPER)) {
    msg = "invalid variable name: " + value;
  } else {
    ref.base = 0;
    if (auto r = mCtx.params.set_ref(ref, s::move(value)); not r) msg = r.error().message;
  }
  if (msg.empty()) return true;
  zwarn(msg);
  mCtx.aborting = true;
  return false;
}

Executor::AssignResult Executor::apply_assigns(vec<Assignment>& assigns, AssignTo to,
                                               opt<int>& subst_status, bool traced) {
  Expander ex{*this, mCtx};
  if (traced and not assigns.empty()) xtrace_pending() += trace_prompt();
  int rc = 0;
  bool warned = false;   // only failures zsh warns of
  // The status as the assignments go (zsh's cmdoutval): the last command
  // substitution's, 1 after a warned failure if it was 0.
  opt<int> status;
  // What is assigned in place is saved before any assignment is made
  // (zsh's save_params): `HISTCHARS=@ histchars='#' cmd` puts back both
  // as they were.
  bool ksh_fresh = to == AssignTo::Exported and mCtx.opts.get(OPT_KSH_ARRAYS);
  if (to != AssignTo::Shell)
    for (const auto& a : assigns) {
      if (a.subscript) continue;
      auto o = mCtx.params.lookup_raw(a.name);
      if (not o or o->get().is_readonly()) continue;
      bool fresh = ksh_fresh and not a.array and not (o->get().flags & PM_SPECIAL);
      if (not fresh and assigned_in_place(mCtx.params, o->get()))
        (void)mCtx.params.save_in_place(o->get());
    }
  for (auto& a : assigns) {
    // (zsh makes no assignment that is all of a `time`'s command: this one's
    // name is no error then.)
    if (to == AssignTo::Shell and a.name.starts_with('[') and not a.array
        and not mJobTimings.empty() and mJobTimings.back().timed
        and mJobTimings.back().depth == mPlineDepth)
      continue;
    ex.clear_subst_status();
    // The name, its subscript as written, comes before the value is expanded,
    // so what that traces is on the line after it (zsh's addvars).
    if (traced) xtrace_pending() += a.name + (a.append ? "+=" : "=");
    auto r = expand_assignment(ex, a, true, false, traced);
    if (auto st = ex.subst_status()) status = st;
    // In front of a command a named reference's parameter is the one
    // copied and assigned, put back afterwards (zsh's save_params finds
    // it through the reference): when no local hides it.
    if (r and to != AssignTo::Shell and not a.subscript)
      if (auto ref = mCtx.params.lookup_ref(a.name); ref and ref->get().is_nameref()) {
        auto t = mCtx.params.assign_target(a.name);
        auto seen = t.name.empty() ? s::nullopt : mCtx.params.lookup_ref(t.name);
        bool innermost = t.param ? seen and &seen->get() == t.param : not seen;
        if (not t.lost and innermost and not (t.param and t.param->is_nameref())
            and not t.positional())
          a.name = t.name;
      }
    // `a[i]=x` in front of a command changes the parameter itself, as in
    // zsh (before an external command that is in the child).
    // Under KSH_ARRAYS a scalar there replaces the parameter, not its
    // element 0 (zsh's addvars unsets it first).
    if (r and to != AssignTo::Shell and not a.subscript)
      r = prefix_param(mCtx.params, a, to == AssignTo::Exported,
                       to == AssignTo::Exported and not a.array
                       and mCtx.opts.get(OPT_KSH_ARRAYS));
    bool was_aborting = mCtx.aborting;
    // (Not in front of a command: zsh's ADDVAR_RESTORE.)
    if (r and to == AssignTo::Shell and mCtx.params.warns())
      mCtx.params.check_warn(a.name, assign_kind(a), not a.subscript);
    if (r) r = assign_one(mCtx, a);
    // zsh's export_param reads what it exports: a special's getter runs
    // (`RANDOM=5 f` has drawn once), and the environment keeps that value
    // until the special is assigned (put back, for one assigned in place).
    if (r and to == AssignTo::Exported and not a.array and not a.subscript)
      if (auto raw = mCtx.params.lookup_raw(a.name);
          raw and raw->get().handlers and not (raw->get().flags & PM_TIED)
          and not mCtx.params.in_prefix_scope(raw->get()))
        if (auto q = mCtx.params.lookup(a.name); q and q->get().is_exported() and q->get().is_set())
          mCtx.params.pin_env(q->get().name, q->get().scalar());
    if (not r) {
      zwarn(r.error());
      rc = 1;
      // zsh's zwarn, or no message: the line goes on, the status 1.
      if (r.error().kind == ErrorKind::Warning) {
        warned = true;
        if (not status or *status == 0) status = 1;
        continue;
      }
      warned = false;
      break;
    }
    // A special's setter that failed ($UID's setuid) ended the line.
    if (mCtx.aborting and not was_aborting) {
      rc = 1;
      warned = false;
      break;
    }
  }
  subst_status = status;
  return {rc, warned};
}

// An assignment's value as xtrace shows it.
static str trace_value(const Assignment& a) {
  if (not a.array) return shell_quote(a.value);
  str out = "(";
  for (const auto& e : a.elements) out += ' ' + shell_quote(e);
  return out + " )";
}

// An assignment among typeset's arguments as xtrace shows it: its name,
// expanded, is a word of its own, quoted as one.
static str trace_assign(const Assignment& a) {
  str name = a.subscript ? shell_quote(a.name + "[" + *a.subscript + "]") : a.name;
  return name + (a.append ? "+=" : "=") + trace_value(a);
}

// xtrace goes to the shell's stderr from before the command's own
// redirections, as zsh's does (or where a builtin running it traces).
static int trace_fd(const SavedFds& saved) {
  if (xtrace_fd() >= 0) return xtrace_fd();
  for (const auto& e : saved.entries)
    if (e.dst == STDERR_FILENO and e.backup >= 0) return e.backup;
  return STDERR_FILENO;
}

// PS4 goes through prompt expansion; zsh's initial value is `+%N:%i> `,
// and an unset PS4 is no prefix.
// What it runs isn't traced (zsh's printprompt4).
str Executor::trace_prompt() {
  auto ps4 = mCtx.params.lookup("PS4");
  if (not ps4 or not ps4->get().is_set()) return {};
  bool on = mCtx.opts.xtrace();
  mCtx.opts.assign(OPT_XTRACE, false);
  str prompt = expand_prompt(ps4->get().scalar());
  mCtx.opts.assign(OPT_XTRACE, on);
  return prompt;
}

void Executor::trace_text(strv text, int fd) {
  write_trace(trace_prompt() + str(text), fd);
}

// Writes one xtrace line to `fd`, after anything stdio still holds for
// stderr and what a `[[ ]]` or `(( ))` line has written so far (or a
// forked child inherited of one).
static void write_trace(str line, int fd) {
  if (not xtrace_pending().empty()) {
    line.insert(0, xtrace_pending());
    xtrace_pending().clear();
  }
  line += '\n';
  s::fflush(stderr);
  if (fd == STDERR_FILENO and xtrace_fd() >= 0) fd = xtrace_fd();
  for (s::size_t done = 0; done < line.size();) {
    auto n = ::write(fd, line.data() + done, line.size() - done);
    if (n < 0 and errno == EINTR) continue;
    if (n <= 0) break;
    done += static_cast<s::size_t>(n);
  }
}

vec<str> Executor::builtin_names() const {
  vec<str> names;
  Builtins.for_each([&](const BuiltinDef& d) { names.emplace_back(d.name); });
  // And those of the modules, autoloadable ones too (zpty, zstyle, …).
  for (auto& n : mCtx.modules.builtin_names()) names.push_back(s::move(n));
  s::sort(names.begin(), names.end());
  names.erase(s::unique(names.begin(), names.end()), names.end());
  return names;
}

bool Executor::is_builtin(strv name) const noexcept {
  return Builtins.find(name).has_value() or mCtx.modules.has_builtin(name);
}

int Executor::call_builtin(strv name,
                           vec<str>& args,
                           ExecContext& ctx) {
  if (auto def = Builtins.find(name)) return def->get().fn(args, ctx);
  bool marked = false;
  // A copy of a module's builtin, as in dispatch: it may unload its module.
  if (const BuiltinDef* def = ctx.modules.resolve_builtin(name, &marked))
    return BuiltinFn(def->fn)(args, ctx);
  return marked ? 1 : 127;
}

int Executor::call_function(const ProgRef& body,
                            vec<str>& args,
                            bool* returned,
                            const str* argzero,
                            const SavedFds* redirected) {
  // $FUNCNEST is an integer parameter in zsh: its text is evaluated
  // (`FUNCNEST=abc` is 0).
  // (A function its text calls, in a `$(…)` too, goes by the default: it
  // would read the text again, for ever.)
  static bool reading = false;
  s::int64_t limit = DEFAULT_FUNC_NEST;
  if (auto p = mCtx.params.lookup("FUNCNEST"); not reading and p and p->get().is_set()) {
    reading = true;
    if (p->get().is_integer()) {
      limit = p->get().integer();
    } else if (auto n = arith_eval(p->get().scalar(), mCtx.params, math_options(mCtx),
                                   &mCtx.modules.math_funcs())) {
      limit = *n;
    }
    reading = false;
  }
  // As zsh's zerr, this ends the command line.  It is named by the
  // function, at the caller's line: doshfunc has set scriptname, but for
  // an autoload still to be loaded (PM_UNDEFINED), where only $0 is the
  // function's under FUNCTION_ARGZERO (which names it in a script,
  // outside functions).  A build whose frames fill the stack first (Debug,
  // sanitizers), or a $FUNCNEST the stack can't hold, ends here too: zsh
  // dies of it.
  if ((limit >= 0 and mCtx.func_depth >= limit) or stack_low()) {
    opt<ScriptNameScope> named;
    opt<str> saved_arg0;
    if (not body->fresh_autoload and not body->run_after) named.emplace(mCtx, args[0]);
    else if (mCtx.opts.get(OPT_FUNCTIONARGZERO)) saved_arg0 = s::exchange(mCtx.arg0, args[0]);
    zwarnf("maximum nested function level reached; increase FUNCNEST?");
    if (saved_arg0) mCtx.arg0 = s::move(*saved_arg0);
    mCtx.aborting = mCtx.abort_line = true;
    return 1;
  }

  // Where it is from: the file it was defined or loaded from; an
  // anonymous function is from the file being read (zsh's shf->filename
  // is the scriptfilename then); a ksh-style autoload's file, run as its
  // body, from none (the stub has no filename yet).
  str file;
  if (auto f = mCtx.function_files.find(args[0]); f != mCtx.function_files.end()) file = f->second;
  else if (not body->run_after) file = mCtx.source_name.empty() ? mCtx.arg0 : mCtx.source_name;
  opt<FuncFrame> frame;
  frame.emplace(mCtx, args[0], FuncFrame::Frame::Function, s::move(file),
                body->line_base + body->eval_line);
  opt<EvalContextScope> context;
  context.emplace(mCtx, "shfunc");
  CmdStackScope no_constructs{mCtx.cmdstack};
  auto saved_positional = s::exchange(
      mCtx.positional, vec<str>(args.begin() + 1, args.end()));
  str saved_arg0 = mCtx.arg0;
  str saved_script = s::exchange(mCtx.script_name, args[0]);
  // $_ is put back once the function is done (zsh's doshfunc).
  str saved_underscore = mCtx.underscore;
  // getopts starts again in the function, as zsh's does (as the caller's
  // POSIX_BUILTINS says).
  bool own_optind = not mCtx.opts.get(OPT_POSIXBUILTINS);
  auto saved_optind  = own_optind ? s::exchange(mCtx.optind, 1) : mCtx.optind;
  auto saved_optcind = own_optind ? s::exchange(mCtx.optcind, 0) : mCtx.optcind;
  OptionState saved_opts  = mCtx.opts;
  s::uint32_t saved_disables = mCtx.pattern_disables;   // zsh's startpatternscope
  // A function defined in another sticky emulation runs in it, and passes
  // it on to those it calls; it gets all the options back after (zsh's
  // doshfunc).
  auto saved_sticky   = mCtx.sticky;
  bool restore_sticky = body->sticky and (not mCtx.sticky or *mCtx.sticky != *body->sticky);
  if (restore_sticky) {
    mCtx.sticky = body->sticky;
    mCtx.opts.apply_sticky(*body->sticky);
    mCtx.pattern_disables = 0;
  }
  mCtx.opts.unset(OPT_PRINTEXITVALUE);
  // functions -t / -T (zsh's doshfunc): XTRACE on in a traced function;
  // off in one a -T function calls, but an anonymous one, which is traced
  // as it is.
  // -W likewise for WARN_NESTED_VAR.
  s::uint8_t trace = body->trace;
  bool anon = args[0] == "(anon)";
  if (trace & (FN_TRACED | FN_TRACED_LOCAL)) {
    mCtx.opts.set(OPT_XTRACE);
  } else if (mFuncTrace & FN_TRACED_LOCAL) {
    if (anon) trace |= FN_TRACED_LOCAL;
    else      mCtx.opts.unset(OPT_XTRACE);
  }
  if (trace & FN_WARN_NESTED) {
    mCtx.opts.set(OPT_WARNNESTEDVAR);
  } else if (mFuncTrace & FN_WARN_NESTED) {
    if (anon) trace |= FN_WARN_NESTED;
    else      mCtx.opts.unset(OPT_WARNNESTEDVAR);
  }
  struct TraceScope {
    s::uint8_t& current;
    s::uint8_t  saved;
    ~TraceScope() { current = saved; }
  } trace_scope{mFuncTrace, s::exchange(mFuncTrace, trace)};
  if (mCtx.opts.get(OPT_FUNCTIONARGZERO)) mCtx.arg0 = argzero ? *argzero : args[0];
  // Outside a trap, an EXIT trap set before the call is put away for it.
  bool in_trap = mTrapDepth > 0;
  bool hid_exit_fn = not in_trap
      and mCtx.signals.traps().get(SIGEXIT).action == TrapAction::Function;
  mCtx.signals.push_trap_frame(in_trap);
  if (hid_exit_fn and not mCtx.signals.traps().trapped(SIGEXIT))
    mCtx.functions.erase("TRAPEXIT");
  int saved_noerrreturn = s::exchange(mCtx.noerrreturn, 0);
  int  saved_break_level = mCtx.break_level;   // (for LOCAL_LOOPS)
  bool saved_continuing  = mCtx.continuing;
  ++mCtx.func_depth;
  mCtx.params.push_scope();
  for (const auto& [_, hook] : mCtx.hooks.function) hook(args[0], true);
  // An autoload's first run is zsh's loadautofunc (a file in ksh style,
  // run as the body, its evalautofunc).  A zsh-style one's is read as from
  // its file: what it defines is from there (zsh's execautofn_basic sets
  // scriptfilename).
  opt<EvalContextScope> load_context;
  opt<str> saved_source;
  if (body->run_after) {
    load_context.emplace(mCtx, "evalautofunc");
  } else if (s::exchange(body->fresh_autoload, false)) {
    load_context.emplace(mCtx, "loadautofunc");
    saved_source = s::exchange(mCtx.source_name, mCtx.funcstack.back().file);
  }
  Caller caller{saved_script.empty() ? &saved_arg0 : &saved_script, redirected};
  auto* outer_caller = s::exchange(mCaller, &caller);
  int rc = exec(*body);
  load_context.reset();
  if (saved_source) mCtx.source_name = s::move(*saved_source);
  // A ksh-style autoload body, as zsh's execautofn: the file has run in
  // this frame; the function it defined runs next, in it too, unless the
  // file returned or the line is ending.  A file that didn't define it
  // leaves the function to be loaded again, status 1.
  if (body->run_after) {
    auto f = mCtx.functions.find(args[0]);
    if (f != mCtx.functions.end() and f->second != body) {
      mCtx.autoloads.erase(args[0]);
      if (not mCtx.returning and not interrupted() and not mCtx.exiting) {
        ProgRef next = f->second;
        // Its frame is from where that function was defined (zsh's
        // execautofn_basic: a frame without a filename gets its file).
        if (auto d = mCtx.function_files.find(args[0]); d != mCtx.function_files.end()
            and mCtx.funcstack.back().file.empty())
          mCtx.funcstack.back().file = d->second;
        EvalContextScope loaded{mCtx, "loadautofunc"};
        rc = exec(*next);
      }
    } else {
      if (f != mCtx.functions.end()) mCtx.functions.erase(f);
      // (zsh's zwarn says nothing once errflag is set, and ERR_EXIT has
      // left already.)  Named as by the caller (zsh's loadautofn).
      if (not mCtx.aborting and not mCtx.exit_now) {
        ScriptNameScope named{mCtx, saved_script};
        --mCtx.func_depth;
        zwarnf("%s: function not defined by file", args[0].c_str());
        ++mCtx.func_depth;
      }
      mCtx.returning = false;
      rc = mCtx.last_exit = 1;
    }
  }
  mCaller = outer_caller;
  // One of the redirections it was defined with failed: as zsh, which makes
  // them before it enters the function, it is the call that has failed.
  if (caller.failed) mThisNoErrexit = false;
  // An `exit` unwinding it: the function returns the builtin's 0, as zsh's
  // deferred exit (the logout files see it in $?).
  if (mCtx.exiting and not mCtx.exit_now) rc = 0;
  // zsh's zexit came in it (exit_at_once): the EXIT trap in force runs now,
  // in its scope, and none after it.  zshexit sees the status from before
  // the trap (dotrap puts lastval back), or the trap's `return`, after
  // which the status stays; `${x?}` there (ERRFLAG_HARD) keeps it from
  // running.
  if (mScopeExitTrap) {
    if (mCtx.loop.zexit_prelude and ::getpid() == mCtx.shell_pid) {
      mCtx.loop.zexit_prelude();
      mCtx.exiting = mCtx.exit_now = true;
    }
    int  was    = mCtx.exit_val;
    ScopeExit left = scope_exit_trap(was);
    int  st        = left.status;
    if (mExitTrapReturned and not left.exited) st = was;
    mCtx.exiting  = mCtx.exit_now = true;
    mCtx.exit_val = st;
    if (mCtx.loop.zshexit_status < 0) mCtx.loop.zshexit_status = was;
    if (left.stopped) mCtx.loop.zshexit_off = true;
  }
  bool did_return = mCtx.returning;
  if (mCtx.returning) {
    mCtx.returning = mCtx.return_line = false;
    rc = mCtx.return_val;
    mCtx.break_level = saved_break_level;
    if (mCtx.break_level == 0) mCtx.continuing = false;
    // (zsh's doshfunc: a function made to return leaves its caller
    // sensitive to ERR_EXIT and ERR_RETURN again.)
    mThisNoErrexit = false;
  }
  // (So does one a TRAPxxx's `return N` ended: see trap_return_failed.)
  if (mCtx.aborting and mCtx.trap_returning) mThisNoErrexit = false;

  // `disable -p` goes back under LOCAL_PATTERNS as the function ends it
  // (zsh's endpatternscope).
  if (mCtx.opts.get(OPT_LOCALPATTERNS)) mCtx.pattern_disables = saved_disables;

  // The options go back (zsh's doshfunc): all of them after a sticky
  // emulation or under LOCAL_OPTIONS (but PRIVILEGED and RESTRICTED),
  // else just those a function always keeps to itself.
  if (restore_sticky) {
    mCtx.opts   = saved_opts;
    mCtx.sticky = s::move(saved_sticky);
  } else if (mCtx.opts.get(OPT_LOCALOPTIONS)) {
    saved_opts.assign(OPT_PRIVILEGED, mCtx.opts.get(OPT_PRIVILEGED));
    saved_opts.assign(OPT_RESTRICTED, mCtx.opts.get(OPT_RESTRICTED));
    mCtx.opts = saved_opts;
  } else {
    for (OptIndex o : {OPT_XTRACE, OPT_PRINTEXITVALUE, OPT_LOCALOPTIONS, OPT_LOCALLOOPS,
                       OPT_WARNNESTEDVAR})
      mCtx.opts.assign(o, saved_opts.get(o));
  }

  // The traps the function saved go back (those it set under LOCAL_TRAPS,
  // and an EXIT trap from before it); outside a trap, an EXIT trap it left
  // that isn't POSIX_TRAPS's runs below (zsh's endtrapscope).
  vec<s::pair<int, TrapAction>> restored;
  // The function's own context ends before its EXIT trap runs (zsh's
  // execode for the body is done by then).
  context.reset();
  auto exit_trap = mCtx.signals.pop_trap_frame(in_trap, &restored);
  // The TRAPxxx functions follow the traps put back, as in zsh: one the
  // function hid (`trap - EXIT`) comes back, one it defined goes
  // (`TRAPEXIT() {…}` in a function is that function's EXIT trap).
  for (const auto& [sig, was] : restored) {
    const Trap& t = mCtx.signals.traps().get(sig);
    str name = str("TRAP") + SignalTable::sig_to_name(sig);
    if (t.action == TrapAction::Function and t.prog) mCtx.functions[name] = t.prog;
    else if (was == TrapAction::Function)         mCtx.functions.erase(name);
  }
  for (const auto& [_, hook] : mCtx.hooks.function) hook(args[0], false);
  // History pushed with fc -p -a goes when the function does (zsh's
  // endparamscope and saveandpophiststack).
  while (mCtx.history and mCtx.history->stack_depth() > 0
         and mCtx.history->stack_level() >= mCtx.func_depth)
    if (not hist_stack_pop(mCtx)) break;
  auto ref_errors = mCtx.params.ref_errors;
  mCtx.params.pop_scope();
  // A reference bound again as the scope ended came to refer to itself
  // (zsh's zerr from setscope): the line ends.
  if (mCtx.params.ref_errors != ref_errors) {
    mCtx.aborting = true;
    rc = mCtx.last_exit = 1;
  }
  --mCtx.func_depth;
  // An `exit` that has unwound the functions leaves at once from here, as
  // zsh's does: always blocks outside them don't run.
  if (mCtx.exiting and mCtx.func_depth <= mCtx.fork_func_depth) mCtx.exit_now = true;
  mCtx.noerrreturn = saved_noerrreturn;
  if (own_optind) {
    mCtx.optind  = saved_optind;
    mCtx.optcind = saved_optcind;
  }
  mCtx.arg0       = s::move(saved_arg0);
  mCtx.script_name = s::move(saved_script);
  mCtx.underscore  = s::move(saved_underscore);
  mCtx.positional = s::move(saved_positional);
  // LOCAL_LOOPS (the caller's: the options are back): a `break` or
  // `continue` the function left ends with it, as zsh's doshfunc.
  if (mCtx.opts.get(OPT_LOCALLOOPS)) {
    if (mCtx.continuing) zwarn("`continue' active at end of function scope");
    if (mCtx.break_level > 0) zwarn("`break' active at end of function scope");
    mCtx.break_level = saved_break_level;
    mCtx.continuing  = saved_continuing;
  }
  // The EXIT trap it left runs once the function is gone (zsh's doshfunc
  // calls endtrapscope after popping its funcstack entry and putting back
  // the caller's parameters, $0, positional parameters and script name).
  frame.reset();
  // It runs on an `exit` in the function too, which then goes on; there,
  // as in zsh, the trap sees $? 0.
  opt<int> trap_failed;
  mCtx.trap_returning = false;
  if (exit_trap
      and (exit_trap->action == TrapAction::Command
           or (exit_trap->action == TrapAction::Function and exit_trap->prog))) {
    int  saved = mCtx.last_exit;
    bool saved_noerrexit = mThisNoErrexit;   // zsh's execsave
    auto exit = s::tuple{mCtx.exiting, mCtx.exit_val, mCtx.exit_now};
    // (Not as zsh: so does one that an `exit` in a TRAPxxx function ended,
    // which zsh's errflag drops.)
    bool trap_exit = s::exchange(mTrapExit, false) and mCtx.exiting;
    if (mCtx.exiting) mCtx.last_exit = trap_exit ? 0 : mTrapExitStatus;
    mCtx.exiting = mCtx.exit_now = false;
    // A `break` in the function that leaves the caller's loop waits too.
    auto brk = s::pair{s::exchange(mCtx.break_level, 0), s::exchange(mCtx.continuing, false)};
    // Not as zsh: one whose line a TRAPEXIT's `return N` inside it ended
    // still runs, that error put aside (zsh's errflag drops it).
    bool aside = mCtx.aborting and mCtx.trap_exit_failed;
    auto error = s::tuple{mCtx.abort_line, mCtx.trap_failed, mCtx.trap_status};
    if (aside) {
      mCtx.aborting = mCtx.abort_line = false;
      mCtx.end_trap_abort();
    }
    // A failed autoload or another error in it makes the function's
    // status 1 (zsh's lastval after the trap's errflag); the caller's line
    // goes on.
    bool erred = false;
    {
      TrapErrorScope scope{mCtx};
      // A failure under ERR_EXIT ends only this trap (see end_held_trap).
      bool outer_held = s::exchange(mExitHeld, s::get<0>(exit));
      ++mTrapDepth;   // a function it calls runs no EXIT trap of its own
      if (exit_trap->action == TrapAction::Command) {
        EvalContextScope trap_context{mCtx, "trap"};
        // (A `return` in it goes on to the function's caller, not as a trap's.)
        if (run_trap_string(*exit_trap)) mCtx.return_depth = -1;
      } else {
        // One that ends with `return N` ends the caller's line, as any
        // TRAPxxx function's does (below).
        vec<str> fargs{"TRAPEXIT", "0"};
        mTrapCommandExit = false;
        bool forced  = false;
        int  trap_rc = call_trap_function(exit_trap->prog, fargs, forced);
        if (forced) trap_failed = trap_rc;
        if (mHeldTrapEnded ? false
            : mCtx.exiting ? not mTrapCommandExit : trap_failed and s::get<0>(exit)) {
          mTrapExit       = true;
          mTrapExitStatus = trap_failed ? *trap_failed : 0;
        }
      }
      --mTrapDepth;
      mExitHeld = outer_held;
      if (s::exchange(mHeldTrapEnded, false)) mCtx.exiting = mCtx.exit_now = false;
      // So does any error that stopped it (`$((1/0))`).
      erred = mCtx.lookup_failing() or (mCtx.aborting and not scope.was_aborting);
    }
    mThisNoErrexit = saved_noerrexit;
    if (brk.first > 0) s::tie(mCtx.break_level, mCtx.continuing) = brk;
    if (not mCtx.exiting) {
      if (aside) {
        s::tie(mCtx.abort_line, mCtx.trap_failed, mCtx.trap_status) = error;
        mCtx.aborting  = mCtx.trap_exit_failed = true;
        mCtx.returning = mCtx.return_line = false;
      }
      s::tie(mCtx.exiting, mCtx.exit_val, mCtx.exit_now) = exit;
      mTrapExit = mTrapExit or trap_exit;
      if (not mCtx.exiting) mCtx.last_exit = erred ? 1 : saved;
      if (erred) rc = 1;
    }
  }
  // (zsh's dotrapargs: errflag set, lastval the trap's.)
  if (trap_failed and not mCtx.exiting) {
    mCtx.aborting    = mCtx.abort_line = mCtx.trap_failed = true;
    mCtx.trap_status = rc = mCtx.last_exit = *trap_failed;
    mCtx.trap_returning = mCtx.trap_exit_failed = true;
  }
  // An `exit` in a function the EXIT trap (or zshexit) called gives the
  // final status but acts as `return` from that function, with $? 0, as
  // zsh's zexit while the shell is exiting (shell_exiting == -1).  Not a
  // hangup in a -c string's trap, run before zexit; nor real_exit's; nor
  // the zexit that came in a function, above.
  bool leaving_call = mInExitTrap ? mCtx.func_depth >= mExitTrapFuncDepth
                                  : mCtx.loop.shell_exiting and mCtx.loop.zshexit_status < 0;
  if (leaving_call and mCtx.exiting and not mRealExiting and not mHeldTrapEnded
      and not mExitEndsExitTrap and not (mCtx.signal_exit and not mCtx.loop.shell_exiting)) {
    mExitFromTrap = mCtx.exit_val;
    mCtx.exiting  = mCtx.exit_now = mTrapExit = false;
    rc = 0;
    // In a signal trap the EXIT trap brought on, after a -c string ran off
    // its end, it ends the EXIT trap once that trap is done (run_trap).
    if (mExitTrapRanOff and mSigTrapInExit) mExitInSigTrap = true;
  }
  if (returned) *returned = did_return;
  return rc;
}

static bool is_executable_file(const str& path) {
  struct stat st{};
  return stat(path.c_str(), &st) == 0 and S_ISREG(st.st_mode)
     and access(path.c_str(), X_OK) == 0;
}

vec<str> path_dirs(const ParamTable& params) {
  vec<str> dirs;
  auto p = params.lookup("PATH");
  if (not p or not p->get().is_set()) return dirs;
  str all = p->get().scalar();
  s::size_t start = 0;
  for (;;) {
    s::size_t end = all.find(':', start);
    if (end == str::npos) end = all.size();
    dirs.push_back(all.substr(start, end - start));
    if (end == all.size()) return dirs;
    start = end + 1;
  }
}

// Searches the directories `path_var` names for an executable `name`.  An
// empty or `.` directory runs `name` as it is, as zsh does; only those
// found through an absolute directory go into `hash`.  An entry of that
// name that can't be run (a directory, a file without x) makes it
// PermissionDenied rather than FileNotFound.
static Result<str> search_path(strv name, const vec<str>& dirs, HashTable<str>* hash) {
  bool denied = false;
  for (const auto& dir : dirs) {
    str candidate = (dir.empty() or dir == ".") ? str(name) : dir + "/" + str(name);
    if (is_executable_file(candidate)) {
      // (What is hashed already stays, as `hash name=path`.)
      if (hash and dir[0] == '/') hash->emplace(str(name), candidate);
      return candidate;
    }
    struct stat st{};
    if (stat(candidate.c_str(), &st) == 0) denied = true;
  }
  if (denied)
    return s::unexpected(ShellError{ErrorKind::PermissionDenied,
        "permission denied: " + str(name)});
  return s::unexpected(ShellError{ErrorKind::FileNotFound,
      "command not found: " + str(name)});
}

// PATH_DIRS: a name with a slash, not at its start nor after a leading `.`
// or `..`, is looked for along $PATH too (zsh's execute and findcmd).
static bool path_dirs_name(strv name, const OptionState& opts) {
  s::size_t slash = name.find('/');
  return slash != strv::npos and slash != 0 and opts.get(OPT_PATHDIRS)
     and name.substr(0, slash) != "." and name.substr(0, slash) != "..";
}

Result<str> Executor::find_command(strv name) {
  if (name.find('/') != strv::npos) {
    // As it is first, then along $PATH (not hashed).
    if (not path_dirs_name(name, mCtx.opts) or is_executable_file(str(name))) return str(name);
    auto found = search_path(name, path_dirs(mCtx.params), nullptr);
    if (found or found.error().kind == ErrorKind::PermissionDenied) return found;
    return s::unexpected(ShellError{ErrorKind::FileNotFound, "command not found: " + str(name)});
  }
  // Entries are used even under NO_HASH_CMDS (`hash name=path`); the
  // option only stops the search adding them.
  auto& hash = command_hash();
  if (auto it = hash.find(str(name)); it != hash.end() and is_executable_file(it->second))
    return it->second;
  bool hashing = mCtx.opts.get(OPT_HASHCMDS);
  return search_path(name, path_dirs(mCtx.params), hashing ? &hash : nullptr);
}

static vec<char*> c_strings(vec<str>& v) {
  vec<char*> out;
  out.reserve(v.size() + 1);
  for (auto& s : v) out.push_back(s.data());
  out.push_back(nullptr);
  return out;
}

// strerror() as zsh's %e prints it: lowercased unless it starts with an
// acronym.
static str errno_text(int err) {
  str text = s::strerror(err);
  if (text.size() > 1 and not s::isupper(static_cast<unsigned char>(text[1])))
    text[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(text[0])));
  return text;
}

// zsh's pathprog: the first file along `params`' $PATH named `prog` that
// is no directory (executable or not).
static opt<str> path_program(strv prog, const ParamTable& params) {
  for (const auto& dir : path_dirs(params)) {
    str candidate = dir + "/" + str(prog);
    struct stat st{};
    if (stat(candidate.c_str(), &st) == 0 and not S_ISDIR(st.st_mode)) return candidate;
  }
  return s::nullopt;
}

// Runs `path` in place of this process, as zsh's zexecve does: a file that
// is neither a binary (no NUL in its first bytes) nor a `#!` script runs
// under /bin/sh, and a `#!` line the system can't run is run by the shell:
// an interpreter without a slash is looked for along `params`' $PATH (`#!sh`),
// with the line's rest after its first blank as one argument, and one not
// found says so.  Returns only on failure, after the message, with the
// status: 126 for a file that can't be run, 127 for anything else.
static int exec_program(const str& path, vec<str> argv, vec<str>& env,
                        const str& name, const ParamTable& params) {
  auto av = c_strings(argv);
  auto ev = c_strings(env);
  execve(path.c_str(), av.data(), ev.data());
  int err = errno;
  if (err == ENOEXEC or err == ENOENT) {
    char buf[128];
    ssize_t n = -1;
    if (int fd = ::open(path.c_str(), O_RDONLY | O_NOCTTY); fd >= 0) {
      n = ::read(fd, buf, sizeof buf);
      ::close(fd);
    }
    strv head(buf, n > 0 ? static_cast<s::size_t>(n) : 0);
    if (head.starts_with("#!")) {
      auto bad = [&](strv interp) {
        zwarnf("%s: bad interpreter: %.*s: %s", path.c_str(),
               static_cast<int>(interp.size()), interp.data(), errno_text(err).c_str());
        return err == ENOEXEC ? 126 : 127;
      };
      auto nl = head.find('\n');
      if (nl == strv::npos) return bad(head.substr(2));
      // The line without the blanks at its end; the interpreter is its
      // first word, up to a space, and the rest after that space is one
      // argument.
      strv line = head.substr(2, nl - 2);
      while (not line.empty() and (line.back() == ' ' or line.back() == '\t'))
        line.remove_suffix(1);
      line.remove_prefix(s::min(line.find_first_not_of(' '), line.size()));
      s::size_t sp = line.find(' ');
      str interp(line.substr(0, sp));
      vec<str> run{interp};
      if (sp != strv::npos) run.emplace_back(line.substr(sp + 1));
      run.push_back(path);
      run.insert(run.end(), argv.begin() + 1, argv.end());
      auto run_argv = c_strings(run);
      if (err == ENOENT) {
        if (not interp.starts_with('/'))
          if (auto prog = path_program(interp, params))
            execve(prog->c_str(), run_argv.data(), ev.data());
        return bad(interp);
      }
      execve(interp.c_str(), run_argv.data(), ev.data());
    } else if (err == ENOEXEC and n >= 0 and head.find('\0') == strv::npos) {
      vec<str> sh{"sh", path};
      sh.insert(sh.end(), argv.begin() + 1, argv.end());
      auto sh_argv = c_strings(sh);
      execve("/bin/sh", sh_argv.data(), ev.data());
    }
  }
  zwarnf("%s: %s", errno_text(err).c_str(), name.c_str());
  return (err == EACCES or err == ENOEXEC) ? 126 : 127;
}

// zsh's zexecve: the program finds its own path in $_ (absolute, from the
// shell's directory `pwd` when it is relative).
static void put_underscore(vec<str>& env, const str& path, const str& pwd) {
  str value = path;
  if (not path.starts_with('/')) value = pwd + "/" + path;
  s::erase_if(env, [](const str& e) { return e.starts_with("_="); });
  env.push_back("_=" + value);
}

static bool assigns_path(const vec<Assignment>& assigns) {
  return s::any_of(assigns.begin(), assigns.end(),
                   [](const Assignment& a) { return a.name == "PATH"; });
}

// The shell itself (not a subshell) is about to become another program:
// one level fewer in $SHLVL, and before an `exec` the interactive shell's
// history is saved, as zsh's execute does.
void Executor::leave_shell(bool explicit_exec) {
  if (::getpid() != mCtx.shell_pid) return;
  if (auto p = mCtx.params.lookup("SHLVL"); p and p->get().is_set()) {
    s::int64_t lvl = s::strtoll(p->get().scalar().c_str(), nullptr, 10);
    (void)mCtx.params.set_scalar("SHLVL", s::to_string(lvl - 1));
  }
  if (explicit_exec and mCtx.loop.save_history) mCtx.loop.save_history();
  // What `limit` set for the shell's commands (zsh's execcmd: setlimits
  // when not forked).
  if (not mCtx.child_limits.empty()) apply_child_limits(mCtx);
}

int Executor::run_external(const vec<str>& args,
                           const vec<Assignment>&  assigns,
                           const vec<Redirection>& redirs,
                           ExecFlags flags,
                           const str* traced,
                           const Result<str>* lookup,
                           const ProgramName* name) {
  // The shell looks the command up (and hashes it) in its own $PATH; with
  // a PATH= in front the child searches that one instead.
  // (It is hashed even then.)
  opt<Result<str>> found = lookup ? *lookup : find_command(args[0]);
  if (not lookup and assigns_path(assigns)) found.reset();

  // Builtins write through stdio; flush so their output precedes the child's.
  s::fflush(nullptr);

  // EF_NOFORK (a forked pipeline stage or background job): the command
  // runs in this process, unless an `=(…)` file has to be removed once it
  // is done.  So does the shell's last command (EF_EXITING) with no trap
  // set and no process substitution of its own (zsh's havefiles).
  bool tmp_files = mPsubst and not mPsubst->tmp_files.empty();
  bool in_place  = external_in_place(flags) and not tmp_files;
  if (in_place) {
    // The shell itself becomes the command: its signals as a forked
    // command's (zsh's entersubsh with ESUB_FAKE).
    if (not (flags & EF_NOFORK)) enter_child(ChildKind::Other);
    exec_external_child(args, assigns, redirs, s::move(found), traced, flags, name);
  }

  pid_t pid = fork_command(flags, ChildKind::Other);
  if (pid < 0) return 1;
  if (pid == 0) exec_external_child(args, assigns, redirs, s::move(found), traced, flags, name);
  return wait_command(pid);
}

bool Executor::external_in_place(ExecFlags flags) const noexcept {
  if (flags & EF_NOFORK) return true;
  return (flags & EF_EXITING) and runs_in_place()
     and (not mPsubst or (mPsubst->tmp_files.empty() and mPsubst->open_fds.empty()));
}

// As the last stage of a pipeline, fork_child puts the child in the
// pipeline's process group (ExecContext::pipeline_pgid).
pid_t Executor::fork_command(ExecFlags flags, ChildKind kind) {
  PipeLast* last = (flags & EF_PIPELAST) ? mPipeLast : nullptr;
  pid_t pid = fork_child(0, true, kind);
  if (pid > 0 and last) last->pid = pid;
  if (pid > 0 and timing_job())
    note_job_process(pid, last ? last->text : current_job_text(), false);
  return pid;
}

int Executor::wait_command(pid_t pid) {
  if (mPipeLast and mPipeLast->pid == pid) return 0;
  // (Under TRAPS_ASYNC the shell waits on after a TRAPINT's or TRAPQUIT's
  // `return N`, and the command's status replaces N: zsh's zwaitjob ends only
  // for ERRFLAG_ERROR.)
  // (One that a trap's error ended leaves that trap's status.)
  auto waited = [&](int rc) {
    if (mCtx.aborting and not mCtx.interrupt and mCtx.opts.get(OPT_TRAPSASYNC))
      return mCtx.last_exit;
    if (mCtx.aborting and mCtx.interrupt and mCtx.trap_status) mCtx.last_exit = rc;
    return rc;
  };
  if (job_control()) {
    Pid pgid = mChildPgid > 0 ? mChildPgid : pid;
    bool timed = timing_job() and mJobTimings.back().timed;
    // A command forked inside a function has no text (execcmd's
    // `!sfcontext`): `jfsh: suspended  ` alone.
    int jid = mCtx.jobs.alloc(pgid, JOB_PGRP | (timed ? +JOB_TIMED : 0),
                              mCtx.func_depth > 0 ? str{} : current_job_text(), false,
                              held_slot());
    note_job_pwd(jid);
    Process p;
    p.pid  = pid;
    p.text = mCtx.jobs.get(jid)->get().text;   // ($jobtexts joins these)
    mCtx.jobs.add_process(jid, s::move(p));
    return waited(wait_foreground_job(mCtx, jid, true, mForkedAt));
  }
  int status = 0;
  ForegroundWait waiting{*this, mForkedAt};
  // (A trap run while waiting may reap it: its status is kept then.)
  struct Expected {
    JobTable& jobs;
    Pid       pid;
    ~Expected() { jobs.unexpect(pid); }
  } expected{mCtx.jobs, pid};
  mCtx.jobs.expect(pid);
  for (;;) {
    mCtx.signals.let_kept_through(true);
    pid_t got = mCtx.signals.wait_or_signal(pid, &status, 0);
    mCtx.signals.let_kept_through(false);
    if (got >= 0) break;
    if (errno == ECHILD)
      if (auto st = mCtx.jobs.take_remembered(pid)) {
        drop_trap_signals();
        return *st;
      }
    if (errno != EINTR) {
      zwarnf("waitpid: %s", s::strerror(errno));
      return 1;
    }
    while_waiting(0);
    // An `exit` in a trap run meanwhile leaves at once (zsh's zexit), but
    // in a function only once it unwinds (exit_pending).
    if (mCtx.exiting and mCtx.func_depth == 0) return mCtx.exit_val;
    // Hung up: as zsh, the shell goes at once, leaving the command be.
    if (mCtx.signals.pending(SIGHUP) and not mCtx.signals.traps().trapped(SIGHUP)
        and mCtx.signals.traps().get(SIGHUP).action != TrapAction::Ignore)
      return 128 + SIGHUP;
  }
  drop_trap_signals();
  // zsh's job for it, in the pipeline's slot, is deleted as printjob does
  // (a current job number left on the slot goes).
  mCtx.jobs.shuffle_marks(held_slot());
  if (WIFEXITED(status))   return waited(WEXITSTATUS(status));
  if (WIFSIGNALED(status)) return waited(128 + WTERMSIG(status));
  return waited(1);
}

// As in zsh, the child applies the redirections, then makes the
// assignments, which go into its environment (an array is not exported),
// then reports a command it can't find.  The redirections' saved fds are
// close-on-exec, and never restored.
void Executor::exec_external_child(const vec<str>&         args,
                                   vec<Assignment>         assigns,
                                   const vec<Redirection>& redirs,
                                   opt<Result<str>>        found,
                                   const str*              traced,
                                   ExecFlags               flags,
                                   const ProgramName*      name) {
  flush_xtrace_pending();
  SavedFds saved;
  TraceTo trace_to;
  saved.permanent = true;
  if (traced) trace_to.open(trace_fd(saved));
  if (not redirs.empty() and not apply_redirects(redirs, saved, flags)) _exit(1);
  // Run in place of the shell itself: one level fewer (after the
  // redirections, whose `<(…)` still sees the shell's level).
  leave_shell(false);
  if (assigns.empty()) {
    if (traced) trace_text(*traced);
  } else {
    mCtx.params.push_scope(/*prefix=*/true);
    opt<int> subst_status;
    auto assigned = apply_assigns(assigns, AssignTo::Exported, subst_status, traced);
    int rc = assigned.warned ? 0 : assigned.rc;
    // A failed autoload in them: zsh's child exits 1 without running it,
    // before any trace.
    if (mCtx.lookup_failing()) _exit(1);
    if (rc != 0) _exit(rc);
    if (traced) write_trace(*traced, STDERR_FILENO);
  }
  // What command_not_found_handler runs traces to its own stderr.
  trace_to.close();
  // Under RESTRICTED no command is named by a path (zsh's execute; nor
  // looked up in the default one: `command -p`'s lookup says so).
  if (mCtx.opts.get(OPT_RESTRICTED) and args[0].find('/') != str::npos) {
    zwarn(args[0] + ": restricted");
    _exit(1);
  }
  ProgramName named = program_name(name);
  if (not found) found = find_command(args[0]);
  if (not *found) {
    // Its status is the command's (zsh's _realexit: no EXIT trap).
    if (auto rc = run_not_found_handler(args, found->error(), &named)) {
      s::fflush(nullptr);
      _exit(*rc & 0xff);
    }
    zwarn(found->error());
    ErrorKind kind = found->error().kind;
    _exit(kind == ErrorKind::PermissionDenied ? 126 : kind == ErrorKind::ExecError ? 1 : 127);
  }
  vec<str> env = mCtx.params.make_envp();
  put_underscore(env, **found, mCtx.params.pwd());
  if (not named.renames()) _exit(exec_program(**found, args, env, args[0], mCtx.params));
  drop_argv0(env, mCtx.opts);
  vec<str> argv = args;
  argv[0] = named.argv0(args[0]);
  _exit(exec_program(**found, s::move(argv), env, args[0], mCtx.params));
}

// What names the program: exec -a's value, else an exported $ARGV0 (zsh's
// execute; not under RESTRICTED), else `name`'s dash.
ProgramName Executor::program_name(const ProgramName* name) const {
  ProgramName named = name ? *name : ProgramName{};
  if (named.value or mCtx.opts.get(OPT_RESTRICTED)) return named;
  if (auto p = mCtx.params.lookup("ARGV0"); p and p->get().is_set() and p->get().is_exported())
    named.value = p->get().scalar();
  return named;
}

// $ARGV0 named the program and isn't passed on to it (zsh's execute).
void Executor::drop_argv0(vec<str>& env, const OptionState& opts) {
  if (opts.get(OPT_RESTRICTED)) return;
  s::erase_if(env, [](const str& e) { return e.starts_with("ARGV0="); });
}

opt<int> Executor::run_not_found_handler(const vec<str>& args, const ShellError& error,
                                         const ProgramName* name) {
  if (error.kind != ErrorKind::FileNotFound
      or (args[0].find('/') != str::npos and not path_dirs_name(args[0], mCtx.opts))
      or mCtx.disabled_functions.contains("command_not_found_handler"))
    return s::nullopt;
  ProgRef handler = trap_function("command_not_found_handler");
  if (not handler) return s::nullopt;
  vec<str> argv{"command_not_found_handler"};
  argv.insert(argv.end(), args.begin(), args.end());
  if (name) argv[1] = name->argv0(args[0]);
  int rc = call_function(handler, argv, nullptr, &args[0]);
  return mCtx.exiting ? mCtx.exit_val : rc;
}

// ---- exec, source, autoload, the command hash --------------------------------

int Executor::exec_replace(const vec<str>& args, vec<Assignment> assigns,
                           const ProgramName& name, bool clear_env, const str* traced,
                           int trace_to, const ShellError* missing) {
  bool scoped = not assigns.empty();
  // An assignment that fails stops the `exec`: a shell that isn't
  // interactive leaves (zsh's zexit after the error).
  auto fail = [&](int rc) {
    if (scoped) mCtx.params.pop_scope();
    if (not mCtx.opts.interactive()) {
      mCtx.exiting  = true;
      mCtx.exit_now = true;
      mCtx.exit_val = rc;
    }
    return rc;
  };
  // A command that can't be run: the shell, interactive or not, leaves with
  // its status, without the EXIT trap or zshexit (zsh's execute() after
  // it has saved the history: _exit).
  auto cannot_run = [&](int rc) {
    if (scoped) mCtx.params.pop_scope();
    real_exit(rc);
    return rc;
  };
  if (scoped) {
    mCtx.params.push_scope(/*prefix=*/true);
    TraceTo traced_to;
    if (traced) traced_to.open(trace_to);
    opt<int> subst_status;
    auto assigned = apply_assigns(assigns, AssignTo::Exported, subst_status, traced);
    int rc = assigned.warned ? 0 : assigned.rc;
    if (rc != 0) return fail(rc);
    if (traced) write_trace(*traced, trace_to);
  } else if (traced) {
    trace_text(*traced, trace_to);
  }
  ProgramName named = program_name(&name);
  Result<str> path = missing ? s::unexpected(*missing) : find_command(args[0]);
  if (not path) {
    // command_not_found_handler runs in the shell, which then exits with
    // its status, without the EXIT trap (zsh's execute(), _realexit).
    if (auto rc = run_not_found_handler(args, path.error(), &named)) {
      s::fflush(nullptr);
      ::_exit(*rc & 0xff);
    }
    leave_shell(true);
    zwarn(path.error());
    return cannot_run(path.error().kind == ErrorKind::PermissionDenied ? 126 : 127);
  }
  leave_shell(true);
  // `exec -c`: an empty environment, without even the assignments.
  vec<str> env = clear_env ? vec<str>{} : mCtx.params.make_envp();
  if (not clear_env) put_underscore(env, *path, mCtx.params.pwd());
  drop_argv0(env, mCtx.opts);
  vec<str> argv_s = args;
  argv_s[0] = named.argv0(args[0]);
  s::fflush(nullptr);
  // The new program starts with the shell's caught signals at their
  // defaults (ignored ones stay ignored); put back if exec fails.
  vec<s::pair<int, struct sigaction>> changed;
  for (int sig = 1; sig < NSIG; ++sig) {
    struct sigaction old{};
    if (::sigaction(sig, nullptr, &old) != 0) continue;
    if (old.sa_handler == SIG_IGN or old.sa_handler == SIG_DFL) continue;
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    if (::sigaction(sig, &dfl, nullptr) == 0) changed.emplace_back(sig, old);
  }
  int rc = exec_program(*path, s::move(argv_s), env, args[0], mCtx.params);
  for (auto& [sig, old] : changed) ::sigaction(sig, &old, nullptr);
  return cannot_run(rc);
}


int Executor::source_file(const str& path, const vec<str>& args, const str& name,
                          bool startup) {
  // What zcompile made of it, when that is as new (zsh's try_source_file).
  ProgRef compiled = try_source_file(path);
  opt<str> text;
  // zsh's source() reads the file from an fd it keeps open meanwhile (the
  // one it read, so a fifo is opened once).
  struct Input {
    ~Input() { close_shell_input(fd); }
    int fd = -1;
  } input;
  if (not compiled) {
    if (auto f = read_file_keep(path)) {
      text     = s::move(f->text);
      input.fd = keep_shell_input(f->fd);
    }
    // A directory reads as nothing, as zsh's source() finds it.
    if (not text and errno == EISDIR) text = str{};
    // One that can't be opened is zsh's SOURCE_NOT_FOUND: a startup file
    // is skipped, `.` says why (errno is left for it).
    if (not text) return startup ? 0 : SOURCE_NOT_FOUND;
  }
  EvalContextScope context{mCtx, compiled ? "filecode" : "file"};
  CmdStackScope no_constructs{mCtx.cmdstack};
  vec<str> saved_positional;
  bool     set_args = not args.empty();
  if (set_args) saved_positional = s::exchange(mCtx.positional, args);
  FuncFrame frame{mCtx, name, FuncFrame::Frame::Source, name, 0};
  // `.` names $0 after the file under FUNCTION_ARGZERO and puts it back
  // after (zsh's bin_dot); otherwise, and for a startup file, $0 is left
  // alone, also when the file assigns it.
  opt<str> saved_arg0;
  if (not startup and mCtx.opts.get(OPT_FUNCTIONARGZERO))
    saved_arg0 = s::exchange(mCtx.arg0, name);
  str saved_source = s::exchange(mCtx.source_name, path);
  str saved_script = s::exchange(mCtx.script_name, path);
  // The file is not inside the caller's loops, as zsh's source sets
  // `loops` to 0: a `break` in it is an error.
  int saved_loops = s::exchange(mCtx.loop_depth, 0);
  s::uint32_t saved_lineno = mCtx.lineno;
  // Commands come from the file, not standard input (zsh's source()).
  bool saved_shinstdin = mCtx.opts.get(OPT_SHINSTDIN);
  mCtx.opts.assign(OPT_SHINSTDIN, false);
  mCtx.interrupt = false;
  mParseFailed   = false;
  mCtx.lineno    = 1;
  if (mCtx.opts.get(OPT_SOURCETRACE)) trace_text("<sourcetrace>");
  ++mCtx.source_depth;
  // A trap's `return` in the words of `.` (`. file $(kill -USR1 $$)`):
  // nothing in the file runs, as zsh's retflag, and the status is $? as it
  // stands.
  bool returned_before = mCtx.returning;
  int rc = mCtx.last_exit;
  // (A `return` in the file isn't a running trap's: zsh's source() puts
  // trap_state back.)
  int  return_depth  = mCtx.return_depth;
  bool return_forced = mCtx.return_forced;
  if (not returned_before) {
    // A file read with no command around it (a startup file) is still not
    // the shell's top level: an error ends the file, not the shell.
    opt<StringDepth> outer;
    if (mStringDepth == 0) outer.emplace(*this);
    // A compiled file runs as a whole, as zsh's execode of it.
    rc = compiled ? exec_parsed(*compiled) : exec_string(*text, /*by_line=*/true);
  }
  // (An `exit` that leaves at once does so from in here, as zsh's: the EXIT
  // trap still counts the file.)
  if (not (mCtx.exiting and mCtx.exit_now)) --mCtx.source_depth;
  mCtx.trap_returning = false;   // (retflag, below)
  trap_exit_ends(126);           // (nor is errflag left set)
  mCtx.opts.assign(OPT_SHINSTDIN, saved_shinstdin);
  // A parse error in the file gives `.` 126, as in zsh's bin_dot; a
  // startup file leaves the status as the error left it.
  if (s::exchange(mParseFailed, false))
    rc = mCtx.last_exit = startup ? mStatusBeforeParseError : 126;
  mCtx.loop_depth = saved_loops;
  // (Not after an `exit` that leaves at once: the EXIT trap sees its line.)
  if (not (mCtx.exiting and mCtx.exit_now)) mCtx.lineno = saved_lineno;
  // `return` in the file ends the file.  zsh's source() clears retflag, so
  // one from a trap in the words of `.` ends with it too: the caller goes on.
  if (mCtx.returning) {
    mCtx.returning = false;
    if (not returned_before) rc = mCtx.return_val;
  }
  mCtx.return_depth  = return_depth;
  mCtx.return_forced = return_forced;
  // (zsh's source() clears only retflag: the loops around `.` end.)
  if (returned_before) end_loops(saved_loops);
  if (not mCtx.exiting) mReturnAfterCommand = false;
  // An error ends the file but not the caller, which sees status 126, as
  // in zsh (ERR_EXIT acted in the file already, where it could).  An
  // interrupt goes on unwinding, and so does `${x?}` (zsh's ERRFLAG_HARD,
  // which source() leaves set): the command line around `.` ends.
  if (mCtx.aborting and not mCtx.interrupt) {
    if (mCtx.hard_error) {
      mCtx.hard_only = true;
    } else {
      mCtx.aborting = mCtx.abort_line = false;
      mCtx.end_trap_abort();
    }
    rc = startup ? mCtx.last_exit : (mCtx.last_exit = 126);
  }
  mCtx.source_name = s::move(saved_source);
  mCtx.script_name = s::move(saved_script);
  if (saved_arg0) mCtx.arg0 = s::move(*saved_arg0);
  if (set_args) mCtx.positional = s::move(saved_positional);
  return code_ended(rc);
}

Result<ProgRef> Executor::parse_file(strv text, bool aliases) {
  StringInputSource in{str(text)};
  Lexer lex{in};
  lex.set_options(&mCtx.opts);
  lex.push_state(LEX_SKIPCOMMENTS);
  Parser parser{lex};
  if (aliases and mCtx.opts.get(OPT_ALIASES)) parser.set_aliases(&mCtx.aliases);
  return parser.parse();
}

opt<FpathFunction> Executor::find_fpath_function(const str& name, bool aliases, bool& failed,
                                                  FpathSearch where, bool test_only) {
  failed = false;
  vec<str> dirs;
  if (auto p = mCtx.params.lookup("fpath"); p and p->get().is_set()) {
    dirs = p->get().array();
  } else if (auto q = mCtx.params.lookup("FPATH"); q and q->get().is_set()) {
    str all = q->get().scalar();
    s::size_t start = 0;
    while (start <= all.size()) {
      s::size_t end = all.find(':', start);
      if (end == str::npos) end = all.size();
      dirs.push_back(all.substr(start, end - start));
      start = end + 1;
    }
  }
  // Each place to look: the file, and the directory whose .zwc digest
  // may have it (none when the file isn't `dir/name`).
  struct Candidate {
    str  path;
    str  dir;
    bool dumps;
  };
  vec<Candidate> candidates;
  // `autoload /dir/name` (or `autoload -X /dir`, -r) named its directory:
  // the file is looked for only there, unless it was marked -d (zsh's
  // loadautofn: an absolute PM_LOADDIR, then $fpath with PM_CUR_FPATH).
  // A relative one is no such directory.
  bool named = false;
  if (where != FpathSearch::Fpath)
    if (auto f = mCtx.function_files.find(name); f != mCtx.function_files.end()) {
      const str& file = f->second;
      if (file.starts_with('/') and file.size() > name.size() + 1
          and file.ends_with("/" + name)) {
        str dir = file.substr(0, file.size() - name.size() - 1);
        // `/name` is in `/` (zsh's add_autoload_function), not in "".
        if (dir.empty()) dir = "/";
        candidates.push_back({file, s::move(dir), true});
        named = true;
      }
    }
  bool cur_fpath = false;
  if (auto m = mCtx.autoloads.find(name); m != mCtx.autoloads.end())
    cur_fpath = m->second.flags.find('c') != str::npos;
  if (where == FpathSearch::Fpath or (where == FpathSearch::Autoload and (not named or cur_fpath)))
    for (const auto& dir : dirs)
      candidates.push_back({(dir.empty() ? str(".") : dir) + "/" + name, dir, true});
  for (const auto& [path, dir, dumps] : candidates) {
    // A compiled file first, when it is at least as new as the source
    // (zsh's try_dump_file); zsh's own and broken ones are passed over.
    if (dumps)
      if (auto z = try_dump_file(dir, name, path))
        return FpathFunction{s::move(z->prog), path, z->ksh};
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 or not S_ISREG(st.st_mode)) continue;
    // (Only whether there is one: zsh's getfpfunc with test_only.)
    if (test_only) {
      if (::access(path.c_str(), R_OK) != 0) continue;
      return FpathFunction{nullptr, path, 1};
    }
    auto text = read_file(path);
    if (not text) continue;
    auto prog = parse_file(*text, aliases);
    if (not prog) {
      // Named by the function, at the file's line, as inside the call
      // (zsh's getfpfunc parses with scriptname set to it).
      ScriptNameScope script_name{mCtx, name};
      ++mCtx.func_depth;
      report_parse_error(prog.error());
      --mCtx.func_depth;
      failed = true;
      return s::nullopt;
    }
    return FpathFunction{s::move(*prog), path, 1};
  }
  return s::nullopt;
}

// Whether program `prog` is just `name() { … }` (zsh's stripkshdef finds
// that): a named definition of the one name, then the end.
static bool is_definition_file(const CompiledProgram& prog, const str& name) {
  const auto& code = prog.prog;
  if (code.size() <= 5 or wc_code(code[3]) != WC_FUNCDEF
      or (wc_cmd_type(code[3]) & ~WC_FUNCDEF_TRACED) != WC_FUNCDEF_NAMED
      or wc_code(code[4]) != WC_WORDS
      or wc_code(code[5]) != WC_STRING)
    return false;
  s::size_t after = 4 + wc_cmd_skip(code[3]);
  return after + 1 == code.size() and wc_code(code[after]) == WC_END and wc_data(code[4]) == 1
     and prog.strs[wc_data(code[5])] == name;
}

str absolute_function_file(const str& path) {
  s::size_t slash = path.rfind('/');
  if (path.starts_with('/') or slash == str::npos) return path;
  char buf[PATH_MAX];
  str dir = path.substr(0, slash);
  if (not ::realpath(dir.c_str(), buf)) return path;
  str real = buf;
  return (real == "/" ? str{} : real) + path.substr(slash);
}

bool Executor::load_autoload(const str& name) {
  // After a failed `autoload +X` nothing is loaded, and nothing said
  // (see AutoloadMark): a call runs nothing.
  if (auto m = mCtx.autoloads.find(name); m != mCtx.autoloads.end() and m->second.failed)
    return false;
  // The flags autoload gave it (zsh's loadautofn): -U parses without
  // aliases, -k and -z pick ksh or zsh style over KSH_AUTOLOAD.
  str flags;
  sptr<const StickyEmulation> stub_sticky;
  if (auto f = mCtx.autoloads.find(name); f != mCtx.autoloads.end()) {
    flags       = f->second.flags;
    stub_sticky = f->second.sticky;
  }
  auto has = [&](char c) { return flags.find(c) != str::npos; };
  // The file is read, and KSH_AUTOLOAD looked at, with the options the
  // call will have: under the sticky emulation the function was marked
  // in, if that is another (zsh's loadautofn runs inside the call).
  opt<OptionState> outer_opts;
  if (stub_sticky and (not mCtx.sticky or *mCtx.sticky != *stub_sticky)) {
    outer_opts = mCtx.opts;
    mCtx.opts.apply_sticky(*stub_sticky);
  }
  bool failed = false;
  auto found = find_fpath_function(name, not has('U'), failed);
  bool ksh_autoload = mCtx.opts.get(OPT_KSH_AUTOLOAD);
  if (outer_opts) mCtx.opts = s::move(*outer_opts);
  if (failed) return false;
  if (not found) {
    zwarnf("%s: function definition file not found", name.c_str());
    return false;
  }
  ProgRef prog = s::move(found->prog);
  // A file that is just `name() { … }` defines the function when run, as
  // does any file in ksh style; any other file is the function's body.
  // The style zcompile -k / -z recorded comes before autoload's.
  bool ksh_style = found->ksh == 1 ? has('k') or (ksh_autoload and not has('z'))
                                   : found->ksh == 2;
  if (not ksh_style and is_definition_file(*prog, name)) {
    ksh_style = true;
    // As zsh's stripkshdef keeps only the body, a `function -T` there
    // traces nothing.
    prog->prog[3] &= ~make_wc(0, WC_FUNCDEF_TRACED);
  }
  // Ksh style: the file is the body, run in the call's frame, which then
  // runs what it defined (call_function); the autoload stays until it
  // has (zsh's execautofn).
  // It keeps the sticky emulation it was marked in.
  prog->sticky = stub_sticky;
  prog->keeps_patterns = true;
  prog->fresh_autoload = true;
  prog->trace = static_cast<s::uint8_t>((has('t') ? FN_TRACED : 0)
                                        | (has('T') ? FN_TRACED_LOCAL : 0));
  mCtx.functions[name] = prog;
  if (ksh_style) {
    prog->run_after = true;
  } else {
    mCtx.autoloads.erase(name);
    mCtx.function_files[name] = absolute_function_file(found->path);
  }
  return true;
}

ProgRef Executor::definition_body(const CompiledProgram& prog, const str& name) const {
  if (not is_definition_file(prog, name)) return nullptr;
  const auto& code = prog.prog;
  s::size_t after = 4 + wc_cmd_skip(code[3]);
  // (The words are WC_WORDS and the one name: the body starts after them.)
  ProgRef body = extract_body(prog, 6, after);
  body->line_base = prog.line_map.size() > 3 ? prog.line_map[3] : 0;
  body->redir_body = (wc_cmd_type(code[3]) & WC_FUNCDEF_REDIRS) != 0;
  return body;
}

// Under FUNCTION_ARGZERO zsh's doshfunc names $0 after the function before
// it loads it, so a load error in a script (named by $0) names it too.
bool Executor::load_autoload_as_call(const str& name) {
  opt<str> saved;
  if (mCtx.opts.get(OPT_FUNCTIONARGZERO)) saved = s::exchange(mCtx.arg0, name);
  bool ok = load_autoload(name);
  if (saved) mCtx.arg0 = s::move(*saved);
  return ok;
}

ProgRef Executor::trap_function(const str& name) {
  auto fn = mCtx.functions.find(name);
  if (fn == mCtx.functions.end() and mCtx.autoloads.contains(name) and load_autoload_as_call(name))
    fn = mCtx.functions.find(name);
  return fn == mCtx.functions.end() ? nullptr : fn->second;
}

// Dropped on any assignment to $PATH (path_generation), or when its text
// changed some other way.
HashTable<str>& Executor::command_hash() {
  auto p = mCtx.params.lookup("PATH");
  const str* text = p and p->get().is_set() ? s::get_if<str>(&p->get().value) : nullptr;
  strv path_var = text ? strv(*text) : strv{};
  s::uint64_t gen = mCtx.params.path_generation();
  if (gen != mHashedGen or path_var != mHashedPath) {
    mCmdHash.clear();
    mHashFull   = false;
    mHashedPath = path_var;
    mHashedGen  = gen;
  }
  return mCmdHash;
}

void Executor::fill_command_hash() {
  auto& hash = command_hash();
  // The first directory in $PATH with a name wins, as for a search.
  for (const auto& dir : path_dirs(mCtx.params)) {
    if (dir.empty() or dir[0] != '/') continue;   // relative ones aren't hashed
    DIR* d = ::opendir(dir.c_str());
    if (not d) continue;
    while (auto* e = ::readdir(d)) {
      str entry = e->d_name;
      if (entry == "." or entry == ".." or hash.contains(entry)) continue;
      str full = dir + "/" + entry;
      if (mCtx.opts.get(OPT_HASHEXECUTABLESONLY) and not is_executable_file(full)) continue;
      hash.emplace(s::move(entry), s::move(full));
    }
    ::closedir(d);
  }
  mHashFull = true;
}

// ---- Job control and signals -----------------------------------------------

void Executor::enter_child(ChildKind kind, bool again, bool fake) {
  bool keep_jc = s::exchange(mKeepJobControl, false);
  sigset_t keep = mCtx.signals.child_reset(kind, mCtx.opts.get(OPT_POSIXTRAPS), keep_jc);
  // The terminal child_reset closed is the line editor's too: no longer
  // the shell's own, so `{fd}>…` may take its number and use it
  // (_call_program in a $(…) of a completion function).
  if (mCtx.zle and mCtx.zle->tty_out >= 0 and ::fcntl(mCtx.zle->tty_out, F_GETFD) < 0)
    mCtx.zle->tty_out = -1;
  if (not again) ++mCtx.zsh_subshell;
  if (not again and not fake) {   // the parent's
    LateHelpers.clear();
    ChildFds.commit();
  }
  EndsAsChild = true;
  mCtx.fork_func_depth = mCtx.func_depth;
  // What `limit` set for the shell's commands (zsh's setlimits).
  if (not mCtx.child_limits.empty()) apply_child_limits(mCtx);
  // The parent's jobs' times aren't the child's; its own commands run at
  // the next pipeline depth.
  mJobTimings.clear();
  // A subshell starts a job table of its own (zsh's clearjobtab), keeping
  // the parent's jobs for `jobs` under MONITOR without POSIX_JOBS; and
  // MONITOR is off in it, but in a `( … )` that POSIX_JOBS gives job
  // control of its own (zsh's entersubsh).
  if (kind == ChildKind::Other) {
    mCtx.jobs.clear();
  } else {
    if (mCtx.opts.get(OPT_POSIXJOBS)) {
      mCtx.parent_jobs.clear();
      mCtx.jobs_copied = false;
    } else if (mCtx.opts.monitor()) {
      mCtx.jobs_copied = true;
      mCtx.parent_jobs = mCtx.jobs;
      mCtx.parent_jobs.on_remove   = nullptr;
      mCtx.parent_jobs.on_sub_done = nullptr;
      mCtx.parent_jobs.as_superjobs();
    }
    mCtx.jobs.enter_subshell(mCtx.params.pwd(), fake);
  }
  if (not keep_jc) mCtx.opts.assign(OPT_MONITOR, false);
  mExitTrapRan = false;
  mExitHeld    = mHeldTrapEnded = false;
  mTrapExit    = false;
  mTrapExitStatus = 0;
  mCtx.exit_val = 0;   // (zsh's entersubsh)
  // A `[[ ]]` the child runs (in a command substitution of the parent's)
  // traces a line of its own, after what it inherited of the parent's.
  mCondTrace = false;
  // The parent's running traps are not the child's: a trap it sets runs.
  if (kind != ChildKind::Stage) mInTrap = {};
  mQueued  = {};
  mBacklog = {};
  // A CHLD trap's hold on the other traps (background_changed) goes with
  // the child, as zsh's trap queueing does, until its first wait for a
  // command ends (end_foreground_wait; zsh's zwaitjob unqueues them): its
  // own traps then run, and as they come after it.
  mHoldTraps    = mHoldTraps > 0 ? 1 : 0;
  mHoldReleased = false;
  mFgWaits      = 0;
  mDue          = nullptr;   // (the parent's to run)
  mChildOwed = 0;
  mExitFromTrap  = -1;
  mTryEndedChild = false;
  // fork_child's block ends; only what child_reset keeps stays blocked.
  ::sigprocmask(SIG_SETMASK, &keep, nullptr);
}

namespace {

// While the shell's EXIT trap and its zshexit hooks run: an `exit` in a
// condition runs them there in zsh, so ERR_EXIT, ERR_RETURN and the ZERR
// trap stay off.
struct ExemptScope {
  explicit ExemptScope(ExecContext& c) noexcept: ctx(c), on(c.exit_exempt) {
    if (on) ++ctx.noerrexit, ++ctx.noerrreturn;
  }
  ~ExemptScope() {
    if (on) --ctx.noerrexit, --ctx.noerrreturn;
  }

  ExecContext& ctx;
  bool on;
};

} // namespace

int Executor::run_zshexit(int rc, int status) {
  mExitFromTrap  = -1;
  mTrapExitStatus = 0;
  mCtx.exit_val  = rc;
  mCtx.last_exit = status;
  mCtx.loop.zshexit_status = -1;
  // (Nothing of how the shell came to leave: zexit clears errflag.)
  mCtx.exiting = mCtx.exit_now = false;
  if (not mCtx.aborting) mCtx.hard_error = mCtx.hard_only = false;
  ExemptScope exempt{mCtx};
  run_hook(*this, "zshexit");
  return mCtx.exiting ? mCtx.exit_val : mExitFromTrap >= 0 ? mExitFromTrap : rc;
}

void Executor::forget_exit_trap() noexcept {
  if (not mCtx.exiting and not mCtx.signal_exit) mExitTrapRan = true;
}

void Executor::exit_child(int rc) {
  // While the shell that forked it is leaving, its last status isn't the
  // one it leaves with, but its EXIT trap sees it.
  bool quiet = leaving() and not mCtx.exiting and mExitFromTrap < 0;
  if (mCtx.exiting)        rc = mCtx.exit_val;
  else if (mCtx.returning) rc = mCtx.return_val;
  else if (mCtx.aborting)  rc = mCtx.last_exit;
  // An EXIT trap the child set runs as it ends, unless an error ended it
  // (`$((1/0))`, `${x?}`): zsh's errflag is still set, and dotrapargs runs
  // no trap then.
  // (An error an `always` block ended the child with is cleared, as zsh
  // runs that last command in exec mode.)
  // (Nor does a function's TRAPEXIT that did `return N`: see exec_parsed.)
  if ((mCtx.aborting and not mCtx.exiting and not mTryEndedChild and not mCtx.trap_exit_failed)
      or mCtx.hard_error)
    mExitTrapRan = true;
  // An `exit` in a function that the parent's EXIT trap ran here gives the
  // status, as zsh's exit_pending, unless another ended the child.
  if (mExitFromTrap >= 0 and not mCtx.exiting) rc = mExitFromTrap;
  // An `exit` (or a hangup) is zsh's zexit here too: after the EXIT trap,
  // zshexit runs, seeing the status from before the trap, and an `exit`
  // in it only sets the status (shell_exiting).  Not after `${x?}` (zsh's
  // _exit), nor by realexit or when the child just ran off its end.
  bool zexit = (mCtx.exiting or mCtx.signal_exit) and not mCtx.hard_error
               and not mCtx.loop.real_exit and not mCtx.loop.shell_exiting;
  int status = rc;
  if (zexit) mCtx.loop.shell_exiting = true;
  rc = run_exit_trap(rc, false, true);
  // As finish(): `${x?}` in the trap keeps zshexit from running; another
  // error there doesn't, and zshexit sees $? 1.
  if (zexit and not mCtx.loop.zshexit_off and not mCtx.hard_error) {
    if (mExitTrapErred) status = 1;
    mCtx.exiting  = false;
    mCtx.aborting = false;
    mCtx.end_trap_abort();
    if (mCtx.loop.zshexit_status >= 0) status = mCtx.loop.zshexit_status;
    rc = run_zshexit(rc, status);
  } else if (quiet and not mCtx.exiting and mExitFromTrap < 0 and not mCtx.hard_error) {
    rc = 0;
  }
  s::fflush(nullptr);
  ChildFds.permanent = true;
  ChildFds.restore();
  wait_helpers();
  _exit(rc);
}

pid_t Executor::fork_child(Pid pgid, bool foreground, ChildKind kind) {
  bool jc = job_control();
  s::fflush(nullptr);
  // Signals stay blocked until the child has its own dispositions: one sent
  // to it right away (`cmd & kill %1`) must not meet the shell's handlers
  // or ignored signals, and is delivered once the child unblocks.
  sigset_t all, old;
  sigfillset(&all);
  ::sigprocmask(SIG_BLOCK, &all, &old);
  mForkedAt = mPsubst and mPsubst->from ? *mPsubst->from : mCtx.signals.next_arrival();
  pid_t pid = ::fork();
  if (pid < 0) {
    int err = errno;
    ::sigprocmask(SIG_SETMASK, &old, nullptr);
    zwarnf("fork failed: %s", s::strerror(err));
    return -1;
  }
  // In the last stage of a pipeline that the shell runs itself, a
  // foreground job joins the pipeline's group, which has the terminal.
  if (jc and pgid == 0 and foreground) pgid = mCtx.pipeline_pgid;
  if (pid == 0) {
    if (jc) {
      // Both sides set the group, so neither can run ahead of the other.
      // A group whose processes are all gone can't be joined: then the
      // child starts one of its own.
      if (::setpgid(0, pgid) != 0) ::setpgid(0, 0);
      if (foreground) mCtx.signals.give_terminal(::getpgrp());
    }
    enter_child(kind);   // which unblocks every signal
    mCtx.pipeline_pgid = 0;
    mCtx.pipeline_jid  = 0;
    return 0;
  }
  mChildPgid = 0;
  if (jc) {
    if (::setpgid(pid, pgid ? pgid : pid) != 0 and pgid) ::setpgid(pid, pid);
    mChildPgid = ::getpgid(pid);
    if (mChildPgid <= 0) mChildPgid = pgid ? pgid : pid;
  }
  ::sigprocmask(SIG_SETMASK, &old, nullptr);
  return pid;
}

str Executor::current_job_text() const {
  if (not mPipeProg or mPipePc >= mPipeProg->prog.size()) return {};
  return pipeline_text(*mPipeProg, mPipePc);
}

namespace {

// Whether PROMPT_SUBST's text leaves a `…` or a $( open, which zsh's
// parsestr fails on: there a backslash quotes neither a backquote nor a $.
bool unclosed_subst(strv text) {
  bool in_bq = false;
  for (s::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '`') in_bq = not in_bq;
    else if (not in_bq and text[i] == '$' and i + 1 < text.size() and text[i + 1] == '(') {
      s::size_t e = find_close(text, i + 1);
      if (e == strv::npos) return true;
      i = e;
    }
  }
  return in_bq;
}

}  // namespace

PromptHooks Executor::prompt_hooks() {
  PromptHooks h;
  h.subst = [this](strv text) -> str {
    // zsh's promptexpand: a text that doesn't parse isn't substituted
    // (its backquotes lose their backslashes).
    ValueText value;
    note_aliases_in(text);
    if (unclosed_subst(text)) {
      zwarn("parse error");
      str out;
      for (s::size_t i = 0; i < text.size(); ++i)
        if (not (text[i] == '\\' and i + 1 < text.size() and text[i + 1] == '`')) out += text[i];
      return out;
    }
    // ($? is the command's again after it: zsh's promptexpand keeps
    // lastval.)
    int last = mCtx.last_exit;
    Expander x(*this, mCtx);
    auto r = x.heredoc(text);
    mCtx.last_exit = last;
    return r ? *r : str(text);
  };
  h.job_count   = [this] {
    int n = 0;
    mCtx.jobs.for_each([&](const Job&) { ++n; });
    return n;
  };
  h.script_name = [this] { return mCtx.script_name.empty() ? mCtx.arg0 : mCtx.script_name; };
  // %x: in a function or an eval, the file it is from (zsh's
  // funcstack->filename), else the file being read.
  h.file_name   = [this] {
    if (not mCtx.funcstack.empty() and mCtx.funcstack.back().kind != ExecContext::Frame::Source)
      return mCtx.funcstack.back().file;
    return mCtx.source_name.empty() ? mCtx.arg0 : mCtx.source_name;
  };
  // %I: there, $LINENO counted from the line the code starts on.
  h.file_line   = [this] {
    s::uint32_t line = mCtx.lineno;
    if (not mCtx.funcstack.empty() and mCtx.funcstack.back().kind != ExecContext::Frame::Source)
      line += mCtx.funcstack.back().fline;
    return s::to_string(line);
  };
  // zsh's %e: the depth of $funcstack (functions, sourced files, evals).
  h.eval_depth  = [this] { return static_cast<int>(mCtx.funcstack.size()); };
  h.cmd_stack   = [this] { return strv(mCtx.cmdstack); };
  // zsh's set_colour_attribute: the standard sequence while the codes are
  // zsh's own; otherwise (and for the default or a 24-bit colour) the
  // colour buffer is allocated, which reads $zle_highlight's *_code:
  // entries again, and the colour is written with them.
  h.colour_code = [this](int colour, bool fg) -> str {
    if (not mCtx.zle) return {};
    ColourCodes& codes = mCtx.zle->colour_codes;
    if (colour >= 0 and not codes.custom(fg)) return {};
    auto p = mCtx.params.lookup("zle_highlight");
    if (p and p->get().is_set() and p->get().is_array()) codes.update(p->get().array());
    if (colour == -2 or not codes.custom(fg)) return {};
    return colour_code(codes, colour, fg);
  };
  return h;
}

str Executor::expand_prompt(strv prompt) {
  PromptRenderer r(mCtx.params, mCtx.opts);
  r.set_hooks(prompt_hooks());
  return r.render(prompt);
}

void Executor::update_window_size() {
  struct winsize ws{};
  int fd = mCtx.signals.tty_fd() >= 0 ? mCtx.signals.tty_fd() : STDOUT_FILENO;
  // (They stay integers.)
  auto put = [&](strv name, s::int64_t n) {
    auto p = mCtx.params.lookup(name);
    if (not p or not p->get().is_integer() or p->get().is_readonly()) {
      (void)mCtx.params.set_scalar(name, s::to_string(n));
      return;
    }
    // (Unset, it is no longer exported.)
    if (p->get().flags & PM_UNSET) p->get().flags &= ~(PM_UNSET | PM_EXPORTED);
    p->get().set(n);
    mCtx.params.unpin_env(p->get().name);
    if (mCtx.opts.get(OPT_ALLEXPORT)) p->get().flags |= PM_EXPORTED;
  };
  if (::ioctl(fd, TIOCGWINSZ, &ws) != 0 or ws.ws_col == 0) {
    // A terminal that gives no size: 80 columns and 24 lines unless set
    // (zsh's adjustcolumns and adjustlines), which listings lay out for.
    // Without a terminal (SHTTY) nothing.
    if (mCtx.signals.tty_fd() < 0) return;
    auto unset = [&](strv name) {
      auto p = mCtx.params.lookup(name);
      return not p or not p->get().is_set() or s::atoi(p->get().scalar().c_str()) <= 0;
    };
    if (unset("COLUMNS")) put("COLUMNS", 80);
    if (unset("LINES")) put("LINES", 24);
    return;
  }
  put("COLUMNS", ws.ws_col);
  put("LINES", ws.ws_row);
}

long Executor::tmout_seconds() const {
  auto p = mCtx.params.lookup("TMOUT");
  if (not p or not p->get().is_set()) return 0;
  return s::max(0L, s::strtol(p->get().scalar().c_str(), nullptr, 10));
}

void Executor::handle_signals() {
  // While a CHLD trap runs inside a foreground wait (background_changed),
  // the other signals wait for the job, as zsh's queue_traps holds them:
  // only further children are seen to.
  if (mHoldTraps > 0) {
    if (not mCtx.signals.pending(SIGCHLD)) return;
    mCtx.signals.clear_pending(SIGCHLD);
    mCtx.signals.reap(mCtx.jobs);
    if (not mCtx.opts.monitor()) mCtx.jobs.forget_finished_async();
    continue_pipeline_stages();
    run_child_trap();
    return;
  }
  DueSignals due;
  due.counts = mCtx.signals.take_pending();
  auto& counts = due.counts;
  auto& order  = due.order;
  auto has = [&](int sig) { return counts[static_cast<s::size_t>(sig)] > 0; };
  if (has(SIGCHLD)) {
    mCtx.signals.reap(mCtx.jobs);
    // Without MONITOR nothing reports a finished background job: zsh
    // forgets it at once (`jobs` doesn't list it, `wait %1` can't name it).
    if (not mCtx.opts.monitor()) mCtx.jobs.forget_finished_async();
    continue_pipeline_stages();
  }
  if (has(SIGWINCH)) update_window_size();
  // The traps run in the order the signals came, as zsh's signal queue.
  // (The CHLD trap may be due without a signal: then in its number's place.
  // zsh keeps WINCH blocked but in a foreground wait: one that came before
  // the wait came as it began, one after it comes last.)
  const SignalManager& sigs = mCtx.signals;
  s::uint32_t winch = sigs.arrival(SIGWINCH);
  bool winch_last   = mFgWaits == 0 and not sigs.earlier(winch, mWaitTo);
  if (sigs.earlier(winch, mWinchFrom)) winch = mWinchFrom;
  // While the shell waits for a foreground command zsh queues the traps, not
  // the signals: an untrapped HUP (or $TMOUT's ALRM) then ends the shell from
  // the handler, before the traps of those that came with it.
  auto in_wait = [&](int sig) {
    return not sigs.earlier(sigs.arrival(sig), mWaitFrom)
       and (mFgWaits > 0 or sigs.earlier(sigs.arrival(sig), mWaitTo));
  };
  auto at_once = [&](int sig) {
    return (sig == SIGHUP or sig == SIGALRM) and sigs.shell_handles(sig)
       and not sigs.traps().trapped(sig) and not mCtx.opts.get(OPT_TRAPSASYNC) and in_wait(sig);
  };
  for (int sig = 1; sig <= MAX_SIG; ++sig) {
    if (not has(sig) and sig != SIGCHLD) continue;
    auto before = [&](int other) {
      if (not has(sig) or not has(other)) return false;
      if (at_once(sig)) return not sigs.earlier(sigs.arrival(other), mWaitFrom);
      if (at_once(other)) return sig != SIGWINCH and sigs.earlier(sigs.arrival(sig), mWaitFrom);
      if (sig == SIGWINCH) return not winch_last and not sigs.earlier(sigs.arrival(other), winch);
      if (other == SIGWINCH) return winch_last or sigs.earlier(sigs.arrival(sig), winch);
      return sigs.earlier(sigs.arrival(sig), sigs.arrival(other));
    };
    due.trapped[static_cast<s::size_t>(sig)] = mCtx.signals.traps().trapped(sig);
    due.waited[static_cast<s::size_t>(sig)]  = in_wait(sig);
    s::size_t at = due.size++;
    for (; at > 0 and before(order[at - 1]); --at) order[at] = order[at - 1];
    order[at] = sig;
  }
  struct Restore {
    ~Restore() { self.mDue = was; }
    Executor&   self;
    DueSignals* was;
  } restore{*this, s::exchange(mDue, &due)};
  run_due_signals(due, restore.was);
}

// Runs the traps of handle_signals' signals.  `around`: those of the one that
// this one interrupted, if any.
void Executor::run_due_signals(DueSignals& due, DueSignals*& around) {
  auto& counts = due.counts;
  auto& order  = due.order;
  auto has = [&](int sig) { return counts[static_cast<s::size_t>(sig)] > 0; };
  // An earlier one's trap left the shell: the rest, and those a trap that ran
  // while it waited left here, have theirs run if the EXIT trap waits for a
  // command.
  auto leave = [&] {
    if (not around) around = &(mDueOnExit = {});
    DueSignals& to = *around;
    for (int sig : s::span(order.data(), due.size)) {
      auto k = static_cast<s::size_t>(sig);
      if (sig == SIGCHLD or not has(sig)) continue;
      auto end = to.order.begin() + static_cast<s::ptrdiff_t>(to.size);
      if (s::find(to.order.begin(), end, sig) == end) to.order[to.size++] = sig;
      to.counts[k] = static_cast<s::uint16_t>(to.counts[k] + s::exchange(counts[k], 0));
      to.trapped[k] = to.waited[k] = true;
    }
  };
  for (s::size_t at = 0; at < due.size; ++at) {   // (`leave` may add some)
    int sig = order[at];
    if (mCtx.exiting and mCtx.signals.traps().trapped(sig) and has(sig) and sig != SIGCHLD)
      return leave();
    auto n = s::exchange(counts[static_cast<s::size_t>(sig)], s::uint16_t{0});
    if (sig == SIGCHLD) {
      run_child_trap();
      continue;
    }
    if (n == 0) continue;   // (it ran while an earlier one's trap waited)
    // (SIGINT whose trap did `trap - INT` acts at once, as zsh's handler.)
    if (mCtx.signals.running_trap(sig)
        and (mCtx.signals.traps().trapped(sig) or sig != SIGINT
             or not mCtx.signals.shell_handles(sig))) {
      // Its trap is running: as zsh's signal queue, the signal waits for
      // the trap to end (one that came while the trap waited for a
      // command was dropped there, drop_trap_signals).
      auto& q = mQueued[static_cast<s::size_t>(sig)];
      q = static_cast<s::uint16_t>(q + n);
    } else if (mCtx.aborting and mCtx.trap_status and mCtx.signals.traps().trapped(sig)) {
      // Another trap's `return N` has set errflag: zsh's dotrap drops it.
    } else if (mCtx.signals.traps().trapped(sig)) {
      // Each arrival runs the trap, one after the other, as zsh queues
      // them; those still queued when the trap waits for a command (or in
      // `wait`) are lost there (drop_trap_signals).
      mBacklog[static_cast<s::size_t>(sig)] = static_cast<s::uint16_t>(n - 1);
      run_trap(sig);
      // zsh's handletrap: the $TMOUT alarm starts again once its trap ran.
      if (sig == SIGALRM)
        if (auto t = tmout_seconds(); t > 0) ::alarm(static_cast<unsigned>(t));
    } else if (mCtx.signals.shell_handles(sig) and not due.trapped[static_cast<s::size_t>(sig)]) {
      untrapped_signal(sig);   // (not one whose trap an earlier one's took away)
    }
  }
  if (mCtx.exiting) leave();
}

// What zsh's update_job does as background jobs end while the shell
// waits: under NOTIFY each change is reported and a done job goes, as its
// printjob deletes it (`wait` then takes the status its last process
// left, as for any job forgotten meanwhile); then the CHLD trap.  The
// foreground job (a pipeline whose last stage runs in the shell) is the
// foreground waiter's to report.
void Executor::children_ended() {
  // (First: a stopped stage of the foreground pipeline is continued, not
  // reported.)
  continue_pipeline_stages();
  if (mCtx.opts.get(OPT_NOTIFY)) report_jobs(true);
  run_child_trap();
}

// While the shell waits for foreground job `fg_jid` (0: a command
// with no job), zsh's SIGCHLD handler reaps the other jobs' processes as
// they change (signal_suspend): under NOTIFY each change is reported at
// once and the CHLD trap runs then, in the middle of the wait
// (update_job).  Only the jobs' own processes are reaped here: a process
// substitution's or a command substitution's stay their waiters'.
void Executor::background_changed(int fg_jid) {
  bool any = false;
  for (int id : mCtx.jobs.ids()) {
    if (id == fg_jid) continue;
    for (s::size_t i = 0;; ++i) {
      auto found = mCtx.jobs.get(id);
      if (not found or i >= found->get().procs.size()) break;
      const Process& p = found->get().procs[i];
      if (p.done() or p.pid <= 0) continue;
      Pid pid = p.pid;
      int status = 0;
      Pid got;
      while ((got = wait_child(pid, &status, WNOHANG | WUNTRACED | WCONTINUED)) < 0
             and errno == EINTR) {}
      if (got == pid) any = mCtx.jobs.update(pid, status) or any;
    }
  }
  if (not any) return;
  if (not mCtx.opts.monitor()) mCtx.jobs.forget_finished_async();
  // (Without TRAPS_ASYNC the other traps wait for the job: handle_signals;
  // not once a wait inside the CHLD trap let them in: end_foreground_wait.)
  bool hold = not mCtx.opts.get(OPT_TRAPSASYNC) and not mHoldReleased;
  if (hold) ++mHoldTraps;
  children_ended();
  if (hold and mHoldTraps > 0) --mHoldTraps;
}

void Executor::subjob_done() {
  bool hold = not mCtx.opts.get(OPT_TRAPSASYNC) and not mHoldReleased;
  if (hold) ++mHoldTraps;
  run_child_trap();
  if (hold and mHoldTraps > 0) --mHoldTraps;
}

void Executor::while_waiting(int fg_jid) {
  // Traps that run while the shell waits (TRAPS_ASYNC, or a hold let go)
  // come first: a signal sent, then the end of the job that sent it, as
  // zsh runs them in the order they come.
  // The jobs that ended with them are seen to at the trap's first
  // command, the CHLD trap inside it, as zsh's SIGCHLD handler runs
  // inside the other's trap (mChildIntoTrap).
  bool now  = mCtx.opts.get(OPT_TRAPSASYNC) or mHoldReleased;
  bool chld = mCtx.signals.pending(SIGCHLD);
  if (now and mCtx.signals.pending_trapped(SIGCHLD)) {
    mCtx.signals.clear_pending(SIGCHLD);
    mChildIntoTrap = chld;
    handle_signals();
    mChildIntoTrap = false;
  }
  // Another job changed: reported (NOTIFY) and the CHLD trap run now.
  if (chld or mCtx.signals.pending(SIGCHLD)) {
    mCtx.signals.clear_pending(SIGCHLD);
    background_changed(fg_jid);
  }
  if (now and mCtx.signals.pending_trapped()) handle_signals();
  // What woke the wait is seen to: a SIGINT held meanwhile acts now.
  mCtx.signals.pass_interrupt();
}

bool Executor::begin_foreground_wait(s::uint32_t from) noexcept {
  if (mFgWaits++ == 0) {
    mWaitFrom  = from;
    mWinchFrom = mCtx.signals.next_arrival();
  }
  // SIGINT waits for the command (zsh's signal_suspend), unless its trap
  // or TRAPS_ASYNC is to run as it comes.
  bool hold = not mCtx.opts.get(OPT_TRAPSASYNC) and not mCtx.signals.traps().trapped(SIGINT);
  if (hold) mCtx.signals.hold_interrupt();
  return hold;
}

void Executor::end_foreground_wait(bool held) noexcept {
  if (mFgWaits > 0) --mFgWaits;
  if (held) mCtx.signals.end_interrupt_hold();
  // A wait the CHLD trap ran inside an outer one lets the traps it held
  // in: they run at its next command, and from now on the outer wait runs
  // traps as they come (zsh's unqueue_traps turns the queueing off).
  if (mHoldTraps > 0) {
    mHoldTraps    = 0;
    mHoldReleased = true;
  }
  if (mFgWaits == 0) {
    mHoldReleased = false;
    mWaitTo = mCtx.signals.next_arrival();
  }
}

// zsh's scanjobs, which bin_fg runs first under NO_NOTIFY: every job
// change not reported yet is reported, and the jobs that are done go, so
// `fg`, `bg`, `jobs`, `wait` and `disown` don't find them.
void Executor::scan_jobs() {
  if (not mCtx.opts.get(OPT_NOTIFY)) report_jobs(true);
}

// zsh's scanjobs as the prompt runs it too: every job change not
// reported yet, on the terminal; the jobs reported done go.
void Executor::report_jobs(bool background, bool editing) {
  if (not job_control()) return;
  struct Editing {
    bool& flag;
    bool  saved;
    ~Editing() { flag = saved; }
  } scope{mEditing, s::exchange(mEditing, editing)};
  // (A done job reported already, by `wait`, goes too.)
  for (int id : mCtx.jobs.ids()) {
    auto found = mCtx.jobs.get(id);
    // (A disowned superjob goes, unreported, once its shell runs.)
    if (found and (found->get().flags & JOB_DISOWNED)) {
      mCtx.jobs.remove(id);
      continue;
    }
    // (A stopped job that ended meanwhile, `kill %1`, is one to report.)
    if (background and found
        and (id == mCtx.pipeline_jid
             or (not found->get().is_async() and not found->get().is_stopped()
                 and not found->get().is_done())))
      continue;
    report_job(id);
    if (auto j = mCtx.jobs.get(id); j and j->get().is_done()) mCtx.jobs.remove(id);
  }
}

// A job's change (`[1]  + done  sleep 1`) on the terminal, as zsh's
// printjob writes it to shout, when the shell has job control.
void Executor::report_job(int id) {
  if (not job_control()) return;
  if (auto line = mCtx.jobs.take_change(id, mCtx.opts.get(OPT_LONGLISTJOBS)))
    write_tty(*line + '\n');
}

// What zsh writes to shout: the terminal the shell has, else stderr.
void Executor::write_tty(strv text) {
  int fd = mCtx.signals.tty_fd() >= 0 ? mCtx.signals.tty_fd() : STDERR_FILENO;
  s::fflush(stderr);
  (void)write_all(fd, text.data(), text.size());
}

// SIGCHLD's trap runs once for each background job that finished or
// stopped (zsh's update_job), not for every child; while it runs the jobs
// wait for it to end (mQueued), and those that end while it waits for a
// command are lost there (drop_trap_signals).
void Executor::run_child_trap() {
  auto n = static_cast<s::uint16_t>(mCtx.jobs.take_child_events() + s::exchange(mChildOwed, 0));
  if (n == 0 or not mCtx.signals.traps().trapped(SIGCHLD)) return;
  if (mCtx.signals.running_trap(SIGCHLD)) {
    auto& q = mQueued[static_cast<s::size_t>(SIGCHLD)];
    q = static_cast<s::uint16_t>(q + n);
    return;
  }
  // (Dropped after another trap's `return N`, as in handle_signals.)
  if (mCtx.aborting and mCtx.trap_status) return;
  mBacklog[static_cast<s::size_t>(SIGCHLD)] = static_cast<s::uint16_t>(n - 1);
  run_trap(SIGCHLD);
}

bool Executor::run_debug_trap() {
  // ERR_EXIT is off while the DEBUG trap runs, as zsh's execlist has it.
  bool errexit = mCtx.opts.get(OPT_ERREXIT);
  mCtx.opts.assign(OPT_ERREXIT, false);
  run_trap(SIGDEBUG);
  bool skip = mCtx.opts.get(OPT_ERREXIT);
  mCtx.opts.assign(OPT_ERREXIT, errexit);
  return skip;
}

void Executor::untrapped_signal(int sig) {
  if (sig == SIGINT) {
    // zsh's errflag |= ERRFLAG_INT and lastval = 128 + SIGINT: the command
    // line ends.
    mCtx.aborting = mCtx.interrupt = true;
    mCtx.last_exit = 128 + SIGINT;
    if (not mCtx.signals.running_trap(sig)) mCtx.intr_echoed = true;
  } else if (sig == SIGALRM) {
    // $TMOUT ran out, or a SIGALRM came anyway (zsh's handler): unless the
    // terminal was used within $TMOUT seconds (its access time), the shell
    // says so and exits with the signal's number.
    long tmout = tmout_seconds();
    struct stat st{};
    int tty = mCtx.zle and mCtx.zle->tty_out >= 0 ? mCtx.zle->tty_out : STDIN_FILENO;
    long idle = ::fstat(tty, &st) == 0 ? static_cast<long>(s::time(nullptr) - st.st_atime) : -1;
    if (idle >= 0 and idle < tmout) {
      ::alarm(static_cast<unsigned>(tmout - idle));
    } else {
      if (mCtx.zle and mCtx.zle->active) mCtx.zle->active->trash();
      zwarnf("timeout");
      s::fflush(stderr);
      exit_at_once(SIGALRM, true);   // zsh's zexit(SIGALRM, ZEXIT_SIGNAL)
      mCtx.signal_exit = true;
    }
  } else if (sig == SIGHUP) {
    // zsh's zexit(SIGHUP, …): the status is the signal's number, 1.
    mCtx.hangup = true;
    exit_at_once(SIGHUP, true);
    mCtx.signal_exit = true;
  }
}

void Executor::drop_trap_signals(bool backlog) {
  // The signals still due after the trap that is running have theirs run
  // now, as it waits (zsh's queue is processed there), not after it.
  if (mDue)
    for (int sig : s::span(mDue->order.data(), mDue->size))
      if (sig != SIGCHLD and mDue->waited[static_cast<s::size_t>(sig)]
          and mCtx.signals.traps().trapped(sig))
        for (auto& n = mDue->counts[static_cast<s::size_t>(sig)]; n > 0; --n)
          mCtx.signals.note(sig);
  // Arrived while a trap for them ran (or, with `backlog`, queued before
  // it): zsh's queue is processed where the shell waits for a child, and
  // there their trap is ZSIG_IGNORED, so they are lost; with the trap gone
  // meanwhile (`trap - SIG`), the default acts at once.
  for (int sig = 1; sig <= MAX_SIG; ++sig) {
    if (not mCtx.signals.running_trap(sig)) continue;
    mQueued[static_cast<s::size_t>(sig)] = 0;
    if (backlog) mBacklog[static_cast<s::size_t>(sig)] = 0;
    // The jobs that ended meanwhile (the CHLD trap's own ones too) are
    // SIGCHLDs zsh drops there.
    if (sig == SIGCHLD) {
      // (zsh's handler reaps them all while the trap's command runs.)
      mCtx.signals.reap(mCtx.jobs);
      (void)mCtx.jobs.take_child_events();
      if (backlog) mChildOwed = 0;
    }
    if (not mCtx.signals.pending(sig)) continue;
    TrapAction now = mCtx.signals.traps().get(sig).action;
    if (now == TrapAction::Command or now == TrapAction::Function or now == TrapAction::Ignore) {
      mCtx.signals.clear_pending(sig);
    } else if (mCtx.signals.shell_handles(sig)) {
      mCtx.signals.clear_pending(sig);
      untrapped_signal(sig);
    } else {
      mCtx.signals.raise_default(sig);
    }
  }
}

void Executor::continue_pipeline_stages() {
  if (not mCtx.pipeline_jid or mCtx.aborting) return;
  auto found = mCtx.jobs.get(mCtx.pipeline_jid);
  if (not found) return;
  Job& j = found->get();
  if (s::none_of(j.procs.begin(), j.procs.end(), [](const Process& p) { return p.stopped(); }))
    return;
  zwarnf("job can't be suspended");
  s::fflush(stderr);
  (void)SignalManager::kill_job(j.pgid, SIGCONT);
  j.continued();
  j.flags &= ~JOB_CHANGED;
}

void Executor::wait_for_input() {
  mCtx.signals.dispatch_pending(mCtx.jobs);   // drains the self-pipe
  // NOTIFY: as zsh's handler, a job's end is reported at once (before
  // the CHLD trap).
  if (mCtx.opts.get(OPT_NOTIFY)) report_jobs(true);
  handle_signals();
}

void Executor::run_trap(int sig) {
  if (sig < 0 or sig >= TRAP_TABLE_SIZE) return;
  Trap trap = mCtx.signals.traps().get(sig);
  if (trap.action != TrapAction::Command and trap.action != TrapAction::Function)
    return;
  if (mInTrap[static_cast<s::size_t>(sig)]) return;   // zsh's ZSIG_IGNORED
  mInTrap[static_cast<s::size_t>(sig)] = true;
  ++mTrapDepth;
  mCtx.signals.begin_trap(sig, s::exchange(mSelfSignal, false));
  if (is_real_signal(sig) and s::exchange(mChildIntoTrap, false)) mCtx.signals.note(SIGCHLD);
  // A signal trap the EXIT trap brought on (see call_function).
  bool outer_sig_in_exit = mInExitTrap and is_real_signal(sig) and not mSigTrapInExit;
  if (outer_sig_in_exit) mSigTrapInExit = true;
  int  saved_status = mCtx.last_exit;
  bool saved_err    = mCtx.err_reported;
  bool saved_noerrexit = mThisNoErrexit;   // zsh's execsave
  bool was_returning = mCtx.returning;
  // A `return` on its way out (a trap's that ended a `read`) waits while
  // the trap runs, which runs its commands (zsh's dotrapargs keeps retflag
  // aside), and goes on after it.
  int  held_return_val    = mCtx.return_val;
  bool held_return_line   = mCtx.return_line;
  bool held_trap_return   = s::exchange(mTrapReturned, false);
  bool held_return_forced = mCtx.return_forced;
  mCtx.returning = false;
  // So does a `break` or `continue` (its obreaks).
  int  held_breaks   = s::exchange(mCtx.break_level, 0);
  bool held_continue = held_breaks > 0 and s::exchange(mCtx.continuing, false);
  opt<int> abort_status;
  opt<int> errexit_status;
  TrapErrorScope scope{mCtx};
  if (trap.action == TrapAction::Function) {
    str name = str("TRAP") + SignalTable::sig_to_name(sig);
    if (ProgRef body = trap_function(name)) {
      vec<str> args{name};
      args.push_back(s::to_string(SignalTable::zsh_number(sig)));
      bool forced = false;
      mTrapCommandExit = false;
      int  rc = call_trap_function(body, args, forced);
      // A signal trap function that returns non-zero with `return` (not
      // by an error, nor by just failing) acts as if the signal had
      // interrupted the shell, as zsh's trapreturn.
      bool error = mCtx.aborting and not mCtx.interrupt;
      // (dotrapargs does this for ZERR and DEBUG too.)
      if (forced and not error and sig != SIGEXIT and not mCtx.exiting) abort_status = rc;
      if (forced) errexit_status = rc;
      if (mCtx.exiting and not mTrapCommandExit) {
        mTrapExit       = true;
        mTrapExitStatus = 0;
      }
    }
  } else {
    EvalContextScope context{mCtx, "trap"};
    (void)run_trap_string(trap, sig == SIGCHLD);
    if (mCtx.exiting) {
      mTrapCommandExit = true;
      mTrapExit        = false;   // (one in a TRAPxxx it ran stops there)
    }
    if (mCtx.returning and not was_returning and mCtx.return_val != 0)
      errexit_status = mCtx.return_val;
  }
  // zsh: a trap that ended in an error or an interrupt leaves $? 1, and in a
  // try list, a function's called there too, ends it (its try_tryflag).
  bool trap_err = mCtx.aborting and not abort_status;
  scope.end();
  if (trap_err) mTrapErred = true;
  if (trap_err and mTryDepth > 0 and not mCtx.exiting) mCtx.aborting = mCtx.abort_line = true;
  // Under ERR_EXIT a trap's `return N` (N non-zero) is a failing command
  // of the trap, as zsh's execlist sees it: the shell exits with N.
  if (errexit_status and sig != SIGDEBUG and mCtx.opts.errexit() and mCtx.noerrexit == 0
      and not mCtx.exiting) {
    mCtx.exiting  = true;
    mCtx.exit_now = false;
    mCtx.exit_val = *errexit_status;
  }
  if (abort_status) {
    // As zsh's dotrapargs: an interrupt for SIGINT and SIGQUIT, an error
    // for the others (eval and $( … ) then fail with 1, a sourced file
    // ends just itself), and lastval the trap's status.
    mCtx.aborting    = true;
    mCtx.interrupt   = sig == SIGINT or sig == SIGQUIT;
    mCtx.trap_failed = not mCtx.interrupt;
    mCtx.trap_status = *abort_status;
    mCtx.trap_returning = true;
    mCtx.trap_rebroken  = false;
  }
  if (not mCtx.exiting)
    mCtx.last_exit = abort_status ? *abort_status
                   : trap_err     ? 1
                   : mCtx.returning and sig != SIGEXIT ? mCtx.return_val : saved_status;
  // A `return` in the trap's command returns from the function the trap
  // interrupted (at the top level it ends the script), as in zsh.
  // (Also when the return it held was another trap's.)
  if (mCtx.returning and (not was_returning or held_trap_return) and sig != SIGEXIT) {
    mTrapReturned     = mNestedReturn = true;
    mCtx.return_depth = -1;   // (not the EXIT trap's own, if one is running)
  }
  if (held_breaks > 0) {
    mCtx.break_level = s::min(mCtx.break_level + held_breaks, mCtx.loop_depth);
    mCtx.continuing  = mCtx.continuing or held_continue;
  }
  if (was_returning and not mCtx.returning) {
    mCtx.returning     = true;
    mCtx.return_val    = abort_status ? *abort_status : held_return_val;
    mCtx.return_line   = held_return_line;
    mCtx.return_forced = held_return_forced;
    mTrapReturned      = held_trap_return;
  }
  if (abort_status) mTrapAbort = {sig, *abort_status};
  // An `exit` in a signal trap run from the EXIT trap gives the status
  // but lets the EXIT trap finish, as in zsh (not for a -c string that ran
  // off its end).
  // (Nor does one in zshexit end the hook; not the zexit that came in the
  // trap itself, which goes on: see call_function.)
  if ((mInExitTrap ? is_real_signal(sig) and not mExitTrapRanOff
                   : mCtx.loop.shell_exiting and mCtx.loop.zshexit_status < 0)
      and mCtx.exiting and not mRealExiting and not mHeldTrapEnded) {
    mCtx.last_exit = saved_status;
    mExitFromTrap = mCtx.exit_val;
    mCtx.exiting  = mCtx.exit_now = mTrapExit = false;
  }
  // There, an `exit` in a function the trap ran ends the EXIT trap as the
  // trap ends.
  if (outer_sig_in_exit) {
    mSigTrapInExit = false;
    if (s::exchange(mExitInSigTrap, false)) {
      mCtx.exiting  = true;
      mCtx.exit_val = mExitFromTrap;
      mExitEndsExitTrap = true;   // the functions around it don't stop it
    }
  }
  // (After a TRAPxxx function's `return N` no ZERR runs for the command it
  // ended: its own list has set zsh's donetrap, but not in a condition or a
  // && / || chain.  So too after a trap's error that ended a try list.)
  mCtx.err_reported = saved_err or ((abort_status or (trap_err and line_error()))
                                    and mCtx.noerrexit == 0
                                    and mCtx.signals.traps().trapped(SIGZERR));
  mThisNoErrexit    = saved_noerrexit;
  --mTrapDepth;
  mInTrap[static_cast<s::size_t>(sig)] = false;
  mCtx.signals.end_trap(sig);   // a `trap - SIG` in it takes effect now
  if (is_real_signal(sig)) {
    // What came meanwhile and waited: its trap runs again, once for each;
    // with the trap gone the default disposition acts (the shell dies of
    // SIGUSR1; SIGINT and SIGHUP go to handle_signals, as untrapped).
    auto i      = static_cast<s::size_t>(sig);
    auto queued = s::exchange(mQueued[i], 0) + s::exchange(mBacklog[i], 0);
    const Trap& t  = mCtx.signals.traps().get(sig);
    TrapAction now = t.action;
    // (Not when the trap has left the shell: they are dropped, as in zsh, but
    // where it set another in its place, which runs as the EXIT trap waits.)
    bool another = t.prog != trap.prog
               and (now == TrapAction::Command or now == TrapAction::Function);
    if (queued > 0 and now != TrapAction::Ignore and (not mCtx.exiting or another)) {
      if (sig == SIGCHLD) {
        // Its arrivals don't count the jobs: those still owed run then.
        mChildOwed = static_cast<s::uint16_t>(mChildOwed + queued);
        mCtx.signals.note(sig);
      } else if (now != TrapAction::Default or mCtx.signals.shell_handles(sig)) {
        for (; queued > 0; --queued) mCtx.signals.note(sig);
      } else {
        mCtx.signals.raise_default(sig);
      }
    }
  }
  // A SIGINT a foreground wait held while the trap ran acts as the trap
  // ends, before what else came meanwhile (zsh's handler returns into
  // signal_suspend, which lets it through).
  if (mTrapDepth == 0) mCtx.signals.pass_interrupt();
  // A signal that came while the trap ran (its own, sent from inside it)
  // is handled as soon as it ends, as in zsh.  The depth bounds the
  // recursion of a trap that keeps raising its signal (zsh loops for
  // ever); past it the signal waits for the next command.
  if (mCtx.signals.has_pending() and mTrapChain < 32 and not mCtx.exiting) {
    ++mTrapChain;
    handle_signals();
    --mTrapChain;
  }
}

int Executor::exec_string_same_line(strv src) {
  int saved_depth = s::exchange(mEvalTrapFuncDepth, mCtx.func_depth);
  int saved_eval  = s::exchange(mBareEvalDepth, mStringDepth + 1);
  int rc = exec_string(src);
  mEvalTrapFuncDepth = saved_depth;
  mBareEvalDepth     = saved_eval;
  return rc;
}

int Executor::run_trap_command(const Trap& trap) {
  // A trap starts outside any construct (zsh's dotrap: zcontext_save).
  CmdStackScope no_constructs{mCtx.cmdstack};
  // Its commands leave $LINENO at the line the trap came in on, unless a
  // function they call sets it (zsh's IN_EVAL_TRAP).
  s::uint32_t saved_lineno = mCtx.lineno;
  int saved_depth = s::exchange(mEvalTrapFuncDepth, mCtx.func_depth);
  struct Restore {
    Executor& ex;
    s::uint32_t lineno;
    int depth;
    ~Restore() {
      ex.mCtx.lineno = lineno;
      ex.mEvalTrapFuncDepth = depth;
    }
  } restore{*this, saved_lineno, saved_depth};
  // The trap holds what it parsed when it was set; it is kept alive here
  // in case the trap resets itself.  A `return` in it is left for the
  // caller (run_trap) to act on.
  if (auto prog = trap.prog) {
    StringDepth depth{*this};
    return exec(*prog);
  }
  return exec_string(trap.command);
}

bool Executor::run_trap_string(const Trap& trap, bool nested) {
  int  depth  = s::exchange(mCtx.return_depth, -1);
  bool forced = s::exchange(mCtx.return_forced, false);
  bool held   = s::exchange(mNestedReturn, false);
  run_trap_command(trap);
  bool nested_return = s::exchange(mNestedReturn, held);
  if (mCtx.returning and mCtx.return_forced and mCtx.return_depth == mCtx.func_depth)
    return true;
  if (nested and mCtx.returning and nested_return) return true;
  if (mCtx.returning) mCtx.returning = mCtx.return_line = false;
  mCtx.return_depth  = depth;
  mCtx.return_forced = forced;
  return false;
}

int Executor::call_trap_function(const ProgRef& body, vec<str>& args, bool& forced) {
  int  depth      = s::exchange(mCtx.return_depth, -1);
  bool was_forced = s::exchange(mCtx.return_forced, false);
  int  rc = call_function(body, args, &forced);
  forced = forced and rc != 0 and mCtx.return_forced
           and mCtx.return_depth == mCtx.func_depth + 1;
  mCtx.return_depth  = depth;
  mCtx.return_forced = was_forced;
  return rc;
}

bool Executor::end_prompt_trap() noexcept {
  if (not mCtx.returning or mCtx.func_depth > 0 or mCtx.exiting) return false;
  mCtx.returning = mCtx.return_line = false;
  mTrapReturned  = false;
  mCtx.last_exit = mCtx.return_val;
  return true;
}

void Executor::exit_at_once(int status, bool signal) {
  // (zsh's zexit from the signal handler: $? in the logout files is what it
  // was when the signal came; while the top level waits for a job, once
  // the job's status is in it, as it then is when the shell leaves.)
  bool top_wait = mCtx.waiting_jid != 0 and mCtx.func_depth == 0 and mCtx.cmdstack.empty();
  if (signal and not mCtx.exiting and not top_wait) mCtx.loop.logout_status = mCtx.last_exit;
  // Once the shell is leaving (in its EXIT trap or zshexit) zsh's zexit only
  // sets retflag, so `always` blocks still run; a subshell's `${x?}` is _exit
  // there too.
  bool own_shell = ::getpid() == mCtx.shell_pid;
  mCtx.exiting  = true;
  mCtx.exit_now = not mCtx.loop.shell_exiting or not (signal or own_shell);
  mCtx.exit_val = status;
  if (mCtx.func_depth == 0) return;   // the shell's EXIT trap runs as it leaves
  // A signal in a subshell is zexit too.  Once the shell is leaving
  // (zshexit's functions), zsh's zexit only returns.
  if ((signal or own_shell) and not mCtx.loop.shell_exiting) {
    mScopeExitTrap = true;
  } else {
    mExitTrapRan = true;
    mCtx.signals.traps().drop_exit_traps();
  }
}

void Executor::real_exit(int status) {
  mCtx.exiting  = mCtx.exit_now = true;
  mCtx.exit_val = status;
  mExitTrapRan  = true;
  mRealExiting  = true;
  mCtx.signals.traps().drop_exit_traps();
  mCtx.loop.real_exit = true;
}

ScopeExit Executor::scope_exit_trap(int status, bool ran_off) {
  mScopeExitTrap = false;
  // (zsh's zexit clears errflag first: the `${x?}` that left doesn't stop
  // the trap, and is put back after it.)
  bool hard = s::exchange(mCtx.hard_error, false);
  mExitTrapReturned = false;
  mCtx.exiting = mCtx.exit_now = false;   // (the caller's exit is put back)
  // (Its own trap, also in a function the shell's EXIT trap called.)
  mExitTrapRan = false;
  ScopeExit left{run_exit_trap(status, ran_off), mCtx.exiting,
                 mCtx.hard_error};
  mCtx.hard_error = mCtx.hard_error or hard;
  mScopeExitTrap  = false;
  mExitTrapRan    = true;
  mCtx.signals.traps().drop_exit_traps();
  return left;
}

int Executor::run_exit_trap(int status, bool ran_off, bool error_fails) {
  mExitTrapErred = false;
  if (mExitTrapRan or not mCtx.signals.traps().trapped(SIGEXIT)) return status;
  mExitTrapRan = true;
  Trap trap = mCtx.signals.traps().get(SIGEXIT);
  mCtx.signals.set_trap(SIGEXIT, TrapAction::Default);
  bool was_exiting = mCtx.exiting;
  ExemptScope exempt{mCtx};
  // -t ended the input (real_exit; zsh's loop then runs the trap and
  // realexit): no `exit` was called, and an error fails as for -c.
  bool single      = mCtx.loop.real_exit;
  bool ended       = (was_exiting and not single) or mTopReturn;   // `exit N`, a top `return N`
  int  was_val     = mCtx.exit_val;
  mCtx.exiting = mCtx.returning = mCtx.aborting = mCtx.exit_now = false;
  mCtx.return_line = mCtx.hard_error = mCtx.hard_only = false;   // (zsh's zexit: errflag = 0)
  mCtx.end_trap_abort();
  mCtx.break_level = 0;
  mCtx.last_exit   = status;
  ++mTrapDepth;
  mInExitTrap = true;
  mExitTrapRanOff = ran_off;
  mExitEndsExitTrap = false;
  mExitFromTrap = -1;
  mTrapExitStatus = 0;
  mExitTrapFuncDepth = mCtx.func_depth;
  mCtx.lookup_error = false;
  if (trap.action == TrapAction::Command) {
    EvalContextScope context{mCtx, "trap"};
    // `return N` in it (not ERR_RETURN) gives the shell's exit status, if it
    // ran off its end.
    if (run_trap_string(trap)) {
      mCtx.returning    = false;
      mExitTrapReturned = true;
      // It is lastval, not the status an `exit` left by.
      // (zsh's retflag, left set, then also returns from the first zshexit
      // hook at once; here every hook runs.)
      mCtx.loop.zshexit_status = mCtx.return_val;
      if (not ended) status = mCtx.return_val;
    }
  } else if (ProgRef body = trap_function("TRAPEXIT")) {
    vec<str> args{"TRAPEXIT", "0"};
    // A `return N` (N not 0) ends it as zsh's forced trap return, with
    // errflag: zshexit doesn't run, and a -c string or subshell that ran
    // off its end (zsh runs the trap before zexit there) leaves with N.
    bool forced = false;
    mInExitFunction = true;
    int  rc = call_trap_function(body, args, forced);
    mInExitFunction = false;
    if (forced) {
      mExitTrapReturned = true;
      mCtx.loop.zshexit_off = true;
      if (not ended and error_fails) status = rc;
    }
  }
  // An `exit` in a function the trap calls, when a -c string that ran off
  // its end runs it, waits for the function (zsh's exit_pending, the trap
  // run before zexit) and leaves by realexit: no zshexit.  Not a hangup's
  // (zexit), nor `${x?}`'s, nor an `exit` in the trap's own commands.
  if (ran_off and mExitFromTrap >= 0 and not mCtx.exiting and not mCtx.hard_error
      and not mCtx.signal_exit)
    mCtx.loop.zshexit_off = true;
  --mTrapDepth;
  mInExitTrap = false;
  mExitTrapErred = mCtx.aborting and not mCtx.hard_error;
  mExitEndsExitTrap = false;
  if (mCtx.exiting) return mCtx.exit_val;   // the trap called `exit`
  if (mExitFromTrap >= 0) return mExitFromTrap;
  // An error stopped the trap: the shell that ran off its end exits 1
  // (zsh's errflag), one that called `exit N` with N.  An autoloaded
  // parameter its module didn't define counts anywhere; any other error
  // (`$((1/0))`, `$(if)`) as a -c string or a subshell leaves
  // (`error_fails`), or as anything -t ended.
  bool error = s::exchange(mCtx.lookup_error, false) or ((error_fails or single) and mCtx.aborting);
  if (error and not ended) status = 1;
  mCtx.exiting  = was_exiting;
  mCtx.exit_val = was_val;
  return status;
}

}  // namespace jfsh
