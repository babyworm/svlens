module top(input logic [3:0] a, output logic [7:0] y);
  function automatic logic [7:0] inv8(input logic [7:0] x);
    return ~x;
  endfunction
  assign y = inv8({4'b0, a});
endmodule
