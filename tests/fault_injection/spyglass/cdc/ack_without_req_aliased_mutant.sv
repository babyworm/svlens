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

module top(input logic clk_a, clk_b, rst_a_n, rst_b_n, start, done,
           output logic req, ack, remote_req);
  always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) req <= 1'b0;
    else if (!req || ack) req <= start;
  wire request_alias = remote_req;
  logic next_ack;
  assign next_ack = ~request_alias | done;
  wire ack_alias = next_ack;
  prim_sync_reqack u_bridge (
    .clk_src_i(clk_a), .rst_src_ni(rst_a_n), .clk_dst_i(clk_b), .rst_dst_ni(rst_b_n),
    .src_req_i(req), .src_ack_o(ack), .dst_req_o(remote_req), .dst_ack_i(ack_alias)
  );
endmodule
