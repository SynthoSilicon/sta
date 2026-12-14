// sta's commands, %include'd into the le_tcl module (TCL_SWIG). The
// block between %{ and %} is copied into SWIG's wrapper as it is. SWIG
// commands take and return plain C types; the procs in tcl/sta.tcl
// wrap them.
%{
int sta_placement_count_cmd();
%}

int sta_placement_count_cmd();
