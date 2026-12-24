#include "si/aggressors.hpp"

#include <algorithm>
#include <unordered_map>

namespace sta::si
{
    std::vector<Aggressor> select_aggressors(const parasitics::NetRc &victim, const parasitics::ParasiticCache &cache, double victim_farads,
                                             const AggressorLimits &limits, const std::function<bool(netlist::Index)> &excluded)
    {
        std::vector<Aggressor> all;
        std::unordered_map<netlist::Index, std::size_t> place;
        for (const parasitics::Coupling &c : victim.couplings)
        {
            netlist::Index net = netlist::none;
            if (c.other.valid())
            {
                net = cache.net_of(c.other);
                if (net == netlist::none || net == victim.net)
                    continue;
            }
            const auto [it, added] = place.try_emplace(net, all.size());
            if (added)
                all.push_back({.net = net});
            Aggressor &a = all[it->second];
            const double farads = c.farads * victim.scales.cc;
            a.farads += farads;
            a.couplings.push_back({c.node, farads});
        }
        std::erase_if(all,
                      [&](const Aggressor &a)
                      { return !(a.farads > 0) || a.farads < limits.min_ratio * victim_farads || (a.net != netlist::none && excluded && excluded(a.net)); });
        std::ranges::sort(all,
                          [](const Aggressor &a, const Aggressor &b)
                          {
                              const bool a_known = a.net != netlist::none, b_known = b.net != netlist::none;
                              if (a_known != b_known)
                                  return b_known;
                              return a.farads != b.farads ? a.farads > b.farads : a.net < b.net;
                          });
        const std::size_t unknown = !all.empty() && all.front().net == netlist::none;
        if (all.size() - unknown > static_cast<std::size_t>(limits.most))
            all.resize(unknown + static_cast<std::size_t>(limits.most));
        return all;
    }
}
