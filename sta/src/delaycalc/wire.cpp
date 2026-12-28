#include "delaycalc/wire.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sta::delaycalc
{
    std::string_view wire_fit_name(WireFit fit)
    {
        switch (fit)
        {
        case WireFit::none: return "no delay";
        case WireFit::one_pole: return "one pole";
        case WireFit::two_pole: return "two poles";
        case WireFit::two_pole_zero: return "two poles and a zero";
        }
        return "";
    }

    namespace
    {
        // (1 + b·s)/(1 + a1·s + a2·s²) as two poles and their residues, or
        // false when it can't time a load: complex or unstable poles, or a step
        // response that passes 1, which it does when the slower pole's
        // residue is negative. A negative b (the far end of a line) makes it dip
        // below 0 first, then rise for good, so it still crosses every
        // fraction above 0 once.
        bool two_poles(double a1, double a2, double b, WireModel &out)
        {
            const double discriminant = a1 * a1 - 4 * a2;
            // Nearly equal poles have huge cancelling residues.
            if (!(a1 > 0) || !(a2 > 0) || !(discriminant > 1e-10 * a1 * a1))
                return false;
            const double root = std::sqrt(discriminant);
            const double slow = (a1 + root) / 2;
            const double fast = a2 / slow;
            const double k = (slow - b) / (slow - fast);
            if (!(k >= 0))
                return false;
            out.poles = 2;
            out.tau[0] = slow;
            out.tau[1] = fast;
            out.k[0] = k;
            out.k[1] = 1 - k;
            return true;
        }
    }

    WireModel WireModel::elmore(double m1)
    {
        if (!(m1 > 0))
            return {};
        return {.fit = WireFit::one_pole, .poles = 1, .tau = {m1, 0}, .k = {1, 0}};
    }

    WireModel WireModel::of(const WireMoments &m)
    {
        // m1² - m2 is 0 for a single RC: one pole is exact.
        const double a2 = m.m1 * m.m1 - m.m2;
        if (!(m.m1 > 0) || std::abs(a2) <= 1e-9 * m.m1 * m.m1)
            return elmore(m.m1);
        WireModel out;
        // The Padé approximant with the series 1 - m1·s + m2·s² - m3·s³.
        const double a1 = (m.m1 * m.m2 - m.m3) / a2;
        if (two_poles(a1, a1 * m.m1 - m.m2, a1 - m.m1, out))
        {
            out.fit = WireFit::two_pole_zero;
            return out;
        }
        if (two_poles(m.m1, a2, 0, out))
        {
            out.fit = WireFit::two_pole;
            return out;
        }
        return elmore(m.m1);
    }

    double WireModel::response(double t, double ramp) const { return RampResponse(*this, ramp).at(t); }
    double WireModel::crossing(double fraction, double ramp) const { return RampResponse(*this, ramp).crossing(fraction); }

    RampResponse::RampResponse(const WireModel &model, double ramp) : model_(model), ramp_(ramp)
    {
        for (int i = 0; i < model.poles; ++i)
        {
            const double k = model.k[i], tau = model.tau[i];
            // A ramp's settling is a step's, averaged over the ramp.
            settling_[i] = k * (ramp > 0 ? -std::expm1(-ramp / tau) * tau / ramp : 1.0);
            rising_[i] = ramp > 0 ? k * tau / ramp : 0;
            lag_ += k * tau;
        }
    }

    RampResponse::Sample RampResponse::sample(double t) const
    {
        Sample out;
        if (t <= 0)
            return out;
        if (t < ramp_)
        {
            out.volts = t / ramp_;
            for (int i = 0; i < model_.poles; ++i)
            {
                const double x = t / model_.tau[i];
                // (Past 40 time constants it is -1 to the last bit.)
                const double left = x > 40 ? -1.0 : std::expm1(-x);
                out.volts += rising_[i] * left;
                out.slope -= model_.k[i] * left;
                out.bend += model_.k[i] / model_.tau[i] * (1 + left);
            }
            out.slope /= ramp_;
            out.bend /= ramp_;
            return out;
        }
        out.volts = 1;
        for (int i = 0; i < model_.poles; ++i)
        {
            const double left = settling_[i] * std::exp(-(t - ramp_) / model_.tau[i]);
            out.volts -= left;
            out.slope += left / model_.tau[i];
            out.bend -= left / (model_.tau[i] * model_.tau[i]);
        }
        return out;
    }

    double RampResponse::crossing(double fraction) const
    {
        const double driver = fraction * ramp_;
        if (model_.poles == 0)
            return driver;
        const double tolerance = 1e-12 * (ramp_ + model_.tau[0]);
        // The load never leads the driver, and always gets there. From where a
        // settled one crosses, which most wires are, Newton steps with the
        // second derivative counted in.
        constexpr double unknown = std::numeric_limits<double>::infinity();
        double low = driver, high = unknown;
        double t = driver + lag_;
        for (int i = 0; i < 100 && high - low > tolerance; ++i)
        {
            const Sample at = sample(t);
            const double error = at.volts - fraction;
            (error < 0 ? low : high) = t;
            const double step = -error / at.slope;
            const double bent = at.bend / (2 * at.slope) * step * step;
            // What a step leaves is far less than what the second derivative adds
            // to it, unless the ramp ends in between: the second derivative jumps there.
            const bool settled = std::abs(bent) <= tolerance && (t < ramp_) == (t + step < ramp_);
            if (std::abs(step) <= tolerance || (settled && t + step > low && t + step < high))
                return t + step - (settled ? bent : 0);
            double to = t + step - bent;
            if (!(to > low && to < high))
                to = t + step;
            if (!(to > low && to < high))
                to = high == unknown ? low + (low - driver) + model_.tau[0] : (low + high) / 2;
            t = to;
        }
        return t;
    }

    WireTiming wire_timing(const WireModel &model, double ramp, double driver_fraction, const LoadFractions &load)
    {
        if (model.fit == WireFit::none)
            return {.delay = (load.delay - driver_fraction) * ramp, .slew = ramp * load.swing};
        const RampResponse at(model, ramp);
        return {.delay = at.crossing(load.delay) - driver_fraction * ramp,
                .slew = (at.crossing(load.upper) - at.crossing(load.lower)) / (load.upper - load.lower) * load.swing};
    }

    namespace
    {
        // A load behind `model` whose driver has a waveform: straight between
        // its samples, then at 1.
        class WaveResponse
        {
        public:
            WaveResponse(const WireModel &model, const WaveTimes &driver) : model_(model), driver_(driver)
            {
                for (std::size_t k = 1; k < wave_points; ++k)
                    for (int i = 0; i < model.poles; ++i)
                        poles_[k][i] = pole_after(poles_[k - 1][i], wave_fractions[k - 1], wave_fractions[k], driver[k] - driver[k - 1], model.tau[i]);
            }

            double crossing(double fraction) const
            {
                // The samples it is between: the load dips below 0 at most, and
                // then only rises. After the last one there is no end.
                std::size_t from = 0;
                while (from + 1 < wave_points && volts(poles_[from + 1]) < fraction)
                    ++from;
                const bool last = from + 1 == wave_points;
                double low = 0, high = last ? model_.tau[0] : driver_[from + 1] - driver_[from];
                while (last && at(from, high) < fraction)
                {
                    low = high;
                    high *= 2;
                }
                const double tolerance = 1e-12 * (driver_.back() - driver_.front() + model_.tau[0]);
                // Newton, bisecting when a step leaves the bracket.
                double t = high;
                for (int i = 0; i < 100 && high - low > tolerance; ++i)
                {
                    double slope = 0;
                    const double error = at(from, t, &slope) - fraction;
                    (error < 0 ? low : high) = t;
                    const double next = t - error / slope;
                    const double to = next > low && next < high ? next : (low + high) / 2;
                    if (std::abs(to - t) <= tolerance)
                        return driver_[from] + to;
                    t = to;
                }
                return driver_[from] + t;
            }

        private:
            const WireModel &model_;
            const WaveTimes &driver_;
            double poles_[wave_points][2] = {}; // each pole's voltage at each sample

            double volts(const double (&pole)[2]) const { return model_.k[0] * pole[0] + model_.k[1] * pole[1]; }

            // The voltage `t` after a sample, before the next.
            double at(std::size_t from, double t, double *slope = nullptr) const
            {
                const bool last = from + 1 == wave_points;
                const double start = wave_fractions[from], width = last ? 0 : driver_[from + 1] - driver_[from];
                const double driven = last || !(width > 0) ? start : start + (wave_fractions[from + 1] - start) * (t / width);
                double pole[2] = {};
                for (int i = 0; i < model_.poles; ++i)
                {
                    pole[i] = pole_after(poles_[from][i], start, driven, t, model_.tau[i]);
                    if (slope)
                        *slope += model_.k[i] * (driven - pole[i]) / model_.tau[i];
                }
                return volts(pole);
            }
        };
    }

    WireTiming wire_timing(const WireModel &model, const Wave &driver, const LoadFractions &load)
    {
        const WaveTimes times = driver.times();
        if (model.fit == WireFit::none)
            return {.delay = time_at(times, load.delay), .slew = (time_at(times, load.upper) - time_at(times, load.lower)) / (load.upper - load.lower) * load.swing};
        const WaveResponse at(model, times);
        return {.delay = at.crossing(load.delay), .slew = (at.crossing(load.upper) - at.crossing(load.lower)) / (load.upper - load.lower) * load.swing};
    }
}
