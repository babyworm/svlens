module top(input logic s, a, b, output logic x, y);
  always @* begin
    if (s) begin x = a; y = b; end
    else   begin x = b; y = a; end
  end
endmodule
