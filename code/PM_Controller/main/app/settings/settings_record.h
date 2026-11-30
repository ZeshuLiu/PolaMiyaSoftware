#ifndef PM_SETTINGS_RECORD_H
#define PM_SETTINGS_RECORD_H

#include <stddef.h>
#include "settings.h"

#define SETTINGS_RECORD_BYTES 256U
#define SETTINGS_HEADER_BYTES 16U
#define SETTINGS_COMMIT_OFFSET 224U
#define SETTINGS_COMMIT_BYTES 4U
#define SETTINGS_RECORD_VERSION 1U

void settings_values_default(settings_values_t *values);
void settings_calibration_from_values(const settings_values_t *values, focus_calibration_t *cal);
void settings_calibration_to_values(settings_values_t *values, const focus_calibration_t *cal);
esp_err_t settings_values_set(settings_values_t *values, settings_key_t key, uint64_t value);
esp_err_t settings_values_increment(settings_values_t *values, settings_key_t key, uint64_t amount);
/* Encode values already validated by the parameter service. */
void settings_record_encode(const settings_values_t *values, uint32_t sequence,
                                 uint8_t record[SETTINGS_RECORD_BYTES]);
/* Sequence is usable on ESP_OK or ESP_ERR_NOT_SUPPORTED. */
esp_err_t settings_record_decode(const uint8_t record[SETTINGS_RECORD_BYTES],
                                 settings_values_t *values, uint32_t *sequence, bool *calibration_needs_save);
size_t settings_record_body_size(const uint8_t record[SETTINGS_RECORD_BYTES]);

#endif
