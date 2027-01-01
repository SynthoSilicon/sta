# The measurements of tools/bench.py, which writes the design and sets the environment. Each
# is printed as "BENCH <name> <value>": seconds, or with _mb megabytes.

# Times or megabytes, not both: memory that is freed goes back to the system in one of them only.
set memory $env(STA_BENCH_MEMORY)
proc report {name value} { puts "BENCH $name [format %.6g $value]" }
proc seconds {script} { expr {[lindex [time {uplevel 1 $script}] 0] / 1e6} }
proc measure {name script} {
    set took [uplevel 1 [list seconds $script]]
    if {!$::memory} { report ${name}_s $took }
}
proc middle {values} { lindex [lsort -real $values] [expr {[llength $values] / 2}] }
# What the process has in memory, now or at most so far.
proc megabytes {{field VmRSS}} {
    set in [open /proc/self/status]
    regexp "$field:\\s+(\\d+)" [read $in] -> kb
    close $in
    expr {$kb / 1e3}
}
# How much more there is than at the last call.
set megabytes [megabytes]
proc grown {name} {
    if {!$::memory} return
    set now [megabytes]
    report ${name}_mb [expr {$now - $::megabytes}]
    set ::megabytes $now
}

set work $env(STA_BENCH_WORK)
set lib [file join $env(STA_BENCH_DATA) __Nangate NangateOpenCellLibrary_typical_ccs.lib]

create_technology -database_units_microns 1000 ;# which editing instances needs
set_max_concurrency $env(STA_BENCH_THREADS)

grown start
measure read_liberty { read_liberty $lib }
grown liberty

# Verilog stubs of the library's cells, so the netlist reads.
set stubs [file join $work stubs.v]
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

measure read_verilog {
    read_verilog -netlist -library work $stubs [file join $work bench.v]
    link
}
set top design:work/bench
current_schematic [get_schematics -of $top]
grown netlist
measure read_spef { read_spef -rc_corner wires [file join $work bench.spef] }
grown parasitics

measure sta_link { sta_bind -top $top }
grown sta_link
sta_set_option delay_calc_model nldm
sta_read_sdc -mode default [file join $work bench.sdc]
measure full_timing { sta_run -no_paths }
grown full_timing
if {$memory} exit
measure full_timing_again { sta_run -no_paths -full }

measure paths_stored { sta_run -count 1000 }
measure paths_report { sta_paths -count 1000 -file [file join $work paths.rpt] }
measure pins_by_slack { set late [get_pins -of [get_instances] -filter {.sta_setup_slack < 0.3}] }
puts "[llength $late] pins have little slack"

# From an edit to the new worst slack: the middle and the longest of nine.
set gates {}
foreach instance [get_instances -filter {.reference_design.name == NAND2_X1}] {
    if {[llength [lappend gates $instance]] == 9} { break }
}
# A net that is connected otherwise needs other RC: it has none until it is extracted again.
proc drop_wire {net} { foreach parasitics [get_net_parasitics -of $net] { delete_net_parasitics $parasitics } }
set made 0
foreach {what script} {
    resize {
        update_instance $gate -reference_design design:work/NAND2_X2
    }
    wire {
        set parasitics [get_net_parasitics -of [get_properties [lindex [get_pins -of $gate -filter {.name == ZN}] 0] .net]]
        set longer {}
        foreach ohms [get_properties $parasitics .res_ohms] { lappend longer [expr {1.1 * $ohms}] }
        update_net_parasitics $parasitics -res_ohms $longer
    }
    buffer {
        incr made
        set pin [lindex [get_pins -of $gate -filter {.name == A1}] 0]
        set net [get_properties $pin .net]
        drop_wire $net
        set new [create_net -name bench_net_$made]
        set buffer [create_instance -name bench_buffer_$made -reference_design design:work/BUF_X2]
        create_pin -instance $buffer -name A -net $net
        create_pin -instance $buffer -name Z -net $new
        update_pin $pin -net $new
    }
    reconnect {
        set pin [lindex [get_pins -of $gate -filter {.name == A2}] 0]
        set to [get_properties [lindex [get_pins -of $gate -filter {.name == A1}] 0] .net]
        drop_wire [get_properties $pin .net]
        drop_wire $to
        update_pin $pin -net $to
    }
} {
    set took {}
    foreach gate $gates {
        eval $script
        lappend took [seconds { sta_run -no_paths }]
    }
    report ${what}_s [middle $took]
    report ${what}_worst_s [lindex [lsort -real $took] end]
}

# Another scenario on the same graph, with its own corner: both in full, less one alone.
set one [seconds { sta_run -no_paths -full }]
create_sta_corner -name other -library_names NangateOpenCellLibrary -rc_corner wires
create_sta_scenario -name other -mode sta_mode:default -corner sta_corner:other
set both [seconds { sta_run -no_paths -full }]
report other_scenario_s [expr {$both - $one}]
delete_sta_scenario sta_scenario:other

# A file with a line for each object, as other tools write them.
set f [open [file join $work many.sdc] w]
foreach flop [sta_sdc_eval {get_pins */D}] {
    if {[incr lines] > 16000} { break }
    puts $f "set_false_path -to \[get_pins {[get_properties $flop .full_name]}\]"
}
close $f
measure read_16000_exceptions { sta_read_sdc -mode many [file join $work many.sdc] }

# With the library's output currents (CCS) in place of its delay tables.
sta_set_option delay_calc_model ccs
measure full_timing_ccs { sta_run -no_paths -full }
report peak_mb [megabytes VmHWM]
