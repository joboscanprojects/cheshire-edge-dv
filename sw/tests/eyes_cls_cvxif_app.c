// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P3: clasificador de ojos (abierto / cerrado) con el coprocesador edge_cvxif (dot8 / requant).
// Compara en la placa:
//   v2: C optimizado (linea base P1, 181 ms)
//   v3: convoluciones con edge_cvxif (eyes_use_cvxif = 1)
//       l0 (1 canal): ventana 3x3 por columnas en una palabra + mul escalar, 8 salidas por ventana
//       l1..l3 (8/16/32 canales): entrada HWC con borde; cada posicion de la ventana = C/8 dot8;
//       kernel segmentado a mano, 4 pixeles por vuelta
// Para cada una: vectores golden bit a bit, tiempo de inferencia y ciclos por capa.
//
// Ficheros: sw/tests/eyes_cls_cvxif_app.c (este) y sw/tests/eyes/{eyes_cls.c, eyes_cls.h,
//           edge_cvxif.h, eyes_cls_test.c, eyes_params.h, eyes_golden.h}
//   ./mk_dram_sd.sh sw/tests/eyes_cls_cvxif_app
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define EYES_PRINTF printf
#define EYES_BUF_ADDR 0x80D00000UL   // 36 KB en DRAM (como eyes_cls_app)
#define EYES_NO_MAIN
#define EYES_CVXIF
#include "eyes/eyes_cls.c"
#include "eyes/eyes_cls_test.c"

static uint64_t clk(void) { return get_mcycle(); }

static void pr_x(uint64_t a, uint64_t b) {            // a / b con 2 decimales
    if (!b) b = 1;
    printf("%d.%02d", (int)(a / b), (int)(a * 100 / b % 100));
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== Clasificador de ojos con edge_cvxif ==  core %d MHz\r\n", (int)(core_freq / 1000000));

    static const uint64_t macs[4] = {147456, 589824, 589824, 294912};   // l0..l3
    static const char *lname[4] = {"l0 conv  1->8  32x64", "l1 conv  8->16 16x32",
                                   "l2 conv 16->32  8x16", "l3 conv 32->32  4x8 "};
    const uint64_t MACS = 1622080;
    int fails = 0;
    uint64_t cyc[2], lc[2][4];
    for (int v = 0; v < 2; ++v) {
        eyes_use_cvxif = v;
        printf("\r\n-- %s --\r\n", v ? "v3: conv con edge_cvxif" : "v2: C optimizado (P1)");
        fails += eyes_cls_selftest();
        float p;
        eyes_cls_run(EYES_GOLD_IN, &p, 0);                       // calienta caches
        uint64_t t0 = get_mcycle();
        for (int i = 0; i < 5; ++i) eyes_cls_run(EYES_GOLD_IN, &p, 0);
        cyc[v] = (get_mcycle() - t0) / 5;
        printf("inferencia: %d kciclos = %d.%d ms, ", (int)(cyc[v] / 1000),
               (int)(cyc[v] * 1000 / core_freq), (int)(cyc[v] * 10000 / core_freq % 10));
        pr_x(cyc[v], MACS);
        printf(" ciclos/MAC\r\n");
        eyes_clock = clk;
        eyes_cls_run(EYES_GOLD_IN, &p, 0);
        eyes_clock = 0;
        for (int i = 0; i < 4; ++i) lc[v][i] = eyes_conv_cyc[i];
    }
    printf("\r\ncapa                    kciclos v2 -> v3     ciclos/MAC v2 -> v3     x\r\n");
    for (int i = 0; i < 4; ++i) {
        printf("%s     %6d -> %6d     ", lname[i], (int)(lc[0][i] / 1000), (int)(lc[1][i] / 1000));
        pr_x(lc[0][i], macs[i]);
        printf(" -> ");
        pr_x(lc[1][i], macs[i]);
        printf("          x");
        pr_x(lc[0][i], lc[1][i]);
        printf("\r\n");
    }
    printf("\r\nv2 -> v3: %d.%d ms -> %d.%d ms (x", (int)(cyc[0] * 1000 / core_freq),
           (int)(cyc[0] * 10000 / core_freq % 10), (int)(cyc[1] * 1000 / core_freq),
           (int)(cyc[1] * 10000 / core_freq % 10));
    pr_x(cyc[0], cyc[1]);
    printf(")\r\n");
    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
