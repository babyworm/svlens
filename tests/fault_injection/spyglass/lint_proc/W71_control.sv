module top(input logic [1:0] s, input logic [3:0] d, output logic y);
  always @(*) begin
    y = 1'b0;
    case (s)
      2'd0: y = d[0];
      2'd1: y = d[1];
      2'd2: y = d[2];
      2'd3: y = d[3];
      default: y = 1'b0;
    endcase
  end
endmodule
