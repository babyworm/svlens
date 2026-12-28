// Launch one bit into a packed first register. Change the second
// register's input on some upper lanes while leaving lower lanes wired.
module top(input logic a, b, d, x, en, output logic [3:0] q);
    logic s;
    logic [3:0] f;
    always_ff @(posedge a) s <= d;
    wire [3:0] selected = en ? f : {4{f[0]}};
    always_ff @(posedge b) begin
        f <= {x,x,x,s};
        q <= selected;
    end
endmodule
