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
//
// With depth derates (aocv_enabled) a cell's or net's own table, at the depth and
// distance of the paths through it, takes the place of the closest plain setting:
// -aocvm_guardband multiplies either, and increments are added after that. Each leaf and net
// has its own factors then, whichever path is looked at.
//
// In statistical timing a library's own table by distance (ocv_derate_distance_group) works like
// -pocvm_guardband: it multiplies a cell's derated delay and its deviation. Checks have no distance.

#include "delaycalc/delay_calc.hpp"
#include "graph/timing_graph.hpp"
#include "sdc/compiled.hpp"
#include "search/depth_derates.hpp"
#include "search/path_extents.hpp"
#include "search/path_use.hpp"
#include "search/spread.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sta::search
{
    class Derates
    {
    public:
        /// @brief `binding`: the corner's early and late ones, for derates on
        /// library cells. `root` is read while it runs; nothing is kept from it.
        /// Derates on objects that are gone are reported (STA-SRC-011).
        /// `sigmas`: how many standard deviations worse than its mean a path is
        /// taken (statistical_sigmas); 0: timing isn't statistical. `depth`: depth
        /// derates, which need the mode's `network` on the same graph.
        static std::shared_ptr<const Derates> build(const le::Root &root, const sdc::CompiledSdc &sdc, std::shared_ptr<const graph::TimingGraph> graph,
                                                    const std::shared_ptr<const graph::CornerBinding> (&binding)[2], util::MessageLog *messages, double sigmas = 0,
                                                    const DepthOptions &depth = {}, const ClockNetwork *network = nullptr, util::Executor *executor = nullptr);

        /// @brief With extents: `previous`, for leaves that have other cells in `now` than in
        /// `before`, the binding it was built from, with everything else the same: equal to build(), but
        /// only those leaves are looked at. `previous` itself where none of their derates differ; `edges`
        /// get those that do. Null when more may differ, such as the depth of paths.
        static std::shared_ptr<const Derates> rebound(const std::shared_ptr<const Derates> &previous, const std::shared_ptr<const graph::CornerBinding> (&before)[2],
                                                      const std::shared_ptr<const graph::CornerBinding> (&now)[2], std::vector<graph::EdgeId> &edges);

        double sigmas() const { return sigmas_; }
        /// @brief Whether depth derates are on, and then the depth and distance a leaf has.
        bool by_depth() const { return by_depth_; }
        /// @brief Whether timing is statistical and some leaf has a table by distance. Leaves have extents then too.
        bool by_distance() const { return by_distance_; }
        /// @brief Whether some factors go by where cells are and which paths go through them.
        bool by_extents() const { return by_depth_ || by_distance_; }
        /// @brief What a leaf's delays and deviations are multiplied by for the distance of the paths through it.
        double distance_factor(netlist::Index instance, int mm, int rf, PathUse use) const
        {
            return !by_distance_ ? 1.0 : by_distance_factors_[instance][static_cast<std::size_t>(4 * mm + 2 * rf + static_cast<int>(use))];
        }
        Extent extent(netlist::Index instance, PathUse use) const { return extents_->cells[static_cast<int>(use)][instance]; }
        /// @brief Whether some path goes through a leaf as part of a clock's way or of data.
        bool used(netlist::Index instance, PathUse use) const { return extents_->used[instance] >> static_cast<int>(use) & 1; }
        DerateSource source(netlist::Index instance, int mm, int rf, PathUse use) const
        {
            return static_cast<DerateSource>(sources_[instance] >> 2 * (4 * mm + 2 * rf + static_cast<int>(use)) & 3);
        }
        /// @brief A leaf's own factor, of any of its arcs.
        double cell_factor(netlist::Index instance, int mm, int rf, PathUse use) const { return arcs(false, instance)[static_cast<std::size_t>(4 * mm + 2 * rf + static_cast<int>(use))]; }
        /// @brief Depth derates are on, but no cell or net of the design has a table.
        bool no_depth_tables() const { return no_tables_; }
        /// @brief Warnings about the depth derates, by message: for whoever keeps the
        /// last ones to report only others.
        const std::vector<std::pair<std::string, std::string>> &notes() const { return notes_; }

        /// @brief An arc's delay with its derate, and an override's increment; `out` is
        /// the transition at its end.
        /// Everything that adds up or retraces arrivals gets delays here: ways
        /// are found again by comparing sums, which must round the same.
        double delay(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int in, int out, PathUse use) const
        {
            const double delay = delays.edge_delay(e, mm, in, out);
            const double with_derate = plain_ ? delay : derated(delays, delay, e, mm, out, use);
            return delays.overrides() ? with_derate + delays.added(e, mm, out) : with_derate;
        }
        double factor(graph::EdgeId e, int mm, int rf, PathUse use) const { return plain_ ? 1.0 : arc_factor(e, mm, rf, use); }
        /// @brief How delay() varies; nothing when timing isn't statistical.
        Spread spread(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int in, int out, PathUse use) const
        {
            if (sigmas_ == 0)
                return {};
            const double sigma = delays.sigma(e, mm, in, out);
            return sigma == 0 ? Spread{} : varied({.sigma = sigma, .third = delays.third(e, mm, in, out)}, e, mm, out, use);
        }
        /// @brief delay() of another delay than the graph's (one of a single path, with
        /// `crosstalk` in it), by another factor().
        double delay_of(const delaycalc::DelayCalc &delays, double delay, double crosstalk, graph::EdgeId e, int mm, int rf, PathUse use, double factor) const
        {
            const double with_derate = plain_ ? delay : derated(delay, crosstalk, e, mm, rf, use, factor);
            return with_derate + delays.added(e, mm, rf);
        }
        /// @brief The spread() of a delay that varies like this.
        Spread spread_of(const delaycalc::Variation &v, graph::EdgeId e, int mm, int rf, PathUse use) const { return sigmas_ == 0 || v.sigma == 0 ? Spread{} : varied(v, e, mm, rf, use); }
        /// @brief That of an early or late time no derate is for, such as a port's drive.
        Spread spread_of(const delaycalc::Variation &v, int mm) const { return sigmas_ == 0 ? Spread{} : limited({v.sigma * v.sigma, mm == delaycalc::late ? v.third : -v.third}, sigmas_); }
        /// @brief With depth derates: factor() for one path that has this depth and
        /// distance. `choice`: of the edge's cell or net, from depth_tables().
        double factor_at(graph::EdgeId e, int mm, int rf, PathUse use, const DepthTables::Choice &choice, const Extent &extent) const;
        const std::vector<DepthTable> &depth_tables() const { return tables_; }
        const PathExtents &extents() const { return *extents_; }
        /// @brief The part of delay() that is crosstalk, with its derate (-dynamic).
        double crosstalk(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int rf, PathUse use) const;
        /// @brief That of another delay than the graph's.
        double crosstalk(double delay, graph::EdgeId e, int mm, int rf, PathUse use) const;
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
        /// @brief The edges both graphs have whose factor isn't the one it was in `before`;
        /// nothing when anything else may differ.
        std::optional<std::vector<graph::EdgeId>> changed_edges(const Derates &before, const graph::GraphChanges &changes) const;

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
        // [early/late][transition][PathUse] in turn: Factors::arc of one leaf or net.
        using Own = std::array<double, 8>;
        const Factors &factors(graph::EdgeId e) const;
        double arc_factor(graph::EdgeId e, int mm, int rf, PathUse use) const;
        std::span<const double, 8> arcs(bool net, netlist::Index i) const;
        // A leaf's distance_factor()s, and its own factors with them.
        std::pair<Own, Own> with_distance(const DepthTables::Choice &choice, netlist::Index leaf) const;
        double derated(const delaycalc::DelayCalc &delays, double delay, graph::EdgeId e, int mm, int rf, PathUse use)  const;
        // `crosstalk`: the part of `delay` that it is. Not inline, so that every caller's product is rounded alike.
        double derated(double delay, double crosstalk, graph::EdgeId e, int mm, int rf, PathUse use, double factor) const;
        Spread varied(const delaycalc::Variation &v, graph::EdgeId e, int mm, int rf, PathUse use) const;

        std::shared_ptr<const graph::TimingGraph> graph_;
        double sigmas_ = 0;
        bool plain_ = true;
        bool by_library_cell_ = false;
        std::string unsupported_;
        // Each distinct set of factors, and each leaf's and net's.
        std::vector<Factors> sets_;
        std::vector<std::uint32_t> cells_, nets_;
        // Depth derates: they take the place of Factors::arc. No nets without a table for them.
        bool by_depth_ = false, no_tables_ = false;
        std::vector<Own> own_cells_, own_nets_;
        // With by_distance_, by leaf: its distance_factor()s, which are in own_cells_ too.
        bool by_distance_ = false;
        std::vector<Own> by_distance_factors_;
        // What an Own comes from beside its table; of each of sets_.
        struct Parts
        {
            double base[8], guardband[8], increment[8];
            bool operator==(const Parts &) const = default;
            double factor(int k, std::optional<double> table) const { return table.value_or(base[k]) * guardband[k] + increment[k]; }
        };
        std::vector<Parts> parts_;
        std::vector<DepthTable> tables_;
        bool same_parts(const Derates &other, const graph::GraphChanges &changes) const;
        // Shared by those for other cells (rebound()), which are mostly the same.
        std::shared_ptr<const PathExtents> extents_;
        // Some derates name library cells.
        bool named_library_cells_ = false;
        // Each leaf's source()s, two bits each in the order of Own.
        std::vector<std::uint16_t> sources_;
        std::vector<std::pair<std::string, std::string>> notes_;
    };
}
