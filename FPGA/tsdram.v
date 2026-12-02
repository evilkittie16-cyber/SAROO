
///////////////////////////////////////////////////////
// Module: Tiny SDRAM Controller                     //
///////////////////////////////////////////////////////

module tsdram(
	reset,
	clk,
	reg_sdram,

	ext_refresh,
	cmd_req,
	cmd_prio,
	sat_cs,
	sat_hit,
	stm_ok,
	cmd_ack,
	ref_busy,
	ref_why,
	cmd_mask,
	cmd_addr,
	cmd_din,
	cmd_dout,
	data_valid,

	sd_cke,
	sd_cs,
	sd_ras,
	sd_cas,
	sd_we,
	sd_addr,
	sd_ba,
	sd_dqm,
	sd_din,
	sd_dout,
	sd_oe,
	sat_fc1
);

// cmd_req:
//   00: nop
//   01: write byte
//   11: write word
//   10: read  word

	input reset;
	input clk;
	input [11:0] reg_sdram;

	input ext_refresh;
	input [ 1:0] cmd_req;
	input cmd_prio;		// [ABUS_EXP] 1: request is from the Saturn (served before refresh)
	input sat_cs;		// [ABUS_EXP] Saturn CS0 active (raw, asynchronous)
	input sat_hit;		// [ABUS_EXP] Saturn read served from the line cache (1-clock pulse)
	output stm_ok;		// [ABUS_EXP] Change 5: memhub may start an STM32 access now
	output cmd_ack;
	output ref_busy;		// [SDRAM_OWN] phase 3 step 1: a refresh is in progress
	output [2:0] ref_why;	// [SDRAM_OWN] why it started: 1 ext, 2 after_sat, 3 hit, 4 quiet, 5 force
	input [ 1:0] cmd_mask;
	input [31:0] cmd_addr;
	input [15:0] cmd_din;
	output[15:0] cmd_dout;
	output data_valid;

	output sd_cke;
	output sd_cs;
	output sd_ras;
	output sd_cas;
	output sd_we;
	output[12:0] sd_addr;
	output[ 1:0] sd_ba;
	output[ 1:0] sd_dqm;
	input [15:0] sd_din;
	output[15:0] sd_dout;
	output sd_oe;
	input sat_fc1;		// [SDRAM_OWN] step 1d: Saturn FC1 pin (low = A-Bus refresh cycle), asynchronous

///////////////////////////////////////////////////////
// Module Parameters                                 //
///////////////////////////////////////////////////////

	// default: MT48LC32M16A2-75 512Mb
	// bank(4) x row(8192) x col(1024) 
	parameter tRC  = 7;
	parameter tRAS = 5;
	parameter tRCD = 2;
	parameter tCL  = 2;
	parameter tWR  = 2;
	parameter tRP  = 2;
	parameter tRFC = 7;
	parameter tCK  = 10;

	parameter BL = 4;
	parameter COL_BITS = 10;
	parameter ROW_BITS = 13;

	localparam tPOR_count = (200000/tCK) + 100;
	localparam tREF_count = (64000000/(1<<ROW_BITS))/tCK;


///////////////////////////////////////////////////////
// Address Map                                       //
///////////////////////////////////////////////////////

	// A31 - A26 [A25 - A13] [A12 A11] [A10 - A1] A0
	//           [R12 -  R0] [ B1  B0] [ C9 - C0]      64MB
	//
	// A31 - A25 [A24 - A12] [A11 A10] [ A9 - A1] A0
	//           [R12 -  R0] [ B1  B0] [ C8 - C0]      32MB
	//
	// A31 - A24 [A23 - A12] [A11 A10] [ A9 - A1] A0
	//           [R11 -  R0] [ B1  B0] [ C8 - C0]      16MB
	//
	// A31 - A23 [A22 - A11] [A10  A9] [ A8 - A1] A0
	//           [R11 -  R0] [ B1  B0] [ C7 - C0]       8MB

	localparam BANK_POS = COL_BITS+1;
	localparam ROW_POS  = BANK_POS+2;

//	wire[ROW_BITS-1:0] col_addr = {3'b001, {(10-COL_BITS){1'b0}}, cmd_addr[COL_BITS:1]};
//	wire[1:0] bank_addr = cmd_addr[COL_BITS+2:COL_BITS+1];
//	wire[ROW_BITS-1:0] row_addr = cmd_addr[ROW_BITS+COL_BITS+2:COL_BITS+3];

	wire[1:0] sdtype = reg_sdram[11:10];
	wire[12:0] col_addr =
		(sdtype==2'b11)? {3'b001,   cmd_addr[10:1]} :
		(sdtype==2'b10)? {4'b0010,  cmd_addr[ 9:1]} :
		(sdtype==2'b01)? {4'b0010,  cmd_addr[ 9:1]} :
							  {5'b00100, cmd_addr[ 8:1]} ;
	wire[1:0] bank_addr =
		(sdtype==2'b11)? cmd_addr[12:11] :
		(sdtype==2'b10)? cmd_addr[11:10] :
		(sdtype==2'b01)? cmd_addr[11:10] :
							  cmd_addr[10: 9] ;
	wire[12:0] row_addr =
		(sdtype==2'b11)? cmd_addr[25:13] :
		(sdtype==2'b10)? cmd_addr[24:12] :
		(sdtype==2'b01)? {1'b0, cmd_addr[23:12]} :
							  {1'b0, cmd_addr[22:11]} ;


///////////////////////////////////////////////////////
// Refresh Counter                                   //
///////////////////////////////////////////////////////

	reg[15:0] ref_count;

	// [SIM] declarations moved up for ModelSim (order only)
	reg ref_ack;

	// [ABUS_EXP] Changes 1 and 4: the refresh scheduler is below the main
	// state declarations (it needs m_state and M_POR).


///////////////////////////////////////////////////////
// Main state                                        //
///////////////////////////////////////////////////////

	reg[ 3:0] m_cmd;
	reg[ 1:0] m_dqm;
	reg[ 1:0] m_ba;
	reg[12:0] m_addr;
	reg[15:0] m_dout;
	reg[ 3:0] m_state;
	reg[ 3:0] m_next;
	reg[ 3:0] m_count;
	reg m_cke;
	reg m_oe;
	reg cmd_ack;

	localparam  M_POR=0,
				M_IDLE=1,
				M_WAIT=2,
				M_ACTIVE=3,
				M_REFERSH=4,
				M_READ=5,
				M_READ_END=6,
				M_WRITE=7,
				M_WRITE_WAIT=8;


///////////////////////////////////////////////////////
// [ABUS_EXP] Refresh scheduler (Changes 1 and 4)     //
///////////////////////////////////////////////////////
// Original: a refresh was requested every reg_sdram clocks (7.81us, timer
// restarted by each refresh) and on every Saturn refresh cycle (ext_refresh),
// and in M_IDLE it always went before any waiting request.
//
// Now:
// - The timer keeps running while a refresh is postponed and counts the owed
//   refreshes in ref_debt (the timer still restarts on each refresh, so the
//   average rate is unchanged: >= 1 per 7.81us).
// - Owed refreshes are issued only at moments when a Saturn access is
//   unlikely to arrive during the refresh:
//     after_sat : right after a Saturn READ has finished in the SDRAM (the
//                 Saturn's current cycle, its read-precharge clock and the
//                 next access's synchroniser still have to pass). Not after
//                 writes: no write precharge, the next access can follow;
//     in_hit    : a Saturn read is being answered from the line cache; the
//                 SDRAM is free for the rest of that bus cycle;
//     quiet     : CS0 inactive for QUIET_CLKS clocks;
//     ext_req   : a Saturn refresh cycle (FC1), when it is not accessing.
// - When REF_DEBT_MAX refreshes are owed, refresh is forced, even ahead of a
//   waiting Saturn request (worst case 4 x 7.81us between refreshes, well
//   inside the SDRAM's allowance of 8 postponed refreshes).
// - Otherwise a waiting Saturn request always goes first (Change 1).

	localparam SAT_WR_EXTRA = 4'd2;	// [ABUS_EXP] Change 7, see M_IDLE
	// [SDRAM_OWN] Phase 3 step 1c: the SDRAM needs 8192 refreshes per 64ms with
	// every row refreshed within 64ms; the spacing is free (distributed or burst,
	// K4S511632 family: "64ms refresh period (8K cycle)"). The timer now runs
	// REF_FASTER clocks short of reg_sdram (0x30d-32 = 749 clocks = 7.49us:
	// 8192 x 7.49us = 61.4ms), which leaves 2.6ms of slack, so up to
	// REF_DEBT_MAX owed refreshes (32 x 7.49us = 240us) can wait for a safe slot
	// and every row is still refreshed within 64ms.
	localparam REF_FASTER   = 10'd32;
	localparam REF_DEBT_MAX = 6'd32;
	// [SDRAM_OWN] Phase 3 step 1b: was 64 (640ns). On hardware (RAMCART-Stress 1.7,
	// 2026-12-01) every read that met a refresh met one started in this slot
	// (291,864 per run; cache-hit slot 0): the test's read loops have gaps just
	// over 640ns, so the refresh landed on the next read. 1000 = 10us: quiet now
	// means the Saturn has really stopped using the cart; while it uses it,
	// refreshes go to the cache-hit slot (or are forced after 4 are owed).
	// Step 1c: 20000 = 200us (owed refreshes may now wait up to 240us).
	parameter  QUIET_CLKS   = 15'd20000;

	wire in_por   = (m_state==M_POR);
	wire ref_tick = !in_por && (ref_count==1);

	reg[5:0] ref_debt;		// [SDRAM_OWN] 6 bits (was 3): up to REF_DEBT_MAX owed
	reg      ext_req;
	reg      cur_sat;		// the command being executed is the Saturn's
	reg      after_sat;		// just back in M_IDLE after a Saturn command
	reg[14:0] sat_quiet;	// [SDRAM_OWN] 15 bits (was 10): QUIET_CLKS up to 327us

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			ref_count <= tPOR_count[15:0];
		end else if(ref_ack || (!in_por && ref_count<=1)) begin
			ref_count <= {6'b0, reg_sdram[9:0] - REF_FASTER};
		end else if(ref_count) begin
			ref_count <= ref_count-1'b1;
		end
	end

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			ref_debt <= 0;
		end else if(ref_tick && !(ref_ack && ref_debt!=0)) begin
			if(ref_debt!=6'd63) ref_debt <= ref_debt+1'b1;
		end else if(!ref_tick && ref_ack && ref_debt!=0) begin
			ref_debt <= ref_debt-1'b1;
		end
	end

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			ext_req <= 0;
		end else if(ext_refresh) begin
			ext_req <= 1;
		end else if(ref_ack) begin
			ext_req <= 0;
		end
	end

	// Saturn bus activity, from CS0 itself (most Saturn reads hit the FPGA's
	// line cache and never reach the SDRAM, so SDRAM commands are not enough).
	// (A slot right after CS0 goes inactive was tried and rejected in
	// simulation: the next Saturn access can start ~35ns later and then
	// collides with the refresh.)
	reg[1:0] cs_sync;
	reg[1:0] hit_win;		// clocks left in the slot after a cache hit

	always @(posedge clk)
		cs_sync <= {cs_sync[0], sat_cs};

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			hit_win <= 0;
			sat_quiet <= 0;
		end else begin
			if(sat_hit)
				hit_win <= 2'd2;
			else if(hit_win)
				hit_win <= hit_win-1'b1;

			if(cs_sync[1])
				sat_quiet <= 0;
			else if(sat_quiet!=15'h7fff)
				sat_quiet <= sat_quiet+1'b1;
		end
	end

	// [SDRAM_OWN] Phase 3 step 1: no refresh in the after_sat slot. On hardware
	// (RAMCART-Stress 1.6 histogram, 2026-12-01) about 0.23% of Saturn reads took
	// 11-15 clocks instead of 7-9 with the STM32 idle: a refresh started when a
	// read miss finished in the SDRAM (~10 clocks after the read was seen) keeps
	// the SDRAM busy until ~20, and the real console's next read arrives earlier
	// than that. REF_AFTER_SAT=1 restores change 7's behaviour.
	parameter REF_AFTER_SAT = 0;

	// [SDRAM_OWN] Phase 3 step 1d: refresh inside the Saturn's own A-Bus refresh
	// cycles (FC1 low; no cart access can happen during one). Measured on
	// hardware (RAMCART-Stress 1.8, 2026-12-01): one about every 13us (longest
	// gap 27us), each 260-700ns long. A refresh takes ~10 clocks, so one may
	// start while FC1 has been low for at most E_START_MAX clocks (counted after
	// the 2-flop synchroniser): two fit in the shortest cycle (done by ~230ns).
	// These refreshes happen even when none is owed, which keeps the debt near 0.
	// Quiet-bus and forced refreshes remain only as a fallback for software that
	// switches the Saturn's refresh cycles off (no FC1 cycle for FC1_ABSENT).
	// 13: the first refresh ends at age ~11-12, so the second can start (one per
	// cycle supplies only ~1 per 13us; two give ~1 per 6.5us, more than the
	// 7.49us the timer asks for, so the debt stays at 0 even when the Saturn is
	// idle). Simulated down to a 246ns FC1 cycle (hardware minimum: 260ns).
	localparam E_START_MAX = 6'd13;
	localparam FC1_ABSENT  = 13'd6400;	// 64us
	reg [1:0]  fc1_sync;
	reg [5:0]  fc1_age;		// clocks since FC1 went low (synchronised)
	reg [12:0] fc1_since;	// clocks since the last FC1 cycle started
	always @(posedge clk)
		fc1_sync <= {fc1_sync[0], sat_fc1};
	wire fc1_low = !fc1_sync[1];
	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			fc1_age <= 6'h3f;
			fc1_since <= 13'h1fff;
		end else begin
			if(!fc1_low)
				fc1_age <= 0;
			else if(fc1_age!=6'h3f)
				fc1_age <= fc1_age+1'b1;
			if(fc1_low && fc1_age==0)
				fc1_since <= 0;
			else if(fc1_since!=13'h1fff)
				fc1_since <= fc1_since+1'b1;
		end
	end
	// fc1_age is 0 while FC1 is high and counts once it is low: the clock FC1
	// is first seen low has fc1_age==0 too, so this is age 0..E_START_MAX
	wire e_slot      = fc1_low && (fc1_age <= E_START_MAX);
	wire fc1_absent  = (fc1_since >= FC1_ABSENT);

	wire in_hit      = (hit_win!=0);	// Saturn cycle being served from cache: SDRAM free until it ends
	wire ref_force   = (ref_debt>=REF_DEBT_MAX);
	wire quiet       = (sat_quiet>=QUIET_CLKS) && fc1_absent;	// step 1d: fallback only
	wire after_ok    = after_sat && (REF_AFTER_SAT!=0);
	wire ref_ok      = e_slot || (ref_debt!=0 && (after_ok || in_hit || quiet || ref_force));

	// which slot a refresh was started in (for the timing monitor)
	wire [2:0] why_now = e_slot   ? 3'd1 :
	                     after_ok ? 3'd2 :
	                     in_hit   ? 3'd3 :
	                     quiet    ? 3'd4 : 3'd5;
	reg  [2:0] ref_why;
	reg        ref_busy;
	wire sat_waiting = (cmd_req!=2'b00) && cmd_prio;
	wire do_refresh  = ref_ok && !(sat_waiting && !ref_force);

///////////////////////////////////////////////////////
// [ABUS_EXP] Change 5: STM32 access slots            //
///////////////////////////////////////////////////////
// While the Saturn is using the cart with fast cycles (fast_bus, below) and
// CS0 was active within SAT_IDLE_CLKS, an STM32 access may only start in the
// same safe slots as owed refreshes:
//   - up to STM_HIT_WIN clocks after a Saturn cache hit (SDRAM free for the
//     rest of that bus cycle; one STM32 access, <=90ns, fits);
//   - the first idle clock after a Saturn read in the SDRAM (after_sat).
// A refresh that is owed or requested takes the slot first.
// When the Saturn has not used CS0 for SAT_IDLE_CLKS, the STM32 is free.
// memhub also lets a request through after it has waited STM_MAX_WAIT
// (memhub.v), so long runs of Saturn writes (no safe slot) can't starve it.
// The first Saturn access after an idle period can still meet an STM32
// access in progress.

	parameter  SAT_IDLE_CLKS = 10'd300;	// 3us (CS0 idle this long: STM32 free). Longer = fewer Saturn errors after pauses, less STM32 bandwidth
	localparam STM_HIT_WIN   = 3'd6;

	reg[2:0] stm_win;
	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			stm_win <= 0;
		end else if(sat_hit) begin
			stm_win <= STM_HIT_WIN;
		end else if(stm_win) begin
			stm_win <= stm_win-1'b1;
		end
	end

	// Only needed when the Saturn runs fast cycles. With external WAIT on
	// (SAROO's 0x38803880 / 0x34403440) the Saturn waits for the SDRAM anyway,
	// so the STM32 is left alone. Fast mode = the last CS0 cycle lasted
	// <= FAST_CYCLE_CLKS (Sega 0x23301FF0: ~140ns = 14 clocks; 0x3440: >=175ns).
	localparam FAST_CYCLE_CLKS = 5'd16;
	reg[4:0] cs_len;
	reg      cs_last;
	reg      fast_bus;
	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			cs_len <= 0; cs_last <= 0; fast_bus <= 0;
		end else begin
			cs_last <= cs_sync[1];
			if(cs_sync[1]) begin
				if(cs_len!=5'h1f) cs_len <= cs_len+1'b1;
			end else begin
				if(cs_last) fast_bus <= (cs_len <= FAST_CYCLE_CLKS);
				cs_len <= 0;
			end
		end
	end

	wire sat_mode = fast_bus && (sat_quiet < SAT_IDLE_CLKS);
	// [SDRAM_OWN] the STM32 keeps the after_sat slot: without it, under STM32 load
	// it waits the full STM_MAX_WAIT more often and is then let through at any
	// moment (worse in simulation). With the phase 2 firmware the STM32 hardly
	// touches the SDRAM after power-up anyway.
	wire stm_slot = (stm_win!=0) || (after_sat && m_state==M_IDLE);
	assign stm_ok = !sat_mode || (stm_slot && ref_debt==0 && !ext_req);


	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			m_state <= M_POR;
			m_cmd <= 4'b1111;
			m_dqm <= 2'b11;
			m_ba <= 0;
			m_addr <= 13'h1fff;
			m_oe <= 0;
			m_cke <= 0;
			cur_sat <= 0;
			after_sat <= 0;
			ref_busy <= 0;
			ref_why <= 0;
		end else begin
			case(m_state)
			M_POR: begin
				if(ref_count==500) begin
					m_cke <= 1;
				end else if(ref_count==40) begin
					m_cmd <= 4'b0010;
				end else if(ref_count==30) begin
					m_cmd <= 4'b0001;
				end else if(ref_count==20) begin
					m_cmd <= 4'b0001;
				end else if(ref_count==10) begin
					m_cmd <= 4'b0000;
					// CL=2 RBL=4 WBL=1
					m_addr <= {3'b000,1'b1,2'b00,3'b010,4'b0010};
				end else if(ref_count==0) begin
					m_state <= M_IDLE;
				end else begin
					m_cmd <= 4'b0111;
				end
			end

			M_IDLE: begin
				m_dqm <= 2'b11;
				m_oe <= 0;
				after_sat <= 0;
				ref_busy <= 0;			// [SDRAM_OWN] back in idle: refresh over
				if(do_refresh) begin	// [ABUS_EXP] was: if(ref_req)
					ref_ack <= 1'b1;
					ref_why <= why_now;	// [SDRAM_OWN]
					ref_busy <= 1;
					cur_sat <= 0;
					m_state <= M_REFERSH;
				end else if(cmd_req==2'b10) begin
					cur_sat <= cmd_prio;
					// [ABUS_EXP] Change 6c: ACTIVE issued here instead of in M_ACTIVE one clock later
					// (ACT -> READ stays 2 clocks = tRCD through M_WAIT). Was: m_state <= M_ACTIVE;
					m_cmd <= 4'b0011;
					m_addr <= row_addr;
					m_ba <= bank_addr;
					m_count <= tRCD[3:0]-4'd2;
					m_state <= M_WAIT;
					m_next <= M_READ;
				end else if(cmd_req==2'b01 || cmd_req==2'b11) begin
					// no after_sat slot after a Saturn write: with Sega timing
					// (A0WPC=0) the next access can start right after it
					cur_sat <= 0;
					m_cmd <= 4'b0011;		// [ABUS_EXP] Change 6c, as for reads
					m_addr <= row_addr;
					m_ba <= bank_addr;
					// [ABUS_EXP] Change 7: a Saturn write waits SAT_WR_EXTRA more clocks, so the write data
					// cachebus keeps sampling (WTRACK_CLKS) is final when M_WRITE takes it
					m_count <= tRCD[3:0]-4'd2 + (cmd_prio? SAT_WR_EXTRA : 4'd0);
					m_state <= M_WAIT;
					m_next <= M_WRITE;
				end else begin
					m_cmd <= 4'b1111;
				end
			end

			M_WAIT: begin
				m_cmd <= 4'b0111;
				if(m_count)
					m_count <= m_count-1'b1;
				else begin
					m_state <= m_next;
					// [ABUS_EXP] Change 4: mark the first M_IDLE clock after a Saturn command
					if(m_next==M_IDLE) after_sat <= cur_sat;
				end
			end

			M_ACTIVE: begin
				m_cmd <= 4'b0011;
				m_addr <= row_addr;
				m_ba <= bank_addr;
				m_count <= tRCD[3:0]-4'd2;
				m_state <= M_WAIT;
			end

			M_REFERSH: begin
				ref_ack <= 1'b0;
				m_cmd <= 4'b0001;
				m_count <= tRFC[3:0];
				m_state <= M_WAIT;
				m_next <= M_IDLE;
			end

			M_READ: begin
				m_cmd <= 4'b0101;
				m_dqm <= 2'b00;
				m_addr <= col_addr;
				m_count <= BL[3:0]+tRP[3:0]-4'd1;
				m_state <= M_WAIT;
				m_next <= M_IDLE;
			end

			M_WRITE: begin
				m_cmd <= 4'b0100;
				m_dqm <= cmd_mask;
				m_addr <= col_addr;
				m_dout <= cmd_din;
				m_oe <= 1;
				m_count <= tWR[3:0]+tRP[3:0]-4'd1;
				m_state <= M_WAIT;
				m_next <= M_IDLE;
			end

			default: begin
				m_state <= M_IDLE;
			end
			endcase

		end
	end


	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			cmd_ack <= 0;
		end else if(m_state==M_READ || m_state==M_WRITE) begin
			cmd_ack <= 1;
		end else begin
			cmd_ack <= 0;
		end
	end


	// [PIN_TIMING] The read data is registered in the SD_DQ input cells
	// (FAST_INPUT_REGISTER in the .qsf) at the edge that used to capture it
	// straight from the pins deep in the cache logic; the cache then takes it
	// one clock later. Without this the pin-to-cache routing (9.6 ns at the
	// slow corner) depended on placement and grew with the design: -2.5 ns
	// setup slack against the SDRAM datasheet. RD_REG = the extra clock.
	localparam RD_REG = 1;

	reg[2:0] cl_count;
	reg data_valid;

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			cl_count <= 0;
		end else begin
			if(m_state==M_READ) begin
				cl_count <= 1;
			end else if(cl_count==tCL+BL+RD_REG) begin
				cl_count <= 0;
			end else if(cl_count) begin
				cl_count <= cl_count+1'b1;
			end
		end
	end

	always @(negedge reset or posedge clk)
	begin
		if(reset==0) begin
			data_valid <= 0;
		end else if (cl_count==tCL+RD_REG) begin
			data_valid <= 1;
		end else if (cl_count==tCL+BL+RD_REG) begin
			data_valid <= 0;
		end
	end

	reg[15:0] sd_din_r;	// [PIN_TIMING] in the I/O cells
	always @(posedge clk)
	begin
		sd_din_r <= sd_din;
	end
	wire[15:0] cmd_dout = sd_din_r;


///////////////////////////////////////////////////////
// SDRAM signals                                     //
///////////////////////////////////////////////////////

	assign sd_cke = m_cke;
	assign {sd_cs, sd_ras, sd_cas, sd_we} = m_cmd;
	assign sd_addr = m_addr;
	assign sd_ba = m_ba;
	assign sd_dqm = m_dqm;
	assign sd_dout = m_dout;
	assign sd_oe = m_oe;

endmodule

