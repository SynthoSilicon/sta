# A design timed with an object of every class a user sets up, saved, and opened in another
# le_shell (plan §4.4): every input is there and no library or result is, and with the
# libraries and the wires' RC read again the same reports come out. Any error fails it.
# It runs itself as that other le_shell, with STA_SAVING_TEST set to the directory.

proc expect {what actual expected} {
    if {$actual ne $expected} { error "$what: expected \"$expected\", got \"$actual\"" }
}
proc write_file {name text} {
    set out [open $name w]
    puts -nonewline $out $text
    close $out
}
proc read_file {name} {
    set in [open $name]
    set text [read $in]
    close $in
    return $text
}
proc expect_same {what a b} {
    foreach x [split $a \n] y [split $b \n] {
        if {$x ne $y} { error "$what differ:\n  $x\n  $y" }
    }
}

# The classes that sta_run and the other commands make. Every other one is the user's.
set results {sta_snapshots sta_summaries sta_paths sta_clock_checks sta_path_steps sta_delay_calculations
    sta_delay_neighbours sta_glitches sta_neighbours sta_violations sta_messages sta_correlation_runs
    sta_correlation_results}
set inputs {}
foreach command [lsort [info commands get_sta_*]] {
    set class [string range $command 4 end]
    if {![string match {*_at} $class] && ![string match {*_cmd} $class] && $class ni $results} { lappend inputs $class }
}

# Every object of a class. Without -of, a constraint's class has those of the current mode only.
proc all_of {class} {
    set found [get_$class]
    set modes [get_sta_modes]
    set exceptions [get_sta_exceptions -of $modes]
    foreach parents [list $modes $exceptions [get_sta_corners] [get_sta_scenarios] [get_sta_spice_setups]] {
        if {$parents ne "" && ![catch {get_$class -of $parents} children]} { lappend found {*}$children }
    }
    return [lsort -unique $found]
}
# Every object the user set up, with its properties but timing_version, which counts in a session.
proc set_up {} {
    set out ""
    foreach class $::inputs {
        foreach object [all_of $class] { append out "$class $object [get_properties $object]\n" }
    }
    return [regsub -all {timing_version \d+} $out {}]
}
# What the reports say, but when.
proc reports {} {
    set out ""
    foreach report {sta_summary sta_failures {sta_paths -count 20 -columns {slew load derate crosstalk sigma}}
            sta_glitches sta_crosstalk_nets sta_clocks sta_exceptions sta_audit sta_coverage sta_show_scenarios sta_show_voltage_models} {
        {*}$report
        append out "== $report\n[sta_last_result_cmd]\n"
    }
    return [regsub -all {sta \S+, \d{4}-\d\d-\d\d \d\d:\d\d:\d\d} $out {}]
}

set script [file normalize [info script]]
set data [file normalize [file join [file dirname $script] .. data]]
set libraries [list [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]]

if {[info exists env(STA_SAVING_TEST)]} {
    cd $env(STA_SAVING_TEST)
    read_db saved.led
    foreach class $results { expect "$class in the file" [get_$class] "" }
    expect "libraries in the file" [get_liberty_libraries] ""
    expect "RC in the file" [get_rc_corners] ""
    read_liberty {*}$libraries
    create_rc_corner -name typical
    read_spef -rc_corner typical hier.spef
    sta_run -count 20
    write_file reports2.txt [reports]
    expect_same "the reports" [read_file reports.txt] [read_file reports2.txt]
    # After the run, as a clock's properties include its timing.
    expect_same "what was set up" [read_file set_up.txt] [set_up]
    exit 0
}

set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_saving_[pid]"]
file delete -force $work
file mkdir $work
cd $work

create_technology -database_units_microns 1000
read_liberty {*}$libraries
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog hier.v]
current_schematic [get_schematics -of design:hier]
sta_bind -top design:hier

# --- One object of every class.

write_file func.sdc {
create_clock -name clk -period 0.3 [get_ports clk]
set_propagated_clock [get_clocks clk]
set_input_delay 0.05 -clock clk [get_ports d]
set_output_delay 0.05 -clock clk [get_ports {q1 q2}]
set_input_transition 0.02 [all_inputs]
}
write_file all.sdc {
create_clock -name clk -period 0.4 [get_ports clk]
create_clock -name v -period 0.8
create_generated_clock -name g -source [get_ports clk] -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]
set_clock_latency -source -early 0.01 [get_clocks clk]
set_clock_uncertainty -setup 0.05 [get_clocks clk]
set_clock_transition -rise 0.03 [get_clocks clk]
set_propagated_clock [get_clocks g]
set_clock_groups -asynchronous -group [get_clocks g] -group [get_clocks v]
set_sense -type clock -positive -clocks [get_clocks g] [get_pins u_out/A]
set_ideal_network -no_propagate [get_ports d]
set_ideal_latency 0.1 [get_ports d]
set_ideal_transition -max 0.2 [get_ports d]
set_clock_gating_check -setup 0.1 -high [get_cells u_out]
set_min_pulse_width -low 0.3 [get_clocks clk]
set_max_time_borrow 0.2 [get_clocks clk]
set_clock_jitter -clock [get_clocks clk] -cycle 0.01
set_input_delay 0.05 -clock clk [get_ports d]
set_output_delay 0.1 -clock clk [get_ports {q1 q2}]
set_load 0.01 [concat [get_ports q2] [get_nets m1]]
set_driving_cell -lib_cell BUF_X1 -input_transition_rise 0.05 [get_ports d]
set_drive 0.5 [get_ports clk]
set_input_transition -fall 0.04 [get_ports d]
set_fanout_load 2 [get_ports q1]
set_port_fanout_number 3 [get_ports q1]
set_resistance 0.1 [get_nets m1]
set_max_transition 0.5 [current_design]
set_max_capacitance 0.002 [get_ports q1]
set_case_analysis 0 [get_pins u_mid2/u_leaf/u_ff/D]
set_disable_timing [get_lib_cells CKBUF_X1]
set_data_check -from [get_pins u_out/A] -to [get_pins u_mid1/u_leaf/u_ff/D] -setup 0.1
set_timing_derate -late 1.05
set_timing_derate -early -cell_delay 0.95 [get_cells u_out]
set_multicycle_path 2 -setup -end -to [get_pins u_mid1/u_leaf/u_ff/D]
group_path -name ins -weight 2 -from [get_ports d]
set_operating_conditions -analysis_type on_chip_variation typical
set_wire_load_mode enclosed
set_voltage 0.9 -min 0.95 -object_list {VDD}
create_voltage_area -name va -coordinate {0 0 10 10} [get_cells u_mid1]
set_level_shifter_strategy -rule low_to_high
set_max_area 100
}
write_file hier.spef {*SPEF "IEEE 1481-1998"
*DESIGN "hier"
*DATE "today"
*VENDOR "written by hand"
*PROGRAM "none"
*VERSION "1"
*DESIGN_FLOW "PIN_CAP NONE"
*DIVIDER /
*DELIMITER :
*BUS_DELIMITER [ ]
*T_UNIT 1 NS
*C_UNIT 1 FF
*R_UNIT 1 OHM
*L_UNIT 1 HENRY

*D_NET m1 9
*CONN
*I u_mid1/u_buf:Z O
*I u_mid2/u_leaf/u_inv:A I
*I u_out:A I
*CAP
1 u_mid1/u_buf:Z 2
2 u_out:A 2
3 u_out:A u_mid2/u_buf:Z 5
*RES
1 u_mid1/u_buf:Z u_mid2/u_leaf/u_inv:A 150
2 u_mid2/u_leaf/u_inv:A u_out:A 100
*END

*D_NET q1 7
*CONN
*I u_mid2/u_buf:Z O
*P q1 O
*CAP
1 q1 2
2 u_mid2/u_buf:Z u_out:A 5
*RES
1 u_mid2/u_buf:Z q1 200
*END
}
create_rc_corner -name typical
read_spef -rc_corner typical hier.spef
sta_read_sdc -mode func func.sdc
sta_read_sdc -mode all all.sdc
create_sta_corner -name slow -library_names sta_tt_0p9v -temperature 125 -rc_corner typical
create_sta_corner -name fast -library_names sta_tt_0p9v -temperature -40 -rc_corner typical
create_sta_supply_voltage -corner sta_corner:slow -name VDD -voltage 0.9
create_sta_voltage_exception -corner sta_corner:slow -cells {IP_* BUF_X1} -instances {instance:u_out instance:u_mid1/u_leaf}
create_sta_cell_variation -corner sta_corner:slow -ratio 0.05
foreach corner {slow fast} { create_sta_depth_derate -corner sta_corner:$corner -early_late LATE -depths {1 4} -values {1.1 1.05} }
create_sta_scenario -name func_slow -mode sta_mode:func -corner sta_corner:slow -crosstalk true -noise true
create_sta_scenario -name func_fast -mode sta_mode:func -corner sta_corner:fast -setup false
create_sta_scenario -name all_slow -mode sta_mode:all -corner sta_corner:slow -crosstalk true -noise true
sta_use_scenarios {func_slow func_fast all_slow}
sta_set_option aocv_enabled true
create_sta_crosstalk_ignore -scenario sta_scenario:all_slow -nets net:m1 -neighbours net:q1
create_sta_delay_override -scenario sta_scenario:func_slow -from pin:u_out/A -to pin:u_out/Z -kind CELL -value 0.07
create_sta_transition_override -scenario sta_scenario:func_slow -pin pin:u_out/Z -value 0.05
create_sta_check_override -scenario sta_scenario:func_slow -from pin:u_mid1/u_leaf/u_ff/CK -to pin:u_mid1/u_leaf/u_ff/D -check SETUP -value 0.04
create_sta_spice_setup -name nominal -simulator NGSPICE -cell_netlists cells.sp
create_sta_spice_model -setup sta_spice_setup:nominal -file models.lib -section tt
create_sta_spice_corner -setup sta_spice_setup:nominal -corner sta_corner:slow -section ss
create_sta_spice_supply -setup sta_spice_setup:nominal -supply VDD -node vdd
create_sta_spice_pin_map -setup sta_spice_setup:nominal -cell BUF_X1 -pin A -spice_pin IN
sta_set_voltage_model -libraries {v08 v10} -library_hashes [list [string repeat 1 64] [string repeat 2 64]] -rails VDD -range {0.8 1.0} -max_gap 0.2 -method log \
    -statistics {delay {0.01 0.02 0.03 0.5} slew {0.01 0.02 0.03 0.5} constraint {0.01 0.02 0.03 0.5} capacitance {0.01 0.02 0.03 0.5}} \
    -early_margin 0.02 -late_margin 0.02 -cells 3 -points 100 -source leave_one_out -made_by test

foreach class $inputs {
    if {[all_of $class] eq ""} { error "nothing sets up $class: add it here, or to the results if sta makes it" }
}
sta_run -count 20
expect "there is a result" [expr {[get_sta_paths] ne ""}] 1
sta_crosstalk_nets
expect "crosstalk counts" [string match *m1* [sta_last_result_cmd]] 1
write_file reports.txt [reports]
write_file set_up.txt [set_up]
write_db saved.led

# --- The file, as `le check` reads it.

set info [db_info saved.led]
if {![regexp {extension sta .*this build has schema} $info]} { error "sta isn't in the file as expected:\n$info" }
foreach line [split $info \n] {
    if {[regexp {^  (Liberty\w*|Sta(Snapshot|Summary|Path|PathStep|ClockCheck|Delay(Calculation|Neighbour)|Glitch|Neighbour|Violation|Message|Correlation\w+)) } $line]} {
        error "saved, but isn't an input:$line"
    }
}

# --- Another session.

set env(STA_SAVING_TEST) $work
if {[catch {exec [info nameofexecutable] $script 2>@1} said]} { error "opened again: $said" }

cd /
file delete -force $work
