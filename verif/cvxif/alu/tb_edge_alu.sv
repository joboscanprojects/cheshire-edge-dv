// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Envoltorio para cocotb: edge_alu con tipos concretos (XLEN = 64, 2 registros fuente)
module tb_edge_alu (
    input  logic        clk_i,
    input  logic        rst_ni,
    input  logic        fire_i,
    input  logic [ 3:0] opcode_i,
    input  logic [63:0] rs1_i,
    input  logic [63:0] rs2_i,
    input  logic [ 2:0] id_i,
    input  logic [ 4:0] rd_i,
    output logic [63:0] result_o,
    output logic [ 2:0] id_o,
    output logic [ 4:0] rd_o,
    output logic        valid_o,
    output logic        we_o
);
  typedef logic [1:0][63:0] registers_t;
  typedef logic [2:0] id_t;
  typedef logic [63:0] hartid_t;
  hartid_t hartid_unused;

  edge_alu #(
      .NrRgprPorts(2),
      .XLEN       (64),
      .hartid_t   (hartid_t),
      .id_t       (id_t),
      .registers_t(registers_t)
  ) dut (
      .clk_i,
      .rst_ni,
      .fire_i,
      .registers_i({rs2_i, rs1_i}),
      .opcode_i   (edge_cvxif_pkg::opcode_t'(opcode_i)),
      .hartid_i   ('0),
      .id_i,
      .rd_i,
      .result_o,
      .hartid_o   (hartid_unused),
      .id_o,
      .rd_o,
      .valid_o,
      .we_o
  );
endmodule
