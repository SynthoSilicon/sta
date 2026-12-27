#include "search/crpr.hpp"

#include <algorithm>
#include <atomic>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
    }

    std::shared_ptr<Crpr> Crpr::build(std::shared_ptr<const ClockArrivals> clocks, bool any_transition, util::Executor *executor, bool for_ways)
    {
        const ClockNetwork &network = clocks->network();
        const int count = static_cast<int>(network.clocks().size());
        auto each = [&](std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &body)
        {
            if (executor && n > grain)
                executor->parallel_for(n, grain, body);
            else
                body(0, n);
        };
        std::atomic<bool> spreads = false;
        for (int c = 0; c < count; ++c)
            each(network.points(c).size(), 1024,
                 [&](std::size_t begin, std::size_t end)
                 {
                     for (std::size_t p = begin; p < end && !spreads; ++p)
                         for (int edge : {rise, fall})
                             for (int rf : {rise, fall})
                                 if (clocks->arrival(c, static_cast<int>(p), late, edge, rf) > clocks->arrival(c, static_cast<int>(p), early, edge, rf) ||
                                     clocks->spread(c, static_cast<int>(p), late, edge, rf).variance > 0 || clocks->spread(c, static_cast<int>(p), early, edge, rf).variance > 0)
                                     spreads = true;
                 });
        if (!spreads && !for_ways)
            return nullptr;

        auto out = std::make_shared<Crpr>();
        out->any_transition_ = any_transition;
        out->before_.resize(static_cast<std::size_t>(count));
        out->master_.resize(static_cast<std::size_t>(count));
        // Of a way's last step, with its derate.
        const delaycalc::DelayCalc &delays = *clocks->delays_ptr();
        const auto edge_noise = [&](graph::EdgeId e, int mm, int rf)
        { return e == graph::none ? 0.0 : clocks->derates().crosstalk(delays, e, mm, rf, PathUse::clock); };
        const bool noisy = delays.crosstalk_ptr() != nullptr;
        if (noisy)
            out->source_noise_.resize(static_cast<std::size_t>(count));
        for (int c = 0; c < count; ++c)
        {
            std::vector<std::uint32_t> &before = out->before_[static_cast<std::size_t>(c)];
            const std::size_t points = network.points(c).size();
            before.assign(points * 8, none);
            each(points, 256,
                 [&](std::size_t begin, std::size_t end)
                 {
                     for (int p = static_cast<int>(begin); p < static_cast<int>(end); ++p)
                         for (int mm : {early, late})
                             for (int edge : {rise, fall})
                                 for (int rf : {rise, fall})
                                     if (const ClockArrivals::Step s = clocks->before(c, p, mm, edge, rf); s.point >= 0)
                                         before[slot(p, mm, edge, rf)] = 2 * static_cast<std::uint32_t>(s.point) + static_cast<std::uint32_t>(s.rf);
                 });
            const Clock &clock = network.clocks()[static_cast<std::size_t>(c)];
            if (!clock.generated)
                continue;
            auto &master = out->master_[static_cast<std::size_t>(c)];
            master.resize(clock.sources.size() * 4);
            if (noisy)
                out->source_noise_[static_cast<std::size_t>(c)].assign(clock.sources.size() * 4, 0.0);
            for (std::size_t k = 0; k < clock.sources.size(); ++k)
                for (int mm : {early, late})
                    for (int edge : {rise, fall})
                    {
                        const auto way = clocks->source_way(c, k, mm, edge);
                        std::vector<Place> &places = master[slot(static_cast<int>(k), mm, edge, 0) / 2];
                        double noise = 0;
                        // The last step is the clock's own source, which its own way starts at.
                        for (std::size_t i = 0; i < way.steps.size(); ++i)
                        {
                            const ClockArrivals::SourceStep &s = way.steps[i];
                            noise += edge_noise(s.edge, mm, s.rf);
                            if (i + 1 < way.steps.size())
                                places.push_back({s.vertex, s.clock, s.point, s.clock_edge, s.rf, s.arrival, noise, s.spread});
                        }
                        std::ranges::reverse(places);
                        if (noisy)
                            out->source_noise_[static_cast<std::size_t>(c)][slot(static_cast<int>(k), mm, edge, 0) / 2] = noise;
                    }
        }
        if (noisy)
        {
            out->clocks_ = clocks;
            out->noise_.resize(static_cast<std::size_t>(count));
            for (int c = 0; c < count; ++c)
            {
                const auto points = network.points(c);
                const std::vector<std::uint32_t> &before = out->before_[static_cast<std::size_t>(c)];
                std::vector<double> &noise = out->noise_[static_cast<std::size_t>(c)];
                noise.assign(points.size() * 8, 0.0);
                // The point before is on a lower level, so it comes first.
                for (int p = 0; p < static_cast<int>(points.size()); ++p)
                    for (int mm : {early, late})
                        for (int edge : {rise, fall})
                            for (int rf : {rise, fall})
                                if (const std::uint32_t from = before[slot(p, mm, edge, rf)]; from != none)
                                    noise[slot(p, mm, edge, rf)] = noise[slot(static_cast<int>(from / 2), mm, edge, static_cast<int>(from % 2))] +
                                                                   edge_noise(clocks->before(c, p, mm, edge, rf).edge, mm, rf);
                                else
                                    noise[slot(p, mm, edge, rf)] = out->source_noise(c, points[static_cast<std::size_t>(p)].vertex, mm, edge);
            }
        }
        out->clocks_ = std::move(clocks);
        return out;
    }

    double Crpr::source_noise(int clock, graph::VertexId v, int mm, int edge) const
    {
        const std::vector<double> &all = source_noise_[static_cast<std::size_t>(clock)];
        const int source = clocks_->source_index(clock, v);
        double out = 0;
        // A way that starts where a pin's network latency starts again has the worst source's.
        for (std::size_t k = 0; k < all.size() / 4; ++k)
            if (source < 0 || static_cast<std::size_t>(source) == k)
            {
                const double x = all[slot(static_cast<int>(k), mm, edge, 0) / 2];
                out = mm == late ? std::max(out, x) : std::min(out, x);
            }
        return out;
    }

    void Crpr::way(const Pin &pin, int mm, Way &out) const
    {
        const ClockNetwork &network = clocks_->network();
        const auto points = network.points(pin.clock);
        const std::vector<std::uint32_t> &before = before_[static_cast<std::size_t>(pin.clock)];
        out.places.clear();
        out.dynamic = 0;
        int point = pin.point, rf = pin.rf;
        double arrival = clocks_->raw(pin.clock, point, mm, pin.edge, rf);
        out.latency = clocks_->arrival(pin.clock, point, mm, pin.edge, rf) - arrival;
        while (true)
        {
            out.places.push_back({points[static_cast<std::size_t>(point)].vertex, pin.clock, point, pin.edge, rf, arrival, noise(pin.clock, point, mm, pin.edge, rf),
                                  clocks_->spread(pin.clock, point, mm, pin.edge, rf)});
            const std::uint32_t from = before[slot(point, mm, pin.edge, rf)];
            if (from == none)
                break;
            point = static_cast<int>(from / 2);
            rf = static_cast<int>(from % 2);
            arrival = clocks_->raw(pin.clock, point, mm, pin.edge, rf);
        }
        if (const int k = clocks_->source_index(pin.clock, out.places.back().vertex); k >= 0 && network.clocks()[static_cast<std::size_t>(pin.clock)].generated)
        {
            const auto &master = master_[static_cast<std::size_t>(pin.clock)][slot(k, mm, pin.edge, 0) / 2];
            out.places.insert(out.places.end(), master.begin(), master.end());
        }
        const Place &first = out.places.back();
        const Clock &clock = network.clocks()[static_cast<std::size_t>(first.clock)];
        const int source = clocks_->source_index(first.clock, first.vertex);
        // A way that starts where a pin's network latency starts again has the worst source's.
        for (std::size_t k = 0; k < clock.source_dynamic.size(); ++k)
            if (source < 0 || static_cast<std::size_t>(source) == k)
            {
                const double x = clock.source_dynamic[k][static_cast<std::size_t>(mm)][static_cast<std::size_t>(first.edge)];
                out.dynamic = mm == late ? std::max(out.dynamic, x) : std::min(out.dynamic, x);
            }
    }

    // How much later than early the edge may be late at a point, crosstalk apart if asked.
    double Crpr::spread(const Place &p, bool noisy) const
    {
        const double all = clocks_->raw(p.clock, p.point, late, p.edge, p.rf) - clocks_->raw(p.clock, p.point, early, p.edge, p.rf);
        return noisy ? all : all - (noise(p.clock, p.point, late, p.edge, p.rf) - noise(p.clock, p.point, early, p.edge, p.rf));
    }

    double Crpr::credit(const Way &late_way, const Way &early_way, bool same_edge) const
    {
        for (const Place &a : late_way.places)
            for (const Place &b : early_way.places)
            {
                if (!a.same(b) || (a.rf != b.rf && !any_transition_))
                    continue;
                double out;
                const bool alike = same_edge && a.edge == b.edge;
                if (a.rf == b.rf && a.edge == b.edge)
                {
                    out = a.arrival - b.arrival;
                    if (!alike)
                        out -= a.noise - b.noise;
                    if (&a == &late_way.places.front() && &b == &early_way.places.front())
                        out += late_way.latency - early_way.latency;
                }
                else if (a.point >= 0)
                    out = std::min(spread(a, alike), spread(b, alike));
                else
                    continue;
                if (!alike)
                    out -= std::max(0.0, late_way.dynamic - early_way.dynamic);
                return std::max(out, 0.0);
            }
        return 0;
    }

    Spread Crpr::shared_spread(const Way &late_way, const Way &early_way) const
    {
        for (const Place &a : late_way.places)
            for (const Place &b : early_way.places)
                if (a.same(b) && a.rf == b.rf && a.edge == b.edge)
                    return a.spread + b.spread;
        return {};
    }
}
