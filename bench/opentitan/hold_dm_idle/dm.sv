// Address and opcode positions come from dm::dmi_req_t.
module step_check(
    input [31:0] control,
    input [4:0] fifo,
    input [40:0] request,
    input valid, response_ready, resume_ack,
    output sampled, accepted_write, active, data_bit, sampled_d, changed,
    output raises_reset, matches_lane,
    output [31:0] next_control
);
    wire ready;
    wire [36:0] d;
    bank dut(.state({fifo, control}), .valid, .request, .response_ready,
             .resume_ack, .ready, .sampled, .d, .ad());
    assign next_control = d[31:0];
    assign accepted_write = valid && ready && request[40:32] == {7'h10, 2'd2};
    assign active = control[0];
    assign data_bit = request[1];
    assign sampled_d = next_control[1];
    assign changed = next_control != control;
    // A write that activates the module still uses the prior dmactive bit.
    assign raises_reset = active && accepted_write && data_bit;
    assign matches_lane = sampled_d == (raises_reset || (active && !accepted_write && sampled));
endmodule

// One step per DM clock edge. The witness starts at the DMI interface.
module history(
    input step, rst_n, valid,
    input [31:0] data,
    output ready, sampled,
    output [31:0] control, next_control
);
    reg [36:0] state;
    wire [36:0] d, ad;
    bank dut(.state, .valid, .request({7'h10, 2'd2, data}), .response_ready(1'b1),
             .resume_ack(1'b0), .ready, .sampled, .d, .ad);
    always @(posedge step) state <= rst_n ? d : ad;
    assign control = state[31:0];
    assign next_control = d[31:0];
endmodule

// One step per DM clock. The inactive write side has its async reset held.
module request_history(
    input step, ready,
    input [2:0] write_gray,
    output valid,
    output reg [8:0] read_state,
    output [8:0] next_read
);
    request_path fifo(.ready, .write_gray, .read_state, .valid, .next_read);
    always @(posedge step) read_state <= next_read;
endmodule

// Enumerate the transition, including validity before the reader edge.
module reader_edge(input ready, input [8:0] read_state, output [19:0] vector);
    wire valid;
    wire [8:0] next_read;
    request_path fifo(.ready, .write_gray(3'd0), .read_state, .valid, .next_read);
    assign vector = {ready, read_state, valid, next_read};
endmodule

// Both D inputs, the reset loads and the destination alias come from RTL.
module receiver_check(input [31:0] word, input [1:0] stages, output matches);
    wire [1:0] d, ad;
    wire observed;
    receiver dut(.word, .stages, .d, .ad, .observed);
    assign matches = d == {stages[0], word[1]} && ad == 0 && observed == stages[1];
endmodule

// One DM edge per step. A coincident receiver can sample the old or new bit.
module transfer(
    input step, rst_n, valid, tick, take_new,
    input [31:0] data,
    output ready, first, observed,
    output [31:0] control
);
    wire [31:0] next_control;
    history tx(.step, .rst_n, .valid, .data, .ready, .control, .next_control, .sampled());
    wire [31:0] word = take_new ? next_control : control;
    reg [1:0] stages;
    wire [1:0] d, ad;
    receiver rx(.word, .stages, .d, .ad, .observed);
    always @(posedge step) begin
        if (!rst_n) stages <= ad;
        else if (tick) stages <= d;
    end
    assign first = stages[0];
endmodule
