// SPDX-License-Identifier: MIT
// Functional-mode clock cone. The IP request and reset-default CSR are held high.
module branch(input wire raw, por_n);
  wire en, sw, root, peri;
  prim_clock_gating_sync root_gate (
    .clk_i(raw), .rst_ni(por_n), .test_en_i(1'b0), .async_en_i(1'b1),
    .en_o(en), .clk_o(root)
  );
  prim_flop_2sync #(.Width(1)) sw_sync (
    .clk_i(raw), .rst_ni(por_n), .d_i(1'b1), .q_o(sw)
  );
  prim_clock_gating #(.NoFpgaGate(1'b1)) peri_gate (
    .clk_i(root), .en_i(en & sw), .test_en_i(1'b0), .clk_o(peri)
  );
endmodule

module roots;
  localparam logic [3:0] Off = 4'b0101, On = 4'b1010;
  logic rst_n = 1, aon = 0, io = 0, usb = 0;
  logic [3:0] ack = Off;
  wire por_aon, por_io, por_div, por_usb, div4;
  wire [3:0] step;
  rstmgr_por aon_reset (
    .clk_i(aon), .rst_ni(rst_n), .scan_rst_ni(1'b1), .scanmode_i(1'b0), .rst_no(por_aon)
  );
  prim_flop_2sync #(.Width(1)) io_reset (
    .clk_i(io), .rst_ni(por_aon), .d_i(1'b1), .q_o(por_io)
  );
  prim_flop_2sync #(.Width(1)) div_reset (
    .clk_i(div4), .rst_ni(por_aon), .d_i(1'b1), .q_o(por_div)
  );
  prim_flop_2sync #(.Width(1)) usb_reset (
    .clk_i(usb), .rst_ni(por_aon), .d_i(1'b1), .q_o(por_usb)
  );

  // The four synchronizer bits use the ungated divider output itself.
  prim_flop_2sync #(.Width(4), .ResetValue(Off)) bypass (
    .clk_i(div4), .rst_ni(por_div), .d_i(ack), .q_o(step)
  );
  prim_clock_div #(.Divisor(4)) div (
    .clk_i(io), .rst_ni(por_io), .step_down_req_i(step == On),
    .test_en_i(1'b0), .step_down_ack_o(), .clk_o(div4)
  );
  branch sys_gate(div4, por_div);
  branch usb_gate(usb, por_usb);

  integer a = 0, i = 0, u = 0;
  logic observe = 0;
  task automatic note(input string name, input integer n);
    if (observe) $display("event %s %0d", name, n);
  endtask
  always @(posedge por_aon)       note("por_aon", a);
  always @(posedge por_io)        note("por_io", i);
  always @(posedge por_div)       note("por_div", i);
  always @(posedge por_usb)       note("por_usb", u);
  always @(posedge div4)          note("div_rise", i);
  always @(negedge div4)          note("div_fall", i);
  always @(posedge sys_gate.en)   note("sys_en", i);
  always @(posedge sys_gate.sw)   note("sys_sw", i);
  always @(posedge sys_gate.root) note("sys_root", i);
  always @(posedge sys_gate.peri) note("sys_rise", i);
  always @(negedge sys_gate.peri) note("sys_fall", i);
  always @(posedge usb_gate.en)   note("usb_en", u);
  always @(posedge usb_gate.sw)   note("usb_sw", u);
  always @(posedge usb_gate.root) note("usb_root", u);
  always @(posedge usb_gate.peri) note("usb_rise", u);
  always @(negedge usb_gate.peri) note("usb_fall", u);
  always @(ack)         note(ack == On ? "ack_on" : "ack_off", i);
  always @(bypass.intq) note(bypass.intq == On ? "stage1_on" : "stage1_off", i);
  always @(step)        note(step == On ? "step_on" : "step_off", i);

  wire [12:0] state_bits = {por_aon, por_io, por_div, por_usb, div4,
    sys_gate.en, sys_gate.sw, sys_gate.root, sys_gate.peri,
    usb_gate.en, usb_gate.sw, usb_gate.root, usb_gate.peri};
  always @(state_bits or step or bypass.intq) begin
    if (observe && ((^state_bits === 1'bx) || (step !== Off && step !== On) ||
                    (bypass.intq !== Off && bypass.intq !== On)))
      $fatal(1, "Unknown state or invalid request");
  end
  always @(negedge por_aon or negedge por_io or negedge por_div or negedge por_usb or
           negedge sys_gate.en or negedge sys_gate.sw or negedge usb_gate.en or negedge usb_gate.sw)
    if (observe) $fatal(1, "POR or gate enable dropped before final reset");

  task automatic check_reset;
    if (state_bits !== '0 || step !== Off || bypass.intq !== Off || div.gen_div.cnt !== 0)
      $fatal(1, "Asynchronous reset did not clear the clock cone");
  endtask

  initial begin
    if ($test$plusargs("waves")) begin
      $dumpfile("roots.vcd");
      $dumpvars(0, roots);
    end
    #1 rst_n = 0;
    #2 check_reset();
    observe = 1;
    rst_n = 1;
    repeat (38) begin
      a = a + 1;
      #2 aon = 1;
      #2 aon = 0;
    end
    // Isolate event ordering. Keep parent rises and USB rises noncoincident.
    repeat (32) begin
      i = i + 1;
      if ($test$plusargs("ack_pulse") && i == 9) ack = On;
      if (i == 21) ack = Off;
      #2 io = 1;
      #2 io = 0;
      if (i % 2 == 0) begin
        u = u + 1;
        #2 usb = 1;
        #2 usb = 0;
        #1; // Settle the falling phase before the next ACK change.
      end
    end
    #1 observe = 0;
    // Reassert during a high divided phase and before another parent edge.
    rst_n = 0;
    #1 check_reset();
    $display("complete %0d %0d %0d", a, i, u);
  end
endmodule
