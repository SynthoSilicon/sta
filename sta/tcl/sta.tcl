# sta's user-facing commands, sourced by le_shell after Layout Engine's own
# procs. Each proc parses its flags, calls a SWIG command (tcl/sta_tcl_*.cpp)
# and raises Tcl errors; register_command_help right after it gives it
# `help`, `man`, completion and all-or-nothing rollback (§4.9).

proc sta_reset {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_reset \[-help\] - Discards all timing state and starts an empty timing engine"
    }
    if {[llength $args] != 0} {
        error "sta_reset: unexpected arguments: $args"
    }
    sta_reset_cmd
    return
}
register_command_help sta_reset \
    "sta_reset \[-help\]" \
    "Discards the session's timing engine (compiled inputs, timing results and caches) and starts an empty one. Database objects are not changed." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

namespace eval sta {}

# Raises the error a SWIG command recorded when it returned non-zero.
proc sta::_check {command status} {
    if {$status != 0} {
        error "$command: [sta_last_error_cmd]"
    }
}

proc sta_suppress_message {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_suppress_message \[-help\] ids - Stops printing the messages with these ids; they are still counted"
    }
    if {[llength $args] != 1} {
        error "sta_suppress_message: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_suppress_message [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_suppress_message [sta_suppress_message_cmd $id] }
    return
}
register_command_help sta_suppress_message \
    "sta_suppress_message \[-help\] ids" \
    "Stops printing the messages with these ids (STA-<AREA>-<nnn>). They are still counted in sta_report_messages." \
    {
        {<ids> {type str required 1 description {A list of message ids}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_unsuppress_message {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_unsuppress_message \[-help\] ids - Prints the messages with these ids again"
    }
    if {[llength $args] != 1} {
        error "sta_unsuppress_message: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_unsuppress_message [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_unsuppress_message [sta_unsuppress_message_cmd $id] }
    return
}
register_command_help sta_unsuppress_message \
    "sta_unsuppress_message \[-help\] ids" \
    "Prints the messages with these ids again, after sta_suppress_message." \
    {
        {<ids> {type str required 1 description {A list of message ids}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_message_limit {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_message_limit \[-help\] \[-id id\] limit - Sets how many times a message is printed before it is only counted"
    }
    set id ""
    set rest {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        if {$arg eq "-id"} {
            if {[incr i] >= [llength $args]} { error "sta_set_message_limit: -id needs a value" }
            set id [lindex $args $i]
        } elseif {[string match -* $arg] && ![string is integer -strict $arg]} {
            error "sta_set_message_limit: unknown option $arg"
        } else {
            lappend rest $arg
        }
    }
    if {[llength $rest] != 1 || ![string is integer -strict [lindex $rest 0]]} {
        error "sta_set_message_limit: expected one integer limit"
    }
    sta::_check sta_set_message_limit [sta_set_message_limit_cmd $id [lindex $rest 0]]
    return
}
register_command_help sta_set_message_limit \
    "sta_set_message_limit \[-help\] \[-id id\] limit" \
    "Sets how many times a message is printed before further ones are only counted: for one id with -id, else for every id without its own limit (default 100)." \
    {
        {-id {type str required 0 description {The message id the limit is for}}}
        {<limit> {type int required 1 description {How many to print (0 or more)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_report_messages {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_report_messages \[-help\] - Prints how many times each message id occurred"
    }
    if {[llength $args] != 0} {
        error "sta_report_messages: unexpected arguments: $args"
    }
    puts -nonewline [sta_report_messages_cmd]
    return
}
register_command_help sta_report_messages \
    "sta_report_messages \[-help\]" \
    "Prints each message id that has occurred: its severity, how many times it occurred and was printed, and its first text." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_option {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_option \[-help\] option value - Sets an analysis option (a field of sta_analysis:sta)"
    }
    if {[llength $args] != 2} {
        error "sta_set_option: expected an option and its value"
    }
    lassign $args name value
    sta::_check sta_set_option [sta_set_option_cmd $name $value]
    return
}
register_command_help sta_set_option \
    "sta_set_option \[-help\] option value" \
    "Sets an analysis option: a field of the one StaAnalysis object, sta_analysis:sta, which the first call makes. Options are saved with the design and undoable. Read them with report_properties sta_analysis:sta. Docs: COMMANDS.md lists every option, its default and its values." \
    {
        {<option> {type str required 1 description {The option's name, such as si_enabled}}}
        {<value> {type str required 1 description {Its value: true/false, a number, a choice in lower case, or a time in user units}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Prints the message lines STA kept while a command ran (MessageLog).
proc sta::_print_messages {} {
    puts -nonewline [sta_take_output_cmd]
}

proc sta_read_liberty {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_read_liberty \[-help\] \[-corner corner \[-min|-max\]\] \[-skip kinds\] \[-verbose\] files... - Reads Liberty libraries"
    }
    set corner ""
    set field library_names
    set skip {}
    set verbose 0
    set files {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        if {$arg eq "-skip"} {
            if {$i + 1 >= [llength $args]} {
                error "sta_read_liberty: -skip needs a list of kinds (ccs, noise, lvf)"
            }
            set skip [lindex $args [incr i]]
        } elseif {$arg eq "-corner"} {
            if {$i + 1 >= [llength $args]} {
                error "sta_read_liberty: -corner needs a corner name"
            }
            set corner [lindex $args [incr i]]
            regsub {^sta_corner:} $corner {} corner
        } elseif {$arg eq "-min"} {
            set field early_library_names
        } elseif {$arg eq "-max"} {
            set field late_library_names
        } elseif {$arg eq "-verbose"} {
            set verbose 1
        } elseif {[string match -* $arg] && ![file exists $arg]} {
            error "sta_read_liberty: unknown option $arg"
        } else {
            lappend files $arg
        }
    }
    if {[llength $files] == 0} {
        error "sta_read_liberty: expected one or more Liberty files"
    }
    if {$field ne "library_names" && $corner eq ""} {
        error "sta_read_liberty: -min and -max need -corner"
    }
    if {$corner ne "" && [catch {get_properties sta_corner:$corner .$field} names]} {
        error "sta_read_liberty: \[STA-SCN-007\] there is no corner $corner"
    }
    set status [sta_read_liberty_cmd $files $skip $verbose]
    sta::_print_messages
    sta::_check sta_read_liberty $status
    set libraries [sta_last_result_cmd]
    if {$corner ne ""} {
        foreach library $libraries {
            set name [get_properties $library .name]
            if {[lsearch -exact $names $name] < 0} {
                lappend names $name
            }
        }
        update_sta_corner sta_corner:$corner -$field $names
    }
    return $libraries
}
register_command_help sta_read_liberty \
    "sta_read_liberty \[-help\] \[-corner corner \[-min|-max\]\] \[-skip kinds\] \[-verbose\] files..." \
    "Reads Liberty libraries (.lib, or .lib.gz) into StaLibrary objects and their cells, pins, arcs and tables, and returns their sta_library tokens in file order. Files are parsed in parallel (max_concurrency threads), one per thread; the result doesn't depend on the thread count. Every file is read before anything is made, so an error in one reads none. A library whose name is already loaded replaces the loaded one (warning STA-LIB-017). Libraries are read again each session: they aren't saved with the design or undoable; delete_sta_library removes one. Browse them with get_sta_lib_cells, get_sta_lib_pins and get_properties, or sta_report_lib. Docs: OBJECTS.md." \
    {
        {<files> {type str required 1 description {Liberty files}}}
        {-corner {type str required 0 description {A corner whose library_names the libraries read are added to (STA-SCN-007 if it doesn't exist)}}}
        {-min {type flag required 0 description {With -corner: add them to its early_library_names instead}}}
        {-max {type flag required 0 description {With -corner: add them to its late_library_names instead}}}
        {-skip {type str required 0 description {Data to leave out, to save memory: a list of ccs (output current, receiver capacitance, driver waveforms), noise (CCS noise and legacy noise data) and lvf (LVF statistical tables); StaLibrary.skipped lists them}}}
        {-verbose {type flag required 0 description {Report each attribute STA doesn't model, per library, with how often it occurs (info STA-LIB-018)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_link {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_link \[-help\] \[-top design\] \[-allow_black_boxes\] - Links the design to be timed"
    }
    set top ""
    set allow 0
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        switch -- $arg {
            -top {
                if {$i + 1 >= [llength $args]} {
                    error "sta_link: -top needs a design"
                }
                set top [lindex $args [incr i]]
            }
            -allow_black_boxes { set allow 1 }
            default { error "sta_link: unexpected argument $arg" }
        }
    }
    set status [sta_link_cmd $top $allow]
    sta::_print_messages
    sta::_check sta_link $status
    return [sta_last_result_cmd]
}
register_command_help sta_link \
    "sta_link \[-help\] \[-top design\] \[-allow_black_boxes\]" \
    "Flattens the design to be timed and binds each leaf instance to a Liberty cell by name (the first library read wins), and returns its design token. The design needs a Schematic: read its Verilog netlist first. An instance whose design is a Liberty cell is a leaf, even if it has a stub Schematic; one whose design has a Schematic with instances is descended into; anything else is a black box (warning STA-LNK-003), whose pins get no timing arcs. Nets are merged across hierarchy and named after their highest-level segment. Reports unconnected inputs, nets with several drivers that aren't all three-state, nets with no driver and pins the cell doesn't have (STA-LNK-004...008), then a summary (STA-LNK-010). -top and -allow_black_boxes are saved with the design (StaAnalysis's top and link_allow_black_boxes): later timing commands relink by themselves when the netlist, libraries or these change. Docs: COMMANDS.md." \
    {
        {-top {type str required 0 description {The design to time (design:NAME); default: the current Layout's design, else the current Schematic's}}}
        {-allow_black_boxes {type flag required 0 description {Time around placeholder instances (no design) as black boxes instead of failing (STA-LNK-002)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# SDC (plan §5.4.1): each mode's SDC runs in its own interpreter, where
# every SDC command is an alias of ::sta::_sdc_dispatch, so LE's own
# commands (get_nets, get_pins, ...) in this interpreter are untouched.
namespace eval ::sta {
    variable _sdc_continue 0
    variable _sdc_echo 0
}

# The interpreter of a mode's SDC, made on first use.
proc ::sta::_sdc_interp {mode} {
    set child [list sta_sdc_$mode]
    if {![interp exists $child]} {
        interp create $child
        foreach name [sta_sdc_command_names_cmd] {
            interp alias $child $name {} ::sta::_sdc_dispatch $mode $child $name
        }
        # An unknown command goes through the table too: an error, or with
        # -continue_on_error a warning.
        interp alias $child unknown {} ::sta::_sdc_dispatch $mode $child
        # Collections are Tcl lists of tokens (plan §4.9).
        interp eval $child {
            proc sizeof_collection {collection} { llength $collection }
            proc foreach_in_collection {var collection body} {
                uplevel 1 [list foreach $var $collection $body]
            }
            proc add_to_collection {args} {
                set unique [expr {[lindex $args 0] eq "-unique"}]
                if {$unique} { set args [lrange $args 1 end] }
                if {[llength $args] != 2} {
                    error "add_to_collection ?-unique? collection objects"
                }
                set out [concat [lindex $args 0] [lindex $args 1]]
                if {$unique} {
                    set seen [dict create]
                    set kept {}
                    foreach item $out {
                        if {![dict exists $seen $item]} {
                            dict set seen $item 1
                            lappend kept $item
                        }
                    }
                    set out $kept
                }
                return $out
            }
            proc remove_from_collection {collection objects} {
                set out {}
                foreach item $collection {
                    if {[lsearch -exact $objects $item] < 0} { lappend out $item }
                }
                return $out
            }
            proc copy_collection {collection} { return $collection }
            proc index_collection {collection index} { lindex $collection $index }
        }
    }
    return $child
}

# file:line of the command running in `child`: its innermost frame from a file.
proc ::sta::_sdc_source {child} {
    set depth [interp eval $child {info frame}]
    for {set level $depth} {$level > 0} {incr level -1} {
        set frame [interp eval $child [list info frame $level]]
        if {[dict exists $frame file] && [dict exists $frame line]} {
            return "[dict get $frame file]:[dict get $frame line]"
        }
    }
    return ""
}

proc ::sta::_sdc_dispatch {mode child name args} {
    variable _sdc_continue
    variable _sdc_echo
    set source [::sta::_sdc_source $child]
    set command [list $name {*}$args]
    if {$_sdc_echo} {
        puts $command
    }
    set version [interp eval $child {if {[info exists ::sdc_version]} {set ::sdc_version}}]
    set status [sta_sdc_exec_cmd $mode $source $version $_sdc_continue $command]
    sta::_print_messages
    if {$status != 0} {
        set message [sta_last_error_cmd]
        if {$source ne ""} {
            set message "$source: $message"
        }
        error $message
    }
    return [sta_last_result_cmd]
}

# Runs `script` in a mode's interpreter with the given flags; returns
# {code result options}.
proc ::sta::_sdc_run {mode script continue echo} {
    variable _sdc_continue
    variable _sdc_echo
    sta::_check sdc [sta_sdc_begin_cmd $mode]
    set child [::sta::_sdc_interp $mode]
    set saved [list $_sdc_continue $_sdc_echo]
    set _sdc_continue $continue
    set _sdc_echo $echo
    set code [catch {interp eval $child $script} result options]
    lassign $saved _sdc_continue _sdc_echo
    sta::_print_messages
    return [list $code $result $options]
}

proc sta_read_sdc {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_read_sdc \[-help\] \[-mode mode\] \[-echo\] \[-continue_on_error\] file - Reads an SDC file into a mode"
    }
    set mode default
    set echo 0
    set continue 0
    set files {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        switch -- $arg {
            -mode {
                if {$i + 1 >= [llength $args]} {
                    error "sta_read_sdc: -mode needs a mode name"
                }
                set mode [lindex $args [incr i]]
            }
            -echo { set echo 1 }
            -continue_on_error { set continue 1 }
            default {
                if {[string match -* $arg] && ![file exists $arg]} {
                    error "sta_read_sdc: unknown option $arg"
                }
                lappend files $arg
            }
        }
    }
    if {[llength $files] != 1} {
        error "sta_read_sdc: expected one SDC file"
    }
    set file [lindex $files 0]
    if {![file readable $file]} {
        error "\[STA-SDC-019\] sta_read_sdc: can't read $file"
    }
    # A .gz file is decompressed first, to a scratch file sourced in its place.
    set path $file
    set scratch ""
    if {[string match *.gz $file]} {
        set dir [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}]
        set scratch [file join $dir "sta_sdc_[pid]_[clock clicks].sdc"]
        set in [open $file rb]
        zlib push gunzip $in
        set out [open $scratch wb]
        fcopy $in $out
        close $in
        close $out
        set path $scratch
    }
    set script "unset -nocomplain ::sdc_version\nsource [list $path]"
    lassign [::sta::_sdc_run $mode $script $continue $echo] code result options
    if {$scratch ne ""} {
        file delete $scratch
    }
    if {$code} {
        # Name the file and line: a failed SDC command already has them; a Tcl
        # error has them in its error info.
        if {![string match "$path:*" $result] && [regexp {\(file "[^"]*" line (\d+)\)} [dict get $options -errorinfo] -> line]} {
            set result "$file:$line: $result"
        }
        if {$scratch ne ""} {
            set result [string map [list $scratch $file] $result]
        }
        error "\[STA-SDC-016\] sta_read_sdc: $result"
    }
    set child [::sta::_sdc_interp $mode]
    set version [interp eval $child {if {[info exists ::sdc_version]} {set ::sdc_version}}]
    sta::_check sta_read_sdc [sta_sdc_end_cmd $mode [file normalize $file] $version]
    sta::_print_messages
    return
}
register_command_help sta_read_sdc \
    "sta_read_sdc \[-help\] \[-mode mode\] \[-echo\] \[-continue_on_error\] file" \
    "Reads an SDC file (or .sdc.gz) into a mode's constraints, making the mode (default: default) if it doesn't exist. The file runs in the mode's own Tcl interpreter, so variables, loops, procs and source work, and LE's own commands are untouched. The whole file is one undo step, and all or nothing: on an error, reported with its file and line, nothing it did is kept. Synthesis-only commands are accepted and ignored (STA-SDC-020). The design is linked first (sta_link), for object queries. Docs: COMMANDS.md." \
    {
        {<file> {type file required 1 description {The SDC file}}}
        {-mode {type str required 0 description {The mode to read into (default: default)}}}
        {-echo {type flag required 0 description {Print each SDC command as it runs}}}
        {-continue_on_error {type flag required 0 description {Report a failing command (STA-SDC-017) and go on, keeping the rest}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_sdc_eval {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_sdc_eval \[-help\] \[-mode mode\] script - Runs SDC commands in a mode"
    }
    set mode default
    set rest {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        if {$arg eq "-mode"} {
            if {$i + 1 >= [llength $args]} {
                error "sta_sdc_eval: -mode needs a mode name"
            }
            set mode [lindex $args [incr i]]
        } else {
            lappend rest $arg
        }
    }
    if {[llength $rest] != 1} {
        error "sta_sdc_eval: expected one script"
    }
    lassign [::sta::_sdc_run $mode [lindex $rest 0] 0 0] code result options
    if {$code} {
        error $result
    }
    return $result
}
register_command_help sta_sdc_eval \
    "sta_sdc_eval \[-help\] \[-mode mode\] script" \
    "Runs a script of SDC commands in a mode's interpreter (making the mode, default: default, if needed) and returns its result: one undo step, all or nothing. Variables and procs it defines stay in that interpreter for later sta_sdc_eval and sta_read_sdc calls. Docs: COMMANDS.md." \
    {
        {<script> {type str required 1 description {SDC commands, as Tcl}}}
        {-mode {type str required 0 description {The mode (default: default)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_write_sdc {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_write_sdc \[-help\] \[-mode mode\] file - Writes a mode's constraints as SDC 2.2"
    }
    set mode default
    set rest {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        if {$arg eq "-mode"} {
            if {$i + 1 >= [llength $args]} {
                error "sta_write_sdc: -mode needs a mode name"
            }
            set mode [lindex $args [incr i]]
        } else {
            lappend rest $arg
        }
    }
    if {[llength $rest] != 1} {
        error "sta_write_sdc: expected one file"
    }
    sta::_check sta_write_sdc [sta_write_sdc_cmd $mode [file normalize [lindex $rest 0]]]
    return [sta_last_result_cmd]
}
register_command_help sta_write_sdc \
    "sta_write_sdc \[-help\] \[-mode mode\] file" \
    "Writes a mode's constraint objects (default mode: default) as canonical SDC 2.2, in the order they were made, with their current values: sta_read_sdc reads it back to the same constraints. Docs: COMMANDS.md." \
    {
        {<file> {type str required 1 description {The SDC file to write}}}
        {-mode {type str required 0 description {The mode (default: default)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_active_scenarios {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_active_scenarios \[-help\] scenarios - Sets which scenarios are timed"
    }
    if {[llength $args] != 1} {
        error "sta_set_active_scenarios: expected one list of scenarios"
    }
    sta::_check sta_set_active_scenarios [sta_set_active_scenarios_cmd [lindex $args 0]]
    return ""
}
register_command_help sta_set_active_scenarios \
    "sta_set_active_scenarios \[-help\] scenarios" \
    "Makes exactly the scenarios listed active (timed by sta_update_timing) and the others inactive, as one undo step. With no scenario defined, makes the default one first. Docs: COMMANDS.md." \
    {
        {<scenarios> {type str required 1 description {A list of scenario names or sta_scenario tokens}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_report_scenarios {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_report_scenarios \[-help\] - Prints the scenarios and corners"
    }
    if {[llength $args] != 0} {
        error "sta_report_scenarios: takes no arguments"
    }
    sta::_check sta_report_scenarios [sta_report_scenarios_cmd]
    puts -nonewline [sta_last_result_cmd]
    return ""
}
register_command_help sta_report_scenarios \
    "sta_report_scenarios \[-help\]" \
    "Prints each scenario (mode, corner, whether it is active, its analyses), then each corner's libraries and PVT. Docs: COMMANDS.md." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_report_lib {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_report_lib \[-help\] \[-cells pattern\] \[-unsupported\] library - Prints a summary of a library"
    }
    set cells ""
    set unsupported 0
    set rest {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        switch -- $arg {
            -cells {
                if {$i + 1 >= [llength $args]} {
                    error "sta_report_lib: -cells needs a pattern"
                }
                set cells [lindex $args [incr i]]
            }
            -unsupported { set unsupported 1 }
            default {
                if {[string match -* $arg]} {
                    error "sta_report_lib: unknown option $arg"
                }
                lappend rest $arg
            }
        }
    }
    if {[llength $rest] != 1} {
        error "sta_report_lib: expected one library"
    }
    sta::_check sta_report_lib [sta_report_lib_cmd [lindex $rest 0] $cells $unsupported]
    puts -nonewline [sta_last_result_cmd]
    return
}
register_command_help sta_report_lib \
    "sta_report_lib \[-help\] \[-cells pattern\] \[-unsupported\] library" \
    "Prints a summary of a loaded library: its file, units, nominal conditions, thresholds and supplies; how many cells, pins, arcs and tables it has and its CCS, LVF, AOCV and noise data; what was skipped when it was read; and how many attributes STA doesn't model. Values are in SI units, named as printed. Docs: COMMANDS.md." \
    {
        {<library> {type str required 1 description {The library, as sta_library:NAME}}}
        {-cells {type str required 0 description {Also list the cells whose names match this pattern (a glob), one row each: area, pins, arcs and kind}}}
        {-unsupported {type flag required 0 description {Also list each attribute STA doesn't model and how often it occurs}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
