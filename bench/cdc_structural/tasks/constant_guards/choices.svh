    task automatic choose_if(input logic c, a, b, output logic x);
        if (c) x = a; else x = b;
    endtask

    task automatic choose_case_one(input logic c, a, b, output logic x);
        case (c)
            1'b1: x = a;
            default: x = b;
        endcase
    endtask

    task automatic choose_case_z(input logic c, a, b, output logic x);
        case (c)
            1'bz: x = a;
            default: x = b;
        endcase
    endtask

    task automatic choose_case_item(input logic c, a, b, output logic x);
        case (1'b1)
            c: x = a;
            default: x = b;
        endcase
    endtask

    task automatic choose_mux(input logic c, a, b, output logic x);
        x = c ? a : b;
    endtask

    task automatic choose_swap(input logic c, a, b, output logic x, y);
        if (c) begin
            x = a;
            y = b;
        end else begin
            x = b;
            y = a;
        end
    endtask

    task automatic choose_swap_default(input logic c, a, b, output logic x, y);
        x = b;
        y = a;
        if (c) begin
            x = a;
            y = b;
        end
    endtask

    task automatic choose_swap_if(input logic c, a, b, output logic x, y);
        if (c) x = a; else x = b;
        if (c) y = b; else y = a;
    endtask
