# RES-10, what finer crosstalk analysis could give: a routed design's slacks with crosstalk worked out in several ways.
#
#   RES10_LIBERTY=<library> RES10_DESIGN=<directory with 6_final.v, .sdc and .spef> le_shell res10_crosstalk.tcl
#
# Prints for each way and check the worst slack, the total of the negative ones, how much slack each endpoint
# loses to crosstalk on average and at most, and how long timing took.

source [file join [file dirname [info script]] res10_read.tcl]

# Each endpoint's worst slack in ps.
proc slacks {check} {
    set found {}
    set run [sta_run -check $check -count 1000000 -per_endpoint 1]
    foreach path [get_properties $run .paths] {
        dict set found [get_properties $path .end],[get_properties $path .group] [expr {1000 * [get_properties $path .slack]}]
    }
    delete_sta_snapshot $run
    return $found
}

set defaults {crosstalk true crosstalk_passes 2 crosstalk_min_share 0.03 crosstalk_max_neighbours 10 crosstalk_any_time false}
set ways {
    "without" {crosstalk false}
    "as it is" {}
    "at any time" {crosstalk_any_time true}
    "1 pass" {crosstalk_passes 1}
    "5 passes" {crosstalk_passes 5}
    "share 0.1" {crosstalk_min_share 0.1}
    "share 0.01" {crosstalk_min_share 0.01 crosstalk_max_neighbours 1000}
    "every neighbour" {crosstalk_min_share 0 crosstalk_max_neighbours 1000}
    "3 neighbours" {crosstalk_max_neighbours 3}
    "clocks quiet" {}
}
foreach check {setup hold} {
    foreach {way options} $ways {
        foreach {name value} [concat $defaults $options] { sta_set_option $name $value }
        if {$way eq "clocks quiet"} {
            # The names that the router's clock tree has.
            set ignore [create_sta_crosstalk_ignore -scenario [lindex [get_sta_scenarios] 0] -nets [get_nets clk*] -neighbours [get_nets *]]
        }
        set took [lindex [time { set now [slacks $check] }] 0]
        if {$way eq "clocks quiet"} { delete_sta_crosstalk_ignore $ignore }
        if {$way eq "without"} { set before $now }
        set total 0
        set lost {}
        dict for {end slack} $now {
            if {$slack < 0} { set total [expr {$total + $slack}] }
            if {[dict exists $before $end]} { lappend lost [expr {[dict get $before $end] - $slack}] }
        }
        puts [format "RES10 %s %-6s %-16s worst %8.1f ps, negative %10.0f ps, lost: mean %6.1f, most %6.1f ps, %d endpoints, %.1f s" \
            $top $check $way [tcl::mathfunc::min {*}[dict values $now]] $total \
            [expr {[tcl::mathop::+ {*}$lost] / [llength $lost]}] [tcl::mathfunc::max {*}$lost] [dict size $now] [expr {$took / 1e6}]]
    }
}
exit
