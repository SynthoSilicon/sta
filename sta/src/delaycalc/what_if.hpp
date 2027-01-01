#pragma once
// Delays around one leaf if it had another cell: worked out from a DelayCalc
// without changing it. Its nets get other pin capacitances, so everything that
// drives them and every load on them is timed again; so is the leaf, and one
// more level of cells for the slews they then get. Beyond that everything
// is taken to stay as it is, and crosstalk everywhere.

#include "delaycalc/delay_calc.hpp"
#include "parasitics/cache.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sta::delaycalc
{
    /// @brief The leaf, and what it would have in the early and late library: cells
    /// netlist::alike() to those it has there.
    struct OtherCell
    {
        netlist::Index instance = netlist::none;
        const le::liberty::CompiledCell *cell[2] = {};
        const le::liberty::CompiledLibrary *library[2] = {};
        /// @brief Those of `cell` that are interpolated, which they need.
        std::shared_ptr<const InterpolatedCell> interpolated[2];
    };

    class WhatIf
    {
    public:
        /// @brief `rc`: what `base` was made from, still as it was then. `frozen(vertex)`:
        /// those that keep their timing, whatever happens. All of them are only read, and `root`.
        /// An error when a net's RC can't be timed.
        static Result<WhatIf> run(const le::Root &root, const DelayCalc &base, const parasitics::ParasiticCache &rc, OtherCell other,
                                  const std::function<bool(graph::VertexId)> &frozen);

        /// @brief The vertices timed again, each after those before it.
        std::span<const graph::VertexId> vertices() const { return order_; }
        bool timed_again(graph::VertexId v) const { return slews_.contains(v); }
        /// @brief How much more a port's drive adds to what arrives there from a clock edge.
        double more_drive_delay(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const;
        /// @brief A check's arc as it would be, or null: it is disabled.
        const le::liberty::CompiledArc *check_arc(std::uint32_t check, int mm) const;

        // What edge_timing() asks for: DelayCalc's, where nothing is different.
        const graph::TimingGraph &graph() const { return base_->graph(); }
        EdgeTiming edge(graph::EdgeId e) const
        {
            const auto it = edges_.find(e);
            return it == edges_.end() ? base_->edge(e) : it->second;
        }
        double slew(graph::VertexId v, int mm, int rf) const
        {
            const auto it = slews_.find(v);
            return it == slews_.end() ? base_->slew(v, mm, rf) : it->second[mm][rf];
        }
        const CrosstalkDelta *crosstalk(graph::EdgeId e) const { return base_->crosstalk(e); }
        const Overrides *overrides() const { return base_->overrides(); }
        const Options &options() const { return base_->options(); }
        bool ideal(netlist::Index net) const { return base_->ideal(net); }
        double ideal_slew(netlist::Index net, int mm, int rf) const { return base_->ideal_slew(net, mm, rf); }
        const Thresholds &thresholds(int mm, netlist::Index instance) const
        {
            return instance == other_.instance ? thresholds_[mm] : base_->thresholds(mm, instance);
        }
        const le::liberty::CompiledArc *arc(graph::EdgeId e, int mm) const;
        parasitics::PiModel driver_load(graph::VertexId driver, int mm, int rf) const;
        WireModel wire_model(graph::EdgeId e, int mm, int rf) const;
        double load(graph::VertexId driver, int mm, int rf) const { return wires_.contains(driver) ? driver_load(driver, mm, rf).total() : base_->load(driver, mm, rf); }
        const WireMoments *wire(graph::EdgeId e, int mm, int rf) const;
        /// @brief A cell in another's place has the same supplies.
        const graph::NetCrossing *crossing(graph::EdgeId e, int mm) const { return base_->crossing(e, mm); }
        const Wave *wave(graph::VertexId driver, int mm, int rf) const;
        const le::liberty::CompiledPin *lib_pin(netlist::Index pin, int mm) const;
        const CurrentTable *currents(const le::liberty::CompiledArc &arc, int out_rf) const
        {
            for (const auto &made : other_.interpolated)
                if (const CurrentTable *found = made && options().currents ? made->currents(arc, out_rf) : nullptr)
                    return found;
            return base_->currents(arc, out_rf);
        }
        bool pins_in_wire(netlist::Index net, int mm, int rf) const { return base_->pins_in_wire(net, mm, rf); }
        const Thresholds &transition_measure() const { return base_->transition_measure(); }

    private:
        using Cases = std::array<std::array<double, 2>, 2>;
        // What a driver of one of the leaf's nets sees.
        struct Wire
        {
            bool resistive[2][2] = {};
            parasitics::PiModel pi[2][2]; // else one capacitance
        };

        WhatIf(const DelayCalc &base, OtherCell other) : base_(&base), other_(std::move(other)) {}
        double pin_capacitance(netlist::Index pin, int mm, int rf) const;
        Result<void> reduce(const parasitics::ParasiticCache &rc, graph::VertexId driver);
        void drive_port(const le::Root &root, netlist::Index port);
        // Of an arc case's delay (Options::moments).
        double mean_shift(const le::liberty::CompiledArc &arc, const Thresholds &th, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &r) const;
        void time(graph::VertexId v);

        const DelayCalc *base_;
        OtherCell other_;
        Thresholds thresholds_[2];
        std::vector<graph::VertexId> order_;
        std::unordered_map<graph::VertexId, Cases> slews_;
        std::unordered_map<graph::EdgeId, EdgeTiming> edges_;
        std::unordered_map<graph::VertexId, std::array<std::array<Wave, 2>, 2>> waves_; // of slews_, with currents
        std::unordered_map<graph::VertexId, Wire> wires_;
        std::unordered_map<graph::EdgeId, std::array<std::array<WireMoments, 2>, 2>> moments_;
        std::unordered_map<netlist::Index, PortDrive> drives_;
    };
}
