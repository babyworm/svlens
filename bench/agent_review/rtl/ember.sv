module ember_rx(input logic [0:7] wire_data, output logic [0:7] record);
    assign record = wire_data;
endmodule

module ember_tag(input logic [0:2] code, output logic [2:0] field);
    assign field = code;
endmodule

module ember(input logic [0:7] packet, output logic [2:0] field);
    logic [0:7] record;
    ember_rx u_rx(.wire_data(packet), .record(record));
    ember_tag u_tag(.code(record[7 -: 3]), .field(field));
endmodule
