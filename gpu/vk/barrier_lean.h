// (2026-12-22, TURBO5 / GB1) RX_VK_BARRIER_LEAN: what a barrier asks of the console's driver. The rules alone, no Vulkan calls
// (_tools/tests/barrier_lean_test.cpp).
//
// The renderer's barriers are memory barriers over everything (380-640 a frame in the open field). PS5_Mesa's RADV (0f86253f,
// radv_cmd_buffer.c) turns each into a wait for the shaders, a flush of the colour and depth caches, new shader caches, and, for any
// write in the source's access mask, RADV_CMD_FLAG_INV_L2: the GPU's whole 4 MB L2 cache written back and thrown away
// (radv_src_access_flush: a barrier that names no image could be about one whose colour and depth caches do not go through
// L2, "it often devolves to just VRAM/GTT"). So everything after each barrier came from memory again: shaders, descriptors, vertices, textures.
// None of it is needed here: this GPU's colour and depth caches do go through L2 (16 L2 slices for 16 render backends:
// can_skip_buffer_l2_flushes; every single-sampled image: radv_image_is_l2_coherent), and should an image that does not be drawn to,
// the driver has noted it (rb_noncoherent_dirty) and adds the L2 flush from the destination's side. The driver's own compute passes
// (radv_gs_compute_run_passes) are ordered the same way, without it.
//
// So a barrier's source is given no access: the same waits, the same colour/depth flushes and new shader caches (the
// destination's side of radv_dst_access_flush), and L2 stays. What still writes L2 back, as before:
//  - the first barrier in a command buffer, and the first after a copy, a fill, an update or a marker (memory the command
//    processor may write beside L2),
//  - every barrier towards the host, and the end of every recording (vk_texture.cpp full_barrier's keep),
//  - the end of every submission (radv_ps5_completion_words: 0x30c), which is what makes the GPU's results the CPU's.
// 2 (the default with RX_VK_TURBO=1 on the console): and a barrier with nothing drawn, cleared or copied since the last one (one compute
// pass after another) leaves the colour and depth caches alone, which that one left clean. 1: L2 alone. 0: as before
#pragma once

#include <cstdint>

#include <vulkan/vulkan.h>

namespace mkwvk::barrier_lean {

/// What was recorded into a command buffer since its last whole barrier (one from every stage with every write)
struct Since {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    bool memory = true;    // memory written by a copy, a fill, an update: L2 is written back and dropped at the next one
    bool targets = true;   // colour or depth written: their caches are flushed at the next one
};

/// The command buffers a thread records at once (a recording's and its uploads'); one not seen lately starts with both set
struct Slots {
    static constexpr uint32_t kSlots = 4;
    Since e[kSlots];
    uint32_t next = 0;
    int64_t n = 0, kept_l2 = 0, no_l2 = 0, no_rb = 0;   // (counts: barriers seen, those that kept the L2 flush, went without, without the colour and depth ones too)
    bool last_lean = false;                              // (the last whole barrier left L2 alone)

    Since& of(VkCommandBuffer cmd) {
        for (Since& s : e)
            if (s.cmd == cmd) return s;
        Since& s = e[next++ % kSlots];
        s = Since{};
        s.cmd = cmd;
        return s;
    }
    void begin() {   // (a new recording: its command buffers start afresh, whatever their handles held)
        for (Since& s : e) s = Since{};
        last_lean = false;
    }
};

constexpr VkAccessFlags2 kShaderWrites = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
constexpr VkAccessFlags2 kTargetReads = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
/// VK_ACCESS_2_MEMORY_READ_BIT without the colour and depth caches' part
constexpr VkAccessFlags2 kReadsButTargets = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                                            VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT |
                                            VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;

struct Masks {
    VkAccessFlags2 src, dst;
    bool changed;
};

inline bool whole(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src) {
    return (src_stages & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) && (src & VK_ACCESS_2_MEMORY_WRITE_BIT);
}

/// A memory (or buffer) barrier's access masks as this driver should be given them
inline Masks masks(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src, VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst, int mode,
                   const Since& s) {
    const Masks as_is{src, dst, false};
    if (!mode || !src || s.memory) return as_is;
    if ((dst_stages & VK_PIPELINE_STAGE_2_HOST_BIT) || (dst & (VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT))) return as_is;
    if (src & ~(kShaderWrites | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT))
        return as_is;   // (a copy's, the host's: said on purpose)
    Masks m{VK_ACCESS_2_NONE, dst, true};
    if (mode >= 2 && !s.targets) {   // (nothing of theirs since they were last flushed)
        if (dst & VK_ACCESS_2_MEMORY_READ_BIT) m.dst = (dst & ~(VkAccessFlags2)VK_ACCESS_2_MEMORY_READ_BIT) | kReadsButTargets;
        m.dst &= ~kTargetReads;
        return m;
    }
    // (the source's half of the flush, which goes with its access: asked for from the destination's side)
    if (src & (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)) m.dst |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    if (src & (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)) m.dst |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    return m;
}

/// A dependency with its masks made lean, on the caller's stack
struct Lean {
    static constexpr uint32_t kMost = 4;
    VkDependencyInfo info;
    VkMemoryBarrier2 mem[kMost];
    VkBufferMemoryBarrier2 buf[kMost];
};

/// The dependency to record: d itself, or l made from it. What the barrier settles is noted in the slots
inline const VkDependencyInfo* lean(const VkDependencyInfo* d, int mode, VkCommandBuffer cmd, Slots& slots, Lean& l) {
    Since& s = slots.of(cmd);
    slots.n++;
    bool settles = false, meta = false, changed = false, rb_left = false;
    for (uint32_t i = 0; i < d->memoryBarrierCount; i++) settles |= whole(d->pMemoryBarriers[i].srcStageMask, d->pMemoryBarriers[i].srcAccessMask);
    // (a layout's change may have the driver clear or expand an image's metadata, with draws or dispatches of its own)
    for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) meta |= d->pImageMemoryBarriers[i].oldLayout != d->pImageMemoryBarriers[i].newLayout;
    const uint32_t nm = d->memoryBarrierCount, nb = d->bufferMemoryBarrierCount;
    const VkDependencyInfo* out = d;
    if (mode && nm + nb && nm <= Lean::kMost && nb <= Lean::kMost && !d->pNext) {
        l.info = *d;
        for (uint32_t i = 0; i < nm; i++) {
            VkMemoryBarrier2& b = l.mem[i] = d->pMemoryBarriers[i];
            const Masks m = masks(b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask, mode, s);
            rb_left |= m.changed && mode >= 2 && !s.targets;
            b.srcAccessMask = m.src, b.dstAccessMask = m.dst, changed |= m.changed;
        }
        for (uint32_t i = 0; i < nb; i++) {
            VkBufferMemoryBarrier2& b = l.buf[i] = d->pBufferMemoryBarriers[i];
            const Masks m = masks(b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask, mode, s);
            b.srcAccessMask = m.src, b.dstAccessMask = m.dst, changed |= m.changed;
        }
        l.info.pMemoryBarriers = l.mem, l.info.pBufferMemoryBarriers = l.buf;
        if (changed) out = &l.info;
    }
    (changed ? slots.no_l2 : slots.kept_l2)++;
    slots.no_rb += rb_left;
    if (settles) s.memory = false, s.targets = false, slots.last_lean = changed;
    if (meta) s.targets = true;
    return out;
}

} // namespace mkwvk::barrier_lean
