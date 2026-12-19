// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P2 paso 7c: el framebuffer con iDMA se cuelga en la demo pero no en fb_bw. Diferencias: la VGA
// esta leyendo el framebuffer, el origen del iDMA es la SPM por el alias sin cache, y hay varios
// trabajos seguidos. Este programa prueba 4 variantes con la VGA activa, 100 marcos cada una, de
// la mas segura a la mas arriesgada, e imprime el avance: la ultima linea antes de colgarse dice
// cual falla.
//   make sw/tests/fb_stress.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin     (corre desde SPM)
#include "regs/cheshire.h"
#include "regs/axi_vga.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "dif/dma.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define SCR_W 640
#define SCR_H 480
#define CAM_W 320
#define CAM_H 240
#define FB_ADDR 0x81000000UL
#define FB_BYTES (SCR_W * SCR_H * 2)
#define ROW_B (SCR_W * 2)
#define RB_ROWS 8
#define SPM_UNC 0x1400A000UL           // 2 bloques de 10 KB al final de la SPM (la app ocupa el principio)
#define SPM_CAC 0x1000A000UL           // la misma memoria, alias con cache
#define DRAM_RB 0x83000000UL
#define NFR 100

static uint64_t core_freq;
#define gray ((uint8_t *)0x82000000UL) // imagen de prueba en DRAM (no cabe en la SPM)
static uint32_t lut[256];

static void vga_init(void) {
    void *b = (void *)&__vga_base_addr__;
    *reg32(b, AXI_VGA_CONTROL_REG_OFFSET) = 0;
    *reg32(b, AXI_VGA_CLK_DIV_REG_OFFSET) = core_freq / 25000000;
    *reg32(b, AXI_VGA_HORI_VISIBLE_SIZE_REG_OFFSET) = 640;
    *reg32(b, AXI_VGA_HORI_FRONT_PORCH_SIZE_REG_OFFSET) = 16;
    *reg32(b, AXI_VGA_HORI_SYNC_SIZE_REG_OFFSET) = 96;
    *reg32(b, AXI_VGA_HORI_BACK_PORCH_SIZE_REG_OFFSET) = 48;
    *reg32(b, AXI_VGA_VERT_VISIBLE_SIZE_REG_OFFSET) = 480;
    *reg32(b, AXI_VGA_VERT_FRONT_PORCH_SIZE_REG_OFFSET) = 10;
    *reg32(b, AXI_VGA_VERT_SYNC_SIZE_REG_OFFSET) = 2;
    *reg32(b, AXI_VGA_VERT_BACK_PORCH_SIZE_REG_OFFSET) = 33;
    *reg32(b, AXI_VGA_START_ADDR_LOW_REG_OFFSET) = (uint32_t)FB_ADDR;
    *reg32(b, AXI_VGA_START_ADDR_HIGH_REG_OFFSET) = (uint32_t)(FB_ADDR >> 32);
    *reg32(b, AXI_VGA_FRAME_SIZE_REG_OFFSET) = FB_BYTES;
    *reg32(b, AXI_VGA_BURST_LEN_REG_OFFSET) = 15;
    *reg32(b, AXI_VGA_CONTROL_REG_OFFSET) = 1u << AXI_VGA_CONTROL_ENABLE_BIT;
}

static int wait_id(uint64_t id) {
    for (uint32_t n = 0; n < 2000000; ++n)
        if ((int32_t)((uint32_t)*sys_dma_done_ptr() - (uint32_t)id) >= 0) return 0;
    printf("  tiempo agotado: id %d done %d\r\n", (int)id, (int)*sys_dma_done_ptr());
    return 1;
}

static inline uint64_t px4(const uint8_t *s) { return (uint64_t)lut[s[0]] | (uint64_t)lut[s[1]] << 32; }

// fila de camara y en 'd' (160 palabras)
static void row(volatile uint64_t *d, int y) {
    const uint8_t *s = gray + y * CAM_W;
    for (int x = 0; x < CAM_W / 2; ++x) d[x] = px4(s + 2 * x);
}

static int check(int fr) {
    fence();
    const uint64_t *f = (const uint64_t *)FB_ADDR;
    for (int y = 0; y < SCR_H; ++y)
        for (int x = 0; x < SCR_W / 4; ++x)
            if (f[y * 160 + x] != px4(gray + (y / 2) * CAM_W + 2 * x)) {
                printf("  marco %d DISTINTO en fila %d col %d\r\n", fr, y, 4 * x);
                return 1;
            }
    return 0;
}

// D: CPU escribe las filas pares en el framebuffer; un solo 2D duplica (probado en fb_bw)
static int var_d(void) {
    volatile uint64_t *f = (volatile uint64_t *)FB_ADDR;
    for (int y = 0; y < CAM_H; ++y) row(f + 2 * y * 160, y);
    fence();
    return wait_id(sys_dma_2d_memcpy(FB_ADDR + ROW_B, FB_ADDR, ROW_B, 2 * ROW_B, 2 * ROW_B, CAM_H,
                                     DMA_CONF_DECOUPLE_NONE));
}

// A/B/C: bloques de 8 filas compuestos en 'cpu', leidos por el iDMA desde 'dma' (mismo buffer),
// dos trabajos por bloque, como mucho 2 en vuelo
static int var_blocks(uintptr_t cpu, uintptr_t dma) {
    uint64_t last = 0;
    int pend = 0;
    for (int y0 = 0, b = 0; y0 < CAM_H; y0 += RB_ROWS, b ^= 1) {
        volatile uint64_t *rb = (volatile uint64_t *)(cpu + b * RB_ROWS * ROW_B);
        for (int r = 0; r < RB_ROWS; ++r) row(rb + r * 160, y0 + r);
        fence();
        if (pend && wait_id(last)) return 1;
        const uintptr_t dst = FB_ADDR + 2 * y0 * ROW_B, src = dma + b * RB_ROWS * ROW_B;
        sys_dma_2d_memcpy(dst, src, ROW_B, 2 * ROW_B, ROW_B, RB_ROWS, DMA_CONF_DECOUPLE_NONE);
        last = sys_dma_2d_memcpy(dst + ROW_B, src, ROW_B, 2 * ROW_B, ROW_B, RB_ROWS, DMA_CONF_DECOUPLE_NONE);
        pend = 1;
    }
    return wait_id(last);
}

static int run(const char *name, int v) {
    printf("%s\r\n", name);
    uint64_t t0 = get_mcycle(), t = 0;
    for (int fr = 0; fr < NFR; ++fr) {
        for (int i = 0; i < CAM_W * CAM_H; ++i) gray[i] = (uint8_t)(i * 7 + fr * 13 + (i >> 9));
        uint64_t a = get_mcycle();
        int e = v == 0 ? var_d() : v == 1 ? var_blocks(DRAM_RB, DRAM_RB)
              : v == 2 ? var_blocks(SPM_UNC, SPM_CAC) : var_blocks(SPM_UNC, SPM_UNC);
        t += get_mcycle() - a;
        if (e) return 1;
        if ((fr < 3 || fr % 20 == 19) && check(fr)) return 1;
        if (fr % 20 == 19) printf("  %d marcos\r\n", fr + 1);
    }
    printf("  OK: %d ms por marco (escritura del framebuffer), total %d ms\r\n",
           (int)(t / NFR * 1000 / core_freq), (int)((get_mcycle() - t0) * 1000 / core_freq));
    return 0;
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== P2 paso 7c: framebuffer con iDMA y la VGA activa, %d marcos por variante ==\r\n", NFR);
    for (int g = 0; g < 256; ++g) { uint32_t p = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3); lut[g] = p | p << 16; }
    vga_init();
    int f = 0;
    f += run("D: CPU filas pares en el framebuffer + 1 iDMA 2D (como fb_bw)", 0);
    f += run("C: bloques en DRAM, 2 iDMA 2D por bloque", 1);
    f += run("B: bloques en SPM (CPU sin cache), iDMA lee el alias con cache", 2);
    f += run("A: bloques en SPM, iDMA lee el alias sin cache (como la demo v17)", 3);
    printf("%s (%d variantes con fallo)\r\n", f ? "== FALLO ==" : "== TODO OK ==", f);
    return f;
}
