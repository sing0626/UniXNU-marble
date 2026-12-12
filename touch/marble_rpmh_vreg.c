/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Ported from FoXLinne/UniXNU_marble package/MarbleTouch.cpp (TouchPower),
 * commit 8385ca0b45245effe3ae8ceac7182dc5e3898daf, Copyright (c) 2026
 * UniXNU contributors. See marble_rpmh_vreg.h.
 */
#include "marble_rpmh_vreg.h"

enum {
    CMD_DB_GROUPS = 8,
    CMD_DB_HEADER_BYTES = 144,     /* version, magic, 8 slave headers, checksum, reserved */
    CMD_DB_ENTRY_BYTES = 24,       /* id[8], priority[2], addr, len, offset */
    TCS_BASE = 0xd00,
    TCS_STRIDE = 672,
    TCS_ACTIVE = 3,
    REG_IRQ_STATUS = TCS_BASE + 0x04,
    REG_IRQ_CLEAR = TCS_BASE + 0x08,
    TCS_WAIT_FOR_COMPLETION = 0x10,
    TCS_CONTROL = 0x14,
    TCS_STATUS = 0x18,
    TCS_CMD_ENABLE = 0x1c,
    TCS_CMD = 0x30,
    TCS_CMD_STRIDE = 20,
    CMD_MSGID_WRITE_RESPONSE = 0x10108,   /* write | response required | length 8 */
    CMD_STATUS_COMPLETED = 1 << 16,
    CONTROL_AMC_ENABLE = 1 << 16,
    CONTROL_AMC_TRIGGER = 1 << 24,
    VRM_MODE_LDO_HPM = 7
};

static uint32_t
le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

uint32_t
marble_cmd_db_address(const uint8_t *db, size_t size, const char *name)
{
    static const uint8_t magic[4] = {0xdb, 0x30, 0x03, 0x0c};
    size_t length = 0;

    if (db == NULL || name == NULL || size < CMD_DB_HEADER_BYTES) {
        return 0;
    }
    while (length < 8 && name[length] != '\0') {
        ++length;
    }
    if (length == 0 || name[length] != '\0') {
        return 0;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (db[4 + i] != magic[i]) {
            return 0;
        }
    }
    for (unsigned group = 0; group < CMD_DB_GROUPS; ++group) {
        const uint8_t *header = db + 8 + group * 16;
        size_t offset = CMD_DB_HEADER_BYTES + le16(header + 2);
        size_t count = le16(header + 6);

        if (offset + count * CMD_DB_ENTRY_BYTES > size) {
            return 0;
        }
        for (size_t index = 0; index < count; ++index) {
            const uint8_t *entry = db + offset + index * CMD_DB_ENTRY_BYTES;
            size_t i = 0;

            while (i < length && entry[i] == (uint8_t)name[i]) {
                ++i;
            }
            if (i == length && (length == 8 || entry[length] == 0)) {
                return le16(entry + 16) | (le16(entry + 18) << 16);
            }
        }
    }
    return 0;
}

int
marble_rpmh_vrm_enable(const marble_rpmh_io *io, uint32_t address,
                       unsigned millivolts, uint32_t status[3])
{
    static const uint32_t offsets[3] = {0, 8, 4};   /* voltage, mode, enable */
    uint32_t values[3];
    uint32_t tcs, control, done[3];
    unsigned slot, elapsed;

    if (io == NULL || io->read32 == NULL || io->write32 == NULL ||
        io->sleep_ms == NULL || address == 0 || millivolts == 0) {
        return MARBLE_RPMH_BAD_ARGUMENT;
    }
    values[0] = millivolts;
    values[1] = VRM_MODE_LDO_HPM;
    values[2] = 1;
    for (slot = 0; slot < TCS_ACTIVE; ++slot) {
        if (io->read32(io->context, TCS_BASE + slot * TCS_STRIDE + TCS_STATUS) != 0) {
            break;   /* idle */
        }
    }
    if (slot == TCS_ACTIVE) {
        return MARBLE_RPMH_NO_FREE_TCS;
    }
    tcs = TCS_BASE + slot * TCS_STRIDE;
    control = io->read32(io->context, tcs + TCS_CONTROL) & ~(uint32_t)CONTROL_AMC_TRIGGER;
    io->write32(io->context, tcs + TCS_CONTROL, control);
    io->write32(io->context, tcs + TCS_CONTROL, control & ~(uint32_t)CONTROL_AMC_ENABLE);
    io->write32(io->context, REG_IRQ_CLEAR, 1u << slot);
    io->write32(io->context, tcs + TCS_CMD_ENABLE, 0);
    io->write32(io->context, tcs + TCS_WAIT_FOR_COMPLETION, 7);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t cmd = tcs + TCS_CMD + i * TCS_CMD_STRIDE;

        io->write32(io->context, cmd, CMD_MSGID_WRITE_RESPONSE);
        io->write32(io->context, cmd + 4, address + offsets[i]);
        io->write32(io->context, cmd + 8, values[i]);
    }
    io->write32(io->context, tcs + TCS_CMD_ENABLE, 7);
    io->write32(io->context, tcs + TCS_CONTROL, CONTROL_AMC_ENABLE);
    io->write32(io->context, tcs + TCS_CONTROL, CONTROL_AMC_ENABLE | CONTROL_AMC_TRIGGER);
    for (elapsed = 0; elapsed < 100; ++elapsed) {
        if (io->read32(io->context, REG_IRQ_STATUS) & (1u << slot)) {
            break;
        }
        io->sleep_ms(io->context, 1);
    }
    for (unsigned i = 0; i < 3; ++i) {
        done[i] = io->read32(io->context, tcs + TCS_CMD + 0xc + i * TCS_CMD_STRIDE);
        if (status != NULL) {
            status[i] = done[i];
        }
    }
    if (elapsed == 100) {
        return MARBLE_RPMH_TIMEOUT;
    }
    io->write32(io->context, tcs + TCS_CMD_ENABLE, 0);
    io->write32(io->context, REG_IRQ_CLEAR, 1u << slot);
    io->write32(io->context, tcs + TCS_CONTROL, CONTROL_AMC_ENABLE);
    return (done[0] & done[1] & done[2] & CMD_STATUS_COMPLETED) ? MARBLE_RPMH_OK
                                                               : MARBLE_RPMH_NOT_COMPLETED;
}
