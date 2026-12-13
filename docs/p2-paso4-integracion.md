# P2 · Paso 4: edge_npu dentro de Cheshire

## Qué cambia

| Fichero | Cambio |
|---|---|
| `hw/npu/edge_npu_cheshire.sv` | Envoltorio nuevo: puertos planos de `edge_npu` ↔ tipos de Cheshire (`axi_mst_req_t/rsp_t`, `reg_req_t/rsp_t`). Los campos AXI sin usar (region, atop, user) van a 0. |
| `target/xilinx/src/cheshire_top_xilinx.sv` | `AxiExtNumMst = 1`; segundo subordinado `reg_ext` en **0x4400_0000–0x4400_1000**; instancia `i_edge_npu`; conecta `axi_ext_mst_*` y `reg_ext_slv_*`. |
| `Bender.yml` | Añade los 5 ficheros de `hw/npu/` antes de `hw/cheshire_soc.sv`. |
| `sw/tests/eyes/edge_npu.h` | Driver: registros, `npu_pack_layer` (traspone W y empaqueta PR una vez), `npu_start` / `npu_wait` / `npu_run`. |
| `sw/tests/npu_hello.c` | Prueba en placa: VERSION, 29 capas 1x1 (uint8 e int32) contra la referencia en C, más la prueba de coherencia de Y. |

Los cambios en el top los aplica `util/p2_integrar_cheshire.py`, que comprueba que cada fragmento aparece exactamente una vez y deja copias en `*.orig`.

## Mapa de direcciones

- `0x4300_0000`: registros de la FPGA (`USE_CFG_REGS`), índice reg_ext 0 (sin cambios).
- `0x4400_0000`: edge_npu, índice reg_ext 1. Si se compila sin `USE_CFG_REGS`, pasa a ser el índice 0 en la misma dirección.

`0x4400_0000` es libre en el mapa de Cheshire: los registros internos ocupan 0x0200_0000–0x0300_xxxx y 0x4000_0000–0x4300_1000, y la DRAM empieza en 0x8000_0000.

## Camino de datos

El DMA entra al crossbar AXI como gestor externo. Desde ahí las direcciones de DRAM van al LLC, el mismo camino que usa la CPU, así que el LLC es el punto de coherencia entre ambos:

- **CPU → NPU:** la D$ de CVA6 es write-through. `fence` antes de lanzar vacía el buffer de escritura.
- **NPU → CPU:** la CPU puede tener líneas antiguas de Y en su D$. `fence` después de terminar invalida la D$ (en la D$ WT de CVA6, `fence` hace un flush completo). `npu_wait()` ya lo hace.

`npu_hello` rellena Y con 0xA5 y la lee con la CPU antes de lanzar. Si faltara el fence, la comparación fallaría.

Los registros de dirección son de 32 bits, así que los buffers tienen que estar por debajo de 4 GB (toda la DRAM de la Genesys2 lo está).

## Pasos

```bash
python3 util/p2_integrar_cheshire.py
git diff --stat
make -C target/xilinx            # o tu orden de síntesis habitual
make sw/tests/npu_hello.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
```

Después de sintetizar, revisa:

- **WNS ≥ 0.**
- **Utilización:** 4 BRAM36 para xbuf/ybuf, más wbuf y pbuf. Unos 64 DSP para la matriz, aunque Vivado puede hacer algunos productos 8×8 en LUT.
- **Rutas críticas que tocan `i_edge_npu`.**
