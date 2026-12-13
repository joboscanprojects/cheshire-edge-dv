// cheshire-edge-dv · P3 · ALU del coprocesador edge_cvxif
//
// dot8   : 8 MAC uint8 x int8 por instruccion (8 multiplicadores 9x8 + arbol de sumas, 20 bits)
// requant: (acc*M + 2^(sh-1)) >>> sh, clamp 0..255; aritmetica identica a rq() de eyenet.c
//          y a requant_fixed() de golden_eyenet.py
//
// Latencia: 3 ciclos (segmentada), una instruccion por ciclo.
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

  // Segmentada en 3 etapas para no alargar el camino que viene del CVA6:
  //   A: registra operandos, opcode e identificadores (corta el camino desde issue/register)
  //   B: dot8 -> 8 productos sumados por parejas (4 sumas parciales)
  //      requant -> x = acc*M + 2^(sh-1)  (multiplicador 32x17 + suma de 64 bits)
  //   C: dot8 -> suma final; requant -> ReLU, desplazamiento aritmetico y saturacion
  // Latencia 3 ciclos, una instruccion por ciclo, resultados en orden.

  typedef struct packed {
    logic       valid;
    opcode_t    op;
    hartid_t    hartid;
    id_t        id;
    logic [4:0] rd;
  } meta_t;

  meta_t meta_a, meta_b, meta_c;

  // ------------------------------------------------------------------ etapa A
  logic [63:0] rs1_a, rs2_a;
  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      meta_a <= '0;
      rs1_a  <= '0;
      rs2_a  <= '0;
    end else begin
      meta_a.valid <= fire_i && (opcode_i != ILLEGAL);
      if (fire_i) begin
        meta_a.op     <= opcode_i;
        meta_a.hartid <= hartid_i;
        meta_a.id     <= id_i;
        meta_a.rd     <= rd_i;
        rs1_a         <= registers_i[0];
        rs2_a         <= registers_i[1];
      end
    end
  end

  // ------------------------------------------------------------------ etapa B
  logic signed [17:0] pair_n[4];
  logic signed [63:0] x_n;
  logic        [ 5:0] sh_a;
  always_comb begin
    for (int k = 0; k < 4; k++) begin
      pair_n[k] = 18'($signed({1'b0, rs1_a[16*k+:8]})   * $signed(rs2_a[16*k+:8]))
                + 18'($signed({1'b0, rs1_a[16*k+8+:8]}) * $signed(rs2_a[16*k+8+:8]));
    end
    sh_a = rs2_a[21:16];
    x_n  = 64'($signed(rs1_a[31:0])) * $signed({1'b0, rs2_a[15:0]});   // |x| < 2^47
    if (sh_a != 0) x_n += 64'sd1 <<< (sh_a - 6'd1);                    // redondeo
  end

  logic signed [17:0] pair_b[4];
  logic signed [63:0] x_b;
  logic        [ 5:0] sh_b;
  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      meta_b <= '0;
      pair_b <= '{default: '0};
      x_b    <= '0;
      sh_b   <= '0;
    end else begin
      meta_b <= meta_a;
      if (meta_a.valid) begin
        pair_b <= pair_n;
        x_b    <= x_n;
        sh_b   <= sh_a;
      end
    end
  end

  // ------------------------------------------------------------------ etapa C
  logic [XLEN-1:0] result_n;
  logic signed [19:0] dot_n;
  logic signed [63:0] t_n;
  logic        [ 7:0] rq_n;
  always_comb begin
    dot_n = 20'(pair_b[0]) + 20'(pair_b[1]) + 20'(pair_b[2]) + 20'(pair_b[3]);
    t_n   = x_b >>> sh_b;
    rq_n  = (x_b < 0) ? 8'd0 : (t_n > 64'sd255) ? 8'd255 : t_n[7:0];   // ReLU + saturacion
    unique case (meta_b.op)
      DOT8:    result_n = XLEN'(signed'(dot_n));
      REQUANT: result_n = XLEN'(rq_n);
      default: result_n = '0;
    endcase
  end

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      meta_c   <= '0;
      result_o <= '0;
    end else begin
      meta_c <= meta_b;
      if (meta_b.valid) result_o <= result_n;
    end
  end

  assign valid_o  = meta_c.valid;
  assign we_o     = meta_c.valid;
  assign hartid_o = meta_c.hartid;
  assign id_o     = meta_c.id;
  assign rd_o     = meta_c.rd;

endmodule
