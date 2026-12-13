// cheshire-edge-dv · P2 · edge_npu: DMA AXI4 2D (64 bits) entre DRAM y buffers locales
//
// Dos motores independientes que comparten el puerto AXI (lectura: AR/R, escritura: AW/W/B):
//   rd: memoria -> buffer local    rows filas de row_beats palabras, con paso stride (bytes) en memoria;
//                                   en el buffer local van seguidas a partir de lbase
//   wr: buffer local -> memoria    lo mismo en sentido contrario
// Rafagas INCR de hasta 256 beats que no cruzan 4 KB; varias en vuelo (un solo ID, en orden).
// Direcciones y paso alineados a 8 bytes. err se activa con cualquier respuesta distinta de OKAY.
// El buffer local se lee con latencia de 1 ciclo (BRAM).
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module npu_dma #(
    parameter int unsigned AW  = 48,     // direccion AXI
    parameter int unsigned IW  = 2,      // ID AXI
    parameter int unsigned LAW = 12      // direccion del buffer local (palabras de 64 bits)
) (
    input  logic            clk_i,
    input  logic            rst_ni,
    // ---- comando de lectura (memoria -> local)
    input  logic            rd_start_i,
    input  logic [  AW-1:0] rd_addr_i,
    input  logic [    15:0] rd_rows_i,
    input  logic [    15:0] rd_row_beats_i,
    input  logic [  AW-1:0] rd_stride_i,
    input  logic [   LAW:0] rd_lbase_i,
    output logic            rd_busy_o,
    output logic            rd_done_o,      // pulso
    output logic            lwe_o,
    output logic [   LAW:0] lwaddr_o,
    output logic [    63:0] lwdata_o,
    // ---- comando de escritura (local -> memoria)
    input  logic            wr_start_i,
    input  logic [  AW-1:0] wr_addr_i,
    input  logic [    15:0] wr_rows_i,
    input  logic [    15:0] wr_row_beats_i,
    input  logic [  AW-1:0] wr_stride_i,
    input  logic [   LAW:0] wr_lbase_i,
    output logic            wr_busy_o,
    output logic            wr_done_o,      // pulso
    output logic            lre_o,
    output logic [   LAW:0] lraddr_o,
    input  logic [    63:0] lrdata_i,       // valido el ciclo siguiente a lre_o
    output logic            err_o,          // se mantiene hasta el siguiente arranque
    // ---- AXI4 gestor
    output logic [  IW-1:0] m_axi_arid,
    output logic [  AW-1:0] m_axi_araddr,
    output logic [     7:0] m_axi_arlen,
    output logic [     2:0] m_axi_arsize,
    output logic [     1:0] m_axi_arburst,
    output logic            m_axi_arlock,
    output logic [     3:0] m_axi_arcache,
    output logic [     2:0] m_axi_arprot,
    output logic [     3:0] m_axi_arqos,
    output logic            m_axi_arvalid,
    input  logic            m_axi_arready,
    input  logic [  IW-1:0] m_axi_rid,
    input  logic [    63:0] m_axi_rdata,
    input  logic [     1:0] m_axi_rresp,
    input  logic            m_axi_rlast,
    input  logic            m_axi_rvalid,
    output logic            m_axi_rready,
    output logic [  IW-1:0] m_axi_awid,
    output logic [  AW-1:0] m_axi_awaddr,
    output logic [     7:0] m_axi_awlen,
    output logic [     2:0] m_axi_awsize,
    output logic [     1:0] m_axi_awburst,
    output logic            m_axi_awlock,
    output logic [     3:0] m_axi_awcache,
    output logic [     2:0] m_axi_awprot,
    output logic [     3:0] m_axi_awqos,
    output logic            m_axi_awvalid,
    input  logic            m_axi_awready,
    output logic [    63:0] m_axi_wdata,
    output logic [     7:0] m_axi_wstrb,
    output logic            m_axi_wlast,
    output logic            m_axi_wvalid,
    input  logic            m_axi_wready,
    input  logic [  IW-1:0] m_axi_bid,
    input  logic [     1:0] m_axi_bresp,
    input  logic            m_axi_bvalid,
    output logic            m_axi_bready
);

  // beats de la siguiente rafaga: min(resto de la fila, 256, hasta el limite de 4 KB)
  function automatic logic [8:0] burst_beats(input logic [AW-1:0] addr, input logic [15:0] rem);
    logic [9:0]  to4k;
    logic [15:0] b;
    to4k = 10'((13'd4096 - {1'b0, addr[11:0]}) >> 3);
    b = rem;
    if (b > 16'd256) b = 16'd256;
    if (b > {6'd0, to4k}) b = {6'd0, to4k};
    return b[8:0];
  endfunction

  // atributos fijos: rafaga INCR de 8 bytes, normal, sin cache especial
  assign m_axi_arid    = '0;
  assign m_axi_arsize  = 3'd3;
  assign m_axi_arburst = 2'b01;
  assign m_axi_arlock  = 1'b0;
  assign m_axi_arcache = 4'b0010;   // modifiable
  assign m_axi_arprot  = 3'b000;
  assign m_axi_arqos   = '0;
  assign m_axi_awid    = '0;
  assign m_axi_awsize  = 3'd3;
  assign m_axi_awburst = 2'b01;
  assign m_axi_awlock  = 1'b0;
  assign m_axi_awcache = 4'b0010;
  assign m_axi_awprot  = 3'b000;
  assign m_axi_awqos   = '0;
  assign m_axi_wstrb   = 8'hFF;
  assign m_axi_rready  = 1'b1;      // el buffer local acepta una palabra por ciclo
  assign m_axi_bready  = 1'b1;

  logic rd_err, wr_err;
  assign err_o = rd_err | wr_err;

  // ===================================================================== lectura
  logic          ar_act;
  logic [AW-1:0] ar_row, ar_cur, rd_stride_q;
  logic [  15:0] ar_rows_left, ar_beats_left, rd_row_beats_q;
  logic [  23:0] r_total, r_count;
  logic [ LAW:0] r_laddr;
  logic [   8:0] ar_blen;

  assign ar_blen       = burst_beats(ar_cur, ar_beats_left);
  assign m_axi_araddr  = ar_cur;
  assign m_axi_arlen   = 8'(ar_blen - 9'd1);
  assign m_axi_arvalid = ar_act;
  assign rd_busy_o     = ar_act | (r_count != r_total);

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      ar_act <= 1'b0; ar_row <= '0; ar_cur <= '0; rd_stride_q <= '0;
      ar_rows_left <= '0; ar_beats_left <= '0; rd_row_beats_q <= '0;
      r_total <= '0; r_count <= '0; r_laddr <= '0; rd_err <= 1'b0; rd_done_o <= 1'b0;
    end else begin
      rd_done_o <= 1'b0;
      if (rd_start_i && !rd_busy_o) begin
        ar_act         <= (rd_rows_i != 0) && (rd_row_beats_i != 0);
        ar_row         <= rd_addr_i;
        ar_cur         <= rd_addr_i;
        rd_stride_q    <= rd_stride_i;
        ar_rows_left   <= rd_rows_i;
        ar_beats_left  <= rd_row_beats_i;
        rd_row_beats_q <= rd_row_beats_i;
        r_total        <= 24'(rd_rows_i) * 24'(rd_row_beats_i);
        r_count        <= '0;
        r_laddr        <= rd_lbase_i;
        rd_err         <= 1'b0;
        if (rd_rows_i == 0 || rd_row_beats_i == 0) rd_done_o <= 1'b1;
      end else begin
        if (m_axi_arvalid && m_axi_arready) begin
          if (ar_beats_left == 16'(ar_blen)) begin           // fin de la fila
            ar_row        <= ar_row + rd_stride_q;
            ar_cur        <= ar_row + rd_stride_q;
            ar_beats_left <= rd_row_beats_q;
            ar_rows_left  <= ar_rows_left - 16'd1;
            if (ar_rows_left == 16'd1) ar_act <= 1'b0;
          end else begin
            ar_cur        <= ar_cur + (AW'(ar_blen) << 3);
            ar_beats_left <= ar_beats_left - 16'(ar_blen);
          end
        end
        if (m_axi_rvalid) begin
          r_count <= r_count + 24'd1;
          r_laddr <= r_laddr + 1'b1;
          if (m_axi_rresp != 2'b00) rd_err <= 1'b1;
          if (!ar_act && r_count + 24'd1 == r_total) rd_done_o <= 1'b1;
        end
      end
    end
  end

  assign lwe_o    = m_axi_rvalid;
  assign lwaddr_o = r_laddr;
  assign lwdata_o = m_axi_rdata;

  // ===================================================================== escritura
  logic          aw_act;
  logic [AW-1:0] aw_row, aw_cur, wr_stride_q;
  logic [  15:0] aw_rows_left, aw_beats_left, wr_row_beats_q;
  logic [   8:0] aw_blen;
  logic [  23:0] w_total, w_rd_left;          // palabras totales / por leer del buffer local
  logic [  23:0] b_expect, b_count;           // rafagas emitidas / respuestas recibidas
  logic [ LAW:0] w_laddr;

  assign aw_blen       = burst_beats(aw_cur, aw_beats_left);
  assign m_axi_awaddr  = aw_cur;
  assign m_axi_awlen   = 8'(aw_blen - 9'd1);

  // longitudes de las rafagas ya emitidas en AW, para marcar wlast en W (en orden)
  localparam int unsigned LQ = 16;
  logic [8:0] lq[LQ];
  logic [$clog2(LQ)-1:0] lq_wp, lq_rp;
  logic [$clog2(LQ):0] lq_cnt;
  logic lq_push, lq_pop;
  assign m_axi_awvalid = aw_act && (lq_cnt < LQ);

  // datos leidos del buffer local, esperando a salir por W
  localparam int unsigned DQ = 4;
  logic [63:0] dq[DQ];
  logic [$clog2(DQ)-1:0] dq_wp, dq_rp;
  logic [$clog2(DQ):0] dq_cnt;
  logic rd_inflight, dq_pop;
  logic [8:0] w_beat;

  // credito: palabras en la cola + la leida el ciclo anterior (llega este ciclo) < DQ
  assign lre_o    = (w_rd_left != 0) && ((32'(dq_cnt) + 32'(rd_inflight)) < DQ);
  assign lraddr_o = w_laddr;

  assign m_axi_wvalid = (dq_cnt != 0) && (lq_cnt != 0);
  assign m_axi_wdata  = dq[dq_rp];
  assign m_axi_wlast  = m_axi_wvalid && (w_beat == lq[lq_rp] - 9'd1);
  assign dq_pop       = m_axi_wvalid && m_axi_wready;
  assign lq_push      = m_axi_awvalid && m_axi_awready;
  assign lq_pop       = dq_pop && m_axi_wlast;

  assign wr_busy_o = aw_act || (lq_cnt != 0) || (w_rd_left != 0) || (dq_cnt != 0) || rd_inflight
                     || (b_count != b_expect);

  always_ff @(posedge clk_i, negedge rst_ni) begin
    if (!rst_ni) begin
      aw_act <= 1'b0; aw_row <= '0; aw_cur <= '0; wr_stride_q <= '0;
      aw_rows_left <= '0; aw_beats_left <= '0; wr_row_beats_q <= '0;
      w_total <= '0; w_rd_left <= '0; b_expect <= '0; b_count <= '0; w_laddr <= '0;
      lq_wp <= '0; lq_rp <= '0; lq_cnt <= '0;
      dq_wp <= '0; dq_rp <= '0; dq_cnt <= '0; rd_inflight <= 1'b0;
      w_beat <= '0; wr_err <= 1'b0; wr_done_o <= 1'b0;
      for (int i = 0; i < LQ; i++) lq[i] <= '0;
      for (int i = 0; i < DQ; i++) dq[i] <= '0;
    end else begin
      wr_done_o <= 1'b0;
      if (wr_start_i && !wr_busy_o) begin
        aw_act         <= (wr_rows_i != 0) && (wr_row_beats_i != 0);
        aw_row         <= wr_addr_i;
        aw_cur         <= wr_addr_i;
        wr_stride_q    <= wr_stride_i;
        aw_rows_left   <= wr_rows_i;
        aw_beats_left  <= wr_row_beats_i;
        wr_row_beats_q <= wr_row_beats_i;
        w_total        <= 24'(wr_rows_i) * 24'(wr_row_beats_i);
        w_rd_left      <= 24'(wr_rows_i) * 24'(wr_row_beats_i);
        w_laddr        <= wr_lbase_i;
        b_expect       <= '0;
        b_count        <= '0;
        wr_err         <= 1'b0;
        if (wr_rows_i == 0 || wr_row_beats_i == 0) wr_done_o <= 1'b1;
      end else begin
        // ---- AW
        if (lq_push) begin
          lq[lq_wp] <= aw_blen;
          lq_wp     <= lq_wp + 1'b1;
          b_expect  <= b_expect + 24'd1;
          if (aw_beats_left == 16'(aw_blen)) begin
            aw_row        <= aw_row + wr_stride_q;
            aw_cur        <= aw_row + wr_stride_q;
            aw_beats_left <= wr_row_beats_q;
            aw_rows_left  <= aw_rows_left - 16'd1;
            if (aw_rows_left == 16'd1) aw_act <= 1'b0;
          end else begin
            aw_cur        <= aw_cur + (AW'(aw_blen) << 3);
            aw_beats_left <= aw_beats_left - 16'(aw_blen);
          end
        end
        if (lq_pop) lq_rp <= lq_rp + 1'b1;
        lq_cnt <= lq_cnt + lq_push - lq_pop;
        // ---- lectura del buffer local (latencia 1) -> cola de datos
        rd_inflight <= lre_o;
        if (lre_o) begin
          w_laddr   <= w_laddr + 1'b1;
          w_rd_left <= w_rd_left - 24'd1;
        end
        if (rd_inflight) begin
          dq[dq_wp] <= lrdata_i;
          dq_wp     <= dq_wp + 1'b1;
        end
        if (dq_pop) begin
          dq_rp  <= dq_rp + 1'b1;
          w_beat <= m_axi_wlast ? 9'd0 : w_beat + 9'd1;
        end
        dq_cnt <= dq_cnt + rd_inflight - dq_pop;
        // ---- B
        if (m_axi_bvalid) begin
          b_count <= b_count + 24'd1;
          if (m_axi_bresp != 2'b00) wr_err <= 1'b1;
          if (!aw_act && lq_cnt == 0 && b_count + 24'd1 == b_expect) wr_done_o <= 1'b1;
        end
      end
    end
  end

endmodule
