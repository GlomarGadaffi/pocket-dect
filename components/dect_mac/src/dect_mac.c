/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * A-field parsing (dect_mac.h). Sources, all ETSI V2.9.1:
 *   R-CRC          EN 300 175-3 clause 6.2.5.2
 *   header, tails  EN 300 175-3 clauses 7.1, 7.2.2 and 7.2.3
 *   RFPI classes   EN 300 175-6 clause 5
 * Field names "aN" are A-field bit numbers as used there. a0 is sent first and is the MSB of byte 0.
 */
#include <string.h>

#include "dect_mac.h"

/* g(x) = x^16 + x^10 + x^8 + x^7 + x^3 + 1, without the x^16 term. */
#define RCRC_POLY 0x0589u
#define RCRC_DATA_BYTES 6u
#define TAIL_LAST_BIT 47u /* the tail is a8..a47 */

uint16_t dect_mac_rcrc(const uint8_t data[6])
{
    uint16_t crc = 0u;
    uint32_t i;
    uint32_t bit;

    for (i = 0u; i < RCRC_DATA_BYTES; i++) {
        for (bit = 0u; bit < 8u; bit++) {
            uint32_t in = ((uint32_t)data[i] >> (7u - bit)) & 1u;
            uint32_t feedback = (((uint32_t)crc >> 15) ^ in) & 1u;

            crc = (uint16_t)((uint32_t)crc << 1);
            if (feedback != 0u) {
                crc = (uint16_t)(crc ^ RCRC_POLY);
            }
        }
    }
    /* Only the last check bit (a63) is sent inverted. */
    return (uint16_t)(crc ^ 1u);
}

static uint8_t tail_kind(uint8_t ta, uint8_t ba)
{
    static const uint8_t kinds[8] = {DECT_TAIL_CT, DECT_TAIL_CT,    DECT_TAIL_OTHER, DECT_TAIL_NT,
                                     DECT_TAIL_QT, DECT_TAIL_OTHER, DECT_TAIL_MT,    DECT_TAIL_PT};

    if (ta == DECT_TA_NT_CONNECTIONLESS && ba != 7u) { /* table 7.1 */
        return DECT_TAIL_NT;
    }
    return kinds[ta & 7u];
}

dect_status_t dect_mac_parse(const uint8_t afield[DECT_AFIELD_BYTES], dect_afield_t *out)
{
    uint16_t sent;

    if (afield == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    memset(out, 0, sizeof *out);
    sent = (uint16_t)(((uint32_t)afield[6] << 8) | (uint32_t)afield[7]);
    if (sent != dect_mac_rcrc(afield)) {
        return DECT_E_CRC;
    }
    out->header = afield[0];
    out->ta = (uint8_t)(afield[0] >> 5);
    out->ba = (uint8_t)((afield[0] >> 1) & 7u);
    out->kind = tail_kind(out->ta, out->ba);
    /* Nothing but identity and system information leaves this function. */
    if (out->kind == DECT_TAIL_NT || out->kind == DECT_TAIL_QT) {
        memcpy(out->tail, &afield[1], DECT_TAIL_BYTES);
    }
    return DECT_OK;
}

static uint64_t tail_value(const uint8_t tail[DECT_TAIL_BYTES])
{
    uint64_t v = 0u;
    uint32_t i;

    for (i = 0u; i < DECT_TAIL_BYTES; i++) {
        v = (v << 8) | tail[i];
    }
    return v;
}

/* Bits a<first>..a<last> of the tail, a<first> most significant. 8 <= first <= last <= 47 and at
 * most 32 bits wide. */
static uint32_t bits(uint64_t tail, uint32_t first, uint32_t last)
{
    uint64_t mask = ((uint64_t)1u << (last - first + 1u)) - 1u;

    return (uint32_t)((tail >> (TAIL_LAST_BIT - last)) & mask);
}

dect_status_t dect_mac_decode_rfpi(const uint8_t rfpi[DECT_RFPI_BYTES], dect_rfpi_t *out)
{
    uint64_t v;

    if (rfpi == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    memset(out, 0, sizeof *out);
    v = tail_value(rfpi);
    out->e = (uint8_t)bits(v, 8u, 8u);
    out->arc = (uint8_t)bits(v, 9u, 11u);
    switch (out->arc) {
    case 0u: /* A: EMC 16, FPN 17, RPN 3 */
        out->operator_code = bits(v, 12u, 27u);
        out->fpn = bits(v, 28u, 44u);
        out->rpn = (uint8_t)bits(v, 45u, 47u);
        break;
    case 1u: /* B: EIC 16, FPN+FPS 12, RPN 8 */
    case 2u: /* C: POC 16, FPN+FPS 12, RPN 8 */
        out->operator_code = bits(v, 12u, 27u);
        out->fpn = bits(v, 28u, 39u);
        out->rpn = (uint8_t)bits(v, 40u, 47u);
        break;
    case 3u: /* D: GOP 20, FPN 8, RPN 8 */
        out->operator_code = bits(v, 12u, 31u);
        out->fpn = bits(v, 32u, 39u);
        out->rpn = (uint8_t)bits(v, 40u, 47u);
        break;
    default: /* E and the unassigned codes: class only */
        break;
    }
    return DECT_OK;
}

dect_status_t dect_mac_decode_qt(const uint8_t tail[DECT_TAIL_BYTES], dect_qt_t *out)
{
    uint64_t v;

    if (tail == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    memset(out, 0, sizeof *out);
    v = tail_value(tail);
    out->qh = (uint8_t)bits(v, 8u, 11u);
    switch (out->qh) {
    case 0u:
    case 1u: /* static system information, clause 7.2.3.2 */
        out->kind = DECT_QT_STATIC;
        out->nr = (uint8_t)bits(v, 11u, 11u);
        out->slot_number = (uint8_t)bits(v, 12u, 15u);
        out->start_position = (uint8_t)bits(v, 16u, 17u);
        out->transceivers = (uint8_t)bits(v, 19u, 20u);
        out->ext_carriers_follow = (uint8_t)bits(v, 21u, 21u);
        out->carriers_0_9 = (uint16_t)bits(v, 22u, 31u);
        out->carrier_number = (uint8_t)bits(v, 34u, 39u);
        out->scan_carrier = (uint8_t)bits(v, 42u, 47u);
        break;
    case 2u: /* extended RF carriers part 1, clause 7.2.3.3 */
        out->kind = DECT_QT_EXT_CARRIERS;
        out->carriers_10_32 = bits(v, 12u, 34u);
        out->rf_band = (uint8_t)bits(v, 35u, 39u);
        break;
    case 6u: /* multiframe number, clause 7.2.3.7 */
        out->kind = DECT_QT_MULTIFRAME;
        out->multiframe = bits(v, 24u, 47u);
        break;
    default:
        out->kind = DECT_QT_OTHER;
        break;
    }
    return DECT_OK;
}
