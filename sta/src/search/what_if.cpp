#include "search/what_if.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace sta::search
{
    using delaycalc::early;
    using delaycalc::fall;
    using delaycalc::late;
    using delaycalc::rise;
    using graph::EdgeId;
    using graph::VertexId;

    namespace
    {
        bool is_set(double x) { return x == x; }

        // In a clock's network, up to the clock pins it ends at.
        bool on_clock(const ClockNetwork &network, VertexId v)
        {
            return std::ranges::any_of(network.at(v), [&](const ClockNetwork::At &at) { return network.points(at.clock)[static_cast<std::size_t>(at.point)].clock_path; });
        }

        class Estimate
        {
        public:
            Estimate(const Slacks &slacks, const delaycalc::WhatIf &delays) : slacks_(slacks), arrivals_(slacks.arrivals()), graph_(arrivals_.graph()), delays_(delays) {}

            LocalSlack run()
            {
                for (const VertexId v : delays_.vertices())
                    arrive(v);
                for (const VertexId v : delays_.vertices())
                    leave(v);
                return out_;
            }

        private:
            using Cases = std::array<std::array<double, 2>, 2>;

            // How much later the arrivals at `v` would come: worked out as they were
            // themselves, from every way there.
            void arrive(VertexId v)
            {
                const std::span<const Arrival> here = arrivals_.at(v);
                if (here.empty())
                    return;
                Cases none;
                for (auto &mm : none)
                    mm.fill(delaycalc::no_value);
                std::vector<Cases> before(here.size(), none), after(here.size(), none);
                const Derates &derates = arrivals_.clocks().derates();
                const delaycalc::DelayCalc &base = *arrivals_.clocks().delays_ptr();
                const netlist::Index pin = graph_.vertices()[v].pin;
                arrivals_.for_each_fanin(v,
                                         [&](const Fanin &f)
                                         {
                                             const auto at = std::ranges::find(here, f.tag, &Arrival::tag);
                                             if (at == here.end())
                                                 return;
                                             const std::size_t i = static_cast<std::size_t>(at - here.begin());
                                             double more = 0;
                                             if (f.kind == Fanin::Kind::data)
                                                 more = later(f.from, f.from_tag, f.mm, f.from_rf);
                                             else if (f.kind == Fanin::Kind::start && graph_.netlist().pins()[pin].is_port())
                                             {
                                                 const Tag tag = Arrivals::tag(f.tag);
                                                 const std::string_view clock = tag.clock < 0 ? std::string_view() : std::string_view(arrivals_.clocks().network().clocks()[static_cast<std::size_t>(tag.clock)].name);
                                                 more = delays_.more_drive_delay(pin, clock, tag.edge == fall, f.mm, f.rf);
                                             }
                                             if (f.edge != graph::none)
                                             {
                                                 // A borrow's `edge` is from the data pin.
                                                 const int in = f.kind == Fanin::Kind::borrow ? f.data_rf : f.from_rf;
                                                 const double change = delays_.edge(f.edge).delay[f.mm][in][f.rf] - base.edge(f.edge).delay[f.mm][in][f.rf];
                                                 if (is_set(change))
                                                     more += derates.factor(f.edge, f.mm, f.rf, PathUse::data) * change;
                                             }
                                             merge(before[i][f.mm][f.rf], f.before + f.delay, f.mm);
                                             merge(after[i][f.mm][f.rf], f.before + f.delay + more, f.mm);
                                         });
                for (std::size_t i = 0; i < here.size(); ++i)
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                        {
                            const double change = after[i][mm][rf] - before[i][mm][rf];
                            after[i][mm][rf] = is_set(change) ? change : 0;
                        }
                later_[v] = std::move(after);
            }

            // By how much the arrival with a tag moves.
            double later(VertexId v, TagId tag, int mm, int rf) const
            {
                const auto it = later_.find(v);
                if (it == later_.end())
                    return 0;
                const std::span<const Arrival> at = arrivals_.at(v);
                const auto found = std::ranges::find(at, tag, &Arrival::tag);
                return found == at.end() ? 0 : it->second[static_cast<std::size_t>(found - at.begin())][mm][rf];
            }

            // The slack where paths end, or go on to what isn't timed again.
            void leave(VertexId v)
            {
                bool checked = false;
                slacks_.for_each_check(v,
                                       [&](const Check &c)
                                       {
                                           checked = true;
                                           keep(c.mm, c.slack(), later(v, c.launch, c.mm, c.rf), more_check(v, c));
                                       });
                bool goes_on = false;
                graph_.for_each_out(v, [&](EdgeId e) { goes_on = goes_on || !delays_.timed_again(graph_.edges()[e].to); });
                // What is checked here already is in its required time.
                if (checked || !goes_on)
                    return;
                const std::span<const Arrival> here = arrivals_.at(v);
                for (std::size_t i = 0; i < here.size(); ++i)
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            if (const double slack = slacks_.slack_of(v, i, mm, rf); is_set(slack))
                                keep(mm, slack, later(v, here[i].tag, mm, rf), 0);
            }

            void keep(int mm, double slack, double later, double more_check)
            {
                const double then = slack + (mm == late ? -later : later) - more_check;
                out_.now[mm] = std::min(out_.now[mm].value_or(slack), slack);
                out_.then[mm] = std::min(out_.then[mm].value_or(then), then);
            }

            // By how much a library's check asks for more.
            double more_check(VertexId v, const Check &c) const
            {
                if (c.check == graph::none || c.clock_vertex == graph::none)
                    return 0;
                const delaycalc::DelayCalc &base = *arrivals_.clocks().delays_ptr();
                if (const auto *given = base.overrides() ? base.overrides()->check(c.check) : nullptr; given && is_set(given->value[c.mm][c.rf]))
                    return 0;
                const graph::CornerBinding &binding = *slacks_.inputs().binding[c.mm];
                const netlist::Index instance = graph_.checks()[c.check].instance;
                const auto value = [&](const le::liberty::CompiledArc &arc, const delaycalc::Thresholds &thresholds, double slew)
                {
                    const le::liberty::CompiledTable *table = arc.table(c.rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT);
                    const double clock_slew = base.slew(c.clock_vertex, 1 - c.mm, c.clock_rf);
                    return !table ? delaycalc::no_value
                                  : delaycalc::lookup(*table, {.related_transition = thresholds.to_table(clock_slew, c.clock_rf), .constrained_transition = thresholds.to_table(slew, c.rf)}).value;
                };
                const int own = binding.check_arc(c.check);
                const le::liberty::CompiledArc *arc = delays_.check_arc(c.check, c.mm);
                if (own < 0 || !arc)
                    return 0;
                const double more = value(*arc, delays_.thresholds(c.mm, instance), delays_.slew(v, c.mm, c.rf)) -
                                    value(binding.cells[instance]->arcs[static_cast<std::size_t>(own)], base.thresholds(c.mm, instance), base.slew(v, c.mm, c.rf));
                return is_set(more) ? c.derate * more : 0;
            }

            static void merge(double &into, double value, int mm)
            {
                if (is_set(value) && (!is_set(into) || (mm == late ? value > into : value < into)))
                    into = value;
            }

            const Slacks &slacks_;
            const Arrivals &arrivals_;
            const graph::TimingGraph &graph_;
            const delaycalc::WhatIf &delays_;
            // Beside Arrivals::at().
            std::unordered_map<VertexId, std::vector<Cases>> later_;
            LocalSlack out_;
        };
    }

    bool drives_clock(const ClockNetwork &network, netlist::Index instance)
    {
        const graph::TimingGraph &graph = network.graph();
        const netlist::FlatInstance &leaf = graph.netlist().instances()[instance];
        for (netlist::Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
            if (graph.netlist().pins()[pin].drives())
                if (const VertexId v = graph.vertex(pin, true); v != graph::none && on_clock(network, v))
                    return true;
        return false;
    }

    Result<LocalSlack> what_if(const le::Root &root, const Slacks &slacks, const parasitics::ParasiticCache &rc, delaycalc::OtherCell other)
    {
        const ClockArrivals &clocks = slacks.arrivals().clocks();
        const auto delays = delaycalc::WhatIf::run(root, *clocks.delays_ptr(), rc, std::move(other), [&](VertexId v) { return on_clock(clocks.network(), v); });
        if (!delays)
            return std::unexpected(delays.error());
        return Estimate(slacks, *delays).run();
    }
}
