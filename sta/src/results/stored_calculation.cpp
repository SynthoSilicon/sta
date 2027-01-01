#include "results/stored_calculation.hpp"

#include "delaycalc/explain.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sta::results
{
    using delaycalc::DelayCalc;
    using graph::EdgeId;
    using search::PathPoint;

    namespace
    {
        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        void add_cell(const DelayCalc &d, EdgeId e, int mm, int in_rf, int out_rf, std::optional<double> in_slew, le::StaDelayCalculationData &out)
        {
            const le::liberty::CompiledArc &arc = *d.arc(e, mm);
            const delaycalc::CellCase c = delaycalc::cell_case(d, e, mm, in_rf, out_rf, in_slew);
            out.arc = lower(le::to_string(arc.timing_type));
            out.when = arc.when;
            out.load = c.load.total();
            out.load_near = c.resistive() ? c.load.c_near : c.load.total();
            out.load_far = c.resistive() ? c.load.c_far : 0;
            out.wire_resistance = c.resistive() ? c.load.r : 0;
            out.delay_capacitance = c.result.ceff_delay;
            out.slew_capacitance = c.result.ceff_slew;
            out.delay_passes = c.result.iterations_delay;
            out.slew_passes = c.result.iterations_slew;
            out.settled = c.result.converged;
            out.extrapolated = c.result.beyond > 0;
            out.driver_resistance = c.driver_ohms;
            out.mean_shift = d.case_variation(e, mm, in_rf, out_rf, c.in_slew, c.result).shift;
        }

        void add_wire(const DelayCalc &d, EdgeId e, int mm, int rf, le::StaDelayCalculationData &out)
        {
            const graph::TimingGraph &graph = d.graph();
            if (d.ideal(graph.netlist().pins()[graph.vertices()[graph.edges()[e].from].pin].net))
                return;
            if (const delaycalc::WireMoments *m = d.wire(e, mm, rf))
            {
                out.elmore = m->m1;
                out.wire_response = delaycalc::wire_fit_name(d.wire_model(e, mm, rf).fit);
            }
        }

        void add_crosstalk(const DelayCalc &d, const si::CaseDetail &detail, int rf, CalculationObjects &out)
        {
            if (detail.aggressors.empty())
                return;
            const netlist::FlatNetlist &n = d.graph().netlist();
            out.calculation.crosstalk_delay = detail.delta.delay;
            out.calculation.crosstalk_slew = d.transition_measure().to_table(detail.delta.slew, rf);
            out.neighbours.reserve(detail.aggressors.size());
            for (std::size_t i = 0; i < detail.aggressors.size(); ++i)
            {
                const si::CaseAggressor &a = detail.aggressors[i];
                const double start = detail.delta.starts[i];
                const bool known = a.from.net != netlist::none;
                out.neighbours.push_back({.net = known ? n.net_occurrence(a.from.net) : le::OccurrenceOf<le::NetId>{},
                                          .net_name = known ? n.nets()[a.from.net].name : "",
                                          .net_count = known ? 1 : static_cast<int>(a.small.size()),
                                          .coupling = a.from.farads,
                                          .noise = detail.pulses[i].peak * a.swing * detail.delta.parts[i],
                                          .start = std::isnan(start) ? std::nullopt : std::optional(start)});
            }
            std::ranges::stable_sort(out.neighbours, std::ranges::greater(), &le::StaDelayNeighbourData::noise);
        }
    }

    bool Calculations::case_of(std::span<const PathPoint> points, std::size_t i, Case &out)
    {
        if (i == 0 || points[i].edge == graph::none || points[i].ideal)
            return false;
        out = {points[i].edge, points[i].mm, points[i - 1].rf, points[i].rf, points[i].own};
        return true;
    }

    Result<Calculations> Calculations::of(std::span<const search::TimingPath> paths, const DelayCalc &delays,
                                          const si::CaseDetails &crosstalk, util::Executor &executor)
    {
        Calculations out;
        for (const search::TimingPath &p : paths)
            for (const auto *points : {&p.points, &p.launch_clock, &p.capture_clock, &p.launch_origin.master, &p.capture_origin.master})
                for (std::size_t i = 0; i < points->size(); ++i)
                    if (Case c; case_of(*points, i, c) && delays.edge(c.edge).has(c.mm, c.in_rf, c.out_rf))
                        out.cases_.push_back(c);
        std::ranges::sort(out.cases_);
        out.cases_.erase(std::ranges::unique(out.cases_).begin(), out.cases_.end());

        out.objects_.resize(out.cases_.size());
        std::vector<std::optional<Error>> errors(out.cases_.size());
        executor.parallel_for(out.cases_.size(), 8,
                              [&](std::size_t begin, std::size_t end)
                              {
                                  for (std::size_t k = begin; k < end; ++k)
                                  {
                                      const auto &[e, mm, in_rf, out_rf, own] = out.cases_[k];
                                      CalculationObjects &o = out.objects_[k];
                                      o.calculation.from_rf = in_rf == delaycalc::rise ? le::StaRiseFall::RISE : le::StaRiseFall::FALL;
                                      o.calculation.input_slew = delays.transition_measure().to_table(own.given() ? own.in_slew : delays.slew(delays.graph().edges()[e].from, mm, in_rf), in_rf);
                                      o.calculation.delay = own.given() ? own.delay : delays.edge(e).delay[mm][in_rf][out_rf];
                                      o.calculation.slew = delays.transition_measure().to_table(own.given() ? own.slew : delays.edge(e).slew[mm][in_rf][out_rf], out_rf);
                                      o.calculation.settled = true; // a net's needs no passes
                                      if (delays.graph().edges()[e].kind != graph::EdgeKind::net)
                                      {
                                          add_cell(delays, e, mm, in_rf, out_rf, own.given() ? std::optional(own.in_slew) : std::nullopt, o.calculation);
                                          continue;
                                      }
                                      add_wire(delays, e, mm, out_rf, o.calculation);
                                      if (!crosstalk)
                                          continue;
                                      if (const auto detail = crosstalk(e, mm, out_rf, own.alone()))
                                          add_crosstalk(delays, *detail, out_rf, o);
                                      else
                                          errors[k] = detail.error();
                                  }
                              });
        // The first by edge, so that it is the same for any number of threads.
        for (std::optional<Error> &error : errors)
            if (error)
                return std::unexpected(std::move(*error));
        return out;
    }

    const CalculationObjects *Calculations::find(std::span<const PathPoint> points, std::size_t i) const
    {
        Case c;
        if (!case_of(points, i, c))
            return nullptr;
        const auto at = std::ranges::lower_bound(cases_, c);
        return at != cases_.end() && *at == c ? &objects_[static_cast<std::size_t>(at - cases_.begin())] : nullptr;
    }
}
