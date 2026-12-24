#include "parasitics/topology.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace sta::parasitics
{
    namespace
    {
        struct UnionFind
        {
            std::vector<std::uint32_t> parent;
            explicit UnionFind(std::uint32_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
            std::uint32_t find(std::uint32_t x)
            {
                while (parent[x] != x)
                    x = parent[x] = parent[parent[x]];
                return x;
            }
            void join(std::uint32_t a, std::uint32_t b)
            {
                a = find(a);
                b = find(b);
                if (a != b)
                    parent[std::max(a, b)] = std::min(a, b);
            }
        };
    }

    Result<void> check_caps(std::uint32_t node_count, std::span<const double> caps)
    {
        if (caps.size() != node_count)
            return fail("STA-PAR-001", std::format("{} capacitances for {} nodes", caps.size(), node_count));
        for (double c : caps)
            if (!std::isfinite(c) || c < 0)
                return fail("STA-PAR-001", std::format("capacitance {} isn't a non-negative number", c));
        return {};
    }

    Result<Topology> Topology::of(std::uint32_t node_count, const Resistors &resistors, std::uint32_t driver)
    {
        if (driver >= node_count)
            return fail("STA-PAR-001", std::format("the driver node {} isn't below the node count {}", driver, node_count));
        if (resistors.a.size() != resistors.b.size() || resistors.a.size() != resistors.ohms.size())
            return fail("STA-PAR-001", "the resistor arrays have different lengths");
        if (!(resistors.scale >= 0) || !std::isfinite(resistors.scale))
            return fail("STA-PAR-001", std::format("resistance scale {} isn't a non-negative number", resistors.scale));

        Topology out;
        if (resistors.a.empty())
        {
            out.count = 1;
            out.node.assign(node_count, 0);
            return out;
        }

        UnionFind nodes(node_count);
        for (std::size_t i = 0; i < resistors.a.size(); ++i)
        {
            const std::uint32_t a = resistors.a[i], b = resistors.b[i];
            const double ohms = resistors.ohms[i] * resistors.scale;
            if (a >= node_count || b >= node_count)
                return fail("STA-PAR-001", std::format("resistor {} joins node {} and {}, not below the node count {}", i, a, b, node_count));
            if (!std::isfinite(ohms) || ohms < 0)
                return fail("STA-PAR-001", std::format("resistor {} has resistance {}", i, ohms));
            if (ohms == 0)
                nodes.join(a, b);
        }
        std::vector<Edge> edges;
        std::vector<std::vector<std::uint32_t>> adjacent(node_count);
        for (std::size_t i = 0; i < resistors.a.size(); ++i)
        {
            const std::uint32_t a = nodes.find(resistors.a[i]), b = nodes.find(resistors.b[i]);
            const double ohms = resistors.ohms[i] * resistors.scale;
            if (ohms > 0 && a != b)
            {
                edges.push_back({a, b, ohms});
                adjacent[a].push_back(b);
                adjacent[b].push_back(a);
            }
        }

        // Which reach the driver.
        std::vector<bool> reached(node_count, false);
        std::vector<std::uint32_t> stack{nodes.find(driver)};
        reached[stack.front()] = true;
        while (!stack.empty())
        {
            const std::uint32_t at = stack.back();
            stack.pop_back();
            for (std::uint32_t next : adjacent[at])
                if (!reached[next])
                {
                    reached[next] = true;
                    stack.push_back(next);
                }
        }

        // Numbered in the order of their lowest node, which is their root.
        out.node.assign(node_count, none);
        for (std::uint32_t k = 0; k < node_count; ++k)
        {
            const std::uint32_t root = nodes.find(k);
            if (!reached[root])
                ++out.disconnected;
            else
                out.node[k] = root == k ? out.count++ : out.node[root];
        }
        out.driver = out.node[driver];
        for (const Edge &e : edges)
            if (reached[e.a])
                out.edges.push_back({out.node[e.a], out.node[e.b], e.ohms});
        out.tree = out.edges.size() + 1 == out.count;
        return out;
    }

    std::vector<double> Topology::lump(std::span<const double> values) const
    {
        std::vector<double> out(count, 0.0);
        for (std::size_t k = 0; k < node.size(); ++k)
            if (node[k] != none)
                out[node[k]] += values[k];
        return out;
    }
}
