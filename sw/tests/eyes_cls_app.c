// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Cheshire: prueba del clasificador de ojos INT8 en el CVA6 (sin camara).
// Comprueba los vectores golden bit a bit y mide los ciclos por inferencia.
//
// Ficheros: sw/tests/eyes_cls_app.c (este) y sw/tests/eyes/{eyes_cls.c, eyes_cls.h,
//           eyes_cls_test.c, eyes_params.h, eyes_golden.h}
//   make sw/tests/eyes_cls_app.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define EYES_PRINTF printf
#define EYES_BUF_ADDR 0x80D00000UL   // 36 KB en DRAM: libre entre el JPEG (0x80C00000, 256 KB)
                                     // y el framebuffer (0x81000000) de la app de camara
#define EYES_NO_MAIN
#include "eyes/eyes_cls.c"        // build de un solo fichero, como tjpgd y el VL53L5CX
#include "eyes/eyes_cls_test.c"

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== Clasificador de ojos INT8 en CVA6 ==  core %d MHz\r\n", (int)(core_freq / 1000000));

    int fails = 0;
    uint64_t cyc[2];
    for (int ref = 1; ref >= 0; --ref) {
        eyes_use_ref = ref;
        printf("\r\n-- conv %s --\r\n", ref ? "referencia (v1)" : "optimizada (v2)");
        fails += eyes_cls_selftest();
        // tiempo: 5 inferencias sobre el primer vector
        float p;
        uint64_t t0 = get_mcycle();
        for (int i = 0; i < 5; ++i) eyes_cls_run(EYES_GOLD_IN, &p, 0);
        cyc[ref] = (get_mcycle() - t0) / 5;
        printf("inferencia: %d kciclos = %d.%d ms, %d.%d ciclos/MAC (1.62 MMAC)\r\n",
               (int)(cyc[ref] / 1000), (int)(cyc[ref] * 1000 / core_freq),
               (int)(cyc[ref] * 10000 / core_freq % 10),
               (int)(cyc[ref] / 1622080), (int)(cyc[ref] * 10 / 1622080 % 10));
    }
    printf("\r\nmejora: x%d.%d\r\n", (int)(cyc[1] / cyc[0]), (int)(cyc[1] * 10 / cyc[0] % 10));
    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
