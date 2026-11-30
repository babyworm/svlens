module top(input logic [7:0] a, output logic [7:0] y);
  always_comb begin
    y = '0;
    for (int i = 0; i < 8; i++) begin
      y[i] = a[i];
      if (a[i]) i = i + 1;   // loop variable modified in body
    end
  end
endmodule
