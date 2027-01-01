# Corners, modes and scenarios (STA-040): the generated commands with STA's
# checks, sta_use_scenarios and undo,
# corners listing libraries, independent mode interpreters and
# sta_show_scenarios. Any error fails it.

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

proc active {scenario} {
    return [get_properties sta_scenario:$scenario .active]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set nldm [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
read_liberty $nldm

expect "nothing yet" [string match "No scenarios*" [sta_show_scenarios_cmd; sta_last_result_cmd]] 1

create_sta_corner -name slow -library_names {sta_tt_0p9v} -temperature 125
create_sta_corner -name fast
create_sta_supply_voltage -corner sta_corner:slow -name VDDL -voltage 0.72
sta_sdc_eval -mode func {}
sta_sdc_eval -mode test {}
create_sta_scenario -name func_slow -mode sta_mode:func -corner sta_corner:slow
create_sta_scenario -name test_fast -mode sta_mode:test -corner sta_corner:fast -hold false
expect "on when left out" [string is true -strict [active func_slow]] 1
expect "scenarios" [llength [get_sta_scenarios]] 2
expect "supply" [get_properties sta_supply_voltage:slow/VDDL .voltage] 0.72
expect "process default" [get_properties sta_corner:fast .process] 1
expect "temperature default" [get_properties sta_corner:fast .temperature] 25
expect "voltage unset" [get_properties sta_corner:fast .voltage] {}
update_sta_corner sta_corner:fast -voltage 0.8
expect "voltage set" [get_properties sta_corner:fast .voltage] 0.8
update_sta_corner sta_corner:fast -voltage {}
expect "voltage cleared" [get_properties sta_corner:fast .voltage] {}
expect "inactive filter" [get_sta_scenarios -filter {!.hold}] sta_scenario:test_fast

# current_sta_scenario: get_sta_scenarios still lists every one.
expect "no current scenario" [current_sta_scenario] ""
current_sta_scenario sta_scenario:test_fast
expect "current scenario" [current_sta_scenario] sta_scenario:test_fast
expect "all scenarios" [llength [get_sta_scenarios]] 2

expect_error "used corner" {*STA-SCN-003*} { delete_sta_corner sta_corner:slow }
expect_error "used mode" {*STA-SCN-003*} { delete_sta_mode sta_mode:func }
expect_error "negative supply" {*STA-SCN-002*} { create_sta_supply_voltage -corner sta_corner:fast -name VDD -voltage -1 }
expect "still there" [llength [get_sta_corners]] 2

# Activation is one undo step.
sta_use_scenarios {test_fast}
expect "func_slow off" [string is false -strict [active func_slow]] 1
expect "test_fast on" [string is true -strict [active test_fast]] 1
undo
expect "undone" [string is true -strict [active func_slow]] 1
expect_error "unknown" {*STA-SCN-005*} { sta_use_scenarios {nope} }
update_sta_scenario sta_scenario:func_slow -active false
expect "update" [string is false -strict [active func_slow]] 1
undo
expect "update undone" [string is true -strict [active func_slow]] 1

# A corner lists libraries by name: read_liberty returns the libraries read,
# and update_sta_corner lists them (early and late lists too).
set read [read_liberty $nldm]
update_sta_corner sta_corner:fast -library_names [get_properties $read .name]
expect "corner libraries" [get_properties sta_corner:fast .library_names] sta_tt_0p9v
update_sta_corner sta_corner:fast -late_library_names [get_properties $read .name]
expect "late libraries" [get_properties sta_corner:fast .late_library_names] sta_tt_0p9v

# Each mode has its own interpreter.
sta_sdc_eval -mode func {set period 5}
expect "independent" [sta_sdc_eval -mode test {info exists period}] 0
expect "kept" [sta_sdc_eval -mode func {set period}] 5

set report [sta_show_scenarios_cmd; sta_last_result_cmd]
expect "report scenario" [regexp {test_fast\s+test\s+fast\s+yes\s+setup drv} $report] 1
expect "report corner" [regexp {corner slow: libraries sta_tt_0p9v; process 1, voltage the libraries', temperature 125 C} $report] 1

# The RC corners each corner is timed with.
proc corner_line {name} {
    regexp -line "^corner $name: .*; (RC corners .*)$" [sta_show_scenarios_cmd; sta_last_result_cmd] -> line
    return $line
}
expect "no RC corners" [corner_line slow] {RC corners early none, late none}
create_rc_corner -name cbest
expect "the only RC corner" [corner_line slow] {RC corners early cbest (the only one), late cbest (the only one)}
create_rc_corner -name cworst
expect "several" [corner_line slow] {RC corners early ambiguous (cbest cworst), late ambiguous (cbest cworst)}
update_sta_corner sta_corner:slow -rc_corner_late cworst
expect "late only" [corner_line slow] {RC corners early ambiguous (cbest cworst), late cworst}
update_sta_corner sta_corner:slow -rc_corner_early cbest
expect "both" [corner_line slow] {RC corners early cbest, late cworst}
update_sta_corner sta_corner:slow -rc_corner_late {}
expect "early for late" [corner_line slow] {RC corners early cbest, late cbest}
update_sta_corner sta_corner:slow -rc_corner_late nope
expect "missing" [corner_line slow] {RC corners early cbest, late nope (doesn't exist)}

# -rc_corner: one for early and late, not with one for a side.
create_sta_corner -name both -rc_corner cworst
expect "one for both" [corner_line both] {RC corners early cworst, late cworst}
expect "its property" [get_properties sta_corner:both .rc_corner] cworst
expect_error "create with early" {*STA-SCN-011*} { create_sta_corner -name bad -rc_corner cworst -rc_corner_early cbest }
expect_error "create with late" {*STA-SCN-011*} { create_sta_corner -name bad -rc_corner cworst -rc_corner_late cbest }
expect_error "update with late" {*STA-SCN-011*} { update_sta_corner sta_corner:both -rc_corner_late cbest }
expect "unchanged" [corner_line both] {RC corners early cworst, late cworst}
update_sta_corner sta_corner:both -rc_corner {} -rc_corner_early cbest -rc_corner_late cworst
expect "split" [corner_line both] {RC corners early cbest, late cworst}
delete_sta_corner sta_corner:both

delete_sta_scenario sta_scenario:func_slow
delete_sta_corner sta_corner:slow
expect "deleted" [llength [get_sta_corners]] 1
