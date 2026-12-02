
///////////////////////////////////////////////////////
// Module: A-Bus read timing monitor                 //
///////////////////////////////////////////////////////
//
// [ABUS_EXP] Phase 1 of the Saturn-owned SDRAM plan. Watches every Saturn CS0
// read and counts how long the FPGA took to put the data on the bus. It only
// observes: nothing here feeds back into the SDRAM path.
//
// Per read (all in mclk clocks, 10ns):
//   L      = clocks from ss_rd_start to the clock the read data is ready
//            (cachebus nwait high again; a line-cache hit gives L = 1).
//   margin = clocks from data ready until CS0 goes inactive. The SCU samples
//            the data shortly before CS0 ends, so a small margin means a near
//            miss and a read whose CS0 ended first (abort) was certainly late.
//
// Counters, chosen with sel and read as one 32-bit value (snapshot taken when
// sel is written, so both halves belong together):
//   0  CS0 reads seen
//   1  largest L seen (bits 7:0)
//   2  smallest margin seen (bits 7:0, 255 = none yet)
//   3  reads whose CS0 ended before the data was ready (late for sure)
//   4  STM32 SDRAM accesses started
//   5  reads with margin <= NEAR_MARGIN clocks
//   6..10  reads that started while an SDRAM refresh was in progress, by the
//          slot that refresh was started in: 6 Saturn refresh cycle (FC1),
//          7 after a Saturn read (after_sat), 8 cache hit, 9 quiet bus,
//          10 forced ([SDRAM_OWN] phase 3 step 1)
//   11  Saturn A-Bus refresh cycles seen (FC1 low)      [step 1c]
//   12  shortest gap between two of them, clocks (0xFFFFFF = none yet)
//   13  longest gap, clocks (saturates at 0xFFFFFF)
//   14  shortest refresh cycle (FC1 low time), clocks
//   15  longest refresh cycle, clocks
//   24..28  SDRAM refreshes issued, by slot: 24 Saturn refresh cycle, 25 after
//           a Saturn read, 26 cache hit, 27 quiet bus, 28 forced
//   16..23  histogram of L around the Sega-timing deadline:
//           16: L <= 7, 17..22: L = 8..13, 23: L >= 14
//
// Calibration (ModelSim, tb_memhub, 2026-12-01): the data is on the bus about
// 10 ns x L + 30..40 ns after CS0. At Sega timing (0x2330) the SCU samples at
// ~140 ns, so L <= 10 is in time and L >= 11 is late; every late read in the
// simulation also showed up as margin <= 2 (counter 5).
//
module abusmon(
	input reset,			// active low
	input clk,
	input cs0,			// Saturn CS0 active (high), straight from the pin (asynchronous)
	input rd_start,			// ss_rd_start: synchronised read start pulse
	input nwait,			// Saturn-port cachebus nwait (1 = data ready / idle)
	input st_op,			// pulse: STM32 SDRAM access started
	input st_blk,			// [SDRAM_LOCK] pulse: STM32 SDRAM access dropped by the lock
	input ref_busy,			// tsdram: a refresh is in progress
	input [2:0] ref_why,		// tsdram: its slot (1..5)
	input fc1,			// Saturn FC1 pin (low = A-Bus refresh cycle), asynchronous
	input [15:0] ss_rst_cnt,	// [PHASE4] Saturn resets seen (SS_RST low >= 1us), since power-up
	input ss_rst_level,		// [PHASE4] SS_RST now
	input clear,			// pulse: clear every counter
	input load,			// pulse: take a snapshot of counter sel
	input [4:0] sel,
	output reg [31:0] value
);

	parameter NEAR_MARGIN = 8'd2;
	// [step 1c-lite] parts that can be left out to keep the FPGA small: the
	// full 1c image (3,343 LEs) broke the SAROO menu on hardware while 1b
	// (2,750) worked, so the design size is a suspect (unconstrained pin timing)
	parameter COLL_STATS = 1;	// reads during refresh, by slot (sel 6-10)
	parameter SLOT_STATS = 1;	// SDRAM refreshes by slot (sel 24-28)
	parameter FC1_STATS  = 1;	// Saturn refresh cycles (sel 11-15)

	// CS0 through the same two-flop delay as ss_rd_start (sscs_s0/s1 in SSMaster.v)
	reg cs0_s0, cs0_s1;
	always @(posedge clk) begin
		cs0_s0 <= cs0;
		cs0_s1 <= cs0_s0;
	end

	reg busy;			// read in progress, data not ready yet
	reg after;			// data ready, waiting for CS0 to end
	reg [4:0] lat;
	reg [7:0] mcnt;

	reg [31:0] n_reads, n_abort, n_st, n_near;
	reg [31:0] n_blk;		// [SDRAM_LOCK] since power-up: 'clear' leaves it
	reg [7:0]  max_lat, min_margin;
	reg [31:0] hist [0:7];		// 32 bits: 24 wrapped within one RAMCART-Stress run
	reg [31:0] coll [1:5];
	reg [5:1]  c_en;		// one-hot, registered: each counter only adds 1 (timing)
	reg [7:0]  h_en;

	// [step 1c] Saturn refresh cycles and SDRAM refreshes by slot
	reg        fc1_s0, fc1_s1, fc1_s2;
	reg [31:0] n_ext;
	reg [23:0] gap, gap_min, gap_max;
	reg [7:0]  flen, flen_min, flen_max;
	reg        seen_ext;
	reg [31:0] rcnt [1:5];
	reg [5:1]  r_en;
	reg        busy_d;

	wire done = busy && lat != 0 && nwait;
	// bin decided one clock before the counter is incremented (timing)
	wire [2:0] bin = (lat <= 5'd7) ? 3'd0 : (lat >= 5'd14) ? 3'd7 : (lat[2:0] - 3'd7);

	integer i;
	always @(negedge reset or posedge clk)
	begin
		if (reset == 0) begin
			busy <= 0; after <= 0; lat <= 0; mcnt <= 0;
			n_reads <= 0; n_abort <= 0; n_st <= 0; n_near <= 0;
			max_lat <= 0; min_margin <= 8'hff; c_en <= 0; h_en <= 0;
			for (i = 0; i < 8; i = i + 1) hist[i] <= 0;
			for (i = 1; i <= 5; i = i + 1) coll[i] <= 0;
			n_blk <= 0;
		end else if (clear) begin
			busy <= 0; after <= 0; lat <= 0; mcnt <= 0;
			n_reads <= 0; n_abort <= 0; n_st <= 0; n_near <= 0;
			max_lat <= 0; min_margin <= 8'hff; c_en <= 0; h_en <= 0;
			for (i = 0; i < 8; i = i + 1) hist[i] <= 0;
			for (i = 1; i <= 5; i = i + 1) coll[i] <= 0;
		end else begin
			if (st_op) n_st <= n_st + 1'b1;
			if (st_blk) n_blk <= n_blk + 1'b1;

			// a read that starts during a refresh, counted by the refresh's slot;
			// histogram of L. Enables are decided one clock earlier (timing).
			for (i = 1; i <= 5; i = i + 1)
				c_en[i] <= rd_start && cs0 && ref_busy && (ref_why == i);
			for (i = 1; i <= 5; i = i + 1)
				if (c_en[i] && COLL_STATS) coll[i] <= coll[i] + 1'b1;
			for (i = 0; i < 8; i = i + 1)
				h_en[i] <= done && (bin == i);
			for (i = 0; i < 8; i = i + 1)
				if (h_en[i]) hist[i] <= hist[i] + 1'b1;

			if (rd_start && cs0) begin
				busy <= 1; after <= 0; lat <= 0;
				n_reads <= n_reads + 1'b1;
			end else if (busy) begin
				if (done) begin
					busy <= 0; after <= 1; mcnt <= 0;
					if ({3'b0, lat} > max_lat) max_lat <= {3'b0, lat};
				end else if (cs0_s1 == 0) begin
					busy <= 0;		// CS0 ended with no data: late
					n_abort <= n_abort + 1'b1;
				end else if (lat != 5'd31) begin
					lat <= lat + 1'b1;
				end
			end else if (after) begin
				if (cs0_s1 == 0) begin
					after <= 0;
					if (mcnt < min_margin) min_margin <= mcnt;
					if (mcnt <= NEAR_MARGIN) n_near <= n_near + 1'b1;
				end else if (mcnt != 8'hff) begin
					mcnt <= mcnt + 1'b1;
				end
			end
		end
	end

	// [step 1c] FC1 through two flops (as ssfc1_s* in SSMaster.v)
	always @(posedge clk) begin
		fc1_s0 <= fc1;
		fc1_s1 <= fc1_s0;
		fc1_s2 <= fc1_s1;
	end
	wire fc1_fall = fc1_s2 && !fc1_s1;	// a refresh cycle starts
	wire fc1_rise = !fc1_s2 && fc1_s1;	// and ends

	always @(negedge reset or posedge clk)
	begin
		if (reset == 0) begin
			n_ext <= 0; gap <= 0; gap_min <= 24'hffffff; gap_max <= 0;
			flen <= 0; flen_min <= 8'hff; flen_max <= 0; seen_ext <= 0;
			r_en <= 0; busy_d <= 0;
			for (i = 1; i <= 5; i = i + 1) rcnt[i] <= 0;
		end else if (clear) begin
			n_ext <= 0; gap <= 0; gap_min <= 24'hffffff; gap_max <= 0;
			flen <= 0; flen_min <= 8'hff; flen_max <= 0; seen_ext <= 0;
			r_en <= 0; busy_d <= 0;
			for (i = 1; i <= 5; i = i + 1) rcnt[i] <= 0;
		end else begin
			// gap between refresh-cycle starts
			if (!FC1_STATS) begin
				// left out: registers stay at their reset values
			end else if (fc1_fall) begin
				n_ext <= n_ext + 1'b1;
				if (seen_ext) begin
					if (gap < gap_min) gap_min <= gap;
					if (gap > gap_max) gap_max <= gap;
				end
				seen_ext <= 1;
				gap <= 0;
			end else if (gap != 24'hffffff) begin
				gap <= gap + 1'b1;
			end
			// length of each refresh cycle (FC1 low)
			if (fc1_fall)
				flen <= 0;
			else if (!fc1_s1 && flen != 8'hff)
				flen <= flen + 1'b1;
			if (fc1_rise) begin
				if (flen < flen_min) flen_min <= flen;
				if (flen > flen_max) flen_max <= flen;
			end
			// SDRAM refreshes issued, by slot (ref_busy rising)
			busy_d <= ref_busy;
			for (i = 1; i <= 5; i = i + 1)
				r_en[i] <= ref_busy && !busy_d && (ref_why == i);
			for (i = 1; i <= 5; i = i + 1)
				if (r_en[i] && SLOT_STATS) rcnt[i] <= rcnt[i] + 1'b1;
		end
	end

	always @(posedge clk)
	begin
		if (load) begin
			case (sel)
			5'd0:    value <= n_reads;
			5'd1:    value <= {24'b0, max_lat};
			5'd2:    value <= {24'b0, min_margin};
			5'd3:    value <= n_abort;
			5'd4:    value <= n_st;
			5'd5:    value <= n_near;
			5'd6:    value <= coll[1];
			5'd7:    value <= coll[2];
			5'd8:    value <= coll[3];
			5'd9:    value <= coll[4];
			5'd10:   value <= coll[5];
			5'd11:   value <= n_ext;
			5'd12:   value <= {8'b0, gap_min};
			5'd13:   value <= {8'b0, gap_max};
			5'd14:   value <= {24'b0, flen_min};
			5'd15:   value <= {24'b0, flen_max};
			5'd24:   value <= rcnt[1];
			5'd25:   value <= rcnt[2];
			5'd26:   value <= rcnt[3];
			5'd27:   value <= rcnt[4];
			5'd28:   value <= rcnt[5];
			5'd29:   value <= n_blk;		// [SDRAM_LOCK] (16-23 are the histogram)
			5'd30:   value <= {16'b0, ss_rst_cnt};	// [PHASE4]
			5'd31:   value <= {31'b0, ss_rst_level};	// [PHASE4]
			default: value <= (sel[4:3] == 2'b10) ? hist[sel[2:0]] : 32'b0;
			endcase
		end
	end

endmodule
