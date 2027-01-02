#include "sta/timing.hpp"

#include "api/results.hpp"
#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "results/snapshot.hpp"
#include "search/what_if.hpp"
#include "upf/library_choice.hpp"
#include "upf/voltage_exceptions.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <utility>

namespace sta
{
    using graph::VertexId;
    using search::Slacks;

    namespace
    {
        static_assert(static_cast<int>(Analysis::hold) == delaycalc::early && static_cast<int>(Analysis::setup) == delaycalc::late);
        static_assert(static_cast<int>(Transition::rise) == delaycalc::rise && static_cast<int>(Transition::fall) == delaycalc::fall);
        int number(Analysis a) { return static_cast<int>(a); }
        int number(Transition t) { return static_cast<int>(t); }
        Transition transition(int rf) { return static_cast<Transition>(rf); }
        bool is_set(double x) { return x == x; }

        // A pin's vertices: a bidirectional one has two.
        template <typename Fn>
        void each_vertex(const graph::TimingGraph &graph, Pin pin, Fn fn)
        {
            if (pin.index >= graph.netlist().pins().size())
                return;
            const VertexId in = graph.vertex(pin.index, false), out = graph.vertex(pin.index, true);
            if (in != graph::none)
                fn(in);
            if (out != graph::none && out != in)
                fn(out);
        }

        SlackSummary shown(const search::SlackSummary &s)
        {
            return {.endpoints = s.endpoints, .failing = s.violations, .worst = s.endpoints ? std::optional(s.worst) : std::nullopt, .total_negative = s.total_negative};
        }

        struct Listeners
        {
            struct One
            {
                Timing::Listener updated;
                // What it was given last.
                std::uint64_t version = 0;
                le::DesignId design;
                std::set<le::StaScenarioId> scenarios;

                // Whether any of it is new; it is given then.
                bool give(const TimingResults::Data &timing)
                {
                    const le::DesignId top = timing.netlist->top();
                    if (version != timing.version || design != top)
                        scenarios.clear();
                    version = timing.version;
                    design = top;
                    const std::size_t before = scenarios.size();
                    scenarios.insert(timing.scenarios.begin(), timing.scenarios.end());
                    return scenarios.size() != before;
                }
            };
            std::map<Timing::ListenerId, One> all;
            Timing::ListenerId last = 0;
        };
        thread_local bool telling = false;

        // The active scenarios'.
        Result<TimingResults> work_out(Engine &engine, const le::ext::ReadView &view)
        {
            auto ids = model::timed_scenarios(view.root(), {});
            if (!ids)
                return std::unexpected(ids.error());
            auto data = api::work_out(engine, view, std::move(*ids));
            if (!data)
                return std::unexpected(data.error());
            return TimingResults(std::make_shared<const TimingResults::Data>(std::move(*data)));
        }
    }

    namespace api
    {
        Result<TimingResults::Data> work_out(Engine &engine, const le::ReadView &view, std::vector<le::StaScenarioId> scenarios)
        {
            const le::Root &root = view.root();
            TimingResults::Data out;
            // Before anything is read: a change that comes meanwhile makes it stale.
            out.version = engine.timing_version();
            engine.sync_concurrency(view);
            auto netlist = engine.netlist(view);
            if (!netlist)
                return std::unexpected(netlist.error());
            out.netlist = std::move(*netlist);
            for (const le::StaScenarioId id : scenarios)
            {
                auto slacks = engine.slacks(view, id);
                if (!slacks)
                    return fail(slacks.error().id, std::format("scenario {}: {}", root.get_sta_scenario(id)->name, slacks.error().text));
                out.slacks.push_back(std::move(*slacks));
            }
            out.scenarios = std::move(scenarios);
            return out;
        }

        void tell(le::ext::ExtensionContext &ctx, const TimingResults::Data &timing)
        {
            if (telling)
                return;
            std::vector<Timing::ListenerId> ids;
            ctx.with_data<Listeners>(
                [&](Listeners &l)
                {
                    for (auto &[id, listener] : l.all)
                        if (listener.give(timing))
                            ids.push_back(id);
                });
            if (ids.empty())
                return;
            const TimingResults results(std::make_shared<const TimingResults::Data>(timing));
            struct Told
            {
                Told() { telling = true; }
                ~Told() { telling = false; }
            } told;
            for (const Timing::ListenerId id : ids)
            {
                // One that an earlier one removed isn't called.
                const Timing::Listener listener = ctx.with_data<Listeners>(
                    [&](Listeners &l)
                    {
                        const auto at = l.all.find(id);
                        return at == l.all.end() ? Timing::Listener() : at->second.updated;
                    });
                if (listener)
                    listener(results);
            }
        }
    }

    const Slacks *TimingResults::Data::of(le::StaScenarioId scenario) const
    {
        const auto at = std::ranges::find(scenarios, scenario);
        return at == scenarios.end() ? nullptr : slacks[static_cast<std::size_t>(at - scenarios.begin())].get();
    }

    std::span<const le::StaScenarioId> TimingResults::scenarios() const { return data_->scenarios; }
    le::DesignId TimingResults::design() const { return data_->netlist->top(); }
    std::size_t TimingResults::pin_count() const { return data_->netlist->pins().size(); }

    std::optional<Pin> TimingResults::pin(std::string_view name) const
    {
        const netlist::Index i = data_->netlist->find_pin(name);
        return i == netlist::none ? std::nullopt : std::optional(Pin{i});
    }
    std::optional<Pin> TimingResults::pin(const le::OccurrenceOf<le::PinId> &pin) const
    {
        const netlist::Index i = data_->netlist->pin(pin);
        return i == netlist::none ? std::nullopt : std::optional(Pin{i});
    }
    std::optional<Pin> TimingResults::port(le::PortId port) const
    {
        const netlist::Index i = data_->netlist->port(port);
        return i == netlist::none ? std::nullopt : std::optional(Pin{i});
    }
    std::string TimingResults::name(Pin pin) const { return pin.index < pin_count() ? data_->netlist->pin_name(pin.index) : ""; }
    le::OccurrenceOf<le::PinId> TimingResults::pin_id(Pin pin) const
    {
        if (pin.index >= pin_count())
            return {};
        const netlist::FlatPin &p = data_->netlist->pins()[pin.index];
        return p.is_port() || !p.pin.valid() ? le::OccurrenceOf<le::PinId>{} : data_->netlist->pin_occurrence(pin.index);
    }
    le::PortId TimingResults::port_id(Pin pin) const { return pin.index < pin_count() ? data_->netlist->pins()[pin.index].port : le::PortId{}; }
    bool TimingResults::same_pins(const TimingResults &other) const { return data_->netlist == other.data_->netlist; }

    std::optional<double> TimingResults::slack(Pin pin, Analysis analysis, le::StaScenarioId scenario) const
    {
        const Slacks *slacks = data_->of(scenario);
        if (!slacks)
            return std::nullopt;
        std::optional<double> out;
        each_vertex(slacks->arrivals().graph(), pin,
                    [&](VertexId v)
                    {
                        if (const double s = slacks->slack(v, number(analysis)); is_set(s))
                            out = std::min(out.value_or(s), s);
                    });
        return out;
    }
    std::optional<double> TimingResults::slack(Pin pin, Analysis analysis) const
    {
        std::optional<double> out;
        for (const le::StaScenarioId id : data_->scenarios)
            if (const auto s = slack(pin, analysis, id))
                out = std::min(out.value_or(*s), *s);
        return out;
    }

    std::vector<PinArrival> TimingResults::arrivals(Pin pin, Analysis analysis, le::StaScenarioId scenario) const
    {
        std::vector<PinArrival> out;
        const Slacks *slacks = data_->of(scenario);
        if (!slacks)
            return out;
        const search::Arrivals &arrivals = slacks->arrivals();
        const int mm = number(analysis);
        each_vertex(arrivals.graph(), pin,
                    [&](VertexId v)
                    {
                        const auto here = arrivals.at(v);
                        for (std::size_t i = 0; i < here.size(); ++i)
                        {
                            const search::Tag tag = search::Arrivals::tag(here[i].tag);
                            // The same paths again, without the clock's latency.
                            if (tag.no_latency)
                                continue;
                            for (const int rf : {delaycalc::rise, delaycalc::fall})
                            {
                                if (!is_set(here[i].v[mm][rf]))
                                    continue;
                                const double required = slacks->required(v, i, mm, rf);
                                out.push_back({.clock = tag.clock < 0 ? "" : arrivals.clocks().network().clocks()[static_cast<std::size_t>(tag.clock)].name,
                                               .launch = transition(tag.edge),
                                               .clock_as_data = tag.clock_as_data,
                                               .transition = transition(rf),
                                               .arrival = here[i].v[mm][rf],
                                               .required = is_set(required) ? std::optional(required) : std::nullopt});
                            }
                        }
                    });
        return out;
    }

    std::optional<double> TimingResults::slew(Pin pin, Analysis analysis, Transition transition, le::StaScenarioId scenario) const
    {
        const Slacks *slacks = data_->of(scenario);
        if (!slacks)
            return std::nullopt;
        const delaycalc::DelayCalc &delays = *slacks->arrivals().clocks().delays_ptr();
        const int mm = number(analysis), rf = number(transition);
        std::optional<double> out;
        each_vertex(delays.graph(), pin,
                    [&](VertexId v)
                    {
                        const double s = delays.transition_measure().to_table(delays.slew(v, mm, rf), rf);
                        out = !out ? s : analysis == Analysis::setup ? std::max(*out, s) : std::min(*out, s);
                    });
        return out;
    }

    std::optional<double> TimingResults::load(Pin pin, Analysis analysis, Transition transition, le::StaScenarioId scenario) const
    {
        const Slacks *slacks = data_->of(scenario);
        if (!slacks)
            return std::nullopt;
        const delaycalc::DelayCalc &delays = *slacks->arrivals().clocks().delays_ptr();
        std::optional<double> out;
        each_vertex(delays.graph(), pin,
                    [&](VertexId v)
                    {
                        if (delays.graph().vertices()[v].drives && data_->netlist->pins()[pin.index].net != netlist::none)
                            out = delays.load(v, number(analysis), number(transition));
                    });
        return out;
    }

    std::vector<PinDelay> TimingResults::delays_to(Pin pin, Analysis analysis, le::StaScenarioId scenario) const
    {
        std::vector<PinDelay> out;
        const Slacks *slacks = data_->of(scenario);
        if (!slacks)
            return out;
        const delaycalc::DelayCalc &delays = *slacks->arrivals().clocks().delays_ptr();
        const graph::TimingGraph &graph = delays.graph();
        const int mm = number(analysis);
        each_vertex(graph, pin,
                    [&](VertexId v)
                    {
                        graph.for_each_in(v,
                                          [&](graph::EdgeId e)
                                          {
                                              const delaycalc::EdgeTiming &timing = delays.edge(e);
                                              const graph::Edge &edge = graph.edges()[e];
                                              const delaycalc::CrosstalkDelta *crosstalk = delays.crosstalk(e);
                                              for (const int in : {delaycalc::rise, delaycalc::fall})
                                                  for (const int rf : {delaycalc::rise, delaycalc::fall})
                                                      if (timing.has(mm, in, rf))
                                                          out.push_back({.from = {graph.vertices()[edge.from].pin},
                                                                         .from_transition = transition(in),
                                                                         .transition = transition(rf),
                                                                         .net = edge.kind == graph::EdgeKind::net,
                                                                         .delay = timing.delay[mm][in][rf],
                                                                         .slew = delays.transition_measure().to_table(timing.slew[mm][in][rf], rf),
                                                                         .crosstalk = crosstalk ? crosstalk->delay[mm][rf] : 0});
                                          });
                    });
        return out;
    }

    SlackSummary TimingResults::summary(Analysis analysis, le::StaScenarioId scenario) const
    {
        const Slacks *slacks = data_->of(scenario);
        return slacks ? shown(slacks->summary(number(analysis))) : SlackSummary{};
    }

    std::vector<GroupSummary> TimingResults::groups(Analysis analysis, le::StaScenarioId scenario) const
    {
        std::vector<GroupSummary> out;
        if (const Slacks *slacks = data_->of(scenario))
        {
            const std::vector<search::SlackSummary> all = slacks->summaries(number(analysis));
            for (std::size_t g = 0; g < all.size(); ++g)
                if (all[g].endpoints)
                    out.push_back({.group = static_cast<int>(g), .name = slacks->group_name(static_cast<int>(g)), .slack = shown(all[g])});
        }
        return out;
    }

    std::vector<EndpointSlack> TimingResults::endpoints(Analysis analysis, le::StaScenarioId scenario) const
    {
        std::vector<EndpointSlack> out;
        if (const Slacks *slacks = data_->of(scenario))
        {
            const std::vector<graph::Vertex> &vertices = slacks->arrivals().graph().vertices();
            for (const search::EndpointSlack &e : slacks->endpoints())
                if (e.mm == number(analysis))
                    out.push_back({.pin = {vertices[e.endpoint].pin}, .group = e.group, .slack = e.slack});
        }
        return out;
    }

    Result<Timing> Timing::of(const le::ext::ExtensionContext &ctx)
    {
        auto own = ctx.other("sta");
        if (!own)
            return fail("STA-API-006", own.error());
        return Timing(std::move(*own));
    }
    Timing Timing::of(LeHandle *session) { return Timing(le::ext::ExtensionContext(session, "sta")); }

    Result<TimingResults> Timing::update()
    {
        if (const auto made = model::ensure_scenarios(ctx_, "sta_run"); !made)
            return std::unexpected(made.error());
        auto results = [&]
        {
            const le::ext::ReadView view = ctx_.read();
            return work_out(*engine(ctx_), view);
        }();
        if (results)
            api::tell(ctx_, *results->data_);
        return results;
    }

    Result<TimingResults> Timing::update(const le::ext::ReadView &view) { return work_out(*engine(ctx_), view); }

    Result<le::StaSnapshotId> Timing::run(std::span<const std::string> args)
    {
        if (const auto made = model::ensure_scenarios(ctx_, "sta_run"); !made)
            return std::unexpected(made.error());
        return results::run(ctx_, *engine(ctx_), args);
    }

    bool Timing::up_to_date(const TimingResults &results, const le::ext::ReadView &view) const
    {
        le::ext::ExtensionContext ctx = ctx_;
        const auto engine = existing_engine(ctx);
        return engine && engine->timing_version() == results.data_->version && engine->design_to_time(view) == results.design();
    }

    Result<ResizeEstimate> Timing::estimate_resize(const TimingResults &results, const le::ext::ReadView &view, Pin pin, std::string_view lib_cell,
                                                   le::StaScenarioId scenario) const
    {
        const Slacks *slacks = results.data_->of(scenario);
        if (!slacks || !up_to_date(results, view))
            return fail("STA-API-007", slacks ? "the timing results are out of date" : "the timing results are without that scenario");
        const netlist::FlatNetlist &netlist = *results.data_->netlist;
        const netlist::Index instance = pin.index < netlist.pins().size() ? netlist.pins()[pin.index].instance : netlist::none;
        if (instance == netlist::none || netlist.pins()[pin.index].deleted)
            return fail("STA-API-008", std::format("{} isn't a cell's pin", pin.index < netlist.pins().size() ? netlist.pin_name(pin.index) : "that"));
        const std::string &name = netlist.instances()[instance].name;
        if (search::drives_clock(slacks->arrivals().clocks().network(), instance))
            return fail("STA-API-008", std::format("{} is in a clock's network", name));

        le::ext::ExtensionContext ctx = ctx_;
        const auto engine = existing_engine(ctx);
        const le::Root &root = view.root();
        const auto libraries = engine->libraries(root);
        delaycalc::OtherCell other{.instance = instance};
        for (const int mm : {delaycalc::early, delaycalc::late})
        {
            const auto of_corner = model::corner_libraries(*root.get_sta_corner(root.get_sta_scenario(scenario)->corner), *libraries, mm == delaycalc::late);
            if (!of_corner)
                return std::unexpected(of_corner.error());
            const auto first = std::ranges::find_if(*of_corner, [&](const le::liberty::CompiledLibrary *library) { return library->cell(lib_cell); });
            if (first == of_corner->end())
                return fail("STA-API-008", std::format("the scenario's libraries have no cell {}", lib_cell));
            other.library[mm] = *first;
            other.cell[mm] = (*first)->cell(lib_cell);
            const graph::CornerBinding &binding = *slacks->inputs().binding[mm];
            const le::liberty::CompiledCell *own = binding.cells[instance];
            const auto of_corner_alone = engine->corner_binding(view, root.get_sta_scenario(scenario)->corner, mm == delaycalc::late);
            if (own && of_corner_alone && of_corner_alone->get() != &binding)
            {
                // Cells are timed at their voltages: it has those of the one whose place it takes. That
                // one's library says them, unless a voltage exception gave it one for others.
                const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
                const bool elsewhere = binding.other_voltage && std::ranges::binary_search(*binding.other_voltage, instance);
                std::shared_ptr<const power::Supplies> supplies;
                std::vector<power::SupplyVoltage> at;
                if (elsewhere)
                {
                    const auto found = engine->supplies(view);
                    if (!found)
                        return std::unexpected(found.error());
                    const auto state = engine->power_state(view, data.mode);
                    if (!state)
                        return std::unexpected(state.error());
                    supplies = *found;
                    at = power::voltages(root, *supplies, state->get(), data.mode, data.corner);
                }
                power::PinVolts volts;
                for (const le::liberty::CompiledPgPin &pin : other.cell[mm]->pg_pins)
                {
                    const auto same = std::ranges::find(own->pg_pins, pin.name, &le::liberty::CompiledPgPin::name);
                    if (same == own->pg_pins.end())
                        volts.push_back(std::nullopt);
                    else if (!elsewhere)
                        volts.push_back(same->voltage);
                    else
                    {
                        const auto &linked = binding.leaves->leaves[instance].cell->pg_pins;
                        const auto pg = std::ranges::find(linked, pin.name, &le::liberty::CompiledPgPin::name);
                        const netlist::Index supply = pg == linked.end() ? netlist::none : supplies->pg_supply(instance, static_cast<std::size_t>(pg - linked.begin()));
                        volts.push_back(supply == netlist::none ? std::nullopt : at[supply].volts[mm]);
                    }
                }
                power::LibraryChooser chooser(root, *libraries, *of_corner, mm == delaycalc::late, model::options(root).voltage_scaling == le::StaVoltageScaling::INTERPOLATE);
                const auto &chosen = chooser.choose(*other.cell[mm], volts, power::VoltageExceptions::cover(root, data.corner, netlist, instance, lib_cell));
                const auto timed = chosen ? engine->timed_cell(libraries, std::string(lib_cell), *chosen) : std::unexpected(chosen.error());
                if (!timed)
                    return std::unexpected(timed.error());
                other.library[mm] = timed->bound.library;
                other.cell[mm] = timed->bound.cell;
                other.interpolated[mm] = timed->interpolated;
            }
            if (!own || !netlist::alike(*own, *other.cell[mm]))
                return fail("STA-API-008", std::format("{} can't take the place of {} ({}): it has other pins, functions or arcs", lib_cell, name, own ? own->name : "no library cell"));
        }
        const auto rc = engine->parasitics(view);
        if (!rc)
            return std::unexpected(rc.error());
        const auto local = search::what_if(root, *slacks, **rc, std::move(other));
        if (!local)
            return std::unexpected(local.error());
        const auto slack = [&](int mm) { return ResizeEstimate::Slack{.now = local->now[mm], .resized = local->then[mm]}; };
        return ResizeEstimate{.setup = slack(delaycalc::late), .hold = slack(delaycalc::early)};
    }

    Timing::ListenerId Timing::on_update(Listener updated)
    {
        return ctx_.with_data<Listeners>(
            [&](Listeners &l)
            {
                l.all[++l.last].updated = std::move(updated);
                return l.last;
            });
    }
    void Timing::remove_listener(ListenerId id)
    {
        ctx_.with_data<Listeners>([&](Listeners &l) { l.all.erase(id); });
    }
}
