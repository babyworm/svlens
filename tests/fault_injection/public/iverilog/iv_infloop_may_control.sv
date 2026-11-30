module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  always begin
    if (i[0]) #1 o = i;
    else #1 o = 4'h0;
  end
endmodule
