create_clock -name clk_a -period 2 [get_ports clk_a]
create_clock -name clk_b -period 10 [get_ports clk_b]
set_clock_groups -asynchronous -group {clk_a} -group {clk_b}
set_input_delay -clock clk_a 2 [get_ports {ev en}]
