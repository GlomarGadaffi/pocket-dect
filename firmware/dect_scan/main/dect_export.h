/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The text form of a raw capture export (docs/ARCHITECTURE.md section 8), read by tools/iq_plot.py:
 *
 *   DECTIQ1 rate=16000000 lo_hz=1924128000 count=<samples>
 *   D <first sample> <1 to 16 words, each 8 hex digits, separated by spaces>
 *   END crc32=<8 hex digits>
 *
 * A D line whose words are all zero may be left out. The CRC is CRC-32 (IEEE 802.3, as zlib) of all `samples`
 * words, little-endian, the left-out ones included. Portable C11, host tested. The words passed in must come from
 * dect_mask_read().
 */
#ifndef DECT_EXPORT_H
#define DECT_EXPORT_H

#include <stddef.h>
#include <stdint.h>

#include "dect_common.h"

#define DECT_EXPORT_WORDS_PER_LINE 16u
#define DECT_EXPORT_LINE_MAX 192u

/* CRC-32 continued over `len` bytes; start with 0. data may be NULL only if len is 0. */
uint32_t dect_export_crc32(uint32_t crc, const uint8_t *data, size_t len);
/* The same over words taken little-endian. */
uint32_t dect_export_crc32_words(uint32_t crc, const uint32_t *words, size_t count);

/* Each writes one line, with its newline, as a string. DECT_E_ARG: NULL or a bad count. DECT_E_FULL: capacity is
 * below DECT_EXPORT_LINE_MAX. */
dect_status_t dect_export_header(char *line, size_t capacity, uint32_t samples);
/* Leaves an empty string if every word is zero. count is 1..DECT_EXPORT_WORDS_PER_LINE. */
dect_status_t dect_export_data(char *line, size_t capacity, uint32_t first, const uint32_t *words, size_t count);
dect_status_t dect_export_end(char *line, size_t capacity, uint32_t crc);

#endif /* DECT_EXPORT_H */
