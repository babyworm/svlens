`define SIG_NAME(x) `"sig_``x`"
module top(input logic a, output logic y);
  assign y = a;
  initial $display(`SIG_NAME(a));
endmodule
