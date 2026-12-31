module top(input logic ca, cb, clear_n, aux_n, d, e, output logic q);
logic tx,first,last,rx,n;
always_ff @(posedge ca or negedge clear_n) if (!clear_n) begin tx <= '0; end else begin tx <= d; end
always_ff @(posedge cb or negedge clear_n) if (!clear_n) begin first <= '0; last <= '0; end else begin first <= 1'b1; last <= first; end
always_ff @(posedge cb or negedge last) if (!last) begin rx <= '0; n <= '0; end else begin rx <= tx; n <= rx; end
assign q = n;
endmodule
