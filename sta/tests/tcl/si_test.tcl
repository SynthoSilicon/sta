# Crosstalk exclusions (STA-120) through the generated commands: made for a
# scenario, listed, updated, undone, checked and deleted with it. Any error fails it.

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
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog chain.v]
current_schematic [get_schematics -of design:chain]
sta_bind -top design:chain

create_sta_corner -name slow
sta_sdc_eval -mode func {}
create_sta_scenario -name s -mode sta_mode:func -corner sta_corner:slow

set made [create_sta_crosstalk_ignore -scenario sta_scenario:s -nets {net:n1} -neighbours {net:n2 net:n3}]
expect "listed" [get_sta_crosstalk_ignores -of sta_scenario:s] $made
expect "nets" [get_properties $made .nets] net:n1
expect "neighbours" [llength [get_properties $made .neighbours]] 2
update_sta_crosstalk_ignore $made -neighbours {net:out}
expect "updated" [get_properties $made .neighbours] net:out
undo
expect "undone" [llength [get_properties $made .neighbours]] 2

expect_error "no net" {*STA-SCN-012*} { create_sta_crosstalk_ignore -scenario sta_scenario:s -nets {} -neighbours {net:n2} }
expect_error "no neighbour" {*STA-SCN-012*} { update_sta_crosstalk_ignore $made -neighbours {} }
expect "one" [llength [get_sta_crosstalk_ignores -of sta_scenario:s]] 1

delete_sta_scenario sta_scenario:s
undo
expect "back with its scenario" [llength [get_sta_crosstalk_ignores -of sta_scenario:s]] 1
puts "sta crosstalk Tcl test passed"
