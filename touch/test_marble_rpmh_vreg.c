/* SPDX-License-Identifier: MIT
 * Synthetic cmd-db images and a DRV2 register model; not a hardware capture.
 */
#include "marble_rpmh_vreg.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t db[MARBLE_CMD_DB_SIZE];

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void add_entry(unsigned group, unsigned data_offset, unsigned index, const char *name, uint32_t addr)
{
    uint8_t *header = db + 8 + group * 16;
    put16(header + 2, data_offset);
    put16(header + 6, index + 1);
    uint8_t *entry = db + 144 + data_offset + index * 24;
    memcpy(entry, name, strlen(name));
    put16(entry + 16, addr & 0xffff);
    put16(entry + 18, addr >> 16);
}

static void test_cmd_db(void)
{
    memset(db, 0, sizeof(db));
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    add_entry(0, 0, 0, "ldoc1", 0x30100);
    add_entry(0, 0, 1, "ldoc2", 0x30200);
    add_entry(3, 0x400, 0, "ldoc9", 0x30a00);
    add_entry(4, 0x800, 0, "longname", 0x31000);
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc2") == 0x30200);
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc9") == 0x30a00);
    assert(marble_cmd_db_address(db, sizeof(db), "longname") == 0x31000);
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc") == 0);      /* prefix only */
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc3") == 0);
    assert(marble_cmd_db_address(db, sizeof(db), "toolongname") == 0);
    assert(marble_cmd_db_address(db, sizeof(db), "") == 0);
    assert(marble_cmd_db_address(db, 100, "ldoc2") == 0);
    put16(db + 8 + 1 * 16 + 2, 0xff00);                        /* out-of-bounds group before ldoc9 */
    put16(db + 8 + 1 * 16 + 6, 0x1000);
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc2") == 0x30200);   /* found in group 0 first */
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc9") == 0);
    put16(db + 8 + 1 * 16 + 6, 0);
    db[5] = 0;
    assert(marble_cmd_db_address(db, sizeof(db), "ldoc2") == 0);
}

typedef struct {
    uint32_t reg[MARBLE_RPMH_DRV2_SIZE / 4];
    int complete;     /* raise IRQ and command status after the trigger */
    unsigned sleeps, writes;
    uint32_t last_trigger_slot;
} model;

static uint32_t rd(void *p, uint32_t off) { return ((model *)p)->reg[off / 4]; }
static void wr(void *p, uint32_t off, uint32_t value)
{
    model *m = p;
    ++m->writes;
    m->reg[off / 4] = value;
    for (unsigned slot = 0; slot < 3; ++slot) {
        uint32_t tcs = 0xd00 + slot * 672;
        if (off == tcs + 0x14 && value == ((1u << 16) | (1u << 24)) && m->complete) {
            m->reg[(0xd04) / 4] |= 1u << slot;
            for (unsigned i = 0; i < 3; ++i) m->reg[(tcs + 0x3c + i * 20) / 4] = 1u << 16;
            m->last_trigger_slot = slot;
        }
    }
    if (off == 0xd08) m->reg[0xd04 / 4] &= ~value;
}
static void nap(void *p, unsigned ms) { assert(ms == 1); ++((model *)p)->sleeps; }

static void test_vote(void)
{
    static model m;
    marble_rpmh_io io = {&m, rd, wr, nap};
    uint32_t status[3];
    memset(&m, 0, sizeof(m));
    m.reg[(0xd00 + 1 * 672 + 0x18) / 4] = 1;                    /* slot 0 busy, slot 1 idle */
    m.complete = 1;
    assert(marble_rpmh_vrm_enable(&io, 0x30a00, 3224, status) == MARBLE_RPMH_OK);
    uint32_t tcs = 0xd00 + 672;
    assert(m.last_trigger_slot == 1);
    assert(m.reg[(tcs + 0x30 + 0 * 20 + 4) / 4] == 0x30a00 && m.reg[(tcs + 0x30 + 8) / 4] == 3224);
    assert(m.reg[(tcs + 0x30 + 1 * 20 + 4) / 4] == 0x30a08 && m.reg[(tcs + 0x30 + 20 + 8) / 4] == 7);
    assert(m.reg[(tcs + 0x30 + 2 * 20 + 4) / 4] == 0x30a04 && m.reg[(tcs + 0x30 + 40 + 8) / 4] == 1);
    assert(m.reg[(tcs + 0x30) / 4] == 0x10108 && m.reg[(tcs + 0x1c) / 4] == 0);
    assert(m.reg[(tcs + 0x14) / 4] == (1u << 16) && status[2] == (1u << 16));

    memset(&m, 0, sizeof(m));                                  /* no idle active TCS */
    assert(marble_rpmh_vrm_enable(&io, 0x30a00, 3224, NULL) == MARBLE_RPMH_NO_FREE_TCS && m.writes == 0);

    memset(&m, 0, sizeof(m));                                  /* never completes */
    m.reg[(0xd00 + 0x18) / 4] = 1;
    assert(marble_rpmh_vrm_enable(&io, 0x30200, 1800, NULL) == MARBLE_RPMH_TIMEOUT && m.sleeps == 100);

    assert(marble_rpmh_vrm_enable(NULL, 0x30200, 1800, NULL) == MARBLE_RPMH_BAD_ARGUMENT);
    assert(marble_rpmh_vrm_enable(&io, 0, 1800, NULL) == MARBLE_RPMH_BAD_ARGUMENT);
}

int main(void)
{
    test_cmd_db();
    test_vote();
    puts("marble RPMh cmd-db/VRM fixtures passed (synthetic)");
    return 0;
}
