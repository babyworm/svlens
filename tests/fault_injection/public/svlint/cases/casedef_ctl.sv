module sub(input logic [1:0] s, input logic [3:0] d, output logic y);
  always_comb begin
    case (s)
      2'd0: y = d[0];
      2'd1: y = d[1];
      2'd2: y = d[2];
      default: y = d[3];
    endcase
  end
endmodule
module top(input logic [1:0] s, input logic [3:0] d, output logic y);
  sub u_sub(.s(s), .d(d), .y(y));
endmodule
