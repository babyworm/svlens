// One MAIN step of the extracted sender and an independent IO sampling step.
// Inputs outside the retained counters, control and synchronizer are free.
module completion # (parameter integer DC = 1) (
    input [3:0] s, good, ack, one, two, req,
    input [2:0] t, input [1:0] idx, cnt,
    input [8:0] page, input [9:0] word,
    input beat, init, ready_a, ready_b, provision, reseeded, done, err, wready, rvalid,
    input [31:0] observed, input [63:0] expected, input [DC-1:0] dc,
    input main_tick, io_tick, sampled, dirty,
    output [3:0] s_d, good_d, ack_d, one_d, two_d,
    output [2:0] t_d, output [1:0] idx_d,
    output [8:0] page_d, page_end, output [9:0] word_d,
    output beat_d, err_set, wipe_done,
    output [7:0] copies,
    output init_ok, inv, inv_d, edge_inv, edge_inv_d, receiver, fired, late, changed, arrived,
    output sticky, no_error_recovery, ordered, first_entry, wait_ok, fastest, progress, bounded,
    output [20:0] position, next_position
);
    cut extracted(.*);
    localparam [3:0] OFF = 5, ON = 10;
    // Every entry has a start and end step. Each page has three fixed steps
    // and 256 iterations of word select, two writes, wait and two read beats.
    localparam integer PAGE = 3 + 256 * (1 + 2 + 1 + 2);
    localparam integer LAST = (1 + 256 + 256) * PAGE + 3 * 2 + 1;

    // The entire count relation must close for any completion, stall or error.
    // Response requires a finished inner controller. A stale error alone
    // could otherwise lower ACK at a later step.
    function automatic valid(
        input [3:0] u, h, a,
        input [2:0] v, input [1:0] i,
        input [8:0] p, input [9:0] w, input b
    );
        reg clean, range_ok, word_ok;
        begin
            clean = v==0 && p==0 && w==0 && !b;
            range_ok = (i==0 ? (p>=2 && p<=3) : p<=256);
            word_ok = !w[0] && w<=512 && (v<=2 ? w==0 : v==3 || w<512);
            if (u<6)
                valid = clean && i==0 && h==ON && a==OFF;
            else if (u==6)
                valid = a==OFF && (h==ON || h==OFF) && i<=2 &&
                    (v==0 ? clean :
                        (v<=6 && range_ok && (v==1 || p < (i==0 ? 3 : 256)) &&
                         word_ok && (v==4 || v==6 || !b)));
            else if (u==7)
                valid = clean && i==2 && h==ON && (a==ON || a==OFF);
            else
                valid = u==8 && clean && i==2 && h==OFF && a==OFF;
        end
    endfunction
    assign init_ok = s==0 && t==0 && idx==0 && page==0 && word==0 && !beat &&
                     good==ON && ack==OFF && one==OFF && two==OFF && !sampled && !dirty;
    assign inv = valid(s,good,ack,t,idx,page,word,beat);
    assign inv_d = valid(s_d,good_d,ack_d,t_d,idx_d,page_d,word_d,beat_d);
    assign sticky = ack!=ON || ack_d==ON;
    assign no_error_recovery = good!=OFF || (good_d==OFF && ack_d==OFF);

    // This coordinate can decrease on a read beat that wraps before done.
    // An upper bound of one on each increase still gives a latency lower bound.
    function automatic [20:0] pos(
        input [3:0] u, a, input [2:0] v, input [1:0] i,
        input [8:0] p, input [9:0] w, input b
    );
        reg [20:0] entry, inside_page, after_start;
        begin
            entry = i==0 ? 0 : i==1 ? PAGE + 2 : 257 * PAGE + 4;
            after_start = entry + 1 + PAGE * (i==0 ? p-2 : p);
            inside_page = after_start + 2 + 3*w;
            if (u<6) pos = 0;
            else if (u==7 || u==8) pos = a==ON ? LAST : LAST-1;
            else case (v)
                0: pos = entry;
                1: pos = after_start;
                2: pos = after_start + 1;
                3: pos = inside_page;
                4: pos = inside_page + 1 + b;
                5: pos = inside_page + 3;
                6: pos = inside_page + 4 + b;
                default: pos = 0;
            endcase
        end
    endfunction
    assign position = pos(s,ack,t,idx,page,word,beat);
    assign next_position = pos(s_d,ack_d,t_d,idx_d,page_d,word_d,beat_d);
    assign first_entry = s>=6 || s_d<6 ||
                         (s_d==6 && t_d==0 && idx_d==0 && good_d==ON && next_position==0);
    assign wait_ok = s>4 || req==ON || s_d<=4;
    wire healthy = (s==6 || s==7) && good==ON;
    assign ordered = next_position <= position+1 && next_position+1 >= position;
    assign bounded = position <= LAST && (ack==ON) == (position==LAST);
    assign fastest = !err_set && wready && done==(t==2 || t==5 || (t==6 && beat)) &&
                     rvalid==(t==6);
    assign progress = !healthy || ((s_d==6 || s_d==7) && good_d==ON &&
                      next_position == position + (ack==OFF));

    // One abstract step may contain either passed edge, both, or neither.
    function automatic edges(input [3:0] a, b, c, input seen, pending);
        edges = (b==ON || b==OFF) && (c==ON || c==OFF) &&
                (a==ON || b==OFF) && (b==ON || c==OFF) &&
                (pending == (a!=b)) && (seen || (b==OFF && c==OFF));
    endfunction
    wire [3:0] a_next = main_tick ? ack_d : ack;
    wire [3:0] b_next = io_tick ? one_d : one;
    wire [3:0] c_next = io_tick ? two_d : two;
    assign edge_inv = edges(ack,one,two,sampled,dirty);
    assign fired = main_tick && ack != ack_d;
    assign late = io_tick && sampled && (dirty || fired);
    assign changed = io_tick && sampled && one!=one_d;
    assign arrived = io_tick && two!=two_d;
    wire dirty_d = (!io_tick && dirty) || fired;
    assign edge_inv_d = edges(a_next,b_next,c_next,sampled || io_tick,dirty_d);
    // One ACK movement can overlap two closed sampling intervals.
    // The first-stage FF changes at most once.
    assign receiver = one_d==ack && two_d==one && copies=={two,two} &&
                      !(dirty && fired) &&
                      ((io_tick && dirty)==(one==OFF && b_next==ON)) &&
                      (late==(changed || (sampled && io_tick && fired))) &&
                      (changed==(io_tick && sampled && one==OFF && ack==ON)) &&
                      (arrived==(io_tick && two==OFF && one==ON));
endmodule
