# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
REPO ?= $(abspath ../../..)
SIM             ?= verilator
TOPLEVEL_LANG    = verilog
VERILOG_SOURCES  = $(REPO)/hw/npu/npu_dma.sv $(CURDIR)/tb_npu_dma.sv
TOPLEVEL         = tb_npu_dma
MODULE           = test_npu_dma
EXTRA_ARGS      += -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL
include $(shell cocotb-config --makefiles)/Makefile.sim
