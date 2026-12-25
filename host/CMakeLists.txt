# SPDX-License-Identifier: GPL-3.0-or-later
# Host build and tests. Picks everything up by glob; adding a module or a test needs no edit here.
#
#   components/<name>/include, components/<name>/src/*.c   library <name>
#   host/synth/include,        host/synth/src/*.c          library dect_synth
#   host/tests/*_test.c                                    one executable and one ctest entry each
#   host/tools/*.c                                         one executable each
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
