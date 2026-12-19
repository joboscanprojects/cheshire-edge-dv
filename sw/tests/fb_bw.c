// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P2 paso 7 (iDMA): medir antes de cambiar la demo. Cuanto cuesta escribir el framebuffer con la
// CPU (sd a DRAM o a SPM) y cuanto con el iDMA de Cheshire (1D, y 2D para duplicar filas).
//   make sw/tests/fb_bw.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin     (corre desde SPM)
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "dif/dma.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define FB      0x81000000UL            // framebuffer de la demo (640x480 RGB565)
#define SRC     0x82000000UL            // otra zona de DRAM, origen de las copias
#define FB_B    (640 * 480 * 2)
#define ROW_B   (640 * 2)

static uint64_t spm_buf[32 * 1024 / 8] __attribute__((aligned(64)));
static uint64_t core_freq;

static void report(const char *name, uint64_t bytes, uint64_t cyc) {
    uint64_t ms10 = cyc * 10000 / core_freq;            // decimas de ms
    uint64_t mbs = cyc ? bytes * (core_freq / 1000) / cyc / 1000 : 0;   // MB/s
    printf("%-44s %7d B %8d ciclos %4d.%d ms %4d MB/s %3d.%d ciclos/8B\r\n", name, (int)bytes,
           (int)cyc, (int)(ms10 / 10), (int)(ms10 % 10), (int)mbs, (int)(cyc * 8 / bytes),
           (int)(cyc * 80 / bytes % 10));
}

static uint64_t cpu_sd(volatile uint64_t *d, uint64_t n8, uint64_t v) {
    fence();
    uint64_t t0 = get_mcycle();
    for (uint64_t i = 0; i < n8; ++i) d[i] = v + i;
    fence();                                           // espera a que se vacie la escritura
    return get_mcycle() - t0;
}

static int check(volatile uint64_t *d, uint64_t n8, uint64_t v, const char *what) {
    fence();
    for (uint64_t i = 0; i < n8; ++i)
        if (d[i] != v + i) { printf("  %s: FALLO en %d\r\n", what, (int)i); return 1; }
    return 0;
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== P2 paso 7: ancho de banda de escritura, CPU frente a iDMA ==  %d MHz\r\n",
           (int)(core_freq / 1000000));
    int has_dma = CHS_REGS->hw_features.f.dma;
    printf("iDMA presente: %s\r\n", has_dma ? "SI" : "NO");
    int fails = 0;

    volatile uint64_t *fb = (volatile uint64_t *)FB, *src = (volatile uint64_t *)SRC;
    volatile uint64_t *spm_unc = (volatile uint64_t *)((uintptr_t)spm_buf + 0x04000000);

    // CPU
    report("CPU sd -> DRAM (marco entero)", FB_B, cpu_sd(fb, FB_B / 8, 1));
    fails += check(fb, FB_B / 8, 1, "CPU DRAM");
    report("CPU sd -> DRAM (1 fila de 1280 B)", ROW_B, cpu_sd(fb, ROW_B / 8, 7));
    report("CPU sd -> SPM con cache (32 KB)", sizeof spm_buf, cpu_sd(spm_buf, sizeof spm_buf / 8, 3));
    report("CPU sd -> SPM sin cache (32 KB)", sizeof spm_buf, cpu_sd(spm_unc, sizeof spm_buf / 8, 5));
    {   // lo que hace fb_gray2x: 2 sd iguales a dos filas, con la LUT de por medio
        fence();
        uint64_t t0 = get_mcycle();
        for (int y = 0; y < 240; ++y) {
            volatile uint64_t *d0 = fb + 2 * y * 160, *d1 = d0 + 160;
            for (int x = 0; x < 160; ++x) { uint64_t w = x * 0x0001000100010001ull; d0[x] = w; d1[x] = w; }
        }
        fence();
        report("CPU como fb_gray2x (filas dobles)", FB_B, get_mcycle() - t0);
        t0 = get_mcycle();
        for (int y = 0; y < 240; ++y) {
            volatile uint64_t *d0 = fb + 2 * y * 160;
            for (int x = 0; x < 160; ++x) d0[x] = x * 0x0001000100010001ull;
        }
        fence();
        report("CPU solo filas pares (mitad)", FB_B / 2, get_mcycle() - t0);
    }
    if (!has_dma) { printf("sin iDMA: fin\r\n"); return 1; }

    // iDMA
    cpu_sd(src, FB_B / 8, 1000);
    for (unsigned i = 0; i < FB_B / 8; ++i) fb[i] = 0;
    fence();
    uint64_t t0 = get_mcycle();
    sys_dma_blk_memcpy(FB, SRC, FB_B, DMA_CONF_DECOUPLE_NONE);
    uint64_t c = get_mcycle() - t0;
    report("iDMA 1D DRAM -> DRAM (marco entero)", FB_B, c);
    fails += check(fb, FB_B / 8, 1000, "iDMA 1D");

    t0 = get_mcycle();
    sys_dma_blk_memcpy(FB, (uintptr_t)spm_buf, sizeof spm_buf, DMA_CONF_DECOUPLE_NONE);
    report("iDMA 1D SPM -> DRAM (32 KB)", sizeof spm_buf, get_mcycle() - t0);
    fails += check(fb, sizeof spm_buf / 8, 3, "iDMA SPM");

    // 2D: duplicar filas. La CPU escribe solo las pares; el iDMA copia 2y -> 2y+1 (240 filas)
    cpu_sd(fb, FB_B / 8, 0);
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 160; ++x) fb[2 * y * 160 + x] = (uint64_t)y << 32 | x;
    fence();
    t0 = get_mcycle();
    sys_dma_2d_blk_memcpy(FB + ROW_B, FB, ROW_B, 2 * ROW_B, 2 * ROW_B, 240, DMA_CONF_DECOUPLE_NONE);
    report("iDMA 2D duplica filas (240 x 1280 B)", FB_B / 2, get_mcycle() - t0);
    fence();
    int bad = 0;
    for (int y = 0; y < 240 && !bad; ++y)
        for (int x = 0; x < 160; ++x)
            if (fb[(2 * y + 1) * 160 + x] != ((uint64_t)y << 32 | x)) { bad = 1; break; }
    printf("  duplicado de filas: %s\r\n", bad ? "FALLO" : "OK");
    fails += bad;

    // coste de lanzar (sin esperar) frente a esperar
    t0 = get_mcycle();
    uint64_t id = sys_dma_2d_memcpy(FB + ROW_B, FB, ROW_B, 2 * ROW_B, 2 * ROW_B, 240, DMA_CONF_DECOUPLE_NONE);
    uint64_t tl = get_mcycle() - t0;
    while (*sys_dma_done_ptr() != id) {}
    printf("lanzar un 2D sin esperar: %d ciclos (la CPU queda libre)\r\n", (int)tl);

    printf("%s (%d fallos)\r\n", fails ? "== FALLO ==" : "== TODO OK ==", fails);
    return fails;
}
