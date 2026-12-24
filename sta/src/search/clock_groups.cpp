#include "search/clock_groups.hpp"

#include "util/tcl_list.hpp"

#include <algorithm>

namespace sta::search
{
    std::vector<int> clock_indices(const ClockNetwork &network, std::span<const std::string> names)
    {
        std::vector<int> out;
        for (const std::string &name : names)
            if (const int c = network.clock(name); c >= 0)
                out.push_back(c);
        return out;
    }

    ClocksApart::ClocksApart(const le::Root &root, const ClockNetwork &network) : n_(network.clocks().size()), apart_(n_ * n_, 0)
    {
        for (const sdc::CompiledConstraint *c : network.sdc_ptr()->of(le::ChangeKlass::StaClockGroups))
        {
            const le::StaClockGroupsData *d = root.get_sta_clock_groups(le::StaClockGroupsId{c->index, c->generation});
            if (!d || d->allow_paths)
                continue;
            std::vector<std::vector<int>> groups;
            for (const std::string &text : d->groups)
                if (const auto names = util::split_tcl_list(text))
                    groups.push_back(clock_indices(network, *names));
            if (d->groups.size() == 1 && groups.size() == 1)
            {
                // Alone, against every other clock.
                std::vector<int> rest;
                for (int k = 0; k < static_cast<int>(n_); ++k)
                    if (std::ranges::find(groups[0], k) == groups[0].end())
                        rest.push_back(k);
                groups.push_back(std::move(rest));
            }
            for (std::size_t a = 0; a < groups.size(); ++a)
                for (std::size_t b = 0; b < groups.size(); ++b)
                    if (a != b)
                        for (int x : groups[a])
                            for (int y : groups[b])
                                if (x != y)
                                    apart_[static_cast<std::size_t>(x) * n_ + static_cast<std::size_t>(y)] = 1;
        }
    }
}
