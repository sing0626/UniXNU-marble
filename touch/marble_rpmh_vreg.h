/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Ported from FoXLinne/UniXNU_marble package/MarbleTouch.cpp (TouchPower),
 * commit 8385ca0b45245effe3ae8ceac7182dc5e3898daf, Copyright (c) 2026
 * UniXNU contributors. Register facts: marble live DT apps_rsc (drv-2 at
 * 0x17a20000, qcom,tcs-offset 0xd00, three active TCSs first) and cmd-db at
 * 0x80860000/0x20000; regulator resources ldoc2 (1.8 V) and ldoc9 (3.224 V).
 */
#ifndef MARBLE_RPMH_VREG_H
#define MARBLE_RPMH_VREG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARBLE_CMD_DB_SIZE 0x20000u
#define MARBLE_RPMH_DRV2_SIZE 0x10000u

/* Accessors for the AP DRV2 register window; write32 must complete an MMIO
 * barrier before returning. */
typedef struct {
    void *context;
    uint32_t (*read32)(void *context, uint32_t offset);
    void (*write32)(void *context, uint32_t offset, uint32_t value);
    void (*sleep_ms)(void *context, unsigned milliseconds);
} marble_rpmh_io;

enum {
    MARBLE_RPMH_OK = 0,
    MARBLE_RPMH_BAD_ARGUMENT = -1,
    MARBLE_RPMH_NO_FREE_TCS = -2,
    MARBLE_RPMH_TIMEOUT = -3,
    MARBLE_RPMH_NOT_COMPLETED = -4
};

/* VRM resource address of an 8-byte-or-shorter cmd-db name in a copied
 * cmd-db image, or 0 when absent, malformed or out of bounds. */
uint32_t marble_cmd_db_address(const uint8_t *db, size_t size, const char *name);

/* Active-only VRM vote: voltage (mV), mode 7 (LDO high-power), enable 1, on
 * the first idle active TCS of DRV2. Waits up to 100 ms for completion.
 * status (optional) receives the three command status words. */
int marble_rpmh_vrm_enable(const marble_rpmh_io *io, uint32_t address,
                           unsigned millivolts, uint32_t status[3]);

#ifdef __cplusplus
}
#endif

#endif
