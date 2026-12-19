// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P2, paso 4: primera prueba en placa de edge_npu (acelerador desacoplado).
//   1) VERSION en 0x4400_0028
//   2) capas 1x1 aleatorias (uint8 e int32) comparadas con la referencia en C
//   3) coherencia: Y se rellena de basura y se lee con la CPU (que la tenia en cache)
//
// Cabe en la SPM (64 KB): buffers ~25 KB.
//   make sw/tests/npu_hello.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"
#include "eyes/edge_npu.h"

#define MAXC 64
#define MAXO 64
#define MAXP 128
#define YBYTES 8192   // uint8: O*P <= 8192; int32: O*P*4 <= 8192

static uint8_t  x[MAXC * MAXP]   __attribute__((aligned(64)));
static int8_t   w[MAXO * MAXC];
static int8_t   wt[MAXC * MAXO]  __attribute__((aligned(64)));
static uint64_t pr[MAXO]         __attribute__((aligned(64)));
static int32_t  b[MAXO], m[MAXO], sh[MAXO];
static uint64_t ybuf[YBYTES / 8];            // Y compartido para uint8 e int32
#define y8  ((uint8_t *)ybuf)
#define y32 ((int32_t *)ybuf)

static uint64_t lcg = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) {
    lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(lcg >> 32);
}

static int32_t ref_acc(unsigned o, unsigned p, unsigned C, unsigned P) {
    int32_t s = b[o];
    for (unsigned c = 0; c < C; ++c) s += (int32_t)w[o * C + c] * (int32_t)x[c * P + p];
    return s;
}

static uint8_t ref_rq(int32_t s, int32_t mm, int32_t ss) {
    int64_t v = (int64_t)s * mm + (ss ? (1ll << (ss - 1)) : 0);
    v >>= ss;
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static int one_layer(unsigned C, unsigned O, unsigned P, int int32_out) {
    for (unsigned i = 0; i < C * P; ++i) x[i] = rnd();
    for (unsigned i = 0; i < O * C; ++i) w[i] = (int8_t)rnd();
    for (unsigned o = 0; o < O; ++o) {
        b[o] = (int32_t)(rnd() % 20001) - 10000;
        m[o] = (int32_t)(rnd() % 32768);
        sh[o] = 12 + rnd() % 12;
    }
    npu_pack_layer(w, b, m, sh, C, O, wt, pr);

    // basura en Y, leida por la CPU para que este en la D$ (prueba de coherencia)
    volatile uint8_t sink = 0;
    unsigned ybytes = O * P * (int32_out ? 4 : 1);
    uint8_t *yb = int32_out ? (uint8_t *)y32 : y8;
    for (unsigned i = 0; i < ybytes; ++i) yb[i] = 0xA5;
    for (unsigned i = 0; i < ybytes; ++i) sink ^= yb[i];

    uint64_t t0 = get_mcycle();
    int32_t cyc = npu_run(x, wt, pr, yb, C, O, P, int32_out);
    uint64_t t1 = get_mcycle();
    if (cyc < 0) { printf("  error AXI\r\n"); return 1; }

    int bad = 0;
    for (unsigned o = 0; o < O; ++o)
        for (unsigned p = 0; p < P; ++p) {
            int32_t s = ref_acc(o, p, C, P);
            int ok = int32_out ? (y32[o * P + p] == s) : (y8[o * P + p] == ref_rq(s, m[o], sh[o]));
            if (!ok && bad++ < 3)
                printf("  o=%d p=%d: hw %d ref %d\r\n", o, p,
                       int32_out ? y32[o * P + p] : y8[o * P + p],
                       int32_out ? s : ref_rq(s, m[o], sh[o]));
        }
    printf("C=%3d O=%3d P=%3d %s: %6d ciclos npu, %6d ciclos cpu  %s\r\n", C, O, P,
           int32_out ? "int32" : "uint8", cyc, (int)(t1 - t0), bad ? "FALLO" : "OK");
    return bad != 0;
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== P2 paso 4: edge_npu en Cheshire ==\r\n");

    uint32_t ver = npu_rd(NPU_VER);
    printf("VERSION = %x %s\r\n", ver, ver == EDGE_NPU_VERSION ? "OK" : "FALLO");
    if (ver != EDGE_NPU_VERSION) return 1;

    static const unsigned shapes[][4] = {
        {8, 8, 8, 0},   {1, 8, 8, 0},   {16, 24, 64, 0}, {64, 64, 64, 0},
        {32, 5, 128, 0}, {24, 16, 128, 0}, {8, 8, 8, 1}, {16, 12, 64, 1}, {64, 16, 128, 1},
    };
    int fails = 0;
    for (unsigned i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i)
        fails += one_layer(shapes[i][0], shapes[i][1], shapes[i][2], shapes[i][3]);
    for (int i = 0; i < 20; ++i) {
        int i32 = rnd() & 1;
        unsigned C = 1 + rnd() % 64, O = 1 + rnd() % 64, P = 8 * (1 + rnd() % (i32 ? 4 : 16));
        fails += one_layer(C, O, P, i32);
    }
    printf("%s (%d fallos)\r\n", fails ? "== FALLO ==" : "== TODO OK ==", fails);
    return fails;
}
