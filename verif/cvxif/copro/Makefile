# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
# cocotb + Verilator: edge_cvxif_coprocessor completo (decodificador + ALU) por CV-X-IF
#   make             usa el CVA6 que resuelve Bender en el repo
#   make CVA6=<ruta> si quieres otro checkout
REPO  ?= $(abspath ../../..)
CVA6  ?= $(shell cd $(REPO) && bender path cva6)

SIM             ?= verilator
TOPLEVEL_LANG    = verilog
VERILOG_SOURCES  = $(REPO)/hw/cvxif/edge_cvxif_pkg.sv \
                   $(CVA6)/core/cvxif_example/instr_decoder.sv \
                   $(REPO)/hw/cvxif/compressed_instr_decoder.sv \
                   $(REPO)/hw/cvxif/edge_alu.sv \
                   $(REPO)/hw/cvxif/edge_cvxif_coprocessor.sv \
                   $(CURDIR)/tb_edge_copro.sv
TOPLEVEL         = tb_edge_copro
MODULE           = test_edge_copro
EXTRA_ARGS      += +incdir+$(CVA6)/core/include --assert \
                   -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -Wno-WIDTHCONCAT -Wno-SELRANGE

include $(shell cocotb-config --makefiles)/Makefile.sim
