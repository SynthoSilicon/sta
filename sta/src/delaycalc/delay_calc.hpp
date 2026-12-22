#pragma once
// Delay calculation for one scenario (plan §5.7): every delay
// edge's delay and output slew per (min/max, input transition, output
// transition), each vertex's slew, and the loads and drives they used.
// A net's wire comes from its NetParasitics at the scenario's RC corner. One
// with resistance is reduced once per driver, with the pins' capacitances at
// their nodes: to a pi model, which sets the effective capacitance its cell
// arcs are looked up at, and to moments at each load, which give the wire's
// delay and slew. A lumped network, a set_load on the net and a net without
// either (timed with its pins only, §5.6.4) are one capacitance.
//
// Computed level by level in parallel (each vertex's incoming edges and
// slew in one task), so the result is the same for any thread count.
// Immutable once run: share it.

#include "delaycalc/ceff.hpp"
#include "delaycalc/nldm.hpp"
#include "delaycalc/wire.hpp"
#include "graph/timing_graph.hpp"
#include "parasitics/cache.hpp"
#include "sdc/compiled.hpp"
#include "util/error.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::delaycalc
{
    inline constexpr double no_value = std::numeric_limits<double>::quiet_NaN();

    /// @brief One edge's timing: NaN where the edge has no such transition
    /// (or is disabled in the scenario, or its mode doesn't pass it).
    struct EdgeTiming
    {
        double delay[2][2][2]; // [min_max][in_rf][out_rf]
        double slew[2][2][2];
        /// @brief How far its table lookups extrapolated, as a fraction of the
        /// axis span (0: inside every table).
        double beyond = 0;
        /// @brief An effective capacitance didn't settle (its last value is used).
        bool unsettled = false;

        bool has(int mm, int in_rf, int out_rf) const { return delay[mm][in_rf][out_rf] == delay[mm][in_rf][out_rf]; }
    };

    /// @brief What a top input port is driven by, and what it gives.
    enum class DriveKind : std::uint8_t
    {
        none,             ///< nothing set: slew 0, no delay
        driving_cell,     ///< set_driving_cell
        resistance,       ///< set_drive
        input_transition, ///< set_input_transition
    };

    struct PortDrive
    {
        DriveKind kind[2][2] = {}; // [min_max][rf]
        /// @brief Added to the port's arrival (driving cell, set_drive).
        double delay[2][2] = {};
        /// @brief The port's slew, canonical.
        double slew[2][2] = {};
    };

    /// @brief A port's drive for arrivals from one clock edge only
    /// (`set_driving_cell -clock`, `set_input_transition -clock`), one per
    /// port and edge.
    struct ClockDrive
    {
        netlist::Index port = netlist::none;
        std::string clock;
        bool clock_fall = false;
        PortDrive drive;
    };

    struct Options
    {
        double coupling_factor = 1.0;
        double extrapolation_warn = 0.25;
        bool disable_tristate = false;
        /// @brief The thresholds SDC transitions are measured between
        /// (transition_lower_pct and _upper_pct, as fractions).
        double transition_lower = 0.1;
        double transition_upper = 0.9;
        /// @brief Wires as one pole at the Elmore delay (wire_delay_model elmore).
        bool elmore = false;
    };

    /// @brief A vertex of an ideal clock network (search::ClockNetwork):
    /// its transitions as SDC gives them ([min_max][rf]); NaN where
    /// set_clock_transition doesn't set one (an ideal net's, else 0).
    struct IdealSlew
    {
        graph::VertexId vertex = graph::none;
        double transition[2][2];
    };

    struct Inputs
    {
        std::shared_ptr<const graph::TimingGraph> graph;
        /// @brief The corner's early and late bindings.
        std::shared_ptr<const graph::CornerBinding> binding[2];
        std::shared_ptr<const parasitics::ParasiticCache> parasitics;
        /// @brief The RC corner for early and late analysis; empty: there are none.
        std::optional<le::RcCornerId> rc_corner[2];
        /// @brief The mode's compiled constraints (may be null).
        std::shared_ptr<const sdc::CompiledSdc> sdc;
        /// @brief The corner's late libraries, for set_driving_cell.
        std::vector<const liberty::CompiledLibrary *> libraries;
        /// @brief What owns the bindings' and `libraries`' libraries; the
        /// result keeps it.
        std::shared_ptr<const liberty::CompiledLibraries> library_owner;
        /// @brief The ideal clock networks' slews, by vertex.
        std::vector<IdealSlew> clock_slews;
        /// @brief The transitions each edge passes in the mode, by edge
        /// (search::ModeArcs: bit `2 * in + out`); null: all.
        std::shared_ptr<const std::vector<std::uint8_t>> passes;
        /// @brief Where arrivals start inside the design (clock sources, pins
        /// with input delays): both transitions happen there.
        std::vector<graph::VertexId> starts;
        Options options;
    };

    struct Stats
    {
        std::size_t edges = 0;
        std::size_t nets = 0;
        /// @brief Signal nets with no RC at the scenario's late RC corner.
        std::size_t nets_without_rc = 0;
        /// @brief Edges whose lookups extrapolated beyond the warning fraction.
        std::size_t extrapolated_edges = 0;
        /// @brief Edges with an effective capacitance that didn't settle.
        std::size_t unsettled_edges = 0;
    };

    class DelayCalc
    {
    public:
        /// @brief Runs delay calculation. `root` is read while it runs (the
        /// constraint objects); nothing is kept from it. Warnings go to
        /// `messages`: extrapolation (STA-DLY-001), a driving cell that can't
        /// be used (STA-DLY-005); and the info message STA-DLY-002 for nets
        /// without RC; and STA-DLY-007 for effective capacitances that
        /// didn't settle. Fails when a net's RC can't be timed: it doesn't
        /// connect a driver to every pin (STA-DLY-006), or its moments can't
        /// be worked out (STA-PAR-001, STA-PAR-002).
        static Result<std::shared_ptr<const DelayCalc>> run(const le::Root &root, const Inputs &inputs, util::Executor *executor,
                                                            util::MessageLog *messages);

        const graph::TimingGraph &graph() const { return *graph_; }
        /// @brief A vertex's slew (canonical): the worst over the transitions
        /// that happen on its incoming edges (max for late, min for early), or its port's drive, or on an
        /// ideal clock network set_clock_transition's. 0 when nothing reaches it.
        double slew(graph::VertexId v, int mm, int rf) const { return slews_[v].v[mm][rf]; }
        const EdgeTiming &edge(graph::EdgeId e) const { return edges_[e]; }
        /// @brief The capacitance a driver vertex sees: the net's wire, and every
        /// other pin and port on it.
        double load(graph::VertexId driver, int mm, int rf) const;
        /// @brief The same as the pi model the driver sees: for a net timed
        /// without resistance, load() as one capacitance.
        parasitics::PiModel driver_load(graph::VertexId driver, int mm, int rf) const;
        /// @brief The moments at a net edge's load, or null for a net timed
        /// without resistance (or ideal).
        const WireMoments *wire(graph::EdgeId e, int mm, int rf) const;
        /// @brief The thresholds of a leaf's library in the early or late
        /// binding; a top port's (`netlist::none`) are 50% for delays and the
        /// transition_*_pct options for slews.
        const Thresholds &thresholds(int mm, netlist::Index instance) const
        {
            return instance == netlist::none ? port_thresholds_ : library_thresholds_[leaf_thresholds_[mm][instance]];
        }
        /// @brief What given and reported transitions are measured between.
        const Thresholds &transition_measure() const { return port_thresholds_; }
        /// @brief The arc a cell edge has in the early or late binding, or null.
        const liberty::CompiledArc *arc(graph::EdgeId e, int mm) const;
        const Options &options() const { return options_; }
        /// @brief A net's capacitance: wire plus every pin and port (DRV).
        double net_capacitance(netlist::Index net, int mm, int rf) const { return nets_[net].total[mm][rf]; }
        double wire_capacitance(netlist::Index net, int mm, int rf) const { return nets_[net].wire[mm][rf]; }
        /// @brief Whether a net has RC (NetParasitics or a set_load on the net).
        bool has_rc(netlist::Index net, int mm) const { return nets_[net].rc[mm]; }
        /// @brief Load pins on a net plus set_port_fanout_number on its output ports (DRV).
        std::uint32_t fanout(netlist::Index net) const { return nets_[net].fanout; }
        bool ideal(netlist::Index net) const { return nets_[net].ideal; }
        /// @brief A top input port's drive (by flat pin), or null.
        const PortDrive *drive(netlist::Index port) const;
        const std::vector<ClockDrive> &clock_drives() const { return clock_drives_; }
        /// @brief What a port's drive adds to an arrival from a clock edge
        /// (an empty name: from no clock): the drive set for that edge, else the
        /// one set for any. 0 for none, and for a pin.
        double drive_delay(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const;
        const Stats &stats() const { return stats_; }

    private:
        struct Slews
        {
            double v[2][2];
        };
        struct NetLoad
        {
            double wire[2][2] = {};
            double total[2][2] = {};
            bool rc[2] = {};
            bool ideal = false;
            std::uint32_t fanout = 0;
            /// @brief set_ideal_transition on the net's pins: the ideal slew.
            double ideal_slew[2][2] = {};
        };

        // A driver's net, reduced: per case, whether it is timed with
        // resistance (a set_load replaces it), and what the driver sees.
        struct Reduced
        {
            bool resistive[2][2] = {};
            parasitics::PiModel pi[2][2];
        };
        struct LoadMoments
        {
            WireMoments at[2][2];
        };

        std::shared_ptr<const graph::TimingGraph> graph_;
        std::shared_ptr<const graph::CornerBinding> binding_[2];
        std::shared_ptr<const liberty::CompiledLibraries> library_owner_;
        Options options_;
        // Each library's thresholds, worked out once per run; each leaf's
        // index into them, per early/late binding.
        Thresholds port_thresholds_;
        std::vector<Thresholds> library_thresholds_;
        std::vector<std::uint32_t> leaf_thresholds_[2];
        // Nets timed with resistance: each driver vertex's index into
        // reduced_ and each net edge's into load_moments_, or none.
        std::vector<std::uint32_t> driver_reduced_;
        std::vector<std::uint32_t> edge_moments_;
        std::vector<Reduced> reduced_;
        std::vector<LoadMoments> load_moments_;
        std::vector<Slews> slews_;
        std::vector<EdgeTiming> edges_;
        std::vector<NetLoad> nets_;
        // A driver's own pin capacitance, subtracted from its net's total.
        std::vector<Slews> own_cap_;
        std::vector<std::pair<netlist::Index, PortDrive>> drives_;
        std::vector<ClockDrive> clock_drives_;
        Stats stats_;
        friend class Calculator;
    };
}
