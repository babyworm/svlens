// Exercise the pinned CPU, the terminal controller cut and all four real slots.
module slots;
    import rstmgr_pkg::*;
    bit clk_i, clk_main_i, rst_ni = 1;
    int step, pad, request, write, jump;
    wire power_n = rst_ni, clock_n = rst_ni, local_rst_n = rst_ni;
    wire req_up = step == 2, ndm = request[0] && step == 33;
    wire reg_we = write[0] && step == 30, reg_error = 0, cpu_regwen_qs = 1;
    wire [5:0] reg_addr = 6'h18;
    wire [31:0] reg_wdata = 1;
    wire [2:0] reset_reqs = 0;
    wire ack_down = 1, low_entry = 0, main_pd_n = 1;
    wire otp_done = 1, otp_idle = 1, lc_done = 1, lc_idle = 1;
    wire flash_idle = 1, rom_done = 1, rom_good = 1;
    wire clk_main_en, clk_main_root, cpu_up;
    wire lc_ctrl_pkg::lc_tx_t fetch;
    wire ibex_pkg::crash_dump_t cpu_dump_i;
    logic [3:0] slot;
    wire [31:0] stored;
    `include "control.svh"
    `include "leaf.svh"
    prim_clock_gating_sync u_main_cg (
        .clk_i(clk_main_i), .rst_ni(clock_n), .test_en_i(1'b0),
        .async_en_i(ip), .en_o(clk_main_en), .clk_o(clk_main_root)
    );
    wire lc_ctrl_pkg::lc_tx_t [0:0] permit, enable;
    prim_lc_sync u_lc_sync (.clk_i(clk_main_root), .rst_ni(cpu_up),
        .lc_en_i(lc_ctrl_pkg::On), .lc_en_o(permit));
    prim_lc_sync u_pwrmgr_sync (.clk_i(clk_main_root), .rst_ni(cpu_up),
        .lc_en_i(fetch), .lc_en_o(enable));

    // Synthetic instruction and data memories. Accept now, respond one cycle later.
    wire ireq, dreq;
    wire [31:0] iaddr, daddr;
    logic ivalid, dvalid;
    logic [31:0] idata;
    function automatic logic [31:0] instruction(input logic [31:0] addr);
        int index;
        index = int'((addr - 32'h8080) >> 2) - pad;
        if (jump[0] && addr == 32'h80f8) return 32'h0100006f;  // jal x0,+16
        if (index < 0) return 32'h00000013;  // nop
        if (index == 0) return 32'h10100093; // addi x1,x0,0x101
        case (index[1:0])
            1: return 32'h34109073;         // csrw mepc,x1
            2: return 32'h0000c103;         // lbu x2,0(x1)
            3: return 32'h00408093;         // addi x1,x1,4
            default: return 32'h00000013;
        endcase
    endfunction
    always_ff @(posedge clk_main_root or negedge cpu_up) begin
        if (!cpu_up) begin
            ivalid <= 0;
            dvalid <= 0;
            idata <= 0;
        end else begin
            ivalid <= ireq;
            dvalid <= dreq;
            idata <= instruction(iaddr);
        end
    end
    ibex_top #(
        `include "params.svh"
    ) u_core (
        .clk_i(clk_main_root), .rst_ni(cpu_up), .test_en_i(1'b0), .scan_rst_ni,
        .ram_cfg_i('0), .hart_id_i('0), .boot_addr_i(32'h8000),
        .instr_req_o(ireq), .instr_gnt_i(ireq), .instr_rvalid_i(ivalid),
        .instr_addr_o(iaddr), .instr_rdata_i(idata), .instr_err_i(1'b0),
        .data_req_o(dreq), .data_gnt_i(dreq), .data_rvalid_i(dvalid), .data_addr_o(daddr),
        .data_rdata_i('0), .data_err_i(1'b0), .data_we_o(), .data_wdata_o(), .data_be_o(),
        .irq_software_i(1'b0), .irq_timer_i(1'b0), .irq_external_i(1'b0),
        .irq_fast_i('0), .irq_nm_i(1'b0), .debug_req_i(1'b0),
        .fetch_enable_i(permit[0] == lc_ctrl_pkg::On && enable[0] == lc_ctrl_pkg::On),
        .crash_dump_o(cpu_dump_i), .alert_minor_o(), .alert_major_o(), .core_sleep_o()
    );

    `define CORE u_core.u_ibex_core
    wire [127:0] sources = {
        `CORE.if_stage_i.pc_id_o, `CORE.if_stage_i.gen_icache.icache_i.output_addr_q, 1'b0,
        `CORE.load_store_unit_i.addr_last_q, `CORE.cs_registers_i.u_mepc_csr.rdata_q};
    logic [127:0] prior;
    wire id_valid = `CORE.if_stage_i.instr_valid_id_o;
    logic valid_at_sample;
    logic [3:0] updates;
    time last_edge;
    always @(posedge u_core.clk) begin
        if (cpu_up && sources != cpu_dump_i) $fatal(1, "Source mapping mismatch");
        prior = sources;
        last_edge = $time;
        updates = {`CORE.if_stage_i.if_id_pipe_reg_we,
            `CORE.if_stage_i.gen_icache.icache_i.output_addr_en,
            `CORE.load_store_unit_i.addr_update, `CORE.cs_registers_i.mepc_en};
        if (step == 35 && updates[1] &&
                (!dreq || daddr != {`CORE.load_store_unit_i.data_addr[31:2], 2'b0}))
            $fatal(1, "Unexpected byte load");
        $display("CPU %0d %032h %04b %08h %08h %08h", step, prior, updates,
            `CORE.cs_registers_i.mepc_d, `CORE.load_store_unit_i.data_addr, daddr);
    end
    `undef CORE

    logic [127:0] pins, readback;
    initial begin
        if (!$value$plusargs("PAD=%d", pad) || !$value$plusargs("NDM=%d", request) ||
                !$value$plusargs("WRITE=%d", write) || !$value$plusargs("JUMP=%d", jump)) $fatal(1, "Missing inputs");
        $dumpfile("slots.vcd");
        $dumpvars(0, slots);
        #1 rst_ni = 0;
        for (step = 1; step <= 35; step++) begin
            repeat (3) begin
                #2 clk_main_i = 1;
                #2 clk_main_i = 0;
            end
            #1;
            $display("CTRL %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d", step,
                ps, cause, ip, clk_main_en, sys_src, cpu_up, armed, dump_capture,
                capture, first_reset, low_power, clk_status, ndmreset_req_q);
            if (step == 1 && (cpu_up || cpu_dump_i[63:0] != 0)) $fatal(1, "Missing startup reset");
            if (step == 35) begin
                if (last_edge != $time - 3 || sources != cpu_dump_i || !cpu_up ||
                        u_cpu_info.slots_q != 0) $fatal(1, "Missing final source edge");
                pins = cpu_dump_i;
                valid_at_sample = id_valid;
            end
            clk_i = 1;
            #1 clk_i = 0;
            if (step == 1) rst_ni = 1;
        end
        // Read each slot with MAIN stopped, after SYS has settled.
        for (int i = 0; i < 4; i++) begin
            slot = 4'(i);
            #1 readback[32*i+:32] = stored;
        end
        if (sources != cpu_dump_i || readback != u_cpu_info.slots_q)
            $fatal(1, "Post-edge pin or slot mismatch");
        $display("SAMPLE %0d %04b %032h %032h %032h %032h %0d %0d %0d",
            valid_at_sample, updates, prior, pins,
            cpu_dump_i, readback, sys_src, cpu_up, armed);
        $finish;
    end
endmodule
