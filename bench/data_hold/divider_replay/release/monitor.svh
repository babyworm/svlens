// SPDX-License-Identifier: MIT
// Added only to the formal copy, inside clock_controls.
logic [1:0] boot = 0;
always @($global_clock) if (boot != 3) boot <= boot + 1;
(* keep *) logic [3:0] parent_count = 0;
always @(posedge p) if (parent_count < 10) parent_count <= parent_count + 1;
(* keep *) logic early_aux = 0;
always @(negedge aux) if (parent_count == 0) early_aux <= 1;

always @* begin
    assume (!mode);
`ifdef TWO
    assume (!aux);
`endif
`ifdef ACTIVE_HIGH
    assume (rst == (boot < 2));
`else
    assume (rst_n == (boot >= 2));
`endif
    if (boot < 3) assume (!p && !aux && !s);
`ifdef SHARED
    assume (aux == p);
`endif
`ifdef PROVE
    if (boot == 3) begin
`ifdef SHARED
        assert (!early_aux);
`endif
`ifdef BLOCKED
        assert (!div && stage1 == 0 && stage2 == 0);
`ifdef LOCAL_HIGH
        assert (sync2);
`else
        assert (!sync2);
`endif
`else
        if (parent_count < 3) assert (stage1 == 0);
        if (parent_count < 10)
            assert (div == (parent_count >= 3 && parent_count[0]));
`endif
    end
`endif
end
