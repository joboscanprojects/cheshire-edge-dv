# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
# Same UVM testbench on Verilator and xsim.
#   make verilator TB=uart
#   make xsim      TB=uart          (Vivado settings64.sh loaded)
#   make both      TB=hello FAIL=1  (injected error: must report FAIL)
# tb/<TB>/bender.args (optional) lists the Bender packages of the DUT.
.RECIPEPREFIX = >

ROOT      := $(abspath ../..)
UVM_HOME  ?= $(HOME)/Desktop/UVM-UPV/uvm-core-2020.3.1
VERILATOR ?= $(shell command -v $(HOME)/.local-verilator-5.048/bin/verilator 2>/dev/null || command -v verilator)
VIVADO    ?= /tools/Xilinx/2025.1/Vivado
XENV      := . $(VIVADO)/settings64.sh >/dev/null 2>&1 &&
TB        ?= hello
TEST      ?= $(TB)_test
SEED      ?= 1
FAIL      ?= 0

TB_DIR  := $(ROOT)/tb/$(TB)
BUILD   := $(abspath build/$(TB))
TB_SRCS := $(wildcard $(TB_DIR)/*_pkg.sv) $(TB_DIR)/tb_top.sv

BENDER_ARGS := $(strip $(shell cat $(TB_DIR)/bender.args 2>/dev/null))
DUT_F       := $(if $(BENDER_ARGS),$(BUILD)/dut.f)
XDUT_F      := $(if $(BENDER_ARGS),$(BUILD)/dut_xsim.f)

VFLAGS := --binary -j 0 --timing --timescale 1ns/1ps --top-module tb_top \
  +define+UVM_NO_DPI +define+UVM_NO_WAIT_FOR_NBA +define+UVM_POUND_ZERO_COUNT=2 \
  -Wno-fatal -Wno-WIDTHTRUNC -Wno-WIDTHEXPAND -Wno-TIMESCALEMOD -Wno-COVERIGN \
  -Wno-CONSTRAINTIGN -Wno-CASTCONST -Wno-IGNOREDRETURN \
  +incdir+$(UVM_HOME)/src $(UVM_HOME)/src/uvm_pkg.sv \
  $(if $(DUT_F),-f $(DUT_F)) +incdir+$(TB_DIR) $(TB_SRCS) \
  --Mdir $(BUILD)/verilator -o Vsim

V_ARGS := +UVM_NO_RELNOTES +UVM_TESTNAME=$(TEST) +verilator+seed+$(SEED) $(if $(filter 1,$(FAIL)),+FAIL)
X_ARGS := -testplusarg UVM_NO_RELNOTES -testplusarg UVM_TESTNAME=$(TEST) -sv_seed $(SEED) $(if $(filter 1,$(FAIL)),-testplusarg FAIL)

# PASS = report summary printed and no UVM_ERROR/UVM_FATAL
check = if grep -qE "UVM_(ERROR|FATAL) *: *[1-9]" $(1) || ! grep -q "UVM Report Summary" $(1); \
        then echo "FAIL  $(1)"; exit 1; else echo "PASS  $(1)"; fi

.PHONY: verilator xsim both clean

$(BUILD)/dut.f: $(TB_DIR)/bender.args $(ROOT)/Bender.lock
> mkdir -p $(BUILD)
> cd $(ROOT) && bender script flist-plus $(BENDER_ARGS) 2>/dev/null | grep -v "/deprecated/" > $@

$(BUILD)/dut_xsim.f: $(BUILD)/dut.f
> sed -e 's/^+incdir+/-i /' -e 's/^+define+/-d /' $< > $@

verilator: $(DUT_F)
> mkdir -p $(BUILD)
> $(VERILATOR) $(VFLAGS) > $(BUILD)/verilator_build.txt 2>&1 || (tail -30 $(BUILD)/verilator_build.txt; exit 1)
> $(BUILD)/verilator/Vsim $(V_ARGS) | tee $(BUILD)/verilator_run.txt
> @$(call check,$(BUILD)/verilator_run.txt)

xsim: $(XDUT_F)
> mkdir -p $(BUILD)/xsim
> cd $(BUILD)/xsim && xvlog -sv -L uvm $(if $(XDUT_F),-f $(XDUT_F)) -i $(TB_DIR) $(TB_SRCS) > build.txt 2>&1 || (tail -30 build.txt; exit 1)
> cd $(BUILD)/xsim && xelab tb_top -L uvm -timescale 1ns/1ps -s sim >> build.txt 2>&1 || (tail -30 build.txt; exit 1)
> cd $(BUILD)/xsim && xsim sim -R $(X_ARGS) | tee ../xsim_run.txt
> @$(call check,$(BUILD)/xsim_run.txt)

both: verilator xsim

clean:
> rm -rf build
