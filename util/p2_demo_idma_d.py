#!/usr/bin/env python3
"""P2 paso 7d: framebuffer con iDMA, variante D de fb_stress (la unica forma comprobada con la VGA activa).

fb_stress (VGA activa, 100 marcos por variante): D (CPU filas pares + 1 iDMA 2D) 28 ms OK,
C (bloques en DRAM) 27 ms OK, B y A (iDMA leyendo de la SPM) cuelgan el sistema en el primer
marco. Se usa D: la CPU escribe solo las filas pares del framebuffer (la mitad que fb_gray2x) y un
unico trabajo 2D del iDMA copia cada fila par en la impar siguiente. Sin SPM, un trabajo por marco.
Ejecutar desde la raiz del repo, sobre la v17 con p2_demo_idma_fix.py aplicado."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "variante D" in s:
    sys.exit("ya parcheado")
a = s.find("static int fb_dma_checked = 0;")
b = s.find("static void fb_gray2x_any(volatile uint16_t *fb, const uint8_t *g) {")
if a < 0 or b < 0 or a > b:
    sys.exit("no encuentro el bloque de p2_demo_idma_fix.py (fb_dma_checked ... fb_gray2x_any)")
new = r'''static int fb_dma_checked = 0;                   // el primer marco por iDMA se comprueba entero

// Espera al trabajo 'id' (terminan en orden; IDs de 32 bits). 0 = listo, -1 = tiempo agotado.
static int fb_dma_wait(uint64_t id) {
    for (uint32_t n = 0; n < 2000000; ++n)
        if ((int32_t)((uint32_t)*sys_dma_done_ptr() - (uint32_t)id) >= 0) return 0;
    printf("iDMA: tiempo agotado esperando id %d (done %d): se vuelve a la CPU\r\n", (int)id,
           (int)*sys_dma_done_ptr());
    fb_dma_ok = 0;
    return -1;
}

// variante D de fb_stress: nada de SPM (el iDMA leyendo de la SPM cuelga el sistema con la VGA activa)
static uint64_t fb_dma_dup_rows(volatile uint16_t *fb, int nrows) {
    return sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, (uintptr_t)fb, FB_ROW_B, 2 * FB_ROW_B,
                             2 * FB_ROW_B, nrows, DMA_CONF_DECOUPLE_NONE);
}

static int fb_dma_init(volatile uint16_t *fb) {
    if (!FB_IDMA || !CHS_REGS->hw_features.f.dma) return 0;
    fb_dma_ok = 1;
    uint64_t *f64 = (uint64_t *)(uintptr_t)fb;
    for (int i = 0; i < 2 * SCR_W / 4; ++i) f64[i] = 0x5A5A000000000000ull | i;   // filas 0 y 1
    fence();
    if (fb_dma_wait(fb_dma_dup_rows(fb, 1))) return 0;
    fence();
    for (int i = 0; i < SCR_W / 4; ++i)
        if (f64[SCR_W / 4 + i] != (0x5A5A000000000000ull | i)) return 0;
    return 1;
}

static void fb_gray2x(volatile uint16_t *fb, const uint8_t *g);
static void fb_gray2x_dma(volatile uint16_t *fb, const uint8_t *g) {
    uint64_t *fb64 = (uint64_t *)(uintptr_t)fb;
    for (int y = 0; y < CAM_H; ++y) {              // solo las filas pares: la mitad de escrituras
        uint64_t *d = fb64 + (2 * y) * (SCR_W / 4);
        const uint8_t *s = g + y * CAM_W;
        for (int x = 0; x < CAM_W / 2; ++x)
            d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
    }
    fence();
    if (fb_dma_wait(fb_dma_dup_rows(fb, CAM_H))) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
    if (!fb_dma_checked) {                         // primer marco: comparar con fb_gray2x
        fb_dma_checked = 1;
        int bad = 0, first = -1;
        for (int y = 0; y < SCR_H; ++y)
            for (int x = 0; x < SCR_W / 4; ++x) {
                const uint8_t *s = g + (y / 2) * CAM_W + 2 * x;
                uint64_t w = (uint64_t)gray2fb[s[0]] | (uint64_t)gray2fb[s[1]] << 32;
                if (fb64[y * (SCR_W / 4) + x] != w) { if (first < 0) first = y * (SCR_W / 4) + x; ++bad; }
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
s = s.replace('"iDMA (filas compuestas en SPM, duplicadas por iDMA)"', '"iDMA (CPU filas pares, iDMA 2D duplica)"')
open(p, "w").write(s)
print("OK: framebuffer con iDMA, variante D (sin SPM)")
