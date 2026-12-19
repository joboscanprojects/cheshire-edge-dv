// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P3, paso 2: coprocesador CV-X-IF propio (edge_cvxif_coprocessor) en placa.
//
// Instrucciones (opcode custom-3 = 0x7B, funct3 = 1, tipo R):
//   funct7 = 0x10  dot8    rd, rs1, rs2   rd = sum_i u8(rs1.b[i]) * s8(rs2.b[i])     (8 MAC)
//   funct7 = 0x11  requant rd, rs1, rs2   rd = clamp((acc*M + 2^(sh-1)) >> sh, 0, 255)
//                                          acc = s32(rs1), M = rs2[15:0], sh = rs2[21:16]
// 1) casos limite y aleatorios contra la referencia en C (la misma rq() de eyenet.c)
// 2) micro-benchmark de un producto escalar tipo pw1x1 (64 canales x 64 salidas):
//    bucle escalar frente a dot8 + add, y requant en C frente a la instruccion.
//
//   make sw/tests/edge_cvxif_test.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

// Sin "volatile": son funciones puras y el compilador puede planificarlas y desenrollar
#define DOT8(a, b) ({ int64_t _r; \
    asm(".insn r 0x7b, 1, 0x10, %0, %1, %2" : "=r"(_r) : "r"(a), "r"(b)); _r; })
#define REQUANT(acc, ms) ({ uint64_t _r; \
    asm(".insn r 0x7b, 1, 0x11, %0, %1, %2" : "=r"(_r) : "r"(acc), "r"(ms)); _r; })
// Marcador para la ILA: un dot8 con rs1 = 0xDEADBEEFCAFEF00D justo antes del benchmark
#define MARK_ILA() do { uint64_t _r; asm volatile(".insn r 0x7b, 1, 0x10, %0, %1, %2" : "=r"(_r) : "r"(0xDEADBEEFCAFEF00Dull), "r"(0ull)); } while (0)
#define RQ_OPS(m, sh) ((uint64_t)((m) & 0xFFFF) | ((uint64_t)((sh) & 0x3F) << 16))

// ---------------------------------------------------------------- referencias en C
static int64_t ref_dot8(uint64_t a, uint64_t w) {
    int64_t s = 0;
    for (int i = 0; i < 8; ++i) s += (int64_t)(uint8_t)(a >> 8 * i) * (int8_t)(w >> 8 * i);
    return s;
}

static inline uint8_t rq(int32_t acc, int32_t m, uint8_t sh) {     // identica a eyenet.c
    int64_t v = ((int64_t)acc * m + ((int64_t)1 << (sh - 1))) >> sh;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static uint64_t lcg = 0x1234567887654321ull;
static uint64_t rnd(void) {
    lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
    return lcg ^ (lcg >> 29);
}

static uint64_t rep8(uint8_t b) { return 0x0101010101010101ull * b; }

// ---------------------------------------------------------------- benchmark pw1x1
#define CIN  64
#define COUT 64
static uint8_t x_hwc[CIN] __attribute__((aligned(8)));          // 1 pixel, canales contiguos
static int8_t  w_oc[COUT][CIN] __attribute__((aligned(8)));
static int32_t bias[COUT], mul[COUT];
static uint8_t shf[COUT], y_ref[COUT], y_cop[COUT];

static void pw_scalar(void) {
    for (int o = 0; o < COUT; ++o) {
        int32_t acc = bias[o];
        for (int c = 0; c < CIN; ++c) acc += (int32_t)x_hwc[c] * w_oc[o][c];
        y_ref[o] = rq(acc, mul[o], shf[o]);
    }
}

static void pw_dot8(void) {
    const uint64_t *x = (const uint64_t *)x_hwc;
    for (int o = 0; o < COUT; ++o) {
        const uint64_t *w = (const uint64_t *)w_oc[o];
        int64_t acc = bias[o];
        for (int c = 0; c < CIN / 8; ++c) acc += DOT8(x[c], w[c]);
        y_cop[o] = (uint8_t)REQUANT(acc, RQ_OPS(mul[o], shf[o]));
    }
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== P3 paso 2: coprocesador edge_cvxif (dot8 / requant) ==\r\n");
    int fails = 0, bad;

    // 1a) dot8: casos limite (todas las combinaciones de 5 valores) + aleatorios
    static const uint8_t ua[5] = {0, 1, 127, 128, 255};
    static const uint8_t sw[5] = {0, 1, 127, 0x80, 0xFF};
    bad = 0;
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 5; ++j) {
            uint64_t a = rep8(ua[i]), w = rep8(sw[j]);
            if (DOT8(a, w) != ref_dot8(a, w)) bad++;
        }
    for (int i = 0; i < 10000; ++i) {
        uint64_t a = rnd(), w = rnd();
        int64_t got = DOT8(a, w), exp = ref_dot8(a, w);
        if (got != exp && bad++ < 3)
            printf("  dot8 %lx . %lx -> %ld (esperado %ld)\r\n", (unsigned long)a, (unsigned long)w,
                   (long)got, (long)exp);
    }
    printf("dot8     10025 casos: %s (%d fallos)\r\n", bad ? "FALLO" : "OK", bad);
    fails += bad;

    // 1b) requant: rango real de la red (M en [2^14, 2^15], sh en [18, 27]) y rango amplio
    bad = 0;
    for (int i = 0; i < 10000; ++i) {
        uint64_t r = rnd();
        int32_t acc = (i & 1) ? (int32_t)r : (int32_t)(r % (1u << 23)) - (1 << 20);
        int32_t m = (i & 1) ? (int32_t)((r >> 32) & 0xFFFF) : (1 << 14) + (int32_t)((r >> 32) % (1 << 14));
        uint8_t sh = (i & 1) ? (uint8_t)(1 + (r >> 48) % 47) : (uint8_t)(18 + (r >> 48) % 10);
        uint8_t got = (uint8_t)REQUANT((uint64_t)(int64_t)acc, RQ_OPS(m, sh)), exp = rq(acc, m, sh);
        if (got != exp && bad++ < 3)
            printf("  requant acc=%d M=%d sh=%d -> %d (esperado %d)\r\n", acc, m, sh, got, exp);
    }
    printf("requant  10000 casos: %s (%d fallos)\r\n", bad ? "FALLO" : "OK", bad);
    fails += bad;

    // 2) benchmark pw1x1: 1 pixel x 64 canales de entrada x 64 de salida = 4096 MAC
    for (int c = 0; c < CIN; ++c) x_hwc[c] = (uint8_t)rnd();
    for (int o = 0; o < COUT; ++o) {
        for (int c = 0; c < CIN; ++c) w_oc[o][c] = (int8_t)rnd();
        bias[o] = (int32_t)(rnd() % 20000) - 10000;
        mul[o] = (1 << 14) + (int32_t)(rnd() % (1 << 14));
        shf[o] = 21;
    }
    pw_scalar();                                     // calienta caches
    pw_dot8();
    uint64_t t0 = get_mcycle();
    for (int k = 0; k < 10; ++k) pw_scalar();
    uint64_t t_sc = get_mcycle() - t0;
    t0 = get_mcycle();
    MARK_ILA();
    for (int k = 0; k < 10; ++k) pw_dot8();
    uint64_t t_cp = get_mcycle() - t0;
    bad = 0;
    for (int o = 0; o < COUT; ++o) bad += y_ref[o] != y_cop[o];
    printf("pw1x1 64x64 (x10): escalar %d ciclos, dot8 %d ciclos -> x%d.%d\r\n", (int)t_sc,
           (int)t_cp, (int)(t_sc / t_cp), (int)(t_sc * 10 / t_cp % 10));
    printf("  ciclos/MAC: escalar %d.%02d, dot8 %d.%02d; salidas iguales: %s\r\n",
           (int)(t_sc / 40960), (int)(t_sc * 100 / 40960 % 100),
           (int)(t_cp / 40960), (int)(t_cp * 100 / 40960 % 100), bad ? "NO" : "SI");
    fails += bad;

    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
