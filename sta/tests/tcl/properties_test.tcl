# Timing as properties of pins, nets and cells (STA-073) from the shell, with the commands a user
# has. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg

expect "nothing to time yet" [get_properties pin:r3/D .sta_setup_slack] {}
sta_sdc_eval {
    create_clock -name clk -period 0.25 [get_ports clk]
    set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]
    set_output_delay 0.1 -clock clk [get_ports out]
}
sta_run -no_paths
expect "no paths" [get_sta_paths] {}
sta_run -check setup -count 100

# At each endpoint, what the paths say.
foreach path [get_sta_paths] {
    lassign [get_properties $path {.end_pin .end_port .slack}] pin port slack
    set end [expr {$pin ne "" ? $pin : $port}]
    if {abs([get_properties $end .sta_setup_slack] - $slack) > 1e-9} { error "$end: [get_properties $end .sta_setup_slack] isn't $slack" }
    expect "an end" [string is true -strict [get_properties $end .sta_ends_paths]] 1
}

# Filters, over pins, cells and nets.
set all [get_pins -of [get_instances]]
set failing [get_pins -of [get_instances] -filter {.sta_setup_slack < 0}]
set passing [get_pins -of [get_instances] -filter {.sta_setup_slack >= 0}]
if {![llength $failing] || [llength $failing] + [llength $passing] >= [llength $all]} { error "[llength $failing] and [llength $passing] of [llength $all]" }
foreach pin $failing {
    if {[get_properties $pin .sta_setup_slack] >= 0} { error "$pin doesn't fail" }
}
if {[lsearch $failing pin:r3/D] < 0} { error "r3/D isn't among $failing" }
expect "clock pins" [lsort [get_pins -of [get_instances] -filter {.sta_clocks == clk && .sta_starts_paths == 1}]] {pin:r1/CK pin:r2/CK pin:r3/CK}
foreach class {instances nets} {
    if {![llength [get_$class -filter {.sta_setup_slack < 0}]]} { error "no failing $class" }
}

# Tokens that lead on, and the list a user sees.
expect "its cell" [get_properties [get_properties instance:g1 .sta_liberty_cell] .name] NAND2_X1
expect "its pin" [get_properties [get_properties pin:g1/A .sta_liberty_pin] .name] A
report_properties pin:r3/D
set all [get_properties pin:r3/D]
foreach name {sta_setup_slack sta_hold_slack sta_setup_arrival sta_setup_required sta_ends_paths} {
    if {![dict exists $all $name]} { error "$name isn't in $all" }
}

# Edits, undo, the current scenario and units.
set slack [get_properties pin:r3/D .sta_setup_slack]
sta_sdc_eval { set_clock_uncertainty 0.05 [get_clocks clk] }
if {abs([get_properties pin:r3/D .sta_setup_slack] - ($slack - 0.05)) > 1e-9} { error "the uncertainty isn't in it" }
undo
expect "undone" [get_properties pin:r3/D .sta_setup_slack] $slack
current_sta_scenario sta_scenario:default
expect "the only scenario" [get_properties pin:r3/D .sta_setup_slack] $slack
expect "its worst" [get_properties sta_scenario:default .setup_worst_slack] [lindex [lsort -real [get_properties [get_sta_summaries -filter {.check == SETUP}] .worst_slack]] 0]
expect "its sinks" [get_properties [get_sta_clocks -of [get_sta_modes]] .sinks] 3
puts "properties_test: passed"
