create_clock -name clk_src -period 10 [get_ports clk_src]
create_clock -name clk_i -period 13 [get_ports clk_i]
set_clock_groups -asynchronous -group {clk_src} -group {clk_i}
