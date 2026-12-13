#!/usr/bin/env python3
"""P2 paso 7: framebuffer con el iDMA de Cheshire en sw/tests/arducam_eyes_cvxif.c (v16 -> v17).

Medido con fb_bw: la CPU escribe en DRAM a ~29 ciclos/8 B (fb_gray2x = 44,6 ms), en la SPM sin
cache a ~6 ciclos/8 B, y el iDMA copia a ~1,1 ciclos/8 B. Asi que la CPU compone cada fila
(1280 B) una sola vez en un buffer de la SPM sin cache, y el iDMA la escribe dos veces en el
framebuffer (filas 2y y 2y+1) con dos copias 2D, mientras la CPU prepara el siguiente bloque.
-DFB_IDMA=0 vuelve a fb_gray2x. Si la SPM o el iDMA no responden al arrancar, tambien.
Ejecutar desde la raiz del repo."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "FB_IDMA" in s:
    sys.exit("ya parcheado")
def rep(old, new):
    global s
    if s.count(old) != 1:
        sys.exit(f"no encuentro (o esta repetido): {old[:70]!r}")
    s = s.replace(old, new)

rep('#include "printf.h"\n', '#include "printf.h"\n#include "dif/dma.h"\n')

rep('static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {', '''// ---- framebuffer con iDMA (P2 paso 7)
#ifndef FB_IDMA
#define FB_IDMA 1
#endif
#define FB_ROW_B   (SCR_W * 2)                  // 1280 B por fila de pantalla
#define FB_RB_ROWS 8                            // filas de camara por bloque
#define FB_RB_UNC  0x14008000UL                 // 2 bloques de 10 KB en la SPM, alias sin cache
static int fb_dma_ok = 0;

static inline void fb_dma_wait(uint64_t id) {   // los trabajos del iDMA terminan en orden
    while ((int64_t)(*sys_dma_done_ptr() - id) < 0) {}
}

// Comprueba al arrancar que la SPM (sin cache) y el iDMA funcionan desde una app en DRAM
static int fb_dma_init(volatile uint16_t *fb) {
    if (!FB_IDMA || !CHS_REGS->hw_features.f.dma) return 0;
    volatile uint64_t *rb = (volatile uint64_t *)FB_RB_UNC;
    for (int i = 0; i < 2 * FB_RB_ROWS * SCR_W / 4; ++i) rb[i] = 0x5A5A000000000000ull | i;
    for (int i = 0; i < 2 * FB_RB_ROWS * SCR_W / 4; ++i)
        if (rb[i] != (0x5A5A000000000000ull | i)) return 0;
    fence();
    uint64_t *f64 = (uint64_t *)(uintptr_t)fb;
    fb_dma_wait(sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, FB_RB_UNC, FB_ROW_B, 2 * FB_ROW_B,
                                  FB_ROW_B, 2, DMA_CONF_DECOUPLE_NONE));
    fence();
    for (int i = 0; i < SCR_W / 4; ++i)
        if (f64[SCR_W / 4 + i] != (0x5A5A000000000000ull | i) ||
            f64[3 * SCR_W / 4 + i] != (0x5A5A000000000000ull | (SCR_W / 4 + i))) return 0;
    return 1;
}

// gris 320x240 -> RGB565 640x480. La CPU solo escribe en la SPM (una vez por fila de camara);
// el iDMA pone cada fila en las dos filas de pantalla. Dos bloques: mientras el iDMA copia uno,
// la CPU llena el otro.
static void fb_gray2x_dma(volatile uint16_t *fb, const uint8_t *g) {
    uint64_t id[2] = {0, 0};
    int busy[2] = {0, 0};
    for (int y0 = 0, b = 0; y0 < CAM_H; y0 += FB_RB_ROWS, b ^= 1) {
        if (busy[b]) fb_dma_wait(id[b]);
        volatile uint64_t *rb = (volatile uint64_t *)(FB_RB_UNC + b * FB_RB_ROWS * FB_ROW_B);
        for (int r = 0; r < FB_RB_ROWS; ++r) {
            const uint8_t *s = g + (y0 + r) * CAM_W;
            volatile uint64_t *d = rb + r * (SCR_W / 4);
            for (int x = 0; x < CAM_W / 2; ++x)
                d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
        }
        fence();
        const uintptr_t dst = (uintptr_t)fb + 2 * y0 * FB_ROW_B, src = FB_RB_UNC + b * FB_RB_ROWS * FB_ROW_B;
        sys_dma_2d_memcpy(dst, src, FB_ROW_B, 2 * FB_ROW_B, FB_ROW_B, FB_RB_ROWS, DMA_CONF_DECOUPLE_NONE);
        id[b] = sys_dma_2d_memcpy(dst + FB_ROW_B, src, FB_ROW_B, 2 * FB_ROW_B, FB_ROW_B, FB_RB_ROWS,
                                  DMA_CONF_DECOUPLE_NONE);
        busy[b] = 1;
    }
    fb_dma_wait(id[0] > id[1] ? id[0] : id[1]);   // el dibujo de encima va despues
    fence();
}

static void fb_gray2x_any(volatile uint16_t *fb, const uint8_t *g) {
    if (fb_dma_ok) fb_gray2x_dma(fb, g);
    else fb_gray2x(fb, g);
}

static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {''')

rep('        fb_gray2x(fb, gray);\n', '        fb_gray2x_any(fb, gray);\n')
rep('    vga_init();\n', '''    vga_init();
    fb_dma_ok = fb_dma_init(fb);
    printf("framebuffer: %s\\r\\n", fb_dma_ok ? "iDMA (filas compuestas en SPM, duplicadas por iDMA)"
                                             : "CPU (fb_gray2x)");
    fb_bars(fb);''')
rep('v16 (P3 edge_cvxif', 'v17 (P3 edge_cvxif')
open(p, "w").write(s)
print("OK: arducam_eyes_cvxif.c -> v17 (FB_IDMA)")
