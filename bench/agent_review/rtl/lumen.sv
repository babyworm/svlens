module lumen_samples(input logic [7:0] wire_data, output logic [7:0] samples);
    assign samples = wire_data;
endmodule

module lumen_decode(input logic [2:0] code, output logic [2:0] field);
    assign field = code;
endmodule

module lumen(input logic [7:0] packet, output logic [2:0] field);
    logic [7:0] samples;
    lumen_samples u_rx(.wire_data(packet), .samples(samples));
    lumen_decode u_decode(.code(samples[3 +: 3]), .field(field));
endmodule
