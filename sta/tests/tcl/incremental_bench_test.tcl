# From an edit to the new worst slack, on the ISPD22 benchmarks (plan §5.12.3).
# The worst paths are what a full run gives. Not in CI: needs
# STA_BENCH_DATA=<layout_engine>/test_data/ISPD22__final_benchmarks.

if {![info exists env(STA_BENCH_DATA)]} {
    puts "incremental_bench_test: STA_BENCH_DATA not set; skipped"
    return
}
set bench $env(STA_BENCH_DATA)
set lib [file join $bench __Nangate NangateOpenCellLibrary_typical_ccs.lib]
if {![file exists $lib]} {
    puts "incremental_bench_test: no Nangate45 library; skipped"
    return
}
create_technology -database_units_microns 1000 ;# which editing instances needs
liberty_read $lib

# Verilog stubs of the library's cells, so the netlists read.
set stubs [file join [pwd] "sta_inc_bench_[pid]_stubs.v"]
set f [open $stubs w]
foreach cell [get_liberty_cells -of [get_liberty_libraries]] {
    set ports {}
    set body ""
    foreach pin [get_liberty_pins -of $cell] {
        set name [get_properties $pin .name]
        lappend ports $name
        append body "  [expr {[get_properties $pin .direction] eq "OUTPUT" ? "output" : "input"}] $name;\n"
    }
    puts $f "module [get_properties $cell .name] ([join $ports {, }]);\n${body}endmodule"
}
close $f

# The 20 worst paths of either check, without the date.
set report [file join [pwd] "sta_inc_bench_[pid].rpt"]
proc paths {} {
    global report
    sta_paths -check both -count 20 -file $report
    set ch [open $report]
    set lines [lsearch -all -inline -not -regexp [split [read $ch] \n] {\d{4}-\d\d-\d\d}]
    close $ch
    return $lines
}
proc milliseconds {script} { expr {[lindex [time {uplevel 1 $script}] 0] / 1000.0} }
proc middle {values} { lindex [lsort -real $values] [expr {[llength $values] / 2}] }

set failed [catch {
foreach design {AES_1 CAST MISTY} {
    set dir [file join $bench $design]
    if {![file exists [file join $dir design.sdc]]} { continue }
    set ch [open [file join $dir design_original.v]]
    set top [lindex [regexp -all -inline -line {^\s*module\s+(\w+)} [read $ch]] end]
    close $ch
    read_verilog -netlist -library d_$design $stubs [file join $dir design_original.v]
    link
    set token design:d_$design/$top
    current_schematic [get_schematics -of $token]
    sta_link -top $token
    sta_read_sdc -mode default [file join $dir design.sdc]
    puts "incremental_bench_test: $design: [llength [get_instances]] cells, first timing [format %.0f [milliseconds sta_update_timing]] ms"

    set gates {}
    foreach instance [get_instances] {
        if {[regexp {[:/]NAND2_X1$} [get_properties $instance .reference_design]] && [llength [lappend gates $instance]] == 9} { break }
    }
    set made 0
    foreach {what script} {
        "one gate resized" {
            update_instance $gate -reference_design design:d_$design/NAND2_X2
        }
        "one buffer inserted" {
            incr made
            set pin [lindex [get_pins -of $gate -filter {.name == A1}] 0]
            set net [get_properties $pin .net]
            set new [create_net -name bench_net_$made]
            set buffer [create_instance -name bench_buffer_$made -reference_design design:d_$design/BUF_X2]
            create_pin -instance $buffer -name A -net $net
            create_pin -instance $buffer -name Z -net $new
            update_pin $pin -net $new
        }
        "one pin reconnected" {
            set pin [lindex [get_pins -of $gate -filter {.name == A2}] 0]
            update_pin $pin -net [get_properties [lindex [get_pins -of $gate -filter {.name == A1}] 0] .net]
        }
    } {
        set updated {}
        set full {}
        foreach gate $gates {
            eval $script
            lappend updated [milliseconds sta_update_timing]
            set now [paths]
            lappend full [milliseconds {sta_update_timing -full}]
            if {$now ne [paths]} { error "$design: $what: other paths than a full run" }
        }
        puts [format "incremental_bench_test: %s: %-20s %7.2f ms (worst %.2f), linked and timed in full %.0f ms" $design $what \
                  [middle $updated] [lindex [lsort -real $updated] end] [middle $full]]
    }
}
} message options]
file delete $stubs $report
if {$failed} {
    return -options $options $message
}
