module t_w541(input logic en, input logic d, output wire y);
  assign y = en ? d : 1'bz;   // tristate inferred inside core logic
endmodule
