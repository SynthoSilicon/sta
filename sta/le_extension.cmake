# Sources are listed explicitly (no globbing): each issue adds its files.
le_add_extension(sta
    # The core: no Tcl or GUI dependency. include/ is the public API;
    # src/ is on the path for the private headers (src/<module>/...).
    CORE_SOURCES
        src/sta.cpp
        src/engine/engine.cpp
        src/incremental/change_tracker.cpp
    CORE_INCLUDE  include src
    TESTS
        tests/unit/engine_test.cpp
    # Tcl commands: SWIG declarations and their C functions (le_tcl only).
    TCL_SWIG      tcl/sta.i
    TCL_SOURCES
        tcl/sta_tcl_engine.cpp
)

# Plan §4.1: STA's own sources are warning-free under -Wall -Wextra. LE's
# headers are included as system headers, so their warnings don't drown ours;
# its generated Data structs are built with designated initializers.
get_target_property(sta_le_includes le::extension_sdk INTERFACE_INCLUDE_DIRECTORIES)
foreach(target sta_core sta_tests sta_tcl)
    if(TARGET ${target})
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        if(sta_le_includes)
            target_include_directories(${target} SYSTEM PRIVATE ${sta_le_includes})
        endif()
    endif()
endforeach()
