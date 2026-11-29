// latch_regfile_net_decl_read.sv -- the variable-index partial write of
// latch_regfile_bug.sv, read combinationally through a net declaration
// assignment. `wire w = mem[raddr];` is a continuous read exactly like
// `assign w = mem[raddr];`, so --check-synth must report the same risk.
module latch_regfile_net_decl_read (input logic clk, input logic we, input logic [1:0] waddr, raddr,
                                    input logic [7:0] wdata, output logic [7:0] rdata);
  logic [7:0] mem [4];
  always_ff @(posedge clk) if (we) mem[waddr] <= wdata;  // variable-index partial write
  wire [7:0] rd = mem[raddr];                            // combinational read
  assign rdata = rd;
endmodule
