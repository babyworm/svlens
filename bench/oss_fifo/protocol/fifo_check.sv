module fifo_check;
  bit wclk, rclk, wr, rd, reset_n;
  bit [15:0] wdata;
  wire [15:0] rdata;
  wire full, empty;
  int errors;
  afifo dut(.i_wclk(wclk), .i_wr_reset_n(reset_n), .i_wr(wr), .i_wr_data(wdata),
            .o_wr_full(full), .i_rclk(rclk), .i_rd_reset_n(reset_n), .i_rd(rd),
            .o_rd_data(rdata), .o_rd_empty(empty));

  always #5 wclk = ~wclk;
  initial begin
    #1;
    forever #7 rclk = ~rclk;
  end

  task automatic reset_fifo;
    reset_n = 0;
    #41;
    if (!empty || full) $fatal(1, "reset flags");
    reset_n = 1;
    repeat (5) @(negedge rclk);
    if (!empty || full) $fatal(1, "flags after release");
    $display("RESET empty=%b full=%b", empty, full);
  endtask

  task automatic push(input logic [15:0] value, input bit expect_full);
    @(negedge wclk);
    wr = 1;
    wdata = value;
    @(posedge wclk);
    if (full != expect_full) $fatal(1, "unexpected full=%b writing %h", full, value);
    @(negedge wclk);
    wr = 0;
  endtask

  task automatic pop(input logic [15:0] expected);
    @(negedge rclk);
    rd = 1;
    @(posedge rclk);
    if (empty) $fatal(1, "unexpected empty reading %h", expected);
    if (rdata !== expected) begin
      $display("MISMATCH expected=%04h observed=%04h", expected, rdata);
      errors++;
    end
    @(negedge rclk);
    rd = 0;
  endtask

  initial begin
    #4000;
    $fatal(1, "watchdog");
  end

  initial begin
    reset_fifo();
    @(negedge rclk);
    rd = 1;
    @(negedge rclk);
    rd = 0;
    if (!empty) $fatal(1, "read while empty produced data");
    push(16'haaaa, 0);
    push(16'hbbbb, 0);
    wait (!empty);
    if (rdata !== 16'haaaa) $fatal(1, "read while empty lost first word");
    $display("EMPTY_READ first=%h", rdata);
    #3;
    reset_fifo();
    push(16'h1234, 0);
    wait (!empty);
    pop(16'h1234);
    if (!empty || errors != 0) $fatal(1, "stale work after reset");
    $display("RECOVERY read=1234 empty=%b", empty);

    // One word moves to the read register before its consumer requests it.
    for (int i=0; i<9; i++) push(16'h1000 + 16'(i), 0);
    if (!full || empty) $fatal(1, "failed to fill");
    $display("FILLED accepted=9 empty=%b full=%b", empty, full);
    push(16'hdead, 1);
    if (!full) $fatal(1, "blocked write changed full");
    for (int i=0; i<9; i++) pop(16'h1000 + 16'(i));
    repeat (5) @(negedge wclk);
    if (!empty || full) $fatal(1, "drain flags");
    $display("DRAINED reads=9 empty=%b full=%b mismatches=%0d", empty, full, errors);
    if (errors != 0) $fatal(1, "FIFO_ORDER");
    $finish;
  end
endmodule
