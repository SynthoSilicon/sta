# sta_coverage from the shell: the counts, the file and line behind each reason, also for
# commands in a proc and in a design that was saved and read again, options, files and
# errors. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} { error "$what: expected \"$expected\", got \"$actual\"" }
}
proc expect_match {what text pattern} {
    if {![regexp $pattern $text]} { error "$what: expected $pattern in:\n$text" }
}
proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} { error "$what: no error" }
    if {![string match $pattern $message]} { error "$what: expected an error matching \"$pattern\", got \"$message\"" }
}
proc coverage {args} {
    sta_coverage {*}$args
    # The directories of the files are this run's own; nor is its date the same each time.
    return [regsub -all {sta \S+, \d{4}-\d\d-\d\d \d\d:\d\d:\d\d} [regsub -all {[^ (]*/([a-z_]+\.(sdc|upf):)} [sta_last_result_cmd] {\1}] {}]
}
proc write_file {name text} {
    set out [open $name w]
    puts $out $text
    close $out
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set libraries [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
set power [file join [upf::test_data] upf mv.upf]
set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_coverage_[pid]"]
file delete -force $work
file mkdir $work
cd $work

create_technology -database_units_microns 1000
read_liberty $libraries
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog mv.v]
current_schematic [get_schematics -of design:mv]
sta_bind -top design:mv
create_sta_corner -name typical

write_file clocks.sdc {create_clock -name clk -period 1.0 [get_ports clk]
set_input_delay 0.1 -clock clk [get_ports {d iso_en}]
set_output_delay 0.2 -clock clk [get_ports out]}
sta_read_sdc -mode run clocks.sdc
create_sta_scenario -name run -mode sta_mode:run -corner sta_corner:typical
expect_match "every check" [coverage] {\n *([0-9]+) +\1 +0 +100.0 +all\n}

# --- Lines: a plain command, one in a proc, one in a proc of another file that a proc calls.

write_file procs.sdc {proc cut {pin} {
    set_false_path -to $pin
}}
write_file cuts.sdc {source procs.sdc
proc cut_both {pins} {
    foreach pin $pins { cut $pin }
}
set_false_path -to [get_ports out]

cut u_core/r1/D
if {1} {
    cut_both r_out/D
}}
sta_read_sdc -mode run cuts.sdc
set text [coverage]
expect_match "a plain command" $text {\n *2 +false_path +set_false_path to out +cuts.sdc:5\n}
expect_match "in a proc" $text {\n *2 +false_path +set_false_path to u_core/r1/D +procs.sdc:2 \(from cuts.sdc:7\)\n}
expect_match "in a proc's proc" $text {\n *2 +false_path +set_false_path to r_out/D +procs.sdc:2 \(from cuts.sdc:9\)\n}
expect_match "the check" $text {\noutput_setup +set_false_path to out +- +out +cuts.sdc:5\n}
expect_match "in a script of the shell" [sta_sdc_eval -mode run { set_case_analysis 0 [get_ports clk] }; coverage] {\n *[0-9]+ +constant +set_case_analysis on clk +\S*coverage_test.tcl:[0-9]+\n}
undo

# --- Power intent: another mode, asleep. What the first times counts as timed.

read_upf $power
create_sta_mode -name sleep -power_state PD_CORE.SLEEP
sta_read_sdc -mode sleep clocks.sdc
create_sta_scenario -name sleep -mode sta_mode:sleep -corner sta_corner:typical
create_sta_supply_voltage -corner sta_corner:typical -name VDD_AON -voltage 0.9
create_sta_supply_voltage -corner sta_corner:typical -name VDD_SW -voltage 0.9
set asleep [coverage -scenarios sleep]
expect_match "off, and where it says so" $asleep {\n *[0-9]+ +off +VDD_SW in PD_CORE.SLEEP +mv.upf:4[0-9]+\n}
expect_match "a state that isn't used" $asleep {\nPD_CORE.RUN +mv.upf:4[0-9]+\n}
expect_match "the domain" $asleep {\n *[0-9]+ +0 +([0-9]+) +0.0 +\1 +PD_CORE\n}
expect_match "one scenario times it" [coverage -kinds output_setup] {\n *1 +1 +0 +100.0 +all\n}

# --- Options, files and errors.

expect_match "help" [sta_coverage -help] {which timing checks no scenario times}
expect "only the summary" [regexp {Causes} [coverage -count 0]] 0
expect "one reason's" [regexp {false_path: } [coverage -reasons off]] 0
sta_coverage -count 0 -file two.rpt
sta_coverage -count 0 -file two.rpt -append
set in [open two.rpt]
expect "both in the file" [regexp -all {Checks that some scenario times} [read $in]] 2
close $in
expect_error "kind" {*STA-RPT-001*} { sta_coverage -kinds slow }
expect_error "reason" {*STA-RPT-001*} { sta_coverage -reasons slow }
expect_error "count" {*STA-*} { sta_coverage -count -1 }
expect_error "unknown option" {*STA-*} { sta_coverage -worst }
expect_error "unknown scenario" {*STA-SCN-005*} { sta_coverage -scenarios nope }

# --- Saved and read again: the same report, with the same lines.

set before [coverage -count 100]
write_db saved.led
read_db saved.led
read_liberty $libraries
expect "after reading it again" [coverage -count 100] $before
expect_match "with its lines" $before {procs.sdc:2 \(from cuts.sdc:9\)}

cd /
file delete -force $work
