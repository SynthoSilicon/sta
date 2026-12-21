# sta_write_sdc round trip on the ISPD22 benchmarks' SDCs (STA-036, plan §5.4.7):
# read, write, read the written file into another mode, write again: the two
# written files are identical. Not in CI: needs
# STA_BENCH_DATA=<layout_engine>/test_data/ISPD22__final_benchmarks.

if {![info exists env(STA_BENCH_DATA)]} {
    puts "sdc_bench_test: STA_BENCH_DATA not set; skipped"
    return
}
set bench $env(STA_BENCH_DATA)
set lib [file join $bench __Nangate NangateOpenCellLibrary_typical_ccs.lib]
if {![file exists $lib]} {
    puts "sdc_bench_test: no Nangate45 library; skipped"
    return
}
liberty_read $lib

# Verilog stubs of the library's cells, so the netlists read.
set stubs [file join [pwd] "sta_sdc_bench_[pid]_stubs.v"]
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

set files {}
set failed [catch {
foreach design {AES_1 CAST SEED} {
    set dir [file join $bench $design]
    set sdc [file join $dir design.sdc]
    if {![file exists $sdc]} { continue }
    # The top: the netlist's last module.
    set ch [open [file join $dir design_original.v]]
    set top [lindex [regexp -all -inline -line {^\s*module\s+(\w+)} [read $ch]] end]
    close $ch
    read_verilog -netlist -library d_$design $stubs [file join $dir design_original.v]
    link
    set token design:d_$design/$top
    current_schematic [get_schematics -of $token]
    sta_link -top $token
    set mode [string tolower $design]
    set start [clock milliseconds]
    sta_read_sdc -mode $mode $sdc
    set first [file join [pwd] "sta_sdc_bench_[pid]_${mode}_1.sdc"]
    set second [file join [pwd] "sta_sdc_bench_[pid]_${mode}_2.sdc"]
    lappend files $first $second
    sta_write_sdc -mode $mode $first
    sta_read_sdc -mode ${mode}_again $first
    sta_write_sdc -mode ${mode}_again $second
    set a [read [set ch [open $first]]]
    close $ch
    set b [read [set ch [open $second]]]
    close $ch
    if {$a ne $b} {
        error "$design: the written SDC changed when read back"
    }
    puts "sdc_bench_test: $design: [llength [split $a \n]] lines, round trip in [expr {[clock milliseconds] - $start}] ms"
}
} message options]
foreach path [concat [list $stubs] $files] {
    file delete $path
}
if {$failed} {
    return -options $options $message
}
