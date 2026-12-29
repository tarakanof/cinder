/* Secrets are never logged; readers get copies. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cfg.h"
#include "esp_err.h"
#include "knob_settings.h"

void config_store_init(void);

/* Any task; ~420 bytes: use a static buffer on small stacks. */
void config_store_get(cfg_t *out);

bool config_store_provisioned(void);
bool config_store_has_device(void);
bool config_store_has_ember_url(void);
uint32_t config_store_token_gen(void);
esp_err_t config_store_set_token(const char *token);
void config_store_ember_url(char *out, size_t cap);
void config_store_ssid(char *out, size_t cap);
/* Empty unless paired (device id and token). */
void config_store_token(char *out, size_t cap);

void config_store_hw_id(char out[13]);
void config_store_short_id(char out[7]);

/* Every settings write: edit runs under the save lock on a copy of the current settings; ESP_OK saves the copy, anything else saves nothing. ESP_ERR_INVALID_STATE once config_store_erase succeeded: so does every other NVS writer below. */
typedef esp_err_t (*config_store_edit_t)(cfg_t *c, void *ctx);
esp_err_t config_store_update(config_store_edit_t edit, void *ctx);
/* LAN pairing: stores dev_id, token and (if valid) name, keeping the rest. ESP_ERR_INVALID_STATE, nothing written, when the token generation or the Ember URL changed since token_gen was read (a USB set_ember or reset won). */
esp_err_t config_store_pair(uint32_t token_gen, const char *url, const char *dev_id, const char *token, const char *name);

void config_store_settings(knob_settings_t *out);
uint32_t config_store_settings_gen(void);
uint32_t config_store_settings_version(void);
int config_store_poll_ms(void);
esp_err_t config_store_apply_settings(const char *json, uint32_t ver);

/* Setter writes NVS only on change and not after an erase: call from a task, not the event loop. */
int config_store_wifi_channel(void);
void config_store_set_wifi_channel(int channel);

/* The bot page's face, a bot_style_t; 0 (Classic) when none is stored. Reads NVS. */
int config_store_bot_style(void);
/* Any task: the face config_store_flush_bot_style stores next. Only the last one counts. */
void config_store_want_bot_style(int style);
/* Writes a wanted face, if any; one task only, with an internal stack, as every NVS writer here. Call it often: a failed write is
   tried again after 10 s, then at doubling waits, six times in all, unless a newer face is wanted or the store was erased. */
void config_store_flush_bot_style(void);

esp_err_t config_store_clear_settings(void);

/* Wi-Fi driver state and the reboot are the caller's. Under the save lock; afterwards the published settings are empty and every update is refused until the reboot. */
esp_err_t config_store_erase(void);
