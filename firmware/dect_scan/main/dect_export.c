/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <inttypes.h>
#include <stdio.h>

#include "dect_export.h"

#define CRC32_POLY 0xEDB88320u /* IEEE 802.3, reflected */

uint32_t dect_export_crc32(uint32_t crc, const uint8_t *data, size_t len)
{
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint32_t bit = 0; bit < 8u; bit++) {
            crc = (crc >> 1) ^ (CRC32_POLY & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

uint32_t dect_export_crc32_words(uint32_t crc, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const uint8_t bytes[4] = {(uint8_t)words[i], (uint8_t)(words[i] >> 8), (uint8_t)(words[i] >> 16),
                                  (uint8_t)(words[i] >> 24)};

        crc = dect_export_crc32(crc, bytes, sizeof(bytes));
    }
    return crc;
}

static dect_status_t check(const char *line, size_t capacity)
{
    if (line == NULL) {
        return DECT_E_ARG;
    }
    return capacity < DECT_EXPORT_LINE_MAX ? DECT_E_FULL : DECT_OK;
}

dect_status_t dect_export_header(char *line, size_t capacity, uint32_t samples)
{
    const dect_status_t rc = check(line, capacity);
    int n;

    if (rc != DECT_OK) {
        return rc;
    }
    if (samples == 0u) {
        return DECT_E_ARG;
    }
    n = snprintf(line, capacity, "DECTIQ1 rate=%" PRIu32 " lo_hz=%" PRIu32 " count=%" PRIu32 "\n",
                 (uint32_t)DECT_SAMPLE_RATE_HZ, (uint32_t)DECT_LO_HZ, samples);
    return n > 0 && (size_t)n < capacity ? DECT_OK : DECT_E_FULL;
}

dect_status_t dect_export_data(char *line, size_t capacity, uint32_t first, const uint32_t *words, size_t count)
{
    const dect_status_t rc = check(line, capacity);
    uint32_t any = 0;
    size_t used;
    int n;

    if (rc != DECT_OK) {
        return rc;
    }
    if (words == NULL || count < 1u || count > DECT_EXPORT_WORDS_PER_LINE) {
        return DECT_E_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        any |= words[i];
    }
    line[0] = '\0';
    if (any == 0u) {
        return DECT_OK;
    }
    /* at most 2 + 10 + 16 * 9 + 1 = 157 characters, below DECT_EXPORT_LINE_MAX */
    n = snprintf(line, capacity, "D %" PRIu32, first);
    if (n < 0) {
        return DECT_E_FULL;
    }
    used = (size_t)n;
    for (size_t i = 0; i < count; i++) {
        n = snprintf(line + used, capacity - used, " %08" PRIx32, words[i]);
        if (n < 0 || (size_t)n >= capacity - used) {
            return DECT_E_FULL;
        }
        used += (size_t)n;
    }
    n = snprintf(line + used, capacity - used, "\n");
    return n == 1 ? DECT_OK : DECT_E_FULL;
}

dect_status_t dect_export_end(char *line, size_t capacity, uint32_t crc)
{
    const dect_status_t rc = check(line, capacity);
    int n;

    if (rc != DECT_OK) {
        return rc;
    }
    n = snprintf(line, capacity, "END crc32=%08" PRIx32 "\n", crc);
    return n > 0 && (size_t)n < capacity ? DECT_OK : DECT_E_FULL;
}
