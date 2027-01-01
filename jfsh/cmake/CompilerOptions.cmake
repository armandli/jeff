# jfsh compiler options — C++26 with GCC 15 / Clang 21
option(JFSH_WERROR "Treat warnings in jfsh's own code as errors (CI does)" OFF)
# Off: the program then runs on any machine of its architecture, which an
# install, a package or a CI artefact needs, and jfsh gains nothing
# measurable by it (its one SIMD user, simdjson, picks its code at run time).
option(JFSH_NATIVE_ARCH "Compile Release for this machine's CPU only (-march=native)" OFF)
set(JFSH_SANITIZE "" CACHE STRING
    "Sanitizers to build everything with, as -fsanitize takes them, e.g. address,undefined")

add_library(jfsh_compiler_options INTERFACE)

target_compile_features(jfsh_compiler_options INTERFACE cxx_std_26)

target_compile_options(jfsh_compiler_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  $<$<BOOL:${JFSH_WERROR}>:-Werror>
  $<$<CXX_COMPILER_ID:GNU>:
      -Wduplicated-cond
      -Wlogical-op
      -fdiagnostics-color=always
  >
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:
      -Wno-gnu-zero-variadic-macro-arguments
      -fcolor-diagnostics
  >
  $<$<CONFIG:Release>: -O3 -DNDEBUG>
  $<$<AND:$<CONFIG:Release>,$<BOOL:${JFSH_NATIVE_ARCH}>>: -march=native>
  $<$<CONFIG:Debug>:   -O0 -g -fno-omit-frame-pointer>
  $<$<CONFIG:RelWithDebInfo>: -O2 -g>
)

# The third-party code too (GoogleTest, simdjson): AddressSanitizer takes a
# container that instrumented and plain code share for an overflow.  An
# undefined behaviour ends the program, so that a test fails by it.
if(JFSH_SANITIZE)
  add_compile_options(-fsanitize=${JFSH_SANITIZE} -fno-sanitize-recover=all
                      -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${JFSH_SANITIZE})
  target_compile_definitions(jfsh_compiler_options INTERFACE JFSH_SANITIZED=1)
endif()
