# SPDX-License-Identifier: GPL-3.0-or-later
# The OS layer esp_sdr requires (REQUIRES sdr_os). Our own, so that no AGPL file is linked.
idf_component_register(SRCS "sdr_os.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_hw_support esp_rom esp_system esp_timer freertos heap log xtensa)
