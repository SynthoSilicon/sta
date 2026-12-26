#include "results/violations.hpp"

#include "report/limits.hpp"
#include "report/pulses.hpp"
#include "search/limits.hpp"
#include "search/pulses.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <tuple>
#include <utility>

namespace sta::results
{
    using netlist::Index;
    using search::LimitCheck;
    using search::LimitKind;
    using search::PulseCheck;

    namespace
    {
        using Kind = le::StaViolationKind;
        using Unit = le::PropertyValue::Unit;

        // By report::kind_names, which has the paths' kinds and then the clocks'.
        constexpr std::array<Kind, report::kind_names.size()> timing_kinds{
            Kind::SETUP, Kind::RECOVERY, Kind::CLOCK_GATING_SETUP, Kind::DATA_SETUP, Kind::NOCHANGE_SETUP, Kind::HOLD, Kind::REMOVAL, Kind::CLOCK_GATING_HOLD, Kind::DATA_HOLD,
            Kind::NOCHANGE_HOLD, Kind::HIGH_PULSE_WIDTH, Kind::LOW_PULSE_WIDTH, Kind::PERIOD, Kind::SKEW};

        Kind kind_of(LimitKind kind)
        {
            switch (kind)
            {
            case LimitKind::max_transition:
                return Kind::MAX_TRANSITION;
            case LimitKind::max_capacitance:
                return Kind::MAX_CAPACITANCE;
            case LimitKind::min_capacitance:
                return Kind::MIN_CAPACITANCE;
            case LimitKind::max_fanout:
                break;
            }
            return Kind::MAX_FANOUT;
        }
        Kind kind_of(le::StaGlitchType type)
        {
            switch (type)
            {
            case le::StaGlitchType::LOW_UP:
                return Kind::GLITCH_LOW_UP;
            case le::StaGlitchType::HIGH_DOWN:
                return Kind::GLITCH_HIGH_DOWN;
            case le::StaGlitchType::HIGH_UP:
                return Kind::GLITCH_HIGH_UP;
            case le::StaGlitchType::LOW_DOWN:
                break;
            }
            return Kind::GLITCH_LOW_DOWN;
        }

        class Collector
        {
        public:
            Collector(const netlist::FlatNetlist &n, const le::UserUnits &units, std::size_t most) : n_(n), units_(units), most_(most) {}

            // One of `kind` at a flat pin; the numbers are SI ones of `unit`.
            void add(Kind kind, Index pin, Unit unit, double slack, std::optional<double> actual, std::optional<double> limit, std::optional<std::size_t> path = {},
                     std::optional<std::size_t> clock_check = {}, std::optional<std::size_t> glitch = {})
            {
                found_.push_back({kind, pin, unit, slack, actual, limit, path, clock_check, glitch});
            }

            std::vector<ViolationObjects> take()
            {
                std::ranges::sort(found_, {}, [](const Found &f) { return std::tuple(f.kind, f.slack, f.pin); });
                std::vector<ViolationObjects> out;
                std::size_t of_kind = 0;
                for (std::size_t i = 0; i < found_.size(); ++i)
                {
                    const Found &f = found_[i];
                    of_kind = i > 0 && found_[i - 1].kind == f.kind ? of_kind + 1 : 0;
                    if (of_kind < most_)
                        out.push_back(object(f));
                }
                return out;
            }

        private:
            struct Found
            {
                Kind kind;
                Index pin;
                Unit unit;
                double slack;
                std::optional<double> actual, limit;
                std::optional<std::size_t> path, clock_check, glitch;
            };
            const netlist::FlatNetlist &n_;
            const le::UserUnits &units_;
            std::size_t most_;
            std::vector<Found> found_;

            ViolationObjects object(const Found &f) const
            {
                const netlist::FlatPin &pin = n_.pins()[f.pin];
                const bool number = f.unit == Unit::NONE; // a fanout
                const double scale = number ? 1 : *units_.scale(f.unit);
                const auto shown = [&](std::optional<double> x) { return x ? std::optional(*x / scale) : std::nullopt; };
                return {.violation = {.kind = f.kind,
                                      .name = n_.pin_name(f.pin),
                                      .pin = pin.is_port() || !pin.pin.valid() ? le::OccurrenceOf<le::PinId>{} : n_.pin_occurrence(f.pin),
                                      .port = pin.is_port() ? pin.port : le::PortId{},
                                      .net = pin.net == netlist::none ? le::OccurrenceOf<le::NetId>{} : n_.net_occurrence(pin.net),
                                      .net_name = pin.net == netlist::none ? "" : n_.nets()[pin.net].name,
                                      .slack = f.slack / scale,
                                      .actual = shown(f.actual),
                                      .limit = shown(f.limit),
                                      .unit = number ? "" : le::format_user_unit(*std::ranges::find(le::kUserUnitQuantities, f.unit, &le::UserUnitQuantity::unit), scale)},
                        .path = f.path,
                        .clock_check = f.clock_check,
                        .glitch = f.glitch};
            }
        };
    }

    Result<std::vector<ViolationObjects>> violations(Engine &engine, const le::ext::ReadView &view, le::StaScenarioId scenario, const search::Slacks &slacks,
                                                     std::span<const search::TimingPath> paths, std::span<const search::PulseCheck *const> clock_checks,
                                                     std::span<const GlitchObjects> glitches, std::size_t most)
    {
        if (most == 0)
            return {};
        const le::Root &root = view.root();
        const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
        const graph::TimingGraph &graph = slacks.arrivals().graph();
        const netlist::FlatNetlist &n = graph.netlist();
        const le::UserUnits units = view.user_units();
        Collector out(n, units, most);

        // The worst path given to each endpoint, by kind: as the graph has it, which violations go by.
        const report::LiveNames names(slacks);
        std::map<std::pair<std::size_t, graph::VertexId>, std::size_t> worst;
        for (std::size_t i = 0; i < paths.size(); ++i)
        {
            const auto [at, fresh] = worst.try_emplace({names.kind(paths[i].check), paths[i].check.endpoint}, i);
            if (!fresh && paths[i].graph_slack() < paths[at->second].graph_slack())
                at->second = i;
        }
        for (const search::ClassSlack &s : search::class_slacks(slacks, &engine.executor(), &engine.messages(), true))
        {
            const std::size_t kind = (s.mm == delaycalc::late ? 0 : search::check_classes) + static_cast<std::size_t>(s.check);
            const auto path = worst.find({kind, s.endpoint});
            // A path that isn't the endpoint's worst isn't this one: -from may have left that out.
            const bool same = path != worst.end() && paths[path->second].graph_slack() <= s.slack + 1e-16;
            out.add(timing_kinds[kind], graph.vertices()[s.endpoint].pin, Unit::TIME, s.slack, std::nullopt, std::nullopt, same ? std::optional(path->second) : std::nullopt);
        }

        const auto of = [](const PulseCheck &c) { return std::tuple(c.kind, c.pin, c.clock); };
        std::map<std::tuple<search::PulseKind, Index, int>, std::size_t> stored;
        for (std::size_t i = 0; i < clock_checks.size(); ++i)
            stored.emplace(of(*clock_checks[i]), i);
        for (const PulseCheck &c : search::check_pulses(root, slacks, report::all_pulses, false, &engine.executor(), &engine.messages()).checks)
            if (c.slack() < 0)
            {
                const auto same = stored.find(of(c));
                out.add(timing_kinds[report::kind_of(c)], c.pin, Unit::TIME, c.slack(), c.actual(), c.limit, std::nullopt,
                        same == stored.end() ? std::nullopt : std::optional(same->second));
            }

        if (data.drv)
        {
            const auto limits = report::scenario_limits(engine, root, data, slacks, report::all_limits, false);
            if (!limits)
                return std::unexpected(limits.error());
            for (const LimitCheck &c : limits->checks)
                if (c.slack() < 0)
                    out.add(kind_of(c.kind), c.pin,
                            c.kind == LimitKind::max_transition ? Unit::TIME
                            : c.kind == LimitKind::max_fanout   ? Unit::NONE
                                                                : Unit::CAPACITANCE,
                            c.slack(), c.actual, c.limit);
        }

        for (std::size_t i = 0; i < glitches.size(); ++i)
        {
            const le::StaGlitchData &g = glitches[i].glitch;
            out.add(kind_of(g.type), glitches[i].pin, Unit::VOLTAGE, g.slack, g.height, g.limit, std::nullopt, std::nullopt, i);
        }
        return out.take();
    }
}
