function automatic logic [7:0] fill_lane(int index);
  logic [7:0] result = '0;
  result[index +: 2] = 2'b11;
  return result;
endfunction

// A local model of the two-clock request/acknowledgement interface.
module prim_sync_reqack #(parameter bit EnReqStabA = 1) (
  input logic clk_src_i, rst_src_ni, clk_dst_i, rst_dst_ni, src_req_i, dst_ack_i,
  output logic src_ack_o, dst_req_o
);
  logic req_meta, ack_meta;
  always_ff @(posedge clk_dst_i or negedge rst_dst_ni)
    if (!rst_dst_ni) {dst_req_o, req_meta} <= '0;
    else {dst_req_o, req_meta} <= {req_meta, src_req_i};
  always_ff @(posedge clk_src_i or negedge rst_src_ni)
    if (!rst_src_ni) {src_ack_o, ack_meta} <= '0;
    else {src_ack_o, ack_meta} <= {ack_meta, dst_ack_i};
endmodule

module prim_sync_reqack_data #(
  parameter int unsigned Width = 4,
  parameter bit DataSrc2Dst = 1, DataReg = 0, EnReqStabA = 1
) (
  input logic clk_src_i, rst_src_ni, clk_dst_i, rst_dst_ni, src_req_i, dst_ack_i,
  output logic src_ack_o, dst_req_o,
  input logic [Width-1:0] data_i,
  output logic [Width-1:0] data_o
);
  prim_sync_reqack #(.EnReqStabA(EnReqStabA)) u_proto (.*);
  assign data_o = data_i;
endmodule

module top(input logic clk_a, clk_b, rst_a_n, rst_b_n, start, done,
           output logic req, ack, remote_req,
           output logic [3:0] data_q, data, output logic [7:0] lane);
  always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) req <= 1'b0;
    else if (!req || ack) req <= start;
  always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) data_q <= 4'd0;
    else if (!req && !start) data_q <= data_q + 4'd8;

  assign lane = fill_lane(int'(start) * 2);
  wire [3:0] payload_wire = data_q;
  wire [3:0] payload_alias;
  assign payload_alias = payload_wire;
  prim_sync_reqack_data u_bridge (
    .clk_src_i(clk_a), .rst_src_ni(rst_a_n), .clk_dst_i(clk_b), .rst_dst_ni(rst_b_n),
    .src_req_i(req), .src_ack_o(ack), .dst_req_o(remote_req), .dst_ack_i(remote_req & done),
    .data_i(payload_alias), .data_o(data)
  );
endmodule
