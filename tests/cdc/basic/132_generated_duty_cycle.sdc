create_clock -name clk_a -period 10 [get_ports clk_a]
create_generated_clock -name clk_b -source [get_ports clk_a] -multiply_by 1 -duty_cycle 25 [get_ports clk_b]
