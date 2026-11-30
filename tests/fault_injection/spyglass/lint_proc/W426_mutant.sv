module top(input logic clk, input logic d, output logic q);
  task automatic do_load(input logic v, output logic o);
    @(posedge clk);
    o = v;
  endtask
  always @(posedge clk) do_load(d, q);
endmodule
