# How SKY130's libraries interpolate between their voltages (STA-134), against what
# tools/research/res05_voltage_interpolation.py finds with a program of its own from other
# files (plan §9.2). It runs only where STA_PDK_DIR has what tools/fetch_pdk.sh sky130 puts
# there.
#
# Capacitances are within 1 % (points) of the script's, not the same: it also compares each
# pin's `capacitance`, which STA uses only for a pin without one for rising and falling.

if {![info exists env(STA_PDK_DIR)]} {
    puts "skipped: STA_PDK_DIR isn't set"
    exit 0
}
set directory [file join $env(STA_PDK_DIR) sky130 sky130A libs.ref sky130_fd_sc_hd lib]
if {![file exists $directory]} {
    puts "skipped: there is no $directory"
    exit 0
}

set prefix sky130_fd_sc_hd__
set cells {}
foreach cell {inv_1 inv_4 inv_16 clkinv_2 buf_1 buf_8 clkbuf_1 clkbuf_16 nand2_1 nand2_4 nand4_1 nor2_1 nor4_1 and2_1 or4_1 a21oi_1 o21ai_1 a2111o_1 o2bb2a_1
              xor2_1 xnor2_1 mux2_1 mux4_1 maj3_1 fa_1 ha_1 ebufn_1 dlygate4sd3_1 dfxtp_1 dfrtp_1 dfbbp_1 dlxtp_1 sdfxtp_1 dlrtp_1} {
    lappend cells $prefix$cell
}
foreach corner {ss_n40C_1v28 ss_n40C_1v35 ss_n40C_1v40 ss_n40C_1v44 ss_n40C_1v60 ss_n40C_1v76 ff_n40C_1v56 ff_n40C_1v65 ff_n40C_1v76 ff_n40C_1v95} {
    liberty_read [file join $directory $prefix$corner.lib]
}

# Libraries, method, then what the median error and that of 95 % are: of delays, transition
# times and capacitances in %, and of constraints in ps.
set wrong {}
foreach {libraries method delay slew capacitance constraint} {
    {ss_n40C_1v28 ss_n40C_1v35 ss_n40C_1v40} LOG {2.133 3.476} {2.342 5.357} {0.4093 2.212} {73.55 201.0}
    {ss_n40C_1v35 ss_n40C_1v40 ss_n40C_1v44} LOG {0.9897 3.872} {1.091 3.965} {0.5390 2.196} {37.03 172.3}
    {ss_n40C_1v40 ss_n40C_1v44 ss_n40C_1v60} LOG {1.952 3.171} {2.326 5.439} {0.6327 3.200} {47.93 216.0}
    {ss_n40C_1v44 ss_n40C_1v60 ss_n40C_1v76} LOG {5.721 9.928} {5.853 9.583} {1.173 2.517} {83.31 288.1}
    {ff_n40C_1v56 ff_n40C_1v65 ff_n40C_1v76} LOG {0.8698 2.127} {1.041 1.911} {0.1347 0.6340} {2.930 10.62}
    {ff_n40C_1v65 ff_n40C_1v76 ff_n40C_1v95} LOG {1.466 4.668} {1.529 2.758} {0.2142 0.9229} {5.208 19.86}
} {
    set names {}
    foreach library $libraries { lappend names $prefix$library }
    set model [sta_analyze_voltage_scaling -libraries $names -cells $cells]
    if {[get_properties $model .method] ne $method} { lappend wrong "$libraries: [get_properties $model .method]" }
    foreach {quantity scale expected near} [list delay 100 $delay 0.05 slew 100 $slew 0.05 capacitance 100 $capacitance 1 constraint 1000 $constraint 1] {
        foreach statistic {median p95} value $expected {
            set found [expr {$scale * [get_properties $model .${quantity}_$statistic]}]
            puts [format "%-42s %-12s %-6s %8.4g (the script's: %.4g)" $libraries $quantity $statistic $found $value]
            if {abs($found - $value) > $near} { lappend wrong "$libraries: $quantity $statistic is $found instead of $value" }
        }
    }
}
if {[llength $wrong]} { error [join $wrong \n] }
