// cheshire-edge-dv · P3 · Coprocesador CV-X-IF para inferencia INT8
//
// Misma interfaz (parametros y puertos) que cvxif_example_coprocessor del CVA6, asi que se
// sustituye en cheshire_soc.sv cambiando solo el nombre del modulo.
//
//   issue/register -> instr_decoder (tabla edge_cvxif_pkg) -> edge_alu (3 etapas) -> result
//
// Sin estado (requisito de CV-X-IF 1.0 en el CVA6): cada instruccion lee rs1/rs2 y escribe rd.
// No usa la interfaz de memoria ni la de commit (las instrucciones no tienen efectos laterales).
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module edge_cvxif_coprocessor
  import edge_cvxif_pkg::*;
#(
    parameter  int unsigned NrRgprPorts         = 2,
    parameter  int unsigned XLEN                = 64,
    parameter  type         readregflags_t      = logic,
    parameter  type         writeregflags_t     = logic,
    parameter  type         id_t                = logic,
    parameter  type         hartid_t            = logic,
    parameter  type         x_compressed_req_t  = logic,
    parameter  type         x_compressed_resp_t = logic,
    parameter  type         x_issue_req_t       = logic,
    parameter  type         x_issue_resp_t      = logic,
    parameter  type         x_register_t        = logic,
    parameter  type         x_commit_t          = logic,
    parameter  type         x_result_t          = logic,
    parameter  type         cvxif_req_t         = logic,
    parameter  type         cvxif_resp_t        = logic,
    // Sondas para la ILA de Vivado (Cheshire inserta la ILA sobre las redes MARK_DEBUG)
    parameter  bit          DebugIla            = 1'b1,
    localparam type         registers_t         = logic [NrRgprPorts-1:0][XLEN-1:0]
) (
    input  logic        clk_i,
    input  logic        rst_ni,
    input  cvxif_req_t  cvxif_req_i,
    output cvxif_resp_t cvxif_resp_o
);

  x_compressed_resp_t compressed_resp;
  logic               compressed_ready;
  x_issue_resp_t      issue_resp;
  logic               issue_ready;

  registers_t      registers;
  opcode_t         opcode;
  hartid_t         issue_hartid, hartid;
  id_t             issue_id, id;
  logic [     4:0] issue_rd, rd;
  logic [XLEN-1:0] result;
  logic            alu_valid, we;

  // X_ISSUE_REGISTER_SPLIT = 0: los registros llegan con la emision
  assign cvxif_resp_o.compressed_ready = compressed_ready;
  assign cvxif_resp_o.compressed_resp  = compressed_resp;
  assign cvxif_resp_o.issue_ready      = issue_ready;
  assign cvxif_resp_o.issue_resp       = issue_resp;
  assign cvxif_resp_o.register_ready   = issue_ready;

  compressed_instr_decoder #(
      .copro_compressed_resp_t(copro_compressed_resp_t),
      .NbInstr                (NbCompInstr),
      .CoproInstr             (CoproCompInstr),
      .x_compressed_req_t     (x_compressed_req_t),
      .x_compressed_resp_t    (x_compressed_resp_t)
  ) i_compressed_decoder (
      .clk_i             (clk_i),
      .rst_ni            (rst_ni),
      .compressed_valid_i(cvxif_req_i.compressed_valid),
      .compressed_req_i  (cvxif_req_i.compressed_req),
      .compressed_ready_o(compressed_ready),
      .compressed_resp_o (compressed_resp)
  );

  instr_decoder #(
      .copro_issue_resp_t(copro_issue_resp_t),
      .opcode_t          (opcode_t),
      .NbInstr           (NbInstr),
      .CoproInstr        (CoproInstr),
      .NrRgprPorts       (NrRgprPorts),
      .hartid_t          (hartid_t),
      .id_t              (id_t),
      .x_issue_req_t     (x_issue_req_t),
      .x_issue_resp_t    (x_issue_resp_t),
      .x_register_t      (x_register_t),
      .registers_t       (registers_t)
  ) i_instr_decoder (
      .clk_i           (clk_i),
      .rst_ni          (rst_ni),
      .issue_valid_i   (cvxif_req_i.issue_valid),
      .issue_req_i     (cvxif_req_i.issue_req),
      .issue_ready_o   (issue_ready),
      .issue_resp_o    (issue_resp),
      .register_valid_i(cvxif_req_i.register_valid),
      .register_i      (cvxif_req_i.register),
      .registers_o     (registers),
      .opcode_o        (opcode),
      .hartid_o        (issue_hartid),
      .id_o            (issue_id),
      .rd_o            (issue_rd)
  );

  edge_alu #(
      .NrRgprPorts(NrRgprPorts),
      .XLEN       (XLEN),
      .hartid_t   (hartid_t),
      .id_t       (id_t),
      .registers_t(registers_t)
  ) i_edge_alu (
      .clk_i      (clk_i),
      .rst_ni     (rst_ni),
      .fire_i     (cvxif_req_i.issue_valid && issue_ready && issue_resp.accept),
      .registers_i(registers),
      .opcode_i   (opcode),
      .hartid_i   (issue_hartid),
      .id_i       (issue_id),
      .rd_i       (issue_rd),
      .result_o   (result),
      .hartid_o   (hartid),
      .id_o       (id),
      .rd_o       (rd),
      .valid_o    (alu_valid),
      .we_o       (we)
  );

  // Como en el ejemplo, se asume result_ready = 1 (el CVA6 siempre acepta el resultado)
  always_comb begin
    cvxif_resp_o.result_valid  = alu_valid;
    cvxif_resp_o.result.hartid = hartid;
    cvxif_resp_o.result.id     = id;
    cvxif_resp_o.result.data   = result;
    cvxif_resp_o.result.rd     = rd;
    cvxif_resp_o.result.we     = we;
  end

  // ------------------------------------------------------------------ ILA
  // Copias registradas de la interfaz: la ILA ve todo con 1 ciclo de retraso, pero sus
  // sondas no cuelgan del camino critico CVA6 -> decodificador. Todo con dont_touch para
  // que la sintesis no las elimine ni las renombre.
  if (DebugIla) begin : gen_ila
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_issue_valid;
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_issue_ready;
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_accept;
    (* mark_debug = "true", dont_touch = "yes" *) logic [    31:0] dbg_instr;
    (* mark_debug = "true", dont_touch = "yes" *) logic [     1:0] dbg_rs_valid;
    (* mark_debug = "true", dont_touch = "yes" *) logic [XLEN-1:0] dbg_rs1;
    (* mark_debug = "true", dont_touch = "yes" *) logic [XLEN-1:0] dbg_rs2;
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_result_valid;
    (* mark_debug = "true", dont_touch = "yes" *) logic [    31:0] dbg_result;
    (* mark_debug = "true", dont_touch = "yes" *) logic [     4:0] dbg_rd;
    (* mark_debug = "true", dont_touch = "yes" *) logic [     7:0] dbg_issue_id;
    (* mark_debug = "true", dont_touch = "yes" *) logic [     7:0] dbg_result_id;
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_commit_valid;
    (* mark_debug = "true", dont_touch = "yes" *) logic            dbg_commit_kill;

    always_ff @(posedge clk_i) begin
      dbg_issue_valid  <= cvxif_req_i.issue_valid;
      dbg_issue_ready  <= issue_ready;
      dbg_accept       <= issue_resp.accept;
      dbg_instr        <= cvxif_req_i.issue_req.instr;
      dbg_rs_valid     <= 2'(cvxif_req_i.register.rs_valid);
      dbg_rs1          <= cvxif_req_i.register.rs[0];
      dbg_rs2          <= cvxif_req_i.register.rs[1];
      dbg_issue_id     <= 8'(cvxif_req_i.issue_req.id);
      dbg_result_valid <= alu_valid;
      dbg_result       <= result[31:0];
      dbg_rd           <= rd;
      dbg_result_id    <= 8'(id);
      dbg_commit_valid <= cvxif_req_i.commit_valid;
      dbg_commit_kill  <= cvxif_req_i.commit.commit_kill;
    end
  end

endmodule
