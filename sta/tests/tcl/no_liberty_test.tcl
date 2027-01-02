# Properties of pins and nets (STA-073) whose cells have no Liberty, from the shell: a LEF
# and a netlist only, then a design where some cells have it. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}
proc value {object name} { return [get_properties $object .$name] }
proc sta_names {object} { return [lsort [lsearch -all -inline [dict keys [get_properties $object]] sta_*]] }
# A file of the text, which goes with the process.
proc written {name text} {
    set channel [file tempfile path $name]
    puts $channel $text
    close $channel
    lappend ::files $path
    return $path
}

set files {}
set lef [written sta_no_liberty_test.lef {VERSION 5.8 ;
BUSBITCHARS "[]" ;
DIVIDERCHAR "/" ;
UNITS DATABASE MICRONS 1000 ; END UNITS
LAYER M1 TYPE ROUTING ; DIRECTION HORIZONTAL ; PITCH 0.2 ; WIDTH 0.1 ; SPACING 0.1 ; END M1
SITE core CLASS CORE ; SIZE 0.2 BY 2 ; END core
MACRO BOX CLASS CORE ; ORIGIN 0 0 ; SIZE 1 BY 2 ; SITE core ;
PIN A DIRECTION INPUT ; PORT LAYER M1 ; RECT 0.1 0.5 0.2 0.6 ; END END A
PIN Y DIRECTION OUTPUT ; PORT LAYER M1 ; RECT 0.7 0.5 0.8 0.6 ; END END Y
END BOX
END LIBRARY}]
create_library -name boxes
read_lef -library boxes $lef

read_verilog -netlist -library boxes [written sta_no_liberty_test_a.v {module bare (in, out);
input in;
output out;
wire n;
BOX u1 (.A(in), .Y(n));
BOX u2 (.A(n), .Y(out));
endmodule
}]
current_schematic [get_schematics -of design:bare]
expect "nothing asked for" [sta_names pin:u1/A] {}
sta_bind -top design:bare
sta_run
foreach pin {pin:u1/A pin:u1/Y pin:u2/A pin:u2/Y port:in} {
    foreach name {sta_setup_slew_rise sta_hold_slew_fall sta_setup_slack sta_load} { expect "$pin $name" [value $pin $name] {} }
}
foreach pin {pin:u1/A pin:u1/Y pin:u2/A pin:u2/Y} { expect "all of $pin" [sta_names $pin] {} }
foreach name {sta_capacitance sta_pin_capacitance} { expect "net $name" [value net:n $name] {} }
expect "fanout" [value net:n sta_fanout] 1
expect "a filter" [get_pins -of [get_instances] -filter {.sta_setup_slew_rise == 0}] {}

# What a constraint gives is shown, 0 too.
sta_sdc_eval {
    set_input_transition 0 [get_ports in]
    set_load 0.01 [get_nets n]
}
expect "a given slew" [value pin:u1/A sta_setup_slew_rise] 0
expect "at the port" [value port:in sta_setup_slew_rise] 0
expect "not behind the cell" [value pin:u2/A sta_setup_slew_rise] {}
if {abs([value pin:u1/Y sta_load] - 0.01) > 1e-9} { error "the load is [value pin:u1/Y sta_load]" }
if {abs([value net:n sta_capacitance] - 0.01) > 1e-9} { error "the net has [value net:n sta_capacitance]" }
expect "its pins" [value net:n sta_pin_capacitance] {}
undo
expect "undone" [value net:n sta_capacitance] {}
sta_sdc_eval { set_ideal_network -no_propagate [get_nets n] }
expect "an ideal net" [value pin:u2/A sta_setup_slew_rise] 0
undo
expect "no longer ideal" [value pin:u2/A sta_setup_slew_rise] {}
create_sta_transition_override -scenario [lindex [get_sta_scenarios] 0] -port port:in -value 0
expect "an override" [value port:in sta_setup_slew_rise] 0
expect "at its loads" [value pin:u1/A sta_setup_slew_rise] 0
undo
expect "without it" [value pin:u1/A sta_setup_slew_rise] {}

# Next to cells that have Liberty.
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
read_verilog -netlist -library boxes [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [written sta_no_liberty_test_b.v {module mixed (in, out);
input in;
output out;
wire a, b, c;
INV_X1 g1 (.A(in), .Z(a));
BOX u1 (.A(a), .Y(b));
INV_X1 g2 (.A(b), .Z(c));
INV_X1 g3 (.A(c), .Z(out));
endmodule
}]
current_schematic [get_schematics -of design:mixed]
sta_bind -top design:mixed
expect "a port's slew is 0 unless set" [value pin:g1/A sta_setup_slew_rise] 0
expect "no path is checked there" [string is false -strict [value pin:g1/A sta_ends_paths]] 1
if {[value pin:u1/A sta_setup_slew_rise] <= 0} { error "the slew g1 gives isn't at u1/A" }
expect "its capacitance" [value pin:u1/A sta_capacitance] {}
expect "whether paths end there" [value pin:u1/A sta_ends_paths] {}
expect "behind the box" [value pin:g2/A sta_setup_slew_rise] {}
expect "g1's load" [value pin:g1/Z sta_load] {}
if {[value pin:g2/A sta_capacitance] <= 0} { error "g2/A has no capacitance" }
if {[value pin:g3/A sta_setup_slew_rise] <= 0} { error "g2 gives no slew" }
if {[value pin:u1/Y sta_load] <= 0} { error "u1/Y drives nothing" }
foreach file $files { file delete $file }
puts "no_liberty_test: passed"
