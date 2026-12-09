
#**************************************************************
# Create Clock
#**************************************************************

derive_pll_clocks -create_base_clocks

create_clock -name {ST_ALE} -period 10.000 [get_ports {ST_ALE}]

derive_clock_uncertainty


#**************************************************************
# [PIN_TIMING] SDRAM interface (K4S511632B-TC75, CL2 at 100 MHz)
#
# mclk = PLL clk[0] runs the controller; the SDRAM gets PLL clk[1]
# (same 100 MHz, +180 degrees) on SD_CLK. The clock as it leaves the
# SD_CLK pin is the reference for every SDRAM pin.
#
# Datasheet (-75): input setup tSS 1.5 ns, hold tSH 0.8 ns; output
# access tSAC 6.0 ns at CL2, output hold tOH 3.0 ns. Board traces
# ~0.2-0.3 ns are added to the worst case.
#**************************************************************

create_generated_clock -name sd_clk_pin \
	-source [get_pins -compatibility_mode {*pll1|clk[1]}] \
	[get_ports {SD_CLK}]

set mclk [get_clocks {*pll1|clk[0]}]

set sd_out [get_ports {SD_ADDR[*] SD_BA[*] SD_CS SD_RAS SD_CAS SD_WE SD_DQM[*] SD_CKE SD_DQ[*]}]
set_output_delay -clock sd_clk_pin -max  1.7 $sd_out
set_output_delay -clock sd_clk_pin -min -0.8 $sd_out

set_input_delay  -clock sd_clk_pin -max  6.3 [get_ports {SD_DQ[*]}]
set_input_delay  -clock sd_clk_pin -min  2.7 [get_ports {SD_DQ[*]}]

# Read data driven after SDRAM edge S (CL2: one clock after the READ edge)
# is captured one mclk later than the default analysis assumes (tsdram: the
# SD_DQ input registers take it three mclk edges after the READ command
# left). Setup only: the hold check must stay against the next word of the
# burst, which comes one SDRAM clock later (no -hold 1 here).
set_multicycle_path -from [get_clocks sd_clk_pin] -to $mclk -setup 2


#**************************************************************
# [PIN_TIMING] Saturn A-bus and STM32 FSMC
#
# Both buses are asynchronous to mclk (strobes are synchronized inside),
# so there is no datasheet budget to time them against. Instead every
# path is capped a little above its worst delay in the 1d build, which
# runs on hardware (slow 85C model, Quartus report_path, 2 Dec 2026):
#   Saturn inputs  -> registers       16.1 ns
#   STM32 inputs   -> registers       12.8 ns
#   registers      -> Saturn outputs  11.4 ns
#   registers      -> STM32 outputs    8.8 ns
#   Saturn inputs  -> Saturn outputs  17.6 ns (address decode to data)
# A larger design can then no longer stretch these paths unnoticed.
#**************************************************************

set ss_in  [get_ports {SS_ADDR[*] SS_DATA[*] SS_CS0 SS_CS1 SS_CS2 SS_RD SS_WR0 SS_WR1 SS_FC0 SS_FC1 SS_AAS SS_RST}]
set st_in  [get_ports {ST_AD[*] ST_ADDR[*] ST_CS ST_RD ST_WR ST_BL0 ST_BL1}]
set ss_out [get_ports {SS_DATA[*] SS_WAIT SS_IRQ SS_DATA_OE SS_DATA_DIR SS_OUTEN}]
set st_out [get_ports {ST_AD[*] ST_WAIT ST_GPIO2}]

set_max_delay -from $ss_in -to [get_registers *] 18.0
set_max_delay -from $st_in -to [get_registers *] 15.0
set_max_delay -from [get_registers *] -to $ss_out 13.5
set_max_delay -from [get_registers *] -to $st_out 11.0
set_max_delay -from $ss_in -to $ss_out 19.5

#**************************************************************
# [HDC] STM32 address -> mclk logic: two clocks.
#
# fsmc_addr is latched on ST_ALE, asynchronously to mclk. [ALE_SYNC]
# passes ALE through two flops and acts on the third mclk edge after it
# (st_rd_start/st_wr_start), and the STM32 samples read data only after
# ST_WAIT ends, about four edges after ALE. So every path from fsmc_addr
# into mclk registers has at least two clocks (the read data path,
# address -> st_reg_data_out or the disk buffer's address register ->
# st_reg_data_out, three). Single-cycle analysis of them was pessimistic
# (ale1 met it by one seed); the disk buffer's read mux made it fail.
# fsmc_cs and the ALE synchronizer itself are left at the default.
#**************************************************************
set_multicycle_path -from [get_registers {fsmc_addr[*]}] -to $mclk -setup 2
set_multicycle_path -from [get_registers {fsmc_addr[*]}] -to $mclk -hold 1
