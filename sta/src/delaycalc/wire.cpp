#include "delaycalc/wire.hpp"

#include <algorithm>
#include <cmath>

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
                out.volts += rising_[i] * std::expm1(-t / model_.tau[i]);
            return out;
        }
        out.volts = 1;
        for (int i = 0; i < model_.poles; ++i)
        {
            out.settling[i] = std::exp(-(t - ramp_) / model_.tau[i]);
            out.volts -= settling_[i] * out.settling[i];
        }
        return out;
    }

    double RampResponse::slope(double t, const Sample &at) const
    {
        // The step response, at t less at t - ramp, over the ramp.
        double s = t < ramp_ ? 1 : 0;
        for (int i = 0; i < model_.poles; ++i)
            if (ramp_ > 0)
                s -= model_.k[i] * (std::exp(-t / model_.tau[i]) - at.settling[i]);
            else
                s += model_.k[i] / model_.tau[i] * at.settling[i];
        return ramp_ > 0 ? s / ramp_ : s;
    }

    double RampResponse::crossing(double fraction) const
    {
        const double driver = fraction * ramp_;
        if (model_.poles == 0)
            return driver;
        // The load never leads the driver, and always gets there.
        double low = driver, high = driver + model_.tau[0];
        Sample at = sample(high);
        while (at.volts < fraction)
        {
            low = high;
            high += high - driver;
            at = sample(high);
        }
        // Newton, bisecting when a step leaves the bracket.
        const double tolerance = 1e-12 * (ramp_ + model_.tau[0]);
        double t = high;
        for (int i = 0; i < 100 && high - low > tolerance; ++i)
        {
            const double error = at.volts - fraction;
            (error < 0 ? low : high) = t;
            const double next = t - error / slope(t, at);
            const double to = next > low && next < high ? next : (low + high) / 2;
            if (std::abs(to - t) <= tolerance)
                return to;
            t = to;
            at = sample(t);
        }
        return t;
    }

    WireTiming wire_timing(const WireModel &model, double ramp, double driver_fraction, const LoadFractions &load)
    {
        if (model.fit == WireFit::none)
            return {.delay = (load.delay - driver_fraction) * ramp, .slew = ramp};
        const RampResponse at(model, ramp);
        return {.delay = at.crossing(load.delay) - driver_fraction * ramp,
                .slew = (at.crossing(load.upper) - at.crossing(load.lower)) / (load.upper - load.lower)};
    }
}
