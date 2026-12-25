/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdbool.h>
#include <stddef.h>

#include "nvs.h"
#include "nvs_flash.h"

#include "crystal.h"

static const char NAMESPACE_NAME[] = "board";
static const char KEY_NAME[] = "xtal_ppb";

/* Opened once at start and kept: nvs_open() allocates. */
static nvs_handle_t s_handle;
static bool s_open;

esp_err_t crystal_init(void)
{
    esp_err_t err = nvs_flash_init();

    if (err != ESP_OK) {
        return err;
    }
    err = nvs_open(NAMESPACE_NAME, NVS_READWRITE, &s_handle);
    s_open = err == ESP_OK;
    return err;
}

esp_err_t crystal_load(int32_t *ppb)
{
    int32_t value = 0;
    esp_err_t err;

    if (ppb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_open) {
        return ESP_ERR_INVALID_STATE;
    }
    err = nvs_get_i32(s_handle, KEY_NAME, &value);
    if (err != ESP_OK) {
        return err;
    }
    if (value > CRYSTAL_MAX_PPB || value < -CRYSTAL_MAX_PPB) {
        return ESP_ERR_INVALID_SIZE;
    }
    *ppb = value;
    return ESP_OK;
}

esp_err_t crystal_store(int32_t ppb)
{
    esp_err_t err;

    if (ppb > CRYSTAL_MAX_PPB || ppb < -CRYSTAL_MAX_PPB) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_open) {
        return ESP_ERR_INVALID_STATE;
    }
    err = nvs_set_i32(s_handle, KEY_NAME, ppb);
    return err == ESP_OK ? nvs_commit(s_handle) : err;
}

esp_err_t crystal_clear(void)
{
    esp_err_t err;

    if (!s_open) {
        return ESP_ERR_INVALID_STATE;
    }
    err = nvs_erase_key(s_handle, KEY_NAME);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    return err == ESP_OK ? nvs_commit(s_handle) : err;
}
