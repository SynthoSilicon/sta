# sta's C++ API from another extension: run by `le test slack_history` in a project that
# has sta and this one.

proc expect {what actual expected} {
    if {$actual ne $expected} { error "$what: expected \"$expected\", got \"$actual\"" }
}

set dir $::env(LE_LIBERTY_TEST_DATA_DIR)
set data [file normalize [file join [file dirname [file normalize [info script]]] .. .. .. sta tests data]]
read_liberty [file join $dir sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join $dir cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]

slack_history -start
slack_history -start
expect "nothing yet" [slack_history] ""
sta_sdc_eval {
    create_clock -name clk -period 1 [get_ports clk]
    set_input_delay 0.2 -clock clk [get_ports {a b rst_n}]
    set_output_delay 0.3 -clock clk [get_ports out]
}
sta_run
expect "after one update" [llength [slack_history]] 1
sta_run
expect "nothing changed" [llength [slack_history]] 1
sta_sdc_eval { set_output_delay 0.9 -clock clk [get_ports out] }
set worst [slack_history_worst 1]
expect "the output now" [lindex $worst 0] out
expect "its update is kept" [lindex [slack_history] 1] [lindex $worst 1]
if {[lindex [slack_history] 1] >= [lindex [slack_history] 0]} { error "no less slack: [slack_history]" }
expect "in order" [expr {[lindex [slack_history_worst] 1] <= [lindex [slack_history_worst] 3]}] 1

# What sta says goes through.
delete_sta_scenario [get_sta_scenarios]
create_sta_scenario -name off -mode [get_sta_modes] -corner [lindex [get_sta_corners] 0] -active false
if {![catch {slack_history_worst} message] || ![string match "*no scenario is active*" $message]} { error "not refused: $message" }
puts "slack_history Tcl test passed"
