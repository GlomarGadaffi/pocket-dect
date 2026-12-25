/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The board's crystal correction in NVS: namespace "board", key "xtal_ppb", as upstream's board_xtal names it
 * (third_party/NoModem/components/common/board_xtal/include/board_xtal.h), so a value that upstream's cell_scan
 * measured is picked up. Flash writes stall the CPU: store and clear only while the radio is idle.
 */
#ifndef CRYSTAL_H
#define CRYSTAL_H

#include <stdint.h>

#include "esp_err.h"

#define CRYSTAL_MAX_PPB 50000

/* Bring NVS up once. A full or old-format partition is reported, never erased here. */
esp_err_t crystal_init(void);
/* ESP_ERR_NVS_NOT_FOUND: nothing stored. ESP_ERR_INVALID_SIZE: stored value out of range. */
esp_err_t crystal_load(int32_t *ppb);
esp_err_t crystal_store(int32_t ppb);
esp_err_t crystal_clear(void);

#endif /* CRYSTAL_H */
