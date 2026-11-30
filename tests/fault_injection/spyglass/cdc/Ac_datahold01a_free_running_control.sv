module top (
  input logic clk_a, clk_b, rst_n, offer,
  output logic [3:0] captured
);
  logic [3:0] payload;
  logic ready_a, ready_meta, ready_sync;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) payload <= 4'd0;
    else payload <= payload + 5'd16;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) ready_a <= 1'b0;
    else ready_a <= offer;
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) {ready_sync, ready_meta} <= '0;
    else {ready_sync, ready_meta} <= {ready_meta, ready_a};
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) captured <= '0;
    else if (ready_sync) captured <= payload;
endmodule
