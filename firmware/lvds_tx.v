module lvds_tx (
    input           i_rst_b,
    input           i_ddr_clk,
    output reg[1:0] o_ddr_data,

    input           i_fifo_empty,
    output          o_fifo_read_clk,
    output          o_fifo_pull,
    input [31:0]    i_fifo_data,
    input [3:0]     i_sample_gap,
    input           i_tx_state,
    input           i_sync_input,
    input           i_debug_lb,    
    output          o_tx_state_bit,
    output          o_sync_state_bit,
);

    // STATES and PARAMS
    localparam
    tx_state_sync = 1'b0,
    tx_state_tx  = 1'b1;
    localparam sync_duration_frames = 4'd10;   // at least 2.5usec
    localparam zero_frame = 32'b00000000_00000000_00000000_00000000;
    localparam lb_frame =   32'b10000100_00000011_01110000_01001000;
    
    // Internal Registers
    reg [3:0]  r_sync_count;
    reg        r_state;
    reg [3:0]  r_phase_count;
    reg [31:0] r_shift;
    reg        r_pulled;
    reg        r_have_sample;

    // Initial conditions
    initial begin
        r_phase_count = 4'd15;
        r_shift       = zero_frame;
        r_pulled      = 1'b0;
        r_have_sample = 1'b0;
        r_state       = tx_state_sync;
        r_sync_count  = sync_duration_frames;
    end

    assign o_fifo_read_clk = i_ddr_clk;
    assign o_tx_state_bit  = r_state;
    assign o_sync_state_bit = 1'b0;
    assign o_fifo_pull     = r_pulled;

    // Full-cycle synchronous pipeline on posedge i_ddr_clk (tx_fifo also reads on posedge i_ddr_clk):
    //   r_phase_count == 2: assert r_pulled if TX active & !i_fifo_empty
    //   r_phase_count == 1: tx_fifo latches rd_data_o on this posedge; clear r_pulled
    //   r_phase_count == 0: output last 2 bits of current frame & load next 32-bit frame into r_shift
    //   r_phase_count == 15..1: shift out 2 bits MSB-first per clock (no 32:2 mux)
    always @(posedge i_ddr_clk) begin
        if (i_rst_b == 1'b0) begin
            r_phase_count <= 4'd15;
            o_ddr_data    <= 2'b00;
            r_shift       <= zero_frame;
            r_state       <= tx_state_sync;
            r_sync_count  <= sync_duration_frames;
            r_pulled      <= 1'b0;
            r_have_sample <= 1'b0;
        end else begin
            o_ddr_data    <= r_shift[31:30];
            r_phase_count <= r_phase_count - 4'd1;
            r_pulled      <= 1'b0;

            if (r_phase_count == 4'd2) begin
                if (i_debug_lb || !i_tx_state) begin
                    r_have_sample <= 1'b0;
                    if (r_state == tx_state_tx) begin
                        r_state      <= tx_state_sync;
                        r_sync_count <= sync_duration_frames;
                    end
                end else if (r_state == tx_state_tx || r_sync_count == 4'd0) begin
                    if (!i_fifo_empty) begin
                        r_pulled      <= 1'b1;
                        r_have_sample <= 1'b1;
                        r_state       <= tx_state_tx;
                    end else begin
                        r_have_sample <= 1'b0;
                    end
                end else begin
                    r_have_sample <= 1'b0;
                end
                r_shift <= {r_shift[29:0], 2'b00};
            end else if (r_phase_count == 4'd0) begin
                r_have_sample <= 1'b0;
                if (r_have_sample) begin
                    r_shift <= i_fifo_data;
                    if (i_sample_gap != 4'd0) begin
                        r_sync_count <= i_sample_gap;
                        r_state      <= tx_state_sync;
                    end else begin
                        r_state <= tx_state_tx;
                    end
                end else if (i_debug_lb && !i_tx_state && r_sync_count == 4'd0) begin
                    r_shift <= lb_frame;
                    r_state <= tx_state_sync;
                end else begin
                    r_shift <= zero_frame;
                    if (r_state == tx_state_tx) begin
                        // Underrun or aborted TX: re-sync before resuming
                        r_sync_count <= sync_duration_frames;
                        r_state      <= tx_state_sync;
                    end else if (r_sync_count != 4'd0) begin
                        r_sync_count <= r_sync_count - 4'd1;
                    end else if (!i_debug_lb && !i_tx_state) begin
                        r_sync_count <= sync_duration_frames;
                    end
                end
            end else begin
                r_shift <= {r_shift[29:0], 2'b00};
            end
        end
    end
endmodule
