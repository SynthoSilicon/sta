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

proc sta_mute {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_mute \[-help\] ids - Stops printing the messages with these ids; they are still counted"
    }
    if {[llength $args] != 1} {
        error "sta_mute: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_mute [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_mute [sta_mute_cmd $id] }
    return
}
register_command_help sta_mute \
    "sta_mute \[-help\] ids" \
    "Stops printing the messages with these ids (STA-<AREA>-<nnn>). They are still counted in sta_message_counts." \
    {
        {<ids> {type str required 1 description {A list of message ids}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_unmute {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_unmute \[-help\] ids - Prints the messages with these ids again"
    }
    if {[llength $args] != 1} {
        error "sta_unmute: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_unmute [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_unmute [sta_unmute_cmd $id] }
    return
}
register_command_help sta_unmute \
    "sta_unmute \[-help\] ids" \
    "Prints the messages with these ids again, after sta_mute." \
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

proc sta_message_counts {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_message_counts \[-help\] - Prints how many times each message id occurred"
    }
    if {[llength $args] != 0} {
        error "sta_message_counts: unexpected arguments: $args"
    }
    puts -nonewline [sta_message_counts_cmd]
    return
}
register_command_help sta_message_counts \
    "sta_message_counts \[-help\]" \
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
        {<option> {type str required 1 description {The option's name, such as crosstalk}}}
        {<value> {type str required 1 description {Its value: true/false, a number, a choice in lower case, or a time in user units}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Prints the message lines STA kept while a command ran (MessageLog).
proc sta::_print_messages {} {
    puts -nonewline [sta_take_output_cmd]
}

proc sta_bind {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_bind \[-help\] \[-top design\] \[-allow_black_boxes\] - Links the design to be timed"
    }
    set top ""
    set allow 0
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        switch -- $arg {
            -top {
                if {$i + 1 >= [llength $args]} {
                    error "sta_bind: -top needs a design"
                }
                set top [lindex $args [incr i]]
            }
            -allow_black_boxes { set allow 1 }
            default { error "sta_bind: unexpected argument $arg" }
        }
    }
    set status [sta_bind_cmd $top $allow]
    sta::_print_messages
    sta::_check sta_bind $status
    return [sta_last_result_cmd]
}
register_command_help sta_bind \
    "sta_bind \[-help\] \[-top design\] \[-allow_black_boxes\]" \
    "Flattens the design to be timed and binds each leaf instance to a Liberty cell by name (the first library read wins), and returns its design token. The design needs a Schematic: read its Verilog netlist first. An instance whose design is a Liberty cell is a leaf, even if it has a stub Schematic; one whose design has a Schematic with instances is descended into; anything else is a black box (warning STA-LNK-003), whose pins get no timing arcs. Nets are merged across hierarchy and named after their highest-level segment. Reports unconnected inputs, nets with several drivers that aren't all three-state, nets with no driver and pins the cell doesn't have (STA-LNK-004...008), then a summary (STA-LNK-010). -top and -allow_black_boxes are saved with the design (StaAnalysis's top and link_allow_black_boxes): later timing commands relink by themselves when the netlist, libraries or these change. Docs: COMMANDS.md." \
    {
        {-top {type str required 0 description {The design to time (design:NAME); default: the current Layout's design, else the current Schematic's}}}
        {-allow_black_boxes {type flag required 0 description {Time around placeholder instances (no design) as black boxes instead of failing (STA-LNK-002)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_supplies {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_supplies \[-help\] \[-cells patterns\] - Prints the power domains and supplies, or cells' power pins"
    }
    set status [sta_supplies_cmd $args]
    sta::_print_messages
    sta::_check sta_supplies $status
    puts -nonewline [sta_last_result_cmd]
    return
}
register_command_help sta_supplies \
    "sta_supplies \[-help\] \[-cells patterns\]" \
    "Prints what the power intent (read_upf) and the netlist's power connections say of supplies: each power domain with its cells and primary supply, and each supply with the power pins it feeds, the power switches that feed it, and its other names. With -cells, the supply of each power pin of those cells, and what said so. Links the design first when it has to. Docs: COMMANDS.md." \
    {
        {-cells {type list required 0 description {The cells whose power pins to list, by full name or glob pattern}}}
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
        # A command that isn't SDC's or Tcl's goes through the table too, for its error.
        interp alias $child unknown {} ::sta::_sdc_dispatch $mode $child
    }
    return $child
}

# file:line of the command running in `child`: its innermost frame from a file.
# Inside a proc, also the line outside any proc that led to it:
# "procs.sdc:4 (from top.sdc:12)".
proc ::sta::_sdc_source {child} {
    set depth [interp eval $child {info frame}]
    set source ""
    for {set level $depth} {$level > 0} {incr level -1} {
        set frame [interp eval $child [list info frame $level]]
        if {![dict exists $frame file] || ![dict exists $frame line]} {
            continue
        }
        set line "[dict get $frame file]:[dict get $frame line]"
        if {![dict exists $frame proc]} {
            return [expr {$source eq "" ? $line : "$source (from $line)"}]
        }
        if {$source eq ""} {
            set source $line
        }
    }
    return $source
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
    "Reads an SDC file (or .sdc.gz) into a mode's constraints, making the mode (default: default) if it doesn't exist. The file runs in the mode's own Tcl interpreter, so variables, loops, procs and source work, and LE's own commands are untouched. The whole file is one undo step, and all or nothing: on an error, reported with its file and line, nothing it did is kept. The file can use Tcl and SDC's commands and options, nothing else: any other command is an error (STA-SDC-001). The design is linked first (sta_bind), for object queries. Docs: COMMANDS.md." \
    {
        {<file> {type file required 1 description {The SDC file}}}
        {-mode {type str required 0 description {The mode to read into (default: default)}}}
        {-echo {type flag required 0 description {Print each SDC command as it runs}}}
        {-continue_on_error {type flag required 0 description {Report a failing SDC command (STA-SDC-017) and go on, keeping the rest; a command that isn't SDC's still stops the file}}}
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

proc sta_use_scenarios {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_use_scenarios \[-help\] scenarios - Sets which scenarios are timed"
    }
    if {[llength $args] != 1} {
        error "sta_use_scenarios: expected one list of scenarios"
    }
    sta::_check sta_use_scenarios [sta_use_scenarios_cmd [lindex $args 0]]
    return ""
}
register_command_help sta_use_scenarios \
    "sta_use_scenarios \[-help\] scenarios" \
    "Makes exactly the scenarios listed active (timed by sta_run) and the others inactive, as one undo step. With no scenario defined, makes the default one first. Docs: COMMANDS.md." \
    {
        {<scenarios> {type str required 1 description {A list of scenario names or sta_scenario tokens}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_show_scenarios {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_show_scenarios \[-help\] - Prints the scenarios and corners"
    }
    if {[llength $args] != 0} {
        error "sta_show_scenarios: takes no arguments"
    }
    sta::_check sta_show_scenarios [sta_show_scenarios_cmd]
    puts -nonewline [sta_last_result_cmd]
    return ""
}
register_command_help sta_show_scenarios \
    "sta_show_scenarios \[-help\]" \
    "Prints each scenario (mode, corner, whether it is active, its analyses), then each corner's libraries, PVT and RC corners. Docs: COMMANDS.md." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_run {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_run \[-help\] \[options\] - Brings timing up to date and stores the results"
    }
    set status [sta_run_cmd $args]
    sta::_print_messages
    sta::_check sta_run $status
    return [sta_last_result_cmd]
}
register_command_help sta_run \
    "sta_run \[-help\] \[-full\] \[-scenarios list\] \[-no_paths\] \[-from list\] \[-rise_from list\] \[-fall_from list\] \[-through list\] \[-rise_through list\] \[-fall_through list\] \[-to list\] \[-rise_to list\] \[-fall_to list\] \[-check value\] \[-in_group list\] \[-count n\] \[-per_endpoint n\] \[-distinct_routes\] \[-slack_below time\] \[-keep\] \[-max_violations n\] \[-delay_calculation\]" \
    "Brings timing up to date in the active scenarios: links the design, then works out delays, arrivals and slack where anything changed since the last update. Stores what it found, with the worst paths and the worst checks of the clocks' pulses, periods and skews, in a snapshot (get_sta_snapshots, get_sta_summaries, get_sta_paths, get_sta_clock_checks) and returns it; the snapshots before it are deleted, but as many as the option result_retention keeps and those with -keep. With no scenario defined, makes the default one first. Prints each scenario's worst setup and hold slack and its worst clock checks; sta_paths shows paths. With the option glitches or a scenario's noise on, it also stores the glitches that fail (get_sta_glitches). Docs: COMMANDS.md." \
    {
        {-full {type flag required 0 description {Link and time everything again, whatever changed}}}
        {-no_paths {type flag required 0 description {Store no paths or clock checks and, without -max_violations, no violations: only each path group's slack and the glitches}}}
        {-from {type str required 0 description {Startpoints: clock pins, inputs or cells (objects or full names), or launching clocks}}}
        {-rise_from {type str required 0 description {The same, only from their rising transitions or clock edges}}}
        {-fall_from {type str required 0 description {The same, falling}}}
        {-through {type str required 0 description {Pins, ports, cells or nets the path passes; give it again for more, in order}}}
        {-rise_through {type str required 0 description {The same, passed by a rising transition}}}
        {-fall_through {type str required 0 description {The same, falling}}}
        {-to {type str required 0 description {Endpoints: data pins, outputs or cells, or capturing clocks}}}
        {-rise_to {type str required 0 description {The same, reached by a rising transition or captured by a rising clock edge}}}
        {-fall_to {type str required 0 description {The same, falling}}}
        {-check {type str required 0 description {Any of setup, hold, pulse_width, period and skew; both is setup and hold. Default: what the option keep_checks says, and the last three}}}
        {-in_group {type str required 0 description {Only these path groups: clock names, auto_async, auto_clock_gating}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most paths or clock checks of each scenario, kind of check and path group (default: the option keep_paths_per_group)}}}
        {-per_endpoint {type int required 0 description {The most of those to one endpoint (default: the option keep_paths_per_endpoint)}}}
        {-distinct_routes {type flag required 0 description {Only the worst of the paths over the same pins}}}
        {-slack_below {type double required 0 description {Only slack below this}}}
        {-keep {type flag required 0 description {Keep this snapshot when later ones are made}}}
        {-max_violations {type int required 0 description {The most violations to store for each scenario and kind (default: the option max_violations, or none with -no_paths)}}}
        {-delay_calculation {type flag required 0 description {Store how each delay on the paths was worked out (.delay_calculation of their steps)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Prints a report, or writes it to `file`.
proc sta::_put_report {command text file append} {
    if {$file eq ""} {
        puts -nonewline $text
        return
    }
    if {[catch {
        set out [open $file [expr {$append ? "a" : "w"}]]
        try { puts -nonewline $out $text } finally { close $out }
    } message]} {
        error "$command: \[STA-RPT-005\] can't write $file: $message"
    }
}

# Runs a report command: `cmd` gives its text for the arguments but -file and -append.
proc sta::_text_report {command cmd arguments} {
    set file ""
    set append 0
    set rest {}
    for {set i 0} {$i < [llength $arguments]} {incr i} {
        set arg [lindex $arguments $i]
        switch -exact -- $arg {
            -file {
                if {$i + 1 >= [llength $arguments] || [lindex $arguments [incr i]] eq ""} {
                    error "$command: -file needs a file name"
                }
                set file [lindex $arguments $i]
            }
            -append { set append 1 }
            default { lappend rest $arg }
        }
    }
    if {$append && $file eq ""} {
        error "$command: -append needs -file"
    }
    set status [$cmd $rest [clock format [clock seconds] -format "%Y-%m-%d %H:%M:%S"]]
    sta::_print_messages
    sta::_check $command $status
    # Nothing to report: a warning said why.
    if {[sta_last_result_cmd] ne ""} {
        sta::_put_report $command [sta_last_result_cmd] $file $append
    }
}

proc sta_write_report_tables {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_write_report_tables \[-help\] \[snapshot\] - Fills Layout Engine's report tables with what sta_run stored"
    }
    sta::_check sta_write_report_tables [sta_write_report_tables_cmd $args]
    return [sta_last_result_cmd]
}
register_command_help sta_write_report_tables \
    "sta_write_report_tables \[-help\] \[snapshot\]" \
    "Makes Layout Engine's report tables of a snapshot, for the Reports panel and write_report_csv: sta_summary (each path group's slack), sta_failures (everything that fails) and sta_paths (the stored paths). Replaces the ones it made before, as one undo step, and returns them. They aren't saved with the design. Docs: COMMANDS.md." \
    {
        {<snapshot> {type str required 0 description {The snapshot (default: the newest)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_paths {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_paths \[-help\] \[options\] - Prints the worst timing paths"
    }
    sta::_text_report sta_paths sta_paths_cmd $args
    return
}
register_command_help sta_paths \
    "sta_paths \[-help\] \[-from list\] \[-rise_from list\] \[-fall_from list\] \[-through list\] \[-rise_through list\] \[-fall_through list\] \[-to list\] \[-rise_to list\] \[-fall_to list\] \[-check list\] \[-in_group list\] \[-scenarios list\] \[-count n\] \[-per_endpoint n\] \[-distinct_routes\] \[-slack_below time\] \[-slack_above time\] \[-split_by list\] \[-with_clocks\] \[-with_master_clocks\] \[-split_nets\] \[-columns list\] \[-list\] \[-digits n\] \[-stored list\] \[-file value\] \[-append\]" \
    "Prints the worst timing paths and clock checks of the active scenarios, after bringing timing up to date: by default the worst of every kind of check (setup, hold, recovery, removal, clock gating, data against data, no-change, pulse width, period and skew) over all scenarios and path groups. Times and loads are in the units of set_units, else of set_user_units. Docs: COMMANDS.md." \
    {
        {-from {type str required 0 description {Startpoints: clock pins, inputs or cells (objects or full names), or launching clocks}}}
        {-rise_from {type str required 0 description {The same, only from their rising transitions or clock edges}}}
        {-fall_from {type str required 0 description {The same, falling}}}
        {-through {type str required 0 description {Pins, ports, cells or nets the path passes; give it again for more, in order}}}
        {-rise_through {type str required 0 description {The same, passed by a rising transition}}}
        {-fall_through {type str required 0 description {The same, falling}}}
        {-to {type str required 0 description {Endpoints: data pins, outputs or cells, or capturing clocks}}}
        {-rise_to {type str required 0 description {The same, reached by a rising transition or captured by a rising clock edge}}}
        {-fall_to {type str required 0 description {The same, falling}}}
        {-check {type str required 0 description {Any of setup, hold, pulse_width, period, skew and unconstrained; both is setup and hold. Default: all, unconstrained only with time_unconstrained_data}}}
        {-in_group {type str required 0 description {Only these path groups: clock names, auto_async, auto_clock_gating}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most paths, or with -split_by the most in each part (default: -per_endpoint)}}}
        {-per_endpoint {type int required 0 description {The most paths to one endpoint (default 1)}}}
        {-distinct_routes {type flag required 0 description {Only the worst of the paths over the same pins}}}
        {-slack_below {type double required 0 description {Only slack below this}}}
        {-slack_above {type double required 0 description {Only slack above this}}}
        {-split_by {type str required 0 description {group, scenario or both: count and order the paths of each on their own}}}
        {-with_clocks {type flag required 0 description {Also the clocks' ways to the start and the end}}}
        {-with_master_clocks {type flag required 0 description {The same, with a generated clock's way from its master's source}}}
        {-split_nets {type flag required 0 description {A row for each net, apart from the cells}}}
        {-columns {type str required 0 description {More columns: any of slew, load, derate (which splits the nets too) and crosstalk}}}
        {-list {type flag required 0 description {One line per path}}}
        {-stored {type str required 0 description {Print what these snapshots, or these paths and clock checks of one ([get_sta_paths], [get_sta_clock_checks]), have as they were stored, instead of looking for paths}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_crosstalk_nets {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_crosstalk_nets \[-help\] \[options\] - Prints the nets crosstalk changes most"
    }
    sta::_text_report sta_crosstalk_nets sta_crosstalk_nets_cmd $args
    return
}
register_command_help sta_crosstalk_nets \
    "sta_crosstalk_nets \[-help\] \[-check value\] \[-scenarios list\] \[-count n\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints the nets whose delay crosstalk changes most, largest change first, after bringing timing up to date: for each its worst load, what is added to the delay and the slew there, the slack, and the neighbour with the highest noise. Needs crosstalk: the option crosstalk, or a scenario's crosstalk. Docs: COMMANDS.md." \
    {
        {-check {type str required 0 description {setup (the default), hold or both}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most nets for each check (default 10)}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_glitches {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_glitches \[-help\] \[options\] - Prints the receivers that glitches from neighbouring nets may upset"
    }
    sta::_text_report sta_glitches sta_glitches_cmd $args
    return
}
register_command_help sta_glitches \
    "sta_glitches \[-help\] \[-types list\] \[-endpoints\] \[-scenarios list\] \[-count n\] \[-with_passing\] \[-neighbours\] \[-digits n\] \[-file value\] \[-append\]" \
    "Works out the glitches that neighbouring nets make on nets that don't switch, after bringing timing up to date, and prints the receivers that get a higher one than they bear, worst first. A receiver is listed once, with its worst type and scenario. Only coupling capacitances between nets of the design count, not an estimate's to unknown neighbours; without any it prints a warning and no report. Docs: COMMANDS.md." \
    {
        {-types {type str required 0 description {Only these glitches: any of low_up, high_down, high_up and low_down (the level the net has, and where the glitch goes from it)}}}
        {-endpoints {type flag required 0 description {Only receivers that are data, asynchronous or clock pins of registers}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most receivers (default 10; 0: only the summary)}}}
        {-with_passing {type flag required 0 description {Also list receivers that bear their glitch}}}
        {-neighbours {type flag required 0 description {For each receiver listed, also list the neighbours behind its glitch}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_summary {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_summary \[-help\] \[options\] - Prints how each scenario and path group does"
    }
    sta::_text_report sta_summary sta_summary_cmd $args
    return
}
register_command_help sta_summary \
    "sta_summary \[-help\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints, after bringing timing up to date, each active scenario's worst setup and hold slack, the total of the negative ones and how many endpoints fail, and how many pins fail a check of the clocks' pulses, an electrical limit or, where glitches are worked out, a glitch; then the slacks of each path group. Docs: COMMANDS.md." \
    {
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_failures {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_failures \[-help\] \[options\] - Prints everything that fails, by kind of check"
    }
    sta::_text_report sta_failures sta_failures_cmd $args
    return
}
register_command_help sta_failures \
    "sta_failures \[-help\] \[-scenarios list\] \[-count n\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints everything that fails in the active scenarios, after bringing timing up to date: how many endpoints or pins fail each kind of check (setup, hold and the other timing checks, the clocks' pulses, periods and skews, transition, load and fanout limits, and glitches where they are worked out), and the worst of each. An endpoint or pin counts once for each kind, with its worst scenario. Docs: COMMANDS.md." \
    {
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most to list for each kind (default 10; 0: only the summary)}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_clocks {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_clocks \[-help\] \[options\] - Prints the clocks: periods, edges and sources"
    }
    sta::_text_report sta_clocks sta_clocks_cmd $args
    return
}
register_command_help sta_clocks \
    "sta_clocks \[-help\] \[-clocks list\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints each mode's clocks: the period, the times of the edges, whether the delays of the clock's network are computed or ideal, how many clock pins it gets to, and its sources; and for generated clocks how they are made, from which master and through which pin. Works no delays out. Docs: COMMANDS.md." \
    {
        {-clocks {type str required 0 description {Only these clocks, by name or object}}}
        {-scenarios {type str required 0 description {Only the modes of these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_clock_skew {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_clock_skew \[-help\] \[options\] - Prints when the clocks get to the registers"
    }
    sta::_text_report sta_clock_skew sta_clock_skew_cmd $args
    return
}
register_command_help sta_clock_skew \
    "sta_clock_skew \[-help\] \[-clocks list\] \[-count n\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints, after bringing delays up to date, for each clock edge the earliest and the latest time it gets to a pin where it triggers something, the time between the two, and the pins it gets to last and first. Docs: COMMANDS.md." \
    {
        {-clocks {type str required 0 description {Only these clocks, by name or object}}}
        {-count {type int required 0 description {The most pins of each kind (default 3; 0: only the summary)}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_shared_clock {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_shared_clock \[-help\] \[options\] - Prints what two registers' clock paths share"
    }
    sta::_text_report sta_shared_clock sta_shared_clock_cmd $args
    return
}
register_command_help sta_shared_clock \
    "sta_shared_clock \[-help\] -from register -to register \[-check value\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints the pins that the clock paths to two registers have in common, with the late and early arrival at each, and the credit that a path between the two gets for it (shared_clock_credit). Docs: COMMANDS.md." \
    {
        {-from {type str required 1 description {The register that launches, or its clock pin}}}
        {-to {type str required 1 description {The register that captures, or its clock pin}}}
        {-check {type str required 0 description {setup, hold or both (the default)}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_net {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_net \[-help\] \[options\] - Prints a net's drivers, loads, capacitance and wire delays"
    }
    sta::_text_report sta_net sta_net_cmd $args
    return
}
register_command_help sta_net \
    "sta_net \[-help\] nets \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints, after bringing delays up to date, what drives a net and what it drives, its capacitance and resistance and where they come from, and the wire delay and transition at each load. Docs: COMMANDS.md." \
    {
        {nets {type str required 1 description {Nets, or pins on them, by name or object}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_exceptions {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_exceptions \[-help\] \[options\] - Prints the timing exceptions and how many paths they are for"
    }
    sta::_text_report sta_exceptions sta_exceptions_cmd $args
    return
}
register_command_help sta_exceptions \
    "sta_exceptions \[-help\] \[-unused\] \[-count n\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints each mode's false paths, multicycle paths, maximum and minimum delays and path groups, with the number of endpoints where they match a path that is checked, and where they decide its timing because no other exception wins. Docs: COMMANDS.md." \
    {
        {-unused {type flag required 0 description {Only those that decide nothing}}}
        {-count {type int required 0 description {The most to list (default 10)}}}
        {-scenarios {type str required 0 description {Only the modes of these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_voltages {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_voltages \[-help\] \[options\] - Prints each supply's state and voltage"
    }
    sta::_text_report sta_voltages sta_voltages_cmd $args
    return
}
register_command_help sta_voltages \
    "sta_voltages \[-help\] \[-scenarios list\] \[-digits n\] \[-file value\] \[-append\]" \
    "Prints each supply of each scenario: whether it is on in the mode's power state, its voltage for early and late analysis, and whether the corner, set_voltage or the power state said so. Docs: COMMANDS.md." \
    {
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_constants {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_constants \[-help\] \[options\] - Prints the pins held at a constant"
    }
    sta::_text_report sta_constants sta_constants_cmd $args
    return
}
register_command_help sta_constants \
    "sta_constants \[-help\] \[-count n\] \[-scenarios list\] \[-file value\] \[-append\]" \
    "Prints the pins that don't switch in each mode, and why: a case analysis, a tie cell, or logic behind those. Docs: COMMANDS.md." \
    {
        {-count {type int required 0 description {The most to list of each kind (default 10; 0: only the summary)}}}
        {-scenarios {type str required 0 description {Only the modes of these active scenarios}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_cut_arcs {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_cut_arcs \[-help\] \[options\] - Prints the arcs that aren't timed, and why"
    }
    sta::_text_report sta_cut_arcs sta_cut_arcs_cmd $args
    return
}
register_command_help sta_cut_arcs \
    "sta_cut_arcs \[-help\] \[-reasons list\] \[-count n\] \[-scenarios list\] \[-file value\] \[-append\]" \
    "Prints the cell and net arcs and the checks that each mode leaves out, by reason: set_disable_timing, a constant, a combinational loop, a supply that is off, or a preset or clear arc. Docs: COMMANDS.md." \
    {
        {-reasons {type str required 0 description {Only these: any of disabled, constant, condition, loop, off and preset_clear}}}
        {-count {type int required 0 description {The most to list for each reason (default 10; 0: only the summary)}}}
        {-scenarios {type str required 0 description {Only the modes of these active scenarios}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_units {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_units \[-help\] \[options\] - Prints the units of reports and constraints"
    }
    sta::_text_report sta_units sta_units_cmd $args
    return
}
register_command_help sta_units \
    "sta_units \[-help\] \[-scenarios list\] \[-file value\] \[-append\]" \
    "Prints the units that reports and SDC commands use in each mode. Docs: COMMANDS.md." \
    {
        {-scenarios {type str required 0 description {Only the modes of these active scenarios}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_limits {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_limits \[-help\] \[options\] - Prints the pins whose transition, load or fanout is over its limit"
    }
    sta::_text_report sta_limits sta_limits_cmd $args
    return
}
register_command_help sta_limits \
    "sta_limits \[-help\] \[-kinds list\] \[-scenarios list\] \[-count n\] \[-with_passing\] \[-digits n\] \[-file value\] \[-append\]" \
    "Checks every pin's transition and every driver's load and fanout against the tightest limit that its library and the constraints (set_max_transition, set_max_capacitance, set_min_capacitance, set_max_fanout) give it, after bringing timing up to date, and prints those that fail, worst first. A pin is listed once for each kind of limit, with its worst scenario. Docs: COMMANDS.md." \
    {
        {-kinds {type str required 0 description {Only these limits: any of max_transition, max_capacitance, min_capacitance and max_fanout}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most pins for each kind (default 10; 0: only the summary)}}}
        {-with_passing {type flag required 0 description {Also list pins that meet their limit}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_depth_derates {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_depth_derates \[-help\] \[options\] - Prints how deep and wide the paths through cells are, and the derates that gives them"
    }
    sta::_text_report sta_depth_derates sta_depth_derates_cmd $args
    return
}
register_command_help sta_depth_derates \
    "sta_depth_derates \[-help\] \[-cells patterns\] \[-scenarios list\] \[-count n\] \[-digits n\] \[-file value\] \[-append\]" \
    "With the option aocv_enabled on, prints for each cell the fewest cells of any path through it, how far apart those paths' cells can be, its early and late derates, and where they are from. The cells whose early and late derates are furthest apart come first. Docs: COMMANDS.md." \
    {
        {-cells {type str required 0 description {Only the cells with these names: a list of Tcl globs}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most rows for each scenario (default 10)}}}
        {-digits {type int required 0 description {Digits after the decimal point of derates (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_clock_pulses {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_clock_pulses \[-help\] \[options\] - Prints the pins where a clock's pulse or period is shorter than its minimum, or its skew too large"
    }
    sta::_text_report sta_clock_pulses sta_clock_pulses_cmd $args
    return
}
register_command_help sta_clock_pulses \
    "sta_clock_pulses \[-help\] \[-kinds list\] \[-scenarios list\] \[-count n\] \[-with_passing\] \[-digits n\] \[-file value\] \[-append\]" \
    "Checks how long the clocks stay high and low at each pin, and their periods, against the longest minimum that the pin's library and set_min_pulse_width give it, and the skew between two clock pins of a cell against the library's maximum, after bringing timing up to date, and prints those that fail, worst first. A pin is listed once for each kind, with its worst clock and scenario. Docs: COMMANDS.md." \
    {
        {-kinds {type str required 0 description {Only these: any of high, low, period and skew}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most pins for each kind (default 10; 0: only the summary)}}}
        {-with_passing {type flag required 0 description {Also list pins that meet their minimum}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: the option report_digits)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_audit {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_audit \[-help\] \[options\] - Prints what is missing from the constraints"
    }
    sta::_text_report sta_audit sta_audit_cmd $args
    return
}
register_command_help sta_audit \
    "sta_audit \[-help\] \[-only list | -skip list\] \[-scenarios list\] \[-count n\] \[-file value\] \[-append\]" \
    "Looks for what keeps STA from timing the whole design: registers no clock gets to, ports without delays, endpoints where nothing is checked, loops, nets without parasitics and so on, and prints how many of each there are and the first ones. When a scenario can't be timed it says why, and still looks for what it can. Docs: COMMANDS.md lists what it looks for." \
    {
        {-only {type str required 0 description {Look only for these, by the names in the report's summary}}}
        {-skip {type str required 0 description {Look for everything but these}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most to list of each (default 10; 0: only the summary)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_coverage {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_coverage \[-help\] \[options\] - Prints which timing checks no scenario times, and why"
    }
    sta::_text_report sta_coverage sta_coverage_cmd $args
    return
}
register_command_help sta_coverage \
    "sta_coverage \[-help\] \[-kinds list\] \[-reasons list\] \[-scenarios list\] \[-count n\] \[-file value\] \[-append\]" \
    "Brings timing up to date and prints how many of the design's timing checks at least one scenario times, by kind and by power domain, and why the others are never timed: a supply that is always off, set_false_path, set_case_analysis, set_disable_timing, set_clock_groups, a missing clock or port delay and so on, with the file and line of the command. Docs: COMMANDS.md lists the kinds and reasons." \
    {
        {-kinds {type str required 0 description {Count only these kinds of checks}}}
        {-reasons {type str required 0 description {List only checks that aren't timed for these reasons, by their names in the report}}}
        {-scenarios {type str required 0 description {Only these active scenarios}}}
        {-count {type int required 0 description {The most causes, and checks for each reason, to list (default 10; 0: only the summary)}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_explain_delay {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_explain_delay \[-help\] -from pin -to pin \[-scenario scenario\] \[-min\] - Prints how a cell or net arc's delay was worked out"
    }
    set from ""
    set to ""
    set scenario ""
    set min 0
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        switch -- $arg {
            -from - -to - -scenario {
                if {$i + 1 >= [llength $args]} {
                    error "sta_explain_delay: $arg needs a value"
                }
                set [string range $arg 1 end] [lindex $args [incr i]]
            }
            -min { set min 1 }
            default { error "sta_explain_delay: unexpected argument $arg" }
        }
    }
    if {$from eq "" || $to eq ""} {
        error "sta_explain_delay: -from and -to are required"
    }
    set status [sta_explain_delay_cmd $from $to $scenario $min]
    sta::_print_messages
    sta::_check sta_explain_delay $status
    puts -nonewline [sta_last_result_cmd]
    return ""
}
register_command_help sta_explain_delay \
    "sta_explain_delay \[-help\] -from pin -to pin \[-scenario scenario\] \[-min\]" \
    "Prints how the delay and transition of each arc from one pin to another were worked out: for a cell's arc, the load as a pi model, the effective capacitances, and the table lookups with the axis points around them; for a net's arc, from its driver to a load, the Elmore delay, the wire response, and with crosstalk what each neighbour does. Works out delays first if anything changed. Docs: COMMANDS.md." \
    {
        {-from {type str required 1 description {A cell's input pin, or a net's driver: a pin or port token, or its full name}}}
        {-to {type str required 1 description {The cell's output pin, or a load on the net}}}
        {-scenario {type str required 0 description {The scenario (default: the current one, else the first active one)}}}
        {-min {type flag required 0 description {Report min (early) delays instead of max}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_write_spice_decks {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_write_spice_decks \[-help\] \[options\] - Writes SPICE decks that measure what STA calculated for paths and glitches"
    }
    set status [sta_write_spice_decks_cmd $args]
    sta::_print_messages
    sta::_check sta_write_spice_decks $status
    return
}
register_command_help sta_write_spice_decks \
    "sta_write_spice_decks \[-help\] -setup setup -dir directory \[-paths list\] \[-glitches list\] \[-type list\] \[-side_loads value\] \[-with_clocks\]" \
    "Writes SPICE decks for paths and glitches of the last sta_run into a directory, with manifest.tcl, which says what each one measures and STA's values, and run_all.sh. sta_run_spice_correlation simulates them. Timing has to be as it was when they were stored. Docs: COMMANDS.md." \
    {
        {-setup {type str required 1 description {The StaSpiceSetup: the simulator, cell netlists and models}}}
        {-paths {type str required 0 description {Paths of a snapshot, such as [get_sta_paths -filter {.slack < 0}]. This or -glitches has to be there}}}
        {-glitches {type str required 0 description {Glitches of a snapshot, such as [get_sta_glitches]}}}
        {-dir {type str required 1 description {The directory, made if need be. Decks of the same names there are replaced}}}
        {-type {type str required 0 description {Any of stage (each cell with its net), path, clock (the capturing clock's way), constraint (the setup or hold time at the end) and crosstalk (each cell with its net's neighbours switching), or all. Default: stage, path and constraint}}}
        {-side_loads {type str required 0 description {What stands for the other loads on the nets: cells (the default) or capacitances}}}
        {-with_clocks {type flag required 0 description {Simulate the clocks' cells too, instead of starting at the registers' clock pins}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_run_spice_correlation {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_run_spice_correlation \[-help\] \[options\] - Simulates a directory's decks and stores what they measured"
    }
    set status [sta_run_spice_correlation_cmd $args]
    sta::_print_messages
    sta::_check sta_run_spice_correlation $status
    return [sta_last_result_cmd]
}
register_command_help sta_run_spice_correlation \
    "sta_run_spice_correlation \[-help\] -dir directory \[-jobs n\]" \
    "Runs the simulator on the decks that sta_write_spice_decks wrote, and searches for the setup and hold times. Writes results.tcl beside them, stores the values as a StaCorrelationRun with its results (get_sta_correlation_results) in place of an earlier run there, and returns it. A deck that fails doesn't stop the others. Docs: COMMANDS.md." \
    {
        {-dir {type str required 1 description {The decks' directory}}}
        {-jobs {type int required 0 description {The most simulations at once (default: the setting max_concurrency)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_run_spice_library_check {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_run_spice_library_check \[-help\] \[options\] - Simulates library cells on their own and compares them with their library's tables"
    }
    set status [sta_run_spice_library_check_cmd $args]
    sta::_print_messages
    sta::_check sta_run_spice_library_check $status
    return [sta_last_result_cmd]
}
register_command_help sta_run_spice_library_check \
    "sta_run_spice_library_check \[-help\] -setup setup -libraries list -dir directory \[-voltages list\] \[-cells patterns\] \[-points value\] \[-type list\] \[-corner corner\] \[-jobs n\]" \
    "Simulates each arc and check of library cells at points of their own tables, at the library's voltage and temperature, without a design. Writes the decks and results.tcl into a directory, stores the values as a StaCorrelationRun in place of an earlier run there, and returns it. sta_show_spice_correlation prints how far the library is from SPICE. With -voltages it simulates the cells at voltages between those of the libraries instead, compares with what these interpolate to, and stores a StaVoltageModel. Docs: COMMANDS.md." \
    {
        {-setup {type str required 1 description {The StaSpiceSetup, by token or name}}}
        {-libraries {type list required 1 description {The Liberty libraries, by token or name}}}
        {-dir {type str required 1 description {The directory for the decks; made if need be}}}
        {-voltages {type list required 0 description {Voltages, in volts, between those of the libraries, which must differ only in voltage; default: each library at its own}}}
        {-cells {type list required 0 description {The cells, by name or glob pattern (default: every cell)}}}
        {-points {type str required 0 description {The points of each table: corners (default), diagonal (corners, and from the smallest to the largest) or all}}}
        {-type {type list required 0 description {Any of arc (delays and transition times) and constraint (setup, hold, recovery and removal times); default: both}}}
        {-corner {type str required 0 description {The corner whose StaSpiceCorner says the section of the device models (default: that of the corners with the library)}}}
        {-jobs {type int required 0 description {The most simulations at once (default: the setting max_concurrency)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_analyze_voltage_scaling {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_analyze_voltage_scaling \[-help\] \[options\] - Measures how well libraries interpolate between their voltages"
    }
    set status [sta_analyze_voltage_scaling_cmd $args]
    sta::_print_messages
    sta::_check sta_analyze_voltage_scaling $status
    lassign [sta_last_result_cmd] model text
    puts -nonewline $text
    return $model
}
register_command_help sta_analyze_voltage_scaling \
    "sta_analyze_voltage_scaling \[-help\] -libraries list \[-cells patterns\]" \
    "Measures how far off timing is when it is interpolated between libraries of other voltages: works out each library but the lowest and the highest from the two next to it, at the points of its own tables, and compares. Needs three or more libraries that differ only in voltage. Prints the errors at each voltage, and stores the method and margins they lead to as a StaVoltageModel in place of an earlier one of the same libraries, which it returns. Docs: COMMANDS.md." \
    {
        {-libraries {type list required 1 description {The Liberty libraries, by token or name}}}
        {-cells {type list required 0 description {The cells, by name or glob pattern (default: every cell)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_show_voltage_models {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_show_voltage_models \[-help\] \[-libraries list\] - Prints the voltage models"
    }
    sta::_check sta_show_voltage_models [sta_show_voltage_models_cmd $args]
    puts -nonewline [sta_last_result_cmd]
    return
}
register_command_help sta_show_voltage_models \
    "sta_show_voltage_models \[-help\] \[-libraries list\]" \
    "Prints each StaVoltageModel: its libraries and supplies, the voltages it is for, how to interpolate, the margins and the errors behind them, what it was measured against and by which command, and whether its libraries are loaded as they were measured. Docs: COMMANDS.md." \
    {
        {-libraries {type list required 0 description {Only models with all of these libraries, by token or name}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_write_voltage_models {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_write_voltage_models \[-help\] file \[-libraries list\] - Writes voltage models to a file for other designs"
    }
    sta::_check sta_write_voltage_models [sta_write_voltage_models_cmd $args [clock format [clock seconds] -format "%Y-%m-%d %H:%M:%S"]]
    return [sta_last_result_cmd]
}
register_command_help sta_write_voltage_models \
    "sta_write_voltage_models \[-help\] file \[-libraries list\]" \
    "Writes the voltage models to a Tcl file, one sta_set_voltage_model command each. Read it with source in any session that has the same libraries, whatever its design. Returns the file's name. Docs: COMMANDS.md." \
    {
        {<file> {type str required 1 description {The file to write}}}
        {-libraries {type list required 0 description {Only models with all of these libraries, by token or name}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_voltage_model {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_voltage_model \[-help\] \[options\] - Makes a voltage model as sta_write_voltage_models wrote it"
    }
    sta::_check sta_set_voltage_model [sta_set_voltage_model_cmd $args]
    return [sta_last_result_cmd]
}
register_command_help sta_set_voltage_model \
    "sta_set_voltage_model \[-help\] -libraries list -library_hashes list -rails list -range {min max} -max_gap volts -method log|linear -statistics list -early_margin fraction -late_margin fraction -cells n -points n -source leave_one_out|spice -made_by command \[-library_files list\] \[-run_directory directory\]" \
    "Makes a StaVoltageModel from values, in place of an earlier one of the same libraries and supplies, and returns it: what a file of sta_write_voltage_models consists of. Voltages are in volts and times in seconds, whatever the user units. A library that is loaded must have the SHA-256 given; one that isn't is checked when the model is used. Docs: COMMANDS.md." \
    {
        {-libraries {type list required 1 description {The libraries' names, the one with the lowest voltage first}}}
        {-library_hashes {type list required 1 description {The SHA-256 of each one's contents}}}
        {-library_files {type list required 0 description {The file each was read from}}}
        {-rails {type list required 1 description {The supplies that have the voltage; empty for the libraries' nominal voltage}}}
        {-range {type list required 1 description {The lowest and the highest voltage it is for}}}
        {-max_gap {type double required 1 description {The furthest that two libraries may be apart}}}
        {-method {type str required 1 description {How to interpolate delays and transition times: log or linear}}}
        {-statistics {type list required 1 description {For delay, slew and, if measured, constraint and capacitance: the median error, the one that 95 % stay below, the largest, and the share that is too high}}}
        {-early_margin {type double required 1 description {How much earlier interpolated values are taken for early analysis, as a fraction}}}
        {-late_margin {type double required 1 description {How much later they are for late analysis}}}
        {-cells {type int required 1 description {How many cells were measured}}}
        {-points {type int required 1 description {How many values were compared}}}
        {-source {type str required 1 description {What they were measured against: leave_one_out or spice}}}
        {-run_directory {type str required 0 description {With spice: the directory of the run}}}
        {-made_by {type str required 1 description {The command that measured them}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_read_spice_correlation {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_read_spice_correlation \[-help\] -dir directory - Stores what a directory's decks measured before"
    }
    set status [sta_read_spice_correlation_cmd $args]
    sta::_print_messages
    sta::_check sta_read_spice_correlation $status
    return [sta_last_result_cmd]
}
register_command_help sta_read_spice_correlation \
    "sta_read_spice_correlation \[-help\] -dir directory" \
    "Makes the StaCorrelationRun of a directory again from its manifest.tcl and results.tcl, such as in another session, and returns it. Its results refer to the stored paths with the same ends and slack, if there are any. Docs: COMMANDS.md." \
    {
        {-dir {type str required 1 description {The decks' directory}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_show_spice_correlation {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_show_spice_correlation \[-help\] \[options\] - Prints how far STA is from SPICE"
    }
    sta::_text_report sta_show_spice_correlation sta_show_spice_correlation_cmd $args
    return
}
register_command_help sta_show_spice_correlation \
    "sta_show_spice_correlation \[-help\] -dir directory \[-tolerance fraction\] \[-time_tolerance time\] \[-count n\] \[-digits n\] \[-csv file\] \[-file value\] \[-append\]" \
    "Prints how STA's values compare with those in a directory's results.tcl: for each kind of value the mean, spread and largest error, then the largest differences and the decks that failed. Docs: COMMANDS.md." \
    {
        {-dir {type str required 1 description {The decks' directory}}}
        {-tolerance {type double required 0 description {A value is outside when it is off by more than this fraction of SPICE's (default 0.05), and by more than -time_tolerance}}}
        {-time_tolerance {type double required 0 description {The same as a time, in user units (default 5 ps); alone for setup and hold times}}}
        {-count {type int required 0 description {The most differences and failures to list (default 10)}}}
        {-digits {type int required 0 description {Digits after the decimal point (default: 3 more than the option report_digits)}}}
        {-csv {type str required 0 description {Also write every value to this file, comma-separated, in seconds}}}
        {-file {type str required 0 description {Write the report to this file instead of printing it}}}
        {-append {type flag required 0 description {With -file: add to the file}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
