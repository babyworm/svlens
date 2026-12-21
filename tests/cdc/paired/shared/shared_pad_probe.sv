module top(input logic ca, cb, flush, input logic pad, output logic ready_a, ready_b);
logic a0, a1, b0;
always_ff @(posedge ca or posedge flush)
  if (flush) begin a0 <= '0; a1 <= '0; ready_a <= '0; end
  else begin a0 <= pad; a1 <= a0; ready_a <= a1; end
always_ff @(posedge cb or posedge flush)
  if (flush) begin ready_b <= '0; end
  else begin ready_b <= pad; end
endmodule
