/*
 * Host unit test for plugin/nvmtl_fetch_liveness.h — sound SPIR-V backward-slice
 * liveness of [[color(n)]] SubpassData OpImageRead instructions.
 *
 * cc -O2 -Wall -Wextra -Werror tools/test_fetch_liveness.c -o /tmp/test_fetch_liveness && /tmp/test_fetch_liveness
 */
#include "../plugin/nvmtl_fetch_liveness.h"
#include <stdio.h>
#include <stdlib.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); g_fail++; } \
} while (0)

typedef struct { uint32_t w[512]; size_t n; } spvbuf;
static void emit(spvbuf *b, uint32_t op, const uint32_t *args, uint32_t na)
{
    b->w[b->n++] = ((na + 1u) << 16) | op;
    for (uint32_t i = 0; i < na; i++) b->w[b->n++] = args[i];
}
#define INS(b, op, ...) do { const uint32_t a_[] = { __VA_ARGS__ }; emit((b), (op), a_, (uint32_t)(sizeof a_ / sizeof a_[0])); } while (0)
#define INS0(b, op) emit((b), (op), NULL, 0)

static void hdr(spvbuf *b, uint32_t bound)
{
    b->n = 0;
    b->w[b->n++] = 0x07230203u;
    b->w[b->n++] = 0x00010000u;
    b->w[b->n++] = 0;
    b->w[b->n++] = bound;
    b->w[b->n++] = 0;
}

/* Common preamble:
 *  1: void, 2: fn(void), 3: f32, 4: vec4f, 5: i32, 6: vec2i, 7: bool,
 *  8: struct{vec4f,vec4f,vec4f}, 9: SubpassData image(f32), 10: ptr UniformConstant -> 9,
 * 11: ptr Output -> 4, 12: ptr Function -> 4, 13: const 0 (i32), 14: const vec2i(0,0),
 * 15: const vec4f(0), 16: const true (bool),
 * 20: var subpass0 (bind 192), 21: var subpass1 (bind 193), 22: var subpass2 (bind 194),
 * 23: var out0 (Output)
 */
static void preamble(spvbuf *b, uint32_t bound)
{
    hdr(b, bound);
    INS(b, 71, 20, 33, 192);
    INS(b, 71, 21, 33, 193);
    INS(b, 71, 22, 33, 194);
    INS(b, 19, 1);
    INS(b, 33, 2, 1);
    INS(b, 22, 3, 32);
    INS(b, 23, 4, 3, 4);
    INS(b, 21, 5, 32, 1);
    INS(b, 23, 6, 5, 2);
    INS(b, 20, 7);
    INS(b, 30, 8, 4, 4, 4);
    INS(b, 25, 9, 3, 6, 0, 0, 0, 2, 0);
    INS(b, 32, 10, 0, 9);
    INS(b, 32, 11, 3, 4);
    INS(b, 32, 12, 7, 4);
    INS(b, 43, 5, 13, 0);
    INS(b, 44, 6, 14, 13, 13);
    INS(b, 46, 4, 15);
    INS(b, 41, 7, 16);
    INS(b, 59, 10, 20, 0);
    INS(b, 59, 10, 21, 0);
    INS(b, 59, 10, 22, 0);
    INS(b, 59, 11, 23, 3);
}

int main(void)
{
    spvbuf sb;
    spvbuf *b = &sb;

    /* 1. CoreAnimation fixed_frag pattern: reads color(0..2), color(0) dead in OpSelect,
     *    color(1..2) inserted into struct[1..2] then discarded by OpCompositeExtract(0) -> LIVE = 0. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);         /* color(0) read */
    INS(b, 61, 9, 34, 21);
    INS(b, 98, 4, 35, 34, 14);         /* color(1) read */
    INS(b, 61, 9, 36, 22);
    INS(b, 98, 4, 37, 36, 14);         /* color(2) read */
    INS(b, 169, 4, 38, 16, 15, 33);    /* dead OpSelect of color(0) */
    INS(b, 169, 4, 39, 16, 15, 35);
    INS(b, 169, 4, 40, 16, 15, 37);
    INS(b, 46, 8, 41);                 /* struct undef/null */
    INS(b, 82, 8, 42, 15, 41, 0);      /* struct[0] = solid color (const 15) */
    INS(b, 82, 8, 43, 39, 42, 1);      /* struct[1] = color(1) */
    INS(b, 82, 8, 44, 40, 43, 2);      /* struct[2] = color(2) */
    INS(b, 81, 4, 45, 44, 0);          /* extract struct[0] only! */
    INS(b, 62, 23, 45);                /* store to Output */
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0u,
          "CoreAnimation dead color(0..2) with struct[1..2] discarded -> live 0");

    /* 2. Genuine [[color(0)]] programmable blend: color(0) flows through OpFAdd -> Output -> LIVE = 0x1. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);
    INS(b, 61, 9, 34, 21);
    INS(b, 98, 4, 35, 34, 14);
    INS(b, 129, 4, 36, 33, 15);        /* OpFAdd color(0) + const */
    INS(b, 62, 23, 36);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x3u) == 0x1u,
          "Live color(0) + dead color(1) -> live 0x1");

    /* 3. Only color(1) and color(2) live via OpPhi -> LIVE = 0x6 (matches 55d1457e uber-shader). */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);         /* color(0) dead */
    INS(b, 61, 9, 34, 21);
    INS(b, 98, 4, 35, 34, 14);         /* color(1) live via Phi */
    INS(b, 61, 9, 36, 22);
    INS(b, 98, 4, 37, 36, 14);         /* color(2) live via Phi */
    INS(b, 245, 4, 38, 35, 31, 37, 31);
    INS(b, 62, 23, 38);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0x6u,
          "Dead color(0) + live color(1..2) via OpPhi -> live 0x6");

    /* 4. Live through local Function-scope variable store + load -> LIVE = 0x1. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 59, 12, 32, 7);             /* local var */
    INS(b, 61, 9, 33, 20);
    INS(b, 98, 4, 34, 33, 14);
    INS(b, 62, 32, 34);                /* store color(0) to local */
    INS(b, 61, 4, 35, 32);             /* load local */
    INS(b, 62, 23, 35);                /* store to Output */
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0x1u,
          "Live color(0) through Function-scope local var -> live 0x1");

    /* 5. Live through OpBranchConditional (control-flow dependency) -> LIVE = 0x2. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 21);
    INS(b, 98, 4, 33, 32, 14);         /* color(1) */
    INS(b, 81, 3, 34, 33, 0);          /* extract x */
    INS(b, 186, 7, 35, 34, 34);        /* OpFOrdGreaterThan -> bool */
    INS(b, 250, 35, 36, 36);           /* OpBranchConditional on color(1).x */
    INS(b, 248, 36);
    INS(b, 62, 23, 15);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0x2u,
          "Control-flow dependence on color(1) via OpBranchConditional -> live 0x2");

    /* 6. OpVectorShuffle literal lane indices do NOT create false-positive taint. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);         /* dead color(0) at id 33 */
    INS(b, 79, 4, 34, 15, 15, 0, 1, 2, 3);
    INS(b, 62, 23, 34);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x1u) == 0u,
          "OpVectorShuffle on const with dead color(0) -> live 0");

    /* 7. Conservative bail-out on OpFunctionCall -> returns full declared_mask unchanged. */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);
    INS(b, 57, 1, 34, 30);             /* OpFunctionCall -> bail out */
    INS(b, 62, 23, 15);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0x7u,
          "OpFunctionCall conservatively returns full declared_mask");

    /* 8. Conservative bail-out on malformed / truncated SPIR-V. */
    CHECK(nvmtl_spirv_live_fetch_mask(NULL, 0, 0x3u) == 0x3u, "NULL input returns declared_mask");
    b->w[0] = 0xdeadbeefu;
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x5u) == 0x5u, "bad magic returns declared_mask");

    /* 9. Struct field extraction DOES preserve live color(0) when extracted from field 0! */
    preamble(b, 64);
    INS(b, 54, 1, 30, 0, 2);
    INS(b, 248, 31);
    INS(b, 61, 9, 32, 20);
    INS(b, 98, 4, 33, 32, 14);
    INS(b, 46, 8, 41);
    INS(b, 82, 8, 42, 33, 41, 0);      /* struct[0] = color(0) */
    INS(b, 82, 8, 43, 15, 42, 1);      /* struct[1] = const */
    INS(b, 81, 4, 44, 43, 0);          /* extract struct[0] -> color(0)! */
    INS(b, 62, 23, 44);
    INS0(b, 253);
    INS0(b, 56);
    CHECK(nvmtl_spirv_live_fetch_mask(b->w, b->n, 0x7u) == 0x1u,
          "Struct[0] = color(0) extracted via OpCompositeExtract(0) -> live 0x1");

    if (g_fail) {
        fprintf(stderr, "test_fetch_liveness: FAILED (%d failed, %d passed)\n", g_fail, g_pass);
        return 1;
    }
    printf("test_fetch_liveness: PASS (%d checks)\n", g_pass);
    return 0;
}
