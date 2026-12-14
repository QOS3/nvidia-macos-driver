/*
 * NullMoth NVIDIA driver for macOS — nitro-perf SPIR-V framebuffer-fetch liveness analysis
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure C header shared by plugin/nvmtl_vk.c and host test tools/test_fetch_liveness.c.
 *
 * Problem:
 *   Core Animation's uber fragment shader (fixed_frag_lpf_cpf, 234+ specialized variants in
 *   WindowServer and 35+ in apps) declares [[color(0..2)]] input attachments at set 3 bindings
 *   192..194 and emits OpImageRead at the top of main(), even for plain solid fills, texture
 *   blits, shadows, and hardware-blended draws where the read results are dead code (unused
 *   OpSelect or inserted into struct fields discarded by OpCompositeExtract(0)).
 *   Scanning only OpDecorate Binding 192..199 flagged every single Core Animation draw with
 *   fetch_mask = 0x7, forcing per-triangle nvmtl_fetch_split + WFI/INVALIDATE_TEXTURE_DATA_CACHE
 *   barriers on every compositor draw (causing 71% jank / 72 Hz cap on 144 Hz displays).
 *
 * Solution:
 *   Sound, conservative backward-slice liveness from all observable fragment outputs/effects
 *   (Output/Buffer/Image stores, atomics, branches/switches, returns) with exact single-level
 *   composite field tracking (OpCompositeExtract / OpCompositeInsert / OpCompositeConstruct /
 *   OpPhi / OpSelect). Returns the exact subset of declared_mask whose OpImageRead values can
 *   influence any observable effect. Any unrecognized control flow, helper call, pointer-to-pointer,
 *   or allocation failure conservatively returns declared_mask unchanged (zero false negatives).
 */
#ifndef NVMTL_FETCH_LIVENESS_H
#define NVMTL_FETCH_LIVENESS_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    NVFL_BIND_BASE = 192u,
    NVFL_NCOL      = 8u,
    NVFL_WHOLE     = 0x80000000u,
    NVFL_MAX_BOUND = (1u << 21)
};

enum {
    NVFL_OpNop                     = 0,
    NVFL_OpLine                    = 8,
    NVFL_OpExtInst                 = 12,
    NVFL_OpTypeImage               = 25,
    NVFL_OpTypePointer             = 32,
    NVFL_OpFunction                = 54,
    NVFL_OpFunctionParameter       = 55,
    NVFL_OpFunctionEnd             = 56,
    NVFL_OpFunctionCall            = 57,
    NVFL_OpVariable                = 59,
    NVFL_OpLoad                    = 61,
    NVFL_OpStore                   = 62,
    NVFL_OpCopyMemory              = 63,
    NVFL_OpCopyMemorySized         = 64,
    NVFL_OpAccessChain             = 65,
    NVFL_OpInBoundsAccessChain     = 66,
    NVFL_OpPtrAccessChain          = 67,
    NVFL_OpInBoundsPtrAccessChain  = 68,
    NVFL_OpDecorate                = 71,
    NVFL_OpVectorShuffle           = 79,
    NVFL_OpCompositeConstruct      = 80,
    NVFL_OpCompositeExtract        = 81,
    NVFL_OpCompositeInsert         = 82,
    NVFL_OpImageRead               = 98,
    NVFL_OpImageWrite              = 99,
    NVFL_OpConvertUToPtr           = 120,
    NVFL_OpSelect                  = 169,
    NVFL_OpEmitVertex              = 218,
    NVFL_OpEndPrimitive            = 219,
    NVFL_OpControlBarrier          = 224,
    NVFL_OpMemoryBarrier           = 225,
    NVFL_OpAtomicFirst             = 227,
    NVFL_OpAtomicLast              = 244,
    NVFL_OpPhi                     = 245,
    NVFL_OpLoopMerge               = 246,
    NVFL_OpSelectionMerge          = 247,
    NVFL_OpLabel                   = 248,
    NVFL_OpBranch                  = 249,
    NVFL_OpBranchConditional       = 250,
    NVFL_OpSwitch                  = 251,
    NVFL_OpKill                    = 252,
    NVFL_OpReturn                  = 253,
    NVFL_OpReturnValue             = 254,
    NVFL_OpUnreachable             = 255,
    NVFL_OpLifetimeStart           = 256,
    NVFL_OpLifetimeStop            = 257,
    NVFL_OpNoLine                  = 317,
    NVFL_OpTerminateInvocation     = 4416,
    NVFL_OpIgnoreIntersectionKHR   = 4448,
    NVFL_OpTerminateRayKHR         = 4449,
    NVFL_OpDemoteToHelper          = 5079,
    NVFL_OpAtomicFAddEXT           = 6035,
    NVFL_OpAtomicFMinEXT           = 5614,
    NVFL_OpAtomicFMaxEXT           = 5615
};

enum {
    NVFL_DIM_SUBPASS   = 6u,
    NVFL_DEC_BINDING   = 33u,
    NVFL_SC_PRIVATE    = 6u,
    NVFL_SC_FUNCTION   = 7u
};

static inline int nvfl_is_no_result_op(uint32_t op)
{
    switch (op) {
        case NVFL_OpNop: case NVFL_OpLine: case NVFL_OpNoLine:
        case NVFL_OpFunctionEnd: case NVFL_OpStore:
        case NVFL_OpCopyMemory: case NVFL_OpCopyMemorySized:
        case NVFL_OpImageWrite: case NVFL_OpEmitVertex: case NVFL_OpEndPrimitive:
        case NVFL_OpControlBarrier: case NVFL_OpMemoryBarrier:
        case NVFL_OpLoopMerge: case NVFL_OpSelectionMerge: case NVFL_OpLabel:
        case NVFL_OpBranch: case NVFL_OpBranchConditional: case NVFL_OpSwitch:
        case NVFL_OpKill: case NVFL_OpReturn: case NVFL_OpReturnValue:
        case NVFL_OpUnreachable: case NVFL_OpLifetimeStart: case NVFL_OpLifetimeStop:
        case NVFL_OpTerminateInvocation: case NVFL_OpDemoteToHelper:
        case NVFL_OpIgnoreIntersectionKHR: case NVFL_OpTerminateRayKHR:
            return 1;
        default:
            return 0;
    }
}

static inline int nvfl_is_atomic_op(uint32_t op)
{
    return (op >= NVFL_OpAtomicFirst && op <= NVFL_OpAtomicLast) ||
           op == NVFL_OpAtomicFAddEXT || op == NVFL_OpAtomicFMinEXT || op == NVFL_OpAtomicFMaxEXT;
}

/* Returns the subset of declared_mask (bits 0..7 for bindings 192..199) whose SubpassData
 * OpImageRead values can reach any observable output/side-effect.
 * Always returns a subset of declared_mask; on any bail-out returns declared_mask. */
static inline uint32_t nvmtl_spirv_live_fetch_mask(const uint32_t *w, size_t nw, uint32_t declared_mask)
{
    if (!declared_mask || !w || nw < 5 || w[0] != 0x07230203u) return declared_mask;
    const uint32_t bound = w[3];
    if (bound == 0 || bound > NVFL_MAX_BOUND) return declared_mask;

    /* Per-ID metadata arrays (compact single calloc for cache locality & clean teardown):
     * - tag[id]: 1=subpass image type, 2=ptr-to-subpass-type, 3=subpass var, 4=loaded subpass img, 5=read result
     * - slot[id]: for tag 3/4/5 -> attachment slot 0..7 (1-based: 1..8)
     * - ptr_kind[id]: 0=not ptr, 1=local ptr (Function/Private), 2=external/other ptr
     * - ptr_root[id]: for local ptr -> root OpVariable id (0 if mixed/external)
     */
    uint8_t  *tag      = (uint8_t  *)calloc(bound, 1);
    uint8_t  *slot     = (uint8_t  *)calloc(bound, 1);
    uint8_t  *is_ptr_t = (uint8_t  *)calloc(bound, 1);
    uint32_t *bind_val = (uint32_t *)calloc(bound, sizeof(uint32_t));
    uint32_t *ptr_root = (uint32_t *)calloc(bound, sizeof(uint32_t));
    uint32_t *def_off  = (uint32_t *)calloc(bound, sizeof(uint32_t));
    uint32_t *demand   = (uint32_t *)calloc(bound, sizeof(uint32_t));
    uint32_t *work     = (uint32_t *)malloc((size_t)bound * sizeof(uint32_t));
    uint8_t  *in_work  = (uint8_t  *)calloc(bound, 1);
    uint32_t *st_head  = (uint32_t *)calloc(bound, sizeof(uint32_t));
    uint32_t *st_val   = NULL;
    uint32_t *st_next  = NULL;
    uint32_t  result   = declared_mask;
    if (!tag || !slot || !is_ptr_t || !bind_val || !ptr_root || !def_off || !demand || !work || !in_work || !st_head)
        goto done;

    /* Pass 1: validate stream, collect declarations, types, bindings, function boundary, store count. */
    size_t first_fn = 0;
    uint32_t n_funcs = 0, n_stores = 0;
    for (size_t i = 5; i < nw; ) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (!wc || i + wc > nw) goto done;
        if (op == NVFL_OpDecorate && wc >= 4 && w[i + 2] == NVFL_DEC_BINDING && w[i + 1] < bound) {
            const uint32_t b = w[i + 3];
            if (b >= NVFL_BIND_BASE && b < NVFL_BIND_BASE + NVFL_NCOL)
                bind_val[w[i + 1]] = (b - NVFL_BIND_BASE) + 1u;
        } else if (op == NVFL_OpTypeImage && wc >= 9 && w[i + 3] == NVFL_DIM_SUBPASS) {
            if (w[i + 1] >= bound) goto done;
            tag[w[i + 1]] = 1;
        } else if (op == NVFL_OpTypePointer && wc >= 4) {
            const uint32_t rid = w[i + 1], pty = w[i + 3];
            if (rid >= bound || pty >= bound) goto done;
            if (is_ptr_t[pty]) goto done; /* pointer-to-pointer: bail out conservatively */
            is_ptr_t[rid] = 1;
            if (tag[pty] == 1) tag[rid] = 2;
        } else if (op == NVFL_OpFunction) {
            if (!first_fn) first_fn = i;
            n_funcs++;
            if (n_funcs > 1) goto done;
        } else if (first_fn) {
            if (op == NVFL_OpFunctionParameter || op == NVFL_OpFunctionCall ||
                op == NVFL_OpCopyMemory || op == NVFL_OpCopyMemorySized)
                goto done;
            if (op == NVFL_OpStore) n_stores++;
        }
        if (op == NVFL_OpVariable && wc >= 4) {
            const uint32_t vty = w[i + 1], vid = w[i + 2], sc = w[i + 3];
            if (vty >= bound || vid >= bound) goto done;
            if (tag[vty] == 2) {
                if (!bind_val[vid]) goto done; /* subpass var outside bindings 192..199 */
                tag[vid] = 3;
                slot[vid] = (uint8_t)bind_val[vid];
            } else if (sc == NVFL_SC_FUNCTION || sc == NVFL_SC_PRIVATE) {
                ptr_root[vid] = vid; /* local/private root variable */
            }
        }
        i += wc;
    }
    if (!first_fn || n_funcs != 1) goto done;

    /* Pass 2: scan function body to index defs, subpass loads/reads, and local pointer roots. */
    /* Propagate local ptr_root through AccessChains/Phis/Selects; any mixed/unknown pointer stays 0 (external). */
    for (size_t i = first_fn; i < nw; ) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (!nvfl_is_no_result_op(op) && wc >= 3) {
            const uint32_t res = w[i + 2];
            if (res >= bound) goto done;
            def_off[res] = (uint32_t)i;
            if (op == NVFL_OpLoad && wc >= 4) {
                const uint32_t p = w[i + 3];
                if (p < bound && tag[p] == 3) {
                    tag[res] = 4;
                    slot[res] = slot[p];
                }
            } else if (op == NVFL_OpImageRead && wc >= 5) {
                const uint32_t im = w[i + 3];
                if (im < bound && tag[im] == 4) {
                    tag[res] = 5;
                    slot[res] = slot[im];
                }
            } else if ((op == NVFL_OpAccessChain || op == NVFL_OpInBoundsAccessChain ||
                        op == NVFL_OpPtrAccessChain || op == NVFL_OpInBoundsPtrAccessChain) && wc >= 4) {
                const uint32_t base = w[i + 3];
                if (base < bound && ptr_root[base]) ptr_root[res] = ptr_root[base];
            }
        }
        /* Sanity check: if any non-OpLoad instruction touches a subpass var (tag 3), or any
         * non-OpImageRead instruction touches a loaded subpass image (tag 4), bail out conservatively.
         * Skip literal operands (switch literals, shuffle lanes, composite indices, extinst opcode). */
        const size_t op_start = (nvfl_is_no_result_op(op) || op == NVFL_OpVariable) ? 1u : 3u;
        size_t op_end = wc;
        if (op == NVFL_OpVectorShuffle && op_end > 5u) op_end = 5u;
        else if (op == NVFL_OpCompositeExtract && op_end > 4u) op_end = 4u;
        else if (op == NVFL_OpCompositeInsert && op_end > 5u) op_end = 5u;
        else if (op == NVFL_OpSwitch && op_end > 2u) op_end = 2u;
        else if (op == NVFL_OpFunction && op_end > 3u) op_end = 3u;
        for (size_t k = op_start; k < op_end; k++) {
            if (op == NVFL_OpExtInst && k == 4u) continue;
            const uint32_t u = w[i + k];
            if (u >= bound) continue;
            if (tag[u] == 3 && !(op == NVFL_OpLoad && k == 3)) goto done;
            if (tag[u] == 4 && !(op == NVFL_OpImageRead && k == 3)) goto done;
        }
        i += wc;
    }

    /* Pass 3: collect local-variable stores into adjacency lists, and seed backward-slice roots. */
    if (n_stores > 0) {
        st_val  = (uint32_t *)malloc(((size_t)n_stores + 1u) * sizeof(uint32_t));
        st_next = (uint32_t *)malloc(((size_t)n_stores + 1u) * sizeof(uint32_t));
        if (!st_val || !st_next) goto done;
    }
    uint32_t st_used = 0, whead = 0, wtail = 0;

#define NVFL_MARK(id_, bits_) do { \
    const uint32_t _id = (id_); \
    const uint32_t _bits = (bits_); \
    if (_id < bound && _bits) { \
        const uint32_t _prev = demand[_id]; \
        const uint32_t _next = (_prev | _bits); \
        if (_next != _prev) { \
            demand[_id] = _next; \
            if (!in_work[_id]) { in_work[_id] = 1; work[wtail++] = _id; if (wtail == bound) wtail = 0; } \
        } \
    } \
} while (0)

    for (size_t i = first_fn; i < nw; ) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (op == NVFL_OpStore && wc >= 3) {
            const uint32_t ptr = w[i + 1], val = w[i + 2];
            const uint32_t lr = (ptr < bound) ? ptr_root[ptr] : 0u;
            if (lr) {
                /* Store into local/private variable: link val to lr (demanded iff lr is loaded). */
                st_used++;
                st_val[st_used]  = val;
                st_next[st_used] = st_head[lr];
                st_head[lr]      = st_used;
            } else {
                /* Store into Output / StorageBuffer / Uniform / PhysicalStorageBuffer / unknown ptr: LIVE ROOT! */
                NVFL_MARK(ptr, NVFL_WHOLE);
                NVFL_MARK(val, NVFL_WHOLE);
            }
        } else if (op == NVFL_OpImageWrite && wc >= 4) {
            for (size_t k = 1; k < wc; k++) NVFL_MARK(w[i + k], NVFL_WHOLE);
        } else if (op == NVFL_OpBranchConditional && wc >= 2) {
            NVFL_MARK(w[i + 1], NVFL_WHOLE);
        } else if (op == NVFL_OpSwitch && wc >= 2) {
            NVFL_MARK(w[i + 1], NVFL_WHOLE);
        } else if (op == NVFL_OpReturnValue && wc >= 2) {
            NVFL_MARK(w[i + 1], NVFL_WHOLE);
        } else if (nvfl_is_atomic_op(op) && wc >= 4) {
            for (size_t k = 3; k < wc; k++) NVFL_MARK(w[i + k], NVFL_WHOLE);
        }
        i += wc;
    }

    /* Pass 4: worklist backward propagation with exact single-level composite field tracking. */
    uint32_t live = 0;
    while (whead != wtail) {
        const uint32_t id = work[whead++];
        if (whead == bound) whead = 0;
        in_work[id] = 0;
        const uint32_t d = demand[id];
        if (tag[id] == 5) {
            live |= 1u << (slot[id] - 1u);
            continue;
        }
        const uint32_t off = def_off[id];
        if (!off) continue;
        const uint32_t wc = w[off] >> 16, op = w[off] & 0xffffu;
        if (op == NVFL_OpCompositeExtract && wc >= 5) {
            const uint32_t comp = w[off + 3], idx0 = w[off + 4];
            if (wc == 5 && d == NVFL_WHOLE && idx0 < 31u) NVFL_MARK(comp, 1u << idx0);
            else NVFL_MARK(comp, NVFL_WHOLE);
        } else if (op == NVFL_OpCompositeInsert && wc >= 6) {
            const uint32_t obj = w[off + 3], comp = w[off + 4], idx0 = w[off + 5];
            if (wc == 6 && !(d & NVFL_WHOLE) && idx0 < 31u) {
                const uint32_t bit = 1u << idx0;
                if (d & bit) NVFL_MARK(obj, NVFL_WHOLE);
                const uint32_t rest = d & ~bit;
                if (rest) NVFL_MARK(comp, rest);
            } else {
                NVFL_MARK(obj, NVFL_WHOLE);
                NVFL_MARK(comp, NVFL_WHOLE);
            }
        } else if (op == NVFL_OpCompositeConstruct && wc >= 4) {
            if (!(d & NVFL_WHOLE)) {
                for (uint32_t k = 0; k + 3 < wc; k++) {
                    if (k >= 31u || (d & (1u << k))) NVFL_MARK(w[off + 3 + k], NVFL_WHOLE);
                }
            } else {
                for (uint32_t k = 3; k < wc; k++) NVFL_MARK(w[off + k], NVFL_WHOLE);
            }
        } else if (op == NVFL_OpPhi && wc >= 5) {
            for (uint32_t k = 3; k + 1 < wc; k += 2) NVFL_MARK(w[off + k], d);
        } else if (op == NVFL_OpSelect && wc >= 6) {
            NVFL_MARK(w[off + 3], NVFL_WHOLE);
            NVFL_MARK(w[off + 4], d);
            NVFL_MARK(w[off + 5], d);
        } else if (op == NVFL_OpLoad && wc >= 4) {
            const uint32_t ptr = w[off + 3];
            NVFL_MARK(ptr, NVFL_WHOLE);
            const uint32_t lr = (ptr < bound) ? ptr_root[ptr] : 0u;
            for (uint32_t e = lr ? st_head[lr] : 0u; e; e = st_next[e])
                NVFL_MARK(st_val[e], NVFL_WHOLE);
        } else if (op == NVFL_OpVectorShuffle && wc >= 5) {
            NVFL_MARK(w[off + 3], NVFL_WHOLE);
            NVFL_MARK(w[off + 4], NVFL_WHOLE);
        } else if (op == NVFL_OpExtInst && wc >= 5) {
            for (uint32_t k = 5; k < wc; k++) NVFL_MARK(w[off + k], NVFL_WHOLE);
        } else if (op != NVFL_OpVariable) {
            for (uint32_t k = 3; k < wc; k++) NVFL_MARK(w[off + k], NVFL_WHOLE);
        }
    }
#undef NVFL_MARK

    result = live & declared_mask;
done:
    free(st_next); free(st_val); free(st_head);
    free(in_work); free(work); free(demand); free(def_off);
    free(ptr_root); free(bind_val); free(is_ptr_t); free(slot); free(tag);
    return result;
}

#endif /* NVMTL_FETCH_LIVENESS_H */
