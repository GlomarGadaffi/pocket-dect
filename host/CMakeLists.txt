# SPDX-License-Identifier: GPL-3.0-or-later
# Host build and tests. Picks everything up by glob; adding a module or a test needs no edit here.
#
#   components/<name>/include, components/<name>/src/*.c   library <name>
#   host/synth/include,        host/synth/src/*.c          library dect_synth
#   host/tests/*_test.c                                    one executable and one ctest entry each
#   host/tools/*.c                                         one executable each
# dect_decode is also run over files written by dect_e2e_test (end of this file).
#
# A test or tool links the libraries whose headers it #includes (directly), and each library the
# libraries its own files include. Only libraries that are needed get built.
#
# DECT_ONLY (environment variable, names separated by commas): configure only the tests and tools
# whose name starts with one of them, so a half-written module elsewhere does not break your build.
#   DECT_ONLY=dect_mac cmd //c "tools\\hosttest.cmd build-mac"
cmake_minimum_required(VERSION 3.20)
project(pocket_dect_host C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
enable_testing()

get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

if(MSVC)
  add_compile_options(/W4 /WX)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Werror)
  link_libraries(m)
endif()
add_compile_definitions(DECT_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

# Libraries and the headers each one owns.
file(GLOB module_dirs "${repo}/components/*")
list(APPEND module_dirs "${repo}/host/synth")
set(libs "")
foreach(dir IN LISTS module_dirs)
  if(NOT IS_DIRECTORY "${dir}")
    continue()
  endif()
  get_filename_component(name "${dir}" NAME)
  if(dir STREQUAL "${repo}/host/synth")
    set(name dect_synth)
  endif()
  if(IS_DIRECTORY "${dir}/include")
    include_directories("${dir}/include")
  endif()
  file(GLOB_RECURSE srcs "${dir}/src/*.c")
  if(NOT srcs)
    continue() # header-only, or not written yet
  endif()
  add_library(${name} STATIC EXCLUDE_FROM_ALL ${srcs})
  list(APPEND libs ${name})
  file(GLOB hdrs "${dir}/include/*.h")
  foreach(h IN LISTS hdrs)
    get_filename_component(hn "${h}" NAME)
    set_property(GLOBAL PROPERTY "dect_owner_${hn}" ${name})
  endforeach()
  file(GLOB_RECURSE priv "${dir}/src/*.h")
  set(files_${name} ${srcs} ${hdrs} ${priv})
endforeach()

# Link `target` with the libraries that own the headers included by the files that follow.
function(dect_link target)
  set(deps "")
  foreach(f IN LISTS ARGN)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${f}")
    file(STRINGS "${f}" lines REGEX "^[ \t]*#[ \t]*include[ \t]*\"")
    foreach(line IN LISTS lines)
      if(line MATCHES "\"([A-Za-z0-9_]+\\.h)\"")
        get_property(owner GLOBAL PROPERTY "dect_owner_${CMAKE_MATCH_1}")
        if(owner AND NOT owner STREQUAL target)
          list(APPEND deps ${owner})
        endif()
      endif()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES deps)
  if(deps)
    target_link_libraries(${target} PUBLIC ${deps})
  endif()
endfunction()

foreach(name IN LISTS libs)
  dect_link(${name} ${files_${name}})
endforeach()

string(REPLACE "," ";" only "$ENV{DECT_ONLY}")
function(dect_selected name out)
  set(${out} TRUE PARENT_SCOPE)
  if(only)
    set(${out} FALSE PARENT_SCOPE)
    foreach(prefix IN LISTS only)
      string(FIND "${name}" "${prefix}" at)
      if(at EQUAL 0)
        set(${out} TRUE PARENT_SCOPE)
      endif()
    endforeach()
  endif()
endfunction()

file(GLOB tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.c")
foreach(src IN LISTS tests)
  get_filename_component(name "${src}" NAME_WE)
  dect_selected(${name} use)
  if(use)
    add_executable(${name} "${src}")
    dect_link(${name} "${src}")
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 600)
  endif()
endforeach()

file(GLOB tools "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.c")
foreach(src IN LISTS tools)
  get_filename_component(name "${src}" NAME_WE)
  dect_selected(${name} use)
  if(use)
    add_executable(${name} "${src}")
    dect_link(${name} "${src}")
  endif()
endforeach()

# The firmware's receive-only gate, run over made-up symbol lists.
dect_selected(dect_no_tx_gate use)
if(use)
  add_test(NAME dect_no_tx_gate COMMAND ${CMAKE_COMMAND} "-DGATE=${repo}/firmware/dect_scan/no_tx.cmake"
                                        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
                                        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_tx.cmake")
endif()

# The decoder over the files dect_e2e_test writes into the build directory: continuous air, noise, and the
# firmware's export text turned back into samples by tools/iq_plot.py.
if(TARGET dect_e2e_test AND TARGET dect_decode)
  set_tests_properties(dect_e2e_test PROPERTIES FIXTURES_SETUP e2e_files)

  function(dect_decode_test name file expect)
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DDECODE=$<TARGET_FILE:dect_decode>" "-DFILE=${file}"
                                  "-DEXPECT=${expect}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_decode.cmake")
    set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED e2e_files TIMEOUT 600)
  endfunction()

  string(CONCAT five "5 base\\(s\\)"
         "|RFPI 00 4E B4 BD 50  confirmed[^\n]*sn 2 cn 23"
         "|RFPI 01 23 45 67 88  confirmed[^\n]*sn 5 cn 25"
         "|RFPI 02 9A BC DE F0  confirmed[^\n]*sn 9 cn 27"
         "|RFPI 00 11 22 33 40  confirmed[^\n]*sn 2 cn 24"
         "|RFPI 03 55 66 77 99  confirmed[^\n]*sn 11 cn 26")
  dect_decode_test(dect_decode_air e2e_air.iq "${five}")
  dect_decode_test(dect_decode_noise e2e_noise.iq "0 base\\(s\\)")

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME iq_plot_export COMMAND Python3::Interpreter "${repo}/tools/iq_plot.py" e2e_export.log
                                         -o e2e_export.iq)
    set_tests_properties(iq_plot_export PROPERTIES FIXTURES_REQUIRED e2e_files FIXTURES_SETUP e2e_export)
    dect_decode_test(dect_decode_export e2e_export.iq "46080 samples|RFPI 00 4E B4 BD 50")
    set_tests_properties(dect_decode_export PROPERTIES FIXTURES_REQUIRED "e2e_files;e2e_export")
  else()
    message(STATUS "Python 3 not found: the export round trip is not tested")
  endif()
endif()
