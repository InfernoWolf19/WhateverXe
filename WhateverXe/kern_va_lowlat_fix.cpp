// Copyright (c) 2026. BSD-3-Clause.
#include "kern_va_lowlat_fix.hpp"
#include <Headers/kern_api.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IORegistryEntry.h>
#include <string.h>

namespace {
constexpr uint64_t kLowLatOffset = 0x1336c7ULL;

// AppleIntelTGLGraphicsVADriver + 0x1336c7..0x1336f6 (48 bytes):
// Reloads -0x28(%rbp)+0x2cb0 into %rcx/%rdx and writes it into 0x920(%rdx)+8
// and 0x910(%rcx)+8 without checking if 0x910 (PAK) is NULL in VDEnc-only mode.
constexpr uint8_t kLowLatFind[48] {
    0x48, 0x8b, 0x4d, 0xd8, 0x48, 0x81, 0xc1, 0xb0, 0x2c, 0x00, 0x00,
    0x48, 0x8b, 0x55, 0xd8, 0x48, 0x8b, 0xba, 0x20, 0x09, 0x00, 0x00,
    0x48, 0x89, 0x4f, 0x08, 0x48, 0x81, 0xc2, 0xb0, 0x2c, 0x00, 0x00,
    0x48, 0x8b, 0x4d, 0xd8, 0x48, 0x8b, 0xb9, 0x10, 0x09, 0x00, 0x00,
    0x48, 0x89, 0x57, 0x08
};

// In-place 48-byte replacement NULL-guarding both 0x920 and 0x910 + 5 NOPs.
constexpr uint8_t kLowLatReplace[48] {
    0x48, 0x8b, 0x4d, 0xd8, 0x48, 0x8d, 0x91, 0xb0, 0x2c, 0x00, 0x00,
    0x48, 0x8b, 0xb9, 0x20, 0x09, 0x00, 0x00, 0x48, 0x85, 0xff, 0x74, 0x04,
    0x48, 0x89, 0x57, 0x08,
    0x48, 0x8b, 0xb9, 0x10, 0x09, 0x00, 0x00, 0x48, 0x85, 0xff, 0x74, 0x04,
    0x48, 0x89, 0x57, 0x08,
    0x90, 0x90, 0x90, 0x90, 0x90
};

constexpr uint64_t kScaledCacheOffset = 0x274adULL;

// AppleIntelTGLGraphicsVADriver + 0x274ad..0x274c1 (21 bytes):
// Raises the downscaled DPB surface cache prune threshold (0x3c -> 0x000fffff)
// so 4-tile 60 fps Long-Term Reference frames are not evicted after 0.25s.
constexpr uint8_t kScaledCacheFind[21] {
    0x4d, 0x8d, 0xb4, 0x24, 0xf8, 0x0a, 0x00, 0x00,
    0x4c, 0x89, 0xf7,
    0xbe, 0x3c, 0x00, 0x00, 0x00,
    0xe8, 0xc0, 0x28, 0xfe, 0xff
};

constexpr uint8_t kScaledCacheReplace[21] {
    0x4d, 0x8d, 0xb4, 0x24, 0xf8, 0x0a, 0x00, 0x00,
    0x4c, 0x89, 0xf7,
    0xbe, 0xff, 0xff, 0x0f, 0x00,
    0xe8, 0xc0, 0x28, 0xfe, 0xff
};

using ValidateRangeFn = boolean_t (*)(void *, void *, uint64_t, const void *, size_t, unsigned *);
using ValidatePageFn = void (*)(void *, void *, uint64_t, const void *, int *, int *, int *);

ValidateRangeFn origValidateRange {};
ValidatePageFn origValidatePage {};

inline void applyPatch(uint64_t baseOffset, const void *data, size_t size,
                       uint64_t targetOffset, const uint8_t *find, const uint8_t *replace, size_t len) {
    if (!data || baseOffset > targetOffset || size < len) return;
    const uint64_t delta = targetOffset - baseOffset;
    if (delta > size - len) return;
    auto *dst = reinterpret_cast<uint8_t *>(const_cast<void *>(data)) + delta;
    if (memcmp(dst, find, len) == 0) {
        memcpy(dst, replace, len);
    }
}

inline void patchBuffer(uint64_t baseOffset, const void *data, size_t size) {
    applyPatch(baseOffset, data, size, kLowLatOffset, kLowLatFind, kLowLatReplace, sizeof(kLowLatFind));
    applyPatch(baseOffset, data, size, kScaledCacheOffset, kScaledCacheFind, kScaledCacheReplace, sizeof(kScaledCacheFind));
}

boolean_t wrapValidateRange(void *vp, void *pager, uint64_t offset, const void *data, size_t dsize, unsigned *tainted) {
    const boolean_t ok = origValidateRange(vp, pager, offset, data, dsize, tainted);
    if (ok) patchBuffer(offset, data, dsize);
    return ok;
}

void wrapValidatePage(void *vp, void *pager, uint64_t offset, const void *data, int *validated, int *tainted, int *nx) {
    origValidatePage(vp, pager, offset, data, validated, tainted, nx);
    if (validated && *validated) patchBuffer(offset, data, 4096);
}
} // namespace

void XeVALowLatFix::processKernel(KernelPatcher &patcher) {
    if (getKernelVersion() != KernelVersion::Tahoe) {
        IORegistryEntry::getRegistryRoot()->setProperty("WhateverXeVALowLatFixReady", false);
        return;
    }
    KernelPatcher::RouteRequest routes[] {
        {"_cs_validate_range", wrapValidateRange, origValidateRange},
        {"_cs_validate_page", wrapValidatePage, origValidatePage}
    };
    const bool routed = patcher.routeMultiple(KernelPatcher::KernelID, routes, arrsize(routes), 0, 0);
    patcher.clearError();
    IORegistryEntry::getRegistryRoot()->setProperty("WhateverXeVALowLatFixReady", routed);
    SYSLOG("wex", "VA low-latency fix ready=%d", routed);
}
