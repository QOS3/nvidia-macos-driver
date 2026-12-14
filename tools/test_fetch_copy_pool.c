/*
 * Host unit test for plugin/nvmtl_fcopy_pool.h: zero-leak per-CB reuse, bounded pool eviction,
 * transient cleanup on overflow, multi-attachment slot isolation, scissor clipping, and set cache.
 *
 * cc -O2 -Wall -Wextra -Werror tools/test_fetch_copy_pool.c -o /tmp/test_fetch_copy_pool && /tmp/test_fetch_copy_pool
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../plugin/nvmtl_fcopy_pool.h"

typedef struct {
    int id;
    int alive;
    nvmtl_fcopy_meta meta;
} fake_entry;

static int g_allocs, g_frees, g_live;
static void *g_pool[NVMTL_FCOPY_POOL_CAP];
static unsigned g_npool;
static uint64_t g_pool_bytes;

static fake_entry *fake_new(uint32_t fmt, uint32_t bpp, uint32_t w, uint32_t h)
{
    fake_entry *e = (fake_entry *)calloc(1, sizeof *e);
    e->id = ++g_allocs;
    e->alive = 1;
    e->meta.fmt = fmt;
    e->meta.bpp = bpp;
    e->meta.w = w;
    e->meta.h = h;
    e->meta.bytes = nvmtl_fcopy_calc_bytes(w, h, bpp);
    g_live++;
    return e;
}

static void fake_destroy(fake_entry *e)
{
    if (!e) return;
    if (!e->alive) { fprintf(stderr, "FAIL double-free id=%d\n", e->id); exit(1); }
    e->alive = 0;
    g_frees++;
    g_live--;
    free(e);
}

typedef struct {
    void **fcp;
    unsigned nfcp, capfcp;
} fake_cb;

static fake_entry *cb_acquire(fake_cb *cb, uint32_t fmt, uint32_t bpp, uint32_t w, uint32_t h,
                              void *const *used, unsigned nused)
{
    fake_entry *e = (fake_entry *)nvmtl_fcopy_cb_find(cb->fcp, cb->nfcp, offsetof(fake_entry, meta),
                                                      fmt, w, h, used, nused);
    if (e) return e;
    e = (fake_entry *)nvmtl_fcopy_pool_take_idle(g_pool, g_npool, offsetof(fake_entry, meta), fmt, w, h);
    if (!e) {
        e = fake_new(fmt, bpp, w, h);
        void *evicted[NVMTL_FCOPY_POOL_CAP];
        unsigned nev = 0;
        nvmtl_fcopy_pool_insert(g_pool, &g_npool, &g_pool_bytes, NVMTL_FCOPY_POOL_CAP, NVMTL_FCOPY_POOL_MAX_BYTES,
                                offsetof(fake_entry, meta), e, evicted, &nev, NVMTL_FCOPY_POOL_CAP);
        for (unsigned i = 0; i < nev; i++) fake_destroy((fake_entry *)evicted[i]);
    }
    if (cb->nfcp == cb->capfcp) {
        unsigned cap = cb->capfcp ? cb->capfcp * 2 : 8;
        cb->fcp = (void **)realloc(cb->fcp, cap * sizeof *cb->fcp);
        cb->capfcp = cap;
    }
    cb->fcp[cb->nfcp++] = e;
    return e;
}

static void cb_retire(fake_cb *cb)
{
    for (unsigned i = 0; i < cb->nfcp; i++) {
        fake_entry *e = (fake_entry *)cb->fcp[i];
        if (e->meta.pooled) e->meta.busy = 0;
        else fake_destroy(e);
    }
    free(cb->fcp);
    memset(cb, 0, sizeof *cb);
}

static void drain_pool(void)
{
    for (unsigned i = 0; i < g_npool; i++) fake_destroy((fake_entry *)g_pool[i]);
    g_npool = 0;
    g_pool_bytes = 0;
}

static int bad;
static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) bad++;
}

int main(void)
{
    /* 1. Scissor clipping */
    nvmtl_fcopy_box b;
    check("no scissor -> full attachment",
          nvmtl_fcopy_clip_rect(1920, 1080, 0, 0, 0, 0, 0, &b) == 1 &&
          b.x == 0 && b.y == 0 && b.w == 1920 && b.h == 1080);
    check("12x12 corner scissor -> exact 12x12 box",
          nvmtl_fcopy_clip_rect(1920, 1080, 1, 1908, 0, 12, 12, &b) == 1 &&
          b.x == 1908 && b.y == 0 && b.w == 12 && b.h == 12);
    check("negative and oversized scissor clamps cleanly to attachment bounds",
          nvmtl_fcopy_clip_rect(1920, 1080, 1, -10, -5, 5000, 5000, &b) == 1 &&
          b.x == 0 && b.y == 0 && b.w == 1920 && b.h == 1080);
    check("out-of-bounds scissor returns empty (skip copy)",
          nvmtl_fcopy_clip_rect(1920, 1080, 1, 2000, 100, 50, 50, &b) == 0);
    check("zero-width scissor returns empty (skip copy)",
          nvmtl_fcopy_clip_rect(1920, 1080, 1, 100, 100, 0, 50, &b) == 0);

    /* 2. 10,000 WindowServer fixed_frag draws in a single CB -> ONLY 1 scratch image allocated! */
    fake_cb cb = {0};
    fake_entry *first = NULL;
    for (int d = 0; d < 10000; d++) {
        void *used[8];
        fake_entry *e = cb_acquire(&cb, 44, 4, 1920, 1080, used, 0);
        if (!first) first = e;
        if (e != first) { check("10,000 draws in 1 CB reuse same entry", 0); break; }
    }
    check("10,000 draws in 1 CB allocate exactly 1 image", g_allocs == 1 && cb.nfcp == 1 && g_npool == 1);
    cb_retire(&cb);
    check("retired CB marks entry idle and keeps it pooled", g_npool == 1 && g_live == 1 && ((fake_entry *)g_pool[0])->meta.busy == 0);

    /* 3. Dual simultaneous attachments of same shape in one draw get 2 distinct entries, then reuse both */
    {
        fake_entry *e0 = NULL, *e1 = NULL;
        for (int d = 0; d < 50; d++) {
            void *used[8]; unsigned nu = 0;
            fake_entry *a = cb_acquire(&cb, 44, 4, 1920, 1080, used, nu);
            used[nu++] = a;
            fake_entry *c = cb_acquire(&cb, 44, 4, 1920, 1080, used, nu);
            if (!e0) { e0 = a; e1 = c; }
            if (a == c || a != e0 || c != e1) { check("dual attachment reuse", 0); break; }
        }
        check("dual same-shape attachments in 1 draw use 2 distinct entries and reuse across 50 draws",
              e0 && e1 && e0 != e1 && cb.nfcp == 2 && g_allocs == 2);
        cb_retire(&cb);
    }

    /* 4. 8 concurrent in-flight CBs (NVMTL_GSUB_INFLIGHT=8) reuse across 200 frames with bounded pool */
    {
        fake_cb ring[8];
        memset(ring, 0, sizeof ring);
        for (int frame = 0; frame < 200; frame++) {
            int slot = frame & 7;
            if (frame >= 8) cb_retire(&ring[slot]);
            for (int d = 0; d < 80; d++) {
                void *used[8];
                (void)cb_acquire(&ring[slot], 44, 4, 1920, 1080, used, 0);
            }
        }
        for (int s = 0; s < 8; s++) cb_retire(&ring[s]);
        check("8-deep in-flight WindowServer ring over 200 frames (16,000 draws) caps at 8 images total",
              g_allocs == 8 && g_npool == 8 && g_pool_bytes <= NVMTL_FCOPY_POOL_MAX_BYTES);
    }

    /* 5. Forced pool overflow (24 concurrent 1080p CBs > 128 MiB cap) -> transient entries freed cleanly, 0 leak */
    {
        fake_cb burst[24];
        memset(burst, 0, sizeof burst);
        for (int i = 0; i < 24; i++) {
            void *used[8];
            (void)cb_acquire(&burst[i], 44, 4, 1920, 1080, used, 0);
        }
        check("pool bytes strictly capped at <= 128 MiB even under 24 concurrent 1080p CBs",
              g_pool_bytes <= NVMTL_FCOPY_POOL_MAX_BYTES && g_npool <= NVMTL_FCOPY_POOL_CAP);
        for (int i = 0; i < 24; i++) cb_retire(&burst[i]);
        check("after retiring burst CBs, live entries equal pooled entries (0 transient leaks)",
              (unsigned)g_live == g_npool && g_pool_bytes <= NVMTL_FCOPY_POOL_MAX_BYTES);
    }

    /* 6. Shape churn (100 distinct window sizes) evicts idle entries cleanly, never exceeding cap or byte limit */
    {
        for (int i = 0; i < 100; i++) {
            void *used[8];
            (void)cb_acquire(&cb, 44, 4, 600 + (uint32_t)i * 4, 400 + (uint32_t)i * 4, used, 0);
            cb_retire(&cb);
            if (g_npool > NVMTL_FCOPY_POOL_CAP || g_pool_bytes > NVMTL_FCOPY_POOL_MAX_BYTES) {
                check("shape churn stayed within pool cap and byte cap", 0);
                break;
            }
        }
        check("100 distinct shapes stayed within 32 slots and 128 MiB cap with zero leaks",
              g_npool <= NVMTL_FCOPY_POOL_CAP && g_pool_bytes <= NVMTL_FCOPY_POOL_MAX_BYTES && (unsigned)g_live == g_npool);
    }

    /* 7. Descriptor set cache hit/miss */
    {
        void *v_a[8] = { (void *)0x111, (void *)0x222, (void *)0x222, 0, 0, 0, 0, 0 };
        void *v_b[8] = { (void *)0x111, (void *)0x222, (void *)0x333, 0, 0, 0, 0, 0 };
        check("set cache hits when mask and masked views match",
              nvmtl_fcopy_set_cache_hit((void *)0x999, 0x7u, v_a, 0x7u, v_a, 8) == 1);
        check("set cache ignores unmasked slots",
              nvmtl_fcopy_set_cache_hit((void *)0x999, 0x3u, v_a, 0x3u, v_b, 8) == 1);
        check("set cache misses when masked view changes",
              nvmtl_fcopy_set_cache_hit((void *)0x999, 0x7u, v_a, 0x7u, v_b, 8) == 0);
        check("set cache misses when mask changes",
              nvmtl_fcopy_set_cache_hit((void *)0x999, 0x7u, v_a, 0x1u, v_a, 8) == 0);
        check("set cache misses when last_set is NULL",
              nvmtl_fcopy_set_cache_hit(NULL, 0x7u, v_a, 0x7u, v_a, 8) == 0);
    }

    drain_pool();
    check("all allocated entries accounted for and freed (0 leaks)", g_live == 0 && g_allocs == g_frees);
    return bad ? 1 : 0;
}
