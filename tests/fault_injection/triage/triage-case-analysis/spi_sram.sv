module prim_clock_mux2(input logic clk0_i, clk1_i, sel_i, output logic clk_o);
  assign clk_o = sel_i ? clk1_i : clk0_i;
endmodule
module prim_clock_gating(input logic clk_i, en_i, test_en_i, output logic clk_o);
  logic en_latch;
  always_latch if (!clk_i) en_latch = en_i | test_en_i;
  assign clk_o = clk_i & en_latch;
endmodule
module spi_sram(input logic clk_spi, clk_bus, clk_scan, fw, scan, en, d, output logic q);
  logic ptr, selected, functional, sram_clk;
  prim_clock_mux2 u_fw(clk_spi, clk_bus, fw, selected);
  prim_clock_mux2 u_scan(selected, clk_scan, scan, functional);
  prim_clock_gating u_gate(functional, en, scan, sram_clk);
  always_ff @(posedge clk_bus) ptr <= d;
  always_ff @(posedge sram_clk) q <= ptr;
endmodule
