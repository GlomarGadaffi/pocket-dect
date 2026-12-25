# SPDX-License-Identifier: GPL-3.0-or-later
# dect_scan: receive-only DECT 6.0 identity scanner, ESP32-S3, ESP-IDF 6.1.1.
#   idf.py -C firmware/dect_scan set-target esp32s3 build
cmake_minimum_required(VERSION 3.22)

# Everything is vendored: no component manager, no network at configure time.
set(ENV{IDF_COMPONENT_MANAGER} 0)
# From upstream only esp_sdr is linked: its neighbours in components/common are AGPL.
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../../third_party/NoModem/components/common/esp_sdr"
    "${CMAKE_CURRENT_LIST_DIR}/../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only main and what it requires.
idf_build_set_property(MINIMAL_BUILD ON)
project(dect_scan)

# The build fails if the linked image holds a transmit entry point.
add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
  COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_NM}" "-DELF=$<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>"
          -P "${CMAKE_CURRENT_LIST_DIR}/no_tx.cmake"
  VERBATIM)
