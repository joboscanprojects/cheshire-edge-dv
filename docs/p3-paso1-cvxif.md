# P3 · Paso 1 — CV-X-IF con el coprocesador de ejemplo del CVA6

**Repositorio:** `cheshire-edge-dv` · **Rama:** `p3-cvxif` · **Tag:** `p3-step1-cvxif-example`
**Plataforma:** Cheshire (CVA6 RV64GC @ 50 MHz) en Genesys 2 (XC7K325T), Vivado 2025.1
**CVA6:** commit `20c9d7cbe0dd6995` (CV-X-IF 1.0)

## Objetivo

Antes de diseñar nuestro coprocesador (`dot8`, `requant`), comprobar en placa que funciona todo el camino **CVA6 → interfaz CV-X-IF → coprocesador → resultado en el banco de registros**. Para ello usamos el coprocesador de ejemplo que trae el CVA6 (`core/cvxif_example/`).

En Cheshire la CV-X-IF viene desactivada:
- `CvxifEn = 0`;
- los puertos del CVA6 están sin conectar: `.cvxif_req_o( )` y `.cvxif_resp_i('0)`.

---

## 1. Modificaciones en el hardware

### 1.1 `hw/cheshire_pkg.sv` — habilitar CV-X-IF

En `gen_cva6_cfg`:

```systemverilog
ret.CvxifEn = 1;   // antes: 0
```

### 1.2 `hw/cheshire_soc.sv` — tipos, conexión e instancia

**a) Include de los macros de tipos** (después de `` `include "cheshire/typedef.svh" ``):

```systemverilog
`include "cvxif_types.svh"
```

**b) Configuración "construida" y tipos CV-X-IF** (después de `localparam Cva6Cfg`).

Los tipos de la interfaz dependen de la configuración final del núcleo: `XLEN`, `NrRgprPorts`, etc. Por eso se pasan por `build_config` y se generan con los macros de `cvxif_types.svh`:

```systemverilog
localparam config_pkg::cva6_cfg_t Cva6BuildCfg = build_config_pkg::build_config(Cva6Cfg);

typedef `READREGFLAGS_T(Cva6BuildCfg) cvxif_readregflags_t;
// ... resto de tipos: x_compressed_req_t, x_issue_req_t, x_register_t, x_commit_t, respuestas ...
typedef `CVXIF_REQ_T (Cva6BuildCfg, x_compressed_req_t, x_issue_req_t, x_register_t, x_commit_t) cvxif_req_t;
typedef `CVXIF_RESP_T(/* ... */) cvxif_resp_t;
```

> Con esta configuración, `X_NUM_RS = NrRgprPorts / NrIssuePorts = 2`, es decir, el coprocesador lee **2 registros fuente**. Para tener 3 habría que parchear `build_config_pkg.sv:99`.

**c) Instancia del CVA6**: `.CVA6Cfg(Cva6BuildCfg)`, los parámetros de tipo CV-X-IF y los puertos conectados:

```systemverilog
.cvxif_req_o  ( cvxif_req  ),
.cvxif_resp_i ( cvxif_resp ),
```

**d) Coprocesador condicionado a `CvxifEn`**:

```systemverilog
if (Cva6Cfg.CvxifEn) begin : gen_cvxif
  cvxif_example_coprocessor #( /* cfg + tipos */ ) i_cvxif_coprocessor (
    .clk_i, .rst_ni,
    .cvxif_req_i  ( cvxif_req  ),
    .cvxif_resp_o ( cvxif_resp )
  );
end else begin : gen_no_cvxif
  assign cvxif_resp = '0;
end
```

El cambio completo está en `p3-cvxif-paso1.patch` (`git apply --check` limpio). Antes de sintetizar se comprobó la elaboración con `slang`: 0 errores.

### 1.3 Ficheros que faltan en el `Bender.yml` del CVA6

El `Bender.yml` del CVA6 lista `cvxif_instr_pkg.sv`, `cvxif_example_coprocessor.sv` e `instr_decoder.sv`, pero **no** `compressed_instr_decoder.sv` ni `copro_alu.sv`. Vivado falla con:

```
[Synth 8-439] module 'compressed_instr_decoder' not found
```

En `cheshire_soc.sv:635` aparece además un error "conditional expression could not be resolved", que es una consecuencia de este mismo fallo.

Para arreglarlo, se copian los dos ficheros al repo y se añaden al `Bender.yml` raíz, justo antes de `hw/cheshire_soc.sv`:

```bash
C=.bender/git/checkouts/cva6-20c9d7cbe0dd6995
mkdir -p hw/cvxif
cp $C/core/cvxif_example/compressed_instr_decoder.sv hw/cvxif/
cp $C/core/cvxif_example/copro_alu.sv               hw/cvxif/
```

```yaml
  - hw/cheshire_pkg.sv
  - hw/cvxif/compressed_instr_decoder.sv
  - hw/cvxif/copro_alu.sv
  - hw/cheshire_soc.sv
```

---

## 2. Test de software: `sw/tests/cvxif_hello.c`

Las instrucciones del ejemplo usan el opcode **custom-3 (0x7B)** y se emiten con `.insn`, sin tocar el ensamblador:

| Instrucción     | funct3 | funct7 | Operación                    |
|-----------------|:------:|:------:|------------------------------|
| `cus_add`       | 1      | 0      | rd = rs1 + rs2               |
| `cus_double_rs1`| 1      | 1      | rd = rs1 + rs1               |
| `cus_double_rs2`| 1      | 2      | rd = rs2 + rs2               |
| `cus_add_multi` | 1      | 3      | rd = rs1 + rs2 (multiciclo)  |
| `cus_nop`       | 0      | 0      | sin efecto                   |

```c
#define CUS_R(f7, a, b) ({ uint64_t _r; \
    asm volatile(".insn r 0x7b, 1, " #f7 ", %0, %1, %2" : "=r"(_r) : "r"(a), "r"(b)); _r; })
```

El test hace lo siguiente:
1. Prueba un caso a mano, `cus_add(40, 2) == 42`, y comprueba que `cus_nop` no genera excepción de instrucción ilegal.
2. Lanza 1000 casos aleatorios de 64 bits (LCG) por instrucción y los compara con el cálculo en C.
3. Mide la latencia con 1000 sumas dependientes en el núcleo y en el coprocesador (`rdcycle`).
4. Imprime `RESULTADO: OK / FALLO`.

> Las codificaciones `.insn` se comprobaron ensamblando con un toolchain riscv64 independiente.

---

## 3. Cómo reproducirlo

> ⚠️ **Usa dos terminales distintos.** El `settings64.sh` de Vivado mete en el `PATH` el `riscv64-unknown-elf-gcc` de Vitis. Ese compilador no tiene `liblto_plugin` y genera una `libcheshire.a` sin índice de símbolos. El resultado son errores `undefined reference to printf_ / uart_init`.

**Terminal A — bitstream:**

```bash
cd ~/JoboscanLabs/cheshire-edge-dv
source .venv/bin/activate
set +u; source /tools/Xilinx/2025.1/Vivado/settings64.sh
make chs-xilinx-genesys2 VIVADO=vivado 2>&1 | tee build_cvxif.log
grep -n "WNS\|Timing constraints are" build_cvxif.log | tail -5
```

**Terminal B — software** (sin `settings64.sh`):

```bash
cd ~/JoboscanLabs/cheshire-edge-dv
source .venv/bin/activate
rm -f sw/lib/libcheshire.a          # si se compiló antes con otro gcc
make sw/tests/cvxif_hello.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
```

**Placa:**

```bash
openFPGALoader -b genesys2 target/xilinx/out/cheshire.genesys2.bit   # SRAM (volátil)
lsblk                                                                # identificar la SD
sudo dd if=sw/tests/cvxif_hello.gpt.bin of=/dev/sdX bs=1M conv=fsync
sync && sudo eject /dev/sdX
picocom -b 115200 /dev/ttyUSB0                                       # y reset
```

> `openFPGALoader -b genesys2 <bit>` carga el bitstream en la **SRAM** de configuración y se pierde al apagar. Para grabarlo en la flash QSPI se añade `-f`, con el jumper de modo en QSPI. Eso sobrescribe el bitstream que hubiera en la flash.

---

## 4. Resultados

**Salida UART (Genesys 2):**

```
== P3 paso 1: CV-X-IF con el coprocesador de ejemplo ==
cus_add(40, 2) = 42 OK
cus_nop: OK (no ha dado excepcion)
cus_add          1000 casos: OK (0 fallos)
cus_double_rs1   1000 casos: OK (0 fallos)
cus_double_rs2   1000 casos: OK (0 fallos)
cus_add_multi    1000 casos: OK (0 fallos)
1000 sumas dependientes: nucleo 4042 ciclos, coprocesador 4064 ciclos (4.0 ciclos/instr)
comprobacion cadena: OK
RESULTADO: OK
```

**Implementación:**

| Métrica                     | Valor            |
|-----------------------------|------------------|
| WNS post-route              | **+0.165 ns**    |
| TNS                         | 0.000 ns         |
| Frecuencia                  | 50 MHz           |

**Conclusiones:**
- El camino CV-X-IF funciona en silicio (FPGA) sin cambios en el pipeline del CVA6.
- Una instrucción del coprocesador **cuesta prácticamente lo mismo que una del núcleo**: 4064 frente a 4042 ciclos en una cadena dependiente, con el bucle incluido. El *offload* a CV-X-IF no penaliza la latencia, así que una instrucción tipo `dot8` (8 MAC por instrucción) puede rendir mucho más que el bucle escalar actual.
- Añadir el coprocesador de ejemplo no compromete el timing a 50 MHz.

---

## 5. Problemas encontrados y soluciones

| Síntoma | Causa | Solución |
|---|---|---|
| `module 'compressed_instr_decoder' not found` (+ error en `cheshire_soc.sv:635`) | Faltan `compressed_instr_decoder.sv` y `copro_alu.sv` en el `Bender.yml` del CVA6 | Copiarlos a `hw/cvxif/` y añadirlos al `Bender.yml` raíz |
| `No module named flatdict` en `gen_idma.py` | `VIRTUAL_ENV` apuntaba al venv de la carpeta antigua (`cheshire-ov5642`) | `deactivate; rm -rf .venv; uv sync; source .venv/bin/activate` |
| Vivado `ERROR 12-172` con la ruta antigua | `add_sources.genesys2.tcl` generado con la ruta antigua fija | `rm -f target/xilinx/scripts/add_sources.*.tcl` |
| `vivado: command not found` | Terminal nuevo sin el entorno de Vivado | `set +u; source .../settings64.sh` |
| `undefined reference to printf_ / uart_init / clint_get_core_freq` | Software compilado con el gcc de Vitis (sin plugin LTO para `ar`) | Terminal sin Vivado y `CHS_SW_GCC_BINROOT=/opt/riscv64/bin`; borrar `libcheshire.a` |
| `-march=rv64gc_zifencei: Invalid or unknown z ISA extension` | Se usó el `riscv64-unknown-elf-gcc` de Ubuntu (`/usr/bin`), demasiado antiguo | Igual: `CHS_SW_GCC_BINROOT=/opt/riscv64/bin` |

---

## 6. Siguiente paso (P3 · paso 2)

Sustituir el coprocesador de ejemplo por el nuestro, en `hw/cvxif/`, sin estado y con 2 registros fuente:

- **`dot8 rd, rs1, rs2`** (funct7 = 0x10): suma de 8 productos uint8 × int8. El acumulado lo hace la CPU con `add`.
- **`requant rd, rs1, rs2`** (funct7 = 0x11): `clamp((acc*M + 2^(sh-1)) >> sh, 0, 255)`, bit-exacto con `golden_eyes.py`.
- **Verificación**: cocotb + Verilator, con el modelo de referencia en Python (sin UVM).
- **Medida**: kernel `pw1x1` del detector (71 % del tiempo) frente a la línea base P1 (414 ms).
