# cheshire-edge-dv — INT8 eye detection on a RISC-V SoC, three ways

[![verif](https://github.com/joboscanprojects/cheshire-edge-dv/actions/workflows/verif.yml/badge.svg)](https://github.com/joboscanprojects/cheshire-edge-dv/actions/workflows/verif.yml)

A complete edge-AI pipeline running on **PULP Cheshire** (CVA6 RV64GC @ 50 MHz) on a **Digilent Genesys 2** (Kintex-7 XC7K325T):

**OV5642 camera → JPEG decode → eye detector (EyeNet, INT8) → eye strip → open/closed classifier (INT8) → VGA output**

The same application is implemented on three hardware architectures and measured the same way on each:

| | Architecture | What it is |
|---|---|---|
| **P1** | CPU only | Optimised integer C on the CVA6 core (baseline) |
| **P3** | Core extension | `edge_cvxif`: CV-X-IF coprocessor with INT8 SIMD instructions (`dot8`, `requant`) that read/write the core's registers |
| **P2** | Decoupled accelerator | `edge_npu`: AXI peripheral with an 8×8 INT8 output-stationary array and its own AXI4 DMA, working on DRAM through the LLC |

P2 and P3 share one bitstream. Each layer goes to the unit that suits it: 1×1 convolutions to `edge_npu`, 3×3 and depthwise convolutions to `edge_cvxif`.

![Demo setup: ArduCAM OV5642, Genesys 2 running Cheshire, VGA output with the eye detector and the open/closed classifier](docs/img/demo_setup.jpg)

*ArduCAM OV5642 (left) → Genesys 2 running Cheshire with `edge_npu` + `edge_cvxif` → VGA: both eyes detected (crosses), the strip seen by the classifier (top right) and the result "ABIERTOS" (open) at 2.6 FPS.*

![UART log of the demo](docs/img/uart_demo.jpg)

## Results

Measured on the board, all variants **bit-exact** against the integer Python reference (golden vectors per layer).

| | P1: CPU | P3: CV-X-IF | **P2 + P3** |
|---|---|---|---|
| Eye detector (13 layers, 3.46 MMAC) | 417 ms (6.06 cycles/MAC) | 115 ms (×3.6) | **70 ms (×5.9)** |
| 1×1 layers of the detector | 14.9 Mcycles | 2.36 Mcycles | **0.14 Mcycles** (×17 vs P3) |
| Open/closed classifier | 363 ms | 44 ms (×8.2) | 44–48 ms (on P3) |
| Full demo, eyes detected | 1.2 FPS | 2.3–2.7 FPS | **2.7 FPS** |
| Full demo, no eyes | — | — | **3.2–3.4 FPS** |

Per-frame time with P2 + P3 (eyes detected): SPI 12 · JPEG 105 · resize 72 · **detector 70** · classifier 48 · VGA 46 ms. The detector is no longer the slowest stage; JPEG decoding and resizing, still on the CPU, now dominate.

FPGA cost of `edge_npu` (next to P3): **13 k LUT, 6.9 k FF, 16 RAMB36 + 2 RAMB18, 23 DSP**, timing met at 50 MHz (WNS +0.128 ns).

## Architecture

```mermaid
flowchart LR
  CAM[OV5642 + ArduCAM FIFO] -- SPI --> CVA6
  subgraph Cheshire SoC
    CVA6[CVA6 RV64GC] <-- CV-X-IF --> CVX[edge_cvxif<br/>dot8 / requant]
    CVA6 -- AXI --> XBAR[AXI crossbar]
    NPU[edge_npu<br/>8x8 INT8 array + DMA] -- AXI master --> XBAR
    XBAR -- reg bus 0x4400_0000 --> NPU
    IDMA[Cheshire iDMA] -- AXI --> XBAR
    XBAR --> LLC[LLC 128 KB] --> DRAM[(DDR3)]
    VGA[axi_vga] -- AXI --> XBAR
  end
  VGA --> MON[VGA monitor]
```

### P3 — `edge_cvxif` (core extension)
- Two custom instructions on the CV-X-IF interface (opcode `0x7B`):
  - `dot8`: 8 MACs of uint8 × int8 → int32.
  - `requant`: `clamp(((acc·M) + 2^(sh-1)) >> sh, 0, 255)`, with ReLU included.
- 3-stage ALU. A 1-cycle version failed timing at 50 MHz (WNS −4.6 ns, from CVA6 issue logic).
- Kernels are hand-scheduled from a cost model measured on the board:
  - 1 CV-X-IF instruction per cycle when independent;
  - 3-cycle latency;
  - 3-cycle load-to-use;
  - 3 cycles per store.

### P2 — `edge_npu` (decoupled accelerator)
- **Compute:** 1×1 convolutions as GEMM on the CHW activation, so no CPU-side reordering is needed. Weights are pre-transposed once at init.
- **Array:** 8×8 output-stationary array (one 8×8 outer product per cycle), with a shadow bank so draining overlaps computing.
- **Requantisation:** 2-stage requantisation unit; uint8 or int32 output.
- **DMA:** own AXI4 DMA with independent read/write engines, bursts ≤ 256 beats that never cross 4 KB, and an error flag on non-OKAY responses.
- **Integration:** registers on Cheshire's `reg_ext` port; the DMA connects as an `axi_ext_mst`.
- **Coherence:** the CVA6 D-cache is write-through. A `fence` before start drains the store buffer, and a `fence` after done invalidates the D-cache.

## Verification

The accelerators are verified with **Verilator + cocotb** and integer Python reference models. Run everything with `make -C verif`.

`tb/` holds two small UVM-based benches that run on both Verilator and xsim: a smoke test and a directed loopback test of the Cheshire UART. The latter found a [bug in the PULP UART](docs/findings.md).

| Block | Tests |
|---|---|
| `edge_cvxif` ALU / coprocessor | 6/6 + 4/4 (latency-independent); 10 000 cases per instruction on the board |
| `npu_array` | 500 random tiles vs `npu_ref.tile`, incl. 1-beat tiles and shadow bank |
| `npu_requant` | Edge and random values vs `requant()` |
| `npu_dma` | Round-trip with and without 40 % back-pressure, concurrent rd/wr, throughput; AXI rule monitor (4 KB, `wlast`) |
| `edge_npu` top | Random layers with and without 30 % back-pressure (25 by default, `N_RANDOM=100` for more) + the 7 real EyeNet 1×1 layers, bit-exact |
| On the board | `npu_hello` 29/29 layers incl. cache-coherence test; `eyenet_npu_app` 2/2 golden in every variant |

The test images are synthetic (drawn by [`gen_golden.c`](sw/tests/eyes/gen_golden.c)) and the expected values come from the direct, non-optimised C kernels. The board results above were taken with an earlier set of test images; the networks have not changed.

Every block was also checked with **fault injection**, and each fault was caught. Examples:
- snap without the last beat;
- unsigned weights;
- rounding off by one;
- DMA crossing 4 KB;
- early `wlast`;
- stall missing `snap1` (fails at C = 1).

## Findings worth sharing

- **iDMA + `axi_vga` on Cheshire.** With long iDMA bursts, `axi_vga` gets data late and its fetcher drifts out of alignment for good, because it is decoupled from pixel timing. Single-beat bursts (`SRC/DST_MAX_LLEN = 0`) avoid that.
  - The iDMA job queue holds 2 entries, and an extra launch is lost.
  - With the VGA active, iDMA reads from the SPM hung the system; DRAM sources work.
- **Double buffering** is free with `axi_vga`, because `START_ADDR` is only latched at the end of a frame fetch.
  - Some thin lines remain while the iDMA runs. They are late VGA reads, not tearing: they stay with double buffering and vanish with CPU-only writes.

Full write-ups: [`docs/p3-cvxif-resultados.md`](docs/p3-cvxif-resultados.md), [`docs/p2-npu-resultados.md`](docs/p2-npu-resultados.md) (in Spanish).

## Repository layout

```
hw/cvxif/          edge_cvxif coprocessor (P3)
hw/npu/            edge_npu: array, requant, DMA, top, Cheshire wrapper (P2)
verif/cvxif/       cocotb testbenches + Python reference (P3)
verif/npu/         cocotb testbenches (array, requant, dma, top) + npu_ref.py (P2)
tb/                UVM smoke test and directed UART test
sw/tests/eyes/     detector and classifier in C, kernels, drivers (edge_cvxif.h, edge_npu.h)
sw/tests/          board apps: demo, benchmarks, hello tests
target/xilinx/     Genesys 2 top level and Vivado scripts
util/              flashing, debug and UART monitor scripts
docs/              design notes, results, images
```

## Build and run

```bash
# bitstream (Vivado 2025.1)
make chs-xilinx-genesys2 VIVADO=vivado

# simulation: all testbenches, or only one
# (Verilator >= 5.020, cocotb 1.9, cocotbext-axi, numpy; Bender to locate CVA6)
make -C verif
make -C verif npu/top

# demo app, booted from DRAM via the SD card
./mk_dram_sd.sh sw/tests/arducam_eyes_cvxif
sudo dd if=sw/tests/arducam_eyes_cvxif.dram.gpt.bin of=/dev/sdX bs=512 conv=fsync
```

Build options for the demo:

| Option | Effect |
|---|---|
| `-DP3_CVXIF=0` | Disables `edge_cvxif` |
| `-DP2_NPU=0` | Disables `edge_npu` |
| `-DFB_IDMA=0` | Writes the framebuffer from the CPU only |
| `-DFB_DBUF=0` | Uses a single framebuffer |

## Licenses and data

Each source file states its license in the `SPDX-License-Identifier` line.

| Part | License |
|---|---|
| Files from [PULP Cheshire](https://github.com/pulp-platform/cheshire) ([original README](docs/README_cheshire.md)) | Solderpad 0.51 for hardware, Apache 2.0 for software ([LICENSE](LICENSE)) |
| New hardware (`hw/npu/`, `hw/cvxif/`) | [Apache 2.0](LICENSES/Apache-2.0.txt) with [Solderpad 2.0](https://solderpad.org/licenses/SHL-2.0/). `compressed_instr_decoder.sv` and `copro_alu.sv` come from CVA6 (Thales) |
| New software and testbenches | [Apache 2.0](LICENSES/Apache-2.0.txt) |
| JPEG decoder (`sw/tests/tjpgd/`) | TJpgDec by ChaN, own permissive license |
| Camera register tables (`ov5642*_regs.h`) | ArduCAM, [LGPL 2.1](LICENSES/LGPL-2.1.txt) |
| Network weights (`eyenet_params.h`, `eyes_params.h`) | **Research and evaluation only**, see below |

The networks were trained with the CelebA and DMD datasets, whose terms restrict their use. The weights are therefore not covered by the open source licenses and are not meant for commercial products: train the networks with your own data for that. The hardware does not depend on them.

This repository contains no images from those datasets. The training code is not included.

## Related projects

- [croc-pmu](https://github.com/joboscanprojects/croc-pmu): open-source power management unit for the PULP Croc SoC (Master's thesis, UPV).

Author: José Daniel Boscá Candel — Joboscan Projects SL, Valencia (Spain).
