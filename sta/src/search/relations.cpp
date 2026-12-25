#include "search/relations.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sta::search
{
    namespace
    {
        // Edges closer than this fraction of the shorter period are the same.
        constexpr double same_edge = 1e-6;

        // launch period / capture period as p / q, in lowest terms: q launch
        // periods last as long as p capture periods. The first continued
        // fraction within 1e-9, so that thirds written with 10 digits are
        // still thirds. False when the numbers pass `limit`.
        bool ratio(double value, int limit, long long &p, long long &q)
        {
            long long p0 = 0, q0 = 1, p1 = 1, q1 = 0;
            double rest = value;
            for (int i = 0; i < 64; ++i)
            {
                const double whole = std::floor(rest);
                if (whole > limit)
                    return false;
                const long long a = static_cast<long long>(whole);
                p = a * p1 + p0;
                q = a * q1 + q0;
                if (p > limit || q > limit)
                    return false;
                if (p > 0 && std::abs(value - static_cast<double>(p) / static_cast<double>(q)) <= value * 1e-9)
                    return true;
                if (rest == whole)
                    return false;
                rest = 1.0 / (rest - whole);
                p0 = p1, q0 = q1, p1 = p, q1 = q;
            }
            return false;
        }

        // A train with the period to step by.
        struct Steps
        {
            const EdgeTrain &train;
            double period;
            double tolerance;

            // The first edge after `time`, and the last before it; edges within the
            // tolerance count as at it.
            double after(double time) const
            {
                double best = std::numeric_limits<double>::infinity();
                for (std::size_t i = static_cast<std::size_t>(train.edge); i < train.waveform.size(); i += 2)
                    best = std::min(best, train.waveform[i] + (std::floor((time - train.waveform[i] + tolerance) / period) + 1) * period);
                return best;
            }
            double before(double time) const
            {
                double best = -std::numeric_limits<double>::infinity();
                for (std::size_t i = static_cast<std::size_t>(train.edge); i < train.waveform.size(); i += 2)
                    best = std::max(best, train.waveform[i] + (std::ceil((time - train.waveform[i] - tolerance) / period) - 1) * period);
                return best;
            }
        };

        std::size_t edges(const EdgeTrain &t) { return (t.waveform.size() + 1 - static_cast<std::size_t>(t.edge)) / 2; }

        // Calls fn(launch edge, launch steps, capture steps) for each launch edge of the
        // common period; false when only one launch period was walked.
        template <typename Fn>
        bool each_launch(const EdgeTrain &launch, const EdgeTrain &capture, int edge_limit, Fn fn)
        {
            long long p = 1, q = 1;
            const bool expanded = ratio(launch.period / capture.period, edge_limit, p, q) &&
                                  static_cast<long long>(edges(launch)) * q + static_cast<long long>(edges(capture)) * p <= edge_limit;
            const double tolerance = same_edge * std::min(launch.period, capture.period);
            // The capture period from the ratio: no drift over many periods.
            const Steps from{launch, launch.period, tolerance};
            const Steps to{capture, expanded ? launch.period * static_cast<double>(q) / static_cast<double>(p) : capture.period, tolerance};
            for (long long k = 0; k < (expanded ? q : 1); ++k)
                for (std::size_t i = static_cast<std::size_t>(launch.edge); i < launch.waveform.size(); i += 2)
                    fn(launch.waveform[i] + static_cast<double>(k) * launch.period, from, to);
            return expanded;
        }
    }

    namespace
    {
        // `setup_of(launch edge, capture steps)` is the setup edge of what is
        // launched at an edge.
        template <typename SetupOf>
        Relation relate_by(const EdgeTrain &launch, const EdgeTrain &capture, int edge_limit, SetupOf setup_of)
        {
            Relation out{.setup = std::numeric_limits<double>::infinity(), .hold = -std::numeric_limits<double>::infinity()};
            out.expanded = each_launch(launch, capture, edge_limit,
                                       [&](double edge, const Steps &from, const Steps &to)
                                       {
                                           const double setup = setup_of(edge, to);
                                           if (setup - edge < out.setup - from.tolerance)
                                           {
                                               out.setup = setup - edge;
                                               out.setup_launch = edge;
                                           }
                                           // The capture edge before the setup edge must not catch this
                                           // data, nor the setup edge the data launched at or after it.
                                           if (const double hold = to.before(setup) - edge; hold > out.hold + from.tolerance)
                                           {
                                               out.hold = hold;
                                               out.hold_launch = edge;
                                           }
                                           // A launch before the setup edge replaces this one's data
                                           // there (a fast clock to a slow one): it has its own turn.
                                           const double next = from.after(edge);
                                           if (const double hold = setup - next; next > setup - from.tolerance && hold > out.hold + from.tolerance)
                                           {
                                               out.hold = hold;
                                               out.hold_launch = next;
                                           }
                                       });
            return out;
        }
    }

    Relation relate(const EdgeTrain &launch, const EdgeTrain &capture, const Multicycle &multicycle, int edge_limit)
    {
        return moved(relate_by(launch, capture, edge_limit, [](double edge, const Steps &to) { return to.after(edge); }), multicycle, launch.period,
                     capture.period);
    }

    LatchRelation relate_latch(const EdgeTrain &launch, const EdgeTrain &opening, const EdgeTrain &closing, int edge_limit)
    {
        // A pulse generator makes both from one edge.
        if (opening.edge == closing.edge)
        {
            const Relation next = relate(launch, closing, {}, edge_limit);
            return {.closing = next, .opening = next.setup};
        }
        LatchRelation out{.opening = std::numeric_limits<double>::infinity()};
        out.closing = relate_by(launch, closing, edge_limit,
                                [&](double edge, const Steps &to)
                                {
                                    const double opens = Steps{opening, to.period, to.tolerance}.after(edge), closes = to.after(opens);
                                    out.opening = std::min(out.opening, opens - edge);
                                    out.open_for = std::max(out.open_for, closes - opens);
                                    return closes;
                                });
        return out;
    }

    Relation moved(const Relation &relation, const Multicycle &m, double launch_period, double capture_period)
    {
        Relation out = relation;
        const double later = (m.setup - 1) * (m.setup_start ? launch_period : capture_period);
        out.setup += later;
        out.hold += later - m.hold * (m.hold_end ? capture_period : launch_period);
        return out;
    }

    double common_step(double period, double other, int limit)
    {
        long long p = 1, q = 1;
        return period > 0 && other > 0 && ratio(period / other, limit, p, q) ? period / static_cast<double>(p) : 0;
    }
}
