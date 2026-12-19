#pragma once
// The engine's compiled view of the loaded libraries (plan §5.1.2): what
// delay calculation reads, built from the StaLib* objects and sharing their
// arrays, so it can be read without the session lock.

#include "liberty/function.hpp"

#include <le/extension.hpp>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sta::liberty
{
    /// @brief The values a table can be looked up by; each table picks
    /// those its variables name, in its own index order.
    struct TableArgs
    {
        double input_transition = 0;      // input_net_transition, input_transition_time
        double output_load = 0;           // total_output_net_capacitance
        double related_transition = 0;    // related_pin_transition
        double constrained_transition = 0; // constrained_pin_transition
        double related_output_load = 0;   // related_out_total_output_net_capacitance
        double normalized_voltage = 0;    // normalized_voltage (a driver waveform's)
        double path_depth = 0;            // path_depth (AOCV)
        double path_distance = 0;         // path_distance (AOCV; m)
        double input_voltage = 0;         // input_voltage (CCSN dc_current)
        double output_voltage = 0;        // output_voltage (CCSN dc_current), iv_output_voltage
        double input_noise_width = 0;     // input_noise_width
        double input_noise_height = 0;    // input_noise_height
    };

    /// @brief One vector of a vector table: times (SI, absolute) and, at
    /// each, the current (CCS output current; SI, positive into the output
    /// for a rising one) or the voltage (CCSN output voltage and propagated
    /// noise; SI). The other span is empty.
    struct CcsVector
    {
        double reference_time = 0;
        std::span<const double> times;
        std::span<const double> currents;
        std::span<const double> voltages;
        bool empty() const { return times.empty(); }
    };

    class CompiledTable
    {
    public:
        CompiledTable() = default;
        explicit CompiledTable(const le::StaLibTableData &data);

        le::StaTableKind kind() const { return kind_; }
        le::StaTableStatistic statistic() const { return statistic_; }
        le::StaSigmaType sigma_type() const { return sigma_type_; }
        /// @brief An ocv_derate_factors table's types.
        le::StaOcvRfType rf_type() const { return rf_type_; }
        le::StaOcvDerateType derate_type() const { return derate_type_; }
        le::StaOcvPathType path_type() const { return path_type_; }
        std::size_t dimensions() const { return dims_; }
        /// @brief Its driver_waveform_name (a normalized driver waveform's).
        const std::string &name() const { return name_; }
        /// @brief Its when (a pin receiver_capacitance table's).
        const std::string &when() const { return when_; }
        /// @brief The table's value (SI) at `args`, interpolated linearly and
        /// extrapolated past its ends. 0 for a CCS output current table.
        double lookup(const TableArgs &args) const;

        /// @brief The value at `args` with every argument clamped to its
        /// index's range (AOCV tables aren't extrapolated).
        double lookup_clamped(TableArgs args) const;

        /// @brief Whether it holds vectors (CCS output current, CCSN output
        /// voltage or propagated noise).
        bool is_ccs() const { return !offsets_.empty(); }
        /// @brief Its index_1 to index_3: the grid of a vector table (empty
        /// past the grid's last axis).
        std::span<const double> axis(std::size_t i) const { return {index_[i].begin(), index_[i].end()}; }
        /// @brief Its variable_1 to variable_3 (a vector table's grid
        /// variables, then TIME when there is room).
        le::StaTableVariable variable(std::size_t i) const { return variables_[i]; }
        /// @brief A vector table's vector at grid point (i, j, k); empty when
        /// the library gave none there, or a coordinate is out of range.
        CcsVector vector(std::size_t i, std::size_t j = 0, std::size_t k = 0) const;

    private:
        le::StaTableKind kind_{};
        le::StaTableStatistic statistic_{};
        le::StaSigmaType sigma_type_{};
        le::StaOcvRfType rf_type_{};
        le::StaOcvDerateType derate_type_{};
        le::StaOcvPathType path_type_{};
        std::size_t dims_ = 0;
        std::array<le::StaTableVariable, 3> variables_{};
        std::array<le::SharedArray<double>, 3> index_;
        le::SharedArray<double> values_;
        std::string name_;
        std::string when_;
        le::SharedArray<double> reference_times_;
        le::SharedArray<unsigned int> offsets_;
        le::SharedArray<double> times_;
        le::SharedArray<double> currents_;
        le::SharedArray<double> voltages_;
    };

    /// @brief A CCS noise stage of a pin or an arc, with its tables
    /// (dc_current, output_voltage_rise/fall, propagated_noise_high/low).
    struct CompiledCcsnStage
    {
        le::StaCcsnStageKind kind{};
        std::string name;
        bool is_needed = true;
        bool is_inverting = false;
        bool is_pass_gate = false;
        le::StaCcsnStageType stage_type{};
        std::optional<double> miller_cap_rise;
        std::optional<double> miller_cap_fall;
        std::string when;
        std::vector<CompiledTable> tables;

        /// @brief Its table of `kind`, or null.
        const CompiledTable *table(le::StaTableKind kind) const;
    };

    /// @brief A noise region's hyperbolic noise immunity coefficients
    /// (height_coefficient, area_coefficient, width_coefficient), in SI.
    struct HyperbolicNoise
    {
        double height = 0; // V
        double area = 0;   // V*s
        double width = 0;  // s
    };

    /// @brief A power or ground pin and its supply.
    struct CompiledPgPin
    {
        le::StaLibPgPinId id;
        std::string name;
        le::StaPgType pg_type{};
        std::string voltage_name;
        /// @brief Its voltage from the library's voltage_map; empty when its
        /// voltage_name isn't given.
        std::optional<double> voltage;
    };

    struct CompiledPin
    {
        le::StaLibPinId id;
        std::string name;
        le::StaPinDirection direction{};
        double rise_capacitance = 0;
        double fall_capacitance = 0;
        std::optional<double> max_capacitance;
        std::optional<double> max_transition;
        std::optional<double> max_fanout;
        bool is_clock = false;
        /// @brief Its function, parsed; null when it has none.
        std::shared_ptr<const Function> function;
        /// @brief The function's truth table when it has at most
        /// truth_table_variables variables; null otherwise.
        std::shared_ptr<const TruthTable> truth_table;
        /// @brief Its three_state condition, parsed; null when it has none.
        std::shared_ptr<const Function> three_state;
        /// @brief Its receiver_capacitance tables (CCS), each with its when.
        std::vector<CompiledTable> receiver_tables;
        /// @brief Its driver waveforms, as indices into the library's
        /// driver_waveforms(); -1 for the library's default (or none).
        int driver_waveform_rise = -1;
        int driver_waveform_fall = -1;
        /// @brief Its power and ground rails, as indices into the cell's
        /// pg_pins; -1 for none.
        int power_pin = -1;
        int ground_pin = -1;
        std::string input_signal_level;
        std::string output_signal_level;
        bool level_shifter_data_pin = false;
        bool level_shifter_enable_pin = false;
        bool isolation_cell_data_pin = false;
        bool isolation_cell_enable_pin = false;
        bool switch_pin = false;
        bool always_on = false;
        /// @brief Its CCS noise stages (ccsn_first_stage, ccsn_last_stage,
        /// input_ccb, output_ccb).
        std::vector<CompiledCcsnStage> ccsn_stages;
        /// @brief Its hyperbolic noise immunity by region: high, low,
        /// above_high, below_low.
        std::array<std::optional<HyperbolicNoise>, 4> hyperbolic_noise;

        /// @brief Its input_ccb or output_ccb named `name`, or null.
        const CompiledCcsnStage *ccb(std::string_view name) const;
    };

    /// @brief The most variables a pin's function has for it to get a truth table.
    inline constexpr std::size_t truth_table_variables = 16;

    struct CompiledArc
    {
        le::StaLibArcId id;
        int from_pin = -1; // index into the cell's pins; -1 for none
        int to_pin = -1;
        le::StaTimingType timing_type{};
        le::StaTimingSense timing_sense{};
        /// @brief Its AOCV depth: ocv_arc_depth of its timing group, else
        /// its cell's, else its library's (1 by default).
        double ocv_arc_depth = 1;
        std::vector<CompiledTable> tables;
        /// @brief Its timing group's ccsn_first_stage and ccsn_last_stage.
        std::vector<CompiledCcsnStage> ccsn_stages;
        /// @brief steady_state_resistance by region: high, low, above_high,
        /// below_low (ohm).
        std::array<std::optional<double>, 4> steady_state_resistance;
        bool tied_off = false;
        /// @brief Its referenced CCS noise: active_input_ccb,
        /// active_output_ccb and propagating_ccb names.
        std::vector<std::string> active_input_ccbs;
        std::vector<std::string> active_output_ccbs;
        std::vector<std::string> propagating_ccbs;
        /// @brief Its when condition, as written (empty for none).
        std::string when;

        /// @brief The arc's nominal table of `kind`, or null.
        const CompiledTable *table(le::StaTableKind kind) const;
        /// @brief Its LVF table of `kind` and `statistic` for late (or
        /// early) arrivals: the one with that sigma_type, else the
        /// early_and_late one; null when there's neither.
        const CompiledTable *variation(le::StaTableKind kind, le::StaTableStatistic statistic, bool late) const;
    };

    /// @brief An ocv_derate group's ocv_derate_factors tables.
    struct CompiledOcvDerate
    {
        std::string name;
        std::vector<CompiledTable> tables;

        /// @brief The derate factor for a rising (or falling) transition, a
        /// late (or early) arrival on a clock (or data) path at `depth` and
        /// `distance` (m), from the table that matches most specifically
        /// (rise or fall over rise_and_fall, then clock or data over
        /// clock_and_data), clamped to its indexes; empty when none matches.
        std::optional<double> factor(bool rise, bool late, bool clock, double depth, double distance) const;
    };

    struct CompiledCell
    {
        le::StaLibCellId id;
        std::string name;
        double area = 0;
        bool dont_use = false;
        le::StaRegisterClass register_class{};
        bool is_clock_gate = false;
        /// @brief Its AOCV and LVF distance derate groups, as indices into
        /// the library's ocv_derates(); -1 for none.
        int ocv_derate = -1;
        int ocv_derate_distance = -1;
        bool is_level_shifter = false;
        le::StaLevelShifterType level_shifter_type{};
        bool is_isolation_cell = false;
        bool is_clock_isolation_cell = false;
        bool always_on = false;
        le::StaSwitchCellType switch_cell_type{};
        bool is_retention_cell = false;
        std::vector<CompiledPgPin> pg_pins;
        std::vector<CompiledPin> pins;

        /// @brief A pin's power (or ground) supply voltage: its rail's
        /// voltage; empty when it has no rail or the rail has no voltage.
        std::optional<double> rail_voltage(const CompiledPin &pin, bool power) const;
        std::vector<CompiledArc> arcs;

        /// @brief Index into pins, or -1.
        int pin(std::string_view name) const;

    private:
        friend class CompiledLibrary;
        std::unordered_map<std::string, int> pin_index_;
    };

    class CompiledLibrary
    {
    public:
        /// @brief Compiles one library from its objects.
        static std::shared_ptr<const CompiledLibrary> compile(const le::Root &root, le::StaLibraryId id);

        le::StaLibraryId id() const { return id_; }
        const std::string &name() const { return name_; }
        /// @brief The library's StaLibraryData as compiled (thresholds, units, defaults).
        const le::StaLibraryData &data() const { return data_; }
        const std::vector<CompiledCell> &cells() const { return cells_; }
        /// @brief Every ocv_derate group: the library's and each cell's.
        const std::vector<CompiledOcvDerate> &ocv_derates() const { return ocv_derates_; }
        /// @brief An ocv_derate group by a cell's index, or null for -1.
        const CompiledOcvDerate *ocv_derate(int index) const
        {
            return index >= 0 && static_cast<std::size_t>(index) < ocv_derates_.size() ? &ocv_derates_[index] : nullptr;
        }
        /// @brief Its normalized driver waveforms.
        const std::vector<CompiledTable> &driver_waveforms() const { return driver_waveforms_; }
        /// @brief The driver waveform a pin's index names (-1: the default,
        /// the one without a name), or null when there is none.
        const CompiledTable *driver_waveform(int index) const;
        /// @brief A cell by name, or null.
        const CompiledCell *cell(std::string_view name) const;
        /// @brief A voltage_map entry's voltage, or empty.
        std::optional<double> voltage(std::string_view name) const;

    private:
        le::StaLibraryId id_;
        std::string name_;
        le::StaLibraryData data_{};
        std::vector<CompiledCell> cells_;
        std::vector<CompiledTable> driver_waveforms_;
        std::vector<CompiledOcvDerate> ocv_derates_;
        std::unordered_map<std::string, int> cell_index_;
        std::unordered_map<std::string, double> voltages_;
    };

    /// @brief Every loaded library, compiled. Immutable: a change makes a new one.
    class CompiledLibraries
    {
    public:
        /// @brief Compiles the libraries in `root`, reusing those of
        /// `previous` that still exist unchanged (same id and generation),
        /// unless `everything` says any may have changed.
        static std::shared_ptr<const CompiledLibraries> compile(const le::Root &root, const CompiledLibraries *previous,
                                                                bool everything);

        const std::vector<std::shared_ptr<const CompiledLibrary>> &libraries() const { return libraries_; }
        /// @brief A library by name, or null.
        const CompiledLibrary *library(std::string_view name) const;

    private:
        std::vector<std::shared_ptr<const CompiledLibrary>> libraries_;
    };
}
