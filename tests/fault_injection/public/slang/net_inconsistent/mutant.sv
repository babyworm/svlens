module leaf(input wor a, output logic y);
  assign y = a;
endmodule
module top(input wand d, output logic q);
  leaf u0(.a(d), .y(q));
endmodule
