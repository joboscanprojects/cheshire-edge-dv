#!/usr/bin/env python3
"""P2: integra edge_npu en target/xilinx/src/cheshire_top_xilinx.sv y en Bender.yml.

- AxiExtNumMst = 1: el DMA de edge_npu como gestor AXI externo (entra al crossbar, llega al LLC/DRAM).
- Registros de edge_npu en 0x4400_0000 (4 KB) como subordinado reg_ext: indice 1 si existe el de
  configuracion de la FPGA (USE_CFG_REGS), indice 0 si no.
- Instancia edge_npu_cheshire con los tipos de Cheshire.
Comprueba que cada fragmento aparece exactamente una vez y deja copia en *.orig. Ejecutar desde la
raiz del repo: python3 util/p2_integrar_cheshire.py
"""
import pathlib
import shutil
import sys

TOP = pathlib.Path("target/xilinx/src/cheshire_top_xilinx.sv")
BENDER = pathlib.Path("Bender.yml")


def replace_once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        sys.exit(f"ERROR: '{what}' aparece {n} veces (se esperaba 1); no se ha modificado nada")
    return text.replace(old, new)


t = TOP.read_text()
if "edge_npu_cheshire" in t:
    sys.exit("Ya integrado (edge_npu_cheshire esta en el top); nada que hacer")

cfg_add = """    // P2: acelerador edge_npu (gestor AXI externo + registros en 0x4400_0000)
    ret.AxiExtNumMst = 1;
  `ifdef USE_CFG_REGS
    ret.RegExtNumSlv   = 2;
    ret.RegExtNumRules = 2;
    ret.RegExtRegionIdx   [1] = 1;
    ret.RegExtRegionStart [1] = 32'h4400_0000;
    ret.RegExtRegionEnd   [1] = 32'h4400_1000;
  `else
    ret.RegExtNumSlv   = 1;
    ret.RegExtNumRules = 1;
    ret.RegExtRegionIdx   [0] = 0;
    ret.RegExtRegionStart [0] = 32'h4400_0000;
    ret.RegExtRegionEnd   [0] = 32'h4400_1000;
  `endif
    return ret;
  endfunction"""
t = replace_once(t, "    return ret;\n  endfunction", cfg_add, "return ret; endfunction (gen_cheshire_xilinx_cfg)")

inst = """  ////////////////////////////
  // P2: acelerador edge_npu //
  ////////////////////////////

  axi_mst_req_t npu_axi_req;
  axi_mst_rsp_t npu_axi_rsp;
  reg_req_t     npu_reg_req;
  reg_rsp_t     npu_reg_rsp;

  edge_npu_cheshire #(
    .AxiAddrWidth ( FPGACfg.AddrWidth     ),
    .AxiIdWidth   ( FPGACfg.AxiMstIdWidth ),
    .axi_req_t    ( axi_mst_req_t ),
    .axi_rsp_t    ( axi_mst_rsp_t ),
    .reg_req_t    ( reg_req_t     ),
    .reg_rsp_t    ( reg_rsp_t     )
  ) i_edge_npu (
    .clk_i     ( soc_clk     ),
    .rst_ni    ( rst_n       ),
    .reg_req_i ( npu_reg_req ),
    .reg_rsp_o ( npu_reg_rsp ),
    .axi_req_o ( npu_axi_req ),
    .axi_rsp_i ( npu_axi_rsp ),
    .irq_o     (             )
  );

  cheshire_soc #("""
t = replace_once(t, "  cheshire_soc #(", inst, "cheshire_soc #(")
t = replace_once(t, "    .axi_ext_mst_req_i  ( '0 ),", "    .axi_ext_mst_req_i  ( npu_axi_req ),", ".axi_ext_mst_req_i ('0)")
t = replace_once(t, "    .axi_ext_mst_rsp_o  ( ),", "    .axi_ext_mst_rsp_o  ( npu_axi_rsp ),", ".axi_ext_mst_rsp_o ()")
old_reg = """`ifdef USE_CFG_REGS
    .reg_ext_slv_req_o  ( cfg_reg_req ),
    .reg_ext_slv_rsp_i  ( cfg_reg_rsp ),
`else
    .reg_ext_slv_req_o  ( ),
    .reg_ext_slv_rsp_i  ( '0 ),
`endif"""
new_reg = """`ifdef USE_CFG_REGS
    .reg_ext_slv_req_o  ( {npu_reg_req, cfg_reg_req} ),
    .reg_ext_slv_rsp_i  ( {npu_reg_rsp, cfg_reg_rsp} ),
`else
    .reg_ext_slv_req_o  ( npu_reg_req ),
    .reg_ext_slv_rsp_i  ( npu_reg_rsp ),
`endif"""
t = replace_once(t, old_reg, new_reg, "bloque reg_ext_slv (USE_CFG_REGS)")

b = BENDER.read_text()
anchor = "  - hw/cheshire_soc.sv"
if "hw/npu/edge_npu.sv" not in b:
    npu = ("  - hw/npu/npu_array.sv\n  - hw/npu/npu_requant.sv\n  - hw/npu/npu_dma.sv\n"
           "  - hw/npu/edge_npu.sv\n  - hw/npu/edge_npu_cheshire.sv\n")
    b = replace_once(b, anchor, npu + anchor, "  - hw/cheshire_soc.sv (Bender.yml)")

shutil.copy(TOP, str(TOP) + ".orig")
shutil.copy(BENDER, str(BENDER) + ".orig")
TOP.write_text(t)
BENDER.write_text(b)
print("OK: cheshire_top_xilinx.sv y Bender.yml modificados (copias en *.orig)")
