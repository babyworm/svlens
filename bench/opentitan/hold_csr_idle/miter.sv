// One update of the extracted positive-edge, active-low async-load flops.
module miter (
    input logic reg_we, rst_ni, reg_error,
    input logic [`AW-1:0] reg_addr,
    input logic [31:0] reg_wdata,
    input logic [`HW-1:0] hw2reg,
    input logic [`WIDTH-1:0] q,
    output wire [`WIDTH-1:0] changed, updated,
    output wire sw_change, hw_change, reset_change
);
    wire [`WIDTH-1:0] d, ad;
    wire [`BANKS-1:0] we, wr_en;
    csr dut (.*);
    assign updated = rst_ni ? d : ad;
    assign changed = q ^ updated;
    assign sw_change = |changed[`SW_BITS-1:0] || |we[`SW_BANKS-1:0] || |wr_en[`SW_BANKS-1:0];
    // Strong positive controls require every indicated bit to change together.
    assign hw_change = &changed[`WIDTH-1:`SW_BITS];
    assign reset_change = &changed[`SW_BITS-1:0];
endmodule
