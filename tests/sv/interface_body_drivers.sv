interface body_bus;
  logic [7:0] a, masked, sum, transformed, undriven;
  wire [7:0] copied;
  assign copied = a;
  assign masked = a ^ 8'h5a;
  always_comb sum = copied + 8'd1;
  modport prod(output a);
  modport cons(input a, copied, masked, sum, transformed, undriven);
  modport extra(output copied);
  modport transform(input a, output transformed);
endinterface

module body_producer(body_bus.prod p, input logic [7:0] din);
  assign p.a = din;
endmodule

module copy_driver(body_bus.extra p, input logic [7:0] din);
  assign p.copied = din;
endmodule

module body_transform(body_bus.transform t);
  assign t.transformed = ~t.a;
endmodule

module body_consumer(body_bus.cons c, output logic [7:0] dout);
  assign dout = c.a | c.copied | c.masked | c.sum | c.transformed | c.undriven;
endmodule

module whole_producer(body_bus p, input logic [7:0] din);
  assign p.a = din;
endmodule

module whole_consumer(body_bus c, output logic [7:0] dout);
  assign dout = c.masked | c.sum | c.undriven;
endmodule

module interface_body_drivers(input logic [7:0] din, output logic [7:0] dout, other);
  body_bus bus(), second();
  body_producer u_p(.p(bus), .din(din));
  copy_driver u_extra(bus, din);
  body_transform u_transform(bus);
  logic [7:0] named_mask;
  assign named_mask = ~bus.a;
  op_sink u_named(named_mask);
  body_consumer u_c(.c(bus), .dout(dout));
  whole_producer u_whole(.p(second), .din(din));
  whole_consumer u_other(.c(second), .dout(other));
endmodule

module op_source(input logic [7:0] din, output logic [7:0] a);
  assign a = din;
endmodule

module op_sink(input logic [7:0] b);
endmodule

module op_join(input logic [15:0] words);
endmodule

module standalone_operators(input logic [7:0] din, kin);
  logic [7:0] a, k, identity, masked, inverted, added, shifted, combined, chosen;
  op_source u_p(din, a), u_k(kin, k);
  assign identity = a;
  assign masked = a ^ 8'h5a;
  assign inverted = ~a;
  assign added = a + k;
  assign shifted = a << k;
  assign combined = (a & k) | masked;
  assign chosen = ~(1'b1 ? a : k);
  op_sink u_identity(identity), u_masked(masked), u_inverted(inverted),
          u_added(added), u_shifted(shifted), u_combined(combined), u_chosen(chosen);
  op_join u_rejoin({inverted, shifted});
endmodule
