# Opt-in Earlgrey functional mode with the SPI SRAM B-port clock enabled.
# The first mux selects the peripheral clock. The second bypasses scan/MBIST.
# The asserted functional enable holds the low-phase clock-gate latch open.
set_case_analysis 1 [get_pins u_spi_device/u_sram_clk_sel/sel_i]
set_case_analysis 0 [get_pins u_spi_device/u_sram_clk_scan/sel_i]
set_case_analysis 1 [get_pins u_spi_device/u_sram_clk_cg/en_i]
