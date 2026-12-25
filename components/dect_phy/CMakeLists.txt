# SPDX-License-Identifier: GPL-3.0-or-later
# ESP-IDF registration. The host build is host/CMakeLists.txt.
idf_component_register(SRC_DIRS "src"
                       INCLUDE_DIRS "include"
                       REQUIRES dect_common)
# The receive loops run for every capture; the project is otherwise built for size.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
