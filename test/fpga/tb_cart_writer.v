`timescale 1ns/1ps
module tb;
    reg clk = 0; always #29.8 clk = ~clk;       // 16.78 MHz
    reg gclk = 0; always @(posedge clk) gclk <= ~gclk;
    reg reset_n = 0, ready = 0, cmd_val = 0, data_val = 0; reg [79:0] link = 0;
    wire tog, active, rd, wr, dir; wire [79:0] rsp; wire [15:0] a; wire [7:0] dout; wire [7:0] D;
    assign D = dir ? 8'hzz : dout;
    pulldown pd [7:0] (D);
    wire core_reset, quiet;
    cart_writer #(.RESET_CYCLES(100), .ERASE_TIMEOUT(40000), .IDLE_TIMEOUT(60000)) u (
        .clk(clk), .reset_n(reset_n), .cart_ready(ready), .cmd_val(cmd_val), .cmd(link[63:0]), .data_val(data_val), .data(link),
        .rsp_toggle(tog), .rsp(rsp), .active(active), .core_reset(core_reset), .quiet(quiet), .cart_a(a), .cart_rd(rd), .cart_wr(wr), .cart_d_out(dout),
        .cart_data_dir_e(dir), .cart_d_in(D));
    flash_cart c (.a(a), .rd_n(rd | ~active), .wr_n(wr | ~active), .cs_n(1'b1), .d(D), .dir_e(dir));
    integer fails = 0, i, j; reg [7:0] tag = 0; reg last = 0; reg [31:0] crc; reg [63:0] p;
    task check(input ok, input [8*60-1:0] s); begin if (!ok) fails = fails + 1; $display("%s %0s", ok ? "PASS" : "FAIL", s); end endtask
    task val(input isdata); begin @(posedge gclk); if (isdata) data_val <= 1; else cmd_val <= 1; @(posedge gclk); data_val <= 0; cmd_val <= 0; end endtask
    task cmdw(input [7:0] op, input [23:0] ad, input [7:0] arg, input integer maxus);
        begin
            tag = tag + 1; last = tog; link = {link[79:64], op, tag, ad, arg, 16'h4357}; val(0);
            for (j = 0; j < maxus && tog == last; j = j + 1) #1000;
            if (tog == last || rsp[71:64] != tag) begin fails = fails + 1; $display("FAIL no answer to op %0d", op); end
        end
    endtask
    task send(input [22:0] ad, input [63:0] d); begin link = {ad[18:3], d}; val(1); #1200000 ; end endtask
    task sendq(input [22:0] ad, input [63:0] d); begin link = {ad[18:3], d}; val(1); #200000 ; end endtask
    function [7:0] g(input integer n); g = (n % 37 == 5) ? 8'hFF : (n * 73 + (n >> 7)) & 8'hFF; endfunction
    function [31:0] step(input [31:0] x, input [7:0] b); integer q; begin step = x ^ b; for (q = 0; q < 8; q = q + 1) step = step[0] ? (step >> 1) ^ 32'hEDB88320 : step >> 1; end endfunction
    wire [7:0] fl = rsp[79:72]; wire [22:0] nx = rsp[62:40]; wire [31:0] v = rsp[31:0];
    integer was, resets = 0, bad_order = 0; reg qa = 0, qr = 0;
    always @(posedge clk) begin qa <= active; qr <= core_reset; if (core_reset && !qr) resets = resets + 1; if (active !== qa && !core_reset) begin bad_order = bad_order + 1; $display("order: active %b was %b at %0t, timer %0d ready %b", active, qa, $time, u.core_timer, ready); end if ((active || core_reset) && !quiet) bad_order = bad_order + 1; end
    initial begin
        for (i = 0; i < 23'h40000; i = i + 1) c.mem[i] = (i * 31 + 7) & 8'hFF;
        #500 reset_n = 1; #500;
        cmdw(0, 0, 0, 50); check(fl == 8'h80, "answers while closed");
        cmdw(1, 0, 0, 50); check(!active && fl == 8'h80, "will not open without a cartridge");
        ready = 1; #1000;
        cmdw(2, 0, 8'h30, 50); check(c.writes == 0, "nothing happens before OPEN");
        link = {16'd0, 8'd1, 8'd9, 24'd0, 8'd0, 16'h0000}; val(0); #2000; check(!active, "a command without the key is ignored");
        cmdw(1, 0, 0, 50); check(active && fl == 8'h81, "opens"); check(v == 32'hBFC91234, "reads the chip ID"); check(!c.idmode, "chip is back to reading"); #10000 check(!core_reset && quiet, "the game core runs again, off the bus");
        crc = 32'hFFFFFFFF; for (i = 23'h15000; i < 23'h16000; i = i + 1) crc = step(crc, c.mem[i]);
        cmdw(4, 24'h015000, 0, 20000); check(v == ~crc, "CRC of a page in bank 5");
        crc = 32'hFFFFFFFF; for (i = 0; i < 4096; i = i + 1) crc = step(crc, c.mem[i]);
        cmdw(4, 0, 0, 20000); check(v == ~crc, "CRC of the first page");
        cmdw(2, 24'h010000, 8'h77, 50); check(c.erases == 0, "refuses an unknown erase command");
        cmdw(2, 24'h010000, 8'h30, 2000); check(fl == 8'h81 && c.erases == 1, "erases"); check(c.mem[23'h10000] == 8'hFF && c.mem[23'h1FFFF] == 8'hFF, "the whole 64 KB is empty"); check(c.mem[23'h0FFFF] != 8'hFF && c.mem[23'h20000] == 8'h07, "its neighbours are not");
        cmdw(3, 24'h013FC0, 0, 50); check(nx == 23'h13FC0, "goes to an address");
        for (i = 23'h13FC0; i < 23'h14040; i = i + 8) begin for (j = 0; j < 8; j = j + 1) p = {p[55:0], g(i + j)}; sendq(i, p); end
        cmdw(0, 0, 0, 50); check(nx == 23'h14040 && fl == 8'h81, "writes across a bank border");
        was = 0; for (i = 23'h13FC0; i < 23'h14040; i = i + 1) if (c.mem[i] !== g(i)) was = was + 1; check(was == 0, "every byte is right"); check(c.mem[23'h13FBF] == 8'hFF && c.mem[23'h14040] == 8'hFF, "nothing beside them");
        was = c.programs; sendq(23'h14038, 64'h0); sendq(23'h14048, 64'h0); cmdw(0, 0, 0, 50); check(nx == 23'h14040 && c.programs == was, "a repeated or a skipped piece is ignored");
        sendq(23'h14040, 64'hFFFFFFFFFFFFFFFF); cmdw(0, 0, 0, 50); check(nx == 23'h14048 && c.programs == was, "empty bytes are not written, only checked");
        link = {13'd0, 3'd0, 64'h0}; link = {16'h2809, 64'h1122334455667788}; val(1); #3000; link = {16'h2809, 64'h0}; val(1); #200000; cmdw(0, 0, 0, 50); check(fl[6] && nx == 23'h14050, "a piece that comes too early is dropped and reported");
        cmdw(3, 24'h014000, 0, 50); sendq(23'h14000, 64'h0102030405060708); cmdw(0, 0, 0, 50); check(fl[3] && nx == 23'h14000 + 0 || fl[3], "writing over old data fails the check"); was = c.programs; sendq(nx, 64'h0); check(c.programs == was, "and it stops there");
        cmdw(3, 24'h015000, 0, 50); check(!fl[3], "going to an address clears the error"); c.dead_byte = 1; c.dead_at = 23'h15002; sendq(23'h15000, 64'h0303030303030303); cmdw(0, 0, 0, 50); check(fl[3] && nx == 23'h15002, "a broken byte is found, at the right place"); c.dead_byte = 0;
        c.locked = 1; cmdw(2, 24'h020000, 8'h30, 2000); check(c.mem[23'h20000] == 8'h07, "locked cartridge: unchanged"); c.locked = 0;
        // busy
        tag = tag + 1; link = {link[79:64], 8'd2, tag, 24'h030000, 8'h30, 16'h4357}; val(0); #20000; cmdw(0, 0, 0, 50); check(fl[1], "says it is busy while erasing"); #300000;
        c.dies = 1; cmdw(3, 24'h0, 0, 50); cmdw(2, 24'h030000, 8'h30, 5000); check(fl[2] && !fl[1], "gives up on a chip that never finishes"); c.dies = 0; c.busy = 0;
        cmdw(5, 0, 0, 50); check(!active && fl[0] == 0, "closes"); check(c.bank == 9'd1, "bank is back to 1");
        cmdw(1, 0, 0, 50); #5000000; check(!active, "closes by itself when the ESP32 goes quiet");
        cmdw(1, 0, 0, 50); link = {16'd0, 8'd4, 8'd1, 24'h0, 8'h0, 16'h4357}; val(0); #30000; ready = 0; #500; check(!active && rd && wr && dir, "cartridge pulled out: lets go at once"); ready = 1; #1000; cmdw(1, 0, 0, 50); check(active && v == 32'hBFC91234, "works again after that");
        check(bad_order == 0 && resets >= 4, "the core is always in reset when the bus changes hands");
        check(c.errors == 0, "no timing or bus mistake seen by the cartridge"); $display("resets %0d, bad order %0d", resets, bad_order); $display("chip writes %0d, bytes programmed %0d, failures: %0d", c.writes, c.programs, fails); $finish;
    end
    initial #90000000 begin $display("FAIL test took too long"); $finish; end
endmodule
