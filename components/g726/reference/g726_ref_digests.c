/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Prints the expected CRC-32 values used by host/tests/g726_test.c, computed by the ITU-T Software
 * Tool Library (STL) codec. Not part of any build of this repository: run make_ref_digests.py,
 * which downloads the STL sources at a pinned commit, outside the repository, and compiles this
 * file against them. STL code is under the ITU-T Software Tools' General Public License and is
 * never copied into this repository.
 *
 * The linear-PCM digests use STL with the changes of G.726 Annex A applied by the script:
 * SL = pcm >> 2 in place of EXPAND, output = SR limited to -8192..8191 (LIMO), times 4.
 */
#include <stdio.h>
#include <string.h>

#include "g711.h"
#include "g726.h" /* the STL header: compile with only the STL directory on the include path */

#include "g726_ref_inputs.h"

static uint32_t crc32_update(uint32_t crc, uint8_t byte)
{
    int k;
    crc ^= byte;
    for (k = 0; k < 8; k++) {
        crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t crc32_words(const short *w, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0; i < n; i++) {
        crc = crc32_update(crc, (uint8_t)((uint16_t)w[i] & 0xFFu));
        crc = crc32_update(crc, (uint8_t)((uint16_t)w[i] >> 8));
    }
    return ~crc;
}

static uint32_t crc32_low_bytes(const short *w, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0; i < n; i++) {
        crc = crc32_update(crc, (uint8_t)((uint16_t)w[i] & 0xFFu));
    }
    return ~crc;
}

/* Two codes per octet, earlier sample in bits 7:4. */
static uint32_t crc32_packed(const short *codes, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0; i + 1u < n; i += 2u) {
        crc = crc32_update(crc, (uint8_t)((codes[i] << 4) | codes[i + 1u]));
    }
    return ~crc;
}

static int16_t pcm[G726_REF_SAMPLES];
static uint8_t octets[G726_REF_SAMPLES];
static short in[G726_REF_SAMPLES];
static short out[G726_REF_SAMPLES];

int main(void)
{
    G726_state st;
    char mu[] = "0";
    char lin[] = "L";
    size_t i;
    const long n = (long)G726_REF_SAMPLES;

    g726_ref_ulaw(octets);
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        in[i] = octets[i];
    }
    memset(&st, 0, sizeof st);
    G726_encode(in, out, n, mu, 4, 1, &st);
    printf("REF_ENC_ULAW 0x%08Xu\n", crc32_packed(out, G726_REF_SAMPLES));

    g726_ref_codes(octets);
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        in[i] = octets[i];
    }
    memset(&st, 0, sizeof st);
    G726_decode(in, out, n, mu, 4, 1, &st);
    printf("REF_DEC_ULAW 0x%08Xu\n", crc32_low_bytes(out, G726_REF_SAMPLES));
    memset(&st, 0, sizeof st);
    G726_decode(in, out, n, lin, 4, 1, &st);
    printf("REF_DEC_LINEAR 0x%08Xu\n", crc32_words(out, G726_REF_SAMPLES));

    g726_ref_pcm(pcm);
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        in[i] = pcm[i];
    }
    memset(&st, 0, sizeof st);
    G726_encode(in, out, n, lin, 4, 1, &st);
    printf("REF_ENC_LINEAR 0x%08Xu\n", crc32_packed(out, G726_REF_SAMPLES));

    /* G.711 mu-law: every 16-bit input, then every octet. */
    {
        static short all[65536];
        static short law[65536];
        for (i = 0; i < 65536u; i++) {
            all[i] = (short)((long)i - 32768L);
        }
        ulaw_compress(65536L, all, law);
        printf("REF_G711_COMPRESS 0x%08Xu\n", crc32_low_bytes(law, 65536u));
        for (i = 0; i < 256u; i++) {
            law[i] = (short)i;
        }
        ulaw_expand(256L, law, all);
        printf("REF_G711_EXPAND 0x%08Xu\n", crc32_words(all, 256u));
    }
    return 0;
}
