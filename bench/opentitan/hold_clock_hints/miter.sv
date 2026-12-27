// Each D equation is checked for all states. Apply the CSR and main
// equations only at their own edges, using pre-edge values on ties.
module miter(
  input [`AW-1:0] reg_addr,
  input [31:0] reg_wdata,
  input reg_we, reg_error,
  input [3:0] idle, hint_q, first_q, second_q, status_q,
  output [3:0] hint_d, first_d, second_d, status_d,
  output step_ok
);
  dut u_dut(.*);
  assign step_ok = (hint_d == hint_q) && (first_d == hint_q) &&
                   (second_d == first_q) && (status_d == (second_q | ~idle));
endmodule
