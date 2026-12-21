create_clock -name clk_a -period 10 [get_ports clk_a]
create_generated_clock -name clk_gated_a -source [get_ports clk_a] [get_pins clk_gated_a]
create_generated_clock -name clk_gated_b -source [get_ports clk_a] -divide_by 2 [get_pins clk_gated_b]
