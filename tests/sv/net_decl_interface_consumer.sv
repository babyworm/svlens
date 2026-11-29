// A whole-interface consumer reads an interface member through a net
// declaration assignment; the read must bind like the equivalent `assign`.
module net_decl_if_src(output logic [7:0] o);
    assign o = 8'h5A;
endmodule

module net_decl_if_sink(input logic [7:0] i);
endmodule

interface net_decl_if;
    logic [7:0] a;
endinterface

module net_decl_if_consumer(net_decl_if bus);
    wire [7:0] r = bus.a;
    net_decl_if_sink u_s(.i(r));
endmodule

module net_decl_interface_consumer_top;
    net_decl_if u_if();
    net_decl_if_src u_src(.o(u_if.a));
    net_decl_if_consumer u_cons(.bus(u_if));
endmodule
