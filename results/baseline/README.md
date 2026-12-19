# Baseline v1.0 — CVA6 only, no accelerator

Cheshire on Genesys2 (XC7K325T), 50 MHz. OV5642 camera, EyeNet INT8 detector + open/closed classifier.

## Per-frame time (UART log, `uart_demo.txt`)

| Stage | ms | Share |
|---|---|---|
| Detector (EyeNet INT8) | 407 | 43 % |
| Classifier (2 eyes) | 255 | 27 % |
| JPEG decode (TJpgDec) | ~113 | 12 % |
| Preprocessing | 96 | 10 % |
| VGA output | 68 | 7 % |
| SPI transfer | ~13 | 1 % |
| **Total** | **~952** | **1.0 FPS** (1.4 FPS with no eyes) |

Neural networks are 70 % of the frame: the upper bound with infinitely fast inference is ~3.4 FPS.

## FPGA resources (`utilization.rpt`)

| Resource | Used | Available | % |
|---|---|---|---|
| LUT | 134,670 | 203,800 | 66.1 |
| FF | 110,481 | 407,600 | 27.1 |
| BRAM tiles | 148 | 445 | 33.3 |
| DSP | 27 | 840 | 3.2 |

Timing met: WNS +0.034 ns, WHS +0.050 ns.

## Inference benchmarks (`eyenet_layers.txt`, `eyes_cls.txt`)

The logs were taken with the first set of test images, replaced since by synthetic
ones (the networks are the same). Both apps check golden vectors bit-exact against the Python reference: `RESULTADO: OK`.

| Network | MMAC | Reference C (v1) | Optimized C (v2) | Cycles/MAC (v2) |
|---|---|---|---|---|
| EyeNet detector | 3.46 | 4660 ms | 414 ms | 6.0 |
| Eye classifier | 1.62 | 891 ms | 181.5 ms | 5.6 |

EyeNet per layer type (v2):

| Layer type | kcycles | Share | Cycles/MAC |
|---|---|---|---|
| Pointwise 1x1 (7 layers) | 14,693 | 71 % | 5.1–8.6 |
| Depthwise 3x3 (5 layers) | 4,112 | 20 % | 8.3–10.5 |
| Conv 3x3 (layer 0) | 1,901 | 9 % | 5.7 |

Pointwise 1x1 layers are the first acceleration target.
