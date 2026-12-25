#include "si/exclusions.hpp"

#include <algorithm>
#include <format>

namespace sta::si
{
    Exclusions::Exclusions(const le::Root &root, le::StaScenarioId scenario, const netlist::FlatNetlist &netlist, util::MessageLog *messages)
    {
        const le::StaScenarioData *s = root.get_sta_scenario(scenario);
        if (!s)
            return;
        const auto nets = [&](const std::vector<le::OccurrenceOf<le::NetId>> &list, std::string_view what)
        {
            std::vector<netlist::Index> out;
            for (const auto &ref : list)
            {
                const netlist::Index net = ref.id.valid() ? netlist.net(ref) : netlist::none;
                if (net != netlist::none)
                    out.push_back(net);
                else if (messages)
                {
                    const le::NetData *data = ref.id.valid() ? root.get_net(ref.id) : nullptr;
                    messages->report("STA-SI-002", util::Severity::warning,
                                     std::format("scenario {}: a crosstalk exclusion's {} net {} the linked design; it is left out", s->name, what,
                                                 data ? data->name + " isn't in" : std::string("is gone from")));
                }
            }
            std::ranges::sort(out);
            const auto same = std::ranges::unique(out);
            out.erase(same.begin(), same.end());
            return out;
        };
        for (const le::StaCrosstalkIgnoreId id : root.get_sta_scenario_crosstalk_ignores(scenario))
        {
            const le::StaCrosstalkIgnoreData *d = root.get_sta_crosstalk_ignore(id);
            if (!d)
                continue;
            const std::vector<netlist::Index> victims = nets(d->nets, "victim");
            std::vector<netlist::Index> aggressors = nets(d->neighbours, "neighbouring");
            if (victims.empty() || aggressors.empty())
                continue;
            for (const netlist::Index victim : victims)
                of_[victim].push_back(static_cast<std::uint32_t>(aggressors_.size()));
            aggressors_.push_back(std::move(aggressors));
        }
    }

    bool Exclusions::excluded(netlist::Index victim, netlist::Index aggressor) const
    {
        const auto found = of_.find(victim);
        return found != of_.end() &&
               std::ranges::any_of(found->second, [&](std::uint32_t i) { return std::ranges::binary_search(aggressors_[i], aggressor); });
    }
}
