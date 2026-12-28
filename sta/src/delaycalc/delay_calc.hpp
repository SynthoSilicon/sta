#pragma once
// Delay calculation for one scenario (plan §5.7): every delay
// edge's delay and output slew per (min/max, input transition, output
// transition), each vertex's slew, and the loads and drives they used.
// A net's wire comes from its NetParasitics at the scenario's RC corner. One
// with resistance is reduced once per driver, with the pins' capacitances at
// their nodes: to a pi model, which sets the effective capacitance its cell
// arcs are looked up at, and to moments at each load, which give the wire's
// delay and slew. With Options::currents, cells with output currents are
// current sources (current_source.hpp): they drive those wires with their waveforms, not
// ramps, and see their receivers' capacitances change as these switch. A lumped network, a set_load on the net and a net without
// either (timed with its pins only, §5.6.4) are one capacitance.
//
// Computed level by level in parallel (each vertex's incoming edges and
// slew in one task), so the result is the same for any thread count.
// Immutable once run: share it. update() makes the next result out of the
// last one, working out again only what a change gets to; it is equal bit for
// bit to a run().

#include "delaycalc/overrides.hpp"
#include "delaycalc/ceff.hpp"
#include "delaycalc/current_source.hpp"
#include "delaycalc/interpolated_cell.hpp"
#include "delaycalc/nldm.hpp"
#include "delaycalc/packed_timing.hpp"
#include "delaycalc/variation.hpp"
#include "delaycalc/wire.hpp"
#include "graph/timing_graph.hpp"
#include "parasitics/cache.hpp"
#include "sdc/compiled.hpp"
#include "util/error.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <span>
#include <string_view>
#include <unordered_map>
#include <set>
#include <utility>
#include <vector>

namespace sta::delaycalc
{
    /// @brief The standard deviation of an edge's delays: NaN where
    /// nothing says how they vary; negative where nothing does but the input's
    /// slew varies (Options::transitions), which alone gives net edges one.
    struct EdgeVariation
    {
        double sigma[2][2][2]; // [min_max][in_rf][out_rf]
    };
    /// @brief Their third central moments (Options::moments): 0 where nothing says it.
    struct EdgeSkew
    {
        double third[2][2][2];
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
        /// @brief The delay's standard deviation: the largest of the driving
        /// cell's arcs. 0 without statistical timing, or where nothing says it.
        double sigma[2][2] = {};
        /// @brief The slew's, in step with it (Options::transitions).
        double slew_sigma[2][2] = {};
        /// @brief The delay's third central moment, the worst of them: the largest late, the smallest early.
        double third[2][2] = {};
        /// @brief The port's slew, canonical.
        double slew[2][2] = {};
        /// @brief The set_driving_cell it is of (driving_cell).
        le::StaDrivingCellId cell[2][2] = {};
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
        /// @brief Cells as current sources where their library has output currents
        /// (delay_calc_model ccs, or auto when a library has any).
        bool currents = false;
        /// @brief Whether a cell without them is worth a warning (ccs).
        bool currents_expected = false;
        /// @brief Whether delays have a standard deviation (statistical_timing),
        /// and the corner's variations for cells without LVF tables.
        bool statistical = false;
        /// @brief Whether it is an error when nothing says how any cell varies (on, rather than auto).
        bool variation_expected = false;
        std::vector<CellVariation> variations;
        /// @brief Whether slews vary too, and carry over into the next stage (statistical_transitions).
        bool transitions = false;
        /// @brief Whether the libraries' moments count (lvf_moments): a delay is then the mean, with their
        /// mean shift, and has a third moment too.
        bool moments = false;

        bool operator==(const Options &) const = default;
    };

    /// @brief A vertex of an ideal clock network (search::ClockNetwork):
    /// its transitions as SDC gives them ([min_max][rf]); NaN where
    /// set_clock_transition doesn't set one (an ideal net's, else 0).
    struct IdealSlew
    {
        graph::VertexId vertex = graph::none;
        double transition[2][2];
    };

    /// @brief What neighbours switching with a net add to one net edge
    /// ([min_max][rf]): 0 or more late, 0 or less early.
    struct CrosstalkDelta
    {
        graph::EdgeId edge = graph::none;
        double delay[2][2] = {};
        double slew[2][2] = {};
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
        /// @brief Crosstalk, by edge, each once; null: none.
        std::shared_ptr<const std::vector<CrosstalkDelta>> crosstalk;
        /// @brief The scenario's overrides, of this graph; null: none.
        std::shared_ptr<const Overrides> overrides;
        /// @brief The current tables of `library_owner`; only read with Options::currents.
        std::shared_ptr<const CurrentTables> currents;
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
        /// @brief With statistical timing: cell edges whose every delay has a
        /// standard deviation, those with one that hasn't, and those whose cell
        /// has a distance table for it (ocv_derate_distance_group), which isn't used.
        std::size_t varied_edges = 0;
        std::size_t unvaried_edges = 0;
        std::size_t distance_edges = 0;
        /// @brief With Options::moments: cell edges whose library gives moments, and those with a skewness
        /// of 1 or more either way, which counts as less.
        std::size_t moment_edges = 0;
        std::size_t skewed_edges = 0;
        /// @brief With Options::currents: cell edges timed from output currents alone, and those with
        /// a delay from a table, for want of them.
        std::size_t current_edges = 0;
        std::size_t table_edges = 0;
    };

    /// @brief What an update changed, for what is worked out from the delays.
    struct DelayChanges
    {
        /// @brief Everything may have: it was a full run.
        bool full = false;
        /// @brief Where the graph is another one. The lists below leave out what is
        /// new in it, and edges that only come from another driver.
        graph::GraphChanges graph;
        /// @brief Edges whose EdgeTiming or added() changed, and vertices whose slew
        /// did, or an overridden check there. Maybe repeated.
        std::vector<graph::EdgeId> edges;
        std::vector<graph::VertexId> slews;
        /// @brief Top ports (flat pins) whose drive_delay() changed.
        std::vector<netlist::Index> ports;
        /// @brief Nets whose wire or loads may have changed.
        std::vector<netlist::Index> nets;
        /// @brief How many vertices were worked out.
        std::size_t vertices = 0;
    };

    class DelayCalc
    {
    public:
        /// @brief Runs delay calculation. `root` is read while it runs (the
        /// constraint objects); nothing is kept from it. Warnings go to
        /// `messages`: extrapolation (STA-DLY-001), a driving cell that can't
        /// be used (STA-DLY-005); and the info message STA-DLY-002 for nets
        /// without RC; and STA-DLY-007 for effective capacitances that
        /// didn't settle; with statistical timing STA-VAR-002 to STA-VAR-004,
        /// for what has no variation; with Options::currents STA-DLY-010 and STA-DLY-011, for how
        /// many cells have currents. Fails when a net's RC can't be timed: it
        /// doesn't connect a driver to every pin (STA-DLY-006), or its moments
        /// can't be worked out (STA-PAR-001, STA-PAR-002); and with statistical
        /// timing when nothing says how any cell varies (STA-VAR-001).
        static Result<std::shared_ptr<const DelayCalc>> run(const le::Root &root, const Inputs &inputs, util::Executor *executor,
                                                            util::MessageLog *messages);

        /// @brief run(), from the `previous` result: `nets` are those whose RC
        /// network changed since it was made. Every other input is compared with
        /// what `previous` read. Falls back to a full run when an input of
        /// everything changed (a graph graph::difference() can't tell apart, which
        /// arcs a binding has, the options, the RC corners),
        /// or when more than `full_above` vertices would be worked out. Uses up
        /// `previous` when nobody else holds it, and copies it otherwise.
        static Result<std::shared_ptr<const DelayCalc>> update(const le::Root &root, std::shared_ptr<const DelayCalc> previous, const Inputs &inputs,
                                                               std::span<const netlist::Index> nets, std::size_t full_above, util::Executor *executor,
                                                               util::MessageLog *messages, DelayChanges &changes);

        const graph::TimingGraph &graph() const { return *graph_; }
        /// @brief A vertex's slew (canonical): the worst over the transitions
        /// that happen on its incoming edges (max for late, min for early), or its port's drive, or on an
        /// ideal clock network set_clock_transition's. 0 when nothing reaches it.
        double slew(graph::VertexId v, int mm, int rf) const { return slews_[v].v[mm][rf]; }
        EdgeTiming edge(graph::EdgeId e) const { return edges_[e].unpacked(); }
        /// @brief One case of edge().
        double edge_delay(graph::EdgeId e, int mm, int in_rf, int out_rf) const { return edges_[e].delay(mm, in_rf, out_rf); }
        /// @brief What the user gives for delays, transitions and checks, or null. The
        /// delays and slews here have the absolute ones in them; added() is apart, for
        /// what comes after derates.
        const Overrides *overrides() const { return overrides_.get(); }
        /// @brief An override's increment on an edge's delay, after its derate.
        double added(graph::EdgeId e, int mm, int rf) const
        {
            const Overrides::Given *given = overrides_ ? overrides_->delay(e) : nullptr;
            return given ? given->added[mm][rf] : 0.0;
        }
        /// @brief A delay's standard deviation, with what its input slew's brings (Options::transitions,
        /// which alone gives nets one): 0 without statistical timing, and where nothing says it.
        double sigma(graph::EdgeId e, int mm, int in_rf, int out_rf) const
        {
            if (variation_.empty())
                return 0;
            const double s = variation_[e].sigma[mm][in_rf][out_rf];
            return s == s ? std::abs(s) : 0;
        }
        /// @brief A delay's third central moment, as sigma().
        double third(graph::EdgeId e, int mm, int in_rf, int out_rf) const { return skew_.empty() ? 0 : skew_[e].third[mm][in_rf][out_rf]; }
        /// @brief How slew() varies: nothing without Options::transitions, and where it is given.
        SlewVariation slew_variation(graph::VertexId v, int mm, int rf) const;
        /// @brief The part of a net edge's delay and slew that is crosstalk, or null.
        const CrosstalkDelta *crosstalk(graph::EdgeId e) const;
        const std::shared_ptr<const std::vector<CrosstalkDelta>> &crosstalk_ptr() const { return crosstalk_; }
        /// @brief The capacitance a driver vertex sees: the net's wire, and every
        /// other pin and port on it.
        double load(graph::VertexId driver, int mm, int rf) const;
        /// @brief The same as the pi model the driver sees: for a net timed
        /// without resistance, load() as one capacitance.
        parasitics::PiModel driver_load(graph::VertexId driver, int mm, int rf) const;
        /// @brief The moments at a net edge's load, or null for a net timed
        /// without resistance (or ideal).
        const WireMoments *wire(graph::EdgeId e, int mm, int rf) const;
        /// @brief How a net edge's load follows its driver (wire_delay_model).
        WireModel wire_model(graph::EdgeId e, int mm, int rf) const;
        /// @brief A driver's output waveform, for a slew() that comes from one of its cell's
        /// currents, on a net with RC. Null otherwise: it is a ramp.
        const Wave *wave(graph::VertexId driver, int mm, int rf) const;
        /// @brief An arc's output currents, or null: it is timed by its tables.
        const CurrentTable *currents(const liberty::CompiledArc &arc, int out_rf) const
        {
            if (!currents_)
                return nullptr;
            const CurrentTable *found = currents_->find(arc, out_rf);
            for (int mm = 0; !found && mm < 2; ++mm)
                if (const auto &made = binding_[mm]->interpolated)
                    found = made->currents(arc, out_rf);
            return found;
        }
        /// @brief Whether an edge has a delay that comes from a table though currents were asked for.
        bool lacks_currents(graph::EdgeId e) const { return (poor_[e] & 1 << 5) != 0; }
        /// @brief Whether timing with these delays is statistical: it is asked for, or something says how some cell varies.
        bool varies() const { return options_.statistical && (options_.variation_expected || stats_.varied_edges); }
        /// @brief With statistical timing, whether nothing says how a cell edge's delay varies.
        bool lacks_variation(graph::EdgeId e) const { return (poor_[e] & 1 << 3) != 0; }
        /// @brief One case of a cell edge, which has an arc, as it is worked out, at any input slew:
        /// overrides and the mean shift of its variation aren't in it. Empty when it has no such transition. `wave`: gets its waveform, if any.
        std::optional<LoadedArcDelay> cell_case(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, Wave *wave = nullptr) const;
        /// @brief A net edge's delay and slew without crosstalk and overrides, on a net that isn't
        /// ideal, for a driver that gives `slew`, with a waveform unless `wave` is null.
        WireTiming net_case(graph::EdgeId e, int mm, int rf, double slew, const Wave *wave) const;
        /// @brief How a cell_case() varies: a sigma of 0 where nothing says it.
        Variation case_variation(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &delay) const;
        /// @brief With Options::transitions: how a cell edge's case or a net edge's (`at` null) varies,
        /// with an input slew that varies like `in`. Its shift is the cell's.
        CarriedVariation carried_case(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay *at, const SlewVariation &in) const;
        /// @brief Whether a vertex's slew() is given rather than worked out: an override's, an ideal
        /// net's, or an ideal clock network's.
        bool slew_given(graph::VertexId v, int mm, int rf) const;
        /// @brief The thresholds of a leaf's library in the early or late
        /// binding; a top port's (`netlist::none`) are 50% for delays and the
        /// transition_*_pct options for slews.
        const Thresholds &thresholds(int mm, netlist::Index instance) const
        {
            return instance == netlist::none ? port_thresholds_ : library_thresholds_[leaf_thresholds_[mm][instance]];
        }
        /// @brief Where a net edge's load is in its driver's swing; null where they have the same voltages.
        const graph::NetCrossing *crossing(graph::EdgeId e, int mm) const { return binding_[mm]->crossing(e); }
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
        /// @brief The slew at an ideal net's pins (set_ideal_transition).
        double ideal_slew(netlist::Index net, int mm, int rf) const { return nets_[net].ideal_slew[mm][rf]; }
        /// @brief The transitions an edge passes in the mode: bit `2 * in + out`.
        std::uint8_t passes(graph::EdgeId e) const { return passes_ ? (*passes_)[e] : std::uint8_t(0b1111); }
        /// @brief A leaf pin's library pin in the early or late binding, or null.
        const liberty::CompiledPin *lib_pin(netlist::Index pin, int mm) const;
        /// @brief A pin's or port's own capacitance (set_load -pin_load for a port).
        double pin_capacitance(netlist::Index pin, int mm, int rf) const;
        /// @brief set_load -wire_load on a port: 0 for a pin.
        double port_wire_capacitance(netlist::Index port, int mm, int rf) const;
        /// @brief Whether a set_load on the net replaces its wire.
        bool wire_given(netlist::Index net, int mm, int rf) const;
        /// @brief Whether that set_load has the pins' capacitances in it.
        bool pins_in_wire(netlist::Index net, int mm, int rf) const;
        const graph::CornerBinding &binding(int mm) const { return *binding_[mm]; }
        std::optional<le::RcCornerId> rc_corner(int mm) const { return rc_corner_[mm]; }
        /// @brief A top input port's drive (by flat pin), or null.
        const PortDrive *drive(netlist::Index port) const;
        const std::vector<ClockDrive> &clock_drives() const { return clock_drives_; }
        /// @brief What a port's drive adds to an arrival from a clock edge
        /// (an empty name: from no clock): the drive set for that edge, else the
        /// one set for any. 0 for none, and for a pin.
        double drive_delay(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const;
        /// @brief How drive_delay() varies, which has the shift in it.
        Variation drive_variation(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const;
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

        // What was read from the constraints, compared by update().
        // set_load on ports (pin load, wire load) and nets, by flat pin / net.
        struct PortLoad
        {
            double pin[2][2] = {};
            double wire[2][2] = {};
            bool operator==(const PortLoad &) const = default;
        };
        struct NetSetLoad
        {
            double value[2][2] = {};
            bool set[2][2] = {};
            bool subtract[2][2] = {};
            bool operator==(const NetSetLoad &) const = default;
        };
        struct IdealNet
        {
            bool ideal = false;
            double slew[2][2] = {};
            bool operator==(const IdealNet &) const = default;
        };
        // A clock edge arrivals at a port with a clocked drive come from (an
        // empty name: no clock).
        using Launch = std::pair<std::string, bool>;
        struct Constraints
        {
            std::unordered_map<netlist::Index, PortLoad> port_loads;
            std::unordered_map<netlist::Index, NetSetLoad> net_loads;
            std::unordered_map<netlist::Index, int> port_fanouts;
            std::unordered_map<netlist::Index, IdealNet> ideal;
            std::unordered_map<netlist::Index, std::set<Launch>> launches;
        };
        // A port's slew: the worst of the drives its arrivals use, which are
        // those set for their clock edge, else the one set for any.
        void port_slew(netlist::Index port, double (&s)[2][2]) const;
        // How much a carried_case() and the slew after it grow with its input slew.
        SlewSlopes slew_slopes(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay *at, const SlewVariation &in) const;
        // How it varies: the worst of the same drives.
        SlewVariation port_slew_variation(netlist::Index port, int mm, int rf) const;
        // The drive arrivals from a clock edge use, or null.
        const PortDrive *drive_for(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const;

        std::shared_ptr<const graph::TimingGraph> graph_;
        std::shared_ptr<const graph::CornerBinding> binding_[2];
        std::shared_ptr<const liberty::CompiledLibraries> library_owner_;
        Options options_;
        // Each library's thresholds, worked out once per run; each leaf's
        // index into them, per early/late binding.
        Thresholds port_thresholds_;
        std::vector<Thresholds> library_thresholds_;
        std::vector<const liberty::CompiledLibrary *> threshold_libraries_; // whose they are
        std::vector<std::uint32_t> leaf_thresholds_[2];
        // Nets timed with resistance: each driver vertex's index into
        // reduced_ and each net edge's into load_moments_, or none.
        std::vector<std::uint32_t> driver_reduced_;
        std::vector<std::uint32_t> edge_moments_;
        std::vector<Reduced> reduced_;
        std::vector<LoadMoments> load_moments_;
        // Each of reduced_'s drivers' waveforms; empty without currents_.
        struct Waves
        {
            Wave of[2][2];
            bool operator==(const Waves &) const = default;
        };
        std::vector<Waves> waves_;
        std::shared_ptr<const CurrentTables> currents_; // null unless they are asked for
        std::vector<Slews> slews_;
        std::vector<PackedTiming> edges_;
        // By edge; empty without statistical timing.
        std::vector<EdgeVariation> variation_;
        std::vector<EdgeSkew> skew_; // empty without Options::moments too
        // slew_variation() by vertex; empty without Options::transitions, the second without moments too.
        struct SlewSpread
        {
            double variance[2][2] = {}, common[2][2] = {};
        };
        struct SlewSkew
        {
            double third[2][2] = {}, slews[2][2] = {}, arrivals[2][2] = {};
        };
        std::vector<SlewSpread> slew_spreads_;
        std::vector<SlewSkew> slew_skews_;
        CellRatios ratios_; // by options_.variations, over library_owner_'s cells
        std::vector<NetLoad> nets_;
        // A driver's own pin capacitance, subtracted from its net's total.
        std::vector<Slews> own_cap_;
        std::vector<std::pair<netlist::Index, PortDrive>> drives_;
        std::vector<ClockDrive> clock_drives_;
        Stats stats_;
        Constraints read_;
        std::shared_ptr<const std::vector<std::uint8_t>> passes_;
        std::optional<le::RcCornerId> rc_corner_[2];
        std::vector<const liberty::CompiledLibrary *> libraries_;
        // Vertices of the ideal clock networks with their slews, by vertex, and
        // Inputs::starts, sorted.
        std::vector<IdealSlew> clock_slews_;
        std::vector<graph::VertexId> starts_;
        std::shared_ptr<const std::vector<CrosstalkDelta>> crosstalk_;
        std::shared_ptr<const Overrides> overrides_;
        // Which transitions happen at each vertex: bit `2 * mm + rf`. Case
        // analysis can leave only one, and the other's slew isn't merged.
        std::vector<std::uint8_t> happens_;
        // Edges for the warnings, and for Stats: Calculator's bits.
        std::vector<std::uint16_t> poor_;
        friend class Calculator;
        friend class WhatIf;
    };

    /// @brief The output pin a set_driving_cell drives its ports from, in the first
    /// of `libraries` that has the cell; none when it can't be used.
    struct DrivingPin
    {
        const liberty::CompiledCell *cell = nullptr;
        const liberty::CompiledLibrary *library = nullptr;
        int pin = -1;
    };
    std::optional<DrivingPin> driving_pin(const le::StaDrivingCellData &data, std::span<const liberty::CompiledLibrary *const> libraries);
}
