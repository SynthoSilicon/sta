# Sources are listed explicitly (no globbing): each issue adds its files.
le_add_extension(sta
    # The core: no Tcl or GUI dependency. include/ is the public API;
    # src/ is on the path for the private headers (src/<module>/...).
    CORE_SOURCES
        src/sta.cpp
        src/engine/engine.cpp
        src/api/timing.cpp
        src/incremental/change_tracker.cpp
        src/incremental/invalidation.cpp
        src/model/analysis.cpp
        src/model/overrides.cpp
        src/model/command_names.cpp
        src/model/constraints.cpp
        src/model/mode.cpp
        src/model/scenario.cpp
        src/model/voltage_model.cpp
        src/graph/timing_graph.cpp
        src/netlist/flat_netlist.cpp
        src/delaycalc/overrides.cpp
        src/delaycalc/ceff.cpp
        src/delaycalc/current_source.cpp
        src/delaycalc/delay_calc.cpp
        src/delaycalc/explain.cpp
        src/delaycalc/nldm.cpp
        src/delaycalc/packed_timing.cpp
        src/delaycalc/library_models.cpp
        src/delaycalc/variation.cpp
        src/delaycalc/interpolated_cell.cpp
        src/delaycalc/voltage_scaling.cpp
        src/delaycalc/what_if.cpp
        src/delaycalc/wave.cpp
        src/delaycalc/wire.cpp
        src/parasitics/cache.cpp
        src/parasitics/elimination.cpp
        src/parasitics/network.cpp
        src/parasitics/topology.cpp
        src/si/aggressors.cpp
        src/si/crosstalk.cpp
        src/si/glitch.cpp
        src/si/glitches.cpp
        src/si/net_reader.cpp
        src/si/delta.cpp
        src/si/exclusions.cpp
        src/si/gate_glitch.cpp
        src/si/holding.cpp
        src/si/victim.cpp
        src/si/windows.cpp
        src/report/crosstalk.cpp
        src/report/failures.cpp
        src/report/glitches.cpp
        src/report/delay_calculation.cpp
        src/report/depth_derates.cpp
        src/search/arrivals.cpp
        src/search/audit.cpp
        src/search/clock_arrivals.cpp
        src/search/clock_groups.cpp
        src/search/clock_network.cpp
        src/search/clock_skew.cpp
        src/search/coverage.cpp
        src/search/crpr.cpp
        src/search/depth_derates.cpp
        src/search/derates.cpp
        src/search/exceptions.cpp
        src/search/latches.cpp
        src/search/limits.cpp
        src/search/constants.cpp
        src/search/mode_arcs.cpp
        src/search/point_set.cpp
        src/search/pulses.cpp
        src/search/relations.cpp
        src/search/slacks.cpp
        src/search/what_if.cpp
        src/search/path_extents.cpp
        src/search/path_recalc.cpp
        src/search/paths.cpp
        src/report/audit.cpp
        src/report/coverage.cpp
        src/report/clocks.cpp
        src/report/common.cpp
        src/report/constraints.cpp
        src/report/limits.cpp
        src/report/net.cpp
        src/report/path_names.cpp
        src/report/path_selection.cpp
        src/report/paths.cpp
        src/report/pulses.cpp
        src/report/request.cpp
        src/report/spice_correlation.cpp
        src/report/summary.cpp
        src/report/supplies.cpp
        src/report/table.cpp
        src/report/voltage_models.cpp
        src/results/live_path.cpp
        src/results/report_tables.cpp
        src/results/stored_calculation.cpp
        src/results/violations.cpp
        src/results/messages.cpp
        src/results/properties.cpp
        src/results/snapshot.cpp
        src/results/spice_correlation.cpp
        src/results/stored_glitch.cpp
        src/results/stored_path.cpp
        src/results/supply_properties.cpp
        src/results/voltage_models.cpp
        src/sdc/args.cpp
        src/sdc/clocks.cpp
        src/sdc/command_table.cpp
        src/sdc/general.cpp
        src/sdc/io.cpp
        src/sdc/exceptions.cpp
        src/sdc/conditions.cpp
        src/sdc/writer.cpp
        src/sdc/compiled.cpp
        src/sdc/objects.cpp
        src/sdc/waveform.cpp
        src/spice/bench.cpp
        src/spice/bisect.cpp
        src/spice/cell_logic.cpp
        src/spice/cell_netlists.cpp
        src/spice/chain.cpp
        src/spice/circuit.cpp
        src/spice/constraint.cpp
        src/spice/correlation.cpp
        src/spice/deck_set.cpp
        src/spice/decks.cpp
        src/spice/library_check.cpp
        src/spice/results.cpp
        src/spice/runner.cpp
        src/spice/sensitize.cpp
        src/spice/setup.cpp
        src/upf/supplies.cpp
        src/upf/library_choice.cpp
        src/upf/net_crossings.cpp
        src/upf/voltage_exceptions.cpp
        src/upf/voltage_checks.cpp
        src/upf/voltages.cpp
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
        tests/unit/docs_test.cpp
        tests/unit/engine_test.cpp
        tests/unit/intern_test.cpp
        tests/unit/interpolate_test.cpp
        tests/unit/netlist_test.cpp
        tests/unit/delay_calc_test.cpp
        tests/unit/rc_delay_test.cpp
        tests/unit/current_source_test.cpp
        tests/unit/overrides_test.cpp
        tests/unit/si_aggressors_test.cpp
        tests/unit/si_crosstalk_test.cpp
        tests/unit/si_glitch_test.cpp
        tests/unit/gate_glitch_test.cpp
        tests/unit/glitches_test.cpp
        tests/unit/si_delta_test.cpp
        tests/unit/si_exclusions_test.cpp
        tests/unit/si_holding_test.cpp
        tests/unit/si_victim_test.cpp
        tests/unit/si_windows_test.cpp
        tests/unit/arrivals_test.cpp
        tests/unit/audit_test.cpp
        tests/unit/coverage_test.cpp
        tests/unit/clock_network_test.cpp
        tests/unit/mode_arcs_test.cpp
        tests/unit/relations_test.cpp
        tests/unit/slacks_test.cpp
        tests/unit/data_checks_test.cpp
        tests/unit/gating_test.cpp
        tests/unit/nochange_test.cpp
        tests/unit/derates_test.cpp
        tests/unit/crpr_test.cpp
        tests/unit/latches_test.cpp
        tests/unit/failures_test.cpp
        tests/unit/clock_reports_test.cpp
        tests/unit/constraint_reports_test.cpp
        tests/unit/limits_test.cpp
        tests/unit/incremental_test.cpp
        tests/unit/path_recalc_test.cpp
        tests/unit/paths_test.cpp
        tests/unit/power_intent_test.cpp
        tests/unit/properties_test.cpp
        tests/unit/hardening_test.cpp
        tests/unit/pulses_test.cpp
        tests/unit/exceptions_test.cpp
        tests/unit/report_paths_test.cpp
        tests/unit/snapshot_test.cpp
        tests/unit/parasitics_test.cpp
        tests/unit/rc_corner_test.cpp
        tests/unit/graph_test.cpp
        tests/unit/sdc_test.cpp
        tests/unit/sdc_objects_test.cpp
        tests/unit/sdc_only_test.cpp
        tests/unit/sdc_clocks_test.cpp
        tests/unit/sdc_io_test.cpp
        tests/unit/sdc_exceptions_test.cpp
        tests/unit/sdc_conditions_test.cpp
        tests/unit/sdc_writer_test.cpp
        tests/unit/scenario_test.cpp
        tests/unit/spice_constraint_test.cpp
        tests/unit/spice_correlation_test.cpp
        tests/unit/spice_decks_test.cpp
        tests/unit/spice_library_check_test.cpp
        tests/unit/spice_crosstalk_test.cpp
        tests/unit/spice_supplies_test.cpp
        tests/unit/spice_netlists_test.cpp
        tests/unit/spice_results_test.cpp
        tests/unit/spice_runner_test.cpp
        tests/unit/statistical_test.cpp
        tests/unit/depth_derates_test.cpp
        tests/unit/spice_sensitize_test.cpp
        tests/unit/spice_setup_test.cpp
        tests/unit/match_test.cpp
        tests/unit/messages_test.cpp
        tests/unit/message_objects_test.cpp
        tests/unit/stored_calculation_test.cpp
        tests/unit/violations_test.cpp
        tests/unit/library_choice_test.cpp
        tests/unit/net_crossings_test.cpp
        tests/unit/voltage_checks_test.cpp
        tests/unit/interpolated_cell_test.cpp
        tests/unit/voltage_binding_test.cpp
        tests/unit/voltage_models_test.cpp
        tests/unit/timing_api_test.cpp
        tests/unit/deleted_cells_test.cpp
        tests/unit/packed_timing_test.cpp
        tests/unit/parallel_test.cpp
        tests/unit/supplies_test.cpp
        tests/unit/power_state_test.cpp
        tests/unit/tcl_list_test.cpp
        tests/unit/units_test.cpp
    # Tcl commands: SWIG declarations and their C functions (le_tcl only).
    TCL_SWIG      tcl/sta.i
    TCL_SOURCES
        tcl/sta_tcl_engine.cpp
        tcl/sta_tcl_netlist.cpp
        tcl/sta_tcl_report.cpp
        tcl/sta_tcl_sdc.cpp
        tcl/sta_tcl_scenario.cpp
        tcl/sta_tcl_timing.cpp
        tcl/sta_tcl_spice.cpp
        tcl/sta_tcl_voltage.cpp
        tcl/sta_tcl_messages.cpp
        tcl/sta_tcl_model.cpp
)

# C++ tests find their data files here (tests/data/...), and the source.
get_target_property(liberty_test_data_dir liberty_core LIBERTY_TEST_DATA_DIR)
if(TARGET sta_tests)
    target_compile_definitions(sta_tests PRIVATE
        STA_TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/tests/data"
        # The liberty extension's synthetic libraries and cells.v.
        LIBERTY_TEST_DATA_DIR="${liberty_test_data_dir}"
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
