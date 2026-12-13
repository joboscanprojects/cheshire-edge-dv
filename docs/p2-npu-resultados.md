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
| Demo con cámara (ojos detectados) | 1,2 FPS | 2,3–2,7 FPS | **2,6 FPS** |
| Demo sin ojos (sin clasificador) | — | — | **3,3 FPS** |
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

1. **iDMA de Cheshire para el framebuffer:** hoy son ~52 ms por imagen, con escrituras de bytes a ~12 MB/s.
2. **Unidad depthwise 3x3 en la NPU,** o la conv3 con im2col en el DMA: son el 73 % del detector.
3. **Solapar CPU y NPU:** preparar la siguiente capa o la siguiente imagen mientras la NPU calcula, con la interrupción `irq_o` ya disponible.
4. **Matriz 16×16:** en EyeNet daría poco, porque las 1x1 ya son el 4 % del detector.
