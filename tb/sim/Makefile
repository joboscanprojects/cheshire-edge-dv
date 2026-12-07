# Same UVM test on Verilator and xsim.
#   make verilator TB=hello TEST=hello_test
#   make xsim      TB=hello TEST=hello_test
#   make both      FAIL=1   (injected error: must report FAIL)
.RECIPEPREFIX = >

UVM_HOME  ?= $(HOME)/Desktop/UVM-UPV/uvm-core-2020.3.1
VERILATOR ?= $(shell command -v $(HOME)/.local-verilator-5.048/bin/verilator 2>/dev/null || command -v verilator)
TB        ?= hello
TEST      ?= hello_test
SEED      ?= 1
FAIL      ?= 0

TB_DIR := $(abspath ../$(TB))
FILES  := $(TB_DIR)/$(TB)_pkg.sv $(TB_DIR)/tb_top.sv
BUILD  := $(abspath build/$(TB))

VFLAGS := --binary -j 0 --timing --top-module tb_top \
  +define+UVM_NO_DPI +define+UVM_NO_WAIT_FOR_NBA +define+UVM_POUND_ZERO_COUNT=2 \
  -Wno-fatal -Wno-WIDTHTRUNC -Wno-WIDTHEXPAND -Wno-TIMESCALEMOD -Wno-COVERIGN \
  -Wno-CONSTRAINTIGN -Wno-CASTCONST -Wno-IGNOREDRETURN \
  +incdir+$(UVM_HOME)/src $(UVM_HOME)/src/uvm_pkg.sv \
  +incdir+$(TB_DIR) $(FILES) --Mdir $(BUILD)/verilator -o Vsim

V_ARGS := +UVM_TESTNAME=$(TEST) +verilator+seed+$(SEED) $(if $(filter 1,$(FAIL)),+FAIL)
X_ARGS := -testplusarg UVM_TESTNAME=$(TEST) -sv_seed $(SEED) $(if $(filter 1,$(FAIL)),-testplusarg FAIL)

# PASS = no UVM_ERROR/UVM_FATAL in the report summary
check = if grep -qE "UVM_(ERROR|FATAL) *: *[1-9]" $(1) || ! grep -q "UVM Report Summary" $(1); \
        then echo "FAIL  $(1)"; exit 1; else echo "PASS  $(1)"; fi

.PHONY: verilator xsim both clean

verilator:
> mkdir -p $(BUILD)
> $(VERILATOR) $(VFLAGS) > $(BUILD)/verilator_build.txt 2>&1 || (tail -30 $(BUILD)/verilator_build.txt; exit 1)
> $(BUILD)/verilator/Vsim $(V_ARGS) | tee $(BUILD)/verilator_run.txt
> @$(call check,$(BUILD)/verilator_run.txt)

xsim:
> mkdir -p $(BUILD)/xsim
> cd $(BUILD)/xsim && xvlog -sv -L uvm -i $(TB_DIR) $(FILES) > build.txt 2>&1 || (tail -30 build.txt; exit 1)
> cd $(BUILD)/xsim && xelab tb_top -L uvm -timescale 1ns/1ps -s sim >> build.txt 2>&1 || (tail -30 build.txt; exit 1)
> cd $(BUILD)/xsim && xsim sim -R $(X_ARGS) | tee ../xsim_run.txt
> @$(call check,$(BUILD)/xsim_run.txt)

both: verilator xsim

clean:
> rm -rf build
