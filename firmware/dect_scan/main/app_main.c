/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * dect_scan: a receive-only DECT 6.0 identity scanner for the owner's own base and handsets.
 *
 * One task on core 1 owns the radio, the processing and the console, so nothing here is shared between tasks.
 * Only S and A fields are used; of the A field only identity (NT) and system information (QT) are shown.
 */
#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <esp_sdr/esp_sdr.h>

#include "sdr_os.h"

#include "dect_mask.h"
#include "dect_sched.h"
#include "dect_tracker.h"

#include "console_io.h"
#include "crystal.h"
#include "dect_cmd.h"
#include "dect_export.h"
#include "radio.h"
#include "selftest_burst.h"

#define APP_CORE 1
#define APP_PRIORITY 5
/* Provisional: not measured on a board. `stats` prints what has never been used. */
#define APP_STACK_BYTES 8192u
#define BURSTS_MAX 64u
#define TYPED_MAX 80u
#define DRAIN_MAX 128u
#define FAILURES_MAX 20u      /* consecutive failed captures before a command gives up */
#define WATCH_MARGIN_TICKS 1000u /* start a watch capture 62 us before the packet */
#define EXPORT_TRIES 32u
#define ENVELOPE_RUNS_MAX 16u
#define ANNOUNCED_MAX DECT_TRACKER_BASES_MAX
/* The selftest input: the embedded packet and then silence, this long, repeated. The phy reports one packet per
 * carrier per packet time (about 5900 samples), so copies cannot be closer, as on air. */
#define SELFTEST_STRIDE 6144u
#define SELFTEST_COPIES 5u
_Static_assert(DECT_SELFTEST_WORDS <= SELFTEST_STRIDE && SELFTEST_STRIDE <= ESP_SDR_SAMPLES_MAX,
               "the selftest input must fit one radio bank");
#define SPAN_BLOCKS (DECT_SPAN_SAMPLES / DECT_MASK_BLOCK_SAMPLES)
#define CYCLES_PER_MS 240000u

static const char *const TAG = "dect_scan";

typedef struct {
    uint32_t spans;
    uint32_t capture_eio;
    uint32_t capture_timeout;
    uint32_t capture_other;
    uint32_t phy_errors;
    uint32_t phy_full;
    uint32_t sched_errors;
    uint32_t tracker_errors;
    uint32_t last_cycles;
    uint32_t max_cycles;
} app_stats_t;

/* The result of one capture and its processing. The words stay valid until the next capture. */
typedef struct {
    dect_capture_t capture;
    uint64_t t0;
    size_t bursts;
} span_result_t;

static dect_phy_t s_phy;
static dect_tracker_t s_tracker;
static dect_sched_t s_sched;
static dect_burst_t s_bursts[BURSTS_MAX];
static dect_burst_t s_good[BURSTS_MAX];
static dect_obs_t s_obs[BURSTS_MAX];
static dect_window_t s_windows[DECT_MASK_WINDOWS_MAX];
static app_stats_t s_stats;

static int32_t s_ppb;
static int s_gain = RADIO_GAIN_DEFAULT;
static int s_lpf = RADIO_LPF_DEFAULT;
static bool s_radio_up;
/* The base that `watch` follows: the first whose NT was heard, and where in the frame it was last. */
static bool s_watch_known;
static uint32_t s_watch_phase;
static uint8_t s_watch_rfpi[DECT_RFPI_BYTES];
static uint8_t s_announced[ANNOUNCED_MAX][DECT_RFPI_BYTES];
static uint32_t s_announced_count;

static StackType_t s_stack[APP_STACK_BYTES];
static StaticTask_t s_tcb;

/* ------------------------------------------------------------ printing */

static void print_rfpi_bytes(const uint8_t rfpi[DECT_RFPI_BYTES])
{
    console_printf("%02X %02X %02X %02X %02X", rfpi[0], rfpi[1], rfpi[2], rfpi[3], rfpi[4]);
}

static void print_rfpi_fields(const uint8_t rfpi[DECT_RFPI_BYTES])
{
    static const char classes[] = "ABCDE";
    dect_rfpi_t f;

    if (dect_mac_decode_rfpi(rfpi, &f) != DECT_OK) {
        return;
    }
    console_printf("  class %c code 0x%04" PRIx32 " fpn 0x%05" PRIx32 " rpn %u%s\n",
                   f.arc < 5u ? classes[f.arc] : '?', f.operator_code, f.fpn, (unsigned)f.rpn,
                   f.e != 0u ? " (has a secondary identity list)" : "");
}

static void print_base(const dect_base_t *b)
{
    console_printf("RFPI ");
    print_rfpi_bytes(b->rfpi);
    console_printf("  %s  nt base=%" PRIu32 " handset=%" PRIu32 " qt=%" PRIu32 "\n",
                   b->confirmed != 0u ? "confirmed" : "seen once", b->nt_from_base, b->nt_from_handset,
                   b->qt_count);
    print_rfpi_fields(b->rfpi);
    console_printf("  heard on carrier");
    for (uint32_t i = 0; i < DECT_CARRIERS; i++) {
        if ((b->carrier_mask & (1u << i)) != 0u) {
            console_printf(" %" PRIu32, i + DECT_CARRIER_NUMBER_BASE);
        }
    }
    console_printf("  offset %" PRId32 " Hz  power %" PRIu32 " LSB^2\n", b->freq_offset_hz, b->power);
    if (b->has_static != 0u) {
        const dect_qt_t *q = &b->static_info;

        console_printf("  static: sn %u sp %u transceivers %u cn %u pscn %u carriers0-9 0x%03x ext %u nr %u\n",
                       (unsigned)q->slot_number, (unsigned)q->start_position, (unsigned)q->transceivers,
                       (unsigned)q->carrier_number, (unsigned)q->scan_carrier, (unsigned)q->carriers_0_9,
                       (unsigned)q->ext_carriers_follow, (unsigned)q->nr);
    }
    if (b->has_ext != 0u) {
        console_printf("  extended: rf band %u carriers10-32 0x%06" PRIx32 "\n", (unsigned)b->ext_info.rf_band,
                       b->ext_info.carriers_10_32);
    }
    if (b->has_multiframe != 0u) {
        console_printf("  multiframe %" PRIu32 "\n", b->multiframe);
    }
}

static void print_bases(void)
{
    size_t count = 0;
    dect_tracker_stats_t st;
    static dect_base_t base; /* one task only */

    if (dect_tracker_count(&s_tracker, &count) != DECT_OK || dect_tracker_stats(&s_tracker, &st) != DECT_OK) {
        console_printf("tracker: not available\n");
        return;
    }
    console_printf("%u base(s); packets %" PRIu32 ", R-CRC good %" PRIu32 ", bad %" PRIu32 "\n", (unsigned)count,
                   st.observations, st.crc_good, st.crc_bad);
    for (size_t i = 0; i < count; i++) {
        if (dect_tracker_get(&s_tracker, i, &base) == DECT_OK) {
            print_base(&base);
        }
    }
    if (st.inverted_spectrum != 0u) {
        console_printf("WARNING: %" PRIu32 " packet(s) pass the R-CRC only inverted: I and Q look swapped\n",
                       st.inverted_spectrum);
    }
}

/* Say so the first time each base is confirmed. */
static void announce(void)
{
    static dect_base_t base;
    size_t count = 0;

    if (dect_tracker_count(&s_tracker, &count) != DECT_OK) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        bool known = false;

        if (dect_tracker_get(&s_tracker, i, &base) != DECT_OK || base.confirmed == 0u) {
            continue;
        }
        for (uint32_t a = 0; a < s_announced_count && a < ANNOUNCED_MAX; a++) {
            known = known || memcmp(s_announced[a], base.rfpi, DECT_RFPI_BYTES) == 0;
        }
        if (!known) {
            memcpy(s_announced[s_announced_count % ANNOUNCED_MAX], base.rfpi, DECT_RFPI_BYTES);
            s_announced_count++;
            console_printf("base confirmed: RFPI ");
            print_rfpi_bytes(base.rfpi);
            console_printf("\n");
        }
    }
}

/* ------------------------------------------------------------ radio and processing */

/* Times from before and after cannot be compared: start the clock and the table afresh. */
static bool new_timebase(void)
{
    s_watch_known = false;
    s_announced_count = 0;
    if (dect_sched_init(&s_sched, sdr_cycles64(), s_ppb) != DECT_OK ||
        dect_tracker_init(&s_tracker) != DECT_OK) {
        console_printf("internal error: scheduler or tracker did not start\n");
        return false;
    }
    return true;
}

static bool ensure_radio(void)
{
    const char *step = "";
    bool vco_warning = false;
    int rc;

    if (s_radio_up) {
        return true;
    }
    rc = radio_start(s_ppb, s_lpf, s_gain, &vco_warning, &step);
    if (rc != 0) {
        console_printf("radio: %s failed (%d)\n", step, rc);
        return false;
    }
    if (vco_warning) {
        console_printf("radio: the PLL is outside its window; it may still lock\n");
    }
    if (!new_timebase()) {
        return false;
    }
    s_radio_up = true;
    console_printf("radio up: LO %" PRIu32 " Hz, filter %d, gain %d, crystal %" PRId32 " ppb\n",
                   (uint32_t)DECT_LO_HZ, s_lpf, s_gain, s_ppb);
    return true;
}

/* Remember where the watched base is in the frame. */
static void follow(const dect_obs_t *obs)
{
    dect_afield_t a;

    if (obs->direction != (uint8_t)DECT_DIR_FP || dect_mac_parse(obs->afield, &a) != DECT_OK ||
        a.kind != (uint8_t)DECT_TAIL_NT) {
        return;
    }
    if (!s_watch_known) {
        memcpy(s_watch_rfpi, a.tail, DECT_RFPI_BYTES);
        s_watch_known = true;
    }
    if (memcmp(s_watch_rfpi, a.tail, DECT_RFPI_BYTES) == 0) {
        s_watch_phase = (uint32_t)(obs->time_ticks % DECT_FRAME_TICKS);
    }
}

/* Capture at `at_cycles`, demodulate, and give the packets to the tracker. */
static bool take_span(uint64_t at_cycles, span_result_t *out)
{
    size_t used = 0;
    uint32_t start;
    dect_status_t rc;
    const int err = radio_capture(at_cycles, &out->capture, &out->t0);

    out->bursts = 0;
    if (err != 0) {
        if (err == -EIO) {
            s_stats.capture_eio++;
        } else if (err == -ETIMEDOUT) {
            s_stats.capture_timeout++;
        } else {
            s_stats.capture_other++;
        }
        return false;
    }
    s_stats.spans++;
    start = sdr_cycles32();
    rc = dect_phy_process(&s_phy, &out->capture, s_bursts, BURSTS_MAX, &out->bursts);
    s_stats.last_cycles = sdr_cycles32() - start;
    if (s_stats.last_cycles > s_stats.max_cycles) {
        s_stats.max_cycles = s_stats.last_cycles;
    }
    if (rc == DECT_E_FULL) {
        s_stats.phy_full++;
    } else if (rc != DECT_OK) {
        s_stats.phy_errors++;
        out->bursts = 0;
        return false;
    }
    for (size_t i = 0; i < out->bursts && i < BURSTS_MAX; i++) {
        dect_obs_t *o = &s_obs[used];

        if (dect_sched_time(&s_sched, out->t0, s_bursts[i].start_sample, &o->time_ticks) != DECT_OK) {
            s_stats.sched_errors++;
            continue;
        }
        o->freq_offset_hz = s_bursts[i].freq_offset_hz;
        o->power = s_bursts[i].power;
        o->carrier = s_bursts[i].carrier;
        o->direction = s_bursts[i].direction;
        memcpy(o->afield, s_bursts[i].afield, DECT_AFIELD_BYTES);
        used++;
    }
    if (dect_tracker_add(&s_tracker, s_obs, used) != DECT_OK) {
        s_stats.tracker_errors++;
        return false;
    }
    for (size_t i = 0; i < used; i++) {
        follow(&s_obs[i]);
    }
    return true;
}

/* The next capture of the sweep over the whole frame. */
static bool sweep_span(span_result_t *out)
{
    dect_sched_plan_t plan;

    if (dect_sched_next(&s_sched, sdr_cycles64(), RADIO_LEAD_CYCLES, &plan) != DECT_OK) {
        s_stats.sched_errors++;
        return false;
    }
    return take_span(plan.at_cycles, out);
}

/* A capture that starts just before the watched base's place in the frame. With *previous set, the start is an odd
 * number of frames after it, so that all 16 frames of a multiframe come round. */
static bool watched_span(uint64_t *previous, span_result_t *out)
{
    const uint32_t phase = (s_watch_phase + DECT_FRAME_TICKS - WATCH_MARGIN_TICKS) % DECT_FRAME_TICKS;
    dect_sched_plan_t plan;
    uint64_t ticks = 0;

    if (dect_sched_next_at(&s_sched, sdr_cycles64(), RADIO_LEAD_CYCLES, phase, &plan) != DECT_OK ||
        dect_sched_time(&s_sched, plan.at_cycles, 0, &ticks) != DECT_OK) {
        s_stats.sched_errors++;
        return false;
    }
    if (*previous != 0u && ((ticks - *previous + DECT_FRAME_TICKS / 2u) / DECT_FRAME_TICKS) % 2u == 0u) {
        if (dect_sched_next_at(&s_sched, plan.at_cycles + 1u, 0u, phase, &plan) != DECT_OK ||
            dect_sched_time(&s_sched, plan.at_cycles, 0, &ticks) != DECT_OK) {
            s_stats.sched_errors++;
            return false;
        }
    }
    *previous = ticks;
    return take_span(plan.at_cycles, out);
}

/* True if a key was typed; the rest of what was typed is thrown away. A line feed does not count: the one that
 * ends the command's own CR LF is still waiting here. */
static bool stop_requested(void)
{
    const int ch = console_getc();

    if (ch < 0 || ch == '\n') {
        return false;
    }
    for (uint32_t i = 0; i < DRAIN_MAX && console_getc() >= 0; i++) {
    }
    return true;
}

/* ------------------------------------------------------------ commands */

static void cmd_scan(int32_t seconds)
{
    const int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    uint32_t failures = 0;
    span_result_t span;

    if (!ensure_radio()) {
        return;
    }
    console_printf("scan: %" PRId32 " s, any key stops\n", seconds);
    while (esp_timer_get_time() < end && !stop_requested()) {
        if (sweep_span(&span)) {
            failures = 0;
            announce();
        } else if (++failures >= FAILURES_MAX) {
            console_printf("scan: %u captures failed in a row, giving up (see stats)\n", (unsigned)FAILURES_MAX);
            break;
        }
    }
    print_bases();
}

/* One line per packet with a good R-CRC. */
static void print_packet(const dect_burst_t *b, uint64_t t0)
{
    dect_afield_t a;
    dect_qt_t q;
    uint64_t ticks = 0;

    if (dect_mac_parse(b->afield, &a) != DECT_OK ||
        dect_sched_time(&s_sched, t0, b->start_sample, &ticks) != DECT_OK) {
        return;
    }
    console_printf("t %" PRIu64 " frame+%" PRIu32 " cn %u %s off %" PRId32 " pwr %" PRIu32 " err %u ", ticks,
                   (uint32_t)(ticks % DECT_FRAME_TICKS), (unsigned)(b->carrier + DECT_CARRIER_NUMBER_BASE),
                   b->direction == (uint8_t)DECT_DIR_FP ? "base" : "handset", b->freq_offset_hz, b->power,
                   (unsigned)b->sync_errors);
    if (a.kind == (uint8_t)DECT_TAIL_NT) {
        console_printf("NT ");
        print_rfpi_bytes(a.tail);
    } else if (a.kind == (uint8_t)DECT_TAIL_QT && dect_mac_decode_qt(a.tail, &q) == DECT_OK) {
        if (q.kind == (uint8_t)DECT_QT_STATIC) {
            console_printf("QT static sn %u cn %u pscn %u", (unsigned)q.slot_number, (unsigned)q.carrier_number,
                           (unsigned)q.scan_carrier);
        } else if (q.kind == (uint8_t)DECT_QT_MULTIFRAME) {
            console_printf("QT multiframe %" PRIu32, q.multiframe);
        } else {
            console_printf("QT qh %u", (unsigned)q.qh);
        }
    } else {
        console_printf("other tail (not shown)");
    }
    console_printf("\n");
}

static void cmd_watch(int32_t seconds)
{
    const int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    uint64_t previous = 0;
    uint32_t failures = 0;
    span_result_t span;

    if (!s_radio_up || !s_watch_known) {
        console_printf("watch: no base heard yet; run scan first\n");
        return;
    }
    console_printf("watch: RFPI ");
    print_rfpi_bytes(s_watch_rfpi);
    console_printf(", %" PRId32 " s, any key stops\n", seconds);
    while (esp_timer_get_time() < end && !stop_requested()) {
        if (!watched_span(&previous, &span)) {
            if (++failures >= FAILURES_MAX) {
                console_printf("watch: %u captures failed in a row, giving up\n", (unsigned)FAILURES_MAX);
                break;
            }
            continue;
        }
        failures = 0;
        for (size_t i = 0; i < span.bursts && i < BURSTS_MAX; i++) {
            print_packet(&s_bursts[i], span.t0);
        }
    }
}

/* Where the energy is in one capture, against the 10 ms frame of our clock. Power only: no signal content. */
static void print_envelope(const span_result_t *span, uint32_t number)
{
    uint32_t power = 0;
    uint32_t quietest = UINT32_MAX;
    uint32_t loudest = 0;
    uint32_t runs = 0;
    uint32_t run_start = 0;
    uint32_t run_peak = 0;

    for (uint32_t b = 0; b < SPAN_BLOCKS; b++) {
        if (dect_mask_block_power(&span->capture, b, &power) != DECT_OK) {
            return;
        }
        quietest = power < quietest ? power : quietest;
        loudest = power > loudest ? power : loudest;
    }
    console_printf("span %" PRIu32 ": quietest %" PRIu32 " loudest %" PRIu32 " LSB^2\n", number, quietest,
                   loudest);
    /* one block past the end closes a run that reaches it */
    for (uint32_t b = 0; b <= SPAN_BLOCKS; b++) {
        power = 0;
        if (b < SPAN_BLOCKS && dect_mask_block_power(&span->capture, b, &power) != DECT_OK) {
            return;
        }
        if (b < SPAN_BLOCKS && power > quietest * DECT_MASK_THRESHOLD_RATIO) {
            run_start = run_peak == 0u ? b : run_start;
            run_peak = power > run_peak ? power : run_peak;
        } else if (run_peak != 0u) {
            uint64_t ticks = 0;

            if (runs < ENVELOPE_RUNS_MAX &&
                dect_sched_time(&s_sched, span->t0, (int32_t)(run_start * DECT_MASK_BLOCK_SAMPLES),
                                &ticks) == DECT_OK) {
                const uint32_t in_frame = (uint32_t)(ticks % DECT_FRAME_TICKS);

                console_printf("  at frame+%5" PRIu32 " us  %4" PRIu32 " us long  peak %" PRIu32 "\n",
                               in_frame / 16u,
                               (b - run_start) * (DECT_MASK_BLOCK_SAMPLES / 16u), run_peak);
            }
            runs++;
            run_peak = 0;
        }
    }
    if (runs > ENVELOPE_RUNS_MAX) {
        console_printf("  and %" PRIu32 " more\n", runs - ENVELOPE_RUNS_MAX);
    }
}

static void cmd_envelope(int32_t spans)
{
    span_result_t span;

    if (!ensure_radio()) {
        return;
    }
    for (int32_t i = 0; i < spans && !stop_requested(); i++) {
        if (sweep_span(&span)) {
            print_envelope(&span, (uint32_t)i);
        } else {
            console_printf("span %" PRId32 ": capture failed (see stats)\n", i);
        }
    }
}

/* The keep-windows of a capture: around packets with a good R-CRC, and at energy onsets nothing explains. A sync
 * match by chance inside a voice field fails the R-CRC, so it opens no window. */
static size_t privacy_windows(const span_result_t *span)
{
    dect_afield_t a;
    size_t good = 0;
    size_t windows = 0;
    dect_status_t rc;

    for (size_t i = 0; i < span->bursts && i < BURSTS_MAX; i++) {
        if (dect_mac_parse(s_bursts[i].afield, &a) == DECT_OK) {
            s_good[good] = s_bursts[i];
            good++;
        }
    }
    rc = dect_mask_windows(&span->capture, s_good, good, s_windows, DECT_MASK_WINDOWS_MAX, &windows);
    return rc == DECT_OK || rc == DECT_E_FULL ? windows : 0u;
}

static bool send_line(const char *line)
{
    return console_write(line, strlen(line));
}

/* The only place raw samples leave the board, and only through dect_mask_read(). */
static void send_export(const span_result_t *span, size_t windows)
{
    char line[DECT_EXPORT_LINE_MAX];
    uint32_t words[DECT_EXPORT_WORDS_PER_LINE];
    uint32_t total = 0;
    uint32_t crc = 0;
    bool sent;

    for (uint32_t s = 0; s < span->capture.segs && s < DECT_CAPTURE_SEGS_MAX; s++) {
        total += span->capture.seg[s].count;
    }
    if (dect_export_header(line, sizeof(line), total) != DECT_OK) {
        console_printf("export: failed\n");
        return;
    }
    sent = send_line(line);
    for (uint32_t first = 0; first < total; first += DECT_EXPORT_WORDS_PER_LINE) {
        const uint32_t left = total - first;
        const uint32_t count = left < DECT_EXPORT_WORDS_PER_LINE ? left : DECT_EXPORT_WORDS_PER_LINE;

        if (dect_mask_read(&span->capture, s_windows, windows, first, count, words) != DECT_OK) {
            console_printf("export: failed\n");
            return;
        }
        crc = dect_export_crc32_words(crc, words, count);
        if (dect_export_data(line, sizeof(line), first, words, count) != DECT_OK) {
            console_printf("export: failed\n");
            return;
        }
        if (line[0] != '\0') {
            sent = send_line(line) && sent;
        }
    }
    if (dect_export_end(line, sizeof(line), crc) != DECT_OK) {
        console_printf("export: failed\n");
        return;
    }
    sent = send_line(line) && sent;
    if (!sent) {
        console_printf("export: bytes were dropped; the CRC check on the host will fail\n");
    }
}

static void cmd_export(void)
{
    uint64_t previous = 0;
    span_result_t span;

    if (!ensure_radio()) {
        return;
    }
    for (uint32_t i = 0; i < EXPORT_TRIES && !stop_requested(); i++) {
        const bool ok = s_watch_known && i < EXPORT_TRIES / 2u ? watched_span(&previous, &span) : sweep_span(&span);
        size_t windows;

        if (!ok) {
            continue;
        }
        windows = privacy_windows(&span);
        if (windows != 0u) {
            send_export(&span, windows);
            return;
        }
    }
    console_printf("export: nothing above the noise was captured\n");
}

/* Process the embedded packet, without touching the radio. */
static void cmd_selftest(void)
{
    static const uint8_t rfpi[DECT_RFPI_BYTES] = {0x00, 0x4E, 0xB4, 0xBD, 0x50};
    uint32_t *const input = esp_sdr_rx_burst_words();
    dect_capture_t capture;
    dect_afield_t a;
    size_t count = 0;
    uint32_t matches = 0;
    uint32_t start;
    uint32_t cycles;
    dect_status_t rc;

    /* The radio's capture bank serves as the buffer: it is reserved memory, ordinary SRAM while no capture runs,
     * and the memory the processing is timed on for real captures. */
    memset(input, 0, SELFTEST_STRIDE * sizeof(input[0]));
    memcpy(input, dect_selftest_words, sizeof(dect_selftest_words));
    memset(&capture, 0, sizeof(capture));
    for (uint32_t s = 0; s < SELFTEST_COPIES; s++) {
        capture.seg[s].words = input;
        capture.seg[s].count = SELFTEST_STRIDE;
    }
    capture.segs = SELFTEST_COPIES;

    start = sdr_cycles32();
    rc = dect_phy_process(&s_phy, &capture, s_bursts, BURSTS_MAX, &count);
    cycles = sdr_cycles32() - start;
    if (rc != DECT_OK) {
        console_printf("selftest: FAIL, phy returned %d\n", (int)rc);
        return;
    }
    for (size_t i = 0; i < count && i < BURSTS_MAX; i++) {
        if (s_bursts[i].carrier == DECT_SELFTEST_CARRIER && s_bursts[i].direction == (uint8_t)DECT_DIR_FP &&
            dect_mac_parse(s_bursts[i].afield, &a) == DECT_OK && a.kind == (uint8_t)DECT_TAIL_NT &&
            memcmp(a.tail, rfpi, DECT_RFPI_BYTES) == 0) {
            matches++;
        }
    }
    console_printf("selftest: %s, %" PRIu32 " of %u packets decoded, RFPI ",
                   matches == SELFTEST_COPIES ? "PASS" : "FAIL", matches, (unsigned)SELFTEST_COPIES);
    print_rfpi_bytes(rfpi);
    console_printf("\n");
    print_rfpi_fields(rfpi);
    console_printf("selftest: %" PRIu32 " cycles for %u samples; one %u-sample span would take about %" PRIu32
                   " ms (limit 100)\n",
                   cycles, (unsigned)(SELFTEST_COPIES * SELFTEST_STRIDE), (unsigned)DECT_SPAN_SAMPLES,
                   (uint32_t)((uint64_t)cycles * DECT_SPAN_SAMPLES / (SELFTEST_COPIES * SELFTEST_STRIDE) /
                              CYCLES_PER_MS));
}

static void cmd_xtal(const dect_cmd_t *cmd)
{
    int32_t stored = 0;
    esp_err_t err;

    if (cmd->id == DECT_CMD_XTAL_SHOW) {
        err = crystal_load(&stored);
        if (err == ESP_OK) {
            console_printf("xtal: stored %" PRId32 " ppb, in use %" PRId32 " ppb\n", stored, s_ppb);
        } else {
            console_printf("xtal: nothing stored (%s), in use %" PRId32 " ppb\n", esp_err_to_name(err), s_ppb);
        }
        return;
    }
    s_ppb = cmd->id == DECT_CMD_XTAL_SET ? cmd->value : 0;
    err = cmd->id == DECT_CMD_XTAL_SET ? crystal_store(s_ppb) : crystal_clear();
    console_printf("xtal: %" PRId32 " ppb in use, %s\n", s_ppb,
                   err == ESP_OK ? (cmd->id == DECT_CMD_XTAL_SET ? "stored" : "stored value cleared")
                                 : "NVS write failed");
    if (s_radio_up) {
        const int rc = radio_set_ppb(s_ppb);

        if (rc != 0) {
            console_printf("xtal: the radio did not retune (%d)\n", rc);
        }
        if (new_timebase()) {
            console_printf("xtal: the list of bases was cleared\n");
        } else {
            s_radio_up = false;
        }
    }
}

static void cmd_setting(const dect_cmd_t *cmd)
{
    const bool gain = cmd->id == DECT_CMD_GAIN;
    int rc = 0;

    if (s_radio_up) {
        rc = gain ? radio_set_gain((int)cmd->value) : radio_set_lpf((int)cmd->value);
    }
    if (rc == 0) {
        if (gain) {
            s_gain = (int)cmd->value;
        } else {
            s_lpf = (int)cmd->value;
        }
    }
    console_printf("%s %" PRId32 ": %s (%d)\n", gain ? "gain" : "lpf", cmd->value,
                   rc == 0 ? "ok" : "refused by the radio", rc);
}

static void cmd_stats(void)
{
    console_printf("captures %" PRIu32 ", failed: seam %" PRIu32 " timeout %" PRIu32 " other %" PRIu32 "\n",
                   s_stats.spans, s_stats.capture_eio, s_stats.capture_timeout, s_stats.capture_other);
    console_printf("phy errors %" PRIu32 " full %" PRIu32 ", scheduler errors %" PRIu32 ", tracker errors %" PRIu32
                   "\n",
                   s_stats.phy_errors, s_stats.phy_full, s_stats.sched_errors, s_stats.tracker_errors);
    console_printf("processing per capture: last %" PRIu32 " us, worst %" PRIu32 " us\n",
                   sdr_cycles_to_us(s_stats.last_cycles), sdr_cycles_to_us(s_stats.max_cycles));
    console_printf("heap free %u (lowest %u), stack never used %u bytes, console bytes dropped %" PRIu32 "\n",
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                   (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                   (unsigned)uxTaskGetStackHighWaterMark(NULL), console_dropped());
    if (s_radio_up) {
        print_bases();
    }
}

static void cmd_help(void)
{
    console_printf("selftest | scan [s] | watch [s] | envelope [spans] | export\n"
                   "xtal [set <ppb> | clear] | gain <-1..82> | lpf <-1..63> | stats\n");
}

static void run(const char *line)
{
    dect_cmd_t cmd;

    if (dect_cmd_parse(line, &cmd) != DECT_OK) {
        return;
    }
    switch (cmd.id) {
    case DECT_CMD_NONE:
        break;
    case DECT_CMD_HELP:
        cmd_help();
        break;
    case DECT_CMD_SELFTEST:
        cmd_selftest();
        break;
    case DECT_CMD_SCAN:
        cmd_scan(cmd.value);
        break;
    case DECT_CMD_WATCH:
        cmd_watch(cmd.value);
        break;
    case DECT_CMD_ENVELOPE:
        cmd_envelope(cmd.value);
        break;
    case DECT_CMD_EXPORT:
        cmd_export();
        break;
    case DECT_CMD_XTAL_SHOW:
    case DECT_CMD_XTAL_SET:
    case DECT_CMD_XTAL_CLEAR:
        cmd_xtal(&cmd);
        break;
    case DECT_CMD_GAIN:
    case DECT_CMD_LPF:
        cmd_setting(&cmd);
        break;
    case DECT_CMD_STATS:
        cmd_stats();
        break;
    case DECT_CMD_BAD_ARG:
        console_printf("bad argument; try help\n");
        break;
    case DECT_CMD_UNKNOWN:
    default:
        console_printf("unknown command; try help\n");
        break;
    }
}

static void app_task(void *arg)
{
    static const dect_phy_config_t config = {0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT};
    static char typed[TYPED_MAX];
    size_t len = 0;
    bool after_cr = false;
    esp_err_t err;

    (void)arg;
    console_printf("dect_scan: receive-only DECT 6.0 identity scanner\n");
    err = crystal_init();
    if (err == ESP_OK) {
        err = crystal_load(&s_ppb);
    }
    console_printf("crystal: %" PRId32 " ppb (%s)\n", s_ppb, err == ESP_OK ? "stored" : esp_err_to_name(err));
    if (dect_phy_init(&s_phy, &config) != DECT_OK) {
        ESP_LOGE(TAG, "phy did not start");
        vTaskSuspend(NULL);
    }
    cmd_help();
    console_printf("dect> ");
    for (;;) {
        const int ch = console_getc();

        if (ch < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (ch == '\n' && after_cr) { /* the second half of a CR LF */
            after_cr = false;
            continue;
        }
        after_cr = ch == '\r';
        if (ch == '\r' || ch == '\n') {
            typed[len] = '\0';
            console_printf("\n");
            run(typed);
            len = 0;
            console_printf("dect> ");
        } else if (ch == '\b' || ch == 0x7F) {
            if (len > 0u) {
                len--;
                console_printf("\b \b");
            }
        } else if (ch >= 0x20 && ch < 0x7F && len < TYPED_MAX - 1u) {
            typed[len] = (char)ch;
            len++;
            console_printf("%c", ch);
        }
    }
}

void app_main(void)
{
    const esp_err_t err = sdr_os_init();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sdr_os: %s", esp_err_to_name(err));
        return;
    }
    if (!console_init()) {
        ESP_LOGE(TAG, "console did not start");
        return;
    }
    (void)esp_log_set_vprintf(console_vprintf); /* returns the previous writer */
    if (xTaskCreateStaticPinnedToCore(app_task, "dect", APP_STACK_BYTES, NULL, APP_PRIORITY, s_stack, &s_tcb,
                                      APP_CORE) == NULL) {
        ESP_LOGE(TAG, "task did not start");
    }
}
