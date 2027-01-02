#pragma once
// Cells that a corner may time with a library for other voltages than their supplies'
// (StaVoltageException, plan §5.11.4), such as third-party IP with few libraries.

#include "graph/timing_graph.hpp"
#include "upf/supplies.hpp"
#include "upf/voltages.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::power
{
    /// @brief The cells that a corner's voltage exceptions name.
    class VoltageExceptions
    {
    public:
        VoltageExceptions() = default;
        /// @brief Names that match no cell of the design go to `messages` (STA-UPF-028).
        VoltageExceptions(const le::Root &root, le::StaCornerId corner, const netlist::FlatNetlist &netlist, const netlist::LeafCells &cells, util::MessageLog *messages = nullptr);

        /// @brief Whether they name no cell of the design.
        bool empty() const { return !any_; }
        /// @brief What of them names nothing in the design, such as "-cells X* matches no library cell in the design".
        const std::vector<std::string> &unused() const { return unused_; }
        bool covers(Index leaf) const { return any_ && covered_[leaf]; }
        /// @brief Whether a corner's exceptions would name one leaf if it had the library cell `cell`.
        static bool cover(const le::Root &root, le::StaCornerId corner, const netlist::FlatNetlist &netlist, Index leaf, std::string_view cell);

    private:
        std::vector<bool> covered_; // by leaf
        std::vector<std::string> unused_;
        bool any_ = false;
    };

    /// @brief A power pin of a cell whose library is for another voltage than its supply has.
    struct OtherVoltage
    {
        Index leaf = none;
        const le::liberty::CompiledLibrary *library = nullptr;
        std::string pin;
        Index supply = none;
        double volts = 0, library_volts = 0;
    };
    /// @brief Those of the leaves in `binding.other_voltage`, a scenario's binding for early or late
    /// analysis, with the supplies' voltages in the scenario.
    std::vector<OtherVoltage> other_voltages(const Supplies &supplies, std::span<const SupplyVoltage> volts, const graph::CornerBinding &binding, bool late);
}
