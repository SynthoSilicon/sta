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
expect "read" [upf_read [file join [upf::test_data] upf mv.upf]] upf_power_intent:upf
expect "domains" [lsort [get_properties [get_upf_power_domains] .name]] {PD_AON PD_CORE}
expect "the core's instance" [get_properties upf_power_domain:PD_CORE .cells] instance:u_core
undo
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
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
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
