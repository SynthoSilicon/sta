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
<<<<<<< HEAD
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
expect "read" [read_upf [file join [upf::test_data] upf mv.upf]] upf_power_intent:upf
=======
expect "read" [read_upf [file join [upf::test_data] upf mv.upf]] upf_power_intent:upf
>>>>>>> 68-upf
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
undo
expect "no supply without power intent" [of pin:r_out/Q sta_power_supply] ""
expect "one undo step" [llength [get_upf_power_intents]] 0
delete_library library:d_mv

# Timing with power intent beside it, before and after.
proc paths {} {
    global rpt
    sta_run
    sta_paths -check both -list -file $rpt
    set f [open $rpt]
    set text [read $f]
    close $f
    file delete $rpt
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
