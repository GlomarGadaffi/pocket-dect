/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Direct FIFO writes rather than IDF's stdio: captures mask interrupts for about 3 ms, which upstream reports makes
 * stdio drop lines (third_party/NoModem/components/common/sdr_os/include/sdr_os.h, console section).
 */
#include <stdio.h>

#include "sdkconfig.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/usb_serial_jtag_ll.h"

#include "console_io.h"

#if !CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#error "dect_scan's console is the USB-Serial-JTAG port"
#endif

#define HOST_GONE_US 200000 /* a FIFO full for this long: nobody is reading */

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_storage;
static bool s_host_gone;
static uint32_t s_dropped;

bool dect_console_init(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    return s_lock != NULL;
}

static bool wait_writable(void)
{
    int64_t start;

    if (usb_serial_jtag_ll_txfifo_writable()) {
        s_host_gone = false;
        return true;
    }
    if (s_host_gone) {
        return false;
    }
    start = esp_timer_get_time();
    while (esp_timer_get_time() - start < HOST_GONE_US) {
        if (usb_serial_jtag_ll_txfifo_writable()) {
            return true;
        }
    }
    s_host_gone = true;
    return false;
}

static bool put(char ch)
{
    const uint8_t byte = (uint8_t)ch;

    if (!wait_writable() || usb_serial_jtag_ll_write_txfifo(&byte, 1) != 1) {
        s_dropped++;
        return false;
    }
    return true;
}

/* Lock held. */
static bool write_locked(const char *text, size_t len)
{
    bool ok = true;

    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n') {
            ok = put('\r') && ok;
        }
        ok = put(text[i]) && ok;
    }
    /* send what is in the FIFO; after a full packet this sends the empty one that ends the transfer */
    if (wait_writable()) {
        usb_serial_jtag_ll_txfifo_flush();
    }
    return ok;
}

bool dect_console_write(const char *text, size_t len)
{
    bool ok;

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    ok = write_locked(text, len);
    (void)xSemaphoreGive(s_lock); /* cannot fail: this task holds it */
    return ok;
}

int dect_console_vprintf(const char *fmt, va_list ap)
{
    static char line[CONSOLE_LINE_MAX]; /* guarded by s_lock */
    int n;

    if (s_lock == NULL || xPortInIsrContext() || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return -1;
    }
    n = vsnprintf(line, sizeof(line), fmt, ap);
    if (n > 0) {
        (void)write_locked(line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1u); /* counted if dropped */
    }
    (void)xSemaphoreGive(s_lock);
    return n;
}

void dect_console_printf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    (void)dect_console_vprintf(fmt, ap); /* drops are counted and shown by `stats` */
    va_end(ap);
}

int dect_console_getc(void)
{
    uint8_t byte;

    return usb_serial_jtag_ll_read_rxfifo(&byte, 1) == 1 ? (int)byte : -1;
}

uint32_t dect_console_dropped(void)
{
    return s_dropped;
}
