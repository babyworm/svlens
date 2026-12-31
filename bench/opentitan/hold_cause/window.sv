// Inputs are pre-edge values. A simultaneous source update also starts
// the next window, even if the destination does not load on this edge.
module window(
    input wire fast, slow, load, src, src_d, dst,
    output wire violation, changed_capture, bypass
);
    reg valid = 0, prev, dirty = 0;
    wire change = slow && src != src_d;
    always @($global_clock) begin
        dirty <= (!fast && dirty) || change;
        if (fast) begin
            valid <= 1;
            prev <= src;
        end
    end
    wire capture = fast && load;
    assign violation = capture && (!valid || dirty || prev != src || change);
    assign changed_capture = capture && !violation && dst != src;
    assign bypass = capture && valid && prev != src && dst != src;
endmodule
