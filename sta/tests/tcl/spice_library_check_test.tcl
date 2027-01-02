# Library cells against SPICE on their own (STA-086) from the shell, with a library and no
# design: a pretend simulator, the objects, the report and the directory's files. Any error
# fails it.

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

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
create_sta_spice_setup -name ours -simulator NGSPICE -cell_netlists [list [file join $data spice cells.sp]] \
    -command [list [file join $data spice pretend_simulator.sh] %deck %log]
create_sta_spice_model -setup sta_spice_setup:ours -file [file join $data spice models.lib] -section tt

set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_library_check_[pid]"]
file delete -force $work
file mkdir $work
cd $work

set run [sta_run_spice_library_check -setup ours -libraries sta_tt_0p9v -cells {INV_X* DFF_X1} -dir decks -jobs 2]
expect "its token" $run sta_correlation_run:decks_1
expect "its directory" [get_properties $run .directory] [file join $work decks]
expect "its decks" [get_properties $run {.decks .missing}] {40 0}
expect "none failed" [lsort -unique [get_properties [get_sta_correlation_results] .message]] {{}}
expect "the cells" [lsort -unique [get_properties [get_sta_correlation_results] .cell_name]] {DFF_X1 INV_X1 INV_X2}
expect "the library" [lsort -unique [get_properties [get_sta_correlation_results] .library_name]] sta_tt_0p9v

# 0.023 + 0.21 * slew + 2.1 * load ns, and the simulator is 1.25 times that.
set found [get_sta_correlation_results -filter {.cell_name == INV_X1 && .quantity == DELAY && .to_rf == RISE && .input_slew > 0.4 && .load < 0.01}]
expect "one value" [llength $found] 1
lassign [get_properties $found {.sta_value .spice_value .relative_error}] sta spice relative
if {abs($sta - 0.1301) > 1e-5 || abs($spice - 1.25 * $sta) > 1e-5 || abs($relative + 0.2) > 1e-5} { error "$sta $spice $relative" }
expect "checks have two transition times" [llength [get_sta_correlation_results -filter {.quantity == MARGIN && .related_slew > 0.4}]] 8

sta_show_spice_correlation -dir decks -count 3 -csv all.csv
set text [sta_last_result_cmd]
foreach pattern {{*library sta_tt_0p9v*} {*Cells: 3*} {*Where*}} {
    if {![string match $pattern $text]} { error "the report doesn't have $pattern:\n$text" }
}
set values [get_properties $run .results.spice_value]
expect "the same values from the files" [get_properties [sta_read_spice_correlation -dir decks] .results.spice_value] $values
expect "and simulated again" [get_properties [sta_run_spice_correlation -dir decks] .results.spice_value] $values

expect "only the checks" [get_properties [sta_run_spice_library_check -setup ours -libraries sta_tt_0p9v -cells DFF_X1 -type constraint -points all -dir decks] .decks] 36
expect "one run" [llength [get_sta_correlation_runs]] 1
expect_error "a cell that isn't there" {*STA-SPC-018*} { sta_run_spice_library_check -setup ours -libraries sta_tt_0p9v -cells x -dir decks }
expect_error "no -libraries" {*} { sta_run_spice_library_check -setup ours -dir decks }
if {![string match {*Simulates*} [sta_run_spice_library_check -help]]} { error "no help" }
cd /
file delete -force $work
