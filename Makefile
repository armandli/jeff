# Convenience wrapper around CMake for the C++ part of jeff (src/).
#
#   make                 build Release into build/release, and jfsh into build/jfsh-release
#   make debug           build Debug (with AddressSanitizer) into build/debug
#   make routers         build only bash_router and zsh_router
#   make test            build and run all C++ unit tests (tests/ and jfsh/tests/, GoogleTest)
#   make test-jeff       build and run only the jeff unit tests (tests/)
#   make test-jfsh       build and run only the jfsh unit tests (jfsh/tests/)
#   make test-jfsh-compat  run only zsh's test suite (ztst) and the compat corpus
#   make ztst-calibrate  run zsh's test suite under zsh itself (ZTST_ZSH), to check the runner
#   make ztst ZTST=A01grammar  run one zsh test file under jfsh, showing failures' diffs
#   make compat-regen    record zsh's output for jfsh/tests/compat/*.zsh (COMPAT_SHELL=/bin/zsh)
#   make realworld-fetch fetch the real-world .zshrc corpus (oh-my-zsh, prezto, p10k, starship)
#   make test-jfsh-realworld  start those frameworks under zsh and jfsh on a pty and compare
#   make bench-jfsh      time jfsh against zsh (BENCH_ZSH); fails when it is too slow
#   make man-regen       put jfsh's --help into its manual page, share/man/man1/jfsh.1
#   make jfsh            build the standalone jfsh shell (jfsh/) into build/jfsh-<build_type>
#   make install         install jfsh, its functions and documents under PREFIX (/usr/local)
#   make uninstall       remove the files `make install' put under PREFIX
#   make bash_router ARGS="ls -la"   build, then run a binary with ARGS
#   make help            list every target and variable
#
# Variables (override on the command line, e.g. `make BUILD_TYPE=Debug JOBS=4`):
#   BUILD_TYPE   Release | Debug | RelWithDebInfo   (default: Release)
#   BUILD_DIR    build tree                         (default: build/<build_type>)
#   TORCH_DIR    LibTorch cmake dir; default: $TORCH_DIR, else ~/.local/libtorch,
#                else the torch package in python/.venv
#   CUDACXX      nvcc for CUDA LibTorch builds; default: $CUDACXX, else nvcc on PATH,
#                else /usr/local/cuda/bin/nvcc
#   GENERATOR    CMake generator                    (default: Ninja if installed)
#   PREFIX       where jfsh is installed            (default: /usr/local); it can be moved later
#   DESTDIR      staging directory put before PREFIX (default: none)
#   JFSH_CMAKE_ARGS  extra arguments for jfsh's configure step, e.g. -DJFSH_WERROR=ON
#                -DJFSH_SANITIZE=address,undefined -DJFSH_NATIVE_ARCH=ON
#   JOBS         parallel build jobs                (default: nproc)
#   CMAKE_ARGS   extra arguments for the configure step
#   JFSH_BUILD_DIR  jfsh build tree                 (default: build/jfsh-<build_type>)
#   JFSH_CXX     C++26 compiler for jfsh; default: $JFSH_CXX, else the first of g++-15,
#                clang++-21, clang++-20 on PATH, else CMake's default compiler
#
# Configure runs only when BUILD_DIR has no cache or a CMake file changed. After changing
# TORCH_DIR, CUDACXX, GENERATOR, CMAKE_ARGS, JFSH_CMAKE_ARGS or JFSH_CXX for an existing build
# tree, run `make reconfigure`.

BUILD_TYPE ?= Release
BUILD_DIR  ?= build/$(shell echo $(BUILD_TYPE) | tr A-Z a-z)
JOBS       ?= $(shell nproc 2>/dev/null || echo 4)
CMAKE      ?= cmake
CMAKE_ARGS ?=
PREFIX     ?= /usr/local
DESTDIR    ?=

ifeq ($(origin TORCH_DIR),undefined)
  TORCH_DIR := $(firstword $(wildcard \
      $(HOME)/.local/libtorch/share/cmake/Torch \
      $(CURDIR)/python/.venv/lib/python3*/site-packages/torch/share/cmake/Torch))
endif

# A CUDA LibTorch runs enable_language(CUDA), which fails when nvcc is not on PATH.
ifeq ($(origin CUDACXX),undefined)
  CUDACXX := $(or $(shell command -v nvcc 2>/dev/null),$(wildcard /usr/local/cuda/bin/nvcc))
endif

ifeq ($(origin GENERATOR),undefined)
  GENERATOR := $(if $(shell command -v ninja 2>/dev/null),Ninja,Unix Makefiles)
endif

# jfsh is a separate CMake project (C++26, no LibTorch) with its own build tree.
JFSH_BUILD_DIR ?= build/jfsh-$(shell echo $(BUILD_TYPE) | tr A-Z a-z)
ifeq ($(origin JFSH_CXX),undefined)
  JFSH_CXX := $(firstword $(foreach c,g++-15 clang++-21 clang++-20,$(shell command -v $(c) 2>/dev/null)))
endif

JFSH_CMAKE_ARGS ?=

BINARIES := jeff jeff-serve bash_router zsh_router
CACHE    := $(BUILD_DIR)/CMakeCache.txt
JFSH_CACHE := $(JFSH_BUILD_DIR)/CMakeCache.txt
CMAKE_SOURCES := CMakeLists.txt $(wildcard cmake/*.cmake) $(wildcard src/*/CMakeLists.txt) \
                 $(wildcard tests/CMakeLists.txt)
JFSH_CMAKE_SOURCES := jfsh/CMakeLists.txt $(wildcard jfsh/cmake/*.cmake) \
                      jfsh/tests/CMakeLists.txt cmake/FetchGoogleTest.cmake src/json/CMakeLists.txt

.DEFAULT_GOAL := all
.PHONY: all build release debug configure reconfigure routers test test-jeff test-jfsh \
        test-jfsh-compat ztst ztst-calibrate compat-regen realworld-fetch test-jfsh-realworld \
        bench-jfsh man-regen \
        jfsh install uninstall $(BINARIES) \
        compile-commands clean distclean rebuild info help

all: build jfsh

# Configure only when the build tree is missing or a CMake file changed.
$(CACHE): $(CMAKE_SOURCES)
	@if [ -z "$(TORCH_DIR)" ]; then \
	  echo "error: LibTorch not found; pass TORCH_DIR=/path/to/libtorch/share/cmake/Torch" >&2; \
	  exit 1; fi
	@# A failed configure still writes CMakeCache.txt; delete it so the next make retries.
	$(CMAKE) -S . -B $(BUILD_DIR) -G "$(GENERATOR)" \
	  -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) -DTORCH_DIR="$(TORCH_DIR)" \
	  $(if $(CUDACXX),-DCMAKE_CUDA_COMPILER="$(CUDACXX)") $(CMAKE_ARGS) \
	  || { rm -f $@; exit 1; }
	@touch $@

configure: $(CACHE)

# Same, for the standalone jfsh project.
$(JFSH_CACHE): $(JFSH_CMAKE_SOURCES)
	$(CMAKE) -S jfsh -B $(JFSH_BUILD_DIR) -G "$(GENERATOR)" \
	  -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) $(if $(JFSH_CXX),-DCMAKE_CXX_COMPILER="$(JFSH_CXX)") \
	  $(JFSH_CMAKE_ARGS) \
	  || { rm -f $@; exit 1; }
	@touch $@

reconfigure:
	rm -f $(CACHE) $(JFSH_CACHE)
	$(MAKE) --no-print-directory configure $(JFSH_CACHE)

build: $(CACHE)
	$(CMAKE) --build $(BUILD_DIR) -j $(JOBS)

release:
	$(MAKE) --no-print-directory build BUILD_TYPE=Release

debug:
	$(MAKE) --no-print-directory build BUILD_TYPE=Debug

routers: $(CACHE)
	$(CMAKE) --build $(BUILD_DIR) -j $(JOBS) --target bash_router zsh_router

jfsh: $(JFSH_CACHE)
	$(CMAKE) --build $(JFSH_BUILD_DIR) -j $(JOBS)

# jfsh only.  The shell finds its functions beside itself, so one build does for any PREFIX,
# and installing never configures or writes outside $(DESTDIR)$(PREFIX) and the build tree.
install: jfsh
	@[ -n "$(PREFIX)" ] || { echo "error: PREFIX is empty" >&2; exit 1; }
	DESTDIR="$(DESTDIR)" $(CMAKE) --install $(JFSH_BUILD_DIR) --prefix "$(PREFIX)"

# Only the files listed in PREFIX/share/jfsh/install_manifest.txt, which install wrote.
uninstall:
	DESTDIR="$(DESTDIR)" $(CMAKE) -DPREFIX="$(PREFIX)" -P jfsh/cmake/Uninstall.cmake

# Runs both suites; `make -k test` keeps going to the jfsh tests if the jeff tests fail.
test: test-jeff test-jfsh

# Builds everything (the test binaries need the libraries anyway), then runs ctest.
test-jeff: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure -j $(JOBS)

# (Not the real-world corpus, label realworld, which needs a fetch and zsh.)
test-jfsh: jfsh
	ctest --test-dir $(JFSH_BUILD_DIR) -LE realworld --output-on-failure --timeout 300 \
	  -j $(JOBS) </dev/null

# zsh 5.9's Test/*.ztst (label ztst, skip list jfsh/tests/ztst/skip.txt) and the
# compat corpus (label compat).
test-jfsh-compat: jfsh
	ctest --test-dir $(JFSH_BUILD_DIR) -L 'ztst|compat' --output-on-failure --timeout 300 \
	  -j $(JOBS) </dev/null

# One or more zsh test files, verbose; ZTST_ARGS adds jfsh_ztst options
# (--no-skip-list, --run-skipped, --only '#N', -vv, --shell /bin/zsh, ...).
ZTST ?= A01grammar
ZTST_ARGS ?=
ztst: jfsh
	$(JFSH_BUILD_DIR)/tests/jfsh_ztst -v $(ZTST_ARGS) $(ZTST) </dev/null

# The runner's calibration: zsh 5.9 itself must pass what jfsh is judged by.
# (A zsh without zsh/db/gdbm, macOS's, fails V11db_gdbm.)
ZTST_ZSH ?= /bin/zsh
ztst-calibrate: jfsh
	cat jfsh/tests/ztst/skip.txt jfsh/tests/ztst/skip-zsh.txt > $(JFSH_BUILD_DIR)/skip-zsh.txt
	$(JFSH_BUILD_DIR)/tests/jfsh_ztst --shell $(ZTST_ZSH) \
	  --skip-list $(JFSH_BUILD_DIR)/skip-zsh.txt \
	  $(basename $(notdir $(wildcard jfsh/tests/ztst/zsh-5.9/Test/*.ztst))) </dev/null

# The real-world .zshrc corpus (M20 phase 20b): oh-my-zsh, prezto, powerlevel10k and
# starship's zsh integration, cloned at the commits jfsh/tests/realworld/fetch.sh pins
# into REALWORLD_DIR; then each setup started under zsh ($(REALWORLD_ZSH)) and jfsh on a
# pty, the screens, a dozen completions and the start times compared
# (jfsh/tests/realworld/realworld.py; REALWORLD_ARGS adds its options: -v, --show, a
# setup's name).
REALWORLD_DIR ?= $(CURDIR)/build/realworld
REALWORLD_ZSH ?= /bin/zsh
REALWORLD_ARGS ?=
realworld-fetch:
	jfsh/tests/realworld/fetch.sh $(REALWORLD_DIR)

test-jfsh-realworld: jfsh
ifeq ($(REALWORLD_ARGS),)
	JFSH_REALWORLD_DIR=$(REALWORLD_DIR) ctest --test-dir $(JFSH_BUILD_DIR) -L realworld \
	  --output-on-failure --timeout 600 -j $(JOBS) </dev/null
else
	python3 jfsh/tests/realworld/realworld.py --jfsh $(abspath $(JFSH_BUILD_DIR))/jfsh \
	  --zsh $(REALWORLD_ZSH) --corpus $(abspath $(REALWORLD_DIR)) $(REALWORLD_ARGS) </dev/null
endif

# Rewrites jfsh/tests/compat/*.{out,err,status} from $(COMPAT_SHELL)'s run of each
# script.  (Not $(ZSH): oh-my-zsh exports ZSH as its install directory.)
COMPAT_SHELL ?= /bin/zsh
compat-regen: jfsh
	JFSH_COMPAT_REGEN=$(COMPAT_SHELL) $(JFSH_BUILD_DIR)/tests/jfsh_compat_tests </dev/null

# Start, prompt, history and pipeline against zsh's (M20 phase 20rr, jfsh/tests/bench/bench.py;
# BENCH_ARGS adds its options: --limit, --report (only warn of what is over its limit, as CI
# does), --retries, --runs, a benchmark's name).  For a quiet machine; no part of test-jfsh.
BENCH_ZSH ?= /bin/zsh
BENCH_ARGS ?=
bench-jfsh: jfsh
	python3 jfsh/tests/bench/bench.py --jfsh $(JFSH_BUILD_DIR)/jfsh --zsh $(BENCH_ZSH) $(BENCH_ARGS)

# The synopsis and options of jfsh/share/man/man1/jfsh.1, from the program's --help.
man-regen: jfsh
	JFSH_MAN_REGEN=1 $(JFSH_BUILD_DIR)/tests/jfsh_tests \
	  --gtest_filter=ManM20rr.OptionsAreTheUsageTexts </dev/null

# `make <binary>` builds that one target; with ARGS set it also runs it.
$(BINARIES): $(CACHE)
	$(CMAKE) --build $(BUILD_DIR) -j $(JOBS) --target $@
ifdef ARGS
	./$(BUILD_DIR)/src/cli/$@ $(ARGS)
endif

# Symlink compile_commands.json to the repo root for clangd / IDEs.
compile-commands: $(CACHE)
	ln -sf $(BUILD_DIR)/compile_commands.json compile_commands.json

clean:
	@if [ -f $(CACHE) ]; then $(CMAKE) --build $(BUILD_DIR) --target clean; fi
	@if [ -f $(JFSH_CACHE) ]; then $(CMAKE) --build $(JFSH_BUILD_DIR) --target clean; fi

distclean:
	rm -rf build compile_commands.json

rebuild: distclean
	$(MAKE) --no-print-directory all

info:
	@echo "BUILD_TYPE = $(BUILD_TYPE)"
	@echo "BUILD_DIR  = $(BUILD_DIR)"
	@echo "TORCH_DIR  = $(TORCH_DIR)"
	@echo "CUDACXX    = $(CUDACXX)"
	@echo "GENERATOR  = $(GENERATOR)"
	@echo "JOBS       = $(JOBS)"
	@echo "JFSH_BUILD_DIR = $(JFSH_BUILD_DIR)"
	@echo "JFSH_CXX   = $(JFSH_CXX)"

help:
	@echo "Targets:"
	@echo "  all               build jeff and jfsh (default)"
	@echo "  build             configure if needed, then build jeff only"
	@echo "  release / debug   build with that BUILD_TYPE into build/release or build/debug"
	@echo "  configure         run the CMake configure step only"
	@echo "  reconfigure       drop CMakeCache.txt and configure again"
	@echo "  routers           build bash_router and zsh_router only"
	@echo "  test              build, then run the jeff and jfsh unit tests with ctest"
	@echo "  test-jeff         build, then run only the jeff unit tests (tests/)"
	@echo "  test-jfsh         build jfsh, then run only its unit tests (jfsh/tests/)"
	@echo "  test-jfsh-compat  run zsh's test suite (ztst) and the compat corpus only"
	@echo "  ztst              run ZTST=<file ...> of zsh's tests verbosely (ZTST_ARGS=...)"
	@echo "  ztst-calibrate    run zsh's test suite under ZTST_ZSH (/bin/zsh), to check the runner"
	@echo "  compat-regen      record COMPAT_SHELL's (/bin/zsh) output for jfsh/tests/compat/*.zsh"
	@echo "  realworld-fetch   clone oh-my-zsh, prezto, powerlevel10k and starship's zsh script at"
	@echo "                    their pinned commits into REALWORLD_DIR (build/realworld)"
	@echo "  test-jfsh-realworld  start each framework's .zshrc under zsh and jfsh on a pty and"
	@echo "                    compare screens, completions and start times (REALWORLD_ARGS=...)"
	@echo "  bench-jfsh        time jfsh's start, prompt, history and a pipeline against BENCH_ZSH's"
	@echo "                    (/bin/zsh), and fail when it is too slow (BENCH_ARGS=...)"
	@echo "  man-regen         put jfsh's --help into its manual page"
	@echo "  jfsh              build the standalone jfsh shell into JFSH_BUILD_DIR"
	@echo "  install           install jfsh under PREFIX (/usr/local), below DESTDIR if given"
	@echo "  uninstall         remove what install put under PREFIX, and nothing else"
	@echo "  <binary>          build one of: $(BINARIES)"
	@echo "                    with ARGS=\"...\" it also runs it, e.g."
	@echo "                    make bash_router ARGS=\"ls -la\""
	@echo "  compile-commands  symlink compile_commands.json into the repo root"
	@echo "  clean             remove build outputs in BUILD_DIR, keep the configuration"
	@echo "  distclean         remove build/ entirely"
	@echo "  rebuild           distclean, then build"
	@echo "  info              print the resolved variables"
	@echo ""
	@echo "Variables: BUILD_TYPE BUILD_DIR TORCH_DIR CUDACXX GENERATOR JOBS CMAKE_ARGS"
	@echo "           JFSH_BUILD_DIR JFSH_CXX JFSH_CMAKE_ARGS PREFIX DESTDIR"
	@echo "           REALWORLD_DIR REALWORLD_ZSH REALWORLD_ARGS BENCH_ZSH BENCH_ARGS"
