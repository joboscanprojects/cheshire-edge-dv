// cheshire-edge-dv · P2 · edge_npu con los tipos de Cheshire: AXI (axi_req_t / axi_rsp_t de PULP)
// y register_interface (reg_req_t / reg_rsp_t). Solo conecta campos: toda la logica esta en edge_npu.
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

module edge_npu_cheshire #(
    parameter int unsigned AxiAddrWidth = 48,
    parameter int unsigned AxiIdWidth   = 2,
    parameter type         axi_req_t    = logic,
    parameter type         axi_rsp_t    = logic,
    parameter type         reg_req_t    = logic,
    parameter type         reg_rsp_t    = logic
) (
    input  logic     clk_i,
    input  logic     rst_ni,
    input  reg_req_t reg_req_i,
    output reg_rsp_t reg_rsp_o,
    output axi_req_t axi_req_o,
    input  axi_rsp_t axi_rsp_i,
    output logic     irq_o
);

  localparam int unsigned AW = AxiAddrWidth, IW = AxiIdWidth;

  logic [IW-1:0] arid, awid;
  logic [AW-1:0] araddr, awaddr;
  logic [   7:0] arlen, awlen;
  logic [   2:0] arsize, awsize, arprot, awprot;
  logic [   1:0] arburst, awburst;
  logic          arlock, awlock, arvalid, awvalid, rready, wvalid, wlast, bready;
  logic [   3:0] arcache, awcache, arqos, awqos;
  logic [  63:0] wdata;
  logic [   7:0] wstrb;
  logic [  31:0] rdata;
  logic          rerror, rready_reg;

  edge_npu #(.AW(AW), .IW(IW)) i_npu (
      .clk_i, .rst_ni,
      .reg_addr_i (32'(reg_req_i.addr)),
      .reg_write_i(reg_req_i.write),
      .reg_wdata_i(32'(reg_req_i.wdata)),
      .reg_wstrb_i(4'(reg_req_i.wstrb)),
      .reg_valid_i(reg_req_i.valid),
      .reg_rdata_o(rdata),
      .reg_error_o(rerror),
      .reg_ready_o(rready_reg),
      .irq_o,
      .m_axi_arid(arid), .m_axi_araddr(araddr), .m_axi_arlen(arlen), .m_axi_arsize(arsize),
      .m_axi_arburst(arburst), .m_axi_arlock(arlock), .m_axi_arcache(arcache), .m_axi_arprot(arprot),
      .m_axi_arqos(arqos), .m_axi_arvalid(arvalid), .m_axi_arready(axi_rsp_i.ar_ready),
      .m_axi_rid(IW'(axi_rsp_i.r.id)), .m_axi_rdata(axi_rsp_i.r.data), .m_axi_rresp(axi_rsp_i.r.resp),
      .m_axi_rlast(axi_rsp_i.r.last), .m_axi_rvalid(axi_rsp_i.r_valid), .m_axi_rready(rready),
      .m_axi_awid(awid), .m_axi_awaddr(awaddr), .m_axi_awlen(awlen), .m_axi_awsize(awsize),
      .m_axi_awburst(awburst), .m_axi_awlock(awlock), .m_axi_awcache(awcache), .m_axi_awprot(awprot),
      .m_axi_awqos(awqos), .m_axi_awvalid(awvalid), .m_axi_awready(axi_rsp_i.aw_ready),
      .m_axi_wdata(wdata), .m_axi_wstrb(wstrb), .m_axi_wlast(wlast), .m_axi_wvalid(wvalid),
      .m_axi_wready(axi_rsp_i.w_ready),
      .m_axi_bid(IW'(axi_rsp_i.b.id)), .m_axi_bresp(axi_rsp_i.b.resp), .m_axi_bvalid(axi_rsp_i.b_valid),
      .m_axi_bready(bready)
  );

  always_comb begin
    reg_rsp_o       = '0;
    reg_rsp_o.rdata = rdata;
    reg_rsp_o.error = rerror;
    reg_rsp_o.ready = rready_reg;

    axi_req_o          = '0;            // region, atop, user y demas campos sin usar a cero
    axi_req_o.ar.id    = arid;    axi_req_o.ar.addr  = araddr;  axi_req_o.ar.len   = arlen;
    axi_req_o.ar.size  = arsize;  axi_req_o.ar.burst = arburst; axi_req_o.ar.lock  = arlock;
    axi_req_o.ar.cache = arcache; axi_req_o.ar.prot  = arprot;  axi_req_o.ar.qos   = arqos;
    axi_req_o.ar_valid = arvalid;
    axi_req_o.r_ready  = rready;
    axi_req_o.aw.id    = awid;    axi_req_o.aw.addr  = awaddr;  axi_req_o.aw.len   = awlen;
    axi_req_o.aw.size  = awsize;  axi_req_o.aw.burst = awburst; axi_req_o.aw.lock  = awlock;
    axi_req_o.aw.cache = awcache; axi_req_o.aw.prot  = awprot;  axi_req_o.aw.qos   = awqos;
    axi_req_o.aw_valid = awvalid;
    axi_req_o.w.data   = wdata;   axi_req_o.w.strb   = wstrb;   axi_req_o.w.last   = wlast;
    axi_req_o.w_valid  = wvalid;
    axi_req_o.b_ready  = bready;
  end

endmodule
