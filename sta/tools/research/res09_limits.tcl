# RES-09: how near a library's own tables are to SPICE, and by which pass or fail its constraint
# times were characterised: STA's library check (STA-086) on one library, in CSV.
#
#   STA_PDK_DIR=<PDKs> RES09_LIBRARY=sky130:tt_025C_1v80 RES09_OUT=out.csv le_shell res09_limits.tcl
#
# RES09_LIBRARY is sky130:<corner> or gf180mcu:<corner>; the corner's first two letters are the
# device models' section. RES09_TYPE is arc or constraint; RES09_CELLS are the cells' names
# after the library's; RES09_PUSHOUT and RES09_GLITCH are the setup's limits; RES09_JOBS the number of
# simulators at once. RES09_NETLIST=schematic takes the cells without their wires' capacitance.
# Needs ngspice, and what tools/fetch_pdk.sh sky130 sky130-extracted gf180mcu gf180mcu-extracted fetches.

proc setting {name default} { expr {[info exists ::env(RES09_$name)] ? $::env(RES09_$name) : $default} }
set pdks $env(STA_PDK_DIR)
lassign [split $env(RES09_LIBRARY) :] pdk corner
set section [string range $corner 0 1]
set extracted [expr {[setting NETLIST extracted] eq "extracted"}]
switch $pdk {
    sky130 {
        set prefix sky130_fd_sc_hd
        set libs $pdks/sky130/sky130A/libs.ref/$prefix
        set netlist [expr {$extracted ? "$pdks/sky130-extracted/cells.spice" : "$libs/spice/$prefix.spice"}]
        set models [list $pdks/sky130-extracted/models.spice $section]
    }
    gf180mcu {
        set prefix gf180mcu_fd_sc_mcu7t5v0
        set libs $pdks/gf180mcu/gf180mcuD/libs.ref/$prefix
        set netlist [expr {$extracted ? "$pdks/gf180mcu-extracted/cells.spice" : "$libs/spice/$prefix.spice"}]
        set tech $pdks/gf180mcu/gf180mcuD/libs.tech/ngspice
        set models [list $tech/design.ngspice "" $tech/sm141064.ngspice [expr {$section eq "tt" ? "typical" : $section}]]
    }
    default { error "RES09_LIBRARY is sky130:<corner> or gf180mcu:<corner>" }
}
set library ${prefix}__$corner
read_liberty $libs/lib/$library.lib
create_sta_spice_setup -name study -simulator NGSPICE -cell_netlists [list $netlist] -pushout [setting PUSHOUT 0.1] -glitch_threshold [setting GLITCH 0.1]
foreach {file of} $models {
    if {$of eq ""} { create_sta_spice_model -setup sta_spice_setup:study -file $file } else { create_sta_spice_model -setup sta_spice_setup:study -file $file -section $of }
}
set cells [lmap cell [setting CELLS {inv_1 nand2_1 dfxtp_1}] { string cat *__ $cell }]
set decks [file join $env(TMPDIR) res09_[pid]]
file delete -force $decks
sta_run_spice_library_check -setup study -libraries $library -cells $cells -points [setting POINTS diagonal] -type [setting TYPE arc] -dir $decks -jobs [setting JOBS 8]

set out [open $env(RES09_OUT) w]
set fields {cell_name deck quantity from_name from_rf to_name to_rf condition input_slew related_slew load sta_value spice_value error message}
puts $out [join $fields ,]
set results [get_sta_correlation_results]
set columns {}
foreach field $fields {
    if {[catch { get_properties $results .$field } values]} { puts "no $field: $values"; set values [lrepeat [llength $results] ""] }
    lappend columns $values
}
for {set i 0} {$i < [llength $results]} {incr i} {
    puts $out [join [lmap column $columns { string map {, ;} [lindex $column $i] }] ,]
}
close $out
puts "missing [get_properties [get_sta_correlation_runs] .missing]"
file copy -force [file join $decks manifest.tcl] $env(RES09_OUT).manifest
file delete -force $decks
exit
