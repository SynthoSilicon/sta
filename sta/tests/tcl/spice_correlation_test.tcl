# SPICE correlation (STA-084) from the shell: stored paths to decks, a pretend simulator,
# the results as objects and as a report, and reading them again. Any error fails it.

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
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg
sta_sdc_eval {
    create_clock -name clk -period 0.25 [get_ports clk]
    set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]
    set_output_delay 0.1 -clock clk [get_ports out]
}
create_sta_spice_setup -name ours -simulator NGSPICE -cell_netlists [list [file join $data spice cells.sp]] \
    -command [list [file join $data spice pretend_simulator.sh] %deck %log]
create_sta_spice_model -setup sta_spice_setup:ours -file [file join $data spice models.lib] -section tt

set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_correlation_[pid]"]
set decks [file join $work decks]
file delete -force $work
file mkdir $work

set snapshot [sta_run -count 3]
expect "writes" [sta_write_spice_decks -setup sta_spice_setup:ours -paths [get_sta_paths -filter {.slack < 0}] -dir $decks] {}
foreach file {manifest.tcl run_all.sh p1_path.sp p1_s1.sp} {
    if {![file exists [file join $decks $file]]} { error "no $file" }
}
expect "a script to run" [file executable [file join $decks run_all.sh]] 1

set run [sta_run_spice_correlation -dir $decks -jobs 2]
expect "its token" $run sta_correlation_run:decks_1
expect "its directory" [get_properties $run .directory] $decks
set results [get_sta_correlation_results -of $run]
expect "all of them" $results [get_sta_correlation_results]
if {[llength $results] < 10} { error "too few results: $results" }
expect "none failed" [lsort -unique [get_properties $results .message]] {{}}
# The simulator is 1.25 times STA, so STA is 20 % below it.
expect "all are off" [llength [get_sta_correlation_results -filter {.relative_error > -0.15}]] 0
set delays [get_sta_correlation_results -filter {.quantity == DELAY && .relative_error < -0.19}]
if {![llength $delays]} { error "no delays" }
foreach result [get_sta_correlation_results -filter {.quantity == MARGIN}] {
    lassign [get_properties $result {.sta_value .spice_value .slack .path.slack}] sta spice slack own
    if {abs(($own - $slack) - ($spice - $sta)) > 1e-4} { error "$result: slack $slack, not $own - ($spice - $sta)" }
}
set path [get_properties [lindex $delays 0] .path]
if {$path ni [get_sta_paths -of $snapshot]} { error "$path isn't one of the paths" }
if {![llength [get_properties [lindex $delays 0] .path.steps.name]]} { error "no way to the path's steps" }

sta_show_spice_correlation -dir $decks -count 3
set text [sta_last_result_cmd]
foreach pattern {{*-20.0*} {*Largest differences*} {*outside*}} {
    if {![string match $pattern $text]} { error "the report doesn't have $pattern:\n$text" }
}
sta_show_spice_correlation -dir $decks -csv [file join $work all.csv] -file [file join $work report.txt]
set in [open [file join $work all.csv]]
expect "a line for each" [llength [split [string trimright [read $in]] \n]] [expr {[llength $results] + 1}]
close $in
if {![file size [file join $work report.txt]]} { error "no report" }

# In place of the run of the same directory, with the same values.
set values [get_properties $run .results.spice_value]
set again [sta_read_spice_correlation -dir $decks]
expect "only one" [get_sta_correlation_runs] $again
expect "the same values" [get_properties $again .results.spice_value] $values

# Undo has nothing of them.
update_sta_spice_setup sta_spice_setup:ours -time_limit 50
set again [sta_read_spice_correlation -dir $decks]
undo
expect "the edit before" [get_properties sta_spice_setup:ours .time_limit] 600
expect "undo leaves them" [get_sta_correlation_runs] $again

# The next sta_run deletes the paths, and leaves the results.
sta_run -no_paths
expect "they stay" [llength [get_sta_correlation_results]] [llength $results]
expect "without paths" [lsort -unique [get_properties [get_sta_correlation_results] .path]] {{}}
expect_error "read only" {*} { update_sta_correlation_run $again -decks 3 }
expect_error "no decks" {*STA-SPC-017*} { sta_run_spice_correlation -dir $work }
expect_error "not a path" {*STA-SPC-018*} { sta_write_spice_decks -setup ours -paths r3/D -dir $decks }

# A directory's name relative to the shell's.
cd $work
set runs [sta_read_spice_correlation -dir decks]
expect "the same directory" [get_properties $runs .directory] $decks
expect "still one" [get_sta_correlation_runs] $runs

# Not saved.
set file [file join $work sta.led]
write_db $file
set info [db_info $file]
expect "the setup is saved" [regexp {StaSpiceSetup } $info] 1
expect "the results aren't" [regexp {StaCorrelation} $info] 0
delete_sta_correlation_run $runs
expect "deleted" [get_sta_correlation_results] {}

# Neighbours: what they add to a stage, and the glitches they make.
create_rc_corner -name typ
proc rc {net from to coupling other} {
    return [create_net_parasitics -rc_corner rc_corner:typ -net $net -source mock -node_count 2 \
        -node_pins [list $from $to] -node_pin_index {0 1} -res_a {0} -res_b {1} -res_ohms {0.4} \
        -cap_node {0 1} -cap_farads {0.003 0.003} -cc_node {1} -cc_other [list $other] -cc_other_node {0} -cc_farads [list $coupling]]
}
set n2 [rc net:n2 pin:g2/Z pin:r3/D 0.0001 {}]
rc net:n1 pin:g1/Z pin:g2/A1 0.006 $n2
expect_error "nothing given" {*STA-SPC-018*} { sta_write_spice_decks -setup ours -dir $decks }
sta_run -count 3
expect_error "no crosstalk" {*STA-SPC-018*sta_set_option crosstalk*} { sta_write_spice_decks -setup ours -paths [get_sta_paths] -type crosstalk -dir $decks }
sta_set_option crosstalk true
sta_set_option crosstalk_any_time true
sta_set_option glitches true
sta_set_option glitch_min_height 0.001
sta_run -count 3
sta_write_spice_decks -setup ours -paths [get_sta_paths] -type crosstalk -glitches [get_sta_glitches] -dir $decks
sta_run_spice_correlation -dir $decks
set heights [get_sta_correlation_results -filter {.quantity == GLITCH_HEIGHT}]
expect "a height for each glitch" [llength $heights] [llength [get_sta_glitches]]
lassign [get_properties [lindex $heights 0] {.sta_voltage .spice_voltage .voltage_error .sta_value .glitch.height}] sta spice error time own
if {$time ne "" || abs($spice - 1.25 * $sta) > 1e-3 || abs($sta - $spice - $error) > 1e-3 || abs($own - $sta) > 1e-3} { error "$sta $spice $error $time $own" }
expect "one width each" [llength [get_sta_correlation_results -filter {.quantity == GLITCH_WIDTH && .spice_value > 0}]] [llength $heights]
if {![llength [get_sta_correlation_results -filter {.quantity == CROSSTALK}]]} { error "no crosstalk decks" }
cd /
file delete -force $work
