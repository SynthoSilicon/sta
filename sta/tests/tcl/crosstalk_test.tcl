# Crosstalk in timing (STA-122) from the shell: the option that turns it on, the
# worst nets, the path column, a net's own report, edits and undo. Any error fails it.

proc expect_match {what text pattern} {
    if {![regexp $pattern $text]} {
        error "$what: expected $pattern in:\n$text"
    }
}

proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: no error"
    }
    if {![string match $pattern $message]} {
        error "$what: expected an error matching \"$pattern\", got \"$message\""
    }
}

# What a command that prints a report wrote.
proc report {args} {
    {*}$args
    return [sta_last_result_cmd]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog chain.v]
current_schematic [get_schematics -of design:chain]
sta_bind -top design:chain
sta_sdc_eval {
    create_clock -name c -period 10
    set_input_transition 0.08 [get_ports in]
    set_input_delay 1 -clock c [get_ports in]
    set_output_delay 1 -clock c [get_ports out]
}

# n1 has most of its capacitance to neighbours that aren't known, as before routing.
create_rc_corner -name typ
create_net_parasitics -rc_corner rc_corner:typ -net net:n1 -source mock -node_count 2 \
    -node_pins {pin:u1/Z pin:u2/A} -node_pin_index {0 1} -res_a {0} -res_b {1} -res_ohms {400} \
    -cap_node {0 1} -cap_farads {0.003 0.003} -cc_node {1} -cc_other {{}} -cc_other_node {0} -cc_farads {0.006}

expect_error "off" {*STA-RPT-006*} { sta_crosstalk_nets }
expect_match "no part of the net's report" [expr {[string match *rosstalk* [report sta_explain_delay -from u1/Z -to u2/A]] ? "there" : "none"}] none

sta_set_option crosstalk true
expect_match "worst nets" [report sta_crosstalk_nets] {Setup: crosstalk makes 1 net slower.*n1 +u2/A +\(unknown\)}
expect_match "hold" [report sta_crosstalk_nets -check hold] {Hold: crosstalk makes 1 net faster}
expect_match "column" [report sta_paths -columns crosstalk] {Crosstalk}
expect_match "net" [report sta_explain_delay -from u1/Z -to u2/A] {Added by crosstalk: [0-9.]*[1-9]}

set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_crosstalk_[pid].rpt"]
sta_crosstalk_nets -digits 6 -file $file
set in [open $file]
set text [read $in]
close $in
file delete $file
expect_match "file" $text {Setup: crosstalk makes 1 net slower}

expect_error "check" {*STA-RPT-001*} { sta_crosstalk_nets -check slow }
expect_error "unknown option" {*STA-*} { sta_crosstalk_nets -worst }
expect_match "help" [sta_crosstalk_nets -help] {Prints the nets crosstalk changes most}

undo
expect_error "off again" {*STA-RPT-006*} { sta_crosstalk_nets }
update_sta_scenario sta_scenario:default -crosstalk true
expect_match "one scenario's" [report sta_crosstalk_nets -scenarios default] {crosstalk makes 1 net slower}
puts "sta crosstalk timing Tcl test passed"
