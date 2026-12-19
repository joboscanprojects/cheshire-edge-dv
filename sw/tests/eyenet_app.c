// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Cheshire: prueba del detector de ojos INT8 en el CVA6 (sin camara).
// Comprueba los vectores golden bit a bit, mide la inferencia y el tiempo de cada capa.
//
// Ficheros: sw/tests/eyenet_app.c (este) y sw/tests/eyes/{eyenet.c, eyenet.h, eyenet_test.c,
//           eyenet_params.h, eyenet_golden.h}
//   make sw/tests/eyenet_app.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define EYES_PRINTF printf
#define EYES_NO_MAIN
#define EYENET_BUF_ADDR 0x80E00000UL   // 112 KB en DRAM, libre entre el clasificador
                                       // (0x80D00000, 36 KB) y el framebuffer (0x81000000)
#include "eyes/eyenet.c"
#include "eyes/eyenet_test.c"

static const char *tname[3] = {"conv3x3", "dw3x3  ", "pw1x1  "};
static uint64_t clk(void) { return get_mcycle(); }

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== Detector de ojos INT8 en CVA6 ==  core %d MHz\r\n", (int)(core_freq / 1000000));

    const uint64_t MACS = 3456000;
    int fails = 0;
    uint64_t cyc[2];
    for (int ref = 1; ref >= 0; --ref) {
        eyenet_use_ref = ref;
        printf("\r\n-- kernels %s --\r\n", ref ? "referencia (v1)" : "optimizados (v2)");
        fails += eyenet_selftest();
        uint64_t t0 = get_mcycle();
        for (int i = 0; i < 2; ++i) eyenet_run(EYENET_GOLD_IN, eyenet_test_out, 0);
        cyc[ref] = (get_mcycle() - t0) / 2;
        printf("inferencia: %d kciclos = %d ms, %d.%d ciclos/MAC (3.46 MMAC)\r\n",
               (int)(cyc[ref] / 1000), (int)(cyc[ref] * 1000 / core_freq),
               (int)(cyc[ref] / MACS), (int)(cyc[ref] * 10 / MACS % 10));
    }
    printf("\r\nmejora: x%d.%d\r\n", (int)(cyc[1] / cyc[0]), (int)(cyc[1] * 10 / cyc[0] % 10));

    // desglose por capa (optimizado)
    eyenet_trace_t t;
    eyenet_clock = clk;
    eyenet_run(EYENET_GOLD_IN, eyenet_test_out, &t);
    eyenet_clock = 0;
    printf("\r\ncapa tipo     entrada        salida        kciclos  ciclos/MAC\r\n");
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        uint64_t macs = (uint64_t)L->cout * L->hout * L->hout *
                        (L->type == EYENET_PW ? L->cin : 9);
        printf("%2d   %s  %2dx%2dx%2d  -> %2dx%2dx%2d  %7d  %d.%d\r\n", i, tname[L->type],
               L->cin, L->hin, L->hin, L->cout, L->hout, L->hout, (int)(t.cyc[i] / 1000),
               (int)(t.cyc[i] / macs), (int)(t.cyc[i] * 10 / macs % 10));
    }
    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
