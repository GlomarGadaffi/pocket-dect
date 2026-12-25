# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(SRCS "app_main.c" "console_io.c" "crystal.c" "radio.c" "dect_cmd.c" "dect_export.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES dect_common dect_phy dect_mac dect_sched esp_sdr sdr_os
                                     esp_hal_usb esp_system esp_timer freertos log nvs_flash soc)
