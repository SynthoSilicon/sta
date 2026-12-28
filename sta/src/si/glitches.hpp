#pragma once
// Glitches on one scenario's nets (plan §5.10.4, STA-123): the noise neighbours
// make on a net that is held at a rail, at each of its receivers, against what
// the receiver bears.

#include "si/gate_glitch.hpp"
#include "si/holding.hpp"
#include "si/net_reader.hpp"
#include "util/parallel.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sta::si
{
    inline constexpr std::array noise_regions{NoiseRegion::above_low, NoiseRegion::below_high, NoiseRegion::above_high, NoiseRegion::below_low};

    /// @brief What the stored glitches call a region.
    le::StaGlitchType glitch_type(NoiseRegion region);

    struct GlitchOptions
    {
        CrosstalkOptions neighbours;
        /// @brief glitch_min_height: the limit where the library gives none.
        double min_height = 0.3;
        /// @brief The regions to work out: a bit per NoiseRegion.
        unsigned regions = 0xf;
        /// @brief follow_glitches: whether those higher than their receiver bears are followed
        /// through the gates, where their libraries say what comes out.
        bool follow = true;
    };

    /// @brief Where a receiver's limit is from.
    enum class GlitchLimit : unsigned char
    {
        table,  ///< its cell's noise_immunity_* tables
        curve,  ///< its pin's hyperbolic_noise_*
        option, ///< glitch_min_height of its supply
    };

    /// @brief One receiver's worst glitch in one region.
    struct Glitch
    {
        /// @brief The net edge that ends at the receiver.
        graph::EdgeId edge = graph::none;
        NoiseRegion region = NoiseRegion::above_low;
        /// @brief Volts from the rail, and how long above half of that.
        double height = 0;
        double width = 0;
        /// @brief The highest one it bears at that width: infinite for none.
        double limit = 0;
        GlitchLimit from = GlitchLimit::option;

        /// @brief Of one that is higher than that and followed: whether it dies out, or else the first
        /// pin it gets to where it may do harm, or beyond which it can't be followed (maybe the receiver).
        bool dies_out = false;
        graph::VertexId reaches = graph::none;

        double slack() const { return limit - height; }
        bool fails() const { return slack() < 0 && !dies_out; }
    };

    /// @brief What is behind one glitch, for a report.
    struct GlitchDetail
    {
        Glitch glitch;
        /// @brief The analysis it is of, delaycalc::early or late.
        int mm = 0;
        HoldingResistance holding;
        struct Neighbour
        {
            netlist::Index net;
            double farads;
            double ramp;
            /// @brief The height of its noise alone, and what it adds to the glitch.
            double height, adds;
            /// @brief Its supply, and when its ramp starts, as in CombinedGlitch.
            double swing, start;
            /// @brief Where it couples, by the nodes of the net's RC.
            std::vector<Injection> couplings;
        };
        std::vector<Neighbour> neighbours;
        /// @brief Its course at the receiver.
        GlitchWave wave;
    };

    /// @brief How many nets have a neighbour to get a glitch from.
    struct CoupledNets
    {
        std::size_t nets = 0; ///< in the design
        /// @brief Those with a coupling capacitance to another net of the design.
        std::size_t coupled = 0;
        /// @brief Those with only an estimate's, to neighbours nobody knows.
        std::size_t estimated = 0;
        bool operator==(const CoupledNets &) const = default;
    };
    /// @brief Counted at these RC corners (early's and late's): a net counts when it has one at either.
    CoupledNets coupled_nets(const parasitics::ParasiticCache &parasitics, std::size_t nets, std::span<const std::optional<le::RcCornerId>> corners);

    /// @brief Works nets' glitches out, from neighbours that are known only: an estimate's
    /// coupling to unknown ones is capacitance to ground here. Reads what it is given, so that has to
    /// outlive it; safe to share between threads.
    class GlitchCalculator : public NetReader
    {
    public:
        GlitchCalculator(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const parasitics::ParasiticCache &parasitics,
                         const Exclusions &exclusions, const GlitchOptions &options);

        struct Net
        {
            std::vector<Glitch> glitches; ///< those higher than 0
            /// @brief The regions, a bit each, in which a neighbour disturbs it but nothing says how
            /// strongly it is held.
            unsigned unheld = 0;
        };
        Result<Net> net(netlist::Index net) const;
        /// @brief One of net()'s glitches again, with its neighbours.
        Result<GlitchDetail> detail(const Glitch &glitch) const;

        /// @brief Every net's glitches, by net: net i's start at `first[i]`.
        struct All
        {
            std::span<const Glitch> glitches;
            std::span<const std::size_t> first; // one more than there are nets
        };
        /// @brief `glitch`, which is higher than its receiver bears, with `dies_out` or `reaches`
        /// (GlitchOptions::follow). At each receiver after the first the net's own glitch is added
        /// to what comes, whenever either is there. Where the one of `glitch`'s analysis dies out, the
        /// other analysis's is followed too, and returned instead when it fails.
        Result<Glitch> followed(const Glitch &glitch, const All &all) const;

    private:
        // What may disturb a held net by one transition, and when.
        struct Neighbours
        {
            std::vector<Aggressor> aggressors;
            std::vector<double> ramps; // 0: not known
            std::vector<double> swings;
            std::vector<GlitchPlacement> placements;
            std::vector<std::uint8_t> apart;
        };
        struct Case;
        // A net's supply: its driver's, else that of any of its pins (a port has none), or 0.
        double rail(netlist::Index net, int mm) const;
        Neighbours neighbours(const parasitics::NetRc &rc, int mm, int rf, double farads) const;
        std::optional<HoldingResistance> holding(graph::VertexId driver, int mm, NoiseRegion region, double farads) const;
        Result<Case> solve(graph::VertexId driver, int mm, NoiseRegion region, std::span<const Load> loads) const;
        void limit(Glitch &glitch, int mm) const;
        // Whether a glitch at a receiver may do harm there: a register may store it, or it leaves the design.
        bool harmful(graph::VertexId receiver, int mm) const;
        // What comes out of a receiver's cell, by the driver it comes out of and the region.
        struct Output
        {
            graph::VertexId driver;
            NoiseRegion region;
            GlitchWave wave;
        };
        // Nothing where the library doesn't say.
        std::optional<std::vector<Output>> through(graph::VertexId receiver, int mm, NoiseRegion region, const GlitchWave &wave) const;
        // `out`, the glitch `wave` of one analysis, after following it.
        Glitch follow(Glitch out, const GlitchWave &wave, int mm, const All &all) const;
        // The two analyses, or only early where late is the same.
        std::span<const int> analyses() const;
        // Whether what is read of both analyses is the same on every net.
        bool alike() const;

        GlitchOptions glitch_options_;
        bool alike_ = false;
    };

    /// @brief A scenario's glitches, and what they were made from.
    class Glitches
    {
    public:
        static Result<std::shared_ptr<const Glitches>> run(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals,
                                                           std::shared_ptr<const parasitics::ParasiticCache> parasitics, Exclusions exclusions,
                                                           const GlitchOptions &options, util::Executor *executor);

        /// @brief By net, then by driver, region and receiver.
        const std::vector<Glitch> &all() const { return all_; }
        /// @brief Nets that weren't checked: what drives them doesn't say how strongly.
        const std::vector<netlist::Index> &unheld() const { return unheld_; }
        Result<GlitchDetail> detail(const Glitch &glitch) const { return calculator_.detail(glitch); }
        const search::Arrivals &arrivals() const { return *arrivals_; }

    private:
        Glitches(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, std::shared_ptr<const parasitics::ParasiticCache> parasitics,
                 Exclusions exclusions, const GlitchOptions &options);

        std::shared_ptr<const search::Arrivals> arrivals_;
        std::shared_ptr<const parasitics::ParasiticCache> parasitics_;
        Exclusions exclusions_;
        GlitchCalculator calculator_;
        std::vector<Glitch> all_;
        std::vector<netlist::Index> unheld_;
    };
}
