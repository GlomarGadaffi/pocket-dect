/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Console command lines of dect_scan. Portable C11, host tested. */
#ifndef DECT_CMD_H
#define DECT_CMD_H

#include <stdint.h>

#include "dect_common.h"

#define DECT_CMD_SCAN_DEFAULT_S 10
#define DECT_CMD_WATCH_DEFAULT_S 30
#define DECT_CMD_SECONDS_MAX 3600
#define DECT_CMD_ENVELOPE_DEFAULT_SPANS 8
#define DECT_CMD_ENVELOPE_SPANS_MAX 64
#define DECT_CMD_XTAL_MAX_PPB 50000
#define DECT_CMD_GAIN_AUTO (-1)
#define DECT_CMD_GAIN_MAX 82
#define DECT_CMD_LPF_AUTO (-1)
#define DECT_CMD_LPF_MAX 63

typedef enum {
    DECT_CMD_NONE = 0, /* an empty line */
    DECT_CMD_UNKNOWN,
    DECT_CMD_BAD_ARG,  /* a known command with a wrong or surplus argument */
    DECT_CMD_HELP,
    DECT_CMD_SELFTEST,
    DECT_CMD_SCAN,     /* value: seconds */
    DECT_CMD_WATCH,    /* value: seconds */
    DECT_CMD_ENVELOPE, /* value: spans */
    DECT_CMD_EXPORT,
    DECT_CMD_XTAL_SHOW,
    DECT_CMD_XTAL_SET, /* value: ppb */
    DECT_CMD_XTAL_CLEAR,
    DECT_CMD_GAIN,     /* value: index or DECT_CMD_GAIN_AUTO */
    DECT_CMD_LPF,      /* value: code or DECT_CMD_LPF_AUTO */
    DECT_CMD_STATS
} dect_cmd_id_t;

typedef struct {
    dect_cmd_id_t id;
    int32_t value;
} dect_cmd_t;

/* Parse one line without its newline. DECT_E_ARG: NULL. */
dect_status_t dect_cmd_parse(const char *line, dect_cmd_t *out);

#endif /* DECT_CMD_H */
