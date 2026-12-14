/*
 * NullMoth NVIDIA driver for macOS — nitro-perf per-pass optimal shadow for linear attachments
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure C header shared by plugin/nvmtl_vk.c, plugin/NVMTLObjects.m, and host test tools/test_linshadow.c.
 *
 * Root cause (verified in Mesa 26.3 nvk_cmd_draw.c:nvk_rendering_linear):
 *   NVK renders directly to a linear image (LAYOUT_PITCH) ONLY when:
 *     - the pass has NO depth/stencil attachment,
 *     - every present color attachment is linear (NIL_GOB_TYPE_LINEAR), and
 *     - every linear attachment's GPU address and row stride are 128-byte aligned.
 *   Whenever ANY of those fail (e.g., macOS 64B-padded IOSurfaces with bytesPerRow % 128 == 64,
 *   or any pass with depth/stencil), NVK redirects rendering into an internal linear_tiled_shadows[]
 *   image while VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT still reads the stale linear planes[] — causing
 *   12x12 transparent 4-corner cutouts in AppKit/CoreAnimation rounded windows.
 *
 * Fix:
 *   - When NVK renders directly to linear (e.g., WindowServer 1920x1080 BGRA8 pitch=7680 no-depth),
 *     native INPUT_ATTACHMENT reads the live linear target directly with ZERO shadow, ZERO copies,
 *     and ZERO render-pass restarts.
 *   - When NVK would divert to linear_tiled_shadows[], attach ONE pooled VK_IMAGE_TILING_OPTIMAL
 *     shadow image for the entire render pass (1 pre-copy if LOAD, 0 if CLEAR, 1 post-copy on
 *     endEncoding if stored). All [[color(n)]] framebuffer-fetch draws execute natively in-pass
 *     with ZERO per-draw render-pass restarts and ZERO per-draw meta copies.
 */
#ifndef NVMTL_LINSHADOW_H
#define NVMTL_LINSHADOW_H

#include <stddef.h>
#include <stdint.h>

/* Exact mirror of Mesa NVK's nvk_image_plane_aligned_for_linear_attachment():
 * GPU address and row stride must both be multiples of 128 bytes.
 * Base Vulkan device-memory allocations are page-aligned (>= 4096 B), so checking
 * bind_off (b->moff + offset) & 127 and row_pitch & 127 is exact. */
static inline int nvmtl_linshadow_is_aligned128(uint64_t bind_off, size_t row_pitch)
{
    return row_pitch > 0 && ((bind_off & 127ull) == 0) && ((row_pitch & 127u) == 0);
}

/* Exact mirror of Mesa NVK's nvk_rendering_linear():
 * Returns 1 iff NVK will render directly into linear image->planes[] (no linear_tiled_shadows[]). */
static inline int nvmtl_linshadow_nvk_direct_linear(uint32_t linear_mask, uint32_t aligned128_mask,
                                                    uint32_t present_mask, int has_ds)
{
    if (has_ds || !present_mask || !linear_mask) return 0;
    if ((present_mask & ~linear_mask) != 0) return 0;      /* mixed linear + optimal attachments */
    if ((linear_mask & ~aligned128_mask) != 0) return 0;   /* misaligned pitch or address */
    return 1;
}

/* Returns bitmask of linear color attachments that should be backed by a per-pass optimal shadow.
 * Needed whenever NVK would divert to linear_tiled_shadows[] (even when fbfetch_on == 0!),
 * because Core Animation's rounded-corner shader (Tbds) self-samples col0 via setFragmentTexture:col0
 * inside the same render pass — reading stale linear planes[] if NVK diverted writes to tiled shadows. */
static inline uint32_t nvmtl_linshadow_needed_mask(uint32_t linear_mask, uint32_t aligned128_mask,
                                                   uint32_t present_mask, uint32_t eligible_mask,
                                                   int has_ds, int fbfetch_on, int linshadow_on)
{
    (void)fbfetch_on;
    if (!linshadow_on || !linear_mask) return 0;
    if (nvmtl_linshadow_nvk_direct_linear(linear_mask, aligned128_mask, present_mask, has_ds)) return 0;
    return linear_mask & eligible_mask;
}

/* Returns bitmask of remaining linear color attachments that still need per-draw nvmtlSurfaceFetchRestart
 * (when NVK uses linear_tiled_shadows[] AND the attachment is not covered by a per-pass shadow —
 * needed for both [[color(n)]] framebuffer fetch and in-pass self-sampling via setFragmentTexture:). */
static inline uint32_t nvmtl_linshadow_fallback_mask(uint32_t linear_mask, uint32_t aligned128_mask,
                                                     uint32_t present_mask, uint32_t shadow_mask,
                                                     int has_ds, int fbfetch_on)
{
    (void)fbfetch_on;
    if (!linear_mask) return 0;
    if (nvmtl_linshadow_nvk_direct_linear(linear_mask, aligned128_mask, present_mask, has_ds)) return 0;
    return linear_mask & ~shadow_mask;
}

#endif /* NVMTL_LINSHADOW_H */
