#pragma once
// What changed in the database since the engine last compiled it (§5.12).
// The mutation listener appends here; the update pipeline takes the lot.

#include <le/extension.hpp>

#include <cstddef>
#include <mutex>
#include <vector>

namespace sta::incremental
{
    /// @brief Changes taken from a ChangeTracker.
    struct Changes
    {
        /// @brief Treat everything as changed (a file read, `link`, an overflow).
        bool everything = false;
        /// @brief StaAnalysis changed (or everything did): re-read the options.
        bool options_changed = false;
        /// @brief A library was read, deleted or changed (or everything
        /// did): what was bound to library cells must be bound again.
        bool libraries_changed = false;
        /// @brief A mode or constraint changed (or everything did): the
        /// modes' compiled constraints must be rebuilt (STA-036).
        bool constraints_changed = false;
        /// A corner, supply voltage or scenario changed.
        bool scenarios_changed = false;
        std::vector<le::ChangeLogEntry> entries;
    };

    /// @brief Whether a change of this class is a change of a library.
    bool is_library_class(le::ChangeKlass klass);
    /// @brief Whether a change of this class can change where cells are.
    bool is_place_class(le::ChangeKlass klass);
    /// @brief StaCorner, StaSupplyVoltage, StaVoltageException, StaCellVariation, StaDepthDerate, StaScenario or one of a scenario's children.
    bool is_scenario_class(le::ChangeKlass klass);
    /// @brief Whether a change of this class is a change of a mode's
    /// constraints: StaMode and every constraint class (plan §5.4.4). Each
    /// constraint class adds itself here.
    bool is_constraint_class(le::ChangeKlass klass);
    /// @brief RcCorner or NetParasitics (the core parasitics classes, §5.6).
    bool is_parasitics_class(le::ChangeKlass klass);
    /// @brief Whether a change of this class can change the linked netlist:
    /// the logical netlist or Placements. (Its options are compared instead.)
    bool is_netlist_class(le::ChangeKlass klass);

    /// @brief Whether a change of this class can change which supply a pin has
    /// (plan §5.11.2) or a supply's state (§5.11.3): the upf extension's domains, supplies,
    /// connections, strategies, switches, port attributes and power states.
    bool is_power_intent_class(le::ChangeKlass klass);

    /// @brief What sta_run and SPICE correlation store: no input of timing.
    inline constexpr le::ChangeKlass result_classes[] = {le::ChangeKlass::StaSnapshot, le::ChangeKlass::StaSummary, le::ChangeKlass::StaPath, le::ChangeKlass::StaClockCheck,
                                                          le::ChangeKlass::StaPathStep, le::ChangeKlass::StaGlitch, le::ChangeKlass::StaNeighbour,
                                                          le::ChangeKlass::StaCorrelationRun, le::ChangeKlass::StaCorrelationResult,
                                                          le::ChangeKlass::StaMessage, le::ChangeKlass::StaDelayCalculation, le::ChangeKlass::StaDelayNeighbour,
                                                          le::ChangeKlass::StaViolation};
    bool is_result_class(le::ChangeKlass klass);
    /// @brief Whether timing depends on objects of this class.
    bool is_input_class(le::ChangeKlass klass);

    /// @brief Collects database changes between updates. Thread-safe: the
    /// listener runs on whichever thread made the change.
    class ChangeTracker
    {
    public:
        /// @brief Past this many pending entries, the tracker keeps only
        /// `everything`, so a long session without updates stays bounded.
        static constexpr std::size_t max_entries = std::size_t{1} << 20;

        /// @brief Records one listener call.
        void note(const le::ext::MutationEvent &event);
        /// @brief Returns what changed since the last take() and clears it.
        Changes take();
        /// @brief Whether anything is pending.
        bool empty() const;
        /// @brief Pending entries (0 when only `everything` is pending).
        std::size_t size() const;

    private:
        mutable std::mutex mutex_;
        Changes pending_;
    };
}
