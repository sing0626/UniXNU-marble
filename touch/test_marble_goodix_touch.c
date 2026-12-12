/* SPDX-License-Identifier: MIT
 * Synthetic IC-info blocks and reports; not captured hardware data.
 */
#include "marble_goodix_touch.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t make_info(uint8_t *info, size_t length, uint32_t address, unsigned head, unsigned point)
{
    static const unsigned counts[5] = {1, 0, 2, 0, 1};
    size_t at = 32;
    unsigned sum = 0;
    memset(info, 0, length);
    info[0] = (uint8_t)length; info[1] = (uint8_t)(length >> 8);
    for (unsigned i = 0; i < 5; ++i) {
        info[at] = (uint8_t)counts[i];
        at += 1 + 2 * counts[i];
    }
    if (at + 52 <= length - 2) {   /* the "misc past the end" case leaves no room */
        info[at + 44] = (uint8_t)address; info[at + 45] = (uint8_t)(address >> 8);
        info[at + 46] = (uint8_t)(address >> 16); info[at + 47] = (uint8_t)(address >> 24);
        info[at + 48] = (uint8_t)head; info[at + 50] = (uint8_t)point;
    }
    for (size_t i = 0; i < length - 2; ++i) sum += info[i];
    info[length - 2] = (uint8_t)sum; info[length - 1] = (uint8_t)(sum >> 8);
    return at;
}

static void test_ic_info(void)
{
    uint8_t info[191];
    uint32_t address = 0xa5a5a5a5u;
    make_info(info, sizeof(info), 0x10308, 8, 8);
    assert(marble_goodix_event_address(info, sizeof(info), &address) == 0 && address == 0x10308);
    address = 1;
    info[100] ^= 1;                                               /* checksum */
    assert(marble_goodix_event_address(info, sizeof(info), &address) < 0 && address == 1);
    make_info(info, sizeof(info), 0x10308, 16, 8);                /* unexpected head size */
    assert(marble_goodix_event_address(info, sizeof(info), &address) < 0);
    make_info(info, sizeof(info), 0, 8, 8);                       /* no address */
    assert(marble_goodix_event_address(info, sizeof(info), &address) < 0);
    make_info(info, sizeof(info), 0x10308, 8, 8);
    assert(marble_goodix_event_address(info, sizeof(info) - 1, &address) < 0);   /* length field */
    uint8_t small[60];
    make_info(small, sizeof(small), 0, 0, 0);                     /* misc past the end */
    small[0] = sizeof(small);
    assert(marble_goodix_event_address(small, sizeof(small), &address) < 0);
    assert(marble_goodix_event_address(NULL, 191, &address) < 0);
}

typedef struct { int finger[32], down[32], x[32], y[32]; int count; } events;
static void sink(void *p, int finger, int down, int x, int y)
{
    events *e = p;
    assert(e->count < 32);
    e->finger[e->count] = finger; e->down[e->count] = down;
    e->x[e->count] = x; e->y[e->count] = y; ++e->count;
}

static void test_tracker(void)
{
    marble_goodix_tracker t = {0};
    events e = {0};
    goodix9916r_report r = {0};
    r.touch_count = 2;
    r.contacts[0] = (goodix9916r_contact){3, 5405, 12000, 30};
    r.contacts[1] = (goodix9916r_contact){5, 20000, 30000, 30};   /* clamps */
    marble_goodix_tracker_apply(&t, &r, sink, &e);
    assert(e.count == 2 && e.finger[0] == 3 && e.down[0] == 1 && e.x[0] == 540 && e.y[0] == 1200);
    assert(e.x[1] == 1079 && e.y[1] == 2399 && t.active == ((1 << 3) | (1 << 5)));
    r.touch_count = 1;                                            /* finger 5 lifts, 3 moves */
    r.contacts[0] = (goodix9916r_contact){3, 5500, 12100, 30};
    marble_goodix_tracker_apply(&t, &r, sink, &e);
    assert(e.count == 4 && e.finger[2] == 3 && e.down[2] == 1 && e.x[2] == 550);
    assert(e.finger[3] == 5 && e.down[3] == 0 && e.x[3] == 1079 && t.active == (1 << 3));
    marble_goodix_tracker_release(&t, sink, &e);
    assert(e.count == 5 && e.finger[4] == 3 && e.down[4] == 0 && e.x[4] == 550 && t.active == 0);
    marble_goodix_tracker_release(&t, sink, &e);
    assert(e.count == 5);
}

int main(void)
{
    test_ic_info();
    test_tracker();
    puts("marble Goodix IC-info/tracker fixtures passed (synthetic)");
    return 0;
}
