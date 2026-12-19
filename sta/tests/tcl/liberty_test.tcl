# Liberty libraries from Tcl (STA-011…STA-017): sta_read_liberty, sta_report_lib, the StaLib*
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

# Reading a loaded library again replaces it (warning STA-LIB-017); the same
# library twice in one call is an error. A bad file reads nothing.
expect "again" [sta_read_liberty $lib_file] "sta_library:sta_tt_0p9v"
expect "still 20 cells" [llength [get_sta_lib_cells -of sta_library:sta_tt_0p9v]] 20
expect "replaced, not added" [llength [get_sta_lib_cells INV_X1]] 1
expect_error "twice in one call" {*STA-LIB-011*sta_tt_0p9v is read twice*} { sta_read_liberty $lib_file $lib_file }
expect_error "bad -skip" {*-skip takes ccs, noise and lvf, not 'power'*} { sta_read_liberty -skip power $lib_file }
expect_error "unknown option" {*unknown option -fast*} { sta_read_liberty -fast $lib_file }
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

# Unmodelled attributes are reported only with -verbose (STA-LIB-018), one
# message per attribute: the test library has library/revision and
# library/technology.
proc lib018_count {} {
    if {[regexp {STA-LIB-018\s+Info\s+(\d+)} [sta_report_messages_cmd] -> n]} {
        return $n
    }
    return 0
}
expect "quiet by default" [lib018_count] 0
expect "verbose reads too" [sta_read_liberty -verbose $lib_file] "sta_library:sta_tt_0p9v"
expect "one per attribute" [lib018_count] 2
expect_error "verbose needs files" {*expected one or more*} { sta_read_liberty -verbose }

# Several files at once, in file order; -skip leaves data out.
set both [sta_read_liberty -skip {ccs lvf} [file join $data liberty sta_tt_0p9v_ccs.lib] [file join $data liberty sta_tt_0p9v_ocv.lib]]
expect "file order" $both {sta_library:sta_tt_0p9v_ccs sta_library:sta_tt_0p9v_ocv}
expect "ccs skipped" [get_properties sta_library:sta_tt_0p9v_ccs .skipped] ccs
expect "lvf skipped" [get_properties sta_library:sta_tt_0p9v_ocv .skipped] lvf
expect "no output current" [get_sta_lib_tables -filter {.kind == OUTPUT_CURRENT_RISE}] ""
expect "no sigma tables" [get_sta_lib_tables -filter {.statistic == SIGMA}] ""
expect "AOCV kept" [llength [get_sta_lib_ocv_derates]] 4
expect "generic access" [lsort [get_properties [get_sta_lib_cells -of sta_library:sta_tt_0p9v -filter {.area > 4}] .name]] \
    {DFFR_X1 DFF_X1 ICG_X1}
sta_report_lib -cells INV* -unsupported sta_library:sta_tt_0p9v_ocv
expect_error "report a missing library" {*'sta_library:nope' isn't a loaded library*} { sta_report_lib sta_library:nope }
expect_error "report needs one library" {*expected one library*} { sta_report_lib }
delete_sta_library sta_library:sta_tt_0p9v_ccs
delete_sta_library sta_library:sta_tt_0p9v_ocv

# CCS data (STA-013): output current vectors, receiver capacitance and driver
# waveforms, in the session's user units (ns, mA, pF).
set ccs_file [file join $data liberty sta_tt_0p9v_ccs.lib]
set ccs [sta_read_liberty $ccs_file]
expect "ccs library" $ccs "sta_library:sta_tt_0p9v_ccs"
expect "nothing skipped" [get_properties $ccs .skipped] ""
expect "driver waveforms" [get_properties $ccs .driver_waveforms.name] {{} ramp_sharp}
expect "waveform kind" [lsort -unique [get_properties $ccs .driver_waveforms.kind]] NORMALIZED_DRIVER_WAVEFORM
set ccs_inv [get_sta_lib_cells -of $ccs INV_X1]
set ccs_a [get_sta_lib_pins -of $ccs_inv A]
expect "receiver tables" [get_properties $ccs_a .tables.kind] \
    {RECEIVER_CAPACITANCE1_RISE RECEIVER_CAPACITANCE1_FALL RECEIVER_CAPACITANCE2_RISE RECEIVER_CAPACITANCE2_FALL}
expect "output pin has none" [get_properties [get_sta_lib_pins -of $ccs_inv Z] .tables] ""
set rise [get_sta_lib_tables -of [lindex [get_sta_lib_arcs -of $ccs_inv] 0] -filter {.kind == OUTPUT_CURRENT_RISE}]
expect "one rising current table" [llength $rise] 1
expect "its arc" [get_properties $rise .arc] [lindex [get_sta_lib_arcs -of $ccs_inv] 0]
expect "no pin parent" [get_properties $rise .pin] ""
expect "offsets" [get_properties $rise .vector_offsets] {0 8 16 24 32 40 48 56 64 72}
expect "reference times (ns)" [get_properties $rise .reference_times] {0.005 0.005 0.005 0.05 0.05 0.05 0.25 0.25 0.25}
set times [get_properties $rise .times]
set currents [get_properties $rise .currents]
expect "72 samples" [list [llength $times] [llength $currents]] {72 72}
# The first vector's charge (mA * ns = pC) is its load (0.001 pF) times 0.9 V.
set q 0.0
for {set k 1} {$k < 8} {incr k} {
    set q [expr {$q + 0.5 * ([lindex $currents $k] + [lindex $currents [expr {$k - 1}]]) * ([lindex $times $k] - [lindex $times [expr {$k - 1}]])}]
}
if {abs($q - 0.0009) > 0.0009 * 0.01} {
    error "first vector's charge: $q pC"
}
expect "driver waveform" [get_properties [get_sta_lib_pins -of [get_sta_lib_cells -of $ccs CKBUF_X1] A] .driver_waveform_rise] ramp_sharp
delete_sta_library $ccs
expect "only the NLDM library's tables left" \
    [llength [get_sta_lib_tables]] [llength [get_sta_lib_tables -of [get_sta_lib_arcs -of [get_sta_lib_cells -of sta_library:sta_tt_0p9v]]]]

# LVF and AOCV data (STA-014): sigma tables keep their base kind, with a
# statistic and sigma_type; ocv_derate groups of the library and of a cell.
set ocv [sta_read_liberty [file join $data liberty sta_tt_0p9v_ocv.lib]]
expect "ocv library" $ocv "sta_library:sta_tt_0p9v_ocv"
expect "library groups" [get_properties $ocv .ocv_derates.name] {aocv_default aocv_slow lvf_distance}
expect "defaults" [list [get_properties $ocv .default_ocv_derate_group] [get_properties $ocv .default_ocv_derate_distance_group]] \
    {aocv_default lvf_distance}
expect "four groups in all" [llength [get_sta_lib_ocv_derates]] 4
set ocv_inv2 [get_sta_lib_cells -of $ocv INV_X2]
expect "a cell's own group" [get_properties $ocv_inv2 .ocv_derates.name] aocv_local
expect "which it names" [get_properties $ocv_inv2 .ocv_derate_group] aocv_local
expect "factor types" [lsort [get_properties [get_sta_lib_ocv_derates -of $ocv_inv2] .tables.derate_type]] {EARLY LATE}
set ocv_arc [lindex [get_sta_lib_arcs -of [get_sta_lib_cells -of $ocv INV_X1]] 0]
set sigma_fall [get_sta_lib_tables -of $ocv_arc -filter {.statistic == SIGMA && .kind == CELL_FALL}]
expect "early and late sigma" [lsort [get_properties $sigma_fall .sigma_type]] {EARLY LATE}
expect "nominal tables unchanged" [llength [get_sta_lib_tables -of $ocv_arc -filter {.statistic == NOMINAL}]] 4
set mux_s [get_sta_lib_arcs -of [get_sta_lib_cells -of $ocv MUX2_X1] -filter {.from_pin.name == S}]
expect "arc depth" [get_properties $mux_s .ocv_arc_depth] 0.5
expect "cell depth" [get_properties [get_sta_lib_cells -of $ocv AOI21_X1] .ocv_arc_depth] 2
delete_sta_library $ocv
expect "groups deleted with it" [get_sta_lib_ocv_derates] ""

# Noise data (STA-015): CCS noise stages of pins and arcs, with their tables,
# referenced CCS noise, and the legacy noise data.
set noise [sta_read_liberty [file join $data liberty sta_tt_0p9v_noise.lib]]
set noise_inv [get_sta_lib_cells -of $noise INV_X1]
set noise_a [get_sta_lib_pins -of $noise_inv A]
set first [get_sta_lib_ccsn_stages -of $noise_a]
expect "a first stage per input pin" [get_properties $first .kind] FIRST_STAGE
expect "stage attributes" [list [get_properties $first .is_inverting] [get_properties $first .stage_type]] {1 BOTH}
expect "stage tables" [lsort [get_properties $first .tables.kind]] \
    {DC_CURRENT OUTPUT_VOLTAGE_FALL OUTPUT_VOLTAGE_RISE PROPAGATED_NOISE_HIGH PROPAGATED_NOISE_LOW}
set dc [get_sta_lib_tables -of $first -filter {.kind == DC_CURRENT}]
expect "dc_current axes" [list [get_properties $dc .variable_1] [get_properties $dc .variable_2]] {INPUT_VOLTAGE OUTPUT_VOLTAGE}
set pn [get_sta_lib_tables -of $first -filter {.kind == PROPAGATED_NOISE_LOW}]
expect "propagated noise grid" [llength [get_properties $pn .vector_offsets]] 9
expect "every stage of the library" [llength [get_sta_lib_ccsn_stages -filter {.kind == LAST_STAGE}]] 18
set xor_a [get_sta_lib_arcs -of [get_sta_lib_cells -of $noise XOR2_X1] -filter {.from_pin.name == A}]
expect "timing-level stages" [lsort [get_properties $xor_a .ccsn_stages.when]] {!B B}
set nand_b [get_sta_lib_arcs -of [get_sta_lib_cells -of $noise NAND2_X1] -filter {.from_pin.name == B}]
expect "propagating CCBs" [get_properties $nand_b .propagating_ccbs] {NAND2_X1_B NAND2_X1_Z}
expect "input CCB" [get_properties [get_sta_lib_ccsn_stages -filter {.kind == INPUT_CCB && .name == NAND2_X1_B}] .related_ccb_node] n_b
set noise_arc [get_sta_lib_arcs -of $noise_inv]
expect "noise immunity" [llength [get_sta_lib_tables -of $noise_arc -filter {.kind =~ NOISE_IMMUNITY_*}]] 4
expect "steady-state resistance (kohm)" [get_properties $noise_arc .steady_state_resistance_high] 1.2
expect "tied off" [get_properties [get_sta_lib_arcs -of [get_sta_lib_cells -of $noise TIELO_X1]] .tied_off] 1
expect "hyperbolic noise" [llength [get_properties $noise_a .hyperbolic_noise_low]] 3
delete_sta_library $noise
expect "stages deleted with it" [get_sta_lib_ccsn_stages] ""

# Multi-voltage attributes (STA-016): voltage_map, pg_pin types and voltages,
# level shifter and isolation cells, and each pin's rails.
set mv [sta_read_liberty [file join $data liberty sta_tt_0p9v_mv.lib]]
expect "voltage map" [lsort [get_properties $mv .voltages.name]] {VDD VDDB VDDL VNW VPW VSS}
expect "VDDL" [get_properties [get_sta_lib_voltages -of $mv VDDL] .voltage] 0.7
set ls [get_sta_lib_cells -of $mv LSLH_MV_X1]
expect "level shifter" [list [get_properties $ls .is_level_shifter] [get_properties $ls .level_shifter_type]] {1 LH}
expect "voltage range" [get_properties $ls .input_voltage_range] {0.6 0.8}
expect "pg types" [lsort [get_properties [get_sta_lib_pg_pins -of $ls] .pg_type]] {PRIMARY_GROUND PRIMARY_POWER PRIMARY_POWER}
set ls_a [get_sta_lib_pins -of $ls A]
expect "input rail" [get_properties $ls_a .power_pin.name] VDDL
expect "its voltage" [get_properties $ls_a .power_pin.voltage] 0.7
expect "output rail" [get_properties [get_sta_lib_pins -of $ls Z] .power_pin.voltage] 0.9
expect "level shifters" [lsort [get_properties [get_sta_lib_cells -of $mv -filter {.is_level_shifter == 1}] .name]] \
    {LSHL_MV_X1 LSLHEN_MV_X1 LSLH_MV_X1 LSLH_X1}
expect "isolation enable" [get_properties [get_sta_lib_pins -of [get_sta_lib_cells -of $mv ISO_MV_X1] -filter {.isolation_cell_enable_pin == 1}] .name] ISO
expect "retention pins" [lsort [get_properties [get_sta_lib_pins -of [get_sta_lib_cells -of $mv RDFF_MV_X1] -filter {.retention_pin_class != NONE}] .name]] {RESTORE SAVE}
expect "bias pins" [get_properties [get_sta_lib_pins -of [get_sta_lib_cells -of $mv INVBB_MV_X1] A] .related_bias_pins] {VNW VPW}
delete_sta_library $mv
expect "voltages deleted with it" [get_sta_lib_voltages -filter {.name == VDDL}] ""
