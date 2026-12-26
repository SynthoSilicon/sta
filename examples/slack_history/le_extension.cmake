le_add_extension(slack_history
    CORE_SOURCES  src/slack_history.cpp
    CORE_INCLUDE  include
    TCL_SWIG      tcl/slack_history.i
    TCL_SOURCES   tcl/slack_history_tcl.cpp
)
