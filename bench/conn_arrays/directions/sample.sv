// A simulator cross-check. The structural oracle checks all bit positions.
module direction_sample;
    wire [7:0] direct_o, same_o, copy_o, swap_o, output_o, partial_o;
    wire [15:0] grid_o;
    array_directions dut(4'h1, 4'h2, 4'h3, 4'h4, 8'h56,
                         direct_o, same_o, copy_o, swap_o, output_o, partial_o, grid_o);
    initial begin
        #1;
        $display("%h %h %h %h %h %h %h", direct_o, same_o, copy_o, swap_o, output_o, partial_o, grid_o);
    end
endmodule
