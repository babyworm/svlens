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
