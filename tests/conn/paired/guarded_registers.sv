module tx(input wire clk, rst_n, input wire [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q <= '0;
    else q <= d;
  end
endmodule
module top(input wire clk, rst_n, input wire [3:0] a, b, output wire [3:0] shared, left, right);
  tx p(clk, rst_n, a, shared), r(clk, rst_n, b, shared);
  tx u(clk, rst_n, a, left), v(clk, rst_n, b, right);
endmodule
