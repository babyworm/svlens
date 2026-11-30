module leaf({x, y}, z);
  input logic x, y;
  output logic z;
  assign z = x & y;
endmodule
module top(input logic [1:0] d, output logic q);
  leaf u0(.z(q));
endmodule
