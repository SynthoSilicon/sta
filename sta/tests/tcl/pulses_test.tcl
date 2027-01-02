# sta_clock_pulses (STA-065) from the shell: set_min_pulse_width, files, options,
# undo and errors. Any error fails it.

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
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg
sta_sdc_eval { create_clock -name c -period 10 [get_ports clk] }

expect_match "no minimum" [report sta_clock_pulses] {\n0 +0 +- +high *\n}
sta_sdc_eval { set_min_pulse_width -high 6 [get_clocks c] }
expect_match "too narrow" [report sta_clock_pulses] {\n3 +3 +-1\.0+ +high *\n0 +0 +- +low *\n}
expect_match "which" [report sta_clock_pulses -kinds high -count 1] {\n-1\.0+ +5\.0+ +6\.0+ +5\.0+ .* clock +c +r[123]/CK *\n=+\n+2 more}
undo
expect_match "undone" [report sta_clock_pulses] {\n0 +0 +- +high *\n}
redo
sta_sdc_eval { set_min_pulse_width 1 }
expect_match "for the design" [report sta_clock_pulses -kinds low -with_passing] {\n4\.0+ +5\.0+ +1\.0+ .* design +c +r[123]/CK}

set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_pulses_[pid].rpt"]
sta_clock_pulses -count 0 -file $file
sta_clock_pulses -kinds period -file $file -append
set f [open $file]
set text [read $f]
close $f
file delete $file
expect_match "both in the file" $text {sta_clock_pulses.*sta_clock_pulses -kinds period}

expect_error "kind" {*STA-RPT-001*} { sta_clock_pulses -kinds wide }
expect_error "unknown option" {*STA-*} { sta_clock_pulses -worst }
expect_error "unknown scenario" {*STA-SCN-005*} { sta_clock_pulses -scenarios nope }
expect_match "help" [sta_clock_pulses -help] {shorter than its minimum}
