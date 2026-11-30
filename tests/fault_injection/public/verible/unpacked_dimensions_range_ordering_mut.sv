module mem(input logic [1:0] idx, output logic [7:0] y);
  logic [7:0] rom [3:0];
  assign rom[0] = 8'h11;
  assign rom[1] = 8'h22;
  assign rom[2] = 8'h33;
  assign rom[3] = 8'h44;
  assign y = rom[idx];
endmodule
module top(input logic [1:0] idx, output logic [7:0] y);
  mem u_mem(.idx(idx), .y(y));
endmodule
