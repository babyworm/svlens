module bytes;
    logic [7:0] stim;
    wire [2:0] a, e, l;
    atlas a0(stim, a);
    ember e0(stim, e);
    lumen l0(stim, l);
    int errors[3];
    initial begin
        for (int i = 0; i < 256; i++) begin
            stim = i[7:0];
            #1;
            if (a !== stim[6:4]) errors[0]++;
            if (e !== stim[2:0]) errors[1]++;
            if (l !== stim[6:4]) errors[2]++;
        end
        $display("atlas %0d", errors[0]);
        $display("ember %0d", errors[1]);
        $display("lumen %0d", errors[2]);
        $finish;
    end
endmodule
