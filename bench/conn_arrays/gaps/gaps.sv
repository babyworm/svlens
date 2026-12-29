// A byte-mask test and a sideband flag on the same packed request.
typedef struct packed {
  logic       valid;
  logic [1:0] size;
  logic       upper;
  logic [3:0] mask;
  logic       tag;
} request_t;

module source(input request_t d, output request_t q);
  assign q = d;
endmodule

module sink(input logic d, output logic q);
  assign q = d;
endmodule

module top #(parameter int MODE = 0) (
    input request_t bus,
    output logic accepted, tagged_o
);
  request_t r;
  logic pass, echo;
  source tx(bus, r);
  sink rx(pass, accepted);
  sink other(echo, tagged_o);

  if (MODE == 0) begin : g_split
    assign echo = r.tag;
    always_comb begin
      if (r.valid) begin
        unique case (r.size)
          0: pass = |(r.mask & 4'b1001);
          1: pass = r.upper ? &r.mask[3:2] : &r.mask[1:0];
          2: pass = &r.mask;
          default: pass = 0;
        endcase
      end else pass = 0;
    end
  end else if (MODE == 1) begin : g_grouped
    always_comb begin
      echo = r.tag;
      if (r.valid) begin
        unique case (r.size)
          0: pass = |(r.mask & 4'b1001);
          1: pass = r.upper ? &r.mask[3:2] : &r.mask[1:0];
          2: pass = &r.mask;
          default: pass = 0;
        endcase
      end else pass = 0;
    end
  end else if (MODE == 2) begin : g_guard
    always_comb begin
      echo = r.tag;
      if (r.valid) pass = &r.mask;
      else pass = 0;
    end
  end else if (MODE == 3) begin : g_nested
    always_comb begin
      echo = r.tag;
      if (r.valid) pass = r.upper ? &r.mask[3:2] : &r.mask[1:0];
      else pass = 0;
    end
  end else if (MODE == 4) begin : g_bit
    always_comb begin
      echo = r.tag;
      if (r.valid) pass = r.mask[1];
      else pass = 0;
    end
  end else if (MODE == 5) begin : g_unguarded
    always_comb begin
      echo = r.tag;
      pass = &r.mask;
    end
  end else if (MODE == 6) begin : g_both
    always_comb begin
      if (r.valid) begin
        echo = r.tag;
        pass = &r.mask[1:0];
      end else begin
        echo = 0;
        pass = 0;
      end
    end
  end else begin : g_tied
    always_comb begin
      echo = r.tag;
      pass = 0;
    end
  end
endmodule
