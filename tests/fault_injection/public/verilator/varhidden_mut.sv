module top(input logic a, output logic y);
  function automatic logic f(input logic a_in);
    logic y;
    y = ~a_in;
    return y;
  endfunction
  assign y = f(a);
endmodule
