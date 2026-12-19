// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// cheshire-edge-dv · P2 · driver de edge_npu (acelerador desacoplado con DMA propio).
//
// La CPU deja en memoria X [C][P] uint8, W traspuesta [C][O8] int8 y PR [O8] {sh, M, b},
// escribe los registros, lanza y espera. Todas las direcciones deben estar por debajo de 4 GB
// y alineadas a 8 bytes. Limites (ver docs/p2-diseno-edge-npu.md):
//   P multiplo de 8, C*P/8 <= 4096, C*O8/8 <= 512, O8 <= 64,
//   uint8: O*P/8 <= 4096   int32: O*P/2 <= 4096
//
// Coherencia: la D$ de CVA6 es write-through, asi que lo que escribe la CPU ya va a memoria;
// el fence antes de lanzar vacia el buffer de escritura. Despues de terminar, otro fence
// invalida la D$ para que la CPU no lea una copia antigua de Y.
#pragma once
#include <stdint.h>

#define EDGE_NPU_BASE    0x44000000UL
#define EDGE_NPU_VERSION 0x4E500001u

#define NPU_CTRL    0x00
#define NPU_STATUS  0x04
#define NPU_X_ADDR  0x08
#define NPU_W_ADDR  0x0C
#define NPU_P_ADDR  0x10
#define NPU_Y_ADDR  0x14
#define NPU_DIMS0   0x18
#define NPU_DIMS1   0x1C
#define NPU_MODE    0x20
#define NPU_CYCLES  0x24
#define NPU_VER     0x28

#define NPU_ST_BUSY 1u
#define NPU_ST_DONE 2u
#define NPU_ST_ERR  4u

#if defined(__riscv)
static inline volatile uint32_t *npu_reg(unsigned off) {
    return (volatile uint32_t *)(EDGE_NPU_BASE + off);
}
static inline uint32_t npu_rd(unsigned off) { return *npu_reg(off); }
static inline void npu_wr(unsigned off, uint32_t v) { *npu_reg(off) = v; }

static inline int npu_present(void) { return npu_rd(NPU_VER) == EDGE_NPU_VERSION; }
#endif

static inline unsigned npu_o8(unsigned O) { return (O + 7u) & ~7u; }

// Prepara (una vez, al iniciar) los pesos traspuestos y los parametros de recuantizacion.
// w: int8 [O][C] (como en eyenet.c). wt: int8 [C][O8]. pr: uint64 [O8].
static inline void npu_pack_layer(const int8_t *w, const int32_t *b, const int32_t *m,
                                  const int32_t *sh, unsigned C, unsigned O,
                                  int8_t *wt, uint64_t *pr) {
    unsigned O8 = npu_o8(O);
    for (unsigned c = 0; c < C; ++c)
        for (unsigned o = 0; o < O8; ++o) wt[c * O8 + o] = o < O ? w[o * C + c] : 0;
    for (unsigned o = 0; o < O8; ++o)
        pr[o] = o < O ? ((uint64_t)(uint32_t)b[o] | ((uint64_t)(m[o] & 0xFFFF) << 32) |
                         ((uint64_t)(sh[o] & 0x3F) << 48))
                      : 0;
}

#if defined(__riscv)
// Lanza sin esperar (la CPU puede hacer otra cosa mientras tanto).
static inline void npu_start(const void *x, const void *wt, const void *pr, void *y,
                             unsigned C, unsigned O, unsigned P, int int32_out) {
    asm volatile("fence" ::: "memory");
    npu_wr(NPU_X_ADDR, (uint32_t)(uintptr_t)x);
    npu_wr(NPU_W_ADDR, (uint32_t)(uintptr_t)wt);
    npu_wr(NPU_P_ADDR, (uint32_t)(uintptr_t)pr);
    npu_wr(NPU_Y_ADDR, (uint32_t)(uintptr_t)y);
    npu_wr(NPU_DIMS0, (C & 0xFF) | ((O & 0xFF) << 8));
    npu_wr(NPU_DIMS1, P & 0xFFFF);
    npu_wr(NPU_MODE, int32_out ? 1 : 0);
    npu_wr(NPU_CTRL, 1);
}

// Espera el final. Devuelve los ciclos del acelerador, o -1 si hubo error AXI.
static inline int32_t npu_wait(void) {
    uint32_t st;
    while ((st = npu_rd(NPU_STATUS)) & NPU_ST_BUSY) {}
    npu_wr(NPU_STATUS, NPU_ST_DONE);       // done es W1C
    asm volatile("fence" ::: "memory");    // invalida la D$ antes de leer Y
    return (st & NPU_ST_ERR) ? -1 : (int32_t)npu_rd(NPU_CYCLES);
}

static inline int32_t npu_run(const void *x, const void *wt, const void *pr, void *y,
                              unsigned C, unsigned O, unsigned P, int int32_out) {
    npu_start(x, wt, pr, y, C, O, P, int32_out);
    return npu_wait();
}
#else
// ---- Modelo software para el PC (pruebas del driver y del empaquetado sin placa): lee la
// memoria exactamente con el formato del hardware (X [C][P], W [C][O8], PR [O8]).
static inline int npu_present(void) { return 1; }
static inline int32_t npu_run(const void *x, const void *wt, const void *pr, void *y,
                              unsigned C, unsigned O, unsigned P, int int32_out) {
    const uint8_t *xb = (const uint8_t *)x;
    const int8_t *wb = (const int8_t *)wt;
    const uint64_t *pw = (const uint64_t *)pr;
    unsigned O8 = npu_o8(O);
    for (unsigned o = 0; o < O; ++o) {
        int32_t b = (int32_t)(uint32_t)pw[o];
        int64_t m = (int64_t)((pw[o] >> 32) & 0xFFFF);
        unsigned sh = (unsigned)((pw[o] >> 48) & 0x3F);
        for (unsigned p = 0; p < P; ++p) {
            int32_t s = b;
            for (unsigned c = 0; c < C; ++c) s += (int32_t)wb[c * O8 + o] * (int32_t)xb[c * P + p];
            if (int32_out) ((int32_t *)y)[o * P + p] = s;
            else {
                int64_t v = ((int64_t)s * m + (sh ? (1ll << (sh - 1)) : 0)) >> sh;
                ((uint8_t *)y)[o * P + p] = v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
            }
        }
    }
    return (int32_t)(C * (P / 8) * (O8 / 8));
}
#endif
