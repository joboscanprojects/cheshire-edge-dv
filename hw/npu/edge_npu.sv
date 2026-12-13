// cheshire-edge-dv · P2 · edge_npu: acelerador desacoplado de capas 1x1 (GEMM INT8 + recuantizacion)
//
//   y[o][p] = requant(b[o] + sum_c w[o][c] * x[c][p], M[o], sh[o])      x, y en CHW; o < O, c < C, p < P
//
// Un trabajo = una capa completa: el DMA carga X, W y los parametros en BRAM locales, la matriz 8x8
// recorre los bloques de 8 salidas x 8 pixeles (C ciclos por bloque, un producto exterior por ciclo),
// la recuantizacion vacia cada bloque en la BRAM de salida mientras se calcula el siguiente, y el DMA
// escribe Y. La CPU solo escribe registros y espera (STATUS.busy o interrupcion).
//
// Formatos en memoria (los prepara el driver):
//   X  uint8 [C][P]                      P multiplo de 8, C*P/8 <= 4096
//   W  int8  [C][O8]   (traspuesta)      O8 = O redondeado a 8 (relleno con ceros), C*O8/8 <= 512
//   PR 64 b  [O8]      {sh[53:48], M[47:32], b[31:0]}
//   Y  uint8 [O][P]   o, con MODE.int32, int32 [O][P] = b + sum (sin recuantizar)
//
// Registros (32 bits): 0x00 CTRL {irq_en, start}, 0x04 STATUS {err, done, busy} (done: W1C),
// 0x08 X_ADDR, 0x0C W_ADDR, 0x10 P_ADDR, 0x14 Y_ADDR, 0x18 DIMS0 {O[15:8], C[7:0]}, 0x1C DIMS1 {P},
// 0x20 MODE {int32}, 0x24 CYCLES (ultimo trabajo), 0x28 VERSION.
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module edge_npu #(
    parameter int unsigned AW = 48,
    parameter int unsigned IW = 2
) (
    input  logic          clk_i,
    input  logic          rst_ni,
    // ---- bus de registros (register_interface de PULP, aplanado)
    input  logic [  31:0] reg_addr_i,
    input  logic          reg_write_i,
    input  logic [  31:0] reg_wdata_i,
    input  logic [   3:0] reg_wstrb_i,
    input  logic          reg_valid_i,
    output logic [  31:0] reg_rdata_o,
    output logic          reg_error_o,
    output logic          reg_ready_o,
    output logic          irq_o,
    // ---- AXI4 gestor (ver npu_dma)
    output logic [IW-1:0] m_axi_arid,   output logic [AW-1:0] m_axi_araddr, output logic [7:0] m_axi_arlen,
    output logic [   2:0] m_axi_arsize, output logic [   1:0] m_axi_arburst, output logic m_axi_arlock,
    output logic [   3:0] m_axi_arcache, output logic [2:0] m_axi_arprot, output logic [3:0] m_axi_arqos,
    output logic          m_axi_arvalid, input logic m_axi_arready,
    input  logic [IW-1:0] m_axi_rid, input logic [63:0] m_axi_rdata, input logic [1:0] m_axi_rresp,
    input  logic          m_axi_rlast, input logic m_axi_rvalid, output logic m_axi_rready,
    output logic [IW-1:0] m_axi_awid,   output logic [AW-1:0] m_axi_awaddr, output logic [7:0] m_axi_awlen,
    output logic [   2:0] m_axi_awsize, output logic [   1:0] m_axi_awburst, output logic m_axi_awlock,
    output logic [   3:0] m_axi_awcache, output logic [2:0] m_axi_awprot, output logic [3:0] m_axi_awqos,
    output logic          m_axi_awvalid, input logic m_axi_awready,
    output logic [  63:0] m_axi_wdata, output logic [7:0] m_axi_wstrb, output logic m_axi_wlast,
    output logic          m_axi_wvalid, input logic m_axi_wready,
    input  logic [IW-1:0] m_axi_bid, input logic [1:0] m_axi_bresp, input logic m_axi_bvalid,
    output logic          m_axi_bready
);

  localparam logic [31:0] Version = 32'h4E50_0001;   // "NP", v1
  localparam int unsigned WBase = 4096, PBase = 4608; // mapa local del DMA: X | W | PR

  // ===================================================================== registros
  logic [31:0] x_addr_q, w_addr_q, p_addr_q, y_addr_q, cycles_q;
  logic [ 7:0] c_q, o_q;
  logic [15:0] p_q;
  logic        int32_q, irq_en_q, busy, done_q, err_q, start;

  assign reg_ready_o = 1'b1;
  assign reg_error_o = 1'b0;
  assign irq_o       = done_q & irq_en_q;

  always_comb begin
    unique case (reg_addr_i[7:0])
      8'h00:   reg_rdata_o = {30'd0, irq_en_q, 1'b0};
      8'h04:   reg_rdata_o = {29'd0, err_q, done_q, busy};
      8'h08:   reg_rdata_o = x_addr_q;
      8'h0C:   reg_rdata_o = w_addr_q;
      8'h10:   reg_rdata_o = p_addr_q;
      8'h14:   reg_rdata_o = y_addr_q;
      8'h18:   reg_rdata_o = {16'd0, o_q, c_q};
      8'h1C:   reg_rdata_o = {16'd0, p_q};
      8'h20:   reg_rdata_o = {31'd0, int32_q};
      8'h24:   reg_rdata_o = cycles_q;
      8'h28:   reg_rdata_o = Version;
      default: reg_rdata_o = 32'd0;
    endcase
  end

  logic wr_reg;
  assign wr_reg = reg_valid_i && reg_write_i;
  assign start  = wr_reg && (reg_addr_i[7:0] == 8'h00) && reg_wdata_i[0] && !busy;

  // ===================================================================== DMA y BRAM locales
  logic        dma_rd_start, dma_rd_busy, dma_rd_done, dma_wr_start, dma_wr_busy, dma_wr_done, dma_err;
  logic [31:0] dma_rd_addr;
  logic [15:0] dma_rd_beats, dma_wr_beats;
  logic [12:0] dma_rd_lbase;
  logic        lwe, lre;
  logic [12:0] lwaddr, lraddr;
  logic [63:0] lwdata, lrdata;

  npu_dma #(.AW(AW), .IW(IW), .LAW(12)) i_dma (
      .clk_i, .rst_ni,
      .rd_start_i(dma_rd_start), .rd_addr_i(AW'(dma_rd_addr)), .rd_rows_i(16'd1),
      .rd_row_beats_i(dma_rd_beats), .rd_stride_i('0), .rd_lbase_i(dma_rd_lbase),
      .rd_busy_o(dma_rd_busy), .rd_done_o(dma_rd_done),
      .lwe_o(lwe), .lwaddr_o(lwaddr), .lwdata_o(lwdata),
      .wr_start_i(dma_wr_start), .wr_addr_i(AW'(y_addr_q)), .wr_rows_i(16'd1),
      .wr_row_beats_i(dma_wr_beats), .wr_stride_i('0), .wr_lbase_i(13'd0),
      .wr_busy_o(dma_wr_busy), .wr_done_o(dma_wr_done),
      .lre_o(lre), .lraddr_o(lraddr), .lrdata_i(lrdata), .err_o(dma_err),
      .m_axi_arid, .m_axi_araddr, .m_axi_arlen, .m_axi_arsize, .m_axi_arburst, .m_axi_arlock,
      .m_axi_arcache, .m_axi_arprot, .m_axi_arqos, .m_axi_arvalid, .m_axi_arready,
      .m_axi_rid, .m_axi_rdata, .m_axi_rresp, .m_axi_rlast, .m_axi_rvalid, .m_axi_rready,
      .m_axi_awid, .m_axi_awaddr, .m_axi_awlen, .m_axi_awsize, .m_axi_awburst, .m_axi_awlock,
      .m_axi_awcache, .m_axi_awprot, .m_axi_awqos, .m_axi_awvalid, .m_axi_awready,
      .m_axi_wdata, .m_axi_wstrb, .m_axi_wlast, .m_axi_wvalid, .m_axi_wready,
      .m_axi_bid, .m_axi_bresp, .m_axi_bvalid, .m_axi_bready
  );

  // BRAM de doble puerto (escritura del DMA / lectura del calculo), lectura con latencia 1
  logic [63:0] xbuf[4096], wbuf[512], pbuf[64], ybuf[4096];
  logic [11:0] x_ra, y_wa;
  logic [ 8:0] w_ra;
  logic [ 5:0] p_ra;
  logic [63:0] x_rd, w_rd, p_rd, y_wd;
  logic        y_we;

  always_ff @(posedge clk_i) begin
    if (lwe && lwaddr < 13'(WBase))                       xbuf[lwaddr[11:0]] <= lwdata;
    if (lwe && lwaddr >= 13'(WBase) && lwaddr < 13'(PBase)) wbuf[9'(lwaddr - 13'(WBase))] <= lwdata;
    if (lwe && lwaddr >= 13'(PBase))                      pbuf[6'(lwaddr - 13'(PBase))] <= lwdata;
    x_rd <= xbuf[x_ra];
    w_rd <= wbuf[w_ra];
    p_rd <= pbuf[p_ra];
    if (y_we) ybuf[y_wa] <= y_wd;
    if (lre)  lrdata <= ybuf[lraddr[11:0]];
  end

  // ===================================================================== control
  typedef enum logic [2:0] {S_IDLE, S_LD_X, S_LD_W, S_LD_P, S_COMP, S_FLUSH, S_ST_Y} state_e;
  state_e st;
  logic   issued;                       // el arranque del DMA de esta fase ya se dio

  logic [12:0] pt_n, ot_n;               // numero de bloques de pixeles (P/8) y de salidas (O8/8)
  assign pt_n = 13'(p_q >> 3);
  assign ot_n = 13'((o_q + 8'd7) >> 3);

  // ---- recorrido de bloques (etapa 0: direcciones de lectura)
  logic [ 7:0] c_cnt;
  logic [12:0] pt_cnt, ot_cnt;
  logic        comp_act, last_beat, stall;
  logic        drain_busy;
  assign last_beat = (c_cnt == c_q - 8'd1);
  // no copiar el banco mientras se vacia el anterior (ni en el ciclo en que se acaba de copiar)
  assign stall     = last_beat && (drain_busy || snap1);
  assign x_ra      = 12'(c_cnt * pt_n + pt_cnt);
  assign w_ra      = 9'(c_cnt * ot_n + ot_cnt);

  // etapa 1: la matriz recibe los datos leidos
  logic        en1, first1, snap1;
  logic [12:0] snap_ot1, snap_pt1;
  logic [ 2:0] rd_row;
  logic [7:0][31:0] row;

  npu_array #(.N(8), .AccW(32)) i_array (
      .clk_i, .rst_ni, .en_i(en1), .first_i(first1), .x_i(x_rd), .w_i(w_rd),
      .snap_i(snap1), .rd_row_i(rd_row), .row_o(row)
  );

  // ---- vaciado de un bloque: 8 filas (1 ciclo por fila en uint8, 4 en int32)
  logic [12:0] d_ot, d_pt;
  logic [ 3:0] d_row;                    // fila que se pide a PBUF (0..7; 8 = fin)
  logic [ 1:0] d_sub;
  logic        d_req1;                   // los datos de PBUF de la fila llegan este ciclo
  logic [ 2:0] d_row1;
  logic [12:0] d_o1, d_pt1;
  assign drain_busy = (d_row != 4'd8) || d_req1;
  assign p_ra       = 6'(d_ot * 8 + 13'(d_row[2:0]));
  assign rd_row     = d_row1;

  logic        rq_v;
  logic [ 7:0] rq_y [8];
  logic [63:0] rq_y64;
  logic [7:0][31:0] rq_sum;
  npu_requant #(.N(8), .AccW(32)) i_requant (
      .clk_i, .rst_ni, .valid_i(d_req1), .acc_i(row), .bias_i(p_rd[31:0]), .m_i(p_rd[47:32]),
      .sh_i(p_rd[53:48]), .valid_o(rq_v), .y_o(rq_y64), .sum_o(rq_sum)
  );

  // metadatos de la fila en la recuantizacion (2 etapas)
  logic [12:0] m_o[2], m_pt[2];
  logic        m_v[2];
  // escritura int32: 4 palabras por fila
  logic [ 2:0] i32_k;                    // 0..3 palabras pendientes; 4 = libre
  logic [7:0][31:0] i32_sum;
  logic [12:0] i32_o, i32_pt;

  logic [12:0] o_n13;
  assign o_n13 = 13'(o_q);

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      x_addr_q <= '0; w_addr_q <= '0; p_addr_q <= '0; y_addr_q <= '0; cycles_q <= '0;
      c_q <= 8'd8; o_q <= 8'd8; p_q <= 16'd8; int32_q <= 1'b0; irq_en_q <= 1'b0;
      busy <= 1'b0; done_q <= 1'b0; err_q <= 1'b0;
      st <= S_IDLE; issued <= 1'b0;
      dma_rd_start <= 1'b0; dma_rd_addr <= '0; dma_rd_beats <= '0; dma_rd_lbase <= '0;
      dma_wr_start <= 1'b0; dma_wr_beats <= '0;
      c_cnt <= '0; pt_cnt <= '0; ot_cnt <= '0; comp_act <= 1'b0;
      en1 <= 1'b0; first1 <= 1'b0; snap1 <= 1'b0; snap_ot1 <= '0; snap_pt1 <= '0;
      d_ot <= '0; d_pt <= '0; d_row <= 4'd8; d_sub <= '0; d_req1 <= 1'b0; d_row1 <= '0;
      d_o1 <= '0; d_pt1 <= '0;
      m_o <= '{default: '0}; m_pt <= '{default: '0}; m_v <= '{default: 1'b0};
      i32_k <= 3'd4; i32_sum <= '0; i32_o <= '0; i32_pt <= '0;
      y_we <= 1'b0; y_wa <= '0; y_wd <= '0;
    end else begin
      // ---------------------------------------------------------- registros
      if (wr_reg && !busy) begin
        unique case (reg_addr_i[7:0])
          8'h08: x_addr_q <= reg_wdata_i;
          8'h0C: w_addr_q <= reg_wdata_i;
          8'h10: p_addr_q <= reg_wdata_i;
          8'h14: y_addr_q <= reg_wdata_i;
          8'h18: begin c_q <= reg_wdata_i[7:0]; o_q <= reg_wdata_i[15:8]; end
          8'h1C: p_q <= reg_wdata_i[15:0];
          8'h20: int32_q <= reg_wdata_i[0];
          default: ;
        endcase
      end
      if (wr_reg && reg_addr_i[7:0] == 8'h00) irq_en_q <= reg_wdata_i[1];
      if (wr_reg && reg_addr_i[7:0] == 8'h04 && reg_wdata_i[1]) done_q <= 1'b0;
      if (busy) cycles_q <= cycles_q + 32'd1;
      if (dma_err) err_q <= 1'b1;

      dma_rd_start <= 1'b0;
      dma_wr_start <= 1'b0;
      y_we         <= 1'b0;

      // ---------------------------------------------------------- fases
      unique case (st)
        S_IDLE: if (start) begin
          busy <= 1'b1; done_q <= 1'b0; err_q <= 1'b0; cycles_q <= '0;
          st <= S_LD_X; issued <= 1'b0;
        end
        S_LD_X: if (!issued) begin
          dma_rd_start <= 1'b1; dma_rd_addr <= x_addr_q; dma_rd_lbase <= 13'd0;
          dma_rd_beats <= 16'(c_q * pt_n); issued <= 1'b1;
        end else if (dma_rd_done) begin st <= S_LD_W; issued <= 1'b0; end
        S_LD_W: if (!issued) begin
          dma_rd_start <= 1'b1; dma_rd_addr <= w_addr_q; dma_rd_lbase <= 13'(WBase);
          dma_rd_beats <= 16'(c_q * ot_n); issued <= 1'b1;
        end else if (dma_rd_done) begin st <= S_LD_P; issued <= 1'b0; end
        S_LD_P: if (!issued) begin
          dma_rd_start <= 1'b1; dma_rd_addr <= p_addr_q; dma_rd_lbase <= 13'(PBase);
          dma_rd_beats <= 16'(ot_n * 8); issued <= 1'b1;
        end else if (dma_rd_done) begin
          st <= S_COMP; comp_act <= 1'b1; c_cnt <= '0; pt_cnt <= '0; ot_cnt <= '0;
        end
        S_COMP: if (!comp_act && !en1 && !drain_busy && !m_v[0] && !m_v[1] && !rq_v && i32_k == 3'd4)
          st <= S_FLUSH;
        S_FLUSH: begin                                   // un ciclo para la ultima escritura en YBUF
          st <= S_ST_Y; issued <= 1'b0;
        end
        S_ST_Y: if (!issued) begin
          dma_wr_start <= 1'b1;
          dma_wr_beats <= int32_q ? 16'(o_n13 * pt_n * 4) : 16'(o_n13 * pt_n);
          issued <= 1'b1;
        end else if (dma_wr_done) begin
          st <= S_IDLE; busy <= 1'b0; done_q <= 1'b1;
        end
        default: st <= S_IDLE;
      endcase

      // ---------------------------------------------------------- recorrido (etapa 0 -> 1)
      en1    <= comp_act && !stall;
      first1 <= (c_cnt == 8'd0);
      snap1  <= comp_act && !stall && last_beat;
      if (comp_act && !stall) begin
        if (last_beat) begin
          snap_ot1 <= ot_cnt;
          snap_pt1 <= pt_cnt;
          c_cnt <= '0;
          if (pt_cnt == pt_n - 13'd1) begin
            pt_cnt <= '0;
            if (ot_cnt == ot_n - 13'd1) comp_act <= 1'b0;
            else ot_cnt <= ot_cnt + 13'd1;
          end else pt_cnt <= pt_cnt + 13'd1;
        end else c_cnt <= c_cnt + 8'd1;
      end

      // ---------------------------------------------------------- vaciado (tras la copia del banco)
      d_req1 <= 1'b0;
      if (snap1) begin                                 // empieza a vaciar el bloque recien copiado
        d_ot <= snap_ot1; d_pt <= snap_pt1; d_row <= 4'd0; d_sub <= '0;
      end else if (d_row != 4'd8) begin
        if (d_sub == 2'd0) begin                       // pide PBUF de la fila d_row (llega el siguiente ciclo)
          d_req1 <= 1'b1;
          d_row1 <= d_row[2:0];
          d_o1   <= d_ot * 8 + 13'(d_row[2:0]);
          d_pt1  <= d_pt;
        end
        if (!int32_q || d_sub == 2'd3) begin d_row <= d_row + 4'd1; d_sub <= '0; end
        else d_sub <= d_sub + 2'd1;
      end

      // metadatos alineados con la recuantizacion (2 ciclos)
      m_v[0] <= d_req1;    m_o[0] <= d_o1;    m_pt[0] <= d_pt1;
      m_v[1] <= m_v[0];    m_o[1] <= m_o[0];  m_pt[1] <= m_pt[0];

      // ---------------------------------------------------------- escritura en YBUF
      // int32: 4 palabras por fila (va antes para que una fila nueva tenga prioridad sobre el
      // fin de la anterior: la nueva llega justo cuando se escribe la cuarta palabra)
      if (i32_k != 3'd4) begin
        y_we  <= 1'b1;
        y_wa  <= 12'((i32_o * pt_n + i32_pt) * 4 + 13'(i32_k));
        y_wd  <= {i32_sum[2*i32_k+1], i32_sum[2*i32_k]};
        i32_k <= i32_k + 3'd1;
      end
      if (rq_v && m_o[1] < o_n13) begin                // filas de relleno (o >= O) no se escriben
        if (!int32_q) begin
          y_we <= 1'b1;
          y_wa <= 12'(m_o[1] * pt_n + m_pt[1]);
          y_wd <= rq_y64;
        end else begin
          i32_k <= 3'd0; i32_sum <= rq_sum; i32_o <= m_o[1]; i32_pt <= m_pt[1];
        end
      end
    end
  end

endmodule
