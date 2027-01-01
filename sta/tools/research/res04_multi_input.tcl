# RES-04, how often it happens: on a design's worst paths, how close to the path's own transition
# do the other inputs of its gates have theirs?
#
#   STA_BENCH_DATA=<ISPD22 benchmarks> RES04_DESIGN=AES_1 RES04_TOP=aes le_shell res04_multi_input.tcl
#
# Nangate45 cells, no RC. A skew is in parts of the ramp of the path's input: its transition time from 0 to
# 100 %. Nothing says here that the other input switches in the same cycle or the same direction, so the
# counts are the most there can be.

set data $env(STA_BENCH_DATA)
set design $env(RES04_DESIGN)
read_liberty [file join $data __Nangate NangateOpenCellLibrary_typical_ccs.lib]
set stubs [file tempfile stubs_file]
foreach cell [get_liberty_cells -of [get_liberty_libraries]] {
    set ports {}
    set body ""
    foreach pin [get_liberty_pins -of $cell] {
        set name [get_properties $pin .name]
        lappend ports $name
        append body "  [expr {[get_properties $pin .direction] eq "OUTPUT" ? "output" : "input"}] $name;\n"
    }
    puts $stubs "module [get_properties $cell .name] ([join $ports {, }]);\n${body}endmodule"
}
close $stubs
create_library -name work
read_verilog -netlist -library work $stubs_file [file join $data $design design_original.v]
file delete $stubs_file
set top $env(RES04_TOP)
current_schematic [get_schematics -of design:work/$top]
sta_bind -top design:work/$top
sta_read_sdc -mode default [file join $data $design design.sdc]

proc median {values} { lindex [lsort -real $values] [expr {[llength $values] / 2}] }
foreach {check arrival} {setup sta_setup_arrival hold sta_hold_arrival} {
    set steps 0
    set paths 0
    foreach within {0.1 0.2 0.3 0.5} { set close($within) {} }
    foreach path [get_sta_paths -of [sta_run -check $check -count 1000 -per_endpoint 1]] {
        if {[get_properties $path .start_type] ne "REGISTER" || [get_properties $path .end_pin] eq ""} { continue }
        incr paths
        foreach within [array names close] { set here($within) 0 }
        set before ""
        foreach step [get_properties $path .steps] {
            if {[get_properties $step .through_cell]} {
                set pin [get_properties $before .pin]
                set ramp [expr {[get_properties $before .slew] / 0.6}]
                set own [get_properties $before .arrival]
                set least 1e9
                # Only gates whose inputs are in series and in parallel; the others count as cells of the path.
                set gate [regexp {^(NAND|NOR|AND|OR|AOI|OAI)\d} [get_properties $step .cell]]
                if {$gate} { foreach other [get_pins -of [get_properties $pin .instance]] {
                    if {$other eq $pin || [get_properties $other .direction] eq "OUTPUT"} { continue }
                    set at [get_properties $other .$arrival]
                    if {$at ne "" && $ramp > 0} { set least [expr {min($least, abs($at - $own) / $ramp)}] }
                } }
                incr steps
                foreach within [array names here] { incr here($within) [expr {$least <= $within}] }
            }
            set before $step
        }
        foreach within [array names here] { lappend close($within) $here($within) }
    }
    puts "RES04 $design $check: $paths paths, [format %.1f [expr {double($steps) / $paths}]] cells each"
    foreach within [lsort -real [array names close]] {
        set sum [expr [join $close($within) +]]
        puts "RES04   another input within $within of the ramp: [format %.1f [expr {100.0 * $sum / $steps}]] % of the cells, [median $close($within)] on the middle path, [lindex [lsort -integer $close($within)] end] at most"
    }
}
exit
