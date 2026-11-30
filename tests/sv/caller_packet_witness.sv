typedef struct packed {
    bit active;
    bit [3:0] index;
} routed_word;

module lane_router #(parameter bit SECOND = 0)
    (input bit [3:0] index, input bit enable, output routed_word result);
    assign result.index = index;
    assign result.active = enable && (index[3:1] == 3 || (SECOND && index[3:1] == 2));
endmodule

module lane_endpoint(input routed_word request, input bit accepted_error,
                     output bit [3:0] aligned, output bit strobe);
    assign aligned = {request.index[3:1], 1'b0};
    assign strobe = request.active;
endmodule

module lane_window(input routed_word request);
    bit [3:0] aligned;
    bit strobe;
    wire error = strobe && aligned != 4'd6;
    lane_endpoint device(request, error, aligned, strobe);
endmodule

module lane_capture(input bit clock, data, output bit captured);
    always_ff @(posedge clock) captured <= data;
endmodule

module lane_sink(input bit value); endmodule

module lane_sampler(input bit clock, data);
    bit value;
    lane_capture ff(clock, data, value);
    wire inverse = ~value;
    lane_sink sink(inverse);
endmodule

module lane_pair(input bit data, output bit [1:0] pair);
    assign pair = {1'b0, data};
endmodule

module caller_packet_witness(input bit clock, enable, input bit [3:0] index, input routed_word external_request);
    bit [7:0] bus;
    bit selected;
    lane_router route(index, enable, {selected, bus[5:2]});
    lane_window restricted({selected, bus[5:2]});

    bit [7:0] other_bus;
    bit other_selected;
    lane_router #(.SECOND(1)) second_route(index, enable, {other_selected, other_bus[5:2]});
    lane_window permitted_split({other_selected, other_bus[5:2]});

    routed_word single;
    lane_router one_index(index, enable, single);
    lane_window restricted_whole(single);

    routed_word request;
    lane_router #(.SECOND(1)) two_indices(index, enable, request);
    lane_window permitted(request);
    lane_window independent(external_request);

    bit high, low;
    lane_pair split(enable, {high, low});
    bit high_copy, low_copy;
    assign high_copy = high;
    assign low_copy = low;
    lane_sampler split_high(clock, high_copy);
    lane_sampler split_low(clock, low_copy);

    bit [3:0] samples;
    lane_pair pair(enable, {samples[1], samples[3]});
    lane_sampler fixed_lane(clock, samples[1]);
    lane_sampler live_lane(clock, samples[3]);
endmodule
