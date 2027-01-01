# SDC framework (STA-030): sta_read_sdc and sta_sdc_eval in a mode's own
# interpreter, one undo step, all or nothing, file:line errors,
# -continue_on_error, option prefixes, .gz files, and LE's own commands left
# alone. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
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

proc message_count {id} {
    if {[regexp "$id\\s+\\S+\\s+(\\d+)" [sta_message_counts_cmd] -> n]} {
        return $n
    }
    return 0
}

proc write_file {name text} {
    set path [file join [pwd] "sta_sdc_test_[pid]_$name"]
    set f [open $path w]
    puts -nonewline $f $text
    close $f
    return $path
}

set cleanup {}
set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
read_verilog -netlist -library d_hier [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog hier.v]
link
current_schematic [get_schematics -of design:hier]

# Variables, loops and procs.
set good [write_file good.sdc {set sdc_version 2.1
set unit ps
set_units -time $unit -cap fF
proc go_to {name} { current_instance $name }
foreach i {1 2} {
    go_to /u_mid$i
}
current_instance
current_design hier
}]
expect "no modes yet" [get_sta_modes] ""
sta_read_sdc $good
expect "default mode made" [get_sta_modes] "sta_mode:default"
expect "units" [get_properties sta_mode:default .time_unit] 1e-12
expect "capacitance prefix" [get_properties sta_mode:default .capacitance_unit] 1e-15
expect "version" [get_properties sta_mode:default .sdc_version] 2.1
expect "files" [get_properties sta_mode:default .sdc_files] [file normalize $good]
expect "design" [get_properties sta_mode:default .current_design] "design:hier"
expect "instance back to the top" [get_properties sta_mode:default .current_instance] ""

# One undo step removes everything it made.
undo
expect "undo removes the mode" [get_sta_modes] ""

# An error names file and line and keeps nothing.
set bad [write_file bad.sdc "set_units -time ps\n\nset_widget 3\n"]
expect_error "bad command" "*STA-SDC-016*sta_sdc_test_*bad.sdc:3:*STA-SDC-001*set_widget*" { sta_read_sdc $bad }
expect "nothing kept" [get_sta_modes] ""
set tclbad [write_file tclbad.sdc "set_units -time ps\nset x \[expr {1 +}\]\n"]
expect_error "Tcl error" "*STA-SDC-016*tclbad.sdc:2:*" { sta_read_sdc $tclbad }
expect "nothing kept after a Tcl error" [get_sta_modes] ""

# -continue_on_error skips an SDC command that fails and keeps the rest, but a
# command that isn't SDC's still stops the file, also inside another command.
expect_error "not SDC" "*STA-SDC-016*bad.sdc:3:*STA-SDC-001*set_widget*" { sta_read_sdc -continue_on_error $bad }
expect "nothing kept of it" [get_sta_modes] ""
set nested [write_file nested.sdc "set_units -time ps\nset_load 1 \[find_widgets q1\]\n"]
expect_error "not SDC, nested" "*STA-SDC-016*nested.sdc:2:*STA-SDC-001*find_widgets*" { sta_read_sdc -continue_on_error $nested }
expect "nothing kept of it either" [get_sta_modes] ""
expect "none skipped" [message_count STA-SDC-017] 0
set failing [write_file failing.sdc "set_units -time ps\nset_load 1 \[get_ports nope\] -speed 3\nset_units -cap fF\n"]
expect_error "stops without it" "*STA-SDC-016*failing.sdc:2:*STA-SDC-002*" { sta_read_sdc $failing }
sta_read_sdc -continue_on_error -mode func $failing
lappend cleanup $nested $failing
expect "func made" [get_sta_modes] "sta_mode:func"
expect "rest kept" [get_properties sta_mode:func .time_unit] 1e-12
expect "and what follows" [get_properties sta_mode:func .capacitance_unit] 1e-15
expect "skipped warned" [message_count STA-SDC-017] 1

# Option prefixes: unique ones are accepted, ambiguous ones refused.
sta_sdc_eval -mode func {set_units -res ohm}
expect "prefix" [get_properties sta_mode:func .resistance_unit] 1
expect_error "ambiguous" {*STA-SDC-003*-c is ambiguous*} { sta_sdc_eval -mode func {set_units -c pF} }
expect_error "unknown option" {*STA-SDC-002*} { sta_sdc_eval -mode func {set_units -speed 3} }

# sta_sdc_eval returns results, and the interpreter keeps its variables.
expect "result" [sta_sdc_eval -mode func {current_design}] "hier"
sta_sdc_eval -mode func {set period 5}
expect "variables persist" [sta_sdc_eval -mode func {set period}] 5
expect "modes are apart" [catch {sta_sdc_eval {set period}}] 1

# A .gz file.
set gz [file join [pwd] "sta_sdc_test_[pid]_z.sdc.gz"]
set f [open $gz wb]
zlib push gzip $f
puts $f "set_units -time ns -power mW"
close $f
sta_read_sdc -mode zipped $gz
expect "gz read" [get_properties sta_mode:zipped .power_unit] 0.001

# LE's own commands in this interpreter are untouched; SDC's aren't here.
expect "get_nets is LE's" [llength [get_nets -of [get_schematics -of design:hier]]] 5
expect "no set_units here" [info commands set_units] ""
expect_error "bad file" {*STA-SDC-019*} { sta_read_sdc nope.sdc }

# Objects (STA-031) in a mode's interpreter.
set ffs [sta_sdc_eval -mode func {get_cells -hierarchical u_ff}]
expect "two flops" [llength $ffs] 2
expect "tokens work with LE" [get_properties [lindex $ffs 0] .full_name] "u_mid1/u_leaf/u_ff"
expect "all_registers pins" [get_properties [sta_sdc_eval -mode func {all_registers -clock_pins}] .full_name] \
    "u_mid1/u_leaf/u_ff/CK u_mid2/u_leaf/u_ff/CK"

# A mode's interpreter has Tcl's commands and SDC's, and no others.
set plain [interp create]
set tcl_commands [interp eval $plain {info commands}]
set tcl_procs [interp eval $plain {info procs}]
interp delete $plain
set added {}
foreach name [interp eval sta_sdc_zipped {info commands}] {
    if {$name ni $tcl_commands} { lappend added $name }
}
expect "commands added" [lsort $added] [lsort [sta_sdc_command_names_cmd]]
foreach name [interp eval sta_sdc_zipped {info procs}] {
    if {$name ni $tcl_procs} { error "$name: a proc in the SDC interpreter" }
}

# Clocks (STA-032): the SDC commands make StaClock objects, which LE's
# generated commands query, update (with STA's checks) and delete, with undo.
set clocks [write_file clocks.sdc {create_clock -name core -period 2 -waveform {0 1} [get_ports clk]
create_generated_clock -name half -source [get_ports clk] -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]
set_clock_uncertainty -setup 0.05 [get_clocks core]
set_clock_groups -asynchronous -group core -group half
}]
sta_read_sdc -mode clk $clocks
set made [get_sta_clocks -of sta_mode:clk]
expect "two clocks" [llength $made] 2
expect "clock names" [lsort [get_properties $made .name]] "core half"
set half [lindex [get_sta_clocks -of sta_mode:clk -filter {.name == half}] 0]
expect "derived period" [get_properties $half .period] 4
expect "generated" [string is true -strict [get_properties $half .generated]] 1
expect "uncertainty" [llength [get_sta_clock_uncertainties -of sta_mode:clk]] 1
expect_error "update checks" {*STA-SDC-031*} { update_sta_clock $half -multiply_by 3 }
expect "unchanged" [get_properties $half .multiply_by] 0
delete_sta_clock $half
expect "deleted" [llength [get_sta_clocks -of sta_mode:clk]] 1
undo
expect "undo restores" [llength [get_sta_clocks -of sta_mode:clk]] 2

# A second master's clock on the same source is refused; the command the error
# suggests makes room for it.
sta_sdc_eval -mode masters {
    create_clock -name core -period 2 [get_ports clk]
    create_clock -name other -period 3 -add [get_ports clk]
    create_generated_clock -name half -source [get_ports clk] -master_clock core -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]
}
set second {create_generated_clock -name slow -source [get_ports clk] -master_clock other -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]}
if {![catch { sta_sdc_eval -mode masters $second } message] || ![regexp {STA-SDC-057.*to replace it, use (.+) first} $message -> hint]} {
    error "masters: expected STA-SDC-057 with a suggestion, got \"$message\""
}
expect "the suggestion" $hint "delete_sta_clock sta_clock:masters/half"
eval $hint
sta_sdc_eval -mode masters $second
expect "replaced" [lsort [get_properties [get_sta_clocks -of sta_mode:masters] .name]] "core other slow"
expect "get_clocks in SDC" [get_properties [sta_sdc_eval -mode clk {get_clocks}] .name] "core half"
expect "registers of a clock" [get_properties [sta_sdc_eval -mode clk {all_registers -rise_clock core -clock_pins}] .full_name] \
    "u_mid1/u_leaf/u_ff/CK u_mid2/u_leaf/u_ff/CK"
expect_error "bad clock" {*STA-SDC-016*clocks_bad.sdc:1:*STA-SDC-030*} {
    sta_read_sdc -mode clk [write_file clocks_bad.sdc "create_clock -name x -period 2 -waveform {1 0}\n"]
}
lappend cleanup $clocks [file join [pwd] "sta_sdc_test_[pid]_clocks_bad.sdc"]

# I/O and environment (STA-033): split min/max settings, generated queries
# in user units, and STA's update checks.
sta_sdc_eval -mode clk {
    set_input_delay 0.5 -clock core [get_ports d]
    set_input_delay -max 0.7 -clock core d
    set_load 0.01 [get_ports q1]
    set_case_analysis 1 [get_ports d]
    set_timing_derate -late 1.05
}
set delays [get_sta_io_delays -of sta_mode:clk]
expect "input delays split" [llength $delays] 2
expect "max delay" [get_properties [lindex $delays 1] .value] 0.7
expect "min kept" [get_properties [lindex $delays 0] .min_max] MIN
set load [lindex [get_sta_port_loads -of sta_mode:clk] 0]
expect "load in pF" [get_properties $load .value] 0.01
expect_error "load check" {*STA-SDC-038*} { update_sta_port_load $load -value -1 }
expect "case value" [get_properties [get_sta_case_analyses -of sta_mode:clk] .value] ONE
expect_error "derate check" {*STA-SDC-038*} { sta_sdc_eval -mode clk {set_timing_derate 0} }

# Exceptions (STA-034): point sets are children, reachable by property paths.
sta_sdc_eval -mode clk {
    set_false_path -from [get_ports d] -through [get_pins u_out/A] -to [get_ports q1]
    group_path -name ins -from [all_inputs]
}
set e [lindex [get_sta_exceptions -of sta_mode:clk] 0]
expect "kind" [get_properties $e .kind] FALSE_PATH
expect "points" [llength [get_properties $e .points]] 3
expect "points.pins" [get_properties $e .points.pins] {pin:u_out/A}
expect "group defaults" [get_properties [get_sta_path_groups -of sta_mode:clk] .weight] 1
delete_sta_exception $e
expect "the group stays" [llength [get_sta_exceptions -of sta_mode:clk]] 1

# Conditions (STA-035): recorded settings, queried with the generated commands.
sta_sdc_eval -mode clk {
    set_operating_conditions -analysis_type bc_wc typical
    set_voltage 0.9 -object_list VDD
    set_max_area 500
}
expect "analysis type recorded" [get_properties [get_sta_operating_conditions -of sta_mode:clk] .analysis_type] BC_WC
expect "voltage" [get_properties [get_sta_voltages -of sta_mode:clk] .value] 0.9
expect "area" [get_properties [get_sta_design_limits -of sta_mode:clk] .kind] MAX_AREA
expect_error "unknown condition" {*STA-SDC-052*} { sta_sdc_eval -mode clk {set_operating_conditions nope} }

# sta_write_sdc (STA-036): what it writes reads back to the same file.
set written [file join [pwd] "sta_sdc_test_[pid]_written.sdc"]
set again [file join [pwd] "sta_sdc_test_[pid]_again.sdc"]
lappend cleanup $written $again
expect "write returns the file" [sta_write_sdc -mode clk $written] $written
sta_read_sdc -mode clk_again $written
sta_write_sdc -mode clk_again $again
set f [open $written]; set first [read $f]; close $f
set f [open $again]; set second [read $f]; close $f
expect "round trip" $second $first
expect "starts with the version" [lindex [split $first \n] 0] "set sdc_version 2.2"
delete_sta_clock [get_sta_clocks -of sta_mode:clk_again -filter {.name == half}]
expect "deleted there" [llength [get_sta_clocks -of sta_mode:clk_again]] 1
expect_error "no mode" {*STA-SDC-018*} { sta_write_sdc -mode nope $written }

# current_sta_mode (plan §5.5): get_sta_modes lists every mode either way; the
# constraint gets without -of, and short tokens, are the current mode's.
expect "no current mode" [current_sta_mode] ""
expect "no mode, no clocks" [get_sta_clocks] ""
set modes [llength [get_sta_modes]]
current_sta_mode sta_mode:clk_again
expect "current" [current_sta_mode] sta_mode:clk_again
expect "every mode still" [llength [get_sta_modes]] $modes
expect "its clocks" [get_properties [get_sta_clocks] .name] core
current_sta_mode sta_mode:clk
expect "the other's" [lsort [get_properties [get_sta_clocks] .name]] "core half"
expect "short token" [get_properties sta_clock:half .period] 4
create_sta_mode -name made
expect "create_sta_mode defaults" [get_properties sta_mode:made .time_unit] 1e-09
expect "sdc_version default" [get_properties sta_mode:made .sdc_version] 2.2

foreach path [concat [list $good $bad $tclbad $gz] $cleanup] {
    file delete $path
}
