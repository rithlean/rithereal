# Yosys: RTL to a flat Sky130 HD gate netlist with plain D flops.
# rith adds the scan cells afterwards, so scan flops (sdf*) are not used here.
# Environment: LIB, RTL (space-separated files), TOP, OUT.
set lib $::env(LIB)
foreach f $::env(RTL) { yosys read_verilog -sv $f }
yosys synth -flatten -top $::env(TOP)
yosys dfflibmap -liberty $lib -dont_use *sdf* -dont_use *edf* -dont_use *probe* -dont_use *lpflow*
yosys opt
yosys abc -liberty $lib -dont_use *sdf* -dont_use *edf* -dont_use *probe* -dont_use *lpflow* \
  -dont_use *_0 -dont_use *clkbuf* -dont_use *clkinv* -dont_use *dlygate* -dont_use *clkdly*
yosys hilomap -singleton -hicell sky130_fd_sc_hd__conb_1 HI -locell sky130_fd_sc_hd__conb_1 LO
yosys setundef -zero
yosys splitnets -ports
yosys opt_clean -purge
yosys insbuf -buf sky130_fd_sc_hd__buf_2 A X
yosys tee -o $::env(OUT).stat stat -liberty $lib
yosys write_verilog -noattr -noexpr -nohex -nodec $::env(OUT)
