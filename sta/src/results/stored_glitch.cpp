#include "results/stored_glitch.hpp"

#include <algorithm>
#include <functional>
#include <optional>
#include <tuple>
#include <utility>

namespace sta::results
{
    using netlist::Index;
    using si::Glitch;

    namespace
    {
        le::StaGlitchType type(si::NoiseRegion region)
        {
            switch (region)
            {
            case si::NoiseRegion::above_low:
                return le::StaGlitchType::LOW_UP;
            case si::NoiseRegion::below_high:
                return le::StaGlitchType::HIGH_DOWN;
            case si::NoiseRegion::above_high:
                return le::StaGlitchType::HIGH_UP;
            case si::NoiseRegion::below_low:
                break;
            }
            return le::StaGlitchType::LOW_DOWN;
        }

        le::StaGlitchLimit source(si::GlitchLimit from)
        {
            switch (from)
            {
            case si::GlitchLimit::table:
                return le::StaGlitchLimit::LIBRARY_TABLE;
            case si::GlitchLimit::curve:
                return le::StaGlitchLimit::LIBRARY_CURVE;
            case si::GlitchLimit::option:
                break;
            }
            return le::StaGlitchLimit::GLITCH_MIN_HEIGHT;
        }

        struct Failing
        {
            Index pin;
            const Glitch *glitch;
        };

        GlitchObjects to_objects(const Failing &f, si::GlitchDetail detail, const netlist::FlatNetlist &n)
        {
            const netlist::FlatPin &pin = n.pins()[f.pin];
            const Glitch &g = *f.glitch;
            GlitchObjects out{.glitch = {.type = type(g.region),
                                         .net = n.net_occurrence(pin.net),
                                         .net_name = n.nets()[pin.net].name,
                                         .receiver = n.pin_name(f.pin),
                                         .receiver_pin = pin.is_port() || !pin.pin.valid() ? le::OccurrenceOf<le::PinId>{} : n.pin_occurrence(f.pin),
                                         .receiver_port = pin.is_port() ? pin.port : le::PortId{},
                                         .slack = g.slack(),
                                         .height = g.height,
                                         .limit = g.limit,
                                         .limit_from = source(g.from),
                                         .width = g.width,
                                         .holding_resistance = detail.holding.ohms},
                              .neighbours = {},
                              .pin = f.pin};
            std::ranges::stable_sort(detail.neighbours, std::ranges::greater(), [](const auto &x) { return std::pair(x.adds, x.height); });
            out.neighbours.reserve(detail.neighbours.size());
            for (const auto &x : detail.neighbours)
                out.neighbours.push_back({.net = n.net_occurrence(x.net), .net_name = n.nets()[x.net].name, .adds = x.adds, .alone = x.height, .coupling = x.farads});
            return out;
        }
    }

    Result<FailingGlitches> failing_glitches(const si::Glitches &all, util::Executor &executor)
    {
        const graph::TimingGraph &graph = all.arrivals().graph();
        std::vector<Failing> worst;
        worst.reserve(all.all().size());
        for (const Glitch &g : all.all())
            worst.push_back({graph.vertices()[graph.edges()[g.edge].to].pin, &g});
        std::ranges::sort(worst, {}, [](const Failing &f) { return std::tuple(f.pin, f.glitch->region, f.glitch->slack(), f.glitch->edge); });

        FailingGlitches out{.unheld = all.unheld().size()};
        // A net with several drivers has a glitch from each.
        const auto repeated = std::ranges::unique(worst, {}, [](const Failing &f) { return std::pair(f.pin, f.glitch->region); });
        worst.erase(repeated.begin(), repeated.end());
        const auto receivers = [&]
        {
            std::size_t count = 0;
            for (std::size_t i = 0; i < worst.size(); ++i)
                count += i == 0 || worst[i].pin != worst[i - 1].pin;
            return count;
        };
        out.receivers = receivers();
        std::erase_if(worst, [](const Failing &f) { return !(f.glitch->slack() < 0); });
        out.failing = receivers();
        std::ranges::sort(worst, {}, [](const Failing &f) { return std::tuple(f.glitch->slack(), f.pin, f.glitch->region); });

        out.glitches.resize(worst.size());
        std::vector<std::optional<Error>> errors(worst.size());
        executor.parallel_for(worst.size(), 8,
                              [&](std::size_t begin, std::size_t end)
                              {
                                  for (std::size_t i = begin; i < end; ++i)
                                  {
                                      auto detail = all.detail(*worst[i].glitch);
                                      if (detail)
                                          out.glitches[i] = to_objects(worst[i], std::move(*detail), graph.netlist());
                                      else
                                          errors[i] = std::move(detail.error());
                                  }
                              });
        for (std::optional<Error> &error : errors)
            if (error)
                return std::unexpected(std::move(*error));
        return out;
    }
}
