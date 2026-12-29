// Match the request width and address offset at the peripheral boundary.
typedef struct packed {
  logic [16:0] header;
  logic [31:0] address;
  logic [57:0] payload;
} request_t;

module source(input request_t d, output request_t q);
  assign q = d;
endmodule

module word_address(input request_t r, output logic [5:0] addr_o);
  assign addr_o = {r.address[5:2], 2'b00};
endmodule

module sink(input logic d, output logic q);
  assign q = d;
endmodule

module top #(parameter int MODE = 0) (input request_t bus, output logic selected);
  request_t r;
  logic [5:0] offset;
  logic [15:0] hit;
  logic pick;
  source tx(bus, r);
  word_address u(r, offset);
  sink rx(pick, selected);

  if (MODE == 0) begin : g_continuous
    assign hit = {offset == 6'h3c, 15'b0};
  end else if (MODE == 1 || MODE == 3) begin : g_single
    always_comb begin
      hit = '0;
      hit[15] = offset == 6'h3c;
    end
  end else if (MODE == 2) begin : g_bank
    always_comb begin
      hit = '0;
      for (int i = 0; i < 16; i++) hit[i] = offset == 6'(i * 4);
    end
  end else if (MODE == 4 || MODE == 6) begin : g_neighbor
    always_comb begin
      hit = '0;
      hit[14] = offset == 6'h38;
    end
  end else if (MODE == 5) begin : g_overwrite
    always_comb begin
      hit = '0;
      hit[15] = offset == 6'h3c;
      hit[15] = 1'b0;
    end
  end else begin : g_split
    always_comb begin
      hit = '0;
      hit[14] = offset[3:2] == 2'b01;
      hit[15] = offset[5:4] == 2'b11;
    end
  end

  // The second path shares address[5] with the register comparison.
  if (MODE == 3 || MODE == 4 || MODE == 5) begin : g_page
    assign pick = hit[15] | (&r.address[6:5]);
  end else begin : g_local
    assign pick = hit[15];
  end
endmodule
