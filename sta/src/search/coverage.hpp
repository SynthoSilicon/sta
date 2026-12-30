#pragma once
// Which of the design's timing checks are ever timed, and why the others aren't
// (plan §5.8.9). A check is there whatever the scenarios make of it: a library's
// setup or hold time, a limit on a clock's pulse, an output port's two analyses,
// and what the constraints ask for between pins.

#include "graph/timing_graph.hpp"
#include "search/slacks.hpp"
#include "upf/voltages.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace sta::search
{
    enum class CoverKind : std::uint8_t
    {
        setup,
        hold,
        recovery,
        removal,
        gate_setup, ///< the enable of a clock-gating cell, or of a plain cell that gates a clock
        gate_hold,
        data_setup, ///< data against other data
        data_hold,
        nochange_setup,
        nochange_hold,
        output_setup, ///< an output port
        output_hold,
        pulse_high, ///< PulseKind's
        pulse_low,
        period,
        skew,
    };
    /// @brief By CoverKind.
    inline constexpr std::array<const char *, 16> cover_kinds{"setup", "hold", "recovery", "removal", "gate_setup", "gate_hold", "data_setup", "data_hold",
                                                              "nochange_setup", "nochange_hold", "output_setup", "output_hold", "pulse_high", "pulse_low", "period", "skew"};

    /// @brief A check of the design: the same in every scenario. Rising and falling data, and a
    /// library's `when` conditions, are one.
    struct DesignCheck
    {
        netlist::Index pin = netlist::none;
        CoverKind kind{};
        /// @brief The clock's or the other data's pin; none for an output port's and a pulse's.
        netlist::Index related = netlist::none;

        friend auto operator<=>(const DesignCheck &, const DesignCheck &) = default;
    };
    struct Covered
    {
        DesignCheck check;
        /// @brief Whether some path or pulse is compared with it.
        bool timed = false;
    };

    /// @brief The checks a scenario has, in order. `root` is read while it runs.
    std::vector<Covered> covered(const le::Root &root, const Slacks &slacks, util::Executor *executor);

    /// @brief Why a check isn't timed in a scenario.
    enum class Untimed : std::uint8_t
    {
        off,                 ///< a supply is off in the mode's power state
        disabled,            ///< set_disable_timing
        constant,            ///< a pin is constant: set_case_analysis, set_logic, a tie cell, isolation
        condition,           ///< constants at the cell's other pins leave nothing to pass
        false_path,          ///< every path is false
        clocks_apart,        ///< set_clock_groups
        stopped,             ///< set_sense -stop_propagation
        no_clock,            ///< no clock gets to the pin it is checked against, or that launches the data
        no_delay,            ///< a port without an input or output delay, or not for this analysis
        delay_without_clock, ///< its input or output delay names no clock
        not_connected,       ///< a pin nothing drives
        black_box,           ///< data comes from a cell without timing
        loop,                ///< a combinational loop is cut on the way
        preset_clear,        ///< data only gets there through preset and clear, without async_pin_to_output_paths
        no_library_time,     ///< the corner's libraries don't have the check, or the arc to it
        gate_unclear,        ///< a plain cell that gates a clock, whose function doesn't say when it is open
        pulse_unknown,       ///< clocks get there, but there is no pulse, or no clock both pins share
        analysis_off,        ///< the scenario doesn't do setup, or hold
        other,
        absent, ///< the scenario has no such check
    };
    struct UntimedInfo
    {
        const char *name;
        const char *meaning;
    };
    /// @brief By Untimed, but for `absent`.
    inline constexpr std::array<UntimedInfo, 19> untimed_reasons{{
        {"off", "a supply is off in the mode's power state (UPF)"},
        {"disabled", "set_disable_timing"},
        {"constant", "a pin is constant: set_case_analysis, set_logic, a tie cell or isolation"},
        {"condition", "constants at the cell's other pins leave nothing to pass"},
        {"false_path", "every path to it is false: set_false_path"},
        {"clocks_apart", "only between clocks that set_clock_groups keeps apart"},
        {"stopped", "set_sense -stop_propagation"},
        {"no_clock", "no clock gets to a clock pin it needs"},
        {"no_delay", "a port has no set_input_delay or set_output_delay for it"},
        {"delay_without_clock", "a port's input or output delay has no clock"},
        {"not_connected", "nothing drives a pin"},
        {"black_box", "data comes from a cell without timing"},
        {"loop", "a combinational loop is cut on the way"},
        {"preset_clear", "data comes only through preset and clear, without async_pin_to_output_paths"},
        {"no_library_time", "the corner's libraries don't have its time, or a delay on the way"},
        {"gate_unclear", "a cell gates the clock, but nothing says at which level: set_clock_gating_check -high or -low"},
        {"pulse_unknown", "the clocks there make no pulse that is known, or share none with the other pin"},
        {"analysis_off", "no scenario does this analysis"},
        {"other", "something else"},
    }};

    /// @brief What makes it so. The pointers are into the database.
    struct Tie
    {
        netlist::Index instance;
        friend auto operator<=>(const Tie &, const Tie &) = default;
    };
    struct SupplyOff
    {
        netlist::Index supply;
        friend auto operator<=>(const SupplyOff &, const SupplyOff &) = default;
    };
    struct IsolatedBy
    {
        le::UpfIsolationId strategy;
        friend bool operator==(const IsolatedBy &, const IsolatedBy &) = default;
    };
    using CauseObject = std::variant<std::monostate, const le::StaDisableTimingData *, const le::StaCaseAnalysisData *, le::StaExceptionId, const le::StaClockGroupsData *,
                                     const le::StaClockSenseData *, const le::StaIoDelayData *, Tie, SupplyOff, IsolatedBy>;
    struct Cause
    {
        Untimed why = Untimed::other;
        /// @brief Where that is, which may be far before the check; none where it says nothing.
        netlist::Index pin = netlist::none;
        CauseObject by;
    };

    struct CoverageInputs
    {
        /// @brief A scenario's.
        const Slacks &slacks;
        /// @brief The cells its leaves have.
        const netlist::LeafCells &leaves;
        /// @brief async_pin_to_output_paths.
        bool preset_clear = false;
        /// @brief The mode's; null for none.
        const power::PowerState *power = nullptr;
        util::Executor *executor = nullptr;
    };
    /// @brief Why each of these checks isn't timed in a scenario that times none of them: the first
    /// reason found, back from the check. Where there are several ways to a pin, what is
    /// missing on one goes before what is switched off on another. Works the arrivals out once
    /// more when the mode has exceptions. `root` is read while it runs.
    Result<std::vector<Cause>> why_untimed(const le::Root &root, const CoverageInputs &in, std::span<const DesignCheck> checks);
}
