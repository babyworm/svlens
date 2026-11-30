module capture(input logic clk, input logic [127:0] data,
               output logic [127:0] q, twin);
  always_ff @(posedge clk) begin
    q <= data;
    twin <= data;
  end
endmodule
module word_sink(input logic [127:0] i); endmodule
module flag_sink(input logic i); endmodule

module operations(input logic clk, input logic [127:0] data, mask);
  logic [127:0] q, twin;
  capture u_src(clk, data, q, twin);
  wire [127:0] x = q ^ mask;
  wire [127:0] next_word = x + 128'h701;
  function automatic logic [127:0] permute(logic [127:0] w);
    return {w[63:0], w[127:64]};
  endfunction
  wire [127:0] mixed = (mask[0] ? next_word : permute(next_word)) * 128'd3;
  word_sink third(mixed);
  wire [127:0] cancelled = q ^ twin;
  word_sink first(x), second(next_word), bad(cancelled);
  wire high = |(q & 128'h80000000000000000000000000000000);
  flag_sink high_bit(high);
endmodule

module bus_adapter(input logic valid, input logic [1:0] opcode, mask, address,
                   output logic wr, rd, output logic [1:0] lanes, addr);
  assign wr = valid & ((opcode == 0) | (opcode == 1));
  assign rd = valid & (opcode == 2);
  assign lanes = mask;
  assign addr = address;
endmodule

module decode(input logic valid, input logic [1:0] opcode, mask, address);
  logic wr, rd;
  logic [1:0] lanes, addr;
  bus_adapter bus(valid, opcode, mask, address, wr, rd, lanes, addr);
  localparam logic [1:0] Permits[2] = '{2'b01, 2'b11};
  logic [1:0] hit;
  always_comb begin
    hit = '0;
    hit[0] = addr == 2'd1;
    hit[1] = addr == 2'd2;
  end
  wire miss = (rd || wr) ? ~|hit : 1'b0;
  wire err = miss | (wr & ((hit[0] & (|(Permits[0] & ~lanes))) |
                           (hit[1] & (|(Permits[1] & ~lanes)))));
  wire write_en = hit[1] & wr & !err;
  wire read_en = hit[0] & rd & !err;
  flag_sink write_pin(write_en), read_pin(read_en);
endmodule

typedef struct packed {logic enable; logic [1:0] opcode;} command_t;
module decode_wrapper(input command_t cmd);
  wire selected;
  // The binding shared with both producers can be tied off by this module's caller.
  wire sibling;
  bit_source a(cmd.enable, selected), b(cmd.enable, sibling);
  wire observed = selected & (cmd.opcode == 2);
  wire together = selected ^ sibling;
  flag_sink tap(observed), reconverged(together);
endmodule
module bit_source(input bit d, output bit q);
  assign q = d;
endmodule
module bound_commands(input command_t cmd);
  wire command_t disabled = '{enable: 1'b0, opcode: cmd.opcode};
  decode_wrapper off(disabled), on(cmd);
endmodule

module encode(input bit v, output command_t packed_cmd);
  assign packed_cmd = '{enable: v, opcode: {~v, 1'b0}};
endmodule
module encoded_binding(input bit v);
  command_t cmd;
  encode encoder(v, cmd);
  decode_wrapper wrapped(cmd);
endmodule
