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
expect "fresh" [string is false -strict [get_properties $snapshot .stale]] 1
expect "a fresh path" [string is false -strict [get_properties $worst .stale]] 1
set slack [get_properties $worst .slack]
sta_sdc_eval { set_clock_uncertainty 0.05 [get_clocks clk] }
expect "stale" [string is true -strict [get_properties $snapshot .stale]] 1
expect "a stale path" [string is true -strict [get_properties $worst .stale]] 1
sta_paths
expect "a report stores nothing" [get_sta_snapshots] $snapshot
expect "still stale" [string is true -strict [get_properties $snapshot .stale]] 1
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

# How delays were worked out: as sta_explain_delay says, only when asked for.
sta_run -check setup
expect "not asked for" [concat {*}[get_properties [lindex [get_sta_paths] 0] .steps.delay_calculation]] {}
sta_run -check setup -delay_calculation
expect_error "no paths to explain" {*} { sta_run -no_paths -delay_calculation }
set explained 0
set before {}
set longest {}
foreach path [get_sta_paths] {
    set steps [get_properties $path .steps]
    if {[llength $steps] > [llength $longest]} { set longest $steps }
}
foreach step $longest {
    set how [get_properties $step .delay_calculation]
    if {$how ne ""} {
        lassign [get_properties $how {.delay .slew .input_slew .arc}] delay slew input arc
        sta_explain_delay -from [get_properties $before .name] -to [get_properties $step .name]
        set text [sta_last_result_cmd]
        foreach {what value} [list "    Delay" $delay "(Output|Load) transition" $slew "(Input|Driver) transition" $input] {
            set same 0
            foreach line [split $text "\n"] {
                if {[regexp "$what: (\[0-9.\]+) ns" $line] && [regexp {: ([0-9.]+) ns} $line -> number] && abs($number - $value) < 1e-6} { set same 1 }
            }
            if {!$same} { error "$what $value of [get_properties $step .name] isn't in\n$text" }
        }
        expect "an arc for a cell" [expr {$arc ne ""}] [expr {[get_properties $step .through_cell] ? 1 : 0}]
        incr explained
    }
    set before $step
}
if {$explained < 3} { error "only $explained delays explained" }

# Everything that fails, as sta_failures counts it, and as Layout Engine's report tables.
sta_sdc_eval { set_max_fanout 1 [current_design] }
set snapshot [sta_run]
sta_failures -count 0
set text [sta_last_result_cmd]
set total 0
foreach line [split $text "\n"] {
    if {[regexp {^([1-9][0-9]*) +[0-9]+ .*[ _](setup|recovery|hold|removal|width|period|skew|transition|capacitance|fanout)$} $line -> n kind]} { incr total $n }
}
if {$total < 2} { error "too little fails:\n$text" }
expect "all that fails" [llength [get_sta_violations]] $total
expect "of the snapshot" [get_sta_violations -of $snapshot] [get_sta_violations]
set fanout [lindex [get_sta_violations -filter {.kind == MAX_FANOUT}] 0]
expect "a limit" [get_properties $fanout {.limit .unit}] {1 {}}
expect "fresh" [string is false -strict [get_properties $fanout .stale]] 1
set setup [lindex [get_sta_violations -filter {.kind == SETUP}] 0]
expect "its path" [get_properties [get_properties $setup .path] .end] [get_properties $setup .name]
expect "tables" [sta_write_report_tables] {report_table:sta_summary report_table:sta_failures report_table:sta_paths}
expect "in Layout Engine" [lsort [get_report_tables -filter {.source == sta}]] [lsort {report_table:sta_summary report_table:sta_failures report_table:sta_paths}]
expect "says how many" [string match "What fails, at most 10000 of each*" [get_properties report_table:sta_failures .description]] 1
sta_write_report_tables $snapshot
undo
expect "one step" [llength [get_report_tables]] 3
undo
expect "none before" [get_report_tables] {}
redo
expect_error "no snapshot" {*STA-RPT-003*} { sta_write_report_tables sta_scenario:default }
expect_error "one at most" {*} { sta_write_report_tables $snapshot $snapshot }
undo
undo

# A violation outlives its path.
delete_sta_path [get_properties $setup .path]
expect "no path" [get_properties $setup .path] {}
expect "but its name" [expr {[get_properties $setup .name] ne ""}] 1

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
expect "in one line" [lmap stale [le_repl_eval typed] {string is true -strict $stale}] {0 1}

# Not saved.
set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_snapshots_[pid].led"]
sta_run -delay_calculation
sta_write_report_tables
write_db $file
set info [db_info $file]
file delete $file
expect "its inputs are saved" [regexp {StaClock } $info] 1
expect "nor report tables" [regexp {ReportTable } $info] 0
expect "its results aren't" [regexp {Sta(Snapshot|Summary|Path|ClockCheck|PathStep|DelayCalculation|DelayNeighbour|Glitch|Neighbour|Violation|Message) } $info] 0
