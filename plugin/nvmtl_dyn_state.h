/*
 * NullMoth NVIDIA driver for macOS — nitro-perf v18 per-CB dynamic graphics state & FB cache
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure C header shared by plugin/nvmtl_vk.c and host unit test tools/test_dyn_state_dedup.c.
 *
 * Vulkan graphics dynamic state persists across draws and render passes on a command buffer
 * until explicitly changed or invalidated by binding a pipeline whose dynamic-state list omits
 * a conditional state (depth, stencil, depth-bounds). Deduplicating redundant vkCmdSet* and
 * vkCmdBindIndexBuffer calls eliminates per-draw / per-pass vk_dynamic_graphics_state_copy and
 * nvk_cmd_flush_gfx_dynamic_state CPU overhead during Mission Control and desktop compositing.
 */
#ifndef NVMTL_DYN_STATE_H
#define NVMTL_DYN_STATE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum {
    NVMTL_DYN_VP      = 1u << 0,
    NVMTL_DYN_SC      = 1u << 1,
    NVMTL_DYN_CULL    = 1u << 2,
    NVMTL_DYN_TOPO    = 1u << 3,
    NVMTL_DYN_BLEND   = 1u << 4,
    NVMTL_DYN_DEPTH   = 1u << 5,
    NVMTL_DYN_STENCIL = 1u << 6,
    NVMTL_DYN_STREF   = 1u << 7,
    NVMTL_DYN_DB      = 1u << 8,
    NVMTL_DYN_BIAS    = 1u << 9,
    NVMTL_DYN_LINEW   = 1u << 10,
    NVMTL_DYN_POLY    = 1u << 11,
    NVMTL_DYN_PROV    = 1u << 12,
    NVMTL_DYN_DCLIP   = 1u << 13,
    NVMTL_DYN_IDX     = 1u << 14,
};

#define NVMTL_FB_CACHE_CAP   16u
#define NVMTL_FB_CACHE_VIEWS 4u

typedef struct {
    void    *rp;
    void    *fb;
    void    *views[NVMTL_FB_CACHE_VIEWS];
    uint32_t w, h, layers;
    uint8_t  nviews;
} nvmtl_fb_cache_ent;

typedef struct {
    uint32_t valid;
    float    vp[6];
    int32_t  sc_x, sc_y;
    uint32_t sc_w, sc_h;
    int      cull_mode;
    uint8_t  topo_type, topo_restart;
    float    blend[4];
    uint8_t  depth_test, depth_write;
    uint32_t depth_cmp;
    uint8_t  st_en;
    uint32_t st_f[6], st_b[6];
    uint32_t st_ref[2];
    uint8_t  db_on;
    float    db_lo, db_hi;
    float    bias[3];
    float    line_w;
    uint8_t  poly_line, prov_last, depth_clip;
    void    *idx_buf;
    size_t   idx_off;
    uint8_t  idx_is32;
    nvmtl_fb_cache_ent fb_cache[NVMTL_FB_CACHE_CAP];
    uint8_t  fb_count, fb_next;
} nvmtl_dyn_state;

/* Returns 1 if state changed (caller must emit Vulkan command), 0 if identical (skip). */
static inline int nvmtl_dyn_want_vp(nvmtl_dyn_state *d, const float vp[6])
{
    if ((d->valid & NVMTL_DYN_VP) && memcmp(d->vp, vp, sizeof d->vp) == 0) return 0;
    memcpy(d->vp, vp, sizeof d->vp);
    d->valid |= NVMTL_DYN_VP;
    return 1;
}

static inline int nvmtl_dyn_want_sc(nvmtl_dyn_state *d, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    if ((d->valid & NVMTL_DYN_SC) && d->sc_x == x && d->sc_y == y && d->sc_w == w && d->sc_h == h) return 0;
    d->sc_x = x; d->sc_y = y; d->sc_w = w; d->sc_h = h;
    d->valid |= NVMTL_DYN_SC;
    return 1;
}

static inline int nvmtl_dyn_want_cull(nvmtl_dyn_state *d, int mode)
{
    const int k = mode & 7;
    if ((d->valid & NVMTL_DYN_CULL) && d->cull_mode == k) return 0;
    d->cull_mode = k;
    d->valid |= NVMTL_DYN_CULL;
    return 1;
}

static inline int nvmtl_dyn_want_topo(nvmtl_dyn_state *d, uint8_t mtlType, uint8_t restart)
{
    if ((d->valid & NVMTL_DYN_TOPO) && d->topo_type == mtlType && d->topo_restart == restart) return 0;
    d->topo_type = mtlType;
    d->topo_restart = restart;
    d->valid |= NVMTL_DYN_TOPO;
    return 1;
}

static inline int nvmtl_dyn_want_blend(nvmtl_dyn_state *d, const float rgba[4])
{
    if ((d->valid & NVMTL_DYN_BLEND) && memcmp(d->blend, rgba, sizeof d->blend) == 0) return 0;
    memcpy(d->blend, rgba, sizeof d->blend);
    d->valid |= NVMTL_DYN_BLEND;
    return 1;
}

static inline int nvmtl_dyn_want_depth(nvmtl_dyn_state *d, int test, int write, uint32_t cmp)
{
    const uint8_t t = test ? 1u : 0u, w = write ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_DEPTH) && d->depth_test == t && d->depth_write == w && d->depth_cmp == cmp) return 0;
    d->depth_test = t; d->depth_write = w; d->depth_cmp = cmp;
    d->valid |= NVMTL_DYN_DEPTH;
    return 1;
}

static inline int nvmtl_dyn_want_stencil(nvmtl_dyn_state *d, int enable, const uint32_t f[6], const uint32_t b[6])
{
    const uint8_t e = enable ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_STENCIL) && d->st_en == e &&
        memcmp(d->st_f, f, sizeof d->st_f) == 0 && memcmp(d->st_b, b, sizeof d->st_b) == 0)
        return 0;
    d->st_en = e;
    memcpy(d->st_f, f, sizeof d->st_f);
    memcpy(d->st_b, b, sizeof d->st_b);
    d->valid |= NVMTL_DYN_STENCIL;
    return 1;
}

static inline int nvmtl_dyn_want_stref(nvmtl_dyn_state *d, uint32_t front, uint32_t back)
{
    if ((d->valid & NVMTL_DYN_STREF) && d->st_ref[0] == front && d->st_ref[1] == back) return 0;
    d->st_ref[0] = front; d->st_ref[1] = back;
    d->valid |= NVMTL_DYN_STREF;
    return 1;
}

static inline int nvmtl_dyn_want_db(nvmtl_dyn_state *d, int on, float lo, float hi)
{
    const uint8_t e = on ? 1u : 0u;
    const float elo = e ? lo : 0.0f, ehi = e ? hi : 1.0f;
    if ((d->valid & NVMTL_DYN_DB) && d->db_on == e &&
        memcmp(&d->db_lo, &elo, sizeof elo) == 0 && memcmp(&d->db_hi, &ehi, sizeof ehi) == 0)
        return 0;
    d->db_on = e; d->db_lo = elo; d->db_hi = ehi;
    d->valid |= NVMTL_DYN_DB;
    return 1;
}

static inline int nvmtl_dyn_want_bias(nvmtl_dyn_state *d, float constant, float slope, float clamp)
{
    const float v[3] = { constant, slope, clamp };
    if ((d->valid & NVMTL_DYN_BIAS) && memcmp(d->bias, v, sizeof v) == 0) return 0;
    memcpy(d->bias, v, sizeof v);
    d->valid |= NVMTL_DYN_BIAS;
    return 1;
}

static inline int nvmtl_dyn_want_linew(nvmtl_dyn_state *d, float px)
{
    if ((d->valid & NVMTL_DYN_LINEW) && memcmp(&d->line_w, &px, sizeof px) == 0) return 0;
    d->line_w = px;
    d->valid |= NVMTL_DYN_LINEW;
    return 1;
}

static inline int nvmtl_dyn_want_poly(nvmtl_dyn_state *d, int line)
{
    const uint8_t l = line ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_POLY) && d->poly_line == l) return 0;
    d->poly_line = l;
    d->valid |= NVMTL_DYN_POLY;
    return 1;
}

static inline int nvmtl_dyn_want_prov(nvmtl_dyn_state *d, int last)
{
    const uint8_t l = last ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_PROV) && d->prov_last == l) return 0;
    d->prov_last = l;
    d->valid |= NVMTL_DYN_PROV;
    return 1;
}

static inline int nvmtl_dyn_want_dclip(nvmtl_dyn_state *d, int clip)
{
    const uint8_t c = clip ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_DCLIP) && d->depth_clip == c) return 0;
    d->depth_clip = c;
    d->valid |= NVMTL_DYN_DCLIP;
    return 1;
}

static inline int nvmtl_dyn_want_idx(nvmtl_dyn_state *d, void *buf, size_t off, int is32)
{
    const uint8_t t = is32 ? 1u : 0u;
    if ((d->valid & NVMTL_DYN_IDX) && d->idx_buf == buf && d->idx_off == off && d->idx_is32 == t) return 0;
    d->idx_buf = buf; d->idx_off = off; d->idx_is32 = t;
    d->valid |= NVMTL_DYN_IDX;
    return 1;
}

/* Binding a graphics pipeline invalidates any conditional dynamic state it does not declare dynamic. */
static inline void nvmtl_dyn_on_bind_pipeline(nvmtl_dyn_state *d, int has_depth, int has_stencil, int db_dyn)
{
    if (!has_depth) d->valid &= ~(NVMTL_DYN_DEPTH | NVMTL_DYN_STENCIL | NVMTL_DYN_DB);
    else {
        if (!has_stencil) d->valid &= ~NVMTL_DYN_STENCIL;
        if (!db_dyn) d->valid &= ~NVMTL_DYN_DB;
    }
}

static inline void *nvmtl_fb_cache_find(const nvmtl_dyn_state *d, void *rp, uint32_t nviews,
                                        void *const *views, uint32_t w, uint32_t h, uint32_t layers)
{
    if (nviews > NVMTL_FB_CACHE_VIEWS) return NULL;
    for (uint8_t i = 0; i < d->fb_count; i++) {
        const nvmtl_fb_cache_ent *e = &d->fb_cache[i];
        if (e->rp != rp || e->w != w || e->h != h || e->layers != layers || e->nviews != nviews) continue;
        int match = 1;
        for (uint32_t k = 0; k < nviews; k++) {
            if (e->views[k] != views[k]) { match = 0; break; }
        }
        if (match) return e->fb;
    }
    return NULL;
}

static inline void nvmtl_fb_cache_put(nvmtl_dyn_state *d, void *rp, uint32_t nviews,
                                      void *const *views, uint32_t w, uint32_t h, uint32_t layers, void *fb)
{
    if (nviews > NVMTL_FB_CACHE_VIEWS || !fb) return;
    uint8_t dst;
    if (d->fb_count < NVMTL_FB_CACHE_CAP) {
        dst = d->fb_count++;
    } else {
        dst = d->fb_next;
        d->fb_next = (uint8_t)((dst + 1u) & (NVMTL_FB_CACHE_CAP - 1u));
    }
    nvmtl_fb_cache_ent *e = &d->fb_cache[dst];
    e->rp = rp;
    e->fb = fb;
    e->w = w;
    e->h = h;
    e->layers = layers;
    e->nviews = (uint8_t)nviews;
    for (uint32_t k = 0; k < nviews; k++) e->views[k] = views[k];
}

#endif /* NVMTL_DYN_STATE_H */
