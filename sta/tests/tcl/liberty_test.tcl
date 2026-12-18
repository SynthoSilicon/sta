# Liberty libraries from Tcl (STA-011, STA-012): sta_read_liberty, the StaLib*
# objects through LE's generated commands and property paths, and deleting a
# library. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: no error"
    }
    if {![string match $pattern $message]} {
        error "$what: expected an error matching \"$pattern\", got \"$message\""
    }
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set lib_file [file join $data liberty sta_tt_0p9v_nldm.lib]

expect "no libraries yet" [get_sta_libraries] ""
expect "reading returns the library" [sta_read_liberty $lib_file] "sta_library:sta_tt_0p9v"
expect "one library" [get_sta_libraries] "sta_library:sta_tt_0p9v"
expect "20 cells" [llength [get_sta_lib_cells -of sta_library:sta_tt_0p9v]] 20

# Cells and pins are named within their parents.
set inv [get_sta_lib_cells -of sta_library:sta_tt_0p9v INV_X1]
expect "cell token" $inv "sta_lib_cell:sta_tt_0p9v/INV_X1"
expect "pins" [lsort [get_sta_lib_pins -of $inv]] {sta_lib_pin:sta_tt_0p9v/INV_X1/A sta_lib_pin:sta_tt_0p9v/INV_X1/Z}

# Capacitance is in the session's user units (pF), the time unit in SI.
set a [get_sta_lib_pins -of $inv A]
if {abs([get_properties $a .capacitance] - 0.002) > 1e-12} {
    error "INV_X1/A capacitance: [get_properties $a .capacitance]"
}
expect "direction" [get_properties $a .direction] INPUT

# Each arc's tables, and a table's values (SI seconds).
set tables [get_properties $inv .arcs.tables]
expect "INV_X1's tables" [llength $tables] 4
expect "kind" [get_properties [lindex $tables 0] .kind] CELL_RISE
set values [get_properties [lindex $tables 0] .values]
expect "first value of INV_X1's first table" [format %.6g [expr {[lindex $values 0] * 1e9}]] 0.0272
expect "25 values" [llength $values] 25
# A path through lists reads every object it reaches (layout_engine #454).
expect "every pin's name" [lsort [get_properties $inv .pins.name]] {A Z}
set all_values [get_properties $inv .arcs.tables.values]
expect "a list of values per table" [llength $all_values] 4
expect "the path gives the table's values" [lindex $all_values 0] $values
expect "every table has 25 values" [lsort -unique [lmap v $all_values {llength $v}]] 25
# Plain doubles read back exactly, not as six decimals.
expect "distance unit in metres" [expr {[get_properties sta_library:sta_tt_0p9v .distance_unit] == 1e-6}] 1
expect "first value in SI" [expr {[lindex $values 0] == 0.0272 * 1e-9}] 1
# The library's units read in user units: 1 ns and 1 pF.
expect "time unit" [expr {[get_properties sta_library:sta_tt_0p9v .time_unit] == 1}] 1
expect "capacitance unit" [expr {[get_properties sta_library:sta_tt_0p9v .capacitance_unit] == 1}] 1
expect "the arc's sense" [get_properties [lindex [get_sta_lib_arcs -of $inv] 0] .timing_sense] NEGATIVE_UNATE
set z_cells [get_sta_lib_cells -of sta_library:sta_tt_0p9v -filter {.area > 1}]
if {[llength $z_cells] == 0 || [llength $z_cells] >= 20} {
    error "filter by area: $z_cells"
}

# Sequentials, register classes and pin roles (STA-012).
set dffr [get_sta_lib_cells -of sta_library:sta_tt_0p9v DFFR_X1]
expect "register class" [get_properties $dffr .register_class] FLIP_FLOP
expect "its ff" [get_properties $dffr .sequentials] "sta_lib_sequential:sta_tt_0p9v/DFFR_X1/IQ"
expect "next_state through the cell" [get_properties $dffr .sequentials.next_state] D
expect "clear" [get_properties $dffr .sequentials.clear] !RN
expect "clock pins" [get_sta_lib_pins -of $dffr -filter {.register_clock == 1}] "sta_lib_pin:sta_tt_0p9v/DFFR_X1/CK"
expect "Q shows IQ" [get_properties [get_sta_lib_pins -of $dffr Q] .state_variable] IQ
expect "flip-flops" [lsort [get_properties [get_sta_lib_cells -of sta_library:sta_tt_0p9v -filter {.register_class == FLIP_FLOP}] .name]] {DFFR_X1 DFF_X1}
set icg [get_sta_lib_cells -of sta_library:sta_tt_0p9v ICG_X1]
expect "clock gate" [get_properties $icg .clock_gating] latch_posedge
expect "enable pin" [get_properties [get_sta_lib_pins -of $icg -filter {.clock_gate_role == ENABLE}] .name] E
expect "sequentials in the library" [llength [get_sta_lib_sequentials]] 4
foreach command {create_sta_lib_sequential update_sta_lib_sequential delete_sta_lib_sequential} {
    expect "no $command" [info commands $command] ""
}

# Libraries are made only by sta_read_liberty and never edited.
foreach command {create_sta_library create_sta_lib_cell update_sta_lib_cell delete_sta_lib_cell update_sta_library} {
    expect "no $command" [info commands $command] ""
}

# A library loads once; a bad file reads nothing.
expect_error "again" {*STA-LIB-011*sta_tt_0p9v*} { sta_read_liberty $lib_file }
set bad [file join [file dirname $lib_file] no_such.lib]
expect_error "missing file" {*STA-LIB-003*} { sta_read_liberty $bad }
expect_error "no files" {*expected one or more*} { sta_read_liberty }
set tmp [file join [pwd] "sta_liberty_test_[pid].lib"]
set f [open $tmp w]
puts $f "library (broken) {\n  cell (X) { area : big; }\n}"
close $f
expect_error "bad value" "*STA-LIB-012*:2:*" { sta_read_liberty $tmp }
file delete $tmp
expect "still one library" [get_sta_libraries] "sta_library:sta_tt_0p9v"

# Deleting the library deletes everything in it; undo doesn't bring it back.
delete_sta_library sta_library:sta_tt_0p9v
expect "no libraries" [get_sta_libraries] ""
expect "no cells" [get_sta_lib_cells] ""
expect "no tables" [get_sta_lib_tables] ""
expect "no sequentials" [get_sta_lib_sequentials] ""
catch {undo}
expect "undo skips libraries" [get_sta_libraries] ""

expect "read again" [sta_read_liberty $lib_file] "sta_library:sta_tt_0p9v"
