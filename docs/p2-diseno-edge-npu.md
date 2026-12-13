# P2 — Acelerador desacoplado `edge_npu`: diseño

**Objetivo:** las capas 1×1 (pw1x1) de EyeNet las calcula un periférico AXI con DMA propio y una matriz INT8 de 8×8. Las 3×3 (conv3 y dw3 del detector, y las conv del clasificador) siguen en el coprocesador `edge_cvxif` de P3. Mismo bitstream con **P2 + P3**.

**Decisiones:** matriz 8×8 con las salidas fijas en cada celda · P2 hace las 1×1 y P3 el resto · DMA AXI4 propio · verificación con cocotb y Verilator (sin UVM).

---

## 1. La operación

Una capa 1×1 de EyeNet en CHW es un GEMM con recuantización:

```
y[o][p] = requant( b[o] + Σ_c w[o][c] · x[c][p] ,  M[o], sh[o] )      o < O, c < C, p < P = H·W
```

Capas 1×1 del detector:

| Capa | C → O | P | MAC | Entrada C·P | Pesos C·O | Salida O·P |
|---|---|---|---|---|---|---|
| 2 | 16 → 32 | 576 | 295 k | 9 KB | 0.5 KB | 18 KB |
| 4 | 32 → 32 | 576 | 590 k | 18 KB | 1 KB | 18 KB |
| 6 | 32 → 64 | 144 | 295 k | 4.5 KB | 2 KB | 9 KB |
| 8, 10 | 64 → 64 | 144 | 590 k | 9 KB | 4 KB | 9 KB |
| 11 | 64 → 32 | 144 | 295 k | 9 KB | 2 KB | 4.5 KB |
| 12 | 32 → 3 | 144 | 14 k | 4.5 KB | 0.1 KB | int32: 1.7 KB |

Todas caben enteras en buffers locales de 32 KB, así que cada capa es **un único trabajo**: cargar, calcular y escribir.

## 2. Por qué funciona sin reordenar nada

- **Activaciones en CHW:** `x[c][p0..p0+7]` son 8 bytes consecutivos, **una palabra de 64 bits**.
- **Pesos guardados como `[c][o]`** (el driver los traspone una vez al arrancar): `w[c][o0..o0+7]` es **otra palabra**.
- **Matriz 8×8 con las salidas fijas en cada celda**, celda `(i, j)` = salida `o0+i`, píxel `p0+j`:
  en cada ciclo entra una palabra de cada tipo y se hacen **64 MAC**, `acc[i][j] += s8(w[i]) · u8(x[j])` (un producto exterior).
- **Salidas en CHW:** `y[o0+i][p0..p0+7]` son 8 bytes consecutivos: una palabra por fila.

Para un bloque de 8×8 salidas hacen falta C ciclos. Por ejemplo, la capa 8 tiene 8 bloques de salidas × 18 de píxeles × (64 + ~2) ciclos ≈ **9.5 k ciclos**, frente a los **521 k** de P3.

## 3. Arquitectura

```
            reg_bus (CPU)                                   AXI4 64 bits (al LLC / DRAM)
                 │                                                  ▲
           ┌─────▼──────┐   ┌───────────────────────────────────────┴──────┐
           │  npu_regs  │──►│ npu_ctrl: carga X, W, P → calcula → escribe Y │
           └────────────┘   └──┬──────────┬───────────┬────────────┬───────┘
                               │          │           │            │
                          ┌────▼───┐ ┌────▼───┐  ┌────▼────┐  ┌────▼───┐
                 npu_dma ─►  XBUF  │ │  WBUF  │  │  PBUF   │  │  YBUF  ├─► npu_dma
                          │ 32 KB  │ │  4 KB  │  │ O×64 b  │  │ 32 KB  │
                          └───┬────┘ └───┬────┘  └────┬────┘  └───▲────┘
                              │ x (64 b) │ w (64 b)   │ b, M, sh   │ 8 bytes / fila
                          ┌───▼──────────▼───┐   ┌────▼────────────┴──┐
                          │ npu_array 8×8    │──►│ npu_requant ×8     │
                          │ acc + banco copia│   │ (acc+b)·M, >>, clamp│
                          └──────────────────┘   └────────────────────┘
```

| Bloque | Función |
|---|---|
| `npu_regs` | Registros de 32 bits en `reg_ext_slv`: parámetros de la capa, arranque, estado, ciclos |
| `npu_dma` | Maestro AXI4 de 64 bits, ráfagas INCR (≤ 256 beats, sin cruzar 4 KB), **2D** (filas × longitud con paso): lee X, W y P, y escribe Y |
| `npu_ctrl` | Secuencia de la capa: DMA de entrada → bucle de bloques (bloques de salidas × bloques de píxeles × C) → DMA de salida → `done` |
| `npu_array` | 64 MAC (s8 × u8 → int32). **Dos bancos de acumuladores**: al terminar un bloque se copia al banco de lectura y se empieza el siguiente mientras se recuantiza el anterior |
| `npu_requant` | 8 carriles: `clamp(((acc+b)·M + 2^(sh−1)) >>> sh, 0, 255)`, misma cuenta que `rq()` y `edge_alu`. Modo int32 para la última capa |
| Buffers | BRAM de doble puerto: XBUF 4096×64 b, WBUF 512×64 b, PBUF 64×64 b ({sh, M, b}), YBUF 4096×64 b. Unos 18 BRAM36 |

## 4. Registros (32 bits, `reg_ext_slv`)

| Desplazamiento | Nombre | Contenido |
|---|---|---|
| 0x00 | `CTRL` | bit 0 `start` (se borra solo), bit 1 `irq_en` |
| 0x04 | `STATUS` | bit 0 `busy`, bit 1 `done` (se borra al leer), bit 2 `err` (respuesta AXI distinta de OKAY) |
| 0x08 | `X_ADDR` | Activaciones de entrada `uint8 [C][P]` (alineadas a 8) |
| 0x0C | `W_ADDR` | Pesos traspuestos `int8 [C][O8]`, con O8 = O redondeado a 8 |
| 0x10 | `P_ADDR` | Parámetros por canal de salida, 64 bits: `{sh[5:0], M[15:0], b[31:0]}` × O8 |
| 0x14 | `Y_ADDR` | Salida `uint8 [O][P]` o `int32 [O][P]` |
| 0x18 | `DIMS0` | `C[7:0]`, `O[15:8]` (1..64) |
| 0x1C | `DIMS1` | `P[15:0]` (múltiplo de 8, ≤ 32 KB / C) |
| 0x20 | `MODE` | bit 0: salida int32 sin recuantizar (capa 12) |
| 0x24 | `CYCLES` | Ciclos del último trabajo (DMA de entrada, cálculo y DMA de salida) |
| 0x28 | `VERSION` | Constante, para que el driver compruebe que el hardware está |

Más adelante: una lista de descriptores en memoria, para encadenar las 7 capas 1×1 sin pasar por la CPU.

## 5. Ciclos estimados (detector)

| Capa | DMA de entrada (8 B/ciclo + latencia) | Cálculo | DMA de salida | Total | P3 (medido) |
|---|---|---|---|---|---|
| 2 | ~1.3 k | 4 × 72 × 18 ≈ 5.2 k | ~2.4 k | ~9 k | 277 k |
| 4 | ~2.5 k | 4 × 72 × 40 ≈ 11.5 k | ~2.4 k | ~16 k | 520 k |
| 8 | ~1.8 k | 8 × 18 × 66 ≈ 9.5 k | ~1.2 k | ~13 k | 521 k |
| **Todas las 1×1** | | | | **~70 k** | **2358 k** |

Con esto, **el detector pasaría de ~115 ms a ~70 ms**: quedan conv3 (730 k) y dw3 (2630 k) en P3. La matriz aceleraría las 1×1 unas 30 veces; a partir de ahí el límite sería el ancho de banda y la parte en P3.

## 6. Verificación (cocotb + Verilator)

| Nivel | DUT | Referencia |
|---|---|---|
| 1 | `npu_array` | NumPy: producto exterior acumulado, con bloques seguidos y la copia al banco de lectura |
| 1 | `npu_requant` | `edge_ref.requant` (la misma que en P3) |
| 2 | `npu_dma` | `cocotbext-axi` AxiRam: ráfagas, cruces de 4 KB, 2D y respuestas de error |
| 3 | `edge_npu` completo | AxiRam + driver de registros: **las 7 capas 1×1 reales de EyeNet** con sus parámetros, comparadas capa a capa con `golden_eyenet.py`, más capas aleatorias (C, O, P, M, sh) |
| Placa | Cheshire + P2 + P3 | `eyenet_selftest` bit a bit y tabla de ciclos por capa, P3 frente a P2+P3 |

## 7. Pasos

1. **Matriz y recuantización** (`npu_array`, `npu_requant`) con sus bancos. ← *ahora*
2. **DMA 2D** (`npu_dma`) con cocotbext-axi.
3. **Control, registros y buffers** (`npu_ctrl`, `npu_regs`, `edge_npu`), y banco completo con capas reales.
4. **Integración en Cheshire** (`axi_ext_mst` y `reg_ext_slv`) y síntesis.
5. **Driver C** (`edge_npu.h`, trasponer pesos al arrancar) y `eyenet.c` con el bit "1×1 en P2".
6. **Medidas** en la placa (detector y demo) y documentación. Comparativa final P1 / P3 / P2+P3.
