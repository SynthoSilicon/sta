# SPICE setups (STA-080): the generated commands with STA's checks, units, undo
# and what a setup keeps from being deleted. Any error fails it.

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

create_sta_corner -name slow -temperature 125
create_sta_spice_setup -name nominal -simulator NGSPICE -cell_netlists {a.spice b.spice}
set setup sta_spice_setup:nominal
expect "setups" [get_sta_spice_setups] $setup
expect "netlists" [get_properties $setup .cell_netlists] {a.spice b.spice}
expect "command unset" [get_properties $setup .command] {}
# Times are in user units (ns), the time limit in seconds.
expect "step" [get_properties $setup .step] 0.001
expect "resolution" [expr {[get_properties $setup .resolution] == 0.0005}] 1
expect "time limit" [get_properties $setup .time_limit] 600
update_sta_spice_setup $setup -step 0.002 -options {{.option reltol=1e-4} {.option method=gear}}
expect "step changed" [get_properties $setup .step] 0.002
expect "options" [get_properties $setup .options] {{.option reltol=1e-4} {.option method=gear}}

create_sta_spice_model -setup $setup -file models.lib -section tt
create_sta_spice_corner -setup $setup -corner sta_corner:slow -section ss
create_sta_spice_supply -setup $setup -supply VDD -node vdd
create_sta_spice_pin_map -setup $setup -cell INV_X1 -pin A -spice_pin in
expect "models" [get_properties $setup .models.file] models.lib
expect "corner" [get_properties $setup .corners.corner.name] slow
expect "corner's temperature unset" [get_properties $setup .corners.temperature] {}
expect "supply" [get_properties $setup .supplies.node] vdd
expect "pin map" [get_properties $setup .pin_maps.spice_pin] in

update_sta_spice_setup $setup -command {/tools/run -in %deck -log %log}
expect "command" [get_properties $setup .command] {/tools/run -in %deck -log %log}
expect_error "no deck" {*STA-SPC-001*%deck*} { update_sta_spice_setup $setup -command {run it} }
expect_error "bad step" {*STA-SPC-001*step*} { update_sta_spice_setup $setup -step 0 }
expect_error "bad glitch" {*STA-SPC-001*glitch*} { create_sta_spice_setup -name bad -simulator XYCE -glitch_threshold 2 }
expect_error "supply twice" {*STA-SPC-001*VDD*} { create_sta_spice_supply -setup $setup -supply VDD -node vpwr }
expect_error "used corner" {*STA-SPC-002*nominal*} { delete_sta_corner sta_corner:slow }
expect "nothing made" [llength [get_sta_spice_setups]] 1

undo
expect "command undone" [get_properties $setup .command] {}
delete_sta_spice_setup $setup
expect "deleted" [get_sta_spice_setups] {}
undo
expect "back" [get_properties $setup .pin_maps.spice_pin] in
delete_sta_spice_setup $setup
delete_sta_corner sta_corner:slow
expect "no corner" [get_sta_corners] {}
