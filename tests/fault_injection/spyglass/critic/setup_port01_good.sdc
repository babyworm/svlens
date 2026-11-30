create_clock -name clk_a -period 10 [get_ports clk_a]
set_input_delay -clock clk_a 2 [get_ports din]
