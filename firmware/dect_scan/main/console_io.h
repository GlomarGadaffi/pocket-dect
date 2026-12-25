/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The console on the S3's USB-Serial-JTAG port, written to the FIFO directly. */
#ifndef CONSOLE_IO_H
#define CONSOLE_IO_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* False if the lock could not be created. Call once before anything else here. */
bool dect_console_init(void);
/* Write len bytes ('\n' goes out as CR LF). False if some were dropped because no host is reading. */
bool dect_console_write(const char *text, size_t len);
/* Lines up to CONSOLE_LINE_MAX - 1 characters; longer ones are cut. */
#define CONSOLE_LINE_MAX 256u
void dect_console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* For esp_log_set_vprintf(). */
int dect_console_vprintf(const char *fmt, va_list ap);
/* One received byte, or -1. */
int dect_console_getc(void);
uint32_t dect_console_dropped(void);

#endif /* CONSOLE_IO_H */
