module top(input logic clk, input logic [3:0] a, output logic [3:0] y, output logic [3:0] g_out);
  logic [3:0] g;
  function automatic logic [3:0] f(input logic [3:0] x);
    return ~x;
  endfunction
  always @(posedge clk) begin
    g <= a;
    y <= f(a);
  end
  assign g_out = g;
endmodule
