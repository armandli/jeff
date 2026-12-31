// Option and positional-parameter builtins: set, setopt, unsetopt,
// emulate, shift.
//
// dosetopt, emulate and the option listings in this file are derived from
// zsh 5.9's Src/options.c, bin_emulate from Src/builtin.c and the option
// parsing of `emulate` from parseopts in Src/init.c.  zsh's copyright and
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

#include <cerrno>
#include <cstdio>
#include <grp.h>
#include <pwd.h>
#include <unistd.h>

#include <algorithm>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/math.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/aliases.h>
#include <jfsh/core/warn.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>
#include <jfsh/modules/support.h>

namespace jfsh {

namespace {

// The real IDs as real, effective and saved ones.
int set_group_ids(gid_t gid) {
#ifdef __linux__
  return ::setresgid(gid, gid, gid);
#else
  return ::setregid(gid, gid);
#endif
}
int set_user_ids(uid_t uid) {
#ifdef __linux__
  return ::setresuid(uid, uid, uid);
#else
  return ::setreuid(uid, uid);
#endif
}

}  // namespace

bool drop_privileges() {
  constexpr strv CMD = "unsetopt";
  auto err = [] { return errno_text(errno); };
  uid_t uid = ::getuid(), orig_euid = ::geteuid();
  gid_t gid = ::getgid(), orig_egid = ::getegid();
  // The group first: once the user isn't privileged it can't be changed.
  if (set_group_ids(gid) != 0) {
    zwarnnam(CMD, "PRIVILEGED: can't drop privileges; failed to change group ID: " + err());
    return false;
  }
  bool failed = false;
  if (::geteuid() == 0) {
    struct passwd* pw = ::getpwuid(uid);
    if (not pw) {
      zwarnnam(CMD, "can't drop privileges; failed to get user information for uid "
                        + s::to_string(uid) + ": " + err());
      failed = true;
    } else if (::initgroups(pw->pw_name, static_cast<int>(gid)) != 0) {
      zwarnnam(CMD, "can't drop privileges; failed to set supplementary group list: " + err());
      return false;
    }
  } else if (uid != 0 and (::geteuid() != uid or orig_egid != ::getegid())) {
    zwarnnam(CMD, "PRIVILEGED: supplementary group list not changed due to lack of "
                  "permissions: EUID=" + s::to_string(::geteuid()));
    failed = true;
  }
  if (set_user_ids(uid) != 0) {
    zwarnnam(CMD, "PRIVILEGED: can't drop privileges; failed to change user ID: " + err());
    return false;
  }
  // Getting the old IDs back would mean they weren't given up.
  if (uid != 0 and orig_egid != ::getegid()
      and (::setgid(orig_egid) != -1 or ::setegid(orig_egid) != -1)) {
    zwarnnam(CMD, "PRIVILEGED: can't drop privileges; was able to restore the egid");
    return false;
  }
  if (uid != 0 and orig_euid != ::geteuid()
      and (::setuid(orig_euid) != -1 or ::seteuid(orig_euid) != -1)) {
    zwarnnam(CMD, "PRIVILEGED: can't drop privileges; was able to restore the euid");
    return false;
  }
  return not failed;
}

// zsh's dosetopt: sets option `idx` to `value` in `new_opts` (the live
// options or a copy of them).  False when it can't be changed: INTERACTIVE,
// SHINSTDIN and SINGLECOMMAND are the invocation's, MONITOR and ZLE need
// an interactive shell to be turned on, an interactive shell can't be made
// NO_EXEC nor a restricted one unrestricted, and EMACS and VI can't be set
// under a sticky emulation.  Setting one of those two unsets the other and
// picks its keymap.
bool dosetopt(OptIndex idx, bool value, OptionState& new_opts, ExecContext& ctx) {
  switch (idx) {
    case OPT_PRIVILEGED:
      if (not value and not drop_privileges()) return false;
      break;
    case OPT_RESTRICTED:
      if (ctx.opts.get(OPT_RESTRICTED)) return value;
      break;
    case OPT_EXEC:
      if (not value and ctx.opts.interactive()) return false;
      break;
    case OPT_INTERACTIVE: case OPT_SHINSTDIN: case OPT_SINGLECOMMAND:
      return new_opts.get(idx) == value;
    case OPT_ZLE: case OPT_MONITOR:
      if (value and new_opts.get(idx) != value and not ctx.opts.interactive()) return false;
      break;
    case OPT_EMACS: case OPT_VI:
      if (not value) break;
      if (ctx.sticky) return false;
      if (ctx.zle) ctx.zle->select_main(idx == OPT_VI);
      new_opts.unset(idx == OPT_EMACS ? OPT_VI : OPT_EMACS);
      break;
    default:
      break;
  }
  new_opts.assign(idx, value);
  return true;
}

namespace {

// The name an option is listed under: `noX` when X is on by default.
str display_name(const OptionInfo& info, const OptionState& opts) {
  return opts.default_of(info) ? "no" + str(info.name) : str(info.name);
}

// `set -o`, and setopt under KSH_OPTION_PRINT: every option, on or off,
// as zsh's ksh-style listing shows it.
void print_ksh_style(const OptionState& opts) {
  for (const auto& info : OPTION_INFO) {
    bool shown_on = opts.get(info.index) != opts.default_of(info);
    s::printf("%-22s%s\n", display_name(info, opts).c_str(), shown_on ? "on" : "off");
  }
}

// `set +o`: commands that restore the current options.
void print_restorable(const OptionState& opts) {
  for (const auto& info : OPTION_INFO) {
    bool shown_on = opts.get(info.index) != opts.default_of(info);
    s::printf("set %co %s\n", shown_on ? '-' : '+', display_name(info, opts).c_str());
  }
}

// Sets option `info` to `on` (already accounting for a `no` prefix).
bool set_option(strv cmd, const OptionInfo& info, bool on, ExecContext& ctx, strv shown) {
  if (dosetopt(info.index, on, ctx.opts, ctx)) return true;
  zwarnnamf(cmd, "can't change option: %.*s",
            static_cast<int>(shown.size()), shown.data());
  return false;
}

// A single-letter option: `set -e`, `setopt -x`.
bool set_letter(strv cmd, char c, bool on, ExecContext& ctx) {
  auto l = ctx.opts.letter(c);
  if (not l) {
    zwarnnamf(cmd, "bad option: -%c", c);
    return false;
  }
  char shown[3] = {'-', c, '\0'};
  return set_option(cmd, OPTION_INFO[l->index], on != l->negated, ctx, shown);
}

// A named option: `extendedglob`, `NO_EXTENDED_GLOB`.
bool set_named(strv cmd, strv name, bool on, ExecContext& ctx) {
  bool negated = false;
  auto info = OptionState::find(name, &negated);
  if (not info) {
    zwarnnamf(cmd, "no such option: %.*s", static_cast<int>(name.size()), name.data());
    return false;
  }
  return set_option(cmd, info->get(), on != negated, ctx, name);
}

// Every option whose name matches `pattern` (`setopt -m 'hist*'`), with
// zsh's normalization: case and underscores don't matter.
bool set_matching(strv cmd, strv pattern, bool on, ExecContext& ctx) {
  str pat;
  for (char c : pattern)
    if (c != '_') pat += static_cast<char>(s::tolower(static_cast<unsigned char>(c)));
  auto compiled = CompiledPattern::compile(pat);
  if (compiled.bad()) {
    builtin_error(cmd, "bad pattern: " + pat);
    return false;
  }
  // As zsh's setoption, the ones that can't be changed are passed over.
  for (const auto& info : OPTION_INFO)
    if (compiled.matches(info.name)) (void)dosetopt(info.index, on, ctx.opts, ctx);
  return true;
}

// setopt/unsetopt: `on` is what a plain name does.
int setopt_common(vec<str>& args, ExecContext& ctx, bool on) {
  strv cmd = args[0];
  // `setopt --` alone lists as `setopt` does (zsh 5.9).
  if (args.size() == 1 or (args.size() == 2 and args[1] == "--")) {
    if (ctx.opts.get(OPT_KSH_OPTION_PRINT)) {
      print_ksh_style(ctx.opts);
      return 0;
    }
    // The options whose state differs from the default (setopt), or the
    // ones that are as they are by default (unsetopt), in `no` form for
    // the ones on by default.
    for (const auto& info : OPTION_INFO) {
      bool differs = ctx.opts.get(info.index) != ctx.opts.default_of(info);
      if (differs == on) s::printf("%s\n", display_name(info, ctx.opts).c_str());
    }
    return 0;
  }
  int rc = 0;
  bool match = false;
  bool names = false;   // the options ended: the rest are names
  for (s::size_t i = 1; i < args.size(); ++i) {
    const str& a = args[i];
    if (a == "--") { match = false; continue; }
    // A lone `-` or `+` ends the options (zsh's bin_setopt makes it `--`).
    if (not names and (a == "-" or a == "+")) {
      names = true;
      continue;
    }
    if (not names and a.size() > 1 and (a[0] == '-' or a[0] == '+')) {
      bool flag_on = (a[0] == '-') == on;
      for (s::size_t k = 1; k < a.size(); ++k) {
        char c = a[k];
        // A `-` among the letters ends the options, the rest of the word
        // dropped (zsh's bin_setopt: `setopt --x` sets nothing).
        if (c == '-') {
          names = true;
          break;
        }
        if (c == 'm') { match = true; continue; }
        if (c == 'o') {
          if (i + 1 >= args.size())
            return builtin_error(cmd, "string expected after -o");
          if (not set_named(cmd, args[++i], flag_on, ctx)) rc = 1;
          break;
        }
        if (not set_letter(cmd, c, flag_on, ctx)) rc = 1;
      }
      continue;
    }
    bool ok = match ? set_matching(cmd, a, on, ctx) : set_named(cmd, a, on, ctx);
    if (not ok) rc = 1;
    if (not ok and match) break;   // (a bad pattern; zsh looks at no other)
  }
  return rc;
}

}  // namespace

int builtin_setopt(vec<str>& args, ExecContext& ctx)   { return setopt_common(args, ctx, true); }
int builtin_unsetopt(vec<str>& args, ExecContext& ctx) { return setopt_common(args, ctx, false); }

// set [±options] [±o name] [±A name] [-s] [--] [arg …]: with no arguments
// lists every parameter; otherwise sets options and, when arguments (or
// `--`) follow, the positional parameters (or with -A an array).
int builtin_set(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  // (What a listing shows: the set ones, and those TYPESET_TO_UNSET left
  // unset.)
  auto shown = [](const Param& p) { return p.is_set() or p.is_defaulted(); };
  // `set +` alone lists the names (zsh's hadplus with no option), then
  // empties the positional parameters as `set --` (below).
  if (args.size() == 2 and args[1] == "+")
    for (const Param* p : sorted_params(ctx.params, shown))
      s::printf("%s\n", shell_quote(p->name).c_str());
  if (args.size() == 1) {
    for (const Param* p : sorted_params(ctx.params, shown)) {
      // As printparamnode: the name alone for a hidden value, a mark or
      // one TYPESET_TO_UNSET left unset.
      if ((p->flags & (PM_HIDEVAL | PM_AUTOLOAD)) or p->is_defaulted())
        s::printf("%s\n", shell_quote(p->name).c_str());
      else s::printf("%s=%s\n", shell_quote(p->name).c_str(), param_value_text(*p).c_str());
    }
    return 0;
  }
  bool sort = false, reverse = false, positional_given = false, failed = false;
  bool plus_seen = false;   // zsh's hadplus
  opt<str> array_name;
  bool array_merge = false;
  s::size_t i = 1;
  for (; i < args.size() and not array_name; ++i) {
    const str& a = args[i];
    if (a == "--") { ++i; positional_given = true; break; }
    if (a == "-" or a == "+") {
      // `set -`: the end of the options, and (but under zsh emulation)
      // off with -x and -v, as in sh.
      if (ctx.opts.emulation() != OptionState::Emulation::ZSH) {
        ctx.opts.unset(OPT_XTRACE);
        ctx.opts.unset(OPT_VERBOSE);
      }
      ++i;
      positional_given = true;
      break;
    }
    if (a.size() < 2 or (a[0] != '-' and a[0] != '+')) break;
    bool on = a[0] == '-';
    plus_seen = plus_seen or not on;
    // A `-` among the letters ends the options, the rest of the word
    // dropped (zsh's bin_set: `set --x` is `set --`).
    bool ended = false;
    for (s::size_t k = 1; k < a.size(); ++k) {
      char c = a[k];
      if (c == '-') {
        ended = true;
        break;
      }
      if (c == 'o') {
        str name = a.substr(k + 1);
        if (name.empty()) {
          if (i + 1 >= args.size()) {
            // As printoptionstates(hadplus): a `+` anywhere asks for
            // the restorable form.  An earlier error still ends the line,
            // with status 0.
            if (plus_seen) print_restorable(ctx.opts);
            else           print_ksh_style(ctx.opts);
            if (failed) ctx.aborting = true;
            return 0;
          }
          name = args[++i];
        }
        if (not set_named(cmd, name, on, ctx)) failed = true;
        break;
      }
      if (c == 'A') {
        str name = a.substr(k + 1);
        if (name.empty()) {
          if (i + 1 >= args.size()) {
            // `set -A`: list the arrays (`set +A` their names).
            for (const Param* p : sorted_params(ctx.params,
                                                [](const Param& p) { return p.is_array(); })) {
              if (plus_seen) s::printf("%s\n", shell_quote(p->name).c_str());
              else           s::printf("%s=%s\n", shell_quote(p->name).c_str(),
                                       param_value_text(*p).c_str());
            }
            if (failed) ctx.aborting = true;
            return 0;
          }
          name = args[++i];
        }
        array_name  = name;
        array_merge = not on;
        break;
      }
      if (c == 's') { sort = true; reverse = not on; continue; }
      if (not set_letter(cmd, c, on, ctx)) failed = true;
    }
    if (ended) {
      ++i;
      positional_given = true;
      break;
    }
  }
  // As zsh's bin_set, whose errors are zerrnam's: the command line ends
  // (once every option was tried).
  if (failed) {
    ctx.aborting = true;
    return 1;
  }
  vec<str> rest(args.begin() + static_cast<s::ptrdiff_t>(i), args.end());
  if (rest.empty() and not positional_given and not array_name) return 0;
  if (sort) {
    s::sort(rest.begin(), rest.end());
    if (reverse) s::reverse(rest.begin(), rest.end());
  }
  if (array_name) {
    if (array_merge) {
      // `set +A name …`: replaces the first elements, keeps the rest.
      vec<str> old;
      if (auto p = ctx.params.lookup(*array_name); p and p->get().is_array()) old = p->get().array();
      for (s::size_t k = 0; k < rest.size(); ++k) {
        if (k < old.size()) old[k] = rest[k];
        else                old.push_back(rest[k]);
      }
      rest = s::move(old);
    }
    // zsh's setaparam fails as an assignment does: no builtin's name, and
    // the command line ends, but bin_set still returns 0.
    // (`set -A 2 …`: positional parameters.)
    bool digits = not array_name->empty()
              and array_name->find_first_not_of("0123456789") == str::npos;
    Assignment a;
    if (digits) a.elements = s::move(rest);
    auto r = digits ? set_array_value(ctx, *array_name, a)
                    : ctx.params.set_array(*array_name, s::move(rest));
    if (not r) ctx.assign_failed(r.error());
    return 0;
  }
  ctx.positional = s::move(rest);
  return 0;
}

namespace {

// What parse_emulate_options read: each option set, in option order (zsh's
// optlist), the command of `-c`, and the index of the first argument after.
struct EmulateArgs {
  vec<OptIndex> changed;
  opt<str>      cmd;
  s::size_t     next = 0;
};

// zsh's parseopts for a command's own options (`emulate MODE -o name -c
// cmd`): from args[first] on, the words that start with `-` or `+` set
// options in `new_opts`, single letters as the current options read them;
// `-c` takes the word after the options as the command.  A lone `-` or
// `+`, or `--`, ends the options.  Errors are reported; none for one that
// ends the command.
opt<EmulateArgs> parse_emulate_options(strv nam, const vec<str>& args, s::size_t first,
                                       OptionState& new_opts, ExecContext& ctx) {
  EmulateArgs res;
  s::size_t& i       = res.next;
  auto&      changed = res.changed;
  i = first;
  auto warn = [&](const str& msg) { builtin_error(nam, msg); };
  auto note = [&](OptIndex idx) {
    changed.insert(s::upper_bound(changed.begin(), changed.end(), idx), idx);
  };
  bool option_break = false;
  opt<str> cflag;   // the word from its `c` on, for the message
  while (not option_break and i < args.size()
         and (args[i].starts_with('-') or args[i].starts_with('+'))) {
    const str& word = args[i];
    str  a      = word.size() == 1 ? str("--") : word;
    bool action = word[0] == '-';
    for (s::size_t j = 1; j < a.size(); ++j) {
      char c = a[j];
      if (c == '-') {
        if (j + 1 == a.size()) {   // `--` (and `+-`, `-x-`): the end
          ++i;
          goto done;
        }
        warn("bad option string: '" + word + "'");
        return s::nullopt;
      }
      if (c == 'b' and not ctx.opts.get(OPT_SHOPTIONLETTERS)) {
        option_break = true;   // the options end with this word
      } else if (c == 'c') {
        cflag = a.substr(j);
      } else if (c == 'o') {
        str name = a.substr(j + 1);
        if (name.empty()) {
          if (++i >= args.size()) {
            warn("string expected after -o");
            return s::nullopt;
          }
          name = args[i];
        }
        bool negated = false;
        auto info = OptionState::find(name, &negated);
        if (not info) {
          warn("no such option: " + name);
          return s::nullopt;
        }
        OptIndex idx = info->get().index;
        bool keymap = idx == OPT_EMACS or idx == OPT_VI;
        if (keymap or not dosetopt(idx, action != negated, new_opts, ctx))
          warn("can't change option: " + name);
        else
          note(idx);
        break;
      } else if (s::isspace(static_cast<unsigned char>(c))) {
        if (a.find_first_not_of(" \t\n\v\f\r", j) != str::npos) {
          warn("bad option string: '" + word + "'");
          return s::nullopt;
        }
        break;
      } else {
        auto l = ctx.opts.letter(c);
        if (not l) {
          warn(str("bad option: -") + c);
          return s::nullopt;
        }
        if (not dosetopt(l->index, action != l->negated, new_opts, ctx))
          warn(str("can't change option: -") + c);
        else
          note(l->index);
      }
    }
    ++i;
  }
done:
  if (cflag) {
    if (i >= args.size()) {
      warn("string expected after -" + *cflag);
      return s::nullopt;
    }
    res.cmd = args[i++];
  }
  return res;
}

// zsh's list_emulate_options: each option an emulation sets (with -R every
// one but the special ones), on or `no`, as `opts` has it.
void list_emulate_options(const OptionState& opts, bool fully) {
  for (const auto& info : OPTION_INFO)
    if ((fully and not info.special) or info.emulate)
      s::printf("%s%s\n", opts.get(info.index) ? "" : "no", info.name);
}

const char* emulation_name(OptionState::Emulation e) {
  static const char* const NAMES[] = {"zsh", "sh", "ksh", "csh"};
  return NAMES[static_cast<int>(e)];
}

}  // namespace

// emulate [-lLR] [MODE [{+|-}flags …] [-c cmd]], as zsh's bin_emulate.  With
// no mode it prints the current one.  MODE alone switches to it (its
// emulation options, with -R every option but the special ones; -L makes
// that local to the function); -l lists those instead.  Options after the
// mode are set on top of it; with -c the command runs under all that, as
// `eval` runs it, which then goes back, and functions defined in it keep
// it (sticky emulation).
// zsh's installemulation: an emulation set inside a traced function
// (functions -t / -T) keeps XTRACE on.
static void keep_trace(const ExecContext& ctx, OptionState& opts) {
  if (ctx.funcstack.empty() or ctx.funcstack.back().kind != ExecContext::Frame::Function) return;
  auto f = ctx.functions.find(ctx.funcstack.back().name);
  if (f != ctx.functions.end() and (f->second->trace & (FN_TRACED | FN_TRACED_LOCAL)))
    opts.set(OPT_XTRACE);
}

int builtin_emulate(vec<str>& args, ExecContext& ctx) {
  strv nam = args[0];
  ZOps ops;
  int first = zsh_options(args, "lLR", 0, -1, ops);
  if (first < 0) return 1;
  bool opt_L = ops.isset('L'), opt_R = ops.isset('R'), opt_l = ops.isset('l');
  auto i = static_cast<s::size_t>(first);
  if (i >= args.size()) {
    if (opt_L or opt_R) return builtin_error(nam, "not enough arguments");
    s::printf("%s\n", emulation_name(ctx.opts.emulation()));
    return 0;
  }
  auto e = OptionState::emulation_named(args[i++]);

  if (i >= args.size()) {
    // As zsh's, -l lists what the emulation would set, but the emulation
    // is switched all the same.
    OptionState listed = ctx.opts;
    OptionState& target = opt_l ? listed : ctx.opts;
    target.apply_emulation(e, opt_R);
    keep_trace(ctx, target);
    if (opt_L) {
      target.set(OPT_LOCALOPTIONS);
      target.set(OPT_LOCALTRAPS);
      target.set(OPT_LOCALPATTERNS);
    }
    if (opt_l) {
      ctx.opts.set_emulation(e);
      list_emulate_options(listed, opt_R);
    } else {
      ctx.pattern_disables = 0;   // (zsh's clearpatterndisables)
    }
    return 0;
  }
  if (opt_l) return builtin_error(nam, "too many arguments for -l");

  OptionState new_opts = ctx.opts;
  new_opts.apply_emulation(e, opt_R);
  keep_trace(ctx, new_opts);
  auto parsed = parse_emulate_options(nam, args, i, new_opts, ctx);
  if (not parsed) return 1;
  if (parsed->next < args.size())
    return builtin_error(nam, "unknown argument " + args[parsed->next]);
  const opt<str>& cmd = parsed->cmd;
  // Every emulation starts without `disable -p`.
  auto saved_disables = s::exchange(ctx.pattern_disables, 0);
  if (not cmd) {
    ctx.opts = s::move(new_opts);
    if (opt_L) {
      ctx.opts.set(OPT_LOCALOPTIONS);
      ctx.opts.set(OPT_LOCALTRAPS);
      ctx.opts.set(OPT_LOCALPATTERNS);
    }
    return 0;
  }
  if (opt_L) {
    ctx.pattern_disables = saved_disables;
    return builtin_error(nam, "option -L incompatible with -c");
  }

  // The command runs with the new options and, for the functions it
  // defines, the sticky emulation: the mode, -R and the options set here.
  auto sticky = s::make_shared<StickyEmulation>();
  sticky->emulation = e;
  sticky->fully     = opt_R;
  for (OptIndex idx : parsed->changed)
    (new_opts.get(idx) ? sticky->on : sticky->off).push_back(idx);
  OptionState saved_opts   = s::exchange(ctx.opts, s::move(new_opts));
  auto        saved_sticky = s::exchange(ctx.sticky, s::move(sticky));
  vec<str> eval_args{"eval", *cmd};
  int rc = builtin_eval(eval_args, ctx);
  ctx.sticky = s::move(saved_sticky);
  ctx.opts   = s::move(saved_opts);
  ctx.pattern_disables = saved_disables;
  return rc;
}

// getopts optstring name [arg …]: the next option of the args (or the
// positional parameters) into `name`, as zsh's bin_getopts: `$OPTIND` is
// the argument being read, a position inside it is kept for clustered
// options; `+x` gives `+x`.  A leading `:` in optstring reports errors
// through `name` (`?`, `:`) and $OPTARG instead of a message.
int builtin_getopts(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  if (args.size() < 3) return builtin_error(cmd, "not enough arguments");
  strv optstr = args[1];
  const str& var = args[2];
  bool quiet = not optstr.empty() and optstr[0] == ':';
  if (quiet) optstr.remove_prefix(1);
  vec<str> words = args.size() > 3 ? vec<str>(args.begin() + 3, args.end()) : ctx.positional;
  if (ctx.optind < 1) {
    ctx.optind  = 1;
    ctx.optcind = 0;
  }
  auto arg = [&](s::int64_t i) -> const str* {
    return i >= 1 and static_cast<s::size_t>(i) <= words.size()
               ? &words[static_cast<s::size_t>(i - 1)] : nullptr;
  };
  const str* word = arg(ctx.optind);
  if (not word or word->empty()) return 1;
  if (ctx.optcind >= word->size()) {
    ctx.optcind = 0;
    if (not arg(ctx.optind++)) return 1;
    word = arg(ctx.optind);
    if (not word) return 1;
  }
  if (ctx.optcind == 0) {
    if (word->size() < 2 or ((*word)[0] != '-' and (*word)[0] != '+')) return 1;
    if (*word == "--") {
      ++ctx.optind;
      return 1;
    }
    ++ctx.optcind;
  }
  char ch = (*word)[ctx.optcind++];
  str opt = (*word)[0] == '+' ? str{'+', ch} : str(1, ch);
  // A failed assignment (a caller's private name) is zsh's zerr: the line ends.
  bool set_failed = false;
  bool plain = is_identifier(var, ctx.opts.wide_idents());
  // (zsh's setsparam: `name` may have a subscript, and must be an
  // identifier.)
  auto set = [&](str v) {
    if (plain) {
      ctx.params.check_warn(var, "scalar");
      if (auto r = ctx.params.set_scalar(var, s::move(v)); not r) {
        ctx.assign_failed(r.error(), true);
        set_failed = true;
      }
    } else if (not ctx.executor->assign_var(var, s::move(v), true)) {
      ctx.abort_line = true;
      set_failed = true;
    }
  };
  auto fail = [&](char kind) {
    // Under POSIX_BUILTINS $OPTIND moves on to the next word, should the
    // caller go on (zsh's bin_getopts).
    if (ctx.opts.get(OPT_POSIXBUILTINS)) {
      ctx.optcind = 0;
      ++ctx.optind;
    }
    set(quiet ? str(1, kind) : str("?"));
    if (set_failed) return 0;   // the line ends; the builtin's status stands
    if (quiet) {
      ctx.optarg = opt;
    } else {
      // zsh's zwarn: not named by the builtin.
      str shown{(*word)[0] == '+' ? '+' : '-', ch};
      zwarn(kind == '?' ? "bad option: " + shown
                        : "argument expected after " + shown + " option");
      ctx.optarg.clear();
    }
    return 0;
  };
  auto at = optstr.find(ch);
  if (ch == ':' or at == strv::npos) return fail('?');
  if (at + 1 < optstr.size() and optstr[at + 1] == ':') {
    if (ctx.optcind == word->size()) {
      const str* next = arg(ctx.optind + 1);
      if (not next) return fail(':');
      ctx.optarg = *next;
      ++ctx.optind;
    } else {
      ctx.optarg = word->substr(ctx.optcind);
    }
    ctx.optcind = 0;
    ++ctx.optind;
  } else {
    ctx.optarg.clear();
  }
  set(opt);
  return 0;
}

// shift [-p] [n] [array …]: drops the first n positional parameters (or
// array elements); -p drops the last ones.
int builtin_shift(vec<str>& args, ExecContext& ctx) {
  strv cmd = args[0];
  bool from_end = false;
  s::size_t i = 1;
  if (i < args.size() and args[i] == "-p") { from_end = true; ++i; }
  if (i < args.size() and args[i] == "--") ++i;
  s::int64_t n = 1;
  // The count, unless the word names an array (`shift arr`).
  auto names_array = [&](const str& w) {
    auto p = ctx.params.lookup(w);
    return is_identifier(w, ctx.opts.wide_idents()) and p and p->get().is_array();
  };
  if (i < args.size() and not names_array(args[i])) {
    auto v = arith_eval(args[i], ctx.params, math_options(ctx),
                        &ctx.modules.math_funcs());
    // zsh's zerr in mathevali: no `shift:`, and the line ends.
    if (not v) {
      zwarn(v.error());
      ctx.aborting = ctx.abort_line = true;
      return 1;
    }
    n = *v;
    ++i;
  }
  if (n < 0) return builtin_error(cmd, "argument to shift must be non-negative");
  auto drop = [&](vec<str>& v) -> bool {
    if (static_cast<s::size_t>(n) > v.size()) {
      builtin_error(cmd, "shift count must be <= $#");
      return false;
    }
    if (from_end) v.erase(v.end() - n, v.end());
    else          v.erase(v.begin(), v.begin() + n);
    return true;
  };
  if (i >= args.size()) return drop(ctx.positional) ? 0 : 1;
  for (; i < args.size(); ++i) {
    auto p = ctx.params.lookup(args[i]);
    if (not p or not p->get().is_array()) continue;
    auto v = p->get().array();
    if (not drop(v)) return 1;
    if (auto r = ctx.params.set_array(args[i], s::move(v)); not r)
      return builtin_error(cmd, r.error().message);
  }
  return 0;
}

}  // namespace jfsh
