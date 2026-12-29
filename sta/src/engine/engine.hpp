#pragma once
// The timing engine of one session (§3.3). Reached only through
// SessionHolder in the extension's data<T>(); internally synchronized.

#include "incremental/change_tracker.hpp"
#include "graph/timing_graph.hpp"
#include "liberty/compiled.hpp"
#include "liberty/session.hpp"
#include "netlist/flat_netlist.hpp"
#include "delaycalc/delay_calc.hpp"
#include "delaycalc/library_models.hpp"
#include "parasitics/cache.hpp"
#include "sdc/compiled.hpp"
#include "si/crosstalk.hpp"
#include "si/glitches.hpp"
#include "search/arrivals.hpp"
#include "search/clock_arrivals.hpp"
#include "search/clock_network.hpp"
#include "search/mode_arcs.hpp"
#include "search/slacks.hpp"
#include "upf/library_choice.hpp"
#include "upf/supplies.hpp"
#include "upf/voltage_exceptions.hpp"
#include "upf/voltages.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_set>

namespace sta
{
    class Engine
    {
    public:
        /// @brief `liberty` is the liberty extension's context for the same
        /// session, which owns the compiled libraries.
        /// timing_version() goes on from that of `before`.
        explicit Engine(le::ext::ExtensionContext liberty, const Engine *before = nullptr)
            : liberty_(std::move(liberty)), timing_version_(before ? before->timing_version_ + 1 : 0)
        {
        }
        Engine(const Engine &) = delete;
        Engine &operator=(const Engine &) = delete;

        /// @brief Called by the mutation listener: records the change, never
        /// updates timing. Ask the engine only with a view from an ExtensionContext:
        /// the listener has been told of every edit that such a view shows.
        void note_changes(const le::ext::MutationEvent &event);
        incremental::ChangeTracker &changes() { return changes_; }
        /// @brief Grows with every change of something timing depends on; doesn't when
        /// the same is worked out again. Read it with a view open, as the edits before
        /// the view are counted then.
        std::uint64_t timing_version() const { return timing_version_; }
        /// @brief The design that netlist(view) is of, or would be: the option `top`, else
        /// the current one.
        static le::DesignId design_to_time(const le::ReadView &view);
        /// @brief The next number for a snapshot, from 1.
        int next_snapshot() { return ++snapshots_; }
        /// @brief The session's diagnostics (plan §4.5); thread-safe.
        util::MessageLog &messages() { return messages_; }
        /// @brief Runs the engine's parallel work (plan §4.3).
        util::Executor &executor() { return executor_; }
        /// @brief Sizes the executor from Layout Engine's `max_concurrency`;
        /// called at the start of each update, with the update's view.
        void sync_concurrency(const le::ReadView &view) { executor_.set_concurrency(view.max_concurrency()); }
        /// @brief The loaded libraries, compiled: the liberty extension's
        /// (liberty::libraries), shared with every other extension reading
        /// them. Call it with a view open; the result stays valid after it closes.
        std::shared_ptr<const liberty::CompiledLibraries> libraries(const le::Root &root);
        /// @brief The linked netlist (plan §5.2): linked again only when the
        /// netlist, the libraries, the link's options or the top design changed
        /// since the last link, and not for an instance that got another cell alike
        /// (leaf_cells() has it), nor for what FlatNetlist::follow() can follow. Link messages go to messages(). Call it with
        /// a view open; the result stays valid after it closes.
        Result<std::shared_ptr<const netlist::FlatNetlist>> netlist(const le::ReadView &view);
        /// @brief The cell each leaf of netlist(view) has.
        Result<std::shared_ptr<const netlist::LeafCells>> leaf_cells(const le::ReadView &view);
        /// @brief Which supply each pin of netlist(view) has (plan §5.11.2): worked
        /// out again when the netlist, its leaves' cells or the power intent changed.
        Result<std::shared_ptr<const power::Supplies>> supplies(const le::ReadView &view);
        /// @brief What a mode's power state says of each of supplies(view) (plan §5.11.3); null for
        /// a mode without one. Worked out again when the supplies or the state's name are others.
        Result<std::shared_ptr<const power::PowerState>> power_state(const le::ReadView &view, le::StaModeId mode);
        /// @brief Links now, even if nothing changed.
        Result<std::shared_ptr<const netlist::FlatNetlist>> link(const le::ReadView &view);
        /// @brief The last netlist linked, if any; never links.
        std::shared_ptr<const netlist::FlatNetlist> linked_netlist();
        /// @brief The cells its leaves had when it was last asked for.
        std::shared_ptr<const netlist::LeafCells> linked_cells();
        /// @brief The timing graph of netlist(view) (plan §5.3), patched
        /// (TimingGraph::follow()) or built again when the netlist is another.
        Result<std::shared_ptr<const graph::TimingGraph>> graph(const le::ReadView &view);
        /// @brief The timing graph of the last netlist linked (null for none);
        /// never links, so it needs no view.
        std::shared_ptr<const graph::TimingGraph> linked_graph();
        /// @brief A mode's compiled constraints (plan §5.4.4): patched from the
        /// constraint changes seen since the last call, compiled again when
        /// the netlist is another. Without a netlist, references stay
        /// unresolved.
        std::shared_ptr<const sdc::CompiledSdc> compiled_sdc(const le::ReadView &view, le::StaModeId mode);
        /// @brief What a mode's constants and set_disable_timing leave of
        /// graph(view) (plan §5.8.3), and the graph to walk it on; built again
        /// when the graph or the mode's constraints change. The loops still
        /// broken are reported here (STA-GRF-005). Null for no such mode.
        Result<search::ModeGraph> mode_graph(const le::ReadView &view, le::StaModeId mode);
        /// @brief A corner's cells and arcs for early or late analysis (plan
        /// §5.5): graph(view) bound to the corner's libraries, bound again
        /// when the graph, the libraries or the corner's library names change; where a
        /// leaf got another cell alike, that leaf only.
        Result<std::shared_ptr<const graph::CornerBinding>> corner_binding(const le::ReadView &view, le::StaCornerId corner, bool late);
        /// @brief The corner's binding, with each cell from the library of its supplies' voltages
        /// in the scenario's mode (plan §5.11.4). corner_binding() itself when nothing gives a
        /// supply a voltage. STA-UPF-021 for a cell that no library of the corner has at its voltages,
        /// and that can't be interpolated between two (voltage_scaling), unless a voltage exception of the corner names it.
        Result<std::shared_ptr<const graph::CornerBinding>> scenario_binding(const le::ReadView &view, le::StaScenarioId scenario, bool late);
        /// @brief What times a cell where a LibraryChooser of `libraries` says.
        struct TimedCell
        {
            graph::BoundCell bound;
            std::shared_ptr<const delaycalc::InterpolatedCell> interpolated; // has bound.cell; null: a library's
        };
        Result<TimedCell> timed_cell(const std::shared_ptr<const liberty::CompiledLibraries> &libraries, const std::string &cell, const power::LibraryChoice &choice);
        /// @brief The RC networks of netlist(view) (plan §5.6): read again
        /// when the netlist was linked again, else brought up to date with the
        /// netlist, NetParasitics and RcCorner changes seen since the last call.
        /// Its changed_since() lists the nets whose network changed.
        Result<std::shared_ptr<parasitics::ParasiticCache>> parasitics(const le::ReadView &view);
        /// @brief A scenario's delay calculation (plan §5.7): its corner's
        /// bindings and RC corners, its mode's constraints. Brought up to date
        /// after any database change since the last call; the same result otherwise.
        /// This and what follows from it is worked out again only where a change
        /// gets to, unless that is more than `inc_full_threshold` of the graph, and
        /// is equal bit for bit to what a full run gives.
        Result<std::shared_ptr<const delaycalc::DelayCalc>> delay_calc(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief Where a mode's clocks go (plan §5.8.2): built again when the
        /// graph or the mode's constraints change. Null for no such mode.
        Result<std::shared_ptr<const search::ClockNetwork>> clock_network(const le::ReadView &view, le::StaModeId mode);
        /// @brief When a scenario's clock edges get there: its mode's clock
        /// network with delay_calc(view, scenario)'s delays, brought up to date
        /// with them and with the mode's derates.
        Result<std::shared_ptr<const search::ClockArrivals>> clock_arrivals(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief A scenario's data arrivals (plan §5.8.3): on top of
        /// clock_arrivals(view, scenario), and up to date with them. An error for an input delay that can't be
        /// timed (STA-SRC-014, -015).
        Result<std::shared_ptr<const search::Arrivals>> arrivals(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief A scenario's checks, required times and slack (plan §5.8.4):
        /// on top of arrivals(view, scenario), and up to date with them. An error
        /// when the slack would be wrong (Slacks::run()).
        Result<std::shared_ptr<const search::Slacks>> slacks(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief What is behind the crosstalk in one net edge's delays, early or
        /// late, for the transition `rf`: si::CrosstalkCalculator::detail().
        using CrosstalkDetails = si::CaseDetails;
        /// @brief That for the deltas in delay_calc(view, scenario); null when the
        /// scenario has no crosstalk. To call only while `view` is there.
        Result<CrosstalkDetails> crosstalk_details(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief The crosstalk of a single path in slacks(view, scenario), for one search::PathQuery; null when
        /// the scenario has no crosstalk. To call only while `view` is there, and not by several threads at once.
        Result<search::PathCrosstalk> path_crosstalk(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief How many nets have neighbours for glitches(): works no timing out.
        Result<si::CoupledNets> coupled_nets(const le::ReadView &view, le::StaScenarioId scenario);
        /// @brief The glitches on a scenario's nets (plan §5.10.4), from
        /// arrivals(view, scenario), the last pass' with crosstalk: worked out anew by
        /// every call. `regions`: a bit per si::NoiseRegion. To use only while `view` is there.
        Result<std::shared_ptr<const si::Glitches>> glitches(const le::ReadView &view, le::StaScenarioId scenario, unsigned regions = 0xf);
        /// @brief How much each step of a scenario's timing last worked out.
        struct Worked
        {
            /// @brief Whether it was a full run.
            bool delays_full = false, clocks_full = false, arrivals_full = false, slacks_full = false;
            /// @brief Whether the derates were worked out for the whole design, when they last had to be.
            bool derates_full = false;
            /// @brief Vertices, but for `refined`: endpoints gone back from for
            /// clock reconvergence pessimism.
            std::size_t delays = 0, arrivals = 0, required = 0, refined = 0;
            /// @brief How many times crosstalk was worked out for it.
            int passes = 0;
        };
        Worked worked(le::StaScenarioId scenario);
        /// @brief A net's `.sta_rc_source` (plan §5.6.4): `parasitics:<source>`
        /// when it has a NetParasitics at the late RC corner of the current
        /// scenario (else the first active one, else the default corner), or
        /// `none`. A net below the top is read in its first placement. Empty
        /// when the net isn't in the linked design, or the late RC corner is
        /// ambiguous or doesn't exist, so the net isn't timed.
        std::optional<std::string> rc_source(const le::ReadView &view, le::NetId net);
        /// @brief That of a net of netlist(view) in one scenario.
        std::optional<std::string> rc_source(const le::ReadView &view, netlist::Index net, le::StaScenarioId scenario);

    private:
        std::shared_ptr<const graph::TimingGraph> graph_of(std::shared_ptr<const netlist::FlatNetlist> linked);
        // Queries take it shared, updates exclusive. Compiled inputs and
        // results (§3.3) are added by later issues.
        mutable std::shared_mutex mutex_;
        incremental::ChangeTracker changes_;
        util::MessageLog messages_;
        util::Executor executor_;
        // The liberty extension's context: its compiled libraries.
        le::ext::ExtensionContext liberty_;
        // Those libraries' output currents, once a delay calculation has asked for them.
        std::mutex currents_mutex_;
        std::shared_ptr<const liberty::CompiledLibraries> currents_of_;
        std::shared_ptr<const delaycalc::CurrentTables> currents_;
        std::shared_ptr<const delaycalc::CurrentTables> current_tables(const std::shared_ptr<const liberty::CompiledLibraries> &libraries);
        // Which of some libraries have LVF tables of cells' delays, once a scenario has asked.
        std::mutex varied_mutex_;
        std::pair<std::shared_ptr<const liberty::CompiledLibraries>, bool> varied_of_; // the libraries, and whether moments count (lvf_moments)
        std::unordered_set<const liberty::CompiledLibrary *> varied_;
        // Whether any of some libraries has moments of its delays or checks, which cost time and memory to follow.
        std::shared_ptr<const liberty::CompiledLibraries> moments_of_;
        bool moments_ = false;
        bool has_moments(const std::shared_ptr<const liberty::CompiledLibraries> &libraries);
        // Whether to look for how a corner's cells vary: statistical timing is asked for, or its libraries or variations may say.
        bool may_vary(const le::Root &root, const le::StaAnalysisData &options, le::StaCornerId corner);
        // The linked netlist, its leaves' cells, and the changes of its inputs
        // since they were last brought up to date (`netlist_everything_`: link again).
        std::mutex netlist_mutex_;
        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        std::shared_ptr<const netlist::LeafCells> leaf_cells_;
        std::vector<le::ChangeLogEntry> netlist_log_;
        bool netlist_everything_ = true;
        // The supplies, which hold the netlist and cells they are of, and whether
        // the power intent changed since.
        std::mutex supplies_mutex_;
        std::shared_ptr<const power::Supplies> supplies_;
        bool power_intent_changed_ = false;
        // By mode, each with the name it was asked for by.
        std::map<std::uint32_t, std::pair<std::string, std::shared_ptr<const power::PowerState>>> power_states_;
        std::mutex graph_mutex_;
        std::shared_ptr<graph::TimingGraph> graph_;
        // Constraint changes since the oldest compiled mode last caught up,
        // and each mode's compiled constraints with how much of it they saw.
        std::mutex sdc_mutex_;
        std::vector<le::ChangeLogEntry> sdc_log_;
        struct SdcCache
        {
            std::shared_ptr<const sdc::CompiledSdc> compiled;
            std::size_t seen = 0;
        };
        std::map<std::uint32_t, SdcCache> sdc_;
        // Each (corner, late) binding with what it was bound from.
        std::mutex binding_mutex_;
        struct BindingCache
        {
            std::uint32_t generation = 0;
            std::shared_ptr<const graph::TimingGraph> graph;
            std::shared_ptr<const netlist::LeafCells> leaves;
            std::vector<const liberty::CompiledLibrary *> libraries;
            std::shared_ptr<const liberty::CompiledLibraries> libs;
            std::shared_ptr<const graph::CornerBinding> binding;
            // Of its libraries alone.
            std::unordered_map<const liberty::CompiledCell *, delaycalc::MixedModels> mixed;
        };
        std::map<std::pair<std::uint32_t, bool>, BindingCache> bindings_;
        // Each (scenario, late) binding of cells by their voltages, with what it is from.
        struct VoltageBinding
        {
            std::uint32_t generation = 0;
            std::uint64_t changes = 0; // changes_seen_ when it was last found to be so
            std::shared_ptr<const graph::CornerBinding> corner;
            std::vector<graph::BoundCell> cells; // by leaf; null: the corner's
            std::shared_ptr<const graph::CornerBinding> binding;
            std::vector<std::string> warnings; // of voltages() and VoltageExceptions, reported
        };
        std::map<std::pair<std::uint32_t, bool>, VoltageBinding> voltage_bindings_;
        // The interpolated cells that something has, of these libraries, so that the same cell at
        // the same place is the same object.
        std::mutex interpolated_mutex_;
        std::shared_ptr<const liberty::CompiledLibraries> interpolated_of_;
        std::map<std::pair<std::string, delaycalc::VoltagePlace>, std::weak_ptr<const delaycalc::InterpolatedCell>> interpolated_;
        // An error when a cell of a corner's early or late binding is in two of its libraries that model it differently.
        Result<void> check_one_model(const le::StaCornerData &corner, std::uint32_t index, const std::shared_ptr<const graph::CornerBinding> (&binding)[2]);
        // The RC networks, and the parasitics changes since they were last
        // brought up to date (`parasitics_everything_`: read them all again).
        std::mutex parasitics_mutex_;
        std::shared_ptr<parasitics::ParasiticCache> parasitics_;
        std::vector<le::ChangeLogEntry> parasitics_log_;
        bool parasitics_everything_ = false;
        // How many times the database changed.
        std::mutex delay_mutex_;
        std::uint64_t changes_seen_ = 0;
        // How many times where cells are may have changed.
        std::uint64_t places_seen_ = 0;
        std::atomic<std::uint64_t> timing_version_;
        std::atomic<int> snapshots_ = 0;
        // One scenario's timing. A step whose inputs moved on since is out of
        // date, and what changed for it meanwhile is kept here. It is taken out of
        // timing_ while a step is brought up to date, so that its results can be
        // changed in place; another thread that asks then starts from nothing.
        struct Timing
        {
            std::uint32_t generation = 0;
            // The change count and the RC changes `delays` saw.
            std::uint64_t changes = 0;
            parasitics::ParasiticCache::Position rc_position;
            std::shared_ptr<const parasitics::ParasiticCache> rc;
            std::shared_ptr<const delaycalc::DelayCalc> delays;
            std::shared_ptr<const search::ClockArrivals> clocks;
            std::shared_ptr<const search::Arrivals> arrivals;
            std::shared_ptr<const search::Slacks> slacks;
            // What `derates` were built from.
            std::shared_ptr<const search::Derates> derates;
            std::shared_ptr<const sdc::CompiledSdc> derates_sdc;
            std::shared_ptr<const graph::TimingGraph> derates_graph;
            // Null for derates that don't depend on the leaves' cells.
            std::shared_ptr<const graph::CornerBinding> derates_binding[2];
            // Null and empty without derates by depth or distance.
            search::DepthOptions depth;
            std::shared_ptr<const liberty::CompiledLibraries> depth_libraries;
            std::shared_ptr<const search::ClockNetwork> depth_network;
            std::uint64_t depth_places = 0;
            // Changes each step hasn't seen, by the step that made them.
            struct Unseen
            {
                delaycalc::DelayChanges delays;
                search::ClockChanges clocks;
                search::ArrivalChanges arrivals;
            };
            Unseen for_clocks, for_arrivals, for_slacks, for_crosstalk;
            // What this pass' timing gives the next one, what else it was made
            // from, and whether the arrivals are newer.
            std::shared_ptr<const si::Crosstalk> crosstalk;
            si::CrosstalkOptions crosstalk_options;
            si::Exclusions exclusions;
            si::Windows::Pairs clock_pairs;
            std::uint64_t crosstalk_changes = 0;
            bool crosstalk_old = false;
            Worked worked;
        };
        std::mutex timing_mutex_;
        // By scenario and pass: pass 0 is timing without crosstalk, and each next
        // one has the deltas worked out from the one before.
        std::map<std::pair<std::uint32_t, int>, Timing> timing_;
        std::map<std::pair<std::uint32_t, int>, std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>>> crosstalk_;
        std::map<std::uint32_t, int> last_pass_;
        Timing take_timing(le::StaScenarioId scenario, int pass);
        void keep_timing(le::StaScenarioId scenario, int pass, Timing timing);
        // Works the passes before the last out, and gives the last one: until the
        // deltas settle, at most crosstalk_passes.
        Result<int> crosstalk_pass(const le::ReadView &view, le::StaScenarioId scenario);
        // The deltas a pass' timing gives.
        Result<std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>>> crosstalk(const le::ReadView &view, le::StaScenarioId scenario, int pass);
        Result<std::shared_ptr<const delaycalc::DelayCalc>> delay_calc(const le::ReadView &view, le::StaScenarioId scenario, int pass);
        Result<std::shared_ptr<const search::ClockArrivals>> clock_arrivals(const le::ReadView &view, le::StaScenarioId scenario, int pass);
        Result<std::shared_ptr<const search::Arrivals>> arrivals(const le::ReadView &view, le::StaScenarioId scenario, int pass);
        // Each mode's clock network (what it was built from is in it).
        std::mutex clock_mutex_;
        std::map<std::uint32_t, std::shared_ptr<const search::ClockNetwork>> clock_networks_;
        // Each mode's arcs, with the design's graph and constraints they are of.
        struct ModeCache
        {
            std::shared_ptr<const graph::TimingGraph> base;
            std::shared_ptr<const sdc::CompiledSdc> sdc;
            // Null for arcs that don't depend on the leaves' cells.
            std::shared_ptr<const netlist::LeafCells> leaves;
            bool preset_clear; // async_pin_to_output_paths
            std::shared_ptr<const power::PowerState> power;
            search::ModeGraph result;
        };
        std::map<std::uint32_t, ModeCache> modes_;
        // The graph whose own loop breaks were reported.
        std::shared_ptr<const graph::TimingGraph> loops_reported_;
        // Modes already told their wire-load settings are ignored (STA-DLY-003).
        std::set<std::uint32_t> wire_load_reported_;
    };

    /// @brief data<T>() slot holding the session's engine. Always used
    /// through with_data<SessionHolder>().
    struct SessionHolder
    {
        std::shared_ptr<Engine> engine;
    };

    /// @brief The session's engine, created on first use.
    std::shared_ptr<Engine> engine(le::ext::ExtensionContext &ctx);
    /// @brief The session's engine, or null if none was created yet.
    std::shared_ptr<Engine> existing_engine(le::ext::ExtensionContext &ctx);
}
