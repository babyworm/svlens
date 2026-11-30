module t_w502(input logic a, input logic b, output logic y);
  logic t;
  always @(a or b or t) begin
    t = a & b;          // t is in sensitivity list and modified inside block
    y = t | a;
  end
endmodule
