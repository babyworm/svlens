module t_tri(input logic e0, input logic e1, input logic d0, input logic d1, output wire bus);
  assign bus = e0 ? d0 : 1'bz;
  assign bus = e1 ? d1 : 1'bz;   // enables not mutually exclusive -> possible contention
endmodule
