/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "dect_cmd.h"

#define LINE_CHARS_MAX 128u
#define WORDS_MAX 4u
#define WORD_CHARS 16u
#define DIGITS_MAX 9u /* fits int32_t */

typedef struct {
    char word[WORDS_MAX][WORD_CHARS];
    uint32_t count;
} words_t;

/* Split at blanks. False if the line, a word or the number of words is beyond its limit; count then says how many
 * whole words were read before that. */
static bool split(const char *line, words_t *w)
{
    uint32_t len = 0;
    bool ok = true;

    memset(w, 0, sizeof(*w));
    for (uint32_t i = 0; i <= LINE_CHARS_MAX; i++) {
        const char ch = line[i];

        if (ch == '\0' || ch == ' ' || ch == '\t') {
            if (len != 0u) {
                w->count++;
                len = 0;
            }
            if (ch == '\0') {
                return ok;
            }
        } else if (w->count >= WORDS_MAX || len >= WORD_CHARS - 1u) {
            return false;
        } else {
            w->word[w->count][len] = ch;
            len++;
        }
    }
    return false; /* no end within the limit */
}

/* A whole decimal number within [low, high]. */
static bool number(const char *text, int32_t low, int32_t high, int32_t *out)
{
    const bool negative = text[0] == '-';
    const char *p = negative ? text + 1 : text;
    int32_t value = 0;
    uint32_t n = 0;

    while (n < DIGITS_MAX && p[n] >= '0' && p[n] <= '9') {
        value = value * 10 + (p[n] - '0');
        n++;
    }
    if (n == 0u || p[n] != '\0') {
        return false;
    }
    value = negative ? -value : value;
    if (value < low || value > high) {
        return false;
    }
    *out = value;
    return true;
}

/* A command with one optional number; a negative `fallback` means the number is required. */
static void with_number(const words_t *w, dect_cmd_id_t id, int32_t low, int32_t high, int32_t fallback,
                        dect_cmd_t *out)
{
    if (w->count == 1u && fallback >= 0) {
        out->id = id;
        out->value = fallback;
    } else if (w->count == 2u && number(w->word[1], low, high, &out->value)) {
        out->id = id;
    } else {
        out->id = DECT_CMD_BAD_ARG;
    }
}

static void xtal(const words_t *w, dect_cmd_t *out)
{
    out->id = DECT_CMD_BAD_ARG;
    if (w->count == 1u) {
        out->id = DECT_CMD_XTAL_SHOW;
    } else if (w->count == 2u && strcmp(w->word[1], "clear") == 0) {
        out->id = DECT_CMD_XTAL_CLEAR;
    } else if (w->count == 3u && strcmp(w->word[1], "set") == 0 &&
               number(w->word[2], -DECT_CMD_XTAL_MAX_PPB, DECT_CMD_XTAL_MAX_PPB, &out->value)) {
        out->id = DECT_CMD_XTAL_SET;
    }
}

dect_status_t dect_cmd_parse(const char *line, dect_cmd_t *out)
{
    static const struct {
        const char *name;
        dect_cmd_id_t id;
    } plain[] = {
        {"help", DECT_CMD_HELP},
        {"selftest", DECT_CMD_SELFTEST},
        {"export", DECT_CMD_EXPORT},
        {"stats", DECT_CMD_STATS},
    };
    words_t w;
    const char *name;

    if (line == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    out->value = 0;
    if (!split(line, &w)) {
        if (w.count == 0u) { /* not even the first word fits */
            out->id = DECT_CMD_UNKNOWN;
            return DECT_OK;
        }
        w.count = WORDS_MAX; /* more than any command takes: a known name is then a bad argument */
    }
    if (w.count == 0u) {
        out->id = DECT_CMD_NONE;
        return DECT_OK;
    }
    name = w.word[0];
    out->id = DECT_CMD_UNKNOWN;
    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        if (strcmp(name, plain[i].name) == 0) {
            out->id = w.count == 1u ? plain[i].id : DECT_CMD_BAD_ARG;
            return DECT_OK;
        }
    }
    if (strcmp(name, "scan") == 0) {
        with_number(&w, DECT_CMD_SCAN, 1, DECT_CMD_SECONDS_MAX, DECT_CMD_SCAN_DEFAULT_S, out);
    } else if (strcmp(name, "watch") == 0) {
        with_number(&w, DECT_CMD_WATCH, 1, DECT_CMD_SECONDS_MAX, DECT_CMD_WATCH_DEFAULT_S, out);
    } else if (strcmp(name, "envelope") == 0) {
        with_number(&w, DECT_CMD_ENVELOPE, 1, DECT_CMD_ENVELOPE_SPANS_MAX, DECT_CMD_ENVELOPE_DEFAULT_SPANS, out);
    } else if (strcmp(name, "gain") == 0) {
        with_number(&w, DECT_CMD_GAIN, DECT_CMD_GAIN_AUTO, DECT_CMD_GAIN_MAX, -1, out);
    } else if (strcmp(name, "lpf") == 0) {
        with_number(&w, DECT_CMD_LPF, DECT_CMD_LPF_AUTO, DECT_CMD_LPF_MAX, -1, out);
    } else if (strcmp(name, "xtal") == 0) {
        xtal(&w, out);
    }
    if (out->id == DECT_CMD_BAD_ARG) {
        out->value = 0;
    }
    return DECT_OK;
}
