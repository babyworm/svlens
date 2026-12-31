module select_data(input wire [1:0] sel, input wire [3:0] d, output logic [3:0] q);
  always_comb case (sel)
    2'd0: q = d;
    2'd1: q = 4'd0;
    default: q = ~d;
  endcase
endmodule
module wrap(input wire [1:0] sel, input wire [3:0] d, output wire [3:0] q);
  select_data inner(sel, d, q);
endmodule
module top(input wire clk, input wire [1:0] sel, input wire [3:0] a, b,
           output wire [2:7] clash, output wire [3:0] single);
  wrap p(sel, a, clash[2:5]), r(sel, b, clash[4:7]), u(sel, a, single);
endmodule
