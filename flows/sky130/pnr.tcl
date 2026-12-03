# OpenROAD: place and route a rith scan-inserted Sky130 HD netlist.
#   floorplan, PDN, read rith's DEF SCANCHAINS, global placement, scan_opt
#   (placement-aware chain reorder), CTS, timing repair, global and detailed
#   routing, fill. Writes OUT.def (with the reordered SCANCHAINS), OUT.v and OUT.odb.
# Environment: PLATFORM_DIR (ORFS flow/platforms/sky130hd), TOP, NETLIST,
#   SCANDEF, CLK, CLK_PERIOD (ns), UTIL (%), OUT.
set P $::env(PLATFORM_DIR)
set top $::env(TOP)

# Manhattan length of every scan link (driver cell to the SCD pin it feeds,
# or scan-in port to the first cell), in microns.
proc scan_wire_length {} {
  set block [ord::get_db_block]
  set total 0
  foreach inst [$block getInsts] {
    set it [$inst findITerm SCD]
    if { $it == "NULL" || $it == "" } { continue }
    set net [$it getNet]
    if { $net == "NULL" } { continue }
    set p1 [$inst getLocation]
    foreach d [$net getITerms] {
      if { [$d isOutputSignal] } {
        set p2 [[$d getInst] getLocation]
        set total [expr {$total + abs([lindex $p1 0] - [lindex $p2 0]) + abs([lindex $p1 1] - [lindex $p2 1])}]
      }
    }
    foreach b [$net getBTerms] {
      set bb [$b getBBox]
      set total [expr {$total + abs([lindex $p1 0] - [$bb xMin]) + abs([lindex $p1 1] - [$bb yMin])}]
    }
  }
  return [format %.1f [expr {$total / double([$block getDbUnitsPerMicron])}]]
}

read_lef $P/lef/sky130_fd_sc_hd.tlef
read_lef $P/lef/sky130_fd_sc_hd_merged.lef
read_liberty $P/lib/sky130_fd_sc_hd__tt_025C_1v80.lib
read_verilog $::env(NETLIST)
link_design $top

create_clock -name clk -period $::env(CLK_PERIOD) [get_ports $::env(CLK)]
set_input_delay 0 -clock clk [delete_from_list [all_inputs] [get_ports $::env(CLK)]]
set_output_delay 0 -clock clk [all_outputs]
source $P/setRC.tcl
set_dont_use {*probe* *lpflow* *_0 sky130_fd_sc_hd__clkdlybuf* sky130_fd_sc_hd__dlygate*}

puts "== floorplan"
initialize_floorplan -utilization $::env(UTIL) -aspect_ratio 1 -core_space 4 -site unithd
source $P/make_tracks.tcl
place_pins -hor_layers met3 -ver_layers met2
tapcell -distance 14 -tapcell_master sky130_fd_sc_hd__tapvpwrvgnd_1
source $P/global_connect.tcl
global_connect
source $P/pdn.tcl
pdngen

puts "== scan chains from rith"
read_def -incremental $::env(SCANDEF)

puts "== place"
global_placement -density 0.6
detailed_placement
puts "RITH scan_wire_length_rith_order [scan_wire_length]"
scan_opt
detailed_placement
puts "RITH scan_wire_length_after_scan_opt [scan_wire_length]"
estimate_parasitics -placement
repair_design
detailed_placement
check_placement

puts "== cts"
repair_clock_inverters
clock_tree_synthesis -root_buf sky130_fd_sc_hd__clkbuf_16 \
  -buf_list {sky130_fd_sc_hd__clkbuf_4 sky130_fd_sc_hd__clkbuf_8} -sink_clustering_enable
set_propagated_clock [all_clocks]
detailed_placement
estimate_parasitics -placement
repair_timing -setup
repair_timing -hold -hold_margin 0.05
detailed_placement
check_placement

puts "== route"
set_routing_layers -signal met1-met5 -clock met3-met5
global_route -congestion_iterations 30
set_thread_count [exec nproc]
detailed_route -output_drc $::env(OUT)_drc.rpt -verbose 1
filler_placement {sky130_fd_sc_hd__fill_1 sky130_fd_sc_hd__fill_2 sky130_fd_sc_hd__fill_4 sky130_fd_sc_hd__fill_8}
check_placement

puts "== reports"
estimate_parasitics -global_routing
report_checks -path_delay max -format end
report_checks -path_delay min -format end
puts "RITH wns [sta::worst_slack -max]"
puts "RITH whs [sta::worst_slack -min]"
report_design_area
puts "RITH scan_wire_length_routed [scan_wire_length]"
write_def $::env(OUT).def
write_verilog $::env(OUT).v
write_db $::env(OUT).odb
