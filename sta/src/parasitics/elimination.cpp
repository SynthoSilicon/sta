#include "parasitics/elimination.hpp"

#include <algorithm>
#include <cmath>

namespace sta::parasitics
{
    Elimination::Elimination(const Topology &topology)
    {
        const std::uint32_t n = topology.count;
        // Each node's neighbours not eliminated yet, with the link's number
        // while it is made.
        struct Neighbour
        {
            std::uint32_t node, link;
        };
        std::vector<std::vector<Neighbour>> near(n);
        std::vector<double> siemens;
        const auto link_between = [&](std::uint32_t a, std::uint32_t b)
        {
            if (near[a].size() > near[b].size())
                std::swap(a, b);
            const auto found = std::ranges::find(near[a], b, &Neighbour::node);
            if (found != near[a].end())
                return found->link;
            const auto link = static_cast<std::uint32_t>(siemens.size());
            siemens.push_back(0);
            near[a].push_back({b, link});
            near[b].push_back({a, link});
            return link;
        };
        for (const Edge &e : topology.edges)
            siemens[link_between(e.a, e.b)] += 1 / e.ohms;

        // Nodes by how many neighbours they had when put there; one whose
        // number has changed since is skipped, as it was put again.
        std::vector<std::vector<std::uint32_t>> waiting;
        const auto wait = [&](std::uint32_t k)
        {
            if (waiting.size() <= near[k].size())
                waiting.resize(near[k].size() + 1);
            waiting[near[k].size()].push_back(k);
        };
        for (std::uint32_t k = n; k-- > 0;)
            wait(k);
        std::vector<bool> done(n, false);
        std::vector<std::uint32_t> made; // per link kept, its number while it was made
        std::size_t fewest = 0;
        first_.push_back(0);
        while (order_.size() < n)
        {
            while (waiting[fewest].empty())
                ++fewest;
            const std::uint32_t k = waiting[fewest].back();
            waiting[fewest].pop_back();
            if (done[k] || near[k].size() != fewest)
                continue;
            done[k] = true;
            order_.push_back(k);
            for (const Neighbour &i : near[k])
                std::erase_if(near[i.node], [&](const Neighbour &x) { return x.node == k; });
            for (std::size_t i = 0; i < near[k].size(); ++i)
            {
                to_.push_back(near[k][i].node);
                made.push_back(near[k][i].link);
                for (std::size_t j = i + 1; j < near[k].size(); ++j)
                    between_.push_back(link_between(near[k][i].node, near[k][j].node));
            }
            first_.push_back(static_cast<std::uint32_t>(to_.size()));
            for (const Neighbour &i : near[k])
            {
                wait(i.node);
                fewest = std::min(fewest, near[i.node].size());
            }
        }
        // Number the links as they are kept.
        std::vector<std::uint32_t> place(siemens.size());
        own_.resize(made.size());
        for (std::uint32_t i = 0; i < made.size(); ++i)
        {
            place[made[i]] = i;
            own_[i] = siemens[made[i]];
        }
        for (std::uint32_t &link : between_)
            link = place[link];
    }

    Elimination::Factor::Factor(const Elimination &elimination)
        : e_(elimination), ground_(e_.order_.size()), link_(e_.own_.size()), share_(e_.own_.size()), total_inverse_(e_.order_.size())
    {
    }

    void Elimination::Factor::set(std::span<const double> ground)
    {
        std::ranges::copy(ground, ground_.begin());
        std::ranges::copy(e_.own_, link_.begin());
        const std::uint32_t *between = e_.between_.data();
        for (std::size_t i = 0; i < e_.order_.size(); ++i)
        {
            const std::uint32_t k = e_.order_[i], begin = e_.first_[i], end = e_.first_[i + 1];
            if (std::isinf(ground_[k]))
            {
                // At 0 V: its neighbours' links to it go to ground.
                total_inverse_[k] = 0;
                for (std::uint32_t l = begin; l < end; ++l)
                {
                    ground_[e_.to_[l]] += link_[l];
                    share_[l] = 0;
                }
                between += std::size_t{end - begin} * (end - begin - 1) / 2;
                continue;
            }
            double total = ground_[k];
            for (std::uint32_t l = begin; l < end; ++l)
                total += link_[l];
            total_inverse_[k] = 1 / total;
            for (std::uint32_t l = begin; l < end; ++l)
            {
                share_[l] = link_[l] * total_inverse_[k];
                ground_[e_.to_[l]] += share_[l] * ground_[k];
                for (std::uint32_t m = l + 1; m < end; ++m)
                    link_[*between++] += share_[l] * link_[m];
            }
        }
    }

    void Elimination::Factor::solve(std::span<double> x) const
    {
        for (std::size_t i = 0; i < e_.order_.size(); ++i)
        {
            const double b = x[e_.order_[i]];
            for (std::uint32_t l = e_.first_[i]; l < e_.first_[i + 1]; ++l)
                x[e_.to_[l]] += share_[l] * b;
        }
        for (std::size_t i = e_.order_.size(); i-- > 0;)
        {
            const std::uint32_t k = e_.order_[i];
            double v = x[k] * total_inverse_[k];
            for (std::uint32_t l = e_.first_[i]; l < e_.first_[i + 1]; ++l)
                v += share_[l] * x[e_.to_[l]];
            x[k] = v;
        }
    }
}
