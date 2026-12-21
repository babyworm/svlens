create_clock -name clk_a -period 10 [get_ports clk_a]
create_clock -name clk_b -period 12 [get_ports clk_b]
set_multicycle_path 2 -setup -from [get_pins q_a] -to [get_clocks clk_b]
