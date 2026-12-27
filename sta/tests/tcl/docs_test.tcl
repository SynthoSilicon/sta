# COMMANDS.md has a section for every sta_* command of `help`, with every option of its
# usage, and none for a command that isn't there. Any error fails it.

proc read_file {path} {
    set in [open $path]
    set text [read $in]
    close $in
    return $text
}
set root [file dirname [file dirname [file dirname [file normalize [info script]]]]]
set wrong {}

# Each `###` section by its title, up to the next heading of its level or above.
set sections {}
set title ""
foreach line [split [read_file [file join $root docs COMMANDS.md]] \n] {
    if {[regexp {^#{2,3} (.*)$} $line -> title]} { continue }
    dict append sections $title $line\n
}
foreach {command entry} $::command_help {
    if {![string match sta_* $command]} { continue }
    if {![dict exists $sections $command]} {
        lappend wrong "$command has no section"
        continue
    }
    set about [dict get $sections $command]
    foreach option [lsort -unique [regexp -all -inline -- {-[a-z][a-z_]*} [dict get $entry usage]]] {
        if {![regexp -- "$option\\M" $about]} { lappend wrong "$command: $option isn't described" }
    }
}
foreach title [dict keys $sections sta_*] {
    if {![dict exists $::command_help $title]} { lappend wrong "$title has a section, and there is no such command" }
}
if {$wrong ne ""} { error "COMMANDS.md: [join $wrong {; }]" }
