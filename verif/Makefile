# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
# Runs every accelerator testbench and fails if any test fails (cocotb's own
# `make` returns 0 even when a test fails).
#
#   make -C verif                    all testbenches
#   make -C verif npu/top            one testbench
#   make -C verif CVA6=<path>        CVA6 checkout for cvxif/copro (default: bender path cva6)
#   N_RANDOM=100 make -C verif       more random layers

TESTS := npu/requant npu/array npu/dma npu/top cvxif/alu cvxif/copro

.PHONY: all golden $(TESTS) clean
all: golden $(TESTS)

# The optimised C kernels against the golden vectors, on the PC
EYES := ../sw/tests/eyes
golden:
	@mkdir -p build
	gcc -O2 $(EYES)/eyenet_test.c $(EYES)/eyenet.c -lm -o build/eyenet_test
	gcc -O2 $(EYES)/eyes_cls_test.c $(EYES)/eyes_cls.c -lm -o build/eyes_cls_test
	./build/eyenet_test && ./build/eyes_cls_test

$(TESTS):
	rm -f $@/results.xml
	$(MAKE) -C $@ $(if $(CVA6),CVA6=$(abspath $(CVA6)))
	@test -f $@/results.xml && ! grep -q "<failure" $@/results.xml \
	  && echo "PASS  $@" || { echo "FAIL  $@"; exit 1; }

clean:
	rm -rf build $(addsuffix /sim_build,$(TESTS)) $(addsuffix /results.xml,$(TESTS)) npu/top/vectors
