# Verification findings

## F1 — UART baud divisor 1 never transmits (obi_uart, obi_peripherals)

**Found by:** `tb/uart` directed loopback test, December 2026.
**IP:** `obi_peripherals/obi_uart/rtl/obi_uart_baudgen.sv` (used by Cheshire through `apb_uart` / `reg_uart_wrap`).
Still present upstream at commit d8454a2 (2026-08-24).

**Symptom.** With DLM:DLL = 1, bytes written to THR stay in the TX FIFO (LSR = 0x00), the TX line never toggles and no error is reported. With DLM:DLL = 8 the same test passes on Verilator and xsim.

**Root cause.** The validity check is applied after subtracting 1:

    assign divisor       = {reg_read_i.dlm, reg_read_i.dll} - 16'd1;
    assign divisor_valid = ~(divisor == 0);

| Programmed divisor | Internal `divisor` | Valid | 16550 behaviour |
|---|---|---|---|
| 0 (reset) | 0xFFFF | yes | meant to be invalid (per the RTL comment) |
| 1 | 0 | **no — UART stalls** | valid, baud = clk/16 |
| ≥ 2 | N−1 | yes | valid |

**Proposed fix.**

    assign divisor_valid = ({reg_read_i.dlm, reg_read_i.dll} != 16'd0);

**Impact.** Low in practice (divisor 1 is 3.125 Mbaud at 50 MHz), but it is a silent deviation from the 16550 register model that software cannot detect.

**Status.** Not yet reported upstream.
