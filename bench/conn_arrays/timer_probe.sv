// Compile with the external OpenTitan timer_core.sv.
module timer_source(input wire [63:0] d, output wire [63:0] q);
    assign q = d;
endmodule

module timer_probe #(parameter bit Repair = 0)
   (input wire [63:0] limit0, limit1, now, input wire clk, rst_n,
    output wire [1:0] fire, output wire tick, output wire [63:0] mtime_d);

    wire [63:0] limits [2];
    timer_source source(limit0, limits[0]);
    assign limits[1][63:2] = limit1[63:2];
    if (Repair) begin : fix
        assign limits[1][1:0] = limit1[1:0];
    end

    timer_core #(.N(2)) timer(
        .clk_i(clk), .rst_ni(rst_n), .active(1'b1), .prescaler(12'd8),
        .step(8'd1), .tick(tick), .mtime_d(mtime_d), .mtime(now),
        .mtimecmp(limits), .intr(fire)
    );
endmodule
