# The examples of docs/USER_GUIDE.md run as they are written, one after the other in one
# session, on files of the names it gives. The one that opens the saved file has another session, and so
# have those of the section on power intent.
# Any error fails it. Other blocks not marked as Tcl aren't run.

proc read_file {path} {
    set in [open $path]
    set text [read $in]
    close $in
    return $text
}
proc write_file {path text} {
    set out [open $path w]
    puts -nonewline $out $text
    close $out
}
proc expect {what condition} {
    if {![uplevel 1 [list expr $condition]]} { error "$what: not $condition" }
}

set tests [file dirname [file dirname [file normalize [info script]]]]
set work [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_user_guide_[pid]"]
file delete -force $work
file mkdir $work
cd $work

# --- Its files.

set library [read_file [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]]
foreach name {slow fast} {
    write_file $name.lib [string map [list "library (sta_tt_0p9v)" "library ($name)"] $library]
}
file copy [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] .
write_file top.v [string map {"module reg2reg" "module top"} [read_file [file join $tests data verilog reg2reg.v]]]
write_file top.sdc {
create_clock -name clk -period 0.25 [get_ports clk]
set_propagated_clock [get_clocks clk]
set_input_transition 0.02 [all_inputs]
set_input_delay 0.1 -clock clk [get_ports {a b rst_n}]
set_output_delay 0.1 -clock clk [get_ports out]
}
write_file top.spef {*SPEF "IEEE 1481-1998"
*DESIGN "top"
*DATE "today"
*VENDOR "written by hand"
*PROGRAM "none"
*VERSION "1"
*DESIGN_FLOW "PIN_CAP NONE"
*DIVIDER /
*DELIMITER :
*BUS_DELIMITER [ ]
*T_UNIT 1 NS
*C_UNIT 1 FF
*R_UNIT 1 OHM
*L_UNIT 1 HENRY

*D_NET n1 7
*CONN
*I g1:Z O
*I g2:A1 I
*CAP
1 g1:Z 1
2 g2:A1 2
3 g2:A1 g2:B 4
*RES
1 g1:Z g2:A1 200
*END

*D_NET q1 8
*CONN
*I r1:Q O
*I g1:A I
*I g2:B I
*CAP
1 r1:Q 2
2 g2:B 2
3 g2:B g2:A1 4
*RES
1 r1:Q g1:A 150
2 g1:A g2:B 100
*END
}
foreach file {cells.sp models.lib} { file copy [file join $tests data spice $file] . }
foreach {name volts} {v90 0.9 v72 0.72} {
    write_file $name.lib [string map [list "library (sta_tt_0p9v)" "library ($name)" "voltage_map (VDD, 0.9)" "voltage_map (VDD, $volts)" \
        "nom_voltage : 0.9" "nom_voltage : $volts" "voltage : 0.9;" "voltage : $volts;"] $library]
}
write_file chip.v [string map {"module mv" "module chip"} [read_file [file join $tests data verilog mv.v]]]
write_file chip.upf [string map {"set_design_top mv" "set_design_top chip"} [read_file [file join [upf::test_data] upf mv.upf]]]
write_file chip.sdc {
create_clock -name clk -period 1 [get_ports clk]
set_input_transition 0.02 [all_inputs]
set_input_delay 0.1 -clock clk [get_ports {d iso_en}]
set_output_delay 0.1 -clock clk [get_ports out]
}
# A simulator of the name that the setup starts.
file mkdir bin
file copy [file join $tests data spice pretend_simulator.sh] pretend_simulator.sh
write_file bin/ngspice "#!/bin/sh\n\[ \"\$1\" = -b \] && shift\nlog=\nwhile \[ \$# -gt 0 \]; do case \"\$1\" in -o) log=\$2; shift 2;; *) deck=\$1; shift;; esac; done\nexec sh $work/pretend_simulator.sh \"\$deck\" \"\$log\"\n"
file attributes bin/ngspice -permissions rwxr-xr-x
set env(PATH) $work/bin:$env(PATH)

# --- Its examples.

set block {}
set inside 0
set number 0
set ran 0
set power ""
set section ""
foreach line [split [read_file [file join [file dirname $tests] docs USER_GUIDE.md]] \n] {
    incr number
    if {!$inside} {
        if {[string match "## *" $line]} { set section $line }
        if {[string match "```*" $line]} { set inside 1; set tcl [expr {$line eq "```tcl"}]; set first [expr {$number + 1}]; set block "" }
        continue
    }
    if {$line ne "```"} { append block $line \n; continue }
    set inside 0
    if {!$tcl} {
        if {[string match read_db* $block]} { set reopen $block }
        continue
    }
    if {[string match "*power intent*" $section]} { append power $block; continue }
    if {[catch {uplevel #0 $block} message]} { error "USER_GUIDE.md:$first: $message\n$block" }
    incr ran
}
expect "every example ran" {$ran > 10}

# --- What it says of them.

expect "slack before and after the edit" {$before ne "" && $after < $before}
expect "undone" {[get_sta_clock_uncertainties -of [get_sta_modes]] eq ""}
expect "scenarios" {[llength [get_sta_scenarios]] >= 3}
expect "results from SPICE" {[llength [get_sta_correlation_results]] > 0}
expect "saved" {[file exists top.led] && [file exists func.sdc]}

# The setup the file was saved with gives the same slack in another session.
sta_run
set slack [get_properties pin:r3/D .sta_setup_slack]
write_file reopen.tcl "$reopen\nif {\[get_properties pin:r3/D .sta_setup_slack\] ne {$slack}} { error {another slack than $slack} }\n"
if {[catch {exec [info nameofexecutable] reopen.tcl 2>@1} said]} { error "opened again: $said" }

# Power intent, in a session of its own: both modes are timed, and the core only where it is on.
append power {
if {[get_properties sta_mode:sleep .power_state] ne "PD_CORE.SLEEP"} { error "another power state" }
sta_cut_arcs -scenarios sleep -reasons off -file off.rpt
sta_voltages -file volts.rpt
sta_audit -file audit.rpt
write_db chip.led
foreach {scenario on} {run 1 sleep 0} {
    current_sta_scenario sta_scenario:$scenario
    if {([get_properties pin:u_core/r1/D .sta_setup_slack] ne "") != $on} { error "the core in $scenario" }
}
puts "power intent is done"
exit
}
write_file chip.tcl {
read_db chip.led
puts "saved: [lsort [get_properties [get_upf_power_domains] .name]]"
exit
}
write_file power.tcl $power
if {[catch {exec [info nameofexecutable] power.tcl 2>@1} said] || ![string match "*power intent is done*" $said]} { error "power intent: $said" }
expect "the core is off" {[string match "*u_core/b1/A -> Z*" [read_file off.rpt]]}
expect "its voltage" {[regexp {VDD_SW +on +0.72} [read_file volts.rpt]]}
expect "two level shifters missing" {[regexp {\n2 +level_shifter_missing } [read_file audit.rpt]]}
if {[catch {exec [info nameofexecutable] chip.tcl 2>@1} said] || ![string match "*saved: PD_AON PD_CORE*" $said]} { error "power intent opened again: $said" }

cd /
file delete -force $work
