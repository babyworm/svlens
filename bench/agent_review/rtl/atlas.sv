module atlas_unpack(input logic [7:0] wire_data, output logic [7:0] record);
    assign record = wire_data;
endmodule

module atlas_route(input logic [2:0] tag, output logic [2:0] route);
    assign route = tag;
endmodule

module atlas(input logic [7:0] packet, output logic [2:0] route);
    logic [7:0] record;
    atlas_unpack u_rx(.wire_data(packet), .record(record));
    atlas_route u_route(.tag(record), .route(route));
endmodule
