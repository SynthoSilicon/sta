#include "engine/engine.hpp"

#include "model/scenario.hpp"

#include "model/analysis.hpp"
#include "sta/sta.hpp"
#include "upf/net_crossings.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <span>

namespace sta
{
    namespace
    {
        // Adds one update's changes to those a step hasn't seen. Past `most` they
        // are as good as everything.
        template <typename T>
        void add(std::vector<T> &to, const std::vector<T> &more, std::size_t most, bool &full)
        {
            if (to.size() + more.size() > most)
                full = true;
            else
                to.insert(to.end(), more.begin(), more.end());
        }
        // Those of another graph: what isn't in both is worked out for that alone.
        void drop(std::vector<std::uint32_t> &from, std::uint32_t kept)
        {
            if (kept != graph::none)
                std::erase_if(from, [&](std::uint32_t i) { return i >= kept; });
        }
        void add(delaycalc::DelayChanges &to, const delaycalc::DelayChanges &more, std::size_t most)
        {
            to.full = to.full || more.full;
            drop(to.edges, more.graph.edges);
            drop(to.slews, more.graph.vertices);
            drop(to.nets, more.graph.nets);
            to.graph.add(more.graph);
            add(to.edges, more.edges, most, to.full);
            add(to.slews, more.slews, most, to.full);
            add(to.ports, more.ports, most, to.full);
            add(to.nets, more.nets, most, to.full);
        }
        void add(search::ClockChanges &to, const search::ClockChanges &more, std::size_t most)
        {
            to.full = to.full || more.full;
            to.ways = to.ways || more.ways;
            add(to.vertices, more.vertices, most, to.full);
        }
        void add(search::ArrivalChanges &to, const search::ArrivalChanges &more, std::size_t most)
        {
            to.full = to.full || more.full;
            add(to.vertices, more.vertices, most, to.full);
            add(to.other_tags, more.other_tags, most, to.full);
            add(to.ideal, more.ideal, most, to.full);
        }

        // How many vertices an update may work out before a full run is better.
        std::size_t full_above(const le::Root &root, const graph::TimingGraph &graph)
        {
            return static_cast<std::size_t>(model::options(root).inc_full_threshold * static_cast<double>(graph.vertices().size()));
        }
    }

    Engine::Timing Engine::take_timing(le::StaScenarioId scenario, int pass)
    {
        std::lock_guard lock(timing_mutex_);
        const auto it = timing_.find({scenario.index, pass});
        if (it == timing_.end())
            return {.generation = scenario.generation};
        Timing out = std::move(it->second);
        timing_.erase(it);
        return out.generation == scenario.generation ? std::move(out) : Timing{.generation = scenario.generation};
    }

    void Engine::keep_timing(le::StaScenarioId scenario, int pass, Timing timing)
    {
        std::lock_guard lock(timing_mutex_);
        timing_[{scenario.index, pass}] = std::move(timing);
    }

    Engine::Worked Engine::worked(le::StaScenarioId scenario)
    {
        std::lock_guard lock(timing_mutex_);
        const auto last = last_pass_.find(scenario.index);
        const int pass = last == last_pass_.end() ? 0 : last->second;
        const auto it = timing_.find({scenario.index, pass});
        Worked out = it == timing_.end() ? Worked{} : it->second.worked;
        out.passes = pass;
        return out;
    }

    void Engine::note_changes(const le::ext::MutationEvent &event)
    {
        // Results come from timing: storing them changes nothing in it.
        if (!event.everything && !event.changes.empty() &&
            std::ranges::all_of(event.changes, [](const le::ChangeLogEntry &change) { return incremental::is_result_class(change.klass); }))
            return;
        if (event.everything || std::ranges::any_of(event.changes, [](const le::ChangeLogEntry &change) { return incremental::is_input_class(change.klass); }))
            ++timing_version_;
        changes_.note(event);
        {
            std::lock_guard lock(sdc_mutex_);
            if (event.everything)
            {
                sdc_.clear();
                sdc_log_.clear();
            }
            else
                for (const le::ChangeLogEntry &change : event.changes)
                    if (incremental::is_constraint_class(change.klass))
                        sdc_log_.push_back(change);
            if (sdc_log_.size() > incremental::ChangeTracker::max_entries)
            {
                sdc_.clear();
                sdc_log_.clear();
            }
        }
        {
            std::lock_guard lock(delay_mutex_);
            ++changes_seen_;
            if (event.everything || std::ranges::any_of(event.changes, [](const le::ChangeLogEntry &change) { return incremental::is_place_class(change.klass); }))
                ++places_seen_;
        }
        {
            std::lock_guard lock(netlist_mutex_);
            if (event.everything)
                netlist_everything_ = true;
            else
                for (const le::ChangeLogEntry &change : event.changes)
                    if (liberty::is_library_class(change.klass))
                        netlist_everything_ = true;
                    else if (incremental::is_netlist_class(change.klass))
                        netlist_log_.push_back(change);
            if (netlist_log_.size() > incremental::ChangeTracker::max_entries)
                netlist_everything_ = true;
            if (netlist_everything_)
                netlist_log_.clear();
        }
        if (event.everything || std::ranges::any_of(event.changes, [](const le::ChangeLogEntry &change) { return incremental::is_power_intent_class(change.klass); }))
        {
            std::lock_guard lock(supplies_mutex_);
            power_intent_changed_ = true;
        }
        {
            std::lock_guard lock(parasitics_mutex_);
            if (event.everything)
                parasitics_everything_ = true;
            else
                for (const le::ChangeLogEntry &change : event.changes)
                    if (incremental::is_parasitics_class(change.klass))
                        parasitics_log_.push_back(change);
            if (parasitics_log_.size() > incremental::ChangeTracker::max_entries)
                parasitics_everything_ = true;
            if (parasitics_everything_)
                parasitics_log_.clear();
        }
    }

    Result<std::shared_ptr<parasitics::ParasiticCache>> Engine::parasitics(const le::ReadView &view)
    {
        auto linked = netlist(view);
        if (!linked)
            return std::unexpected(linked.error());
        std::lock_guard lock(parasitics_mutex_);
        const bool followed = parasitics_ && !parasitics_everything_ && parasitics_->netlist_ptr() != *linked && parasitics_->netlist_ptr()->same_link(**linked);
        if (followed)
            parasitics_->update(view.root(), parasitics_log_, &messages_, *linked, &executor_);
        else if (!parasitics_ || parasitics_->netlist_ptr() != *linked)
        {
            parasitics_ = std::make_shared<parasitics::ParasiticCache>(*linked);
            parasitics_->rebuild(view.root(), &messages_, &executor_);
        }
        else if (parasitics_everything_)
            parasitics_->rebuild(view.root(), &messages_, &executor_);
        else if (!parasitics_log_.empty())
            parasitics_->update(view.root(), parasitics_log_, &messages_, nullptr, &executor_);
        parasitics_log_.clear();
        parasitics_everything_ = false;
        return parasitics_;
    }

    Result<std::shared_ptr<const delaycalc::DelayCalc>> Engine::delay_calc(const le::ReadView &view, le::StaScenarioId scenario)
    {
        auto pass = crosstalk_pass(view, scenario);
        if (!pass)
            return std::unexpected(pass.error());
        return delay_calc(view, scenario, *pass);
    }

    Result<std::shared_ptr<const search::ClockArrivals>> Engine::clock_arrivals(const le::ReadView &view, le::StaScenarioId scenario)
    {
        auto pass = crosstalk_pass(view, scenario);
        if (!pass)
            return std::unexpected(pass.error());
        return clock_arrivals(view, scenario, *pass);
    }

    Result<std::shared_ptr<const search::Arrivals>> Engine::arrivals(const le::ReadView &view, le::StaScenarioId scenario)
    {
        auto pass = crosstalk_pass(view, scenario);
        if (!pass)
            return std::unexpected(pass.error());
        return arrivals(view, scenario, *pass);
    }

    namespace
    {
        // Less than this changes no delay worth another pass (seconds).
        constexpr double settled_delta = 1e-12;

        bool with_crosstalk(const le::StaAnalysisData &options, const le::StaScenarioData &scenario) { return options.crosstalk || scenario.crosstalk; }

        // An option that isn't applied would leave the slacks wrong without a word.
        Result<void> check_applied(const le::StaAnalysisData &options)
        {
            if (options.aocv_enabled && options.statistical_timing == le::StaStatisticalTiming::ON)
                return fail("STA-VAR-008", "slack isn't worked out: aocv_enabled and statistical_timing are both on, and each allows for the same variation; turn one off");
            return {};
        }

        std::vector<delaycalc::CellVariation> cell_variations(const le::Root &root, le::StaCornerId corner)
        {
            std::vector<delaycalc::CellVariation> out;
            for (const le::StaCellVariationId id : root.get_sta_corner_cell_variations(corner))
            {
                const le::StaCellVariationData *d = root.get_sta_cell_variation(id);
                if (!d)
                    continue;
                delaycalc::CellVariation &v = out.emplace_back(delaycalc::CellVariation{.cells = d->cells, .ratio = d->ratio});
                for (const int mm : {delaycalc::early, delaycalc::late})
                    for (const int rf : {delaycalc::rise, delaycalc::fall})
                        v.applies[mm][rf] = d->early_late != (mm == delaycalc::early ? le::StaEarlyLate::LATE : le::StaEarlyLate::EARLY) &&
                                            d->rf != (rf == delaycalc::rise ? le::StaRiseFall::FALL : le::StaRiseFall::RISE);
            }
            return out;
        }

        std::vector<search::DepthTable> depth_tables(const le::Root &root, le::StaCornerId corner)
        {
            std::vector<search::DepthTable> out;
            for (const le::StaDepthDerateId id : root.get_sta_corner_depth_derates(corner))
            {
                const le::StaDepthDerateData *d = root.get_sta_depth_derate(id);
                if (!d)
                    continue;
                search::DepthTable &t = out.emplace_back(search::DepthTable{.cells = d->cells, .net = d->kind == le::StaArcKind::NET, .depths = d->depths, .distances = {}, .values = d->values});
                for (const double um : d->distances)
                    t.distances.push_back(um * 1e-6);
                for (const int mm : {delaycalc::early, delaycalc::late})
                    for (const int rf : {delaycalc::rise, delaycalc::fall})
                        for (const search::PathUse use : {search::PathUse::clock, search::PathUse::data})
                            t.applies[mm][rf][static_cast<int>(use)] = d->early_late != (mm == delaycalc::early ? le::StaEarlyLate::LATE : le::StaEarlyLate::EARLY) &&
                                                                       d->rf != (rf == delaycalc::rise ? le::StaRiseFall::FALL : le::StaRiseFall::RISE) &&
                                                                       d->part != (use == search::PathUse::clock ? le::StaPathPart::DATA : le::StaPathPart::CLOCK);
            }
            return out;
        }

        si::CrosstalkOptions crosstalk_options(const le::StaAnalysisData &options)
        {
            return {.limits = {.min_ratio = options.crosstalk_min_share, .small_chance = options.crosstalk_small_chance},
                    .windows = {.infinite = options.crosstalk_any_time, .edge_limit = static_cast<int>(options.clock_lcm_limit)}};
        }

        // The nets whose crosstalk may differ after these changes: those whose own
        // transitions, times or network changed, and their neighbours.
        std::vector<netlist::Index> disturbed(const delaycalc::DelayChanges &delays, const search::ClockChanges &clocks, const search::ArrivalChanges &arrivals,
                                              const search::Arrivals &now, const parasitics::ParasiticCache &parasitics)
        {
            const graph::TimingGraph &graph = now.graph();
            const netlist::FlatNetlist &n = graph.netlist();
            const delaycalc::DelayCalc &calc = *now.clocks().delays_ptr();
            std::vector<std::uint8_t> marked(n.nets().size(), 0);
            std::vector<netlist::Index> out;
            const auto mark = [&](netlist::Index net)
            {
                if (net != netlist::none && !std::exchange(marked[net], std::uint8_t(1)))
                    out.push_back(net);
            };
            const auto at = [&](graph::VertexId v) { mark(n.pins()[graph.vertices()[v].pin].net); };
            for (const netlist::Index net : delays.nets)
                mark(net);
            for (const graph::EdgeId e : delays.edges)
                at(graph.edges()[e].to);
            for (const graph::VertexId v : delays.slews)
            {
                at(v);
                // A driver's resistance is read at its input's slew.
                graph.for_each_out(v, [&](graph::EdgeId e) { at(graph.edges()[e].to); });
            }
            for (const auto *list : {&clocks.vertices, &arrivals.vertices, &arrivals.ideal})
                for (const graph::VertexId v : *list)
                    at(v);
            // What drives or loads a net is another.
            for (const netlist::Index net : delays.graph.other_nets)
                mark(net);
            for (netlist::Index net = delays.graph.nets; net < n.nets().size(); ++net)
                mark(net);
            for (const graph::EdgeId e : delays.graph.other_edges)
                at(graph.edges()[e].to);
            for (std::size_t i = 0, own = out.size(); i < own; ++i)
                for (int mm : {0, 1})
                    if (const auto corner = calc.rc_corner(mm))
                        for (const netlist::Index net : parasitics.neighbours(out[i], *corner))
                            mark(net);
            std::ranges::sort(out);
            return out;
        }
    }

    Result<int> Engine::crosstalk_pass(const le::ReadView &view, le::StaScenarioId scenario)
    {
        const le::StaScenarioData *s = view.root().get_sta_scenario(scenario);
        const le::StaAnalysisData options = model::options(view.root());
        int last = 0;
        if (s && with_crosstalk(options, *s))
        {
            std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>> before;
            // Always from timing without crosstalk, so that the result depends on
            // the design alone and not on what was timed before.
            for (int pass = 1; pass <= options.crosstalk_passes; ++pass)
            {
                auto deltas = crosstalk(view, scenario, pass - 1);
                if (!deltas)
                    return std::unexpected(deltas.error());
                {
                    std::lock_guard lock(timing_mutex_);
                    crosstalk_[{scenario.index, pass}] = *deltas;
                }
                last = pass;
                if (si::largest_change(before ? std::span(*before) : std::span<const delaycalc::CrosstalkDelta>(), **deltas) < settled_delta)
                    break;
                before = *deltas;
            }
        }
        std::lock_guard lock(timing_mutex_);
        last_pass_[scenario.index] = last;
        if (last == 0)
        {
            // Off: the other passes' results go.
            const auto from = std::pair(scenario.index, 1), to = std::pair(scenario.index + 1, 0);
            timing_.erase(timing_.lower_bound(from), timing_.lower_bound(to));
            crosstalk_.erase(crosstalk_.lower_bound(from), crosstalk_.lower_bound(to));
        }
        return last;
    }

    Result<std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>>> Engine::crosstalk(const le::ReadView &view, le::StaScenarioId scenario, int pass)
    {
        auto data = arrivals(view, scenario, pass);
        if (!data)
            return std::unexpected(data.error());
        std::uint64_t seen = 0;
        {
            std::scoped_lock lock(delay_mutex_, timing_mutex_);
            seen = changes_seen_;
            if (const auto it = timing_.find({scenario.index, pass}); it != timing_.end())
                if (const Timing &t = it->second; t.crosstalk && t.arrivals == *data && !t.crosstalk_old && t.crosstalk_changes == seen)
                    return t.crosstalk->deltas();
        }
        auto rc = parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        const si::CrosstalkOptions options = crosstalk_options(model::options(view.root()));
        const graph::TimingGraph &graph = (*data)->graph();
        Timing timing = take_timing(scenario, pass);
        const bool own = timing.arrivals == *data;
        // Each pass has the same exclusions: the first says what is wrong with them.
        si::Exclusions exclusions(view.root(), scenario, graph.netlist());
        const bool other_exclusions = !(exclusions == timing.exclusions);
        if (pass == 0 && other_exclusions)
            exclusions = si::Exclusions(view.root(), scenario, graph.netlist(), &messages_);
        const Timing::Unseen &unseen = timing.for_crosstalk;
        const bool full = !own || !timing.crosstalk || other_exclusions || timing.crosstalk_options != options || unseen.delays.full || unseen.clocks.full ||
                          unseen.arrivals.full;
        Result<std::shared_ptr<const si::Crosstalk>> made = std::unexpected(Error{});
        si::Windows::Pairs clock_pairs;
        {
            const si::CrosstalkCalculator calculator(view.root(), *data, **rc, exclusions, options);
            clock_pairs = calculator.clock_pairs();
            if (full || !(clock_pairs == timing.clock_pairs))
                made = si::Crosstalk::run(calculator, graph.netlist().nets().size(), &executor_);
            else
                made = si::Crosstalk::update(std::move(timing.crosstalk), calculator, unseen.delays.graph.nets, graph.netlist().nets().size(),
                                             disturbed(unseen.delays, unseen.clocks, unseen.arrivals, **data, **rc), &executor_);
        }
        if (own)
        {
            timing.for_crosstalk = {};
            timing.crosstalk = made ? *made : nullptr;
            timing.crosstalk_old = false;
            timing.crosstalk_changes = seen;
            timing.crosstalk_options = options;
            timing.exclusions = std::move(exclusions);
            timing.clock_pairs = std::move(clock_pairs);
            keep_timing(scenario, pass, std::move(timing));
        }
        if (!made)
            return std::unexpected(made.error());
        return (*made)->deltas();
    }

    Result<Engine::CrosstalkDetails> Engine::crosstalk_details(const le::ReadView &view, le::StaScenarioId scenario)
    {
        const auto pass = crosstalk_pass(view, scenario);
        if (!pass)
            return std::unexpected(pass.error());
        if (*pass == 0)
            return CrosstalkDetails();
        auto data = arrivals(view, scenario, *pass - 1);
        if (!data)
            return std::unexpected(data.error());
        auto rc = parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        struct Behind
        {
            std::shared_ptr<const parasitics::ParasiticCache> rc;
            si::Exclusions exclusions;
            si::CrosstalkCalculator calculator;
            Behind(const le::ReadView &view, le::StaScenarioId scenario, std::shared_ptr<const search::Arrivals> data, std::shared_ptr<const parasitics::ParasiticCache> parasitics)
                : rc(std::move(parasitics)), exclusions(view.root(), scenario, data->graph().netlist()),
                  calculator(view.root(), std::move(data), *rc, exclusions, crosstalk_options(model::options(view.root())))
            {
            }
        };
        const auto behind = std::make_shared<const Behind>(view, scenario, std::move(*data), std::move(*rc));
        return CrosstalkDetails(std::shared_ptr<const si::CrosstalkCalculator>(behind, &behind->calculator));
    }

    Result<search::PathCrosstalk> Engine::path_crosstalk(const le::ReadView &view, le::StaScenarioId scenario)
    {
        auto details = crosstalk_details(view, scenario);
        if (!details)
            return std::unexpected(details.error());
        if (!*details)
            return search::PathCrosstalk();
        const auto own = std::make_shared<si::PathCrosstalkCalculator>(details->calculator());
        return [own](graph::EdgeId edge, int mm, int rf, const search::PathSwitching &at) { return (*own)(edge, mm, rf, at); };
    }

    Result<si::CoupledNets> Engine::coupled_nets(const le::ReadView &view, le::StaScenarioId scenario)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData *s = root.get_sta_scenario(scenario);
        const le::StaCornerData *corner = s ? root.get_sta_corner(s->corner) : nullptr;
        if (!corner)
            return fail("STA-SCN-007", "the scenario doesn't exist or has no corner");
        auto rc = parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        std::array<std::optional<le::RcCornerId>, 2> corners;
        for (const bool late : {false, true})
        {
            auto found = model::rc_corner(root, *corner, late);
            if (!found)
                return std::unexpected(found.error());
            corners[late] = *found;
        }
        return si::coupled_nets(**rc, (*rc)->netlist_ptr()->nets().size(), corners);
    }

    Result<std::shared_ptr<const si::Glitches>> Engine::glitches(const le::ReadView &view, le::StaScenarioId scenario, unsigned regions)
    {
        const le::StaScenarioData *s = view.root().get_sta_scenario(scenario);
        if (!s)
            return fail("STA-SCN-007", "the scenario doesn't exist");
        const le::StaAnalysisData options = model::options(view.root());
        auto data = arrivals(view, scenario);
        if (!data)
            return std::unexpected(data.error());
        auto rc = parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        // Crosstalk's own first pass reports what is wrong with them, if it is on.
        si::Exclusions exclusions(view.root(), scenario, (*data)->graph().netlist(), with_crosstalk(options, *s) ? nullptr : &messages_);
        return si::Glitches::run(view.root(), std::move(*data), std::move(*rc), std::move(exclusions),
                                 {.neighbours = crosstalk_options(options), .min_height = options.glitch_min_height, .regions = regions, .follow = options.follow_glitches}, &executor_);
    }

    Result<std::shared_ptr<const delaycalc::DelayCalc>> Engine::delay_calc(const le::ReadView &view, le::StaScenarioId scenario, int pass)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData *s = root.get_sta_scenario(scenario);
        if (!s)
            return fail("STA-SCN-007", "the scenario doesn't exist");
        std::shared_ptr<const std::vector<delaycalc::CrosstalkDelta>> deltas;
        if (pass > 0)
        {
            std::lock_guard lock(timing_mutex_);
            deltas = crosstalk_[{scenario.index, pass}];
        }
        // The first pass says what is wrong with the design; the others would again.
        util::MessageLog *const messages = pass == 0 ? &messages_ : nullptr;
        const le::StaCornerData *corner = root.get_sta_corner(s->corner);
        if (!corner)
            return fail("STA-SCN-007", std::format("scenario {} has no corner", s->name));
        auto mode = mode_graph(view, s->mode);
        if (!mode)
            return std::unexpected(mode.error());
        if (!mode->graph)
            return fail("STA-SCN-007", std::format("scenario {} has no mode", s->name));
        {
            // The graph too: a forced link or another current design makes a
            // new one without a database change.
            std::scoped_lock lock(delay_mutex_, timing_mutex_);
            const auto it = timing_.find({scenario.index, pass});
            if (it != timing_.end() && it->second.delays && it->second.changes == changes_seen_ && it->second.generation == scenario.generation
                && &it->second.delays->graph() == mode->graph.get() && it->second.delays->crosstalk_ptr() == deltas)
                return it->second.delays;
        }
        delaycalc::Inputs in;
        in.graph = mode->graph;
        in.passes = mode->arcs->passes_ptr();
        for (bool late : {false, true})
        {
            auto binding = scenario_binding(view, scenario, late);
            if (!binding)
                return std::unexpected(binding.error());
            in.binding[late] = *binding;
            auto rc = model::rc_corner(root, *corner, late);
            if (!rc)
                return std::unexpected(rc.error());
            in.rc_corner[late] = *rc;
        }
        if (auto one = check_one_model(*corner, s->corner.index, in.binding); !one)
            return std::unexpected(one.error());
        auto rc = parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        in.parasitics = *rc;
        in.sdc = compiled_sdc(view, s->mode);
        auto clocks = clock_network(view, s->mode);
        if (!clocks)
            return std::unexpected(clocks.error());
        if (*clocks)
        {
            in.clock_slews = (*clocks)->ideal_slews();
            for (const search::Clock &clock : (*clocks)->clocks())
                in.starts.insert(in.starts.end(), clock.sources.begin(), clock.sources.end());
        }
        for (const sdc::CompiledConstraint *c : in.sdc->of(le::ChangeKlass::StaIoDelay))
            if (const auto *d = root.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation}); d && !d->output)
                for (netlist::Index pin : c->targets.pins)
                    in.starts.push_back(in.graph->vertex(pin, true));
        const auto libs = libraries(root);
        in.library_owner = libs;
        if (auto chosen = model::corner_libraries(*corner, *libs, true))
            in.libraries = *chosen;
        const le::StaAnalysisData options = model::options(root);
        in.crosstalk = std::move(deltas);
        in.overrides = delaycalc::Overrides::read(root, scenario, *in.graph, messages);
        // With crosstalk the neighbours are worked out: their coupling is itself.
        in.options.coupling_factor = with_crosstalk(options, *s) ? 1.0 : options.coupling_cap_factor;
        in.options.extrapolation_warn = options.table_extrapolation_warn;
        in.options.disable_tristate = options.ignore_tristate_enables;
        in.options.transition_lower = options.transition_lower_pct / 100.0;
        in.options.transition_upper = options.transition_upper_pct / 100.0;
        in.options.elmore = options.wire_delay_model == le::StaWireDelayModel::ELMORE;
        if (options.delay_calc_model != le::StaDelayCalcModel::NLDM)
        {
            in.options.currents_expected = options.delay_calc_model == le::StaDelayCalcModel::CCS;
            if (auto tables = current_tables(libs); in.options.currents_expected || !tables->empty())
            {
                in.options.currents = true;
                in.currents = std::move(tables);
            }
        }
        in.options.statistical = may_vary(root, options, s->corner);
        in.options.variation_expected = options.statistical_timing == le::StaStatisticalTiming::ON;
        if (in.options.statistical)
        {
            in.options.variations = cell_variations(root, s->corner);
            in.options.moments = options.lvf_moments && has_moments(libs);
            in.options.transitions = options.statistical_transitions;
        }
        std::uint64_t seen = 0;
        {
            std::lock_guard lock(delay_mutex_);
            seen = changes_seen_;
            if (!root.get_sta_mode_wire_load_settings(s->mode).empty() && wire_load_reported_.insert(s->mode.index).second)
                if (const le::StaModeData *mode = root.get_sta_mode(s->mode))
                    messages_.report("STA-DLY-003", util::Severity::info,
                                     std::format("mode {} has wire-load settings (set_wire_load_*): STA doesn't use wire-load models, "
                                                 "so they don't affect timing",
                                                 mode->name));
        }
        Timing timing = take_timing(scenario, pass);
        std::vector<netlist::Index> nets;
        if (timing.rc != in.parasitics)
            timing.rc_position = {};
        if (auto changed = in.parasitics->changed_since(timing.rc_position); changed && timing.rc == in.parasitics)
            nets = std::move(*changed);
        else
            timing.delays = nullptr;
        timing.rc = in.parasitics;
        // What was made of the last delays lets go of them, the last step first.
        search::Slacks::release(timing.slacks);
        search::Arrivals::release(timing.arrivals);
        search::ClockArrivals::release(timing.clocks);
        delaycalc::DelayChanges changes;
        auto result = delaycalc::DelayCalc::update(root, std::move(timing.delays), in, nets, full_above(root, *in.graph), &executor_, messages, changes);
        if (!result)
            return result;
        const std::size_t most = in.graph->vertices().size();
        for (Timing::Unseen *unseen : {&timing.for_clocks, &timing.for_arrivals, &timing.for_slacks, &timing.for_crosstalk})
        {
            for (auto *list : {&unseen->clocks.vertices, &unseen->arrivals.vertices, &unseen->arrivals.other_tags, &unseen->arrivals.ideal})
                drop(*list, changes.graph.vertices);
            add(unseen->delays, changes, most);
        }
        timing.worked.delays_full = changes.full;
        timing.worked.delays = changes.vertices;
        timing.changes = seen;
        timing.delays = *result;
        keep_timing(scenario, pass, std::move(timing));
        return result;
    }

    std::optional<std::string> Engine::rc_source(const le::ReadView &view, le::NetId net)
    {
        const le::Root &root = view.root();
        const le::NetData *data = root.get_net(net);
        auto linked = netlist(view);
        if (!data || !linked)
            return std::nullopt;
        const netlist::FlatNetlist &n = **linked;
        netlist::Index flat = n.net(le::OccurrenceOf<le::NetId>{net, {}});
        for (netlist::Index h = 0; flat == netlist::none && h < n.hier_instances().size(); ++h)
            if (n.hier_instances()[h].schematic == data->schematic)
                flat = n.net(le::OccurrenceOf<le::NetId>{net, n.path(h)});
        if (flat == netlist::none)
            return std::nullopt;
        le::StaScenarioId scenario = view.current_sta_scenario();
        if (!root.get_sta_scenario(scenario))
        {
            const auto active = model::active_scenarios(root);
            scenario = active.empty() ? le::StaScenarioId{} : active.front();
        }
        return rc_source(view, flat, scenario);
    }

    std::optional<std::string> Engine::rc_source(const le::ReadView &view, netlist::Index net, le::StaScenarioId scenario)
    {
        const le::Root &root = view.root();
        // With no scenario, timing would make the default corner, or use it.
        const le::StaScenarioData *s = root.get_sta_scenario(scenario);
        const auto id = s ? std::optional(s->corner) : model::find_corner(root, model::default_corner_name);
        const le::StaCornerData *c = id ? root.get_sta_corner(*id) : nullptr;
        const auto corner = model::rc_corner(root, c ? *c : model::default_corner(std::string(model::default_corner_name)), true);
        if (!corner)
            return std::nullopt;
        auto cache = parasitics(view);
        if (*corner && cache)
            if (auto rc = (*cache)->find(net, **corner))
                if (const le::NetParasiticsData *object = root.get_net_parasitics(rc->id))
                    return "parasitics:" + object->source;
        return std::string("none");
    }

    std::shared_ptr<const liberty::CompiledLibraries> Engine::libraries(const le::Root &root) { return liberty::libraries(liberty_, root); }

    bool Engine::may_vary(const le::Root &root, const le::StaAnalysisData &options, le::StaCornerId id)
    {
        using enum le::StaStatisticalTiming;
        // (Depth derates allow for the same variation.)
        if (options.statistical_timing == OFF || (options.statistical_timing == AUTO && options.aocv_enabled))
            return false;
        if (options.statistical_timing == ON || !root.get_sta_corner_cell_variations(id).empty())
            return true;
        const auto libs = libraries(root);
        std::lock_guard lock(varied_mutex_);
        if (varied_of_ != std::pair(libs, options.lvf_moments))
        {
            varied_ = delaycalc::with_variation(*libs, options.lvf_moments);
            varied_of_ = {libs, options.lvf_moments};
        }
        if (const le::StaCornerData *corner = root.get_sta_corner(id); corner && !varied_.empty())
            for (const bool late : {false, true})
                if (const auto chosen = model::corner_libraries(*corner, *libs, late); chosen && std::ranges::any_of(*chosen, [&](const auto *l) { return varied_.contains(l); }))
                    return true;
        return false;
    }

    bool Engine::has_moments(const std::shared_ptr<const liberty::CompiledLibraries> &libraries)
    {
        std::lock_guard lock(varied_mutex_);
        if (moments_of_ != libraries)
        {
            moments_ = delaycalc::has_moments(*libraries);
            moments_of_ = libraries;
        }
        return moments_;
    }

    std::shared_ptr<const delaycalc::CurrentTables> Engine::current_tables(const std::shared_ptr<const liberty::CompiledLibraries> &libraries)
    {
        std::lock_guard lock(currents_mutex_);
        if (!currents_ || currents_of_ != libraries)
        {
            currents_ = delaycalc::CurrentTables::of(*libraries, &executor_);
            currents_of_ = libraries;
        }
        return currents_;
    }

    namespace
    {
        netlist::LinkOptions link_options(const le::ReadView &view)
        {
            const le::Root &root = view.root();
            const le::StaAnalysisData options = model::options(root);
            netlist::LinkOptions link{.top = options.top, .allow_black_boxes = options.link_allow_black_boxes};
            if (!root.get_design(link.top))
                link.top = netlist::default_top(root, view.current_layout(), view.current_schematic());
            link.layout = root.get_design_layout(link.top);
            return link;
        }
    }

    le::DesignId Engine::design_to_time(const le::ReadView &view) { return link_options(view).top; }

    Result<std::shared_ptr<const netlist::FlatNetlist>> Engine::netlist(const le::ReadView &view)
    {
        {
            std::lock_guard lock(netlist_mutex_);
            if (netlist_ && !netlist_everything_ && netlist_->options() == link_options(view))
                if (auto next = netlist::FlatNetlist::follow({netlist_, leaf_cells_}, view.root(), netlist_log_, &messages_))
                {
                    netlist_ = std::move(next->netlist);
                    leaf_cells_ = std::move(next->cells);
                    netlist_log_.clear();
                    return netlist_;
                }
        }
        return link(view);
    }

    Result<std::shared_ptr<const netlist::LeafCells>> Engine::leaf_cells(const le::ReadView &view)
    {
        if (auto linked = netlist(view); !linked)
            return std::unexpected(linked.error());
        std::lock_guard lock(netlist_mutex_);
        return leaf_cells_;
    }

    Result<std::shared_ptr<const power::Supplies>> Engine::supplies(const le::ReadView &view)
    {
        auto cells = leaf_cells(view);
        if (!cells)
            return std::unexpected(cells.error());
        // Neither changes while the view is open.
        auto linked = linked_netlist();
        std::lock_guard lock(supplies_mutex_);
        if (!supplies_ || power_intent_changed_ || supplies_->netlist() != linked || supplies_->cells() != *cells)
        {
            supplies_ = power::Supplies::build(view.root(), std::move(linked), std::move(*cells), &messages_);
            power_intent_changed_ = false;
        }
        return supplies_;
    }

    Result<std::shared_ptr<const power::PowerState>> Engine::power_state(const le::ReadView &view, le::StaModeId mode)
    {
        const le::StaModeData *data = view.root().get_sta_mode(mode);
        if (!data || data->power_state.empty())
            return nullptr;
        auto now = supplies(view);
        if (!now)
            return std::unexpected(now.error());
        std::lock_guard lock(supplies_mutex_);
        auto &[name, state] = power_states_[mode.index];
        if (!state || name != data->power_state || state->supplies() != *now)
        {
            state = nullptr;
            auto built = power::PowerState::build(view.root(), std::move(*now), data->power_state);
            if (!built)
                return fail(built.error().id, std::format("mode {}: {}", data->name, built.error().text));
            name = data->power_state;
            state = std::move(*built);
        }
        return state;
    }

    Result<std::shared_ptr<const netlist::FlatNetlist>> Engine::link(const le::ReadView &view)
    {
        auto compiled = libraries(view.root());
        std::lock_guard lock(netlist_mutex_);
        auto linked = netlist::FlatNetlist::link(view, std::move(compiled), link_options(view), &messages_);
        if (!linked)
            return std::unexpected(linked.error());
        netlist_ = *linked;
        leaf_cells_ = netlist_->linked_cells();
        netlist_log_.clear();
        netlist_everything_ = false;
        return netlist_;
    }

    std::shared_ptr<const netlist::FlatNetlist> Engine::linked_netlist()
    {
        std::lock_guard lock(netlist_mutex_);
        return netlist_;
    }

    std::shared_ptr<const netlist::LeafCells> Engine::linked_cells()
    {
        std::lock_guard lock(netlist_mutex_);
        return leaf_cells_;
    }

    Result<std::shared_ptr<const graph::TimingGraph>> Engine::graph(const le::ReadView &view)
    {
        auto linked = netlist(view);
        if (!linked)
            return std::unexpected(linked.error());
        return graph_of(*linked);
    }

    std::shared_ptr<const graph::TimingGraph> Engine::linked_graph()
    {
        auto linked = linked_netlist();
        return linked ? graph_of(std::move(linked)) : nullptr;
    }

    std::shared_ptr<const graph::TimingGraph> Engine::graph_of(std::shared_ptr<const netlist::FlatNetlist> linked)
    {
        std::lock_guard lock(graph_mutex_);
        if (graph_ && graph_->netlist_ptr() == linked)
            return graph_;
        if (auto followed = graph_ ? graph::TimingGraph::follow(*graph_, linked) : nullptr)
            return graph_ = std::move(followed);
        graph_ = graph::TimingGraph::build(std::move(linked), &executor_);
        graph_->levelize({}, nullptr, &executor_); // loops are reported by mode_graph()
        return graph_;
    }

    Result<search::ModeGraph> Engine::mode_graph(const le::ReadView &view, le::StaModeId mode)
    {
        auto timing = graph(view);
        if (!timing)
            return std::unexpected(timing.error());
        auto sdc = compiled_sdc(view, mode);
        if (!sdc)
            return search::ModeGraph{};
        auto leaves = leaf_cells(view);
        if (!leaves)
            return std::unexpected(leaves.error());
        const bool preset_clear = model::options(view.root()).async_pin_to_output_paths;
        auto power = power_state(view, mode);
        if (!power)
            return std::unexpected(power.error());
        {
            std::lock_guard lock(clock_mutex_);
            if (const auto it = modes_.find(mode.index); it != modes_.end() && it->second.base == *timing && it->second.sdc == sdc &&
                (!it->second.leaves || it->second.leaves == *leaves) && it->second.preset_clear == preset_clear && it->second.power == *power)
                return it->second.result;
        }
        auto arcs = search::ModeArcs::build(view.root(), sdc.get(), **timing, **leaves, &messages_, preset_clear, power->get());
        if (!arcs->by_library_cell())
            *leaves = nullptr;
        std::lock_guard lock(clock_mutex_);
        ModeCache &cache = modes_[mode.index];
        // Most constraint edits change no arc: keep the graph then.
        if (cache.base == *timing && cache.result.arcs->same_as(*arcs))
        {
            cache.sdc = std::move(sdc);
            cache.leaves = std::move(*leaves);
            cache.preset_clear = preset_clear;
            cache.power = std::move(*power);
            return cache.result;
        }
        cache = {*timing, std::move(sdc), std::move(*leaves), preset_clear, std::move(*power), search::mode_graph(*timing, std::move(arcs))};
        if (cache.result.graph != *timing)
            cache.result.graph->report_loops(messages_);
        else if (loops_reported_ != *timing)
        {
            (*timing)->report_loops(messages_);
            loops_reported_ = *timing;
        }
        return cache.result;
    }

    Result<std::shared_ptr<const search::ClockNetwork>> Engine::clock_network(const le::ReadView &view, le::StaModeId mode)
    {
        auto timing = mode_graph(view, mode);
        if (!timing)
            return std::unexpected(timing.error());
        auto sdc = compiled_sdc(view, mode);
        if (!sdc)
            return std::shared_ptr<const search::ClockNetwork>();
        std::shared_ptr<const search::ClockNetwork> previous;
        {
            std::lock_guard lock(clock_mutex_);
            const auto &cached = clock_networks_[mode.index];
            previous = cached;
            if (cached && cached->graph_ptr() == timing->graph && cached->arcs_ptr() == timing->arcs && cached->sdc_ptr() == sdc)
                return cached;
        }
        // Built unlocked: a thread waiting in a parallel loop may take on
        // another task that asks for a clock network.
        auto built = search::ClockNetwork::build(view.root(), std::move(sdc), *timing, &executor_, &messages_, previous.get());
        std::lock_guard lock(clock_mutex_);
        return clock_networks_[mode.index] = std::move(built);
    }

    Result<std::shared_ptr<const search::ClockArrivals>> Engine::clock_arrivals(const le::ReadView &view, le::StaScenarioId scenario, int pass)
    {
        auto delays = delay_calc(view, scenario, pass);
        if (!delays)
            return std::unexpected(delays.error());
        auto network = clock_network(view, view.root().get_sta_scenario(scenario)->mode);
        if (!network)
            return std::unexpected(network.error());
        if (!*network)
            return fail("STA-SCN-007", "the scenario has no mode");
        const le::StaCornerId corner = view.root().get_sta_scenario(scenario)->corner;
        std::shared_ptr<const graph::CornerBinding> binding[2];
        for (bool late : {false, true})
        {
            auto bound = scenario_binding(view, scenario, late);
            if (!bound)
                return std::unexpected(bound.error());
            binding[late] = *bound;
        }
        const auto &sdc = (*network)->sdc_ptr();
        const auto &graph = (*network)->graph_ptr();
        const le::StaAnalysisData analysis = model::options(view.root());
        const double sigmas = (*delays)->varies() ? analysis.statistical_sigmas : 0;
        search::DepthOptions depth{.on = analysis.aocv_enabled, .statistical = false, .default_distance = 0, .tables = {}, .libraries = {}};
        std::shared_ptr<const liberty::CompiledLibraries> depth_libraries;
        std::uint64_t places = 0;
        if (depth.on || sigmas != 0)
        {
            auto all = libraries(view.root());
            std::vector<const liberty::CompiledLibrary *> used;
            for (const bool late : {false, true})
                if (const auto chosen = model::corner_libraries(*view.root().get_sta_corner(corner), *all, late))
                    used.insert(used.end(), chosen->begin(), chosen->end());
            depth.statistical = !depth.on && std::ranges::any_of(used, [](const liberty::CompiledLibrary *l)
                                                                 { return !l->ocv_derates().empty() && std::ranges::any_of(l->cells(), [](const auto &c) { return c.ocv_derate_distance >= 0; }); });
            if (depth.used())
            {
                depth.default_distance = analysis.aocv_default_distance * 1e-6;
                if (depth.on)
                    depth.tables = depth_tables(view.root(), corner);
                depth.libraries = std::move(used);
                depth_libraries = std::move(all);
                std::lock_guard lock(delay_mutex_);
                places = places_seen_;
            }
        }
        const auto same_depths = [&](const Timing &t)
        { return t.depth_libraries == depth_libraries && t.depth == depth && (!t.derates || !t.derates->by_extents() || (t.depth_network == *network && t.depth_places == places)); };
        const auto same_derates = [&](const Timing &t)
        {
            return t.derates && t.derates_sdc == sdc && t.derates_graph == graph && t.derates->sigmas() == sigmas && same_depths(t) &&
                   (!t.derates->by_library_cell() || (t.derates_binding[0] == binding[0] && t.derates_binding[1] == binding[1]));
        };
        {
            std::lock_guard lock(timing_mutex_);
            if (const auto it = timing_.find({scenario.index, pass}); it != timing_.end())
                if (const Timing &t = it->second; t.clocks && t.clocks->delays_ptr() == *delays && t.clocks->network_ptr() == *network && same_derates(t))
                    return t.clocks;
        }
        Timing timing = take_timing(scenario, pass);
        bool followed = false;
        if (!same_derates(timing))
        {
            // The derates of a few cells: their edges.
            const auto follow = [&](const std::vector<graph::EdgeId> &edges)
            {
                followed = true;
                for (Timing::Unseen *unseen : {&timing.for_clocks, &timing.for_arrivals, &timing.for_slacks})
                {
                    add(unseen->delays.edges, edges, graph->vertices().size(), unseen->delays.full);
                    drop(unseen->delays.edges, unseen->delays.graph.edges);
                }
            };
            const bool may_follow = timing.derates && timing.clocks && timing.derates->by_extents() && timing.delays == *delays && !timing.for_clocks.delays.full;
            std::shared_ptr<const search::Derates> derates;
            std::vector<graph::EdgeId> edges;
            // A resize seldom changes the depth or distance of any path.
            if (timing.derates && timing.derates->by_extents() && timing.derates_sdc == sdc && timing.derates_graph == graph && timing.derates->sigmas() == sigmas && same_depths(timing) &&
                timing.derates_binding[0] && timing.derates_binding[1])
                derates = search::Derates::rebound(timing.derates, timing.derates_binding, binding, edges);
            timing.worked.derates_full = !derates;
            if (derates)
            {
                if (derates != timing.derates && may_follow)
                    follow(edges);
                timing.derates = std::move(derates);
            }
            else
            {
                derates = search::Derates::build(view.root(), *sdc, graph, binding, &messages_, sigmas, depth, network->get(), &executor_);
                if (pass == 0)
                    for (const auto &note : derates->notes())
                        if (!timing.derates || std::ranges::find(timing.derates->notes(), note) == timing.derates->notes().end())
                            messages_.report(note.first, util::Severity::warning, note.second);
                // Most constraint edits change no derate.
                if (!timing.derates || timing.derates_graph != graph || !timing.derates->same_as(*derates, {}))
                {
                    // With depth derates most other edits change those of a few cells.
                    if (may_follow)
                        if (const auto changed = derates->changed_edges(*timing.derates, timing.for_clocks.delays.graph))
                            follow(*changed);
                    timing.derates = std::move(derates);
                }
            }
            timing.depth = std::move(depth);
            timing.depth_libraries = depth_libraries;
            timing.depth_network = timing.derates->by_extents() ? *network : nullptr;
            timing.depth_places = places;
            timing.derates_sdc = sdc;
            timing.derates_graph = graph;
            for (int mm : {0, 1})
                timing.derates_binding[mm] = timing.derates->by_library_cell() ? binding[mm] : nullptr;
        }
        // Another thread's timing says nothing about these delays.
        timing.for_clocks.delays.full |= timing.delays != *delays;
        search::ClockChanges changes;
        auto built = search::ClockArrivals::update(std::move(timing.clocks), *network, *delays, timing.derates, timing.for_clocks.delays, &executor_, changes, followed);
        if (timing.delays != *delays)
            return built;
        timing.for_clocks = {};
        const std::size_t most = graph->vertices().size();
        for (Timing::Unseen *unseen : {&timing.for_arrivals, &timing.for_slacks, &timing.for_crosstalk})
            add(unseen->clocks, changes, most);
        timing.worked.clocks_full = changes.full;
        timing.clocks = built;
        keep_timing(scenario, pass, std::move(timing));
        return built;
    }

    Result<std::shared_ptr<const search::Arrivals>> Engine::arrivals(const le::ReadView &view, le::StaScenarioId scenario, int pass)
    {
        auto clocks = clock_arrivals(view, scenario, pass);
        if (!clocks)
            return std::unexpected(clocks.error());
        const le::StaAnalysisData analysis = model::options(view.root());
        const search::ArrivalOptions options{.unconstrained = analysis.time_unconstrained_data,
                                             .edge_limit = static_cast<int>(analysis.clock_lcm_limit),
                                             .latch_passes = static_cast<int>(analysis.latch_max_iterations)};
        {
            // The clock arrivals are new after a change of the delays or of any constraint.
            std::lock_guard lock(timing_mutex_);
            if (const auto it = timing_.find({scenario.index, pass}); it != timing_.end())
                if (const Timing &t = it->second; t.arrivals && t.arrivals->clocks_ptr() == *clocks && t.arrivals->options() == options)
                    return t.arrivals;
        }
        Timing timing = take_timing(scenario, pass);
        const bool own = timing.clocks == *clocks;
        search::Slacks::release(timing.slacks);
        const std::size_t most = (*clocks)->network().graph().vertices().size();
        search::ArrivalChanges changes;
        auto built = search::Arrivals::update(view.root(), own ? std::move(timing.arrivals) : nullptr, *clocks, options, timing.for_arrivals.delays, timing.for_arrivals.clocks,
                                              full_above(view.root(), (*clocks)->network().graph()), &executor_, pass == 0 ? &messages_ : nullptr, changes);
        if (!own)
            return built; // another thread's timing
        if (!built)
        {
            timing.arrivals = nullptr;
            timing.for_arrivals = {};
            timing.for_slacks.arrivals.full = true;
            timing.for_crosstalk.arrivals.full = true;
            keep_timing(scenario, pass, std::move(timing));
            return std::unexpected(built.error());
        }
        timing.for_arrivals = {};
        add(timing.for_slacks.arrivals, changes, most);
        add(timing.for_crosstalk.arrivals, changes, most);
        timing.crosstalk_old = true;
        timing.worked.arrivals_full = changes.full;
        timing.worked.arrivals = changes.worked_out;
        timing.arrivals = *built;
        keep_timing(scenario, pass, std::move(timing));
        return *built;
    }

    Result<std::shared_ptr<const search::Slacks>> Engine::slacks(const le::ReadView &view, le::StaScenarioId scenario)
    {
        if (auto applied = check_applied(model::options(view.root())); !applied)
            return std::unexpected(applied.error());
        auto pass_made = crosstalk_pass(view, scenario);
        if (!pass_made)
            return std::unexpected(pass_made.error());
        const int pass = *pass_made;
        auto data = arrivals(view, scenario, pass);
        if (!data)
            return std::unexpected(data.error());
        if ((*data)->clocks().derates().no_depth_tables())
            return fail("STA-VAR-007", "slack isn't worked out: aocv_enabled is on, but neither the libraries nor the corner have a depth derate for any cell of the design; "
                                       "give the corner some with create_sta_depth_derate, or turn the option off");
        const le::Root &root = view.root();
        const le::StaScenarioData &s = *root.get_sta_scenario(scenario);
        const le::StaAnalysisData options = model::options(root);
        search::SlackInputs in{.arrivals = *data,
                               .libraries = libraries(root),
                               .setup = s.setup,
                               .hold = s.hold,
                               .edge_limit = static_cast<int>(options.clock_lcm_limit),
                               .crpr = options.shared_clock_credit,
                               .crpr_any_transition = options.shared_clock_credit_edges == le::StaSharedClockEdges::EITHER,
                               .crpr_threshold = options.shared_clock_credit_below};
        for (bool late : {false, true})
        {
            auto binding = scenario_binding(view, scenario, late);
            if (!binding)
                return std::unexpected(binding.error());
            in.binding[late] = *binding;
        }
        {
            // The arrivals are new after a change of the delays or of any constraint.
            std::lock_guard lock(timing_mutex_);
            if (const auto it = timing_.find({scenario.index, pass}); it != timing_.end() && it->second.slacks && it->second.slacks->inputs() == in)
                return it->second.slacks;
        }
        Timing timing = take_timing(scenario, pass);
        const bool own = timing.arrivals == *data;
        const Timing::Unseen &unseen = timing.for_slacks;
        search::SlackChanges changes;
        auto built = search::Slacks::update(root, own ? std::move(timing.slacks) : nullptr, std::move(in), unseen.delays, unseen.clocks, unseen.arrivals,
                                            full_above(root, (*data)->graph()), &executor_, &messages_, changes);
        if (!own)
            return built; // another thread's timing
        timing.for_slacks = {};
        timing.slacks = built ? *built : nullptr;
        timing.worked.slacks_full = changes.full;
        timing.worked.required = changes.worked_out;
        timing.worked.refined = changes.refined;
        keep_timing(scenario, pass, std::move(timing));
        return built;
    }

    Result<std::shared_ptr<const graph::CornerBinding>> Engine::corner_binding(const le::ReadView &view, le::StaCornerId corner, bool late)
    {
        const le::StaCornerData *data = view.root().get_sta_corner(corner);
        if (!data)
            return fail("STA-SCN-007", "the corner doesn't exist");
        auto timing = graph(view);
        if (!timing)
            return std::unexpected(timing.error());
        auto leaves = leaf_cells(view);
        if (!leaves)
            return std::unexpected(leaves.error());
        const auto libs = libraries(view.root());
        auto chosen = model::corner_libraries(*data, *libs, late);
        if (!chosen)
            return std::unexpected(chosen.error());
        std::lock_guard lock(binding_mutex_);
        BindingCache &cache = bindings_[{corner.index, late}];
        // Library pointers are only compared while `libs` holds them.
        std::optional<graph::GraphChanges> changes;
        if (cache.binding && cache.generation == corner.generation && cache.libraries == *chosen && cache.libs == libs)
            changes = graph::difference(*cache.graph, **timing);
        if (!changes)
        {
            auto bound = graph::bind_corners(**timing, *leaves, {*chosen}, &messages_);
            cache = {corner.generation, *timing, *leaves, *chosen, libs, std::make_shared<const graph::CornerBinding>(std::move(bound.front())), delaycalc::mixed_models(*chosen)};
        }
        else if (changes->any() || cache.leaves != *leaves)
        {
            cache.binding = std::make_shared<const graph::CornerBinding>(graph::rebind(*cache.binding, **timing, *leaves, *chosen, &messages_, *changes));
            cache.graph = *timing;
            cache.leaves = *leaves;
        }
        return cache.binding;
    }

    Result<std::shared_ptr<const graph::CornerBinding>> Engine::scenario_binding(const le::ReadView &view, le::StaScenarioId scenario, bool late)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData *data = root.get_sta_scenario(scenario);
        if (!data)
            return fail("STA-SCN-007", "the scenario doesn't exist");
        auto corner = corner_binding(view, data->corner, late);
        if (!corner)
            return corner;
        const le::StaModeData *mode = root.get_sta_mode(data->mode);
        if (!mode || (mode->power_state.empty() && root.get_sta_mode_voltages(data->mode).empty() && root.get_sta_corner_supply_voltages(data->corner).empty()))
            return corner;
        std::uint64_t seen = 0;
        {
            std::lock_guard lock(delay_mutex_);
            seen = changes_seen_;
        }
        {
            std::lock_guard lock(binding_mutex_);
            if (const auto it = voltage_bindings_.find({scenario.index, late}); it != voltage_bindings_.end())
                if (const VoltageBinding &cache = it->second; cache.generation == scenario.generation && cache.changes == seen && cache.corner == *corner)
                    return cache.binding;
        }
        const auto supplies = this->supplies(view);
        if (!supplies)
            return std::unexpected(supplies.error());
        const auto state = power_state(view, data->mode);
        if (!state)
            return std::unexpected(state.error());
        util::MessageLog said;
        const std::vector<power::SupplyVoltage> volts = power::voltages(root, **supplies, state->get(), data->mode, data->corner, &said);
        const auto libs = libraries(root);
        auto among = model::corner_libraries(*root.get_sta_corner(data->corner), *libs, late);
        if (!among)
            return std::unexpected(among.error());
        power::LibraryChooser chooser(root, *libs, std::move(*among), late, model::options(root).voltage_scaling == le::StaVoltageScaling::INTERPOLATE);
        const auto &leaves = (*corner)->leaves->leaves;
        const power::VoltageExceptions exceptions(root, data->corner, *(*supplies)->netlist(), *(*corner)->leaves, &said);
        auto warnings = said.take_output();
        std::vector<netlist::Index> other_voltage;
        std::vector<graph::BoundCell> chosen(leaves.size());
        auto interpolated = std::make_shared<delaycalc::InterpolatedCells>();
        // By cell, its supplies and whether an exception names it, of which there are few; with whether the library is for other voltages.
        using Kind = std::tuple<const liberty::CompiledCell *, std::vector<netlist::Index>, bool>;
        std::map<Kind, std::pair<graph::BoundCell, bool>> known;
        Kind key;
        auto &[cell_of, supplies_of, excepted] = key;
        for (netlist::Index i = 0; i < leaves.size(); ++i)
        {
            const liberty::CompiledCell *cell = leaves[i].cell;
            if (!cell || cell->pg_pins.empty())
                continue;
            cell_of = cell;
            excepted = exceptions.covers(i);
            supplies_of.clear();
            for (std::size_t pg = 0; pg < cell->pg_pins.size(); ++pg)
                supplies_of.push_back((*supplies)->pg_supply(i, pg));
            auto at = known.find(key);
            if (at == known.end())
            {
                power::PinVolts pins;
                for (const netlist::Index s : supplies_of)
                    pins.push_back(s == netlist::none ? std::nullopt : volts[s].volts[late]);
                const auto &choice = chooser.choose(*cell, pins, excepted);
                const auto made = choice ? timed_cell(libs, cell->name, *choice) : std::unexpected(choice.error());
                if (!made)
                {
                    std::string text = std::format("scenario {}, {} analysis, cell {}: {}", data->name, late ? "late" : "early", (*supplies)->netlist()->instances()[i].name, made.error().text);
                    // Perhaps an exception was meant for it.
                    for (const std::string &one : exceptions.unused())
                        text += "; a voltage exception's " + one;
                    return fail(made.error().id, std::move(text));
                }
                if (made->interpolated)
                    interpolated->add(made->interpolated);
                at = known.emplace(key, std::pair(made->bound, choice->nearest)).first;
            }
            chosen[i] = at->second.first;
            if (at->second.second)
                other_voltage.push_back(i);
        }
        const auto timing = graph(view);
        if (!timing)
            return std::unexpected(timing.error());
        // (Before the lock: this may run other work.)
        std::vector<graph::NetCrossing> crossings = power::net_crossings(**timing, **supplies, volts, late, exceptions, executor_);
        std::lock_guard lock(binding_mutex_);
        VoltageBinding &cache = voltage_bindings_[{scenario.index, late}];
        // Cells are only compared while the corner's binding is of the same libraries, and the cached one holds the interpolated.
        if (!cache.binding || cache.corner != *corner || cache.cells != chosen ||
            !std::ranges::equal(crossings, cache.binding->crossings ? std::span(*cache.binding->crossings) : std::span<const graph::NetCrossing>()) ||
            !std::ranges::equal(other_voltage, cache.binding->other_voltage ? std::span(*cache.binding->other_voltage) : std::span<const netlist::Index>()))
        {
            const bool others = std::ranges::any_of(std::views::iota(std::size_t{0}, chosen.size()), [&](std::size_t i) { return chosen[i].cell && chosen[i].cell != (*corner)->cells[i]; });
            cache.binding = *corner;
            if (others || !crossings.empty() || !other_voltage.empty())
            {
                graph::CornerBinding own = graph::with_cells(**corner, **timing, chosen, &messages_);
                if (!interpolated->empty())
                    own.interpolated = std::move(interpolated);
                if (!crossings.empty())
                    own.crossings = std::make_shared<const std::vector<graph::NetCrossing>>(std::move(crossings));
                if (!other_voltage.empty())
                    own.other_voltage = std::make_shared<const std::vector<netlist::Index>>(std::move(other_voltage));
                cache.binding = std::make_shared<const graph::CornerBinding>(std::move(own));
            }
        }
        // Once, not after each edit; and early and late analysis have the same.
        if (late && cache.warnings != warnings)
        {
            power::voltages(root, **supplies, state->get(), data->mode, data->corner, &messages_);
            power::VoltageExceptions(root, data->corner, *(*supplies)->netlist(), *(*corner)->leaves, &messages_);
            cache.warnings = std::move(warnings);
        }
        cache.generation = scenario.generation;
        cache.changes = seen;
        cache.corner = std::move(*corner);
        cache.cells = std::move(chosen);
        return cache.binding;
    }

    Result<Engine::TimedCell> Engine::timed_cell(const std::shared_ptr<const liberty::CompiledLibraries> &libraries, const std::string &cell, const power::LibraryChoice &choice)
    {
        if (!choice.library)
            return TimedCell{};
        if (!choice.place)
            return TimedCell{.bound = {choice.library->cell(cell), choice.library}, .interpolated = {}};
        std::lock_guard lock(interpolated_mutex_);
        if (interpolated_of_ != libraries)
        {
            interpolated_.clear();
            interpolated_of_ = libraries;
        }
        const std::pair key{cell, *choice.place};
        auto found = interpolated_.find(key);
        auto made = found == interpolated_.end() ? nullptr : found->second.lock();
        if (!made)
        {
            std::erase_if(interpolated_, [](const auto &one) { return one.second.expired(); });
            auto built = delaycalc::InterpolatedCell::make(cell, *choice.place);
            if (!built)
                return std::unexpected(built.error());
            made = std::move(*built);
            interpolated_[key] = made;
        }
        return TimedCell{.bound = {&made->cell(), choice.library}, .interpolated = std::move(made)};
    }

    Result<void> Engine::check_one_model(const le::StaCornerData &corner, std::uint32_t index, const std::shared_ptr<const graph::CornerBinding> (&binding)[2])
    {
        std::lock_guard lock(binding_mutex_);
        for (const bool late : {true, false})
        {
            const auto it = bindings_.find({index, late});
            if (it == bindings_.end() || it->second.mixed.empty())
                continue;
            for (netlist::Index i = 0; i < binding[late]->cells.size(); ++i)
                if (const auto found = it->second.mixed.find(binding[late]->library_cell(i)); found != it->second.mixed.end())
                {
                    const liberty::CompiledCell *cell = found->first;
                    const delaycalc::MixedModels &m = found->second;
                    return fail("STA-DLY-012",
                                std::format("delays aren't worked out: corner {} has cell {} in two libraries that model it differently: {} ({}) and {} ({}). Read only one of these files, "
                                            "or name the one to use with update_sta_corner -library_names",
                                            corner.name, cell->name, m.first->name(), delaycalc::models(*cell), m.second->name(), delaycalc::models(*m.second->cell(cell->name))));
                }
        }
        return {};
    }

    std::shared_ptr<const sdc::CompiledSdc> Engine::compiled_sdc(const le::ReadView &view, le::StaModeId mode)
    {
        if (!view.root().get_sta_mode(mode))
            return nullptr;
        std::shared_ptr<const netlist::FlatNetlist> linked;
        if (auto found = netlist(view))
            linked = *found;
        std::lock_guard lock(sdc_mutex_);
        SdcCache &cache = sdc_[mode.index];
        if (!cache.compiled || cache.compiled->netlist() != linked || cache.compiled->mode() != mode)
        {
            const bool unchanged = cache.compiled && cache.compiled->mode() == mode && cache.seen == sdc_log_.size();
            cache.compiled = std::make_shared<const sdc::CompiledSdc>(sdc::CompiledSdc::compile(view.root(), mode, linked, unchanged ? cache.compiled.get() : nullptr));
        }
        else if (cache.seen < sdc_log_.size())
        {
            auto patched = std::make_shared<sdc::CompiledSdc>(*cache.compiled);
            patched->patch(view.root(), std::span(sdc_log_).subspan(cache.seen));
            cache.compiled = std::move(patched);
        }
        cache.seen = sdc_log_.size();
        // Every mode has caught up: the log can start again.
        if (std::ranges::all_of(sdc_, [&](const auto &entry) { return entry.second.seen == sdc_log_.size(); }))
        {
            sdc_log_.clear();
            for (auto &[index, c] : sdc_)
                c.seen = 0;
        }
        return cache.compiled;
    }

    namespace
    {
        // sta depends on liberty, so it is always built in.
        le::ext::ExtensionContext liberty_context(const le::ext::ExtensionContext &ctx) { return ctx.other("liberty").value(); }
    }

    std::shared_ptr<Engine> existing_engine(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<SessionHolder>([](SessionHolder &holder) { return holder.engine; });
    }

    std::shared_ptr<Engine> engine(le::ext::ExtensionContext &ctx)
    {
        if (auto existing = existing_engine(ctx))
            return existing;
        // Outside with_data: no other extension's state is reached under its lock.
        le::ext::ExtensionContext liberty = liberty_context(ctx);
        return ctx.with_data<SessionHolder>(
            [&](SessionHolder &holder)
            {
                if (!holder.engine)
                    holder.engine = std::make_shared<Engine>(std::move(liberty));
                return holder.engine;
            });
    }

    void reset(le::ext::ExtensionContext &ctx)
    {
        // Queries already running keep their shared_ptr to the old engine
        // and finish on it; the next one gets the new engine.
        // The version goes on, so that no snapshot takes the new engine's for its own.
        auto fresh = std::make_shared<Engine>(liberty_context(ctx), existing_engine(ctx).get());
        ctx.with_data<SessionHolder>([&](SessionHolder &holder) { holder.engine = std::move(fresh); });
    }
}
