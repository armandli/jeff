// Builtins that run code or end it: `.`, source, eval, exit, return,
// autoload and functions.
//
// The `enable -p` / `disable -p` listing and errors follow zsh 5.9's
// pat_enables (Src/pattern.c).  zsh's copyright and licence:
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

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <utility>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/exec/subst.h>
#include <jfsh/exec/zwc.h>
#include <jfsh/glob/glob.h>
#include <jfsh/parser/parser.h>

namespace jfsh {

namespace {

// A file `.` can read: anything that exists but a directory (zsh's
// stat and !S_ISDIR), so a fifo or /dev/null too.  A path with a slash
// may even be a directory, which reads as empty.
bool can_source(const str& path, bool dir_ok) {
  struct stat st{};
  return ::stat(path.c_str(), &st) == 0 and (dir_ok or not S_ISDIR(st.st_mode));
}

// Where `.` (and `source`, which tries the current directory first) finds
// `name`: as given when it has a slash (also when only its .zwc file is
// there, which zsh's source() reads first), otherwise along $PATH.
opt<str> find_sourced(const str& name, bool cwd_first, ExecContext& ctx) {
  if (name.find('/') != str::npos)
    return can_source(name, true) or can_source(name + str(ZWC_EXT), false) ? opt<str>{name}
                                                                           : s::nullopt;
  if (cwd_first and can_source(name, false)) return name;
  for (const auto& dir : path_dirs(ctx.params)) {
    str candidate = dir.empty() ? name : dir + "/" + name;
    if (can_source(candidate, false)) return candidate;
  }
  return s::nullopt;
}

int source_common(vec<str>& args, ExecContext& ctx, bool cwd_first) {
  strv cmd = args[0];
  if (args.size() < 2) return builtin_error(cmd, "not enough arguments");
  // Under POSIX_BUILTINS a missing file is zsh's zerrnam, which ends the
  // line, and the shell where `.` is special, else just a warning.
  auto path = find_sourced(args[1], cwd_first, ctx);
  // zsh's bin_dot names $0 after the file (FUNCTION_ARGZERO) before it
  // opens it, so a script's message names the file.
  auto named_error = [&](const str& msg) {
    opt<str> saved;
    if (ctx.opts.get(OPT_FUNCTIONARGZERO)) saved = s::exchange(ctx.arg0, args[1]);
    builtin_error(cmd, msg);
    if (saved) ctx.arg0 = s::move(*saved);
  };
  if (not path) {
    named_error("no such file or directory: " + args[1]);
    if (ctx.opts.get(OPT_POSIXBUILTINS)) ctx.aborting = true;
    return 127;
  }
  vec<str> rest(args.begin() + 2, args.end());
  int rc = ctx.executor->source_file(*path, rest, args[1]);
  if (rc == Executor::SOURCE_NOT_FOUND) {
    // zsh's bin_dot: "%e: %s", status 127 (zsh's %e starts lower-case).
    str why = s::strerror(errno);
    if (why.size() > 1 and not s::isupper(static_cast<unsigned char>(why[1])))
      why[0] = static_cast<char>(s::tolower(static_cast<unsigned char>(why[0])));
    named_error(why + ": " + args[1]);
    if (ctx.opts.get(OPT_POSIXBUILTINS)) ctx.aborting = true;
    return 127;
  }
  return rc;
}

// `exit`/`return`'s argument, an arithmetic expression; the last status
// without one.  A bad one is zsh's zerr in mathevali (no builtin's name;
// the line ends), and bin_break goes on with the value read before text
// left over (`exit '5 @'` exits 5), else 0.
opt<int> status_arg(vec<str>& args, ExecContext& ctx) {
  if (args.size() > 2) {
    builtin_error(args[0], "too many arguments");
    return s::nullopt;
  }
  if (args.size() < 2) return ctx.last_exit;
  auto v = math_eval(args[1], ctx.params, math_options(ctx), &ctx.modules.math_funcs());
  if (not v) {
    zwarn(v.error());
    ctx.aborting = ctx.abort_line = true;
    return static_cast<int>(last_math_value().as_int());
  }
  return static_cast<int>(v->as_int());
}

// What `functions` prints for an autoload function not yet loaded.
str autoload_stub(const ExecContext& ctx, const str& name) {
  str traced;
  if (auto m = ctx.autoloads.find(name);
      m != ctx.autoloads.end() and m->second.flags.find_first_of("tT") != str::npos)
    traced = "# traced\n\t";
  return name + " () {\n\t# undefined\n\t" + traced + autoload_stub_body(ctx, name) + "\n}";
}

// zsh's callmathfunc for a `functions -M` function `name`: the shell
// function `fn` runs with the arguments, $0 the math function's name (one
// shell function can serve several), `$?` kept (doshfunc's
// noreturnval); its value is the last expression's it evaluated
// (lastmathval).
Result<MathNum> call_user_math(ExecContext& ctx, const str& name, const str& fn,
                               vec<str> args) {
  if (not ctx.functions.contains(fn) and ctx.autoloads.contains(fn))
    (void)ctx.executor->load_autoload(fn);
  auto it = ctx.functions.find(fn);
  if (it == ctx.functions.end())
    return s::unexpected(ShellError{ErrorKind::ExecError, "no such function: " + fn});
  ProgRef body = it->second;
  // Its $0 is the math function's name, the rest know it by its own.
  args.insert(args.begin(), fn);
  int      last_exit  = ctx.last_exit;
  vec<int> pipestatus = ctx.pipestatus;
  (void)ctx.executor->call_function(body, args, nullptr, &name);
  ctx.last_exit  = last_exit;
  ctx.pipestatus = s::move(pipestatus);
  return last_math_value();
}

// zsh's listusermathfunc.
void list_user_math(const MathFuncDef& f) {
  int show = not f.shfn.empty()                                  ? 3
           : f.max_args != (f.min_args ? f.min_args : -1)        ? 2
           : f.min_args                                          ? 1
                                                                 : 0;
  s::printf("functions -M%s %s", f.str_fn ? "s" : "", f.name.c_str());
  if (show-- > 0) s::printf(" %d", f.min_args);
  if (show-- > 0) s::printf(" %d", f.max_args);
  if (show-- > 0) s::printf(" %s", shell_quote(f.shfn).c_str());
  s::putchar('\n');
}

// `functions -M` and `+M` (zsh's bin_functions): define, list (`-m`
// patterns) or remove the math functions that call shell functions.
// `args[0]` is the command name; options other than -M, -m and -s are
// refused.
int functions_math(const vec<str>& args, ExecContext& ctx) {
  const str& cmd = args[0];
  bool plus = false, match = false, single = false, other = false;
  s::size_t i = 1;
  for (; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "--") {
      ++i;
      break;
    }
    if (a.size() < 2 or (a[0] != '-' and a[0] != '+')) break;
    for (char c : strv(a).substr(1)) {
      if (c == 'M')      plus = plus or a[0] == '+';
      else if (c == 'm') match = true;
      else if (c == 's') single = true;
      else               other = true;
    }
  }
  if (other) return builtin_error(cmd, "invalid option(s)");
  MathFuncRegistry& reg = ctx.modules.math_funcs();
  if (i == args.size()) {
    for (const auto& n : reg.user_names())
      if (auto f = reg.find(n); f and *f) list_user_math(**f);
    return 0;
  }
  if (match) {
    int rc = 0;
    for (; i < args.size(); ++i) {
      auto pat = CompiledPattern::compile(args[i], false, ctx.opts.get(OPT_EXTENDEDGLOB));
      if (pat.bad() or (not ctx.opts.get(OPT_SHGLOB) and unclosed_group(args[i]))) {
        rc = builtin_error(cmd, "bad pattern : " + args[i]);
        continue;
      }
      vec<str> names = reg.user_names();
      for (const auto& n : names) {
        if (not pat.matches(n)) continue;
        if (plus) reg.remove(n);
        else if (auto f = reg.find(n); f and *f) list_user_math(**f);
      }
    }
    return rc;
  }
  if (plus) {
    int rc = 0;
    for (; i < args.size(); ++i) {
      auto f = reg.find(args[i]);
      if (not f or not *f) continue;
      if (not (*f)->user) {
        rc = builtin_error(cmd, "+M " + args[i] + ": is a library function");
        continue;
      }
      reg.remove(args[i]);
    }
    return rc;
  }
  MathFuncDef def;
  def.name = args[i++];
  def.user = true;
  def.min_args = single ? 1 : 0;
  def.max_args = single ? 1 : -1;
  if (def.name.empty() or s::isdigit(static_cast<unsigned char>(def.name[0]))
      or not is_identifier(def.name, ctx.opts.wide_idents()))
    return builtin_error(cmd, "-M " + def.name + ": bad math function name");
  auto number = [](const str& t, long& out) {
    char* end = nullptr;
    errno = 0;
    out = s::strtol(t.c_str(), &end, 0);
    return not t.empty() and *end == '\0';
  };
  long n = 0;
  if (i < args.size()) {
    if (not number(args[i], n) or n < 0)
      return builtin_error(cmd, "-M: invalid min number of arguments: " + args[i]);
    if (single and n != 1) return builtin_error(cmd, "-Ms: must take a single string argument");
    def.min_args = def.max_args = static_cast<int>(n);
    ++i;
  }
  if (i < args.size()) {
    if (not number(args[i], n) or n < -1 or (n != -1 and n < def.min_args))
      return builtin_error(cmd, "-M: invalid max number of arguments: " + args[i]);
    if (single and n != 1) return builtin_error(cmd, "-Ms: must take a single string argument");
    def.max_args = static_cast<int>(n);
    ++i;
  }
  if (i < args.size()) def.shfn = args[i++];
  if (i < args.size()) return builtin_error(cmd, "-M: too many arguments");
  str fn = def.shfn.empty() ? def.name : def.shfn;
  ExecContext* c = &ctx;
  if (single) {
    // The text unevaluated, one argument (empty text too).
    def.str_fn = [c, name = def.name, fn](strv text) {
      return call_user_math(*c, name, fn, {str(text)});
    };
  } else {
    // Each argument evaluated, passed as $((…)) would write it.
    def.fn = [c, name = def.name, fn](const vec<MathNum>& argv) {
      vec<str> words;
      for (const auto& v : argv) words.push_back(format_math(v));
      return call_user_math(*c, name, fn, s::move(words));
    };
  }
  reg.add(s::move(def));
  return 0;
}

}  // namespace

int builtin_dot(vec<str>& args, ExecContext& ctx)    { return source_common(args, ctx, false); }
int builtin_source(vec<str>& args, ExecContext& ctx) { return source_common(args, ctx, true); }

// eval arg …: the arguments joined with spaces, run in this shell.
int builtin_eval(vec<str>& args, ExecContext& ctx) {
  str text;
  // A first `--` is dropped, as zsh's BINF_DASHDASHVALID.
  s::size_t first = args.size() > 1 and args[1] == "--" ? 2 : 1;
  for (s::size_t i = first; i < args.size(); ++i) {
    if (i > first) text += ' ';
    text += args[i];
  }
  if (text.find_first_not_of(" \t\n") == str::npos) return 0;
  // A trap's `return` in its words: nothing runs (zsh's retflag), the
  // status is $? as it stands, and the return goes on.
  if (ctx.returning) return ctx.last_exit;
  // An eval frame ($funcstack, its own line numbers) only under
  // EVAL_LINENO (zsh's eval()).
  EvalContextScope context{ctx, "eval"};
  opt<FuncFrame> frame;
  opt<ScriptNameScope> named;
  if (ctx.opts.get(OPT_EVALLINENO)) {
    frame.emplace(ctx, "(eval)", FuncFrame::Frame::Eval);
    named.emplace(ctx, "(eval)");
  }
  bool hard = s::exchange(ctx.hard_error, false);
  bool hard_only = s::exchange(ctx.hard_only, false);
  int rc = frame ? ctx.executor->exec_string(text) : ctx.executor->exec_string_same_line(text);
  // As zsh's eval, an error ends just the evaluated text; an interrupt,
  // an exit and `${x?}` go on.  A TRAPxxx's failure is an error too, but
  // its return (zsh's retflag) stays, unless a function took it: the
  // function the eval is in returns, and at the top of a script just the
  // line ends.
  bool error = not ctx.interrupt and not ctx.exiting and not ctx.hard_error;
  if (ctx.aborting and (ctx.trap_failed or error)) {
    bool returning = ctx.trap_returning;
    ctx.aborting = ctx.abort_line = false;
    ctx.end_trap_abort();
    if (rc == 0) rc = 1;
    if (returning) {
      ctx.returning   = true;
      ctx.return_val  = rc;
      ctx.return_line = true;
    }
  }
  // (After a TRAPINT's return a 0 is errflag's 2, ERRFLAG_INT.)
  if (ctx.aborting and ctx.interrupt and ctx.trap_status and not ctx.exiting and rc == 0)
    rc = ctx.last_exit = 2;
  if (ctx.exiting) ctx.executor->trap_exit_ends(0);
  if (not ctx.hard_error) ctx.hard_only = hard_only;
  ctx.hard_error = ctx.hard_error or hard;
  return ctx.executor->code_ended(rc);
}

// `exec` is handled by the executor as a precommand modifier; this runs
// only for `builtin exec`, which zsh treats the same way.
int builtin_exec(vec<str>& args, ExecContext& ctx) {
  vec<str> rest(args.begin() + 1, args.end());
  if (rest.empty()) return 0;
  str text = "exec";
  for (const auto& a : rest) text += " " + shell_quote(a);
  return ctx.executor->exec_string(text);
}

// exit [n]: the status is n (an arithmetic expression), taken mod 256 by
// the system, or $? without one.  The EXIT trap runs as the shell exits.
int builtin_exit(vec<str>& args, ExecContext& ctx) {
  auto n = status_arg(args, ctx);
  if (not n) return 1;
  // CHECK_JOBS: an error that leaves the shell as it is (zsh's zerr in
  // checkjobs), with status 0; in a trap the commands after it go on.
  if (exit_refused(ctx)) {
    ctx.aborting = true;
    return 0;
  }
  ctx.exiting  = true;
  ctx.exit_val = *n & 0xff;
  // Outside a function of the process's own zsh exits at once; in one, the
  // exit unwinds it (exit_pending).  Once the shell is leaving, its zexit
  // only returns: `always` blocks run.
  if (ctx.loop.shell_exiting) return 0;
  ctx.exit_now = ctx.func_depth <= ctx.fork_func_depth;
  ctx.exit_exempt = false;
  if (not ctx.exit_now) ctx.loop.exit_pending = true;
  // $? stays as it was until the shell has gone through its logout files
  // (zsh's zexit sets lastval to the exit value only after them).
  return ctx.last_exit;
}

// logout [n]: exit, in a login shell; elsewhere an error that ends the
// command line (zsh's zerrnam).
int builtin_logout(vec<str>& args, ExecContext& ctx) {
  if (not ctx.opts.login()) {
    builtin_error(args[0], "not login shell");
    ctx.aborting = true;
    return 1;
  }
  return builtin_exit(args, ctx);
}

// return [n]: leaves the function or sourced file (outside both, the
// script).
int builtin_return(vec<str>& args, ExecContext& ctx) {
  auto n = status_arg(args, ctx);
  if (not n) return 1;
  // Outside a function and a sourced file, but at an interactive prompt,
  // it is `exit` (zsh's bin_break: zexit), at once.
  if (ctx.func_depth == 0 and ctx.source_depth == 0
      and not (ctx.opts.interactive() and ctx.opts.get(OPT_SHINSTDIN))) {
    ctx.exiting  = true;
    ctx.exit_now = not ctx.loop.shell_exiting;   // (as builtin_exit's)
    ctx.exit_val = *n & 0xff;
    return ctx.exit_now ? *n : 0;
  }
  ctx.returning    = true;
  ctx.return_val   = *n;
  ctx.return_depth = ctx.func_depth;
  ctx.return_forced = args.size() > 1 or not ctx.opts.get(OPT_POSIXTRAPS);
  return ctx.return_val;
}

// autoload [-UXkmtz] [+X] [name …]: marks functions to be loaded from
// $fpath when first called.  `autoload /dir/name` loads from that file.
// With no names, lists the functions still to be loaded.  +X loads them
// now; -X, in a function, loads that function and runs it with its
// arguments, as zsh's eval_autoload.
int builtin_autoload(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  if (not parse_options(args, "UXdkmrRtTwz", "", o, true)) return 1;
  // zsh's bin_functions refuses -k with -z.
  if ((o.has('k') or o.has_plus('k')) and (o.has('z') or o.has_plus('z')))
    return builtin_error(args[0], "invalid option(s)");
  // As zsh's bin_functions: the flags given are added to (or with `+`
  // taken from) those a name already has, -z and -k each clearing the
  // other.
  str on, off;
  for (char c : strv("UtTkz")) {
    if (o.has(c)) on += c;
    if (o.has_plus(c)) off += c;
  }
  if (o.has('z')) off += 'k';
  if (o.has('k')) off += 'z';
  // -d (zsh's PM_CUR_FPATH) shows as `c`.
  if (o.has('d')) on += 'c';
  if (o.has_plus('d')) off += 'c';
  if (o.has('X')) {
    // As zsh's bin_functions: one argument is the directory to load from.
    if (args.size() > o.next + 1) return builtin_error(args[0], "-X: too many arguments");
    // The innermost function being run (not an eval or a sourced file).
    str name;
    for (auto it = ctx.funcstack.rbegin(); it != ctx.funcstack.rend(); ++it)
      if (ctx.functions.contains(it->name)) {
        name = it->name;
        break;
      }
    if (name.empty()) {
      // zsh's zerrnam: the command line ends.
      ctx.aborting = true;
      return builtin_error(args[0], "bad autoload");
    }
    // Its file is looked for along $fpath (or in the directory given), not
    // where it was defined.
    if (o.next < args.size()) ctx.function_files[name] = args[o.next] + "/" + name;
    else                      ctx.function_files.erase(name);
    // The flags are the ones given here (zsh: `shf->node.flags = on`); its
    // sticky emulation stays.
    auto& mark = ctx.autoloads[name];
    mark.flags = on;
    auto f = ctx.functions.find(name);
    mark.sticky = f != ctx.functions.end() ? f->second->sticky : nullptr;
    vec<str> fargs{name};
    fargs.insert(fargs.end(), ctx.positional.begin(), ctx.positional.end());
    // A trap's `return` in this command's words stops that eval before the
    // call (zsh's retflag): the function is left undefined, not loaded.
    if (ctx.returning) {
      ctx.functions.erase(name);
      return ctx.last_exit;
    }
    // It is loaded inside zsh's eval (its messages name `(eval)`, line 1).
    bool loaded;
    {
      opt<ScriptNameScope> named;
      s::uint32_t lineno = ctx.lineno;
      if (ctx.opts.get(OPT_EVALLINENO)) {
        named.emplace(ctx, "(eval)");
        ctx.lineno = 1;
      }
      loaded = ctx.executor->load_autoload(name);
      ctx.lineno = lineno;
    }
    if (not loaded) {
      // As zsh's: the function is left undefined, to be looked for again.
      ctx.functions.erase(name);
      return 1;
    }
    // zsh's eval_autoload runs it through `eval '"$@"'`: an eval context
    // (and frame, under EVAL_LINENO, at its line 1) around the call.
    EvalContextScope context{ctx, "eval"};
    opt<FuncFrame> frame;
    opt<ScriptNameScope> named;
    s::uint32_t lineno = ctx.lineno;
    if (ctx.opts.get(OPT_EVALLINENO)) {
      frame.emplace(ctx, "(eval)", FuncFrame::Frame::Eval);
      named.emplace(ctx, "(eval)");
      ctx.lineno = 1;
    }
    ProgRef body = ctx.functions[name];
    int rc = ctx.executor->call_function(body, fargs);
    if (not (ctx.exiting and ctx.exit_now)) ctx.lineno = lineno;
    return rc;
  }
  if (o.next >= args.size()) {
    vec<str> names;
    for (const auto& [n, _] : ctx.autoloads) names.push_back(n);
    s::sort(names.begin(), names.end());
    for (const auto& n : names) s::printf("%s\n", autoload_stub(ctx, n).c_str());
    return 0;
  }
  // Marks `name` for autoloading with the flags given; `fresh` (-w) as a
  // new function, whatever it was (zsh's dump_autoload adds a new node).
  // Returns false when +X couldn't load it.
  auto mark_autoload = [&](const str& name, bool fresh) {
    if (fresh) {
      ctx.functions.erase(name);
      ctx.function_files.erase(name);
      ctx.autoloads[name] = AutoloadMark{nullptr, on, false};
    } else {
      // A new one keeps the sticky emulation it is marked in (zsh's
      // shfunc_set_sticky).
      if (not ctx.autoloads.contains(name)) ctx.autoloads[name].sticky = ctx.sticky;
      str& flags = ctx.autoloads[name].flags;
      str merged;
      for (char c : strv("UtTkzc"))
        if ((flags.find(c) != str::npos or on.find(c) != str::npos) and off.find(c) == str::npos)
          merged += c;
      flags = s::move(merged);
    }
    // An autoloaded TRAPxxx is that signal's trap already (zsh's
    // shfunctab addnode sets it), loaded when the signal comes; not one
    // from -w (dump_autoload adds its node without settrap).
    if (not fresh and name.starts_with("TRAP"))
      if (auto sig = SignalTable::name_to_sig(strv(name).substr(4));
          sig and not s::isdigit(static_cast<unsigned char>(name[4])))
        ctx.signals.set_trap(*sig, TrapAction::Function);
    if (not o.has_plus('X')) return true;
    // Loaded, not run: its first call is an ordinary one.
    // Each `+X` tries again.
    if (auto m = ctx.autoloads.find(name); m != ctx.autoloads.end()) m->second.failed = false;
    if (not ctx.executor->load_autoload(name)) {
      if (auto m = ctx.autoloads.find(name); m != ctx.autoloads.end()) m->second.failed = true;
      return false;
    }
    if (auto f = ctx.functions.find(name); f != ctx.functions.end())
      f->second->fresh_autoload = false;
    return true;
  };
  // -r and -R: the file of a function still to be loaded is looked for
  // now, and where it is remembered; -R makes one not found an error
  // (zsh's check_autoload).  False when it is.
  auto resolve = [&](const str& name) {
    if (not (o.has('r') or o.has('R')) or ctx.functions.contains(name)
        or not ctx.autoloads.contains(name))
      return true;
    auto not_found = [&] {
      if (not o.has('R')) return true;
      // zsh's zerr: the command line ends.
      zwarnf("%s: function definition file not found", name.c_str());
      ctx.aborting = true;
      return false;
    };
    using Search = Executor::FpathSearch;
    bool failed = false;
    // A directory `autoload /dir/name` named: the file is to be there,
    // or with -d along $fpath.
    if (auto f = ctx.function_files.find(name);
        f != ctx.function_files.end() and f->second.starts_with('/')) {
      if (ctx.executor->find_fpath_function(name, false, failed, Search::Named, true))
        return true;
      if (not o.has('d')) return not_found();
    }
    auto found = ctx.executor->find_fpath_function(name, false, failed, Search::Fpath, true);
    if (not found) return not_found();
    ctx.function_files[name] = absolute_function_file(found->path);
    return true;
  };
  int rc = 0;
  // -m: the functions there are that match, changed as the flags say, or
  // printed when there are none (zsh's bin_functions).
  if (o.has('m') or o.has_plus('m')) {
    vec<str> all;
    for (const auto& [n, _] : ctx.functions) all.push_back(n);
    for (const auto& [n, _] : ctx.autoloads)
      if (not ctx.functions.contains(n)) all.push_back(n);
    s::erase_if(all, [&](const str& n) { return ctx.disabled_functions.contains(n); });
    s::sort(all.begin(), all.end());
    auto change = [&](const str& n) {
      auto fn = ctx.functions.find(n);
      if (fn == ctx.functions.end()) return mark_autoload(n, false) and resolve(n);
      for (auto [flag, bit] : {s::pair{'t', FN_TRACED}, {'T', FN_TRACED_LOCAL}}) {
        if (on.find(flag) != str::npos) fn->second->trace |= bit;
        if (off.find(flag) != str::npos) fn->second->trace &= static_cast<s::uint8_t>(~bit);
      }
      return not o.has_plus('X');   // (nothing to load: zsh's eval_autoload)
    };
    for (s::size_t i = o.next; i < args.size() and not ctx.aborting; ++i) {
      auto pat = CompiledPattern::compile(args[i]);
      if (bad_match_pattern(args[0], pat, args[i])) rc = 1;
      for (const auto& n : all) {
        if (pat.bad() or not pat.matches(n)) continue;
        auto fn = ctx.functions.find(n);
        if (not on.empty() or not off.empty() or o.has_plus('X')) {
          if (not change(n)) rc = 1;
        } else {
          s::printf("%s\n", (fn == ctx.functions.end() ? autoload_stub(ctx, n)
                                                       : function_text(n, *fn->second)).c_str());
        }
      }
    }
    return rc;
  }
  for (s::size_t i = o.next; i < args.size(); ++i) {
    str name = args[i];
    if (o.has('w') or o.has_plus('w')) {
      // -w names a `.zwc` file (zsh's dump_autoload): each function in it
      // is marked for autoloading, to be found along $fpath as any other.
      // The status is the last file's, as zsh's.
      auto header = load_zwc_header(name.ends_with(ZWC_EXT) ? name : name + str(ZWC_EXT), args[0]);
      rc = header ? 0 : 1;
      if (header)
        for (const auto& e : header->entries)
          if (not mark_autoload(str(e.function_name()), true)) rc = 1;
      continue;
    }
    // `/dir/name`: function `name`, from that directory; any other word
    // is a name, slashes and all (zsh's add_autoload_function).
    str path;
    if (auto slash = name.rfind('/');
        name.starts_with('/') and slash + 1 < name.size()) {
      path = name;
      name = name.substr(slash + 1);
    }
    if (ctx.functions.contains(name)) {
      if (o.has_plus('X')) rc = 1;   // (nothing to load: zsh's eval_autoload)
      continue;
    }
    if (not path.empty()) ctx.function_files[name] = path;
    if (not mark_autoload(name, false) or not resolve(name)) rc = 1;
    if (ctx.aborting) break;
  }
  return rc;
}

// functions [-mu+] [name …]: prints function definitions (all, the named
// ones, or with -m those matching patterns); `+` prints only names; -u is
// autoload.
int builtin_functions(vec<str>& args, ExecContext& ctx) {
  OptParse o;
  bool names_only = false;
  vec<str> a2;
  for (const auto& a : args) {
    if (a == "+") names_only = true;
    else          a2.push_back(a);
  }
  // -M / +M: the math functions that call shell functions.
  for (s::size_t i = 1; i < a2.size() and a2[i].size() > 1
                        and (a2[i][0] == '-' or a2[i][0] == '+') and a2[i] != "--"; ++i)
    if (a2[i].find('M') != str::npos) return functions_math(a2, ctx);
  if (not parse_options(a2, "cmukzUtTW", "x", o, true)) return 1;
  bool matching = o.has('m') or o.has_plus('m');
  // -c old new: a copy of function `old` (loaded first if it is marked
  // for autoloading) named `new` (zsh 5.9's bin_functions); +c too (its
  // OPT_ISSET).
  if (o.has('c') or o.has_plus('c')) {
    if (matching or o.arg('x')) return builtin_error(a2[0], "invalid option(s)");
    if (a2.size() - o.next != 2) return builtin_error(a2[0], "-c: requires two arguments");
    const str& from = a2[o.next];
    if (not ctx.functions.contains(from)) {
      if (not ctx.autoloads.contains(from))
        return builtin_error(a2[0], "no such function: " + from);
      if (not ctx.executor->load_autoload(from)) return 1;
    }
    auto fn = ctx.functions.find(from);
    if (fn == ctx.functions.end()) return 1;
    const str& to = a2[o.next + 1];
    // A file that is just the function's definition gives its body (zsh's
    // loadautofn with stripkshdef); the copy isn't freshly loaded.
    const CompiledProgram& from_prog = *fn->second;
    ProgRef copy = from_prog.run_after ? ctx.executor->definition_body(from_prog, from) : nullptr;
    if (copy) {
      copy->sticky = from_prog.sticky;
      copy->keeps_patterns = true;
      copy->trace = from_prog.trace;
    } else {
      copy = s::make_shared<CompiledProgram>(from_prog);
    }
    copy->fresh_autoload = false;
    ctx.functions[to] = s::move(copy);
    if (auto f = ctx.function_files.find(from); f != ctx.function_files.end())
      ctx.function_files[to] = f->second;
    ctx.autoloads.erase(to);
    return 0;
  }
  // -x N: N spaces for each level of indentation (0 or less: none), as
  // zsh's printshfuncexpand.
  opt<s::size_t> indent;
  if (auto* x = o.arg('x')) {
    char* end = nullptr;
    long n = s::strtol(x->c_str(), &end, 10);
    if (*end != '\0') return builtin_error(a2[0], "number expected after -x");
    indent = static_cast<s::size_t>(s::max(n, 0L));
  }
  str unit = indent ? str(*indent, ' ') : str("\t");
  // (Only an autoload's stub: function_text indents with `unit`.)
  auto expand = [&](str text) {
    if (not indent) return text;
    str out;
    bool start = true;
    for (char c : text) {
      if (start and c == '\t') {
        out.append(*indent, ' ');
        continue;
      }
      start = c == '\n';
      out += c;
    }
    return out;
  };
  // -u (and -U, zsh's PM_UNALIASED|PM_UNDEFINED) is autoload, with the
  // flags given.
  if (o.has('u') or o.has('U')) {
    vec<str> al{"autoload"};
    for (char c : strv("Ukzm"))
      if (c == 'm' ? matching : o.has(c)) al.push_back(str("-") + c);
    al.insert(al.end(), a2.begin() + static_cast<s::ptrdiff_t>(o.next), a2.end());
    return builtin_autoload(al, ctx);
  }
  vec<str> requested(a2.begin() + static_cast<s::ptrdiff_t>(o.next), a2.end());
  // Disabled ones aren't listed, nor found (zsh's DISABLED nodes).
  vec<str> all;
  for (const auto& [name, body] : ctx.functions)
    if (not ctx.disabled_functions.contains(name)) all.push_back(name);
  for (const auto& [name, _] : ctx.autoloads)
    if (not ctx.disabled_functions.contains(name)) all.push_back(name);
  s::sort(all.begin(), all.end());
  all.erase(s::unique(all.begin(), all.end()), all.end());
  // -t / -T (+t / +T): tracing on (off) for the functions named, or with
  // no names a listing of those traced so (zsh's PM_TAGGED and
  // PM_TAGGED_LOCAL); -W (+W) WARN_NESTED_VAR so (PM_WARNNESTED).
  auto bits = [&](bool t, bool T, bool W = false) {
    return static_cast<s::uint8_t>((t ? FN_TRACED : 0) | (T ? FN_TRACED_LOCAL : 0)
                                   | (W ? FN_WARN_NESTED : 0));
  };
  s::uint8_t on  = bits(o.has('t'), o.has('T'), o.has('W'));
  s::uint8_t off = bits(o.has_plus('t'), o.has_plus('T'), o.has_plus('W'));
  auto trace_of = [&](const str& name) -> s::uint8_t {
    if (auto fn = ctx.functions.find(name); fn != ctx.functions.end()) return fn->second->trace;
    if (auto m = ctx.autoloads.find(name); m != ctx.autoloads.end())
      return bits(m->second.flags.find('t') != str::npos, m->second.flags.find('T') != str::npos);
    return 0;
  };
  auto set_trace = [&](const str& name) {
    s::uint8_t t = static_cast<s::uint8_t>((trace_of(name) | on) & ~off);
    if (auto fn = ctx.functions.find(name); fn != ctx.functions.end()) {
      fn->second->trace = t;
    } else if (auto m = ctx.autoloads.find(name); m != ctx.autoloads.end()) {
      // The letters stay in zsh's "UtTkzc" order.
      str flags;
      for (char c : strv("UtTkzc"))
        if (c == 't' ? (t & FN_TRACED) : c == 'T' ? (t & FN_TRACED_LOCAL)
                                                   : m->second.flags.find(c) != str::npos)
          flags += c;
      m->second.flags = s::move(flags);
    }
  };
  if (on | off) {
    if (requested.empty()) {
      s::uint8_t want = on | off;
      names_only = names_only or off;
      vec<str> traced;
      for (const auto& n : all)
        if ((trace_of(n) & want) == want) traced.push_back(n);
      all = s::move(traced);
    } else {
      int rc = 0;
      for (const auto& r : requested) {
        bool any = false;
        if (matching) {
          auto pat = CompiledPattern::compile(r);
          any = not bad_match_pattern(args[0], pat, r);   // (none is no error)
          for (const auto& n : all)
            if (pat.matches(n)) set_trace(n);
        } else if (s::binary_search(all.begin(), all.end(), r)) {
          set_trace(r);
          any = true;
        }
        if (not any) rc = 1;
      }
      return rc;
    }
  }
  auto print = [&](const str& name) {
    if (names_only) {
      s::printf("%s\n", name.c_str());
      return;
    }
    if (auto fn = ctx.functions.find(name); fn != ctx.functions.end())
      s::printf("%s\n", function_text(name, *fn->second, unit).c_str());
    else
      s::printf("%s\n", expand(autoload_stub(ctx, name)).c_str());
  };
  if (requested.empty()) {
    for (const auto& n : all) print(n);
    return 0;
  }
  int rc = 0;
  for (const auto& r : requested) {
    if (matching) {
      auto pat = CompiledPattern::compile(r);
      if (bad_match_pattern(args[0], pat, r)) rc = 1;
      for (const auto& n : all)
        if (pat.matches(n)) print(n);
      continue;
    }
    if (s::binary_search(all.begin(), all.end(), r)) print(r);
    else rc = 1;
  }
  return rc;
}

// enable/disable -a and -s: the aliases `names`, or a listing (zsh's
// bin_enable with aliastab and sufaliastab).
static int enable_aliases(const vec<str>& names, strv cmd, const OptParse& o, ExecContext& ctx,
                          bool on) {
  bool  suffix = o.has('s');
  auto& table  = ctx.aliases;
  vec<str> listed;   // the enabled, or disabled, ones
  vec<str> all;
  auto note = [&](const auto& map, bool list) {
    for (const auto& [name, _] : map) {
      all.push_back(name);
      if (list) listed.push_back(name);
    }
  };
  suffix ? note(table.suffix, on)          : note(table.regular, on);
  suffix ? note(table.suffix_off, not on)  : note(table.off, not on);
  if (names.empty()) {
    s::sort(listed.begin(), listed.end());
    for (const auto& n : listed) {
      if (suffix) {
        print_alias(n, (on ? table.suffix : table.suffix_off)[n], 's', false);
      } else {
        const AliasDef& def = (on ? table.regular : table.off)[n];
        print_alias(n, def.text, def.global ? 'g' : 0, false);
      }
    }
    return 0;
  }
  auto turn = [&](const str& n) {
    return suffix ? table.enable_suffix(n, on) : table.enable(n, on);
  };
  int  rc = 0;
  bool matched = false;
  for (const auto& name : names) {
    if (o.has('m')) {
      auto pat = CompiledPattern::compile(name);
      if (bad_match_pattern(cmd, pat, name)) {
        rc = 1;
        continue;
      }
      for (const auto& n : all)
        if (pat.matches(n)) matched = turn(n) or matched;
    } else if (not turn(name)) {
      zwarnnamf(cmd, "no such hash table element: %s", name.c_str());
      rc = 1;
    }
  }
  return o.has('m') and not matched ? 1 : rc;
}

// enable/disable [-afmprs] [name …]: builtins (the default) and, with -f,
// shell functions are skipped by command lookup while disabled; -m takes
// patterns.  With no names, the disabled (enabled) ones are listed.
// With -p, pattern characters (zsh's pat_enables), with -r reserved
// words (listed sorted), with -s suffix aliases, with -a the others; of
// several options the first of p, f, r, s and a counts, as in zsh.
static int enable_common(vec<str>& args, ExecContext& ctx, bool on) {
  strv cmd = args[0];
  OptParse o;
  if (not parse_options(args, "afmprs", "", o)) return 1;
  vec<str> names(args.begin() + static_cast<s::ptrdiff_t>(o.next), args.end());
  if (o.has('p')) {
    // zsh's pat_enables: with no names the disabled (enabled) ones.
    if (names.empty()) {
      bool done = false;
      for (s::size_t k = 0; k < s::size(PATTERN_DISABLE_NAMES); ++k) {
        if (PATTERN_DISABLE_NAMES[k].empty()) continue;
        if (((ctx.pattern_disables >> k) & 1u) == on) continue;
        s::printf("%s'%.*s'", done ? " " : "", static_cast<int>(PATTERN_DISABLE_NAMES[k].size()),
                  PATTERN_DISABLE_NAMES[k].data());
        done = true;
      }
      if (done) s::printf("\n");
      return 0;
    }
    int rc = 0;
    for (const auto& name : names) {
      s::size_t k = 0;
      for (; k < s::size(PATTERN_DISABLE_NAMES); ++k)
        if (not PATTERN_DISABLE_NAMES[k].empty() and PATTERN_DISABLE_NAMES[k] == name) break;
      if (k == s::size(PATTERN_DISABLE_NAMES)) {
        // zsh's zerrnam: the command line ends.
        rc = builtin_error(cmd, "invalid pattern: " + name);
        ctx.aborting = ctx.abort_line = true;
        continue;
      }
      if (on) ctx.pattern_disables &= ~(1u << k);
      else    ctx.pattern_disables |= 1u << k;
    }
    return rc;
  }
  // -r: reserved words, read as plain words while disabled (zsh's
  // reswdtab).
  if (o.has('r') and not o.has('f')) {
    vec<strv> words(reserved_words().begin(), reserved_words().end());
    s::sort(words.begin(), words.end());
    if (names.empty()) {
      for (strv w : words)
        if (Lexer::reserved_word_disabled(w) != on)
          s::printf("%.*s\n", static_cast<int>(w.size()), w.data());
      return 0;
    }
    int rc = 0;
    bool matched = false;
    for (const auto& name : names) {
      bool any = false;
      auto pat = o.has('m') ? opt<CompiledPattern>(CompiledPattern::compile(name)) : s::nullopt;
      if (pat and bad_match_pattern(cmd, *pat, name)) {
        rc = 1;
        continue;
      }
      for (strv w : words) {
        if (pat ? not pat->matches(w) : w != name) continue;
        any = matched = true;
        if (on) Lexer::enable_reserved_word(w);
        else    Lexer::disable_reserved_word(w);
      }
      if (not any and not pat) {
        zwarnnamf(cmd, "no such hash table element: %s", name.c_str());
        rc = 1;
      }
    }
    // (With -m, patterns that match nothing at all are status 1, as zsh's
    // bin_enable.)
    return o.has('m') and not matched ? 1 : rc;
  }
  if ((o.has('a') or o.has('s')) and not o.has('f')) return enable_aliases(names, cmd, o, ctx, on);
  bool funcs = o.has('f');
  auto& set = funcs ? ctx.disabled_functions : ctx.disabled_builtins;
  vec<str> all;
  if (funcs) {
    for (const auto& [name, body] : ctx.functions) all.push_back(name);
    for (const auto& [name, _] : ctx.autoloads) all.push_back(name);
  } else {
    all = ctx.executor->builtin_names();
  }
  s::sort(all.begin(), all.end());
  if (names.empty()) {
    for (const auto& n : all)
      if (set.contains(n) != on) s::printf("%s\n", n.c_str());
    return 0;
  }
  int rc = 0;
  bool matched = false;
  for (const auto& name : names) {
    vec<str> hits;
    if (o.has('m')) {
      auto pat = CompiledPattern::compile(name);
      if (bad_match_pattern(cmd, pat, name)) {
        rc = 1;
        continue;
      }
      for (const auto& n : all)
        if (pat.matches(n)) hits.push_back(n);
      matched |= not hits.empty();
    } else if (s::binary_search(all.begin(), all.end(), name)) {
      hits.push_back(name);
    } else {
      zwarnnamf(cmd, "no such hash table element: %s", name.c_str());
      rc = 1;
    }
    for (const auto& h : hits) {
      if (on) set.erase(h);
      else    set.insert(h);
    }
  }
  return o.has('m') and not matched ? 1 : rc;
}

int builtin_enable(vec<str>& args, ExecContext& ctx)  { return enable_common(args, ctx, true); }
int builtin_disable(vec<str>& args, ExecContext& ctx) { return enable_common(args, ctx, false); }

}  // namespace jfsh
