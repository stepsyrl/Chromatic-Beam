// Test model: MBC5 mapper + SST39VF1682 style flash. Complains about anything a real chip would not forgive.
`timescale 1ns/1ps
module flash_cart #(parameter integer SIZE = 23'h40000) (
    input [15:0] a, input rd_n, input wr_n, input cs_n, inout [7:0] d, input dir_e
);
    reg [7:0] mem [0:SIZE-1];
    reg [8:0] bank = 9'd1;
    reg [31:0] id = 32'hBFC91234;
    reg locked = 0; reg dead_byte = 0; reg [22:0] dead_at = 0; reg dies = 0;
    integer errors = 0, programs = 0, erases = 0, ram_selects = 0, writes = 0, k;
    wire [22:0] fa = (a[15:14] == 2'b00) ? {9'd0, a[13:0]} : {bank, a[13:0]};
    reg [3:0] st = 0; reg idmode = 0; reg busy = 0; reg toggle = 0; reg [22:0] busy_a = 0;
    reg [7:0] q;
    wire [7:0] stored = mem[fa];   // outside the always block, which would watch every byte of the array
    always @* begin
        if (busy) q = {1'b0, toggle, 6'd0};
        else if (idmode) case (fa[1:0]) 0: q = id[31:24]; 1: q = id[23:16]; 2: q = id[15:8]; default: q = id[7:0]; endcase
        else q = (fa < SIZE) ? stored : 8'hFF;
    end
    // 70 ns access time: before that the bus shows rubbish
    reg good = 0;
    always @(a or rd_n) begin good = 0; good <= #90 1; end
    assign #5 d = (!rd_n && !a[15]) ? (good ? q : 8'hxx) : 8'hzz;
    always @(posedge rd_n) if (busy) toggle <= ~toggle;

    time t_a = 0, t_d = 0, t_fall = 0, t_rise = 0;
    always @(a) begin
        if (!wr_n) begin errors = errors + 1; $display("ERR address moved during a write %h", a); end
        if (t_rise != 0 && $time - t_rise < 50) begin errors = errors + 1; $display("ERR address hold"); end
        t_a = $time;
    end
    always @(d) t_d = $time;
    always @(negedge cs_n) begin ram_selects = ram_selects + 1; end
    always @(negedge wr_n) begin
        t_fall = $time; writes = writes + 1;
        if ($time - t_a < 100 || $time - t_d < 100) begin errors = errors + 1; $display("ERR setup too short"); end
        if (!rd_n) begin errors = errors + 1; $display("ERR read and write together"); end
        if (dir_e) begin errors = errors + 1; $display("ERR write without driving data"); end
        if (^d === 1'bx) begin errors = errors + 1; $display("ERR unknown data"); end
    end
    always @(negedge rd_n) if (!dir_e) begin errors = errors + 1; $display("ERR both sides drive data"); end
    always @(posedge wr_n) if ($time > 0) begin
        t_rise = $time;
        if ($time - t_fall < 300) begin errors = errors + 1; $display("ERR write pulse %0t", $time - t_fall); end
        if (dir_e) begin errors = errors + 1; $display("ERR data gone too early"); end
        // mapper
        if (a[15:12] == 4'h2) bank[7:0] = d;
        if (a[15:12] == 4'h3) bank[8] = d[0];
        // flash
        if (busy && dies && d == 8'hF0) begin end   // the reset after giving up on a dead chip
        else if (busy) begin errors = errors + 1; $display("ERR write while the chip is busy %h %h", a, d); end
        else if (d == 8'hF0 && st < 3) begin idmode = 0; st = 0; end
        else case (st)
            0: if (fa[11:0] == 12'hAAA && d == 8'hAA) st = 1;
            1: st = (fa[11:0] == 12'h555 && d == 8'h55) ? 2 : 0;
            2: case (d) 8'hA0: st = 3; 8'h80: st = 4; 8'h90: begin idmode = 1; st = 0; end default: st = 0; endcase
            3: begin
                st = 0; programs = programs + 1;
                if (!locked && fa < SIZE) mem[fa] = mem[fa] & ((dead_byte && fa == dead_at) ? (d & 8'hFE) : d);
                busy = 1; busy <= #7000 0;
            end
            4: st = (fa[11:0] == 12'hAAA && d == 8'hAA) ? 5 : 0;
            5: st = (fa[11:0] == 12'h555 && d == 8'h55) ? 6 : 0;
            6: begin
                st = 0;
                if (d == 8'h30 || d == 8'h50) begin
                    erases = erases + 1; busy = 1;
                    if (!locked) for (k = 0; k < SIZE; k = k + 1)
                        if (d == 8'h30 ? (k >> 16) == (fa >> 16) : (k >> 12) == (fa >> 12)) mem[k] = 8'hFF;
                    if (!dies) busy <= #200000 0;
                end
            end
        endcase
    end
endmodule
