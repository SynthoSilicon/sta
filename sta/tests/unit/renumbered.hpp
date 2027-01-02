// What a graph kept over edits calls the vertices, edges, ... of a new one: the same in
// the same order, but for those of deleted leaves and nets, which only it has.

#pragma once

#include "graph/timing_graph.hpp"
#include "netlist/flat_netlist.hpp"

#include <cstdint>
#include <ranges>
#include <vector>

namespace sta::test
{
    /// @brief A kept one's numbers in a new one, where deleted ones have none.
    class Renumbered
    {
    public:
        static constexpr std::uint32_t none = graph::none;
        static_assert(graph::none == netlist::none);

        Renumbered() = default;
        template <typename Range, typename Deleted>
        Renumbered(const Range &kept, Deleted deleted)
        {
            for (const auto &x : kept)
                to_.push_back(deleted(x) ? none : count_++);
        }
        std::uint32_t operator[](std::uint32_t i) const { return i == none ? none : to_[i]; }
        /// @brief How many aren't deleted.
        std::uint32_t count() const { return count_; }
        std::uint32_t size() const { return static_cast<std::uint32_t>(to_.size()); }
        /// @brief The numbers of those.
        auto live() const
        {
            return std::views::iota(0u, size()) | std::views::filter([this](std::uint32_t i) { return to_[i] != none; });
        }
        template <typename Range>
        std::vector<std::uint32_t> all(const Range &kept) const
        {
            std::vector<std::uint32_t> out;
            for (const std::uint32_t i : kept)
                out.push_back((*this)[i]);
            return out;
        }

    private:
        std::vector<std::uint32_t> to_;
        std::uint32_t count_ = 0;
    };

    struct NetlistNumbers
    {
        Renumbered instances, pins, nets;
        explicit NetlistNumbers(const netlist::FlatNetlist &kept)
            : instances(kept.instances(), [](const auto &x) { return x.deleted(); }), pins(kept.pins(), [](const auto &x) { return x.deleted; }),
              nets(kept.nets(), [](const auto &x) { return x.deleted; })
        {
        }
    };

    struct GraphNumbers : NetlistNumbers
    {
        Renumbered vertices, edges;
        explicit GraphNumbers(const graph::TimingGraph &kept)
            : NetlistNumbers(kept.netlist()), vertices(kept.vertices(), [&](const auto &v) { return kept.netlist().pins()[v.pin].deleted; }),
              edges(kept.edges(), [](const auto &e) { return e.removed; })
        {
        }
    };
}
