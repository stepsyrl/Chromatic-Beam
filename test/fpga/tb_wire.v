// Every bit on the wire between the ESP32 and the game chip: normal speed, the switch, a fast write, and every way back.
`timescale 1ns/1ps
module tb_wire;
    reg clk = 0; always #29.8 clk = ~clk; reg gclk = 0; always @(posedge clk) gclk <= ~gclk;
    reg reset = 1, ready = 0; reg txd = 1; wire rxd; integer skew = 0; real bitns;
    wire [15:0] rxw; wire rxv; wire [7:0] td; wire tv, busy, cv, dv, tog, active, rd, wr, dir; wire [79:0] ld, rsp; wire [15:0] a; wire [7:0] dout, D, ldiv; assign D = dir ? 8'hzz : dout; pulldown pd [7:0] (D);
    UART2 #(.CLK_FREQ(30'd8388608)) ser (.CLK(gclk), .RST(reset), .UART_TXD(rxd), .UART_RXD(txd), .UART_CTS(1'b0), .BAUD_RATE(32'd115200), .PARITY_BIT(8'd0), .STOP_BIT(8'd0), .DATA_BITS(8'd8), .FAST_DIV(ldiv), .TX_DATA({8'd0, td}), .TX_DATA_VAL(tv), .TX_BUSY(busy), .RX_DATA(rxw), .RX_DATA_VAL(rxv));
    system_monitor m (.appear_off(1'b0), .clk(gclk), .reset(reset), .BTN_A(1'b0), .BTN_B(1'b0), .BTN_DPAD_DOWN(1'b0), .BTN_DPAD_LEFT(1'b0), .BTN_DPAD_RIGHT(1'b0), .BTN_DPAD_UP(1'b0), .BTN_MENU(1'b1), .BTN_SEL(1'b0), .BTN_START(1'b0),
        .LCD_INIT_DONE(1'b1), .hAdcReady_r1(1'b0), .hAdcValue_r1(14'd0), .hButtons(9'd0), .hVolume(7'd0), .pmic_sys_status(8'd0), .temperature(8'd0), .hHeadphones(1'b0), .gSecondEna(1'b0), .gHalfSecondEna(1'b0), .gbc_mode(1'b1), .gpd(64'd0),
        .uart_rx_data(rxw[7:0]), .uart_rx_val(rxv), .uart_tx_busy(busy), .uart_tx_data(td), .uart_tx_val(tv), .cw_cmd_val(cv), .cw_data_val(dv), .cw_data(ld), .cw_rsp_toggle(tog), .cw_rsp(rsp), .VERSION_DET(1'b1));
    cart_writer #(.RESET_CYCLES(200), .QUIET_TIMEOUT(100000)) u (.clk(clk), .reset_n(~reset), .cart_ready(ready), .cmd_val(cv), .cmd(ld[63:0]), .data_val(dv), .data(ld), .rsp_toggle(tog), .rsp(rsp), .active(active), .cart_a(a), .cart_rd(rd), .cart_wr(wr), .cart_d_out(dout), .cart_data_dir_e(dir), .cart_d_in(D), .link_div(ldiv));
    flash_cart c (.a(a), .rd_n(rd | ~active), .wr_n(wr | ~active), .cs_n(1'b1), .d(D), .dir_e(dir));
    function [7:0] crcs(input [7:0] x, input [7:0] b); integer q; begin crcs = x ^ b; for (q = 0; q < 8; q = q + 1) crcs = crcs[7] ? (crcs << 1) ^ 8'h1D : crcs << 1; end endfunction
    // the ESP32's receiver, sampling the middle of each bit by its own clock
    reg [7:0] b; integer k, st = 0, ri = 0, answers = 0, badcrc = 0; reg [7:0] rad, rlen, rc; reg [79:0] pay, ans = 0;
    always begin
        @(negedge rxd); #(bitns * 1.5); for (k = 0; k < 8; k = k + 1) begin b[k] = rxd; #(bitns); end
        case (st)
            0: if (b == 8'h8F) begin st = 1; rc = crcs(8'hFF, b); end
            1: begin rad = b; rc = crcs(rc, b); st = 2; end
            2: begin rlen = b; rc = crcs(rc, b); ri = 0; st = (b > 10 || b == 0) ? 0 : 3; end
            3: begin pay = {pay[71:0], b}; rc = crcs(rc, b); ri = ri + 1; if (ri == rlen) st = 4; end
            4: begin st = 0; if (rc != b) badcrc = badcrc + 1; else if (rad == 8'h0A) begin ans = pay; answers = answers + 1; end end
        endcase
    end
    task speed(input integer baud); bitns = 1.0e9 / baud * (1.0 + skew / 1000.0); endtask
    reg [7:0] tc, tag = 0; integer i, j, n0, w, fails = 0, was;
    task by(input [7:0] x); begin txd = 0; #(bitns); for (j = 0; j < 8; j = j + 1) begin txd = x[j]; #(bitns); end txd = 1; #(bitns); tc = crcs(tc, x); end endtask
    task pkt(input [7:0] ad, input integer len, input [79:0] d); begin tc = 8'hFF; by(8'h8F); by(ad); by(len); for (i = len - 1; i >= 0; i = i - 1) by(d >> (8 * i)); by(tc); end endtask
    task check(input ok, input [8*70-1:0] s); begin if (!ok) fails = fails + 1; $display("%s %0s", ok ? "PASS" : "FAIL", s); $fflush; end endtask
    task cmdw(input [7:0] op, input [23:0] ad, input [7:0] arg); begin tag = tag + 1; n0 = answers; pkt(8'h20, 8, {op, tag, ad, arg, 16'h4357}); for (w = 0; w < 4000 && (answers == n0 || ans[71:64] != tag); w = w + 1) #1000; if (ans[71:64] != tag) $display("no answer to %0d", op); end endtask
    function [7:0] g(input integer n); g = (n % 37 == 5) ? 8'hFF : (n * 73 + (n >> 7)) & 8'hFF; endfunction
    reg [63:0] p; integer q, z; time t0;
    initial begin
        if (!$value$plusargs("skew=%d", skew)) skew = 0; speed(115200);
        for (z = 0; z < 23'h40000; z = z + 1) c.mem[z] = 8'h5A; #3000 reset = 0; ready = 1; #20000;
        cmdw(0, 0, 0); check(ans[79:72] == 8'h80, "answers at the normal speed");
        cmdw(6, 0, 16); #5000000; check(ldiv == 0, "no fast link while it is closed");
        cmdw(1, 0, 0); check(ans[31:0] == 32'hBFC91234, "opens");
        cmdw(6, 0, 3); check(ans[31:8] != 24'h535044, "refuses a speed that is too high");
        cmdw(6, 0, 16); check(ans[31:0] == 32'h53504410, "agrees to the fast link, in a normal speed answer"); #5000000; check(ldiv == 16, "and switches"); speed(524288);
        cmdw(0, 0, 0); check(ans[79:72] == 8'h81 && ans[71:64] == tag, "answers at the fast speed");
        cmdw(2, 24'h010000, 8'h50); cmdw(3, 24'h010000, 0); t0 = $time;
        for (z = 23'h10000; z < 23'h10200; z = z + 8) begin for (q = 0; q < 8; q = q + 1) p = {p[55:0], g(z + q)}; pkt(8'h21, 10, {z[18:3], p}); end
        cmdw(0, 0, 0); check(ans[79:72] == 8'h81 && ans[62:40] == 23'h10200, "64 pieces without a pause: none lost, none too early"); $display("     %0d us for 512 bytes", ($time - t0) / 1000);
        was = 0; for (z = 23'h10000; z < 23'h10200; z = z + 1) if (c.mem[z] !== g(z)) was = was + 1; check(was == 0 && c.errors == 0, "every byte is right and the flash never complained");
        cmdw(5, 0, 0); check(ans[72] == 0 && ans[71:64] == tag, "closes, answered at the fast speed"); #5000000; check(ldiv == 0, "back to normal by itself"); speed(115200);
        cmdw(0, 0, 0); check(ans[71:64] == tag && ans[79:72] == 8'h80, "answers at the normal speed again");
        cmdw(1, 0, 0); cmdw(6, 0, 16); #5000000; check(ldiv == 16, "fast again"); #11000000; check(ldiv == 0 && active, "nothing heard at that speed: normal again, still open");
        cmdw(0, 0, 0); check(ans[79:72] == 8'h81 && ans[71:64] == tag, "and it carries on");
        cmdw(6, 0, 16); #5000000; ready = 0; #5000000; check(ldiv == 0 && !active, "cartridge pulled out while fast: normal again");
        cmdw(0, 0, 0); check(ans[79:72] == 8'h80 && ans[71:64] == tag, "and it answers");
        $display("skew %0d/1000: failures %0d, damaged messages %0d", skew, fails, badcrc); $finish;
    end
endmodule
