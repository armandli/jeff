# jfsh external dependencies
include(FetchContent)

# ---- ncurses (terminal control for the line editor) -------------------------
# Optional: the editor falls back to raw-termios mode when curses is absent.
# (macOS's libncurses has the wide functions; elsewhere they are ncursesw's.)
if(NOT APPLE)
  set(CURSES_NEED_WIDE TRUE)
endif()
find_package(Curses QUIET)
add_library(jfsh_dep_curses INTERFACE IMPORTED)
if(CURSES_FOUND)
  target_include_directories(jfsh_dep_curses INTERFACE ${CURSES_INCLUDE_DIRS})
  target_link_libraries(jfsh_dep_curses INTERFACE ${CURSES_LIBRARIES})
  target_compile_definitions(jfsh_dep_curses INTERFACE JFSH_HAVE_CURSES)
  message(STATUS "jfsh: ncurses found — advanced terminal support enabled")
else()
  message(STATUS "jfsh: ncurses not found — using raw termios (install libncurses-dev for full ZLE)")
endif()

# ---- libcurl (HTTP for the router and the agent) ------------------------------
# Only its header is used here: the shell loads the library itself, when the
# router or the agent first makes a request (agent/libcurl.h).  TLS is
# libcurl's business.  By the name that has been libcurl's since 2006, where
# the loader looks for it, or on macOS the system's own.  A package of jfsh
# must name the dependency itself: no tool finds it in the program.
find_package(CURL REQUIRED)
add_library(jfsh_dep_curl INTERFACE IMPORTED)
target_include_directories(jfsh_dep_curl INTERFACE ${CURL_INCLUDE_DIRS})
if(APPLE)
  set(JFSH_LIBCURL /usr/lib/libcurl.4.dylib CACHE STRING "libcurl, as dlopen() takes it")
else()
  set(JFSH_LIBCURL libcurl.so.4 CACHE STRING "libcurl, as dlopen() takes it")
endif()

# ---- jeff_json (simdjson + utilities, shared with the top-level jeff build) ---
# Lives in the parent repo at src/json; it fetches and pins simdjson itself.
if(NOT TARGET jeff_json)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../src/json
                   ${CMAKE_CURRENT_BINARY_DIR}/jeff_json)
  target_compile_options(jeff_json PRIVATE $<$<BOOL:${JFSH_WERROR}>:-Werror>)
endif()

# (LibTorch is not used by the shell — inference runs in jeff-server.)

# ---- PCRE2 (zsh/pcre module in M10 Phase 2c) --------------------------------
# Optional: when PCRE2 is missing, the pcre_* builtins return "not built in"
# but zsh/pcre still registers so `zmodload zsh/pcre` prints the expected
# error wording.  Debian/Ubuntu: `apt-get install libpcre2-dev`.
find_package(PkgConfig QUIET)
add_library(jfsh_dep_pcre2 INTERFACE IMPORTED)
if(PkgConfig_FOUND)
  pkg_check_modules(PCRE2 QUIET libpcre2-8)
endif()
if(PCRE2_FOUND)
  target_include_directories(jfsh_dep_pcre2 INTERFACE ${PCRE2_INCLUDE_DIRS})
  target_link_libraries(jfsh_dep_pcre2 INTERFACE ${PCRE2_LIBRARIES})
  target_compile_definitions(jfsh_dep_pcre2 INTERFACE JFSH_HAVE_PCRE2
                             PCRE2_CODE_UNIT_WIDTH=8)
  message(STATUS "jfsh: PCRE2 found — zsh/pcre fully functional")
else()
  message(STATUS "jfsh: PCRE2 not found — zsh/pcre builtins will be stubs (install libpcre2-dev)")
endif()

# ---- GDBM / dbopen / ndbm (zsh/db/gdbm in M11) ---------------------------------
# GDBM when present; otherwise the BSD libc's dbopen() hash (macOS, the BSDs),
# which keeps the database in the very file named; otherwise the POSIX ndbm
# interface (in libgdbm_compat on Linux); otherwise the ztie builtins are stubs.
include(CheckIncludeFileCXX)
include(CheckSymbolExists)
add_library(jfsh_dep_dbm INTERFACE IMPORTED)
find_path(GDBM_INCLUDE_DIR gdbm.h)
find_library(GDBM_LIBRARY gdbm)
if(GDBM_INCLUDE_DIR AND GDBM_LIBRARY)
  target_include_directories(jfsh_dep_dbm INTERFACE ${GDBM_INCLUDE_DIR})
  target_link_libraries(jfsh_dep_dbm INTERFACE ${GDBM_LIBRARY})
  target_compile_definitions(jfsh_dep_dbm INTERFACE JFSH_HAVE_GDBM)
  message(STATUS "jfsh: GDBM found — zsh/db/gdbm uses GDBM")
else()
  check_symbol_exists(dbopen "sys/types.h;fcntl.h;limits.h;db.h" JFSH_DBOPEN_IN_LIBC)
  if(JFSH_DBOPEN_IN_LIBC)
    target_compile_definitions(jfsh_dep_dbm INTERFACE JFSH_HAVE_DBOPEN)
    message(STATUS "jfsh: GDBM not found — zsh/db/gdbm uses libc's dbopen")
  else()
    check_include_file_cxx(ndbm.h JFSH_HAVE_NDBM_H)
    if(JFSH_HAVE_NDBM_H)
      check_symbol_exists(dbm_open ndbm.h JFSH_NDBM_IN_LIBC)
      if(NOT JFSH_NDBM_IN_LIBC)
        find_library(GDBM_COMPAT_LIBRARY gdbm_compat)
      endif()
      if(JFSH_NDBM_IN_LIBC OR GDBM_COMPAT_LIBRARY)
        target_compile_definitions(jfsh_dep_dbm INTERFACE JFSH_HAVE_NDBM)
        if(GDBM_COMPAT_LIBRARY)
          target_link_libraries(jfsh_dep_dbm INTERFACE ${GDBM_COMPAT_LIBRARY})
        endif()
        message(STATUS "jfsh: GDBM not found — zsh/db/gdbm uses ndbm")
      endif()
    endif()
  endif()
endif()

# ---- libcap (zsh/cap in M11, Linux only) -----------------------------------------
add_library(jfsh_dep_cap INTERFACE IMPORTED)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_path(CAP_INCLUDE_DIR sys/capability.h)
  find_library(CAP_LIBRARY cap)
  if(CAP_INCLUDE_DIR AND CAP_LIBRARY)
    target_include_directories(jfsh_dep_cap INTERFACE ${CAP_INCLUDE_DIR})
    target_link_libraries(jfsh_dep_cap INTERFACE ${CAP_LIBRARY})
    target_compile_definitions(jfsh_dep_cap INTERFACE JFSH_HAVE_LIBCAP)
    message(STATUS "jfsh: libcap found — zsh/cap enabled")
  endif()
endif()

# ---- threads (async agent calls) --------------------------------------------
find_package(Threads REQUIRED)

# ---- iconv (\u and \U in a locale other than UTF-8) ----------------------
find_package(Iconv REQUIRED)
