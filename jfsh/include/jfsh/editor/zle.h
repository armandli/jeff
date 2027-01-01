#ifndef JFSH_EDITOR_ZLE_H
#define JFSH_EDITOR_ZLE_H
// jfsh/editor/zle.h — the line editor's state that outlives one line:
// keymaps, user-defined widgets and the buffer stack.
//
// Mirrors zsh's zle_keymap.c and zle_thingy.c.  A keymap maps key
// sequences (raw bytes) to widget names or, for `bindkey -s`, to strings
// that are read as input again.  Keymaps are shared objects with one or
// more names: `main` is another name for `emacs` or `viins`.  `bindkey`,
// `zle` and `vared` work on this state, so a .jfshrc can set it up before
// the first prompt.

#include <array>
#include <cstdint>
#include <ctime>

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/param.h>
#include <jfsh/core/types.h>
#include <jfsh/editor/highlight.h>
#include <jfsh/editor/syntax.h>

namespace jfsh {

struct Editor;
struct CompletionEngine;

// What a widget does to an auto-removable suffix completion left before
// the cursor (zsh's ZLE_KEEPSUFFIX): removes it, keeps it, or keeps it
// and leaves it removable by the widget after.
enum class SuffixRule : s::uint8_t { Remove, Keep, Pending };

// A widget written in C++ by a loaded module.
struct ModuleWidget {
  func<bool(Editor&)> fn;
  SuffixRule          suffix = SuffixRule::Remove;
};

struct KeyBinding {
  str  widget;     // the widget to run, or
  str  macro;      // for bindkey -s, the keys to read instead
  bool is_macro = false;
};

struct Keymap {
  // Bound sequences, sorted by their bytes.
  s::map<str, KeyBinding> bindings;
  // The name it was created under (zsh's primary name), for `bindkey -lL`.
  str primary;

  const KeyBinding* lookup(strv seq) const;
  // Whether some binding is longer than `seq` and starts with it.
  bool is_prefix(strv seq) const;
  void bind(strv seq, str widget);
  void bind_macro(strv seq, str keys);
  void unbind(strv seq) { bindings.erase(str(seq)); }
  // The bindings in the order zsh's scankeymap visits them: each
  // sequence of several keys after the single keys up to its first byte.
  vec<const s::pair<const str, KeyBinding>*> scan() const;
};

// zsh's notation for keys, as bindkey reads them: ^X, ^?, \e, \M-x,
// \C-x, \n, \t, \NNN, \xNN and the like; format_key lists a sequence
// (in double quotes) as bindkey does.
str parse_key_notation(strv text);
str bind_text(strv seq);
str format_key(strv seq);

// A cut buffer: $CUTBUFFER, a kill-ring entry or a vi register.
struct CutBuffer {
  str  text;
  bool set   = false;
  bool lines = false;   // whole lines (vi's yy, dd)
};

// What the editor needs the rest of the shell for.
struct ZleHooks {
  // What call_function did: the status, -1 when there is no such
  // function; `error` when it ended in an error (cleared again).
  struct HookCall {
    int  status = 0;
    bool error  = false;
  };
  // What run_timed's functions did: put the line aside (sched -o) or exit.
  struct Timed {
    bool trashed = false;
    bool exiting = false;
  };

  // Runs the shell function `fn` for a user widget (zle -N), with $BUFFER,
  // $CURSOR, … set from `ed` and read back afterwards, and `args` as its
  // arguments.  Returns its status.
  func<int(Editor& ed, const str& widget, const str& fn, const vec<str>& args)> run_widget;
  // Runs a command line (edit-command-line's editor).
  func<int(const str& cmd)>                               run_command;
  // Around a trap run while `ed` reads (zsh's zlebeforetrap and
  // zleaftertrap): a parameter scope with $BUFFER and the others read-only.
  func<void(Editor& ed, bool begin)>                      trap_scope;
  // Expands a word as the shell would, its messages left out and with
  // NULL_GLOB (zsh's doexpansion: prefork, then globlist); null on an
  // error.
  func<opt<vec<str>>(const str& word)>                    expand_word;
  // Calls shell function `fn` with `args` as a hook (zsh's callhookfunc;
  // no editor parameters): a `zle -F` handler, the `zle -T tc` function.
  func<HookCall(const str& fn, const vec<str>& args)>     call_function;
  // Assigns scalar parameter `name` (zsh's setsparam): $ZLE_LINE_ABORTED.
  func<void(const str& name, const str& value)>           set_param;
  // The shell's last status ($?), read and set: reset-prompt shows the
  // one the line was started with (zsh's pre_zle_status).
  func<int()>                                             get_status;
  func<void(int)>                                         set_status;
  // zsh's spckword for spell-word: `word` corrected, or as it was; `cmd`
  // in command position, `lead` its `~`, `$` or `=` (else NUL).
  func<str(const str& word, bool cmd, char lead)>         spell_word;
  // zsh's timed functions (zsh/sched's checksched), run while the editor
  // waits for a key: when the next is due, and running those due.
  func<opt<s::time_t>()>                                  next_timed;
  func<Timed(Editor& ed)>                                 run_timed;
  // jfsh/highlight's questions about words (SyntaxEnv's): a command
  // word's kind, a global alias, an argument naming a file.
  func<Syn(const str& word)>                              command_kind;
  func<bool(const str& word)>                             global_alias;
  func<Syn(const str& word, bool last)>                   path_kind;
};

// zle -F: a descriptor watched while a line is read, and its handler.
struct FdWatch {
  str  func;
  int  fd     = -1;
  bool widget = false;   // -w: the handler is a widget
};

struct Zle {
  // Keymaps by name; aliases share the object.  The default ones are made
  // when first asked for: a shell that edits no line starts without them.
  umap<str, sptr<Keymap>>& keymaps();
  const umap<str, sptr<Keymap>>& keymaps() const { return const_cast<Zle*>(this)->keymaps(); }
  // zsh/complist is loaded: listings take $ZLS_COLORS's colours.
  bool complist = false;
  // User widgets (zle -N, zle -C): widget name → shell function.
  s::map<str, str>        user_widgets;
  // Completion widgets (zle -C): widget name → the builtin completion
  // widget whose behaviour they have.
  s::map<str, str>        comp_widgets;
  // zle -A: widget name → the widget it stands for (a builtin's `.name`).
  s::map<str, str>        widget_aliases;
  // Builtin widgets' names removed with zle -D (their `.name` stays).
  uset<str>               deleted_widgets;
  // Widgets written in C++ by a loaded module (zsh/deltochar): they act
  // as builtin widgets while the module is loaded.
  s::map<str, ModuleWidget> module_widgets;
  // push-line / push-input: lines to give back at the next prompt.
  vec<str>                buffer_stack;
  // The cut buffers, one set for every editor (the prompt's, vared's), as
  // zsh's globals: the one yank inserts ($CUTBUFFER), the kill ring
  // behind it (kring, $killring: 8 buffers, the newest first) and the
  // vi registers ("a-"z, "0 the last yank, "1-"9 the last deletions).
  CutBuffer               cut_buf;
  vec<CutBuffer>          kring;
  s::array<CutBuffer, 36> vibuf;
  // accept-and-hold and friends: the buffer and history position the
  // next prompt starts from.
  opt<str>                next_buffer;
  int                     next_hist_index = -1;
  // zsh's stackcs: where the cursor goes in the line taken back from the
  // buffer stack (push-line, accept-and-hold), -1 at its end.
  int                     stack_cs        = -1;
  // The terminal editors draw on (zsh's SHTTY/shout), opened by the shell
  // at startup; -1 for standard output.
  int                     tty_out         = -1;
  // set-local-history: the history widgets pass over the lines other
  // shells shared (zsh's hist_skip_flags with HIST_FOREIGN); for good.
  bool                    local_history   = false;
  // jfsh/highlight and jfsh/autosuggest are loaded (M16e: jfsh's own,
  // off by default); autosuggest-disable turns suggestions off until
  // autosuggest-enable.
  bool                    highlight          = false;
  bool                    autosuggest        = false;
  bool                    autosuggest_paused = false;
  // $LASTWIDGET and $KEYS when the last read ended, for the next
  // editor's.
  str                     last_widget;
  str                     last_keys;
  // zle -F handlers, in the order added (zsh's watch_fds).
  vec<FdWatch>            fd_watches;
  // zle -T tc: the function terminal capabilities go through, if any
  // (zsh's tcout_func_name).
  opt<str>                tc_function;
  // How colours are written: $zle_highlight's *_code: entries, which stay
  // once given (zsh's fg_bg_sequences).
  ColourCodes             colour_codes;
  // The last isearch match, in characters ($ISEARCHMATCH_START and _END,
  // zsh's isearch_startpos and isearch_endpos): kept from line to line.
  long                    isearch_start = 0;
  long                    isearch_end   = 0;

  ZleHooks                hooks;
  const ParamTable*       params     = nullptr;
  CompletionEngine*       completion = nullptr;
  Editor*                 active     = nullptr;   // the editor reading a line
  // What the interrupt key (VINTR) does in any editor (the prompt's,
  // vared's), as the shell's SIGINT handler would: true to end the read as
  // an interrupt; false to go on editing (INT ignored, or its trap ran).
  // A trap that broke the read leaves its status in `trap_break`.  Unset,
  // the key always interrupts.
  func<bool(Editor&)>     on_interrupt;
  // What a signal arriving while any editor reads does (traps, $TMOUT,
  // job notices), as Editor::set_wake's hook: true when it printed
  // something; `quit` to end the read because the shell exits.
  func<bool(Editor&, bool& quit)> on_wake;
  opt<int>                trap_break;

  sptr<Keymap> keymap(strv name) const;
  // The name a keymap is listed under (its primary name), for $KEYMAP.
  str keymap_name(const sptr<Keymap>& km) const;
  // Makes `new_name` another name for keymap `existing` (bindkey -e / -v
  // / -A); false for .safe or a keymap that doesn't exist.
  bool link(strv existing, strv new_name);
  void link_keymap(const sptr<Keymap>& km, strv name);
  // bindkey -D: drops the name.
  bool unlink(strv name);
  // zsh's scanprimaryname: another name of `km` (not main) becomes its
  // primary one, once that one has gone.
  void pick_primary(const sptr<Keymap>& km);
  // Creates keymap `name`, a copy of `from` (or empty).
  bool create(strv name, strv from);
  // Restores the default keymaps (bindkey -d).
  void reset();
  // Selects emacs or viins as `main`, as $VISUAL/$EDITOR or `vi` ask.
  void select_main(bool vi);

  // Resolves zle -A aliases; empty when `name` names no widget.
  str resolve_widget(strv name) const;
  bool is_widget(strv name) const { return not resolve_widget(name).empty(); }

  // Every widget name, sorted (zsh's thingytab: the builtins, their
  // `.names`, module, user and alias widgets).
  vec<str> widget_names() const;

  // The builtin widgets' names, sorted.
  static const vec<str>& builtin_widgets();
  static bool is_builtin_widget(strv name);

  str param(strv name) const {
    if (not params) return {};
    auto p = params->lookup(name);
    return (p and p->get().is_set()) ? p->get().scalar() : str{};
  }

private:
  umap<str, sptr<Keymap>> mKeymaps;
  bool                    mKeymapsMade = false;
  bool                    mMainIsVi    = false;   // until they are made
};

}  // namespace jfsh

#endif  // JFSH_EDITOR_ZLE_H
