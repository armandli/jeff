#ifndef JFSH_EXEC_ZWC_H
#define JFSH_EXEC_ZWC_H
// jfsh/exec/zwc.h — `.zwc` wordcode files: what zcompile writes and what
// autoload, `.`/source and the startup files read back (zsh's dump files,
// Src/parse.c).
//
// The file keeps zsh's layout up to the function descriptions, so that zsh
// and jfsh each refuse the other's files cleanly ("zwc file has wrong
// version"):
//
//   word 0      FD_MAGIC (FD_OMAGIC when the reader's byte order differs)
//   word 1      byte 0: FDF_MAP (-M, or the default for a file of
//               FD_MINMAP bytes or more) | FDF_OTHER; bytes 1–3 the offset
//               of the other byte order's copy (little-endian)
//   words 2–11  the version string, NUL-padded: zsh's ZSH_VERSION, jfsh's
//               zwc_version() ("jfsh-<version>-zwc<format>-<hash>", the
//               hash 8 hex digits of a SHA-256 over the files that define
//               the wordcode and its serialization, CMakeLists.txt's
//               JFSH_ZWC_LAYOUT_FILES)
//   then        one description per function: start (words from the file's
//               start to its body), len (bytes of body), npats (0),
//               strs (bytes from the body's start to its strings), hlen
//               (words of this description), flags (FDHF_KSHLOAD or
//               FDHF_ZSHLOAD | the offset of the name's last component
//               << 2), then the name with a NUL, padded to a word.  The
//               first description's `start` is the length of the header.
//
// What follows is jfsh's own: a serialized CompiledProgram per function
// (see zwc.cpp), in the writer's byte order only.  jfsh writes no copy in
// the other order: FDF_OTHER's offset points at the end of the file, so a
// reader of the other byte order finds no header there ("invalid zwc
// file").  ZWC_FORMAT and the hash in the version string make a later
// jfsh refuse an older file, as zsh refuses another version's.

#include <cstdint>

#include <string>
#include <string_view>
#include <vector>

#include <jfsh/core/aliases.h>
#include <jfsh/core/wordcode.h>

namespace jfsh {

inline constexpr strv ZWC_EXT = ".zwc";
// The serialized program's format: raise it with any change to the
// wordcode or to how zwc.cpp writes it.  (The version string also carries
// a hash of the files that define them, so a change is refused even when
// this isn't raised.)
inline constexpr int ZWC_FORMAT = 1;

// A function's autoload style as zcompile -k / -z recorded it.
inline constexpr s::uint32_t FDHF_KSHLOAD = 1;
inline constexpr s::uint32_t FDHF_ZSHLOAD = 2;

// The version string jfsh writes and accepts.
str zwc_version();
// A version string as messages show it: zsh's "5.9" as "zsh-5.9", jfsh's
// as it is.
str zwc_version_text(strv version);

// One function's description in a .zwc file.
struct ZwcEntry {
  strv function_name() const noexcept { return strv(name).substr(tail); }

  str         name;     // as given to zcompile (a file's path)
  s::uint32_t start = 0;   // words from the file's start to the body
  s::uint32_t len   = 0;   // bytes of body
  s::uint32_t npats = 0;   // 0 in jfsh's files
  s::uint32_t strs  = 0;   // bytes from the body to its strings
  s::uint32_t flags = 0;   // FDHF_*
  s::uint32_t tail  = 0;   // where name's last component starts
};

// The descriptions of a .zwc file (zsh's load_dump_header).
struct ZwcHeader {
  // The first entry for the function (zsh's dump_find_func), or null.
  const ZwcEntry* find(strv function_name) const;

  str                 version;
  vec<ZwcEntry>       entries;
  umap<str, s::size_t> index;   // function name → its first entry
  bool                mapped = false;   // FDF_MAP: -t says `(mapped)`
};

// Reads the header of `path`.  On failure, with `nam` set, says zsh's
// "can't open zwc file", "invalid zwc file" or "zwc file has wrong
// version" as command `nam`.
opt<ZwcHeader> load_zwc_header(const str& path, strv nam = {});

// A function (or sourced file) read from a .zwc file: its program and
// the style recorded for it, as zsh's check_dump_file gives *ksh: 2 ksh
// style, 0 zsh style, 1 neither (KSH_AUTOLOAD and autoload's flags
// decide).
struct ZwcProgram {
  ProgRef prog;
  int     ksh = 1;
};

// zsh's check_dump_file: `name`'s program in .zwc file `path`, or nullopt
// when the file isn't a valid jfsh one, has no such function, or its body
// doesn't read back intact.
opt<ZwcProgram> check_dump_file(const str& path, strv name);
// zsh's try_dump_file for fpath element `dir` and its file `file` for
// function `name`: `dir` itself when it ends in .zwc, else the digest
// dir.zwc and then file.zwc, each when it is at least as new as what it
// was made from.
opt<ZwcProgram> try_dump_file(const str& dir, strv name, const str& file);
// zsh's try_source_file: file.zwc for `.`/source of `file` when it is at
// least as new as `file` (or there is none).
ProgRef try_source_file(const str& file);

// zcompile's input: a function (or file) for the file.
struct ZwcFunction {
  str         name;
  ProgRef     prog;
  s::uint32_t flags = 0;   // FDHF_*
};

// zsh's write_dump: writes `funcs` to the open fd.  `map` is 0 (-R),
// 1 (by size) or 2 (-M).  False when writing fails, or when a program
// wouldn't read back (deserialize_program refuses it).
bool write_zwc(int fd, const vec<ZwcFunction>& funcs, int map);

// The program bytes of one function as written (for the tests).
vec<char> serialize_program(const CompiledProgram& prog);
// Reads a program written by serialize_program; null when the bytes
// aren't one (wrong length, bad checksum, an index out of range).
ProgRef deserialize_program(const char* data, s::size_t len);

}  // namespace jfsh

#endif  // JFSH_EXEC_ZWC_H
