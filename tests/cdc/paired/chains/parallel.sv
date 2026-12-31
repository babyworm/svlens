module top(input logic ca, cb, clear_n, aux_n, d, e, output logic q);
logic [1:0] tx,rx,n;
always_ff @(posedge ca or negedge clear_n) if (!clear_n) begin tx <= '0; end else begin tx <= {e,d}; end
always_ff @(posedge cb or negedge clear_n) if (!clear_n) begin rx <= '0; n <= '0; end else begin rx <= tx; n <= rx; end
assign q = ^n;
endmodule
