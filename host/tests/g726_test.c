/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * components/g726 tests. Where the expected values come from:
 *
 * - G.711 anchors: Recommendation G.711 table 2 / G.726 table 15.
 * - REF_* digests: CRC-32 of the output of an independent implementation, the ITU-T Software Tool
 *   Library codec (openitu/STL, commit cbacae95828179f1238967608e1b91cd515a0261), on the inputs of
 *   g726_ref_inputs.h. Regenerate with components/g726/reference/make_ref_digests.py. These are
 *   NOT the ITU test sequences. The two linear-PCM digests use STL with the G.726 Annex A changes
 *   applied by that script, so they are one step less independent.
 * - ITU-T G.726 test sequences (mu-law, 32 kbit/s): run only when the files are present, because
 *   they are not stored in this repository. Fetch them with
 *   components/g726/reference/fetch_itu_vectors.py. Set G726_REQUIRE_ITU=1 to fail without them.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "g726.h"
#include "../../components/g726/reference/g726_ref_inputs.h"

#define REF_ENC_ULAW 0xC7787DB6u
#define REF_DEC_ULAW 0xFF4F7B2Bu
#define REF_DEC_LINEAR 0x81C1CB70u
#define REF_ENC_LINEAR 0x667194EAu
#define REF_G711_COMPRESS 0x6399D432u
#define REF_G711_EXPAND 0x0C847A9Fu

#define N G726_REF_SAMPLES
#define ITU_MAX 16384u
#define ITU_PATH_MAX 1024u

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

static void check_crc(uint32_t got, uint32_t want, const char *what)
{
    if (got != want) {
        failures++;
        printf("FAIL: %s: CRC-32 0x%08X, reference 0x%08X\n", what, (unsigned)got, (unsigned)want);
    }
}

static uint32_t crc32_update(uint32_t crc, uint8_t byte)
{
    int k;
    crc ^= byte;
    for (k = 0; k < 8; k++) {
        crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t crc32_bytes(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0; i < n; i++) {
        crc = crc32_update(crc, p[i]);
    }
    return ~crc;
}

static uint32_t crc32_pcm(const int16_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0; i < n; i++) {
        crc = crc32_update(crc, (uint8_t)((uint16_t)p[i] & 0xFFu));
        crc = crc32_update(crc, (uint8_t)((uint16_t)p[i] >> 8));
    }
    return ~crc;
}

static int16_t pcm_in[N];
static int16_t pcm_out[N];
static uint8_t law_in[N];
static uint8_t law_out[N];
static uint8_t codes[N];
static uint8_t packed[N / 2u];
static uint8_t packed2[N / 2u];

static void pack(const uint8_t *nibbles, size_t n, uint8_t *out)
{
    size_t i;
    for (i = 0; i + 1u < n; i += 2u) {
        out[i / 2u] = (uint8_t)((nibbles[i] << 4) | (nibbles[i + 1u] & 15u));
    }
}

static void test_g711(void)
{
    static const struct {
        uint8_t law;
        int16_t pcm;
    } anchor[] = {
        {0xFFu, 0}, {0x7Fu, 0}, {0x80u, 32124}, {0x00u, -32124}, {0xFEu, 8}, {0x7Eu, -8},
        {0xEFu, 132}, {0x6Fu, -132},
    };
    static int16_t all_pcm[256];
    size_t i;
    long v;

    for (i = 0; i < sizeof anchor / sizeof anchor[0]; i++) {
        check(g711_ulaw_to_linear(anchor[i].law) == anchor[i].pcm, "G.711 expand anchor");
    }
    /* G.726 table 15, 14-bit magnitudes 0..3 scaled by 4. */
    check(g711_linear_to_ulaw(0) == 0xFFu, "compress 0");
    check(g711_linear_to_ulaw(4) == 0xFEu, "compress +1");
    check(g711_linear_to_ulaw(12) == 0xFDu, "compress +3");
    check(g711_linear_to_ulaw(32767) == 0x80u, "compress +max");
    check(g711_linear_to_ulaw(-32768) == 0x00u, "compress -max");

    for (i = 0; i < 256u; i++) {
        uint8_t u = (uint8_t)i;
        uint8_t back = g711_linear_to_ulaw(g711_ulaw_to_linear(u));
        all_pcm[i] = g711_ulaw_to_linear(u);
        check(back == ((u == 0x7Fu) ? 0xFFu : u), "G.711 round trip");
    }
    check_crc(crc32_pcm(all_pcm, 256u), REF_G711_EXPAND, "G.711 expand, all octets");

    i = 0;
    for (v = -32768L; v <= 32767L; v++) {
        law_out[i++] = g711_linear_to_ulaw((int16_t)v);
    }
    check_crc(crc32_bytes(law_out, 65536u), REF_G711_COMPRESS, "G.711 compress, all inputs");
}

static void test_reference_digests(void)
{
    g726_state_t st;

    g726_ref_ulaw(law_in);
    check(g726_init(&st) == G726_OK, "init");
    check(g726_encode_ulaw(&st, law_in, N, packed, sizeof packed) == G726_OK, "encode ulaw");
    check_crc(crc32_bytes(packed, N / 2u), REF_ENC_ULAW, "mu-law encoder against STL");

    g726_ref_codes(codes);
    pack(codes, N, packed);
    check(g726_init(&st) == G726_OK, "init");
    check(g726_decode_ulaw(&st, packed, N / 2u, law_out, sizeof law_out) == G726_OK,
          "decode ulaw");
    check_crc(crc32_bytes(law_out, N), REF_DEC_ULAW, "mu-law decoder against STL");

    check(g726_init(&st) == G726_OK, "init");
    check(g726_decode_linear(&st, packed, N / 2u, pcm_out, N) == G726_OK, "decode linear");
    check_crc(crc32_pcm(pcm_out, N), REF_DEC_LINEAR, "linear decoder against STL + Annex A");

    g726_ref_pcm(pcm_in);
    check(g726_init(&st) == G726_OK, "init");
    check(g726_encode_linear(&st, pcm_in, N, packed, sizeof packed) == G726_OK, "encode linear");
    check_crc(crc32_bytes(packed, N / 2u), REF_ENC_LINEAR, "linear encoder against STL + Annex A");
}

/* Splitting a stream into calls of any size must not change the output. */
static void test_chunking(void)
{
    static uint8_t law_whole[N];
    g726_state_t a;
    g726_state_t b;
    size_t done;
    size_t step = 1u;

    g726_ref_ulaw(law_in);
    check(g726_init(&a) == G726_OK && g726_init(&b) == G726_OK, "init");
    check(g726_encode_ulaw(&a, law_in, N, packed, sizeof packed) == G726_OK, "encode whole");
    for (done = 0; done < N;) {
        size_t n = 2u * step;
        if (n > N - done) {
            n = N - done;
        }
        check(g726_encode_ulaw(&b, law_in + done, n, packed2 + done / 2u,
                               sizeof packed2 - done / 2u) == G726_OK, "encode chunk");
        done += n;
        step = (step % 160u) + 1u;
    }
    check(memcmp(packed, packed2, sizeof packed) == 0, "encoder chunking");

    check(g726_init(&a) == G726_OK && g726_init(&b) == G726_OK, "init");
    check(g726_decode_ulaw(&a, packed, N / 2u, law_whole, sizeof law_whole) == G726_OK,
          "decode whole");
    for (done = 0; done < N / 2u;) {
        size_t n = step;
        if (n > N / 2u - done) {
            n = N / 2u - done;
        }
        check(g726_decode_ulaw(&b, packed + done, n, law_out + 2u * done,
                               sizeof law_out - 2u * done) == G726_OK, "decode chunk");
        done += n;
        step = (step % 80u) + 1u;
    }
    check(memcmp(law_whole, law_out, sizeof law_whole) == 0, "decoder chunking");
}

static void test_arguments(void)
{
    g726_state_t st;
    g726_state_t before;
    uint8_t law[4] = {0x12u, 0x34u, 0x56u, 0x78u};
    int16_t pcm[4] = {1000, -1000, 2000, -2000};
    uint8_t code[2] = {0xAAu, 0xAAu};
    uint8_t out_law[4] = {0xAAu, 0xAAu, 0xAAu, 0xAAu};
    int16_t out_pcm[4] = {77, 77, 77, 77};

    check(g726_init(NULL) == G726_E_ARG, "init NULL");
    check(g726_init(&st) == G726_OK, "init");
    before = st;

    check(g726_encode_ulaw(NULL, law, 4u, code, 2u) == G726_E_ARG, "encode NULL state");
    check(g726_encode_ulaw(&st, NULL, 4u, code, 2u) == G726_E_ARG, "encode NULL input");
    check(g726_encode_ulaw(&st, law, 4u, NULL, 2u) == G726_E_ARG, "encode NULL output");
    check(g726_encode_ulaw(&st, law, 3u, code, 2u) == G726_E_ARG, "encode odd count");
    check(g726_encode_ulaw(&st, law, 4u, code, 1u) == G726_E_SPACE, "encode short output");
    check(g726_encode_linear(NULL, pcm, 4u, code, 2u) == G726_E_ARG, "lin encode NULL state");
    check(g726_encode_linear(&st, NULL, 4u, code, 2u) == G726_E_ARG, "lin encode NULL input");
    check(g726_encode_linear(&st, pcm, 4u, NULL, 2u) == G726_E_ARG, "lin encode NULL output");
    check(g726_encode_linear(&st, pcm, 1u, code, 2u) == G726_E_ARG, "lin encode odd count");
    check(g726_encode_linear(&st, pcm, 4u, code, 1u) == G726_E_SPACE, "lin encode short output");
    check(g726_decode_ulaw(NULL, code, 2u, out_law, 4u) == G726_E_ARG, "decode NULL state");
    check(g726_decode_ulaw(&st, NULL, 2u, out_law, 4u) == G726_E_ARG, "decode NULL input");
    check(g726_decode_ulaw(&st, code, 2u, NULL, 4u) == G726_E_ARG, "decode NULL output");
    check(g726_decode_ulaw(&st, code, 2u, out_law, 3u) == G726_E_SPACE, "decode short output");
    check(g726_decode_ulaw(&st, code, SIZE_MAX, out_law, 4u) == G726_E_SPACE, "decode overflow");
    check(g726_decode_linear(NULL, code, 2u, out_pcm, 4u) == G726_E_ARG, "lin decode NULL state");
    check(g726_decode_linear(&st, NULL, 2u, out_pcm, 4u) == G726_E_ARG, "lin decode NULL input");
    check(g726_decode_linear(&st, code, 2u, NULL, 4u) == G726_E_ARG, "lin decode NULL output");
    check(g726_decode_linear(&st, code, 2u, out_pcm, 3u) == G726_E_SPACE, "lin decode short");

    check(memcmp(&st, &before, sizeof st) == 0, "state unchanged after refused calls");
    check(code[0] == 0xAAu && code[1] == 0xAAu, "no code written by refused calls");
    check(out_law[0] == 0xAAu && out_law[3] == 0xAAu, "no ulaw written by refused calls");
    check(out_pcm[0] == 77 && out_pcm[3] == 77, "no pcm written by refused calls");

    check(g726_encode_ulaw(&st, law, 0u, code, 0u) == G726_OK, "encode nothing");
    check(g726_decode_ulaw(&st, code, 0u, out_law, 0u) == G726_OK, "decode nothing");
    check(memcmp(&st, &before, sizeof st) == 0, "state unchanged by empty calls");
}

/* Sanity only (no reference): a tone survives the round trip through the linear interface. */
static void test_tone_snr(void)
{
    g726_state_t enc;
    g726_state_t dec;
    double signal = 0.0;
    double noise = 0.0;
    double snr;
    size_t i;

    for (i = 0; i < 8000u; i++) {
        pcm_in[i] = (int16_t)(8000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 8000.0));
    }
    check(g726_init(&enc) == G726_OK && g726_init(&dec) == G726_OK, "init");
    check(g726_encode_linear(&enc, pcm_in, 8000u, packed, sizeof packed) == G726_OK, "tone encode");
    check(g726_decode_linear(&dec, packed, 4000u, pcm_out, N) == G726_OK, "tone decode");
    for (i = 800u; i < 8000u; i++) {
        double e = (double)pcm_in[i] - (double)pcm_out[i];
        signal += (double)pcm_in[i] * (double)pcm_in[i];
        noise += e * e;
    }
    snr = 10.0 * log10(signal / (noise + 1.0));
    printf("1 kHz tone round trip SNR: %.1f dB\n", snr);
    check(snr > 25.0, "tone SNR above 25 dB");
}

/* ITU sequences are 16-bit little-endian words with the value in the low byte. */
static size_t itu_read(const char *dir, const char *name, uint8_t *out, size_t capacity)
{
    static uint8_t raw[2u * ITU_MAX + 1u];
    char path[ITU_PATH_MAX];
    FILE *f;
    size_t got;
    size_t i;
    int len = snprintf(path, sizeof path, "%s/%s", dir, name);

    if (len < 0 || (size_t)len >= sizeof path) {
        return 0;
    }
    f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    got = fread(raw, 1u, sizeof raw, f);
    if (fclose(f) != 0 || (got % 2u) != 0u || got / 2u > capacity) {
        return 0;
    }
    for (i = 0; i < got / 2u; i++) {
        out[i] = raw[2u * i];
    }
    return got / 2u;
}

static uint8_t itu_in[ITU_MAX];
static uint8_t itu_want[ITU_MAX];

static void itu_encoder(const char *dir, const char *in, const char *want, size_t samples)
{
    g726_state_t st;
    char what[128];
    size_t a = itu_read(dir, in, itu_in, ITU_MAX);
    size_t b = itu_read(dir, want, itu_want, ITU_MAX);
    size_t i;

    (void)snprintf(what, sizeof what, "ITU %s -> %s", in, want);
    if (a != samples || b != samples) {
        check(0, "ITU encoder file missing or wrong size");
        printf("      %s\n", what);
        return;
    }
    pack(itu_want, samples, packed2);
    check(g726_init(&st) == G726_OK, "init");
    check(g726_encode_ulaw(&st, itu_in, samples, packed, sizeof packed) == G726_OK, what);
    check(memcmp(packed, packed2, samples / 2u) == 0, what);

    /* The linear encoder fed with the expanded input is the same codec (Annex A, SL). */
    for (i = 0; i < samples; i++) {
        pcm_in[i] = g711_ulaw_to_linear(itu_in[i]);
    }
    check(g726_init(&st) == G726_OK, "init");
    check(g726_encode_linear(&st, pcm_in, samples, packed, sizeof packed) == G726_OK, what);
    check(memcmp(packed, packed2, samples / 2u) == 0, "ITU sequence through the linear encoder");
}

static void itu_decoder(const char *dir, const char *in, const char *want, size_t samples)
{
    g726_state_t st;
    char what[128];
    size_t a = itu_read(dir, in, itu_in, ITU_MAX);
    size_t b = itu_read(dir, want, itu_want, ITU_MAX);

    (void)snprintf(what, sizeof what, "ITU %s -> %s", in, want);
    if (a != samples || b != samples) {
        check(0, "ITU decoder file missing or wrong size");
        printf("      %s\n", what);
        return;
    }
    pack(itu_in, samples, packed);
    check(g726_init(&st) == G726_OK, "init");
    check(g726_decode_ulaw(&st, packed, samples / 2u, law_out, sizeof law_out) == G726_OK, what);
    check(memcmp(law_out, itu_want, samples) == 0, what);
}

static void test_itu(void)
{
    const char *dir = getenv("G726_ITU_DIR");
    const char *require = getenv("G726_REQUIRE_ITU");
    int before = failures;

    if (dir == NULL) {
        dir = DECT_TESTDATA_DIR "/g726_itu";
    }
    if (itu_read(dir, "nrm.m", itu_in, ITU_MAX) == 0u) {
        printf("ITU-T test sequences NOT PRESENT in %s: conformance NOT RUN\n", dir);
        check(require == NULL || strcmp(require, "1") != 0, "G726_REQUIRE_ITU set, vectors absent");
        return;
    }
    itu_encoder(dir, "nrm.m", "rn32fm.i", 16384u);
    itu_encoder(dir, "ovr.m", "rv32fm.i", 2048u);
    itu_decoder(dir, "rn32fm.i", "rn32fm.o", 16384u);
    itu_decoder(dir, "rv32fm.i", "rv32fm.o", 2048u);
    itu_decoder(dir, "rn32fa.i", "rn32fx.o", 16384u);
    itu_decoder(dir, "rv32fa.i", "rv32fx.o", 2048u);
    itu_decoder(dir, "i32", "ri32fm.o", 16384u);
    if (failures == before) {
        printf("ITU-T test sequences (32 kbit/s, mu-law output): 2 encoder, 5 decoder, all match\n");
    }
}

int main(void)
{
    test_g711();
    test_arguments();
    test_reference_digests();
    test_chunking();
    test_tone_snr();
    test_itu();
    if (failures != 0) {
        printf("g726_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("g726_test: pass\n");
    return 0;
}
