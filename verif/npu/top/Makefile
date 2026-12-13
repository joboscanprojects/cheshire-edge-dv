REPO ?= $(abspath ../../..)
SIM             ?= verilator
TOPLEVEL_LANG    = verilog
VERILOG_SOURCES  = $(REPO)/hw/npu/npu_array.sv $(REPO)/hw/npu/npu_requant.sv \
                   $(REPO)/hw/npu/npu_dma.sv $(REPO)/hw/npu/edge_npu.sv
TOPLEVEL         = edge_npu
MODULE           = test_edge_npu
EXTRA_ARGS      += -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL
include $(shell cocotb-config --makefiles)/Makefile.sim
