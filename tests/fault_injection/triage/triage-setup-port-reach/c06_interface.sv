interface bus_if; logic v; modport rx(input v); modport tx(output v); endinterface
module leaf(input logic clk, rst_n, bus_if.rx b, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else q <= b.v;
endmodule
module top(input logic clk, rst_n, d, output logic q);
  bus_if bi();
  assign bi.v = d;
  leaf u(.clk, .rst_n, .b(bi), .q);
endmodule
