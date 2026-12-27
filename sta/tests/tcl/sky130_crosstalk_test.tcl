# STA's crosstalk and glitches against ngspice on SKY130 (STA-124, plan §5.16.6): five long
# wires beside each other, each with another driver, from register to register. The errors have to
# stay within what was measured when this was written, with room for another version of
# ngspice. It takes minutes, so it runs only with STA_SPICE=1, and then needs ngspice, and what
# tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR.

if {![info exists env(STA_SPICE)] || $env(STA_SPICE) ne "1"} {
    puts "skipped: STA_SPICE isn't 1"
    exit 0
}
if {![info exists env(STA_PDK_DIR)]} { error "STA_PDK_DIR isn't set" }
set library sky130_fd_sc_hd__tt_025C_1v80
set liberty [file join $env(STA_PDK_DIR) sky130 sky130A libs.ref sky130_fd_sc_hd lib $library.lib]
set extracted [file join $env(STA_PDK_DIR) sky130-extracted]
foreach file [list $liberty [file join $extracted cells.spice] [file join $extracted models.spice]] {
    if {![file exists $file]} { error "there is no $file: run tools/fetch_pdk.sh sky130 sky130-extracted" }
}
if {[auto_execok ngspice] eq ""} { error "ngspice isn't on PATH" }

set dir [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_sky130_crosstalk_[pid]"]
file delete -force $dir
file mkdir $dir
proc put {name text} {
    global dir
    set ch [open [file join $dir $name] w]
    puts -nonewline $ch $text
    close $ch
}

# The drivers of the wires w0 to w4, and their output pins.
set drivers {buf_2 X inv_1 Y nand2_1 Y dfxtp_1 Q inv_4 Y}
set verilog "module beside (clk, d);\n  input clk;\n  input \[4:0\] d;\n"
set line 0
foreach {cell out} $drivers {
    append verilog "  sky130_fd_sc_hd__dfxtp_1 from$line (.CLK(clk), .D(d\[$line\]), .Q(q$line));\n"
    append verilog [switch $cell {
        dfxtp_1 { format "  sky130_fd_sc_hd__dfxtp_1 u%d (.CLK(clk), .D(q%d), .Q(w%d));\n" $line $line $line }
        nand2_1 { format "  sky130_fd_sc_hd__nand2_1 u%d (.A(q%d), .B(q%d), .Y(w%d));\n" $line $line $line $line }
        default { format "  sky130_fd_sc_hd__%s u%d (.A(q%d), .%s(w%d));\n" $cell $line $line $out $line }
    }]
    append verilog "  sky130_fd_sc_hd__inv_1 r$line (.A(w$line), .Y(e$line));\n"
    append verilog "  sky130_fd_sc_hd__dfxtp_1 to$line (.CLK(clk), .D(e$line), .Q());\n"
    incr line
}
append verilog "endmodule\n"
foreach {cell ports} {buf_2 "input A, output X" inv_1 "input A, output Y" inv_4 "input A, output Y" nand2_1 "input A, B, output Y" dfxtp_1 "input CLK, D, output Q"} {
    append verilog "module sky130_fd_sc_hd__$cell ($ports);\nendmodule\n"
}
put beside.v $verilog

# About 300 um each: 5 fF to ground and as much to each neighbour on every 60 um, of 55 ohm.
set spef "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"beside\"\n*DATE \"none\"\n*VENDOR \"written by hand\"\n*PROGRAM \"none\"\n*VERSION \"1\"\n*DESIGN_FLOW \"PIN_CAP NONE\"\n*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER \[ \]\n*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n\n"
for {set line 0} {$line < 5} {incr line} {
    set from "u$line:[lindex $drivers [expr {2 * $line + 1}]]"
    append spef "*D_NET w$line 75\n*CONN\n*I $from O\n*I r$line:A I\n*CAP\n"
    set n 0
    for {set k 1} {$k <= 5} {incr k} {
        append spef "[incr n] w$line:$k 5\n"
        foreach other [list [expr {$line - 1}] [expr {$line + 1}]] {
            if {$other >= 0 && $other < 5} { append spef "[incr n] w$line:$k w$other:$k 5\n" }
        }
    }
    append spef "*RES\n1 $from w$line:1 55\n"
    for {set k 2} {$k <= 5} {incr k} { append spef "$k w$line:[expr {$k - 1}] w$line:$k 55\n" }
    append spef "6 w$line:5 r$line:A 10\n*END\n\n"
}
put beside.spef $spef

liberty_read $liberty
create_library -name work
read_verilog -netlist -library work [file join $dir beside.v]
current_schematic [get_schematics -of design:beside]
create_rc_corner -name typ
read_spef -rc_corner rc_corner:typ [file join $dir beside.spef]
create_sta_mode -name default
create_sta_corner -name typical -library_names [list $library] -temperature 25
create_sta_scenario -name typical -mode sta_mode:default -corner sta_corner:typical
sta_bind -top design:beside
sta_sdc_eval {
    create_clock -name clk -period 3 [get_ports clk]
    set_input_transition 0.05 [all_inputs]
    set_input_delay 0.5 -clock clk [get_ports d*]
}
sta_set_option crosstalk true
sta_set_option glitches true
# Every glitch that isn't tiny is stored.
sta_set_option glitch_min_height 0.02
create_sta_spice_setup -name sky130 -simulator NGSPICE -cell_netlists [list [file join $extracted cells.spice]]
create_sta_spice_model -setup sta_spice_setup:sky130 -file [file join $extracted models.spice] -section tt

sta_run -count 100 -per_endpoint 4
set decks [file join $dir decks]
sta_write_spice_decks -setup sky130 -paths [get_sta_paths] -type crosstalk -glitches [get_sta_glitches] -dir $decks
sta_run_spice_correlation -dir $decks
sta_show_spice_correlation -dir $decks -count 60 -csv [file join $dir results.csv]
# To keep them: the decks are deleted.
if {[info exists env(STA_CORRELATION_CSV)]} { file copy -force [file join $dir results.csv] $env(STA_CORRELATION_CSV) }
if {[info exists env(STA_CORRELATION_DECKS)]} { file copy -force $decks $env(STA_CORRELATION_DECKS) }

# The mean and the largest of the errors, in % of the simulator's value, of one kind of value; the
# least number of them, and the limits.
set wrong {}
proc check {what filter least mean_limit limit} {
    global wrong
    set sum 0
    set most 0
    set count 0
    foreach relative [get_properties [get_sta_correlation_results -filter $filter] .relative_error] {
        if {$relative eq ""} continue
        incr count
        set sum [expr {$sum + $relative}]
        set most [expr {max($most, abs($relative))}]
    }
    if {$count < $least} {
        lappend wrong "$what: only $count values"
        return
    }
    set mean [expr {$sum / $count}]
    puts [format "%-28s %4d values, mean %5.1f %% (limit %.0f), largest %5.1f %% (limit %.0f)" $what $count [expr {100 * $mean}] $mean_limit [expr {100 * $most}] $limit]
    if {abs($mean) > $mean_limit / 100. || $most > $limit / 100.} { lappend wrong "$what: off by more than the limit" }
}
# Two thirds of these wires' capacitance is to their neighbours, and the drivers are small: STA
# has too little added delay there, since it lets the noise go through a switching
# driver's resistance, and too high glitches, since a driver holds its net better than that.
check "later by crosstalk" {.quantity == CROSSTALK && .sta_value > 0} 12 55 70
check "earlier by crosstalk" {.quantity == CROSSTALK && .sta_value < 0} 12 15 65
check "transition times with it" {.quantity == SLEW} 24 15 95
check "glitch heights" {.quantity == GLITCH_HEIGHT} 19 80 165
check "glitch widths" {.quantity == GLITCH_WIDTH} 19 37 165
foreach result [get_sta_correlation_results -filter {.message != ""}] {
    lappend wrong "[get_properties $result .deck]: [get_properties $result .message]"
}
set missing [get_properties [get_sta_correlation_runs] .missing]
if {$missing} { lappend wrong "$missing deck(s) couldn't be made" }
if {[llength $wrong]} { error [join $wrong \n] }
file delete -force $dir
