// Each step can advance either clock, both clocks, or neither.
// Reset loads are verified zero in the extracted register bank.
module fifo_trace(
    input step, wr_tick, rd_tick, offer, ready, take_new, wr_rst, rd_rst,
    output launch, valid, consume, can_write,
    output reg [14:0] writer,
    output reg [11:0] reader
);
    wire [14:0] wd;
    wire [11:0] rd;
    wr_port wr(.q(writer), .peer(reader[5:3]), .enable(offer), .d(wd), .status(can_write));
    // The read side can see the new Gray pointer on a coincident write.
    // A return sample always sees the pre-edge read pointer.
    wire [2:0] sampled = take_new && wr_tick && !wr_rst ? wd[5:3] : writer[5:3];
    rd_port rd_inst(.q(reader), .peer(sampled), .enable(ready), .d(rd), .status(valid));
    assign launch = wr_tick && !wr_rst && offer && can_write;
    assign consume = rd_tick && !rd_rst && ready && valid;
    always @(posedge step) begin
        if (wr_rst) writer <= 0;
        else if (wr_tick) writer <= wd;
        if (rd_rst) reader <= 0;
        else if (rd_tick) reader <= rd;
    end
endmodule

// One offer can be accepted after common initialization. Compare both
// pointer directions with a single token moving through the two stages.
module latency(
    input step, wr_tick, rd_tick, offer, ready, take_new,
    output launch, valid, consume, matches
);
    wire [14:0] writer;
    wire [11:0] reader;
    wire can_write;
    reg sent, sampled, presented, taken;
    wire push = wr_tick && offer && !sent;
    wire pending = presented && !taken;
    fifo_trace fifo(.step, .wr_tick, .rd_tick, .offer(offer && !sent), .ready, .take_new,
                    .wr_rst(1'b0), .rd_rst(1'b0), .launch, .valid, .consume, .can_write, .writer, .reader);
    always @(posedge step) begin
        sent <= sent || push;
        if (rd_tick) begin
            sampled <= sent || (take_new && push);
            presented <= sampled;
            taken <= taken || (ready && pending);
        end
    end

    // Restrict return stages to zero or one to close induction over full.
    wire feedback = !(|{writer[14:13], writer[11:10], writer[8:7]});
    wire ordered = (!taken || presented) && (!presented || sampled) && (!sampled || sent);
    assign matches = ordered && feedback && can_write && launch == push && valid == pending &&
        consume == (rd_tick && ready && pending) &&
        writer[5:0] == {2'b0, sent, 2'b0, sent} &&
        reader == {2'b0, presented, 2'b0, sampled, 2'b0, taken, 2'b0, taken};
endmodule
