/* SPDX-License-Identifier: MIT
 * BERLIN IC-info parsing and contact tracking for the marble Goodix 9916R.
 * Layout facts: recovered BERLIN_D module audit (IC info at 0x10070, U8 sum
 * checksum, 8-byte head and point records) and the IC-info offsets used by
 * FoXLinne/UniXNU_marble 8385ca0b (BSD-2-Clause-Patent) and
 * jebbranch/ios-port-marble 1d64f50d (Apache-2.0); independent code.
 */
#ifndef MARBLE_GOODIX_TOUCH_H
#define MARBLE_GOODIX_TOUCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "goodix9916r_report_decoder.h"

#define MARBLE_GOODIX_IC_INFO_ADDRESS 0x10070u
#define MARBLE_GOODIX_IC_INFO_MAX 256u
#define MARBLE_GOODIX_PANEL_WIDTH 1080
#define MARBLE_GOODIX_PANEL_HEIGHT 2400

/* Validates a complete IC-info block (its first u16 is its own length, the
 * last two bytes the additive checksum) and returns the report address in
 * *event_address. Rejects head/point record sizes other than 8. 0 on
 * success, otherwise negative and *event_address unchanged. */
int marble_goodix_event_address(const uint8_t *info, size_t length,
                                uint32_t *event_address);

typedef void (*marble_goodix_sink)(void *context, int finger, int down, int x, int y);

typedef struct {
    uint16_t active;
    int x[GOODIX9916R_MAX_CONTACTS];
    int y[GOODIX9916R_MAX_CONTACTS];
} marble_goodix_tracker;

/* Emits down/move for each reported contact (controller tenth-pixel units
 * converted to panel pixels, clamped) and up for contacts no longer present. */
void marble_goodix_tracker_apply(marble_goodix_tracker *tracker,
                                 const goodix9916r_report *report,
                                 marble_goodix_sink sink, void *context);

/* Emits up for every active contact, e.g. before the reader stops. */
void marble_goodix_tracker_release(marble_goodix_tracker *tracker,
                                   marble_goodix_sink sink, void *context);

#ifdef __cplusplus
}
#endif

#endif
