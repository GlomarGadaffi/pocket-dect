# SPDX-License-Identifier: GPL-3.0-or-later
# Receive-only gate, run after the link:  cmake -DNM=<nm> -DELF=<elf> -P no_tx.cmake
# In the style of third_party/NoModem/apps/cell_scan/no_tx.cmake, with more names and a presence check.
#
# What it does not prove: force_txon_mode stays linked (it comes with the vendor object that holds
# force_rx_gain), and the closed PHY's own calibration may emit RF. "No transmit entry point linked" is not
# "never radiates".
if(NOT NM OR NOT ELF)
  message(FATAL_ERROR "no_tx: NM and ELF must be given")
endif()
execute_process(COMMAND ${NM} ${ELF} OUTPUT_VARIABLE syms RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "no_tx: ${NM} failed on ${ELF} (${rc})")
endif()
# By prefix, so compiler clones (.constprop.0, .isra.0, .part.0) count too.
string(REGEX MATCHALL
       " [TtWw] (esp_sdr_tx_|esp_sdr_dac_|force_tx_gain|esp_wifi_80211_tx|esp_wifi_start|esp_bt_controller_)[^\r\n]*"
       tx "${syms}")
# The RF certification transmit functions of Espressif's librftest, which CONFIG_ESP_PHY_ENABLE_CERT_TEST links
# (ESP-IDF 6.1.1 components/esp_phy/include/esp_phy_cert_test.h). Whole names only, or a compiler clone of one:
# the receive path keeps other names holding "tx" (stop_tx_tone). host/tests/check_no_tx.cmake tests the list.
string(REGEX MATCHALL
       " [TtWw] (esp_phy_(wifi|ble|bt)_[a-z0-9_]*tx[a-z0-9_]*|esp_phy_tx_[a-z0-9_]*|bt_tx_tone|tx_contin_en)([.][^\r\n]*)?[\r\n]"
       cert "${syms}\n")
list(APPEND tx ${cert})
if(tx)
  message(FATAL_ERROR "no_tx: transmit code linked into a receive-only image:${tx}")
endif()
# An empty or unrelated symbol list must not pass.
string(REGEX MATCH " [Tt] esp_sdr_rx_capture_span_at[\r\n]" rx "${syms}\n")
if(NOT rx)
  message(FATAL_ERROR "no_tx: esp_sdr_rx_capture_span_at not found in ${ELF}: this check is not seeing the image")
endif()
message(STATUS "no_tx: no transmit entry point in ${ELF}")
