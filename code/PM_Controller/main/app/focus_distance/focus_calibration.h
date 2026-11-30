#ifndef PM_FOCUS_CALIBRATION_H
#define PM_FOCUS_CALIBRATION_H
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

/* Rev3 for device 90DA724F2FBC. Distance d is in metres.
 * RAW 866.4 is the rounded zero crossing of the fitted cubic coefficient.
 * Fit A and C2 to the eight finite measurements with C3 fixed to zero. */
#define FOCUS_CALIBRATION_OFFSET_RAW 866.4
#define FOCUS_CALIBRATION_A_RAW_M 16448.430657742356
#define FOCUS_CALIBRATION_C2_RAW_M2 1665.8575586885677
#define FOCUS_CALIBRATION_C3_RAW_M3 0.0
#define FOCUS_CALIBRATION_MIN_DISTANCE_MM 1000U
/* FocusUnit move acceptance is ±50 RAW; this is a display classification,
 * not a change to the calibrated infinity target or a measured distance. */
#define FOCUS_CALIBRATION_INFINITY_TOLERANCE_RAW 50


typedef enum {
    FOCUS_MODEL_RECIPROCAL = 0,
    FOCUS_MODEL_CUBIC = 1,
} focus_model_t;

typedef struct {
    focus_model_t model;
    double offset_raw, a_raw_m;
    double b_m; /* Shift for the reciprocal model only. */
    double c2_raw_m2, c3_raw_m3;
    uint32_t min_distance_mm, infinity_tolerance_raw;
} focus_calibration_t;

focus_calibration_t focus_calibration_defaults(void);
bool focus_calibration_valid(const focus_calibration_t *cal);
/* All readers receive a single settings snapshot; save commits the entire group. */
esp_err_t focus_calibration_get(focus_calibration_t *cal);
esp_err_t focus_calibration_save(const focus_calibration_t *cal);

#endif
