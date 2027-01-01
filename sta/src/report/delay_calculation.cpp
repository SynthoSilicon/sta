#include "report/delay_calculation.hpp"

#include "delaycalc/explain.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <iterator>
#include <optional>
#include <set>

namespace sta::report
{
    namespace
    {
        using namespace delaycalc;
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;
        using Unit = le::PropertyValue::Unit;

        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        std::string_view rf_name(int rf) { return rf == rise ? "rise" : "fall"; }

        class Writer
        {
        public:
            Writer(const DelayCalc &delays, const DelayCalculationOptions &options)
                : d_(delays), o_(options), graph_(delays.graph()), n_(graph_.netlist()), mm_(options.min_max)
            {
            }

            void edge(EdgeId e)
            {
                const graph::Edge &edge = graph_.edges()[e];
                if (edge.kind == graph::EdgeKind::net)
                    net(e, edge);
                else
                    cell(e, edge);
            }

            Result<std::string> text() &&
            {
                if (error_)
                    return std::unexpected(*error_);
                return std::move(out_);
            }

        private:
            const DelayCalc &d_;
            const DelayCalculationOptions &o_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            int mm_;
            std::string out_;
            std::optional<Error> error_;

            template <typename... Args>
            void line(std::format_string<Args...> format, Args &&...args)
            {
                std::format_to(std::back_inserter(out_), format, std::forward<Args>(args)...);
                out_ += '\n';
            }

            std::string value(double si, Unit unit) const
            {
                const double scale = *o_.units.scale(unit);
                const auto quantity = std::ranges::find(le::kUserUnitQuantities, unit, &le::UserUnitQuantity::unit);
                return std::format("{:.{}f} {}", si / scale, o_.digits, le::format_user_unit(*quantity, scale));
            }
            std::string time(double s) const { return value(s, Unit::TIME); }
            std::string cap(double f) const { return value(f, Unit::CAPACITANCE); }
            std::string ohms(double r) const { return value(r, Unit::RESISTANCE); }

            // A canonical slew as reports show it.
            std::string transition(double canonical, int rf) const
            {
                const Thresholds &m = d_.transition_measure();
                return std::format("{} ({:g}-{:g}%)", time(m.to_table(canonical, rf)), m.lower[rf] * 100, m.upper[rf] * 100);
            }

            std::string net_name(VertexId v) const
            {
                const Index net = n_.pins()[graph_.vertices()[v].pin].net;
                return net == netlist::none ? "(unconnected)" : n_.nets()[net].name;
            }

            void table(std::string_view what, const le::liberty::CompiledTable &table, const le::liberty::TableArgs &args)
            {
                line("    {} table {}: {}", what, lower(le::to_string(table.kind())), time(table.lookup(args)));
                for (std::size_t i = 0; i < table.dimensions() && i < 3; ++i)
                {
                    const auto axis = table.axis(i);
                    const double x = table_argument(table.variable(i), args);
                    const Unit unit = args_unit(table.variable(i));
                    if (axis.size() < 2)
                    {
                        line("      {} {}: the table doesn't depend on it", lower(le::to_string(table.variable(i))), value(x, unit));
                        continue;
                    }
                    const std::size_t high = std::clamp<std::size_t>(static_cast<std::size_t>(std::ranges::upper_bound(axis, x) - axis.begin()), 1,
                                                                     axis.size() - 1);
                    line("      {} {} between {} and {}{}", lower(le::to_string(table.variable(i))), value(x, unit), value(axis[high - 1], unit),
                         value(axis[high], unit), x < axis.front() || x > axis.back() ? " (extrapolated)" : "");
                }
            }

            static Unit args_unit(le::LibertyTableVariable variable)
            {
                using V = le::LibertyTableVariable;
                return variable == V::TOTAL_OUTPUT_NET_CAPACITANCE || variable == V::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE ? Unit::CAPACITANCE
                                                                                                                         : Unit::TIME;
            }

            // What the user gives for the edge's delay.
            void overridden(EdgeId e, int rf)
            {
                const Overrides::Given *given = d_.overrides() ? d_.overrides()->delay(e) : nullptr;
                if (!given)
                    return;
                if (const double value = given->value[mm_][rf]; value == value)
                    line("    Override instead of the calculated delay: {}", time(value));
                if (given->added[mm_][rf] != 0)
                    line("    Override, added to it on paths: {}", time(given->added[mm_][rf]));
            }

            void cell(EdgeId e, const graph::Edge &edge)
            {
                const Index inst = n_.pins()[graph_.vertices()[edge.from].pin].instance;
                const le::liberty::CompiledArc *arc = d_.arc(e, mm_);
                line("Cell arc: {}", n_.instances()[inst].name);
                if (!arc)
                {
                    line("  This arc is off: the corner's libraries don't have it");
                    return;
                }
                line("  {}, {}{}{}", lower(le::to_string(arc->timing_type)), lower(le::to_string(arc->timing_sense)), arc->when.empty() ? "" : ", when ",
                     arc->when);
                if (const auto &made = d_.binding(mm_).interpolated)
                    if (const delaycalc::InterpolatedCell *cell = made->find(d_.binding(mm_).cells[inst]))
                    {
                        const delaycalc::VoltagePlace &place = cell->place();
                        line("  Interpolated between libraries {} and {} to {:g} V, with {:+.1f} % on delays and transitions", place.below->name(), place.above->name(), place.volts,
                             place.margin * 100);
                    }
                if (const auto &others = d_.binding(mm_).other_voltage; others && std::ranges::binary_search(*others, inst))
                    line("  By a voltage exception: library {} is for another voltage than the cell's supply", d_.binding(mm_).libraries[inst]->name());
                const Thresholds &th = d_.thresholds(mm_, inst);
                bool any = false;
                for (int out_rf : {rise, fall})
                    for (int in_rf : {rise, fall})
                        if (d_.edge(e).has(mm_, in_rf, out_rf))
                        {
                            any = true;
                            cell_case(e, edge, *arc, th, in_rf, out_rf);
                        }
                if (!any)
                    line("  No transition is timed through this arc");
            }

            void cell_case(EdgeId e, const graph::Edge &edge, const le::liberty::CompiledArc &arc, const Thresholds &th, int in_rf, int out_rf)
            {
                const CellCase c = delaycalc::cell_case(d_, e, mm_, in_rf, out_rf);
                const parasitics::PiModel &load = c.load;
                const LoadedArcDelay &r = c.result;
                line("  {} {} -> {} {}", n_.pin_name(graph_.vertices()[edge.from].pin), rf_name(in_rf), n_.pin_name(graph_.vertices()[edge.to].pin),
                     rf_name(out_rf));
                line("    Input transition: {}", transition(c.in_slew, in_rf));
                if (c.resistive())
                {
                    line("    Load of net {}: {} in all, as a pi model: {} near, {}, {} far", net_name(edge.to), cap(load.total()), cap(load.c_near),
                         ohms(load.r), cap(load.c_far));
                    if (!r.from_currents)
                    {
                        line("    Effective capacitance for the delay: {} ({} passes)", cap(r.ceff_delay), r.iterations_delay);
                        line("    Effective capacitance for the transition: {} ({} passes)", cap(r.ceff_slew), r.iterations_slew);
                    }
                    if (!r.converged)
                        line("    It didn't settle: the last value is used (STA-DLY-007)");
                }
                else
                    line("    Load of net {}: {}, no wire resistance", net_name(edge.to), cap(load.total()));
                if (r.from_currents)
                    from_currents(c);
                else
                    from_tables(arc, th, c, in_rf, out_rf);
                if (const double shift = d_.case_variation(e, mm_, in_rf, out_rf, c.in_slew, r).shift; shift != 0)
                    line("    Mean shift of its variation, by the library: {}", time(shift));
                line("    Delay: {}", time(d_.edge(e).delay[mm_][in_rf][out_rf]));
                overridden(e, out_rf);
                line("    Output transition: {}", transition(d_.edge(e).slew[mm_][in_rf][out_rf], out_rf));
            }

            void from_currents(const CellCase &c)
            {
                const LoadedArcDelay &r = c.result;
                if (r.receivers[0] != 0 || r.receivers[1] != 0)
                    line("    Receivers beyond their pins' capacitances: {} until the output passes its delay threshold, {} after it", cap(r.receivers[0]),
                         cap(r.receivers[1]));
                line("    From the library's output currents: until the threshold as into {}, then on average as into {}", cap(r.ceff_delay), cap(r.ceff_slew));
                if (c.driver_ohms > 0)
                    line("    Driver resistance: {}", ohms(c.driver_ohms));
            }

            void from_tables(const le::liberty::CompiledArc &arc, const Thresholds &th, const CellCase &c, int in_rf, int out_rf)
            {
                using K = le::LibertyTableKind;
                if (d_.options().currents)
                    line("    The library has no output currents for this: its delay tables are used");
                le::liberty::TableArgs args;
                args.input_transition = th.to_table(c.in_slew, in_rf);
                args.output_load = c.result.ceff_delay;
                table("Delay", *arc.table(out_rf == rise ? K::CELL_RISE : K::CELL_FALL), args);
                if (const auto *slew = arc.table(out_rf == rise ? K::RISE_TRANSITION : K::FALL_TRANSITION))
                {
                    args.output_load = c.result.ceff_slew;
                    table("Transition", *slew, args);
                    line("    Driver resistance: {}", ohms(c.driver_ohms));
                }
            }

            void crosstalk(EdgeId e, int rf)
            {
                const auto detail = o_.crosstalk(e, mm_, rf);
                if (!detail)
                {
                    error_ = detail.error();
                    return;
                }
                if (detail->aggressors.empty())
                {
                    line("    Crosstalk: no neighbour disturbs this transition");
                    return;
                }
                line("    Crosstalk: the driver's {} hold {}", ohms(detail->driver_ohms), cap(detail->victim_farads));
                const int other_rf = mm_ == late ? 1 - rf : rf;
                for (std::size_t i = 0; i < detail->aggressors.size(); ++i)
                {
                    const si::CaseAggressor &a = detail->aggressors[i];
                    const double start = detail->delta.starts[i];
                    std::string name = a.from.net == netlist::none ? "Unknown neighbours" : n_.nets()[a.from.net].name;
                    if (!a.small.empty())
                        name = std::format("{} small neighbour{}", a.small.size(), a.small.size() == 1 ? "" : "s") +
                               (std::isnan(start) ? "" : std::format(", by chance {:.0f}% of their coupling,", detail->delta.parts[i] * 100));
                    line("      {} {}: coupling {}, noise up to {:.1f}% of the swing, {}", name, rf_name(other_rf), cap(a.from.farads), detail->pulses[i].peak * a.swing * detail->delta.parts[i] * 100,
                         std::isnan(start) ? "never during this transition"
                                           : std::format("worst when it starts {} {} the driver", time(std::abs(start)), start < 0 ? "before" : "after"));
                }
                line("    Delay without crosstalk: {}", time(d_.edge(e).delay[mm_][rf][rf] - detail->delta.delay));
                line("    Added by crosstalk: {} to the delay, {} to the transition", time(detail->delta.delay),
                     time(d_.transition_measure().to_table(detail->delta.slew, rf)));
            }

            void net(EdgeId e, const graph::Edge &edge)
            {
                const Index net = n_.pins()[graph_.vertices()[edge.from].pin].net;
                line("Net arc: {}", n_.nets()[net].name);
                bool any = false;
                for (int rf : {rise, fall})
                {
                    if (!d_.edge(e).has(mm_, rf, rf))
                        continue;
                    any = true;
                    line("  {} -> {} {}", n_.pin_name(graph_.vertices()[edge.from].pin), n_.pin_name(graph_.vertices()[edge.to].pin), rf_name(rf));
                    line("    Driver transition: {}", transition(d_.slew(edge.from, mm_, rf), rf));
                    if (d_.ideal(net))
                        line("    An ideal net: no wire delay");
                    else if (const WireMoments *m = d_.wire(e, mm_, rf))
                    {
                        const WireModel w = d_.options().elmore ? WireModel::elmore(m->m1) : WireModel::of(*m);
                        line("    Elmore delay: {}", time(m->m1));
                        std::string taus;
                        for (int i = 0; i < w.poles; ++i)
                            taus += (i ? ", " : ", time constants ") + time(w.tau[i]);
                        line("    Wire response: {}{}", wire_fit_name(w.fit), taus);
                        if (d_.wave(edge.from, mm_, rf))
                            line("    Driven by the waveform of the driver's output currents");
                    }
                    else
                        line("    Wire: {}, no resistance", cap(d_.wire_capacitance(net, mm_, rf)));
                    if (const graph::NetCrossing *crossing = d_.crossing(e, mm_); crossing && !d_.ideal(net))
                    {
                        const Thresholds &load = d_.thresholds(mm_, n_.pins()[graph_.vertices()[edge.to].pin].instance);
                        line("    The load's supply is {:g} times the driver's: its delay threshold is at {:.1f}% of the driver's swing", crossing->ratio, crossing->of(load.input[rf]) * 100);
                    }
                    if (o_.crosstalk)
                        crosstalk(e, rf);
                    line("    Delay: {}", time(d_.edge(e).delay[mm_][rf][rf]));
                    overridden(e, rf);
                    line("    Load transition: {}", transition(d_.edge(e).slew[mm_][rf][rf], rf));
                }
                if (!any)
                    line("  No transition is timed through this arc");
            }
        };
    }

    Result<std::string> delay_calculation(const DelayCalc &delays, Index from, Index to, const DelayCalculationOptions &options)
    {
        const graph::TimingGraph &graph = delays.graph();
        Writer writer(delays, options);
        bool any = false;
        for (const VertexId u : std::set<VertexId>{graph.vertex(from, false), graph.vertex(from, true)})
            graph.for_each_out(u,
                               [&](EdgeId e)
                               {
                                   if (graph.vertices()[graph.edges()[e].to].pin != to)
                                       return;
                                   any = true;
                                   writer.edge(e);
                               });
        if (!any)
            return fail("STA-DLY-008", std::format("no arc goes from {} to {}: name a cell's input and output pin, or a net's driver and load",
                                                   graph.netlist().pin_name(from), graph.netlist().pin_name(to)));
        return std::move(writer).text();
    }
}
