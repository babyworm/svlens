// Every receiver samples the low four bits or one flag on a second clock.
module cdc_path_memory(input logic src, dst, input logic [1:0] addr, rd,
                       input logic [7:0] din, output logic [3:0] low, hi, sub, live,
                       output logic seen);
    logic [7:0] rows [0:3];
    logic [0:7] lanes [5:2];
    logic marks [-2:1];
    logic [3:0] nested [0:1][0:1];
    always_ff @(posedge src) begin
        rows[addr] <= din;
        lanes[{1'b0,addr} + 3'd2] <= din;
        marks[int'(addr) - 2] <= din[0];
        nested[addr[1]][addr[0]] <= din[3:0];
    end
    always_ff @(posedge dst) begin
        low <= rows[2][3:0];
        hi <= lanes[3][4:7];
        seen <= marks[-1];
        sub <= nested[0][1];
        live <= rows[rd][3:0];
    end
endmodule
