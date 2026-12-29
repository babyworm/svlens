`timescale 1ns/1ps
module replay;
    logic io=0, usb=0, por_n=1, ip_run=0, parent_req=1, rst_req=1, gate_write=0, reset_write=0, usb_release=1;
    logic [1:0] gate_data=3;
    wire io4, usb_clk, sys_clk, usb_reset_n, sys_reset_n, src_reset_n;
    gates g(.*);
    integer phase=1, high=6, count=0, samples=0, delay=0, mode=0;
    // Periods are normalized to IO 8, USB 16, IO/4 32.
    always #4 io=!io;
    initial begin
      if (!$value$plusargs("p=%d",phase)) phase=1;
      if (!$value$plusargs("n=%d",high)) high=6;
      if (!$value$plusargs("d=%d",delay)) delay=0;
      if (!$value$plusargs("m=%d",mode)) mode=0;
      if ($test$plusargs("vcd")) begin
          $dumpfile("trace.vcd"); $dumpvars(0,replay);
      end
      #(phase+4);
      forever begin
          usb=1;
          #8 usb=0;
          #8;
      end
    end
    wire [2:0] stage2;
    // Drive the same pulse even when a peripheral gate blocks the edge.
    integer raw=0, passed_u=0, passed_s=0;
    always @(posedge usb) if(src_reset_n) raw<=raw+1;
    always @(posedge usb_clk) if(src_reset_n) passed_u<=passed_u+1;
    always @(posedge sys_clk) if(src_reset_n) passed_s<=passed_s+1;
    logic vbus=0;
    always @(negedge usb) vbus<=src_reset_n && raw>=2+delay && raw<2+delay+high;
    usb_startup dut (.usb_clk,.sys_clk,.usb_reset_n,.sys_reset_n,.vbus,.bus_reset(1'b0),
        .inactive(1'b0),.active(1'b0),.sof(1'b0),.stage2);
    wire [2:0] link;
    wire [13:0] status;
    link_check source (
        .usb(usb_clk), .rst_n(usb_reset_n), .vbus, .dp(1'b1), .dn(1'b0), .oe(1'b0),
        .tick(1'b0), .jjj(1'b1), .sof(1'b0), .link, .after8(), .after9(), .after10()
    );
    prim_flop_2sync #(.Width(14)) cdc_usb_to_sys (.clk_i(sys_clk),.rst_ni(sys_reset_n),
        .d_i({link,11'b0}),.q_o(status));
    wire [2:0] first=cdc_usb_to_sys.intq[13:11], second=status[13:11];
    always @(posedge src_reset_n) $display("P %0d %0d %0d %0d",$time,g.root_en,g.sw_en,g.release_usb);
    always @(posedge usb_reset_n) $display("RU %0d",$time);
    always @(posedge sys_reset_n) $display("RS %0d",$time);
    always @(posedge usb_clk) if(usb_reset_n) begin
       count<=count+1;
       #1;
       if (link!==dut.link_state_q || source.pins[0]!==dut.second_q || source.state.see_pwr_sense!==dut.power_q)
          $fatal(1,"sender differs");
       $display("U %0d %0d %0d %0d %0d",$time-1,count,vbus,source.state.see_pwr_sense,link);
    end
    always @(posedge sys_clk) if(sys_reset_n) begin
       samples<=samples+1;
       $display("S %0d %0d %0d %0d %0d %0d",$time,samples+1,count,link,first,second);
       #1;
       if(first!==dut.stage1 || second!==dut.stage2) $fatal(1,"receiver differs");
    end
    initial begin
       #2 por_n=0;
       #40.5 por_n=1;
       // Use registered requests on the ungated IO/4 domain.
       repeat(4) @(posedge io4);
       ip_run<=mode!=4;
       repeat(10) @(posedge io4);
       parent_req<=0;
       // Negative controls program a single local register before release.
       case(mode)
          1,2: begin
            gate_write<=1;
            gate_data<=(mode==1) ? 2'b01 : 2'b10;
          end
          3: begin
            reset_write<=1;
            usb_release<=0;
          end
       endcase
       @(posedge io4);
       gate_write<=0;
       reset_write<=0;
       repeat(10) @(posedge io4);
       rst_req<=0;
       repeat(14) @(negedge io4);
       $display("F %0d %0d %0d %0d %0d %0d %0d",$time,raw,passed_u,passed_s,count,samples,link);
       $finish;
    end
    initial #2000 $fatal(1,"timeout");
endmodule
