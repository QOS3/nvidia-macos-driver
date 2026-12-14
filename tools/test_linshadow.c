/*
 * Host unit test for plugin/nvmtl_linshadow.h — per-pass optimal shadow policy
 * for linear color attachments matching Mesa 26.3 nvk_rendering_linear().
 *
 * cc -O2 -Wall -Wextra -Werror tools/test_linshadow.c -o /tmp/test_linshadow && /tmp/test_linshadow
 */
#include "../plugin/nvmtl_linshadow.h"
#include <stdio.h>
#include <stdlib.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); g_fail++; } \
} while (0)

int main(void)
{
    /* 1. 128-byte alignment check matching NVK nvk_image_plane_aligned_for_linear_attachment */
    CHECK(nvmtl_linshadow_is_aligned128(0, 7680) == 1, "1920x1080 BGRA8 pitch=7680 is 128B-aligned");
    CHECK(nvmtl_linshadow_is_aligned128(0, 5120) == 1, "1280x720 BGRA8 pitch=5120 is 128B-aligned");
    CHECK(nvmtl_linshadow_is_aligned128(0, 4800) == 0, "1200x700 BGRA8 pitch=4800 (%128==64) is misaligned");
    CHECK(nvmtl_linshadow_is_aligned128(0, 1600) == 0, "400x340 BGRA8 pitch=1600 (%128==64) is misaligned");
    CHECK(nvmtl_linshadow_is_aligned128(64, 7680) == 0, "offset 64 is misaligned");
    CHECK(nvmtl_linshadow_is_aligned128(128, 7680) == 1, "offset 128 and pitch 7680 are aligned");
    CHECK(nvmtl_linshadow_is_aligned128(0, 0) == 0, "zero pitch is never aligned");

    /* 2. WindowServer 1920x1080 BGRA8 main pass (no depth): NVK renders directly linear -> 0 shadow, 0 fallback */
    CHECK(nvmtl_linshadow_nvk_direct_linear(0x1, 0x1, 0x1, 0) == 1, "1080p linear no-depth is direct linear");
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x1, 0x1, 0x1, 0, 1, 1) == 0, "1080p direct linear needs 0 shadow");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x1, 0x1, 0, 0, 1) == 0, "1080p direct linear needs 0 restart fallback");

    /* 3. WindowServer 1920x1080 BGRA8 WITH depth/stencil: NVK uses linear_tiled_shadows -> per-pass shadow, 0 fallback */
    CHECK(nvmtl_linshadow_nvk_direct_linear(0x1, 0x1, 0x1, 1) == 0, "1080p linear with depth is NOT direct linear");
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x1, 0x1, 0x1, 1, 1, 1) == 0x1, "1080p with depth gets optimal shadow");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x1, 0x1, 0x1, 1, 1) == 0, "shadowed 1080p with depth needs 0 restart fallback");

    /* 4. App window 1200x700 BGRA8 (pitch 4800, misaligned), no depth: NVK uses linear_tiled_shadows -> per-pass shadow */
    CHECK(nvmtl_linshadow_nvk_direct_linear(0x1, 0x0, 0x1, 0) == 0, "misaligned 1200x700 is NOT direct linear");
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x0, 0x1, 0x1, 0, 1, 1) == 0x1, "misaligned 1200x700 gets optimal shadow");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x0, 0x1, 0x1, 0, 1) == 0, "shadowed 1200x700 needs 0 restart fallback");

    /* 5. Mixed pass: att0 linear 128B-aligned + att1 optimal tiled -> NVK !direct_linear -> att0 shadowed */
    CHECK(nvmtl_linshadow_nvk_direct_linear(0x1, 0x1, 0x3, 0) == 0, "mixed linear+optimal is NOT direct linear");
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x1, 0x3, 0x3, 0, 1, 1) == 0x1, "only linear att0 gets shadow in mixed pass");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x1, 0x3, 0x1, 0, 1) == 0, "mixed pass shadowed att0 needs 0 restart");

    /* 6. Two linear attachments, one aligned and one misaligned -> both need shadow */
    CHECK(nvmtl_linshadow_nvk_direct_linear(0x3, 0x1, 0x3, 0) == 0, "one misaligned linear fails direct_linear");
    CHECK(nvmtl_linshadow_needed_mask(0x3, 0x1, 0x3, 0x3, 0, 1, 1) == 0x3, "both linear attachments get shadows");
    CHECK(nvmtl_linshadow_fallback_mask(0x3, 0x1, 0x3, 0x3, 0, 1) == 0, "neither needs restart when shadowed");

    /* 7. Ineligible linear attachment (e.g. format-view or MSAA) when !direct_linear -> falls back to restart */
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x0, 0x1, 0x0, 0, 1, 1) == 0, "ineligible attachment not shadowed");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x0, 0x1, 0x0, 0, 1) == 0x1, "ineligible misaligned attachment keeps restart fallback");

    /* 8. NVMTL_NO_LINSHADOW=1 escape hatch -> no shadow, falls back cleanly to restart */
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x0, 0x1, 0x1, 0, 1, 0) == 0, "NVMTL_NO_LINSHADOW=1 disables shadow");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x0, 0x1, 0x0, 0, 1) == 0x1, "NVMTL_NO_LINSHADOW=1 keeps restart fallback");

    /* 9. fbfetch off still shadows misaligned/depth linear attachments so in-pass self-sampling (Tbds)
     *    sees live draws instead of stale linear planes[], while direct-linear stays zero-shadow. */
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x0, 0x1, 0x1, 1, 0, 1) == 0x1, "fbfetch off still shadows misaligned/depth for self-sampling");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x0, 0x1, 0x1, 1, 0) == 0, "shadowed misaligned/depth needs 0 restart when fbfetch off");
    CHECK(nvmtl_linshadow_fallback_mask(0x1, 0x0, 0x1, 0x0, 1, 0) == 0x1, "unshadowed misaligned/depth keeps restart fallback for self-sampling");
    CHECK(nvmtl_linshadow_needed_mask(0x1, 0x1, 0x1, 0x1, 0, 0, 1) == 0, "1080p direct linear stays zero-shadow when fbfetch off");

    /* 10. OOM partial shadow acquisition: missed bit automatically returned to fallback */
    CHECK(nvmtl_linshadow_fallback_mask(0x3, 0x0, 0x3, 0x1, 0, 1) == 0x2, "unshadowed bit 1 stays in restart fallback");

    if (g_fail) {
        fprintf(stderr, "test_linshadow: FAILED (%d failed, %d passed)\n", g_fail, g_pass);
        return 1;
    }
    printf("test_linshadow: PASS (%d checks)\n", g_pass);
    return 0;
}
