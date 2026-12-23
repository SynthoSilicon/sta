#include "parasitics/network.hpp"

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

        // A resistor between two distinct super-nodes, as a conductance.
        struct Edge
        {
            std::uint32_t a, b;
            double ohms;
        };

        // The tree recursions from the driver: downstream sums, then
        // path-resistance sums. O(N), two traversals per moment.
        void solve_tree(std::uint32_t n, const std::vector<Edge> &edges, const std::vector<double> &caps, std::uint32_t driver,
                        std::vector<double> &m1, std::vector<double> &m2, std::vector<double> &m3)
        {
            std::vector<std::vector<std::pair<std::uint32_t, double>>> adjacent(n);
            for (const Edge &e : edges)
            {
                adjacent[e.a].push_back({e.b, e.ohms});
                adjacent[e.b].push_back({e.a, e.ohms});
            }
            std::vector<std::uint32_t> order{driver}, parent(n, driver);
            std::vector<double> up(n, 0.0);
            std::vector<bool> seen(n, false);
            seen[driver] = true;
            for (std::size_t i = 0; i < order.size(); ++i)
                for (const auto &[next, ohms] : adjacent[order[i]])
                    if (!seen[next])
                    {
                        seen[next] = true;
                        parent[next] = order[i];
                        up[next] = ohms;
                        order.push_back(next);
                    }
            auto pass = [&](const std::vector<double> &weights, std::vector<double> &out)
            {
                std::vector<double> downstream = weights;
                for (std::size_t i = order.size(); i-- > 1;)
                    downstream[parent[order[i]]] += downstream[order[i]];
                out.assign(n, 0.0);
                for (std::size_t i = 1; i < order.size(); ++i)
                    out[order[i]] = out[parent[order[i]]] + up[order[i]] * downstream[order[i]];
            };
            pass(caps, m1);
            std::vector<double> weighted(n);
            for (std::uint32_t k = 0; k < n; ++k)
                weighted[k] = caps[k] * m1[k];
            pass(weighted, m2);
            for (std::uint32_t k = 0; k < n; ++k)
                weighted[k] = caps[k] * m2[k];
            pass(weighted, m3);
        }

        // G over every super-node but the driver (grounded), in CSR form.
        struct Matrix
        {
            std::size_t n = 0;
            std::vector<double> diagonal;
            std::vector<std::size_t> start;
            std::vector<std::uint32_t> column;
            std::vector<double> value;

            void multiply(const std::vector<double> &x, std::vector<double> &y) const
            {
                for (std::size_t i = 0; i < n; ++i)
                {
                    double sum = diagonal[i] * x[i];
                    for (std::size_t k = start[i]; k < start[i + 1]; ++k)
                        sum += value[k] * x[column[k]];
                    y[i] = sum;
                }
            }
        };

        Matrix conductance(std::size_t n, const std::vector<Edge> &edges, const std::vector<std::uint32_t> &row)
        {
            Matrix g;
            g.n = n;
            g.diagonal.assign(n, 0.0);
            std::vector<std::vector<std::pair<std::uint32_t, double>>> off(n);
            for (const Edge &e : edges)
            {
                const double s = 1.0 / e.ohms;
                const std::uint32_t a = row[e.a], b = row[e.b];
                if (a != UINT32_MAX)
                    g.diagonal[a] += s;
                if (b != UINT32_MAX)
                    g.diagonal[b] += s;
                if (a != UINT32_MAX && b != UINT32_MAX)
                {
                    off[a].push_back({b, -s});
                    off[b].push_back({a, -s});
                }
            }
            g.start.push_back(0);
            for (auto &entries : off)
            {
                for (const auto &[c, v] : entries)
                {
                    g.column.push_back(c);
                    g.value.push_back(v);
                }
                g.start.push_back(g.column.size());
            }
            return g;
        }

        // Factors G in place (lower triangle and diagonal of `a`).
        std::vector<double> dense_factor(const Matrix &g)
        {
            const std::size_t n = g.n;
            std::vector<double> a(n * n, 0.0);
            for (std::size_t i = 0; i < n; ++i)
            {
                a[i * n + i] = g.diagonal[i];
                for (std::size_t k = g.start[i]; k < g.start[i + 1]; ++k)
                    a[i * n + g.column[k]] += g.value[k];
            }
            for (std::size_t j = 0; j < n; ++j)
            {
                double d = a[j * n + j];
                for (std::size_t k = 0; k < j; ++k)
                    d -= a[j * n + k] * a[j * n + k];
                a[j * n + j] = std::sqrt(d);
                for (std::size_t i = j + 1; i < n; ++i)
                {
                    double sum = a[i * n + j];
                    for (std::size_t k = 0; k < j; ++k)
                        sum -= a[i * n + k] * a[j * n + k];
                    a[i * n + j] = sum / a[j * n + j];
                }
            }
            return a;
        }

        void dense_solve(const std::vector<double> &l, std::size_t n, const std::vector<double> &b, std::vector<double> &x)
        {
            x = b;
            for (std::size_t i = 0; i < n; ++i)
            {
                for (std::size_t k = 0; k < i; ++k)
                    x[i] -= l[i * n + k] * x[k];
                x[i] /= l[i * n + i];
            }
            for (std::size_t i = n; i-- > 0;)
            {
                for (std::size_t k = i + 1; k < n; ++k)
                    x[i] -= l[k * n + i] * x[k];
                x[i] /= l[i * n + i];
            }
        }

        // Jacobi-preconditioned conjugate gradient; G is SPD once the
        // driver is grounded.
        bool cg_solve(const Matrix &g, const std::vector<double> &b, std::vector<double> &x, double tolerance)
        {
            const std::size_t n = g.n;
            x.assign(n, 0.0);
            std::vector<double> r = b, z(n), p(n), q(n);
            double norm_b = 0;
            for (double v : b)
                norm_b += v * v;
            norm_b = std::sqrt(norm_b);
            if (norm_b == 0)
                return true;
            for (std::size_t i = 0; i < n; ++i)
                z[i] = r[i] / g.diagonal[i];
            p = z;
            double rz = 0;
            for (std::size_t i = 0; i < n; ++i)
                rz += r[i] * z[i];
            const std::size_t limit = 10 * n + 100;
            for (std::size_t iteration = 0; iteration < limit; ++iteration)
            {
                g.multiply(p, q);
                double pq = 0;
                for (std::size_t i = 0; i < n; ++i)
                    pq += p[i] * q[i];
                const double alpha = rz / pq;
                double norm_r = 0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    x[i] += alpha * p[i];
                    r[i] -= alpha * q[i];
                    norm_r += r[i] * r[i];
                }
                if (std::sqrt(norm_r) <= tolerance * norm_b)
                    return true;
                double rz_next = 0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    z[i] = r[i] / g.diagonal[i];
                    rz_next += r[i] * z[i];
                }
                const double beta = rz_next / rz;
                rz = rz_next;
                for (std::size_t i = 0; i < n; ++i)
                    p[i] = z[i] + beta * p[i];
            }
            return false;
        }
    }

    Result<Moments> moments(std::uint32_t node_count, const Resistors &resistors, std::span<const double> caps, std::uint32_t driver,
                            const MomentOptions &options)
    {
        if (driver >= node_count)
            return fail("STA-PAR-001", std::format("the driver node {} isn't below the node count {}", driver, node_count));
        if (caps.size() != node_count)
            return fail("STA-PAR-001", std::format("{} capacitances for {} nodes", caps.size(), node_count));
        if (resistors.a.size() != resistors.b.size() || resistors.a.size() != resistors.ohms.size())
            return fail("STA-PAR-001", "the resistor arrays have different lengths");
        if (!(resistors.scale >= 0) || !std::isfinite(resistors.scale))
            return fail("STA-PAR-001", std::format("resistance scale {} isn't a non-negative number", resistors.scale));
        for (double c : caps)
            if (!std::isfinite(c) || c < 0)
                return fail("STA-PAR-001", std::format("capacitance {} isn't a non-negative number", c));

        Moments out;
        out.m1.assign(node_count, 0.0);
        out.m2.assign(node_count, 0.0);
        out.m3.assign(node_count, 0.0);
        out.connected.assign(node_count, true);

        // Lumped: every node is at the driver.
        if (resistors.a.empty())
            return out;

        // Short 0-ohm resistors into super-nodes.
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
        std::vector<std::uint32_t> super(node_count, UINT32_MAX);
        std::uint32_t n = 0;
        for (std::uint32_t k = 0; k < node_count; ++k)
        {
            const std::uint32_t root = nodes.find(k);
            if (super[root] == UINT32_MAX)
                super[root] = n++;
            super[k] = super[root];
        }
        std::vector<Edge> edges;
        for (std::size_t i = 0; i < resistors.a.size(); ++i)
        {
            const double ohms = resistors.ohms[i] * resistors.scale;
            const std::uint32_t a = super[resistors.a[i]], b = super[resistors.b[i]];
            if (ohms > 0 && a != b)
                edges.push_back({a, b, ohms});
        }
        const std::uint32_t source = super[driver];

        // Which super-nodes reach the driver.
        std::vector<std::vector<std::uint32_t>> adjacent(n);
        for (const Edge &e : edges)
        {
            adjacent[e.a].push_back(e.b);
            adjacent[e.b].push_back(e.a);
        }
        std::vector<bool> reached(n, false);
        std::vector<std::uint32_t> stack{source};
        reached[source] = true;
        std::uint32_t reached_count = 1;
        while (!stack.empty())
        {
            const std::uint32_t at = stack.back();
            stack.pop_back();
            for (std::uint32_t next : adjacent[at])
                if (!reached[next])
                {
                    reached[next] = true;
                    ++reached_count;
                    stack.push_back(next);
                }
        }
        std::vector<double> super_caps(n, 0.0);
        for (std::uint32_t k = 0; k < node_count; ++k)
        {
            if (reached[super[k]])
                super_caps[super[k]] += caps[k];
            else
            {
                out.connected[k] = false;
                ++out.disconnected;
            }
        }
        std::erase_if(edges, [&](const Edge &e) { return !reached[e.a]; });

        std::vector<double> m1, m2, m3;
        out.tree = edges.size() + 1 == reached_count;
        if (out.tree && !options.force_mesh)
            solve_tree(n, edges, super_caps, source, m1, m2, m3);
        else
        {
            std::vector<std::uint32_t> row(n, UINT32_MAX);
            std::size_t rows = 0;
            for (std::uint32_t k = 0; k < n; ++k)
                if (reached[k] && k != source)
                    row[k] = static_cast<std::uint32_t>(rows++);
            const Matrix g = conductance(rows, edges, row);
            const bool dense = rows <= options.dense_limit;
            std::vector<double> factor;
            if (dense)
                factor = dense_factor(g);
            // G·m1 = C, G·m2 = C·m1, G·m3 = C·m2.
            std::vector<double> rhs(rows), x;
            const std::vector<double> *previous = nullptr;
            for (std::vector<double> *moment : {&m1, &m2, &m3})
            {
                for (std::uint32_t k = 0; k < n; ++k)
                    if (row[k] != UINT32_MAX)
                        rhs[row[k]] = super_caps[k] * (previous ? (*previous)[k] : 1.0);
                if (dense)
                    dense_solve(factor, rows, rhs, x);
                else if (!cg_solve(g, rhs, x, options.tolerance))
                    return fail("STA-PAR-002", std::format("the moments of a {}-node network didn't converge", rows));
                moment->assign(n, 0.0);
                for (std::uint32_t k = 0; k < n; ++k)
                    if (row[k] != UINT32_MAX)
                        (*moment)[k] = x[row[k]];
                previous = moment;
            }
        }
        for (std::uint32_t k = 0; k < node_count; ++k)
            if (out.connected[k])
            {
                out.m1[k] = m1[super[k]];
                out.m2[k] = m2[super[k]];
                out.m3[k] = m3[super[k]];
            }
        return out;
    }

    Admittance admittance(const Moments &moments, std::span<const double> caps)
    {
        Admittance y;
        for (std::size_t k = 0; k < caps.size() && k < moments.m1.size(); ++k)
            if (moments.connected[k])
            {
                y.y1 += caps[k];
                y.y2 -= caps[k] * moments.m1[k];
                y.y3 += caps[k] * moments.m2[k];
            }
        return y;
    }

    PiModel pi_model(const Admittance &y)
    {
        if (y.y2 >= 0 || y.y3 <= 0)
            return {.c_near = y.y1, .r = 0, .c_far = 0};
        const double c_far = std::min(y.y2 * y.y2 / y.y3, y.y1);
        return {.c_near = y.y1 - c_far, .r = -(y.y3 * y.y3) / (y.y2 * y.y2 * y.y2), .c_far = c_far};
    }
}
