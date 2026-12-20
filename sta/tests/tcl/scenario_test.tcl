# Corners, modes and scenarios (STA-040): the generated commands with STA's
# checks, sta_set_active_scenarios and undo,
# sta_read_liberty -corner, independent mode interpreters and
# sta_report_scenarios. Any error fails it.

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
set nldm [file join $data liberty sta_tt_0p9v_nldm.lib]
sta_read_liberty $nldm

expect "nothing yet" [string match "No scenarios*" [sta_report_scenarios_cmd; sta_last_result_cmd]] 1

create_sta_corner -name slow -library_names {sta_tt_0p9v} -temperature 125
create_sta_corner -name fast
create_sta_supply_voltage -corner sta_corner:slow -name VDDL -voltage 0.72
sta_sdc_eval -mode func {}
sta_sdc_eval -mode test {}
create_sta_scenario -name func_slow -mode sta_mode:func -corner sta_corner:slow
create_sta_scenario -name test_fast -mode sta_mode:test -corner sta_corner:fast -hold false
expect "on when left out" [active func_slow] 1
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
sta_set_active_scenarios {test_fast}
expect "func_slow off" [active func_slow] 0
expect "test_fast on" [active test_fast] 1
undo
expect "undone" [active func_slow] 1
expect_error "unknown" {*STA-SCN-005*} { sta_set_active_scenarios {nope} }
update_sta_scenario sta_scenario:func_slow -active false
expect "update" [active func_slow] 0
undo
expect "update undone" [active func_slow] 1

# -corner adds the libraries read, once each; -min/-max to the early/late lists.
sta_read_liberty -corner fast $nldm
sta_read_liberty -corner fast $nldm
expect "corner libraries" [get_properties sta_corner:fast .library_names] sta_tt_0p9v
sta_read_liberty -corner fast -max $nldm
expect "late libraries" [get_properties sta_corner:fast .late_library_names] sta_tt_0p9v
expect_error "no corner" {*STA-SCN-007*} { sta_read_liberty -corner nope $nldm }
expect_error "-min alone" {*need -corner*} { sta_read_liberty -min $nldm }

# Each mode has its own interpreter.
sta_sdc_eval -mode func {set period 5}
expect "independent" [sta_sdc_eval -mode test {info exists period}] 0
expect "kept" [sta_sdc_eval -mode func {set period}] 5

set report [sta_report_scenarios_cmd; sta_last_result_cmd]
expect "report scenario" [regexp {test_fast\s+test\s+fast\s+yes\s+setup drv} $report] 1
expect "report corner" [regexp {corner slow: libraries sta_tt_0p9v; process 1, voltage the libraries', temperature 125 C} $report] 1

delete_sta_scenario sta_scenario:func_slow
delete_sta_corner sta_corner:slow
expect "deleted" [llength [get_sta_corners]] 1
