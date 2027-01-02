# Depth derates (STA-111) from the shell: a corner's tables made, changed and
# undone, the option and the report. Any error fails it.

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

sta_run ;# makes the default corner
expect_error "off" {*STA-RPT-010*} { sta_depth_derates }
sta_set_option aocv_enabled true
expect_error "no tables" {*STA-VAR-007*} { sta_depth_derates }
set corner sta_corner:default
set table [create_sta_depth_derate -corner $corner -early_late LATE -depths {1 50} -values {1.5 1.5}]
expect_match "derates" [report sta_depth_derates -digits 2] {Late fall.*1\.00 +1\.00 +1\.50 +1\.50 +data +corner, plain}
expect_match "in paths" [report sta_paths -columns derate] {1\.500}
update_sta_depth_derate $table -values {1.25 1.25}
expect_match "changed" [report sta_depth_derates -digits 2] {1\.25 +1\.25 +data}
undo
expect_match "undone" [report sta_depth_derates -digits 2] {1\.50 +1\.50 +data}
expect_error "values" {*STA-SCN-015*needs 2 values*} { update_sta_depth_derate $table -values 1.25 }
expect_error "early or late" {*STA-SCN-015*} { create_sta_depth_derate -corner $corner -early_late BOTH -depths 1 -values 1.1 }
expect_error "unknown option" {*STA-*} { sta_depth_derates -worst }
create_sta_depth_derate -corner $corner -kind NET -part CLOCK -rf FALL -early_late LATE -distances {0 100} -values {1.1 1.2}
expect_error "cells of nets" {*STA-SCN-015*} { create_sta_depth_derate -corner $corner -cells INV_X1 -kind NET -early_late LATE -depths 1 -values 1.1 }
undo
expect_match "help" [sta_depth_derates -help] {how deep and wide}
delete_sta_depth_derate $table
expect_error "deleted" {*STA-VAR-007*} { sta_depth_derates }
undo
sta_set_option statistical_timing true
create_sta_cell_variation -corner $corner -ratio 0.05
expect_error "both" {*STA-VAR-008*} { sta_paths }
sta_set_option aocv_enabled false
expect_match "varied" [report sta_paths -columns sigma] {Sigma}
