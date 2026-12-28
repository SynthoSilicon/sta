#include "si/delta.hpp"

#include <algorithm>
#include <cmath>

namespace sta::si
{
    namespace
    {
        constexpr double never = std::numeric_limits<double>::quiet_NaN();
        constexpr double infinity = std::numeric_limits<double>::infinity();

        struct Contribution
        {
            double volts = 0;
            double start = never;
            double part = 1; // of its pulse
        };

        // A victim's transition and its noise, in steps of one length.
        //
        // The net's capacitance is taken as one for what the driver does: it charges it
        // as SaturatingDriver says while the aggressors inject their charge. What is left out
        // so, the noise that the wire's own resistance keeps at the receiver, is what the
        // aggressor's pulse has more than that of the same net without wire resistance.
        class Composite
        {
        public:
            Composite(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late)
                : victim_(victim), aggressors_(aggressors), wire_(victim.wire, victim.ramp), places_(aggressors.size()), sign_(late ? -1 : 1), late_(late),
                  ideal_(!std::isfinite(victim.driver.rate())), from_(wire_.crossing(settled_fraction)), to_(wire_.crossing(1 - settled_fraction))
            {
                double narrowest = infinity, ramps = 0, after = 0;
                begin_ = 0;
                for (const SwitchingAggressor &a : aggressors_)
                    if (a.pulse->peak > 0 && a.swing > 0 && a.switches())
                    {
                        narrowest = std::min(narrowest, a.pulse->width());
                        ramps = std::max(ramps, a.ramp);
                        begin_ = std::min(begin_, from_ - a.pulse->times.back());
                        after = std::max(after, a.pulse->times.back() - a.pulse->peak_time);
                    }
                // Noise from long before the transition is gone when it starts.
                const double span = std::max(to_, victim.ramp);
                begin_ = std::max(begin_, -4 * (span + narrowest));
                step_ = std::min(victim.ramp > 0 ? victim.ramp / 24 : infinity, narrowest / 8);
                // The last pulse ends, and the driver replaces all the charge there is.
                double charge = 0;
                for (const SwitchingAggressor &a : aggressors_)
                    charge += a.share * a.swing;
                end_ = to_ + after + ramps + (ideal_ ? 0 : (charge + 4) / victim.driver.rate());
                step_ = std::max(step_, (end_ - begin_) / 4000);
                kept_.reserve(aggressors_.size());
                for (const SwitchingAggressor &a : aggressors_)
                {
                    Pulse &kept = kept_.emplace_back();
                    if (!(a.pulse->peak > 0))
                        continue;
                    kept.times = a.pulse->times;
                    kept.volts = unwired(a);
                    for (std::size_t k = 0; k < kept.volts.size(); ++k)
                    {
                        kept.volts[k] = a.swing * (a.pulse->volts[k] - kept.volts[k]);
                        kept.peak = std::max(kept.peak, std::abs(kept.volts[k]));
                    }
                    most_kept_ += kept.peak;
                }
            }

            double quiet_crossing(double fraction) const { return wire_.crossing(fraction); }
            double from() const { return from_; }
            double to() const { return to_; }

            // The aggressors' starts that put the most noise at time t, each alone, and how much of its noise
            // each has then.
            void align(double t, std::vector<double> &starts, std::vector<double> &parts)
            {
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                {
                    const Contribution c = aggressors_[i].small.empty() ? most(i, t) : most_small(i, t);
                    starts[i] = c.start;
                    parts[i] = c.part;
                }
            }

            // The victim's waveform with parts[i] of each aggressor started at starts[i], until it has
            // crossed `stop` for the last time, or early for the first.
            void run(std::span<const double> starts, std::span<const double> parts, double stop)
            {
                starts_ = starts;
                parts_ = parts;
                // The noise of each step, from the first one that has any to the last.
                double first = infinity, last = -infinity;
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    if (starts[i] == starts[i])
                    {
                        first = std::min(first, starts[i]);
                        last = std::max(last, starts[i] + aggressors_[i].ramp);
                    }
                const std::size_t from = first < infinity ? step_of(first) : 0, to = last > -infinity ? step_of(last) + 1 : 0;
                noise_.assign(to, 0.0);
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    if (starts[i] == starts[i])
                    {
                        const double charge = sign_ * aggressors_[i].share * aggressors_[i].swing * parts[i];
                        const std::size_t begin = step_of(starts[i]), end = step_of(starts[i] + aggressors_[i].ramp);
                        const double begun = ramped(i, time(begin) - starts[i]);
                        if (begin == end)
                        {
                            noise_[begin] += charge * (1 - begun);
                            continue;
                        }
                        noise_[begin] += charge * (ramped(i, time(begin + 1) - starts[i]) - begun);
                        const double whole = charge * step_ / aggressors_[i].ramp;
                        for (std::size_t j = begin + 1; j < end; ++j)
                            noise_[j] += whole;
                        noise_[end] += charge * (1 - ramped(i, time(end) - starts[i]));
                    }
                // Until then it is the waveform without noise.
                while (quiet_.size() <= from)
                    quiet_.push_back(next_quiet());
                disturbed_.assign(quiet_.begin(), quiet_.begin() + static_cast<std::ptrdiff_t>(from) + 1);
                for (std::size_t j = from; time(j + 1) <= end_ && !crossed(j, to, stop); ++j)
                {
                    disturbed_.push_back(ideal_ ? 0 : driven(j, disturbed_[j], j < to ? noise_[j] : 0));
                    if (quiet_.size() == j + 1)
                        quiet_.push_back(next_quiet());
                }
            }

            // When that waveform crosses `fraction`: the last time, or early the first.
            double crossing(double fraction)
            {
                const std::size_t n = disturbed_.size();
                std::size_t j = 0; // the step it crosses in
                if (late_)
                {
                    j = n;
                    while (j > 0 && !below(j - 1, fraction))
                        --j;
                    if (j == 0)
                        return wire_.crossing(fraction);
                    if (j == n)
                        return std::max(time(n - 1), wire_.crossing(fraction));
                    --j;
                }
                else
                {
                    while (j < n && below(j, fraction))
                        ++j;
                    if (j == 0 || j == n)
                        return std::min(time(j), wire_.crossing(fraction));
                    --j;
                }
                // It is nearly straight in a step: where the line between the ends crosses,
                // then between that and the end on the other side.
                double a = time(j), b = time(j + 1), below_a = with(a, j) - fraction, above_b = with(b, j) - fraction;
                if (!(below_a < 0 && above_b > 0))
                    return below_a < 0 ? b : a;
                for (int i = 0; i < 20 && b - a > 1e-6 * step_; ++i)
                {
                    const double t = std::clamp(a - below_a * (b - a) / (above_b - below_a), a, b), v = with(t, j) - fraction;
                    if (std::abs(v) < 1e-9)
                        return t;
                    // Halving the value at the end that stays keeps both ends moving.
                    if (v < 0)
                    {
                        a = t;
                        below_a = v;
                        above_b /= 2;
                    }
                    else
                    {
                        b = t;
                        above_b = v;
                        below_a /= 2;
                    }
                }
                return (a + b) / 2;
            }

        private:
            double time(std::size_t j) const { return begin_ + static_cast<double>(j) * step_; }
            // The step that `t` is in; the first one for a time before it.
            std::size_t step_of(double t) const { return t > begin_ ? static_cast<std::size_t>((t - begin_) / step_) : 0; }

            // The most an aggressor can add at time t. A pulse only rises to its
            // peak and then only falls, so it is with the peak as near t as it may be,
            // on one side or the other.
            Contribution most(std::size_t i, double t) { return most(aggressors_[i], aggressors_[i].windows, t, places_[i]); }
            Contribution most(const SwitchingAggressor &a, std::span<const SwitchingWindow> windows, double t, std::size_t &place) const
            {
                Contribution best;
                const double peak_at = a.pulse->peak_time;
                const auto take = [&](double start)
                {
                    if (const double v = a.swing * a.pulse->at(t - start, place); v > best.volts)
                        best = {v, start};
                };
                // The peak has to come while the victim switches; of one that comes
                // before or after that, what there is of the pulse while it does.
                const double low = from_ - peak_at, high = to_ - peak_at;
                const bool switching = t >= from_ && t <= to_;
                const double wanted = std::clamp(t - peak_at, low, high);
                for (const SwitchingWindow &w : windows)
                {
                    // The window that starts last at or before the wanted time, and
                    // the next one.
                    const bool again = std::isfinite(w.period) && std::isfinite(w.first) && std::isfinite(w.last);
                    const double shift = again ? std::floor((wanted - w.first) / w.period) * w.period : 0;
                    for (const double move : {shift, shift + (again ? w.period : 0)})
                    {
                        const double start = std::clamp(wanted, w.first + move, std::max(w.first, w.last) + move);
                        if (switching || (start >= low && start <= high))
                            take(start);
                        if (!again)
                            break;
                    }
                }
                return best;
            }

            // The same of small neighbours together. They count as one that starts when the best placed of
            // them does, with as much of its noise as they all add at time t by chance.
            Contribution most_small(std::size_t i, double t)
            {
                const SwitchingAggressor &a = aggressors_[i];
                Contribution best;
                small_volts_.clear();
                for (const SmallNeighbour &one : a.small)
                {
                    const Contribution c = most(a, one.windows, t, places_[i]);
                    small_volts_.push_back(one.part * c.volts);
                    if (one.part > 0 && c.volts > best.volts)
                        best = c;
                }
                if (!(best.volts > 0))
                    return best;
                double sum = 0, squares = 0;
                for (const double volts : small_volts_)
                {
                    const double part = volts / best.volts;
                    sum += part;
                    squares += part * part;
                }
                best.part = chance_part(sum, squares, a.chance);
                if (!(best.part > 0))
                    best.start = never;
                return best;
            }

            // The part of an aggressor's ramp that is done `t` after its start.
            double ramped(std::size_t i, double t) const
            {
                const double ramp = aggressors_[i].ramp;
                return t <= 0 ? 0 : t >= ramp ? 1 : t / ramp;
            }

            // The net from `u` at the start of step `j` to its end, while `noise` is injected. It
            // is held at its old level until its transition starts, and driven to the new one
            // from then on.
            double driven(std::size_t j, double u, double noise) const
            {
                const double t = time(j), strength = victim_.driver.rate() * step_;
                if (t >= 0 && std::max(u, u + strength + noise) <= 1 - SaturatingDriver::knee)
                    return u + strength + noise;
                if (strength <= 0.25)
                    return midpoint(t, step_, u, noise);
                // Steps that are long for the driver, with neighbours much slower than the net: in
                // parts, or where the driver gives what the noise takes.
                if (strength <= 16)
                {
                    const int parts = static_cast<int>(std::ceil(4 * strength));
                    for (int k = 0; k < parts; ++k)
                        u = midpoint(t + k * step_ / parts, step_ / parts, u, noise / parts);
                    return u;
                }
                const double level = t + step_ > 0 ? 1 : 0;
                if (std::abs(noise) < strength)
                    return level + std::copysign(victim_.driver.offset(std::abs(noise) / step_), noise);
                return u + noise - std::copysign(strength, noise);
            }
            double midpoint(double t, double h, double u, double noise) const
            {
                const double before = t >= 0 ? 0 : std::min(-t / h, 1.0); // the part of the step before the transition
                const auto speed = [&](double at)
                { return (before > 0 ? before * victim_.driver.speed(-at) : 0) + (before < 1 ? (1 - before) * victim_.driver.speed(1 - at) : 0); };
                return u + speed(u + (speed(u) * h + noise) / 2) * h + noise;
            }
            double next_quiet() const { return quiet_.empty() || ideal_ ? 0 : driven(quiet_.size() - 1, quiet_.back(), 0); }

            // Whether the waveform has crossed `stop` at step `j`, late for the last time: without
            // noise, which only the steps before `noisy` have, it only rises.
            bool crossed(std::size_t j, std::size_t noisy, double stop)
            {
                if (!late_)
                    return time(j) >= to_ || !below(j, stop);
                if (j < noisy)
                    return false;
                const double over = undisturbed(j) + disturbed_[j] - quiet_[j] - stop;
                // Noise that the wire keeps is still there; it is slower than the steps.
                if (over >= most_kept_ || over <= 0 || j % 4 != 0)
                    return over >= most_kept_;
                double kept = 0;
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    if (starts_[i] == starts_[i])
                    {
                        if (time(j) < starts_[i] + aggressors_[i].pulse->peak_time)
                            return false;
                        kept += std::abs(local(i, time(j)));
                    }
                return kept <= over / 2;
            }

            // The pulse of an aggressor on the net without wire resistance, per volt it
            // swings, at the times of the one it has.
            std::vector<double> unwired(const SwitchingAggressor &a) const
            {
                const double tau = victim_.tau;
                std::vector<double> out(a.pulse->times.size(), 0.0);
                if (!(tau > 0))
                    return out;
                const double slope = a.ramp > 0 ? a.share * tau / a.ramp : 0, highest = a.ramp > 0 ? -slope * std::expm1(-a.ramp / tau) : a.share;
                // Both end at 0.
                for (std::size_t k = 0; k + 1 < out.size(); ++k)
                    if (const double t = a.pulse->times[k]; t > 0)
                        out[k] = t < a.ramp ? -slope * std::expm1(-t / tau) : highest * std::exp(-(t - a.ramp) / tau);
                return out;
            }

            // What the wire keeps of an aggressor's noise.
            double local(std::size_t i, double t) const { return kept_[i].volts.empty() ? 0 : parts_[i] * kept_[i].at(t - starts_[i], places_[i]); }

            // The waveform at `t`, in step `j`.
            double with(double t, std::size_t j) const
            {
                const std::size_t k = std::min(j + 1, disturbed_.size() - 1);
                const double part = (t - time(j)) / step_, a = disturbed_[j] - quiet_[j], b = disturbed_[k] - quiet_[k];
                double v = wire_.at(t) + a + (b - a) * part;
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    if (starts_[i] == starts_[i])
                        v += sign_ * local(i, t);
                return v;
            }
            // The receiver's waveform without noise at the start of step `j`.
            double undisturbed(std::size_t j)
            {
                if (undisturbed_.size() <= j)
                    undisturbed_.resize(std::max(j + 1, quiet_.size()), never);
                if (undisturbed_[j] != undisturbed_[j])
                    undisturbed_[j] = wire_.at(time(j));
                return undisturbed_[j];
            }
            // Whether it is below `fraction` at the start of step `j`.
            bool below(std::size_t j, double fraction)
            {
                const double v = undisturbed(j) + disturbed_[j] - quiet_[j];
                return std::abs(v - fraction) > most_kept_ ? v < fraction : with(time(j), j) < fraction;
            }

            const VictimTransition &victim_;
            std::span<const SwitchingAggressor> aggressors_;
            delaycalc::RampResponse wire_;
            mutable std::vector<std::size_t> places_; // per aggressor: where its pulse was read last
            std::vector<double> small_volts_;         // of small ones together: what each adds
            double sign_;
            bool late_, ideal_;
            double from_, to_;
            double begin_ = 0, end_ = 0, step_ = 0;
            std::vector<Pulse> kept_; // per aggressor: the noise that the wire keeps, with its swing
            double most_kept_ = 0;    // no more than this of all of them
            std::span<const double> starts_, parts_;
            // At the start of each step, without and with noise, on the net without wire
            // resistance; the noise of each step; and the receiver's waveform without any.
            std::vector<double> quiet_, disturbed_, noise_, undisturbed_;
        };
    }

    double chance_part(double sum, double squares, double chance)
    {
        return std::min(sum, chance * sum + 3 * std::sqrt(chance * (1 - chance) * squares));
    }

    Delta crosstalk_delta(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late)
    {
        Delta out;
        out.starts.assign(aggressors.size(), never);
        out.parts.assign(aggressors.size(), 1.0);
        double highest = 0;
        for (const SwitchingAggressor &a : aggressors)
            highest += a.switches() ? a.swing * a.pulse->peak : 0;
        if (!(highest > 0))
            return out;
        Composite c(victim, aggressors, late);
        const double threshold = victim.at.delay, quiet = c.quiet_crossing(threshold);

        // The worst of some times to put the peaks at, and then nearer to the worst one: later than
        // the threshold to be late, earlier to be early.
        constexpr int tries = 6, closer = 3;
        const double low = late ? quiet : std::min(c.from(), quiet), high = late ? std::max(c.to(), quiet) : quiet;
        double worst = quiet, best = never;
        std::vector<double> starts(aggressors.size()), parts(aggressors.size()), last, last_parts;
        const auto same = [](double a, double b) { return a == b || (a != a && b != b); };
        const auto take = [&](double t)
        {
            c.align(t, starts, parts);
            if ((std::ranges::equal(starts, last, same) && parts == last_parts) || std::ranges::none_of(starts, [](double s) { return s == s; }))
                return;
            last = starts;
            last_parts = parts;
            c.run(starts, parts, threshold);
            if (const double at = c.crossing(threshold); best != best || (late ? at > worst : at < worst))
            {
                worst = at;
                best = t;
                out.starts = starts;
                out.parts = parts;
            }
        };
        double part = (high - low) / tries;
        for (int i = 0; i <= tries; ++i)
            take(low + i * part);
        if (best != best)
            return out;
        for (int i = 0; i < closer; ++i)
        {
            part /= 2;
            const double around = best;
            for (const double t : {around - part, around + part})
                if (t >= low && t <= high)
                    take(t);
        }
        out.delay = late ? std::max(0.0, worst - quiet) : std::min(0.0, worst - quiet);

        // The slew of the waveform that gives that.
        c.run(out.starts, out.parts, victim.at.upper);
        const double measured = (c.crossing(victim.at.upper) - c.crossing(victim.at.lower)) / (victim.at.upper - victim.at.lower) * victim.at.swing;
        const double before = (c.quiet_crossing(victim.at.upper) - c.quiet_crossing(victim.at.lower)) / (victim.at.upper - victim.at.lower) * victim.at.swing;
        out.slew = late ? std::max(0.0, measured - before) : std::clamp(measured - before, -before, 0.0);
        return out;
    }
}
