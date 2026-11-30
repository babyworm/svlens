package pa; localparam int A = 1; endpackage
package pb; int b = pa::A; endpackage
module top(output int q);
  assign q = pb::b;
endmodule
