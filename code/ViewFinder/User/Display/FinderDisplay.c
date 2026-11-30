#include "FinderDisplay.h"
#include "FinderIcons.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "Communication/ControllerLink.h"
#include "Drivers/LSM6DS3TRC/lsm6ds3trc.h"
#include "Drivers/OPT4001/opt4001.h"
#include "Events/AppEvents.h"
#include "Drivers/SDM50/sdm50.h"
#include "Drivers/ST7735/st7735.h"

#define FRAME_WIDTH      93U
#define FRAME_HEIGHT     91U
#define FRAME_LEFT       ((ST7735_WIDTH - FRAME_WIDTH) / 2U)
#define FRAME_TOP        ((ST7735_HEIGHT - FRAME_HEIGHT) / 2U)
#define FRAME_RIGHT      (FRAME_LEFT + FRAME_WIDTH - 1U)
#define FRAME_BOTTOM     (FRAME_TOP + FRAME_HEIGHT - 1U)
#define CORNER_LENGTH    9U

#define MAP_CELLS        29U
#define MAP_FIRST_CELL   (FINDER_DISTANCE_MAP_CENTER - MAP_CELLS / 2U)
#define CELL_PIXELS      3U
#define MAP_PIXELS       (MAP_CELLS * CELL_PIXELS)
#define MAP_LEFT         ((ST7735_WIDTH - MAP_PIXELS) / 2U)
#define MAP_TOP          ((ST7735_HEIGHT - MAP_PIXELS) / 2U)
#define STRIP_CELL_ROWS  10U
#define STRIP_HEIGHT     (STRIP_CELL_ROWS * CELL_PIXELS)

#define COLOR_BLACK      0x0000U
#define COLOR_WHITE      0xf7beU
#define COLOR_GREEN      0x8ff4U
#define COLOR_DIM        0x9d53U
#define COLOR_TICK       0x532bU
#define COLOR_AMBER      0xfdebU
#define BACKLIGHT_START  100U

#define ACT_X            67U
#define ACT_CENTER_X     85U
#define FOCUS_X          0U
#define FOCUS_CENTER_X   43U
#define FOCUS_CELLS      11U
#define ACT_Y            10U
#define DISTANCE_CELLS   6U
#define EXPOSURE_CELLS   11U
#define EXPOSURE_TEXT_X  ((ST7735_WIDTH - EXPOSURE_CELLS * CHAR_WIDTH) / 2U)
#define EXPOSURE_TEXT_Y  117U
#define EXPOSURE_UNKNOWN "EV100 --.-"
#define EXPOSURE_STALE_MS (3U * OPT4001_CONVERSION_MS)
#define CHAR_WIDTH       6U
#define CHAR_HEIGHT      7U
#define ACT_PERIOD       25U
#define MAP_PERIOD       100U
#define LCD_TIMEOUT_MS 100U
#define STALE_POLLS      (MAP_PERIOD / ACT_PERIOD)

#define LEVEL_WIDTH      49U
#define LEVEL_LEFT       ((MAP_PIXELS - LEVEL_WIDTH) / 2U)
#define LEVEL_TOP        55U
#define LEVEL_HEIGHT     32U
#define LEVEL_ZERO_Y     16U
#define LEVEL_HALF_LINE  17
#define LEVEL_MAX_PITCH  7.0f
#define LEVEL_PITCH_SCALE 34.3775f /* 0.6 pixels per degree. */
#define LEVEL_MAX_ROLL   0.384f /* 22 degrees, keeps both ends inside the overlay. */
#define LEVEL_TOLERANCE  0.0174533f /* 1 degree. */
#define LEVEL_STALE_MS   150U

typedef struct {
    int8_t pitch_pixels;
    int8_t roll_rise;
    uint16_t color; /* Black means the IMU reading is unavailable. */
} finder_level_t;

static const uint8_t (*const mode_icons[FINDER_MODE_INFO + 1])[FINDER_ICON_ROW_BYTES] = {
    [FINDER_MODE_SETTINGS] = finder_settings_icon,
    [FINDER_MODE_EJECT] = finder_eject_icon,
    [FINDER_MODE_INFO] = finder_info_icon,
};

/* RGB565 coverage ramp from black to the main controller's active icon green. */
static const uint16_t icon_colors[16] = {
    0x0000U, 0x0881U, 0x1103U, 0x1984U, 0x2205U, 0x2a87U, 0x3308U, 0x3b89U,
    0x442bU, 0x4cacU, 0x552dU, 0x5dafU, 0x6630U, 0x6eb1U, 0x7733U, 0x7fb4U,
};

/* 5x7 glyphs in a six-pixel cell, matching the finder preview. */
static const uint8_t glyphs['m' - ' ' + 1][CHAR_HEIGHT] = {
    ['-' - ' '] = { 0,  0,  0, 14,  0,  0,  0},
    ['.' - ' '] = { 0,  0,  0,  0,  0,  6,  6},
    ['0' - ' '] = {14, 17, 19, 21, 25, 17, 14},
    ['1' - ' '] = { 4, 12,  4,  4,  4,  4, 14},
    ['2' - ' '] = {14, 17,  1,  2,  4,  8, 31},
    ['3' - ' '] = {30,  1,  1, 14,  1,  1, 30},
    ['4' - ' '] = { 2,  6, 10, 18, 31,  2,  2},
    ['5' - ' '] = {31, 16, 16, 30,  1,  1, 30},
    ['6' - ' '] = {14, 16, 16, 30, 17, 17, 14},
    ['7' - ' '] = {31,  1,  2,  4,  8,  8,  8},
    ['8' - ' '] = {14, 17, 17, 14, 17, 17, 14},
    ['9' - ' '] = {14, 17, 17, 15,  1,  1, 14},
    ['A' - ' '] = {14, 17, 17, 31, 17, 17, 17},
    ['C' - ' '] = {15, 16, 16, 16, 16, 16, 15},
    ['E' - ' '] = {31, 16, 16, 30, 16, 16, 31},
    ['F' - ' '] = {31, 16, 16, 30, 16, 16, 16},
    ['I' - ' '] = {14,  4,  4,  4,  4,  4, 14},
    ['N' - ' '] = {17, 25, 25, 21, 19, 19, 17},
    ['O' - ' '] = {14, 17, 17, 17, 17, 17, 14},
    ['R' - ' '] = {30, 17, 17, 30, 20, 18, 17},
    ['T' - ' '] = {31,  4,  4,  4,  4,  4,  4},
    ['V' - ' '] = {17, 17, 17, 17, 17, 10,  4},
    ['m' - ' '] = { 0,  0, 26, 21, 21, 21, 21},
};

volatile uint16_t finder_distance_mm[FINDER_DISTANCE_MAP_SIZE][FINDER_DISTANCE_MAP_SIZE];

/* DMA sends one strip while the main loop fills the other. */
static uint8_t draw_pixels[2][MAP_PIXELS * STRIP_HEIGHT * 2U];
static unsigned next_map_row = MAP_CELLS;
static finder_mode_t map_mode = FINDER_MODE_FOCUS;
static bool map_strip_prepared;
static bool write_active;
static bool write_completed;
static uint32_t write_start_tick;
static uint32_t last_act_tick;
static uint32_t last_map_tick;

_Static_assert(MAP_PIXELS <= FRAME_WIDTH - 2U && MAP_PIXELS <= FRAME_HEIGHT - 2U,
               "The distance map must fit inside the finder frame");
_Static_assert(MAP_PIXELS * STRIP_HEIGHT >= ST7735_WIDTH * CHAR_HEIGHT,
               "The strip buffer must fit a screen-wide text row");
_Static_assert(FINDER_ICON_SIZE <= MAP_PIXELS, "The icon must fit inside the finder frame");
_Static_assert(FOCUS_X + FOCUS_CELLS * CHAR_WIDTH <= ACT_X,
               "The distance fields must not overlap");
_Static_assert(LEVEL_TOP + LEVEL_HEIGHT <= MAP_PIXELS, "The level must fit inside the map");
_Static_assert(LEVEL_WIDTH * LEVEL_HEIGHT <= MAP_PIXELS * STRIP_HEIGHT,
               "The level update must fit in one strip buffer");
static char displayed_actual[DISTANCE_CELLS + 1U];
static uint32_t displayed_focus_mm;
static uint64_t displayed_microlux;
static uint8_t polls_without_sample;
static uint32_t level_sequence;
static bool gravity_valid;
static float gravity[3];
static finder_level_t latest_level;
/* Fixed for an entire map draw, or updated by a standalone level draw. */
static finder_level_t drawn_level;

static inline void StoreWirePixel(uint8_t *line, unsigned x, uint16_t color)
{
    line[2U * x] = (uint8_t)(color >> 8);
    line[2U * x + 1U] = (uint8_t)color;
}

static bool BeginText(uint8_t x, uint8_t y, const char *text, uint8_t cells,
                      uint8_t center_x, uint16_t color)
{
    if (x >= ST7735_WIDTH || y > ST7735_HEIGHT - CHAR_HEIGHT) {
        return false;
    }
    const uint8_t visible_cells = (uint8_t)((ST7735_WIDTH - x) / CHAR_WIDTH);
    if (cells > visible_cells) {
        cells = visible_cells;
    }
    if (cells == 0U) {
        return false;
    }

    const uint16_t width = cells * CHAR_WIDTH;
    size_t length = strlen(text);
    if (length > cells) {
        length = cells;
    }
    /* Keep the preferred center for short values, shift long ones inside their field. */
    const int text_width = (int)(length * CHAR_WIDTH);
    int start = center_x - x - (text_width - 1) / 2;
    if (start < 0) {
        start = 0;
    } else if (start > width - text_width) {
        start = width - text_width;
    }
    uint8_t *pixels = draw_pixels[0];
    memset(pixels, 0, width * CHAR_HEIGHT * 2U);

    for (size_t i = 0; i < length; ++i) {
        const uint8_t *glyph = glyphs[(uint8_t)text[i] - ' '];
        for (uint8_t row = 0; row < CHAR_HEIGHT; ++row) {
            for (uint8_t col = 0; col < CHAR_WIDTH - 1U; ++col) {
                if ((glyph[row] & (0x10U >> col)) != 0U) {
                    StoreWirePixel(pixels, row * width + (unsigned)start + i * CHAR_WIDTH + col, color);
                }
            }
        }
    }
    return ST7735_BeginWriteRect(x, y, width, CHAR_HEIGHT, pixels);
}

static void DrawStartupText(uint8_t x, uint8_t y, const char *text, uint8_t cells,
                            uint8_t center_x, uint16_t color)
{
    if (BeginText(x, y, text, cells, center_x, color)) {
        ST7735_WaitForWriteRect();
    }
}

static bool DrawActual(const char *text)
{
    if (strcmp(displayed_actual, text) == 0 ||
        !BeginText(ACT_X, ACT_Y, text, DISTANCE_CELLS, ACT_CENTER_X, COLOR_WHITE)) {
        return false;
    }
    memcpy(displayed_actual, text, strlen(text) + 1U);
    return true;
}

static bool UpdateFocus(void)
{
    const uint32_t mm = ControllerLink_FocusDistance();
    if (mm == displayed_focus_mm) return false;

    const char *text = "--.--m";
    char finite[FOCUS_CELLS + 1U];
    if (mm == UINT32_MAX) {
        text = "INF";
    } else if (mm != 0) {
        const uint32_t hundredths = mm / 10U + (mm % 10U >= 5U);
        snprintf(finite, sizeof(finite), "%lu.%02um", (unsigned long)(hundredths / 100U),
                 (unsigned)(hundredths % 100U));
        text = finite;
    }
    if (!BeginText(FOCUS_X, ACT_Y, text, FOCUS_CELLS, FOCUS_CENTER_X, COLOR_WHITE)) {
        return false;
    }
    displayed_focus_mm = mm;
    return true;
}

static bool UpdateExposure(uint32_t now)
{
    OPT4001_Sample sample;
    const uint64_t microlux = OPT4001_GetLatest(&sample) &&
        now - sample.timestamp_ms < EXPOSURE_STALE_MS ? sample.microlux : 0;
    if (microlux == displayed_microlux) {
        return false;
    }

    const char *text = EXPOSURE_UNKNOWN;
    char value[EXPOSURE_CELLS + 1U];
    if (microlux != 0U) {
        /* Flat incident-meter convention: C = 250 at ISO 100. */
        const int tenths = (int)lroundf(10.0f * log2f((float)microlux / 2500000.0f));
        const unsigned magnitude = (unsigned)(tenths < 0 ? -tenths : tenths);
        snprintf(value, sizeof(value), "EV100 %s%u.%u", tenths < 0 ? "-" : "",
                 magnitude / 10U, magnitude % 10U);
        text = value;
    }
    if (!BeginText(EXPOSURE_TEXT_X, EXPOSURE_TEXT_Y, text, EXPOSURE_CELLS,
                   ST7735_WIDTH / 2U, COLOR_WHITE)) {
        return false;
    }
    displayed_microlux = microlux;
    return true;
}

static void UpdateLevel(uint32_t now)
{
    LSM6DS3TRC_Sample sample;
    if (!LSM6DS3TRC_GetLatest(&sample)) {
        return;
    }
    if (now - sample.timestamp_ms >= LEVEL_STALE_MS) {
        gravity_valid = false;
        latest_level.color = COLOR_BLACK;
        return;
    }
    if (level_sequence == sample.sequence) {
        return;
    }
    level_sequence = sample.sequence;

    /* Filter the acceleration vector before converting it to angles. */
    for (unsigned axis = 0; axis < 3U; ++axis) {
        const float raw = sample.accel_raw[axis];
        if (gravity_valid) {
            gravity[axis] += 0.25f * (raw - gravity[axis]);
        } else {
            gravity[axis] = raw;
        }
    }
    gravity_valid = true;
    const float x = gravity[0], y = gravity[1], z = gravity[2];
    const float lateral_sq = x * x + y * y;
    const float min_gravity = 250000.0f / LSM6DS3TRC_ACCEL_UG_PER_LSB;
    if (lateral_sq + z * z < min_gravity * min_gravity) {
        latest_level.color = COLOR_BLACK;
        return;
    }

    /* +Z forward, +Y down, +X right. Positive angles mean nose up/right side down. */
    const float pitch = atan2f(z, sqrtf(lateral_sq));
    /* The transverse projection is too small to infer roll near vertical. */
    const float roll = lateral_sq >= min_gravity * min_gravity ? atan2f(-x, -y) : 0.0f;
    const float pitch_pixels = fminf(LEVEL_MAX_PITCH, fmaxf(-LEVEL_MAX_PITCH, pitch * LEVEL_PITCH_SCALE));
    const float clipped_roll = fminf(LEVEL_MAX_ROLL, fmaxf(-LEVEL_MAX_ROLL, roll));
    latest_level = (finder_level_t){
        .pitch_pixels = (int8_t)lroundf(pitch_pixels),
        .roll_rise = (int8_t)lroundf(LEVEL_HALF_LINE * tanf(clipped_roll)),
        .color = fabsf(pitch) <= LEVEL_TOLERANCE && fabsf(roll) <= LEVEL_TOLERANCE
                 ? COLOR_GREEN : COLOR_AMBER,
    };
}

static void DrawFrame(void)
{
    ST7735_FillRect(FRAME_LEFT, FRAME_TOP, FRAME_WIDTH, 1, COLOR_WHITE);
    ST7735_FillRect(FRAME_LEFT, FRAME_BOTTOM, FRAME_WIDTH, 1, COLOR_WHITE);
    ST7735_FillRect(FRAME_LEFT, FRAME_TOP, 1, FRAME_HEIGHT, COLOR_WHITE);
    ST7735_FillRect(FRAME_RIGHT, FRAME_TOP, 1, FRAME_HEIGHT, COLOR_WHITE);

    const uint8_t rows[] = {FRAME_TOP, FRAME_BOTTOM};
    const uint8_t cols[] = {FRAME_LEFT, FRAME_RIGHT};
    for (uint8_t i = 0; i < 2U; ++i) {
        for (uint8_t j = 0; j < 2U; ++j) {
            const uint8_t x = cols[j] - j * (CORNER_LENGTH - 1U);
            const uint8_t y = rows[i] - i * (CORNER_LENGTH - 1U);
            ST7735_FillRect(x, rows[i], CORNER_LENGTH, 1, COLOR_GREEN);
            ST7735_FillRect(cols[j], y, 1, CORNER_LENGTH, COLOR_GREEN);
        }
    }
}

static uint16_t DistanceColor(uint16_t distance_mm)
{
    if (distance_mm >= FINDER_DISTANCE_UNSAMPLED) {
        return COLOR_BLACK;
    }
    if (distance_mm == FINDER_DISTANCE_TOO_CLOSE) {
        return 0xfc00U;
    }
    if (distance_mm < 2000U) {
        return 0x0580U;
    }
    if (distance_mm < 10000U) {
        return 0x0380U;
    }
    return 0x01c0U;
}

static void OverlayReticle(uint8_t *line, unsigned map_y)
{
    const unsigned center = MAP_PIXELS / 2U;
    if (map_y == center) {
        for (unsigned i = 0; i < 5U; ++i) {
            StoreWirePixel(line, center - 8U + i, COLOR_WHITE);
            StoreWirePixel(line, center + 3U + i, COLOR_WHITE);
        }
    } else if ((map_y >= center - 8U && map_y <= center - 4U) ||
               (map_y >= center + 3U && map_y <= center + 7U)) {
        StoreWirePixel(line, center, COLOR_WHITE);
    }
}

static void OverlayLevel(uint8_t *line, unsigned y, finder_level_t level)
{
    if (level.color == COLOR_BLACK) {
        return;
    }
    if (y == LEVEL_ZERO_Y) {
        for (unsigned i = 0; i < 6U; ++i) {
            StoreWirePixel(line, i, COLOR_DIM);
            StoreWirePixel(line, LEVEL_WIDTH - 1U - i, COLOR_DIM);
        }
    } else if (y == LEVEL_ZERO_Y - 7U || y == LEVEL_ZERO_Y + 7U) {
        for (unsigned i = 0; i < 3U; ++i) {
            StoreWirePixel(line, i, COLOR_TICK);
            StoreWirePixel(line, LEVEL_WIDTH - 1U - i, COLOR_TICK);
        }
    }

    const int center_y = (int)LEVEL_ZERO_Y + level.pitch_pixels;
    for (int x = -LEVEL_HALF_LINE; x <= LEVEL_HALF_LINE; ++x) {
        const int rise = x * level.roll_rise;
        const int nearest = rise + (rise >= 0 ? LEVEL_HALF_LINE / 2 : -LEVEL_HALF_LINE / 2);
        const int line_y = center_y - nearest / LEVEL_HALF_LINE;
        if ((int)y == line_y || (int)y == line_y + 1) {
            StoreWirePixel(line, (unsigned)(x + (int)LEVEL_WIDTH / 2), level.color);
        }
    }
}

static bool BeginLevelWrite(void)
{
    if (latest_level.color == drawn_level.color &&
        latest_level.pitch_pixels == drawn_level.pitch_pixels &&
        latest_level.roll_rise == drawn_level.roll_rise) {
        return false;
    }

    uint8_t *pixels = draw_pixels[0];
    for (unsigned y = 0; y < LEVEL_HEIGHT; ++y) {
        uint8_t *line = pixels + y * LEVEL_WIDTH * 2U;
        const volatile uint16_t *row = finder_distance_mm[MAP_FIRST_CELL + (LEVEL_TOP + y) / CELL_PIXELS];
        for (unsigned x = 0; x < LEVEL_WIDTH; ++x) {
            const uint16_t distance = row[MAP_FIRST_CELL + (LEVEL_LEFT + x) / CELL_PIXELS];
            StoreWirePixel(line, x, DistanceColor(distance));
        }
        OverlayLevel(line, y, latest_level);
    }
    if (!ST7735_BeginWriteRect(MAP_LEFT + LEVEL_LEFT, MAP_TOP + LEVEL_TOP,
                              LEVEL_WIDTH, LEVEL_HEIGHT, pixels)) {
        return false;
    }
    drawn_level = latest_level;
    return true;
}

static unsigned MapStripRows(unsigned first)
{
    const unsigned remaining = MAP_CELLS - first;
    return remaining > STRIP_CELL_ROWS ? STRIP_CELL_ROWS : remaining;
}

static uint8_t *MapStripBuffer(unsigned first)
{
    return draw_pixels[(first / STRIP_CELL_ROWS) % 2U];
}

static void PrepareIconStrip(unsigned first, unsigned rows, uint8_t *pixels,
                             const uint8_t icon[][FINDER_ICON_ROW_BYTES])
{
    const unsigned line_bytes = MAP_PIXELS * 2U;
    const unsigned icon_origin = (MAP_PIXELS - FINDER_ICON_SIZE) / 2U;
    const unsigned strip_top = first * CELL_PIXELS;
    memset(pixels, 0, rows * CELL_PIXELS * line_bytes);

    for (unsigned y = 0; y < rows * CELL_PIXELS; ++y) {
        const unsigned map_y = strip_top + y;
        if (map_y < icon_origin || map_y >= icon_origin + FINDER_ICON_SIZE) {
            continue;
        }
        const uint8_t *mask = icon[map_y - icon_origin];
        uint8_t *line = pixels + y * line_bytes;
        for (unsigned x = 0; x < FINDER_ICON_SIZE; ++x) {
            const unsigned shift = (x % 2U == 0U) ? 4U : 0U;
            const unsigned alpha = (mask[x / 2U] >> shift) & 0xfU;
            StoreWirePixel(line, icon_origin + x, icon_colors[alpha]);
        }
    }
}

static void PrepareMapStrip(unsigned first)
{
    const unsigned line_bytes = MAP_PIXELS * 2U;
    const unsigned rows = MapStripRows(first);
    uint8_t *pixels = MapStripBuffer(first);
    if (map_mode != FINDER_MODE_FOCUS) {
        PrepareIconStrip(first, rows, pixels, mode_icons[map_mode]);
        return;
    }

    for (unsigned row = 0; row < rows; ++row) {
        uint8_t *line = pixels + row * CELL_PIXELS * line_bytes;
        const volatile uint16_t *distances = &finder_distance_mm[MAP_FIRST_CELL + first + row][MAP_FIRST_CELL];
        for (unsigned col = 0; col < MAP_CELLS; ++col) {
            const uint16_t color = DistanceColor(distances[col]);
            for (unsigned dx = 0; dx < CELL_PIXELS; ++dx) {
                StoreWirePixel(line, col * CELL_PIXELS + dx, color);
            }
        }
        for (unsigned dy = 1; dy < CELL_PIXELS; ++dy) {
            memcpy(line + dy * line_bytes, line, line_bytes);
        }
        for (unsigned dy = 0; dy < CELL_PIXELS; ++dy) {
            const unsigned map_y = (first + row) * CELL_PIXELS + dy;
            uint8_t *map_line = line + dy * line_bytes;
            OverlayReticle(map_line, map_y);
            if (map_y >= LEVEL_TOP && map_y < LEVEL_TOP + LEVEL_HEIGHT) {
                OverlayLevel(map_line + LEVEL_LEFT * 2U, map_y - LEVEL_TOP, drawn_level);
            }
        }
    }
}

static bool BeginMapStrip(unsigned first)
{
    return ST7735_BeginWriteRect(MAP_LEFT, (uint16_t)(MAP_TOP + first * CELL_PIXELS),
                                 MAP_PIXELS, (uint16_t)(MapStripRows(first) * CELL_PIXELS),
                                 MapStripBuffer(first));
}

static bool DisplayPeriodElapsed(uint32_t now, uint32_t *last, uint32_t period)
{
    const uint32_t elapsed = now - *last;
    if (elapsed < period) {
        return false;
    }
    /* Preserve phase across redraws; skip any missed periods. */
    *last = now - elapsed % period;
    return true;
}

void FinderDisplay_Init(void)
{
    for (unsigned row = 0; row < FINDER_DISTANCE_MAP_SIZE; ++row) {
        for (unsigned col = 0; col < FINDER_DISTANCE_MAP_SIZE; ++col) {
            finder_distance_mm[row][col] = FINDER_DISTANCE_UNSAMPLED;
        }
    }

    ST7735_Init();
    DrawFrame();
    for (unsigned row = 0; row < MAP_CELLS; row += STRIP_CELL_ROWS) {
        PrepareMapStrip(row);
        if (BeginMapStrip(row)) {
            ST7735_WaitForWriteRect();
        }
    }
    DrawStartupText(FOCUS_X, 1, "FOC", FOCUS_CELLS, FOCUS_CENTER_X, COLOR_DIM);
    DrawStartupText(FOCUS_X, ACT_Y, "--.--m", FOCUS_CELLS, FOCUS_CENTER_X, COLOR_WHITE);
    DrawStartupText(ACT_X, 1, "ACT", DISTANCE_CELLS, ACT_CENTER_X, COLOR_DIM);
    if (DrawActual("--.--m")) {
        ST7735_WaitForWriteRect();
    }
    DrawStartupText(EXPOSURE_TEXT_X, EXPOSURE_TEXT_Y, EXPOSURE_UNKNOWN,
                    EXPOSURE_CELLS, ST7735_WIDTH / 2U, COLOR_WHITE);
    ST7735_SetBacklight(BACKLIGHT_START);
}

static bool UpdateActual(void)
{
    uint16_t distance_mm;
    if (!SDM50_TakeLatestDistance(&distance_mm)) {
        if (polls_without_sample < STALE_POLLS &&
            ++polls_without_sample == STALE_POLLS) {
            return DrawActual("--.--m");
        }
        return false;
    }
    polls_without_sample = 0;

    if (distance_mm < SDM50_MIN_DISTANCE_MM) {
        return DrawActual("NEAR");
    }
    if (distance_mm >= SDM50_NO_TARGET_MM) {
        return DrawActual("INF");
    }

    /* Truncate to 0.01 m so the largest valid reading stays below 50 m. */
    const uint16_t hundredths = distance_mm / 10U;
    const unsigned meters = hundredths / 100U;
    char text[DISTANCE_CELLS + 1U];
    uint8_t i = 0;
    if (meters >= 10U) {
        text[i++] = (char)('0' + meters / 10U);
    }
    text[i++] = (char)('0' + meters % 10U);
    text[i++] = '.';
    text[i++] = (char)('0' + (hundredths / 10U) % 10U);
    text[i++] = (char)('0' + hundredths % 10U);
    text[i++] = 'm';
    text[i] = '\0';
    return DrawActual(text);
}

static void TrackWrite(uint32_t now)
{
    write_active = !ST7735_CompleteWriteRect();
    write_completed = false;
    write_start_tick = now;
}

void FinderDisplay_Service(uint32_t events, uint32_t now)
{
    if ((events & (APP_IMU_DONE | APP_TICK)) != 0U) {
        UpdateLevel(now);
    }
    if ((events & (APP_LCD_DONE | APP_TICK)) == 0U) {
        return;
    }

    /* While DMA has one strip, prepare the next one in the other buffer. */
    if (next_map_row < MAP_CELLS && !map_strip_prepared) {
        PrepareMapStrip(next_map_row);
        map_strip_prepared = true;
    }

    if (write_active) {
        write_completed |= (events & APP_LCD_DONE) != 0U;
        if (!write_completed || !ST7735_CompleteWriteRect()) {
            if (now - write_start_tick < LCD_TIMEOUT_MS) {
                return;
            }
            ST7735_RecoverWriteRect();
        }
        write_active = false;
    }

    if (next_map_row == MAP_CELLS) {
        if (DisplayPeriodElapsed(now, &last_act_tick, ACT_PERIOD) && UpdateActual()) {
            TrackWrite(now);
            return;
        }
        if (UpdateFocus() || UpdateExposure(now)) {
            TrackWrite(now);
            return;
        }
        /* Keep one mode for a complete frame, even if USART receives another mid-draw. */
        const finder_mode_t mode = ControllerLink_DisplayMode();
        if (mode == map_mode) {
            if (mode != FINDER_MODE_FOCUS) {
                return;
            }
            if (!DisplayPeriodElapsed(now, &last_map_tick, MAP_PERIOD)) {
                if (BeginLevelWrite()) {
                    TrackWrite(now);
                }
                return;
            }
        } else {
            map_mode = mode;
            last_map_tick = now;
        }
        drawn_level = latest_level;
        next_map_row = 0;
        PrepareMapStrip(next_map_row);
        map_strip_prepared = true;
    }

    if (BeginMapStrip(next_map_row)) {
        TrackWrite(now);
        next_map_row += MapStripRows(next_map_row);
        map_strip_prepared = false;
    }
}
