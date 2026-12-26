#include "slack_history/slack_history.hpp"

#include <sta/timing.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

static_assert(LE_EXTENSION_API_VERSION == 1, "slack_history targets extension API v1");

namespace slack_history
{
    namespace
    {
        struct State
        {
            bool started = false;
            std::vector<double> worst;
        };

        std::optional<double> worst_slack(const sta::TimingResults &results)
        {
            std::optional<double> out;
            for (const le::StaScenarioId scenario : results.scenarios())
                if (const auto slack = results.summary(sta::Analysis::setup, scenario).worst)
                    out = std::min(out.value_or(*slack), *slack);
            return out;
        }
    }

    sta::Result<void> start(le::ext::ExtensionContext &ctx)
    {
        auto timing = sta::Timing::of(ctx);
        if (!timing)
            return std::unexpected(timing.error());
        if (ctx.with_data<State>([](State &s) { return std::exchange(s.started, true); }))
            return {};
        // A context is cheap to copy and may outlive this call. The results aren't kept, so
        // that the next update can reuse their memory.
        timing->on_update(
            [ctx](const sta::TimingResults &results) mutable
            {
                if (const auto slack = worst_slack(results))
                    ctx.with_data<State>([&](State &s) { s.worst.push_back(*slack); });
            });
        return {};
    }

    std::vector<double> history(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<State>([](State &s) { return s.worst; });
    }

    sta::Result<std::vector<Endpoint>> worst(le::ext::ExtensionContext &ctx, std::size_t count)
    {
        auto timing = sta::Timing::of(ctx);
        if (!timing)
            return std::unexpected(timing.error());
        const auto results = timing->update();
        if (!results)
            return std::unexpected(results.error());
        // Each endpoint's worst over scenarios and path groups.
        std::map<sta::Pin, double> slacks;
        for (const le::StaScenarioId scenario : results->scenarios())
            for (const sta::EndpointSlack &e : results->endpoints(sta::Analysis::setup, scenario))
            {
                const auto at = slacks.try_emplace(e.pin, e.slack).first;
                at->second = std::min(at->second, e.slack);
            }
        std::vector<std::pair<double, sta::Pin>> order;
        for (const auto &[pin, slack] : slacks)
            order.emplace_back(slack, pin);
        std::ranges::sort(order);
        order.resize(std::min(order.size(), count));
        std::vector<Endpoint> out;
        for (const auto &[slack, pin] : order)
            out.push_back({results->name(pin), slack});
        return out;
    }
}

// Called once at startup, after sta's.
void le_ext_slack_history_register(le::ext::Registry &)
{
}
