# Stored timing results (STA-069) from the shell: reading them with Layout Engine's own
# commands, printing them, keeping and deleting them, undo and saving. Any error fails it.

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

# What a command that prints a report wrote, from its first path on.
proc report {args} {
    {*}$args
    set text [sta_last_result_cmd]
    return [string range $text [string first "\n\n" $text] end]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join [liberty::test_data] cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg
sta_sdc_eval {
    create_clock -name clk -period 0.25 [get_ports clk]
    set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]
    set_output_delay 0.1 -clock clk [get_ports out]
}

# Compute, then read: what the plan promises scripts.
set snapshot [sta_run -check setup -count 10]
expect "its token" $snapshot sta_snapshot:update_1
expect "the only one" [get_sta_snapshots] $snapshot
expect "its paths" [get_sta_paths -of $snapshot] [get_sta_paths]
set worst [lindex [get_sta_paths] 0]
set rows {}
foreach path [get_sta_paths] {
    if {[get_properties $path .slack] < [get_properties $worst .slack]} { set worst $path }
    set last {}
    foreach point [get_properties $path .steps] {
        lassign [get_properties $point {.name .rf .delay .arrival}] name rf incr arrival
        if {$last ne "" && abs($last + $incr - $arrival) > 1e-6} { error "$name: $last + $incr isn't $arrival" }
        set last $arrival
        lappend rows [format "  %-40s %s %8.3f %8.3f" $name $rf $incr $arrival]
    }
    expect "it ends there" $name [get_properties $path .end]
    expect "then" $last [get_properties $path .arrival]
}
if {[llength $rows] < 10} { error "too few points: $rows" }
expect "the same path" [report sta_paths -check setup -in_group clk -with_clocks] [report sta_paths -stored $worst -with_clocks]

set failing [get_sta_paths -filter {.slack < 0}]
set passing [get_sta_paths -filter {.slack >= 0}]
if {![llength $failing] || ![llength $passing]} { error "the filter doesn't tell paths apart: $failing and $passing" }
expect "all of them" [llength [get_sta_paths]] [expr {[llength $failing] + [llength $passing]}]
expect "by check" [get_sta_paths -filter {.check_kind == HOLD}] {}
if {![llength [get_sta_paths -filter {.check_kind == SETUP}]]} { error "no setup paths" }
foreach s [get_sta_summaries -filter {.worst_slack < 0}] {
    lassign [get_properties $s {.scenario .group .worst_slack .total_negative_slack}] scenario group wns tns
    expect "its scenario" $scenario sta_scenario:default
    if {$tns > $wns} { error "$group: $tns is above $wns" }
}
expect "a pin's paths" [lsort [get_properties [get_sta_paths -filter {.end == r3/D}] .end_pin]] pin:r3/D

# Edits, undo, and a report in between.
expect "fresh" [get_properties $snapshot .stale] 0
expect "a fresh path" [get_properties $worst .stale] 0
set slack [get_properties $worst .slack]
sta_sdc_eval { set_clock_uncertainty 0.05 [get_clocks clk] }
expect "stale" [get_properties $snapshot .stale] 1
expect "a stale path" [get_properties $worst .stale] 1
sta_paths
expect "a report stores nothing" [get_sta_snapshots] $snapshot
expect "still stale" [get_properties $snapshot .stale] 1
expect "and still reads" [get_properties $worst .slack] $slack
sta_paths -stored $worst
expect "says so" [regexp {Stored as update_1 by sta_run -check setup -count 10; the design or its constraints changed since} [sta_last_result_cmd]] 1
undo
expect "undo leaves it" [get_sta_snapshots] $snapshot
expect "undone" [get_sta_clock_uncertainties] {}

# Only the newest, but for those kept.
set second [sta_run]
expect "the newest" [get_sta_snapshots] $second
update_sta_snapshot $second -keep true
set third [sta_run -no_paths]
expect "and the one kept" [lsort [get_sta_snapshots]] [lsort [list $second $third]]
expect "no paths" [get_sta_paths -of $third] {}
expect_error "read only" {*} { update_sta_snapshot $second -count 3 }
expect_error "not made by hand" {*} { create_sta_snapshot -name x }
delete_sta_snapshot $second
expect "deleted" [get_sta_snapshots] $third
expect "with its paths" [get_sta_paths] {}
sta_set_option result_retention 0
expect "none kept" [sta_run] {}
expect "none" [get_sta_snapshots] {}
sta_set_option result_retention 1

# Stored paths need no scenario, and make none.
set path [lindex [get_sta_paths -of [sta_run]] 0]
delete_sta_scenario sta_scenario:default
sta_paths -stored $path
expect "none made" [get_sta_scenarios] {}
undo
expect "back" [get_sta_scenarios] sta_scenario:default
foreach check [get_sta_clock_checks -filter {.slack < 0}] {
    if {[get_properties $check .stale]} { error "$check is stale" }
}
expect_error "not a path" {*STA-RPT-003*} { sta_paths -stored r3/D }
expect_error "chosen already" {*STA-SDC-007*} { sta_paths -stored $path -count 2 }

# An edit, an update and another edit in one typed line.
proc typed {} {
    update_sta_clock [get_sta_clocks -of sta_mode:default] -comment one
    set s [sta_run -keep]
    set stale [get_properties $s .stale]
    update_sta_clock [get_sta_clocks -of sta_mode:default] -comment two
    lappend stale [get_properties $s .stale]
    delete_sta_snapshot $s
    return $stale
}
expect "in one line" [le_repl_eval typed] {0 1}

# Not saved.
set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_snapshots_[pid].led"]
write_db $file
set info [db_info $file]
file delete $file
expect "its inputs are saved" [regexp {StaClock } $info] 1
expect "its results aren't" [regexp {Sta(Snapshot|Summary|Path|ClockCheck|PathStep|Glitch|Neighbour) } $info] 0
