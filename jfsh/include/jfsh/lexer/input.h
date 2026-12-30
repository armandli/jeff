#ifndef JFSH_LEXER_INPUT_H
#define JFSH_LEXER_INPUT_H
// jfsh/lexer/input.h — concrete InputSources for the lexer.
//
// Mirrors zsh's input.c.  StringInputSource backs `-c`, `eval`, scripts read
// into memory and tests; FileInputSource reads a stream incrementally.

#include <cstdio>

#include <functional>
#include <string>
#include <utility>

#include <jfsh/core/aliases.h>
#include <jfsh/lexer/lexer.h>

namespace jfsh {

struct StringInputSource : InputSource {
  explicit StringInputSource(str src, int start_line = 1)
    : mSrc{s::move(src)}, mPos{0}, mLine{start_line} {}

  int  next_char() override;
  void unget(int c) override;
  int  line() const noexcept override { return mLine; }
  s::size_t pos() const noexcept override { return mPos; }
  // Reading goes on at `to`, for a new Lexer; line() is not kept and lines
  // already passed to on_line() are not passed again.
  void seek(s::size_t to) noexcept { mPos = to; }

  // Where the text ends reading asks `fn` for more of it, a line to add, as
  // zsh's inputline does; false when there is none, which isn't asked again.
  // Between two commands forget_read() drops the text read and what is left
  // of the last line (an error's), and reading may ask for more again if a
  // stop() ended it.
  void on_more(func<bool(str&)> fn) { mOnMore = s::move(fn); }
  bool asks_more() const noexcept override { return mOnMore and not mEnded and not mStopped; }
  bool at_text_end() const noexcept override { return mPos >= mSrc.size(); }
  void stop() noexcept override { mStopped = true; }
  bool stopped() const noexcept override { return mStopped; }
  void end() noexcept { mEnded = true; }
  bool ended() const noexcept { return mEnded and at_text_end(); }
  void forget_read();

  // Calls `fn` with each line (and its newline) as reading first reaches
  // it, as zsh's inputline echoes input under VERBOSE.
  void on_line(func<void(strv)> fn) { mOnLine = s::move(fn); }

private:
  bool more();

  str               mSrc;
  func<void(strv)>  mOnLine;
  func<bool(str&)>  mOnMore;
  s::size_t         mPos;
  s::size_t         mSeen = 0;   // where the lines passed to mOnLine end
  int               mLine;
  bool              mEnded   = false;   // on_more's `fn` had no more
  bool              mStopped = false;
};

struct FileInputSource : InputSource {
  explicit FileInputSource(s::FILE* f, int start_line = 1)
    : mFile{f}, mLine{start_line} {}

  int  next_char() override;
  void unget(int c) override;
  int  line() const noexcept override { return mLine; }

private:
  s::FILE* mFile;
  int      mLine;
};

}  // namespace jfsh

#endif  // JFSH_LEXER_INPUT_H
