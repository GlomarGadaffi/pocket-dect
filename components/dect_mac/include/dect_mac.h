/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * A-field parsing: R-CRC, header, the identity (NT) and system information (QT) tails, RFPI.
 * ETSI EN 300 175-3 and -6; see docs/research/phy-mac-spec.md. Frozen interface.
 * Portable C11, no state. Bit a0 is bit 7 of byte 0.
 *
 * Only NT and QT tails are ever returned. Every other tail (higher-layer signalling CT, MT, paging
 * and the rest) is returned as zero bytes.
 *
 * TA = 010 with BA other than 111 is NT on a connectionless bearer (EN 300 175-3 table 7.1), which only
 * a base sends. The parser is not told the direction, so it classifies it as NT either way: use
 * dect_mac_is_identity() before showing or recording an identity.
 */
#ifndef DECT_MAC_H
#define DECT_MAC_H

#include "dect_common.h"

#define DECT_AFIELD_BYTES 8u /* header 1, tail 5, R-CRC 2 */
#define DECT_TAIL_BYTES 5u
#define DECT_RFPI_BYTES 5u

typedef enum {
    DECT_TAIL_OTHER = 0, /* TA = 101, or 010 with BA = 111 (DummyPointer and ULE, not studied) */
    DECT_TAIL_CT = 1,    /* TA = 000 or 001, never returned */
    DECT_TAIL_NT = 2,    /* TA = 011, or 010 with BA != 111: the tail is the RFPI */
    DECT_TAIL_QT = 3,    /* TA = 100, system information */
    DECT_TAIL_MT = 4,    /* TA = 110, never returned */
    DECT_TAIL_PT = 5     /* TA = 111 (paging from a base, MT from a handset), never returned */
} dect_tail_kind_t;

typedef struct {
    uint8_t header; /* a0..a7 */
    uint8_t ta;     /* a0..a2 */
    uint8_t ba;     /* a4..a6 */
    uint8_t kind;   /* dect_tail_kind_t */
    uint8_t tail[DECT_TAIL_BYTES]; /* a8..a47 for NT and QT, else zero */
} dect_afield_t;

#define DECT_TA_NT_CONNECTIONLESS 2u /* TA = 010 */

/* Non-zero if this A field, from a packet of this direction (dect_dir_t), gives an identity. a must not
 * be NULL. */
static inline int dect_mac_is_identity(const dect_afield_t *a, uint8_t direction)
{
    return a->kind == (uint8_t)DECT_TAIL_NT &&
           (a->ta != DECT_TA_NT_CONNECTIONLESS || direction == (uint8_t)DECT_DIR_FP);
}

typedef struct {
    uint8_t e;        /* a secondary identity list is available */
    uint8_t arc;      /* access rights class code: 0 A, 1 B, 2 C, 3 D, 4 E */
    uint32_t operator_code; /* EMC (A), EIC (B), POC (C), GOP (D); 0 otherwise */
    uint32_t fpn;     /* FPN (A, D) or FPN+FPS (B, C); 0 otherwise */
    uint8_t rpn;      /* radio fixed part number; 0 for class E and unknown codes */
} dect_rfpi_t;

typedef enum {
    DECT_QT_OTHER = 0,
    DECT_QT_STATIC = 1,      /* QH 0 or 1 */
    DECT_QT_EXT_CARRIERS = 2, /* QH 2 */
    DECT_QT_MULTIFRAME = 3    /* QH 6 */
} dect_qt_kind_t;

/* Fields not belonging to `kind` are zero. */
typedef struct {
    uint8_t kind; /* dect_qt_kind_t */
    uint8_t qh;   /* a8..a11 */
    /* static system information */
    uint8_t nr;            /* a11: normal or reverse half frame */
    uint8_t slot_number;   /* SN, a12..a15 */
    uint8_t start_position; /* SP, a16..a17 */
    uint8_t transceivers;  /* a19..a20 as sent */
    uint8_t ext_carriers_follow; /* a21 */
    uint16_t carriers_0_9; /* a22..a31; bit 9 = carrier 0 (a22), bit 0 = carrier 9 */
    uint8_t carrier_number; /* CN, a34..a39 */
    uint8_t scan_carrier;   /* PSCN, a42..a47 */
    /* extended RF carriers, part 1 */
    uint32_t carriers_10_32; /* a12..a34; bit 22 = carrier 10 (a12), bit 0 = carrier 32 */
    uint8_t rf_band;         /* a35..a39 */
    /* multiframe number */
    uint32_t multiframe; /* a24..a47 */
} dect_qt_t;

/* R-CRC of header + tail (a0..a47) as it appears in a48..a63. Cannot fail; data must not be NULL. */
uint16_t dect_mac_rcrc(const uint8_t data[6]);

/* Check the R-CRC and split the A field. DECT_E_CRC: *out is zeroed. DECT_E_ARG: NULL. */
dect_status_t dect_mac_parse(const uint8_t afield[DECT_AFIELD_BYTES], dect_afield_t *out);

/* Split an RFPI (the NT tail) into class fields, for display. DECT_E_ARG: NULL. */
dect_status_t dect_mac_decode_rfpi(const uint8_t rfpi[DECT_RFPI_BYTES], dect_rfpi_t *out);

/* Decode a QT tail. An unhandled QH gives DECT_OK with kind DECT_QT_OTHER. DECT_E_ARG: NULL. */
dect_status_t dect_mac_decode_qt(const uint8_t tail[DECT_TAIL_BYTES], dect_qt_t *out);

#endif /* DECT_MAC_H */
