#!/usr/bin/env python3
"""P2 paso 7e: rafagas cortas en el iDMA para no dejar sin datos a la VGA.

Con la variante D la demo funciona (3,2 FPS) pero la imagen sale desplazada/partida: el iDMA
(hasta 16 transacciones de hasta 256 beats en vuelo) ocupa el LLC/DRAM tanto tiempo que las
lecturas de la VGA llegan tarde, su FIFO se vacia y pierde la alineacion del marco.
Arreglo: limitar la longitud de rafaga del iDMA con los campos SRC/DST_REDUCE_LEN y MAX_LLEN del
registro CONF: rafagas de 2^FB_IDMA_LLEN beats (por defecto 2 -> 4 beats = 32 B), asi una lectura
de la VGA espera como mucho unas pocas rafagas pequenas. Ejecutar sobre la variante D."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "FB_IDMA_LLEN" in s:
    sys.exit("ya parcheado")
old = '''static uint64_t fb_dma_dup_rows(volatile uint16_t *fb, int nrows) {
    return sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, (uintptr_t)fb, FB_ROW_B, 2 * FB_ROW_B,
                             2 * FB_ROW_B, nrows, DMA_CONF_DECOUPLE_NONE);
}'''
new = '''#ifndef FB_IDMA_LLEN
#define FB_IDMA_LLEN 2                          // rafagas de 2^2 = 4 beats (32 B): la VGA no se queda sin datos
#endif
#define FB_IDMA_CONF ((1u << IDMA_REG64_2D_CONF_SRC_REDUCE_LEN_BIT) |                \\
                      (1u << IDMA_REG64_2D_CONF_DST_REDUCE_LEN_BIT) |                \\
                      ((uint64_t)FB_IDMA_LLEN << IDMA_REG64_2D_CONF_SRC_MAX_LLEN_OFFSET) | \\
                      ((uint64_t)FB_IDMA_LLEN << IDMA_REG64_2D_CONF_DST_MAX_LLEN_OFFSET))
static uint64_t fb_dma_dup_rows(volatile uint16_t *fb, int nrows) {
    return sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, (uintptr_t)fb, FB_ROW_B, 2 * FB_ROW_B,
                             2 * FB_ROW_B, nrows, FB_IDMA_CONF);
}'''
if s.count(old) != 1:
    sys.exit("no encuentro fb_dma_dup_rows de la variante D")
s = s.replace(old, new)
s = s.replace('"iDMA (CPU filas pares, iDMA 2D duplica)"', '"iDMA (CPU filas pares, iDMA 2D duplica, rafagas cortas)"')
open(p, "w").write(s)
print("OK: iDMA con rafagas de", "2^FB_IDMA_LLEN beats (por defecto 4)")
