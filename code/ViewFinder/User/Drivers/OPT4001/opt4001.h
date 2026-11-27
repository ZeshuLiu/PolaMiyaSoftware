#ifndef VIEWFINDER_OPT4001_H
#define VIEWFINDER_OPT4001_H

#include <stdbool.h>
#include <stdint.h>

/* Typical conversion time: 25, 50, 100, 200, 400 or 800 ms. */
#ifndef OPT4001_CONVERSION_MS
#define OPT4001_CONVERSION_MS 800U
#endif

typedef struct {
    uint64_t microlux;
    uint32_t timestamp_ms;
} OPT4001_Sample;

/* Call from the main loop context with interrupts enabled, after board and delay init. */
bool OPT4001_Init(void);
/* Dispatches data-ready and I2C completion events in the main loop. */
void OPT4001_Service(uint32_t events, uint32_t now);
/* Returns false until a sample has passed the result CRC check. */
bool OPT4001_GetLatest(OPT4001_Sample *sample);

#endif /* VIEWFINDER_OPT4001_H */
