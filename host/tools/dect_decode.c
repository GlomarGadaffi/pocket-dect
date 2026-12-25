/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Run the receive chain over a .iq file (raw capture words, see dect_common.h), for instance one made by
 * tools/iq_plot.py from a board's `export`.
 *
 *   dect_decode [--swap-iq] [--sync-errors 0..4] [--carriers 0x1F] file.iq
 *
 * Prints every packet found and the bases the tracker makes of them. Only identity (NT) and system information
 * (QT) tails are shown. Times are sample positions in the file, so a masked export keeps its timing within one
 * capture but files made of several captures say nothing about the time between them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dect_phy.h"
#include "dect_tracker.h"

#define CHUNK DECT_SPAN_SAMPLES
#define OVERLAP 2048u   /* more than preamble, S and A with a margin at both ends */
#define BURSTS_MAX 256u
#define CHUNKS_MAX 100000u
#define SAME_PACKET_SAMPLES 64

static uint32_t s_words[CHUNK];
static dect_phy_t s_phy;
static dect_tracker_t s_tracker;
static dect_burst_t s_bursts[BURSTS_MAX];
static dect_obs_t s_obs[BURSTS_MAX];

typedef struct {
    int64_t start;
    uint8_t carrier;
} seen_t;

static seen_t s_previous[BURSTS_MAX];
static size_t s_previous_count;

/* Read up to `want` words, little-endian. */
static size_t read_words(FILE *file, uint32_t *words, size_t want, int *partial)
{
    size_t got = 0;

    while (got < want) {
        unsigned char b[4];
        const size_t n = fread(b, 1, sizeof(b), file);

        if (n != sizeof(b)) {
            *partial |= n != 0u;
            break;
        }
        words[got] = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        got++;
    }
    return got;
}

static void swap_iq(uint32_t *words, size_t count)
{
    for (size_t n = 0; n < count; n++) {
        words[n] = dect_iq_pack(dect_iq_q(words[n]), dect_iq_i(words[n]));
    }
}

static void print_rfpi(const uint8_t *r)
{
    printf("%02X %02X %02X %02X %02X", r[0], r[1], r[2], r[3], r[4]);
}

static void print_packet(const dect_burst_t *b, int64_t start)
{
    dect_afield_t a;
    dect_qt_t q;

    printf("sample %10lld (%9.3f ms) cn %u %-7s offset %7ld Hz power %7lu sync errors %u ", (long long)start,
           (double)start / 16000.0, (unsigned)(b->carrier + DECT_CARRIER_NUMBER_BASE),
           b->direction == (uint8_t)DECT_DIR_FP ? "base" : "handset", (long)b->freq_offset_hz,
           (unsigned long)b->power, (unsigned)b->sync_errors);
    if (dect_mac_parse(b->afield, &a) != DECT_OK) {
        printf("R-CRC bad\n");
        return;
    }
    printf("R-CRC good ");
    if (dect_mac_is_identity(&a, b->direction)) {
        printf("NT RFPI ");
        print_rfpi(a.tail);
    } else if (a.kind == (uint8_t)DECT_TAIL_QT && dect_mac_decode_qt(a.tail, &q) == DECT_OK) {
        printf("QT qh %u", (unsigned)q.qh);
        if (q.kind == (uint8_t)DECT_QT_STATIC) {
            printf(" sn %u cn %u pscn %u", (unsigned)q.slot_number, (unsigned)q.carrier_number,
                   (unsigned)q.scan_carrier);
        }
    } else {
        printf("other tail (not shown)");
    }
    printf("\n");
}

/* True if the previous chunk already had this packet. */
static int seen_before(uint8_t carrier, int64_t start)
{
    for (size_t i = 0; i < s_previous_count; i++) {
        const int64_t d = s_previous[i].start - start;

        if (s_previous[i].carrier == carrier && d > -SAME_PACKET_SAMPLES && d < SAME_PACKET_SAMPLES) {
            return 1;
        }
    }
    return 0;
}

static int process(uint32_t count, int64_t offset, unsigned long *packets)
{
    static seen_t now_seen[BURSTS_MAX];
    dect_capture_t capture;
    size_t found = 0;
    size_t used = 0;
    size_t kept = 0;
    dect_status_t rc;

    memset(&capture, 0, sizeof(capture));
    capture.seg[0].words = s_words;
    capture.seg[0].count = count;
    capture.segs = 1;
    rc = dect_phy_process(&s_phy, &capture, s_bursts, BURSTS_MAX, &found);
    if (rc != DECT_OK && rc != DECT_E_FULL) {
        fprintf(stderr, "dect_decode: phy error %d\n", (int)rc);
        return -1;
    }
    if (rc == DECT_E_FULL) {
        fprintf(stderr, "dect_decode: more than %u packets in one piece, some are not shown\n", (unsigned)BURSTS_MAX);
    }
    for (size_t i = 0; i < found && i < BURSTS_MAX; i++) {
        const dect_burst_t *b = &s_bursts[i];
        const int64_t start = offset + b->start_sample;
        dect_obs_t *o;

        now_seen[kept].start = start;
        now_seen[kept].carrier = b->carrier;
        kept++;
        if (seen_before(b->carrier, start)) {
            continue;
        }
        print_packet(b, start);
        (*packets)++;
        o = &s_obs[used++];
        /* one frame of bias, so that a packet starting just before the file is still a valid time */
        o->time_ticks = (uint64_t)(start + (int64_t)DECT_FRAME_TICKS);
        o->freq_offset_hz = b->freq_offset_hz;
        o->power = b->power;
        o->carrier = b->carrier;
        o->direction = b->direction;
        memcpy(o->afield, b->afield, DECT_AFIELD_BYTES);
    }
    memcpy(s_previous, now_seen, kept * sizeof(now_seen[0]));
    s_previous_count = kept;
    if (dect_tracker_add(&s_tracker, s_obs, used) != DECT_OK) {
        fprintf(stderr, "dect_decode: tracker error\n");
        return -1;
    }
    return 0;
}

static int print_bases(void)
{
    size_t count = 0;
    dect_tracker_stats_t stats;

    if (dect_tracker_count(&s_tracker, &count) != DECT_OK || dect_tracker_stats(&s_tracker, &stats) != DECT_OK) {
        return -1;
    }
    printf("%u base(s); R-CRC good %lu, bad %lu, duplicates %lu\n", (unsigned)count, (unsigned long)stats.crc_good,
           (unsigned long)stats.crc_bad, (unsigned long)stats.duplicates);
    for (size_t i = 0; i < count; i++) {
        dect_base_t base;

        if (dect_tracker_get(&s_tracker, i, &base) != DECT_OK) {
            return -1;
        }
        printf("RFPI ");
        print_rfpi(base.rfpi);
        printf("  %s, nt base %lu handset %lu, qt %lu, offset %ld Hz", base.confirmed ? "confirmed" : "seen once",
               (unsigned long)base.nt_from_base, (unsigned long)base.nt_from_handset, (unsigned long)base.qt_count,
               (long)base.freq_offset_hz);
        if (base.has_static) {
            printf(", sn %u cn %u", (unsigned)base.static_info.slot_number,
                   (unsigned)base.static_info.carrier_number);
        }
        printf("\n");
    }
    if (stats.inverted_spectrum != 0u) {
        printf("WARNING: %lu packet(s) pass the R-CRC only inverted: try --swap-iq\n",
               (unsigned long)stats.inverted_spectrum);
    }
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: dect_decode [--swap-iq] [--sync-errors 0..4] [--carriers 0x01..0x1F] file.iq\n");
    return 2;
}

/* A whole number (decimal or 0x hex) within [low, high]. */
static int number(const char *text, long low, long high, long *out)
{
    char *end = NULL;
    const long value = strtol(text, &end, 0);

    if (end == text || *end != '\0' || value < low || value > high) {
        return 0;
    }
    *out = value;
    return 1;
}

int main(int argc, char **argv)
{
    dect_phy_config_t config = {0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT};
    const char *path = NULL;
    FILE *file;
    int swap = 0;
    int partial = 0;
    int failed = 0;
    uint32_t held = 0;
    int64_t offset = 0;
    unsigned long packets = 0;
    unsigned long long samples = 0;

    for (int i = 1; i < argc; i++) {
        long value = 0;

        if (strcmp(argv[i], "--swap-iq") == 0) {
            swap = 1;
        } else if (strcmp(argv[i], "--sync-errors") == 0 && i + 1 < argc &&
                   number(argv[i + 1], 0, (long)DECT_PHY_SYNC_ERRORS_LIMIT, &value)) {
            config.max_sync_errors = (uint8_t)value;
            i++;
        } else if (strcmp(argv[i], "--carriers") == 0 && i + 1 < argc && number(argv[i + 1], 1, 0x1F, &value)) {
            config.carrier_mask = (uint8_t)value;
            i++;
        } else if (argv[i][0] != '-' && path == NULL) {
            path = argv[i];
        } else {
            return usage();
        }
    }
    if (path == NULL) {
        return usage();
    }
    if (dect_phy_init(&s_phy, &config) != DECT_OK || dect_tracker_init(&s_tracker) != DECT_OK) {
        fprintf(stderr, "dect_decode: could not start the receive chain\n");
        return 1;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "dect_decode: cannot open %s\n", path);
        return 1;
    }
    for (uint32_t chunk = 0; chunk < CHUNKS_MAX; chunk++) {
        const size_t got = read_words(file, s_words + held, CHUNK - held, &partial);

        if (got == 0u) {
            break;
        }
        if (swap) {
            swap_iq(s_words + held, got);
        }
        samples += got;
        held += (uint32_t)got;
        if (process(held, offset, &packets) != 0) {
            failed = 1;
            break;
        }
        if (held < CHUNK) {
            break; /* that was the end of the file */
        }
        memmove(s_words, s_words + (CHUNK - OVERLAP), OVERLAP * sizeof(s_words[0]));
        offset += (int64_t)(CHUNK - OVERLAP);
        held = OVERLAP;
    }
    if (ferror(file)) {
        fprintf(stderr, "dect_decode: read error\n");
        failed = 1;
    }
    (void)fclose(file);
    if (partial) {
        fprintf(stderr, "dect_decode: the file does not end on a whole word\n");
    }
    printf("%llu samples, %lu packet(s)\n", samples, packets);
    if (print_bases() != 0) {
        failed = 1;
    }
    return failed || samples == 0u ? 1 : 0;
}
