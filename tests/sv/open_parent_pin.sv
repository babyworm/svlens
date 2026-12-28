// The parent leaves status open even though the same child output drives a local reader.
module pin_source(input logic d, output logic q);
    assign q = d;
endmodule

module pin_reader(input logic status, cfg, input logic [3:0] data, output logic valid);
    assign valid = status ^ cfg ^ ^data;
endmodule

module pin_wrapper(input logic d, cfg, input logic [3:0] data, output logic status, valid);
    pin_source u_src(.d(d), .q(status));
    pin_reader u_reader(.status(status), .cfg(cfg), .data(data), .valid(valid));
endmodule

module open_parent_pin(input logic d, output logic valid);
    wire [3:0] partial;
    assign partial[1:0] = {d,d};
    pin_wrapper u_block(.d(d), .cfg(), .data(partial), .status(), .valid(valid));
endmodule
