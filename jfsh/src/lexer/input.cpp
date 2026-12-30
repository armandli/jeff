#include <jfsh/lexer/input.h>

#include <cstdio>

#include <algorithm>
#include <string>

#include <jfsh/core/aliases.h>

namespace jfsh {

bool StringInputSource::more() {
  if (not asks_more()) return false;
  if (mOnMore(mSrc) and mPos < mSrc.size()) return true;
  mEnded = true;
  return false;
}

void StringInputSource::forget_read() {
  mLine += static_cast<int>(s::count(mSrc.begin() + static_cast<s::ptrdiff_t>(mPos), mSrc.end(),
                                     '\n'));
  mSrc.clear();
  mPos = mSeen = 0;
  mStopped = false;
}

int StringInputSource::next_char() {
  if (mPos >= mSrc.size() and not more()) return -1;
  if (mOnLine and mPos >= mSeen) {
    s::size_t nl = mSrc.find('\n', mPos);
    mSeen = nl == str::npos ? mSrc.size() : nl + 1;
    mOnLine(strv(mSrc).substr(mPos, mSeen - mPos));
  }
  int c = static_cast<unsigned char>(mSrc[mPos++]);
  if (c == '\n') ++mLine;
  return c;
}

// The lexer ungets whatever it peeked, including -1 at EOF; only real
// characters may move the position back.
void StringInputSource::unget(int c) {
  if (c == -1 or mPos == 0) return;
  --mPos;
  if (c == '\n' and mLine > 1) --mLine;
}

int FileInputSource::next_char() {
  int c = s::fgetc(mFile);
  if (c == '\n') ++mLine;
  return c;
}

void FileInputSource::unget(int c) {
  if (c == EOF) return;
  s::ungetc(c, mFile);
  if (c == '\n' and mLine > 1) --mLine;
}

}  // namespace jfsh
