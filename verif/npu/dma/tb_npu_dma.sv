// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Envoltorio para cocotb: npu_dma + buffer local de 4096 x 64 bits (BRAM, lectura con latencia 1)
module tb_npu_dma (
    input  logic        clk_i,
    input  logic        rst_ni,
    input  logic        rd_start_i,
    input  logic [47:0] rd_addr_i,
    input  logic [15:0] rd_rows_i,
    input  logic [15:0] rd_row_beats_i,
    input  logic [47:0] rd_stride_i,
    input  logic [12:0] rd_lbase_i,
    output logic        rd_busy_o,
    output logic        rd_done_o,
    input  logic        wr_start_i,
    input  logic [47:0] wr_addr_i,
    input  logic [15:0] wr_rows_i,
    input  logic [15:0] wr_row_beats_i,
    input  logic [47:0] wr_stride_i,
    input  logic [12:0] wr_lbase_i,
    output logic        wr_busy_o,
    output logic        wr_done_o,
    output logic        err_o,
    output logic [ 1:0] m_axi_arid,   output logic [47:0] m_axi_araddr, output logic [7:0] m_axi_arlen,
    output logic [ 2:0] m_axi_arsize, output logic [ 1:0] m_axi_arburst, output logic m_axi_arlock,
    output logic [ 3:0] m_axi_arcache, output logic [2:0] m_axi_arprot, output logic [3:0] m_axi_arqos,
    output logic        m_axi_arvalid, input logic m_axi_arready,
    input  logic [ 1:0] m_axi_rid, input logic [63:0] m_axi_rdata, input logic [1:0] m_axi_rresp,
    input  logic        m_axi_rlast, input logic m_axi_rvalid, output logic m_axi_rready,
    output logic [ 1:0] m_axi_awid,   output logic [47:0] m_axi_awaddr, output logic [7:0] m_axi_awlen,
    output logic [ 2:0] m_axi_awsize, output logic [ 1:0] m_axi_awburst, output logic m_axi_awlock,
    output logic [ 3:0] m_axi_awcache, output logic [2:0] m_axi_awprot, output logic [3:0] m_axi_awqos,
    output logic        m_axi_awvalid, input logic m_axi_awready,
    output logic [63:0] m_axi_wdata, output logic [7:0] m_axi_wstrb, output logic m_axi_wlast,
    output logic        m_axi_wvalid, input logic m_axi_wready,
    input  logic [ 1:0] m_axi_bid, input logic [1:0] m_axi_bresp, input logic m_axi_bvalid,
    output logic        m_axi_bready
);
  logic        lwe, lre;
  logic [12:0] lwaddr, lraddr;
  logic [63:0] lwdata, lrdata;
  logic [63:0] mem[4096];

  always_ff @(posedge clk_i) begin
    if (lwe) mem[lwaddr[11:0]] <= lwdata;
    if (lre) lrdata <= mem[lraddr[11:0]];
  end

  npu_dma #(.AW(48), .IW(2), .LAW(12)) dut (
      .clk_i, .rst_ni,
      .rd_start_i, .rd_addr_i, .rd_rows_i, .rd_row_beats_i, .rd_stride_i, .rd_lbase_i,
      .rd_busy_o, .rd_done_o, .lwe_o(lwe), .lwaddr_o(lwaddr), .lwdata_o(lwdata),
      .wr_start_i, .wr_addr_i, .wr_rows_i, .wr_row_beats_i, .wr_stride_i, .wr_lbase_i,
      .wr_busy_o, .wr_done_o, .lre_o(lre), .lraddr_o(lraddr), .lrdata_i(lrdata), .err_o,
      .m_axi_arid, .m_axi_araddr, .m_axi_arlen, .m_axi_arsize, .m_axi_arburst, .m_axi_arlock,
      .m_axi_arcache, .m_axi_arprot, .m_axi_arqos, .m_axi_arvalid, .m_axi_arready,
      .m_axi_rid, .m_axi_rdata, .m_axi_rresp, .m_axi_rlast, .m_axi_rvalid, .m_axi_rready,
      .m_axi_awid, .m_axi_awaddr, .m_axi_awlen, .m_axi_awsize, .m_axi_awburst, .m_axi_awlock,
      .m_axi_awcache, .m_axi_awprot, .m_axi_awqos, .m_axi_awvalid, .m_axi_awready,
      .m_axi_wdata, .m_axi_wstrb, .m_axi_wlast, .m_axi_wvalid, .m_axi_wready,
      .m_axi_bid, .m_axi_bresp, .m_axi_bvalid, .m_axi_bready
  );
endmodule
