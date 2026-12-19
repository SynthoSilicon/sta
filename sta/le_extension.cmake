# Sources are listed explicitly (no globbing): each issue adds its files.
le_add_extension(sta
    # The core: no Tcl or GUI dependency. include/ is the public API;
    # src/ is on the path for the private headers (src/<module>/...).
    CORE_SOURCES
        src/sta.cpp
        src/engine/engine.cpp
        src/incremental/change_tracker.cpp
        src/incremental/invalidation.cpp
        src/liberty/builder.cpp
        src/liberty/compiled.cpp
        src/liberty/function.cpp
        src/liberty/parser.cpp
        src/liberty/report.cpp
        src/liberty/store.cpp
        src/model/analysis.cpp
        src/model/command_names.cpp
        src/model/constraints.cpp
        src/model/mode.cpp
        src/model/scenario.cpp
        src/graph/timing_graph.cpp
        src/netlist/flat_netlist.cpp
        src/sdc/args.cpp
        src/sdc/clocks.cpp
        src/sdc/command_table.cpp
        src/sdc/filter.cpp
        src/sdc/general.cpp
        src/sdc/io.cpp
        src/sdc/exceptions.cpp
        src/sdc/conditions.cpp
        src/sdc/remove.cpp
        src/sdc/writer.cpp
        src/sdc/compiled.cpp
        src/sdc/objects.cpp
        src/util/intern.cpp
        src/util/match.cpp
        src/util/messages.cpp
        src/util/parallel.cpp
        src/util/tcl_list.cpp
        src/util/units.cpp
    CORE_INCLUDE  include src
    TESTS
        tests/unit/analysis_test.cpp
        tests/unit/command_names_test.cpp
        tests/unit/engine_test.cpp
        tests/unit/intern_test.cpp
        tests/unit/interpolate_test.cpp
        tests/unit/liberty_builder_test.cpp
        tests/unit/liberty_function_test.cpp
        tests/unit/liberty_parser_test.cpp
        tests/unit/liberty_sequential_test.cpp
        tests/unit/liberty_ccs_test.cpp
        tests/unit/liberty_ocv_test.cpp
        tests/unit/liberty_noise_test.cpp
        tests/unit/liberty_mv_test.cpp
        tests/unit/liberty_store_test.cpp
        tests/unit/netlist_test.cpp
        tests/unit/graph_test.cpp
        tests/unit/sdc_test.cpp
        tests/unit/sdc_objects_test.cpp
        tests/unit/sdc_clocks_test.cpp
        tests/unit/sdc_io_test.cpp
        tests/unit/sdc_exceptions_test.cpp
        tests/unit/sdc_conditions_test.cpp
        tests/unit/sdc_writer_test.cpp
        tests/unit/scenario_test.cpp
        tests/unit/match_test.cpp
        tests/unit/messages_test.cpp
        tests/unit/parallel_test.cpp
        tests/unit/tcl_list_test.cpp
        tests/unit/units_test.cpp
    # Tcl commands: SWIG declarations and their C functions (le_tcl only).
    TCL_SWIG      tcl/sta.i
    TCL_SOURCES
        tcl/sta_tcl_engine.cpp
        tcl/sta_tcl_liberty.cpp
        tcl/sta_tcl_netlist.cpp
        tcl/sta_tcl_sdc.cpp
        tcl/sta_tcl_scenario.cpp
        tcl/sta_tcl_messages.cpp
        tcl/sta_tcl_model.cpp
)

# C++ tests find their data files here (tests/data/...), and the source.
if(TARGET sta_tests)
    target_compile_definitions(sta_tests PRIVATE
        STA_TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/tests/data"
        # analysis_test.cpp reads schema_ext.py to compare option defaults.
        STA_SOURCE_DIR="${CMAKE_CURRENT_LIST_DIR}")
endif()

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

# Plan §4.3: the parallel backend. auto is oneTBB when Layout Engine provides
# le::tbb (LE-1), else STA's own thread pool; serial is for debugging.
set(STA_PARALLEL "auto" CACHE STRING "sta's parallel backend: auto, tbb, threads or serial")
set_property(CACHE STA_PARALLEL PROPERTY STRINGS auto tbb threads serial)
set(sta_parallel "${STA_PARALLEL}")
if(sta_parallel STREQUAL "auto")
    if(TARGET le::tbb)
        set(sta_parallel tbb)
    else()
        set(sta_parallel threads)
    endif()
endif()
if(sta_parallel STREQUAL "tbb")
    if(TARGET le::tbb)
        target_link_libraries(sta_core PRIVATE le::tbb)
    else()
        find_package(TBB REQUIRED)
        target_link_libraries(sta_core PRIVATE TBB::tbb)
    endif()
    target_compile_definitions(sta_core PRIVATE STA_PARALLEL_TBB)
elseif(sta_parallel STREQUAL "serial")
    target_compile_definitions(sta_core PRIVATE STA_PARALLEL_SERIAL)
elseif(NOT sta_parallel STREQUAL "threads")
    message(FATAL_ERROR "STA_PARALLEL must be auto, tbb, threads or serial, not ${STA_PARALLEL}")
endif()
message(STATUS "sta: parallel backend ${sta_parallel}")

# Plan §5.1.1: gzip-compressed Liberty files, when zlib is available.
find_package(ZLIB)
if(ZLIB_FOUND)
    target_link_libraries(sta_core PRIVATE ZLIB::ZLIB)
    target_compile_definitions(sta_core PRIVATE STA_HAVE_ZLIB)
    if(TARGET sta_tests)
        target_link_libraries(sta_tests PRIVATE ZLIB::ZLIB)
        target_compile_definitions(sta_tests PRIVATE STA_HAVE_ZLIB)
    endif()
endif()
