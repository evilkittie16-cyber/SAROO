`timescale 1ns/1ps
// [HDC] Top-level test of the hard disk controller (FPGA/HARD-DISK-PLAN.md):
// the whole SSMaster with a muxed-FMC master (STM32) and an A-bus master
// (Saturn). Checks the buffer from both sides, the registers, busy and the
// STM32 interrupt, and that the old registers neither alias nor change.
module tb;
	reg clk50 = 0;
	always #10 clk50 = ~clk50;

	// STM32 FMC
	reg  [7:0]  st_addr = 0;
	reg  [15:0] st_ad_o = 0;
	reg         st_ad_oe = 0;
	wire [15:0] st_ad = st_ad_oe ? st_ad_o : 16'hzzzz;
	reg st_cs = 1, st_rd = 1, st_wr = 1, st_ale = 1, st_bl0 = 1, st_bl1 = 1;
	wire st_wait;
	reg st_gpio0 = 0;	// FPGA NRESET
	wire st_gpio2;		// ST_IRQ

	// Saturn A-bus
	reg  [23:0] ss_addr = 0;
	reg  [15:0] ss_d_o = 0;
	reg         ss_d_oe = 0;
	wire [15:0] ss_data = ss_d_oe ? ss_d_o : 16'hzzzz;
	reg ss_cs0 = 1, ss_cs1 = 1, ss_cs2 = 1, ss_rd = 1, ss_wr0 = 1, ss_wr1 = 1;
	wire ss_wait, ss_irq;

	wire [15:0] sd_dq;
	wire [12:0] sd_a; wire [1:0] sd_ba, sd_dqm;
	wire sd_cke, sd_clk, sd_cs, sd_we, sd_cas, sd_ras;

	SSMaster dut(
		.CLK_50M(clk50),
		.SD_CKE(sd_cke), .SD_CLK(sd_clk), .SD_CS(sd_cs), .SD_WE(sd_we), .SD_CAS(sd_cas), .SD_RAS(sd_ras),
		.SD_ADDR(sd_a), .SD_BA(sd_ba), .SD_DQM(sd_dqm), .SD_DQ(sd_dq),
		.PSRAM_CS(),
		.SS_MCLK(1'b0), .SS_RST(1'b1),
		.SS_SCLK(1'b0), .SS_SSEL(), .SS_BCK(), .SS_LRCK(), .SS_SD(),
		.SS_FC0(1'b1), .SS_FC1(1'b1), .SS_TIM0(1'b1), .SS_TIM1(1'b1), .SS_TIM2(1'b1), .SS_AAS(1'b1),
		.SS_ADDR(ss_addr), .SS_DATA(ss_data), .SS_CS0(ss_cs0), .SS_CS1(ss_cs1), .SS_CS2(ss_cs2),
		.SS_RD(ss_rd), .SS_WR0(ss_wr0), .SS_WR1(ss_wr1), .SS_WAIT(ss_wait), .SS_IRQ(ss_irq),
		.SS_DATA_OE(), .SS_DATA_DIR(), .SS_OUTEN(),
		.ST_CLK(1'b0), .ST_AD(st_ad), .ST_ADDR(st_addr), .ST_CS(st_cs), .ST_RD(st_rd), .ST_WR(st_wr),
		.ST_BL0(st_bl0), .ST_BL1(st_bl1), .ST_ALE(st_ale), .ST_WAIT(st_wait),
		.ST_GPIO0(st_gpio0), .ST_GPIO2(st_gpio2), .ST_GPIO3(1'b0),
		.ST_MCLK(1'b0), .ST_BCK(1'b0), .ST_LRCK(1'b0), .ST_SDO(1'b0),
		.LED0(), .LED1(),
		.EPCS_CS(), .EPCS_CLK(), .EPCS_DI(), .EPCS_DO(1'b1)
	);

	integer errors = 0;

	// FMC muxed async access: NADV (ST_ALE) low with the address, address
	// latched on its rising edge; then NWE/NOE with the data, held until NWAIT
	// (ST_WAIT) is high again, plus a few ns.
	task fmc_write(input [31:0] a, input [15:0] d);
		begin
			st_cs = 0; st_addr = a[24:17]; st_ad_o = a[16:1]; st_ad_oe = 1; st_ale = 0;
			#12 st_ale = 1;
			#3  st_ad_o = d; st_wr = 0; st_bl0 = 0; st_bl1 = 0;
			#10 wait(st_wait == 1);
			#15 st_wr = 1; st_bl0 = 1; st_bl1 = 1;
			#5  st_cs = 1; st_ad_oe = 0;
			#20;
		end
	endtask

	task fmc_read(input [31:0] a, output [15:0] d);
		begin
			st_cs = 0; st_addr = a[24:17]; st_ad_o = a[16:1]; st_ad_oe = 1; st_ale = 0;
			#12 st_ale = 1;
			#3  st_ad_oe = 0; st_rd = 0;
			#10 wait(st_wait == 1);
			#5  d = st_ad;
			st_rd = 1;
			#5  st_cs = 1;
			#20;
		end
	endtask

	// Saturn CS2 access (A-bus, slow as a CS2 cycle with waits)
	task ss_write(input [31:0] a, input [15:0] d);
		begin
			ss_addr = a[23:0]; ss_d_o = d; ss_d_oe = 1;
			#5 ss_cs2 = 0; ss_wr0 = 0; ss_wr1 = 0;
			#150 ss_wr0 = 1; ss_wr1 = 1;
			#10 ss_cs2 = 1; ss_d_oe = 0;
			#50;
		end
	endtask

	task ss_read(input [31:0] a, output [15:0] d);
		begin
			ss_addr = a[23:0];
			#5 ss_cs2 = 0; ss_rd = 0;
			#150 d = ss_data;
			ss_rd = 1;
			#10 ss_cs2 = 1;
			#50;
		end
	endtask

	task chk(input [255:0] what, input [15:0] got, input [15:0] want);
		begin
			if (got !== want) begin
				$display("FAIL %0s: got %04h want %04h", what, got, want);
				errors = errors + 1;
			end else
				$display("ok   %0s = %04h", what, got);
		end
	endtask

	reg [15:0] v, v1, v2;
	integer k;

	initial begin
		#3000 st_gpio0 = 1;		// after the PLL has locked
		#2000;

		// old STM32 registers
		fmc_read(32'h60000000, v);  chk("ST ID", v, 16'h5253);
		fmc_write(32'h60000004, 16'h0003);
		fmc_read(32'h60000004, v);  chk("ST_CTRL", v, 16'h0003);
		fmc_write(32'h60000016, 16'h000e);	// EPCS CS/CLK/DI high, sdram bits 0
		fmc_read(32'h60000016, v);  chk("SPI reg", v & 16'h000f, 16'h000f);

		// STM32 buffer writes must not reach the register aliases
		fmc_write(32'h60800004, 16'hbeef);
		fmc_write(32'h60800016, 16'h0000);
		fmc_read(32'h60000004, v);  chk("ST_CTRL after buffer write", v, 16'h0003);
		fmc_read(32'h60000016, v);  chk("SPI reg after buffer write", v & 16'h000f, 16'h000f);
		fmc_read(32'h60800004, v);  chk("ST buffer[4]", v, 16'hbeef);

		// STM32 -> Saturn: same byte order on both sides
		ss_read(32'h25804004, v);   chk("SS buffer[4]", v, 16'hefbe);
		// Saturn -> STM32
		ss_write(32'h25804010, 16'h1234);
		fmc_read(32'h60800010, v);  chk("ST buffer[0x10]", v, 16'h3412);
		// last word of the 8 KB, and its wrap
		fmc_write(32'h60801ffe, 16'ha55a);
		ss_read(32'h25805ffe, v);   chk("SS buffer[0x1ffe]", v, 16'h5aa5);
		// a block both ways
		for (k = 0; k < 16; k = k + 1) fmc_write(32'h60800100 + 2*k, 16'h1000 + k*16'h0101);
		for (k = 0; k < 16; k = k + 1) begin
			ss_read(32'h25804100 + 2*k, v);
			if (v !== {8'h00 + k[7:0], 8'h10 + k[7:0]}) begin $display("FAIL block %0d: %04h", k, v); errors = errors + 1; end
		end

		// Saturn registers: old and new, no alias
		ss_read(32'h25807000, v);   chk("SS ID", v, 16'h5253);
		ss_read(32'h25807004, v);   chk("SS ctrl", v, 16'h0100);
		ss_read(32'h25807040, v);   chk("HD_ID", v, 16'h4844);
		ss_read(32'h25807050, v);   chk("HD_SECT_H before", v, 16'h0000);
		ss_write(32'h25807044, 16'h0001);	// LBA_H (alias of 0x25807004 ctrl)
		ss_write(32'h25807046, 16'h2345);
		ss_write(32'h25807048, 16'h0010);
		ss_read(32'h25807004, v);   chk("SS ctrl after HD writes", v, 16'h0100);
		ss_read(32'h2580704c, v);   chk("HD_STAT idle", v, 16'h0000);
		fmc_read(32'h60000006, v);  chk("ST_STAT idle", v & 16'h000f, 16'h0000);

		// command: busy, interrupt bit, STM32 sees the request
		ss_write(32'h2580704a, 16'h0001);
		ss_read(32'h2580704c, v);   chk("HD_STAT busy", v, 16'h8000);
		fmc_read(32'h60000006, v);  chk("ST_STAT bit 3", v & 16'h000f, 16'h0008);
		if (st_gpio2 !== 0) begin $display("FAIL ST_IRQ without enable"); errors = errors + 1; end
		fmc_write(32'h60000004, 16'h000b);	// interrupt enables incl. bit 3
		#50 if (st_gpio2 !== 1) begin $display("FAIL ST_IRQ not raised"); errors = errors + 1; end else $display("ok   ST_IRQ raised");
		fmc_read(32'h60000044, v);  chk("ST LBA_H", v, 16'h0001);
		fmc_read(32'h60000046, v);  chk("ST LBA_L", v, 16'h2345);
		fmc_read(32'h60000048, v);  chk("ST COUNT", v, 16'h0010);
		fmc_read(32'h6000004a, v);  chk("ST CMD", v, 16'h0001);
		fmc_write(32'h60000006, 16'h0008);	// clear the interrupt bit
		#50 if (st_gpio2 !== 0) begin $display("FAIL ST_IRQ not cleared"); errors = errors + 1; end else $display("ok   ST_IRQ cleared");
		fmc_write(32'h60000050, 16'h0040);	// HD_SECT
		fmc_write(32'h60000052, 16'h1234);
		// [HOLD] the STM32 finishes while the Saturn is reading HD_STAT: the
		// value on the bus must not change within that read
		fork
			begin
				ss_addr = 24'h80704c;
				#5 ss_cs2 = 0; ss_rd = 0;
				#150 v1 = ss_data;
				#1500 v2 = ss_data;
				ss_rd = 1;
				#10 ss_cs2 = 1;
				#50;
			end
			begin
				#400 fmc_write(32'h6000004c, 16'h0003);	// result 3, busy off
			end
		join
		chk("HOLD HD_STAT start of read", v1, 16'h8000);
		chk("HOLD HD_STAT end of read", v2, 16'h8000);
		ss_read(32'h2580704c, v);   chk("HD_STAT done", v, 16'h0003);

		// [HOLD] the 1 us timer: steady through a 3 us read, moved on after
		// (timer and prescaler have no reset: X in simulation, 0 on the chip
		// after configuration; the prescaler is set as the chip would have it)
		dut.ss_timer_feed = 0;
		ss_write(32'h2580700c, 16'h0000);
		#2000;
		ss_addr = 24'h80700e;
		#5 ss_cs2 = 0; ss_rd = 0;
		#150 v1 = ss_data;
		#3000 v2 = ss_data;
		ss_rd = 1;
		#10 ss_cs2 = 1;
		#50;
		chk("HOLD timer through a 3 us read", v2, v1);
		ss_read(32'h2580700e, v);
		if (v - v1 >= 3 && v - v1 <= 5) $display("ok   timer moved on by %0d us", v - v1);
		else begin $display("FAIL timer after the read: %04h, before %04h", v, v1); errors = errors + 1; end
		ss_read(32'h25807000, v);   chk("SS ID after the hold tests", v, 16'h5253);
		ss_read(32'h25807050, v);   chk("HD_SECT_H", v, 16'h0040);
		ss_read(32'h25807052, v);   chk("HD_SECT_L", v, 16'h1234);
		fmc_read(32'h60000004, v);  chk("ST_CTRL at the end", v, 16'h000b);
		fmc_read(32'h60000000, v);  chk("ST ID at the end", v, 16'h5253);

		$display("RESULT %0s: %0d errors", errors ? "FAIL" : "PASS", errors);
		$finish;
	end
endmodule
