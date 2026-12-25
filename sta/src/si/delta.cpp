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
        };

        class Composite
        {
        public:
            Composite(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late)
                : aggressors_(aggressors), wire_(victim.wire, victim.ramp), places_(aggressors.size()), sign_(late ? -1 : 1),
                  from_(crossing(settled_fraction)), to_(crossing(1 - settled_fraction))
            {
            }

            double crossing(double fraction) const { return wire_.crossing(fraction); }
            double quiet(double t) const { return wire_.at(t); }

            // The most an aggressor can add at time t. A pulse only rises to its
            // peak and then only falls, so it is with the peak as near t as it may be,
            // on one side or the other.
            Contribution most(std::size_t i, double t)
            {
                const SwitchingAggressor &a = aggressors_[i];
                std::size_t &place = places_[i];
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
                for (const SwitchingWindow &w : a.windows)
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

            double most(double t)
            {
                double sum = 0;
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    sum += most(i, t).volts;
                return sum;
            }

            // The victim's voltage at t with each aggressor started at starts[i].
            double with(double t, std::span<const double> starts)
            {
                double v = quiet(t);
                for (std::size_t i = 0; i < aggressors_.size(); ++i)
                    if (starts[i] == starts[i])
                        v += sign_ * aggressors_[i].swing * aggressors_[i].pulse->at(t - starts[i], places_[i]);
                return v;
            }

            // Whether with() is below `fraction` at t. Before and after the
            // victim's transition the noise alone mostly says so.
            bool below(double t, std::span<const double> starts, double fraction)
            {
                constexpr double clear = 1e-6; // far more than rounding
                if (t <= from_ || t >= to_)
                {
                    double noise = 0;
                    for (std::size_t i = 0; i < aggressors_.size(); ++i)
                        if (starts[i] == starts[i])
                            noise += aggressors_[i].swing * aggressors_[i].pulse->at(t - starts[i], places_[i]);
                    // Noise only takes away late, and only adds early.
                    if (t >= to_ && 1 - settled_fraction - (sign_ < 0 ? noise : 0) > fraction + clear)
                        return false;
                    if (t <= from_ && settled_fraction + (sign_ > 0 ? noise : 0) < fraction - clear)
                        return true;
                }
                return with(t, starts) < fraction;
            }

            // The last (or first) time in [low, high] at which `below(t)` still (or
            // no longer) holds, looked for in steps of `step`: `below` holds
            // at `low` and not at `high`. On the side with the noise that gives it,
            // which can end there.
            template <typename Below>
            static double boundary(Below below, double low, double high, double step, bool last)
            {
                const auto n = static_cast<int>(std::clamp(std::ceil((high - low) / step), 1.0, 2000.0));
                step = (high - low) / n;
                double a = low, b = high;
                if (last)
                    for (int i = n - 1; i > 0; --i)
                    {
                        const double t = low + i * step;
                        if (below(t))
                        {
                            a = t;
                            break;
                        }
                        b = t;
                    }
                else
                    for (int i = 1; i < n; ++i)
                    {
                        const double t = low + i * step;
                        if (!below(t))
                        {
                            b = t;
                            break;
                        }
                        a = t;
                    }
                for (int i = 0; i < 60 && b - a > 1e-9 * (high - low); ++i)
                    (below((a + b) / 2) ? a : b) = (a + b) / 2;
                return last ? a : b;
            }

            // How long after the victim has settled noise that counts can go on,
            // and how long before it starts.
            double after() const
            {
                double t = to_;
                for (const SwitchingAggressor &a : aggressors_)
                    if (!a.pulse->times.empty())
                        t = std::max(t, to_ - a.pulse->peak_time + a.pulse->times.back());
                return t;
            }
            double before() const
            {
                double t = 0;
                for (const SwitchingAggressor &a : aggressors_)
                    t = std::min(t, from_ - a.pulse->peak_time);
                return t;
            }
            // Fine enough for the narrowest pulse and for the victim's edge.
            double step() const
            {
                double s = infinity;
                for (const SwitchingAggressor &a : aggressors_)
                    if (a.pulse->peak > 0)
                        s = std::min(s, a.pulse->width() / 8);
                return s;
            }

        private:
            std::span<const SwitchingAggressor> aggressors_;
            delaycalc::RampResponse wire_;
            std::vector<std::size_t> places_; // per aggressor: where its pulse was read last
            double sign_, from_, to_;
        };
    }

    Delta crosstalk_delta(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late)
    {
        Delta out;
        out.starts.assign(aggressors.size(), never);
        double highest = 0;
        for (const SwitchingAggressor &a : aggressors)
            highest += a.windows.empty() ? 0 : a.swing * a.pulse->peak;
        if (!(highest > 0))
            return out;
        Composite c(victim, aggressors, late);
        const double threshold = victim.at.delay, quiet = c.crossing(threshold);
        const double low = c.before(), step = c.step();
        double high = c.after();
        // Where the quiet victim has long settled, mostly there already.
        if (const double done = std::max(victim.at.upper, 1 - settled_fraction / 2); !(c.quiet(high) > done + 1e-6))
            high = std::max(high, c.crossing(done));

        // At a crossing the aggressors' noise only counts at that one time, so
        // each may be placed on its own: the threshold can be crossed at t
        // exactly when the most noise they can make there reaches it.
        double worst;
        const double bound = late ? threshold + highest : threshold - highest;
        const double reached = bound > 0 && bound < 1 ? c.crossing(bound) : late ? high : low;
        if (bound > 0 && bound < 1 && c.most(reached) >= highest * (1 - 1e-12))
            worst = reached; // every peak there at once
        else if (late)
            worst = Composite::boundary([&](double t) { return c.quiet(t) - c.most(t) <= threshold; }, quiet, std::max(quiet, std::min(reached, high)),
                                        step, true);
        else
            worst = Composite::boundary([&](double t) { return c.quiet(t) + c.most(t) < threshold; }, std::min(quiet, std::max(reached, low)), quiet,
                                        step, false);
        for (std::size_t i = 0; i < aggressors.size(); ++i)
            out.starts[i] = c.most(i, worst).start;
        if (std::ranges::none_of(out.starts, [](double s) { return s == s; }))
            return out;
        out.delay = late ? std::max(0.0, worst - quiet) : std::min(0.0, worst - quiet);

        // The slew of the waveform that gives that.
        const auto crossing = [&](double fraction)
        {
            const auto below = [&](double t) { return c.below(t, out.starts, fraction); };
            return Composite::boundary(below, low, high, step, late);
        };
        const double measured = (crossing(victim.at.upper) - crossing(victim.at.lower)) / (victim.at.upper - victim.at.lower);
        const double before = (c.crossing(victim.at.upper) - c.crossing(victim.at.lower)) / (victim.at.upper - victim.at.lower);
        out.slew = late ? std::max(0.0, measured - before) : std::clamp(measured - before, -before, 0.0);
        return out;
    }
}
