# STA-005: every test design reads with the synthetic library's cells.v
# through read_verilog -netlist and links, with every instance resolved; and
# the generator still writes exactly the committed library files.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
set cells_v [file join $data liberty cells.v]

# The cells cells.v defines.
set cells {}
set f [open $cells_v r]
foreach line [split [read $f] "\n"] {
    if {[regexp {^module (\S+) } $line -> name]} {
        lappend cells $name
    }
}
close $f
expect "cell count" [llength $cells] 20

# Leaf cell instances under a design, every occurrence counted (the walk
# follows each instance's design, so a module instantiated twice counts
# twice). Fails on an unresolved instance.
proc leaf_count {design} {
    global cells
    # Instance tokens resolve within the current schematic: read every
    # instance's design first, then recurse.
    set schematic [get_schematics -of $design]
    current_schematic $schematic
    set refs {}
    foreach inst [get_instances -of $schematic] {
        set ref [get_properties $inst .reference_design]
        if {$ref eq ""} {
            error "$design: instance $inst ([get_properties $inst .reference_name]) is unresolved"
        }
        lappend refs $ref
    }
    set count 0
    foreach ref $refs {
        if {[get_properties $ref .name] in $cells} {
            incr count
        } else {
            incr count [leaf_count $ref]
        }
    }
    return $count
}

# Design -> leaf cell instances, counted by hand from tests/data/verilog.
set designs {
    chain 4
    reg2reg 7
    multiclock 8
    latchy 8
    gated 6
    tristate 3
    hier 7
    mv 6
    loop 3
}
foreach {design leaves} $designs {
    set verilog [file join $data verilog $design.v]
    if {![file exists [file join $data sdc $design.sdc]]} {
        error "$design has no SDC"
    }
    expect "read_verilog $design" [read_verilog -netlist -library d_$design $cells_v $verilog] 0
    link
    expect "$design leaf instances" [leaf_count design:$design] $leaves
    delete_library library:d_$design
}

# The generator is deterministic: running it again reproduces the committed
# files byte for byte. Skipped (with a note) where python3 isn't installed.
if {[auto_execok python3] ne ""} {
    set out [file join [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}] "sta_[pid]_liberty"]
    file mkdir $out
    exec python3 [file join $data .. gen gen_liberty.py] --out $out
    foreach generated [lsort [glob -directory $out *]] {
        set committed [file join $data liberty [file tail $generated]]
        set a [open $generated r]; set b [open $committed r]
        set same [expr {[read $a] eq [read $b]}]
        close $a; close $b
        if {!$same} {
            file delete -force $out
            error "[file tail $generated] differs from the generator's output: run tests/gen/gen_liberty.py and commit the result"
        }
    }
    file delete -force $out
} else {
    puts "python3 not found: skipping the generator determinism check"
}
puts "sta designs Tcl test passed"
