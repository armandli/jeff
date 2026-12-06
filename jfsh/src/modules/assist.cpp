#include <jfsh/modules/assist.h>

#include <jfsh/core/aliases.h>
#include <jfsh/editor/editor.h>
#include <jfsh/editor/syntax.h>
#include <jfsh/editor/zle.h>
#include <jfsh/exec/executor.h>

// jfsh/highlight and jfsh/autosuggest (M16e): turn the editor's syntax
// highlighting and suggestions on, with the plugins' parameters set to
// their defaults where the user hasn't set them.

namespace jfsh {

namespace {

// Sets global `name` to `value` when it isn't set; an association that is
// gets the keys it lacks (zsh-syntax-highlighting's `: ${h[k]:=v}`).
void set_default(ParamTable& params, strv name, ParamValue value, s::uint32_t flags) {
  auto p = params.lookup(name);
  if (p and p->get().is_set()) {
    auto* have = p->get().hash_ptr();
    auto* want = s::get_if<umap<str, str>>(&value);
    if (have and want)
      for (auto& [k, v] : *want) have->try_emplace(k, s::move(v));
    return;
  }
  Param q;
  q.name  = str(name);
  q.value = s::move(value);
  q.flags = flags;
  params.put_global(s::move(q));
}

}  // namespace

void register_assist_modules(ModuleManager& mm) {
  mm.register_builtin_module("jfsh/highlight", [](ModuleFeatures& out, ExecContext& ctx) {
    if (not ctx.zle) return;
    Zle* zle = ctx.zle;
    umap<str, str> styles;
    for (auto [k, v] : syn_default_styles()) styles.emplace(k, v);
    set_default(ctx.params, "ZSH_HIGHLIGHT_STYLES", s::move(styles), PM_HASH);
    zle->highlight = true;
    out.on_unload = [zle] { zle->highlight = false; };
  });
  mm.register_builtin_module("jfsh/autosuggest", [](ModuleFeatures& out, ExecContext& ctx) {
    if (not ctx.zle) return;
    Zle* zle = ctx.zle;
    // zsh-autosuggestions' defaults.
    set_default(ctx.params, "ZSH_AUTOSUGGEST_HIGHLIGHT_STYLE", str("fg=8"), PM_SCALAR);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_STRATEGY", vec<str>{"history"}, PM_ARRAY);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_CLEAR_WIDGETS",
                vec<str>{"history-search-forward", "history-search-backward",
                         "history-beginning-search-forward", "history-beginning-search-backward",
                         "history-beginning-search-forward-end",
                         "history-beginning-search-backward-end",
                         "history-substring-search-up", "history-substring-search-down",
                         "up-line-or-beginning-search", "down-line-or-beginning-search",
                         "up-line-or-history", "down-line-or-history", "accept-line",
                         "copy-earlier-word"},
                PM_ARRAY);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_ACCEPT_WIDGETS",
                vec<str>{"forward-char", "end-of-line", "vi-forward-char", "vi-end-of-line",
                         "vi-add-eol"},
                PM_ARRAY);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_EXECUTE_WIDGETS", vec<str>{}, PM_ARRAY);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_PARTIAL_ACCEPT_WIDGETS",
                vec<str>{"forward-word", "emacs-forward-word", "vi-forward-word",
                         "vi-forward-word-end", "vi-forward-blank-word",
                         "vi-forward-blank-word-end", "vi-find-next-char",
                         "vi-find-next-char-skip"},
                PM_ARRAY);
    set_default(ctx.params, "ZSH_AUTOSUGGEST_IGNORE_WIDGETS",
                vec<str>{"orig-*", "beep", "run-help", "set-local-history", "which-command",
                         "yank", "yank-pop", "zle-*"},
                PM_ARRAY);
    static constexpr strv WIDGETS[] = {"accept", "execute", "clear", "fetch",
                                       "enable", "disable", "toggle"};
    for (strv w : WIDGETS)
      zle->module_widgets["autosuggest-" + str(w)] = {
        [w](Editor& ed) { return ed.autosuggest_widget(w); }, SuffixRule::Keep};
    zle->autosuggest        = true;
    zle->autosuggest_paused = false;
    out.on_unload = [zle] {
      for (strv w : WIDGETS) zle->module_widgets.erase("autosuggest-" + str(w));
      zle->autosuggest = false;
    };
  });
}

}  // namespace jfsh
