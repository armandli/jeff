# Run by `cmake --install' before anything is copied.  Makes the prefix, for
# everything after it, an absolute path (from the directory the install was
# called in), and refuses what CMake's lists, of which the files installed are
# one, can't hold: WriteManifest.cmake would list nothing, or the wrong files.
if(NOT CMAKE_INSTALL_PREFIX STREQUAL "")   # ("" is /)
  cmake_path(ABSOLUTE_PATH CMAKE_INSTALL_PREFIX NORMALIZE)
  string(REGEX REPLACE "/$" "" CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")
endif()
if(CMAKE_INSTALL_PREFIX MATCHES "[][;\\\n]")
  message(FATAL_ERROR "install: the prefix may not have any of [ ] ; \\ or a newline in it: "
                      "${CMAKE_INSTALL_PREFIX}")
endif()
set(_list "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/jfsh/install_manifest.txt")
if(EXISTS "${_list}")
  file(READ "${_list}" _old)
  if(_old MATCHES "[][;\\]")
    message(FATAL_ERROR "install: a line with [ ] ; or \\, which no install wrote, in ${_list}")
  endif()
else()   # (EXISTS is false for what can't be read, too)
  execute_process(COMMAND test -e "${_list}" RESULT_VARIABLE _missing)
  if(_missing EQUAL 0)
    message(FATAL_ERROR "install: can't read ${_list}, which lists what is installed there")
  endif()
endif()
