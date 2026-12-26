#include "results/properties.hpp"

#include "api/results.hpp"
#include "model/scenario.hpp"
#include "search/clock_skew.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sta::results
{
    using delaycalc::early;
    using delaycalc::fall;
    using delaycalc::late;
    using delaycalc::rise;
    using graph::EdgeId;
    using graph::VertexId;
    using le::ComputedValue;
    using le::ext::ExtensionContext;
    using le::ext::ReadView;
    using netlist::Index;
    using Unit = le::PropertyValue::Unit;

    namespace
    {
        // What a clock's edges do at the pins they trigger something at; the worst of both.
        struct ClockNumbers
        {
            std::size_t sinks = 0;
            double first = 0, last = 0, skew = 0;
        };

        // One scenario's timing.
        struct Timed
        {
            std::shared_ptr<const TimingResults::Data> data;
            TimingResults results;
            le::StaScenarioId scenario;

            explicit Timed(TimingResults::Data d) : data(std::make_shared<const TimingResults::Data>(std::move(d))), results(data), scenario(data->scenarios.front()) {}

            const netlist::FlatNetlist &netlist() const { return *data->netlist; }
            const search::Slacks &slacks() const { return *data->slacks.front(); }
            const search::Arrivals &arrivals() const { return slacks().arrivals(); }
            const search::ClockNetwork &network() const { return arrivals().clocks().network(); }
            const graph::TimingGraph &graph() const { return arrivals().graph(); }
            const delaycalc::DelayCalc &delays() const { return *arrivals().clocks().delays_ptr(); }

            // Nothing for a clock that gets to no such pin.
            std::optional<ClockNumbers> clock(le::StaClockId id) const
            {
                std::call_once(clocks_once_, [&] { work_out_clocks(); });
                const auto at = clocks_.find(id);
                return at == clocks_.end() ? std::nullopt : std::optional(at->second);
            }

        private:
            mutable std::once_flag clocks_once_;
            mutable std::map<le::StaClockId, ClockNumbers> clocks_;

            void work_out_clocks() const
            {
                const search::ClockTriggers triggers(network());
                for (int c = 0; c < static_cast<int>(network().clocks().size()); ++c)
                {
                    const search::Clock &clock = network().clocks()[static_cast<std::size_t>(c)];
                    if (!clock.valid)
                        continue;
                    std::optional<ClockNumbers> out;
                    std::vector<search::ClockSink> all;
                    for (const int edge : {rise, fall})
                    {
                        const std::vector<search::ClockSink> sinks = search::clock_sinks(arrivals().clocks(), triggers, c, edge);
                        if (sinks.empty())
                            continue;
                        const double first = std::ranges::min(sinks, {}, &search::ClockSink::early).early, last = std::ranges::max(sinks, {}, &search::ClockSink::late).late;
                        out = !out ? ClockNumbers{.first = first, .last = last, .skew = last - first}
                                   : ClockNumbers{.first = std::min(out->first, first), .last = std::max(out->last, last), .skew = std::max(out->skew, last - first)};
                        all.insert(all.end(), sinks.begin(), sinks.end());
                    }
                    if (out)
                    {
                        out->sinks = search::pin_count(all);
                        clocks_.emplace(clock.id, *out);
                    }
                }
            }
        };
        using TimedPtr = std::shared_ptr<const Timed>;

        // The timing that properties were read from last: one object after another is read.
        struct Kept
        {
            std::uint64_t version = 0;
            le::DesignId design;
            // Null for a scenario that can't be timed.
            std::map<le::StaScenarioId, TimedPtr> scenarios;
            // Held while one is worked out, so that another reader waits for it
            // instead of working it out too.
            std::shared_ptr<std::mutex> working = std::make_shared<std::mutex>();

            const TimedPtr *find(std::uint64_t v, le::DesignId d, le::StaScenarioId scenario) const
            {
                const auto at = version == v && design == d ? scenarios.find(scenario) : scenarios.end();
                return at == scenarios.end() ? nullptr : &at->second;
            }
        };

        TimedPtr timed(ExtensionContext &ctx, const ReadView &view, le::StaScenarioId scenario)
        {
            const auto engine = sta::engine(ctx);
            // Neither changes while the view is open.
            const std::uint64_t version = engine->timing_version();
            const le::DesignId design = Engine::design_to_time(view);
            const auto kept = [&](Kept &k)
            {
                const TimedPtr *found = k.find(version, design, scenario);
                return std::pair(found ? std::optional(*found) : std::nullopt, k.working);
            };
            const auto [known, working] = ctx.with_data<Kept>(kept);
            if (known)
                return *known;
            const std::lock_guard lock(*working);
            if (const auto now = ctx.with_data<Kept>(kept).first)
                return *now;
            TimedPtr out;
            if (auto data = api::work_out(*engine, view, {scenario}))
                out = std::make_shared<const Timed>(std::move(*data));
            else
                engine->messages().report(data.error().id, util::Severity::error, data.error().text + "; timing properties have no value");
            ctx.with_data<Kept>(
                [&](Kept &k)
                {
                    if (k.version != version || k.design != design)
                        k.scenarios.clear();
                    k.version = version;
                    k.design = design;
                    k.scenarios[scenario] = out;
                });
            return out;
        }

        // The current scenario, or without one those that are active.
        std::vector<le::StaScenarioId> scenarios_to_read(const ReadView &view)
        {
            if (const le::StaScenarioId current = view.current_sta_scenario(); view.root().get_sta_scenario(current))
                return {current};
            return model::active_scenarios(view.root());
        }
        // Nothing when one of them can't be timed: the rest might look better than it is.
        std::vector<TimedPtr> timed(ExtensionContext &ctx, const ReadView &view, std::optional<le::StaModeId> mode = {})
        {
            std::vector<TimedPtr> out;
            for (const le::StaScenarioId id : scenarios_to_read(view))
                if (!mode || view.root().get_sta_scenario(id)->mode == *mode)
                {
                    out.push_back(timed(ctx, view, id));
                    if (!out.back())
                        return {};
                }
            return out;
        }

        // As Layout Engine shows its own fields: in user units, to 15 digits.
        ComputedValue shown(const ReadView &view, std::optional<double> si, Unit unit)
        {
            if (!si)
                return std::monostate{};
            double value = le::to_user_units(*si, unit, view.user_units());
            std::array<char, 40> text;
            const auto end = std::to_chars(text.data(), text.data() + text.size(), value, std::chars_format::general, 15).ptr;
            std::from_chars(text.data(), end, value);
            return value;
        }
        ComputedValue shown(std::optional<std::int64_t> value) { return value ? ComputedValue(*value) : ComputedValue(); }

        std::optional<double> larger(std::optional<double> a, std::optional<double> b) { return !a ? b : !b ? a : std::max(*a, *b); }
        std::optional<double> smaller(std::optional<double> a, std::optional<double> b) { return !a ? b : !b ? a : std::min(*a, *b); }
        std::optional<double> worse(int mm, std::optional<double> a, std::optional<double> b) { return mm == late ? larger(a, b) : smaller(a, b); }
        // The worst of the scenarios' values.
        template <typename Fn>
        std::optional<double> worst(const std::vector<TimedPtr> &all, int mm, Fn fn)
        {
            std::optional<double> out;
            for (const TimedPtr &t : all)
                out = worse(mm, out, fn(*t));
            return out;
        }

        // Fn(VertexId) for a pin's vertices: a bidirectional one has two.
        template <typename Fn>
        void each_vertex(const graph::TimingGraph &graph, Index pin, Fn fn)
        {
            const VertexId in = graph.vertex(pin, false), out = graph.vertex(pin, true);
            if (in != graph::none)
                fn(in);
            if (out != graph::none && out != in)
                fn(out);
        }

        // The worst path through a pin: without a slack, only the latest (earliest) arrival.
        struct Through
        {
            std::optional<double> slack, arrival, required;
        };
        Through through(const Timed &t, Index pin, int mm)
        {
            const search::Slacks &slacks = t.slacks();
            const search::Arrivals &arrivals = t.arrivals();
            Through out;
            each_vertex(t.graph(), pin,
                        [&](VertexId v)
                        {
                            Through here;
                            const auto all = arrivals.at(v);
                            for (std::size_t i = 0; i < all.size(); ++i)
                                for (const int rf : {rise, fall})
                                {
                                    const double arrival = all[i].v[mm][rf], slack = slacks.slack_of(v, i, mm, rf);
                                    if (slack == slack && (!here.slack || slack < *here.slack))
                                        here = {.slack = slack, .arrival = arrival, .required = slacks.required(v, i, mm, rf)};
                                    else if (!here.slack && arrival == arrival && !search::Arrivals::tag(all[i].tag).no_latency)
                                        here.arrival = worse(mm, here.arrival, arrival);
                                }
                            // At an endpoint, what the reports say: what both clocks share is taken out.
                            std::optional<double> end;
                            for (const search::EndpointSlack &e : std::ranges::equal_range(slacks.endpoints(), v, {}, &search::EndpointSlack::endpoint))
                                if (e.mm == mm)
                                    end = smaller(end, e.slack);
                            if (end && here.slack)
                            {
                                if (arrivals.clocks().sigmas() == 0)
                                    *here.required += (mm == late ? 1 : -1) * (*end - *here.slack);
                                here.slack = end;
                            }
                            if (here.slack ? !out.slack || *here.slack < *out.slack : !out.slack && here.arrival)
                                out = here;
                        });
            return out;
        }
        Through through(const std::vector<TimedPtr> &all, Index pin, int mm)
        {
            Through out;
            for (const TimedPtr &t : all)
            {
                const Through here = through(*t, pin, mm);
                if (here.slack ? !out.slack || *here.slack < *out.slack : !out.slack && here.arrival && worse(mm, out.arrival, here.arrival) != out.arrival)
                    out = here;
            }
            return out;
        }
        std::optional<double> slack_of_pins(const std::vector<TimedPtr> &all, std::span<const Index> pins, int mm)
        {
            std::optional<double> out;
            for (const Index pin : pins)
                out = smaller(out, through(all, pin, mm).slack);
            return out;
        }

        // Timing takes 0 for what no library says. That isn't shown: a property has no value then,
        // unless something else gives it one.

        // Whether a pin is of a leaf without a library cell.
        bool no_library(const Timed &t, Index pin)
        {
            const Index leaf = t.netlist().pins()[pin].instance;
            return leaf != netlist::none && !t.delays().binding(early).cells[leaf] && !t.delays().binding(late).cells[leaf];
        }
        // Whether one of a net's pins (its loads) has a capacitance nobody knows.
        bool missing_loads(const Timed &t, Index net)
        {
            return net != netlist::none && std::ranges::any_of(t.netlist().nets()[net].pins, [&](Index p) { return t.netlist().pins()[p].loads() && no_library(t, p); });
        }
        // Whether nothing says how fast a pin switches: a cell without a library drives it, or
        // a port with no drive set and no cell of a library behind it.
        bool unknown_slew(const Timed &t, Index pin, int mm, int rf)
        {
            const netlist::FlatNetlist &n = t.netlist();
            const netlist::FlatPin &p = n.pins()[pin];
            if (p.net != netlist::none && t.delays().ideal(p.net))
                return false;
            const delaycalc::Overrides *overrides = t.delays().overrides();
            const auto overridden = [&](VertexId v) { return overrides && !std::isnan(overrides->transition(v, mm, rf)); };
            const auto undriven = [&](Index port)
            {
                const delaycalc::PortDrive *drive = t.delays().drive(port);
                return (!drive || drive->kind[mm][rf] == delaycalc::DriveKind::none) && !overridden(t.graph().vertex(port, true));
            };
            if (p.is_port() && p.drives())
                return undriven(pin) && missing_loads(t, p.net) && std::ranges::none_of(n.nets()[p.net].pins, [&](Index i) { return !n.pins()[i].is_port() && !no_library(t, i); });
            bool any = false, known = false;
            each_vertex(t.graph(), pin,
                        [&](VertexId v)
                        {
                            known |= overridden(v);
                            t.graph().for_each_in(v,
                                                  [&](EdgeId e)
                                                  {
                                                      if (t.graph().edges()[e].kind != graph::EdgeKind::net)
                                                          return;
                                                      const Index driver = t.graph().vertices()[t.graph().edges()[e].from].pin;
                                                      any = true;
                                                      known |= n.pins()[driver].is_port() ? !undriven(driver) || !no_library(t, pin) : !no_library(t, driver);
                                                  });
                        });
            return !known && (any || no_library(t, pin));
        }

        // The most that crosstalk makes a net's delay to a pin longer (late) or shorter.
        std::optional<double> crosstalk(const Timed &t, Index pin, int mm)
        {
            std::optional<double> out;
            each_vertex(t.graph(), pin,
                        [&](VertexId v)
                        {
                            t.graph().for_each_in(v,
                                                  [&](EdgeId e)
                                                  {
                                                      if (t.graph().edges()[e].kind != graph::EdgeKind::net)
                                                          return;
                                                      const delaycalc::CrosstalkDelta *delta = t.delays().crosstalk(e);
                                                      for (const int rf : {rise, fall})
                                                          out = worse(mm, out, delta ? delta->delay[mm][rf] : 0);
                                                  });
                        });
            return out;
        }

        // Tcl list of names (SDC names may have any character).
        std::string clock_names(const std::vector<TimedPtr> &all, Index pin)
        {
            std::vector<std::string> names;
            for (const TimedPtr &t : all)
                each_vertex(t->graph(), pin,
                            [&](VertexId v)
                            {
                                for (const search::ClockNetwork::At &at : t->network().at(v))
                                    if (const std::string &name = t->network().clocks()[static_cast<std::size_t>(at.clock)].name; std::ranges::find(names, name) == names.end())
                                        names.push_back(name);
                            });
            return util::join_tcl_list(names);
        }

        std::optional<std::int64_t> constant(const std::vector<TimedPtr> &all, Index pin)
        {
            std::optional<std::int64_t> out;
            for (const TimedPtr &t : all)
            {
                const VertexId v = t->graph().vertex(pin, false) != graph::none ? t->graph().vertex(pin, false) : t->graph().vertex(pin, true);
                const auto value = v == graph::none ? std::nullopt : t->network().arcs_ptr()->value(v);
                if (!value || (out && *out != *value))
                    return std::nullopt;
                out = *value;
            }
            return out;
        }

        bool starts_paths(const Timed &t, Index pin)
        {
            bool out = false;
            each_vertex(t.graph(), pin,
                        [&](VertexId v)
                        {
                            using Kind = search::Fanin::Kind;
                            t.arrivals().for_each_fanin(v, [&](const search::Fanin &f) { out |= f.kind == Kind::start; });
                            if (!t.network().at(v).empty())
                                t.graph().for_each_out(v,
                                                       [&](EdgeId e)
                                                       {
                                                           if (t.network().edge_kind(e) == search::ClockEdge::sequential)
                                                               t.arrivals().for_each_fanin(t.graph().edges()[e].to, [&](const search::Fanin &f) { out |= f.kind == Kind::launch && f.from == v; });
                                                       });
                        });
            return out;
        }
        bool ends_paths(const Timed &t, Index pin)
        {
            bool out = false;
            each_vertex(t.graph(), pin, [&](VertexId v) { out |= std::ranges::binary_search(t.slacks().endpoints(), v, {}, &search::EndpointSlack::endpoint); });
            return out;
        }

        // 1 where it is so in one of the scenarios; no value where no library says what the cell does.
        ComputedValue whether(const std::vector<TimedPtr> &all, Index pin, bool (*is)(const Timed &, Index))
        {
            if (std::ranges::any_of(all, [&](const TimedPtr &t) { return is(*t, pin); }))
                return std::int64_t{1};
            return std::ranges::all_of(all, [&](const TimedPtr &t) { return no_library(*t, pin); }) ? ComputedValue() : ComputedValue(std::int64_t{0});
        }

        // A pin's own capacitance.
        std::optional<double> own_capacitance(const Timed &t, Index pin)
        {
            if (no_library(t, pin))
                return std::nullopt;
            return std::max(t.delays().pin_capacitance(pin, late, rise), t.delays().pin_capacitance(pin, late, fall));
        }
        std::optional<double> load(const Timed &t, Index pin)
        {
            const auto of = [&](Transition rf) { return t.results.load(Pin{pin}, Analysis::setup, rf, t.scenario); };
            const auto out = larger(of(Transition::rise), of(Transition::fall));
            return out == 0.0 && (no_library(t, pin) || missing_loads(t, t.netlist().pins()[pin].net)) ? std::nullopt : out;
        }

        // Late capacitances of a net.
        std::optional<double> total_capacitance(const Timed &t, Index net)
        {
            const double out = std::max(t.delays().net_capacitance(net, late, rise), t.delays().net_capacitance(net, late, fall));
            return out == 0 && missing_loads(t, net) ? std::nullopt : std::optional(out);
        }
        double wire_capacitance(const Timed &t, Index net) { return std::max(t.delays().wire_capacitance(net, late, rise), t.delays().wire_capacitance(net, late, fall)); }
        std::optional<double> pins_capacitance(const Timed &t, Index net)
        {
            const auto total = total_capacitance(t, net);
            const double out = total ? *total - wire_capacitance(t, net) : 0;
            return !total || (out == 0 && missing_loads(t, net)) ? std::nullopt : std::optional(out);
        }
        double coupling_capacitance(Engine &engine, const ReadView &view, const Timed &t, Index net)
        {
            double out = 0;
            const auto rc = engine.parasitics(view);
            if (const auto corner = t.delays().rc_corner(late); corner && rc)
                if (const auto network = (*rc)->find(net, *corner))
                    for (const parasitics::Coupling &c : network->couplings)
                        out += c.farads * network->scales.cc;
            return out;
        }

        using PinFn = ComputedValue (*)(const ReadView &, const std::vector<TimedPtr> &, Index);
        struct PinProperty
        {
            const char *name, *description;
            PinFn get;
        };

        template <int mm>
        ComputedValue slack(const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
        {
            return shown(view, through(all, pin, mm).slack, Unit::TIME);
        }
        template <int mm>
        ComputedValue arrival(const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
        {
            return shown(view, through(all, pin, mm).arrival, Unit::TIME);
        }
        template <int mm>
        ComputedValue required(const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
        {
            return shown(view, through(all, pin, mm).required, Unit::TIME);
        }
        template <int mm, int rf>
        ComputedValue slew(const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
        {
            return shown(view, worst(all, mm,
                                     [&](const Timed &t)
                                     {
                                         const auto out = t.results.slew(Pin{pin}, static_cast<Analysis>(mm), static_cast<Transition>(rf), t.scenario);
                                         return out == 0.0 && unknown_slew(t, pin, mm, rf) ? std::nullopt : out;
                                     }),
                         Unit::TIME);
        }
        template <int mm>
        ComputedValue crosstalk_part(const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
        {
            return shown(view, worst(all, mm,
                                     [&](const Timed &t)
                                     {
                                         const auto out = crosstalk(t, pin, mm);
                                         return out == 0.0 && no_library(t, pin) ? std::nullopt : out;
                                     }),
                         Unit::TIME);
        }

        constexpr PinProperty pin_properties[] = {
            {"sta_setup_slack", "The worst setup slack of the paths through it", &slack<late>},
            {"sta_setup_arrival", "When data gets here on the path with that slack, after its launching clock edge; without a slack, the latest", &arrival<late>},
            {"sta_setup_required", "The latest it may, on that path", &required<late>},
            {"sta_hold_slack", "The worst hold slack of the paths through it", &slack<early>},
            {"sta_hold_arrival", "When data gets here on the path with that slack, after its launching clock edge; without a slack, the earliest", &arrival<early>},
            {"sta_hold_required", "The earliest it may, on that path", &required<early>},
            {"sta_setup_slew_rise", "The slowest rising transition time", &slew<late, rise>},
            {"sta_setup_slew_fall", "The slowest falling transition time", &slew<late, fall>},
            {"sta_hold_slew_rise", "The quickest rising transition time", &slew<early, rise>},
            {"sta_hold_slew_fall", "The quickest falling transition time", &slew<early, fall>},
            {"sta_setup_crosstalk", "The most that crosstalk adds to the net's delay to it", &crosstalk_part<late>},
            {"sta_hold_crosstalk", "The most that crosstalk takes off the net's delay to it, as a negative time", &crosstalk_part<early>},
            {"sta_clocks", "The clocks whose network it is in", [](const ReadView &, const std::vector<TimedPtr> &all, Index pin) -> ComputedValue
             {
                 const std::string names = clock_names(all, pin);
                 return names.empty() ? ComputedValue() : ComputedValue(names);
             }},
            {"sta_constant", "0 or 1 where case analysis or a tie cell holds it there", [](const ReadView &, const std::vector<TimedPtr> &all, Index pin) { return shown(constant(all, pin)); }},
            {"sta_starts_paths", "Whether paths start here: 1 or 0", [](const ReadView &, const std::vector<TimedPtr> &all, Index pin) -> ComputedValue
             { return whether(all, pin, &starts_paths); }},
            {"sta_ends_paths", "Whether checked paths end here: 1 or 0", [](const ReadView &, const std::vector<TimedPtr> &all, Index pin) -> ComputedValue
             { return whether(all, pin, &ends_paths); }},
            {"sta_capacitance", "Its own capacitance", [](const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
             { return shown(view, worst(all, late, [&](const Timed &t) { return own_capacitance(t, pin); }), Unit::CAPACITANCE); }},
            {"sta_load", "The capacitance it drives, wire and pins", [](const ReadView &view, const std::vector<TimedPtr> &all, Index pin)
             { return shown(view, worst(all, late, [&](const Timed &t) { return load(t, pin); }), Unit::CAPACITANCE); }},
        };

        // The library cell a leaf has in the first scenario, for late analysis.
        const liberty::CompiledCell *library_cell(const std::vector<TimedPtr> &all, Index instance) { return all.front()->slacks().inputs().binding[late]->cells[instance]; }

        using NetFn = std::function<ComputedValue(ExtensionContext &, const ReadView &, const std::vector<TimedPtr> &, Index)>;
        void add_net(le::ext::Registry &registry, const char *name, const char *description, NetFn get)
        {
            registry.add_property<le::NetId>({.name = name, .description = description},
                                             [get = std::move(get)](ExtensionContext &ctx, const ReadView &view, le::NetId id, const le::Occurrence &where) -> ComputedValue
                                             {
                                                 const auto all = timed(ctx, view);
                                                 const Index net = all.empty() ? netlist::none : all.front()->netlist().net({id, where});
                                                 return net == netlist::none ? ComputedValue() : get(ctx, view, all, net);
                                             });
        }
        // The slack of the paths over a net: at what drives it.
        std::optional<double> net_slack(const std::vector<TimedPtr> &all, Index net, int mm)
        {
            std::vector<Index> drivers;
            for (const Index pin : all.front()->netlist().nets()[net].pins)
                if (all.front()->netlist().pins()[pin].drives())
                    drivers.push_back(pin);
            return slack_of_pins(all, drivers, mm);
        }

        void add_instance_slack(le::ext::Registry &registry, const char *name, const char *description, int mm)
        {
            registry.add_property<le::InstanceId>({.name = name, .description = description},
                                                  [mm](ExtensionContext &ctx, const ReadView &view, le::InstanceId id, const le::Occurrence &where) -> ComputedValue
                                                  {
                                                      const auto all = timed(ctx, view);
                                                      const Index leaf = all.empty() ? netlist::none : all.front()->netlist().instance({id, where});
                                                      if (leaf == netlist::none)
                                                          return std::monostate{};
                                                      const netlist::FlatInstance &instance = all.front()->netlist().instances()[leaf];
                                                      std::vector<Index> pins;
                                                      for (Index p = 0; p < instance.pin_count; ++p)
                                                          pins.push_back(instance.first_pin + p);
                                                      return shown(view, slack_of_pins(all, pins, mm), Unit::TIME);
                                                  });
        }

        // `get(view, summary)`; no value for a scenario that is neither current nor active.
        using SummaryFn = ComputedValue (*)(const ReadView &, const SlackSummary &);
        void add_scenario(le::ext::Registry &registry, const char *name, const char *description, Analysis analysis, SummaryFn get)
        {
            registry.add_property<le::StaScenarioId>({.name = name, .description = description},
                                                     [analysis, get](ExtensionContext &ctx, const ReadView &view, le::StaScenarioId id) -> ComputedValue
                                                     {
                                                         if (!view.root().get_sta_scenario(id)->active && view.current_sta_scenario() != id)
                                                             return std::monostate{};
                                                         const TimedPtr t = timed(ctx, view, id);
                                                         return t ? get(view, t->results.summary(analysis, id)) : ComputedValue();
                                                     });
        }

        void add_clock(le::ext::Registry &registry, const char *name, const char *description, ComputedValue (*get)(const ReadView &, const ClockNumbers &))
        {
            registry.add_property<le::StaClockId>({.name = name, .description = description},
                                                  [get](ExtensionContext &ctx, const ReadView &view, le::StaClockId id) -> ComputedValue
                                                  {
                                                      std::optional<ClockNumbers> out;
                                                      for (const TimedPtr &t : timed(ctx, view, view.root().get_sta_clock(id)->mode))
                                                          if (const auto here = t->clock(id))
                                                              out = !out ? *here
                                                                         : ClockNumbers{.sinks = std::max(out->sinks, here->sinks),
                                                                                        .first = std::min(out->first, here->first),
                                                                                        .last = std::max(out->last, here->last),
                                                                                        .skew = std::max(out->skew, here->skew)};
                                                      return out ? get(view, *out) : ComputedValue();
                                                  });
        }
    }

    void release_timing(ExtensionContext &ctx, const Engine &engine)
    {
        ctx.with_data<Kept>(
            [&](Kept &k)
            {
                if (k.version != engine.timing_version())
                    k.scenarios.clear();
            });
    }

    void register_timing_properties(le::ext::Registry &registry)
    {
        for (const PinProperty &p : pin_properties)
        {
            registry.add_property<le::PinId>({.name = p.name, .description = p.description},
                                             [get = p.get](ExtensionContext &ctx, const ReadView &view, le::PinId id, const le::Occurrence &where) -> ComputedValue
                                             {
                                                 const auto all = timed(ctx, view);
                                                 const Index pin = all.empty() ? netlist::none : all.front()->netlist().pin({id, where});
                                                 return pin == netlist::none ? ComputedValue() : get(view, all, pin);
                                             });
            registry.add_property<le::PortId>({.name = p.name, .description = p.description},
                                              [get = p.get](ExtensionContext &ctx, const ReadView &view, le::PortId id, const le::Occurrence &where) -> ComputedValue
                                              {
                                                  // The top design's only: a block's is a point of a net.
                                                  if (!where.empty())
                                                      return std::monostate{};
                                                  const auto all = timed(ctx, view);
                                                  const Index port = all.empty() ? netlist::none : all.front()->netlist().port(id);
                                                  return port == netlist::none ? ComputedValue() : get(view, all, port);
                                              });
        }
        registry.add_property<le::PinId>({.name = "sta_liberty_pin", .description = "Its library pin, for late analysis"},
                                         [](ExtensionContext &ctx, const ReadView &view, le::PinId id, const le::Occurrence &where) -> ComputedValue
                                         {
                                             const auto all = timed(ctx, view);
                                             const Index pin = all.empty() ? netlist::none : all.front()->netlist().pin({id, where});
                                             const liberty::CompiledPin *found = pin == netlist::none ? nullptr : all.front()->delays().lib_pin(pin, late);
                                             return found ? ComputedValue(view.format_token(found->id)) : ComputedValue();
                                         });

        registry.add_property<le::InstanceId>({.name = "sta_liberty_cell", .description = "Its library cell, for late analysis"},
                                              [](ExtensionContext &ctx, const ReadView &view, le::InstanceId id, const le::Occurrence &where) -> ComputedValue
                                              {
                                                  const auto all = timed(ctx, view);
                                                  const Index leaf = all.empty() ? netlist::none : all.front()->netlist().instance({id, where});
                                                  const liberty::CompiledCell *cell = leaf == netlist::none ? nullptr : library_cell(all, leaf);
                                                  return cell ? ComputedValue(view.format_token(cell->id)) : ComputedValue();
                                              });
        add_instance_slack(registry, "sta_setup_slack", "The worst setup slack of the paths through the cell", late);
        add_instance_slack(registry, "sta_hold_slack", "The worst hold slack of the paths through the cell", early);

        using All = const std::vector<TimedPtr> &;
        add_net(registry, "sta_setup_slack", "The worst setup slack of the paths over it", [](ExtensionContext &, const ReadView &view, All all, Index net)
                { return shown(view, net_slack(all, net, late), Unit::TIME); });
        add_net(registry, "sta_hold_slack", "The worst hold slack of the paths over it", [](ExtensionContext &, const ReadView &view, All all, Index net)
                { return shown(view, net_slack(all, net, early), Unit::TIME); });
        add_net(registry, "sta_capacitance", "Its capacitance, wire, pins and ports", [](ExtensionContext &, const ReadView &view, All all, Index net)
                { return shown(view, worst(all, late, [&](const Timed &t) { return total_capacitance(t, net); }), Unit::CAPACITANCE); });
        add_net(registry, "sta_wire_capacitance", "The part of its capacitance that is wire", [](ExtensionContext &, const ReadView &view, All all, Index net)
                { return shown(view, worst(all, late, [&](const Timed &t) { return std::optional(wire_capacitance(t, net)); }), Unit::CAPACITANCE); });
        add_net(registry, "sta_pin_capacitance", "The part of its capacitance that is pins and ports", [](ExtensionContext &, const ReadView &view, All all, Index net)
                { return shown(view, worst(all, late, [&](const Timed &t) { return pins_capacitance(t, net); }), Unit::CAPACITANCE); });
        add_net(registry, "sta_coupling_capacitance", "The part of its extracted wire that is to other nets, before the coupling factor",
                [](ExtensionContext &ctx, const ReadView &view, All all, Index net)
                {
                    const auto engine = sta::engine(ctx);
                    return shown(view, worst(all, late, [&](const Timed &t) { return std::optional(coupling_capacitance(*engine, view, t, net)); }), Unit::CAPACITANCE);
                });
        add_net(registry, "sta_fanout", "How many pins it goes to", [](ExtensionContext &, const ReadView &, All all, Index net) -> ComputedValue
                {
                    std::uint32_t out = 0;
                    for (const TimedPtr &t : all)
                        out = std::max(out, t->delays().fanout(net));
                    return std::int64_t{out};
                });
        add_net(registry, "sta_rc_source", "Where its RC is from: parasitics:SOURCE, or none", [](ExtensionContext &ctx, const ReadView &view, All all, Index net) -> ComputedValue
                {
                    const auto source = sta::engine(ctx)->rc_source(view, net, all.front()->scenario);
                    return source ? ComputedValue(*source) : ComputedValue();
                });

        for (const Analysis analysis : {Analysis::setup, Analysis::hold})
        {
            const std::string kind = analysis == Analysis::setup ? "setup" : "hold";
            add_scenario(registry, (kind + "_worst_slack").c_str(), ("Its worst " + kind + " slack").c_str(), analysis,
                         [](const ReadView &view, const SlackSummary &s) { return shown(view, s.worst, Unit::TIME); });
            add_scenario(registry, (kind + "_total_negative_slack").c_str(), ("The sum of its endpoints' negative " + kind + " slacks").c_str(), analysis,
                         [](const ReadView &view, const SlackSummary &s) { return shown(view, s.total_negative, Unit::TIME); });
            add_scenario(registry, (kind + "_failing_endpoints").c_str(), ("How many endpoints fail " + kind).c_str(), analysis,
                         [](const ReadView &, const SlackSummary &s) { return shown(static_cast<std::int64_t>(s.failing)); });
        }

        add_clock(registry, "sinks", "How many register and latch pins it gets to", [](const ReadView &, const ClockNumbers &c) { return shown(static_cast<std::int64_t>(c.sinks)); });
        add_clock(registry, "earliest_arrival", "The earliest it gets to one of them, after its edge", [](const ReadView &view, const ClockNumbers &c) { return shown(view, c.first, Unit::TIME); });
        add_clock(registry, "latest_arrival", "The latest it gets to one of them, after its edge", [](const ReadView &view, const ClockNumbers &c) { return shown(view, c.last, Unit::TIME); });
        add_clock(registry, "skew", "The most between the earliest and the latest, of one of its edges", [](const ReadView &view, const ClockNumbers &c) { return shown(view, c.skew, Unit::TIME); });

        registry.add_property<le::StaAnalysisId>({.name = "timing_version", .description = "Grows with every change of something timing depends on"},
                                                 [](ExtensionContext &ctx, const ReadView &, le::StaAnalysisId) -> ComputedValue
                                                 { return static_cast<std::int64_t>(sta::engine(ctx)->timing_version()); });
    }
}
