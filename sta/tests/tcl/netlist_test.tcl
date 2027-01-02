# sta_bind (STA-020): linking the current design or -top, the saved link
# settings, black boxes and the errors. Any error fails it.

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

# How many times a message id occurred.
proc message_count {id} {
    if {[regexp "$id\\s+\\S+\\s+(\\d+)" [sta_message_counts_cmd] -> n]} {
        return $n
    }
    return 0
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]

expect_error "nothing to link" {*STA-LNK-001*} { sta_bind }
expect_error "bad -top" {*STA-LNK-001*-top*} { sta_bind -top design:nope }
expect_error "bad option" {*unexpected argument -fast*} { sta_bind -fast }

read_verilog -netlist -library d_hier [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog hier.v]
link
current_schematic [get_schematics -of design:hier]
expect "links the current design" [sta_bind] "design:hier"
expect "summary" [message_count STA-LNK-010] 1
expect "no STA object for the defaults" [get_sta_analyses] ""

# -top and -allow_black_boxes are saved; linking without them clears them.
expect "-top" [sta_bind -top design:mid -allow_black_boxes] "design:mid"
expect "top saved" [get_properties sta_analysis:sta .top] "design:mid"
expect "black boxes saved" [string is true -strict [get_properties sta_analysis:sta .link_allow_black_boxes]] 1
undo
expect "undo restores" [get_sta_analyses] ""
expect "-top again" [sta_bind -top design:mid] "design:mid"
expect "back to the current design" [sta_bind] "design:hier"
expect "top cleared" [get_properties sta_analysis:sta .top] ""

# A module with no body and no Liberty cell is a black box; an instance with
# no design is refused unless black boxes are allowed.
set tmp [file join [pwd] "sta_netlist_test_[pid].v"]
set f [open $tmp w]
puts $f "module macro (a, z);\n  input a;\n  output z;\nendmodule\nmodule bb (a, z);\n  input a;\n  output z;\n  wire w;\n  INV_X1 u1 (.A(a), .Z(w));\n  macro u_macro (.a(w), .z(z));\nendmodule"
puts $f "module gh (a, z);\n  input a;\n  output z;\n  wire w;\n  INV_X1 u1 (.A(a), .Z(w));\n  macro u_macro (.a(w), .z(z));\n  ghost u_ghost (.a(a));\nendmodule"
close $f
read_verilog -netlist -library d_bb [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] $tmp
file delete $tmp
link
current_schematic [get_schematics -of design:bb]
expect "black box design links" [sta_bind] "design:bb"
expect "black box warned" [message_count STA-LNK-003] 1
# gh instantiates an undefined module: a placeholder.
current_schematic [get_schematics -of design:gh]
expect_error "placeholder" {*STA-LNK-002*u_ghost*} { sta_bind }
expect "allowed" [sta_bind -allow_black_boxes] "design:gh"
expect "two black boxes" [message_count STA-LNK-003] 3
