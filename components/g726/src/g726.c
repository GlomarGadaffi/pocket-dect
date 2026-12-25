/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ITU-T G.726 (12/90) at 32 kbit/s, written from the text of the recommendation. Block names in the
 * comments (FMULT, QUAN, ...) and the bit widths are its clause 4.2. The uniform PCM interface is
 * G.726 Annex A (11/94). G.711 mu-law compression of 16-bit input follows the convention of the
 * ITU-T Software Tool Library (one's complement magnitude for negative input).
 *
 * All arithmetic is on unsigned types holding the recommendation's two's complement and signed
 * magnitude words, so that nothing depends on how a compiler shifts negative numbers.
 */
#include <string.h>

#include "g726.h"

#define PREDICTOR_ZEROS 6u
#define ULAW_BIAS 33u
#define ULAW_MAG_MAX 8191u

/* Delayed variables of table 6. Names with 1, 2 are the values delayed by one and two samples. */
typedef struct {
    uint32_t yl;                  /* slow scale factor, 19 bits */
    uint16_t yu;                  /* fast scale factor, 13 bits */
    uint16_t dms;                 /* short term average of F(I) */
    uint16_t dml;                 /* long term average of F(I) */
    uint16_t ap;                  /* speed control */
    uint16_t a[2];                /* pole coefficients a1, a2 (16 bit two's complement) */
    uint16_t b[PREDICTOR_ZEROS];  /* zero coefficients b1..b6 (16 bit two's complement) */
    uint16_t dq[PREDICTOR_ZEROS]; /* quantized difference 1..6, 11 bit floating point */
    uint16_t sr[2];               /* reconstructed signal 1, 2, 11 bit floating point */
    uint8_t pk[2];                /* sign of dq + sez, 1 and 2 */
    uint8_t td;                   /* tone detected */
} g726_vars_t;

_Static_assert(sizeof(g726_vars_t) <= sizeof(g726_state_t), "G726_STATE_BYTES too small");

/* Quantized difference in the signed magnitude form of DQ. */
typedef struct {
    uint32_t sign;
    uint32_t mag;
} g726_dq_t;

/* Number of significant bits: 0 for 0, 1 for 1, 2 for 2..3, ... */
static uint32_t bit_length(uint32_t x)
{
    uint32_t n = 0u;
    while (x != 0u && n < 32u) {
        x >>= 1;
        n++;
    }
    return n;
}

/* FLOATA / FLOATB: sign, 4-bit exponent, 6-bit mantissa. */
static uint16_t to_float11(uint32_t sign, uint32_t mag)
{
    uint32_t exp = bit_length(mag);
    uint32_t mant = (mag == 0u) ? 32u : ((mag << 6) >> exp);
    return (uint16_t)((sign << 10) + (exp << 6) + mant);
}

/* FMULT: coefficient (16 bit two's complement) times floating point signal. */
static uint32_t fmult(uint32_t an, uint32_t srn)
{
    uint32_t ans = an >> 15;
    uint32_t anmag = (ans == 0u) ? (an >> 2) : ((16384u - (an >> 2)) & 8191u);
    uint32_t anexp = bit_length(anmag);
    uint32_t anmant = (anmag == 0u) ? 32u : ((anmag << 6) >> anexp);
    uint32_t wans = (srn >> 10) ^ ans;
    uint32_t wanexp = ((srn >> 6) & 15u) + anexp;
    uint32_t wanmant = (((srn & 63u) * anmant) + 48u) >> 4;
    uint32_t wanmag = (wanexp <= 26u) ? ((wanmant << 7) >> (26u - wanexp))
                                      : (((wanmant << 7) << (wanexp - 26u)) & 32767u);
    return (wans == 0u) ? wanmag : ((65536u - wanmag) & 65535u);
}

/* ACCUM: signal estimate SE and its zero-section part SEZ, both 15 bit two's complement. */
static void predict(const g726_vars_t *v, uint32_t *se, uint32_t *sez)
{
    uint32_t sum = 0u;
    size_t n;
    for (n = 0u; n < PREDICTOR_ZEROS; n++) {
        sum = (sum + fmult(v->b[n], v->dq[n])) & 65535u;
    }
    *sez = sum >> 1;
    sum = (sum + fmult(v->a[1], v->sr[1])) & 65535u;
    sum = (sum + fmult(v->a[0], v->sr[0])) & 65535u;
    *se = sum >> 1;
}

/* LIMA and MIX: the quantizer scale factor Y. */
static uint32_t scale_factor(const g726_vars_t *v)
{
    uint32_t al = (v->ap >= 256u) ? 64u : ((uint32_t)v->ap >> 2);
    uint32_t dif = ((uint32_t)v->yu + 16384u - (v->yl >> 6)) & 16383u;
    uint32_t difs = dif >> 13;
    uint32_t difm = (difs == 0u) ? dif : ((16384u - dif) & 8191u);
    uint32_t prodm = (difm * al) >> 6;
    uint32_t prod = (difs == 0u) ? prodm : ((16384u - prodm) & 16383u);
    return ((v->yl >> 6) + prod) & 8191u;
}

/* SUBTA, LOG and SUBTB: difference of a 14-bit sample and SE, as normalised logarithm. */
static void log_difference(uint32_t sl, uint32_t se, uint32_t y, uint32_t *dln, uint32_t *ds)
{
    uint32_t sli = ((sl >> 13) == 0u) ? sl : (49152u + sl);
    uint32_t sei = ((se >> 14) == 0u) ? se : (32768u + se);
    uint32_t d = (sli + 65536u - sei) & 65535u;
    uint32_t dqm;
    uint32_t exp;
    uint32_t dl;

    *ds = d >> 15;
    dqm = (*ds == 0u) ? d : ((65536u - d) & 32767u);
    exp = (dqm == 0u) ? 0u : (bit_length(dqm) - 1u);
    dl = (exp << 7) + (((dqm << 7) >> exp) & 127u);
    *dln = (dl + 4096u - (y >> 2)) & 4095u;
}

/* Table 8 intervals: magnitude level 1..7, or 0 for the interval 2048..3971. */
static uint32_t quantizer_level(uint32_t dln)
{
    static const uint16_t upper[7] = {80u, 178u, 246u, 300u, 349u, 400u, 2048u};
    uint32_t n;
    for (n = 0u; n < 7u; n++) {
        if (dln < upper[n]) {
            return n + 1u;
        }
    }
    return (dln < 3972u) ? 0u : 1u;
}

/* QUAN: the 4-bit code. */
static uint32_t quantize(uint32_t dln, uint32_t ds)
{
    uint32_t level = quantizer_level(dln);
    if (level == 0u) {
        return 15u;
    }
    return (ds == 0u) ? level : (15u - level);
}

/* Index of tables 12, FUNCTW and FUNCTF: the magnitude of a 4-bit code. */
static uint32_t code_magnitude(uint32_t code)
{
    return ((code & 8u) == 0u) ? (code & 7u) : ((15u - code) & 7u);
}

/* RECONST, ADDA and ANTILOG. */
static g726_dq_t inverse_quantize(uint32_t code, uint32_t y)
{
    static const uint16_t dqln[8] = {2048u, 4u, 135u, 213u, 273u, 323u, 373u, 425u};
    uint32_t dql = ((uint32_t)dqln[code_magnitude(code)] + (y >> 2)) & 4095u;
    uint32_t dex = (dql >> 7) & 15u;
    uint32_t dqt = 128u + (dql & 127u);
    g726_dq_t dq;

    dq.sign = code >> 3;
    /* Y is at most 5120, so a non-negative DQL has an exponent of at most 13. */
    dq.mag = ((dql >> 11) != 0u) ? 0u : ((dqt << 7) >> (14u - dex));
    return dq;
}

/* TRANS: a large step while a tone is detected. */
static uint32_t transition(const g726_vars_t *v, uint32_t dqmag)
{
    uint32_t ylint = v->yl >> 15;
    uint32_t ylfrac = (v->yl >> 10) & 31u;
    uint32_t thr = (ylint > 9u) ? (31u << 10) : ((32u + ylfrac) << ylint);
    uint32_t dqthr = (thr + (thr >> 1)) >> 1;
    return (uint32_t)(dqmag > dqthr && v->td != 0u);
}

/* FUNCTW, FILTD, LIMB and FILTE: update of both scale factors. */
static void adapt_scale(g726_vars_t *v, uint32_t code, uint32_t y)
{
    static const uint16_t wi[8] = {4084u, 18u, 41u, 64u, 112u, 198u, 355u, 1122u};
    uint32_t dif = (((uint32_t)wi[code_magnitude(code)] << 5) + 131072u - y) & 131071u;
    uint32_t difsx = ((dif >> 16) == 0u) ? (dif >> 5) : ((dif >> 5) + 4096u);
    uint32_t yut = (y + difsx) & 8191u;
    uint32_t geul = ((yut + 11264u) & 16383u) >> 13;
    uint32_t gell = ((yut + 15840u) & 16383u) >> 13;
    uint32_t yup = (gell != 0u) ? 544u : ((geul == 0u) ? 5120u : yut);

    dif = (yup + ((1048576u - v->yl) >> 6)) & 16383u;
    difsx = ((dif >> 13) == 0u) ? dif : (dif + 507904u);
    v->yl = (v->yl + difsx) & 524287u;
    v->yu = (uint16_t)yup;
}

/* FUNCTF, FILTA, FILTB, SUBTC, FILTC and TRIGA: adaptation speed control. */
static void adapt_speed(g726_vars_t *v, uint32_t code, uint32_t y, uint32_t tdp, uint32_t tr)
{
    static const uint8_t f_of_i[8] = {0u, 0u, 0u, 1u, 1u, 1u, 3u, 7u};
    uint32_t fi = f_of_i[code_magnitude(code)];
    uint32_t dif;
    uint32_t difsx;
    uint32_t difm;
    uint32_t ax;

    dif = ((fi << 9) + 8192u - v->dms) & 8191u;
    difsx = ((dif >> 12) == 0u) ? (dif >> 5) : ((dif >> 5) + 3840u);
    v->dms = (uint16_t)((difsx + v->dms) & 4095u);

    dif = ((fi << 11) + 32768u - v->dml) & 32767u;
    difsx = ((dif >> 14) == 0u) ? (dif >> 7) : ((dif >> 7) + 16128u);
    v->dml = (uint16_t)((difsx + v->dml) & 16383u);

    dif = (((uint32_t)v->dms << 2) + 32768u - v->dml) & 32767u;
    difm = ((dif >> 14) == 0u) ? dif : ((32768u - dif) & 16383u);
    ax = (y >= 1536u && difm < ((uint32_t)v->dml >> 3) && tdp == 0u) ? 0u : 1u;

    dif = ((ax << 9) + 2048u - v->ap) & 2047u;
    difsx = ((dif >> 10) == 0u) ? (dif >> 4) : ((dif >> 4) + 896u);
    v->ap = (uint16_t)((tr != 0u) ? 256u : ((difsx + v->ap) & 1023u));
}

/* UPA2 and LIMC: the new a2 from the old a1 and a2. */
static uint32_t update_a2(const g726_vars_t *v, uint32_t pk0, uint32_t sigpk)
{
    uint32_t a1 = v->a[0];
    uint32_t a2 = v->a[1];
    uint32_t uga2a = ((pk0 ^ v->pk[1]) == 0u) ? 16384u : 114688u;
    uint32_t fa1;
    uint32_t fa;
    uint32_t uga2b;
    uint32_t uga2;
    uint32_t ula2;
    uint32_t a2t;

    if ((a1 >> 15) == 0u) {
        fa1 = (a1 <= 8191u) ? (a1 << 2) : (8191u << 2);
    } else {
        fa1 = (a1 >= 57345u) ? ((a1 << 2) & 131071u) : (24577u << 2);
    }
    fa = ((pk0 ^ v->pk[0]) != 0u) ? fa1 : ((131072u - fa1) & 131071u);
    uga2b = (uga2a + fa) & 131071u;
    uga2 = ((uga2b >> 16) == 0u) ? (uga2b >> 7) : ((uga2b >> 7) + 64512u);
    if (sigpk != 0u) {
        uga2 = 0u;
    }
    ula2 = ((a2 >> 15) == 0u) ? ((65536u - (a2 >> 7)) & 65535u)
                              : ((65536u - ((a2 >> 7) + 65024u)) & 65535u);
    a2t = (a2 + uga2 + ula2) & 65535u;

    if (a2t >= 32768u && a2t <= 53248u) {
        return 53248u; /* -0.75 */
    }
    if (a2t >= 12288u && a2t <= 32767u) {
        return 12288u; /* +0.75 */
    }
    return a2t;
}

/* UPA1 and LIMD: the new a1, limited by the new a2. */
static uint32_t update_a1(const g726_vars_t *v, uint32_t pk0, uint32_t sigpk, uint32_t a2p)
{
    uint32_t a1 = v->a[0];
    uint32_t uga1 = ((pk0 ^ v->pk[0]) == 0u) ? 192u : 65344u;
    uint32_t ula1 = ((a1 >> 15) == 0u) ? ((65536u - (a1 >> 8)) & 65535u)
                                       : ((65536u - ((a1 >> 8) + 65280u)) & 65535u);
    uint32_t a1ul = (15360u + 65536u - a2p) & 65535u;
    uint32_t a1ll = (a2p + 65536u - 15360u) & 65535u;
    uint32_t a1t;

    if (sigpk != 0u) {
        uga1 = 0u;
    }
    a1t = (a1 + uga1 + ula1) & 65535u;
    if (a1t >= 32768u && a1t <= a1ll) {
        return a1ll;
    }
    if (a1t <= 32767u && a1t >= a1ul) {
        return a1ul;
    }
    return a1t;
}

/* XOR and UPB for b1..b6, then the delay line of the quantized difference (FLOATA). */
static void update_zeros(g726_vars_t *v, g726_dq_t dq, uint32_t tr)
{
    size_t n;
    for (n = 0u; n < PREDICTOR_ZEROS; n++) {
        uint32_t b = v->b[n];
        uint32_t un = dq.sign ^ ((uint32_t)v->dq[n] >> 10);
        uint32_t ugb = (dq.mag == 0u) ? 0u : ((un == 0u) ? 128u : 65408u);
        uint32_t ulb = ((b >> 15) == 0u) ? ((65536u - (b >> 8)) & 65535u)
                                         : ((65536u - ((b >> 8) + 65280u)) & 65535u);
        v->b[n] = (uint16_t)((tr != 0u) ? 0u : ((b + ugb + ulb) & 65535u));
    }
    for (n = PREDICTOR_ZEROS - 1u; n > 0u; n--) {
        v->dq[n] = v->dq[n - 1u];
    }
    v->dq[0] = to_float11(dq.sign, dq.mag);
}

/* Everything encoder and decoder share after the code is known. Returns SR (16 bit). */
static uint32_t adapt(g726_vars_t *v, uint32_t code, uint32_t y, uint32_t se, uint32_t sez)
{
    g726_dq_t dq = inverse_quantize(code, y);
    uint32_t tr = transition(v, dq.mag);
    uint32_t dqi = (dq.sign == 0u) ? dq.mag : ((65536u - dq.mag) & 65535u);
    uint32_t sezi = ((sez >> 14) == 0u) ? sez : (32768u + sez);
    uint32_t sei = ((se >> 14) == 0u) ? se : (32768u + se);
    uint32_t dqsez = (dqi + sezi) & 65535u;                 /* ADDC */
    uint32_t pk0 = dqsez >> 15;
    uint32_t sigpk = (uint32_t)(dqsez == 0u);
    uint32_t sr = (dqi + sei) & 65535u;                     /* ADDB */
    uint32_t a2p = update_a2(v, pk0, sigpk);
    uint32_t a1p = update_a1(v, pk0, sigpk, a2p);
    uint32_t tdp = (uint32_t)(a2p >= 32768u && a2p < 53760u); /* TONE: a2 < -0.71875 */

    adapt_scale(v, code, y);
    adapt_speed(v, code, y, tdp, tr);
    update_zeros(v, dq, tr);

    v->a[0] = (uint16_t)((tr != 0u) ? 0u : a1p);            /* TRIGB */
    v->a[1] = (uint16_t)((tr != 0u) ? 0u : a2p);
    v->td = (uint8_t)((tr != 0u) ? 0u : tdp);
    v->pk[1] = v->pk[0];
    v->pk[0] = (uint8_t)pk0;
    v->sr[1] = v->sr[0];
    v->sr[0] = to_float11(sr >> 15, ((sr >> 15) == 0u) ? sr : ((65536u - sr) & 32767u));
    return sr;
}

/* One sample of the encoder; sl is 14 bit two's complement. */
static uint32_t encode_sample(g726_vars_t *v, uint32_t sl)
{
    uint32_t se;
    uint32_t sez;
    uint32_t y;
    uint32_t dln;
    uint32_t ds;
    uint32_t code;

    predict(v, &se, &sez);
    y = scale_factor(v);
    log_difference(sl, se, y, &dln, &ds);
    code = quantize(dln, ds);
    (void)adapt(v, code, y, se, sez); /* the encoder has no use for SR */
    return code;
}

/* G.711 compression of a 14-bit magnitude (COMPRESS). */
static uint32_t ulaw_from_magnitude(uint32_t magnitude, uint32_t negative)
{
    uint32_t mag = magnitude + ULAW_BIAS;
    uint32_t seg;
    uint32_t code;

    if (mag > ULAW_MAG_MAX) {
        mag = ULAW_MAG_MAX;
    }
    seg = bit_length(mag >> 6);
    code = ((7u - seg) << 4) | (15u - ((mag >> (seg + 1u)) & 15u));
    return (negative != 0u) ? code : (code | 0x80u);
}

/* G.711 expansion to a 14-bit magnitude. */
static uint32_t ulaw_magnitude(uint32_t ulaw)
{
    uint32_t v = ~ulaw & 0xFFu;
    return ((((v & 15u) << 1) + ULAW_BIAS) << ((v >> 4) & 7u)) - ULAW_BIAS;
}

/* EXPAND: mu-law octet to 14 bit two's complement. */
static uint32_t ulaw_expand14(uint32_t ulaw)
{
    uint32_t mag = ulaw_magnitude(ulaw);
    return ((ulaw & 0x80u) != 0u) ? mag : ((16384u - mag) & 16383u);
}

/* SYNC: move the output PCM word one level if re-encoding it would not give the received code. */
static uint32_t sync_adjust(uint32_t code, uint32_t sp, uint32_t se, uint32_t y)
{
    uint32_t dlnx;
    uint32_t dsx;
    uint32_t level;
    uint32_t id;
    uint32_t im = ((code & 8u) != 0u) ? (code & 7u) : (code + 8u);

    log_difference(ulaw_expand14(sp), se, y, &dlnx, &dsx);
    level = quantizer_level(dlnx);
    id = (level == 0u) ? 7u : ((dsx != 0u) ? (7u - level) : (8u + level)); /* table 17 */

    if (id < im) { /* next more positive level */
        if ((sp & 0x80u) != 0u) {
            return (sp == 0x80u) ? sp : (sp - 1u);
        }
        return (sp == 0x7Fu) ? 0xFEu : (sp + 1u);
    }
    if (id > im) { /* next more negative level */
        if ((sp & 0x80u) != 0u) {
            return (sp == 0xFFu) ? 0x7Eu : (sp + 1u);
        }
        return (sp == 0x00u) ? sp : (sp - 1u);
    }
    return sp;
}

static uint8_t decode_sample_ulaw(g726_vars_t *v, uint32_t code)
{
    uint32_t se;
    uint32_t sez;
    uint32_t y;
    uint32_t sr;
    uint32_t sp;

    predict(v, &se, &sez);
    y = scale_factor(v);
    sr = adapt(v, code, y, se, sez);
    sp = ulaw_from_magnitude(((sr >> 15) == 0u) ? sr : ((65536u - sr) & 32767u), sr >> 15);
    return (uint8_t)sync_adjust(code, sp, se, y);
}

/* Annex A: no synchronous coding adjustment; LIMO limits SR to 14 bits. */
static int16_t decode_sample_linear(g726_vars_t *v, uint32_t code)
{
    uint32_t se;
    uint32_t sez;
    int32_t so;

    predict(v, &se, &sez);
    so = (int32_t)adapt(v, code, scale_factor(v), se, sez);
    if (so >= 32768) {
        so -= 65536;
    }
    if (so > 8191) {
        so = 8191;
    } else if (so < -8192) {
        so = -8192;
    }
    return (int16_t)(so * 4);
}

g726_status_t g726_init(g726_state_t *state)
{
    g726_vars_t v;
    size_t n;

    if (state == NULL) {
        return G726_E_ARG;
    }
    memset(&v, 0, sizeof v);
    v.yl = 34816u;
    v.yu = 544u;
    for (n = 0u; n < PREDICTOR_ZEROS; n++) {
        v.dq[n] = 32u; /* floating point zero */
    }
    v.sr[0] = 32u;
    v.sr[1] = 32u;
    memset(state, 0, sizeof *state);
    memcpy(state, &v, sizeof v);
    return G726_OK;
}

g726_status_t g726_encode_ulaw(g726_state_t *state, const uint8_t *ulaw, size_t samples,
                               uint8_t *code, size_t code_capacity)
{
    g726_vars_t v;
    size_t n;

    if (state == NULL || ulaw == NULL || code == NULL || (samples % 2u) != 0u) {
        return G726_E_ARG;
    }
    if (samples / 2u > code_capacity) {
        return G726_E_SPACE;
    }
    memcpy(&v, state, sizeof v);
    for (n = 0u; n < samples / 2u; n++) {
        uint32_t first = encode_sample(&v, ulaw_expand14(ulaw[2u * n]));
        uint32_t second = encode_sample(&v, ulaw_expand14(ulaw[2u * n + 1u]));
        code[n] = (uint8_t)((first << 4) | second);
    }
    memcpy(state, &v, sizeof v);
    return G726_OK;
}

g726_status_t g726_encode_linear(g726_state_t *state, const int16_t *pcm, size_t samples,
                                 uint8_t *code, size_t code_capacity)
{
    g726_vars_t v;
    size_t n;

    if (state == NULL || pcm == NULL || code == NULL || (samples % 2u) != 0u) {
        return G726_E_ARG;
    }
    if (samples / 2u > code_capacity) {
        return G726_E_SPACE;
    }
    memcpy(&v, state, sizeof v);
    for (n = 0u; n < samples / 2u; n++) {
        /* SL is the top 14 bits of the 16-bit word. */
        uint32_t first = encode_sample(&v, (uint32_t)(uint16_t)pcm[2u * n] >> 2);
        uint32_t second = encode_sample(&v, (uint32_t)(uint16_t)pcm[2u * n + 1u] >> 2);
        code[n] = (uint8_t)((first << 4) | second);
    }
    memcpy(state, &v, sizeof v);
    return G726_OK;
}

g726_status_t g726_decode_ulaw(g726_state_t *state, const uint8_t *code, size_t code_octets,
                               uint8_t *ulaw, size_t ulaw_capacity)
{
    g726_vars_t v;
    size_t n;

    if (state == NULL || code == NULL || ulaw == NULL) {
        return G726_E_ARG;
    }
    if (code_octets > ulaw_capacity / 2u) {
        return G726_E_SPACE;
    }
    memcpy(&v, state, sizeof v);
    for (n = 0u; n < code_octets; n++) {
        ulaw[2u * n] = decode_sample_ulaw(&v, (uint32_t)code[n] >> 4);
        ulaw[2u * n + 1u] = decode_sample_ulaw(&v, (uint32_t)code[n] & 15u);
    }
    memcpy(state, &v, sizeof v);
    return G726_OK;
}

g726_status_t g726_decode_linear(g726_state_t *state, const uint8_t *code, size_t code_octets,
                                 int16_t *pcm, size_t pcm_capacity)
{
    g726_vars_t v;
    size_t n;

    if (state == NULL || code == NULL || pcm == NULL) {
        return G726_E_ARG;
    }
    if (code_octets > pcm_capacity / 2u) {
        return G726_E_SPACE;
    }
    memcpy(&v, state, sizeof v);
    for (n = 0u; n < code_octets; n++) {
        pcm[2u * n] = decode_sample_linear(&v, (uint32_t)code[n] >> 4);
        pcm[2u * n + 1u] = decode_sample_linear(&v, (uint32_t)code[n] & 15u);
    }
    memcpy(state, &v, sizeof v);
    return G726_OK;
}

uint8_t g711_linear_to_ulaw(int16_t pcm)
{
    uint32_t negative = (uint32_t)(pcm < 0);
    uint32_t magnitude = (uint32_t)((negative != 0u) ? (-(int32_t)pcm - 1) : (int32_t)pcm);
    return (uint8_t)ulaw_from_magnitude(magnitude >> 2, negative);
}

int16_t g711_ulaw_to_linear(uint8_t ulaw)
{
    int32_t value = (int32_t)(ulaw_magnitude(ulaw) * 4u);
    return (int16_t)(((ulaw & 0x80u) != 0u) ? value : -value);
}
