#include "results/live_path.hpp"

#include "results/stored_path.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace sta::results
{
    using delaycalc::DelayCalc;
    using graph::EdgeId;
    using graph::VertexId;
    using search::CheckKind;
    using search::PathPoint;

    namespace
    {
        // How the types of a kind of check start.
        std::string_view type_name(CheckKind kind)
        {
            switch (kind)
            {
            case CheckKind::setup:
                return "SETUP_";
            case CheckKind::hold:
                return "HOLD_";
            case CheckKind::recovery:
                return "RECOVERY_";
            case CheckKind::removal:
                return "REMOVAL_";
            case CheckKind::data_setup:
                return "NON_SEQ_SETUP_";
            case CheckKind::data_hold:
                return "NON_SEQ_HOLD_";
            case CheckKind::nochange_setup:
            case CheckKind::nochange_hold:
                return "NOCHANGE_";
            case CheckKind::output:
            case CheckKind::unconstrained: // (never stored)
                break;
            }
            return "?";
        }

        class Finder
        {
        public:
            Finder(const DelayCalc &delays, const search::ModeArcs &arcs, const report::PathNames &names) : d_(delays), g_(delays.graph()), arcs_(arcs), names_(names) {}

            // Puts the graph's own vertices and edges into points that have the stored ones.
            Result<void> find(std::vector<PathPoint> &points, int mm) const
            {
                for (std::size_t i = 0; i < points.size(); ++i)
                {
                    PathPoint &p = points[i];
                    const bool cell = i > 0 && names_.through_cell(p);
                    const std::string name = names_.name(p.vertex);
                    const auto vertex = vertex_of(name, names_.drives(p.vertex));
                    if (!vertex)
                        return std::unexpected(vertex.error());
                    p.vertex = *vertex;
                    p.edge = graph::none;
                    if (i == 0)
                        continue;
                    const PathPoint &from = points[i - 1];
                    double best = 0;
                    g_.for_each_in(p.vertex,
                                   [&](EdgeId e)
                                   {
                                       const graph::Edge &edge = g_.edges()[e];
                                       if (edge.from != from.vertex || (edge.kind == graph::EdgeKind::cell) != cell || !(arcs_.passes(e) & search::pass_bit(from.rf, p.rf)) ||
                                           !d_.edge(e).has(mm, from.rf, p.rf))
                                           return;
                                       const double delay = d_.edge(e).delay[mm][from.rf][p.rf] + d_.added(e, mm, p.rf);
                                       if (p.edge == graph::none || (mm == delaycalc::late ? delay > best : delay < best))
                                       {
                                           p.edge = e;
                                           best = delay;
                                       }
                                   });
                    if (p.edge == graph::none)
                        return fail("STA-SPC-018", std::format("nothing leads from {} to {}", g_.netlist().pin_name(g_.vertices()[from.vertex].pin), name));
                }
                return {};
            }

            Result<VertexId> vertex_of(const std::string &name, bool drives) const
            {
                netlist::Index pin = g_.netlist().find_pin(name);
                if (pin == netlist::none)
                    pin = g_.netlist().find_port(name);
                if (pin == netlist::none)
                    return fail("STA-SPC-018", std::format("no pin or port is named {}", name));
                return g_.vertex(pin, drives);
            }

            // The library's check that gave the value; `related` is its pin, none for any.
            Result<void> check(search::Check &c, VertexId related) const
            {
                const std::string_view type = type_name(c.kind);
                double best = std::numeric_limits<double>::infinity();
                std::uint32_t found = graph::none;
                for (const std::uint32_t i : g_.checks_at(c.endpoint))
                {
                    const graph::CheckArc &at = g_.checks()[i];
                    const int index = d_.binding(c.mm).check_arc(i);
                    if (index < 0 || arcs_.check_disabled(i) || at.related == graph::none || (related != graph::none && at.related != related))
                        continue;
                    const le::liberty::CompiledArc &arc = d_.binding(c.mm).cells[at.instance]->arcs[static_cast<std::size_t>(index)];
                    const std::string name = le::to_string(arc.timing_type);
                    if (!name.starts_with(type))
                        continue;
                    const int rf = related != graph::none ? c.clock_rf : name.ends_with("RISING") ? delaycalc::rise : delaycalc::fall;
                    if (!name.starts_with("NOCHANGE") && name.ends_with("RISING") != (rf == delaycalc::rise))
                        continue;
                    const auto *table = arc.table(c.rf == delaycalc::rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT);
                    if (!table)
                        continue;
                    const delaycalc::Thresholds &t = d_.thresholds(c.mm, at.instance);
                    const double value = delaycalc::lookup(*table, {.related_transition = t.to_table(d_.slew(at.related, 1 - c.mm, rf), rf),
                                                                    .constrained_transition = t.to_table(d_.slew(c.endpoint, c.mm, c.rf), c.rf)})
                                             .value;
                    if (const double off = std::abs(value * c.derate - c.value); found == graph::none || off < best)
                    {
                        found = i;
                        best = off;
                        if (related == graph::none)
                            c.clock_rf = rf;
                    }
                }
                if (found == graph::none)
                    return fail("STA-SPC-018", std::format("{} has no such check", g_.netlist().pin_name(g_.vertices()[c.endpoint].pin)));
                c.check = found;
                if (c.against == graph::none)
                    c.clock_vertex = g_.checks()[found].related;
                return {};
            }

        private:
            const DelayCalc &d_;
            const graph::TimingGraph &g_;
            const search::ModeArcs &arcs_;
            const report::PathNames &names_;
        };
    }

    Result<search::TimingPath> live_path(const le::Root &root, le::StaPathId id, const DelayCalc &delays, const search::ModeArcs &arcs)
    {
        StoredPath stored = from_objects(root, id);
        search::TimingPath &path = stored.path;
        search::Check &check = path.check;
        const Finder find(delays, arcs, *stored.names);
        if (path.points.empty())
            return fail("STA-SPC-018", "the path has no pins");
        const std::string against = check.against == graph::none ? "" : stored.names->name(check.against);
        const int mm = check.mm;
        for (const auto &[points, own] : {std::pair(&path.points, mm), {&path.launch_clock, mm}, {&path.capture_clock, 1 - mm}, {&path.launch_origin.master, mm},
                                          {&path.capture_origin.master, 1 - mm}})
            if (const auto done = find.find(*points, own); !done)
                return std::unexpected(done.error());
        check.endpoint = path.points.back().vertex;
        VertexId related = graph::none;
        if (!against.empty())
        {
            const auto vertex = find.vertex_of(against, false);
            if (!vertex)
                return std::unexpected(vertex.error());
            check.against = related = *vertex;
            check.clock_rf = check.against_rf;
        }
        else if (!path.capture_clock.empty())
        {
            related = path.capture_clock.back().vertex;
            check.clock_vertex = related;
            check.clock_rf = path.capture_clock.back().rf;
        }
        if (check.check != graph::none)
            if (const auto done = find.check(check, related); !done)
                return std::unexpected(done.error());
        // The most the credit could have been isn't stored, but it follows from the limit.
        if (check.borrow_limit == check.borrow_limit)
            check.most_credit = check.limited > 0 ? 0.0 : std::max(0.0, check.opens + check.borrow_limit - (check.required - check.credit));
        return std::move(path);
    }
}
