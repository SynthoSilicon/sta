# Reads the design of the RES-10 scripts: the library RES10_LIBERTY, and 6_final.v, .sdc and .spef in RES10_DESIGN.

liberty_read $env(RES10_LIBERTY)
set stubs [file tempfile stubs_file]
foreach cell [get_liberty_cells -of [get_liberty_libraries]] {
    set ports {}
    set body ""
    foreach pin [get_liberty_pins -of $cell] {
        set name [get_properties $pin .name]
        if {[get_properties $pin .direction] eq "INTERNAL"} { continue }
        lappend ports $name
        append body "  [string tolower [get_properties $pin .direction]] $name;\n"
    }
    puts $stubs "module [get_properties $cell .name] ([join $ports {, }]);\n${body}endmodule"
}
close $stubs
set files $env(RES10_DESIGN)
set in [open $files/6_final.v]
regexp -line {^module (\S+)} [read $in] -> top
close $in
create_library -name work
read_verilog -netlist -library work $stubs_file $files/6_final.v
file delete $stubs_file
current_schematic [get_schematics -of design:work/$top]
create_rc_corner -name routed
read_spef -rc_corner rc_corner:routed $files/6_final.spef
sta_bind -top design:work/$top
sta_read_sdc -mode default $files/6_final.sdc
