#ifndef VIEWFINDER_CONTROLLER_LINK_H
#define VIEWFINDER_CONTROLLER_LINK_H

#include <stdint.h>

typedef enum {
    FINDER_MODE_SETTINGS = 0,
    FINDER_MODE_FOCUS = 1,
    FINDER_MODE_EJECT = 2,
    FINDER_MODE_INFO = 3,
} finder_mode_t;

void ControllerLink_Init(void);

/* Call from the SDM50 RX handlers at the same priority as USART4/USART5. */
void ControllerLink_ReportRange(uint16_t distance_mm);

/* Millimetres, 0 if unavailable or stale, UINT32_MAX at infinity. */
uint32_t ControllerLink_FocusDistance(void);

/* Return to the normal finder view when mode updates stop. */
finder_mode_t ControllerLink_DisplayMode(void);

#endif /* VIEWFINDER_CONTROLLER_LINK_H */
