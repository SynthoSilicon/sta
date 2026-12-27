#pragma once
// Where a mode's constant pins (ModeArcs::value()) get their value: from the user,
// from a tie cell, or through logic from other constant pins.

#include "graph/timing_graph.hpp"
#include "search/clock_network.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace sta::search
{
    struct Constant
    {
        enum class Origin : std::uint8_t
        {
            given, ///< set_case_analysis or set_logic_* (`by`)
            tie,   ///< an output that depends on nothing
            logic, ///< from others, `from`
            power, ///< the enable of an isolation cell whose signal comes from a supply that is off
        };
        graph::VertexId vertex = graph::none;
        /// @brief None for a pin whose case is rising or falling: it makes one transition only.
        std::optional<bool> value;
        Origin origin{};
        le::StaCaseAnalysisId by;
        /// @brief The given and tie pins it comes from, in order: enough of them to give the
        /// value, where others would too. At most `most_origins`, and whether there are more.
        std::vector<graph::VertexId> from;
        bool more = false;
    };
    inline constexpr std::size_t most_origins = 3;

    /// @brief The constant vertices, in order. `root` is only read while it runs.
    std::vector<Constant> constants(const le::Root &root, const ClockNetwork &network);
}
