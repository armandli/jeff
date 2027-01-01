# jfsh unit tests (GoogleTest). GoogleTest is pinned once for the whole repo in
# ../cmake/FetchGoogleTest.cmake; the jeff_json tests live in the top-level tests/.

include(${PROJECT_SOURCE_DIR}/../cmake/FetchGoogleTest.cmake)

add_executable(jfsh_tests
  agent_test.cpp
  builtins_test.cpp
  completion_test.cpp
  compsys_test.cpp
  computil_test.cpp
  compound_test.cpp
  async_trap_test.cpp
  coproc_test.cpp
  cond_test.cpp
  curses_m11_review_test.cpp
  editor_test.cpp
  emulate_test.cpp
  emulate_m12_review_test.cpp
  followups_m12_test.cpp
  exec_test.cpp
  fdalloc_test.cpp
  glob_test.cpp
  history_test.cpp
  privileged_test.cpp
  interactive_test.cpp
  jobs_test.cpp
  lexer_test.cpp
  math_test.cpp
  modules_test.cpp
  modules_m10_review_test.cpp
  modules_m11_test.cpp
  modules_m11_review_test.cpp
  nameref_test.cpp
  typeset_m19d_test.cpp
  zftp_m11_review_test.cpp
  compctl_m11_review_test.cpp
  compat_rc_test.cpp
  params_test.cpp
  parser_test.cpp
  prompt_test.cpp
  prompt_themes_test.cpp
  realworld_m20b_test.cpp
  locale_options_m20c_test.cpp
  zpty_m20d_test.cpp
  heredoc_runhelp_m20e_test.cpp
  print_alias_m20f_test.cpp
  typeset_m20g_test.cpp
  param_expansion_m20h_test.cpp
  funcdef_m20i_test.cpp
  options_m20j_test.cpp
  private_m20k_test.cpp
  subscript_cmdsubst_m20l_test.cpp
  grammar_xtrace_m20m_test.cpp
  arith_execution_m20n_test.cpp
  small_classes_m20o_test.cpp
  gdbm_m20p_test.cpp
  multibyte_m20q_test.cpp
  completion_m20r_test.cpp
  small_leftovers_m20s_test.cpp
  prefix_assign_m20t_test.cpp
  subscript_errors_m20u_test.cpp
  dirs_m20v_test.cpp
  small_leftovers_m20w_test.cpp
  parser_leftovers_m20x_test.cpp
  expansion_leftovers_m20y_test.cpp
  expansion_leftovers_m20aa_test.cpp
  expansion_leftovers_m20bb_test.cpp
  expansion_regressions_m20cc_test.cpp
  words_patterns_m20dd_test.cpp
  math_subscripts_m20ee_test.cpp
  words_leaving_m20ff_test.cpp
  leaving_xtrace_m20gg_test.cpp
  chains_replacements_m20hh_test.cpp
  parser_patterns_m20ii_test.cpp
  joins_flags_m20jj_test.cpp
  pieces_leftovers_m20kk_test.cpp
  reading_m20ll_test.cpp
  prompt_errors_m20mm_test.cpp
  global_aliases_m20nn_test.cpp
  redirections_aliases_m20oo_test.cpp
  sh_scripts_m20pp_test.cpp
  install_m20qq_test.cpp
  linux_m20qq_test.cpp
  man_m20rr_test.cpp
  requests_m20rr_test.cpp
  exit_paths_m20z_test.cpp
  signals_test.cpp
  startup_test.cpp
  subst_m13_test.cpp
  expansion_m13_review_test.cpp
  subst_m13b_test.cpp
  subst_test.cpp
  zcompile_test.cpp
  test_environment.cpp
)
target_link_libraries(jfsh_tests PRIVATE
  # jfsh_exec brings jfsh_parser, jfsh_lexer, jfsh_core, jfsh_glob, jfsh_builtins,
  # jfsh_history, jfsh_prompt and jfsh_editor; naming them here too put them on the
  # link line twice, which Apple's ld warns about.
  jfsh_exec jfsh_agent jfsh_router
  GTest::gtest_main
  jfsh_compiler_options
)
# The interactive tests drive the jfsh binary through a pseudo-terminal.
add_dependencies(jfsh_tests jfsh)
target_compile_definitions(jfsh_tests PRIVATE JFSH_BINARY="$<TARGET_FILE:jfsh>"
  JFSH_COMPAT_CHECK="${PROJECT_SOURCE_DIR}/share/jfsh/zsh-compat-check"
  # For the test that installs jfsh under a scratch prefix.
  JFSH_CMAKE="${CMAKE_COMMAND}" JFSH_BUILD_TREE="${PROJECT_BINARY_DIR}"
  JFSH_SOURCE_TREE="${PROJECT_SOURCE_DIR}" JFSH_PREFIX="${CMAKE_INSTALL_PREFIX}"
  JFSH_TEST_VERSION="${PROJECT_VERSION}")
# Lets the tests include the shared fixture as <shell_fixture.h>.
target_include_directories(jfsh_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(jfsh_tests PRIVATE util)   # forkpty
endif()

# No test may hang the suite: each gets two minutes, and a build with
# sanitizers, which is several times slower, ten.  (--timeout: seconds for
# a chunk of a .ztst file, 15 otherwise, which a busy CI machine can need.)
if(JFSH_SANITIZE)
  set(JFSH_TEST_TIMEOUT 600)
  set(JFSH_ZTST_TIMEOUT 900)
  set(JFSH_ZTST_ARGS --timeout 120)
else()
  set(JFSH_TEST_TIMEOUT 120)
  set(JFSH_ZTST_TIMEOUT 300)
  set(JFSH_ZTST_ARGS --timeout 60)
endif()
gtest_discover_tests(jfsh_tests PROPERTIES TIMEOUT ${JFSH_TEST_TIMEOUT})

# zsh's own test suite (Test/*.ztst, vendored in ztst/zsh-5.9), run by
# jfsh_ztst (ztst_runner.cpp) with the skip list ztst/skip.txt: one CTest
# test per file, labelled `ztst'.
add_executable(jfsh_ztst ztst_runner.cpp)
target_include_directories(jfsh_ztst PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(jfsh_ztst PRIVATE jfsh_compiler_options)
add_dependencies(jfsh_ztst jfsh)
target_compile_definitions(jfsh_ztst PRIVATE JFSH_BINARY="$<TARGET_FILE:jfsh>"
  JFSH_ZTST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ztst"
  JFSH_FUNCTIONS_DIR="${PROJECT_SOURCE_DIR}/share/jfsh/functions")
file(GLOB JFSH_ZTST_FILES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/ztst/zsh-5.9/Test/*.ztst)
foreach(file ${JFSH_ZTST_FILES})
  get_filename_component(name ${file} NAME_WE)
  add_test(NAME ztst.${name} COMMAND jfsh_ztst ${JFSH_ZTST_ARGS} ${name})
  set_tests_properties(ztst.${name} PROPERTIES LABELS ztst TIMEOUT ${JFSH_ZTST_TIMEOUT})
endforeach()

# The zsh compatibility corpus (compat/*.zsh against zsh 5.9's recorded
# output) and the ztst runner's self-test, labelled `compat'.  `make
# compat-regen' records zsh's output.
add_executable(jfsh_compat_tests compat_test.cpp)
target_link_libraries(jfsh_compat_tests PRIVATE jfsh_exec GTest::gtest_main jfsh_compiler_options)
add_dependencies(jfsh_compat_tests jfsh jfsh_ztst)
target_compile_definitions(jfsh_compat_tests PRIVATE JFSH_BINARY="$<TARGET_FILE:jfsh>"
  JFSH_COMPAT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/compat"
  JFSH_ZTST="$<TARGET_FILE:jfsh_ztst>" JFSH_ZTST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ztst")
target_include_directories(jfsh_compat_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
gtest_discover_tests(jfsh_compat_tests PROPERTIES TIMEOUT ${JFSH_TEST_TIMEOUT} LABELS compat)

# The real-world .zshrc corpus (M20 phase 20b): oh-my-zsh, prezto,
# powerlevel10k and starship's zsh integration started on a pty under zsh
# 5.9 and under jfsh, their screens, completions and start times compared
# (realworld/realworld.py, known differences in realworld/expected.txt);
# one test per setup, labelled `realworld'.  The frameworks are fetched by
# `make realworld-fetch' (realworld/fetch.sh) into build/realworld, or
# $JFSH_REALWORLD_DIR; without them the tests are skipped.  `make
# test-jfsh' leaves them out: `make test-jfsh-realworld' runs them.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  foreach(setup omz omz-themes omz-p10k p10k prezto starship)
    add_test(NAME realworld.${setup}
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/realworld/realworld.py
                     --jfsh $<TARGET_FILE:jfsh> ${setup})
    set_tests_properties(realworld.${setup} PROPERTIES LABELS realworld SKIP_RETURN_CODE 77
                         TIMEOUT 600)
  endforeach()
endif()
