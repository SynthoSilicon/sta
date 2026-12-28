#include "si/glitch.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace sta::si
{
    namespace
    {
        constexpr double never = std::numeric_limits<double>::quiet_NaN();

        // Leaves out sources so that no two of the rest are apart, for the
        // highest sum of `parts`. Marks them in `out`.
        double best_together(std::span<const double> parts, std::span<const std::uint8_t> apart, std::vector<std::uint8_t> &out)
        {
            const std::size_t n = parts.size();
            if (!apart.empty())
                for (std::size_t i = 0; i < n; ++i)
                    for (std::size_t j = i + 1; j < n; ++j)
                        if (apart[i * n + j] && !out[i] && !out[j] && parts[i] > 0 && parts[j] > 0)
                        {
                            std::vector<std::uint8_t> other = out;
                            out[i] = 1;
                            other[j] = 1;
                            const double without_i = best_together(parts, apart, out), without_j = best_together(parts, apart, other);
                            if (without_j > without_i)
                                out = std::move(other);
                            return std::max(without_i, without_j);
                        }
            double sum = 0;
            for (std::size_t i = 0; i < n; ++i)
                sum += out[i] ? 0 : parts[i];
            return sum;
        }

        struct Part
        {
            double volts = 0;
            double start = never;
        };

        // The most a source can add at `t`: with its peak as near as its windows let it
        // come, before or after.
        Part most(const GlitchSource &source, std::span<const SwitchingWindow> windows, double t)
        {
            Part best;
            const double wanted = t - source.pulse->peak_time;
            for (const SwitchingWindow &w : windows)
            {
                const bool again = std::isfinite(w.period) && std::isfinite(w.first) && std::isfinite(w.last);
                const double shift = again ? std::floor((wanted - w.first) / w.period) * w.period : 0;
                for (const double move : {shift, shift + (again ? w.period : 0)})
                {
                    const double start = std::clamp(wanted, w.first + move, std::max(w.first, w.last) + move);
                    if (const double v = source.swing * source.pulse->at(t - start); v > best.volts)
                        best = {v, start};
                    if (!again)
                        break;
                }
            }
            return best;
        }

        // The glitch of sources started at `starts`; NaN: left out. It is made of
        // straight lines, so it is highest at a sample of one of them.
        CombinedGlitch measured(std::span<const GlitchSource> sources, std::span<const double> starts)
        {
            CombinedGlitch out;
            out.parts.assign(sources.size(), 0.0);
            out.starts.assign(starts.begin(), starts.end());
            GlitchWave samples;
            const auto part = [&](std::size_t i, double t) { return starts[i] == starts[i] ? sources[i].swing * sources[i].pulse->at(t - starts[i]) : 0.0; };
            for (std::size_t i = 0; i < sources.size(); ++i)
                if (starts[i] == starts[i])
                    for (const double t : sources[i].pulse->times)
                        samples.emplace_back(t + starts[i], 0.0);
            if (samples.empty())
                return out;
            std::ranges::sort(samples);
            for (auto &[t, volts] : samples)
                for (std::size_t i = 0; i < sources.size(); ++i)
                    volts += part(i, t);
            const GlitchShape shape = glitch_shape(samples);
            if (!(shape.height > 0))
                return out;
            out.height = shape.height;
            out.width = shape.width;
            for (std::size_t i = 0; i < sources.size(); ++i)
                out.parts[i] = part(i, shape.peak_time);
            out.wave = std::move(samples);
            return out;
        }

        // The two glitches at the times of either, their peaks together.
        template <typename Fn>
        GlitchWave together(const GlitchWave &a, const GlitchWave &b, Fn &&fn)
        {
            std::vector<double> times;
            times.reserve(a.size() + b.size());
            for (const GlitchWave *w : {&a, &b})
                for (const auto &[t, volts] : *w)
                    times.push_back(t);
            std::ranges::sort(times);
            const auto twice = std::ranges::unique(times);
            times.erase(twice.begin(), twice.end());
            GlitchWave out;
            out.reserve(times.size());
            for (const double t : times)
                out.emplace_back(t, fn(volts_at(a, t), volts_at(b, t)));
            return out;
        }
    }

    GlitchShape glitch_shape(const GlitchWave &samples)
    {
        GlitchShape out;
        if (samples.empty())
            return out;
        const auto top = std::ranges::max_element(samples, {}, &std::pair<double, double>::second);
        if (!(top->second > 0))
            return out;
        out.height = top->second;
        out.peak_time = top->first;
        const double half = out.height / 2;
        const auto crossing = [&](const auto &above, const auto &below)
        { return above.first + (below.first - above.first) * (above.second - half) / (above.second - below.second); };
        auto before = top, after = top;
        while (before != samples.begin() && before->second >= half)
            --before;
        while (std::next(after) != samples.end() && after->second >= half)
            ++after;
        const double from = before->second < half ? crossing(*std::next(before), *before) : before->first;
        const double to = after->second < half ? crossing(*std::prev(after), *after) : after->first;
        out.width = to - from;
        return out;
    }

    double volts_at(const GlitchWave &wave, double time)
    {
        if (wave.empty() || time < wave.front().first || time > wave.back().first)
            return 0;
        const auto after = std::ranges::lower_bound(wave, time, {}, &std::pair<double, double>::first);
        if (after == wave.begin() || after->first == time)
            return after->second;
        const auto before = std::prev(after);
        return before->second + (after->second - before->second) * (time - before->first) / (after->first - before->first);
    }

    GlitchWave thinned(const GlitchWave &wave, double volts)
    {
        GlitchWave out;
        if (wave.empty())
            return out;
        out.push_back(wave.front());
        // The slopes from the last sample kept that pass every one since near enough.
        double least = -std::numeric_limits<double>::infinity(), most = -least;
        for (std::size_t i = 1; i < wave.size(); ++i)
        {
            const auto slope = [&](double off) { return (wave[i].second + off - out.back().second) / (wave[i].first - out.back().first); };
            if (const double to = slope(0); to < least || to > most)
            {
                out.push_back(wave[i - 1]);
                least = -std::numeric_limits<double>::infinity();
                most = -least;
            }
            least = std::max(least, slope(-volts));
            most = std::min(most, slope(volts));
        }
        if (wave.size() > 1)
            out.push_back(wave.back());
        return out;
    }

    GlitchWave triangle(double height, double width) { return {{-width, 0.0}, {0.0, height}, {width, 0.0}}; }

    GlitchWave sum(const GlitchWave &a, const GlitchWave &b)
    {
        return together(a, b, [](double x, double y) { return x + y; });
    }

    GlitchWave envelope(const GlitchWave &a, const GlitchWave &b)
    {
        return together(a, b, [](double x, double y) { return std::max(x, y); });
    }

    CombinedGlitch worst_glitch(std::span<const GlitchSource> sources, std::span<const GlitchPlacement> placements, std::span<const std::uint8_t> apart)
    {
        const std::size_t n = sources.size();
        std::vector<double> parts(n), starts(n), best_starts(n, never);
        std::vector<std::uint8_t> out(n);
        double all = 0, best = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            parts[i] = sources[i].swing * sources[i].pulse->peak;
            starts[i] = -sources[i].pulse->peak_time;
        }
        all = best_together(parts, apart, out);
        const auto take = [&](double sum)
        {
            best = sum;
            for (std::size_t i = 0; i < n; ++i)
                best_starts[i] = out[i] || !(parts[i] > 0) ? never : starts[i];
        };
        if (placements.empty())
            take(all);
        for (const GlitchPlacement &p : placements)
        {
            if (best >= all * (1 - 1e-12))
                break;
            const Pulse &pivot = *sources[p.pivot].pulse;
            // Where the pulses' slopes meet the glitch can be highest between peaks.
            const double step = pivot.width() / 8;
            for (int k = -4; k <= 4; ++k)
            {
                const double t = pivot.peak_time + k * step;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Part part = i == p.pivot ? Part{sources[i].swing * pivot.at(t), 0.0} : most(sources[i], p.windows[i], t);
                    parts[i] = part.volts;
                    starts[i] = part.start;
                }
                std::ranges::fill(out, std::uint8_t{0});
                if (const double sum = best_together(parts, apart, out); sum > best)
                    take(sum);
            }
        }
        return measured(sources, best_starts);
    }
}
