#!/usr/bin/env python3
"""P2 paso 7f: la VGA no se resincroniza sola.

Con rafagas cortas la imagen ya no se parte, pero sale girada (desplazada media pantalla y unos
pixeles): axi_vga lee FRAME_SIZE bytes en bucle y, si en algun momento pierde un dato (una vez
basta, p. ej. durante la primera copia grande), todo lo que viene despues queda desplazado para
siempre. Arreglo: reiniciar la VGA (vga_init: desactivar y activar, vuelve a FB_ADDR) despues del
primer marco por iDMA y, con -DFB_VGA_RESYNC=1, despues de cada marco. Ejecutar sobre 7e."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "FB_VGA_RESYNC" in s:
    sys.exit("ya parcheado")
old = '''    if (fb_dma_wait(fb_dma_dup_rows(fb, CAM_H))) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
'''
new = '''    if (fb_dma_wait(fb_dma_dup_rows(fb, CAM_H))) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
    static int vga_resynced = 0;                   // axi_vga no se realinea sola si pierde un dato
    if (FB_VGA_RESYNC || !vga_resynced) { vga_init(); vga_resynced = 1; }
'''
if s.count(old) != 1:
    sys.exit("no encuentro la espera del iDMA en fb_gray2x_dma (variante D)")
s = s.replace(old, new)
old2 = '#ifndef FB_IDMA_LLEN'
if s.count(old2) != 1:
    sys.exit("no encuentro FB_IDMA_LLEN (aplica antes p2_demo_idma_llen.py)")
s = s.replace(old2, '''#ifndef FB_VGA_RESYNC
#define FB_VGA_RESYNC 0                         // 1: reiniciar la VGA despues de cada marco por iDMA
#endif
#ifndef FB_IDMA_LLEN''')
open(p, "w").write(s)
print("OK: VGA reiniciada tras el primer marco por iDMA (FB_VGA_RESYNC=1: tras cada marco)")
