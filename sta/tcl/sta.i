// sta's SWIG declarations, %include'd into the le_tcl module (TCL_SWIG).
// These take and return plain C types; the procs in tcl/*.tcl wrap them.
%{
int sta_reset_cmd();
%}

int sta_reset_cmd();
