#pragma once
// One scenario's set_timing_derate factors (plan §5.9.1, STA-110): what each
// arc's delay and each library check is multiplied by, early and late, on
// clock paths and on data paths. Delay calculation knows nothing of them, so
// the same delays serve both kinds of path.
//
// Each case (cell, net or check; early or late; transition; clock or data) is
// settled on its own: the closest setting of the object wins, and increments
// are added to it. Immutable once built: share it.
//
// With statistical timing they carry how many standard deviations a path is
// taken at too, and what a cell's or check's own deviation is multiplied by:
// plain derates leave it alone, -pocvm_guardband scales delay and deviation, and
// -pocvm_coefficient_scale_factor the deviation only.

#include "delaycalc/delay_calc.hpp"
#include "graph/timing_graph.hpp"
#include "sdc/compiled.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sta::search
{
    /// @brief What an arc is part of.
    enum class PathUse : std::uint8_t
    {
        clock, ///< a clock's network, up to the clock pin it ends at
        data,  ///< data, from the launching clock pin on
    };

    class Derates
    {
    public:
        /// @brief `binding`: the corner's early and late ones, for derates on
        /// library cells. `root` is read while it runs; nothing is kept from it.
        /// Derates on objects that are gone are reported (STA-SRC-011).
        /// `sigmas`: how many standard deviations worse than its mean a path is
        /// taken (statistical_sigmas); 0: timing isn't statistical.
        static std::shared_ptr<const Derates> build(const le::Root &root, const sdc::CompiledSdc &sdc, std::shared_ptr<const graph::TimingGraph> graph,
                                                    const std::shared_ptr<const graph::CornerBinding> (&binding)[2], util::MessageLog *messages, double sigmas = 0);

        double sigmas() const { return sigmas_; }

        /// @brief An arc's delay with its derate, and an override's increment; `out` is
        /// the transition at its end.
        /// Everything that adds up or retraces arrivals gets delays here: ways
        /// are found again by comparing sums, which must round the same.
        double delay(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int in, int out, PathUse use) const
        {
            const double delay = delays.edge(e).delay[mm][in][out];
            const double with_derate = plain_ ? delay : derated(delays, delay, e, mm, out, use);
            return delays.overrides() ? with_derate + delays.added(e, mm, out) : with_derate;
        }
        double factor(graph::EdgeId e, int mm, int rf, PathUse use) const { return plain_ ? 1.0 : factors(e).arc[mm][rf][static_cast<int>(use)]; }
        /// @brief The square of delay()'s standard deviation; 0 when timing isn't statistical.
        double variance(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int in, int out, PathUse use) const
        {
            if (sigmas_ == 0)
                return 0;
            const double sigma = delays.sigma(e, mm, in, out);
            return sigma == 0 ? 0 : varied(sigma, e, mm, out, use);
        }
        /// @brief The part of delay() that is crosstalk, with its derate (-dynamic).
        double crosstalk(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int rf, PathUse use) const;
        /// @brief A library check's: late for setup and recovery, early for hold
        /// and removal, by the data's transition.
        double check_factor(netlist::Index instance, int mm, int rf) const { return plain_ ? 1.0 : sets_[cells_[instance]].check[mm][rf]; }

        /// @brief What the check's standard deviation is multiplied by.
        double check_sigma_factor(netlist::Index instance, int mm, int rf) const { return plain_ ? 1.0 : sets_[cells_[instance]].check_sigma[mm][rf]; }

        /// @brief The derates STA can't apply, for an error; empty for none.
        const std::string &unsupported() const { return unsupported_; }

        /// @brief Whether some are of library cells, so that the leaves' cells count.
        bool by_library_cell() const { return by_library_cell_; }

        /// @brief Whether every factor is the same, of what the graphs have in common
        /// where they differ by `changes`.
        bool same_as(const Derates &other, const graph::GraphChanges &changes) const;

    private:
        friend class DerateBuilder;
        struct Factors
        {
            double arc[2][2][2]; // [early/late][transition][PathUse]
            double check[2][2];
            double crosstalk[2][2][2]; // a net's deltas
            double sigma[2][2][2];     // a cell's standard deviations
            double check_sigma[2][2];
            bool operator==(const Factors &) const = default;
        };
        const Factors &factors(graph::EdgeId e) const;
        // Not inline, so that every caller's product is rounded alike.
        double derated(const delaycalc::DelayCalc &delays, double delay, graph::EdgeId e, int mm, int rf, PathUse use) const;
        double varied(double sigma, graph::EdgeId e, int mm, int rf, PathUse use) const;

        std::shared_ptr<const graph::TimingGraph> graph_;
        double sigmas_ = 0;
        bool plain_ = true;
        bool by_library_cell_ = false;
        std::string unsupported_;
        // Each distinct set of factors, and each leaf's and net's.
        std::vector<Factors> sets_;
        std::vector<std::uint32_t> cells_, nets_;
    };
}
