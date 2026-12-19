// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Envoltorio para cocotb: edge_cvxif_coprocessor con los tipos CV-X-IF generados por los
// mismos macros que usa cheshire_soc.sv (cvxif_types.svh), con anchuras como en Cheshire:
// XLEN = 64, 2 registros fuente, sin dual read/write. Los puertos se aplanan para cocotb.
`include "cvxif_types.svh"

module tb_edge_copro #(
    parameter int unsigned IdW = 3
) (
    input  logic           clk_i,
    input  logic           rst_ni,
    // issue + register (X_ISSUE_REGISTER_SPLIT = 0)
    input  logic           issue_valid_i,
    input  logic [   31:0] issue_instr_i,
    input  logic [IdW-1:0] issue_id_i,
    input  logic [   63:0] rs1_i,
    input  logic [   63:0] rs2_i,
    input  logic [    1:0] rs_valid_i,
    output logic           issue_ready_o,
    output logic           accept_o,
    output logic           writeback_o,
    output logic [    1:0] register_read_o,
    // compressed
    input  logic           compressed_valid_i,
    input  logic [   15:0] compressed_instr_i,
    output logic           compressed_accept_o,
    // result
    output logic           result_valid_o,
    output logic [   63:0] result_data_o,
    output logic [    4:0] result_rd_o,
    output logic [IdW-1:0] result_id_o,
    output logic           result_we_o
);

  typedef struct packed {
    int unsigned X_NUM_RS;
    int unsigned X_DUALREAD;
    int unsigned X_DUALWRITE;
    int unsigned X_ID_WIDTH;
    int unsigned X_HARTID_WIDTH;
    int unsigned X_RFR_WIDTH;
    int unsigned X_RFW_WIDTH;
  } tb_cfg_t;

  localparam tb_cfg_t Cfg = '{
      X_NUM_RS: 2, X_DUALREAD: 0, X_DUALWRITE: 0, X_ID_WIDTH: IdW,
      X_HARTID_WIDTH: 64, X_RFR_WIDTH: 64, X_RFW_WIDTH: 64
  };

  typedef `READREGFLAGS_T(Cfg) readregflags_t;
  typedef `WRITEREGFLAGS_T(Cfg) writeregflags_t;
  typedef `ID_T(Cfg) id_t;
  typedef `HARTID_T(Cfg) hartid_t;
  typedef `X_COMPRESSED_REQ_T(Cfg, hartid_t) x_compressed_req_t;
  typedef `X_COMPRESSED_RESP_T(Cfg) x_compressed_resp_t;
  typedef `X_ISSUE_REQ_T(Cfg, hartid_t, id_t) x_issue_req_t;
  typedef `X_ISSUE_RESP_T(Cfg, writeregflags_t, readregflags_t) x_issue_resp_t;
  typedef `X_REGISTER_T(Cfg, hartid_t, id_t, readregflags_t) x_register_t;
  typedef `X_COMMIT_T(Cfg, hartid_t, id_t) x_commit_t;
  typedef `X_RESULT_T(Cfg, hartid_t, id_t, writeregflags_t) x_result_t;
  typedef `CVXIF_REQ_T(Cfg, x_compressed_req_t, x_issue_req_t, x_register_t, x_commit_t) cvxif_req_t;
  typedef `CVXIF_RESP_T(Cfg, x_compressed_resp_t, x_issue_resp_t, x_result_t) cvxif_resp_t;

  cvxif_req_t  req;
  cvxif_resp_t resp;

  always_comb begin
    req                         = '0;
    req.issue_valid             = issue_valid_i;
    req.issue_req.instr         = issue_instr_i;
    req.issue_req.id            = issue_id_i;
    req.register_valid          = issue_valid_i;
    req.register.id             = issue_id_i;
    req.register.rs[0]          = rs1_i;
    req.register.rs[1]          = rs2_i;
    req.register.rs_valid       = rs_valid_i;
    req.compressed_valid        = compressed_valid_i;
    req.compressed_req.instr    = compressed_instr_i;
    req.result_ready            = 1'b1;
  end

  assign issue_ready_o       = resp.issue_ready;
  assign accept_o            = resp.issue_resp.accept;
  assign writeback_o         = resp.issue_resp.writeback;
  assign register_read_o     = resp.issue_resp.register_read;
  assign compressed_accept_o = resp.compressed_resp.accept;
  assign result_valid_o      = resp.result_valid;
  assign result_data_o       = resp.result.data;
  assign result_rd_o         = resp.result.rd;
  assign result_id_o         = resp.result.id;
  assign result_we_o         = resp.result.we;

  edge_cvxif_coprocessor #(
      .NrRgprPorts        (2),
      .XLEN               (64),
      .readregflags_t     (readregflags_t),
      .writeregflags_t    (writeregflags_t),
      .id_t               (id_t),
      .hartid_t           (hartid_t),
      .x_compressed_req_t (x_compressed_req_t),
      .x_compressed_resp_t(x_compressed_resp_t),
      .x_issue_req_t      (x_issue_req_t),
      .x_issue_resp_t     (x_issue_resp_t),
      .x_register_t       (x_register_t),
      .x_commit_t         (x_commit_t),
      .x_result_t         (x_result_t),
      .cvxif_req_t        (cvxif_req_t),
      .cvxif_resp_t       (cvxif_resp_t)
  ) dut (
      .clk_i,
      .rst_ni,
      .cvxif_req_i (req),
      .cvxif_resp_o(resp)
  );
endmodule
