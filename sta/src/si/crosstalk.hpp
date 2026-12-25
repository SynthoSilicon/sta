#pragma once
// Crosstalk of one scenario's nets (plan §5.10.3, STA-122): each net's
// neighbours, when they may switch with it, the noise they make on it and what that does
// to its delays, from timing worked out before.

#include "delaycalc/delay_calc.hpp"
#include "parasitics/cache.hpp"
#include "search/arrivals.hpp"
#include "si/aggressors.hpp"
#include "si/delta.hpp"
#include "si/exclusions.hpp"
#include "si/windows.hpp"
#include "util/error.hpp"
#include "util/parallel.hpp"

#include <memory>
#include <span>
#include <vector>

namespace sta::si
{
    struct CrosstalkOptions
    {
        AggressorLimits limits;
        WindowOptions windows;
        bool operator==(const CrosstalkOptions &) const = default;
    };

    /// @brief One neighbour in one case of a victim.
    struct CaseAggressor
    {
        Aggressor from;
        /// @brief Its ramp (canonical slew), and its swing over the victim's.
        double ramp = 0;
        double swing = 1;
        std::vector<SwitchingWindow> windows;
    };

    /// @brief Everything behind one load's delta, for a report.
    struct CaseDetail
    {
        double driver_ohms = 0;
        double victim_farads = 0;
        std::vector<CaseAggressor> aggressors;
        std::vector<Pulse> pulses; // at the load, per aggressor
        Delta delta;
    };

    /// @brief Works nets' crosstalk out. Reads what it is given, so that has to
    /// outlive it; safe to share between threads.
    class CrosstalkCalculator
    {
    public:
        /// @brief `root` is read while it is made only (the clock groups).
        CrosstalkCalculator(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const parasitics::ParasiticCache &parasitics,
                            const Exclusions &exclusions, const CrosstalkOptions &options);

        /// @brief The net edges of `net` that crosstalk changes, by edge.
        Result<std::vector<delaycalc::CrosstalkDelta>> net(netlist::Index net) const;
        /// @brief One edge's case; empty where the net has no aggressor then.
        Result<CaseDetail> detail(graph::EdgeId edge, int mm, int rf) const;

        /// @brief Another set of them means other windows for every net.
        const Windows::Pairs &clock_pairs() const { return windows_.pairs(); }

    private:
        struct Load
        {
            graph::EdgeId edge;
            std::uint32_t node;
        };
        struct Case;
        bool ideal_clock(graph::VertexId driver) const;
        double driver_ohms(graph::VertexId driver, int mm, int rf) const;
        double swing(netlist::Index net, int mm) const;
        double sharpest(netlist::Index net, int rf) const;
        std::vector<CaseAggressor> aggressors(const parasitics::NetRc &rc, netlist::Index net, int mm, int rf, double farads, double ramp) const;
        Result<Case> solve(graph::VertexId driver, int mm, int rf, std::span<const Load> loads) const;
        std::vector<Load> loads(graph::VertexId driver, const parasitics::NetRc &rc) const;

        const parasitics::ParasiticCache &parasitics_;
        const Exclusions &exclusions_;
        CrosstalkOptions options_;
        Windows windows_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
    };

    /// @brief A scenario's deltas. Immutable once made.
    class Crosstalk
    {
    public:
        /// @brief Every net's.
        static Result<std::shared_ptr<const Crosstalk>> run(const CrosstalkCalculator &calculator, std::size_t nets, util::Executor *executor);
        /// @brief run(), from the `previous` result, where only `changed` nets may
        /// differ. There are `nets`, of which the first `kept` are those there were:
        /// all others are in `changed`. Uses up `previous` when nobody else holds it.
        static Result<std::shared_ptr<const Crosstalk>> update(std::shared_ptr<const Crosstalk> previous, const CrosstalkCalculator &calculator, std::uint32_t kept,
                                                               std::size_t nets, std::span<const netlist::Index> changed, util::Executor *executor);

        /// @brief By edge; edges without one are left out. The same pointer while none changes.
        const std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>> &deltas() const { return deltas_; }

    private:
        void gather();

        std::vector<std::vector<delaycalc::CrosstalkDelta>> nets_;
        std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>> deltas_;
    };

    /// @brief The largest difference between two lists' delays, one missing being 0.
    double largest_change(std::span<const delaycalc::CrosstalkDelta> a, std::span<const delaycalc::CrosstalkDelta> b);
}
