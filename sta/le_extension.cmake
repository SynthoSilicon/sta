le_add_extension(sta
    # The core: no Tcl dependency. Defines le_ext_sta_register.
    CORE_SOURCES  src/sta.cpp
    CORE_INCLUDE  include
    # GoogleTest sources, built as sta_tests and run by `le test`.
    TESTS         tests/sta_test.cpp
    # Tcl commands: SWIG declarations, and their C++ (linked into le_tcl only).
    TCL_SWIG      tcl/sta.i
    TCL_SOURCES   tcl/sta_tcl.cpp
)
