// cheshire-edge-dv · P2 · edge_npu: recuantizacion de una fila de 8 acumuladores
//
//   y[j] = clamp(((acc[j] + b) * M + 2^(sh-1)) >>> sh, 0, 255)       (sh = 0: sin redondeo)
// Misma aritmetica que rq() en eyenet.c, requant_fixed() en golden_eyenet.py y edge_alu (P3).
// Con int32_i = 1 la salida es acc + b sin recuantizar (ultima capa del detector), y se entrega
// en 4 palabras de 64 bits (2 acumuladores por palabra) en lugar de una.
//
// Segmentada en 2 etapas: (1) acc + b y el producto con M mas el redondeo, (2) desplazamiento,
// ReLU y saturacion. Latencia 2 ciclos, una fila por ciclo.
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module npu_requant #(
    parameter int unsigned N    = 8,
    parameter int unsigned AccW = 32
) (
    input  logic                     clk_i,
    input  logic                     rst_ni,
    input  logic                     valid_i,
    input  logic [N-1:0][AccW-1:0]   acc_i,
    input  logic [          31:0]    bias_i,
    input  logic [          15:0]    m_i,
    input  logic [           5:0]    sh_i,
    output logic                     valid_o,
    output logic [       N*8-1:0]    y_o,       // N bytes uint8 (pixeles p0..p0+N-1)
    output logic [N-1:0][     31:0]  sum_o      // acc + b, para el modo int32
);

  // ---------------------------------------------------------------- etapa 1
  logic signed [63:0] x_q[N];
  logic        [ 5:0] sh_q;
  logic        [31:0] sum_q[N];
  logic               v_q;
  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      v_q  <= 1'b0;
      sh_q <= '0;
      for (int j = 0; j < N; j++) begin
        x_q[j]   <= '0;
        sum_q[j] <= '0;
      end
    end else begin
      v_q <= valid_i;
      if (valid_i) begin
        sh_q <= sh_i;
        for (int j = 0; j < N; j++) begin
          logic signed [31:0] s;
          s = $signed(acc_i[j]) + $signed(bias_i);
          sum_q[j] <= s;
          x_q[j]   <= 64'(s) * $signed({1'b0, m_i})
                    + ((sh_i != 0) ? (64'sd1 <<< (sh_i - 6'd1)) : 64'sd0);
        end
      end
    end
  end

  // ---------------------------------------------------------------- etapa 2
  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      valid_o <= 1'b0;
      y_o     <= '0;
      for (int j = 0; j < N; j++) sum_o[j] <= '0;
    end else begin
      valid_o <= v_q;
      if (v_q)
        for (int j = 0; j < N; j++) begin
          logic signed [63:0] t;
          t = x_q[j] >>> sh_q;
          y_o[8*j+:8] <= (x_q[j] < 0) ? 8'd0 : (t > 64'sd255) ? 8'd255 : t[7:0];
          sum_o[j]    <= sum_q[j];
        end
    end
  end

endmodule
