module smi_ctrl
(
    input               i_rst_b,
    input               i_sys_clk,        // FPGA Clock

    input [4:0]         i_ioc,
    input [7:0]         i_data_in,
    output reg [7:0]    o_data_out,
    input               i_cs,
    input               i_fetch_cmd,
    input               i_load_cmd,

    // FIFO INTERFACE
    output              o_rx_fifo_pull,
    input [31:0]        i_rx_fifo_pulled_data,
    input               i_rx_fifo_empty,

    output              o_tx_fifo_push,
    output reg [27:0]   o_tx_fifo_pushed_data,
    input               i_tx_fifo_full,
    input               i_tx_fifo_almost_full,
    input               i_tx_fifo_empty,
    output              o_tx_fifo_clock,

    // SMI INTERFACE
    input               i_smi_soe_se,
    input               i_smi_swe_srw,
    output reg [7:0]    o_smi_data_out,
    input [7:0]         i_smi_data_in,
    output              o_smi_read_req,
    output              o_smi_write_req,
    output              o_channel,
    output              o_dir,

    // TX CONDITIONAL
    output reg          o_cond_tx,

    output wire [1:0]   o_state
);

    // ---------------------------------
    // MODULE SPECIFIC IOC LIST
    // ---------------------------------
    localparam
        ioc_module_version  = 5'b00000,     // read only
        ioc_fifo_status     = 5'b00001,     // read-only
        ioc_channel_select  = 5'b00010,
        ioc_dir_select      = 5'b00011;

    // ---------------------------------
    // MODULE SPECIFIC PARAMS
    // ---------------------------------
    localparam
        module_version  = 8'b00000010;

    // ---------------------------------------
    // MODULE CONTROL
    // ---------------------------------------
    reg r_channel;
    reg r_dir;

    assign o_channel = r_channel;
    assign o_dir = r_dir;
    always @(posedge i_sys_clk or negedge i_rst_b)
    begin
        if (i_rst_b == 1'b0) begin
            r_dir <= 1'b0;
            r_channel <= 1'b0;
        end else begin
            if (i_cs == 1'b1) begin
                //=============================================
                // READ OPERATIONS
                //=============================================
                if (i_fetch_cmd == 1'b1) begin
                    case (i_ioc)
                        //----------------------------------------------
                        ioc_module_version: o_data_out <= module_version;

                        //----------------------------------------------
                        ioc_fifo_status: begin
                            o_data_out[0] <= i_rx_fifo_empty;
                            o_data_out[1] <= i_tx_fifo_full;
                            o_data_out[2] <= r_channel;
                            o_data_out[3] <= i_tx_fifo_empty;
                            o_data_out[4] <= r_dir;
                            o_data_out[7:5] <= 3'b000;
                        end
                    endcase
                end
                //=============================================
                // WRITE OPERATIONS
                //=============================================
                else if (i_load_cmd == 1'b1) begin
                    case (i_ioc)
                        //----------------------------------------------
                        ioc_channel_select: begin
                            r_channel <= i_data_in[0];
                        end
                        //----------------------------------------------
                        ioc_dir_select: begin
                            r_dir <= i_data_in[0];
                        end
                    endcase
                end
            end
        end
    end


    // ---------------------------------------
    // RX SIDE
    // ---------------------------------------
    reg [4:0] int_cnt_rx;
    reg r_fifo_pull;
    reg r_fifo_pull_1;
    reg r_fifo_pull_trigger;
    reg [31:0] r_fifo_pulled_data;

    wire soe_and_reset;
    assign soe_and_reset = i_rst_b & i_smi_soe_se;
    assign o_smi_read_req = (!i_rx_fifo_empty);
    assign o_rx_fifo_pull = !r_fifo_pull_1 && r_fifo_pull && !i_rx_fifo_empty;

    always @(negedge soe_and_reset)
    begin
        if (i_rst_b == 1'b0) begin
            int_cnt_rx <= 5'd0;
            r_fifo_pull_trigger <= 1'b0;
            r_fifo_pulled_data <= 32'h00000000;
        end else begin
            // trigger the fifo pulling on the second byte
            r_fifo_pull_trigger <= (int_cnt_rx == 5'd8);

            int_cnt_rx <= int_cnt_rx + 8;
            o_smi_data_out <= r_fifo_pulled_data[int_cnt_rx+7:int_cnt_rx];

            // update the internal register as soon as we reach the fourth byte
            if (int_cnt_rx == 5'd24) begin
                r_fifo_pulled_data <= i_rx_fifo_pulled_data;
            end
        end
    end

    always @(posedge i_sys_clk)
    begin
        if (i_rst_b == 1'b0) begin
            r_fifo_pull <= 1'b0;
            r_fifo_pull_1 <= 1'b0;
        end else begin
            r_fifo_pull <= r_fifo_pull_trigger;
            r_fifo_pull_1 <= r_fifo_pull;
        end
    end

    // -----------------------------------------
    // TX SIDE
    // -----------------------------------------
    // 4-byte framing from host (MSB=1 marks Byte 0 / SOF):
    //   Byte 0: [1, TXC, CTX, I12, I11, I10, I9, I8]
    //   Byte 1: [0, I7,  I6,  I5,  I4,  I3,  I2, I1]
    //   Byte 2: [0, I0,  Q12, Q11, Q10, Q9,  Q8, Q7]
    //   Byte 3: [0, Q6,  Q5,  Q4,  Q3,  Q2,  Q1, Q0]
    // Assembled into AT86RF215 32-bit I/Q word:
    //   [31:30]=2'b10, [29:17]=I[12:0], [16]=TXC, [15:14]=2'b01, [13:1]=Q[12:0], [0]=1'b0
    localparam
        tx_state_first  = 2'b00,
        tx_state_second = 2'b01,
        tx_state_third  = 2'b10,
        tx_state_fourth = 2'b11;

    reg [19:0] r_tx_stage;          // {I[12:0], TXC, Q[12:7]} = 20 bits
    reg [1:0]  tx_reg_state;
    reg        modem_tx_ctrl;
    reg        cond_tx_ctrl;
    reg        r_tx_push_toggle;
    reg        r_tx_sync0;
    reg        r_tx_sync1;
    reg        r_tx_sync2;
    wire       swe_and_reset;

    assign o_smi_write_req = !i_tx_fifo_almost_full;
    assign o_tx_fifo_push  = (r_tx_sync1 ^ r_tx_sync2) && !i_tx_fifo_full;
    assign swe_and_reset   = i_rst_b & i_smi_swe_srw;
    assign o_tx_fifo_clock = i_sys_clk;
    assign o_state         = tx_reg_state;

    always @(negedge swe_and_reset)
    begin
        if (i_rst_b == 1'b0) begin
            tx_reg_state          <= tx_state_first;
            r_tx_push_toggle      <= 1'b0;
            modem_tx_ctrl         <= 1'b0;
            cond_tx_ctrl          <= 1'b0;
            o_cond_tx             <= 1'b0;
            r_tx_stage            <= 20'd0;
            o_tx_fifo_pushed_data <= 28'd0;
        end else if (i_smi_data_in[7] == 1'b1) begin
            // Any byte with MSB=1 starts (or immediately resyncs) Byte 0
            modem_tx_ctrl    <= i_smi_data_in[6];
            cond_tx_ctrl     <= i_smi_data_in[5];
            r_tx_stage[19:15]<= i_smi_data_in[4:0];    // I[12:8]
            tx_reg_state     <= tx_state_second;
        end else begin
            case (tx_reg_state)
                tx_state_first: begin
                    tx_reg_state <= tx_state_first;
                end
                tx_state_second: begin
                    r_tx_stage[14:8] <= i_smi_data_in[6:0]; // I[7:1]
                    tx_reg_state     <= tx_state_third;
                end
                tx_state_third: begin
                    r_tx_stage[7]   <= i_smi_data_in[6];    // I[0]
                    r_tx_stage[6]   <= modem_tx_ctrl;       // TXC
                    r_tx_stage[5:0] <= i_smi_data_in[5:0];  // Q[12:7]
                    tx_reg_state    <= tx_state_fourth;
                end
                tx_state_fourth: begin
                    // Packed 28-bit payload: {I[12:0], TXC, Q[12:0], 1'b0}
                    o_tx_fifo_pushed_data <= {r_tx_stage, i_smi_data_in[6:0], 1'b0};
                    r_tx_push_toggle      <= ~r_tx_push_toggle;
                    o_cond_tx             <= cond_tx_ctrl;
                    tx_reg_state          <= tx_state_first;
                end
            endcase
        end
    end

    // 2-FF synchronizer + toggle edge detector into i_sys_clk domain
    always @(posedge i_sys_clk)
    begin
        if (i_rst_b == 1'b0) begin
            r_tx_sync0 <= 1'b0;
            r_tx_sync1 <= 1'b0;
            r_tx_sync2 <= 1'b0;
        end else begin
            r_tx_sync0 <= r_tx_push_toggle;
            r_tx_sync1 <= r_tx_sync0;
            r_tx_sync2 <= r_tx_sync1;
        end
    end

endmodule // smi_ctrl
