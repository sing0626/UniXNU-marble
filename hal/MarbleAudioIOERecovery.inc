// SPDX-License-Identifier: BSD-2-Clause-Patent
// 22H384 VirtualAudio manual-lock IOE state latch recovery and N841 product
// identity bridge for VirtualAudioDevice_Actuator creation.
// 1. During manual lock, the lock-click sound runs on VirtualAudioDevice_Default
//    while display power transitions to 0. Speaker::StopIO completes and VADRun
//    returns to 0, but VirtualAudio's IOE+0x168 state bitmask stays latched at
//    0x2, causing subsequent IOE::StartIO calls to skip prepare/DidStartIO and
//    leaving system audio and video playback permanently stalled.
// 2. The board ADT advertises D84 (iPhone16,2) without /product/product-id so
//    Dynamic Island UI works; MGGetProductType() therefore returns -1 and
//    22H384 VirtualAudio refuses to create VirtualAudioDevice_Actuator. Patching
//    VirtualAudio's MGGetProductType import slot to N841 (2080700391) lets
//    VirtualAudio build the real VirtualAudioDevice_Actuator without touching UI.
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

typedef OSStatus (*AudioDeviceStartFn)(AudioObjectID, void *);
typedef OSStatus (*AudioDeviceStopFn)(AudioObjectID, void *);

static uintptr_t vaRecoveryBase;
static AudioDeviceStartFn vaOriginalDeviceStart;
static AudioDeviceStopFn vaOriginalDeviceStop;
static _Atomic uintptr_t vaTrackedIOE;
static _Atomic uintptr_t vaTrackedProc;
static _Atomic uint32_t vaTrackedDevice;
static dispatch_queue_t vaRecoveryQueue;
// [0] image matched, [1] hooks bitmask (1=AudioDeviceStart, 2=MGGetProductType),
// [2] IOE tracked count, [3] AudioDeviceStart calls from 0x3ee0c,
// [4] calls from 0x3f014, [5] stuck IOE resets, [6] last stuck state,
// [7] last tracked device, [8] last AudioDeviceStart OSStatus,
// [9] non-zero AudioDeviceStart error count, [10] NULL-proc AudioDeviceStart calls,
// [11] AudioDeviceStop recovery calls, [12] MGGetProductType hook calls,
// [13] vaCheckStuckIOE runs, [14] AudioDeviceStart with non-zero IOE+0x168,
// [15] last IOE+0x168 seen on AudioDeviceStart.
static _Atomic uint32_t vaRecoveryStats[16];

static uintptr_t vaDecodeAuthStubSlot(uintptr_t stub) {
    const uint32_t *ins = (const uint32_t *)stub;
    uint32_t i0 = ins[0], i1 = ins[1];
    // adrp x17, #imm ; add x17, x17, #imm12
    if ((i0 & 0x9f00001fu) != 0x90000011u) return 0;
    if ((i1 & 0xffc003ffu) != 0x91000231u) return 0;
    int64_t immhi = (int64_t)((int32_t)(i0 << 8) >> 13);
    int64_t immlo = (int64_t)((i0 >> 29) & 3u);
    int64_t pageOff = ((immhi << 2) | immlo) << 12;
    uint64_t addOff = (i1 >> 10) & 0xfffu;
    return (stub & ~(uintptr_t)0xfffu) + (uintptr_t)pageOff + (uintptr_t)addOff;
}

static bool vaPatchAuthStub(uintptr_t base, uintptr_t stubOff, const char *symName, void *hookFn, void **origOut) {
    void *sym = dlsym(RTLD_DEFAULT, symName);
    if (!sym) return false;
    uintptr_t slotAddr = vaDecodeAuthStubSlot(base + stubOff);
    if (!slotAddr) return false;
    void **slot = (void **)slotAddr;
    void *origStripped = ptrauth_strip(*slot, ptrauth_key_function_pointer);
    void *symStripped = ptrauth_strip(sym, ptrauth_key_function_pointer);
    if (origStripped != symStripped) return false;
    if (origOut) *origOut = sym;
    uintptr_t page = slotAddr & ~(uintptr_t)(getpagesize() - 1);
    if (vm_protect(mach_task_self(), page, (vm_size_t)getpagesize(), false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY))
        return false;
    void *hookStripped = ptrauth_strip(hookFn, ptrauth_key_function_pointer);
    *slot = ptrauth_sign_unauthenticated(hookStripped, ptrauth_key_asia,
        ptrauth_blend_discriminator(slot, 0));
    vm_protect(mach_task_self(), page, (vm_size_t)getpagesize(), false, VM_PROT_READ);
    return true;
}

static int32_t vaHookMGGetProductType(void) {
    atomic_fetch_add(&vaRecoveryStats[12], 1);
    return 2080700391; // N841 / iPhone11,8
}

__attribute__((used))
static OSStatus vaHookDeviceStartImpl(AudioObjectID device, void *proc, uintptr_t callerX19, uintptr_t callerLR) {
    uintptr_t ra = (uintptr_t)ptrauth_strip((void *)callerLR, ptrauth_key_return_address);
    uintptr_t base = vaRecoveryBase;
    bool tracked = false;
    if (base && (ra == base + 0x3ee0c || ra == base + 0x3f014)) {
        tracked = true;
        if (ra == base + 0x3ee0c) atomic_fetch_add(&vaRecoveryStats[3], 1);
        else atomic_fetch_add(&vaRecoveryStats[4], 1);
        if (!proc) atomic_fetch_add(&vaRecoveryStats[10], 1);
        if (callerX19 > 0x100000000ULL && callerX19 < 0x4000000000ULL && (callerX19 & 7u) == 0) {
            uint32_t ioeDev = *(const uint32_t *)(callerX19 + 0x80);
            uint32_t st = *(const uint32_t *)(callerX19 + 0x168);
            atomic_store(&vaRecoveryStats[15], st);
            if (st & 3u) atomic_fetch_add(&vaRecoveryStats[14], 1);
            if (ioeDev == device) {
                if (atomic_exchange(&vaTrackedIOE, callerX19) != callerX19)
                    atomic_fetch_add(&vaRecoveryStats[2], 1);
                atomic_store(&vaTrackedDevice, device);
                if (proc) atomic_store(&vaTrackedProc, (uintptr_t)proc);
                atomic_store(&vaRecoveryStats[7], device);
            } else {
                atomic_store(&vaRecoveryStats[7], ioeDev);
            }
        }
    }
    OSStatus status = vaOriginalDeviceStart(device, proc);
    if (tracked) {
        atomic_store(&vaRecoveryStats[8], (uint32_t)status);
        if (status) atomic_fetch_add(&vaRecoveryStats[9], 1);
    }
    return status;
}

#if defined(__aarch64__)
__attribute__((naked))
static OSStatus vaHookDeviceStart(AudioObjectID device __attribute__((unused)), void *proc __attribute__((unused))) {
    __asm__ volatile(
        "mov x2, x19\n"
        "mov x3, x30\n"
        "b _vaHookDeviceStartImpl\n"
    );
}
#else
static OSStatus vaHookDeviceStart(AudioObjectID device, void *proc) {
    return vaHookDeviceStartImpl(device, proc, 0, 0);
}
#endif

static void vaInstallImage(const struct mach_header *header, intptr_t slide) {
    (void)slide;
    if (!header || header->magic != MH_MAGIC_64 || vaRecoveryBase) return;
    const struct mach_header_64 *mh64 = (const struct mach_header_64 *)header;
    const uint8_t expected[16] = {0x62,0xfa,0x1c,0x1b,0xed,0xd1,0x39,0xbd,0xad,0x79,0x84,0x4b,0x2f,0xc4,0x08,0x85};
    const uint8_t *cmd = (const uint8_t *)(mh64 + 1);
    bool matched = false;
    for (uint32_t i = 0; i < mh64->ncmds; ++i) {
        const struct load_command *lc = (const void *)cmd;
        if (lc->cmdsize < sizeof(struct load_command)) break;
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command) &&
            !memcmp(((const struct uuid_command *)cmd)->uuid, expected, 16)) {
            matched = true;
            break;
        }
        cmd += lc->cmdsize;
    }
    if (!matched) return;
    atomic_store(&vaRecoveryStats[0], 1);
    uintptr_t base = (uintptr_t)header;
    vaRecoveryBase = base;
    vaOriginalDeviceStop = (AudioDeviceStopFn)dlsym(RTLD_DEFAULT, "AudioDeviceStop");
    uint32_t hooks = 0;
    void *origStart = NULL;
    if (vaPatchAuthStub(base, 0x499164, "AudioDeviceStart", (void *)vaHookDeviceStart, &origStart)) {
        vaOriginalDeviceStart = (AudioDeviceStartFn)origStart;
        hooks |= 1u;
    }
    if (vaPatchAuthStub(base, 0x499cd4, "MGGetProductType", (void *)vaHookMGGetProductType, NULL)) {
        hooks |= 2u;
    }
    atomic_store(&vaRecoveryStats[1], hooks);
}

static void vaCheckStuckIOE(void *context) {
    (void)context;
    atomic_fetch_add(&vaRecoveryStats[13], 1);
    pthread_mutex_lock(&lock);
    unsigned activeSpeaker = companionUsers[kSpeaker];
    pthread_mutex_unlock(&lock);
    if (activeSpeaker) return;
    uintptr_t ioe = atomic_load(&vaTrackedIOE);
    uint32_t dev = atomic_load(&vaTrackedDevice);
    if (!ioe || !dev || *(const uint32_t *)(ioe + 0x80) != dev) return;
    OSStatus (*getProp)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *, void *) =
        dlsym(RTLD_DEFAULT, "AudioObjectGetPropertyData");
    if (!getProp) return;
    CFStringRef uid = CFSTR("VirtualAudioDevice_Default");
    AudioObjectID vad = 0;
    UInt32 size = sizeof(vad);
    AudioObjectPropertyAddress a = {'uidd', kAudioObjectPropertyScopeGlobal, 0};
    if (getProp(1, &a, sizeof(uid), &uid, &size, &vad) || !vad) return;
    UInt32 vadRunning = 1;
    size = sizeof(vadRunning);
    a.mSelector = 'goin';
    if (getProp(vad, &a, 0, NULL, &size, &vadRunning) || vadRunning != 0) return;
    pthread_mutex_lock(&lock);
    activeSpeaker = companionUsers[kSpeaker];
    pthread_mutex_unlock(&lock);
    if (activeSpeaker) return;
    _Atomic uint32_t *statePtr = (_Atomic uint32_t *)(ioe + 0x168);
    uint32_t st = atomic_load(statePtr);
    if ((st & 3u) != 0) {
        void *proc = (void *)atomic_load(&vaTrackedProc);
        if (proc && vaOriginalDeviceStop) {
            vaOriginalDeviceStop(dev, proc);
            atomic_fetch_add(&vaRecoveryStats[11], 1);
        }
        if (atomic_compare_exchange_strong(statePtr, &st, st & ~3u)) {
            atomic_store(&vaRecoveryStats[6], st);
            atomic_fetch_add(&vaRecoveryStats[5], 1);
            os_log_error(OS_LOG_DEFAULT, "MarbleHaptics: cleared stuck VirtualAudio IOE state 0x%x", st);
        }
    }
}

static void vaScheduleStuckCheck(void) {
    if (!vaRecoveryQueue || !atomic_load(&vaTrackedIOE)) return;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC),
        vaRecoveryQueue, NULL, vaCheckStuckIOE);
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 800 * NSEC_PER_MSEC),
        vaRecoveryQueue, NULL, vaCheckStuckIOE);
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 2000 * NSEC_PER_MSEC),
        vaRecoveryQueue, NULL, vaCheckStuckIOE);
}

__attribute__((constructor))
static void vaRecoveryWatch(void) {
    static atomic_bool started;
    if (atomic_exchange(&started, true)) return;
    vaRecoveryQueue = dispatch_queue_create("org.unixnu.marble.va.recovery", DISPATCH_QUEUE_SERIAL);
    mlock((const void *)vaRecoveryStats, sizeof(vaRecoveryStats));
    _dyld_register_func_for_add_image(vaInstallImage);
}
