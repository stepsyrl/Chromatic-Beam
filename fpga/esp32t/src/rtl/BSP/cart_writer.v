// cart_writer.v: writes a game to a ModRetro cartridge, driven by the ESP32 over the system monitor's UART link.
//
// While a session is open the Game Boy core is off the cartridge bus. It is reset once and then reads HALT everywhere,
// so it waits quietly; its picture keeps running, because the menu is drawn on it. Closing resets it again and the game
// starts. Only flash command cycles, the bank registers (2000/3000) and reads are ever issued: cartridge RAM (saves) is
// never selected.
//
// Commands (link address 0x20, 8 bytes, first byte in cmd[63:56]):
//   op, tag, addr[23:16], addr[15:8], addr[7:0], arg, 'C', 'W'
//     0 STATUS   answer at once
//     1 OPEN     take the cartridge, read the flash chip's ID
//     2 ERASE    erase the sector at addr with command byte arg (30 or 50)
//     3 SEEK     the next data byte goes to addr
//     4 CRC      CRC-32 of the 4 KiB at addr
//     5 CLOSE    give the cartridge back and restart the game
//     6 SPEED    arg: clocks per bit (gClk) of the link to the ESP32, 8 or more; 0 is the normal speed. The answer still
//                goes out at the old speed and its value is 'SPD' + arg; the switch follows 4 ms later. The normal speed comes
//                back by itself after CLOSE, when the cartridge goes away, or after 1 s without a valid message.
// Data (link address 0x21, 10 bytes): addr[18:3] of these 8 bytes, then the bytes. Taken only at the next address, so a
// lost or repeated packet changes nothing; the ESP32 reads the next address back and carries on from there.
// Answer (sent after every command): flags, tag, next address (3 bytes), 0, value (4 bytes: ID or CRC)
//   flags: 80 present, 40 a command or data came while busy and was dropped, 08 verify failed, 04 timeout, 02 busy, 01 open
//
// Bus timing in clk cycles (59.6 ns): slower than the SST39VF168x minimum in every phase.
module cart_writer #(
    parameter integer T_SETUP  = 4,
    parameter integer T_PULSE  = 7,
    parameter integer T_HOLD   = 4,
    parameter integer T_ACCESS = 7,
    parameter integer T_GAP    = 4,
    parameter integer RESET_CYCLES  = 16384,      // 1 ms
    parameter integer PROG_TIMEOUT  = 8400,       // 0.5 ms
    parameter integer ERASE_TIMEOUT = 67108864,   // 4 s
    parameter integer SWITCH_DELAY  = 67108,      // 4 ms: the answer has left by then
    parameter integer QUIET_TIMEOUT = 16777216,   // 1 s
    parameter integer IDLE_TIMEOUT  = 268435456   // 16 s without the ESP32: give the cartridge back
) (
    input             clk,
    input             reset_n,
    input             cart_ready,      // powered and inserted; losing it ends the session

    // from the system monitor. *_val may be high for several clk cycles: only the rising edge counts
    input             cmd_val,
    input      [63:0] cmd,
    input             data_val,
    input      [79:0] data,
    output reg        rsp_toggle = 1'b0,
    output reg [79:0] rsp = 80'd0,

    output reg        active = 1'b0,             // the writer owns the bus
    output            core_reset,                // for the Game Boy core
    output            quiet,                     // that reset is ours: the menu and the screen stay on
    output reg [15:0] cart_a = 16'd0,
    output reg        cart_rd = 1'b1,
    output reg        cart_wr = 1'b1,
    output reg  [7:0] cart_d_out = 8'd0,
    output reg        cart_data_dir_e = 1'b1,     // 1: the cartridge drives the data pins
    input       [7:0] cart_d_in,

    output reg  [7:0] link_div = 8'd0             // clocks per bit of the link, 0: normal
);
    localparam [7:0] OP_STATUS = 8'd0, OP_OPEN = 8'd1, OP_ERASE = 8'd2, OP_SEEK = 8'd3, OP_CRC = 8'd4, OP_CLOSE = 8'd5, OP_SPEED = 8'd6;

    // jobs
    localparam [2:0] J_NONE = 3'd0, J_OPEN = 3'd1, J_ERASE = 3'd2, J_PROG = 3'd3, J_CRC = 3'd4, J_CLOSE = 3'd5;
    reg  [2:0] job = J_NONE;
    reg  [4:0] step = 5'd0;

    reg [22:0] next = 23'd0;           // next address to program
    reg [22:0] at = 23'd0;             // address of the running erase or CRC
    reg  [7:0] arg = 8'd0;
    reg  [7:0] tag = 8'd0;
    reg [31:0] value = 32'd0;
    reg [63:0] bytes = 64'd0;
    reg  [2:0] left = 3'd0;
    reg [11:0] count = 12'd0;
    reg        err_drop = 1'b0, err_verify = 1'b0, err_timeout = 1'b0;

    reg        answer_later = 1'b0;    // send the answer next clock, when all its parts are up to date
    reg        again = 1'b0;           // the next step needs no bus cycle before it

    // one bus cycle at a time
    reg        bus_start = 1'b0, bus_write = 1'b0, bus_on = 1'b0, bus_done = 1'b0;
    reg  [5:0] bus_t = 6'd0;
    reg [15:0] bus_a = 16'd0;
    reg  [7:0] bus_d = 8'd0;
    reg  [7:0] bus_q = 8'd0;
    reg  [7:0] poll_first = 8'd0;
    reg        poll_second = 1'b0;
    reg [27:0] timer = 28'd0;
    reg [28:0] idle = 29'd0;
    reg [15:0] core_timer = 16'd0;
    reg        closing = 1'b0;
    reg  [7:0] div_next = 8'd0;
    reg [16:0] switch_timer = 17'd0;
    reg [24:0] quiet_timer = 25'd0;

    assign core_reset = closing || (core_timer != 16'd0);
    assign quiet      = active || core_reset;

    reg  [1:0] cmd_sr = 2'b00, data_sr = 2'b00, ready_sr = 2'b00;
    wire cmd_hit  = (cmd_sr == 2'b01) && (cmd[15:0] == 16'h4357);
    wire data_hit = (data_sr == 2'b01);

    wire [22:0] target = (job == J_PROG) ? next : at;
    wire [15:0] window = {2'b01, target[13:0]};   // CPU address 4000-7FFF of the selected bank
    wire  [7:0] now    = bytes[63:56];
    wire  [7:0] flags  = {1'b1, err_drop, 2'b00, err_verify, err_timeout, job != J_NONE, active};

    function [31:0] crc32(input [31:0] crc, input [7:0] d);
        integer i;
        begin
            crc32 = crc ^ {24'd0, d};
            for (i = 0; i < 8; i = i + 1)
                crc32 = crc32[0] ? ((crc32 >> 1) ^ 32'hEDB88320) : (crc32 >> 1);
        end
    endfunction

    task bus(input w, input [15:0] a, input [7:0] d);
        begin
            bus_start <= 1'b1;
            bus_write <= w;
            bus_a <= a;
            bus_d <= d;
        end
    endtask

    // the last step of a job
    task finish(input answer);
        begin
            job  <= J_NONE;
            step <= 5'd0;
            if (answer) answer_later <= 1'b1;
        end
    endtask
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            active <= 1'b0;
            job <= J_NONE;
            step <= 5'd0;
            bus_start <= 1'b0;
            bus_on <= 1'b0;
            bus_done <= 1'b0;
            cart_rd <= 1'b1;
            cart_wr <= 1'b1;
            cart_data_dir_e <= 1'b1;
            cmd_sr <= 2'b00;
            data_sr <= 2'b00;
            ready_sr <= 2'b00;
            answer_later <= 1'b0;
            again <= 1'b0;
            closing <= 1'b0;
            core_timer <= 16'd0;
            rsp_toggle <= 1'b0;
            link_div <= 8'd0;
            div_next <= 8'd0;
            switch_timer <= 17'd0;
            quiet_timer <= 25'd0;
        end else begin
            cmd_sr   <= {cmd_sr[0], cmd_val};
            data_sr  <= {data_sr[0], data_val};
            ready_sr <= {ready_sr[0], cart_ready};
            bus_start <= 1'b0;
            bus_done  <= 1'b0;
            answer_later <= 1'b0;

            // ------------------------------------------------ bus cycle
            if (bus_start) begin
                bus_on <= 1'b1;
                bus_t  <= 6'd0;
                cart_a <= bus_a;
                cart_d_out <= bus_d;
            end else if (bus_on) begin
                bus_t <= bus_t + 6'd1;
                if (bus_write) begin
                    if (bus_t == 6'd0) cart_data_dir_e <= 1'b0;
                    if (bus_t == T_SETUP) cart_wr <= 1'b0;
                    if (bus_t == T_SETUP + T_PULSE) cart_wr <= 1'b1;
                    if (bus_t == T_SETUP + T_PULSE + T_HOLD) cart_data_dir_e <= 1'b1;
                    if (bus_t == T_SETUP + T_PULSE + T_HOLD + T_GAP) begin bus_on <= 1'b0; bus_done <= 1'b1; end
                end else begin
                    if (bus_t == 6'd0) cart_rd <= 1'b0;
                    if (bus_t == T_ACCESS) begin bus_q <= cart_d_in; cart_rd <= 1'b1; end
                    if (bus_t == T_ACCESS + T_GAP) begin bus_on <= 1'b0; bus_done <= 1'b1; end
                end
            end

            if (timer != 28'd0) timer <= timer - 28'd1;
            if (core_timer != 16'd0) core_timer <= core_timer - 16'd1;

            // ------------------------------------------------ jobs: each step starts one bus cycle and waits for it
            if (job != J_NONE && (bus_done || step == 5'd0)) begin
                step <= step + 5'd1;
                case (job)
                J_OPEN:
                    case (step)
                    5'd0: bus(1'b1, 16'h0000, 8'hF0);              // chip back to reading, cartridge RAM off
                    5'd1: bus(1'b1, 16'h0AAA, 8'hAA);
                    5'd2: bus(1'b1, 16'h0555, 8'h55);
                    5'd3: bus(1'b1, 16'h0AAA, 8'h90);
                    5'd4: bus(1'b0, 16'h0000, 8'h00);
                    5'd5: begin value[31:24] <= bus_q; bus(1'b0, 16'h0001, 8'h00); end
                    5'd6: begin value[23:16] <= bus_q; bus(1'b0, 16'h0002, 8'h00); end
                    5'd7: begin value[15:8]  <= bus_q; bus(1'b0, 16'h0003, 8'h00); end
                    5'd8: begin value[7:0]   <= bus_q; bus(1'b1, 16'h0000, 8'hF0); end
                    default: finish(1'b1);
                    endcase

                J_ERASE:
                    case (step)
                    5'd0: bus(1'b1, 16'h2000, at[21:14]);
                    5'd1: bus(1'b1, 16'h3000, {7'd0, at[22]});
                    5'd2: bus(1'b1, 16'h0AAA, 8'hAA);
                    5'd3: bus(1'b1, 16'h0555, 8'h55);
                    5'd4: bus(1'b1, 16'h0AAA, 8'h80);
                    5'd5: bus(1'b1, 16'h0AAA, 8'hAA);
                    5'd6: bus(1'b1, 16'h0555, 8'h55);
                    5'd7: bus(1'b1, window, arg);
                    5'd8: begin timer <= ERASE_TIMEOUT; poll_second <= 1'b0; bus(1'b0, window, 8'h00); end
                    5'd9: begin                                    // busy while DQ6 changes from read to read
                        poll_first <= bus_q;
                        poll_second <= 1'b1;
                        if (poll_second && poll_first == bus_q) finish(1'b1);
                        else if (timer == 28'd0) begin
                            err_timeout <= 1'b1;
                            bus(1'b1, 16'h0000, 8'hF0);
                            step <= 5'd10;
                        end else begin
                            bus(1'b0, window, 8'h00);
                            step <= 5'd9;
                        end
                    end
                    default: finish(1'b1);
                    endcase

                J_PROG:
                    case (step)
                    5'd0: bus(1'b1, 16'h2000, next[21:14]);
                    5'd1: bus(1'b1, 16'h3000, {7'd0, next[22]});
                    5'd2: begin                                    // FF is what an erased byte already holds
                        if (now == 8'hFF) begin bus(1'b0, window, 8'h00); step <= 5'd8; end
                        else bus(1'b1, 16'h0AAA, 8'hAA);
                    end
                    5'd3: bus(1'b1, 16'h0555, 8'h55);
                    5'd4: bus(1'b1, 16'h0AAA, 8'hA0);
                    5'd5: bus(1'b1, window, now);
                    5'd6: begin timer <= PROG_TIMEOUT; poll_second <= 1'b0; bus(1'b0, window, 8'h00); end
                    5'd7: begin
                        poll_first <= bus_q;
                        poll_second <= 1'b1;
                        if (poll_second && poll_first == bus_q) begin
                            bus(1'b0, window, 8'h00);
                            step <= 5'd8;
                        end else if (timer == 28'd0) begin
                            err_timeout <= 1'b1;
                            bus(1'b1, 16'h0000, 8'hF0);
                            step <= 5'd9;
                        end else begin
                            bus(1'b0, window, 8'h00);
                            step <= 5'd7;
                        end
                    end
                    5'd8: begin
                        if (bus_q != now) begin
                            err_verify <= 1'b1;
                            finish(1'b0);
                        end else begin
                            next  <= next + 23'd1;
                            bytes <= {bytes[55:0], 8'h00};
                            left  <= left - 3'd1;
                            if (left == 3'd0) finish(1'b0);
                            else begin
                                // eight bytes never cross a bank, so it stays selected
                                step <= 5'd2;
                                again <= 1'b1;
                            end
                        end
                    end
                    default: finish(1'b0);
                    endcase

                J_CRC:
                    case (step)
                    5'd0: begin value <= 32'hFFFFFFFF; count <= 12'd0; bus(1'b1, 16'h2000, at[21:14]); end
                    5'd1: bus(1'b1, 16'h3000, {7'd0, at[22]});
                    5'd2: bus(1'b0, window, 8'h00);
                    5'd3: begin
                        value <= crc32(value, bus_q);
                        at    <= at + 23'd1;
                        count <= count + 12'd1;
                        if (count == 12'hFFF) step <= 5'd4;
                        else step <= 5'd2;
                        again <= 1'b1;
                    end
                    default: begin value <= ~value; finish(1'b1); end
                    endcase

                J_CLOSE:
                    case (step)
                    5'd0: bus(1'b1, 16'h0000, 8'hF0);              // chip back to reading, cartridge RAM off
                    5'd1: bus(1'b1, 16'h2000, 8'h01);              // banks as after power-on
                    5'd2: bus(1'b1, 16'h3000, 8'h00);
                    5'd3: begin                                    // the core is in reset before it gets the bus back
                        closing <= 1'b1;
                        timer <= RESET_CYCLES;
                        again <= 1'b1;
                    end
                    5'd4: begin
                        if (timer != 28'd0) begin step <= 5'd4; again <= 1'b1; end
                        else begin
                            active <= 1'b0;
                            closing <= 1'b0;
                            core_timer <= RESET_CYCLES;
                            finish(1'b1);
                        end
                    end
                    default: finish(1'b1);
                    endcase

                default: finish(1'b0);
                endcase
            end

            // ------------------------------------------------ speed of the link
            quiet_timer <= (link_div == 8'd0 || cmd_hit || data_hit || job != J_NONE) ? 25'd0 : quiet_timer + 25'd1;
            if (switch_timer != 17'd0) begin
                switch_timer <= switch_timer - 17'd1;
                if (switch_timer == 17'd1) link_div <= div_next;
            end else if (link_div != 8'd0 && (!active || quiet_timer == QUIET_TIMEOUT)) begin
                div_next <= 8'd0;
                switch_timer <= SWITCH_DELAY;
            end

            // ------------------------------------------------ from the ESP32
            idle <= (!active || cmd_hit || data_hit || job != J_NONE) ? 29'd0 : idle + 29'd1;

            if (active && !ready_sr[1]) begin
                // the cartridge went away: let go at once, there is nothing to tidy up
                active <= 1'b0;
                closing <= 1'b0;
                core_timer <= RESET_CYCLES;
                job <= J_NONE;
                step <= 5'd0;
                bus_start <= 1'b0;
                bus_on <= 1'b0;
                again <= 1'b0;
                cart_rd <= 1'b1;
                cart_wr <= 1'b1;
                cart_data_dir_e <= 1'b1;
            end else if (cmd_hit) begin
                tag <= cmd[55:48];
                if (cmd[63:56] == OP_STATUS) answer_later <= 1'b1;
                else if (job != J_NONE || bus_on || bus_start) begin
                    err_drop <= 1'b1;
                    answer_later <= 1'b1;
                end else if (cmd[63:56] == OP_OPEN && ready_sr[1]) begin
                    active <= 1'b1;
                    if (!active) core_timer <= RESET_CYCLES;
                    err_drop <= 1'b0;
                    err_verify <= 1'b0;
                    err_timeout <= 1'b0;
                    next <= 23'd0;
                    job <= J_OPEN;
                end else if (active) begin
                    at  <= cmd[46:24];
                    arg <= cmd[23:16];
                    case (cmd[63:56])
                    OP_ERASE: if (cmd[23:16] == 8'h30 || cmd[23:16] == 8'h50) job <= J_ERASE; else answer_later <= 1'b1;
                    OP_SEEK:  begin
                        next <= {cmd[46:27], 3'b000};
                        err_verify <= 1'b0;
                        err_timeout <= 1'b0;
                        err_drop <= 1'b0;
                        answer_later <= 1'b1;
                    end
                    OP_CRC:   job <= J_CRC;
                    OP_CLOSE: job <= J_CLOSE;
                    OP_SPEED: begin
                        if (cmd[23:16] == 8'd0 || cmd[23:16] >= 8'd8) begin
                            div_next <= cmd[23:16];
                            switch_timer <= SWITCH_DELAY;
                            value <= {24'h535044, cmd[23:16]};
                        end
                        answer_later <= 1'b1;
                    end
                    default:  answer_later <= 1'b1;
                    endcase
                end else answer_later <= 1'b1;
            end else if (data_hit && active) begin
                if (job != J_NONE || bus_on || bus_start) err_drop <= 1'b1;
                else if (data[79:64] == next[18:3] && !err_verify && !err_timeout) begin
                    bytes <= data[63:0];
                    left  <= 3'd7;
                    job   <= J_PROG;
                end
            end else if (idle == IDLE_TIMEOUT && job == J_NONE) job <= J_CLOSE;

            // a step that needs no bus cycle of its own moves on next clock
            if (again && ready_sr[1]) begin
                again <= 1'b0;
                bus_done <= 1'b1;
            end

            if (answer_later) begin
                rsp <= {flags, tag, 1'b0, next, 8'd0, value};
                rsp_toggle <= ~rsp_toggle;
            end
        end
    end
endmodule
