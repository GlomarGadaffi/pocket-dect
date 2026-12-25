# SPDX-License-Identifier: GPL-3.0-or-later
# ESP-IDF registration. The host build is host/CMakeLists.txt. Not used by the receive-only scanner.
idf_component_register(SRC_DIRS "src"
                       INCLUDE_DIRS "include")
