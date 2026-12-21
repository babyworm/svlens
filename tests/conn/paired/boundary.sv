module capture(input logic clk_b, rst_n, input logic [7:0] word, input logic valid,
               output logic [7:0] y, output logic parity);
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin y <= '0; parity <= 0; end
    else if (valid) begin y <= word; parity <= ^word; end
endmodule

module top(input logic clk_a, clk_b, rst_n, gate, input logic signed [3:0] sd,
           input logic [11:0] d, output wire [7:0] q0, q1, q2, q3, q4, q5, q6, q7, q8,
           output wire [8:0] parity, output wire flag);
  logic [7:0] launch;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) launch <= 0; else launch <= d[7:0];
  wire [3:0] unbound;
  capture u_signed(clk_b, rst_n, sd, gate, q0, parity[0]);
  capture u_truncate(clk_b, rst_n, d, gate, q1, parity[1]);
  capture u_concat_short(clk_b, rst_n, {d[9:8],launch[3:2]}, gate, q2, parity[2]);
  capture u_small_cast(clk_b, rst_n, 4'(d), gate, q3, parity[3]);
  capture u_sized_cast(clk_b, rst_n, 8'(d), gate, q4, parity[4]);
  capture u_concat_good(clk_b, rst_n, {d[11:8],launch[3:0]}, gate, q5, parity[5]);
  capture u_bus_hole(clk_b, rst_n, {unbound,launch[3:0]}, gate, q6, parity[6]);
  capture u_open_pos_input(clk_b, rst_n, launch, , q7, parity[7]);
  capture u_open_pos_output(clk_b, rst_n, launch, gate, q8, );
  capture u_out_bit(clk_b, rst_n, launch, gate, flag, parity[8]);
endmodule
