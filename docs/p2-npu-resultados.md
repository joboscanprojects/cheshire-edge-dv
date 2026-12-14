# P2 · Resultados: acelerador desacoplado edge_npu (+ P3 en el mismo bitstream)

Detector de ojos EyeNet INT8 (13 capas, 3,46 MMAC) y clasificador abierto/cerrado en PULP Cheshire:
CVA6 RV64GC a 50 MHz en una Genesys 2 (XC7K325T), Vivado 2025.1. Las tres variantes ejecutan el mismo
programa y la misma red, y dan los mismos bytes que la referencia entera en Python (golden, capa a capa).

## Resumen

| | P1: solo CPU | P3: CV-X-IF (`edge_cvxif`) | **P2 + P3 (`edge_npu` + `edge_cvxif`)** |
|---|---|---|---|
| Acoplamiento | — | en el núcleo (registros, "shared L0") | periférico AXI con DMA ("shared L2") + núcleo |
| Detector | 417 ms (6,06 ciclos/MAC) | 115 ms (×3,6) | **70 ms (×5,9)** |
| Capas 1x1 del detector | 14,9 Mciclos | 2,36 Mciclos | **0,14 Mciclos** (×17 frente a P3) |
| Clasificador | 363 ms | 44 ms | 44–48 ms (sigue en P3) |
| Demo con cámara (ojos detectados) | 1,2 FPS | 2,3–2,7 FPS | **2,6 FPS** (v16) / **2,7** (v18) |
| Demo sin ojos (sin clasificador) | — | — | **3,1–3,3 FPS** (v16) / **3,2–3,4** (v18); el JPEG varía con la escena |
| Resultado | golden bit a bit | golden bit a bit | golden bit a bit, 0 errores AXI |

## edge_npu (P2)

- **Qué calcula:** capas 1x1 (pointwise) como GEMM sobre la activación CHW.
  - X [C][P]: cada palabra de 64 bits son 8 píxeles de un canal.
  - W traspuesta [C][O8].
  - Y [O][P], uint8 recuantizado o int32 (última capa).
  - No hay que reordenar nada en la CPU; P3 necesitaba pasar a HWC.
- **Matriz:** 8×8 output-stationary. Cada ciclo hace un producto exterior 8×8 (64 MAC s8·u8), con un banco sombra para vaciar mientras calcula el siguiente bloque.
- **Recuantización:** 8 carriles, 2 etapas: `clamp(((acc+b)·M + 2^(sh-1)) >> sh, 0, 255)`, la misma aritmética que `rq()` en C y que `requant` de P3.
- **DMA propio AXI4:**
  - Lectura y escritura independientes.
  - Ráfagas de hasta 256 beats que nunca cruzan 4 KB.
  - Se detiene si no hay sitio en los buffers.
  - Responde con error ante cualquier respuesta que no sea OKAY.
- **Buffers locales:** X 32 KB, Y 32 KB, W 4 KB, PR 512 B.
- **Integración en Cheshire:**
  - Registros en `0x4400_0000` (reg_ext, índice 1, junto a los de la FPGA en 0x4300_0000).
  - El DMA es el gestor `axi_ext_mst` y llega a la DRAM por el LLC, igual que la CPU.
  - VERSION = `0x4E50_0001`.
- **Coherencia:** la D$ del CVA6 es write-through. `fence` antes de lanzar vacía el buffer de escritura; `fence` después de terminar invalida la D$ antes de leer Y. Lo hace `npu_wait()`.

### FPGA (junto a P3, mismo bitstream)

| | edge_npu | SoC completo |
|---|---|---|
| LUT | 13 070 | 155 412 |
| FF | 6 888 | 124 994 |
| RAMB36 / RAMB18 | 16 / 2 | 176 / 24 |
| DSP | 23 (Vivado hace 41 de los 64 productos en LUT) | 52 |
| Timing a 50 MHz | | WNS +0,128 ns, WHS +0,050 ns |

## Detector capa a capa (kciclos, misma app `eyenet_npu_app`)

| capa | tipo | entrada → salida | P1 (v2) | P3 (v5) | P2 (v6) | P2+P3 (v7) |
|---|---|---|---|---|---|---|
| 0 | conv3x3 | 1×96×96 → 16×48×48 | 1897 | 730 | 1873 | 712 |
| 1 | dw3x3 | 16×48×48 → 16×24×24 | 879 | 832 | 877 | 836 |
| 2 | pw1x1 | 16×24×24 → 32×24×24 | 2002 | 280 | 16 | 16 |
| 3 | dw3x3 | 32×24×24 → 32×24×24 | 1384 | 682 | 1352 | 663 |
| 4 | pw1x1 | 32×24×24 → 32×24×24 | 3400 | 519 | 28 | 27 |
| 5 | dw3x3 | 32×24×24 → 32×12×12 | 430 | 392 | 397 | 378 |
| 6 | pw1x1 | 32×12×12 → 64×12×12 | 1686 | 202 | 21 | 21 |
| 7 | dw3x3 | 64×12×12 → 64×12×12 | 711 | 361 | 700 | 353 |
| 8 | pw1x1 | 64×12×12 → 64×12×12 | 3059 | 521 | 30 | 30 |
| 9 | dw3x3 | 64×12×12 → 64×12×12 | 707 | 356 | 698 | 353 |
| 10 | pw1x1 | 64×12×12 → 64×12×12 | 3062 | 517 | 29 | 29 |
| 11 | pw1x1 | 64×12×12 → 32×12×12 | 1529 | 283 | 8 | 8 |
| 12 | pw1x1 | 32×12×12 → 3×12×12 (int32) | 122 | 33 | 2 | 3 |
| | **total** | | **20 974** (417 ms) | **5 802** (115 ms) | **6 164** (122 ms) | **3 551** (70 ms) |

Lectura:
- **Por tipo de capa:**
  - Con la NPU, las 1x1 pasan de ~0,9 ciclos/MAC (P3) a 0,02–0,07 ciclos/MAC.
  - En placa son 136 kciclos frente a los 61 k de la simulación. La diferencia es el coste fijo por lanzamiento (unos 1,4 k ciclos: registros, fences, espera) y la latencia real de DRAM y LLC.
  - P2 solo (v6) no mejora a P3: las 3x3 en C pesan demasiado. Lo que da el resultado es la combinación: cada capa va al acelerador que mejor encaja con ella.
- **Qué limita ahora:** las depthwise 3x3 (2,6 Mciclos, el 73 %) y la conv3 (0,7 Mciclos).
  - La capa 1 apenas mejora con P3 (10 ciclos/MAC). La limitan la copia con borde y la memoria, no el cálculo.

## Demo con cámara (arducam_eyes_cvxif v16, OV5642 320×240 JPEG → VGA 640×480)

Tiempos por imagen (ms) con P2 + P3, medidos en placa:

| etapa | con ojos | sin ojos |
|---|---|---|
| SPI (FIFO de la cámara) | 12 | 8 |
| JPEG (TJpgDec) | 105 | 88 |
| preprocesado (escala a 96×96) | 72 | 72 |
| **detector** | **70** (P3: 115) | **70** |
| clasificador | 48 | 0 |
| VGA (framebuffer + dibujo) | 59 | 51 |
| **FPS** | **2,6** | **3,3** |

Con P2 + P3, el detector deja de ser la etapa más lenta. JPEG, el escalado y la escritura del framebuffer (todo en la CPU) se llevan ahora unos 235 ms de los ~370 ms de cada imagen.

## Framebuffer con el iDMA de Cheshire y doble buffer (pasos 7 y 8)

Escribir el framebuffer (gris 320×240 a RGB565 640×480, 600 KB) era la tercera etapa más lenta de la demo. Antes de tocarla se midió (`fb_bw`, `fb_stress`):

| Escritura | ciclos / 8 B | MB/s |
|---|---|---|
| CPU `sd` → DRAM (patrón de `fb_gray2x`) | 29 | 13 |
| CPU `sd` → SPM sin caché | 6,1 | 65 |
| iDMA 1D / 2D (ráfagas largas) | 1,1 | 343–350 |

- **Lo que limita a la CPU** no es la instrucción (1 `sd` cada 3 ciclos), sino el camino write-through: una escritura AXI por `sd` hasta el LLC y la DRAM.
- **El iDMA** copia el marco entero en 1,7 ms, y lanzar un trabajo cuesta 175 ciclos.

Versión probada (v17):
- La CPU escribe solo las filas pares del framebuffer (la mitad de escrituras).
- Un único trabajo 2D del iDMA copia cada fila par en la impar, con ráfagas de 1 beat.
- Hay espera con límite de tiempo, comprobación completa del primer marco y vuelta a la CPU si algo falla.

| | v16 (CPU) | v17/v18 (CPU + iDMA; v18 con doble buffer) |
|---|---|---|
| vga sin ojos | 51–52 ms | **40 ms** |
| vga con ojos | 59 ms | **46 ms** |
| FPS sin ojos / con ojos (misma escena) | 3,1 / 2,6 | **3,2 / 2,7** |

**Doble buffer (v18, paso 8):**
- En `axi_vga_fetcher.sv`, `START_ADDR` solo se toma al acabar de pedir el marco en curso, así que se puede cambiar en cualquier momento sin perder la sincronía.
- Cada imagen se dibuja entera en el buffer que no se ve (0x8100_0000 / 0x8120_0000) y al final se cambia `START_ADDR`. Antes de volver a escribir en el buffer anterior se esperan ≥ 25 ms.
- Cuesta 0 ms. La demo v18 (iDMA + doble buffer) da **2,7 FPS con ojos y 3,2–3,4 sin ojos** (vga 40 / 46 ms).

Con doble buffer siguen viéndose algunas líneas finas. Eso demuestra que **no son tearing**: la VGA nunca lee el buffer que se está escribiendo. Son lecturas de la VGA que llegan tarde mientras el iDMA ocupa la DRAM, aunque sea con ráfagas de 1 beat. Con la CPU sola (v16) no aparecen. Para quitarlas del todo haría falta dar prioridad a la VGA en el crossbar/LLC o una FIFO mayor en `axi_vga`, y las dos cosas son cambios de hardware.


Hallazgos (para quien use iDMA + axi_vga en Cheshire):
1. **iDMA leyendo de la SPM con la VGA activa cuelga el sistema** en el primer marco (sin VGA, `fb_bw` sí funcionaba). Con origen en DRAM no pasa. No se investigó la causa en el LLC; se evita la SPM.
2. **La cola de trabajos del iDMA tiene 2 entradas** (`DmaJobFifoDepth = 2`) y el frontend retiene 1 más. Pedir más trabajos sin esperar provocó filas sin copiar y una espera eterna. Como mucho 2 en vuelo.
3. **`axi_vga` no se realinea si pierde un dato.** Con ráfagas largas del iDMA, las lecturas de la VGA llegan tarde y la imagen queda girada para siempre. Reiniciarla en cada marco hace que el monitor pierda la señal unos segundos. La solución es limitar las ráfagas del iDMA a 1 beat (`SRC/DST_REDUCE_LEN`, `MAX_LLEN = 0` en `CONF`); 4 beats todavía no bastaban.
4. **Quedan algunas líneas finas** incluso con doble buffer. Son lecturas tardías de la VGA mientras trabaja el iDMA, no tearing.
   - Probar a duplicar por bloques de 8 filas o a componer en un buffer aparte de la DRAM lo empeoró.

## Verificación (sin UVM: Verilator + cocotb + referencia entera en Python)

- **`npu_array`:** 500 bloques aleatorios contra `npu_ref.tile`, incluido el caso de 1 beat y el banco sombra.
- **`npu_requant`:** valores extremos y aleatorios contra `requant()`.
- **`npu_dma`:** ida y vuelta con y sin 40 % de contrapresión, lectura y escritura a la vez, y rendimiento (4100 ciclos por 4096 palabras). Un monitor de reglas AXI comprueba el límite de 4 KB y `wlast`.
- **`edge_npu` (top):** 100 capas aleatorias con 30 % de contrapresión, más las 7 capas 1x1 reales de EyeNet, bit a bit con la salida final golden.
- **Fallos inyectados, todos detectados:**
  - snap sin el último beat;
  - pesos sin signo;
  - redondeo sin −1;
  - DMA sin límite de 4 KB;
  - `wlast` adelantado;
  - stall sin `snap1`, que falla con C = 1.
- **En placa:**
  - `npu_hello`: 29/29 capas OK (uint8 e int32), con la prueba de coherencia: Y con basura en la D$ antes de lanzar.
  - `eyenet_npu_app`: 2/2 golden en las 4 versiones.
  - Demo: `REDES: OK (bit a bit)`.

## Qué ha costado

- **Vivado 2025.1:** dio segfault en los informes de síntesis (después de `report_cdc`). La implementación se reanudó desde la síntesis con `util/p2_reanudar_impl.tcl`.
- **Placa:** openFPGALoader dejaba DONE = 0. Se programa con Hardware Manager.
- **`npu_hello`:** al principio no cabía en la SPM (64 KB); se redujeron los buffers.

## Siguientes pasos posibles

1. **Prioridad para la VGA en el crossbar/LLC, o una FIFO mayor en `axi_vga`:** quitaría las líneas que deja el iDMA.
2. **Unidad depthwise 3x3 en la NPU,** o la conv3 con im2col en el DMA: son el 73 % del detector.
3. **Solapar CPU y NPU:** preparar la siguiente capa o la siguiente imagen mientras la NPU calcula, con la interrupción `irq_o` ya disponible.
4. **Matriz 16×16:** en EyeNet daría poco, porque las 1x1 ya son el 4 % del detector.
