#!/usr/bin/env python3
"""P2 paso 8: doble buffer en la VGA (v18).

axi_vga (axi_vga_fetcher.sv) solo toma START_ADDR cuando termina de pedir el marco en curso, asi
que se puede cambiar en cualquier momento sin perder la sincronia. Cada imagen se dibuja entera en
el buffer que NO se ve (gris, cruces, recuadros, vista previa, texto, FPS) y al final se cambia
START_ADDR: la VGA nunca lee un buffer a medio escribir, asi que desaparecen las rayas, tanto con
la CPU como con el iDMA. Antes de volver a escribir en el buffer que se acaba de dejar se esperan
25 ms (mas que un marco VGA de 16,7 ms); en la demo siempre han pasado ya ~250 ms.
Buffers: FB_ADDR (0x8100_0000) y FB_ADDR2 (0x8120_0000), 600 KiB cada uno. -DFB_DBUF=0 lo desactiva.
Se aplica sobre la v16 o sobre la v17 (iDMA). Ejecutar desde la raiz del repo."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "FB_DBUF" in s:
    sys.exit("ya parcheado")
def rep(old, new, n=1):
    global s
    if s.count(old) != n:
        sys.exit(f"no encuentro (o esta repetido): {old[:70]!r}")
    s = s.replace(old, new)

rep('#define FB_ADDR         0x81000000UL    // RGB565 framebuffer, 600 KiB\n',
    '#define FB_ADDR         0x81000000UL    // RGB565 framebuffer, 600 KiB\n'
    '#define FB_ADDR2        0x81200000UL    // segundo framebuffer (doble buffer), 600 KiB\n'
    '#ifndef FB_DBUF\n#define FB_DBUF 1                       // 1 = doble buffer en la VGA\n#endif\n')

rep('static void vga_init(void) {', '''static uintptr_t vga_front = FB_ADDR;          // buffer que esta mostrando la VGA
static uint64_t fb_swap_t = 0;                  // cuando se cambio por ultima vez

static void vga_init(void) {''')
rep('= (uint32_t)FB_ADDR;', '= (uint32_t)vga_front;')
rep('= (uint32_t)(FB_ADDR >> 32);', '= (uint32_t)((uint64_t)vga_front >> 32);')

rep('static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {', '''// ---- doble buffer (P2 paso 8)
// buffer donde dibujar la siguiente imagen: el que no se ve
static volatile uint16_t *fb_back(void) {
    return (volatile uint16_t *)(FB_DBUF && vga_front == FB_ADDR ? FB_ADDR2 : FB_ADDR);
}
// la VGA sigue leyendo el buffer anterior hasta acabar el marco en curso (<= 16,7 ms)
static void fb_wait_free(void) {
    if (FB_DBUF) while (get_mcycle() - fb_swap_t < core_freq / 40) {}
}
// muestra 'fb': axi_vga toma la direccion nueva al empezar el siguiente marco
static void fb_present(volatile uint16_t *fb) {
    if (!FB_DBUF) return;
    fence();                                    // todo lo dibujado ya esta en memoria
    vga_front = (uintptr_t)fb;
    *reg32((void *)&__vga_base_addr__, AXI_VGA_START_ADDR_LOW_REG_OFFSET) = (uint32_t)vga_front;
    fb_swap_t = get_mcycle();
}

static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {''')

if s.count('        fb_gray2x_any(fb, gray);\n') == 1:
    rep('        fb_gray2x_any(fb, gray);\n', '        fb = fb_back();                     // se dibuja en el buffer que no se ve\n        fb_wait_free();\n        fb_gray2x_any(fb, gray);\n')
else:
    rep('        fb_gray2x(fb, gray);\n', '        fb = fb_back();                     // se dibuja en el buffer que no se ve\n        fb_wait_free();\n        fb_gray2x(fb, gray);\n')

rep('        text(fb, SCR_W - 6 * 3 * 7 - 10, SCR_H - 32, line, C_WHITE, 3);\n',
    '        text(fb, SCR_W - 6 * 3 * 7 - 10, SCR_H - 32, line, C_WHITE, 3);\n        fb_present(fb);                     // se muestra la imagen completa\n')

s = s.replace(', v17 (P3 edge_cvxif', ', v18 (P3 edge_cvxif').replace(', v16 (P3 edge_cvxif', ', v18 (P3 edge_cvxif')
rep('    printf("%s\\r\\n", bad ? "REDES: FALLO en los vectores golden" : "REDES: OK (bit a bit)");',
    '    printf("%s\\r\\n", bad ? "REDES: FALLO en los vectores golden" : "REDES: OK (bit a bit)");\n'
    '    printf("VGA: %s\\r\\n", FB_DBUF ? "doble buffer (0x81000000 / 0x81200000)" : "un buffer");')
open(p, "w").write(s)
print("OK: arducam_eyes_cvxif.c -> v18 (doble buffer)")
