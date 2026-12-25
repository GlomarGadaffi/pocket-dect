# SPDX-License-Identifier: GPL-3.0-or-later
# Test of firmware/dect_scan/no_tx.cmake, the firmware's receive-only gate, against made-up symbol lists:
#   cmake -DGATE=<no_tx.cmake> -DWORK=<dir> -P check_no_tx.cmake
# `cmake -E cat <list>` stands in for `nm <elf>`.
#
# The transmit names are those of ESP-IDF 6.1.1 components/esp_phy/include/esp_phy_cert_test.h and of librftest
# (CONFIG_ESP_PHY_ENABLE_CERT_TEST links it), and esp_sdr's own.
if(NOT GATE OR NOT WORK)
  message(FATAL_ERROR "check_no_tx: GATE and WORK must be given")
endif()

set(rx "42000000 T esp_sdr_rx_capture_span_at\n")
# Receive-side and configuration names that must not be taken for transmit entry points. stop_tx_tone is called by
# the receive path; the others only look like the banned names.
set(innocent esp_phy_wifi_rx esp_phy_ble_rx esp_phy_get_rx_result esp_phy_reduce_tx_power
             esp_phy_test_start_stop force_rx_gain force_txon_mode stop_tx_tone bt_bb_get_tx_pwr_table
             my_tx_contin_enable phy_stop_tx_tone my_wifitxout tx_a_frame_count)
set(banned esp_phy_wifi_tx esp_phy_wifi_tx_tone esp_phy_ble_tx esp_phy_bt_tx_tone esp_phy_tx_contin_en
           bt_tx_tone tx_contin_en
           esp_phy_wifi_tx.constprop.0 tx_contin_en.part.0
           esp_sdr_tx_frame esp_sdr_dac_begin force_tx_gain esp_wifi_80211_tx esp_wifi_start
           esp_bt_controller_init
           # librftest's own functions, which the esp_phy_* wrappers call
           wifiscwout wifitxout wifitxout_func esp_tx_func esp_tx_func_org WifiTxStart tx_a_frame tx_data_frame
           test_tx_frame trig_tx_frame tx_cont_cfg force_txtone force_ble_tx_gain test_txtone_pwr get_rx_tone_pwr
           wifitxout_func.isra.0)

set(failures 0)

function(run_gate symbols out)
  file(WRITE "${WORK}/no_tx_symbols.txt" "${symbols}")
  execute_process(COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_COMMAND};-E;cat" "-DELF=${WORK}/no_tx_symbols.txt"
                          -P "${GATE}"
                  RESULT_VARIABLE rc OUTPUT_VARIABLE text ERROR_VARIABLE text)
  set(${out} "${rc}" PARENT_SCOPE)
  set(gate_text "${text}" PARENT_SCOPE)
endfunction()

set(clean "${rx}")
foreach(name IN LISTS innocent)
  string(APPEND clean "42000100 T ${name}\n")
endforeach()
run_gate("${clean}" rc)
if(NOT rc EQUAL 0)
  message(SEND_ERROR "a receive-only image was refused:\n${gate_text}")
endif()

foreach(name IN LISTS banned)
  # first and last line of the list, as a global, a local and a weak symbol
  foreach(kind T t W)
    run_gate("42000100 ${kind} ${name}\n${rx}" first)
    run_gate("${rx}42000100 ${kind} ${name}\n" last)
    if(first EQUAL 0 OR last EQUAL 0)
      message(SEND_ERROR "the gate passed an image holding '${kind} ${name}'")
      break()
    endif()
    string(FIND "${gate_text}" "transmit code linked" at)
    if(at EQUAL -1)
      message(SEND_ERROR "'${name}': the gate failed for another reason:\n${gate_text}")
      break()
    endif()
  endforeach()
endforeach()

# an empty list must not pass
run_gate("" rc)
if(rc EQUAL 0)
  message(SEND_ERROR "the gate passed an empty symbol list")
endif()
