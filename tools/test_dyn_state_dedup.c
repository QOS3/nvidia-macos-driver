/*
 * Host unit test for nitro-perf v18 per-CB dynamic graphics state deduplication
 * and per-CB VkFramebuffer reuse cache (plugin/nvmtl_dyn_state.h).
 *
 * cc -O2 -Wall -Wextra -Werror tools/test_dyn_state_dedup.c -o /tmp/test_dyn_state_dedup && /tmp/test_dyn_state_dedup
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../plugin/nvmtl_dyn_state.h"

static int gFails = 0;
#define CHECK(name, cond) do { \
    int ok_ = !!(cond); \
    printf("%s %s\n", ok_ ? "ok  " : "FAIL", name); \
    if (!ok_) gFails++; \
} while (0)

int main(void)
{
    nvmtl_dyn_state d;
    memset(&d, 0, sizeof d);

    /* 1. Viewport and scissor dedup + bitwise float sensitivity */
    {
        const float vp1[6] = { 0.0f, 1080.0f, 1920.0f, -1080.0f, 0.0f, 1.0f };
        const float vpNegZero[6] = { -0.0f, 1080.0f, 1920.0f, -1080.0f, 0.0f, 1.0f };
        const float vp2[6] = { 0.0f, 720.0f, 1280.0f, -720.0f, 0.0f, 1.0f };
        CHECK("viewport: first emit fires, duplicate skipped",
              nvmtl_dyn_want_vp(&d, vp1) == 1 && nvmtl_dyn_want_vp(&d, vp1) == 0);
        CHECK("viewport: bitwise -0.0f differs from +0.0f, new size fires",
              nvmtl_dyn_want_vp(&d, vpNegZero) == 1 && nvmtl_dyn_want_vp(&d, vp2) == 1 &&
              nvmtl_dyn_want_vp(&d, vp2) == 0);

        CHECK("scissor: first emit fires, duplicate skipped, change fires",
              nvmtl_dyn_want_sc(&d, 0, 0, 1920, 1080) == 1 &&
              nvmtl_dyn_want_sc(&d, 0, 0, 1920, 1080) == 0 &&
              nvmtl_dyn_want_sc(&d, 10, 20, 800, 600) == 1 &&
              nvmtl_dyn_want_sc(&d, 10, 20, 800, 600) == 0);
    }

    /* 2. Topology + restart + cull + index buffer dedup */
    {
        CHECK("topology: same type+restart skipped, restart flip re-emits",
              nvmtl_dyn_want_topo(&d, 3, 0) == 1 &&
              nvmtl_dyn_want_topo(&d, 3, 0) == 0 &&
              nvmtl_dyn_want_topo(&d, 4, 1) == 1 &&
              nvmtl_dyn_want_topo(&d, 4, 0) == 1 &&
              nvmtl_dyn_want_topo(&d, 4, 0) == 0);

        CHECK("cull: masks to low 3 bits and deduplicates",
              nvmtl_dyn_want_cull(&d, 0) == 1 &&
              nvmtl_dyn_want_cull(&d, 0) == 0 &&
              nvmtl_dyn_want_cull(&d, 6) == 1 &&
              nvmtl_dyn_want_cull(&d, 6) == 0);

        void *ib1 = (void *)0x1000, *ib2 = (void *)0x2000;
        CHECK("index buffer: same (buf,off,is32) skipped, any change fires",
              nvmtl_dyn_want_idx(&d, ib1, 0, 0) == 1 &&
              nvmtl_dyn_want_idx(&d, ib1, 0, 0) == 0 &&
              nvmtl_dyn_want_idx(&d, ib1, 64, 0) == 1 &&
              nvmtl_dyn_want_idx(&d, ib1, 64, 1) == 1 &&
              nvmtl_dyn_want_idx(&d, ib2, 64, 1) == 1 &&
              nvmtl_dyn_want_idx(&d, ib2, 64, 1) == 0);
    }

    /* 3. Conditional dynamic state invalidation on pipeline bind */
    {
        const uint32_t s0[6] = { 7, 0, 0, 0, 0xff, 0xff };
        const uint32_t s1[6] = { 2, 1, 2, 3, 0x0f, 0xf0 };
        CHECK("depth/stencil/db: initial emit fires and duplicates skip",
              nvmtl_dyn_want_depth(&d, 1, 1, 1) == 1 &&
              nvmtl_dyn_want_depth(&d, 1, 1, 1) == 0 &&
              nvmtl_dyn_want_stencil(&d, 1, s0, s1) == 1 &&
              nvmtl_dyn_want_stencil(&d, 1, s0, s1) == 0 &&
              nvmtl_dyn_want_db(&d, 0, 0.0f, 1.0f) == 1 &&
              nvmtl_dyn_want_db(&d, 0, 0.25f, 0.75f) == 0 && /* disabled normalizes bounds to 0..1 */
              nvmtl_dyn_want_stref(&d, 5, 6) == 1 &&
              nvmtl_dyn_want_stref(&d, 5, 6) == 0);

        /* Binding a depth-only pipeline (no stencil, no db_dyn) keeps depth+stref, invalidates stencil+db */
        nvmtl_dyn_on_bind_pipeline(&d, 1, 0, 0);
        CHECK("bind depth-only pipeline keeps depth+stref, invalidates stencil+db",
              nvmtl_dyn_want_depth(&d, 1, 1, 1) == 0 &&
              nvmtl_dyn_want_stref(&d, 5, 6) == 0 &&
              nvmtl_dyn_want_stencil(&d, 1, s0, s1) == 1 &&
              nvmtl_dyn_want_db(&d, 0, 0.0f, 1.0f) == 1);

        /* Binding a non-depth pipeline invalidates depth+stencil+db while keeping vp/sc/cull/topo/stref */
        nvmtl_dyn_on_bind_pipeline(&d, 0, 0, 0);
        CHECK("bind non-depth pipeline invalidates depth/stencil/db but preserves vp/sc/cull/topo",
              nvmtl_dyn_want_depth(&d, 1, 1, 1) == 1 &&
              nvmtl_dyn_want_stencil(&d, 1, s0, s1) == 1 &&
              nvmtl_dyn_want_db(&d, 0, 0.0f, 1.0f) == 1 &&
              nvmtl_dyn_want_sc(&d, 10, 20, 800, 600) == 0 &&
              nvmtl_dyn_want_cull(&d, 6) == 0 &&
              nvmtl_dyn_want_topo(&d, 4, 0) == 0);
    }

    /* 4. Blend, bias, line width, polygon mode, provoking vertex, depth clip */
    {
        const float b0[4] = { 0, 0, 0, 0 }, b1[4] = { 1, 0.5f, 0.25f, 1 };
        CHECK("misc dynamic state dedup works for all 6 setters",
              nvmtl_dyn_want_blend(&d, b0) == 1 && nvmtl_dyn_want_blend(&d, b0) == 0 && nvmtl_dyn_want_blend(&d, b1) == 1 &&
              nvmtl_dyn_want_bias(&d, 0, 0, 0) == 1 && nvmtl_dyn_want_bias(&d, 0, 0, 0) == 0 && nvmtl_dyn_want_bias(&d, 1, 2, 0) == 1 &&
              nvmtl_dyn_want_linew(&d, 1.0f) == 1 && nvmtl_dyn_want_linew(&d, 1.0f) == 0 && nvmtl_dyn_want_linew(&d, 2.0f) == 1 &&
              nvmtl_dyn_want_poly(&d, 0) == 1 && nvmtl_dyn_want_poly(&d, 0) == 0 && nvmtl_dyn_want_poly(&d, 1) == 1 &&
              nvmtl_dyn_want_prov(&d, 0) == 1 && nvmtl_dyn_want_prov(&d, 0) == 0 && nvmtl_dyn_want_prov(&d, 1) == 1 &&
              nvmtl_dyn_want_dclip(&d, 1) == 1 && nvmtl_dyn_want_dclip(&d, 1) == 0 && nvmtl_dyn_want_dclip(&d, 0) == 1);
    }

    /* 5. Per-CB VkFramebuffer reuse cache */
    {
        void *rp1 = (void *)0xAA01, *rp2 = (void *)0xAA02;
        void *v1[2] = { (void *)0xBB01, (void *)0xBB02 };
        void *v2[2] = { (void *)0xBB01, (void *)0xBB03 };
        void *fb1 = (void *)0xFF01;

        CHECK("fb cache: miss before insert, hit after insert, mismatch misses",
              nvmtl_fb_cache_find(&d, rp1, 2, v1, 1920, 1080, 1) == NULL);
        nvmtl_fb_cache_put(&d, rp1, 2, v1, 1920, 1080, 1, fb1);
        CHECK("fb cache: exact match hits",
              nvmtl_fb_cache_find(&d, rp1, 2, v1, 1920, 1080, 1) == fb1);
        CHECK("fb cache: different rp/view/size/layers misses",
              nvmtl_fb_cache_find(&d, rp2, 2, v1, 1920, 1080, 1) == NULL &&
              nvmtl_fb_cache_find(&d, rp1, 2, v2, 1920, 1080, 1) == NULL &&
              nvmtl_fb_cache_find(&d, rp1, 2, v1, 1280, 720, 1) == NULL &&
              nvmtl_fb_cache_find(&d, rp1, 2, v1, 1920, 1080, 2) == NULL);

        /* Overflow (>NVMTL_FB_CACHE_VIEWS) safely bypasses cache */
        void *many[5] = { (void *)1, (void *)2, (void *)3, (void *)4, (void *)5 };
        nvmtl_fb_cache_put(&d, rp1, 5, many, 64, 64, 1, (void *)0xDEAD);
        CHECK("fb cache: >4 views cleanly bypassed",
              nvmtl_fb_cache_find(&d, rp1, 5, many, 64, 64, 1) == NULL);

        /* FIFO eviction keeps the 16 most recent FBs */
        memset(&d, 0, sizeof d);
        for (unsigned i = 0; i < 20u; i++) {
            void *vv[1] = { (void *)(uintptr_t)(0x5000u + i) };
            nvmtl_fb_cache_put(&d, rp1, 1, vv, 1920, 1080, 1, (void *)(uintptr_t)(0x9000u + i));
        }
        int evictOk = 1, keepOk = 1;
        for (unsigned i = 0; i < 4u; i++) {
            void *vv[1] = { (void *)(uintptr_t)(0x5000u + i) };
            if (nvmtl_fb_cache_find(&d, rp1, 1, vv, 1920, 1080, 1) != NULL) evictOk = 0;
        }
        for (unsigned i = 4u; i < 20u; i++) {
            void *vv[1] = { (void *)(uintptr_t)(0x5000u + i) };
            if (nvmtl_fb_cache_find(&d, rp1, 1, vv, 1920, 1080, 1) != (void *)(uintptr_t)(0x9000u + i)) keepOk = 0;
        }
        CHECK("fb cache: FIFO keeps newest 16 entries and evicts oldest 4",
              d.fb_count == NVMTL_FB_CACHE_CAP && evictOk && keepOk);
    }

    if (gFails) {
        printf("FAILED (%d)\n", gFails);
        return 1;
    }
    printf("PASS\n");
    return 0;
}
