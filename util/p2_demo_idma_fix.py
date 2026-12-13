#!/usr/bin/env python3
"""P2 paso 7b: arregla el framebuffer con iDMA de la v17 (bloqueo y rayas).

Causa: la cola de trabajos del iDMA de Cheshire tiene 2 entradas (DmaJobFifoDepth = 2) y el
frontend de registros solo retiene 1 lanzamiento pendiente. La v17 llegaba a tener 4 trabajos
pedidos a la vez; un lanzamiento con la cola llena se pierde (filas sin copiar) y su ID no
corresponde a ningun trabajo (espera infinita).
Arreglo: como mucho 2 trabajos en vuelo (los dos de un bloque). La CPU compone el bloque k
mientras el iDMA copia el k-1, y espera a que termine antes de lanzar el k. Ademas:
- espera con limite de tiempo: si el iDMA no termina, se avisa y se vuelve a la CPU;
- el primer marco por iDMA se compara entero con lo que escribiria fb_gray2x.
Ejecutar desde la raiz del repo, sobre la v17."""
import re, sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "fb_dma_checked" in s:
    sys.exit("ya parcheado")
a = s.find("static inline void fb_dma_wait(uint64_t id) {")
b = s.find("static void fb_gray2x_any(volatile uint16_t *fb, const uint8_t *g) {")
c = s.find("static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {")
if min(a, b, c) < 0 or not a < b < c:
    sys.exit("no encuentro el bloque de la v17 (fb_dma_wait ... fill_rows)")
new = r'''static int fb_dma_checked = 0;                   // el primer marco por iDMA se comprueba entero

// Espera al trabajo 'id' (terminan en orden; IDs de 32 bits). 0 = listo, -1 = tiempo agotado.
static int fb_dma_wait(uint64_t id) {
    for (uint32_t n = 0; n < 2000000; ++n)        // ~0,1 s a 50 MHz
        if ((int32_t)((uint32_t)*sys_dma_done_ptr() - (uint32_t)id) >= 0) return 0;
    printf("iDMA: tiempo agotado esperando id %d (done %d): se vuelve a la CPU\r\n", (int)id,
           (int)*sys_dma_done_ptr());
    fb_dma_ok = 0;
    return -1;
}

// Comprueba al arrancar que la SPM (sin cache) y el iDMA funcionan desde una app en DRAM
static int fb_dma_init(volatile uint16_t *fb) {
    if (!FB_IDMA || !CHS_REGS->hw_features.f.dma) return 0;
    fb_dma_ok = 1;
    volatile uint64_t *rb = (volatile uint64_t *)FB_RB_UNC;
    for (int i = 0; i < 2 * FB_RB_ROWS * SCR_W / 4; ++i) rb[i] = 0x5A5A000000000000ull | i;
    for (int i = 0; i < 2 * FB_RB_ROWS * SCR_W / 4; ++i)
        if (rb[i] != (0x5A5A000000000000ull | i)) return 0;
    fence();
    uint64_t *f64 = (uint64_t *)(uintptr_t)fb;
    if (fb_dma_wait(sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, FB_RB_UNC, FB_ROW_B, 2 * FB_ROW_B,
                                      FB_ROW_B, 2, DMA_CONF_DECOUPLE_NONE))) return 0;
    fence();
    for (int i = 0; i < SCR_W / 4; ++i)
        if (f64[SCR_W / 4 + i] != (0x5A5A000000000000ull | i) ||
            f64[3 * SCR_W / 4 + i] != (0x5A5A000000000000ull | (SCR_W / 4 + i))) return 0;
    return 1;
}

// lanza las dos copias 2D de un bloque (filas pares e impares de pantalla); devuelve el ID de la ultima
static uint64_t fb_dma_block(volatile uint16_t *fb, int y0, uintptr_t src) {
    const uintptr_t dst = (uintptr_t)fb + 2 * y0 * FB_ROW_B;
    sys_dma_2d_memcpy(dst, src, FB_ROW_B, 2 * FB_ROW_B, FB_ROW_B, FB_RB_ROWS, DMA_CONF_DECOUPLE_NONE);
    return sys_dma_2d_memcpy(dst + FB_ROW_B, src, FB_ROW_B, 2 * FB_ROW_B, FB_ROW_B, FB_RB_ROWS,
                             DMA_CONF_DECOUPLE_NONE);
}

// gris 320x240 -> RGB565 640x480. La CPU solo escribe en la SPM (una vez por fila de camara);
// el iDMA pone cada fila en las dos filas de pantalla. Como mucho 2 trabajos en vuelo (la cola del
// iDMA tiene 2 entradas): la CPU compone el bloque k mientras el iDMA copia el k-1.
static void fb_gray2x(volatile uint16_t *fb, const uint8_t *g);
static void fb_gray2x_dma(volatile uint16_t *fb, const uint8_t *g) {
    uint64_t last = 0;
    int pending = 0;
    for (int y0 = 0, b = 0; y0 < CAM_H; y0 += FB_RB_ROWS, b ^= 1) {
        const uintptr_t src = FB_RB_UNC + b * FB_RB_ROWS * FB_ROW_B;
        volatile uint64_t *rb = (volatile uint64_t *)src;
        for (int r = 0; r < FB_RB_ROWS; ++r) {     // el iDMA esta leyendo el otro bloque
            const uint8_t *s = g + (y0 + r) * CAM_W;
            volatile uint64_t *d = rb + r * (SCR_W / 4);
            for (int x = 0; x < CAM_W / 2; ++x)
                d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
        }
        fence();
        if (pending && fb_dma_wait(last)) { fb_gray2x(fb, g); return; }
        last = fb_dma_block(fb, y0, src);
        pending = 1;
    }
    if (fb_dma_wait(last)) { fb_gray2x(fb, g); return; }   // el dibujo de encima va despues
    fence();
    if (!fb_dma_checked) {                         // primer marco: comparar con fb_gray2x
        fb_dma_checked = 1;
        const uint64_t *f64 = (const uint64_t *)(uintptr_t)fb;
        int bad = 0, first = -1;
        for (int y = 0; y < SCR_H; ++y)
            for (int x = 0; x < SCR_W / 4; ++x) {
                const uint8_t *s = g + (y / 2) * CAM_W + 2 * x;
                uint64_t w = (uint64_t)gray2fb[s[0]] | (uint64_t)gray2fb[s[1]] << 32;
                if (f64[y * (SCR_W / 4) + x] != w) { if (first < 0) first = y * (SCR_W / 4) + x; ++bad; }
            }
        printf("iDMA: primer marco %s", bad ? "DISTINTO" : "identico a fb_gray2x\r\n");
        if (bad) {
            printf(" (%d palabras, la primera en fila %d col %d): se vuelve a la CPU\r\n", bad,
                   first / (SCR_W / 4), 4 * (first % (SCR_W / 4)));
            fb_dma_ok = 0;
            fb_gray2x(fb, g);
        }
    }
}

'''
s = s[:a] + new + s[b:]
open(p, "w").write(s)
print("OK: framebuffer con iDMA, como mucho 2 trabajos en vuelo, con limite de tiempo y comprobacion")
