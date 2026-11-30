module sub #(parameter int W = 4) (input logic [W-1:0] a, output logic [W-1:0] y);
  if (W > 2) begin: g_wide
    localparam int SH = 1;
    assign y = a >> SH;
  end else begin: g_narrow
    assign y = a;
  end
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  sub #(.W(4)) u_sub(.a(a), .y(y));
endmodule
