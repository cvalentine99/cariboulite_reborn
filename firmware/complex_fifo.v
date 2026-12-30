module complex_fifo #(
	parameter ADDR_WIDTH = 10,
	parameter WORD_WIDTH = 28,
	parameter USE_ALMOST_FULL = 0
)
(
	input wire 			            wr_rst_b_i,
	input wire 			            wr_clk_i,
	input wire 			            wr_en_i,
	input wire [WORD_WIDTH-1:0]	    wr_data_i,

	input wire 			            rd_rst_b_i,
	input wire 			            rd_clk_i,
	input wire 			            rd_en_i,
	output reg [WORD_WIDTH-1:0]	    rd_data_o,

	output reg 						full_o,
	output reg 						almost_full_o,
	output reg 						empty_o
);

	reg [ADDR_WIDTH-1:0]	wr_addr;
	reg [ADDR_WIDTH-1:0]	wr_addr_gray;
	reg [ADDR_WIDTH-1:0]	wr_addr_gray_rd;
	reg [ADDR_WIDTH-1:0]	wr_addr_gray_rd_r;
	reg [ADDR_WIDTH-1:0]	rd_addr;
	reg [ADDR_WIDTH-1:0]	rd_addr_gray;
	reg [ADDR_WIDTH-1:0]	rd_addr_gray_wr;
	reg [ADDR_WIDTH-1:0]	rd_addr_gray_wr_r;

	initial begin
		wr_addr <= 0;
		wr_addr_gray <= 0;
		full_o <= 0;
		almost_full_o <= 0;
		rd_addr <= 0;
		rd_addr_gray <= 0;
		empty_o <= 1'b1;
	end

	function [ADDR_WIDTH-1:0] gray_conv;
		input [ADDR_WIDTH-1:0] in;
		begin
			gray_conv = {in[ADDR_WIDTH-1], in[ADDR_WIDTH-2:0] ^ in[ADDR_WIDTH-1:1]};
		end
	endfunction

	always @(posedge wr_clk_i or negedge wr_rst_b_i) begin
		if (wr_rst_b_i == 1'b0) begin
			wr_addr <= 0;
			wr_addr_gray <= 0;
		end else if (wr_en_i) begin
			wr_addr <= wr_addr + 1'b1;
			wr_addr_gray <= gray_conv(wr_addr + 1'b1);
		end
	end

	// synchronize read address to write clock domain
	always @(posedge wr_clk_i or negedge wr_rst_b_i) begin
		if (wr_rst_b_i == 1'b0) begin
			rd_addr_gray_wr <= 0;
			rd_addr_gray_wr_r <= 0;
		end else begin
			rd_addr_gray_wr <= rd_addr_gray;
			rd_addr_gray_wr_r <= rd_addr_gray_wr;
		end
	end

	// Almost-full (for TX FIFO only): compare top 4 MSBs of (wr_addr + 1/16 depth)
	// against synchronized rd_addr_gray_wr_r. For ADDR_WIDTH=10 (1024 entries),
	// 1/16 depth = 64 samples (16 us @ 4 MSPS) of skid margin using only a 4-bit adder.
	wire [3:0] wr_top_plus1 = wr_addr[ADDR_WIDTH-1:ADDR_WIDTH-4] + 4'd1;
	wire [3:0] wr_top_plus1_gray = {wr_top_plus1[3], wr_top_plus1[2:0] ^ wr_top_plus1[3:1]};
	wire almost_full_cond = (wr_top_plus1_gray == rd_addr_gray_wr_r[ADDR_WIDTH-1:ADDR_WIDTH-4]);

	always @(posedge wr_clk_i or negedge wr_rst_b_i) begin
		if (wr_rst_b_i == 1'b0) begin
			full_o <= 0;
			almost_full_o <= 0;
		end else begin
			if (wr_en_i) begin
				full_o <= gray_conv(wr_addr + 2) == rd_addr_gray_wr_r;
			end else begin
				full_o <= full_o & (gray_conv(wr_addr + 1'b1) == rd_addr_gray_wr_r);
			end
			if (USE_ALMOST_FULL) begin
				almost_full_o <= full_o | almost_full_cond;
			end else begin
				almost_full_o <= 1'b0;
			end
		end
	end

	always @(posedge rd_clk_i or negedge rd_rst_b_i) begin
		if (rd_rst_b_i == 1'b0) begin
			rd_addr <= 0;
			rd_addr_gray <= 0;
		end else if (rd_en_i) begin
			rd_addr <= rd_addr + 1'b1;
			rd_addr_gray <= gray_conv(rd_addr + 1'b1);
		end
	end

	// synchronize write address to read clock domain
	always @(posedge rd_clk_i or negedge rd_rst_b_i) begin
		if (rd_rst_b_i == 1'b0) begin
			wr_addr_gray_rd <= 0;
			wr_addr_gray_rd_r <= 0;
		end else begin
			wr_addr_gray_rd <= wr_addr_gray;
			wr_addr_gray_rd_r <= wr_addr_gray_rd;
		end
	end

	always @(posedge rd_clk_i or negedge rd_rst_b_i) begin
		if (rd_rst_b_i == 1'b0) begin
			empty_o <= 1'b1;
		end else if (rd_en_i) begin
			empty_o <= gray_conv(rd_addr + 1) == wr_addr_gray_rd_r;
		end else begin
			empty_o <= empty_o & (gray_conv(rd_addr) == wr_addr_gray_rd_r);
		end
	end

	always @(posedge rd_clk_i) begin
		if (rd_en_i) begin
			rd_data_o <= mem[rd_addr];
		end
	end

	always @(posedge wr_clk_i) begin
		if (wr_en_i) begin
			mem[wr_addr] <= wr_data_i;
		end
	end

	reg [WORD_WIDTH-1:0] mem[(1<<ADDR_WIDTH)-1:0];

endmodule
