#pragma once
// Crosstalk of one scenario's nets (plan §5.10.3, STA-122): each net's
// neighbours, when they may switch with it, the noise they make on it and what that does
// to its delays, from timing worked out before.

#include "delaycalc/delay_calc.hpp"
#include "search/path_switching.hpp"
#include "si/delta.hpp"
#include "si/net_reader.hpp"
#include "util/error.hpp"
#include "util/parallel.hpp"

#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sta::si
{
    /// @brief One neighbour in one case of a victim, or its small ones together.
    struct CaseAggressor
    {
        /// @brief Of small ones together: no net, and `couplings` has each by how far it swings.
        Aggressor from;
        /// @brief Its ramp (canonical slew), and its swing over the victim's.
        double ramp = 0;
        double swing = 1;
        std::vector<SwitchingWindow> windows;
        /// @brief The small ones together (AggressorLimits), each with its windows, and their nets. Empty for a
        /// neighbour on its own.
        std::vector<SmallNeighbour> small;
        std::vector<netlist::Index> small_nets;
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
    class CrosstalkCalculator : public NetReader
    {
    public:
        using NetReader::NetReader;

        /// @brief The net edges of `net` that crosstalk changes, by edge.
        Result<std::vector<delaycalc::CrosstalkDelta>> net(netlist::Index net) const;
        /// @brief One edge's case; empty where the net has no aggressor then. `own`: for one path, which
        /// switches the net at its own time.
        Result<CaseDetail> detail(graph::EdgeId edge, int mm, int rf, const search::PathSwitching *own = nullptr) const;

    private:
        friend class PathCrosstalkCalculator;
        struct Case;
        bool ideal_clock(graph::VertexId driver) const;
        double driver_ohms(graph::VertexId driver, int mm, int rf) const;
        std::vector<CaseAggressor> aggressors(const parasitics::NetRc &rc, netlist::Index net, int mm, int rf, double farads, double ramp) const;
        Result<Case> solve(graph::VertexId driver, int mm, int rf, std::span<const Load> loads) const;
        Result<Case> solve(graph::EdgeId edge, int mm, int rf) const; // for its load only
        // What that does to the load `k`, which `edge` goes to, when the driver has this ramp.
        Delta delta(const Case &solved, std::size_t k, graph::EdgeId edge, int mm, int rf, double ramp) const;
        // When a path switches the driver of `edge`, and an aggressor of its transition switches.
        Switching switching_of(graph::EdgeId edge, int mm, int rf, const search::PathSwitching &own) const;
        Switching switching(netlist::Index aggressor, int mm, int rf) const;
        // The windows of an aggressor, and of each small one, from when they switch, in that order.
        std::vector<Switching> switchings(const CaseAggressor &a, int mm, int rf) const;
        void set_windows(CaseAggressor &a, const Switching &victim, std::span<const Switching> own) const;
    };

    /// @brief The deltas of detail() for one path after another. What only depends on the net is worked out once, and
    /// the same switching gives what it gave before: a search's paths share most of their nets. It
    /// reads nothing that changes. Not for several threads at once.
    class PathCrosstalkCalculator
    {
    public:
        explicit PathCrosstalkCalculator(std::shared_ptr<const CrosstalkCalculator> calculator);
        ~PathCrosstalkCalculator();
        /// @brief None when the net can't be solved.
        std::optional<search::PathNoise> operator()(graph::EdgeId edge, int mm, int rf, const search::PathSwitching &own);

    private:
        // At the most this many are kept: some hundred MB.
        static constexpr std::size_t most_solved = 20000, most_results = 1000000;
        struct Key
        {
            graph::EdgeId edge;
            int mm, rf;
            search::PathSwitching own;
            bool operator==(const Key &) const = default;
        };
        struct Hash
        {
            std::size_t operator()(const Key &k) const;
        };
        struct Solved;

        std::shared_ptr<const CrosstalkCalculator> calculator_;
        std::unordered_map<Key, std::unique_ptr<Solved>, Hash> solved_; // with no switching in the key
        std::unordered_map<Key, std::optional<search::PathNoise>, Hash> results_;
    };

    /// @brief A calculator's detail(), with what that needs. Null without crosstalk.
    class CaseDetails
    {
    public:
        CaseDetails() = default;
        explicit CaseDetails(std::shared_ptr<const CrosstalkCalculator> calculator) : calculator_(std::move(calculator)) {}
        explicit operator bool() const { return calculator_ != nullptr; }
        const std::shared_ptr<const CrosstalkCalculator> &calculator() const { return calculator_; }
        Result<CaseDetail> operator()(graph::EdgeId edge, int mm, int rf, const search::PathSwitching *own = nullptr) const { return calculator_->detail(edge, mm, rf, own); }

    private:
        std::shared_ptr<const CrosstalkCalculator> calculator_;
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
