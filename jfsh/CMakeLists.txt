cmake_minimum_required(VERSION 3.28)
project(jfsh
  VERSION     0.1.0
  DESCRIPTION "Jeff Shell — a zsh-compatible shell with integrated System 1 LLM routing"
  LANGUAGES   CXX
)

# ---------------------------------------------------------------------------
# C++26 — required throughout. GCC 15 and Clang 21 both support it.
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD          26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerOptions)
include(Dependencies)

# ---------------------------------------------------------------------------
# jfsh_core — types, memory, hash tables, linked lists, string ops, params,
#             options, jobs, signals. Mirrors zsh Src/{hashtable,linklist,
#             mem,string,utils,sort,params,options,jobs,signals,compat}.c
# ---------------------------------------------------------------------------
add_library(jfsh_core STATIC
  src/core/init.cpp
  src/core/params.cpp
  src/core/nameddir.cpp
  src/core/options.cpp
  src/core/jobs.cpp
  src/core/signals.cpp
  src/core/hashtable.cpp
  src/core/string.cpp
  src/core/mem.cpp
  src/core/utils.cpp
  src/core/warn.cpp
  src/core/sort.cpp
  src/core/utf8.cpp
  src/core/locale.cpp
)
target_include_directories(jfsh_core PUBLIC include)
target_link_libraries(jfsh_core PUBLIC jfsh_compiler_options Threads::Threads Iconv::Iconv)

# ---------------------------------------------------------------------------
# jfsh_lexer — tokeniser and input management.
#              Mirrors zsh Src/{lex,input}.c
# ---------------------------------------------------------------------------
add_library(jfsh_lexer STATIC
  src/lexer/lexer.cpp
  src/lexer/input.cpp
)
target_include_directories(jfsh_lexer PUBLIC include)
target_link_libraries(jfsh_lexer PUBLIC jfsh_core jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_parser — recursive-descent parser producing WordCode (Eprog).
#               Mirrors zsh Src/{parse,text}.c
# ---------------------------------------------------------------------------
add_library(jfsh_parser STATIC
  src/parser/parser.cpp
  src/parser/text.cpp
)
target_include_directories(jfsh_parser PUBLIC include)
target_link_libraries(jfsh_parser PUBLIC jfsh_lexer jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_glob — glob expansion and pattern matching.
#             Mirrors zsh Src/{glob,pattern,hashnameddir}.c
# ---------------------------------------------------------------------------
add_library(jfsh_glob STATIC
  src/glob/glob.cpp
  src/glob/pattern.cpp
  src/glob/pattern_backtrack.cpp
  src/glob/pattern_vm.cpp
)
target_include_directories(jfsh_glob PUBLIC include PRIVATE src)
target_link_libraries(jfsh_glob PUBLIC jfsh_core jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_builtins — built-in commands, conditionals, arithmetic.
#                 Mirrors zsh Src/{builtin,cond,math,loop}.c
# ---------------------------------------------------------------------------
# src/exec/jobctl.cpp (foreground waits, fg/bg, signalling jobs) is shared
# by the executor and the job builtins and needs only ExecContext, so it
# lives here, below jfsh_exec.
# The builtins that run code (eval, source, command, cd's chpwd, …) call
# the Executor, so they are part of jfsh_exec below; these need only
# ExecContext.
add_library(jfsh_builtins STATIC
  src/builtins/cond.cpp
  src/builtins/jobctl.cpp
  src/builtins/math.cpp
  src/builtins/util.cpp
  src/exec/jobctl.cpp
  # Shipped modules that contribute builtins live here, not in
  # jfsh_modules, to keep the static-lib graph acyclic: these need
  # BuiltinDef (from jfsh_builtins) and ModuleManager (from jfsh_modules),
  # so putting them here and depending on jfsh_modules PUBLIC-ly works.
  src/modules/module.cpp
  src/modules/datetime.cpp
  src/modules/mathfunc.cpp
  src/modules/parameter.cpp
  src/modules/zutil.cpp
  src/modules/computil.cpp
  src/modules/system.cpp
  src/modules/files.cpp
  src/modules/stat.cpp
  src/modules/pcre.cpp
  src/modules/regex.cpp
  src/modules/example.cpp
  src/modules/langinfo.cpp
  src/modules/zselect.cpp
  src/modules/net_socket.cpp
  src/modules/zleparameter.cpp
  # M11 Phase 11b: the rest of the specialized modules.
  src/modules/net_tcp.cpp
  src/modules/zftp.cpp
  src/modules/termcap.cpp
  src/modules/terminfo.cpp
  src/modules/curses.cpp
  src/modules/nearcolor.cpp
  src/modules/mapfile.cpp
  src/modules/db_gdbm.cpp
  src/modules/private.cpp
  src/modules/zpty.cpp
  src/modules/zprof.cpp
  src/modules/attr.cpp
  src/modules/cap.cpp
  src/modules/deltochar.cpp
  src/modules/assist.cpp
  src/modules/compctl.cpp
  src/modules/clone.cpp
  src/modules/watch.cpp
  src/modules/newuser.cpp
)
target_include_directories(jfsh_builtins PUBLIC include)
# jfsh_glob gives zsh/zutil access to CompiledPattern for zstyle's pattern
# matching.  jfsh_dep_pcre2 is an INTERFACE library that is empty when PCRE2
# is missing — safe to link either way.
# M11: zsh/deltochar and zsh/compctl reach into the line editor and its
# completion engine, zsh/nearcolor into prompt colours; zsh/termcap,
# zsh/terminfo and zsh/curses use (n)curses; zsh/db/gdbm and zsh/cap use
# GDBM (or ndbm) and libcap when the build found them.
target_link_libraries(jfsh_builtins PUBLIC
  jfsh_parser jfsh_core jfsh_modules jfsh_glob jfsh_editor jfsh_prompt
  jfsh_dep_pcre2 jfsh_dep_curses jfsh_dep_dbm jfsh_dep_cap jfsh_compiler_options)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(jfsh_builtins PUBLIC util)   # forkpty (zsh/zpty)
endif()

# ---------------------------------------------------------------------------
# jfsh_exec — command executor: list → pipeline → command dispatch, context,
#             redirections, job/fork management.
#             word expansion. Mirrors zsh Src/{exec,loop,context,subst}.c
# ---------------------------------------------------------------------------
add_library(jfsh_exec STATIC
  src/exec/executor.cpp
  src/exec/subst.cpp
  src/exec/loop.cpp
  src/exec/context.cpp
  src/exec/invocation.cpp
  src/exec/spell.cpp
  src/exec/zwc.cpp
  src/builtins/builtins.cpp
  src/builtins/complete.cpp
  src/builtins/dirs.cpp
  src/builtins/eval.cpp
  src/builtins/hist.cpp
  src/builtins/limits.cpp
  src/builtins/lookup.cpp
  src/builtins/print.cpp
  src/builtins/read.cpp
  src/builtins/sched.cpp
  src/builtins/setopt.cpp
  src/builtins/vars.cpp
  src/builtins/zle.cpp
  src/modules/shipped.cpp
)
target_include_directories(jfsh_exec PUBLIC include)
# The version .zwc files record (exec/zwc.cpp): jfsh's version, ZWC_FORMAT
# and a hash of the files that define the wordcode and its serialization,
# so that a build which changes them refuses older files even when
# ZWC_FORMAT wasn't raised.  Only zwc.cpp is compiled with it.
set(JFSH_ZWC_LAYOUT_FILES
  include/jfsh/core/wordcode.h
  include/jfsh/parser/parser.h
  src/parser/parser.cpp
  include/jfsh/exec/zwc.h
  src/exec/zwc.cpp)
set(_zwc_hashes "")
foreach(_f IN LISTS JFSH_ZWC_LAYOUT_FILES)
  file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${_f}" _h)
  string(APPEND _zwc_hashes "${_h}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
endforeach()
string(SHA256 _zwc_hash "${_zwc_hashes}")
string(SUBSTRING "${_zwc_hash}" 0 8 JFSH_ZWC_HASH)
set_source_files_properties(src/exec/zwc.cpp PROPERTIES COMPILE_DEFINITIONS
  "JFSH_VERSION=\"${PROJECT_VERSION}\";JFSH_ZWC_HASH=\"${JFSH_ZWC_HASH}\"")
# Where the system-wide startup files (jfshenv, jfshrc, …) are read from.
set(JFSH_SYSCONFDIR "/etc" CACHE PATH "Directory of jfsh's system-wide startup files")
# Where zsh's system-wide startup files (zshenv, zprofile, zshrc, zlogin,
# zlogout) are read from, unless --no-zsh-compat-rc.  Empty: /etc/zsh when
# that is a directory, else /etc, looked at when the shell starts.
set(JFSH_ZSH_SYSCONFDIR "" CACHE PATH "Directory of zsh's system-wide startup files")
# Where dynamically-loaded `zsh/…` modules are looked up (M10 polish).
# main.cpp feeds this to `ctx.modules.add_search_path()` as the default
# `$module_path`.  Empty = no default; only the compiled-in modules are
# resolvable (which is fine for the jfsh/zsh feature set).
set(JFSH_MODULE_DIR "${CMAKE_INSTALL_PREFIX}/lib/jfsh" CACHE PATH
    "Directory for loadable zsh/* .so modules (empty disables dlopen)")
# Where zsh's shell function library (compinit, the completion functions,
# …) is installed: the default $fpath.  Relative to the install prefix
# unless absolute.  A jfsh run from its build tree, before it is installed,
# falls back to share/jfsh/functions in the source tree.
set(JFSH_FUNCTIONS_DIR "share/jfsh/functions" CACHE PATH
    "Directory for the shipped shell functions (the default $fpath)")
if(IS_ABSOLUTE "${JFSH_FUNCTIONS_DIR}")
  set(JFSH_FUNCTIONS_PATH "${JFSH_FUNCTIONS_DIR}")
else()
  set(JFSH_FUNCTIONS_PATH "${CMAKE_INSTALL_PREFIX}/${JFSH_FUNCTIONS_DIR}")
endif()
target_compile_definitions(jfsh_exec PUBLIC
  JFSH_SYSCONFDIR="${JFSH_SYSCONFDIR}"
  JFSH_ZSH_SYSCONFDIR="${JFSH_ZSH_SYSCONFDIR}"
  JFSH_MODULE_DIR="${JFSH_MODULE_DIR}"
  JFSH_SITE_FUNCTIONS_DIR="${CMAKE_INSTALL_PREFIX}/share/jfsh/site-functions"
  JFSH_FUNCTIONS_DIR="${JFSH_FUNCTIONS_PATH}"
  JFSH_SOURCE_FUNCTIONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/jfsh/functions")
target_link_libraries(jfsh_exec PUBLIC
  jfsh_parser jfsh_glob jfsh_builtins jfsh_history jfsh_prompt jfsh_editor
  jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_history — history file, search, deduplication.
#                Mirrors zsh Src/hist.c
# ---------------------------------------------------------------------------
add_library(jfsh_history STATIC
  src/history/history.cpp
)
target_include_directories(jfsh_history PUBLIC include)
target_link_libraries(jfsh_history PUBLIC jfsh_core jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_prompt — prompt expansion (%n %m %~ %F{} PS1/RPROMPT/PS2).
#               Mirrors zsh Src/prompt.c
# ---------------------------------------------------------------------------
add_library(jfsh_prompt STATIC
  src/prompt/prompt.cpp
)
target_include_directories(jfsh_prompt PUBLIC include)
target_link_libraries(jfsh_prompt PUBLIC jfsh_core jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_editor — interactive line editor (ZLE equivalent): vi/emacs keymaps,
#               cursor movement, word ops, tab completion, display refresh.
#               Mirrors zsh Src/Zle/{zle_main,zle_bindings,zle_keymap,
#                 zle_vi,zle_move,zle_word,zle_refresh,zle_thingy,zle_hist,
#                 compcore,complete,complist,compmatch,computil}.c
# ---------------------------------------------------------------------------
add_library(jfsh_editor STATIC
  src/editor/editor.cpp
  src/editor/keymap.cpp
  src/editor/vi.cpp
  src/editor/completion.cpp
  src/editor/compmatch.cpp
  src/editor/refresh.cpp
  src/editor/highlight.cpp
  src/editor/syntax.cpp
  src/editor/assist.cpp
)
target_include_directories(jfsh_editor PUBLIC include)
target_link_libraries(jfsh_editor PUBLIC
  jfsh_core jfsh_lexer jfsh_history jfsh_prompt jfsh_glob
  jfsh_dep_curses jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh_modules — the module interface (M10).  The framework, a port of zsh
#                Src/module.c (src/modules/module.cpp), and the shipped
#                modules live in jfsh_builtins, since they define BuiltinDefs
#                and use the builtins' helpers; src/modules/shipped.cpp,
#                which registers them with the core builtins zsh keeps in
#                modules (bindkey, sched, …), lives in jfsh_exec.
# ---------------------------------------------------------------------------
add_library(jfsh_modules INTERFACE)
target_include_directories(jfsh_modules INTERFACE include)
target_link_libraries(jfsh_modules INTERFACE jfsh_core ${CMAKE_DL_LIBS})

# ---------------------------------------------------------------------------
# jfsh_router — System 1 RUN/AGENT classifier.
#               Two backends: subprocess (calls infer.py) and TorchScript
#               (in-process, enabled with -DJFSH_USE_TORCH=ON).
# ---------------------------------------------------------------------------
add_library(jfsh_router STATIC
  src/router/router.cpp
  src/router/jeff.cpp
  src/router/jev.cpp
)
target_include_directories(jfsh_router PUBLIC include)
target_link_libraries(jfsh_router PUBLIC
  jfsh_core jfsh_dep_curl jeff_json jfsh_compiler_options)


# ---------------------------------------------------------------------------
# jfsh_agent — LLM provider abstraction + per-provider HTTP clients.
#              Providers: OpenAI, Anthropic, Ollama, OpenRouter.
# ---------------------------------------------------------------------------
add_library(jfsh_agent STATIC
  src/agent/agent.cpp
  src/agent/provider.cpp
  src/agent/openai.cpp
  src/agent/anthropic.cpp
  src/agent/ollama.cpp
  src/agent/openrouter.cpp
)
target_include_directories(jfsh_agent PUBLIC include)
target_link_libraries(jfsh_agent PUBLIC
  jfsh_core jfsh_dep_curl jfsh_dep_ssl jeff_json
  jfsh_compiler_options)

# ---------------------------------------------------------------------------
# jfsh — the shell binary
# ---------------------------------------------------------------------------
add_executable(jfsh src/main.cpp)
target_compile_definitions(jfsh PRIVATE JFSH_VERSION="${PROJECT_VERSION}")
target_link_libraries(jfsh PRIVATE
  jfsh_exec
  jfsh_modules
  jfsh_router
  jfsh_agent
  jfsh_compiler_options
)

install(TARGETS jfsh DESTINATION bin)
# A relative JFSH_FUNCTIONS_DIR stays relative here, so `cmake --install
# --prefix X` puts the library under X.
install(DIRECTORY share/jfsh/functions/ DESTINATION "${JFSH_FUNCTIONS_DIR}")
# zsh-compat-check: scans a .zshrc for what jfsh doesn't support yet (M18).
install(PROGRAMS share/jfsh/zsh-compat-check DESTINATION bin)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
option(JFSH_BUILD_TESTS "Build jfsh unit tests" ON)
if(JFSH_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
message(STATUS "")
message(STATUS "  jfsh ${PROJECT_VERSION}")
message(STATUS "  C++ standard  : ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build type    : ${CMAKE_BUILD_TYPE}")
message(STATUS "  jeff router   : connects to jeff-server (127.0.0.1:8765)")
message(STATUS "")
