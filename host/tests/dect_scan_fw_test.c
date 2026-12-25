/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The portable parts of the dect_scan firmware: console parsing, the export text, and the embedded selftest
 * burst. The burst is checked with a small demodulator written here, against the bytes and the sync word that the
 * architecture gives, not against the receiver.
 *
 * With an argument, also writes <arg>.txt (an export) and <arg>.iq (the words it stands for), so that
 * tools/iq_plot.py can be checked against them.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dect_common.h"

#include "../../firmware/dect_scan/main/capture_clip.h"
#include "../../firmware/dect_scan/main/dect_cmd.c"
#include "../../firmware/dect_scan/main/dect_export.c"
#include "../../firmware/dect_scan/main/selftest_burst.h"
#include "../../firmware/dect_scan/components/sdr_os/include/sdr_cycles.h"

static int failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                \
        }                                                              \
    } while (0)

static void expect(const char *line, dect_cmd_id_t id, int32_t value)
{
    dect_cmd_t cmd = {DECT_CMD_NONE, -999};

    CHECK(dect_cmd_parse(line, &cmd) == DECT_OK);
    if (cmd.id != id || cmd.value != value) {
        printf("FAIL parse \"%s\": got %d %ld\n", line, (int)cmd.id, (long)cmd.value);
        failures++;
    }
}

/* The 64-bit cycle count of sdr_os, against a true 64-bit counter read at steps below 2^32. */
static void cycle_extension(void)
{
    uint64_t truth = 0;
    uint64_t total = 0;
    uint32_t x = 0x9E3779B9u;

    CHECK(sdr_cycles_extend(0u, 5u) == 5u);
    CHECK(sdr_cycles_extend(5u, 5u) == 5u);
    CHECK(sdr_cycles_extend(0xFFFFFFF0u, 0x10u) == 0x100000010ull);
    CHECK(sdr_cycles_extend(0x1FFFFFFFFull, 0u) == 0x200000000ull);
    for (uint32_t n = 0; n < 100000u; n++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        truth += x; /* 0 .. 2^32 - 1 cycles since the last read */
        total = sdr_cycles_extend(total, (uint32_t)truth);
        if (total != truth) {
            CHECK(total == truth);
            return;
        }
    }
}

static void commands(void)
{
    dect_cmd_t cmd;

    CHECK(dect_cmd_parse(NULL, &cmd) == DECT_E_ARG);
    CHECK(dect_cmd_parse("scan", NULL) == DECT_E_ARG);
    expect("", DECT_CMD_NONE, 0);
    expect("   \t ", DECT_CMD_NONE, 0);
    expect("help", DECT_CMD_HELP, 0);
    expect("selftest", DECT_CMD_SELFTEST, 0);
    expect("  selftest  ", DECT_CMD_SELFTEST, 0);
    expect("scan", DECT_CMD_SCAN, 10);
    expect("scan 1", DECT_CMD_SCAN, 1);
    expect("scan 3600", DECT_CMD_SCAN, 3600);
    expect("scan 3601", DECT_CMD_BAD_ARG, 0);
    expect("scan 0", DECT_CMD_BAD_ARG, 0);
    expect("scan -1", DECT_CMD_BAD_ARG, 0);
    expect("scan 10s", DECT_CMD_BAD_ARG, 0);
    expect("scan 10 10", DECT_CMD_BAD_ARG, 0);
    expect("scan 99999999999999999999", DECT_CMD_BAD_ARG, 0);
    expect("scanx", DECT_CMD_UNKNOWN, 0);
    expect("watch", DECT_CMD_WATCH, 30);
    expect("watch 5", DECT_CMD_WATCH, 5);
    expect("envelope", DECT_CMD_ENVELOPE, 8);
    expect("envelope 64", DECT_CMD_ENVELOPE, 64);
    expect("envelope 65", DECT_CMD_BAD_ARG, 0);
    expect("export", DECT_CMD_EXPORT, 0);
    expect("export now", DECT_CMD_BAD_ARG, 0);
    expect("stats", DECT_CMD_STATS, 0);
    expect("xtal", DECT_CMD_XTAL_SHOW, 0);
    expect("xtal set -12345", DECT_CMD_XTAL_SET, -12345);
    expect("xtal set 50000", DECT_CMD_XTAL_SET, 50000);
    expect("xtal set 50001", DECT_CMD_BAD_ARG, 0);
    expect("xtal set", DECT_CMD_BAD_ARG, 0);
    expect("xtal clear", DECT_CMD_XTAL_CLEAR, 0);
    expect("xtal clear 1", DECT_CMD_BAD_ARG, 0);
    expect("xtal wipe", DECT_CMD_BAD_ARG, 0);
    expect("gain 40", DECT_CMD_GAIN, 40);
    expect("gain -1", DECT_CMD_GAIN, -1);
    expect("gain 83", DECT_CMD_BAD_ARG, 0);
    expect("gain", DECT_CMD_BAD_ARG, 0);
    expect("lpf 48", DECT_CMD_LPF, 48);
    expect("lpf 63", DECT_CMD_LPF, 63);
    expect("lpf 64", DECT_CMD_BAD_ARG, 0);
    expect("tx", DECT_CMD_UNKNOWN, 0);
    expect("a very long line that does not fit any token buffer at all", DECT_CMD_UNKNOWN, 0);
    expect("scanscanscanscanscanscanscanscanscan", DECT_CMD_UNKNOWN, 0);
}

static void export_text(void)
{
    static const uint8_t check[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    static const uint32_t pair[2] = {0x34333231u, 0x38373635u};
    char line[DECT_EXPORT_LINE_MAX];
    uint32_t words[16];

    /* the published CRC-32 check value */
    CHECK(dect_export_crc32(0, check, 9) == 0xCBF43926u);
    CHECK(dect_export_crc32(dect_export_crc32(0, check, 4), check + 4, 5) == 0xCBF43926u);
    CHECK(dect_export_crc32_words(0, pair, 2) == dect_export_crc32(0, check, 8));
    CHECK(dect_export_crc32(0, NULL, 0) == 0u);

    CHECK(dect_export_header(line, sizeof(line), 46080u) == DECT_OK);
    CHECK(strcmp(line, "DECTIQ1 rate=16000000 lo_hz=1924128000 count=46080\n") == 0);
    CHECK(dect_export_header(NULL, sizeof(line), 1u) == DECT_E_ARG);
    CHECK(dect_export_header(line, sizeof(line), 0u) == DECT_E_ARG);
    CHECK(dect_export_header(line, 20u, 1u) == DECT_E_FULL);

    memset(words, 0, sizeof(words));
    CHECK(dect_export_data(line, sizeof(line), 32u, words, 16u) == DECT_OK);
    CHECK(line[0] == '\0');
    words[0] = 0x000FFC01u;
    words[1] = 0u;
    words[2] = 1u;
    CHECK(dect_export_data(line, sizeof(line), 4800u, words, 3u) == DECT_OK);
    CHECK(strcmp(line, "D 4800 000ffc01 00000000 00000001\n") == 0);
    for (uint32_t i = 0; i < 16u; i++) {
        words[i] = 0xFFFFFFFFu;
    }
    CHECK(dect_export_data(line, sizeof(line), 0xFFFFFFF0u, words, 16u) == DECT_OK);
    CHECK(strlen(line) == 2u + 10u + 16u * 9u + 1u);
    CHECK(dect_export_data(line, sizeof(line), 0u, words, 0u) == DECT_E_ARG);
    CHECK(dect_export_data(line, sizeof(line), 0u, words, 17u) == DECT_E_ARG);
    CHECK(dect_export_data(line, sizeof(line), 0u, NULL, 1u) == DECT_E_ARG);
    CHECK(dect_export_end(line, sizeof(line), 0x0000ABCDu) == DECT_OK);
    CHECK(strcmp(line, "END crc32=0000abcd\n") == 0);
}

/* The embedded burst: mix carrier 2 (+864 kHz) to zero, low-pass, take the sign of the phase step in the middle of
 * each symbol. 16e6 / 1.152e6 samples per symbol; a 1 is the higher frequency. */
static void selftest_burst(void)
{
    /* S field of a base, then the A field of the architecture's selftest */
    static const uint8_t want[12] = {0xAA, 0xAA, 0xE9, 0x8A, 0x6E, 0x00, 0x4E, 0xB4, 0xBD, 0x50, 0x8A, 0x9E};
    static double re[DECT_SELFTEST_WORDS];
    static double im[DECT_SELFTEST_WORDS];
    const double pi = acos(-1.0);
    const double sps = 16.0e6 / 1.152e6;
    const double offset = 864000.0 / 16.0e6;
    uint32_t wrong = 0;
    double power = 0.0;

    _Static_assert(DECT_SELFTEST_WORDS == 2304u, "the firmware buffer size");
    _Static_assert(DECT_SELFTEST_P0 + 1334u < DECT_SELFTEST_WORDS, "preamble, S and A must fit");
    CHECK(dect_carrier_offset_hz(DECT_SELFTEST_CARRIER) == 864000);
    for (uint32_t n = 0; n < DECT_SELFTEST_WORDS; n++) {
        const double i = dect_iq_i(dect_selftest_words[n]);
        const double q = dect_iq_q(dect_selftest_words[n]);
        const double c = cos(2.0 * pi * offset * n);
        const double s = sin(2.0 * pi * offset * n);

        re[n] = i * c + q * s;
        im[n] = q * c - i * s;
        CHECK((dect_selftest_words[n] >> 20) == 0u);
        if (n < DECT_SELFTEST_P0) {
            CHECK(i == 0.0 && q == 0.0);
        } else if (n < DECT_SELFTEST_P0 + 1300u) {
            power += i * i + q * q;
        }
    }
    CHECK(fabs(sqrt(power / 1300.0) - 100.0) < 1.0); /* amplitude 100 LSB */
    for (uint32_t bit = 0; bit < 96u; bit++) {
        const uint32_t mid = DECT_SELFTEST_P0 + (uint32_t)(((double)bit + 0.5) * sps);
        double step = 0.0;

        for (uint32_t n = mid - 3u; n <= mid + 3u; n++) {
            double ar = 0.0;
            double ai = 0.0;
            double br = 0.0;
            double bi = 0.0;

            for (uint32_t t = 0; t < 7u; t++) { /* 7-sample moving average */
                ar += re[n - 3u + t];
                ai += im[n - 3u + t];
                br += re[n - 4u + t];
                bi += im[n - 4u + t];
            }
            step += atan2(ai * br - ar * bi, ar * br + ai * bi);
        }
        if ((step > 0.0) != (((want[bit / 8u] >> (7u - bit % 8u)) & 1u) != 0u)) {
            wrong++;
        }
    }
    CHECK(wrong == 0u);
}

/* An export of a made-up capture, and the words it stands for. */
static void write_roundtrip(const char *base)
{
    static uint32_t words[1000];
    char path[512];
    char line[DECT_EXPORT_LINE_MAX];
    uint32_t crc = 0;
    FILE *txt;
    FILE *iq;

    for (uint32_t n = 0; n < 1000u; n++) {
        words[n] = (n >= 100u && n < 300u) || n >= 995u ? dect_iq_pack((int16_t)(n % 500u), -3) : 0u;
    }
    (void)snprintf(path, sizeof(path), "%s.txt", base);
    txt = fopen(path, "wb");
    (void)snprintf(path, sizeof(path), "%s.iq", base);
    iq = fopen(path, "wb");
    CHECK(txt != NULL && iq != NULL);
    if (txt == NULL || iq == NULL) {
        return;
    }
    CHECK(dect_export_header(line, sizeof(line), 1000u) == DECT_OK);
    (void)fputs("dect> export\r\n", txt); /* console noise before the header */
    (void)fputs(line, txt);
    for (uint32_t first = 0; first < 1000u; first += 16u) {
        const uint32_t count = 1000u - first < 16u ? 1000u - first : 16u;

        crc = dect_export_crc32_words(crc, words + first, count);
        CHECK(dect_export_data(line, sizeof(line), first, words + first, count) == DECT_OK);
        (void)fputs(line, txt);
    }
    CHECK(dect_export_end(line, sizeof(line), crc) == DECT_OK);
    (void)fputs(line, txt);
    for (uint32_t n = 0; n < 1000u; n++) {
        for (uint32_t b = 0; b < 4u; b++) {
            (void)fputc((int)((words[n] >> (8u * b)) & 0xFFu), iq);
        }
    }
    CHECK(fclose(txt) == 0);
    CHECK(fclose(iq) == 0);
}

/* A span longer than asked for, as the driver returns it when a bank switch was late. */
static void clipping(void)
{
    static const uint32_t word = 0u;
    static const uint32_t counts[5] = {15365u, 1024u, 14339u, 2053u, 13311u}; /* 46092 in all */
    dect_capture_t c;
    uint32_t total = 0;

    memset(&c, 0, sizeof(c));
    for (uint32_t i = 0; i < 5u; i++) {
        c.seg[i].words = &word;
        c.seg[i].count = counts[i];
    }
    c.segs = 5;
    CHECK(capture_clip(NULL, 1) == DECT_E_ARG);
    CHECK(capture_clip(&c, 0) == DECT_E_ARG);
    CHECK(capture_clip(&c, 46093u) == DECT_E_RANGE);
    CHECK(c.segs == 5u && c.seg[4].count == 13311u);
    CHECK(capture_clip(&c, 46080u) == DECT_OK);
    for (uint32_t i = 0; i < c.segs; i++) {
        total += c.seg[i].count;
    }
    CHECK(c.segs == 5u && total == 46080u && c.seg[4].count == 13299u);
    CHECK(capture_clip(&c, 15365u) == DECT_OK); /* ends exactly on a seam: no empty run */
    CHECK(c.segs == 1u && c.seg[0].count == 15365u);
    c.segs = 6;
    CHECK(capture_clip(&c, 1) == DECT_E_ARG);
}

int main(int argc, char **argv)
{
    clipping();
    cycle_extension();
    commands();
    export_text();
    selftest_burst();
    if (argc > 1) {
        write_roundtrip(argv[1]);
    }
    printf("dect_scan_fw_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
