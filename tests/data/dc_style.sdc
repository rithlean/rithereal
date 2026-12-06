###################################################################

# Created by write_sdc on Thu Dec  3 14:00:00 2026

###################################################################
set sdc_version 2.1

set_units -time ns -resistance kOhm -capacitance pF -voltage V -current mA
set_operating_conditions tt0p78v25c -library saed32rvt_tt0p78v25c
set_wire_load_model -name ForQA -library saed32rvt_tt0p78v25c
set_max_fanout 20 [current_design]
set_driving_cell -lib_cell INVX1_RVT [get_ports en]
set_load -pin_load 0.01 [get_ports {cnt[1]}]
set_load -pin_load 0.01 [get_ports {cnt[0]}]
set_case_analysis 1 [get_ports rst_n]
set_case_analysis 0 [get_ports se]
create_clock [get_ports clk]  -period 10  -waveform {0 5}
create_clock -name vclk -period 10
set_clock_uncertainty 0.1  [get_clocks clk]
set_input_delay -clock clk  -max 2  [get_ports {a b}]
set_input_delay -clock vclk 1 [get_ports sel]
set_output_delay -clock clk  2  [get_ports y]
set_false_path -from [get_ports rst_n] \
    -to [all_registers]
set_dft_signal -view existing_dft -type ScanEnable -port se
