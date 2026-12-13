// P3, paso 3: detector de ojos con las capas 1x1 en el coprocesador edge_cvxif (dot8 / requant).
// Compara en la placa los kernels v2 (C optimizado, linea base P1) y v3 (edge_cvxif):
//   - vectores golden bit a bit con cada version
//   - tiempo de inferencia y ciclos/MAC
//   - ciclos por capa de las dos versiones, lado a lado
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

static const char *tname[3] = {"conv3x3", "dw3x3  ", "pw1x1  "};
static uint64_t clk(void) { return get_mcycle(); }

static void pr_cpm(uint64_t cyc, uint64_t macs) {   // ciclos/MAC con 2 decimales
    printf("%d.%02d", (int)(cyc / macs), (int)(cyc * 100 / macs % 100));
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== Detector de ojos: v2 (C) frente a v3 (edge_cvxif) ==  core %d MHz\r\n",
           (int)(core_freq / 1000000));

    const uint64_t MACS = 3456000;
    int fails = 0;
    uint64_t cyc[2];
    eyenet_trace_t tr[2];
    for (int v = 0; v < 2; ++v) {
        eyenet_use_cvxif = v;
        printf("\r\n-- %s --\r\n", v ? "v3: capas 1x1 con edge_cvxif" : "v2: C optimizado (P1)");
        fails += eyenet_selftest();
        eyenet_run(EYENET_GOLD_IN, eyenet_test_out, 0);          // calienta caches
        uint64_t t0 = get_mcycle();
        for (int i = 0; i < 4; ++i) eyenet_run(EYENET_GOLD_IN, eyenet_test_out, 0);
        cyc[v] = (get_mcycle() - t0) / 4;
        printf("inferencia: %d kciclos = %d ms, ", (int)(cyc[v] / 1000),
               (int)(cyc[v] * 1000 / core_freq));
        pr_cpm(cyc[v], MACS);
        printf(" ciclos/MAC\r\n");
        eyenet_clock = clk;
        eyenet_run(EYENET_GOLD_IN, eyenet_test_out, &tr[v]);
        eyenet_clock = 0;
    }
    printf("\r\nmejora total: x%d.%02d  (%d ms -> %d ms)\r\n", (int)(cyc[0] / cyc[1]),
           (int)(cyc[0] * 100 / cyc[1] % 100), (int)(cyc[0] * 1000 / core_freq),
           (int)(cyc[1] * 1000 / core_freq));

    printf("\r\ncapa tipo     entrada     salida     kciclos v2  kciclos v3  ciclos/MAC v2 -> v3   x\r\n");
    uint64_t pw[2] = {0, 0};
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        uint64_t macs = (uint64_t)L->cout * L->hout * L->hout * (L->type == EYENET_PW ? L->cin : 9);
        uint64_t a = tr[0].cyc[i], b = tr[1].cyc[i] ? tr[1].cyc[i] : 1;
        if (L->type == EYENET_PW) pw[0] += a, pw[1] += b;
        printf("%2d   %s  %2dx%2dx%2d -> %2dx%2dx%2d  %8d    %8d     ", i, tname[L->type], L->cin,
               L->hin, L->hin, L->cout, L->hout, L->hout, (int)(a / 1000), (int)(b / 1000));
        pr_cpm(a, macs);
        printf(" -> ");
        pr_cpm(b, macs);
        printf("   x%d.%d\r\n", (int)(a / b), (int)(a * 10 / b % 10));
    }
    printf("capas 1x1: %d -> %d kciclos (x%d.%d); resto sin cambios\r\n", (int)(pw[0] / 1000),
           (int)(pw[1] / 1000), (int)(pw[0] / pw[1]), (int)(pw[0] * 10 / pw[1] % 10));

    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
