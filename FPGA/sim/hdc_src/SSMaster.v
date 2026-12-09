
///////////////////////////////////////////////////////
// Module: SEGA Saturn Master Flash Card             //
///////////////////////////////////////////////////////

// version 0.1: first step.
//         0.2: for HW1.2
//         0.3:
//         0.4: support put_sector_data
//         0.5: CDC bug fix
//         0.6: HIRQ bug fix


module SSMaster(
	// System
	CLK_50M,
	// SDRAM
	SD_CKE, SD_CLK, SD_CS, SD_WE, SD_CAS, SD_RAS, SD_ADDR, SD_BA, SD_DQM, SD_DQ,
	// PSRAM
	PSRAM_CS,

	// SS system
	SS_MCLK, SS_RST,
	// SS I2S output
	SS_SCLK, SS_SSEL, SS_BCK, SS_LRCK, SS_SD,
	// SS ABUS
	SS_FC0, SS_FC1, SS_TIM0, SS_TIM1, SS_TIM2, SS_AAS,
	SS_ADDR, SS_DATA, SS_CS0, SS_CS1, SS_CS2, SS_RD, SS_WR0, SS_WR1, SS_WAIT, SS_IRQ,
	SS_DATA_OE, SS_DATA_DIR, SS_OUTEN,

	// STM32 FSMC
	ST_CLK, ST_AD, ST_ADDR, ST_CS, ST_RD, ST_WR, ST_BL0, ST_BL1, ST_ALE, ST_WAIT,
	// STM32 GPIO
	ST_GPIO0, ST_GPIO2, ST_GPIO3,
	// STM32 I2S
	ST_MCLK, ST_BCK, ST_LRCK, ST_SDO,

	// DEBUG LED
	LED0, LED1,
	// SPI Flash
	EPCS_CS, EPCS_CLK, EPCS_DI, EPCS_DO
);
	wire  NRESET;
	reg[3:1] st_reg_spi;
	wire mclk;
	wire sdclk;
	wire pll_locked;
	reg[24:0] fsmc_addr;
	reg fsmc_cs;
	reg ale_set;
	(* preserve *) reg ale_sync;
	(* preserve *) reg ale_ack;
	reg ale_ack_d;
	wire  ale_pulse;
	wire  st_rd_start;
	wire  st_wr_start;
	wire  st_reg_sel;
	wire  st_hd_sel;
	reg[15:0] st_reg_ctrl;
	reg st_lock;
	wire st_sd_allow;
	wire ss_cs1_win;		// [PHASE4] see ss_map
	reg [2:0] ss_map;
	wire[31:0] mon_value;	// [ABUS_EXP] timing monitor snapshot (abusmon, near the end)
	reg[15:0] ss_resp1;
	reg[15:0] ss_resp2;
	reg[15:0] ss_resp3;
	reg[15:0] ss_resp4;
	wire  st_fifo_dir;
	wire  st_fifo_reset;
	wire  st_fifo_write;
	wire  st_fifo_read;
	reg[15:0] ss_hirq;
	wire  st_hirq_set;
	wire  st_hirq_clr;
	wire  ss_hirq_clr;
	reg st_irq_cdc;
	reg st_irq_cmd;
	reg st_irq_fifo;
	reg[2:0] fifo_usedw_d;
	reg fifo_empty_d;
	reg ss_in_cmd;
	reg[15:0] st_reg_data_out;
	reg st_rd_delay;
	wire  st_ram_cs;
	wire  st_ram_cs_g;
	wire [15:0] st_reg_stat;
	wire [15:0] st_fifo_stat;
	wire  st_irq_hd_en;
	wire  st_irq_fifoen;
	wire  st_irq_cmd_en;
	wire  st_irq_cdc_en;
	wire  ST_IRQ;
	reg sscs_s0, sscs_s1, sscs_s2, sscs_s3, sscs_s4;
	reg ssfc1_s0, ssfc1_s1, ssfc1_s2;
	wire  ss_refresh;
	wire  ss_rd_start;
	wire  ss_wr_start;
	reg[15:0] ss_bcr_data_out;
	reg[15:0] ss_reg_ctrl;
	reg[15:0] ss_reg_cmd;
	reg[15:0] ss_reg_data;
	reg[31:0] ss_reg_timer;
	wire [1:0] ss_cs0_type;
	wire [15:0] ss_cs1_data_out;
	wire [15:0] ss_reg_stat;
	wire  ss_cs0_mirror;
	reg [2:0] ssrst_s;
	reg [7:0] ssrst_low;
	reg       ssrst_seen;
	reg [15:0] ssrst_cnt;
	wire  ssrst_hold;
	wire  ss_reg_cs;
	wire  ss_reg_lo;
	reg ssrd_s0, ssrd_s1;
	wire  ss_bcr_hold;
	reg st_sd_allow_r;
	reg[6:0] ss_timer_feed;
	wire  ss_fifo_read;
	wire  ss_fifo_write;
	wire  fifo_reset;
	wire fifo_empty;
	wire fifo_full;
	wire  fifo_rd;
	wire  fifo_wr;
	wire[15:0] fifo_q;
	wire [15:0] fifo_wdata;
	wire[10:0] fifo_usedw;
	wire [15:0] ss_fifo_data_out;
	wire [15:0] st_fifo_data_out;
	reg[19:0] st_fifo_rcnt;
	reg[15:0] ss_cdc_data_out;
	reg[15:0] ss_hirq_mask;
	reg[15:0] ss_cr1;
	reg[15:0] ss_cr2;
	reg[15:0] ss_cr3;
	reg[15:0] ss_cr4;
	wire  ss_cdc_en;
	wire  ss_cdc_cs;
	reg[11:0] st_reg_sdram;
	wire [25:0] st_ram_addr;
	wire [ 1:0] st_mask;
	wire[15:0] st_ram_data_out;
	wire st_ram_wait;
	wire  ss_ram_cs;
	wire [ 1:0] ss_mask;
	wire [15:0] ss_ram_din;
	wire[15:0] ss_ram_dout;
	wire [15:0] ss_ram_data_out;
	wire ss_ram_wait;
	wire ref_busy;		// [SDRAM_OWN] tsdram refresh state, for abusmon
	wire[2:0] ref_why;
	reg[25:0] ss_ram_addr;
	wire  mon_ss_wr;
	wire  mon_st_wr;
	wire [15:0] mon_cmd;
	wire  ss_hd_cs;
	wire  ss_hd_rcs;
	reg[15:0] hd_lba_h, hd_lba_l, hd_count, hd_cmd, hd_sect_h, hd_sect_l;
	reg[7:0]  hd_result;
	reg       hd_busy;
	reg       st_irq_hd;
	wire  ss_hd_cmd_wr;
	wire  st_hd_stat_wr;
	wire [15:0] hd_stat;
	wire [15:0] ss_hd_reg_out;
	wire [15:0] st_hd_reg_out;
	wire[15:0] hd_a_q;
	wire[15:0] st_hd_q;
	reg [15:0] ss_hd_data_out;

///////////////////////////////////////////////////////
// Pins                                              //
///////////////////////////////////////////////////////

	// System
	input CLK_50M;
	
	// SPI Flash
	output EPCS_CS;
	output EPCS_CLK;
	output EPCS_DI;
	input  EPCS_DO;

	// SDRAM
	output SD_CKE;
	output SD_CLK;
	output SD_CS;
	output SD_WE;
	output SD_CAS;
	output SD_RAS;
	output[12:0] SD_ADDR;
	output[ 1:0] SD_BA;
	output[ 1:0] SD_DQM;
	inout[15:0] SD_DQ;

	// PSRAM
	output PSRAM_CS;

	// SS System
	input SS_MCLK;
	input SS_RST;

	// SS I2S
	input SS_SCLK;
	output SS_SSEL;
	output SS_BCK;
	output SS_LRCK;
	output SS_SD;

	// SS ABUS
	input SS_FC0;
	input SS_FC1;
	input SS_TIM0;
	input SS_TIM1;
	input SS_TIM2;
	input SS_AAS;
	input[23:0] SS_ADDR;
	inout[15:0] SS_DATA;
	input SS_CS0;
	input SS_CS1;
	input SS_CS2;
	input SS_RD;
	input SS_WR0;
	input SS_WR1;
	output SS_WAIT;
	output SS_IRQ;
	output SS_DATA_OE;
	output SS_DATA_DIR;
	output SS_OUTEN;

	// STM32 FSMC
	input ST_CLK;
	inout[15:0] ST_AD;
	input[ 7:0] ST_ADDR;
	input ST_CS;
	input ST_RD;
	input ST_WR;
	input ST_BL0;
	input ST_BL1;
	input ST_ALE;
	output ST_WAIT;
	
	// STM32 GPIO
	input ST_GPIO0;
	output ST_GPIO2;
	input ST_GPIO3;

	// STM32 I2S
	input ST_MCLK;
	input ST_BCK;
	input ST_LRCK;
	input ST_SDO;

	// DEBUG LED
	output LED0;
	output LED1;

///////////////////////////////////////////////////////
// Debug LED                                         //
///////////////////////////////////////////////////////

	assign LED0 = 1'b0;
	assign LED1 = ss_reg_ctrl[8];

	assign NRESET = ST_GPIO0;
	assign ST_GPIO2 = ST_IRQ;


///////////////////////////////////////////////////////
// SPI Flash                                         //
///////////////////////////////////////////////////////


	assign EPCS_CS  = st_reg_spi[3];
	assign EPCS_CLK = st_reg_spi[2];
	assign EPCS_DI  = st_reg_spi[1];

	
///////////////////////////////////////////////////////
// I2S                                               //
///////////////////////////////////////////////////////

	//assign ST_MCLK = SS_SCLK;
	assign SS_BCK  = ST_BCK;
	assign SS_LRCK = ST_LRCK;
	assign SS_SD   = ST_SDO;


///////////////////////////////////////////////////////
// PLL: 50M -> 100M                                  //
///////////////////////////////////////////////////////


	mainpll _mpll(CLK_50M, mclk, sdclk, pll_locked);


///////////////////////////////////////////////////////
// STM32 FSMC                                        //
///////////////////////////////////////////////////////

	// fsmc address latch

	always @(posedge ST_ALE)
	begin
		fsmc_addr <= {ST_ADDR, ST_AD, 1'b0};
	end

	always @(posedge ST_CS or posedge ST_ALE)
	begin
		if(ST_CS==1)
			fsmc_cs <= 1;
		else
			fsmc_cs <= 0;
	end

	// fsmc read/write sync
	// [ALE_SYNC] (from tpunix aaf0988, 2026-12-05) ale_set rises with ST_ALE,
	// at any moment against mclk, and fsmc_addr changes on the same edge. One
	// flop (the original ale_ack) could go metastable: a runt ale_ack cleared
	// ale_set with no st_rd_start/st_wr_start, ST_WAIT let the read finish, and
	// st_reg_data_out still held a value decoded from a half-changed fsmc_addr
	// (suspected for the ST_CTRL bit 15 misread that set off FPGA_WATCH during
	// saves, os119-os122). Now two flops, then one pulse on ale_ack's rising
	// edge: fsmc_addr has been stable for at least a clock before any reply.
	// Each STM32 access is one clock (10 ns) longer.
	// Flashed and kept on a 1.66 board 2026-12-09 (rbf EE9A0052, SEED 1):
	// boots, RAMCART-Stress MAXL 8 / MINMRG 11 / LATE 0 (was MINMRG 10), saves
	// OK, the STM32 still flashes the EPCS through the FPGA, Metal Slug and VF2
	// play. VF2 froze once with the debugger on, not seen again since.

	always @(posedge ale_ack or posedge ST_ALE)
	begin
		if(ale_ack==1)
			ale_set <= 0;
		else
			ale_set <= 1;
	end

	always @(posedge mclk)
	begin
		ale_sync  <= ale_set;
		ale_ack   <= ale_sync;
		ale_ack_d <= ale_ack;
	end
	assign ale_pulse   = (ale_ack==1 && ale_ack_d==0);
	assign st_rd_start = (ale_pulse && ST_WR==1);
	assign st_wr_start = (ale_pulse && ST_WR==0);

	// [HDC] FMC 0x60000000-0x607FFFFF: the registers (decoded by fsmc_addr[7:0],
	// so they repeat every 256 bytes); 0x60800000-0x60FFFFFF: the hard disk
	// buffer (see [HDC] near the end). Every register decode has st_reg_sel so
	// a buffer access never also hits a register alias.
	assign st_reg_sel = (fsmc_addr[24:23]==2'b00);
	assign st_hd_sel  = (fsmc_addr[24:23]==2'b01);


///////////////////////////////////////////////////////
// STM32 FPGA control register                       //
///////////////////////////////////////////////////////

	// [SDRAM_LOCK] Set once by the STM32 (bit 15 of register 0x04) after its
	// power-up writes; only an FPGA reset clears it. While set, the STM32
	// reaches the SDRAM only while a Saturn command is pending (SS_CMD != 0:
	// the Saturn asked for something and waits for it). Other accesses are
	// dropped (they never reach the SDRAM) and counted (abusmon sel 29).

	assign st_fifo_dir   = st_reg_ctrl[9];
	assign st_fifo_reset = st_reg_ctrl[8];
	assign st_fifo_write = (st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h08);
	assign st_fifo_read  = (st_rd_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h08);

	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			st_reg_ctrl <= 0;
			st_reg_spi <= 3'b111;
			st_reg_sdram <= 12'b11_1100001101; // type:64MB  refcnt: 0x30d(7.81us)
		end else if(st_wr_start==1) begin
			if(st_reg_sel && fsmc_addr[7:0]==8'h04) st_reg_ctrl <= ST_AD;
			if(st_reg_sel && fsmc_addr[7:0]==8'h16) {st_reg_sdram, st_reg_spi} <= ST_AD[15:1];
			if(st_reg_sel && fsmc_addr[7:0]==8'h20) ss_resp1 <= ST_AD;
			if(st_reg_sel && fsmc_addr[7:0]==8'h22) ss_resp2 <= ST_AD;
			if(st_reg_sel && fsmc_addr[7:0]==8'h24) ss_resp3 <= ST_AD;
			if(st_reg_sel && fsmc_addr[7:0]==8'h26) ss_resp4 <= ST_AD;
		end
	end



///////////////////////////////////////////////////////
// Saturn to STM32: HIRQ register                    //
///////////////////////////////////////////////////////


	assign st_hirq_set = (st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h28);
	assign st_hirq_clr = (st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h2c);
	assign ss_hirq_clr = (ss_wr_start==1 && ss_cdc_cs==1 && SS_ADDR[5:2]==4'b00_10);

	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			ss_hirq <= 0;
		end else begin
			if(st_hirq_set) begin
				if(ss_hirq_clr) begin
					ss_hirq <= (ss_hirq|ST_AD)&SS_DATA;
				end else begin
					ss_hirq <= ss_hirq|ST_AD;
				end
			end else if(st_hirq_clr)
				ss_hirq <= ss_hirq&(~ST_AD);
			else if(ss_hirq_clr)
				ss_hirq <= ss_hirq&SS_DATA;
		end
	end


///////////////////////////////////////////////////////
// Saturn to STM32: CDC request                      //
///////////////////////////////////////////////////////


	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			st_irq_cdc <= 1'b0;
		end else begin
			if(ss_wr_start==1 && ss_cdc_cs==1 && SS_ADDR[5:2]==4'b10_01)
				st_irq_cdc <= 1'b1;
			else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h06)
				st_irq_cdc <= st_irq_cdc&(~ST_AD[0]);
		end
	end

///////////////////////////////////////////////////////
// Saturn to STM32: CMD request                      //
///////////////////////////////////////////////////////


	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			st_irq_cmd <= 1'b0;
		end else begin
			if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b01_00)
				st_irq_cmd <= 1'b1;
			else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h06)
				st_irq_cmd <= st_irq_cmd&(~ST_AD[1]);
		end
	end

///////////////////////////////////////////////////////
// CDC FIFO dma end                                  //
///////////////////////////////////////////////////////


	always @(posedge mclk)
	begin
		fifo_usedw_d <= fifo_usedw[10:8];
		fifo_empty_d <= fifo_empty;
	end

	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			st_irq_fifo <= 1'b0;
		end else begin
			if(fifo_empty_d==0 && fifo_empty==1)
				// empty
				st_irq_fifo <= 1'b1;
			else if(fifo_usedw_d==3'b001 && fifo_usedw[10:8]==3'b000)
				// 256->255
				st_irq_fifo <= 1'b1;
			else if(fifo_usedw_d==3'b011 && fifo_usedw[10:8]==3'b100)
				// 1023->1024
				st_irq_fifo <= 1'b1;
			else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h06)
				st_irq_fifo <= st_irq_fifo&(~ST_AD[2]);
		end
	end

///////////////////////////////////////////////////////
// Saturn ss_in_cmd                                  //
///////////////////////////////////////////////////////


	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			ss_in_cmd <= 1'b0;
		end else begin
			if(ss_rd_start==1 && ss_cdc_cs==1 && SS_ADDR[5:2]==4'b10_01)
				// Read CR4
				ss_in_cmd <= 1'b0;
			else if(ss_wr_start==1 && ss_cdc_cs==1 && SS_ADDR[5:2]==4'b10_01)
				// Write CR4
				ss_in_cmd <= 1'b1;
		end
	end


///////////////////////////////////////////////////////
// STM32 read data                                   //
///////////////////////////////////////////////////////


	always @(posedge mclk)
	begin
		st_reg_data_out <=
						(fsmc_addr[23]==1)? st_hd_q :		// [HDC] buffer (0x60800000)
						(fsmc_addr[7:6]==2'b01)? st_hd_reg_out :	// [HDC] registers 0x40-0x7F
						(fsmc_addr[7:0]==8'h00)? 16'h5253 : // ID: "SR"
						(fsmc_addr[7:0]==8'h02)? 16'h1206 : // ver: HW1.2 && SW0.6
						(fsmc_addr[7:0]==8'h04)? {st_lock, st_reg_ctrl[14:0]} :	// [SDRAM_LOCK] bit 15 reads the lock
						(fsmc_addr[7:0]==8'h06)? st_reg_stat :
						(fsmc_addr[7:0]==8'h08)? st_fifo_data_out :
						(fsmc_addr[7:0]==8'h0a)? st_fifo_data_out :
						(fsmc_addr[7:0]==8'h0c)? st_fifo_stat :
						(fsmc_addr[7:0]==8'h0e)? st_fifo_rcnt[15:0] :
						(fsmc_addr[7:0]==8'h10)? ss_reg_cmd :
						(fsmc_addr[7:0]==8'h12)? ss_reg_data :
						(fsmc_addr[7:0]==8'h14)? ss_reg_ctrl :
						(fsmc_addr[7:0]==8'h16)? {st_reg_sdram, EPCS_CS, EPCS_CLK, EPCS_DI, EPCS_DO} :

						(fsmc_addr[7:0]==8'h18)? ss_resp1 :
						(fsmc_addr[7:0]==8'h1a)? ss_resp2 :
						(fsmc_addr[7:0]==8'h1c)? ss_resp3 :
						(fsmc_addr[7:0]==8'h1e)? ss_resp4 :

						(fsmc_addr[7:0]==8'h20)? ss_cr1 :
						(fsmc_addr[7:0]==8'h22)? ss_cr2 :
						(fsmc_addr[7:0]==8'h24)? ss_cr3 :
						(fsmc_addr[7:0]==8'h26)? ss_cr4 :
						(fsmc_addr[7:0]==8'h28)? ss_hirq :
						(fsmc_addr[7:0]==8'h2a)? ss_hirq_mask :

						(fsmc_addr[7:0]==8'h30)? mon_value[31:16] :	// [ABUS_EXP] timing monitor
						(fsmc_addr[7:0]==8'h32)? mon_value[15: 0] :
						(fsmc_addr[7:0]==8'h34)? {13'b0, ss_map} :	// [PHASE4]

						16'hffff;
	end



	always @(posedge mclk)
	begin
		st_rd_delay <= (ST_RD==0 && ST_CS==0) ? 1'b0: 1'b1;
	end

	assign ST_AD = (st_rd_delay==0)? (
						(fsmc_addr[24]==0)? st_reg_data_out : st_ram_data_out
					) : 16'hzzzz;
	// [SDRAM_LOCK] a blocked read returns the STM32 port's last word (no
	// zeroing here: a fifth input on this path cost a LUT level, -0.09 ns
	// against the STM32 output cap). It never reaches the SDRAM.


	assign st_ram_cs = (fsmc_cs==0 && ST_ADDR[7]==1);
	assign st_ram_cs_g = st_ram_cs & st_sd_allow;	// [SDRAM_LOCK] to memhub

	assign st_reg_stat = {
		pll_locked, ST_IRQ, SS_SCLK, ss_in_cmd, 4'b0,
		4'b0, st_irq_hd, st_irq_fifo, st_irq_cmd, st_irq_cdc	// [HDC] bit 3
	};

	assign st_fifo_stat = {st_fifo_rcnt[19:16], fifo_full, fifo_usedw};


	assign st_irq_hd_en  = st_reg_ctrl[3];	// [HDC]
	assign st_irq_fifoen = st_reg_ctrl[2];
	assign st_irq_cmd_en = st_reg_ctrl[1];
	assign st_irq_cdc_en = st_reg_ctrl[0];

	assign ST_IRQ = ( (st_irq_cdc_en==1 && st_irq_cdc==1) ||
					(st_irq_cmd_en==1 && st_irq_cmd==1) ||
					(st_irq_fifoen==1 && st_irq_fifo==1) ||
					(st_irq_hd_en==1  && st_irq_hd==1) );



///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


///////////////////////////////////////////////////////
// SATURN ABUS                                       //
///////////////////////////////////////////////////////


	always @(posedge mclk)
	begin
		sscs_s0 <= (SS_CS0 & SS_CS1 & SS_CS2) | ~SS_FC1;
		sscs_s1 <= sscs_s0;
		sscs_s2 <= sscs_s1;
		sscs_s3 <= sscs_s2;
		sscs_s4 <= sscs_s3;

		ssfc1_s0 <= SS_FC1;
		ssfc1_s1 <= ssfc1_s0;
		ssfc1_s2 <= ssfc1_s1;
	end

	assign ss_refresh = (ssfc1_s2==1 && ssfc1_s1==0);

	assign ss_rd_start = (sscs_s2==1 && sscs_s1==0 && SS_RD==0);
	assign ss_wr_start = (sscs_s4==1 && sscs_s3==0 && (SS_WR0==0 || SS_WR1==0));

	assign SS_DATA =
					(SS_RD==0 && SS_CS0==0)? ss_ram_data_out :
					(SS_RD==0 && SS_CS1==0)? (ss_cs1_win ? ss_ram_data_out : ss_cs1_data_out) :	// [PHASE4]
					(SS_RD==0 && ss_reg_cs==1)? ss_bcr_data_out :
					(SS_RD==0 && ss_cdc_cs==1)? ss_cdc_data_out :
					(SS_RD==0 && ss_hd_cs==1)? ss_hd_data_out :		// [HDC] 0x25804000
					16'hzzzz;

	assign SS_DATA_OE = ~SS_FC1 | (SS_CS0==1 && SS_CS1==1 && (SS_CS2==1 || (ss_cdc_cs==1 && SS_RD==0 && ss_cdc_en==0)));

	assign SS_DATA_DIR = (SS_WR0 & SS_WR1);

///////////////////////////////////////////////////////
// SATURN System Control                             //
///////////////////////////////////////////////////////


	// 00: Bootrom
	// 01: Data Cart
	// 10: RAM Cart: 1MBytes 
	// 11: RAM Cart: 4MBytes 
	assign ss_cs0_type = ss_reg_ctrl[13:12];
	assign ss_cs1_data_out = (SS_ADDR[23:16]==8'hff && ss_cs0_type[1]==1)?
									(
										(ss_cs0_type[0]==0)? 16'hff5a : 16'hff5c
									) : 16'hffff;

	assign ss_reg_stat = {4'b0, fifo_full, fifo_usedw};

	// [PHASE4] Memory map register (0 at FPGA reset = the layout as before).
	// Written by the STM32 (FSMC register 0x34) or the Saturn (0x25807024):
	//   bit 0  boot mirror: CS0 0x000000-0x0FFFFF shows SDRAM bank 2 (where the
	//          SAROO image lives), so the BIOS finds the cart header there
	//   bit 1  CS1 window: CS1 0x000000-0xFEFFFF is SDRAM bank 2 (the top 64KB
	//          still answers the cart ID as before)
	//   bit 2  set bit 0 again when the Saturn is reset (SS_RST low for 1us);
	//          left off until the reset line is confirmed on hardware
	// The Saturn reset line is watched: debounced low pulses are counted
	// (abusmon sel 30) and its live level is readable (sel 31).
	assign ss_cs1_win = (SS_CS1==0) && ss_map[1] && (SS_ADDR[23:16]!=8'hff);
	assign ss_cs0_mirror = ss_map[0] && (SS_ADDR[23:20]==4'h0) && !(st_reg_ctrl[12] & SS_SCLK);

	always @(posedge mclk) ssrst_s <= {ssrst_s[1:0], SS_RST};
	assign ssrst_hold = (ssrst_low==8'd100);	// low for 1us

	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			ss_map <= 3'b000;
			ssrst_low <= 0;
			ssrst_seen <= 0;
			ssrst_cnt <= 0;
		end else begin
			if(ssrst_s[2]==0) begin
				if(!ssrst_hold) ssrst_low <= ssrst_low + 1'b1;
			end else begin
				ssrst_low <= 0;
				ssrst_seen <= 0;
			end
			if(ssrst_hold && !ssrst_seen) begin
				ssrst_seen <= 1;
				ssrst_cnt <= ssrst_cnt + 1'b1;
			end

			if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h34)
				ss_map <= ST_AD[2:0];
			else if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b10_01)
				ss_map <= SS_DATA[2:0];
			else if(ssrst_hold && ss_map[2])
				ss_map[0] <= 1'b1;
		end
	end


	// 0x25807000
	assign ss_reg_cs = (SS_CS2==0 && SS_ADDR[14:12]==3'b111);
	// [HDC] 0x25807000-0x2580703F: the registers as before; 0x25807040-7F: the
	// hard disk registers. The writes use ss_reg_lo so the two never alias.
	assign ss_reg_lo = ss_reg_cs && (SS_ADDR[6]==0);

	// [HOLD] ssh1: ss_bcr_data_out was reloaded on every clock, also while
	// the Saturn latched it, so a register that changed then (the 1 us
	// timer, HD_STAT) could be read with old and new bits mixed: 0x00FF ->
	// 0x0100 read as 0x0000, about 65 reads in a million (HDTest 1.5). Now it
	// follows the address until the read is under way (a chip select seen
	// for 3 clocks and RD for 2, so the address has settled), then holds
	// until the chip select goes away. The value is taken 2-3 clocks after RD
	// falls, as before the reload kept it within one clock of the address.
	always @(posedge mclk)
	begin
		ssrd_s0 <= SS_RD;
		ssrd_s1 <= ssrd_s0;
	end
	assign ss_bcr_hold = 1'b0 && (sscs_s0==0 && sscs_s1==0 && sscs_s2==0 && ssrd_s0==0 && ssrd_s1==0);

	always @(posedge mclk)
	if(!ss_bcr_hold)
	begin
		ss_bcr_data_out <=
			(SS_ADDR[6]==1)? ss_hd_reg_out :	// [HDC] 0x25807040
			(SS_ADDR[5:1]==5'b00_000)? 16'h5253 : // ID: "SR"
			(SS_ADDR[5:1]==5'b00_001)? 16'h1206 : // ver: HW1.2 && SW0.6
			(SS_ADDR[5:2]==4'b00_01 )? ss_reg_ctrl :
			(SS_ADDR[5:2]==4'b00_10 )? ss_reg_stat :
			(SS_ADDR[5:1]==5'b00_110)? ss_reg_timer[31:16] :
			(SS_ADDR[5:1]==5'b00_111)? ss_reg_timer[15: 0] :
			(SS_ADDR[5:2]==4'b01_00 )? ss_reg_cmd :
			(SS_ADDR[5:2]==4'b01_01 )? ss_reg_data :
			(SS_ADDR[5:2]==4'b01_10 )? ss_fifo_data_out :
			(SS_ADDR[5:1]==5'b10_000)? mon_value[31:16] :	// [ABUS_EXP] 0x25807020: timing monitor
			(SS_ADDR[5:1]==5'b10_001)? mon_value[15: 0] :
			(SS_ADDR[5:2]==4'b10_01 )? {13'b0, ss_map} :	// [PHASE4] 0x25807024
			16'h0000;
	end


	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0)
			ss_reg_ctrl <= 16'h0100;
		else if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b00_01)
			ss_reg_ctrl <= SS_DATA;
	end

	// Saturn set and STM32 reset
	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0)
			ss_reg_cmd <= 4'b0000;
		else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h10)
			ss_reg_cmd <= 0;
		else if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b01_00)
			ss_reg_cmd <= SS_DATA;
	end

	// [SDRAM_LOCK] see st_lock above. st_sd_allow is registered (one clock
	// late either way: the STM32 answers a command microseconds after it).
	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			st_lock <= 0;
			st_sd_allow_r <= 1;
		end else begin
			if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h04 && ST_AD[15]==1)
				st_lock <= 1;
			st_sd_allow_r <= (st_lock==0) || (ss_reg_cmd!=16'h0000);
		end
	end
	assign st_sd_allow = st_sd_allow_r;

	// Saturn or STM32 set
	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			ss_reg_data <= 1'b0;
		end else begin
			if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b01_01)
				ss_reg_data <= SS_DATA;
			else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h12)
				ss_reg_data <= ST_AD;
		end
	end




	always @(posedge mclk)
	begin
		if(ss_timer_feed==7'd99)
			ss_timer_feed <= 0;
		else
			ss_timer_feed <= ss_timer_feed+7'b1;
	end

	always @(posedge mclk)
	begin
		if(ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b00_11)
			ss_reg_timer <= 0;
		else if(ss_timer_feed==0) begin
			ss_reg_timer <= ss_reg_timer+32'b1;
		end
	end


///////////////////////////////////////////////////////
// SATURN CDC FIFO                                   //
///////////////////////////////////////////////////////

	assign ss_fifo_read  = ss_rd_start==1 && (ss_cdc_cs==1 && SS_ADDR[5:2]==0);
	assign ss_fifo_write = ss_wr_start==1 && (ss_cdc_cs==1 && SS_ADDR[5:2]==0);

	assign fifo_reset = (NRESET==0 || st_fifo_reset==1);
	assign fifo_rd = (st_fifo_dir)? st_fifo_read  : ss_fifo_read;
	assign fifo_wr = (st_fifo_dir)? ss_fifo_write : st_fifo_write;
	assign fifo_wdata = (st_fifo_dir)? {SS_DATA[7:0], SS_DATA[15:8]} : ST_AD;

	assign ss_fifo_data_out = {fifo_q[7:0], fifo_q[15:8]};
	assign st_fifo_data_out = fifo_q;

	cdcfifo _cdcfifo(
				.sclr(fifo_reset),
				.clock(mclk),
				.rdreq(fifo_rd),
				.q(fifo_q),
				.wrreq(fifo_wr),
				.data(fifo_wdata),
				.empty(fifo_empty),
				.usedw(fifo_usedw),
				.full(fifo_full)
			);

	// Saturn set and STM32 reset
	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0)
			st_fifo_rcnt <= 0;
		else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h0e)
			st_fifo_rcnt <= 0;
		else if(ss_fifo_read)
			st_fifo_rcnt <= st_fifo_rcnt+1'b1;
	end


///////////////////////////////////////////////////////
// SATURN CDC                                        //
///////////////////////////////////////////////////////


	// enable CDC read out
	assign ss_cdc_en = ss_reg_ctrl[15];

	// 0x25800000
	assign ss_cdc_cs = (SS_CS2==0 && SS_ADDR[14:12]==3'b000);

	always @(posedge mclk)
	begin
		if(ss_wr_start==1 && ss_cdc_cs==1) begin
			if(SS_ADDR[5:2]==4'b00_11) ss_hirq_mask <= SS_DATA;
			if(SS_ADDR[5:2]==4'b01_10) ss_cr1   <= SS_DATA;
			if(SS_ADDR[5:2]==4'b01_11) ss_cr2   <= SS_DATA;
			if(SS_ADDR[5:2]==4'b10_00) ss_cr3   <= SS_DATA;
			if(SS_ADDR[5:2]==4'b10_01) ss_cr4   <= SS_DATA;
		end
	end

	always @(posedge mclk)
	begin
		ss_cdc_data_out <= 
			(SS_ADDR[5:2]==4'b00_00)? ss_fifo_data_out :
			(SS_ADDR[5:2]==4'b00_10)? ss_hirq :
			(SS_ADDR[5:2]==4'b00_11)? ss_hirq_mask :
			(SS_ADDR[5:2]==4'b01_10)? ss_resp1 :
			(SS_ADDR[5:2]==4'b01_11)? ss_resp2 :
			(SS_ADDR[5:2]==4'b10_00)? ss_resp3 :
			(SS_ADDR[5:2]==4'b10_01)? ss_resp4 :
			16'h0000;
	end

	assign SS_SSEL = ~ss_cdc_en;

	assign SS_IRQ = (ss_hirq&ss_hirq_mask)==0? 1'b0: 1'b1;

	assign SS_OUTEN = ~ss_cdc_en;


///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


///////////////////////////////////////////////////////
// SDRAM                                             //
///////////////////////////////////////////////////////


	// STM32 is LittleEndian system
	assign st_ram_addr = {st_reg_ctrl[11:10], fsmc_addr[23:0]};
	assign st_mask = {ST_BL1,ST_BL0};
	
	// Saturn CS0 memmap:
	// 02000000 - 02400000 :  4MB ROM Cart
	// 02400000 - 02800000 :  4MB RAM Cart
	// 02800000 - 03000000 :  8MB Free Space
	// 03000000 - 04000000 : 16MB Free Space
	// Saturn is BigEndian system
	// [PHASE4] CS1 0x24000000-0x24FEFFFF can be SDRAM bank 2 (ss_map[1])
	assign ss_ram_cs = ~SS_CS0 | ss_cs1_win;
	//wire[25:0] ss_ram_addr = {2'b0, SS_ADDR};
	assign ss_mask = {SS_WR0,SS_WR1};
	assign ss_ram_din = {SS_DATA[7:0], SS_DATA[15:8]};
	assign ss_ram_data_out = {ss_ram_dout[7:0], ss_ram_dout[15:8]};



	always @(posedge mclk)
	begin
		if(SS_CS1==0) begin
			// [PHASE4] CS1 window: bank 2
			ss_ram_addr <= {2'b10, SS_ADDR[23:0]};
		end else if(ss_cs0_mirror) begin
			// [PHASE4] boot mirror: CS0's first 1MB shows bank 2
			ss_ram_addr <= {2'b10, 4'b0000, SS_ADDR[19:0]};
		end else begin
			ss_ram_addr[25] <= 1'b0;
			ss_ram_addr[24] <= st_reg_ctrl[12] & SS_SCLK;
			ss_ram_addr[23:21] <= SS_ADDR[23:21];

			if(SS_ADDR[23:22]==2'b01 && ss_cs0_type==2'b10)
				ss_ram_addr[20:19] <= 2'b00;
			else
				ss_ram_addr[20:19] <= SS_ADDR[20:19];

			ss_ram_addr[18: 0] <= SS_ADDR[18:0];
		end
	end

	memhub _mh(
		NRESET, mclk,
		ss_ram_cs, ss_rd_start, ss_wr_start, ss_mask, ss_ram_wait, ss_ram_addr, ss_ram_din, ss_ram_dout,
		st_ram_cs_g, st_rd_start, st_wr_start, st_mask, st_ram_wait, st_ram_addr, ST_AD,      st_ram_data_out,	// [SDRAM_LOCK] st_ram_cs_g
		SD_CKE, SD_CS, SD_RAS, SD_CAS, SD_WE, SD_ADDR, SD_BA, SD_DQM, SD_DQ, ss_refresh, st_reg_sdram,
		ref_busy, ref_why,		// [SDRAM_OWN] for the timing monitor
		SS_FC1				// [SDRAM_OWN] step 1d: refresh inside Saturn refresh cycles
	);

	assign SD_CLK = sdclk;
	assign PSRAM_CS = 1'b1;
	
	// [ABUS_EXP] Phase 1: A-Bus read timing monitor (observes only).
	// Select a counter and take a snapshot by writing {clear(bit 15), sel(bits 4:0)}:
	// Saturn 0x25807020, STM32 FSMC register 0x30. Read the snapshot as two halves:
	// Saturn 0x25807020 (high) / 0x25807022 (low), STM32 0x30 / 0x32. See abusmon.v.
	assign mon_ss_wr = (ss_wr_start==1 && ss_reg_lo==1 && SS_ADDR[5:2]==4'b10_00);
	assign mon_st_wr = (st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h30);
	assign mon_cmd = mon_ss_wr ? SS_DATA : ST_AD;

	// [PIN_TIMING] all counters on again: with the pins constrained the size no longer matters
	abusmon #(.COLL_STATS(1), .SLOT_STATS(1), .FC1_STATS(1)) _mon(
		.reset(NRESET), .clk(mclk),
		.cs0(~SS_CS0), .rd_start(ss_rd_start), .nwait(ss_ram_wait),	// [PHASE4] CS0 only (not the CS1 window)
		.st_op((st_rd_start==1 || st_wr_start==1) && fsmc_addr[24]==1 && st_sd_allow==1),
		.st_blk((st_rd_start==1 || st_wr_start==1) && fsmc_addr[24]==1 && st_sd_allow==0),	// [SDRAM_LOCK]
		.ref_busy(ref_busy), .ref_why(ref_why), .fc1(SS_FC1),
		.ss_rst_cnt(ssrst_cnt), .ss_rst_level(ssrst_s[2]),	// [PHASE4] Saturn reset watch
		.clear((mon_ss_wr || mon_st_wr) && mon_cmd[15]),
		.load(mon_ss_wr || mon_st_wr),
		.sel(mon_cmd[4:0]),
		.value(mon_value)
	);

///////////////////////////////////////////////////////
// [HDC] Hard disk controller (FPGA/HARD-DISK-PLAN.md)
///////////////////////////////////////////////////////

	// The Saturn writes LBA + count (+ fills the buffer for a write), then the
	// command: busy is set and the STM32 gets ST_STAT bit 3. The STM32 moves the
	// sectors between the SD card and the buffer and writes the result into
	// HD_STAT, which clears busy. HD_SECT (STM32-written) is the disk size in
	// sectors, 0 = no fast path. Registers (Saturn 0x258070xx / FMC 0x600000xx):
	//   40 HD_ID "HD"   44/46 LBA high/low   48 COUNT   4A CMD (1 read, 2 write)
	//   4C STAT (bit 15 busy, 7-0 result)    50/52 SECT high/low
	// Buffer: Saturn 0x25804000-0x25805FFF, FMC 0x60800000-0x60801FFF; byte n
	// of the buffer is byte n on both sides (the Saturn side swaps, as the CD
	// FIFO port does).

	assign ss_hd_cs  = (SS_CS2==0 && SS_ADDR[14:13]==2'b10);	// 0x25804000
	assign ss_hd_rcs = ss_reg_cs && (SS_ADDR[6]==1);			// 0x25807040


	assign ss_hd_cmd_wr  = (ss_wr_start==1 && ss_hd_rcs==1 && SS_ADDR[5:1]==5'b00_101);
	assign st_hd_stat_wr = (st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h4c);

	always @(negedge NRESET or posedge mclk)
	begin
		if(NRESET==0) begin
			hd_lba_h <= 0;
			hd_lba_l <= 0;
			hd_count <= 0;
			hd_cmd <= 0;
			hd_sect_h <= 0;
			hd_sect_l <= 0;
			hd_result <= 0;
			hd_busy <= 0;
			st_irq_hd <= 0;
		end else begin
			if(ss_wr_start==1 && ss_hd_rcs==1) begin
				if(SS_ADDR[5:1]==5'b00_010) hd_lba_h <= SS_DATA;
				if(SS_ADDR[5:1]==5'b00_011) hd_lba_l <= SS_DATA;
				if(SS_ADDR[5:1]==5'b00_100) hd_count <= SS_DATA;
				if(SS_ADDR[5:1]==5'b00_101) hd_cmd   <= SS_DATA;
			end
			if(st_wr_start==1 && st_reg_sel) begin
				if(fsmc_addr[7:0]==8'h50) hd_sect_h <= ST_AD;
				if(fsmc_addr[7:0]==8'h52) hd_sect_l <= ST_AD;
			end

			if(ss_hd_cmd_wr)
				hd_busy <= 1'b1;
			else if(st_hd_stat_wr) begin
				hd_busy <= 1'b0;
				hd_result <= ST_AD[7:0];
			end

			if(ss_hd_cmd_wr)
				st_irq_hd <= 1'b1;
			else if(st_wr_start==1 && st_reg_sel && fsmc_addr[7:0]==8'h06)
				st_irq_hd <= st_irq_hd&(~ST_AD[3]);
		end
	end

	assign hd_stat = {hd_busy, 7'b0, hd_result};

	// both registered by the read muxes they feed (ss_bcr_data_out, st_reg_data_out)
	assign ss_hd_reg_out =
			(SS_ADDR[5:1]==5'b00_000)? 16'h4844 :	// "HD"
			(SS_ADDR[5:1]==5'b00_010)? hd_lba_h :
			(SS_ADDR[5:1]==5'b00_011)? hd_lba_l :
			(SS_ADDR[5:1]==5'b00_100)? hd_count :
			(SS_ADDR[5:1]==5'b00_101)? hd_cmd :
			(SS_ADDR[5:1]==5'b00_110)? hd_stat :
			(SS_ADDR[5:1]==5'b01_000)? hd_sect_h :
			(SS_ADDR[5:1]==5'b01_001)? hd_sect_l :
			16'h0000;

	assign st_hd_reg_out =
			(fsmc_addr[5:1]==5'b00_000)? 16'h4844 :
			(fsmc_addr[5:1]==5'b00_010)? hd_lba_h :
			(fsmc_addr[5:1]==5'b00_011)? hd_lba_l :
			(fsmc_addr[5:1]==5'b00_100)? hd_count :
			(fsmc_addr[5:1]==5'b00_101)? hd_cmd :
			(fsmc_addr[5:1]==5'b00_110)? hd_stat :
			(fsmc_addr[5:1]==5'b01_000)? hd_sect_h :
			(fsmc_addr[5:1]==5'b01_001)? hd_sect_l :
			16'h0000;

	// The buffer. Saturn port: the address straight from the pins (the read
	// data is two clocks behind it, well inside a CS2 cycle; the CD FIFO port
	// takes longer), writes on ss_wr_start, byte lanes from SS_WR0/SS_WR1 as in
	// the SDRAM path. STM32 port: fsmc_addr is stable from ALE; the data reaches
	// st_reg_data_out two clocks later, the wait ends about four clocks after
	// ALE ([ALE_SYNC]).

	hdcram _hdcram(
		.clk(mclk),
		.a_addr(SS_ADDR[12:1]), .a_we(ss_wr_start==1 && ss_hd_cs==1), .a_be({~SS_WR0, ~SS_WR1}),
		.a_din({SS_DATA[7:0], SS_DATA[15:8]}), .a_q(hd_a_q),
		.b_addr(fsmc_addr[12:1]), .b_we(st_wr_start==1 && st_hd_sel), .b_be({~ST_BL1, ~ST_BL0}),
		.b_din(ST_AD), .b_q(st_hd_q)
	);

	always @(posedge mclk)
		ss_hd_data_out <= {hd_a_q[7:0], hd_a_q[15:8]};

	assign SS_WAIT = ss_ram_wait;
	// [ALE_SYNC] unchanged: ale_set holds the wait from ST_ALE until ale_ack
	// rises (through ale_sync, which needs no term of its own), ale_ack until it
	// falls two clocks after st_rd_start/st_wr_start (was one).
	assign ST_WAIT = st_ram_wait & ~ale_set & ~ale_ack;

endmodule

