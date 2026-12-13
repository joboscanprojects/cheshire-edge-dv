#!/usr/bin/env python3
"""P2 paso 7g: duplicar filas por bloques, intercalado con la CPU.

Prueba 2 (rafagas de 1 beat) ya mantiene la VGA alineada, pero se ven lineas: la CPU escribia
todas las filas pares (~23 ms) y solo despues el iDMA copiaba las impares, asi que durante 1-2
refrescos de la VGA se mostraban filas pares nuevas con impares del marco anterior (peine en lo
que se mueve). Ahora, cada 8 filas de camara, la CPU lanza la copia de ese bloque (un trabajo,
como mucho 1 en vuelo) y sigue con el siguiente: las filas impares llegan ~1 ms despues de las
pares. Ademas el iDMA va repartido en el tiempo, asi que molesta todavia menos a la VGA."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "fb_dma_dup_block" in s:
    sys.exit("ya parcheado")
old = '''    uint64_t *fb64 = (uint64_t *)(uintptr_t)fb;
    for (int y = 0; y < CAM_H; ++y) {              // solo las filas pares: la mitad de escrituras
        uint64_t *d = fb64 + (2 * y) * (SCR_W / 4);
        const uint8_t *s = g + y * CAM_W;
        for (int x = 0; x < CAM_W / 2; ++x)
            d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
    }
    fence();
    if (fb_dma_wait(fb_dma_dup_rows(fb, CAM_H))) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
'''
new = '''    uint64_t *fb64 = (uint64_t *)(uintptr_t)fb;
    uint64_t last = 0;
    int pend = 0;
    for (int y0 = 0; y0 < CAM_H; y0 += FB_RB_ROWS) {
        for (int y = y0; y < y0 + FB_RB_ROWS; ++y) {   // solo las filas pares: la mitad de escrituras
            uint64_t *d = fb64 + (2 * y) * (SCR_W / 4);
            const uint8_t *s = g + y * CAM_W;
            for (int x = 0; x < CAM_W / 2; ++x)
                d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
        }
        fence();
        if (pend && fb_dma_wait(last)) { fb_gray2x(fb, g); return; }
        last = fb_dma_dup_block(fb, y0, FB_RB_ROWS);   // el iDMA duplica este bloque mientras la CPU sigue
        pend = 1;
    }
    if (fb_dma_wait(last)) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
'''
if s.count(old) != 1:
    sys.exit("no encuentro el bucle de la variante D en fb_gray2x_dma")
s = s.replace(old, new)
old2 = 'static int fb_dma_init(volatile uint16_t *fb) {'
s = s.replace(old2, '''// duplica las filas de camara y0..y0+n-1 (pantalla 2y -> 2y+1)
static uint64_t fb_dma_dup_block(volatile uint16_t *fb, int y0, int n) {
    const uintptr_t src = (uintptr_t)fb + 2 * y0 * FB_ROW_B;
    return sys_dma_2d_memcpy(src + FB_ROW_B, src, FB_ROW_B, 2 * FB_ROW_B, 2 * FB_ROW_B, n, FB_IDMA_CONF);
}

''' + old2, 1)
# por defecto: rafagas de 1 beat (prueba 2) y sin reiniciar la VGA
s = s.replace('#define FB_IDMA_LLEN 2                          // rafagas de 2^2 = 4 beats (32 B): la VGA no se queda sin datos',
              '#define FB_IDMA_LLEN 0                          // rafagas de 1 beat: con mas, la VGA pierde datos y se desplaza')
s = s.replace('    if (FB_VGA_RESYNC || !vga_resynced) { vga_init(); vga_resynced = 1; }\n',
              '    if (FB_VGA_RESYNC && !vga_resynced) { vga_init(); vga_resynced = 1; }\n')
s = s.replace('"iDMA (CPU filas pares, iDMA 2D duplica, rafagas cortas)"', '"iDMA (CPU filas pares, iDMA duplica por bloques de 8, rafagas de 1 beat)"')
open(p, "w").write(s)
print("OK: duplicado de filas por bloques de 8, rafagas de 1 beat por defecto")
