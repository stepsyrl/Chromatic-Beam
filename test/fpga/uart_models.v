// uart_rx.vhd and uart_tx.vhd line by line in Verilog, for the simulator only (8 data bits, no parity, 1 stop bit).
module UART_RX #(parameter P_PARITY_BIT = "none") (input CLK, input RST, input UART_RXD, input [7:0] PARITY_BIT, STOP_BIT, DATA_BITS, input [23:0] DIVIDER_VALUE, input [1:0] DIV_CORRECT, output [15:0] DATA_OUT, output reg DATA_VLD, output reg FRAME_ERROR);
    reg clk_en = 0; reg [23:0] ticks = 0, div = 0; reg [1:0] cor = 0; reg [3:0] n = 0; reg [15:0] d = 0; reg [1:0] s = 0;   // 0 idle 1 start 2 data 3 stop
    wire longer = (n[1:0] == 1 && cor[1]) || (n[1:0] == 2 && cor == 3) || (n[1:0] == 3 && cor != 0);
    assign DATA_OUT = d;
    always @(posedge CLK) begin
        if (s != 0) begin
            if (ticks == (longer ? div : div - 24'd1)) begin ticks <= 0; clk_en <= 0; end
            else begin ticks <= ticks + 1; clk_en <= (ticks == (div >> 1)); end
        end else begin ticks <= 0; clk_en <= 0; end
        if (RST) n <= 0; else if (s == 2 && clk_en) n <= n + 1; else if (s != 2) n <= 0;
        if (RST) d <= 0; else if (clk_en && s == 2) d <= {8'd0, UART_RXD, d[7:1]};
        if (RST) begin div <= 0; cor <= 0; end else if (s == 0) begin div <= DIVIDER_VALUE; cor <= DIV_CORRECT; end
        DATA_VLD <= !RST && s == 3 && clk_en && UART_RXD; FRAME_ERROR <= !RST && s == 3 && clk_en && !UART_RXD;
        if (RST) s <= 0; else case (s) 0: if (!UART_RXD) s <= 1; 1: if (clk_en) s <= 2; 2: if (clk_en && n == 7) s <= 3; 3: if (clk_en) s <= 0; endcase
    end
endmodule
module UART_TX (input CLK, input RST, output reg UART_TXD, input [7:0] PARITY_BIT, STOP_BIT, DATA_BITS, input [23:0] DIVIDER_VALUE, input [1:0] DIV_CORRECT, input [15:0] DATA_IN, input DATA_SEND, output BUSY);
    reg clk_en = 0, den = 0, nen = 0, tb = 0; reg [23:0] ticks = 0, div = 32; reg [1:0] cor = 0, sel = 0; reg [3:0] n = 0; reg [15:0] d = 0; reg [2:0] s = 0;  // 0 idle 1 sync 2 start 3 data 4 stop
    wire longer = (n[1:0] == 1 && cor[1]) || (n[1:0] == 2 && cor == 3) || (n[1:0] == 3 && cor != 0);
    assign BUSY = tb | DATA_SEND; initial UART_TXD = 1;
    always @(posedge CLK) begin
        if (den) begin if (ticks == (longer ? div : div - 24'd1)) begin ticks <= 0; clk_en <= 0; end else begin ticks <= ticks + 1; clk_en <= (ticks == 1); end end else begin ticks <= 0; clk_en <= 0; end
        if (RST) d <= 0; else if (DATA_SEND && !tb) d <= DATA_IN;
        if (RST) begin div <= 32; cor <= 0; end else if (s == 0 || s == 1) begin div <= DIVIDER_VALUE; cor <= DIV_CORRECT; end
        if (RST) n <= 0; else if (nen && clk_en) n <= n + 1; else if (!nen) n <= 0;
        if (RST) UART_TXD <= 1; else case (sel) 1: UART_TXD <= 0; 2: UART_TXD <= d[n]; default: UART_TXD <= 1; endcase
        if (RST) s <= 0; else case (s)
            0: begin tb <= 0; sel <= 0; nen <= 0; den <= 0; if (DATA_SEND) s <= 1; end
            1: begin tb <= 1; sel <= 0; nen <= 0; den <= 1; if (clk_en) s <= 2; end
            2: begin tb <= 1; sel <= 1; nen <= 0; den <= 1; if (clk_en) s <= 3; end
            3: begin tb <= 1; sel <= 2; nen <= 1; den <= 1; if (clk_en && n == 7) s <= 4; end
            default: begin tb <= 0; sel <= 0; nen <= 0; den <= 1; if (DATA_SEND) s <= 1; else if (clk_en) s <= 0; end
        endcase
    end
endmodule
