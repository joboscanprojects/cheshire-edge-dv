# P3 — Acelerador acoplado por CV-X-IF en Cheshire: `edge_cvxif`

**Repositorio:** `cheshire-edge-dv` · **Rama:** `p3-cvxif`
**Plataforma:** PULP Cheshire, CVA6 RV64GC a 50 MHz, Genesys 2 (XC7K325T), Vivado 2025.1
**Aplicación:** detector de ojos EyeNet INT8 y clasificador abierto/cerrado INT8, con cámara OV5642 y salida VGA
**Verificación:** cocotb + Verilator, con modelos de referencia en Python (sin UVM)

Detalle de cada paso: [P3 · Paso 1](p3-paso1-cvxif.md) (CV-X-IF con el coprocesador de ejemplo) y [P3 · Paso 2](p3-paso2-edge-cvxif.md) (`edge_cvxif`, timing e ILA).

---

## 1. Resultados

| | P1 (solo CPU) | P3 (`edge_cvxif`) | Mejora |
|---|---|---|---|
| **Detector EyeNet** (3.46 MMAC) | 418 ms · 6.06 ciclos/MAC | **115 ms** · 1.67 ciclos/MAC | **×3.61** |
| **Clasificador** (1.62 MMAC), mismo binario | 363 ms · 11.2 ciclos/MAC | **44 ms** · 1.36 ciclos/MAC | **×8.2** |
| **Demo cámara → VGA** | 1.2 FPS | **2.3 FPS** con dos ojos · **2.7 FPS** sin ojos | **≈×2** |

- Todas las versiones coinciden **bit a bit** con los vectores golden de Python en la placa: 2 vectores del detector y 8 del clasificador.
- El hardware que se añade son **dos instrucciones**, `dot8` y `requant`, con una ALU segmentada en 3 etapas. El timing se cumple a 50 MHz.

> En P1 el clasificador se midió en 181 ms ejecutándose desde la SPM. En estas medidas la app se ejecuta desde DRAM, y la misma v2 tarda 363 ms. Por eso la comparación justa es la del mismo binario (×8.2). Frente a los 181 ms de P1, la mejora es ×4.1.

---

## 2. Hardware

### 2.1 Instrucciones (tipo R, opcode custom-3 = 0x7B, funct3 = 1)

| Instrucción | funct7 | Operación |
|---|---|---|
| `dot8 rd, rs1, rs2` | 0x10 | `rd = Σ_{i=0..7} u8(rs1.b[i]) · s8(rs2.b[i])`: 8 MAC, resultado de 64 bits con signo |
| `requant rd, rs1, rs2` | 0x11 | `rd = clamp((s32(rs1)·M + 2^(sh−1)) >>> sh, 0, 255)`, con `M = rs2[15:0]` y `sh = rs2[21:16]` |

Las dos instrucciones no tienen estado y usan 2 registros fuente, como exige la CV-X-IF 1.0 del CVA6. `requant` hace la misma cuenta que `rq()` en C y que `requant_fixed()` de los golden en Python.

### 2.2 Bloques (`hw/cvxif/`)

```
CVA6 ──issue/register──► instr_decoder (tabla edge_cvxif_pkg) ──► edge_alu (3 etapas) ──result──► CVA6
```

| Fichero | Contenido |
|---|---|
| `edge_cvxif_pkg.sv` | Tabla de instrucciones con el formato de `cvxif_instr_pkg`, para reutilizar los decodificadores del CVA6 |
| `edge_alu.sv` | **A:** registra los operandos. **B:** 8 productos sumados por parejas y `acc·M + 2^(sh−1)`. **C:** suma final, ReLU, desplazamiento y saturación |
| `edge_cvxif_coprocessor.sv` | Misma interfaz que `cvxif_example_coprocessor`: se sustituye cambiando solo el nombre del módulo. Resultado solo si la emisión se completa (`issue_valid & issue_ready & accept`) |

### 2.3 Timing

| Versión | WNS a 50 MHz | Camino crítico |
|---|---|---|
| Coprocesador de ejemplo del CVA6 | +0.165 ns | — |
| `edge_alu` de 1 ciclo | **−4.565 ns** (850 endpoints, todos en `result_o`) | Lógica de *issue* del CVA6 → decodificador → `dot8`/`requant` → registro de resultado |
| **`edge_alu` de 3 etapas** | **se cumple** | En la etapa A, lo que llega del CVA6 solo atraviesa el decodificador antes de quedar registrado |

---

## 3. Verificación (cocotb + Verilator)

| Banco | DUT | Tests |
|---|---|---|
| `verif/cvxif/alu` | `edge_alu` | 6/6: casos límite, 20 000 vectores aleatorios por test, mezcla con ciclos vacíos, rango real de M y sh en la red, y ningún resultado sin emisión |
| `verif/cvxif/copro` | Coprocesador completo, con el decodificador del CVA6 | 4/4: 5000 instrucciones con `rd`/`rs` aleatorios, 507 instrucciones ajenas rechazadas, espera de operandos (`rs_valid`) y comprimidas rechazadas |

- Los bancos comparan los resultados en orden con un monitor, así que **no dependen de la latencia**: siguieron siendo válidos al pasar de 1 a 3 etapas.
- **Fallos inyectados**, para comprobar que se detectan: redondeo de `requant`, signo de las activaciones en `dot8` y `id` corrompido en la etapa B.
- **En la placa:** `edge_cvxif_test` compara 10 025 casos de `dot8` y 10 000 de `requant` con la referencia en C, sin fallos.

---

## 4. Depuración con la ILA

Cheshire inserta una ILA sobre las redes marcadas con `MARK_DEBUG` (`insert_ilas {soc_clk}` en `impl_sys.tcl`). El coprocesador expone **copias registradas** de su interfaz (221 bits × 4096 muestras), para no cargar el camino crítico. Las sondas son: emisión, operandos, resultado, `id` y commit.

- **Disparo por instrucción marcador:** un `dot8` con `rs1 = 0xDEADBEEFCAFEF00D` justo antes del benchmark, más `dbg_issue_valid == 1`.
- **Lo que mostró la captura**, exportada a CSV y analizada con un script:

| Medida | Valor |
|---|---|
| Latencia de emisión a resultado | **3 ciclos**, siempre |
| Instrucciones del coprocesador en vuelo a la vez | **nunca más de una** en el kernel de la capa 0 |
| Esperas de operando (`rs_valid = 01`) | El peso recién cargado aún no está disponible: espera de una carga a su uso |
| `commit_kill` | 0 |

Que nunca hubiera más de una instrucción en vuelo planteaba una duda: ¿limita la interfaz del CVA6, o el código? El microbenchmark de la sección 5 lo resolvió: **era el código**.

---

## 5. Modelo de coste del CVA6, medido en placa (`cvxif_tput.c`)

| Operación | Coste |
|---|---|
| `dot8` independientes | **1.06 ciclos/instr**: el CVA6 emite una instrucción CV-X-IF por ciclo |
| `dot8` en cadena (el resultado de una alimenta la siguiente) | **3.0 ciclos**: la latencia de la ALU, sin sobrecoste del CVA6 |
| `dot8` intercalados con `add` independientes | 1.03 ciclos/instr: la CPU sigue ejecutando mientras el coprocesador calcula |
| `ld`/`lbu` independientes | 1.1 ciclos/instr |
| `ld` y uso inmediato | **~4 ciclos por pareja**: el dato tarda ~3 ciclos en estar disponible |
| 4 `ld` adelantados y luego 4 `dot8` | ~1.05 ciclos/instr |
| `sb` / `sd` | **3 ciclos cada uno**, sea de 1 o de 8 bytes |
| Escrituras al framebuffer en DRAM | ~12 MB/s: el límite está en los bytes, no en el número de escrituras |

**Consecuencia:** el CVA6 ejecuta en orden y GCC no conoce la latencia de las instrucciones `.insn`. Si se deja a GCC, coloca cada `dot8` justo detrás de su carga y cada suma justo detrás de su `dot8`, y el núcleo espera en casi todas las instrucciones. Así, la primera versión de las capas 1×1 iba a unos 8 ciclos por `dot8`.

---

## 6. Evolución de los kernels (detector EyeNet)

| Paso | Cambio | Detector | Notas |
|---|---|---|---|
| P1 | C optimizado | 418 ms | |
| 1×1 con `dot8`/`requant` | Entrada reordenada de CHW a HWC; por píxel, `cin/8` `dot8` y `requant` | 225 ms | Las 1×1 bajan ×2.8 |
| + 3×3 con `dot8` + `mul` | Ventana 3×3 por columnas en una palabra de 64 bits, deslizante con desplazamientos (3 cargas por píxel) | 179 ms | |
| **Varias salidas a la vez** | 8 píxeles por vuelta en 1×1 y 4 en 3×3; salida empaquetada en un `sd`/`sw` | 128 ms | Se aprovecha que el CVA6 emite una instrucción por ciclo |
| Relleno con `pad_plane` (escrituras de 64 bits) | Plano con borde construido en registros | 133 ms (**peor**) | Descartado: las escrituras byte a byte no eran el cuello de botella |
| **Kernels B en 1×1** | Segmentación software a mano: cargas, `dot8` y `requant` en `asm volatile` para fijar el orden; 4 píxeles | 120 ms | 1×1 a 0.68–0.95 ciclos/MAC |
| **1×1 con B y 3×3 con A** | Lo mejor de cada tipo de capa, medido en la placa | **115 ms** | Configuración por defecto (`eyenet_use_cvxif = 7`) |

Por tipo de capa, en kciclos:

| Tipo | P1 | Final | Mejora |
|---|---|---|---|
| conv3x3 (capa 0, 1 canal de entrada) | 1899 | 730 | ×2.6 |
| dw3x3 | 4114 | 2630 | ×1.6 |
| pw1x1 | 14 867 | 2358 | ×6.3 |

### Lo que no funcionó (y por qué)

- **Relleno con escrituras de 64 bits (`pad_plane`):** montar cada palabra con 8 `lbu` y comprobar los bordes cuesta más de lo que ahorra en escrituras, salvo en la capa de 48×48.
- **Desactivar el planificador de GCC** (`no-schedule-insns`): no basta, porque GCC sigue juntando cada carga con su uso.
- **Cargas `volatile` con restricción `"r"`:** obligan a calcular cada dirección en un registro (`lui`/`slli`/`add` por carga). La solución es la restricción `"m"`, que permite usar desplazamientos directos.
- **8 píxeles por vuelta con orden fijo:** no caben en registros y GCC recurre a la pila (514 accesos frente a 243). Con 4 píxeles caben.
- **Kernels B en las capas 3×3:** más lentos que A. La ventana deslizante es una cadena de operaciones de la ALU, y ahí el planificador de GCC lo hace mejor que el orden fijado a mano.

---

## 7. Clasificador

Son 4 convoluciones 3×3 completas, con 1, 8, 16 y 32 canales de entrada.

- **l1–l3:** la entrada se reordena a HWC con el **borde de ceros ya incluido**, y los pesos de `[o][ci][tap]` a `[o][tap][ci]`. Así, cada una de las 9 posiciones de la ventana se calcula como una capa 1×1: `C/8` `dot8` con 8 canales seguidos. Kernel B, con 4 píxeles por vuelta.
- **l0:** la ventana por columnas más una multiplicación escalar, reutilizada en los 8 canales de salida.

| Capa | Ciclos/MAC v2 → v3 | Mejora |
|---|---|---|
| l0 conv 1→8, 32×64 | 12.69 → 2.02 | ×6.3 |
| l1 conv 8→16, 16×32 | 10.82 → **0.96** | ×11.2 |
| l2 conv 16→32, 8×16 | 10.86 → 1.20 | ×9.0 |
| l3 conv 32→32, 4×8 | 11.29 → 1.54 | ×7.3 |
| **Total** | 363 ms → **44 ms** | **×8.2** |

---

## 8. Demo con la cámara (`arducam_eyes_cvxif.c`, v15)

| Etapa | P1 (v14) | P3 (v15) |
|---|---|---|
| Detector | ~420 ms | **115 ms** |
| Clasificador | ~180–360 ms | **48 ms** |
| JPEG (TJpgDec) | ~118 ms | ~105 ms |
| pre (escalado exacto de PIL) | 95 ms | **72 ms**: desenrollado y pasada vertical por filas, idéntico bit a bit |
| vga | 58–68 ms | **52–59 ms**: escrituras de 64 bits, limitado a ~12 MB/s |
| **FPS** | **1.2** | **2.3–2.7** |

Ahora las redes son un tercio del frame (163 de unos 430 ms). Lo que queda es trabajo del sistema: decodificar el JPEG, el escalado y escribir 614 KB de framebuffer. Eso último es precisamente lo que resuelve un DMA, y lleva de forma natural a P2.

---

## 9. Ficheros

| Ruta | Contenido |
|---|---|
| `hw/cvxif/edge_cvxif_pkg.sv`, `edge_alu.sv`, `edge_cvxif_coprocessor.sv` | RTL del coprocesador, con las sondas de la ILA (`DebugIla`) |
| `hw/cvxif/compressed_instr_decoder.sv`, `copro_alu.sv` | Copiados del CVA6, que no los lista en su `Bender.yml` |
| `verif/cvxif/{alu,copro,model}` | Bancos cocotb y modelo de referencia `edge_ref.py` |
| `sw/tests/eyes/edge_cvxif.h` | Macros `EDGE_DOT8`, `EDGE_REQUANT` y las variantes `volatile`/`W`/`LD64`, con versión en C para el PC |
| `sw/tests/eyes/eyenet.c` | Detector: kernels A y B; `eyenet_use_cvxif`, bits 0–3 |
| `sw/tests/eyes/eyes_cls.c` | Clasificador con `EYES_CVXIF`, `eyes_use_cvxif` y `eyes_clock` |
| `sw/tests/eyes/img_resample.c` | Escalado exacto de PIL, optimizado |
| `sw/tests/edge_cvxif_test.c`, `cvxif_tput.c` | Pruebas de las instrucciones y modelo de coste del CVA6 |
| `sw/tests/eyenet_cvxif_app.c`, `eyes_cls_cvxif_app.c` | Comparativas por versión y por capa |
| `sw/tests/arducam_eyes_cvxif.c` | Demo v15 (con `-DP3_CVXIF=0` se compila la versión de P1) |

**Tags:** `p3-step1-cvxif-example`, `p3-step2-edge-cvxif`, `p3-step5-ilp`, `p3-detector-115ms`, `p3-clasificador-44ms`, `p3-demo-v15`, `p3-demo-v15b`.

---

## 10. Cómo reproducirlo

```bash
# Entorno: .vscode/settings.json añade Vivado al final del PATH y fija CHS_SW_GCC_BINROOT=/opt/riscv64/bin
source .venv/bin/activate

# Verificación RTL
make -C verif/cvxif/alu && make -C verif/cvxif/copro

# Bitstream (~1.5–2.5 h) y carga en SRAM, o en la flash QSPI s25fl256s con -f
rm -f target/xilinx/scripts/add_sources.*.tcl
make chs-xilinx-genesys2 VIVADO=vivado 2>&1 | tee build_edge.log
openFPGALoader -b genesys2 target/xilinx/out/cheshire.genesys2.bit

# Software (apps grandes desde DRAM). Ojo: make no recompila si solo cambia un .c incluido
rm -f sw/tests/eyenet_cvxif_app.dram.*
./mk_dram_sd.sh sw/tests/eyenet_cvxif_app        # o eyes_cls_cvxif_app, arducam_eyes_cvxif
sudo dd if=sw/tests/eyenet_cvxif_app.dram.gpt.bin of=/dev/sdX bs=1M conv=fsync && sync
picocom -b 115200 /dev/ttyUSB0
```

---

## 11. Lecciones

1. **Medir antes de suponer.** Tanto la ILA como el microbenchmark desmintieron hipótesis razonables: "la CV-X-IF serializa" y "las escrituras byte a byte son el cuello de botella".
2. **En un núcleo en orden, el compilador decide el rendimiento.** Con el mismo hardware, ordenar el código según las latencias medidas bajó las capas 1×1 de ~1.05 a ~0.7–0.9 ciclos/MAC.
3. **Comparar las variantes en la placa, dentro del mismo binario.** La selección por bits (`eyenet_use_cvxif`) permitió quedarse con lo mejor de cada tipo de capa sin depender de estimaciones.
4. **Bancos de prueba que no dependan de la latencia.** Sobrevivieron sin cambios a la segmentación de la ALU.
5. **Ley de Amdahl en la demo.** Con las redes ×3.6 y ×8, el frame solo mejora ×2: lo que queda es memoria (JPEG, escalado y framebuffer), que es el terreno de P2 (DMA).
