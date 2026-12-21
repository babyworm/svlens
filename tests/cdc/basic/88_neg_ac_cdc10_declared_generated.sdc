create_clock -name src_clk -period 10 [get_ports src_clk]
create_generated_clock -name data_pulse_clk -source [get_ports src_clk] [get_pins data_pulse]
