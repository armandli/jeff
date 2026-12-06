#include <jfsh/editor/editor.h>

#include <algorithm>
#include <array>

#include <jfsh/core/aliases.h>
#include <jfsh/core/utf8.h>
#include <jfsh/glob/glob.h>

// jfsh/highlight and jfsh/autosuggest (M16e): jfsh's own syntax
// highlighting and suggestions, off until their modules are loaded.  zsh
// has neither; they follow zsh-syntax-highlighting's main highlighter
// ($ZSH_HIGHLIGHT_STYLES) and zsh-autosuggestions ($ZSH_AUTOSUGGEST_*),
// and show through $region_highlight and $POSTDISPLAY as those plugins'
// do, entries tagged with their own memo so others are left alone.

namespace jfsh {

namespace {

constexpr strv HIGHLIGHT_MEMO = "jfsh-highlight";
constexpr strv SUGGEST_MEMO   = "jfsh-autosuggest";

// What zsh-autosuggestions does around a widget, by the lists its name
// is in ($ZSH_AUTOSUGGEST_*_WIDGETS), in its order.
enum class Role : int { Modify, Ignore, Clear, Accept, Execute, PartialAccept };

const Param* param_of(const ParamTable* params, strv name) {
  if (not params) return nullptr;
  auto p = params->lookup(name);
  return p and p->get().is_set() ? &p->get() : nullptr;
}

// A word list: an array parameter's elements, or a scalar's words.
vec<str> split_words(strv text) {
  vec<str> out;
  for (s::size_t i = 0; i < text.size();) {
    while (i < text.size() and (text[i] == ' ' or text[i] == '\t')) ++i;
    s::size_t j = i;
    while (j < text.size() and text[j] != ' ' and text[j] != '\t') ++j;
    if (j > i) out.emplace_back(text.substr(i, j - i));
    i = j;
  }
  return out;
}

// A compiled pattern, kept while its text stays the same (shared, so one
// in use outlives the cache emptied for new ones).
sptr<const CompiledPattern> pattern(strv text) {
  static umap<str, sptr<const CompiledPattern>> cache;
  auto it = cache.find(str(text));
  if (it == cache.end()) {
    if (cache.size() > 64) cache.clear();
    auto pat = s::make_shared<const CompiledPattern>(CompiledPattern::compile(text, false, true));
    it = cache.emplace(str(text), s::move(pat)).first;
  }
  return it->second;
}

bool listed(const ParamTable* params, strv name, strv widget) {
  const Param* p = param_of(params, name);
  if (not p) return false;
  auto match = [&](const str& pat) {
    return pat == widget
        or (pat.find_first_of("*?[\\") != str::npos and pattern(pat)->matches(widget));
  };
  if (p->is_array()) return s::any_of(p->array_ref().begin(), p->array_ref().end(), match);
  vec<str> words = split_words(p->scalar());
  return s::any_of(words.begin(), words.end(), match);
}

Role role_of(const ParamTable* params, strv widget) {
  // (Its own widgets, `.name` and `_name` ones are left alone.)
  if (widget.starts_with('.') or widget.starts_with('_') or widget.starts_with("autosuggest-")
      or listed(params, "ZSH_AUTOSUGGEST_IGNORE_WIDGETS", widget))
    return Role::Ignore;
  if (listed(params, "ZSH_AUTOSUGGEST_CLEAR_WIDGETS", widget))          return Role::Clear;
  if (listed(params, "ZSH_AUTOSUGGEST_ACCEPT_WIDGETS", widget))         return Role::Accept;
  if (listed(params, "ZSH_AUTOSUGGEST_EXECUTE_WIDGETS", widget))        return Role::Execute;
  if (listed(params, "ZSH_AUTOSUGGEST_PARTIAL_ACCEPT_WIDGETS", widget)) return Role::PartialAccept;
  return Role::Modify;
}

// A pattern parameter's pattern, compiled; null when unset or empty.
sptr<const CompiledPattern> pattern_param(const ParamTable* params, strv name) {
  const Param* p = param_of(params, name);
  if (not p) return nullptr;
  str text = p->scalar();
  return text.empty() ? nullptr : pattern(text);
}

}  // namespace

void Editor::assist_refresh() {
  auto& rh = mRegionHighlights;
  s::erase_if(rh, [](const RegionHighlight& r) {
    return r.memo and (*r.memo == HIGHLIGHT_MEMO or *r.memo == SUGGEST_MEMO);
  });
  if (mVared or (not mZle.highlight and mSuggestion.empty())) return;
  // Byte offsets in the buffer to characters ($region_highlight's).
  vec<s::uint32_t> chars;
  bool ascii = s::all_of(mBuf.text.begin(), mBuf.text.end(),
                         [](char c) { return static_cast<unsigned char>(c) < 0x80; });
  auto char_at = [&](s::size_t byte) -> int {
    if (ascii) return static_cast<int>(byte);
    if (chars.empty()) {
      chars.resize(mBuf.text.size() + 1);
      s::uint32_t n = 0;
      for (s::size_t i = 0; i < mBuf.text.size(); ++i) {
        chars[i] = n;
        if ((static_cast<unsigned char>(mBuf.text[i]) & 0xc0) != 0x80) ++n;
      }
      chars[mBuf.text.size()] = n;
    }
    return static_cast<int>(chars[s::min(byte, chars.size() - 1)]);
  };
  // A style by its $ZSH_HIGHLIGHT_STYLES key, or the one it falls back to.
  const Param* styles = param_of(mZle.params, "ZSH_HIGHLIGHT_STYLES");
  s::array<opt<zattr>, static_cast<s::size_t>(Syn::Count)> cache;
  auto style = [&](Syn kind) {
    auto& c = cache[static_cast<s::size_t>(kind)];
    if (c) return *c;
    zattr atr = 0;
    if (styles and styles->is_hash()) {
      const auto& h = styles->hash_ref();
      for (Syn k = kind; k != Syn::Default; k = syn_fallback(k)) {
        if (auto it = h.find(str(syn_key(k))); it != h.end()) {
          atr = match_highlight(it->second).atr;
          break;
        }
      }
    }
    c = atr;
    return atr;
  };

  if (mZle.highlight) {
    // With the lines of the command read so far before it ($PREBUFFER), so
    // an open quote or loop goes on.
    str text = mPrebuffer + mBuf.text;
    SyntaxEnv env;
    env.command_kind = mZle.hooks.command_kind;
    env.global_alias = mZle.hooks.global_alias;
    env.path_kind    = mZle.hooks.path_kind;
    env.opts         = &mOpts;
    const auto& spans = mSyntax.highlight(text, env);
    const s::size_t pre = mPrebuffer.size();
    vec<RegionHighlight> ours;
    ours.reserve(spans.size());
    for (const SynSpan& sp : spans) {
      if (sp.end <= pre) continue;
      zattr atr = style(sp.kind);
      if (atr == 0) continue;
      RegionHighlight r;
      r.start = char_at(s::max<s::size_t>(sp.start, pre) - pre);
      r.end   = char_at(sp.end - pre);
      r.atr   = atr;
      r.memo  = str(HIGHLIGHT_MEMO);
      ours.push_back(s::move(r));
    }
    // (Before the others: what widgets add shows over them.)
    rh.insert(rh.begin(), s::make_move_iterator(ours.begin()), s::make_move_iterator(ours.end()));
  }
  if (not mSuggestion.empty() and mPostdisplay == mSuggestion) {
    const Param* p = param_of(mZle.params, "ZSH_AUTOSUGGEST_HIGHLIGHT_STYLE");
    zattr atr = match_highlight(p ? p->scalar() : str("fg=8")).atr;
    if (atr != 0) {
      RegionHighlight r;
      r.start = char_at(mBuf.text.size());
      r.end   = r.start + static_cast<int>(char_count(mSuggestion));
      r.atr   = atr;
      r.memo  = str(SUGGEST_MEMO);
      rh.push_back(s::move(r));
    }
  }
}

void Editor::set_suggestion(str text) {
  // (Not over a $POSTDISPLAY a widget set.)
  if (not mPostdisplay.empty() and mPostdisplay != mSuggestion) return;
  mSuggestion  = s::move(text);
  mPostdisplay = mSuggestion;
}

void Editor::clear_suggestion() {
  if (mSuggestion.empty()) return;
  if (mPostdisplay == mSuggestion) mPostdisplay.clear();
  mSuggestion.clear();
}

// zsh-autosuggestions' fetch: the strategies in $ZSH_AUTOSUGGEST_STRATEGY
// in turn, the first that finds a line starting with the buffer giving
// the rest of it.
void Editor::fetch_suggestion() {
  clear_suggestion();
  const str& buf = mBuf.text;
  if (buf.empty() or mMenuActive or mZle.autosuggest_paused) return;
  const ParamTable* params = mZle.params;
  if (const Param* max = param_of(params, "ZSH_AUTOSUGGEST_BUFFER_MAX_SIZE"); max) {
    str m = max->scalar();
    if (not m.empty() and static_cast<long>(char_count(buf)) > s::strtol(m.c_str(), nullptr, 10))
      return;
  }
  vec<str> strategies{"history"};
  if (const Param* p = param_of(params, "ZSH_AUTOSUGGEST_STRATEGY"))
    strategies = p->is_array() ? p->array() : split_words(p->scalar());
  const auto& hist = mHist.entries();
  auto ignore = pattern_param(params, "ZSH_AUTOSUGGEST_HISTORY_IGNORE");
  auto ignored = [&](const str& line) { return ignore and ignore->matches(line); };
  for (const auto& strategy : strategies) {
    opt<str> full;
    if (strategy == "history") {
      // The newest history line starting with the buffer.
      for (auto it = hist.rbegin(); it != hist.rend(); ++it) {
        if (it->text.starts_with(buf) and not ignored(it->text)) {
          full = it->text;
          break;
        }
      }
    } else if (strategy == "match_prev_cmd") {
      // Among the newest 200 lines starting with the buffer, the first
      // whose line before was the last command run; else the newest.
      int n = 0;
      for (s::size_t i = hist.size(); i-- > 0 and n < 200;) {
        if (not hist[i].text.starts_with(buf) or ignored(hist[i].text)) continue;
        if (not full) full = hist[i].text;
        ++n;
        if (i == 0) break;
        if (hist[i - 1].text == hist.back().text) {
          full = hist[i].text;
          break;
        }
      }
    } else if (strategy == "completion") {
      auto skip = pattern_param(params, "ZSH_AUTOSUGGEST_COMPLETION_IGNORE");
      if (not skip or not skip->matches(buf)) full = completion_suggestion();
    }
    if (full and full->starts_with(buf)) {
      set_suggestion(full->substr(buf.size()));
      return;
    }
  }
}

bool Editor::run_key_widget(const str& name) {
  if (not mZle.autosuggest or mVared) return run_widget(name);
  // (A $POSTDISPLAY set by a widget since isn't the suggestion.)
  if (mPostdisplay != mSuggestion) mSuggestion.clear();
  // Where the cursor is at the end: on the last character in vicmd.
  auto at_end = [&] {
    s::size_t end = mBuf.text.size();
    if (in_vicmd() and end > 0) end = prev_char(mBuf.text, end);
    return mBuf.cursor == end;
  };
  // The suggestion put in the line, a change of its own for undo.
  auto take = [&] {
    UndoSpot before{mBuf.text, mBuf.cursor};
    str text = s::exchange(mSuggestion, {});
    mPostdisplay.clear();
    bool spaced = mBuf.spaced;
    mBuf.insert_at(mBuf.text.size(), text);
    mBuf.spaced = spaced;
    mUndo.push_back(diff_change(before.text, mBuf.text, before.cursor, before.cursor));
    mUndo.back().hist = mHistIndex;
    mRedo.clear();
  };
  switch (role_of(mZle.params, name)) {
    case Role::Ignore:
      return run_widget(name);

    case Role::Clear:
      clear_suggestion();
      return run_widget(name);

    case Role::Accept: {
      if (mSuggestion.empty() or not at_end()) return run_widget(name);
      take();
      bool ok = run_widget(name);
      mBuf.cursor = mBuf.text.size();
      if (in_vicmd() and mBuf.cursor > 0) mBuf.cursor = prev_char(mBuf.text, mBuf.cursor);
      return ok;
    }

    case Role::Execute:
      if (not mSuggestion.empty()) take();
      return run_widget(name);

    case Role::PartialAccept: {
      if (mSuggestion.empty()) return run_widget(name);
      str orig = mBuf.text;
      s::size_t orig_cursor = mBuf.cursor;
      str sugg = s::exchange(mSuggestion, {});
      mPostdisplay.clear();
      bool spaced = mBuf.spaced;
      mBuf.insert_at(mBuf.text.size(), sugg);
      mBuf.spaced = spaced;
      bool ok = run_widget(name);
      s::size_t loc = mBuf.cursor;
      if (in_vicmd() and loc < mBuf.text.size()) loc = next_char(mBuf.text, loc);
      bool same = mBuf.text.size() == orig.size() + sugg.size()
              and strv(mBuf.text).starts_with(orig) and strv(mBuf.text).ends_with(sugg);
      if (same and loc > orig.size()) {
        // Up to the cursor goes in; the rest is still suggested.
        str rest = mBuf.text.substr(loc);
        mBuf.erase(loc, mBuf.text.size() - loc);
        mBuf.spaced = spaced;
        mUndo.push_back(diff_change(orig, mBuf.text, orig_cursor, orig_cursor));
        mUndo.back().hist = mHistIndex;
        mRedo.clear();
        set_suggestion(s::move(rest));
      } else if (same) {
        mBuf.erase(orig.size(), sugg.size());
        mBuf.spaced = spaced;
        mBuf.cursor = s::min(mBuf.cursor, mBuf.text.size());
        set_suggestion(s::move(sugg));
      }
      return ok;
    }

    default: {   // Role::Modify
      str orig = mBuf.text;
      str orig_sugg = mSuggestion;
      clear_suggestion();
      bool ok = run_widget(name);
      if (mDone) return ok;
      // A line left alone, or typed as the suggestion goes on, shows the rest
      // of it; with more keys to read straight away (pushed back) nothing is
      // looked up yet.
      if (strv(mBuf.text).starts_with(orig)
          and strv(orig_sugg).starts_with(strv(mBuf.text).substr(orig.size()))) {
        set_suggestion(orig_sugg.substr(mBuf.text.size() - orig.size()));
        return ok;
      }
      if (not mPending.empty()) return ok;
      if (not mBuf.text.empty()) fetch_suggestion();
      return ok;
    }
  }
}

bool Editor::autosuggest_widget(strv which) {
  if (which == "accept") {
    if (mSuggestion.empty() or mPostdisplay != mSuggestion) return true;
    s::size_t end = mBuf.text.size();
    if (in_vicmd() and end > 0) end = prev_char(mBuf.text, end);
    if (mBuf.cursor != end) return true;
    str text = s::exchange(mSuggestion, {});
    mPostdisplay.clear();
    mBuf.insert_at(mBuf.text.size(), text);
    mBuf.cursor = mBuf.text.size();
    if (in_vicmd() and mBuf.cursor > 0) mBuf.cursor = prev_char(mBuf.text, mBuf.cursor);
    return true;
  }
  if (which == "execute") {
    if (not mSuggestion.empty() and mPostdisplay == mSuggestion) {
      str text = s::exchange(mSuggestion, {});
      mPostdisplay.clear();
      mBuf.insert_at(mBuf.text.size(), text);
    }
    return run_widget("accept-line");
  }
  if (which == "clear") {
    clear_suggestion();
  } else if (which == "fetch") {
    fetch_suggestion();
  } else if (which == "disable") {
    mZle.autosuggest_paused = true;
    clear_suggestion();
  } else if (which == "enable") {
    mZle.autosuggest_paused = false;
    fetch_suggestion();
  } else if (which == "toggle") {
    return autosuggest_widget(mZle.autosuggest_paused ? "enable" : "disable");
  }
  return true;
}

}  // namespace jfsh
