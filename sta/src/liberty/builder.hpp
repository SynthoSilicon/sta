#pragma once
// The Liberty library builder (plan §5.1.2): a parser visitor that turns a
// file into build lists of LE database data (StaLibrary, StaLibCell, ...),
// then creates them in one batch per class. Building touches no session, so
// files can be built in parallel and created afterwards in file order.

#include "liberty/function.hpp"
#include "liberty/parser.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace sta::liberty
{
    /// @brief A CCS noise stage (ccsn_first_stage, ccsn_last_stage,
    /// input_ccb, output_ccb) and its tables.
    struct StageBuild
    {
        le::StaLibCcsnStageData data{};
        std::vector<le::StaLibTableData> tables;
        int line = 0;
    };

    /// @brief An arc and its tables; pins are indices into its cell's pins.
    struct ArcBuild
    {
        le::StaLibArcData data{};
        int from_pin = -1;
        int to_pin = -1;
        int related_output_pin = -1;
        std::vector<le::StaLibTableData> tables;
        /// @brief Its timing group's ccsn_first_stage and ccsn_last_stage.
        std::vector<StageBuild> stages;
    };

    /// @brief An ocv_derate group and its ocv_derate_factors tables.
    struct OcvDerateBuild
    {
        le::StaLibOcvDerateData data{};
        std::vector<le::StaLibTableData> tables;
        int line = 0;
    };

    struct CellBuild
    {
        le::StaLibCellData data{};
        std::vector<le::StaLibPinData> pins;
        /// @brief Each pin's receiver_capacitance tables, by pin index (may
        /// be shorter than pins).
        std::vector<std::vector<le::StaLibTableData>> pin_tables;
        /// @brief Each pin's CCS noise stages, by pin index (may be shorter
        /// than pins).
        std::vector<std::vector<StageBuild>> pin_stages;
        std::vector<le::StaLibPinGroupData> pin_groups;
        std::vector<le::StaLibPgPinData> pg_pins;
        /// @brief Each pin's power and ground rail, as indices into pg_pins
        /// (-1 for none); one entry per pin.
        std::vector<int> pin_power_pg;
        std::vector<int> pin_ground_pg;
        std::vector<ArcBuild> arcs;
        std::vector<le::StaLibSequentialData> sequentials;
        std::vector<le::StaLibModeData> modes;
        /// @brief Its own ocv_derate groups.
        std::vector<OcvDerateBuild> ocv_derates;
    };

    /// @brief One library group, ready to create. Ids of parents are set
    /// when it is created.
    struct LibraryBuild
    {
        le::StaLibraryData data{};
        /// @brief Its voltage_map entries, in SI.
        std::vector<le::StaLibVoltageData> voltages;
        std::vector<le::StaLibOperatingConditionsData> operating_conditions;
        std::vector<le::StaWireLoadData> wire_loads;
        std::vector<le::StaWireLoadSelectionData> wire_load_selections;
        /// @brief Its normalized_driver_waveform tables.
        std::vector<le::StaLibTableData> driver_waveforms;
        /// @brief Its library-level ocv_derate groups.
        std::vector<OcvDerateBuild> ocv_derates;
        std::vector<CellBuild> cells;
    };

    struct BuildOptions
    {
        ParseOptions parse;
        /// @brief Leave out CCS data (output current, receiver capacitance,
        /// driver waveforms) to save memory; StaLibrary.skipped lists "ccs".
        bool skip_ccs = false;
        /// @brief Leave out noise data (CCSN stages, noise immunity,
        /// propagated noise, steady-state current and resistance,
        /// hyperbolic noise); StaLibrary.skipped lists "noise".
        bool skip_noise = false;
        /// @brief Leave out LVF tables (every statistic but NOMINAL);
        /// StaLibrary.skipped lists "lvf". AOCV ocv_derate groups are kept.
        bool skip_lvf = false;
    };

    struct BuildResult
    {
        /// @brief Every library group of the file, in order.
        std::vector<LibraryBuild> libraries;
        /// @brief Syntax errors (STA-LIB-001…006) and library errors
        /// (STA-LIB-007…012, 014…016), each starting with `file:line: `.
        std::vector<Error> errors;
        bool ok() const { return errors.empty(); }
    };

    /// @brief The timing_sense a function's unateness in an arc's related pin gives.
    le::StaTimingSense timing_sense(Unateness unateness);

    /// @brief The timing_sense an arc's pin function gives (under its
    /// `when`, and through a latch's data_in when the function is the
    /// latch's state), whatever the library declared; NONE if it gives none.
    le::StaTimingSense arc_timing_sense(const CellBuild &cell, const ArcBuild &arc);

    /// @brief Builds a Liberty file. Fails only when it can't be read.
    Result<BuildResult> build_file(const std::string &path, const BuildOptions &options = {});

    /// @brief Builds Liberty text; `file` names it in errors and in StaLibrary.file.
    BuildResult build_text(std::string_view text, std::string_view file, const BuildOptions &options = {});

    /// @brief Creates a built library: the StaLibrary, then one batch per
    /// class. Fails, creating nothing, if a library of that name exists
    /// (STA-LIB-011) or LE refuses an object.
    Result<le::StaLibraryId> create_library(le::ext::WriteView &view, LibraryBuild build);
}
