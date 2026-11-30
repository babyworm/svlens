module top(input logic a, output logic y);
  function automatic logic f(input logic a_in);
    logic r;
    r = ~a_in;
    return r;
  endfunction
  assign y = f(a);
endmodule
