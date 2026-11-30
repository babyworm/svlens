module t_w120(input logic a, output logic y);
  logic spare;          // declared, never set or read
  assign y = a;
endmodule
