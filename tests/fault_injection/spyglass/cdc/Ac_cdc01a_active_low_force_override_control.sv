module top(input logic clk_a, clk_b, rst_n, ev, en, output logic ev_b_n);
  logic pulse_n, sync1;

  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) pulse_n <= 1'b1;
    else if (!pulse_n) pulse_n <= 1'b1;
    else if (ev) pulse_n <= 1'b0;

  if (1) begin : g_hold
    initial force top.pulse_n = 1'b1;
  end

  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin
      sync1 <= 1'b1;
      ev_b_n <= 1'b1;
    end else begin
      sync1 <= pulse_n;
      ev_b_n <= sync1;
    end
endmodule
