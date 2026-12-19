# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
# cocotb + Verilator: test unitario de edge_alu
#   make            (N_RANDOM=20000 por defecto)
#   make N_RANDOM=200000
REPO ?= $(abspath ../../..)

SIM             ?= verilator
TOPLEVEL_LANG    = verilog
VERILOG_SOURCES  = $(REPO)/hw/cvxif/edge_cvxif_pkg.sv \
                   $(REPO)/hw/cvxif/edge_alu.sv \
                   $(CURDIR)/tb_edge_alu.sv
TOPLEVEL         = tb_edge_alu
MODULE           = test_edge_alu
EXTRA_ARGS      += -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL

include $(shell cocotb-config --makefiles)/Makefile.sim
