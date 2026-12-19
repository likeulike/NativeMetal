// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include "native_metal/resource_contract.h"
#include "NativeMetalV2FFI.h"
#include <dlfcn.h>
static FILE *g_log1 = NULL, *g_log2 = NULL;
static void slog(const char *fmt, ...) {
    va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); fflush(stdout);
    if (g_log1) { va_start(a, fmt); vfprintf(g_log1, fmt, a); va_end(a); fflush(g_log1); fsync(fileno(g_log1)); }
    if (g_log2) { va_start(a, fmt); vfprintf(g_log2, fmt, a); va_end(a); fflush(g_log2); fsync(fileno(g_log2)); }
}
typedef void *(*MatchingFn)(const char *);
typedef uint32_t (*GetServiceFn)(uint32_t, void *);
static int run_smoke(const char *p1, const char *p2) {
    g_log1 = p1 ? fopen(p1, "w") : NULL;
    g_log2 = p2 ? fopen(p2, "w") : NULL;
    slog("[nm-a630-smoke] start pid=%d uid=%d log1=%d log2=%d\n", (int)getpid(), (int)getuid(), g_log1 != NULL, g_log2 != NULL);
    uint32_t port = 0;
#ifdef __APPLE__
    void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL);
    if (!iokit) iokit = dlopen("/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit", RTLD_NOW | RTLD_LOCAL);
    if (!iokit) { slog("[nm-a630-smoke] FAIL dlopen IOKit: %s\n", dlerror()); return 11; }
    MatchingFn matching = (MatchingFn)dlsym(iokit, "IOServiceMatching");
    GetServiceFn get_service = (GetServiceFn)dlsym(iokit, "IOServiceGetMatchingService");
    if (!matching || !get_service) { slog("[nm-a630-smoke] FAIL dlsym\n"); return 12; }
    const char *ns[] = {"IOAcceleratorES", "AGXAccelerator", "IOAccelerator", "NativeAdrenoGpu"};
    for (int t = 0; t < 120 && !port; ++t) {
        for (size_t i = 0; i < 4; ++i) {
            port = get_service(0, matching(ns[i]));
            if (port) { slog("[nm-a630-smoke] match %s port=0x%x t=%d\n", ns[i], port, t); break; }
        }
        if (!port) usleep(500000);
    }
    if (!port) { slog("[nm-a630-smoke] FAIL no accel\n"); return 10; }
#endif
    NmV2Device *dev = NULL;
    int32_t rc = nm_v2_device_create(port, &dev);
    if (rc != NM_V2_OK || !dev) { slog("device_create=%d\n", rc); return 1; }
    NmV2DeviceInfo info; memset(&info, 0, sizeof(info));
    if ((rc = nm_v2_device_get_info(dev, &info)) != NM_V2_OK) return 2;
    slog("[nm-a630-smoke] chip=0x%08x gmem=%u cores=%u\n", info.chip_id, info.gmem_bytes, info.gpu_core_count);
    const uint32_t W = 128, H = 128; const uint64_t bytes = (uint64_t)W * H * 4;
    NmV2ResourceInfo rt; memset(&rt, 0, sizeof(rt));
    rc = nm_v2_resource_alloc(dev, NM_RES_TEXTURE_2D, bytes, 4096, NM_FMT_BGRA8_UNORM, W, H, W * 4, 0, &rt);
    slog("alloc rc=%d tok=%llu cpu=%p gpu=0x%llx\n", rc, (unsigned long long)rt.token_id, rt.cpu_ptr, (unsigned long long)rt.gpu_va); if (rc != NM_V2_OK) return 3;
    if (rt.cpu_ptr) memset(rt.cpu_ptr, 0x11, (size_t)bytes);
    NmV2CommandBatch *b = NULL;
    if (nm_v2_batch_create(dev, &b) != NM_V2_OK || !b) return 4;
    NmV2RenderPassDesc rp; memset(&rp, 0, sizeof(rp));
    rp.render_width = W; rp.render_height = H; rp.sample_count = 1; rp.color_count = 1;
    rp.colors[0].token_id = rt.token_id; rp.colors[0].token_generation = rt.token_generation;
    rp.colors[0].token_kind = rt.token_kind; rp.colors[0].token_flags = rt.token_flags;
    rp.colors[0].load_action = 2; rp.colors[0].store_action = 1;
    rp.colors[0].clear_value[0] = 0.25f; rp.colors[0].clear_value[1] = 0.50f; rp.colors[0].clear_value[2] = 0.75f; rp.colors[0].clear_value[3] = 1.0f;
    if (nm_v2_batch_begin_render_pass(b, &rp) != NM_V2_OK) return 5;
    if (nm_v2_batch_end_render_pass(b) != NM_V2_OK) return 6;
    uint64_t fence = 0;
    if ((rc = nm_v2_batch_commit(dev, b, &fence)) != NM_V2_OK) { slog("commit rc=%d\n", rc); return 7; }
    if ((rc = nm_v2_wait_fence(dev, fence, 2000000000ULL)) != NM_V2_OK) { slog("wait rc=%d\n", rc); return 8; }
    NmV2TelemetrySnapshot tel; memset(&tel, 0, sizeof(tel));
    (void)nm_v2_device_get_telemetry(dev, &tel);
    slog("[nm-a630-smoke] fence=%llu sysmem=%llu gmem=%llu\n",
           (unsigned long long)fence, (unsigned long long)tel.sysmem_pass_count, (unsigned long long)tel.gmem_pass_count);
    if (rt.cpu_ptr) {
        const uint32_t *px = (const uint32_t *)rt.cpu_ptr;
        slog("[nm-a630-smoke] px[0]=0x%08x px[mid]=0x%08x\n", px[0], px[(H/2)*W + W/2]);
    }
    nm_v2_batch_destroy(b);
    nm_v2_resource_destroy(dev, rt.token_id, rt.token_generation, rt.token_kind, rt.token_flags);
    nm_v2_device_destroy(dev);
    slog("[nm-a630-smoke] PASS\n");
    return 0;
}

#ifdef NM_A630_SMOKE_BUNDLE
__attribute__((constructor))
static void nm_a630_smoke_bundle_init(void) {
    const char *prog = getprogname();
    if (!prog) prog = "unknown";
    if (strcmp(prog, "backboardd") == 0 || strcmp(prog, "chronod") == 0) {
        const char *tmp = getenv("TMPDIR");
        char p1[512] = {0}, p2[256] = {0};
        if (tmp && tmp[0]) snprintf(p1, sizeof(p1), "%s/nm-a630-smoke-%s.log", tmp, prog);
        snprintf(p2, sizeof(p2), "/private/var/tmp/nm-a630-smoke-%s.log", prog);
        (void)run_smoke(p1[0] ? p1 : NULL, p2);
    }
    (void)dlopen("/System/Library/Extensions/NativeAdrenoMetal.bundle/NativeAdrenoMetal.orig", RTLD_NOW | RTLD_GLOBAL);
}
#else
int main(void) {
    return run_smoke("/private/var/ngpu/nm-a630-smoke.log", "/private/var/tmp/nm-a630-smoke.log");
}
#endif
