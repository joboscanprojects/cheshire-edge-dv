# Verilator vs xsim

Every testbench in `tb/` must run on both simulators with the same result.
Differences found along the way are recorded here.

| Topic | Verilator 5.048 | xsim 2025.1 |
|---|---|---|
| UVM library | Accellera UVM 2020.3.1 (`uvm-core`), compiled from source | Xilinx precompiled UVM 1.2 (`-L uvm`) |
| DPI | `+define+UVM_NO_DPI` | Precompiled without DPI as well |
| Extra warnings | `NO_DPI_USED`, `NO_VISIT_CHECK` (harmless, caused by no DPI) | None |
| Seed | `+verilator+seed+N` | `-sv_seed N` |
| Plusargs | `+NAME` | `-testplusarg NAME` |
| Minimum version | 5.048 (virtual interface NBA fix, verilator#5116) | — |

## Usage

    cd tb/sim
    make verilator TB=hello TEST=hello_test
    source /tools/Xilinx/2025.1/Vivado/settings64.sh   # separate terminal
    make xsim TB=hello TEST=hello_test
    make both FAIL=1    # injected error, must report FAIL on both

## Results

| Test | Verilator 5.048 | xsim 2025.1 | Notes |
|---|---|---|---|
| `hello` | PASS / FAIL (injected) | PASS / FAIL (injected) | |
| `uart` loopback, DLL=8 | PASS | PASS | Identical byte arrival times (27.43 us … 140.05 us) |
