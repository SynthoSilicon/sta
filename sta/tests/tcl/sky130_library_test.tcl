# SKY130's typical library against ngspice, three cells on their own (STA-086, plan
# §5.16.9). The errors have to stay within the limits below, which have room for another
# version of ngspice. It runs only with STA_SPICE=1, and then needs ngspice, and what
# tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR.

if {![info exists env(STA_SPICE)] || $env(STA_SPICE) ne "1"} {
    puts "skipped: STA_SPICE isn't 1"
    exit 0
}
if {![info exists env(STA_PDK_DIR)]} { error "STA_PDK_DIR isn't set" }
set library sky130_fd_sc_hd__tt_025C_1v80
set file [file join $env(STA_PDK_DIR) sky130 sky130A libs.ref sky130_fd_sc_hd lib $library.lib]
set extracted [file join $env(STA_PDK_DIR) sky130-extracted]
foreach needed [list $file [file join $extracted cells.spice] [file join $extracted models.spice]] {
    if {![file exists $needed]} { error "there is no $needed: run tools/fetch_pdk.sh sky130 sky130-extracted" }
}
if {[auto_execok ngspice] eq ""} { error "ngspice isn't on PATH" }

read_liberty $file
create_sta_spice_setup -name sky130 -simulator NGSPICE -cell_netlists [list [file join $extracted cells.spice]]
create_sta_spice_model -setup sta_spice_setup:sky130 -file [file join $extracted models.spice] -section tt
set decks [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_sky130_library_[pid]"]
file delete -force $decks
sta_run_spice_library_check -setup sky130 -libraries $library -cells {*__inv_1 *__nand2_1 *__dfxtp_1} -points diagonal -dir $decks
sta_show_spice_correlation -dir $decks -count 30

# An error in a delay is taken as a part of at least a fifth of the input's transition time:
# with a slow input the delay itself may be near 0.
set wrong {}
foreach {what quantity mean_limit limit} {delays DELAY 5 40 {transition times} SLEW 5 30} {
    set sum 0
    set most 0
    set results [get_sta_correlation_results -filter ".quantity == $quantity"]
    foreach error [get_properties $results .error] spice [get_properties $results .spice_value] slew [get_properties $results .input_slew] {
        if {$error eq ""} continue
        set part [expr {$error / max(abs($spice), 0.04, $slew / 5)}]
        set sum [expr {$sum + $part}]
        set most [expr {max($most, abs($part))}]
    }
    set mean [expr {$sum / [llength $results]}]
    puts [format "%-24s %4d values, mean %5.1f %% (limit %.0f), largest %5.1f %% (limit %.0f)" "library $what" [llength $results] [expr {100 * $mean}] $mean_limit [expr {100 * $most}] $limit]
    if {[llength $results] < 70 || abs($mean) > $mean_limit / 100. || $most > $limit / 100.} { lappend wrong "$what: off by more than the limit" }
}
set most 0
set margins [get_sta_correlation_results -filter {.quantity == MARGIN}]
foreach error [get_properties $margins .error] {
    if {$error ne ""} { set most [expr {max($most, abs($error))}] }
}
puts [format "%-24s %4d values, largest %.0f ps (limit 150)" "library constraint times" [llength $margins] [expr {1000 * $most}]]
if {[llength $margins] < 20 || $most > 0.15} { lappend wrong "constraint times: off by more than the limit" }
foreach result [get_sta_correlation_results -filter {.message != ""}] {
    lappend wrong "[get_properties $result .deck]: [get_properties $result .message]"
}
set missing [get_properties [get_sta_correlation_runs] .missing]
if {$missing} { lappend wrong "$missing deck(s) couldn't be made" }
if {[llength $wrong]} { error [join $wrong \n] }
file delete -force $decks
