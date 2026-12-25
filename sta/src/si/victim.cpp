#include "si/victim.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <utility>

namespace sta::si
{
    using parasitics::Topology;

    double Pulse::at(double t) const
    {
        std::size_t place = 0;
        return at(t, place);
    }

    double Pulse::at(double t, std::size_t &place) const
    {
        if (times.empty() || !(t >= times.front() && t < times.back()))
            return 0;
        // The first sample after t: the one of the last time, or beside it, mostly.
        std::size_t i = std::clamp<std::size_t>(place, 1, times.size() - 1);
        if (t >= times[i])
            ++i; // t is before the last
        else if (t < times[i - 1])
            --i; // and not before the first
        if (t < times[i - 1] || t >= times[i])
            i = static_cast<std::size_t>(std::ranges::upper_bound(times, t) - times.begin());
        place = i;
        return volts[i - 1] + (volts[i] - volts[i - 1]) * (t - times[i - 1]) / (times[i] - times[i - 1]);
    }

    double Pulse::width() const
    {
        if (!(peak > 0))
            return 0;
        const double half = peak / 2;
        const auto above = [&](double v) { return v >= half; };
        const std::size_t first = static_cast<std::size_t>(std::ranges::find_if(volts, above) - volts.begin());
        std::size_t last = volts.size() - 1;
        while (!above(volts[last]))
            --last;
        const auto crossing = [&](std::size_t i, std::size_t j)
        { return times[i] + (times[j] - times[i]) * (half - volts[i]) / (volts[j] - volts[i]); };
        return crossing(last, last + 1) - crossing(first - 1, first);
    }

    LumpedPulse lumped_pulse(double ohms, double coupling, double other, double ramp)
    {
        const double tau = ohms * (coupling + other);
        if (!(tau > 0) || !(coupling > 0))
            return {.peak = 0, .peak_time = ramp, .width = 0};
        const double u = ramp / tau;
        // The share of its final height an endless ramp's noise reaches by the end of this one.
        const double reached = -std::expm1(-u);
        const double peak = u > 1e-12 ? ohms * coupling / ramp * reached : coupling / (coupling + other);
        const double half_up = -tau * std::log1p(-reached / 2);
        return {.peak = peak, .peak_time = ramp, .width = ramp + tau * std::numbers::ln2 - half_up};
    }

    Result<VictimSolver> VictimSolver::of(const Victim &victim, const SolverOptions &options)
    {
        auto topology = Topology::of(victim.node_count, victim.resistors, victim.driver);
        if (!topology)
            return std::unexpected(topology.error());
        if (auto ok = parasitics::check_caps(victim.node_count, victim.caps); !ok)
            return std::unexpected(ok.error());
        if (!std::isfinite(victim.driver_ohms) || victim.driver_ohms < 0)
            return fail("STA-PAR-001", std::format("the driver's resistance {} isn't a non-negative number", victim.driver_ohms));
        return VictimSolver(victim, options, std::move(*topology));
    }

    VictimSolver::VictimSolver(const Victim &victim, const SolverOptions &options, Topology topology)
        : options_(options), topology_(std::move(topology)), elimination_(topology_), node_caps_(victim.caps.begin(), victim.caps.end()),
          caps_(topology_.count),
          driver_siemens_(victim.driver_ohms > 0 ? 1 / victim.driver_ohms : std::numeric_limits<double>::infinity())
    {
        const std::vector<double> lumped = topology_.lump(victim.caps);
        for (std::size_t i = 0; i < lumped.size(); ++i)
            caps_[elimination_.places()[i]] = lumped[i];
        // G·m = C gives every node's Elmore delay.
        std::vector<double> ground(topology_.count, 0.0), elmore = caps_;
        ground[elimination_.places()[topology_.driver]] = driver_siemens_;
        parasitics::Elimination::Factor factor(elimination_);
        factor.set(ground);
        factor.solve(elmore);
        slowest_ = std::ranges::max(elmore);
    }

    Result<std::vector<Pulse>> VictimSolver::noise(std::span<const Injection> aggressor, double ramp,
                                                   std::span<const std::uint32_t> receivers) const
    {
        const std::size_t nodes = topology_.node.size();
        if (!std::isfinite(ramp) || ramp < 0)
            return fail("STA-SI-001", std::format("an aggressor's transition of {} s isn't a non-negative number", ramp));
        std::vector<std::uint32_t> at(receivers.size());
        for (std::size_t i = 0; i < receivers.size(); ++i)
        {
            if (receivers[i] >= nodes || topology_.node[receivers[i]] == Topology::none)
                return fail("STA-SI-001", std::format("the victim's driver doesn't reach node {} of its {}", receivers[i], nodes));
            at[i] = elimination_.places()[topology_.node[receivers[i]]];
        }
        std::vector<double> injected(topology_.count, 0.0);
        bool any = false;
        for (const Injection &c : aggressor)
        {
            if (c.node >= nodes)
                return fail("STA-SI-001", std::format("a coupling is on node {} of a victim with {}", c.node, nodes));
            if (!std::isfinite(c.farads) || c.farads < 0 || c.farads > node_caps_[c.node] * (1 + 1e-9))
                return fail("STA-SI-001", std::format("a coupling of {} F is on a node with {} F in all", c.farads, node_caps_[c.node]));
            const std::uint32_t node = topology_.node[c.node];
            // An ideal driver takes what is injected at its own node.
            if (node == Topology::none || (node == topology_.driver && std::isinf(driver_siemens_)))
                continue;
            injected[elimination_.places()[node]] += c.farads;
            any = any || c.farads > 0;
        }

        std::vector<Pulse> out(receivers.size());
        if (!any || !(slowest_ > 0) || receivers.empty())
            return out;
        // A step is a ramp much shorter than the network answers in.
        ramp = std::max(ramp, 1e-4 * slowest_);
        for (double &c : injected)
            c /= ramp;

        // Two-stage diagonally implicit Runge-Kutta (Alexander, 1977): second
        // order, and as damped as backward Euler where a node is much faster than the step.
        // Both stages solve with the same matrix.
        constexpr double gamma = 1 - 1 / std::numbers::sqrt2;
        constexpr double ahead = (1 - gamma) / gamma;
        const std::size_t n = topology_.count;
        parasitics::Elimination::Factor factor(elimination_);
        const std::uint32_t driver = elimination_.places()[topology_.driver];
        std::vector<double> held(n), ground(n), v(n, 0.0), stage(n);
        constexpr std::size_t usual = 100; // steps
        std::vector<double> times;
        times.reserve(usual);
        times.push_back(0);
        std::vector<std::vector<double>> volts(receivers.size());
        for (std::vector<double> &samples : volts)
        {
            samples.reserve(usual);
            samples.push_back(0);
        }
        std::vector<double> peaks(receivers.size(), 0.0);
        double highest = 0, now = 0; // over every node: ever, and at this step
        // `held`: each node's capacitance as a conductance, C/(gamma·h).
        const auto set_step = [&](double h)
        {
            for (std::size_t i = 0; i < n; ++i)
                held[i] = caps_[i] / (gamma * h);
            ground = held;
            ground[driver] += driver_siemens_;
            factor.set(ground);
        };
        const auto step = [&](double t, double ramping)
        {
            for (std::size_t i = 0; i < n; ++i)
                stage[i] = held[i] * v[i] + ramping * injected[i];
            factor.solve(stage, [&](std::size_t i, double at_stage) { v[i] = held[i] * (v[i] + ahead * (at_stage - v[i])) + ramping * injected[i]; });
            double top = -std::numeric_limits<double>::infinity();
            factor.solve(v, [&](std::size_t, double volt) { top = std::max(top, volt); });
            now = top;
            highest = std::max(highest, now);
            times.push_back(t);
            for (std::size_t r = 0; r < at.size(); ++r)
            {
                volts[r].push_back(std::max(0.0, v[at[r]]));
                peaks[r] = std::max(peaks[r], v[at[r]]);
            }
        };

        // Long enough for its time to differ from the corner's.
        const double first = options_.first_step * std::clamp(slowest_, 1e-9 * ramp, ramp);
        for (const bool ramping : {true, false})
        {
            const double corner = ramping ? 0 : ramp;
            double h = 0, since = 0;
            // Once nothing is injected no node rises above the highest one, so
            // what is left at a receiver is less than that.
            while (ramping ? since < ramp : now > options_.tail * std::max(std::ranges::min(peaks), 0.01 * highest))
            {
                // The step at least doubles when it changes, so that few are
                // factored; the ramp's end is always on one.
                if (const double wanted = std::max(first, options_.growth * since); h == 0 || wanted >= 2 * h)
                {
                    h = ramping ? (ramp - since) / std::ceil((ramp - since) / wanted) : wanted;
                    set_step(h);
                }
                since = ramping && since + 1.5 * h > ramp ? ramp : since + h;
                step(corner + since, ramping ? 1 : 0);
            }
            if (!ramping)
            {
                times.push_back(corner + since + h);
                for (std::vector<double> &samples : volts)
                    samples.push_back(0.0);
            }
        }
        for (std::size_t r = 0; r < out.size(); ++r)
        {
            out[r].times = times;
            out[r].volts = std::move(volts[r]);
            const auto top = std::ranges::max_element(out[r].volts);
            out[r].peak = *top;
            out[r].peak_time = times[static_cast<std::size_t>(top - out[r].volts.begin())];
        }
        return out;
    }
}
