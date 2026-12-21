# Benchmark-only generated-clock declarations for the io clock family of
# top_earlgrey (earlgrey_silver_release_v5), on top of the four base
# periods in top_earlgrey_periods.sdc. The div2/div4 dividers are
# prim_clock_div instances in clkmgr; root/peri/powerup branches are
# gated or buffered divide-by-1 copies of those clocks. Every branch
# that carries flops must be declared: declaring only some branches
# splits one physical clock into a declared domain and an inferred
# domain that then look asynchronous to each other.
#
# This is timing context for a source-only submodule benchmark, NOT a
# sign-off SDC. It omits main/usb/aon branch declarations, SPI/JTAG,
# modes, I/O delays, uncertainty, clock groups, false paths, and
# physical path delays. A declaration is trusted as written: it asserts
# the master relationship and division, and svlens does not verify the
# divider or gate structure behind it.
create_clock -name MAIN_CLK -period 8.5 [get_ports clk_main_i]
create_clock -name IO_CLK -period 9.8952 [get_ports clk_io_i]
create_clock -name USB_CLK -period 19.76 [get_ports clk_usb_i]
create_clock -name AON_CLK -period 4750.0 [get_ports clk_aon_i]
create_generated_clock -name IO_DIV2_CLK -source [get_ports clk_io_i] -divide_by 2 [get_pins u_clkmgr_aon/u_no_scan_io_div2_div/clk_o]
create_generated_clock -name IO_DIV4_CLK -source [get_ports clk_io_i] -divide_by 4 [get_pins u_clkmgr_aon/u_no_scan_io_div4_div/clk_o]
create_generated_clock -name IO_ROOT_CLK -source [get_clocks IO_CLK] [get_pins u_clkmgr_aon/u_io_cg/clk_o]
create_generated_clock -name IO_DIV2_ROOT_CLK -source [get_clocks IO_DIV2_CLK] [get_pins u_clkmgr_aon/u_io_div2_cg/clk_o]
create_generated_clock -name IO_DIV4_ROOT_CLK -source [get_clocks IO_DIV4_CLK] [get_pins u_clkmgr_aon/u_io_div4_cg/clk_o]
create_generated_clock -name IO_PERI_CLK -source [get_clocks IO_ROOT_CLK] [get_pins u_clkmgr_aon/u_clk_io_peri_cg/clk_o]
create_generated_clock -name IO_DIV2_PERI_CLK -source [get_clocks IO_DIV2_ROOT_CLK] [get_pins u_clkmgr_aon/u_clk_io_div2_peri_cg/clk_o]
create_generated_clock -name IO_DIV4_PERI_CLK -source [get_clocks IO_DIV4_ROOT_CLK] [get_pins u_clkmgr_aon/u_clk_io_div4_peri_cg/clk_o]
create_generated_clock -name IO_DIV4_POWERUP_CLK -source [get_clocks IO_DIV4_CLK] [get_pins u_clkmgr_aon/u_clk_io_div4_powerup_buf/clk_o]
create_generated_clock -name IO_DIV2_POWERUP_CLK -source [get_clocks IO_DIV2_CLK] [get_pins u_clkmgr_aon/u_clk_io_div2_powerup_buf/clk_o]
