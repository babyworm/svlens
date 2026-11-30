module top(input logic [1:0] s, output logic [3:0] y);
  always_comb begin
    case (s)
      2'b00: y = 4'h1;
      2'b01: y = 4'h2;
      3'b100: y = 4'h4;
      default: y = 4'h0;
    endcase
  end
endmodule
