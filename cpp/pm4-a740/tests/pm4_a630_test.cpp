// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "native_metal/command_batch.h"
#include "pm4_a740/ib_writer.hpp"

namespace {

NmResourceDescriptor make_res(uint64_t id, uint16_t kind, uint64_t va, uint64_t sz,
                              uint64_t gen, uint16_t fmt = NM_FMT_NONE,
                              uint32_t w = 0, uint32_t h = 0, uint32_t stride = 0) {
    NmResourceDescriptor d{};
    d.token.id = id; d.token.generation = 1; d.token.kind = kind;
    d.gpu_addr.va = va; d.gpu_addr.address_space_generation = gen;
    d.gpu_addr.size_bytes = sz; d.gpu_addr.align_bytes = 4096;
    d.visibility.coherency_mode = NM_COHERENCY_OWNED_COHERENT;
    d.visibility.cpu_access_mask = 3; d.visibility.gpu_access_mask = 3;
    d.layout = NM_LAYOUT_LINEAR; d.pixel_format = fmt;
    d.width = w; d.height = h; d.stride_bytes = stride;
    return d;
}

std::vector<uint8_t> build_batch(uint64_t gen,
                                 const std::vector<NmCommandRecord> &cmds,
                                 const std::vector<NmResourceDescriptor> &ress,
                                 const std::vector<NmRelocEntry> &rels, const std::vector<uint8_t> &pl = {}) {
    NmCommandBatchHeader hdr{};
    hdr.magic = NM_COMMAND_BATCH_MAGIC;
    hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
    hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
    hdr.header_bytes = sizeof(NmCommandBatchHeader);
    hdr.feature_bits = 1;
    hdr.backend_kind = NM_BACKEND_LINUX_MSM;
    hdr.flags = NM_BATCH_FLAG_RELEASE_NO_SAMPLING;
    hdr.address_space_generation = gen;
    hdr.batch_id = 630;
    hdr.command_count = static_cast<uint32_t>(cmds.size());
    hdr.resource_count = static_cast<uint32_t>(ress.size());
    hdr.reloc_count = static_cast<uint32_t>(rels.size());
    uint32_t off = sizeof(NmCommandBatchHeader);
    hdr.commands_offset = off; hdr.commands_bytes = hdr.command_count * static_cast<uint32_t>(sizeof(NmCommandRecord)); off += hdr.commands_bytes;
    hdr.resources_offset = off; hdr.resources_bytes = hdr.resource_count * static_cast<uint32_t>(sizeof(NmResourceDescriptor)); off += hdr.resources_bytes;
    hdr.relocs_offset = off; hdr.relocs_bytes = hdr.reloc_count * static_cast<uint32_t>(sizeof(NmRelocEntry)); off += hdr.relocs_bytes;
    hdr.fences_offset = off; hdr.payload_offset = off; hdr.payload_bytes = static_cast<uint32_t>(pl.size()); off += hdr.payload_bytes; hdr.total_bytes = off;
    std::vector<uint8_t> out(off, 0);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (!cmds.empty()) std::memcpy(out.data() + hdr.commands_offset, cmds.data(), hdr.commands_bytes);
    if (!ress.empty()) std::memcpy(out.data() + hdr.resources_offset, ress.data(), hdr.resources_bytes);
    if (!rels.empty()) std::memcpy(out.data() + hdr.relocs_offset, rels.data(), hdr.relocs_bytes);
    if (!pl.empty()) std::memcpy(out.data() + hdr.payload_offset, pl.data(), hdr.payload_bytes);
    uint32_t crc = nm_command_batch_compute_checksum(out.data(), out.size());
    std::memcpy(out.data() + offsetof(NmCommandBatchHeader, checksum), &crc, sizeof(crc));
    return out;
}
struct A630ScanStats {
    uint32_t pkt4 = 0, pkt7 = 0, events = 0, exec_cs = 0, mem2mem = 0, blits = 0, draws = 0;
    bool saw_nd0 = false, saw_kgx = false, saw_upd = false, saw_a2d_out = false, saw_vs_cfg = false, saw_ps_cfg = false;
};

A630ScanStats verify_a630_stream_clean(const std::vector<uint32_t> &words) {
    A630ScanStats st{};
    for (size_t i = 0; i < words.size();) {
        const uint32_t hdr = words[i++], type = hdr >> 28u;
        assert(type == 4u || type == 7u);
        if (type == 4u) {
            const uint32_t base = (hdr >> 8u) & 0x3FFFFu, cnt = hdr & 0x7Fu;
            assert(i + cnt <= words.size()); st.pkt4++;
            for (uint32_t k = 0; k < cnt; ++k) {
                const uint32_t reg = base + k;
                assert(reg != REG_A7XX_SP_CS_VGS_CNTL && reg != REG_A7XX_SP_CS_NDRANGE_7 &&
                       reg != REG_A7XX_TPL1_A2D_BLT_CNTL && reg != REG_A7XX_SP_RENDER_CNTL &&
                       reg != REG_A7XX_GRAS_SU_RENDER_CNTL && reg != REG_A7XX_RB_CCU_CACHE_CNTL &&
                       reg != REG_A7XX_VPC_PC_CNTL && reg != REG_A7XX_SP_PS_CNTL_1 &&
                       reg != REG_A7XX_RB_BUFFER_CNTL);
                if (reg == REG_A6XX_SP_CS_NDRANGE_0) st.saw_nd0 = true;
                if (reg == REG_A6XX_SP_CS_KERNEL_GROUP_X) st.saw_kgx = true;
                if (reg == REG_A6XX_SP_UPDATE_CNTL) st.saw_upd = true;
                if (reg == REG_A6XX_SP_A2D_OUTPUT_INFO) st.saw_a2d_out = true;
                if (reg == REG_A6XX_SP_VS_CONST_CONFIG) st.saw_vs_cfg = true;
                if (reg == REG_A6XX_SP_PS_CONST_CONFIG) st.saw_ps_cfg = true;
            }
            i += cnt;
        } else {
            const uint32_t op = (hdr >> 16u) & 0x7Fu, cnt = hdr & 0x7FFFu;
            assert(i + cnt <= words.size()); st.pkt7++;
            assert(op != CP_THREAD_CONTROL && op != CP_BV_BR_COUNT_OPS &&
                   op != CP_WAIT_TIMESTAMP && op != CP_CCHE_INVALIDATE);
            if (op == CP_EVENT_WRITE) {
                assert(cnt >= 1u);
                const uint32_t w0 = words[i], ev = w0 & 0xFFu;
                assert((w0 & 0x000FFF00u) == 0u);
                assert(ev != CACHE_FLUSH7 && ev != CACHE_INVALIDATE7 &&
                       ev != CCU_CLEAN_COLOR && ev != CCU_CLEAN_DEPTH);
                st.events++;
            } else if (op == CP_EXEC_CS) st.exec_cs++;
            else if (op == CP_BLIT) st.blits++;
            else if (op == CP_DRAW_INDX_OFFSET) st.draws++;
            else if (op == CP_MEM_TO_MEM) st.mem2mem++;
            else if (op == CP_CONTEXT_REG_BUNCH) {
                for (uint32_t k = 0; k + 1u < cnt; k += 2u) {
                    const uint32_t reg = words[i + k];
                    assert(reg != REG_A7XX_SP_CS_VGS_CNTL && reg != REG_A7XX_SP_CS_NDRANGE_7);
                    assert(reg != REG_A7XX_TPL1_A2D_BLT_CNTL && reg != REG_A7XX_SP_RENDER_CNTL &&
                           reg != REG_A7XX_GRAS_SU_RENDER_CNTL && reg != REG_A7XX_RB_CCU_CACHE_CNTL &&
                           reg != REG_A7XX_VPC_PC_CNTL && reg != REG_A7XX_SP_PS_CNTL_1 &&
                           reg != REG_A7XX_RB_BUFFER_CNTL);
                    if (reg == REG_A6XX_SP_CS_NDRANGE_0) st.saw_nd0 = true;
                    if (reg == REG_A6XX_SP_CS_KERNEL_GROUP_X) st.saw_kgx = true;
                    if (reg == REG_A6XX_SP_UPDATE_CNTL) st.saw_upd = true;
                    if (reg == REG_A6XX_SP_A2D_OUTPUT_INFO) st.saw_a2d_out = true;
                    if (reg == REG_A6XX_SP_VS_CONST_CONFIG) st.saw_vs_cfg = true;
                    if (reg == REG_A6XX_SP_PS_CONST_CONFIG) st.saw_ps_cfg = true;
                }
            }
            i += cnt;
        }
    }
    return st;
}

void test_a630_scanout() {
    constexpr uint64_t gen = 1, base = 0x100100000ULL;
    nm::pm4::IbLimits limits{}; limits.chip_id = NM_ADRENO630_CHIP_ID;
    auto surface = make_res(1, NM_RES_EXTERNAL_IOSURFACE, base, 1125u * 2436u * 4u, gen,
                            NM_FMT_BGRA8_UNORM, 1125, 2436, 1125 * 4);
    surface.visibility.capability_flags = NM_VIS_SCANOUT_COMPATIBLE;
    NmCommandRecord p{}; p.opcode = NM_CMD_PRESENT_SCANOUT;
    p.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; p.resource_count = 1;
    p.inline_args[0] = base; p.inline_args[1] = 1125; p.inline_args[2] = 2436;
    p.inline_args[3] = 1125 * 4; p.inline_args[4] = NM_FMT_BGRA8_UNORM;
    auto blob = build_batch(gen, {p}, {surface}, {{0, 0, 0, base, 1, 0}});
    nm::pm4::SegmentedBatch out;
    auto rc = nm::pm4::emit_command_batch(blob.data(), blob.size(), gen, limits, out);
    if (rc != NM_EMIT_OK) { std::fprintf(stderr, "emit failed rc=%d\n", int(rc)); }
    assert(rc == NM_EMIT_OK);
    auto st = verify_a630_stream_clean(out.words);
    assert(st.events >= 2u);
    std::printf("PASS: A630 scanout (%zu words, %u Gen6 events, 0 Gen7 opcodes)\n", out.words.size(), st.events);
}
void test_a630_compute_and_copy() {
    constexpr uint64_t gen = 1;
    nm::pm4::IbLimits limits{}; limits.chip_id = NM_ADRENO630_CHIP_ID;
    auto sh = make_res(10, NM_RES_SHADER_BINARY, 0x100200000ULL, 4096, gen);
    auto bl = make_res(11, NM_RES_BUFFER, 0x100210000ULL, 4096, gen);
    auto s0 = make_res(12, NM_RES_BUFFER, 0x100220000ULL, 4096, gen);
    auto d0 = make_res(13, NM_RES_BUFFER, 0x100230000ULL, 4096, gen);

    NmCommandRecord bind{}; bind.opcode = NM_CMD_BIND_COMPUTE_PIPELINE;
    bind.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; bind.resource_start = 0; bind.resource_count = 1;
    bind.inline_args[0] = sh.gpu_addr.va; bind.inline_args[1] = 4; bind.inline_args[2] = 8;
    bind.inline_args[3] = 2; bind.inline_args[4] = 1;

    NmCommandRecord disp{}; disp.opcode = NM_CMD_DISPATCH_COMPUTE;
    disp.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; disp.resource_start = 1; disp.resource_count = 1;
    disp.inline_args[0] = 4ULL | (1ULL << 32); disp.inline_args[1] = 1ULL;
    disp.inline_args[2] = 64ULL | (1ULL << 32); disp.inline_args[3] = 1ULL;
    disp.inline_args[4] = bl.gpu_addr.va;

    NmCommandRecord bar{}; bar.opcode = NM_CMD_BARRIER;
    bar.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT | NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
    bar.inline_args[0] = NM_STAGE_COMPUTE; bar.inline_args[1] = NM_STAGE_BLIT;

    NmCommandRecord cpy{}; cpy.opcode = NM_CMD_BLIT_COPY_BUFFER;
    cpy.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; cpy.resource_start = 2; cpy.resource_count = 2;
    cpy.inline_args[0] = s0.gpu_addr.va; cpy.inline_args[1] = d0.gpu_addr.va; cpy.inline_args[2] = 256;

    std::vector<NmRelocEntry> rels = {
        {0, 0, 0, sh.gpu_addr.va, 4, 0}, {1, 1, 0, bl.gpu_addr.va, 1, 0},
        {3, 2, 0, s0.gpu_addr.va, 1, 0}, {3, 3, 0, d0.gpu_addr.va, 2, 0},
    };
    auto blob = build_batch(gen, {bind, disp, bar, cpy}, {sh, bl, s0, d0}, rels);
    nm::pm4::SegmentedBatch out;
    auto rc = nm::pm4::emit_command_batch(blob.data(), blob.size(), gen, limits, out);
    if (rc != NM_EMIT_OK) { std::fprintf(stderr, "emit failed rc=%d\n", int(rc)); }
    assert(rc == NM_EMIT_OK);
    auto st = verify_a630_stream_clean(out.words);
    assert(st.exec_cs == 1u && st.saw_nd0 && st.saw_kgx && st.saw_upd);
    std::printf("PASS: A630 compute+barrier+copy (%zu words, %u CP_EXEC_CS, %u CP_MEM_TO_MEM, 0 Gen7 opcodes)\n",
                out.words.size(), st.exec_cs, st.mem2mem);
}

void test_a630_rejects_gen7_guard() {
    nm::pm4::IbLimits limits{}; limits.chip_id = NM_ADRENO630_CHIP_ID;
    nm::pm4::IbWriter w(limits);
    uint32_t dummy = 0;
    assert(w.emit_pkt7(CP_THREAD_CONTROL, &dummy, 1) != NM_EMIT_OK);
    std::printf("PASS: A630 strict Gen6 guard rejects CP_THREAD_CONTROL\n");
}


void test_a630_a2d_blit() {
    constexpr uint64_t gen = 1;
    nm::pm4::IbLimits limits{}; limits.chip_id = NM_ADRENO630_CHIP_ID;
    auto tex = make_res(20, NM_RES_TEXTURE_2D, 0x100300000ULL, 64u * 64u * 4u, gen, NM_FMT_BGRA8_UNORM, 64, 64, 256);
    NmCommandRecord clr{}; clr.opcode = NM_CMD_BLIT_CLEAR_TEXTURE;
    clr.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; clr.resource_start = 0; clr.resource_count = 1;
    clr.inline_args[0] = tex.gpu_addr.va;
    clr.inline_args[1] = 64ULL | (64ULL << 32u);
    clr.inline_args[2] = 256ULL | (static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) << 32u) | (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 48u);
    clr.inline_args[3] = 0x3F800000ULL;
    auto blob = build_batch(gen, {clr}, {tex}, {});
    nm::pm4::SegmentedBatch out;
    assert(nm::pm4::emit_command_batch(blob.data(), blob.size(), gen, limits, out) == NM_EMIT_OK);
    auto st = verify_a630_stream_clean(out.words);
    assert(st.blits == 1u && st.saw_a2d_out);
    std::printf("PASS: A630 A2D clear texture (%zu words, %u CP_BLIT, A6XX SP_A2D_OUTPUT_INFO, 0 Gen7)\n", out.words.size(), st.blits);
}


void test_a630_sysmem_3d_triangle() {
    constexpr uint64_t gen = 1;
    nm::pm4::IbLimits limits{}; limits.chip_id = NM_ADRENO630_CHIP_ID;
    auto rt = make_res(30, NM_RES_TEXTURE_2D, 0x100400000ULL, 128u * 128u * 4u, gen, NM_FMT_BGRA8_UNORM, 128, 128, 512);
    auto vs = make_res(31, NM_RES_SHADER_BINARY, 0x100500000ULL, 4096, gen);
    auto fs = make_res(32, NM_RES_SHADER_BINARY, 0x100510000ULL, 4096, gen);
    NmRenderPassBeginPayload rp{};
    rp.render_width = 128; rp.render_height = 128; rp.color_count = 1; rp.sample_count = 1;
    rp.render_mode = NM_RENDER_MODE_SYSMEM;
    rp.colors[0].va = rt.gpu_addr.va; rp.colors[0].size_bytes = rt.gpu_addr.size_bytes;
    rp.colors[0].width = 128; rp.colors[0].height = 128; rp.colors[0].stride_bytes = 512;
    rp.colors[0].pixel_format = NM_FMT_BGRA8_UNORM; rp.colors[0].layout = NM_LAYOUT_LINEAR;
    rp.colors[0].load_action = NM_LOAD_ACTION_CLEAR; rp.colors[0].store_action = NM_STORE_ACTION_STORE;
    NmRenderPipelinePayload pso{};
    pso.vs_va = vs.gpu_addr.va; pso.vs_instrlen = 1; pso.vs_constlen_vec4s = 4; pso.vs_full_regs = 4;
    pso.fs_va = fs.gpu_addr.va; pso.fs_instrlen = 1; pso.fs_constlen_vec4s = 4; pso.fs_full_regs = 4;
    pso.mrt0_format = NM_FMT_BGRA8_UNORM; pso.color_write_mask = 0xFu; pso.sample_count = 1;
    pso.vs_out_count = 1; pso.pos_loc = 0; pso.vfd_vertex_regid = 0xFCu; pso.vfd_instance_regid = 0xFCu;
    pso.ps_ij_persp_pixel_regid = 0xFCu; pso.ps_output_regid = 0;
    std::vector<uint8_t> pl(sizeof(rp) + sizeof(pso));
    std::memcpy(pl.data(), &rp, sizeof(rp)); std::memcpy(pl.data() + sizeof(rp), &pso, sizeof(pso));
    NmCommandRecord bp{}; bp.opcode = NM_CMD_BEGIN_PASS; bp.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS;
    bp.pass_id = 1; bp.resource_start = 0; bp.resource_count = 1; bp.payload_offset = 0; bp.payload_bytes = sizeof(rp);
    bp.inline_args[0] = 1; bp.inline_args[1] = 1;
    NmCommandRecord bindp{}; bindp.opcode = NM_CMD_BIND_RENDER_PIPELINE; bindp.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS;
    bindp.pass_id = 1; bindp.resource_start = 1; bindp.resource_count = 2; bindp.payload_offset = sizeof(rp); bindp.payload_bytes = sizeof(pso);
    NmCommandRecord draw{}; draw.opcode = NM_CMD_DRAW_PRIMITIVES; draw.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS;
    draw.pass_id = 1; draw.inline_args[0] = NM_PRIM_TRIANGLE_LIST; draw.inline_args[1] = 3ULL << 32u; draw.inline_args[2] = 1;
    NmCommandRecord ep{}; ep.opcode = NM_CMD_END_PASS; ep.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT; ep.pass_id = 1; ep.inline_args[0] = 1;
    auto blob = build_batch(gen, {bp, bindp, draw, ep}, {rt, vs, fs}, {}, pl);
    nm::pm4::SegmentedBatch out;
    auto rc = nm::pm4::emit_command_batch(blob.data(), blob.size(), gen, limits, out);
    if (rc != NM_EMIT_OK) { nm::pm4::IbLimits l7{}; l7.chip_id = NM_ADRENO740_CHIP_ID; nm::pm4::SegmentedBatch o7; auto rc7 = nm::pm4::emit_command_batch(blob.data(), blob.size(), gen, l7, o7); std::fprintf(stderr, "3D sysmem failed rc=%d (a740 rc=%d)\n", int(rc), int(rc7)); }
    assert(rc == NM_EMIT_OK);
    auto st = verify_a630_stream_clean(out.words);
    assert(st.draws == 1u && st.saw_vs_cfg && st.saw_ps_cfg);
    std::printf("PASS: A630 SYSMEM 3D triangle (%zu words, %u CP_DRAW_INDX_OFFSET, A6XX VS/PS cfg, 0 Gen7)\n", out.words.size(), st.draws);
}

} // namespace

int main() {
    test_a630_scanout();
    test_a630_compute_and_copy();
    test_a630_a2d_blit();
    test_a630_sysmem_3d_triangle();
    test_a630_rejects_gen7_guard();
    std::printf("ALL A630 PM4 M1C TESTS PASSED!\n");
    return 0;
}
