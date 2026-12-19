// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Directed loopback smoke test for the Cheshire UART (reg_uart_wrap, 16550-compatible).
// TX is wired to RX: every byte written to THR must come back on RBR.
`timescale 1ns/1ps
`include "register_interface/typedef.svh"

module tb_top;
  import uvm_pkg::*;
  `include "uvm_macros.svh"

  localparam int unsigned AW = 32;
  `REG_BUS_TYPEDEF_ALL(reg, logic [AW-1:0], logic [31:0], logic [3:0])

  // 16550 registers, 32-bit aligned (offsets from sw/include/dif/uart.h)
  localparam logic [AW-1:0] RBR_THR = 'h00;  // DLL when LCR.DLAB=1
  localparam logic [AW-1:0] IER     = 'h04;  // DLM when LCR.DLAB=1
  localparam logic [AW-1:0] FCR     = 'h08;
  localparam logic [AW-1:0] LCR     = 'h0C;
  localparam logic [AW-1:0] LSR     = 'h14;

  logic clk = 1'b0, rst_n = 1'b0;
  always #10ns clk = ~clk;  // 50 MHz, as Cheshire on Genesys2

  reg_req_t req = '0;
  reg_rsp_t rsp;
  logic     txrx;           // loopback wire

  int unsigned tx_edges = 0;
  always @(negedge txrx) tx_edges++;  // each start bit is a falling edge

  reg_uart_wrap #(
    .AddrWidth ( AW        ),
    .reg_req_t ( reg_req_t ),
    .reg_rsp_t ( reg_rsp_t )
  ) dut (
    .clk_i     ( clk   ),
    .rst_ni    ( rst_n ),
    .reg_req_i ( req   ),
    .reg_rsp_o ( rsp   ),
    .intr_o    (       ),
    .out1_no   (       ),
    .out2_no   (       ),
    .rts_no    (       ),
    .dtr_no    (       ),
    .cts_ni    ( 1'b0  ),  // modem inputs are active low
    .dsr_ni    ( 1'b0  ),
    .dcd_ni    ( 1'b0  ),
    .rin_ni    ( 1'b1  ),
    .sin_i     ( txrx  ),
    .sout_o    ( txrx  )
  );

  // regbus: a transfer completes on the clock edge where valid && ready
  task automatic reg_write(input logic [AW-1:0] addr, input logic [31:0] data);
    req <= '{addr: addr, write: 1'b1, wdata: data, wstrb: 4'hF, valid: 1'b1};
    do @(posedge clk); while (!rsp.ready);
    req.valid <= 1'b0;
    @(posedge clk);
  endtask

  task automatic reg_read(input logic [AW-1:0] addr, output logic [31:0] data);
    req <= '{addr: addr, write: 1'b0, wdata: '0, wstrb: 4'h0, valid: 1'b1};
    do @(posedge clk); while (!rsp.ready);
    data = rsp.rdata;
    req.valid <= 1'b0;
    @(posedge clk);
  endtask

  initial begin
    logic [31:0]  lsr, data;
    int           polls;
    byte unsigned tx [5] = '{8'h55, 8'hA3, 8'h00, 8'hFF, 8'h3C};
    uvm_report_server srv;

    repeat (5) @(posedge clk);
    rst_n <= 1'b1;
    repeat (5) @(posedge clk);

    reg_read(LSR, lsr);
    `uvm_info("DBG", $sformatf("LSR after reset = 0x%02h (expected 0x60)", lsr[7:0]), UVM_LOW)

    reg_write(LCR,     32'h83);  // DLAB=1, 8N1
    reg_write(RBR_THR, 32'h08);  // DLL=8
    reg_write(IER,     32'h00);  // DLM=0
    reg_write(LCR,     32'h03);  // DLAB=0, 8N1
    reg_write(FCR,     32'h07);  // enable and clear FIFOs

    reg_read(LCR, data);
    `uvm_info("DBG", $sformatf("LCR = 0x%02h (expected 0x03)", data[7:0]), UVM_LOW)

    foreach (tx[i]) reg_write(RBR_THR, tx[i]);

    foreach (tx[i]) begin
      polls = 0;
      do begin
        reg_read(LSR, lsr);
        polls++;
      end while (!lsr[0] && polls < 20000);  // LSR.DR: data ready
      if (!lsr[0]) begin
        `uvm_error("UART", $sformatf("timeout waiting for byte %0d (LSR=0x%02h)", i, lsr[7:0]))
        break;
      end
      reg_read(RBR_THR, data);
      if (data[7:0] !== tx[i])
        `uvm_error("UART", $sformatf("byte %0d: got 0x%02h, expected 0x%02h", i, data[7:0], tx[i]))
      else
        `uvm_info("UART", $sformatf("byte %0d: 0x%02h OK", i, data[7:0]), UVM_LOW)
    end

    `uvm_info("DBG", $sformatf("TX falling edges: %0d (5 bytes -> at least 5)", tx_edges), UVM_LOW)
    srv = uvm_report_server::get_server();
    srv.report_summarize();
    $finish;
  end

  initial begin
    #5ms;
    `uvm_fatal("TIMEOUT", "global timeout")
  end
endmodule
