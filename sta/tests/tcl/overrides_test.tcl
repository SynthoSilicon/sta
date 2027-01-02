# Overridden delays, transitions and checks (STA-053) from the shell: the generated
# commands, tokens, undo, refusals and reports. Any error fails it.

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

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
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
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg
sta_sdc_eval {
    create_clock -name c -period 10 [get_ports clk]
    set_input_delay 1 -clock c [get_ports a]
}
sta_run
set s [get_sta_scenarios default]

set before [report sta_paths -to r3/D]
set d [create_sta_delay_override -scenario $s -kind CELL -from pin:g2/B -to pin:g2/Z -value 2]
create_sta_delay_override -scenario $s -kind NET -from pin:g2/Z -to pin:r3/D -min_max MAX -add true -value 0.5
create_sta_delay_override -scenario $s -kind NET -from_port port:a -to pin:r1/D -rf RISE -value 0.25
create_sta_transition_override -scenario $s -pin pin:g2/Z -value 0.15
create_sta_transition_override -scenario $s -port port:a -value 0.2
create_sta_check_override -scenario $s -check SETUP -from pin:r3/CK -to pin:r3/D -value 1
expect "delays" [llength [get_sta_delay_overrides -of $s]] 3
expect "transitions" [llength [get_sta_transition_overrides -of $s]] 2
expect "checks" [llength [get_sta_check_overrides -of $s]] 1
expect "in the session's units" [expr {abs([get_properties $d .value] - 2) < 1e-9}] 1
set overridden [report sta_paths -to r3/D]
expect_match "a cell" $overridden {2\.0+[^\n]*override}
expect_match "a net" $overridden {0\.50+[^\n]*override}
expect_match "a check" $overridden {setup time of end, override}
expect_match "how it is worked out" [report sta_explain_delay -from g2/B -to g2/Z] {Override instead of the calculated delay: }

update_sta_delay_override $d -value 3
expect_match "updated" [report sta_paths -to r3/D] {3\.0+[^\n]*override}
undo
expect_match "undone" [report sta_paths -to r3/D] {2\.0+[^\n]*override}

expect_error "no such arc" "*STA-SCN-013*no cell arc goes from g2/Z to g2/B*" {
    create_sta_delay_override -scenario $s -kind CELL -from pin:g2/Z -to pin:g2/B -value 1
}
expect_error "no such net" "*STA-SCN-013*no net goes from g1/Z to r3/D*" {
    create_sta_delay_override -scenario $s -kind NET -from pin:g1/Z -to pin:r3/D -value 1
}
expect_error "no such check" "*STA-SCN-013*no recovery check of r3/D against r3/CK*" {
    create_sta_check_override -scenario $s -check RECOVERY -from pin:r3/CK -to pin:r3/D -value 1
}
expect_error "a negative transition" "*STA-SCN-013*can't be negative*" {
    create_sta_transition_override -scenario $s -pin pin:g2/Z -value -1
}

delete_sta_delay_override [get_sta_delay_overrides -of $s]
delete_sta_transition_override [get_sta_transition_overrides -of $s]
delete_sta_check_override [get_sta_check_overrides -of $s]
# Without the line that says when it was made.
proc body {text} { regsub -line {^sta [0-9.]+, .*$} $text "" text; return $text }
expect "all taken away" [body [report sta_paths -to r3/D]] [body $before]
puts "overrides_test passed"
