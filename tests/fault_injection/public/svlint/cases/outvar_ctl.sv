module sub(input var logic a, input var logic b, output var logic y);
  assign y = a & b;
endmodule
module top(input var logic a, input var logic b, output var logic y);
  sub u_sub(.a(a), .b(b), .y(y));
endmodule
