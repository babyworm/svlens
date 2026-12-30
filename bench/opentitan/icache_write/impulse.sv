module impulse;
  logic [31:0] data;
  wire [38:0] code;

  prim_secded_39_32_enc dut(.data_i(data), .data_o(code));

  initial begin
    data = '0;
    #1;
    $display("%h", code);
    for (int i = 0; i < 32; i++) begin
      data = 32'd1 << i;
      #1;
      $display("%h", code);
    end
  end
endmodule
