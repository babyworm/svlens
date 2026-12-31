// All inputs are free. The pinmux should honor every selector independently.
module check_outputs(
    input wire [328:0] sel,
    input wire [46:0] unlocked,
    input wire reg_we, reg_error,
    input wire [11:0] addr,
    input wire [6:0] wdata,
    input wire gpio, gpio_en, csb,
    input wire [15:0] phase,
    input wire [`OTHER_WIDTH-1:0] other,
    output wire ok
);
    wire [46:0] data, oe, valid;
    wire [328:0] next_sel;
    mio_cut dut (
        .tap(2'b00), .sleep(47'd0), .spi_speed(2'b00),
        .pwm_en(1'b1), .invert(1'b0), .blink(1'b0), .htbt(1'b0),
        .delay(16'd0), .duty(16'h8000), .resolution(4'd15), .*
    );

    for (genvar k = 0; k < 47; ++k) begin : check_pad
        wire [6:0] s = sel[7*k+:7];
        wire wr = unlocked[k] && reg_we && !reg_error && (addr == 12'h278 + 4*k);
        assign valid[k] =
            (next_sel[7*k+:7] == (wr ? wdata : s)) &&
            (s != 0  || (!data[k] && oe[k])) &&
            (s != 1  || (data[k] && oe[k])) &&
            (s != 2  || (!data[k] && !oe[k])) &&
            (s != 3  || (data[k] == gpio && oe[k] == gpio_en)) &&
            (s != 41 || oe[k] == !csb) &&
            (s != 54 || (data[k] == csb && oe[k])) &&
            (s != 65 || (data[k] == !phase[15] && oe[k]));
    end
    assign ok = &valid;
endmodule
