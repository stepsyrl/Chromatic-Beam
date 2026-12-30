// The writer behind ModRetro's own system_monitor: bytes in and out exactly as on the wire to the ESP32.
`timescale 1ns/1ps
module tb_link;
    reg clk = 0; always #29.8 clk = ~clk;
    reg gclk = 0; always @(posedge clk) gclk <= ~gclk;
    reg reset = 1, ready = 0; reg menu = 1;
    reg [7:0] rxd = 0; reg rxv = 0; wire [7:0] txd; wire txv; reg busy = 0; integer bc = 0;
    wire cv, dv, tog, active, rd, wr, dir, mdis; wire [79:0] ld, rsp; wire [15:0] a; wire [7:0] dout, D; wire [8:0] mb;
    assign D = dir ? 8'hzz : dout; pulldown pd [7:0] (D);
    system_monitor m (.appear_off(1'b0), .clk(gclk), .reset(reset), .BTN_A(1'b0), .BTN_B(1'b0), .BTN_DPAD_DOWN(1'b0), .BTN_DPAD_LEFT(1'b0), .BTN_DPAD_RIGHT(1'b0), .BTN_DPAD_UP(1'b0),
        .BTN_MENU(menu), .BTN_SEL(1'b0), .BTN_START(1'b0), .menuDisabled(mdis), .LCD_INIT_DONE(1'b1), .hAdcReady_r1(1'b0), .hAdcValue_r1(14'd0), .hButtons(9'd0), .MCU_buttons(mb), .hVolume(7'd0),
        .pmic_sys_status(8'd0), .temperature(8'd0), .hHeadphones(1'b0), .gSecondEna(1'b0), .gHalfSecondEna(1'b0), .gbc_mode(1'b1), .gpd(64'd0), .uart_rx_data(rxd), .uart_rx_val(rxv), .uart_tx_busy(busy),
        .uart_tx_data(txd), .uart_tx_val(txv), .cw_cmd_val(cv), .cw_data_val(dv), .cw_data(ld), .cw_rsp_toggle(tog), .cw_rsp(rsp), .VERSION_DET(1'b1));
    cart_writer #(.RESET_CYCLES(200)) u (.clk(clk), .reset_n(~reset), .cart_ready(ready), .cmd_val(cv), .cmd(ld[63:0]), .data_val(dv), .data(ld), .rsp_toggle(tog), .rsp(rsp), .active(active), .cart_a(a), .cart_rd(rd), .cart_wr(wr),
        .cart_d_out(dout), .cart_data_dir_e(dir), .cart_d_in(D));
    flash_cart c (.a(a), .rd_n(rd | ~active), .wr_n(wr | ~active), .cs_n(1'b1), .d(D), .dir_e(dir));
    function [7:0] crcs(input [7:0] x, input [7:0] b); integer q; begin crcs = x ^ b; for (q = 0; q < 8; q = q + 1) crcs = crcs[7] ? (crcs << 1) ^ 8'h1D : crcs << 1; end endfunction
    // the ESP32's receiver
    reg [2:0] rs = 0; reg [7:0] rad = 0, rlen = 0, rcrc = 0; integer ri = 0; reg [79:0] pay = 0, ans = 0; integer answers = 0, others = 0, badcrc = 0, buttons = 0;
    always @(posedge gclk) begin
        if (bc > 0) bc <= bc - 1; else busy <= 0;
        if (txv && !busy) begin
            busy <= 1; bc <= 60;
            case (rs)
                0: if (txd == 8'h8F) begin rs <= 1; rcrc <= crcs(8'hFF, 8'h8F); end
                1: begin rad <= txd; rcrc <= crcs(rcrc, txd); rs <= 2; end
                2: begin rlen <= txd; ri <= 0; rcrc <= crcs(rcrc, txd); rs <= (txd > 10) ? 0 : 3; end
                3: begin pay <= {pay[71:0], txd}; rcrc <= crcs(rcrc, txd); ri <= ri + 1; if (ri == rlen - 1) rs <= 4; end
                4: begin rs <= 0; if (txd != rcrc) badcrc <= badcrc + 1; else if (rad == 8'h0A && rlen == 10) begin ans <= pay; answers <= answers + 1; end else begin others <= others + 1; if (rad == 2) buttons <= buttons + 1; end end
            endcase
        end
    end
    reg [7:0] tc; integer i, n0, fails = 0, w, k; reg [7:0] tag = 0;
    task by(input [7:0] b); begin @(posedge gclk); rxd <= b; rxv <= 1; @(posedge gclk); rxv <= 0; tc = crcs(tc, b); repeat (100) @(posedge gclk); end endtask
    task pkt(input [7:0] ad, input integer len, input [79:0] d, input [7:0] spoil); begin tc = 8'hFF; by(8'h8F); by(ad); by(len); for (i = len - 1; i >= 0; i = i - 1) by(d >> (8 * i)); by(tc ^ spoil); end endtask
    task check(input ok, input [8*60-1:0] s); begin if (!ok) fails = fails + 1; $display("%s %0s", ok ? "PASS" : "FAIL", s); end endtask
    task cmdw(input [7:0] op, input [23:0] ad, input [7:0] arg); begin tag = tag + 1; n0 = answers; pkt(8'h20, 8, {op, tag, ad, arg, 16'h4357}, 0); for (w = 0; w < 6000 && (answers == n0 || ans[71:64] != tag); w = w + 1) #1000; if (answers == n0) begin fails = fails + 1; $display("FAIL no answer to %0d", op); end end endtask
    task session(input integer base); begin
        cmdw(0, 0, 0); check(ans[79:72] == 8'h80, "answers");
        cmdw(1, 0, 0); check(ans[79:72] == 8'h81 && ans[31:0] == 32'hBFC91234, "opens and sends the chip ID back whole");
        cmdw(2, base, 8'h30); check(ans[79:72] == 8'h81 && c.mem[base] == 8'hFF, "erases");
        cmdw(3, base, 0); pkt(8'h21, 10, {base[18:3], 64'h1011121314151617}, 8'h01); cmdw(0, 0, 0); check(ans[62:40] == base, "a damaged message changes nothing");
        pkt(8'h21, 10, {base[18:3], 64'h1011121314151617}, 0); pkt(8'h21, 10, {base[18:3] + 16'd1, 64'h8F8F210A8F20FF00}, 0); cmdw(0, 0, 0); check(ans[62:40] == base + 16, "two pieces straight after each other");
        check(c.mem[base] == 8'h10 && c.mem[base + 7] == 8'h17 && c.mem[base + 8] == 8'h8F && c.mem[base + 15] == 8'h00, "the bytes are right, also ones that look like a header");
        pkt(8'h04, 2, 80'h0123, 0); check(m.system_control == 16'h0123, "ModRetro's own settings message still works"); pkt(8'h09, 2, 80'h0008, 0); check(mb == 9'h008, "and so do button presses"); pkt(8'h09, 2, 80'h0, 0);
        cmdw(4, base, 0); check(ans[79:72] == 8'h81, "sends a CRC");
        cmdw(5, 0, 0); check(!active, "closes");
    end endtask
    initial begin
        for (i = 0; i < 23'h40000; i = i + 1) c.mem[i] = i;
        #3000 reset = 0; ready = 1; repeat (200) @(posedge gclk);
        $display("menu closed: %0d", mdis); session(24'h010000);
        menu = 0; repeat (100) @(posedge gclk); menu = 1; repeat (100) @(posedge gclk); check(!mdis, "the menu opens"); n0 = buttons; #20000000; check(buttons > n0 + 3 && badcrc == 0, "the menu gets its buttons");
        session(24'h020000); check(c.errors == 0, "no bus mistake"); check(badcrc == 0, "no damaged answer"); $display("answers %0d, other messages %0d, failures: %0d", answers, others, fails); $finish;
    end
    initial #900000000 begin $display("FAIL too long"); $finish; end
endmodule
