/*
 * NullMoth NVIDIA driver for macOS — nitro-perf zero-leak fetch_copy pool & scissor clipping
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure C header shared by plugin/nvmtl_vk.c and host unit test tools/test_fetch_copy_pool.c.
 *
 * Fixes the upstream NVMTL_FETCH_COPY VRAM/RAM leak and bandwidth bottleneck in WindowServer:
 *  1. Per-CB reuse: inside one command buffer on a single graphics queue, a draw reads its
 *     scratch image inside its render pass, the pass ends, a FRAGMENT_SHADER -> TRANSFER
 *     barrier retires that read, and the next fetch draw safely overwrites the SAME scratch
 *     image. One command buffer therefore holds at most 1 scratch image per (fmt, w, h) per
 *     simultaneously-read attachment slot instead of 1 per draw call.
 *  2. Hard pool cap + zero-leak transient cleanup: the global pool is bounded by both entry
 *     count (NVMTL_FCOPY_POOL_CAP = 32) and total bytes (NVMTL_FCOPY_POOL_MAX_BYTES = 128 MiB).
 *     Any entry that cannot fit in the pool stays transient (pooled = 0) and is destroyed on
 *     command-buffer retirement instead of being dropped and leaked forever.
 *  3. Scissor-clipped copy: nvmtl_spirv_fetch_to_texture() reads OpImageFetch at FragCoord.xy
 *     only, and rasterization never shades outside the active scissor rect, so copying only
 *     the clamped scissor box is bit-exact and cuts 12x12 corner quads from 8.3 MB to 576 B.
 *  4. Descriptor set cache hit check: reuses the CB's fetch_copy VkDescriptorSet across draws
 *     when the mask and bound image views are unchanged.
 */
#ifndef NVMTL_FCOPY_POOL_H
#define NVMTL_FCOPY_POOL_H

#include <stddef.h>
#include <stdint.h>

#define NVMTL_FCOPY_POOL_CAP       32u
#define NVMTL_FCOPY_POOL_MAX_BYTES (128ull << 20)

typedef struct {
    int32_t  x, y;
    uint32_t w, h;
} nvmtl_fcopy_box;

typedef struct {
    uint32_t fmt, bpp, w, h;
    uint64_t bytes;
    uint8_t  busy;
    uint8_t  pooled;
} nvmtl_fcopy_meta;

static inline nvmtl_fcopy_meta *nvmtl_fcopy_meta_of(void *entry, size_t meta_off)
{
    return (nvmtl_fcopy_meta *)((uint8_t *)entry + meta_off);
}

static inline uint64_t nvmtl_fcopy_calc_bytes(uint32_t w, uint32_t h, uint32_t bpp)
{
    return (uint64_t)w * (uint64_t)h * (uint64_t)(bpp ? bpp : 4u);
}

/* Clamp the active scissor rectangle to [0, colw) x [0, colh).
 * Returns 1 and writes *out when the intersection is non-empty, 0 when empty (copy can be skipped). */
static inline int nvmtl_fcopy_clip_rect(uint32_t colw, uint32_t colh,
                                        int has_sc, int32_t sc_x, int32_t sc_y, uint32_t sc_w, uint32_t sc_h,
                                        nvmtl_fcopy_box *out)
{
    if (!colw || !colh || !out) return 0;
    int64_t x0 = 0, y0 = 0, x1 = (int64_t)colw, y1 = (int64_t)colh;
    if (has_sc) {
        const int64_t sx0 = (int64_t)sc_x;
        const int64_t sy0 = (int64_t)sc_y;
        const int64_t sx1 = sx0 + (int64_t)sc_w;
        const int64_t sy1 = sy0 + (int64_t)sc_h;
        if (sx0 > x0) x0 = sx0;
        if (sy0 > y0) y0 = sy0;
        if (sx1 < x1) x1 = sx1;
        if (sy1 < y1) y1 = sy1;
    }
    if (x1 <= x0 || y1 <= y0) return 0;
    out->x = (int32_t)x0;
    out->y = (int32_t)y0;
    out->w = (uint32_t)(x1 - x0);
    out->h = (uint32_t)(y1 - y0);
    return 1;
}

/* Find a scratch image already owned by this command buffer matching (fmt, w, h) that is not already
 * bound to another colour slot in the same draw (used[0..nused-1]). Lock-free. */
static inline void *nvmtl_fcopy_cb_find(void *const *fcp, unsigned nfcp, size_t meta_off,
                                        uint32_t fmt, uint32_t w, uint32_t h,
                                        void *const *used, unsigned nused)
{
    for (unsigned k = 0; k < nfcp; k++) {
        void *e = fcp[k];
        if (!e) continue;
        const nvmtl_fcopy_meta *m = nvmtl_fcopy_meta_of(e, meta_off);
        if (m->fmt != fmt || m->w != w || m->h != h) continue;
        int clash = 0;
        for (unsigned u = 0; u < nused; u++) {
            if (used[u] == e) { clash = 1; break; }
        }
        if (!clash) return e;
    }
    return NULL;
}

/* Take an idle matching entry from the global pool (caller holds g_fcopy_lock). */
static inline void *nvmtl_fcopy_pool_take_idle(void *const *pool, unsigned npool, size_t meta_off,
                                               uint32_t fmt, uint32_t w, uint32_t h)
{
    for (unsigned k = 0; k < npool; k++) {
        nvmtl_fcopy_meta *m = nvmtl_fcopy_meta_of(pool[k], meta_off);
        if (!m->busy && m->fmt == fmt && m->w == w && m->h == h) {
            m->busy = 1;
            return pool[k];
        }
    }
    return NULL;
}

/* Insert a freshly created entry into the global pool (caller holds g_fcopy_lock).
 * Any evicted idle entries are placed in evicted[0..*nevicted-1] for the caller to destroy
 * AFTER releasing the lock. Returns 1 if pooled (m->pooled = 1), 0 if transient (m->pooled = 0;
 * caller must destroy it when the owning command buffer retires). */
static inline int nvmtl_fcopy_pool_insert(void **pool, unsigned *npool, uint64_t *pool_bytes,
                                          unsigned cap, uint64_t max_bytes, size_t meta_off,
                                          void *entry, void **evicted, unsigned *nevicted, unsigned max_evict)
{
    nvmtl_fcopy_meta *em = nvmtl_fcopy_meta_of(entry, meta_off);
    em->busy = 1;
    em->pooled = 0;
    *nevicted = 0;
    if (!cap || em->bytes > max_bytes) return 0;

    /* Evict idle entries if needed to stay within max_bytes or free a slot at cap. */
    while ((*npool >= cap || *pool_bytes + em->bytes > max_bytes) && *nevicted < max_evict) {
        unsigned victim = *npool;
        for (unsigned k = 0; k < *npool; k++) {
            if (!nvmtl_fcopy_meta_of(pool[k], meta_off)->busy) { victim = k; break; }
        }
        if (victim == *npool) break;
        void *old = pool[victim];
        nvmtl_fcopy_meta *om = nvmtl_fcopy_meta_of(old, meta_off);
        om->pooled = 0;
        if (*pool_bytes >= om->bytes) *pool_bytes -= om->bytes;
        else *pool_bytes = 0;
        /* Compact order so oldest idle entries sit at the front (FIFO eviction). */
        for (unsigned k = victim; k + 1 < *npool; k++) pool[k] = pool[k + 1];
        (*npool)--;
        evicted[(*nevicted)++] = old;
    }

    if (*npool < cap && *pool_bytes + em->bytes <= max_bytes) {
        pool[(*npool)++] = entry;
        *pool_bytes += em->bytes;
        em->pooled = 1;
        return 1;
    }
    return 0;
}

/* Returns 1 if the cached fetch_copy VkDescriptorSet can be reused for (mask, cur_views). */
static inline int nvmtl_fcopy_set_cache_hit(void *last_set, uint32_t last_mask,
                                            void *const *last_views, uint32_t mask,
                                            void *const *cur_views, unsigned ncol)
{
    if (!last_set || last_mask != mask) return 0;
    for (unsigned i = 0; i < ncol; i++) {
        if ((mask & (1u << i)) && last_views[i] != cur_views[i]) return 0;
    }
    return 1;
}

#endif /* NVMTL_FCOPY_POOL_H */
