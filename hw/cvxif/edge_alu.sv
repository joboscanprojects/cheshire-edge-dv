// cheshire-edge-dv · P3 · ALU del coprocesador edge_cvxif
//
// dot8   : 8 MAC uint8 x int8 en un ciclo (8 multiplicadores 9x8 + arbol de sumas, 20 bits)
// requant: (acc*M + 2^(sh-1)) >>> sh, clamp 0..255; aritmetica identica a rq() de eyenet.c
//          y a requant_fixed() de golden_eyenet.py
//
// Latencia: 1 ciclo (resultado registrado), igual que copro_alu del ejemplo.
// A diferencia del ejemplo, el resultado solo es valido si la emision se ha completado
// (fire_i = issue_valid & issue_ready & accept).
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module edge_alu
  import edge_cvxif_pkg::*;
#(
    parameter int unsigned NrRgprPorts = 2,
    parameter int unsigned XLEN        = 64,
    parameter type         hartid_t    = logic,
    parameter type         id_t        = logic,
    parameter type         registers_t = logic
) (
    input  logic            clk_i,
    input  logic            rst_ni,
    input  logic            fire_i,
    input  registers_t      registers_i,
    input  opcode_t         opcode_i,
    input  hartid_t         hartid_i,
    input  id_t             id_i,
    input  logic [     4:0] rd_i,
    output logic [XLEN-1:0] result_o,
    output hartid_t         hartid_o,
    output id_t             id_o,
    output logic [     4:0] rd_o,
    output logic            valid_o,
    output logic            we_o
);

  if (XLEN != 64) begin : gen_xlen_check
    $error("edge_alu: dot8 empaqueta 8 bytes por registro, requiere XLEN = 64");
  end

  // ------------------------------------------------------------------ dot8
  function automatic logic signed [19:0] dot8(input logic [63:0] a_u8, input logic [63:0] w_s8);
    logic signed [19:0] s;
    s = '0;
    for (int i = 0; i < 8; i++) begin
      s += $signed({1'b0, a_u8[8*i+:8]}) * $signed(w_s8[8*i+:8]);
    end
    return s;
  endfunction

  // ------------------------------------------------------------------ requant
  function automatic logic [7:0] requant(input logic [63:0] rs1, input logic [63:0] rs2);
    logic signed [31:0] acc;
    logic        [15:0] m;
    logic        [ 5:0] sh;
    logic signed [63:0] x, t;
    acc = $signed(rs1[31:0]);
    m   = rs2[15:0];
    sh  = rs2[21:16];
    x   = 64'(acc) * $signed({1'b0, m});             // |x| < 2^47
    if (sh != 0) x += 64'sd1 <<< (sh - 6'd1);        // redondeo
    if (x < 0) return 8'd0;                          // ReLU
    t = x >>> sh;
    return (t > 64'sd255) ? 8'd255 : t[7:0];
  endfunction

  logic [XLEN-1:0] result_n;
  always_comb begin
    unique case (opcode_i)
      DOT8:    result_n = XLEN'(signed'(dot8(registers_i[0], registers_i[1])));
      REQUANT: result_n = XLEN'(requant(registers_i[0], registers_i[1]));
      default: result_n = '0;
    endcase
  end

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      valid_o  <= 1'b0;
      result_o <= '0;
      hartid_o <= '0;
      id_o     <= '0;
      rd_o     <= '0;
      we_o     <= 1'b0;
    end else begin
      valid_o <= fire_i && (opcode_i != ILLEGAL);
      if (fire_i) begin
        result_o <= result_n;
        hartid_o <= hartid_i;
        id_o     <= id_i;
        rd_o     <= rd_i;
        we_o     <= opcode_i != ILLEGAL;
      end
    end
  end

endmodule
