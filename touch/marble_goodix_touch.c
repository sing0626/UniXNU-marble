/* SPDX-License-Identifier: MIT
 * See marble_goodix_touch.h for provenance.
 */
#include "marble_goodix_touch.h"

static uint32_t
le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

int
marble_goodix_event_address(const uint8_t *info, size_t length,
                            uint32_t *event_address)
{
    size_t at = 2 + 16 + 10 + 4;   /* length, version, features, four counts */
    uint32_t address;

    if (info == NULL || event_address == NULL || length < 34 ||
        length > MARBLE_GOODIX_IC_INFO_MAX || le16(info) != length ||
        !goodix9916r_checksum_valid(info, length)) {
        return -1;
    }
    for (unsigned array = 0; array < 5; ++array) {   /* u8-counted u16 arrays */
        if (at >= length) {
            return -1;
        }
        at += 1u + 2u * info[at];
    }
    if (at + 52 > length - 2) {
        return -1;
    }
    address = le16(info + at + 44) | (le16(info + at + 46) << 16);
    if (address == 0 || address == UINT32_MAX ||
        le16(info + at + 48) != GOODIX9916R_HEADER_BYTES ||
        le16(info + at + 50) != GOODIX9916R_POINT_BYTES) {
        return -1;
    }
    *event_address = address;
    return 0;
}

static int
clamp(int value, int limit)
{
    return value < 0 ? 0 : (value >= limit ? limit - 1 : value);
}

void
marble_goodix_tracker_apply(marble_goodix_tracker *tracker,
                            const goodix9916r_report *report,
                            marble_goodix_sink sink, void *context)
{
    uint16_t present = 0;

    if (tracker == NULL || report == NULL || sink == NULL) {
        return;
    }
    for (unsigned i = 0; i < report->touch_count && i < GOODIX9916R_MAX_CONTACTS; ++i) {
        const goodix9916r_contact *contact = &report->contacts[i];
        unsigned id = contact->id;

        if (id >= GOODIX9916R_MAX_CONTACTS) {
            continue;
        }
        present = (uint16_t)(present | (1u << id));
        tracker->x[id] = clamp(contact->x / 10, MARBLE_GOODIX_PANEL_WIDTH);
        tracker->y[id] = clamp(contact->y / 10, MARBLE_GOODIX_PANEL_HEIGHT);
        sink(context, (int)id, 1, tracker->x[id], tracker->y[id]);
    }
    for (unsigned id = 0; id < GOODIX9916R_MAX_CONTACTS; ++id) {
        if ((tracker->active & (1u << id)) && !(present & (1u << id))) {
            sink(context, (int)id, 0, tracker->x[id], tracker->y[id]);
        }
    }
    tracker->active = present;
}

void
marble_goodix_tracker_release(marble_goodix_tracker *tracker,
                              marble_goodix_sink sink, void *context)
{
    goodix9916r_report none = {0};

    marble_goodix_tracker_apply(tracker, &none, sink, context);
}
