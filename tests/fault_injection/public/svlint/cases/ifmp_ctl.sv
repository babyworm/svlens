interface bus_if;
  logic req;
  logic ack;
  modport mst(output req, input ack);
  modport slv(input req, output ack);
endinterface
module slvm(bus_if.slv b);
  assign b.ack = b.req;
endmodule
module mstm(bus_if.mst b, input logic go);
  assign b.req = go;
endmodule
module top(input logic go, output logic ack);
  bus_if u_if();
  mstm u_m(.b(u_if), .go(go));
  slvm u_s(.b(u_if));
  assign ack = u_if.ack;
endmodule
