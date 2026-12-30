// How often the answer about a new speed gets lost while the menu is open or closed. The switch itself must always work.
`timescale 1ns/1ps
module tb_menu;
    reg clk = 0; always #29.8 clk = ~clk; reg gclk = 0; always @(posedge clk) gclk <= ~gclk;
    reg reset = 1, ready = 0, menu = 1; reg txd = 1; wire rxd; integer skew = 0; real bitns;
    wire [15:0] rxw; wire rxv; wire [7:0] td; wire tv, busy, cv, dv, tog, active, rd, wr, dir; wire [79:0] ld, rsp; wire [15:0] a; wire [7:0] dout, D, ldiv; assign D = dir ? 8'hzz : dout; pulldown pd [7:0] (D);
    UART2 #(.CLK_FREQ(30'd8388608)) ser (.CLK(gclk), .RST(reset), .UART_TXD(rxd), .UART_RXD(txd), .UART_CTS(1'b0), .BAUD_RATE(32'd115200), .PARITY_BIT(8'd0), .STOP_BIT(8'd0), .DATA_BITS(8'd8), .FAST_DIV(ldiv), .TX_DATA({8'd0, td}), .TX_DATA_VAL(tv), .TX_BUSY(busy), .RX_DATA(rxw), .RX_DATA_VAL(rxv));
    system_monitor m (.appear_off(1'b0), .clk(gclk), .reset(reset), .BTN_A(1'b0), .BTN_B(1'b0), .BTN_DPAD_DOWN(1'b0), .BTN_DPAD_LEFT(1'b0), .BTN_DPAD_RIGHT(1'b0), .BTN_DPAD_UP(1'b0), .BTN_MENU(menu), .BTN_SEL(1'b0), .BTN_START(1'b0),
        .LCD_INIT_DONE(1'b1), .hAdcReady_r1(1'b0), .hAdcValue_r1(14'd0), .hButtons(9'd0), .hVolume(7'd0), .pmic_sys_status(8'd0), .temperature(8'd0), .hHeadphones(1'b0), .gSecondEna(1'b0), .gHalfSecondEna(1'b0), .gbc_mode(1'b1), .gpd(64'd0),
        .uart_rx_data(rxw[7:0]), .uart_rx_val(rxv), .uart_tx_busy(busy), .uart_tx_data(td), .uart_tx_val(tv), .cw_cmd_val(cv), .cw_data_val(dv), .cw_data(ld), .cw_rsp_toggle(tog), .cw_rsp(rsp), .VERSION_DET(1'b1));
    cart_writer #(.RESET_CYCLES(200), .QUIET_TIMEOUT(3000000)) u (.clk(clk), .reset_n(~reset), .cart_ready(ready), .cmd_val(cv), .cmd(ld[63:0]), .data_val(dv), .data(ld), .rsp_toggle(tog), .rsp(rsp), .active(active), .cart_a(a), .cart_rd(rd), .cart_wr(wr), .cart_d_out(dout), .cart_data_dir_e(dir), .cart_d_in(D), .link_div(ldiv));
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
    task cmdw(input [7:0] op, input [23:0] ad, input [7:0] arg); begin tag = tag + 1; n0 = answers; pkt(8'h20, 8, {op, tag, ad, arg, 16'h4357}); for (w = 0; w < 12000 && (answers == n0 || ans[71:64] != tag); w = w + 1) #1000; if (ans[71:64] != tag) $display("no answer to %0d", op); end endtask
    function [7:0] g(input integer n); g = (n % 37 == 5) ? 8'hFF : (n * 73 + (n >> 7)) & 8'hFF; endfunction
    reg [63:0] p; integer q, z; time t0;
    integer opened = 0, lost = 0, stuck = 0, r;
    initial begin
        if (!$value$plusargs("menu=%d", opened)) opened = 0; speed(115200);
        #3000 reset = 0; ready = 1; #20000;
        if (opened) begin menu = 0; repeat (100) @(posedge gclk); menu = 1; repeat (100) @(posedge gclk); end
        cmdw(1, 0, 0); if (ans[71:64] != tag) $display("FAIL did not open");
        for (r = 0; r < 5; r = r + 1) begin
            #(r * 437000); cmdw(6, 0, 16); if (ans[71:64] != tag) lost = lost + 1;       // waits 4 ms or more
            #6000000; speed(524288); #200000; cmdw(0, 0, 0); if (ans[71:64] != tag) cmdw(0, 0, 0); if (ans[71:64] != tag || ldiv != 16) stuck = stuck + 1;
            cmdw(6, 0, 0); #9000000; speed(115200); #300000; st = 0; if (ldiv != 0) stuck = stuck + 1;
        end
        $display("%s menu %0s: answer lost %0d of 5 times, fast link failed %0d times", stuck == 0 ? "PASS" : "FAIL", opened ? "open" : "closed", lost, stuck); $finish;
    end
endmodule
