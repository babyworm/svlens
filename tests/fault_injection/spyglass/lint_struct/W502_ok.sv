module t_w502(input logic a, input logic b, output logic y);
  logic t;
  always @(a or b) begin
    t = a & b;
    y = t | a;
  end
endmodule
