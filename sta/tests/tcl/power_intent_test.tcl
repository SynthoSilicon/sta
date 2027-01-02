# Power intent from the upf extension beside STA (STA-130): the two-voltage design's
# UPF reads, and doesn't disturb its timing. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set cells_v [file join [liberty::test_data] cells.v]

read_verilog -netlist -library d_mv $cells_v [file join $data verilog mv.v]
link
current_schematic [get_schematics -of design:d_mv/mv]
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
expect "read" [read_upf [file join [upf::test_data] upf mv.upf]] upf_power_intent:upf
expect "domains" [lsort [get_properties [get_upf_power_domains] .name]] {PD_AON PD_CORE}
expect "the core's instance" [get_properties upf_power_domain:PD_CORE .cells] instance:u_core

# Which supply each pin has. The library's level shifter has one power pin, not the one the UPF names.
proc of {object property} { return [get_properties $object .$property] }
expect "a cell's domain" [of instance:u_core/r1 sta_power_domain] upf_power_domain:PD_CORE
expect "a block's domain" [of instance:u_aon sta_power_domain] upf_power_domain:PD_AON
expect "a cell's supplies" [of instance:u_core/r1 sta_supplies] {VDD VDD_SW VSS VSS}
expect "a block has none itself" [of instance:u_core sta_supplies] ""
foreach {pin supply} {u_core/r1/D VDD_SW u_core/b1/Z VDD_SW u_aon/u_ls/A VDD_AON u_aon/u_iso/ISO VDD_AON u_aon/u_aob/Z VDD_AON r_out/Q VDD_AON} {
    expect "$pin's supplies" [list [of pin:$pin sta_power_supply] [of pin:$pin sta_ground_supply]] [list $supply VSS]
}
expect "a port's supply" [of port:d sta_power_supply] VDD_AON
expect "nothing to print" [sta_supplies] ""
expect "nor for cells" [sta_supplies -cells u_core/*] ""
if {![catch {sta_supplies -cells nope} message]} { error "there is a cell nope" }
expect "no such cell" [string match "*STA-RPT-001*" $message] 1
sta_message_counts
expect "said of u_ls/VDDL" [string match "*STA-UPF-004*" [sta_message_counts_cmd]] 1
# A mode in a power state: what is on, and what isn't timed.
proc report {args} {
    global rpt
    {*}$args -file $rpt
    set f [open $rpt]
    set text [read $f]
    close $f
    file delete $rpt
    return $text
}
proc expect_match {what actual pattern} {
    if {![regexp $pattern $actual]} { error "$what: no $pattern in:\n$actual" }
}
set rpt [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_power_intent_[pid].rpt"]
sta_bind -top design:d_mv/mv
create_sta_corner -name typical
create_sta_mode -name sleep -power_state PD_CORE.SLEEP
create_sta_scenario -name sleep -mode sta_mode:sleep -corner sta_corner:typical
create_sta_supply_voltage -corner sta_corner:typical -name VDD_AON -voltage 0.88
expect_match "off" [report sta_voltages] {VDD_SW +off +- +- +-\n}
expect_match "the corner's voltage" [report sta_voltages -digits 2] {VDD_AON +on +0.88 +0.88 +corner typical}
expect_match "what is off" [report sta_cut_arcs -reasons off] {u_core/b1/A -> Z}
expect_match "isolation" [report sta_constants] {isolation in the power state}
update_sta_mode sta_mode:sleep -power_state PD_CORE.RUN
expect_match "nothing is off" [report sta_cut_arcs -reasons off] {\n *0 +off}
update_sta_mode sta_mode:sleep -power_state NOPE
if {![catch {sta_run} message]} { error "timed in a power state that isn't there" }
expect "no such state" [string match "*STA-UPF-010*" $message] 1
for {set i 0} {$i < 7} {incr i} { undo }
undo
expect "no supply without power intent" [of pin:r_out/Q sta_power_supply] ""
expect "one undo step" [llength [get_upf_power_intents]] 0
delete_library library:d_mv

# Timing with power intent beside it, before and after: the paths without the report's date.
proc paths {} {
    sta_run
    set text [report sta_paths -check both -list]
    expect "a date to leave out" [regsub {\nsta [0-9.]+, \d{4}-\d\d-\d\d \d\d:\d\d:\d\d\n} $text "\n" text] 1
    return $text
}
set rpt [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_power_intent_[pid].rpt"]
create_sta_corner -name typical
read_verilog -netlist -library d_reg2reg $cells_v [file join $data verilog reg2reg.v]
link
current_schematic [get_schematics -of design:d_reg2reg/reg2reg]
sta_bind -top design:d_reg2reg/reg2reg
sta_read_sdc -mode func [file join $data sdc reg2reg.sdc]
create_sta_scenario -name func -mode sta_mode:func -corner sta_corner:typical
set before [paths]
expect "there are paths" [expr {[string length $before] > 100}] 1
upf_eval {
    create_supply_net VDD
    create_power_domain PD
    create_supply_set PD.primary -update -function {power VDD}
}
expect "timing is as before" [paths] $before
delete_upf_power_intent upf_power_intent:upf
expect "and without it" [paths] $before
