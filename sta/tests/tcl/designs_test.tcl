# STA-005: every test design reads with the synthetic library's cells.v (the
# liberty extension's test data) through read_verilog -netlist and links, with
# every instance resolved; with its SDC, sta_update_timing times it (STA-061)
# and reports its slack (STA-062).

proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: no error"
    }
    if {![string match $pattern $message]} {
        error "$what: expected an error matching \"$pattern\", got \"$message\""
    }
}

proc reported {id} {
    if {[regexp "$id\\s+\\S+\\s+(\\d+)" [sta_report_messages_cmd] -> n]} {
        return $n
    }
    return 0
}

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set cells_v [file join [liberty::test_data] cells.v]

# The cells cells.v defines.
set cells {}
set f [open $cells_v r]
foreach line [split [read $f] "\n"] {
    if {[regexp {^module (\S+) } $line -> name]} {
        lappend cells $name
    }
}
close $f
expect "cell count" [llength $cells] 20

# Leaf cell instances under a design, every occurrence counted (the walk
# follows each instance's design, so a module instantiated twice counts
# twice). Fails on an unresolved instance.
proc leaf_count {design} {
    global cells
    # Instance tokens resolve within the current schematic: read every
    # instance's design first, then recurse.
    set schematic [get_schematics -of $design]
    current_schematic $schematic
    set refs {}
    foreach inst [get_instances -of $schematic] {
        set ref [get_properties $inst .reference_design]
        if {$ref eq ""} {
            error "$design: instance $inst ([get_properties $inst .reference_name]) is unresolved"
        }
        lappend refs $ref
    }
    set count 0
    foreach ref $refs {
        if {[get_properties $ref .name] in $cells} {
            incr count
        } else {
            incr count [leaf_count $ref]
        }
    }
    return $count
}

# Design -> leaf cell instances, counted by hand from tests/data/verilog.
set designs {
    chain 4
    reg2reg 7
    multiclock 8
    latchy 8
    gated 6
    tristate 3
    hier 7
    mv 6
    loop 3
}
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
create_sta_corner -name typical
foreach {design leaves} $designs {
    set verilog [file join $data verilog $design.v]
    if {![file exists [file join $data sdc $design.sdc]]} {
        error "$design has no SDC"
    }
    expect "read_verilog $design" [read_verilog -netlist -library d_$design $cells_v $verilog] 0
    link
    expect "$design leaf instances" [leaf_count design:$design] $leaves
    # mv's supplies need UPF; its libraries are the multi-voltage ones.
    if {$design ne "mv"} {
        # Short names are the current schematic's; leaf_count moved it.
        current_schematic [get_schematics -of design:$design]
        sta_link -top design:$design
        sta_read_sdc -mode $design [file join $data sdc $design.sdc]
        create_sta_scenario -name $design -mode sta_mode:$design -corner sta_corner:typical
        sta_set_active_scenarios $design
        set before [reported STA-SRC-018]
        set slacks [reported STA-SRC-025]
        if {$design eq "hier"} {
            # Its set_false_path isn't applied yet (STA-063): no slack.
            expect_error "$design's exception" {*scenario hier*STA-SRC-019*set_false_path (1)*} { sta_update_timing }
            expect "$design has no slack" [reported STA-SRC-025] $slacks
            delete_sta_exception [get_sta_exceptions -of sta_mode:hier]
            set before [reported STA-SRC-018]
        }
        expect "$design times" [sta_update_timing] ""
        expect "$design has slack" [expr {[reported STA-SRC-025] - $slacks}] 1
        expect "$design is reported" [expr {[reported STA-SRC-018] - $before}] 1
        expect "$design has no input delay left out" [reported STA-SRC-014] 0
        # What it reports (STA-070), to a file.
        set rpt [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_report_[pid].rpt"]
        expect "$design reports" [sta_report_timing -path_type full_clock_expanded -delay_type min_max -file $rpt] ""
        set f [open $rpt]
        set text [read $f]
        close $f
        expect "$design is named" [regexp "Design   : $design\nScenario : $design\n" $text] 1
        expect "$design has paths" [expr {[regexp -all {slack \((?:MET|VIOLATED)\)} $text] > 0}] 1
        file delete $rpt
    }
    delete_library library:d_$design
}

# sta_update_timing's options and errors.
read_verilog -netlist -library d_chain $cells_v [file join $data verilog chain.v]
link
sta_link -top design:chain
expect "-full" [sta_update_timing -full] ""
expect_error "inactive" {*STA-SCN-009*chain*isn't active*} { sta_update_timing -scenarios chain }
sta_set_active_scenarios {chain reg2reg}
set before [reported STA-SRC-018]
sta_update_timing -scenarios {sta_scenario:chain chain}
expect "one scenario, once" [expr {[reported STA-SRC-018] - $before}] 1
expect_error "unknown scenario" {*STA-SCN-005*nope*} { sta_update_timing -scenarios nope }
expect_error "empty list" {*-scenarios is empty*} { sta_update_timing -scenarios {} }
expect_error "no list" {*-scenarios needs*} { sta_update_timing -scenarios }
expect_error "bad argument" {*unexpected argument -fast*} { sta_update_timing -fast }
expect "help" [string match "*-scenarios*" [man sta_update_timing]] 1

# sta_report_timing: objects from LE's own queries, files and errors.
current_schematic [get_schematics -of design:chain]
set rpt [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_report_[pid].rpt"]
proc contents {file} {
    set f [open $file]
    set text [read $f]
    close $f
    return $text
}
# (Deleting the design above took the ports the delays were on.)
sta_sdc_eval -mode chain {
    set_input_delay 0.1 -clock [all_clocks] [get_ports in]
    set_output_delay 0.1 -clock [all_clocks] [get_ports out]
}
sta_report_timing -scenarios chain -to [get_ports *] -path_type end -file $rpt
set once [contents $rpt]
expect "a report" [regexp {Endpoint .* Slack} $once] 1
sta_report_timing -scenarios chain -path_type end -file $rpt -append
expect "appended" [regexp -all {Report } [contents $rpt]] 2
expect_error "a failed report" {*STA-RPT-001*} { sta_report_timing -path_type nope -file $rpt }
expect "leaves the file" [regexp -all {Report } [contents $rpt]] 2
sta_report_timing -scenarios chain -file $rpt
expect "written over" [regexp -all {Report } [contents $rpt]] 1
file delete $rpt
expect_error "bad file" {*STA-RPT-005*} { sta_report_timing -scenarios chain -file /no/such/dir/x.rpt }
expect_error "no file" {*-file needs*} { sta_report_timing -file }
expect_error "append alone" {*-append needs -file*} { sta_report_timing -append }
expect_error "unknown object" {*STA-RPT-003*nope*} { sta_report_timing -scenarios chain -from nope }
expect "report help" [string match "*-unique_pins*" [man sta_report_timing]] 1
expect "printed" [sta_report_timing -scenarios chain] ""
sta_set_active_scenarios {}
expect_error "none to report" {*STA-SCN-009*} { sta_report_timing }
expect_error "none active" {*STA-SCN-009*} { sta_update_timing }

# With no scenario the default one is made, and one undo takes it away; not
# when the update fails.
foreach scenario [get_sta_scenarios] { delete_sta_scenario $scenario }
sta_update_timing
expect "default scenario" [get_sta_scenarios] sta_scenario:default
undo
expect "undone" [get_sta_scenarios] {}
sta_report_timing
expect "default scenario, to report" [get_sta_scenarios] sta_scenario:default
undo
expect "undone again" [get_sta_scenarios] {}
expect_error "refused" {*STA-RPT-001*} { sta_report_timing -max_paths 0 }
expect "none made" [get_sta_scenarios] {}
delete_library library:d_chain
expect_error "nothing to time" {*STA-LNK-001*} { sta_update_timing }
expect "rolled back" [get_sta_scenarios] {}

puts "sta designs Tcl test passed"
