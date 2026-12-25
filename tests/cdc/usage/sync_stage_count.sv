// --sync-stages counts the real chain length: a 4-FF chain has 4 stages, and
// a pulp-style shift-register synchronizer (reg_q <= {reg_q[N-2:0], d}) has
// as many stages as its register is wide, also when a loop writes the stages.

module stage_count_four_ff (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q, s1, s2, s3, s4;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; s4 <= 1'b0; end
    else begin s1 <= a_q; s2 <= s1; s3 <= s2; s4 <= s3; end
  assign q = s4;
endmodule

module stage_count_shift_sync #(parameter int STAGES = 3) (
    input logic clk_i, rst_ni, serial_i, output logic serial_o);
  logic [STAGES-1:0] reg_q;
  always_ff @(posedge clk_i, negedge rst_ni)
    if (!rst_ni) reg_q <= '0;
    else         reg_q <= {reg_q[STAGES-2:0], serial_i};
  assign serial_o = reg_q[STAGES-1];
endmodule

module stage_count_shift3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_shift_sync #(.STAGES(3)) u_s (.clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(q));
endmodule

module stage_count_shift4 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_shift_sync #(.STAGES(4)) u_s (.clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(q));
endmodule

// A loop moves the value on. With a synchronous reset, or none.
module stage_count_loop3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b)
    if (!rst_n) s <= '0;
    else begin
      s[0] <= a_q;
      for (int i = 1; i < 3; i++) s[i] <= s[i-1];
    end
  assign q = s[2];
endmodule

// The first element is the input itself, so three elements and the last flop are three stages.
module stage_count_loop_input3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic s [3];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  assign s[0] = a_q;
  always_ff @(posedge clk_b) for (int i = 1; i < 3; i++) s[i] <= s[i-1];
  always_ff @(posedge clk_b) q <= s[2];
endmodule

// The stages are elements of an unpacked array, with another flop behind them. One element is not used.
module stage_count_loop_array (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic s [2:0];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) begin
    for (int i = 0; i < 2; i++) s[i] <= i == 0 ? a_q : s[i-1];
    q <= s[1];
  end
endmodule

// A loop over all of the elements, which the reset clears with another one.
module stage_count_foreach3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic s [2:0];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) foreach (s[i]) s[i] <= 1'b0;
    else foreach (s[i]) if (i == 0) s[i] <= a_q; else s[i] <= s[i-1];
  assign q = s[2];
endmodule

// A parameter selects the source: in the flop, in a wire before it, or per generate block.
module stage_count_constant_select #(parameter bit OTHER = 1'b0, parameter int FORM = 0) (
    input logic clk_a, clk_b, rst_n, d, e, output logic q);
  logic a_q, b_q, picked;
  logic [1:0] s;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) {a_q, b_q} <= 2'b00; else {a_q, b_q} <= {d, e};
  assign picked = OTHER ? b_q : a_q;
  if (FORM == 0) begin : g_flop
    always_ff @(posedge clk_b) begin s[0] <= OTHER ? b_q : a_q; s[1] <= s[0]; end
  end else if (FORM == 1) begin : g_wire
    always_ff @(posedge clk_b) begin s[0] <= picked; s[1] <= s[0]; end
  end else for (genvar i = 0; i < 2; i++) begin : g_stage
    always_ff @(posedge clk_b) s[i] <= i == 0 ? a_q : s[i-1];
  end
  assign q = s[1];
endmodule

// One block per stage, after a wire that shares the array: the copy is the third stage.
module stage_count_wire3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  assign s[0] = a_q;
  for (genvar i = 0; i < 2; i++) begin : g_stage
    always_ff @(posedge clk_b) s[i+1] <= s[i];
  end
  always_ff @(posedge clk_b) q <= s[2];
endmodule

// Each element is a synchronizer of its own. In form 3, each value changes the element after its first stage.
// Forms 2 and 6 use a value that is one stage old, form 4 writes the first stage in another block than the
// others, and form 7 changes the clock after it. In form 8, each element has a clock and a reset of its own,
// and one is not used.
module stage_count_lanes3 #(parameter int FORM = 0) (
    input logic clk_a, clk_b, rst_n, input logic [1:0] clk_q, rst_qn, d, output logic [1:0] q);
  logic [1:0] a_q;
  logic [2:0] s [1:0], copy [1:0];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= '0; else a_q <= d;
  if (FORM == 0) begin : g_loop
    always_ff @(posedge clk_b) foreach (s[i]) s[i] <= {s[i][1:0], a_q[i]};
    always_ff @(posedge clk_b) foreach (s[i]) copy[i] <= {3{s[i][2]}};
    always_comb for (int i = 0; i < 2; i++) q[i] = copy[i][0];
  end else if (FORM == 6) begin : g_index
    always_ff @(posedge clk_b) foreach (s[i]) s[i] <= {s[i][1:0], a_q[i]};
    assign q = {s[1][2], s[s[1][0]][2]};
  end else if (FORM == 7) begin : g_clocks
    always_ff @(posedge clk_b)
      for (int i = 0; i < 2; i++) for (int j = 0; j < 3; j++)
        if (i == 0 || j == 0) s[i][j] <= j == 0 ? a_q[i] : s[i][j-1];
    always_ff @(negedge clk_b) for (int j = 1; j < 3; j++) s[1][j] <= s[1][j-1];
    assign q = {s[1][2], s[0][2]};
  end else if (FORM == 8) begin : g_each_clock
    logic [2:0][2:0] own;
    for (genvar i = 0; i < 2; i++) begin : g_own
      always_ff @(posedge clk_q[i] or negedge rst_qn[i])
        if (!rst_qn[i]) own[i] <= '0; else own[i] <= {own[i][1:0], a_q[i]};
    end
    assign q = {own[1][2], own[0][2]};
  end else for (genvar i = 0; i < 2; i++) begin : g_lane
    if (FORM == 4) begin : g_split
      always_ff @(posedge clk_b) s[i][0] <= a_q[i];
      always_ff @(posedge clk_b) s[i][2:1] <= s[i][1:0];
    end else if (FORM == 5) begin : g_inner
      always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) s[i] <= '0; else for (int j = 0; j < 3; j++) s[i][j] <= j == 0 ? a_q[i] : s[i][j-1];
    end else
      always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) s[i] <= '0; else s[i] <= {s[i][1], s[FORM == 3 ? 1 - i : i][0], a_q[i]};
    assign q[i] = s[i][FORM == 2 && i == 0 ? 0 : 2];
  end
endmodule

// Declared in the module and written in a generate block.
module stage_count_generate3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  if (1) begin : g_sync
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) s <= '1; else s <= {s[1:0], a_q};
  end
  assign q = s[2];
endmodule

// The edge detector reads the last two stages, so only the first two settle the value.
module stage_count_loop_edge (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic s [0:3];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  assign s[0] = a_q;
  always_ff @(posedge clk_b) for (int i = 1; i < 4; i++) s[i] <= s[i-1];
  assign q = s[2] & ~s[3];
endmodule

// The first stage takes the inverse, which counts as logic in front of the synchronizer.
module stage_count_loop_inverse (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) begin s[0] <= ~a_q; for (int i = 1; i < 3; i++) s[i] <= s[i-1]; end
  assign q = s[2];
endmodule

// Not synchronizers: each form passes the value on too early.
module stage_count_loop_form #(parameter int FORM = 0) (
    input logic clk_a, clk_b, rst_n, d, en, output logic q);
  logic a_q;
  logic [4:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  if (FORM == 0) begin : g_blocking // one edge sets all of the stages
    always_ff @(posedge clk_b) begin s[0] = a_q; for (int i = 1; i < 5; i++) s[i] = s[i-1]; end
    assign q = s[4];
  end else if (FORM == 1) begin : g_whole // the logic behind them reads every stage
    always_ff @(posedge clk_b) for (int i = 0; i < 5; i++) s[i] <= i == 0 ? a_q : s[i-1];
    assign q = ^s;
  end else if (FORM == 2) begin : g_edges // two pins move the value on
    always_ff @(posedge clk_b or posedge en) for (int i = 0; i < 5; i++) s[i] <= i == 0 ? a_q : s[i-1];
    assign q = s[4];
  end else if (FORM == 3) begin : g_element // another element of the array reads the first stage
    always_ff @(posedge clk_b) for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a_q : s[i-1];
    assign s[4:3] = {s[0] & ~s[1], 1'b0};
    always_ff @(posedge clk_b) q <= s[4];
  end else if (FORM == 4) begin : g_pulse // each stage goes back to 0 after one clock
    always_ff @(posedge clk_b) for (int i = 0; i < 5; i++) s[i] <= (i == 0 ? a_q : s[i-1]) & ~s[i];
    assign q = s[4];
  end else if (FORM == 5) begin : g_logic // logic after the first flop, s[3]
    assign s[4] = a_q;
    always_ff @(posedge clk_b) for (int i = 0; i < 4; i++) s[i] <= i == 3 ? s[4] : s[i+1] & en;
    assign q = s[0];
  end else if (FORM == 6) begin : g_fork // two elements take the first stage, and can differ
    always_ff @(posedge clk_b) for (int i = 0; i < 5; i++) s[i] <= i == 0 ? a_q : s[(i-1)/2];
    assign q = s[1] ^ s[2];
  end else if (FORM == 7) begin : g_ways // two lanes shift in opposite ways, and q reads the first stage of one
    logic [1:0] w [2:0];
    always_ff @(posedge clk_b)
      for (int i = 0; i < 3; i++) w[i] <= {i == 0 ? a_q : w[i-1][1], i == 2 ? a_q : w[i+1][0]};
    assign q = &w[2];
  end else begin : g_lanes // one lane skips a stage
    logic [1:0] w [2:0];
    always_ff @(posedge clk_b) begin
      for (int i = 0; i < 3; i++) w[i] <= i == 0 ? {2{a_q}} : w[i-1];
      w[1][0] <= a_q;
    end
    assign q = &w[2];
  end
endmodule

// An enable, which counts two stages, and in form 3 a clock gate. Two flops read the last stage. The enable
// of form 2 is of the other clock. In forms 4 and 5, the first stage holds or clears the last one.
module stage_count_enable #(parameter int FORM = 0) (input logic clk_a, clk_b, rst_n, d, en, output logic q, p);
  logic a_q, b_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {a_q, b_q} <= '0; else {a_q, b_q} <= {d, en};
  if (FORM == 0) begin : g_loop
    always_ff @(posedge clk_b) if (en) for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a_q : s[i-1];
  end else if (FORM == 1) begin : g_vector
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) s <= '0; else if (en) s <= {s[1:0], a_q};
  end else if (FORM == 2) begin : g_foreign
    always_ff @(posedge clk_b) if (b_q) s <= {s[1:0], a_q};
  end else if (FORM == 4) begin : g_own_hold
    always_ff @(posedge clk_b) s <= s[0] | en ? {s[1:0], a_q} : s;
  end else if (FORM == 5) begin : g_own_clear
    always_ff @(posedge clk_b) s <= {3{~(s[0] & en)}} & {s[1:0], a_q};
  end else begin : g_gate
    logic open;
    always_latch if (!clk_b) open = en;
    wire gclk = clk_b & open;
    always_ff @(posedge gclk) for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a_q : s[i-1];
  end
  always_ff @(posedge clk_b) begin q <= s[2]; p <= s[2]; end
endmodule

// Not a synchronizer either: the loop feeds the last stage back.
module stage_count_loop_feedback (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a_q ^ s[2] : s[i-1];
  assign q = s[2];
endmodule

// A bit of the other clock clears every stage, so it reaches the last one at once, also through a
// primitive, which is not modelled.
module stage_count_loop_cleared #(parameter bit PRIMITIVE = 0) (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic [1:0] a_q, v;
  logic [2:0] s;
  wire copy;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= '0; else a_q <= {a_q[0], d};
  buf u_copy (copy, a_q[1]);
  assign v = {PRIMITIVE ? copy : a_q[1], a_q[0]};
  always_ff @(posedge clk_b) for (int i = 0; i < 3; i++) s[i] <= v[1] & (i == 0 ? v[0] : s[i-1]);
  assign q = s[2];
endmodule

// The first stage is also read before it settles.
module stage_count_loop_tap (input logic clk_a, clk_b, rst_n, d, output logic q, early);
  logic a_q;
  logic [2:0] s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) begin
    s[0] <= a_q;
    for (int i = 1; i < 3; i++) s[i] <= s[i-1];
    early <= s[0];
  end
  assign q = s[2];
endmodule

// Only assertions read the first stage.
module stage_count_asserted3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  logic s [3];
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) begin s[0] <= a_q; for (int i = 1; i < 3; i++) s[i] <= s[i-1]; end
  assert property (@(posedge clk_b) !$isunknown(s[0]));
  always_ff @(posedge clk_b) assert (!$isunknown(s[0]));
  assign q = s[2];
endmodule

// A loop in a generate block. The name of the block leads to its last stage, or to its first one.
module stage_count_scope3 #(parameter int READ = 2) (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  if (1) begin : g_sync
    logic [2:0] s;
    always_ff @(posedge clk_b) begin s[0] <= a_q; for (int i = 1; i < 3; i++) s[i] <= s[i-1]; end
  end
  assign q = g_sync.s[READ];
endmodule

module stage_count_scope_first (input logic clk_a, clk_b, rst_n, d, output logic q);
  stage_count_scope3 #(.READ(0)) u (.*);
endmodule

// Another module reads the first stage of such a loop, through its path or a modport.
module stage_count_loop_probe (input logic clk_a, clk_b, rst_n, d, output logic q, early);
  stage_count_loop3 u (.*);
  always_ff @(posedge clk_b) early <= u.s[0];
endmodule

interface stage_count_if (input logic clk, d);
  logic [2:0] s;
  always_ff @(posedge clk) begin s[0] <= d; for (int i = 1; i < 3; i++) s[i] <= s[i-1]; end
  modport rx (input s);
endinterface
module stage_count_if_reader (input logic clk, stage_count_if.rx i, output logic q);
  always_ff @(posedge clk) q <= i.s[0];
endmodule
module stage_count_modport_first (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_if u_if (.clk(clk_b), .d(a_q));
  stage_count_if_reader u_r (.clk(clk_b), .i(u_if), .q);
endmodule

// Another module reads the first stage of a shift register through its path.
module stage_count_shift_probe (input logic clk_a, clk_b, rst_n, d, output logic q, early);
  logic a_q, settled;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_shift_sync #(.STAGES(3)) u_s (.clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(settled));
  always_ff @(posedge clk_b) begin q <= settled; early <= u_s.reg_q[0]; end
endmodule

// A variable of a package holds the stages. Any module can read the first one.
package stage_count_pkg;
  logic [2:0] s;
endpackage
module stage_count_package (input logic clk_a, clk_b, rst_n, d, output logic q);
  import stage_count_pkg::s;
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b) for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a_q : s[i-1];
  assign q = s[2];
endmodule
