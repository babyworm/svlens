create_clock -name clk_f -period 2 [get_ports clk_f]
create_clock -name clk_s -period 10 [get_ports clk_s]
set_clock_groups -asynchronous -group {clk_f} -group {clk_s}
