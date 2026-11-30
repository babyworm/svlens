module sub(input logic [3:0] a, output logic [3:0] y, output logic [3:0] z);
  always_comb begin
    y = '0;
    z = '0;
    for (int i = 0; i < 4; i++) begin
      y[i] = a[i];
      z = a;
    end
  end
endmodule
module top(input logic [3:0] a, output logic [3:0] y, output logic [3:0] z);
  sub u_sub(.a(a), .y(y), .z(z));
endmodule
