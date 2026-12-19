// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "native_metal/resource_contract.h"
#include "NativeMetalV2FFI.h"
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
extern uint32_t IOServiceGetMatchingService(uint32_t mainPort, CFDictionaryRef matching);
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
#endif
int main(void) {
    uint32_t port = 0;
#ifdef __APPLE__
    port = IOServiceGetMatchingService(0, IOServiceMatching("IOAccelerator"));
    if (!port) port = IOServiceGetMatchingService(0, IOServiceMatching("PerseusAdreno630"));
#endif
    NmV2Device *dev = NULL;
    int32_t rc = nm_v2_device_create(port, &dev);
    if (rc != NM_V2_OK || !dev) { fprintf(stderr, "device_create=%d\n", rc); return 1; }
    NmV2DeviceInfo info; memset(&info, 0, sizeof(info));
    if ((rc = nm_v2_device_get_info(dev, &info)) != NM_V2_OK) return 2;
    printf("[nm-a630-smoke] chip=0x%08x gmem=%u cores=%u\n", info.chip_id, info.gmem_bytes, info.gpu_core_count);
    const uint32_t W = 128, H = 128; const uint64_t bytes = (uint64_t)W * H * 4;
    NmV2ResourceInfo rt; memset(&rt, 0, sizeof(rt));
    rc = nm_v2_resource_alloc(dev, NM_RES_TEXTURE_2D, bytes, 4096, NM_FMT_BGRA8_UNORM, W, H, W * 4, 0, &rt);
    if (rc != NM_V2_OK) return 3;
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
    if (nm_v2_batch_commit(dev, b, &fence) != NM_V2_OK) return 7;
    if (nm_v2_wait_fence(dev, fence, 2000000000ULL) != NM_V2_OK) return 8;
    NmV2TelemetrySnapshot tel; memset(&tel, 0, sizeof(tel));
    (void)nm_v2_device_get_telemetry(dev, &tel);
    printf("[nm-a630-smoke] fence=%llu sysmem=%llu gmem=%llu\n",
           (unsigned long long)fence, (unsigned long long)tel.sysmem_pass_count, (unsigned long long)tel.gmem_pass_count);
    if (rt.cpu_ptr) {
        const uint32_t *px = (const uint32_t *)rt.cpu_ptr;
        printf("[nm-a630-smoke] px[0]=0x%08x px[mid]=0x%08x\n", px[0], px[(H/2)*W + W/2]);
    }
    nm_v2_batch_destroy(b);
    nm_v2_resource_destroy(dev, rt.token_id, rt.token_generation, rt.token_kind, rt.token_flags);
    nm_v2_device_destroy(dev);
    printf("[nm-a630-smoke] PASS\n");
    return 0;
}
