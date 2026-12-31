// `.zwc` wordcode files and the zcompile builtin.
//
// Derived from zsh 5.9's dump file code in Src/parse.c (bin_zcompile,
// load_dump_header, write_dump, build_dump, cur_add_func, build_cur_dump,
// try_dump_file, try_source_file, check_dump_file).  zsh's copyright and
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

#include <jfsh/exec/zwc.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <utility>

#include <jfsh/builtins/builtins.h>
#include <jfsh/builtins/util.h>
#include <jfsh/core/read_file.h>
#include <jfsh/core/warn.h>
#include <jfsh/exec/executor.h>
#include <jfsh/glob/glob.h>

#ifndef JFSH_VERSION
#define JFSH_VERSION "0"
#endif
#ifndef JFSH_ZWC_HASH
#define JFSH_ZWC_HASH "0"
#endif

namespace jfsh {

namespace {

constexpr s::size_t   FD_PRELEN  = 12;
constexpr WordCode    FD_MAGIC   = 0x04050607;
constexpr WordCode    FD_OMAGIC  = 0x07060504;
constexpr unsigned    FDF_MAP    = 1;
constexpr s::size_t   FD_MINMAP  = 4096;
constexpr s::size_t   FD_VERSION_LEN = (FD_PRELEN - 2) * sizeof(WordCode);
constexpr s::size_t   FDHEAD_WORDS   = 6;   // start len npats strs hlen flags
// A serialized program's head: words, strings, line_base, flags, checksum.
constexpr s::size_t   BODY_HEAD_WORDS = 5;
constexpr WordCode    BODY_REDIR_BODY = 1;
constexpr WordCode    BODY_SH_GLOB    = 2;
constexpr WordCode    BODY_UNCOMMENTED = 4;
constexpr WordCode    BODY_LITERAL_BRACES = 8;
// Compound commands nested deeper than this in a file's program are
// refused (a damaged file mustn't run the verifier out of stack); jfsh
// itself runs out of stack from a source nested some 4000 deep.  zcompile
// doesn't write what would be refused.
constexpr int         MAX_NESTING = 2500;

// read_header's "invalid zwc file" (the other failure is a version).
struct Invalid {};

// Closes an fd when it goes.
struct OpenFd {
  explicit OpenFd(int f) noexcept : fd(f) {}
  ~OpenFd() { if (fd >= 0) ::close(fd); }
  OpenFd(const OpenFd&) = delete;
  OpenFd& operator=(const OpenFd&) = delete;

  int fd;
};

// Reads exactly n bytes at offset `at`; false on a short read.
bool read_at(int fd, void* buf, s::size_t n, s::uint64_t at) {
  auto* p = static_cast<char*>(buf);
  while (n > 0) {
    ssize_t got = ::pread(fd, p, n, static_cast<off_t>(at));
    if (got < 0 and errno == EINTR) continue;
    if (got <= 0) return false;
    p += got;
    at += static_cast<s::uint64_t>(got);
    n -= static_cast<s::size_t>(got);
  }
  return true;
}

bool write_all(int fd, const void* buf, s::size_t n) {
  const auto* p = static_cast<const char*>(buf);
  while (n > 0) {
    ssize_t put = ::write(fd, p, n);
    if (put < 0 and errno == EINTR) continue;
    if (put <= 0) return false;
    p += put;
    n -= static_cast<s::size_t>(put);
  }
  return true;
}

constexpr WordCode FNV_BASIS = 2166136261u;

// FNV-1a over the bytes, from `h`: catches a file that was cut short,
// overwritten or bit-flipped since zcompile wrote it.
WordCode checksum(const char* data, s::size_t n, WordCode h = FNV_BASIS) noexcept {
  for (s::size_t i = 0; i < n; ++i) {
    h ^= static_cast<unsigned char>(data[i]);
    h *= 16777619u;
  }
  return h;
}

// The checksum of a serialized program, its own word taken as 0.
WordCode body_checksum(const char* data, s::size_t n) noexcept {
  constexpr s::size_t AT = 4 * sizeof(WordCode);
  constexpr char ZERO[sizeof(WordCode)] = {};
  WordCode h = checksum(data, AT);
  h = checksum(ZERO, sizeof ZERO, h);
  return checksum(data + AT + sizeof ZERO, n - AT - sizeof ZERO, h);
}

void put_word(vec<char>& out, WordCode w) {
  char b[sizeof w];
  s::memcpy(b, &w, sizeof w);
  out.insert(out.end(), b, b + sizeof w);
}

WordCode get_word(const char* p) noexcept {
  WordCode w;
  s::memcpy(&w, p, sizeof w);
  return w;
}

bool has_zwc_ext(strv name) noexcept { return name.ends_with(ZWC_EXT); }

str with_zwc_ext(const str& name) { return has_zwc_ext(name) ? name : name + str(ZWC_EXT); }

// zsh's check_cond: `-k` or `-z` among zcompile's files.
bool is_flag_word(strv word, char c) noexcept {
  return word.size() == 2 and word[0] == '-' and word[1] == c;
}

// The descriptions' size in words, zsh's hlen: the fixed part and a name
// with its NUL, padded to a word.
s::size_t entry_words(strv name) noexcept {
  return FDHEAD_WORDS + (name.size() + sizeof(WordCode)) / sizeof(WordCode);
}

s::uint32_t tail_offset(strv name) noexcept {
  auto slash = name.rfind('/');
  return slash == strv::npos ? 0 : static_cast<s::uint32_t>(slash + 1);
}

// A file's modification time (seconds, as zsh compares them), if it
// exists.
opt<time_t> mtime_of(const str& path) {
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) return s::nullopt;
  return st.st_mtime;
}

}  // namespace

str zwc_version() {
  return "jfsh-" JFSH_VERSION "-zwc" + s::to_string(ZWC_FORMAT) + "-" JFSH_ZWC_HASH;
}

str zwc_version_text(strv version) {
  return version.starts_with("jfsh-") ? str(version) : "zsh-" + str(version);
}

const ZwcEntry* ZwcHeader::find(strv function_name) const {
  auto it = index.find(str(function_name));
  return it == index.end() ? nullptr : &entries[it->second];
}

namespace {

// Reads the header of open .zwc file `fd` (zsh's load_dump_header), `st`
// its fstat; `fail` says why not.
template <typename Fail>
opt<ZwcHeader> read_header(int fd, const struct stat& st, Fail fail) {
  WordCode pre[FD_PRELEN + 1];
  bool got = read_at(fd, pre, sizeof pre, 0);
  if (not got or (pre[0] != FD_MAGIC and pre[0] != FD_OMAGIC)) return fail(Invalid{});
  const char* v = reinterpret_cast<const char*>(pre + 2);
  str version(v, ::strnlen(v, FD_VERSION_LEN));
  if (version != zwc_version()) return fail(version);
  // jfsh writes no copy in the other byte order (see zwc.h).
  if (pre[0] != FD_MAGIC) return fail(Invalid{});
  auto size = static_cast<s::uint64_t>(st.st_size);
  WordCode hlen = pre[FD_PRELEN];
  if (hlen < FD_PRELEN + FDHEAD_WORDS + 1 or hlen * s::uint64_t{4} > size) return fail(Invalid{});
  vec<WordCode> h(hlen);
  if (not read_at(fd, h.data(), hlen * sizeof(WordCode), 0)) return fail(Invalid{});
  ZwcHeader header;
  header.version = s::move(version);
  header.mapped  = (reinterpret_cast<const unsigned char*>(pre + 1)[0] & FDF_MAP) != 0;
  for (s::size_t n = FD_PRELEN; n < hlen;) {
    if (hlen - n < FDHEAD_WORDS + 1) return fail(Invalid{});
    WordCode words = h[n + 4];
    if (words < FDHEAD_WORDS + 1 or words > hlen - n) return fail(Invalid{});
    const char* name = reinterpret_cast<const char*>(h.data() + n + FDHEAD_WORDS);
    s::size_t room = (words - FDHEAD_WORDS) * sizeof(WordCode);
    s::size_t len  = ::strnlen(name, room);
    if (len == room or h[n + 5] >> 2 > len) return fail(Invalid{});
    ZwcEntry e;
    e.name  = str(name, len);
    e.start = h[n];
    e.len   = h[n + 1];
    e.npats = h[n + 2];
    e.strs  = h[n + 3];
    e.flags = h[n + 5] & 3u;
    e.tail  = h[n + 5] >> 2;
    header.index.emplace(str(e.function_name()), header.entries.size());
    header.entries.push_back(s::move(e));
    n += words;
  }
  return header;
}

s::int64_t ns_of(const struct timespec& t) noexcept {
  return t.tv_sec * s::int64_t{1'000'000'000} + t.tv_nsec;
}

// The headers read so far, by path, with what identified the file then: a
// digest is read once, not again for each function looked up in it.
struct CachedHeader {
  sptr<const ZwcHeader> header;   // null: not a valid jfsh file
  s::int64_t            mtime = 0;
  s::int64_t            ctime = 0;
  off_t                 size  = 0;
  ino_t                 ino   = 0;
  dev_t                 dev   = 0;
  bool                  known = false;
};

sptr<const ZwcHeader> cached_header(const str& path, int fd, const struct stat& st) {
  static umap<str, CachedHeader> cache;
#ifdef __APPLE__
  s::int64_t mtime = ns_of(st.st_mtimespec), ctime = ns_of(st.st_ctimespec);
#else
  s::int64_t mtime = ns_of(st.st_mtim), ctime = ns_of(st.st_ctim);
#endif
  auto& c = cache[path];
  if (c.known and c.dev == st.st_dev and c.ino == st.st_ino and c.size == st.st_size
      and c.mtime == mtime and c.ctime == ctime)
    return c.header;
  auto header = read_header(fd, st, [](const auto&) -> opt<ZwcHeader> { return s::nullopt; });
  c = {header ? s::make_shared<const ZwcHeader>(s::move(*header)) : nullptr, mtime, ctime,
       st.st_size, st.st_ino, st.st_dev, true};
  return c.header;
}

}  // namespace

opt<ZwcHeader> load_zwc_header(const str& path, strv nam) {
  auto say = [&](const str& msg) -> opt<ZwcHeader> {
    if (not nam.empty()) zwarnnam(nam, msg);
    return s::nullopt;
  };
  OpenFd f{::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
  if (f.fd < 0) return say("can't open zwc file: " + path);
  struct stat st{};
  if (::fstat(f.fd, &st) != 0) return say("invalid zwc file: " + path);
  return read_header(f.fd, st, [&](const auto& why) {
    if constexpr (s::is_same_v<s::decay_t<decltype(why)>, Invalid>)
      return say("invalid zwc file: " + path);
    else
      return say("zwc file has wrong version (" + zwc_version_text(why) + "): " + path);
  });
}

// ---------------------------------------------------------------------------
// A program as stored after the descriptions, in the writer's byte order:
//
//   nwords nstrs line_base flags checksum         (BODY_HEAD_WORDS)
//   prog[nwords]                                   the wordcode
//   line_map[nwords]                               each word's line
//   length[nstrs]                                  each string's bytes
//   the strings' bytes, padded with NULs to a word
//
// flags: BODY_REDIR_BODY (the body is `{ … } redirs`), BODY_SH_GLOB (parsed
// under SH_GLOB: CompiledProgram::sh_glob), BODY_UNCOMMENTED (parsed without
// comments: CompiledProgram::uncommented), BODY_LITERAL_BRACES (under
// IGNORE_BRACES: CompiledProgram::literal_braces).  The checksum is
// FNV-1a over the whole with its own word 0.  The description's `strs`
// is the offset of the strings' bytes.
// ---------------------------------------------------------------------------

namespace {

// Checks that a program read from a file has the layout core/wordcode.h
// describes, so the executor (which trusts it) never reads past its end or
// takes another word for a string: every skip and count stays inside the
// construct around it, and every operand that is a string is one.
struct Verifier {
  // A body (list* WC_END) from pc, inside [pc, end): where it ends.
  opt<s::size_t> body(s::size_t pc, s::size_t end, int depth) const {
    if (depth > MAX_NESTING) return s::nullopt;
    while (pc < end and wc_code(p[pc]) == WC_LIST) {
      s::size_t e = pc + 1 + wc_list_skip(p[pc]);
      if (e > end or not sublists(pc + 1, e, depth)) return s::nullopt;
      pc = e;
    }
    if (pc >= end or p[pc] != WC_END) return s::nullopt;
    return pc + 1;
  }
  // A chain of sublists filling [pc, end) exactly.
  bool sublists(s::size_t pc, s::size_t end, int depth) const {
    for (;;) {
      if (pc >= end or wc_code(p[pc]) != WC_SUBLIST) return false;
      WordCode w = p[pc];
      s::size_t e = pc + 1 + wc_sublist_skip(w);
      if (e > end or not pipeline(pc + 1, e, depth)) return false;
      pc = e;
      WordCode type = wc_sublist_flags(w) & WC_SUBLIST_TYPE;
      if (type == WC_SUBLIST_END) return pc == end;
      if (type != WC_SUBLIST_AND and type != WC_SUBLIST_OR) return false;
    }
  }
  // A pipeline filling [pc, end) exactly.
  bool pipeline(s::size_t pc, s::size_t end, int depth) const {
    if (pc >= end or wc_code(p[pc]) != WC_PIPE) return false;
    WordCode n = wc_pipe_count(p[pc++]);
    for (WordCode i = 0; i < n; ++i)
      if (auto next = command(pc, end, depth)) pc = *next;
      else return false;
    return pc == end;
  }
  bool string(s::size_t pc, s::size_t end) const {
    return pc < end and wc_code(p[pc]) == WC_STRING;
  }
  bool strings(s::size_t pc, s::size_t n, s::size_t end) const {
    if (n > end - pc) return false;
    for (s::size_t i = 0; i < n; ++i)
      if (wc_code(p[pc + i]) != WC_STRING) return false;
    return true;
  }
  // words := WC_WORDS(n) WC_STRING{n}, n at least `min`: where they end.
  opt<s::size_t> words(s::size_t pc, s::size_t end, WordCode min = 0) const {
    if (pc >= end or wc_code(p[pc]) != WC_WORDS) return s::nullopt;
    WordCode n = wc_data(p[pc]);
    if (n < min or not strings(pc + 1, n, end)) return s::nullopt;
    return pc + 1 + n;
  }
  // One command of a pipeline: where it ends.
  opt<s::size_t> command(s::size_t pc, s::size_t end, int depth) const {
    bool assigned = false;
    for (; pc < end; ) {
      WordCode op = wc_code(p[pc]);
      if (op == WC_REDIR) {
        if (wc_redir_type(p[pc]) >= REDIR_TYPE_MAX or not string(pc + 1, end)) return s::nullopt;
        pc += 2;
      } else if (op == WC_ASSIGN) {
        if (not strings(pc + 1, 2, end)) return s::nullopt;
        assigned = true;
        pc += 3;
      } else {
        break;
      }
    }
    if (pc >= end) return s::nullopt;
    WordCode head = p[pc];
    WordCode op   = wc_code(head);
    if (op == WC_SIMPLE) {
      WordCode n = wc_data(head);
      if (not strings(pc + 1, n, end)) return s::nullopt;
      return pc + 1 + n;
    }
    if (op == WC_TYPESET) {
      // The command's name first, as the parser has it.
      if (wc_data(head) == 0 or not string(pc + 1, end)) return s::nullopt;
      ++pc;
      for (WordCode i = wc_data(head); i > 0; --i) {
        if (pc < end and wc_code(p[pc]) == WC_ASSIGN) {
          if (not strings(pc + 1, 2, end)) return s::nullopt;
          pc += 3;
        } else if (string(pc, end)) {
          ++pc;
        } else {
          return s::nullopt;
        }
      }
      return pc;
    }
    // A compound command: no assignments before it, its words in [b, e).
    if (assigned) return s::nullopt;
    s::size_t b = pc + 1;
    s::size_t e = b + wc_cmd_skip(head);
    if (e > end or not compound(op, wc_cmd_type(head), b, e, depth + 1)) return s::nullopt;
    return e;
  }
  // The words of compound command `op` fill [pc, end) exactly.
  bool compound(WordCode op, WordCode type, s::size_t pc, s::size_t end, int depth) const {
    auto body_to = [&](s::size_t from, s::size_t to) {
      auto e = body(from, end, depth);
      return e and *e == to;
    };
    auto then_body = [&](opt<s::size_t> from) { return from and body_to(*from, end); };
    switch (op) {
      case WC_IF:
        // Its branches, each WC_IF(IF|ELSE, skip), fill it.
        if (type != WC_IF_HEAD) return false;
        while (pc < end) {
          WordCode w = p[pc];
          if (wc_code(w) != WC_IF) return false;
          s::size_t e = pc + 1 + wc_cmd_skip(w);
          if (e > end) return false;
          if (wc_cmd_type(w) == WC_IF_IF) {
            auto cond = body(pc + 1, e, depth);
            auto then = cond ? body(*cond, e, depth) : s::nullopt;
            if (not then or *then != e) return false;
          } else if (wc_cmd_type(w) == WC_IF_ELSE) {
            auto other = body(pc + 1, e, depth);
            if (not other or *other != e) return false;
          } else {
            return false;
          }
          pc = e;
        }
        return true;
      case WC_WHILE:
        return then_body(body(pc, end, depth));
      case WC_FOR:
      case WC_SELECT: {
        // At least one name (exec_for steps by their count, select sets
        // the first).
        auto names = words(pc, end, 1);
        if (type == WC_FOR_IN) return names and then_body(words(*names, end));
        return type == WC_FOR_ARGS and then_body(names);
      }
      case WC_FOR_COND:
        return strings(pc, 3, end) and body_to(pc + 3, end);
      case WC_REPEAT:
        return string(pc, end) and body_to(pc + 1, end);
      case WC_CASE:
        // The subject, then arms WC_CASE(end, skip) words body filling it.
        if (type != WC_CASE_HEAD or not string(pc, end)) return false;
        for (++pc; pc < end;) {
          WordCode w = p[pc];
          if (wc_code(w) != WC_CASE or wc_case_end(w) == WC_CASE_HEAD) return false;
          s::size_t e = pc + 1 + wc_cmd_skip(w);
          if (e > end) return false;
          auto pats = words(pc + 1, e);
          auto arm  = pats ? body(*pats, e, depth) : s::nullopt;
          if (not arm or *arm != e) return false;
          pc = e;
        }
        return true;
      case WC_SUBSH:
      case WC_CURSH:
        return body_to(pc, end);
      case WC_TRY:
        return then_body(body(pc, end, depth));
      case WC_FUNCDEF:
        if (not (type & WC_FUNCDEF_ANON)) return then_body(words(pc, end, 1));
        if ((type & ~WC_FUNCDEF_TRACED) == WC_FUNCDEF_ANON) {
          auto b = body(pc, end, depth);
          auto args = b ? words(*b, end) : s::nullopt;
          return args and *args == end;
        }
        return false;
      case WC_ARITH:
        return end - pc == 1 and string(pc, end);
      case WC_COND:
        return cond(pc - 1, end);
      case WC_TIMED:
        return sublists(pc, end, depth);
      default:
        return false;
    }
  }
  // A [[ … ]] tree, one node filling [pc, end); without recursion, as
  // the executor walks it (a chain of 40000 `||` is one).
  bool cond(s::size_t pc, s::size_t end) const {
    vec<s::pair<s::size_t, s::size_t>> todo{{pc, end}};   // each one node
    while (not todo.empty()) {
      auto [at, e] = todo.back();
      todo.pop_back();
      // The node at `from`, inside e: where it ends.
      auto node_end = [&](s::size_t from) -> opt<s::size_t> {
        if (from >= e or wc_code(p[from]) != WC_COND) return s::nullopt;
        s::size_t ne = from + 1 + wc_cmd_skip(p[from]);
        if (ne > e) return s::nullopt;
        return ne;
      };
      auto self = node_end(at);
      if (not self or *self != e) return false;
      s::size_t in = at + 1;
      // A leaf's strings: exactly `n` of them, or (n 0) at least one.
      auto leaf = [&](s::size_t n) {
        return e > in and (n == 0 or e - in == n) and strings(in, e - in, e);
      };
      bool ok = true;
      switch (wc_cmd_type(p[at])) {
        case WC_COND_NOT: todo.emplace_back(in, e);

        break; case WC_COND_AND: case WC_COND_OR: {
          auto left = node_end(in);
          ok = left.has_value();
          if (ok) {
            todo.emplace_back(in, *left);
            todo.emplace_back(*left, e);
          }
        }

        break; case WC_COND_UNARY:  ok = leaf(2);
        break; case WC_COND_BINARY: ok = leaf(3);
        break; case WC_COND_STR:    ok = leaf(1);
        break; case WC_COND_MOD:    ok = leaf(0);
        break; default:             ok = false;
      }
      if (not ok) return false;
    }
    return true;
  }

  const vec<WordCode>& p;
};

}  // namespace

vec<char> serialize_program(const CompiledProgram& prog) {
  vec<char> out;
  auto nwords = static_cast<WordCode>(prog.prog.size());
  put_word(out, nwords);
  put_word(out, static_cast<WordCode>(prog.strs.size()));
  put_word(out, prog.line_base);
  put_word(out, (prog.redir_body ? BODY_REDIR_BODY : 0) | (prog.sh_glob ? BODY_SH_GLOB : 0)
                    | (prog.uncommented ? BODY_UNCOMMENTED : 0)
                    | (prog.literal_braces ? BODY_LITERAL_BRACES : 0));
  put_word(out, 0);
  for (WordCode w : prog.prog) put_word(out, w);
  for (s::size_t i = 0; i < prog.prog.size(); ++i)
    put_word(out, i < prog.line_map.size() ? prog.line_map[i] : 0);
  for (const auto& sv : prog.strs) put_word(out, static_cast<WordCode>(sv.size()));
  for (const auto& sv : prog.strs) out.insert(out.end(), sv.begin(), sv.end());
  while (out.size() % sizeof(WordCode) != 0) out.push_back('\0');
  WordCode sum = body_checksum(out.data(), out.size());
  s::memcpy(out.data() + 4 * sizeof(WordCode), &sum, sizeof sum);
  return out;
}

ProgRef deserialize_program(const char* data, s::size_t len) {
  constexpr s::size_t W = sizeof(WordCode);
  if (len < BODY_HEAD_WORDS * W or len % W != 0) return nullptr;
  WordCode nwords = get_word(data);
  WordCode nstrs  = get_word(data + W);
  WordCode flags  = get_word(data + 3 * W);
  WordCode sum    = get_word(data + 4 * W);
  if (body_checksum(data, len) != sum) return nullptr;
  constexpr WordCode KNOWN = BODY_REDIR_BODY | BODY_SH_GLOB | BODY_UNCOMMENTED
                         | BODY_LITERAL_BRACES;
  if (nwords == 0 or (flags & ~KNOWN) != 0) return nullptr;
  s::uint64_t fixed = (BODY_HEAD_WORDS + 2 * s::uint64_t{nwords} + nstrs) * W;
  if (fixed > len) return nullptr;
  const char* p = data + BODY_HEAD_WORDS * W;
  auto prog = s::make_shared<CompiledProgram>();
  prog->line_base  = get_word(data + 2 * W);
  prog->redir_body = (flags & BODY_REDIR_BODY) != 0;
  prog->sh_glob    = (flags & BODY_SH_GLOB) != 0;
  prog->uncommented = (flags & BODY_UNCOMMENTED) != 0;
  prog->literal_braces = (flags & BODY_LITERAL_BRACES) != 0;
  prog->prog.resize(nwords);
  s::memcpy(prog->prog.data(), p, nwords * W);
  p += nwords * W;
  prog->line_map.resize(nwords);
  s::memcpy(prog->line_map.data(), p, nwords * W);
  p += nwords * W;
  const char* lengths = p;
  const char* text    = p + s::size_t{nstrs} * W;
  s::uint64_t room = len - fixed;
  s::uint64_t used = 0;
  prog->strs.reserve(nstrs);
  for (WordCode i = 0; i < nstrs; ++i) {
    WordCode n = get_word(lengths + i * W);
    if (n > room - used) return nullptr;
    prog->strs.emplace_back(text + used, n);
    used += n;
  }
  // Only the padding may follow the strings.
  if (room - used >= W) return nullptr;
  for (s::uint64_t i = used; i < room; ++i)
    if (text[i] != '\0') return nullptr;
  // Each word an opcode the executor knows, each string reference in the
  // table, and the program ended.
  for (WordCode w : prog->prog) {
    if (wc_code(w) >= WC_MAX) return nullptr;
    if (wc_code(w) == WC_STRING and wc_data(w) >= nstrs) return nullptr;
  }
  // The program the parser would have made: list* WC_END and no more.
  auto end = Verifier{prog->prog}.body(0, nwords, 0);
  if (not end or *end != nwords) return nullptr;
  return prog;
}

opt<ZwcProgram> check_dump_file(const str& path, strv name) {
  OpenFd f{::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
  struct stat st{};
  if (f.fd < 0 or ::fstat(f.fd, &st) != 0) return s::nullopt;
  auto header = cached_header(path, f.fd, st);
  if (not header) return s::nullopt;
  const ZwcEntry* e = header->find(name);
  if (not e) return s::nullopt;
  s::uint64_t at = s::uint64_t{e->start} * sizeof(WordCode);
  if (at + e->len > static_cast<s::uint64_t>(st.st_size)) return s::nullopt;
  vec<char> body(e->len);
  if (not read_at(f.fd, body.data(), body.size(), at)) return s::nullopt;
  ProgRef prog = deserialize_program(body.data(), body.size());
  if (not prog) return s::nullopt;
  // The description agrees with the body (jfsh keeps no patterns).
  s::size_t strs_at = (BODY_HEAD_WORDS + 2 * prog->prog.size() + prog->strs.size())
                      * sizeof(WordCode);
  if (e->npats != 0 or e->strs != strs_at) return s::nullopt;
  int ksh = (e->flags & FDHF_KSHLOAD) ? 2 : (e->flags & FDHF_ZSHLOAD) ? 0 : 1;
  return ZwcProgram{s::move(prog), ksh};
}

opt<ZwcProgram> try_dump_file(const str& dir, strv name, const str& file) {
  if (has_zwc_ext(dir)) return check_dump_file(dir, name);
  str dig = dir + str(ZWC_EXT);
  str wc  = file + str(ZWC_EXT);
  auto td = mtime_of(dig);
  auto tc = mtime_of(wc);
  auto tn = mtime_of(file);
  // A digest for the directory, as new as the function's file and its
  // compiled file (where they exist), that has the function.
  if (td and (not tc or *td >= *tc) and (not tn or *td >= *tn))
    if (auto p = check_dump_file(dig, name)) return p;
  // The function's own compiled file.
  if (tc and (not tn or *tc >= *tn))
    if (auto p = check_dump_file(wc, name)) return p;
  return s::nullopt;
}

ProgRef try_source_file(const str& file) {
  auto slash = file.rfind('/');
  strv tail = slash == str::npos ? strv(file) : strv(file).substr(slash + 1);
  if (has_zwc_ext(file)) {
    auto p = check_dump_file(file, tail);
    return p ? p->prog : nullptr;
  }
  str wc = file + str(ZWC_EXT);
  auto tc = mtime_of(wc);
  auto tn = mtime_of(file);
  if (tc and (not tn or *tc >= *tn))
    if (auto p = check_dump_file(wc, tail)) return p->prog;
  return nullptr;
}

bool write_zwc(int fd, const vec<ZwcFunction>& funcs, int map) {
  vec<vec<char>> bodies;
  s::size_t hlen = FD_PRELEN;
  s::size_t tlen = 0;
  for (const auto& f : funcs) {
    bodies.push_back(serialize_program(*f.prog));
    // Nothing a reader would refuse (a program nested deeper than the
    // structure check takes).
    if (not deserialize_program(bodies.back().data(), bodies.back().size())) return false;
    hlen += entry_words(f.name);
    tlen += bodies.back().size();
  }
  tlen += hlen * sizeof(WordCode);
  bool mapped = map == 2 or (map == 1 and tlen >= FD_MINMAP);
  vec<char> out;
  out.reserve(tlen);
  put_word(out, FD_MAGIC);
  // Byte 0 the flags, bytes 1–3 where the other byte order's copy would
  // be: the end, as there is none.
  out.push_back(static_cast<char>(mapped ? FDF_MAP : 0));
  out.push_back(static_cast<char>(tlen & 0xff));
  out.push_back(static_cast<char>((tlen >> 8) & 0xff));
  out.push_back(static_cast<char>((tlen >> 16) & 0xff));
  str version = zwc_version();
  version.resize(FD_VERSION_LEN, '\0');
  out.insert(out.end(), version.begin(), version.end());
  s::size_t start = hlen;
  for (s::size_t i = 0; i < funcs.size(); ++i) {
    const auto& f = funcs[i];
    auto words = static_cast<WordCode>(entry_words(f.name));
    put_word(out, static_cast<WordCode>(start));
    put_word(out, static_cast<WordCode>(bodies[i].size()));
    put_word(out, 0);
    WordCode nwords = get_word(bodies[i].data());
    WordCode nstrs  = get_word(bodies[i].data() + sizeof(WordCode));
    put_word(out, static_cast<WordCode>((BODY_HEAD_WORDS + 2 * nwords + nstrs)
                                        * sizeof(WordCode)));
    put_word(out, words);
    put_word(out, f.flags | (tail_offset(f.name) << 2));
    s::size_t at = out.size();
    out.insert(out.end(), f.name.begin(), f.name.end());
    out.resize(at + (words - FDHEAD_WORDS) * sizeof(WordCode), '\0');
    start += bodies[i].size() / sizeof(WordCode);
  }
  for (const auto& b : bodies) out.insert(out.end(), b.begin(), b.end());
  return write_all(fd, out.data(), out.size());
}

// ---------------------------------------------------------------------------
// zcompile
// ---------------------------------------------------------------------------

namespace {

// The .zwc file being written: made read-only (0444) as zsh's, removed
// again unless done() says it was written.
struct DumpFile {
  DumpFile(strv nam, str path) : name(s::move(path)), cmd(nam) {
    ::unlink(name.c_str());
    fd = ::open(name.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0444);
    if (fd < 0) zwarnnam(cmd, "can't write zwc file: " + name);
  }
  ~DumpFile() {
    if (fd >= 0) ::close(fd);
    if (fd >= 0 and not written) ::unlink(name.c_str());
  }
  DumpFile(const DumpFile&) = delete;
  DumpFile& operator=(const DumpFile&) = delete;

  bool ok() const noexcept { return fd >= 0; }
  int done(const vec<ZwcFunction>& funcs, int map) {
    written = write_zwc(fd, funcs, map);
    if (not written) zwarnnam(cmd, "can't write zwc file: " + name);
    return written ? 0 : 1;
  }

  str  name;
  strv cmd;
  int  fd = -1;
  bool written = false;
};

// zsh's build_dump: the files compiled whole, each the body of the
// function its last path component names.
int build_dump(strv nam, const str& dump, const vec<str>& files, bool no_aliases, int map,
               s::uint32_t flags, ExecContext& ctx) {
  DumpFile out{nam, with_zwc_ext(dump)};
  if (not out.ok()) return 1;
  vec<ZwcFunction> funcs;
  for (const auto& file : files) {
    if (is_flag_word(file, 'k')) {
      flags = FDHF_KSHLOAD;
      continue;
    }
    if (is_flag_word(file, 'z')) {
      flags = FDHF_ZSHLOAD;
      continue;
    }
    struct stat st{};
    if (::stat(file.c_str(), &st) != 0 or not S_ISREG(st.st_mode))
      return builtin_error(nam, "can't open file: " + file);
    auto text = read_file(file);
    if (not text) return builtin_error(nam, "can't open file: " + file);
    auto prog = ctx.executor->parse_file(*text, not no_aliases);
    if (not prog) {
      ctx.executor->report_parse_error(prog.error());
      return builtin_error(nam, "can't read file: " + file);
    }
    funcs.push_back({file, s::move(*prog), flags});
  }
  return out.done(funcs, map);
}

// Every function, loaded or marked for autoloading, by name.
vec<str> all_functions(const ExecContext& ctx) {
  vec<str> names;
  for (const auto& [n, _] : ctx.functions) names.push_back(n);
  for (const auto& [n, _] : ctx.autoloads)
    if (not ctx.functions.contains(n)) names.push_back(n);
  s::sort(names.begin(), names.end());
  return names;
}

// zsh's cur_add_func: `what` 1 takes loaded functions (-c), 2 loads
// autoloaded ones from their files (-a).
bool cur_add_func(strv nam, const str& name, vec<ZwcFunction>& funcs, int what,
                  ExecContext& ctx) {
  if (auto f = ctx.functions.find(name); f != ctx.functions.end()) {
    if (not (what & 1)) {
      zwarnnam(nam, "function is already loaded: " + name);
      return false;
    }
    // A ksh-style autoload that hasn't run yet is stored to run so again.
    funcs.push_back({name, f->second, f->second->run_after ? FDHF_KSHLOAD : FDHF_ZSHLOAD});
    return true;
  }
  if (not (what & 2)) {
    zwarnnam(nam, "function is not loaded: " + name);
    return false;
  }
  bool aliases = true;
  if (auto m = ctx.autoloads.find(name); m != ctx.autoloads.end())
    aliases = m->second.flags.find('U') == str::npos;
  bool failed = false;
  auto found = ctx.executor->find_fpath_function(name, aliases, failed);
  if (not found) {
    zwarnnam(nam, "can't load function: " + name);
    return false;
  }
  funcs.push_back({name, s::move(found->prog), FDHF_ZSHLOAD});
  return true;
}

// zsh's build_cur_dump: the shell's functions, those named, or with
// `match` those matching the patterns.
int build_cur_dump(strv nam, const str& dump, const vec<str>& names, bool match, int map,
                   int what, ExecContext& ctx) {
  DumpFile out{nam, with_zwc_ext(dump)};
  if (not out.ok()) return 1;
  vec<ZwcFunction> funcs;
  vec<str> all = all_functions(ctx);
  if (names.empty()) {
    for (const auto& n : all)
      if (not cur_add_func(nam, n, funcs, what, ctx)) return 1;
  } else if (match) {
    vec<str> added;
    for (const auto& pat : names) {
      auto prog = CompiledPattern::compile(pat, false, ctx.opts.extended_glob());
      if (prog.bad()) return builtin_error(nam, "bad pattern: " + pat);
      for (const auto& n : all) {
        if (s::find(added.begin(), added.end(), n) != added.end() or not prog.matches(n))
          continue;
        if (not cur_add_func(nam, n, funcs, what, ctx)) return 1;
        added.push_back(n);
      }
    }
  } else {
    for (const auto& n : names) {
      if (not ctx.functions.contains(n) and not ctx.autoloads.contains(n))
        return builtin_error(nam, "unknown function: " + n);
      if (not cur_add_func(nam, n, funcs, what, ctx)) return 1;
    }
  }
  if (funcs.empty()) return builtin_error(nam, "no functions");
  return out.done(funcs, map);
}

}  // namespace

// zcompile [-U] [-z|-k] [-R|-M] file [name …]
// zcompile -ca [-m] [-R|-M] file [name …]
// zcompile -t file [name …]
int builtin_zcompile(vec<str>& args, ExecContext& ctx) {
  ZOps ops;
  int first = zsh_options(args, "tUMRcmzka", 0, -1, ops);
  if (first < 0) return 1;
  strv nam = args[0];
  vec<str> rest(args.begin() + first, args.end());
  bool c = ops.isset('c'), a = ops.isset('a');
  if ((ops.isset('k') and ops.isset('z')) or (ops.isset('R') and ops.isset('M'))
      or (c and (ops.isset('U') or ops.isset('k') or ops.isset('z')))
      or (not (c or a) and ops.isset('m')))
    return builtin_error(nam, "illegal combination of options");
  if ((c or a) and ctx.opts.get(OPT_KSH_AUTOLOAD))
    zwarnnam(nam, "functions will use zsh style autoloading");
  s::uint32_t flags = ops.isset('k') ? FDHF_KSHLOAD : ops.isset('z') ? FDHF_ZSHLOAD : 0;
  if (ops.isset('t')) {
    if (rest.empty()) return builtin_error(nam, "too few arguments");
    auto header = load_zwc_header(with_zwc_ext(rest[0]), nam);
    if (not header) return 1;
    if (rest.size() > 1) {
      for (s::size_t i = 1; i < rest.size(); ++i)
        if (not header->find(rest[i])) return 1;
      return 0;
    }
    s::printf("zwc file (%s) for %s\n", header->mapped ? "mapped" : "read",
              zwc_version_text(header->version).c_str());
    for (const auto& e : header->entries) s::printf("%s\n", e.name.c_str());
    return 0;
  }
  if (rest.empty()) return builtin_error(nam, "too few arguments");
  int map = ops.isset('M') ? 2 : ops.isset('R') ? 0 : 1;
  if (rest.size() == 1 and not (c or a))
    return build_dump(nam, rest[0] + str(ZWC_EXT), rest, ops.isset('U'), map, flags, ctx);
  str dump = with_zwc_ext(rest[0]);
  vec<str> names(rest.begin() + 1, rest.end());
  if (c or a)
    return build_cur_dump(nam, dump, names, ops.isset('m'), map, (c ? 1 : 0) | (a ? 2 : 0), ctx);
  return build_dump(nam, dump, names, ops.isset('U'), map, flags, ctx);
}

}  // namespace jfsh
