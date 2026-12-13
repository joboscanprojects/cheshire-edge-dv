// cheshire-edge-dv · P2 · edge_npu: matriz INT8 de 8x8 con las salidas fijas en cada celda
//
// Celda (i, j) = canal de salida o0+i, pixel p0+j. En cada ciclo con en_i:
//   acc[i][j] = (first_i ? 0 : acc[i][j]) + s8(w_i.b[i]) * u8(x_i.b[j])      (producto exterior)
// w_i = 8 pesos w[c][o0..o0+7], x_i = 8 activaciones x[c][p0..p0+7] (una palabra de 64 bits cada uno).
//
// Dos bancos: snap_i copia los acumuladores (con el ultimo beat ya sumado) al banco de lectura, y
// la fila rd_row_i del banco de lectura sale combinacional por row_o. Asi se recuantiza un bloque
// mientras se calcula el siguiente. snap_i puede llegar en el mismo ciclo que el ultimo en_i: la
// copia incluye ese beat.
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module npu_array #(
    parameter int unsigned N    = 8,
    parameter int unsigned AccW = 32
) (
    input  logic                           clk_i,
    input  logic                           rst_ni,
    input  logic                           en_i,
    input  logic                           first_i,
    input  logic [         N*8-1:0]        x_i,       // u8 x N (pixeles)
    input  logic [         N*8-1:0]        w_i,       // s8 x N (canales de salida)
    input  logic                           snap_i,
    input  logic [$clog2(N)-1:0]           rd_row_i,
    output logic [         N-1:0][AccW-1:0] row_o     // N acumuladores de la fila rd_row_i
);

  logic signed [AccW-1:0] acc[N][N];
  logic signed [AccW-1:0] shadow[N][N];

  // valor de cada acumulador tras el beat de este ciclo (para poder copiar en el mismo ciclo)
  logic signed [AccW-1:0] acc_n[N][N];
  always_comb begin
    for (int i = 0; i < N; i++)
      for (int j = 0; j < N; j++) begin
        acc_n[i][j] = acc[i][j];
        if (en_i)
          acc_n[i][j] = (first_i ? '0 : acc[i][j])
                      + AccW'($signed(w_i[8*i+:8]) * $signed({1'b0, x_i[8*j+:8]}));
      end
  end

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) begin
          acc[i][j]    <= '0;
          shadow[i][j] <= '0;
        end
    end else begin
      for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) begin
          acc[i][j] <= acc_n[i][j];
          if (snap_i) shadow[i][j] <= acc_n[i][j];
        end
    end
  end

  always_comb
    for (int j = 0; j < N; j++) row_o[j] = shadow[rd_row_i][j];

endmodule
