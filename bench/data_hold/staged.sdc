create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 13 [get_ports clk_b]
set_clock_groups -asynchronous -group [get_clocks A] -group [get_clocks B]
