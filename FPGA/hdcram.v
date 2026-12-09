
// [HDC] Hard disk buffer: 8 KB, true dual-port, one clock (FPGA/HARD-DISK-PLAN.md).
// Port A = Saturn, port B = STM32. Two byte lanes of 4096 x 8 (4 M9K each), so
// each port can write single bytes. Reads: the address is registered inside the
// M9K, q is valid one clock after the address was presented. Quartus' "true
// dual-port RAM, single clock" template; a write also returns the new data.

module hdcram(
	input clk,
	input [11:0] a_addr, input a_we, input [1:0] a_be, input [15:0] a_din, output [15:0] a_q,
	input [11:0] b_addr, input b_we, input [1:0] b_be, input [15:0] b_din, output [15:0] b_q
);

	hdclane _lo(clk, a_addr, a_we & a_be[0], a_din[ 7:0], a_q[ 7:0],
	                 b_addr, b_we & b_be[0], b_din[ 7:0], b_q[ 7:0]);
	hdclane _hi(clk, a_addr, a_we & a_be[1], a_din[15:8], a_q[15:8],
	                 b_addr, b_we & b_be[1], b_din[15:8], b_q[15:8]);

endmodule


module hdclane(
	input clk,
	input [11:0] a_addr, input a_we, input [7:0] a_d, output reg [7:0] a_q,
	input [11:0] b_addr, input b_we, input [7:0] b_d, output reg [7:0] b_q
);

	reg [7:0] ram[0:4095];

	always @(posedge clk)
	begin
		if(a_we) begin
			ram[a_addr] <= a_d;
			a_q <= a_d;
		end else
			a_q <= ram[a_addr];
	end

	always @(posedge clk)
	begin
		if(b_we) begin
			ram[b_addr] <= b_d;
			b_q <= b_d;
		end else
			b_q <= ram[b_addr];
	end

endmodule
