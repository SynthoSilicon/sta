#include "parasitics/network.hpp"

#include "parasitics/topology.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::parasitics
{
    namespace
    {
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
        const auto topology = Topology::of(node_count, resistors, driver);
        if (!topology)
            return std::unexpected(topology.error());
        if (auto ok = check_caps(node_count, caps); !ok)
            return std::unexpected(ok.error());

        Moments out;
        out.m1.assign(node_count, 0.0);
        out.m2.assign(node_count, 0.0);
        out.m3.assign(node_count, 0.0);
        out.connected.assign(node_count, true);
        out.tree = topology->tree;
        out.disconnected = topology->disconnected;

        // Lumped: every node is at the driver.
        if (resistors.a.empty())
            return out;

        const std::uint32_t n = topology->count, source = topology->driver;
        const std::vector<Edge> &edges = topology->edges;
        const std::vector<double> super_caps = topology->lump(caps);
        std::vector<double> m1, m2, m3;
        if (out.tree && !options.force_mesh)
            solve_tree(n, edges, super_caps, source, m1, m2, m3);
        else
        {
            std::vector<std::uint32_t> row(n, UINT32_MAX);
            std::size_t rows = 0;
            for (std::uint32_t k = 0; k < n; ++k)
                if (k != source)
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
            if (const std::uint32_t at = topology->node[k]; at != Topology::none)
            {
                out.m1[k] = m1[at];
                out.m2[k] = m2[at];
                out.m3[k] = m3[at];
            }
            else
                out.connected[k] = false;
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
