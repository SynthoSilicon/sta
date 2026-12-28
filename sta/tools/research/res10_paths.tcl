# RES-10, other ways to work out the crosstalk on the worst setup path of each endpoint; in an sta built
# with res10_study.hpp, which says how. The design is given as for res10_crosstalk.tcl.
source [file join [file dirname [info script]] res10_read.tcl]
sta_set_option crosstalk true
sta_paths -check setup -count 1000000 -per_endpoint 1 -file /dev/null
exit
