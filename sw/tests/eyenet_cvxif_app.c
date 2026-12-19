// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P3: detector de ojos con el coprocesador edge_cvxif (dot8 / requant).
// Compara en la placa tres versiones del detector:
//   v2: C optimizado (linea base P1)
//   v3: capas 1x1 con dot8 + requant                      (eyenet_use_cvxif = 1)
//   v4: v3 + capas 3x3 (conv3, dw3) con dot8 + mul + requant (eyenet_use_cvxif = 3)
//   v5: la mejor combinacion medida: 1x1 con kernels B (segmentados a mano) y 3x3 con A
//       (eyenet_use_cvxif = 7; con 15 todo B)
// Kernels con varias salidas independientes por vuelta (8 pixeles en 1x1, 4 en 3x3) para que el
// CVA6 emita una instruccion CV-X-IF por ciclo, y salidas empaquetadas en un sd / sw.
// Para cada una: vectores golden bit a bit, tiempo de inferencia y ciclos por capa.
//
// Ficheros: sw/tests/eyenet_cvxif_app.c (este) y sw/tests/eyes/{eyenet.c, eyenet.h, edge_cvxif.h,
//           eyenet_test.c, eyenet_params.h, eyenet_golden.h}
//   ./mk_dram_sd.sh sw/tests/eyenet_cvxif_app
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define EYES_PRINTF printf
#define EYES_NO_MAIN
#define EYENET_CVXIF
#define EYENET_BUF_ADDR 0x80E00000UL   // 112 KB en DRAM (como eyenet_app)
#include "eyes/eyenet.c"
#include "eyes/eyenet_test.c"

#define NV 4
static const int mode[NV] = {0, 1, 3, 7};
static const char *vname[NV] = {"v2: C optimizado (P1)", "v3: 1x1 con edge_cvxif",
                                "v4: 1x1 + 3x3 con edge_cvxif (kernels A)",
                                "v5: 1x1 B (segmentados) + 3x3 A"};
static const char *tname[3] = {"conv3x3", "dw3x3  ", "pw1x1  "};
static uint64_t clk(void) { return get_mcycle(); }

static void pr_x(uint64_t a, uint64_t b) {             // a / b con 2 decimales
    if (!b) b = 1;
    printf("%d.%02d", (int)(a / b), (int)(a * 100 / b % 100));
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== Detector de ojos con edge_cvxif ==  core %d MHz\r\n", (int)(core_freq / 1000000));

    const uint64_t MACS = 3456000;
    int fails = 0;
    uint64_t cyc[NV];
    eyenet_trace_t tr[NV];
    for (int v = 0; v < NV; ++v) {
        eyenet_use_cvxif = mode[v];
        printf("\r\n-- %s --\r\n", vname[v]);
        fails += eyenet_selftest();
        eyenet_run(EYENET_GOLD_IN, eyenet_test_out, 0);          // calienta caches
        uint64_t t0 = get_mcycle();
        for (int i = 0; i < 4; ++i) eyenet_run(EYENET_GOLD_IN, eyenet_test_out, 0);
        cyc[v] = (get_mcycle() - t0) / 4;
        printf("inferencia: %d kciclos = %d ms, ", (int)(cyc[v] / 1000), (int)(cyc[v] * 1000 / core_freq));
        pr_x(cyc[v], MACS);
        printf(" ciclos/MAC, x");
        pr_x(cyc[0], cyc[v]);
        printf(" frente a v2\r\n");
        eyenet_clock = clk;
        eyenet_run(EYENET_GOLD_IN, eyenet_test_out, &tr[v]);
        eyenet_clock = 0;
    }

    printf("\r\ncapa tipo     entrada     salida      kciclos v2/v3/v4/v5            ciclos/MAC v2/v3/v4/v5\r\n");
    uint64_t sum[NV][3] = {{0}};
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        uint64_t macs = (uint64_t)L->cout * L->hout * L->hout * (L->type == EYENET_PW ? L->cin : 9);
        printf("%2d   %s  %2dx%2dx%2d -> %2dx%2dx%2d ", i, tname[L->type], L->cin, L->hin, L->hin,
               L->cout, L->hout, L->hout);
        for (int v = 0; v < NV; ++v) printf(" %6d", (int)(tr[v].cyc[i] / 1000));
        printf("     ");
        for (int v = 0; v < NV; ++v) {
            printf(v ? " / " : "");
            pr_x(tr[v].cyc[i], macs);
            sum[v][L->type] += tr[v].cyc[i];
        }
        printf("\r\n");
    }
    printf("\r\ntotales por tipo (kciclos)   v2      v3      v4      v5\r\n");
    for (int ty = 0; ty < 3; ++ty)
        printf("  %s                 %6d  %6d  %6d  %6d\r\n", tname[ty], (int)(sum[0][ty] / 1000),
               (int)(sum[1][ty] / 1000), (int)(sum[2][ty] / 1000), (int)(sum[3][ty] / 1000));
    printf("\r\nv4 (todo A) -> v5 (1x1 B + 3x3 A): %d ms -> %d ms\r\n", (int)(cyc[2] * 1000 / core_freq),
           (int)(cyc[3] * 1000 / core_freq));
    printf("v2 -> v5: %d ms -> %d ms (x", (int)(cyc[0] * 1000 / core_freq),
           (int)(cyc[NV - 1] * 1000 / core_freq));
    pr_x(cyc[0], cyc[NV - 1]);
    printf(")\r\n");

    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
