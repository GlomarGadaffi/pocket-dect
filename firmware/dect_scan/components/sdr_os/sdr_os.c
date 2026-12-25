/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sdr_os.h on ESP-IDF 6.1.1. */
#include <stdlib.h>

#include "sdr_cycles.h"
#include "sdr_os.h"

#include "esp_freertos_hooks.h"

/* sdkconfig.defaults can be overridden: check the settings the radio timing depends on. */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240
#error "sdr_os: the radio timing assumes a 240 MHz CPU"
#endif
#if CONFIG_FREERTOS_HZ != 1000
#error "sdr_os: a 1 kHz tick is assumed"
#endif
#if !CONFIG_ESP_PHY_ENABLE_CERT_TEST || !CONFIG_ESP_PHY_DISABLE_PLL_TRACK
#error "sdr_os: CONFIG_ESP_PHY_ENABLE_CERT_TEST and CONFIG_ESP_PHY_DISABLE_PLL_TRACK are required"
#endif

/* One per core; each core touches only its own, with interrupts masked. */
static uint64_t s_cycles[portNUM_PROCESSORS];
static portMUX_TYPE s_create_lock = portMUX_INITIALIZER_UNLOCKED;

IRAM_ATTR uint64_t sdr_cycles64(void)
{
    const sdr_irq_state_t before = sdr_irq_mask();
    const int core = esp_cpu_get_core_id();
    const uint64_t total = sdr_cycles_extend(s_cycles[core], sdr_cycles32());

    s_cycles[core] = total;
    sdr_irq_restore(before);
    return total;
}

/* Each core's tick reads its counter far more often than it wraps. */
static IRAM_ATTR void count_on_tick(void)
{
    (void)sdr_cycles64();
}

esp_err_t sdr_os_init(void)
{
    esp_err_t result = ESP_OK;

    for (UBaseType_t core = 0; core < portNUM_PROCESSORS && result == ESP_OK; core++) {
        result = esp_register_freertos_tick_hook_for_cpu(count_on_tick, core);
    }
    return result;
}

void sdr_mutex_lock(sdr_mutex_t *mutex)
{
    portENTER_CRITICAL(&s_create_lock);
    if (mutex->semaphore == NULL) {
        /* static creation allocates nothing and cannot block */
        mutex->semaphore = xSemaphoreCreateRecursiveMutexStatic(&mutex->memory);
    }
    portEXIT_CRITICAL(&s_create_lock);
    /* The calls stay outside configASSERT: a build with assertions off drops its argument. A lock that cannot be
     * taken must not be run past. */
    if (mutex->semaphore == NULL || xSemaphoreTakeRecursive(mutex->semaphore, portMAX_DELAY) != pdTRUE) {
        abort();
    }
}

void sdr_mutex_unlock(sdr_mutex_t *mutex)
{
    if (xSemaphoreGiveRecursive(mutex->semaphore) != pdTRUE) {
        abort();
    }
}
