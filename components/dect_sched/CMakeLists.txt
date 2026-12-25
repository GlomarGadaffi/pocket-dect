# SPDX-License-Identifier: GPL-3.0-or-later
# ESP-IDF registration. The host build is host/CMakeLists.txt.
# dect_mask.h takes dect_burst_t from dect_phy.h.
idf_component_register(SRC_DIRS "src"
                       INCLUDE_DIRS "include"
                       REQUIRES dect_common dect_phy)
