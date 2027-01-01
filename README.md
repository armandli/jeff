# jeff
system 1 decision model for free

## jfsh

A zsh-compatible shell in C++26, in `jfsh/`; `jfsh/TODO.md` is its plan and record.  It
builds on its own, with g++ 15, clang 21 or Apple clang 21, CMake 3.28, Ninja, libcurl's
headers and a wide-character curses; PCRE2, gdbm and libcap are used when they are there.
libcurl itself is loaded when the router or the agent first makes a request.

```sh
make jfsh                          # build/jfsh-release/jfsh
make test-jfsh                     # its tests, zsh's own test suite and the compat corpus
make bench-jfsh                    # its start, prompt, history and a pipeline against zsh's
make install PREFIX=$HOME/.local   # bin/, share/jfsh/, share/man/ and share/doc/jfsh/ below it
make uninstall PREFIX=$HOME/.local # those files again
```

The installed shell finds its functions beside itself, so PREFIX can be moved.
`JFSH_CMAKE_ARGS` passes options to its CMake: `-DJFSH_WERROR=ON` makes warnings errors,
`-DJFSH_SANITIZE=address,undefined` builds with sanitizers, and `-DJFSH_NATIVE_ARCH=ON`
for this machine's CPU only; on Linux the C++ runtime is linked into the shell unless
`-DJFSH_STATIC_LIBSTDCXX=OFF` is given.  The manual page is `jfsh/share/man/man1/jfsh.1`;
`make man-regen` puts `jfsh --help` into it.  `.github/workflows/jfsh.yml` does all this on
Linux and macOS, where a benchmark over its limit is a warning only.
Some of the tests want zsh's locales: en_US, de_DE, fr_FR and ja_JP in UTF-8, en_US in
ISO-8859-1 and -15, ja_JP in EUC-JP.
