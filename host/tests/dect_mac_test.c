/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Tests for dect_mac and dect_tracker.
 *
 * Expected values do not come from the code under test:
 *  - header, tail and RFPI bytes: a public capture of a real base (docs/research/phy-mac-spec.md
 *    section 11; the capture stores zeros for the R-CRC, so the CRC values are computed from the
 *    specification and checked against two third-party implementations there);
 *  - ref_rcrc(): polynomial long division written here from EN 300 175-3 clause 6.2.5.2;
 *  - field layouts: EN 300 175-3 V2.9.1 clause 7.2.3 and EN 300 175-6 V2.9.1 clause 5.
 * No R-CRC here has been checked against bits taken off the air.
 */
#include <stdio.h>
#include <string.h>

#include "dect_mac.h"
#include "dect_tracker.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        g_checks++;                                                     \
        if (!(cond)) {                                                  \
            g_failures++;                                               \
            if (g_failures <= 40u) {                                    \
                printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            }                                                           \
        }                                                               \
    } while (0)

#define FRAME ((uint64_t)160000u)

/* ---------------------------------------------------------------- helpers */

static uint32_t g_rng = 0x6D2B79F5u;

static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* EN 300 175-3 6.2.5.2: data a0..a47 as the high terms of the dividend, g(x) = 0x10589, the last
 * check bit inverted. Plain long division over the 64-bit word. */
static uint16_t ref_rcrc(const uint8_t data[6])
{
    uint64_t v = 0u;
    unsigned i;
    int bit;

    for (i = 0u; i < 6u; i++) {
        v = (v << 8) | data[i];
    }
    v <<= 16;
    for (bit = 63; bit >= 16; bit--) {
        if (((v >> bit) & 1u) != 0u) {
            v ^= (uint64_t)0x10589u << (bit - 16);
        }
    }
    return (uint16_t)((uint16_t)v ^ 1u);
}

static void make_afield(uint8_t header, const uint8_t tail[5], uint8_t out[8])
{
    uint16_t crc;

    out[0] = header;
    memcpy(&out[1], tail, 5u);
    crc = ref_rcrc(out);
    out[6] = (uint8_t)(crc >> 8);
    out[7] = (uint8_t)(crc & 0xFFu);
}

static int all_zero(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;

    for (i = 0u; i < n; i++) {
        if (b[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- R-CRC and parse */

typedef struct {
    uint8_t data[6];
    uint16_t crc;
} vector_t;

static const vector_t g_vectors[] = {
    {{0x6E, 0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0x8A9E}, /* NT */
    {{0x8E, 0x0A, 0x03, 0xFF, 0x02, 0x07}, 0x7AED}, /* QT static, PSCN 7 */
    {{0x8E, 0x0A, 0x03, 0xFF, 0x02, 0x05}, 0x71FF}, /* QT static, PSCN 5 */
    {{0x8E, 0x6F, 0x0F, 0xF9, 0x27, 0x1F}, 0x7C9E}, /* QT multiframe number */
    {{0x8E, 0x30, 0x51, 0x10, 0xCA, 0x00}, 0xEC05}, /* QT fixed part capabilities */
    {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 0x0001}, /* follows from the rule */
};
#define VECTORS (sizeof(g_vectors) / sizeof(g_vectors[0]))

static void test_rcrc(void)
{
    size_t v;
    unsigned i;

    for (v = 0u; v < VECTORS; v++) {
        CHECK(ref_rcrc(g_vectors[v].data) == g_vectors[v].crc); /* the oracle itself */
        CHECK(dect_mac_rcrc(g_vectors[v].data) == g_vectors[v].crc);
    }
    for (i = 0u; i < 20000u; i++) {
        uint8_t d[6];
        unsigned j;

        for (j = 0u; j < 6u; j++) {
            d[j] = (uint8_t)rnd();
        }
        CHECK(dect_mac_rcrc(d) == ref_rcrc(d));
    }
}

static void test_parse_vectors(void)
{
    size_t v;

    for (v = 0u; v < VECTORS; v++) {
        uint8_t a[8];
        dect_afield_t f;
        unsigned bit;
        unsigned i;

        memcpy(a, g_vectors[v].data, 6u);
        a[6] = (uint8_t)(g_vectors[v].crc >> 8);
        a[7] = (uint8_t)(g_vectors[v].crc & 0xFFu);
        memset(&f, 0x55, sizeof f);
        CHECK(dect_mac_parse(a, &f) == DECT_OK);
        CHECK(f.header == a[0]);
        if (a[0] == 0x6Eu) {
            CHECK(f.ta == 3u && f.ba == 7u && f.kind == DECT_TAIL_NT);
            CHECK(memcmp(f.tail, &a[1], 5u) == 0);
        } else if (a[0] == 0x8Eu) {
            CHECK(f.ta == 4u && f.ba == 7u && f.kind == DECT_TAIL_QT);
            CHECK(memcmp(f.tail, &a[1], 5u) == 0);
        } else {
            CHECK(f.ta == 0u && f.kind == DECT_TAIL_CT);
            CHECK(all_zero(f.tail, 5u));
        }

        /* every single bit error is caught */
        for (bit = 0u; bit < 64u; bit++) {
            uint8_t bad[8];

            memcpy(bad, a, 8u);
            bad[bit / 8u] ^= (uint8_t)(0x80u >> (bit % 8u));
            memset(&f, 0x55, sizeof f);
            CHECK(dect_mac_parse(bad, &f) == DECT_E_CRC);
            CHECK(all_zero(&f, sizeof f));
        }

        /* the complement of a codeword (inverted spectrum) fails */
        for (i = 0u; i < 8u; i++) {
            a[i] = (uint8_t)~a[i];
        }
        CHECK(dect_mac_parse(a, &f) == DECT_E_CRC);
    }
}

static void test_parse_kinds(void)
{
    static const uint8_t kinds[8] = {DECT_TAIL_CT, DECT_TAIL_CT,    DECT_TAIL_OTHER, DECT_TAIL_NT,
                                     DECT_TAIL_QT, DECT_TAIL_OTHER, DECT_TAIL_MT,    DECT_TAIL_PT};
    static const uint8_t tail[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
    unsigned h;

    for (h = 0u; h < 256u; h++) {
        uint8_t a[8];
        dect_afield_t f;
        /* EN 300 175-3 table 7.1: TA 010 with BA other than 111 is NT on a connectionless bearer */
        uint8_t kind = ((h >> 5) == 2u && ((h >> 1) & 7u) != 7u) ? (uint8_t)DECT_TAIL_NT : kinds[h >> 5];

        make_afield((uint8_t)h, tail, a);
        CHECK(dect_mac_parse(a, &f) == DECT_OK);
        CHECK(f.header == h);
        CHECK(f.ta == (h >> 5));
        CHECK(f.ba == ((h >> 1) & 7u));
        CHECK(f.kind == kind);
        if (f.kind == DECT_TAIL_NT || f.kind == DECT_TAIL_QT) {
            CHECK(memcmp(f.tail, tail, 5u) == 0);
        } else {
            CHECK(all_zero(f.tail, 5u));
        }
    }
}

static void test_bad_args(void)
{
    uint8_t a[8] = {0};
    dect_afield_t f;
    dect_rfpi_t r;
    dect_qt_t q;

    memset(&f, 0x55, sizeof f);
    memset(&r, 0x55, sizeof r);
    memset(&q, 0x55, sizeof q);
    CHECK(dect_mac_parse(NULL, &f) == DECT_E_ARG);
    CHECK(((const uint8_t *)&f)[0] == 0x55u);
    CHECK(dect_mac_parse(a, NULL) == DECT_E_ARG);
    CHECK(dect_mac_decode_rfpi(NULL, &r) == DECT_E_ARG);
    CHECK(((const uint8_t *)&r)[0] == 0x55u);
    CHECK(dect_mac_decode_rfpi(a, NULL) == DECT_E_ARG);
    CHECK(dect_mac_decode_qt(NULL, &q) == DECT_E_ARG);
    CHECK(((const uint8_t *)&q)[0] == 0x55u);
    CHECK(dect_mac_decode_qt(a, NULL) == DECT_E_ARG);
}

/* ---------------------------------------------------------------- RFPI */

static void check_rfpi(const uint8_t b[5], unsigned e, unsigned arc, uint32_t code, uint32_t fpn,
                       unsigned rpn)
{
    dect_rfpi_t r;

    memset(&r, 0x55, sizeof r);
    CHECK(dect_mac_decode_rfpi(b, &r) == DECT_OK);
    CHECK(r.e == e);
    CHECK(r.arc == arc);
    CHECK(r.operator_code == code);
    CHECK(r.fpn == fpn);
    CHECK(r.rpn == rpn);
}

static void test_rfpi(void)
{
    /* real base: class A, EMC 0x04EB, FPN 0x097AA, RPN 0 */
    static const uint8_t real[5] = {0x00, 0x4E, 0xB4, 0xBD, 0x50};
    /* hand built from EN 300 175-6 clause 5 */
    static const uint8_t a_max[5] = {0x8F, 0xFF, 0xFF, 0xFF, 0xFF}; /* E=1 A, all ones */
    static const uint8_t cls_b[5] = {0x9A, 0xBC, 0xD1, 0x23, 0x45};
    static const uint8_t cls_c[5] = {0x21, 0x23, 0x45, 0x67, 0x89};
    static const uint8_t cls_d[5] = {0x3A, 0xBC, 0xDE, 0x12, 0x34};
    static const uint8_t cls_e[5] = {0x4F, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t cls_h[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    check_rfpi(real, 0u, 0u, 0x04EBu, 0x097AAu, 0u);
    check_rfpi(a_max, 1u, 0u, 0xFFFFu, 0x1FFFFu, 7u);
    check_rfpi(cls_b, 1u, 1u, 0xABCDu, 0x123u, 0x45u);
    check_rfpi(cls_c, 0u, 2u, 0x1234u, 0x567u, 0x89u);
    check_rfpi(cls_d, 0u, 3u, 0xABCDEu, 0x12u, 0x34u);
    check_rfpi(cls_e, 0u, 4u, 0u, 0u, 0u);
    check_rfpi(cls_h, 1u, 7u, 0u, 0u, 0u);
}

/* ---------------------------------------------------------------- QT */

static void check_qt(const uint8_t tail[5], const dect_qt_t *want)
{
    dect_qt_t q;

    memset(&q, 0x55, sizeof q);
    CHECK(dect_mac_decode_qt(tail, &q) == DECT_OK);
    CHECK(q.kind == want->kind);
    CHECK(q.qh == want->qh);
    CHECK(q.nr == want->nr);
    CHECK(q.slot_number == want->slot_number);
    CHECK(q.start_position == want->start_position);
    CHECK(q.transceivers == want->transceivers);
    CHECK(q.ext_carriers_follow == want->ext_carriers_follow);
    CHECK(q.carriers_0_9 == want->carriers_0_9);
    CHECK(q.carrier_number == want->carrier_number);
    CHECK(q.scan_carrier == want->scan_carrier);
    CHECK(q.carriers_10_32 == want->carriers_10_32);
    CHECK(q.rf_band == want->rf_band);
    CHECK(q.multiframe == want->multiframe);
}

static void test_qt(void)
{
    static const uint8_t real_static[5] = {0x0A, 0x03, 0xFF, 0x02, 0x07};
    /* QH 1, SN 5, SP f240, escape, 4 transceivers, Mc, carriers 0 and 9, CN 25, PSCN 33 */
    static const uint8_t built_static[5] = {0x15, 0xBE, 0x01, 0x19, 0xA1};
    /* QH 2, carriers 10, 23..27 and 32, RF band 1, 5 carriers scanned */
    static const uint8_t built_ext[5] = {0x28, 0x00, 0x7C, 0x21, 0x05};
    static const uint8_t real_mf[5] = {0x6F, 0x0F, 0xF9, 0x27, 0x1F};
    static const uint8_t real_fpc[5] = {0x30, 0x51, 0x10, 0xCA, 0x00};
    dect_qt_t w;

    memset(&w, 0, sizeof w);
    w.kind = DECT_QT_STATIC;
    w.slot_number = 10u;
    w.carriers_0_9 = 0x3FFu;
    w.carrier_number = 2u;
    w.scan_carrier = 7u;
    check_qt(real_static, &w);

    memset(&w, 0, sizeof w);
    w.kind = DECT_QT_STATIC;
    w.qh = 1u;
    w.nr = 1u;
    w.slot_number = 5u;
    w.start_position = 2u;
    w.transceivers = 3u;
    w.ext_carriers_follow = 1u;
    w.carriers_0_9 = 0x201u;
    w.carrier_number = 25u;
    w.scan_carrier = 33u;
    check_qt(built_static, &w);

    memset(&w, 0, sizeof w);
    w.kind = DECT_QT_EXT_CARRIERS;
    w.qh = 2u;
    w.carriers_10_32 = 0x4003E1u;
    w.rf_band = 1u;
    check_qt(built_ext, &w);

    memset(&w, 0, sizeof w);
    w.kind = DECT_QT_MULTIFRAME;
    w.qh = 6u;
    w.multiframe = 0xF9271Fu;
    check_qt(real_mf, &w);

    memset(&w, 0, sizeof w);
    w.kind = DECT_QT_OTHER;
    w.qh = 3u;
    check_qt(real_fpc, &w);
}

/* ---------------------------------------------------------------- parser fuzz */

static void fuzz_parse(void)
{
    uint32_t passes = 0u;
    uint32_t i;

    for (i = 0u; i < 1000000u; i++) {
        uint8_t a[8];
        dect_afield_t f;
        dect_status_t s;
        uint32_t r0 = rnd();
        uint32_t r1 = rnd();
        uint16_t sent;
        unsigned j;

        for (j = 0u; j < 4u; j++) {
            a[j] = (uint8_t)(r0 >> (8u * j));
            a[4u + j] = (uint8_t)(r1 >> (8u * j));
        }
        sent = (uint16_t)(((uint16_t)a[6] << 8) | a[7]);
        s = dect_mac_parse(a, &f);
        CHECK(s == ((sent == ref_rcrc(a)) ? DECT_OK : DECT_E_CRC));
        if (s == DECT_OK) {
            passes++;
            CHECK(f.header == a[0] && f.kind <= DECT_TAIL_PT);
            if (f.kind != DECT_TAIL_NT && f.kind != DECT_TAIL_QT) {
                CHECK(all_zero(f.tail, 5u));
            }
        } else {
            CHECK(all_zero(&f, sizeof f));
        }

        /* the field decoders take any 40 bits */
        {
            dect_rfpi_t p;
            dect_qt_t q;

            CHECK(dect_mac_decode_rfpi(&a[1], &p) == DECT_OK);
            CHECK(p.e <= 1u && p.arc <= 7u && p.operator_code <= 0xFFFFFu && p.fpn <= 0x1FFFFu);
            CHECK(dect_mac_decode_qt(&a[1], &q) == DECT_OK);
            CHECK(q.kind <= DECT_QT_MULTIFRAME && q.qh <= 15u && q.slot_number <= 15u);
            CHECK(q.carrier_number <= 63u && q.scan_carrier <= 63u && q.carriers_0_9 <= 0x3FFu);
            CHECK(q.carriers_10_32 <= 0x7FFFFFu && q.rf_band <= 31u && q.multiframe <= 0xFFFFFFu);
        }
    }
    printf("fuzz_parse: %u of 1000000 random A fields passed the R-CRC (expect about 15)\n",
           (unsigned)passes);
    CHECK(passes >= 1u && passes <= 60u);
}

/* ---------------------------------------------------------------- tracker */

static const uint8_t RFPI_A[5] = {0x00, 0x4E, 0xB4, 0xBD, 0x50};
static const uint8_t RFPI_B[5] = {0x01, 0x23, 0x45, 0x67, 0x88};

/* slot start within a frame, rounded: a slot is 160000 / 24 ticks */
static uint64_t slot_ticks(uint32_t slot)
{
    return (uint64_t)((slot * 160000u + 12u) / 24u);
}

static dect_obs_t make_obs(uint8_t header, const uint8_t tail[5], uint64_t time)
{
    dect_obs_t o;

    memset(&o, 0, sizeof o);
    o.time_ticks = time;
    o.freq_offset_hz = 1000;
    o.power = 500u;
    o.carrier = 2u;
    o.direction = DECT_DIR_FP;
    make_afield(header, tail, o.afield);
    return o;
}

static dect_obs_t nt(const uint8_t rfpi[5], uint64_t time)
{
    return make_obs(0x6Eu, rfpi, time);
}

/* static system information: SN, NR, SP, CN */
static dect_obs_t qt_static(uint8_t nr, uint8_t sn, uint8_t sp, uint8_t cn, uint64_t time)
{
    uint8_t t[5] = {0x00, 0x03, 0xFF, 0x00, 0x07};

    t[0] = (uint8_t)((nr << 4) | (sn & 0xFu));
    t[1] = (uint8_t)((sp << 6) | 0x03u);
    t[3] = (uint8_t)(cn & 0x3Fu);
    return make_obs(0x8Eu, t, time);
}

static dect_tracker_t g_tracker;

static void reset(void)
{
    CHECK(dect_tracker_init(&g_tracker) == DECT_OK);
}

static void add1(dect_obs_t o)
{
    CHECK(dect_tracker_add(&g_tracker, &o, 1u) == DECT_OK);
}

static size_t count(void)
{
    size_t n = 999u;

    CHECK(dect_tracker_count(&g_tracker, &n) == DECT_OK);
    return n;
}

static dect_base_t base_at(size_t i)
{
    dect_base_t b;

    memset(&b, 0, sizeof b);
    CHECK(dect_tracker_get(&g_tracker, i, &b) == DECT_OK);
    return b;
}

static int find_base(const uint8_t rfpi[5], dect_base_t *out)
{
    size_t i;
    size_t n = count();

    memset(out, 0, sizeof *out);
    for (i = 0u; i < n; i++) {
        dect_base_t b = base_at(i);

        if (memcmp(b.rfpi, rfpi, 5u) == 0) {
            *out = b;
            return 1;
        }
    }
    return 0;
}

static dect_tracker_stats_t stats(void)
{
    dect_tracker_stats_t s;

    memset(&s, 0, sizeof s);
    CHECK(dect_tracker_stats(&g_tracker, &s) == DECT_OK);
    return s;
}

static void test_tracker_args(void)
{
    static dect_tracker_t raw; /* never initialised */
    dect_obs_t o = nt(RFPI_A, 1000u);
    dect_obs_t two[2];
    dect_base_t b;
    dect_tracker_stats_t s;
    size_t n = 7u;

    CHECK(dect_tracker_init(NULL) == DECT_E_ARG);
    CHECK(dect_tracker_add(&raw, &o, 1u) == DECT_E_STATE);
    CHECK(dect_tracker_count(&raw, &n) == DECT_E_STATE);
    CHECK(dect_tracker_get(&raw, 0u, &b) == DECT_E_STATE);
    CHECK(dect_tracker_stats(&raw, &s) == DECT_E_STATE);
    CHECK(n == 7u);

    reset();
    CHECK(count() == 0u);
    CHECK(dect_tracker_get(&g_tracker, 0u, &b) == DECT_E_RANGE);
    CHECK(dect_tracker_add(&g_tracker, NULL, 0u) == DECT_OK);
    CHECK(dect_tracker_add(&g_tracker, NULL, 1u) == DECT_E_ARG);
    CHECK(dect_tracker_add(NULL, &o, 1u) == DECT_E_ARG);
    CHECK(dect_tracker_get(&g_tracker, 0u, NULL) == DECT_E_ARG);
    CHECK(dect_tracker_get(NULL, 0u, &b) == DECT_E_ARG);
    CHECK(dect_tracker_count(&g_tracker, NULL) == DECT_E_ARG);
    CHECK(dect_tracker_count(NULL, &n) == DECT_E_ARG);
    CHECK(dect_tracker_stats(&g_tracker, NULL) == DECT_E_ARG);
    CHECK(dect_tracker_stats(NULL, &s) == DECT_E_ARG);

    /* one bad entry rejects the whole batch */
    two[0] = nt(RFPI_A, 1000u);
    two[1] = nt(RFPI_B, 9000u);
    two[1].carrier = 5u;
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_E_ARG);
    two[1].carrier = 4u;
    two[1].direction = 2u;
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_E_ARG);
    CHECK(count() == 0u);
    CHECK(stats().observations == 0u);
}

static void test_tracker_confirm(void)
{
    dect_base_t b;
    dect_obs_t o;

    reset();
    add1(nt(RFPI_A, 1000u));
    CHECK(count() == 1u);
    b = base_at(0u);
    CHECK(memcmp(b.rfpi, RFPI_A, 5u) == 0);
    CHECK(b.confirmed == 0u && b.nt_from_base == 1u && b.nt_from_handset == 0u);
    CHECK(b.carrier_mask == 0x04u && b.last_seen_ticks == 1000u);
    CHECK(b.has_static == 0u && b.has_ext == 0u && b.has_multiframe == 0u && b.has_anchor == 0u);
    CHECK(b.freq_offset_hz == 1000 && b.power == 500u);

    /* seen again in a later, time-shifted capture, on another carrier */
    o = nt(RFPI_A, 1000u + 6u * FRAME + FRAME / 4u);
    o.carrier = 0u;
    o.freq_offset_hz = -2000;
    o.power = 700u;
    add1(o);
    CHECK(count() == 1u);
    b = base_at(0u);
    CHECK(b.confirmed == 1u && b.nt_from_base == 2u);
    CHECK(b.carrier_mask == 0x05u);
    CHECK(b.freq_offset_hz == -2000 && b.power == 700u);
    CHECK(b.last_seen_ticks == 1000u + 6u * FRAME + FRAME / 4u);

    /* one base and one handset sighting confirm; the base measurement wins over the handset's */
    reset();
    o = nt(RFPI_A, 1000u);
    o.direction = DECT_DIR_PP;
    o.carrier = 4u;
    o.freq_offset_hz = 5000;
    o.power = 40u;
    add1(o);
    b = base_at(0u);
    CHECK(b.nt_from_handset == 1u && b.nt_from_base == 0u && b.confirmed == 0u);
    CHECK(b.carrier_mask == 0u && b.freq_offset_hz == 5000 && b.power == 40u);
    add1(nt(RFPI_A, 2u * FRAME));
    o.time_ticks = 3u * FRAME;
    add1(o);
    b = base_at(0u);
    CHECK(b.confirmed == 1u && b.nt_from_handset == 2u && b.nt_from_base == 1u);
    CHECK(b.carrier_mask == 0x04u && b.freq_offset_hz == 1000 && b.power == 500u);
    CHECK(b.last_seen_ticks == 3u * FRAME);
}

static void test_tracker_duplicates(void)
{
    dect_obs_t two[2];
    dect_base_t b;
    int order;

    for (order = 0; order < 2; order++) {
        dect_obs_t strong = nt(RFPI_A, 50000u);
        dect_obs_t weak = nt(RFPI_A, 50100u);

        strong.carrier = 3u;
        strong.power = 100000u;
        weak.carrier = 1u;
        weak.power = 900u;
        two[order] = strong;
        two[1 - order] = weak;
        reset();
        CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
        CHECK(count() == 1u);
        b = base_at(0u);
        CHECK(b.nt_from_base == 1u && b.confirmed == 0u);
        CHECK(b.carrier_mask == 0x08u && b.power == 100000u);
        CHECK(stats().duplicates == 1u && stats().observations == 2u && stats().crc_good == 1u);
    }

    /* equal power: exactly one survives */
    reset();
    two[0] = nt(RFPI_A, 50000u);
    two[1] = nt(RFPI_A, 50000u);
    two[1].carrier = 1u;
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
    CHECK(base_at(0u).nt_from_base == 1u && stats().duplicates == 1u);

    /* the window is inclusive at 200 ticks */
    reset();
    two[1] = nt(RFPI_A, 50200u);
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
    CHECK(base_at(0u).nt_from_base == 1u && stats().duplicates == 1u);
    reset();
    two[1] = nt(RFPI_A, 50201u);
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
    CHECK(base_at(0u).nt_from_base == 2u && stats().duplicates == 0u);

    /* separate batches are never merged */
    reset();
    add1(nt(RFPI_A, 50000u));
    add1(nt(RFPI_A, 50000u));
    CHECK(base_at(0u).nt_from_base == 2u && stats().duplicates == 0u);

    /* different A fields at the same time are different packets */
    reset();
    two[1] = nt(RFPI_B, 50000u);
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
    CHECK(count() == 2u && stats().duplicates == 0u);
}

static void check_associated(uint64_t t0)
{
    dect_base_t b;

    CHECK(count() == 1u);
    b = base_at(0u);
    CHECK(b.qt_count == 1u && b.has_static == 1u && b.has_anchor == 1u);
    CHECK(b.static_info.slot_number == 2u && b.static_info.carrier_number == 26u);
    CHECK(b.frame_anchor_ticks == (uint32_t)(t0 % FRAME));
    CHECK(stats().qt_unmatched == 0u);
}

static void test_tracker_qt_association(void)
{
    const uint64_t t0 = 5000u;
    const uint64_t t_nt = t0 + slot_ticks(2u);
    const uint64_t t_qt = t0 + 8u * FRAME + slot_ticks(2u);
    dect_obs_t two[2];
    dect_base_t b;

    /* QT after its NT */
    reset();
    add1(nt(RFPI_A, t_nt));
    add1(qt_static(0u, 2u, 0u, 26u, t_qt));
    check_associated(t0);
    b = base_at(0u);
    CHECK(b.last_seen_ticks == t_qt);

    /* QT before its NT, separate captures */
    reset();
    add1(qt_static(0u, 2u, 0u, 26u, t_qt));
    CHECK(count() == 0u && stats().qt_unmatched == 1u);
    add1(nt(RFPI_A, t_qt + 3u * FRAME));
    check_associated(t0);
    CHECK(base_at(0u).last_seen_ticks == t_qt + 3u * FRAME);
    /* and it is applied only once */
    add1(nt(RFPI_A, t_qt + 4u * FRAME));
    CHECK(base_at(0u).qt_count == 1u);

    /* QT before its NT in one batch */
    reset();
    two[0] = qt_static(0u, 2u, 0u, 26u, t_nt);
    two[1] = nt(RFPI_A, t_nt + FRAME);
    CHECK(dect_tracker_add(&g_tracker, two, 2u) == DECT_OK);
    check_associated(t0);
}

/* A QT names the carrier it is sent on (CN, clause 7.2.3.2.10) and goes out on the bearer of that base's
 * NT, so a QT on another carrier is another base's, however well its slot position matches. */
static void test_tracker_qt_carrier(void)
{
    const uint64_t t0 = 5u * FRAME + slot_ticks(3u);
    dect_base_t a;
    dect_base_t b;
    dect_obs_t o;

    /* base A on carrier index 2 (CN 25), base B on index 4 (CN 27), same slot; B's QT before B's NT */
    reset();
    add1(nt(RFPI_A, t0));
    o = qt_static(0u, 3u, 0u, 27u, t0 + FRAME);
    o.carrier = 4u;
    add1(o);
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 0u && a.has_static == 0u && a.has_anchor == 0u);
    CHECK(stats().qt_unmatched == 1u);
    /* another NT from A must not take it either */
    add1(nt(RFPI_A, t0 + 2u * FRAME));
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 0u);
    o = nt(RFPI_B, t0 + 3u * FRAME);
    o.carrier = 4u;
    add1(o);
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 0u && a.has_static == 0u);
    CHECK(find_base(RFPI_B, &b) && b.qt_count == 1u && b.static_info.carrier_number == 27u);
    CHECK(stats().qt_unmatched == 0u);

    /* a base that moves its bearer: the QT waits for the NT on the new carrier */
    reset();
    add1(nt(RFPI_A, t0));
    o = qt_static(0u, 3u, 0u, 24u, t0 + FRAME);
    o.carrier = 1u;
    add1(o);
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 0u);
    o = nt(RFPI_A, t0 + 2u * FRAME);
    o.carrier = 1u;
    add1(o);
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 1u && a.static_info.carrier_number == 24u);
}

/* Header 0x42: TA 010, BA 001, identity on a connectionless bearer. Only a base sends it. */
static void test_tracker_connectionless(void)
{
    dect_base_t a;
    dect_obs_t o;

    reset();
    add1(make_obs(0x42u, RFPI_A, 1000u));
    add1(make_obs(0x42u, RFPI_A, 1000u + FRAME));
    CHECK(count() == 1u);
    CHECK(find_base(RFPI_A, &a) && a.confirmed == 1u && a.nt_from_base == 2u);

    /* with a handset S field, table 7.1 gives no identity: nothing is listed */
    reset();
    o = make_obs(0x42u, RFPI_B, 1000u);
    o.direction = DECT_DIR_PP;
    add1(o);
    CHECK(count() == 0u && stats().crc_good == 1u);
}

static void test_tracker_qt_position(void)
{
    dect_base_t a;
    dect_base_t b;
    dect_obs_t o;

    /* tolerance: 320 ticks either way, including across the frame boundary */
    reset();
    add1(nt(RFPI_A, 1000u));
    add1(qt_static(0u, 0u, 0u, 23u, FRAME + 1320u));
    CHECK(base_at(0u).qt_count == 1u);
    add1(qt_static(0u, 0u, 0u, 23u, 2u * FRAME + 680u));
    CHECK(base_at(0u).qt_count == 2u);
    add1(qt_static(0u, 0u, 0u, 23u, 3u * FRAME + 1321u));
    CHECK(base_at(0u).qt_count == 2u && stats().qt_unmatched == 1u);
    add1(qt_static(0u, 0u, 0u, 23u, 4u * FRAME + 679u));
    CHECK(base_at(0u).qt_count == 2u && stats().qt_unmatched == 2u);

    reset();
    add1(nt(RFPI_A, FRAME - 100u));
    add1(qt_static(0u, 0u, 0u, 23u, 2u * FRAME + 100u));
    CHECK(base_at(0u).qt_count == 1u);
    add1(nt(RFPI_B, 10u * FRAME + 50u)); /* 150 ticks past A */
    CHECK(base_at(1u).qt_count == 0u);

    /* two bases on different slots */
    reset();
    add1(nt(RFPI_A, slot_ticks(2u)));
    add1(nt(RFPI_B, slot_ticks(7u)));
    add1(qt_static(0u, 7u, 0u, 24u, 8u * FRAME + slot_ticks(7u)));
    CHECK(find_base(RFPI_A, &a) && a.qt_count == 0u && a.has_static == 0u);
    CHECK(find_base(RFPI_B, &b) && b.qt_count == 1u && b.static_info.carrier_number == 24u);

    /* the latest base NT decides the slot position */
    reset();
    add1(nt(RFPI_A, slot_ticks(2u)));
    add1(nt(RFPI_A, FRAME + slot_ticks(5u)));
    add1(qt_static(0u, 2u, 0u, 23u, 8u * FRAME + slot_ticks(2u)));
    CHECK(base_at(0u).qt_count == 0u);
    add1(qt_static(0u, 5u, 0u, 23u, 9u * FRAME + slot_ticks(5u)));
    CHECK(base_at(0u).qt_count == 1u);

    /* handset packets neither set a slot position nor carry QT */
    reset();
    o = nt(RFPI_A, slot_ticks(14u));
    o.direction = DECT_DIR_PP;
    add1(o);
    add1(qt_static(0u, 2u, 0u, 26u, 8u * FRAME + slot_ticks(14u)));
    CHECK(base_at(0u).qt_count == 0u);
    add1(nt(RFPI_A, slot_ticks(2u)));
    o = qt_static(0u, 2u, 0u, 26u, 8u * FRAME + slot_ticks(2u));
    o.direction = DECT_DIR_PP;
    add1(o);
    CHECK(base_at(0u).qt_count == 0u);
    CHECK(stats().qt_unmatched == 1u); /* only the one base-direction QT above */
}

/* one NT and one static QT on the same position; returns the base */
static dect_base_t anchored(uint8_t nr, uint8_t sn, uint8_t sp, uint64_t time)
{
    reset();
    add1(nt(RFPI_A, time));
    add1(qt_static(nr, sn, sp, 23u, time + 8u * FRAME));
    return base_at(0u);
}

static int near_phase(uint32_t got, uint32_t want)
{
    uint32_t d = (got + 160000u - want) % 160000u;

    return d <= 1u || d >= 159999u;
}

static void test_tracker_anchor(void)
{
    dect_base_t b;

    b = anchored(0u, 10u, 0u, 100u); /* wraps below zero: 100 - 66666.7 + 160000 */
    CHECK(b.has_anchor == 1u && near_phase(b.frame_anchor_ticks, 93433u));
    CHECK(b.frame_anchor_ticks < 160000u);

    /* NR = 1: the base is in the second half frame, so slot SN + 12 */
    b = anchored(1u, 2u, 0u, 1000u + 93333u); /* slot 14 starts at 93333.3 */
    CHECK(b.has_anchor == 1u && near_phase(b.frame_anchor_ticks, 1000u));

    /* SP = f240: the packet starts half a slot late */
    b = anchored(0u, 2u, 2u, 1000u + 13333u + 3333u);
    CHECK(b.has_anchor == 1u && near_phase(b.frame_anchor_ticks, 1000u));

    /* reserved slot number or start position: information kept, no anchor */
    b = anchored(0u, 12u, 0u, 1000u);
    CHECK(b.has_static == 1u && b.has_anchor == 0u && b.frame_anchor_ticks == 0u);
    b = anchored(0u, 2u, 1u, 1000u);
    CHECK(b.has_static == 1u && b.has_anchor == 0u);
}

static void test_tracker_qt_kinds(void)
{
    static const uint8_t ext[5] = {0x28, 0x00, 0x7C, 0x21, 0x05};
    static const uint8_t mf[5] = {0x6F, 0x0F, 0xF9, 0x27, 0x1F};
    static const uint8_t fpc[5] = {0x30, 0x51, 0x10, 0xCA, 0x00};
    dect_base_t b;

    reset();
    add1(nt(RFPI_A, 0u));
    add1(make_obs(0x8Eu, ext, 8u * FRAME));
    add1(make_obs(0x8Eu, mf, 24u * FRAME));
    add1(make_obs(0x8Eu, fpc, 40u * FRAME));
    b = base_at(0u);
    CHECK(b.qt_count == 3u);
    CHECK(b.has_ext == 1u && b.ext_info.carriers_10_32 == 0x4003E1u && b.ext_info.rf_band == 1u);
    CHECK(b.has_multiframe == 1u && b.multiframe == 0xF9271Fu);
    CHECK(b.has_static == 0u && b.has_anchor == 0u);

    /* an older held QT must not overwrite a newer one already applied */
    reset();
    add1(qt_static(0u, 2u, 0u, 23u, slot_ticks(2u)));               /* old, held */
    add1(nt(RFPI_A, slot_ticks(9u)));                               /* elsewhere: stays held */
    add1(qt_static(0u, 9u, 0u, 27u, 8u * FRAME + slot_ticks(9u))); /* new */
    add1(nt(RFPI_A, 20u * FRAME + slot_ticks(2u)));                 /* base moves; old QT matches */
    b = base_at(0u);
    CHECK(b.static_info.carrier_number == 27u && b.static_info.slot_number == 9u);
}

static void test_tracker_bad_crc(void)
{
    dect_obs_t o = nt(RFPI_A, 1000u);
    unsigned i;
    dect_tracker_stats_t s;

    reset();
    o.afield[7] ^= 1u;
    add1(o);
    s = stats();
    CHECK(count() == 0u && s.crc_bad == 1u && s.crc_good == 0u && s.inverted_spectrum == 0u);

    o = nt(RFPI_A, 2000u);
    for (i = 0u; i < 8u; i++) {
        o.afield[i] = (uint8_t)~o.afield[i];
    }
    add1(o); /* base S field: not the inverted signature */
    CHECK(stats().inverted_spectrum == 0u);
    o.direction = DECT_DIR_PP;
    add1(o);
    s = stats();
    CHECK(s.inverted_spectrum == 1u && s.crc_bad == 3u && s.observations == 3u);
    CHECK(count() == 0u);
}

static void nth_rfpi(unsigned n, uint8_t rfpi[5])
{
    memcpy(rfpi, RFPI_A, 5u);
    rfpi[3] = (uint8_t)n;
}

static void test_tracker_full(void)
{
    uint8_t r[5];
    dect_base_t b;
    unsigned i;

    /* all confirmed: the newcomer is dropped */
    reset();
    for (i = 0u; i < 8u; i++) {
        nth_rfpi(i, r);
        add1(nt(r, (uint64_t)i * 1000u));
        add1(nt(r, (uint64_t)i * 1000u + FRAME));
    }
    CHECK(count() == 8u);
    nth_rfpi(8u, r);
    add1(nt(r, 100u * FRAME));
    CHECK(count() == 8u && !find_base(r, &b));
    CHECK(stats().table_full == 1u && stats().evicted == 0u);

    /* two unconfirmed: the longer unseen one goes, though it is later in the table */
    reset();
    for (i = 0u; i < 8u; i++) {
        /* entry 5 is last seen at 100, entry 2 at 2000: both only once */
        uint64_t first = (i == 5u) ? 100u : (uint64_t)i * 1000u;

        nth_rfpi(i, r);
        add1(nt(r, first));
        if (i != 2u && i != 5u) {
            add1(nt(r, first + FRAME));
        }
    }
    nth_rfpi(8u, r);
    add1(nt(r, 200u * FRAME));
    CHECK(count() == 8u);
    CHECK(find_base(r, &b) && b.confirmed == 0u && b.nt_from_base == 1u && b.qt_count == 0u);
    nth_rfpi(5u, r);
    CHECK(!find_base(r, &b));
    nth_rfpi(2u, r);
    CHECK(find_base(r, &b) && b.nt_from_base == 1u);
    CHECK(stats().evicted == 1u && stats().table_full == 0u);
}

static void test_tracker_pending_bounded(void)
{
    unsigned i;

    /* 100 unmatched QTs on distinct positions: the newest is kept, the oldest is gone */
    reset();
    for (i = 0u; i < 100u; i++) {
        add1(qt_static(0u, 2u, 0u, 23u, (uint64_t)i * FRAME + (uint64_t)i * 1500u));
    }
    CHECK(stats().qt_unmatched == 100u);
    add1(nt(RFPI_A, 200u * FRAME));
    CHECK(base_at(0u).qt_count == 0u);
    add1(nt(RFPI_A, 201u * FRAME + 99u * 1500u));
    CHECK(base_at(0u).qt_count == 1u);
    CHECK(stats().qt_unmatched == 99u);
}

/* A Qt message is only worth as much as the slot position it is matched by, and positions drift: it is matched to
 * an identity heard within 2 s (200 frames) of it, earlier or later, and not otherwise. */
static void test_tracker_qt_age(void)
{
    /* held for 3 s: the base heard then must not get it */
    reset();
    add1(qt_static(0u, 2u, 0u, 23u, slot_ticks(2u)));
    add1(nt(RFPI_A, 300u * FRAME + slot_ticks(2u)));
    CHECK(base_at(0u).qt_count == 0u && base_at(0u).has_static == 0u);

    /* a base silent for 3 s does not take a new one */
    reset();
    add1(nt(RFPI_A, slot_ticks(2u)));
    add1(qt_static(0u, 2u, 0u, 23u, 300u * FRAME + slot_ticks(2u)));
    CHECK(base_at(0u).qt_count == 0u && stats().qt_unmatched == 1u);

    /* at 2 s it still counts, in both orders */
    reset();
    add1(qt_static(0u, 2u, 0u, 23u, slot_ticks(2u)));
    add1(nt(RFPI_A, 200u * FRAME + slot_ticks(2u)));
    CHECK(base_at(0u).qt_count == 1u);
    reset();
    add1(nt(RFPI_A, slot_ticks(2u)));
    add1(qt_static(0u, 2u, 0u, 23u, 200u * FRAME + slot_ticks(2u)));
    CHECK(base_at(0u).qt_count == 1u);
}

static void fuzz_tracker(void)
{
    static struct {
        uint8_t before[64];
        dect_tracker_t t;
        uint8_t after[64];
    } g;
    static dect_obs_t batch[64];
    uint32_t total = 0u;
    uint32_t round = 0u;
    uint32_t since_init = 0u;
    size_t i;

    memset(g.before, 0xA5, sizeof g.before);
    memset(g.after, 0xA5, sizeof g.after);
    CHECK(dect_tracker_init(&g.t) == DECT_OK);

    while (total < 1000000u) {
        uint32_t n = rnd() % 65u;
        uint32_t k;
        size_t bases = 0u;
        dect_tracker_stats_t s;

        for (k = 0u; k < n; k++) {
            dect_obs_t *o = &batch[k];
            uint32_t what = rnd() % 8u;
            uint8_t tail[5];
            unsigned j;

            for (j = 0u; j < 5u; j++) {
                tail[j] = (uint8_t)rnd();
            }
            o->time_ticks = ((uint64_t)round * FRAME) + (rnd() % 16u) * 6667u + (rnd() % 700u);
            if ((rnd() % 100u) == 0u) {
                o->time_ticks = ((uint64_t)rnd() << 32) | rnd();
            }
            if ((rnd() % 200u) == 0u) {
                o->time_ticks = ((rnd() & 1u) != 0u) ? UINT64_MAX : 0u;
            }
            o->freq_offset_hz = (int32_t)(rnd() % 200001u) - 100000;
            o->power = rnd();
            o->carrier = (uint8_t)(rnd() % 5u);
            o->direction = (uint8_t)(rnd() % 2u);
            if (what < 3u) { /* identity from a pool larger than the table */
                nth_rfpi(rnd() % 20u, tail);
                make_afield(0x6Eu, tail, o->afield);
            } else if (what < 5u) { /* random system information */
                make_afield(0x8Eu, tail, o->afield);
            } else if (what == 5u) { /* any header, valid CRC */
                make_afield((uint8_t)rnd(), tail, o->afield);
            } else if (what == 6u && k > 0u) { /* copy of an earlier packet */
                *o = batch[rnd() % k];
            } else {
                for (j = 0u; j < 8u; j++) {
                    o->afield[j] = (uint8_t)rnd();
                }
            }
        }
        CHECK(dect_tracker_add(&g.t, batch, n) == DECT_OK);
        total += n;
        since_init += n;
        round++;

        CHECK(dect_tracker_count(&g.t, &bases) == DECT_OK);
        CHECK(bases <= DECT_TRACKER_BASES_MAX);
        CHECK(dect_tracker_stats(&g.t, &s) == DECT_OK);
        CHECK(s.observations == since_init);
        CHECK(s.crc_good + s.crc_bad + s.duplicates == since_init);
        if ((round % 101u) == 0u) {
            dect_base_t b;

            for (i = 0u; i < bases; i++) {
                size_t m;

                CHECK(dect_tracker_get(&g.t, i, &b) == DECT_OK);
                CHECK(b.confirmed ==
                      ((uint64_t)b.nt_from_base + b.nt_from_handset >= 2u ? 1u : 0u));
                CHECK(b.frame_anchor_ticks < 160000u);
                CHECK((b.carrier_mask & ~0x1Fu) == 0u);
                for (m = 0u; m < i; m++) {
                    dect_base_t c;

                    CHECK(dect_tracker_get(&g.t, m, &c) == DECT_OK);
                    CHECK(memcmp(b.rfpi, c.rfpi, 5u) != 0);
                }
            }
            CHECK(dect_tracker_get(&g.t, bases, &b) == DECT_E_RANGE);
        }
        if ((round % 7u) == 0u && (round % 2000u) < 1000u) { /* short lives, then long ones */
            CHECK(dect_tracker_init(&g.t) == DECT_OK);
            since_init = 0u;
        }
    }
    for (i = 0u; i < sizeof g.before; i++) {
        CHECK(g.before[i] == 0xA5u && g.after[i] == 0xA5u);
    }
    {
        dect_tracker_stats_t s;

        CHECK(dect_tracker_stats(&g.t, &s) == DECT_OK);
        printf("fuzz_tracker: %u observations; since the last init %u good, %u bad, "
               "%u duplicates, %u QT unmatched, %u evicted, %u table full\n",
               (unsigned)total, (unsigned)s.crc_good, (unsigned)s.crc_bad,
               (unsigned)s.duplicates, (unsigned)s.qt_unmatched, (unsigned)s.evicted,
               (unsigned)s.table_full);
    }
}

int main(void)
{
    test_rcrc();
    test_parse_vectors();
    test_parse_kinds();
    test_bad_args();
    test_rfpi();
    test_qt();
    fuzz_parse();
    test_tracker_args();
    test_tracker_confirm();
    test_tracker_duplicates();
    test_tracker_qt_association();
    test_tracker_qt_carrier();
    test_tracker_connectionless();
    test_tracker_qt_position();
    test_tracker_anchor();
    test_tracker_qt_kinds();
    test_tracker_bad_crc();
    test_tracker_full();
    test_tracker_pending_bounded();
    test_tracker_qt_age();
    fuzz_tracker();

    printf("dect_mac_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
