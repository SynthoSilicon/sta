# sta_limits and sta_audit (STA-068) from the shell: the limits a mode sets, what
# is missing from its constraints, files, options and errors. Any error fails it.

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
}

expect_match "no output delay" [report sta_audit] {\n *1 +output_without_delay }
expect_match "which" [report sta_audit -only output_without_delay] {output_without_delay: 1\n=+\nPin\n=+\nout\n}
sta_sdc_eval { set_output_delay 1 -clock c [get_ports out] }
expect_match "set" [report sta_audit] {\n *0 +output_without_delay }
undo
expect_match "undone" [report sta_audit] {\n *1 +output_without_delay }
redo

expect_match "meets its limits" [report sta_limits -kinds max_transition] {\n *0 +[0-9]+ +[0-9.]+ +max_transition}
sta_sdc_eval { set_max_transition 0.001 [current_design] }
expect_match "too tight" [report sta_limits -kinds max_transition] {-[0-9.]+ +[0-9.]+ +0.001 +(rise|fall) +design +}
undo
expect_match "undone limit" [report sta_limits -kinds max_transition] {\n *0 +[0-9]+ +[0-9.]+ +max_transition}
redo

set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_limits_[pid].rpt"]
sta_limits -count 1 -file $file
sta_audit -count 0 -file $file -append
set f [open $file]
set text [read $f]
close $f
file delete $file
expect_match "both in the file" $text {sta_limits.*sta_audit}

expect_error "kind" {*STA-RPT-001*} { sta_limits -kinds slow }
expect_error "audit kind" {*STA-RPT-001*} { sta_audit -only slow }
expect_error "both lists" {*-only*-skip*} { sta_audit -only loop -skip loop }
expect_error "unknown option" {*STA-*} { sta_limits -worst }
expect_error "unknown scenario" {*STA-SCN-005*} { sta_audit -scenarios nope }
expect_match "help" [sta_limits -help] {over its limit}
expect_match "audit help" [sta_audit -help] {missing from the constraints}

update_sta_scenario [get_sta_scenarios] -drv false
expect_error "all off" {*STA-RPT-007*} { sta_limits }
undo
expect_match "on again" [report sta_limits] {Summary}
