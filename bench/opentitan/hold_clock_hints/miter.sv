// Each D equation is checked for all states. Apply the CSR and main
// equations only at their own edges, using pre-edge values on ties.
module miter(
  input [`AW-1:0] reg_addr,
  input [31:0] reg_wdata,
  input reg_we, reg_error, gate_req, gate_first_q, gate_second_q,
  input [3:0] idle, hint_q, first_q, second_q, status_q,
  output [3:0] hint_d, first_d, second_d, status_d,
  output gate_first_d, gate_second_d,
  output step_ok, invariant, after_step, settled
);
  dut u_dut(.*);
  assign step_ok = (hint_d == hint_q) && (first_d == hint_q) &&
                   (second_d == first_q) && (status_d == (second_q | ~idle)) &&
                   (gate_first_d == gate_req) && (gate_second_d == gate_first_q);

  // The gate request can fall. Even then a high second stage implies
  // that both stages of every no-write hint have filled.
  function automatic logic filled(
    input logic [3:0] hint, first, second,
    input logic gate_first, gate_second
  );
    filled = (&hint) && (!(gate_first || gate_second) || (&first)) &&
             (!gate_second || (&second));
  endfunction
  assign invariant = filled(hint_q, first_q, second_q, gate_first_q, gate_second_q);
  assign after_step = filled(hint_d, first_d, second_d, gate_first_d, gate_second_d);
  assign settled = (&second_q) && (&second_d) && (&status_d);
endmodule
