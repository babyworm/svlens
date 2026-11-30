interface xf_if;
  logic [7:0] a;
  logic [7:0] b;
  always_comb b = a + 8'd1;
  modport prod (output a);
  modport cons (input b);
endinterface
module producer(xf_if.prod p, input logic [7:0] din);
  assign p.a = din;
endmodule
module consumer(xf_if.cons c, output logic [7:0] dout);
  assign dout = c.b;
endmodule
module top(input logic [7:0] din, output logic [7:0] dout);
  xf_if bus();
  producer u_p(.p(bus), .din(din));
  consumer u_c(.c(bus), .dout(dout));
endmodule
