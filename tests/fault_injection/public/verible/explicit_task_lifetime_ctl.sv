module leaf(input logic [7:0] a, output logic [7:0] y);
  task automatic inc(input logic [7:0] v, output logic [7:0] r);
    r = v + 8'd1;
  endtask
  always_comb inc(a, y);
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  leaf u_leaf(.a(a), .y(y));
endmodule
