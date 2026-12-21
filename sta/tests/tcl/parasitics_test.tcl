# sta_read_spef and sta_write_spef (STA-042): reading into an RC corner,
# the generated get_net_parasitics on the result, replacing, undo, writing
# and reading back, and the errors. Any error fails it.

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

proc message_count {id} {
    if {[regexp "$id\\s+\\S+\\s+(\\d+)" [sta_report_messages_cmd] -> n]} {
        return $n
    }
    return 0
}

proc scratch {name} {
    set dir [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}]
    return [file join $dir "sta_[pid]_$name"]
}

proc write_text {path text} {
    set f [open $path w]
    puts -nonewline $f $text
    close $f
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
read_verilog -netlist -library d_chain [file join [liberty::test_data] cells.v] [file join $data verilog chain.v]
link
current_schematic [get_schematics -of design:chain]
sta_link

set spef [scratch chain.spef]
write_text $spef {*SPEF "IEEE 1481-1998"
*DESIGN "chain"
*DIVIDER /
*DELIMITER :
*BUS_DELIMITER [ ]
*T_UNIT 1 NS
*C_UNIT 1 FF
*R_UNIT 1 OHM
*L_UNIT 1 HENRY

*D_NET n1 3
*CONN
*I u1:Z O
*I u2:A I
*CAP
1 n1:1 1
2 u2:A 2
*RES
1 u1:Z n1:1 10
2 n1:1 u2:A 20
*END

*D_NET n2 1
*CONN
*I u2:Z O
*I u3:A I
*CAP
1 u3:A 1
*RES
1 u2:Z u3:A 5
*END
}

# Read into a new corner, which is returned.
expect "corner" [sta_read_spef -rc_corner cworst $spef] "rc_corner:cworst"
expect "summary" [message_count STA-PAR-011] 1
expect "objects" [llength [get_net_parasitics -of rc_corner:cworst]] 2
set n1 [get_net_parasitics -of rc_corner:cworst -filter {.node_count == 3}]
expect "n1's source" [get_properties $n1 .source] "spef:$spef"
expect "n1's net" [get_properties $n1 .net] "net:n1"
# Default units: kohm and pF.
expect "n1's resistances" [get_properties $n1 .res_ohms] {0.01 0.02}

# Reading again replaces each net's object (same token), scaled.
sta_read_spef -rc_corner rc_corner:cworst -scale_res 2 $spef
expect "replaced in place" [get_net_parasitics -of rc_corner:cworst -filter {.node_count == 3}] $n1
expect "scaled" [get_properties $n1 .res_ohms] {0.02 0.04}
# One undo step.
undo
expect "undone" [get_properties $n1 .res_ohms] {0.01 0.02}

# Write and read back into another corner.
set written [scratch written.spef]
sta_write_spef -rc_corner cworst $written
sta_read_spef -rc_corner again $written
set again [get_net_parasitics -of rc_corner:again -filter {.node_count == 3}]
expect "same resistances" [get_properties $again .res_ohms] {0.01 0.02}
expect "same node names" [get_properties $again .node_names] [get_properties $n1 .node_names]

# Errors.
expect_error "two corners, none given" {*STA-PAR-012*several*} { sta_write_spef $written }
expect_error "no such corner" {*STA-PAR-012*} { sta_write_spef -rc_corner nope $written }
expect_error "missing file" {*STA-PAR-009*} { sta_read_spef [scratch missing.spef] }
write_text [scratch bad.spef] "*SPEF \"x\"\n*D_NET n1 1\n*CAP\n1 n1:1 n2:1 oops\n*END\n"
expect_error "syntax" {*STA-PAR-004*bad.spef:4:*} { sta_read_spef -rc_corner bad [scratch bad.spef] }
expect "nothing made on error" [get_rc_corners -filter {.name == bad}] ""
expect_error "scale" {*needs a number*} { sta_read_spef -scale_cap x $spef }
expect_error "two files" {*expected one file*} { sta_read_spef $spef $spef }

foreach f [list $spef $written [scratch bad.spef]] {
    file delete $f
}
puts "sta parasitics Tcl test passed"
