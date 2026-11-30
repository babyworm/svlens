module top(input logic clk);
  initial begin
    fork : f_wait
      @(posedge clk);
      #10;
    join_any
    disable f_wait;
  end
endmodule
