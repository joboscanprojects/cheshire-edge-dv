# P3 · Paso 2 — Coprocesador CV-X-IF propio (`edge_cvxif`): `dot8` + `requant`

**Repositorio:** `cheshire-edge-dv` · **Rama:** `p3-cvxif` · **Tag:** `p3-step2-edge-cvxif`
**Plataforma:** Cheshire (CVA6 RV64GC @ 50 MHz) en Genesys 2 (XC7K325T), Vivado 2025.1
**Verificación:** cocotb 1.9.2 + Verilator 5.046, sin UVM
**Paso anterior:** [P3 · Paso 1](p3-paso1-cvxif.md), CV-X-IF con el coprocesador de ejemplo del CVA6

## Resumen

| | Resultado |
|---|---|
| Instrucciones nuevas | `dot8` (8 MAC uint8×int8) y `requant` (recuantización INT8 con ReLU) |
| Simulación | `edge_alu` 6/6 tests, `edge_cvxif_coprocessor` 4/4 tests; fallos inyectados en el RTL, detectados |
| Placa | `dot8` 10 025 casos y `requant` 10 000 casos sin fallos |
| Benchmark pw1x1 64×64 | **8.48 → 1.61 ciclos/MAC (×5.2)**, salidas idénticas a la versión en C |
| Timing | Falla con la ALU de 1 ciclo (WNS −4.565 ns); **se cumple con la ALU de 3 etapas** |
| Depuración | ILA de Vivado sobre la interfaz CV-X-IF, con disparo por instrucción marcador |

---

## 1. Las instrucciones

Son de tipo R, con opcode **custom-3 (0x7B)** y **funct3 = 1**. Ninguna guarda estado, y cada una lee 2 registros fuente y escribe `rd`:

| Instrucción | funct7 | Operación |
|---|---|---|
| `dot8 rd, rs1, rs2` | 0x10 | `rd = Σ_{i=0..7} u8(rs1.b[i]) · s8(rs2.b[i])` (resultado con signo, 64 bits) |
| `requant rd, rs1, rs2` | 0x11 | `acc = s32(rs1[31:0])`, `M = rs2[15:0]`, `sh = rs2[21:16]`<br>`rd = clamp((acc·M + 2^(sh−1)) >>> sh, 0, 255)` (con `sh = 0` no hay redondeo) |

- `requant` hace la misma cuenta que `rq()` de `eyenet.c` y `eyes_cls.c`, y que `requant_fixed()` de `golden_eyenet.py`.
- Rango real en las redes, sacado de `*_params.h`: **M ∈ [2^14, 2^15]** y **sh ∈ [18, 27]**.
- Cualquier otra instrucción se rechaza (`accept = 0`), incluidas las del coprocesador de ejemplo y las comprimidas.

En C se emiten con `.insn`, sin modificar el compilador:

```c
#define DOT8(a, b) ({ int64_t _r; \
    asm(".insn r 0x7b, 1, 0x10, %0, %1, %2" : "=r"(_r) : "r"(a), "r"(b)); _r; })
#define REQUANT(acc, ms) ({ uint64_t _r; \
    asm(".insn r 0x7b, 1, 0x11, %0, %1, %2" : "=r"(_r) : "r"(acc), "r"(ms)); _r; })
#define RQ_OPS(m, sh) ((uint64_t)((m) & 0xFFFF) | ((uint64_t)((sh) & 0x3F) << 16))
```

Sin `volatile`, porque son funciones puras: así el compilador puede planificarlas. En el ensamblado, el bucle interno de pw1x1 queda desenrollado en 8 `dot8` seguidos.

---

## 2. Hardware (`hw/cvxif/`)

| Fichero | Contenido |
|---|---|
| `edge_cvxif_pkg.sv` | Tabla de instrucciones (máscara/patrón → opcode), con el mismo formato que `cvxif_instr_pkg` del CVA6 para reutilizar sus decodificadores |
| `edge_alu.sv` | ALU segmentada en 3 etapas: `dot8` y `requant` |
| `edge_cvxif_coprocessor.sv` | Top del coprocesador: `instr_decoder` del CVA6, `compressed_instr_decoder` y `edge_alu`, más las sondas de la ILA |

### 2.1 Coprocesador

Tiene **los mismos parámetros y puertos que `cvxif_example_coprocessor`**, así que en `cheshire_soc.sv` basta con cambiar el nombre del módulo:

```
issue/register ─► instr_decoder (tabla edge_cvxif_pkg) ─► edge_alu (3 etapas) ─► result
```

Hay dos diferencias con el ejemplo:
- La ALU solo produce resultado si la emisión se ha completado: `fire = issue_valid & issue_ready & accept`. El ejemplo generaba un resultado en cuanto el decodificador reconocía la instrucción, aunque faltaran operandos.
- `register_ready = issue_ready`, porque `X_ISSUE_REGISTER_SPLIT = 0`: los operandos llegan junto con la emisión.

Igual que el ejemplo, se asume `result_ready = 1` y no se usa la interfaz de commit. `commit_kill` se ignora, pero se observa con la ILA.

### 2.2 ALU segmentada

| Etapa | Qué hace |
|---|---|
| **A** | Registra los operandos, el opcode, `id` y `rd`. Corta el camino combinacional que viene del CVA6 |
| **B** | `dot8`: 8 productos (9×8 bits) sumados por parejas, 4 sumas parciales. `requant`: `x = acc·M + 2^(sh−1)` (multiplicador 32×17 y suma de 64 bits) |
| **C** | `dot8`: suma final (20 bits, con signo). `requant`: ReLU (`x < 0 → 0`), desplazamiento aritmético y saturación a 255 |

Tiene **latencia de 3 ciclos, acepta una instrucción por ciclo y devuelve los resultados en orden**.

### 2.3 Integración en Cheshire

```bash
sed -i 's/cvxif_example_coprocessor #(/edge_cvxif_coprocessor #(/' hw/cheshire_soc.sv
sed -i '/- hw\/cvxif\/copro_alu.sv/a\  - hw/cvxif/edge_cvxif_pkg.sv\n  - hw/cvxif/edge_alu.sv\n  - hw/cvxif/edge_cvxif_coprocessor.sv' Bender.yml
```

Así queda el `Bender.yml`, antes de `hw/cheshire_soc.sv`:

```yaml
  - hw/cvxif/compressed_instr_decoder.sv
  - hw/cvxif/copro_alu.sv
  - hw/cvxif/edge_cvxif_pkg.sv
  - hw/cvxif/edge_alu.sv
  - hw/cvxif/edge_cvxif_coprocessor.sv
  - hw/cheshire_soc.sv
```

`instr_decoder.sv` y `cvxif_instr_pkg.sv` se siguen tomando del `Bender.yml` del CVA6.

---

## 3. Verificación (`verif/cvxif/`) — cocotb + Verilator

Sin UVM. El modelo de referencia en Python (`model/edge_ref.py`) es la misma aritmética que los golden de las redes.

| Banco | DUT | Tests |
|---|---|---|
| `alu/` | `edge_alu` (envoltorio `tb_edge_alu.sv`) | `dot8_esquinas`, `dot8_aleatorio` (20 000), `mezcla_con_huecos`, `requant_rango_red` (20 000), `requant_aleatorio_y_bordes` (20 128), `sin_fire_no_hay_resultado` → **6/6** |
| `copro/` | `edge_cvxif_coprocessor` (envoltorio `tb_edge_copro.sv`, con tipos generados por los macros de `cvxif_types.svh`) | `instrucciones_validas` (5000, con `rd`/`rs` aleatorios y huecos), `rechaza_instrucciones_ajenas` (507), `espera_operandos` (`rs_valid` incompleto), `no_acepta_comprimidas` → **4/4** |

- Los bancos **no dependen de la latencia**: un monitor recoge `result_valid` y compara los resultados en orden.
- **Fallos inyectados**, para comprobar que el banco detecta errores:
  - quitar el `−1` del redondeo de `requant`: falla;
  - multiplicar las activaciones con signo en `dot8`: falla;
  - corromper el `id` en la etapa B: falla.

```bash
source .venv/bin/activate
uv pip install "cocotb>=1.9,<2"      # cocotb 2.x pide Verilator >= 5.036
make -C verif/cvxif/alu              # N_RANDOM=200000 para una pasada larga
make -C verif/cvxif/copro            # el decodificador del CVA6 lo resuelve `bender path cva6`
```

---

## 4. Timing

### 4.1 Primera síntesis (ALU de 1 ciclo): falla

```
WNS = -4.565 ns   TNS = -1304.161 ns   850 endpoints
Source:      .../i_core_cva6/ex_stage_i/fpu_gen.fpu_i/.../i_fpnew_cast_multi/...mid_pipe_dst_fmt_q_reg/C
Destination: .../gen_cvxif.i_cvxif_coprocessor/i_edge_alu/result_o_reg[5]/D
```

El camino crítico arranca en la lógica de *issue* del CVA6 y en el mismo ciclo encadena el decodificador del coprocesador, `dot8`/`requant` y el registro de resultado. **Los 850 endpoints que fallan son todos de `result_o`**:

```bash
grep -A3 "Slack (VIOLATED)" $R | grep "Destination:" | grep -vc cvxif_coprocessor   # → 0
```

Con el coprocesador de ejemplo el margen ya era pequeño: +0.165 ns.

### 4.2 Solución: ALU de 3 etapas

En la etapa A, lo que llega del CVA6 solo atraviesa el decodificador antes de quedar registrado. Con esto, **el timing se cumple**: el script de Vivado copia `cheshire.genesys2.bit` y `.ltx` a `target/xilinx/out/`.

---

## 5. Entorno: Vivado y software en el mismo terminal

**Problema.** `source settings64.sh` mete al principio del `PATH` el `riscv64-unknown-elf-gcc` de Vitis. Ese compilador no tiene `liblto_plugin` y rompe `libcheshire.a`, con errores `undefined reference to printf_/uart_init`. Además, el `riscv64-unknown-elf-gcc` de Ubuntu (`/usr/bin`) es demasiado antiguo y no acepta `zifencei`.

**Solución.** Añadir solo el directorio de Vivado **al final** del `PATH` y fijar el compilador bueno. Va en `.vscode/settings.json`:

```json
{
  "terminal.integrated.env.linux": {
    "PATH": "${env:PATH}:/tools/Xilinx/2025.1/Vivado/bin",
    "CHS_SW_GCC_BINROOT": "/opt/riscv64/bin"
  }
}
```

- Solo se aplica a los **terminales que se abren después**: hay que cerrar los que hubiera, con el icono de la papelera.
- Comprobación: `which vivado` debe dar `/tools/Xilinx/2025.1/Vivado/bin/vivado` y `echo $CHS_SW_GCC_BINROOT` debe dar `/opt/riscv64/bin`.
- Con esto `make sw/tests/<test>.gpt.bin` funciona sin pasar `CHS_SW_GCC_BINROOT`.

---

## 6. Test en placa: `sw/tests/edge_cvxif_test.c`

1. **`dot8`**: 25 combinaciones límite (`{0, 1, 127, 128, 255}` × `{0, 1, 127, −128, −1}`) más 10 000 aleatorios, comparados con `ref_dot8()` en C.
2. **`requant`**: 10 000 casos, la mitad en el rango de la red y la otra mitad en rango amplio, con `sh` entre 1 y 47, comparados con `rq()`, idéntica a la de `eyenet.c`.
3. **Benchmark pw1x1**: 1 píxel × 64 canales de entrada × 64 de salida (4096 MAC). Activaciones con los canales contiguos (HWC) y pesos `[cout][cin]`, 10 repeticiones:
   - escalar: bucle C de MACs y `rq()`;
   - coprocesador: 8 `dot8` + `add` por salida, más `requant`.
4. **`MARK_ILA()`**: un `dot8` con `rs1 = 0xDEADBEEFCAFEF00D` justo antes del bucle cronometrado con `dot8`, que sirve de disparo para la ILA.

```bash
make sw/tests/edge_cvxif_test.gpt.bin
sudo dd if=sw/tests/edge_cvxif_test.gpt.bin of=/dev/sdb bs=1M conv=fsync && sync && sudo eject /dev/sdb
openFPGALoader -b genesys2 target/xilinx/out/cheshire.genesys2.bit
picocom -b 115200 /dev/ttyUSB0      # y reset de la CPU
```

### Resultado (UART)

```
== P3 paso 2: coprocesador edge_cvxif (dot8 / requant) ==
dot8     10025 casos: OK (0 fallos)
requant  10000 casos: OK (0 fallos)
pw1x1 64x64 (x10): escalar 347642 ciclos, dot8 66241 ciclos -> x5.2
  ciclos/MAC: escalar 8.48, dot8 1.61; salidas iguales: SI
RESULTADO: OK
```

### Lectura

- **×5.2** en el núcleo de pw1x1, la capa que se lleva el 71 % del tiempo del detector en P1.
- 1.61 ciclos/MAC son **unos 13 ciclos por cada `dot8`**, contando las dos cargas `ld` y el `add`. Si el CVA6 lanzara un `dot8` por ciclo, el límite estaría bastante más abajo. La hipótesis es que **el CVA6 no lanza el siguiente `dot8` hasta que vuelve el resultado del anterior**, y entonces la latencia de 3 ciclos no se solapa. Esto es lo que mide la ILA (sección 7).

### Aviso al cargar el bitstream

`openFPGALoader` imprimió un volcado del registro de estado (`Done 0x0`, `STARTUP State 0x3`, `DCI match 0x0`) y la placa no arrancaba. Se solucionó **apagando y encendiendo la placa con el interruptor** y volviendo a cargar. Los `grep` de las constraints confirmaron que el arranque no espera a DCI (no hay `MATCH_CYCLE` ni `LCK_CYCLE`).

---

## 7. ILA de Vivado

### 7.1 Cómo la inserta Cheshire

`target/xilinx/scripts/impl_sys.tcl` llama a `insert_ilas {soc_clk}` después de la síntesis. Esa función, definida en `common.tcl`:
- busca todas las redes con `MARK_DEBUG`;
- crea `i_ila` con el reloj del SoC (50 MHz);
- agrupa las sondas por nombre;
- ejecuta `implement_debug_core`.

El `.ltx` se copia a `target/xilinx/out/cheshire.genesys2.ltx`.

Para ocupar menos BRAM se bajó la profundidad:
```bash
sed -i 's/C_DATA_DEPTH {16384}/C_DATA_DEPTH {4096}/' target/xilinx/scripts/common.tcl
```

### 7.2 Sondas (`edge_cvxif_coprocessor.sv`, parámetro `DebugIla = 1`)

Son **copias registradas** de la interfaz. La ILA ve todo con 1 ciclo de retraso, pero sus sondas no cuelgan del camino crítico CVA6 → decodificador. Llevan `mark_debug` y `dont_touch`.

| Sonda | Bits | Origen |
|---|---|---|
| `dbg_issue_valid`, `dbg_issue_ready`, `dbg_accept` | 1+1+1 | handshake de emisión |
| `dbg_instr` | 32 | `issue_req.instr` |
| `dbg_issue_id` | 8 | `issue_req.id` |
| `dbg_rs_valid` | 2 | `register.rs_valid` |
| `dbg_rs1`, `dbg_rs2` | 64+64 | operandos |
| `dbg_result_valid`, `dbg_result`, `dbg_rd`, `dbg_result_id` | 1+32+5+8 | interfaz de resultado |
| `dbg_commit_valid`, `dbg_commit_kill` | 1+1 | interfaz de commit |

En total son **221 bits × 4096 muestras**. Para quitar la ILA: `DebugIla = 1'b0`.

### 7.3 Captura paso a paso

1. Abrir Vivado con `vivado &`, ir a **Open Hardware Manager → Open Target → Auto Connect**. Antes hay que cerrar cualquier `openFPGALoader`.
2. Indicar el fichero de sondas, en la Tcl Console:
   ```tcl
   set ltx /home/joboscan/JoboscanLabs/cheshire-edge-dv/target/xilinx/out/cheshire.genesys2.ltx
   set dev [get_hw_devices xc7k325t_0]
   set_property PROBES.FILE $ltx $dev
   set_property FULL_PROBES.FILE $ltx $dev
   refresh_hw_device $dev
   ```
   Sin este paso, *Run Trigger* da el aviso "Use the Refresh Device command with a valid Probes file".
3. **Condición de disparo**: `dbg_issue_valid == 1` **AND** `dbg_rs1 == 0xDEADBEEFCAFEF00D` (el marcador).
   ```tcl
   set ila [get_hw_ilas hw_ila_1]
   set_property TRIGGER_COMPARE_VALUE eq1'b1 [get_hw_probes *dbg_issue_valid -of_objects $ila]
   set_property TRIGGER_COMPARE_VALUE eq64'hDEADBEEFCAFEF00D [get_hw_probes *dbg_rs1 -of_objects $ila]
   set_property CONTROL.TRIGGER_CONDITION AND $ila
   set_property CONTROL.TRIGGER_POSITION 16 $ila      # opcional; por defecto, mitad de la ventana
   ```
   Desde la interfaz gráfica, hay que añadir las sondas en **Trigger Setup** con el botón **+** y **rellenar la columna Value**, que queda fuera de la vista a la derecha. Si se queda vacía, vale `X` ("no importa") y la ILA dispara al instante.
4. Pulsar **▶ Run Trigger**. El estado tiene que quedar en **"Waiting for Trigger"**.
5. Pulsar el **reset de la CPU** en la placa. La ILA no se reinicia con el SoC y dispara con el marcador.

### 7.4 Primera captura

- Antes de la marca de disparo no hay actividad: es el benchmark escalar, que no usa el coprocesador.
- Justo después empiezan las ráfagas de `dot8` del benchmark: `dbg_issue_valid`/`dbg_accept`, `dbg_commit_valid` y `rd = 0x0e` repitiéndose.

### 7.5 Pendiente: medir en la captura

Exportar a CSV para contar ciclos:
```tcl
write_hw_ila_data -force -csv_file /home/joboscan/ila_dot8.csv [current_hw_ila_data]
```

Qué medir:
- **ciclos entre dos `dbg_issue_valid` consecutivos**: el ritmo al que el CVA6 lanza `dot8`;
- **ciclos de `dbg_issue_valid` a `dbg_result_valid`** con el mismo `id`: deberían ser 3;
- **si hay un `issue_valid` nuevo antes del `result_valid` anterior**: indica si el CVA6 solapa instrucciones en la CV-X-IF o las serializa;
- **si aparece algún `dbg_commit_kill`**.

---

## 8. Problemas y soluciones

| Síntoma | Causa | Solución |
|---|---|---|
| `make: verif/cvxif/alu: No such file or directory` | No se había descomprimido el `.tar.gz` | `tar xzf ...` en la raíz del repo |
| `Defaulting to user installation` al instalar cocotb | `pip` del sistema; el venv de `uv` no trae `pip` | `uv pip install "cocotb>=1.9,<2"` con el venv activado |
| `vivado: command not found` al sintetizar | Terminal sin el entorno de Vivado | `.vscode/settings.json` (sección 5) |
| `Timing constraints not met` (WNS −4.565 ns) | ALU de 1 ciclo detrás de la lógica de *issue* del CVA6 | ALU segmentada en 3 etapas |
| El `grep -m1 "Max Delay Paths"` mostraba un camino JTAG que cumplía | El primer grupo del informe es `clk_jtag` | `grep "Slack (VIOLATED)"` |
| `openFPGALoader`: `Done 0x0`, `STARTUP State 0x3`, sin UART | Estado de la placa | Apagar y encender con el interruptor y volver a cargar |
| ILA: "Use the Refresh Device command with a valid Probes file" | No se había indicado el `.ltx` | `PROBES.FILE` + `refresh_hw_device` |
| La ILA dispara al instante y captura una zona sin actividad | Trigger Setup vacío o con Value = `X` | Rellenar Value (`1` y `DEADBEEFCAFEF00D`) antes de *Run Trigger* |
| El test escribe 20 000 instrucciones antes del benchmark y la ILA solo guarda 4096 | Ventana pequeña | Instrucción marcador `MARK_ILA()` como disparo |

---

## 9. Siguientes pasos

1. **Analizar el CSV de la ILA.** Si el CVA6 serializa las instrucciones de la CV-X-IF, valorar volver a 1–2 etapas, para menos latencia aunque cueste timing, o usar menos instrucciones más anchas (por ejemplo un `dot8` con acumulación en el propio coprocesador, que exigiría tener estado).
2. **Kernel `layer_pw` con `dot8`/`requant`** en `eyenet.c`. Hay que reordenar las activaciones de CHW a HWC en cada capa pw1x1, porque `dot8` necesita 8 canales contiguos. Después, medir el detector completo frente a los 414 ms de P1.
3. Hacer lo mismo con el clasificador (181 ms en P1) y con la demo completa (1.2 FPS en P1).
4. **P2**: acelerador desacoplado por AXI/DMA, verificado con cocotb + Verilator.
