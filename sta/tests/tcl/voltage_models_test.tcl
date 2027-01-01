# Voltage models (STA-134) from the shell: measured by leaving a library out and with a
# pretend simulator, shown, written, read again, and their margins raised. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

proc expect_near {what actual expected {within 1e-4}} {
    if {abs($actual - $expected) > $within} {
        error "$what: expected $expected, got $actual"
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

# The test library of 0.9 V at another voltage, with every value of its tables times `factor`.
proc library_at {name volts factor} {
    set in [open [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]]
    set text [read $in]
    close $in
    set text [string map [list "library (sta_tt_0p9v)" "library ($name)" "voltage : 0.9;" "voltage : $volts;" "(VDD, 0.9)" "(VDD, $volts)"] $text]
    set out ""
    foreach line [split $text \n] {
        if {[regexp {^\s*"(.*)"( \\|, \\)$} $line -> values end]} {
            set scaled {}
            foreach value [split $values ,] { lappend scaled [expr {$value * $factor}] }
            set line "\"[join $scaled {, }]\"$end"
        }
        append out $line \n
    }
    set to [open $name.lib w]
    puts -nonewline $to $out
    close $to
    return $name.lib
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_voltage_models_[pid]"]
file delete -force $work
file mkdir $work
cd $work

# Delays halve from 0.8 to 1.0 V. In between they are 4 % less than their logarithm's.
set root2 [expr {sqrt(2)}]
read_liberty [library_at v08 0.8 2] [library_at v09 0.9 [expr {0.96 * $root2}]] [library_at v10 1.0 1]

# --- From the libraries alone.

expect "none yet" [sta_show_voltage_models] ""
expect "none yet" [string match "No voltage models*" [sta_last_result_cmd]] 1
expect_error "none to write" {*STA-UPF-026*} { sta_write_voltage_models none.tcl }
set model [sta_analyze_voltage_scaling -libraries {v10 v08 v09}]
expect "its token" [string match sta_voltage_model:* $model] 1
expect "its libraries" [get_properties $model .library_names] {v08 v09 v10}
expect "its supply" [get_properties $model .rails] VDD
expect "its method" [get_properties $model .method] LOG
expect "against" [get_properties $model .source] LEAVE_ONE_OUT
expect_near "the lowest" [get_properties $model .voltage_min] 0.8
expect_near "the highest" [get_properties $model .voltage_max] 1.0
expect_near "the gap" [get_properties $model .max_gap] 0.2
expect_near "early margin" [get_properties $model .early_margin] 0.04 0.001
expect "too high" [get_properties $model .delay_too_high] 1
sta_show_voltage_models
set shown [sta_last_result_cmd]
foreach part {v08 v09 v10 VDD {*0.8*1*}} {
    if {![string match "*$part*" $shown]} { error "sta_show_voltage_models doesn't have $part:\n$shown" }
}

expect_error "two libraries" {*STA-UPF-024*sta_run_spice_library_check*} { sta_analyze_voltage_scaling -libraries {v08 v10} }
expect_error "no such library" {*STA-UPF-024*} { sta_analyze_voltage_scaling -libraries {v08 v09 v11} }
expect_error "no libraries" {*-libraries*} { sta_analyze_voltage_scaling }

# --- Written, and read in place of itself.

set early [get_properties $model .early_margin]
set file [sta_write_voltage_models models.tcl]
expect "the file" $file models.tcl
sta_write_voltage_models same.tcl -libraries v09
expect_error "of another library" {*STA-UPF-026*} { sta_write_voltage_models other.tcl -libraries v11 }
source models.tcl
expect "one model" [llength [get_sta_voltage_models]] 1
set model [lindex [get_sta_voltage_models] 0]
expect "the same margin" [get_properties $model .early_margin] $early
expect "the same command" [get_properties $model .made_by] "sta_analyze_voltage_scaling -libraries {v08 v09 v10}"

# --- Margins: raised, not lowered; and nothing else.

update_sta_voltage_model $model -early_margin 0.1 -late_margin 0.05
expect "raised" [get_properties $model {.early_margin .late_margin}] {0.1 0.05}
expect_error "lowered" {*STA-UPF-023*} { update_sta_voltage_model $model -early_margin 0.02 }
expect_error "another range" {*} { update_sta_voltage_model $model -voltage_max 2 }
expect_error "not made by hand" {*} { create_sta_voltage_model -library_names {a b} }
undo
expect "undone" [get_properties $model .early_margin] $early
redo
expect "redone" [get_properties $model .early_margin] 0.1

# --- A library that isn't the one that was measured.

library_at v09 0.9 1.5
read_liberty v09.lib
sta_show_voltage_models
expect "says so" [string match {*STA-UPF-022*} [sta_last_result_cmd]] 1
expect_error "read again" {*STA-UPF-022*} { source models.tcl }
sta_analyze_voltage_scaling -libraries {v08 v09 v10}
sta_show_voltage_models
expect "measured again" [string match {*STA-UPF-022*} [sta_last_result_cmd]] 0

# --- Against simulations between two libraries. The simulator has 1.25 times what the
# logarithm gives, which is nearer a straight line's 1.5 than its 1.41.

create_sta_spice_setup -name ours -simulator NGSPICE -cell_netlists [list [file join $data spice cells.sp]] \
    -command [list [file join $data spice pretend_simulator.sh] %deck %log]
create_sta_spice_model -setup sta_spice_setup:ours -file [file join $data spice models.lib] -section tt
set run [sta_run_spice_library_check -setup ours -libraries {v08 v10} -voltages 0.9 -cells {INV_X1 DFF_X1} -dir decks -jobs 2]
expect "at the voltage" [lsort -unique [get_properties [get_sta_correlation_results] .voltage]] 0.9
expect "between" [lsort -unique [get_properties [get_sta_correlation_results] {.library_name .library_above}]] {{v08 v10}}
set model [get_sta_voltage_models -filter {.source == SPICE}]
expect "a second model" [llength $model] 1
expect "along a line" [get_properties $model .method] LINEAR
expect_near "late margin" [get_properties $model .late_margin] [expr {1.25 * $root2 / 1.5 - 1}] 1e-3
expect "its run" [get_properties $model .run_directory] [get_properties $run .directory]
sta_show_spice_correlation -dir decks -count 3
expect "the report" [string match "*at 0.9 V*" [sta_last_result_cmd]] 1
expect_error "a library's own" {*STA-UPF-024*} { sta_run_spice_library_check -setup ours -libraries {v08 v10} -voltages 0.8 -dir decks }
expect_error "outside" {*STA-UPF-024*} { sta_run_spice_library_check -setup ours -libraries {v08 v10} -voltages 1.1 -dir decks }

# Both go into a file, and back.
sta_write_voltage_models both.tcl
foreach one [get_sta_voltage_models] { delete_sta_voltage_model $one }
source both.tcl
expect "both" [lsort [get_properties [get_sta_voltage_models] .source]] {LEAVE_ONE_OUT SPICE}

foreach command {sta_analyze_voltage_scaling sta_show_voltage_models sta_write_voltage_models sta_set_voltage_model} {
    if {![string match "*$command*" [$command -help]]} { error "$command: no help" }
}
cd /
file delete -force $work
