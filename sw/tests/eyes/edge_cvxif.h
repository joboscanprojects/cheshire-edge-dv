// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// cheshire-edge-dv · P3 · Instrucciones del coprocesador CV-X-IF edge_cvxif
//
//   EDGE_DOT8(a, w)       = sum_{i=0..7} u8(a.b[i]) * s8(w.b[i])                 (int64_t)
//   EDGE_REQUANT(acc, ms) = clamp((s32(acc)*M + 2^(sh-1)) >> sh, 0, 255)          (uint8_t)
//   EDGE_RQ_OPS(M, sh)    = operando rs2 de requant: M en [15:0], sh en [21:16]
//
// En RISC-V se emiten con .insn (opcode custom-3 = 0x7B, funct3 = 1, funct7 = 0x10 / 0x11).
// Fuera de RISC-V (o con EDGE_CVXIF_SOFT) se usan funciones C con la misma aritmetica, para
// probar los kernels en el PC contra los golden.
#pragma once
#include <stdint.h>

#define EDGE_RQ_OPS(m, sh) ((uint64_t)((uint32_t)(m) & 0xFFFFu) | ((uint64_t)((sh) & 0x3F) << 16))

#if defined(__riscv) && !defined(EDGE_CVXIF_SOFT)

// Sin "volatile": funciones puras, el compilador puede reordenarlas y desenrollar
#define EDGE_DOT8(a, w) ({ int64_t _r; \
    __asm__(".insn r 0x7b, 1, 0x10, %0, %1, %2" : "=r"(_r) : "r"(a), "r"(w)); _r; })
#define EDGE_REQUANT(acc, ms) ({ uint64_t _r; \
    __asm__(".insn r 0x7b, 1, 0x11, %0, %1, %2" : "=r"(_r) : "r"(acc), "r"(ms)); (uint8_t)_r; })

// Variantes con orden fijo para kernels segmentados a mano: GCC no reordena un asm volatile
// respecto a otro, asi que cargas e instrucciones del coprocesador salen en el orden del codigo.
// EDGE_REQUANT_W devuelve la palabra completa (el hardware ya la deja en 0..255): sin andi.
#define EDGE_DOT8_V(a, w) ({ int64_t _r; \
    __asm__ volatile(".insn r 0x7b, 1, 0x10, %0, %1, %2" : "=r"(_r) : "r"(a), "r"(w)); _r; })
#define EDGE_REQUANT_W(acc, ms) ({ uint64_t _r; \
    __asm__ volatile(".insn r 0x7b, 1, 0x11, %0, %1, %2" : "=r"(_r) : "r"(acc), "r"(ms)); _r; })
#define EDGE_LD64(p) ({ uint64_t _v; \
    __asm__ volatile("ld %0, %1" : "=r"(_v) : "m"(*(const uint64_t *)(p))); _v; })

#else

static inline int64_t edge_dot8_soft(uint64_t a, uint64_t w) {
    int64_t s = 0;
    for (int i = 0; i < 8; ++i) s += (int64_t)(uint8_t)(a >> 8 * i) * (int8_t)(w >> 8 * i);
    return s;
}
static inline uint8_t edge_requant_soft(uint64_t acc, uint64_t ms) {
    int64_t m = (int64_t)(ms & 0xFFFF), sh = (int64_t)((ms >> 16) & 0x3F);
    int64_t v = (int64_t)(int32_t)acc * m + (sh ? (int64_t)1 << (sh - 1) : 0);
    v >>= sh;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}
#define EDGE_DOT8(a, w)       edge_dot8_soft((a), (w))
#define EDGE_REQUANT(acc, ms) edge_requant_soft((uint64_t)(acc), (ms))
#define EDGE_DOT8_V(a, w)       edge_dot8_soft((a), (w))
#define EDGE_REQUANT_W(acc, ms) ((uint64_t)edge_requant_soft((uint64_t)(acc), (ms)))
#define EDGE_LD64(p)            (*(const uint64_t *)(p))

#endif
