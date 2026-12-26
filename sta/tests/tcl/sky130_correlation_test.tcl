# STA against ngspice on SKY130 (STA-085, plan §5.16.8): every path of a small design,
# from the commands a user runs. The errors have to stay within what was measured when
# this was written, with room for another version of ngspice. It takes minutes, so it runs
# only with STA_SPICE=1, and then needs ngspice, and what tools/fetch_pdk.sh sky130
# sky130-extracted puts into STA_PDK_DIR.

if {![info exists env(STA_SPICE)] || $env(STA_SPICE) ne "1"} {
    puts "skipped: STA_SPICE isn't 1"
    exit 0
}
if {![info exists env(STA_PDK_DIR)]} { error "STA_PDK_DIR isn't set" }
set liberty [file join $env(STA_PDK_DIR) sky130 sky130A libs.ref sky130_fd_sc_hd lib sky130_fd_sc_hd__tt_025C_1v80.lib]
set extracted [file join $env(STA_PDK_DIR) sky130-extracted]
foreach file [list $liberty [file join $extracted cells.spice] [file join $extracted models.spice]] {
    if {![file exists $file]} { error "there is no $file: run tools/fetch_pdk.sh sky130 sky130-extracted" }
}
if {[auto_execok ngspice] eq ""} { error "ngspice isn't on PATH" }

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data sky130]]
liberty_read $liberty
create_library -name work
read_verilog -netlist -library work [file join $data correlate.v]
current_schematic [get_schematics -of design:correlate]
create_rc_corner -name typ
read_spef -rc_corner rc_corner:typ [file join $data correlate.spef]
sta_bind -top design:correlate
sta_sdc_eval {
    create_clock -name clk -period 3 [get_ports clk]
    set_propagated_clock [all_clocks]
    set_input_transition 0.05 [all_inputs]
    set_input_delay 0.5 -clock clk [get_ports {d e rst_n}]
    set_output_delay 0.5 -clock clk [get_ports out]
    set_load 0.01 [get_ports out]
}
create_sta_spice_setup -name sky130 -simulator NGSPICE -cell_netlists [list [file join $extracted cells.spice]]
create_sta_spice_model -setup sta_spice_setup:sky130 -file [file join $extracted models.spice] -section tt

set decks [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_sky130_[pid]"]
file delete -force $decks
sta_run -count 100 -per_endpoint 4
sta_write_spice_decks -setup sky130 -paths [get_sta_paths] -dir $decks -type all
sta_run_spice_correlation -dir $decks
sta_show_spice_correlation -dir $decks -count 20 -csv [file join $decks results.csv]
# To keep them: the decks are deleted.
if {[info exists env(STA_CORRELATION_CSV)]} { file copy -force [file join $decks results.csv] $env(STA_CORRELATION_CSV) }

set wrong {}
# The mean of the results' errors, and the largest of those that are more than 5 ps.
proc check {what filter mean_limit limit} {
    global wrong
    set results [get_sta_correlation_results -filter $filter]
    set sum 0
    set most 0
    set count 0
    foreach error [get_properties $results .relative_error] time [get_properties $results .error] {
        # A delay of 0 has no error in percent, nor has a value that wasn't measured.
        if {$error eq ""} continue
        incr count
        set sum [expr {$sum + $error}]
        if {abs($time) > 0.005} { set most [expr {max($most, abs($error))}] }
    }
    if {$count < 20} {
        lappend wrong "$what: only $count values"
        return
    }
    set mean [expr {$sum / $count}]
    puts [format "%-20s %4d values, mean %5.1f %% (limit %.0f), largest %5.1f %% (limit %.0f)" $what $count [expr {100 * $mean}] $mean_limit [expr {100 * $most}] $limit]
    if {abs($mean) > $mean_limit / 100. || $most > $limit / 100.} { lappend wrong "$what: off by more than the limit" }
}
check "path arrivals" {.quantity == ARRIVAL} 5 15
check "delays" {.quantity == DELAY} 5 35
check "transition times" {.quantity == SLEW} 5 30
set margins [get_sta_correlation_results -filter {.quantity == MARGIN}]
set most 0
foreach error [get_properties $margins .error] {
    if {$error ne ""} { set most [expr {max($most, abs($error))}] }
}
puts [format "%-20s %4d values, largest %.0f ps (limit 75)" "constraint times" [llength $margins] [expr {1000 * $most}]]
if {[llength $margins] < 20 || $most > 0.075} { lappend wrong "constraint times: off by more than the limit" }
foreach result [get_sta_correlation_results -filter {.message != ""}] {
    lappend wrong "[get_properties $result .deck]: [get_properties $result .message]"
}
set missing [get_properties [get_sta_correlation_runs] .missing]
if {$missing} { lappend wrong "$missing deck(s) couldn't be made" }
if {[llength $wrong]} { error [join $wrong \n] }
file delete -force $decks
