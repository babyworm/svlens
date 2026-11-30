package pa; int a = 1; endpackage
package pb; int b = pa::a; endpackage
module top(output int q);
  assign q = pb::b;
endmodule
