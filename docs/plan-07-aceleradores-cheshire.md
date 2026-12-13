# Plan 07 — Detección de ojos en Cheshire: sin acelerador, desacoplado y acoplado

Objetivo: la misma aplicación (cámara OV5642 → detector de ojos → franja → clasificador abierto/cerrado → VGA) en tres arquitecturas, medida igual en las tres, y publicada en GitHub junto a croc-pmu y cva6-uvm.

Las tres variantes cubren dos de las tres escalas de especialización de la figura de referencia:
- **P1, sin acelerador:** todo en el CVA6, con C entero optimizado. Es la línea base.
- **P2, acelerador desacoplado** (azul, "decoupled, shared L2"): un periférico AXI con su propio DMA que lee y escribe en DRAM/LLC. La CPU solo lo programa y espera.
- **P3, extensión del núcleo** (naranja, "core extensions, shared L0"): un coprocesador CV-X-IF del CVA6, con instrucciones INT8 SIMD nuevas que leen y escriben los registros del núcleo.

La escala verde, un clúster con L1 compartida (TCDM), exige meter un clúster PULP/Snitch en Cheshire. Queda como posible P4, porque no cabe holgado en el XC7K325T junto al resto y no aporta tanto como P2 y P3.

**Este proyecto no usa UVM.** La verificación se hace con Verilator + cocotb y la referencia entera en Python (golden_*.py).

## Estado (13 dic 2026)

| Variante | Estado | Detector | Clasificador | Demo |
|---|---|---|---|---|
| P1 (CPU) | Hecho | 418 ms (6,06 ciclos/MAC) | 181 ms desde SPM / 363 ms desde DRAM | 1,2 FPS |
| P3 (CV-X-IF `edge_cvxif`) | **Hecho** | **115 ms** (×3,61) | **44 ms** (×8,2, mismo binario) | **2,3–2,7 FPS** |
| P2 (desacoplado, DMA) | Siguiente | — | — | — |

## Base común (ya hecha)

| Pieza | Estado |
|---|---|
| Detector EyeNet INT8 (13 capas, 3,46 MMAC) | QAT, F1 0,942 = float; C bit a bit con golden_eyenet.py |
| Clasificador INT8 (03_drowsiness, reentrenado con OV5642) | QAT; C bit a bit con golden_eyes.py |
| Preprocesado (to_96, franja) | C bit a bit con PIL |
| App v14 (arducam_eyes) | Funciona en placa, arranque desde DRAM con el ZSL (mk_dram_sd.sh) |
| Vectores golden por capa | Generadores gen_eyes_c.py / gen_eyenet_c.py |

Regla para P2 y P3: cada capa acelerada debe dar exactamente los mismos bytes que la referencia entera. Los golden y checksums por capa ya existen y sirven para verificar el RTL, la simulación y la placa.

## Métricas (iguales en los tres)

- Ciclos por capa y por red (tabla de eyenet_app), ciclos/MAC y FPS de la demo completa.
- Recursos del FPGA: LUT, FF, DSP y BRAM del acelerador, y WNS a 50 MHz.
- Potencia estimada (Vivado report_power) y energía por inferencia.
- Esfuerzo de software: líneas cambiadas en la app y cómo se programa.
- Comparar siempre dentro del mismo binario: el lugar desde donde se ejecuta (SPM o DRAM) cambia mucho el resultado; el clasificador v2 tarda 181 ms en SPM y 363 ms en DRAM.

## P1 — Sin acelerador (CVA6)

Estado: funcionando. Detector 414–418 ms (6,0 ciclos/MAC; las 1x1 son el 71 % del tiempo), clasificador 181 ms en SPM (5,6 ciclos/MAC), demo ~1,2 FPS. Tag `v1.0-baseline`.

## P3 — Extensión del núcleo (CV-X-IF del CVA6) — HECHO

Documentación completa en el repo: `docs/p3-paso1-cvxif.md`, `docs/p3-paso2-edge-cvxif.md` y `docs/p3-cvxif-resultados.md` (rama `p3-cvxif`).

- **Hardware:** `edge_cvxif` con `dot8` (8 MAC uint8×int8) y `requant` (sin estado, 2 rs; opcode 0x7B, funct3 1, funct7 0x10/0x11), ALU de 3 etapas. Con 1 ciclo fallaba el timing (WNS −4,565 ns, camino desde la lógica de *issue* del CVA6); con 3 etapas se cumple a 50 MHz. Sustituye a `cvxif_example_coprocessor` con la misma interfaz.
- **Verificación:** cocotb + Verilator, 6/6 tests de la ALU y 4/4 del coprocesador, que no dependen de la latencia; se probaron fallos inyectados. En placa, 10 000 casos de cada instrucción sin fallos.
- **ILA:** sondas como copias registradas, disparo con una instrucción marcador (`rs1 = 0xDEADBEEFCAFEF00D`) y análisis del CSV. Latencia de 3 ciclos; nunca había más de una instrucción en vuelo por culpa del código.
- **Modelo de coste del CVA6, medido (`cvxif_tput.c`):** 1 instrucción CV-X-IF por ciclo si son independientes; latencia de 3; una carga tarda 3 ciclos en poder usarse; cada escritura (`sb`/`sd`) cuesta 3 ciclos; el framebuffer en DRAM se escribe a ~12 MB/s.
- **Kernels:** las 1×1 segmentadas a mano (asm volatile con restricción "m", 4 píxeles) y las 3×3 con el orden del compilador (ventana por columnas deslizante + mul escalar). Se eligen con `eyenet_use_cvxif` (bits 0–3, por defecto 7). El clasificador reordena la entrada a HWC con el borde incluido, y cada posición de la ventana son C/8 `dot8`.
- **Cifras:** detector 418 → 115 ms (1×1 ×6,3, conv3 ×2,6, dw3 ×1,6); clasificador 363 → 44 ms; demo 1,2 → 2,3–2,7 FPS.
- **Lo que no funcionó:** relleno con escrituras de 64 bits, desactivar el planificador de GCC, 8 píxeles con orden fijo (GCC recurre a la pila) y kernels B en las 3×3.
- **Lo que queda en la demo:** JPEG (~105 ms), escalado (72 ms) y escritura del framebuffer (~52 ms). Es el argumento para P2 (DMA).

## P2 — Acelerador desacoplado (AXI, propio DMA) — SIGUIENTE

Arquitectura:
- **Registros de configuración** (subordinado, reg_ext de Cheshire): dirección de descriptor, inicio, estado e interrupción.
- **Motor DMA** (gestor AXI en axi_ext): lee pesos y activaciones de DRAM y escribe resultados uint8.
- **Núcleo de cálculo:** array sistólico INT8 de 8x8 (después 16x16) para GEMM, que cubre las 1x1 directamente y las 3x3 normales con im2col en el DMA. Lleva una unidad de recuantización (M_int de 16 bits y shift, ReLU con clamp 0..255) igual que la referencia.
- **Depthwise:** se puede dejar en el coprocesador de P3 (combinación P2 + P3), o añadir después una unidad dw 3x3 con ventana deslizante.
- **Programación:** una lista de descriptores por capa (dirección de entrada/salida, C, O, H, stride, punteros a pesos, M y shift). El C actual (eyenet_layer_t) ya tiene casi todos esos campos.
- **Extra:** usar el iDMA de Cheshire para escribir el framebuffer en ráfagas (hoy limitado a ~12 MB/s).

Verificación:
- Simulación con Verilator + cocotb: el testbench en Python carga los params .npz, ejecuta cada capa en el RTL y la compara con golden_eyenet.py / golden_eyes.py, capa a capa y bit a bit. Memoria AXI y registros modelados en cocotb (cocotbext-axi).
- Pruebas aleatorias por capa (C, O, H, stride, M/shift) contra la referencia entera de Python.
- En placa: la misma eyenet_app con los kernels sustituidos por el acelerador, comparando checksums.

Resultado esperado: las 1x1 bajan a unas decenas de miles de ciclos de cálculo (estimado 15–40 ms el detector). El límite real será el DMA, el ancho de banda DRAM/LLC y el coste fijo por capa en las capas pequeñas de EyeNet.

## Orden recomendado

1. **P1:** hecho.
2. **P3 (CV-X-IF):** hecho (detector ×3,6, clasificador ×8, demo ≈×2).
3. **P2 (desacoplado):** el más grande (DMA, array, descriptores) y el que más acelera.
4. **Portfolio:** README con la tabla comparativa y el diagrama de las escalas.

## GitHub

Repos (en una organización o en el perfil):
- `cheshire-edge-eyes` (hoy `cheshire-edge-dv`): monorepo con la demo.
  - `models/`: PyTorch, QAT, golden y generadores.
  - `sw/`: kernels C, apps y mk_dram_sd.sh.
  - `hw/p2-decoupled/` y `hw/p3-cvxif/` (hoy `hw/cvxif/`), con sus testbenches cocotb + Verilator (`verif/`).
  - `results/`: tablas y logs de placa.
  - `docs/`: arquitectura y vídeo/GIF de la demo.
- `croc-pmu` y `cva6-uvm`: repos aparte, enlazados desde un README de perfil. Este proyecto no usa UVM; la verificación con UVM se muestra en cva6-uvm.

Licencias y datos:
- Respetar las licencias de terceros: Cheshire (Solderpad), TJpgDec (ChaN), tablas ArduCAM (LGPL 2.1).
- No subir imágenes de CelebA ni DMD; solo scripts y enlaces de descarga.
- Las capturas propias sí se pueden publicar si se quiere.
