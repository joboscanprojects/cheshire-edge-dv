# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
REPO ?= $(abspath ../../..)
SIM             ?= verilator
TOPLEVEL_LANG    = verilog
VERILOG_SOURCES  = $(REPO)/hw/npu/npu_array.sv $(REPO)/hw/npu/npu_requant.sv \
                   $(REPO)/hw/npu/npu_dma.sv $(REPO)/hw/npu/edge_npu.sv
TOPLEVEL         = edge_npu
MODULE           = test_edge_npu
EXTRA_ARGS      += -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL
# Real EyeNet 1x1 layers: generated from the C reference
VEC := $(CURDIR)/vectors/eyenet_pw.bin
CUSTOM_SIM_DEPS += $(VEC)

include $(shell cocotb-config --makefiles)/Makefile.sim

EYES := $(REPO)/sw/tests/eyes
$(VEC): gen_vectors.c $(EYES)/eyenet.c $(EYES)/eyenet_golden.h $(EYES)/eyenet_params.h
	mkdir -p $(dir $@)
	gcc -O2 -I$(EYES) gen_vectors.c -o $(dir $@)gen_vectors
	$(dir $@)gen_vectors $@
