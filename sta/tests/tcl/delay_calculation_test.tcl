# sta_report_delay_calculation (STA-051): a net's RC in a cell's and a wire's
# delay, tokens and names, -min and -scenario, and errors. Any error fails it.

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

proc report {args} {
    sta_report_delay_calculation {*}$args
    return [sta_last_result_cmd]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join [liberty::test_data] cells.v] [file join $data verilog chain.v]
current_schematic [get_schematics -of design:chain]
sta_link -top design:chain
sta_sdc_eval {set_input_transition 0.08 [get_ports in]}

create_rc_corner -name typ
set rc [create_net_parasitics -rc_corner rc_corner:typ -net net:n1 -source mock -node_count 2 \
    -node_pins {pin:u1/Z pin:u2/A} -node_pin_index {0 1} -res_a {0} -res_b {1} -res_ohms {2} \
    -cap_node {0 1} -cap_farads {0.003 0.018}]

set cell [report -from pin:u1/A -to pin:u1/Z]
expect_match "header" $cell {Delay calculation from u1/A to u1/Z\nScenario default, max delays}
expect_match "pi model" $cell {0\.003000 pF near, 2\.000000 kohm, 0\.020000 pF far}
expect_match "effective capacitance" $cell {Effective capacitance for the delay: 0\.01\d+ pF \(\d+ passes\)}
set net [report -from u1/Z -to u2/A -min -scenario sta_scenario:default]
expect_match "min" $net {min delays}
expect_match "elmore" $net {Elmore delay: 0\.040000 ns}
expect_match "port" [report -from port:in -to u1/A] {Net arc: in}

# A changed resistance shows at once, and undo takes it back.
update_net_parasitics $rc -res_ohms {1}
expect_match "updated" [report -from u1/Z -to u2/A] {Elmore delay: 0\.020000 ns}
undo
expect_match "undone" [report -from u1/Z -to u2/A] {Elmore delay: 0\.040000 ns}

expect_error "no arc" {*STA-DLY-008*no arc goes from u1/A to u3/Z*} { sta_report_delay_calculation -from u1/A -to u3/Z }
expect_error "unknown pin" {*STA-DLY-008*} { sta_report_delay_calculation -from nope/A -to u3/Z }
expect_error "unknown token" {*STA-DLY-008*} { sta_report_delay_calculation -from pin:nope/A -to u3/Z }
expect_error "not a pin" {*STA-DLY-008*} { sta_report_delay_calculation -from net:n1 -to u3/Z }
expect_error "unknown scenario" {*STA-SCN-005*} { sta_report_delay_calculation -from u1/A -to u1/Z -scenario nope }
expect_error "missing -to" {*-from and -to are required*} { sta_report_delay_calculation -from u1/A }
expect_error "missing value" {*-to needs a value*} { sta_report_delay_calculation -from u1/A -to }
sta_set_active_scenarios {}
expect_error "no active scenario" {*STA-SCN-009*} { sta_report_delay_calculation -from u1/A -to u1/Z }
sta_set_active_scenarios default
update_net_parasitics $rc -node_pin_index {0 0} -res_a {} -res_b {} -res_ohms {}
expect_match "lumped" [report -from u1/A -to u1/Z] {no wire resistance}
update_net_parasitics $rc -node_count 3 -node_pin_index {0 2} -res_a {0} -res_b {1} -res_ohms {1}
expect_error "open RC" {*STA-DLY-006*doesn't connect u1/Z to u2/A*} { sta_report_delay_calculation -from u1/A -to u1/Z }
