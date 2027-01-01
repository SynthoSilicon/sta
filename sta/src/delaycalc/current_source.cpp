#include "delaycalc/current_source.hpp"

#include <algorithm>
#include <cmath>

namespace sta::delaycalc
{
    namespace
    {
        // Where x is on an axis: between low and low + 1, or outside its ends.
        struct Place
        {
            std::size_t low = 0, high = 0;
            double share = 0; // of high
        };
        Place place(const std::vector<double> &axis, double x)
        {
            if (axis.size() < 2)
                return {};
            const auto above = static_cast<std::size_t>(std::ranges::upper_bound(axis, x) - axis.begin());
            const std::size_t high = std::clamp<std::size_t>(above, 1, axis.size() - 1);
            return {high - 1, high, (x - axis[high - 1]) / (axis[high] - axis[high - 1])};
        }

        double outside(const std::vector<double> &axis, double x)
        {
            return axis.size() < 2 ? 0.0 : std::max({0.0, (axis.front() - x) / (axis.back() - axis.front()), (x - axis.back()) / (axis.back() - axis.front())});
        }

        // When the current has given each fraction of its charge for good: the
        // input can push some back through the cell first.
        std::optional<WaveTimes> charge_times(const le::liberty::CcsVector &v, int out_rf)
        {
            const std::size_t n = v.times.size();
            if (n < 2 || v.currents.size() != n || !std::ranges::is_sorted(v.times))
                return std::nullopt;
            std::vector<double> charge(n, 0.0);
            for (std::size_t i = 1; i < n; ++i)
                charge[i] = charge[i - 1] + (v.currents[i - 1] + v.currents[i]) / 2 * (v.times[i] - v.times[i - 1]);
            const double all = charge.back();
            if (!(out_rf == rise ? all > 0 : all < 0) || !std::isfinite(all) || !std::isfinite(v.reference_time))
                return std::nullopt;
            WaveTimes out;
            for (std::size_t k = 0; k < wave_points; ++k)
            {
                // The last sample with less than that: nothing before the first, for 0.
                const double part = wave_fractions[k];
                std::size_t i = n - 1;
                while (i > 0 && !(charge[i] / all < part || (k == 0 && charge[i] / all <= 0)))
                    --i;
                double time = v.times[i];
                if (k > 0 && i + 1 < n)
                {
                    // The current is straight between samples: with `share` of
                    // the way to the next one done, the charge is a·share + (b - a)·share²/2 more.
                    const double width = v.times[i + 1] - v.times[i];
                    const double a = v.currents[i] / all * width, b = v.currents[i + 1] / all * width, needed = part - charge[i] / all;
                    const double root = std::sqrt(std::max(0.0, a * a + 2 * (b - a) * needed));
                    time += width * (a + root > 0 ? std::clamp(2 * needed / (a + root), 0.0, 1.0) : 1.0);
                }
                out[k] = time - v.reference_time;
            }
            return out;
        }

        // Where the load takes its charge from.
        double far_tau(const parasitics::PiModel &load) { return load.r * load.c_far; }
        bool resistive(const parasitics::PiModel &load) { return far_tau(load) > 0; }
    }

    std::optional<CurrentTable> CurrentTable::of(const le::liberty::CompiledTable &table, int out_rf)
    {
        using V = le::LibertyTableVariable;
        const auto is_slew = [](V v) { return v == V::INPUT_NET_TRANSITION || v == V::INPUT_TRANSITION_TIME; };
        const bool swapped = table.variable(0) == V::TOTAL_OUTPUT_NET_CAPACITANCE;
        if (!table.is_ccs() || !is_slew(table.variable(swapped ? 1 : 0)) || table.variable(swapped ? 0 : 1) != V::TOTAL_OUTPUT_NET_CAPACITANCE)
            return std::nullopt;
        const auto slews = table.axis(swapped ? 1 : 0), loads = table.axis(swapped ? 0 : 1);
        CurrentTable out;
        out.slews_.assign(slews.begin(), slews.end());
        out.loads_.assign(loads.begin(), loads.end());
        // (Not less, rather than more: also refuses a number that isn't one.)
        for (const auto &axis : {out.slews_, out.loads_})
            if (axis.empty() || std::ranges::adjacent_find(axis, [](double a, double b) { return !(a < b); }) != axis.end())
                return std::nullopt;
        for (std::size_t s = 0; s < slews.size(); ++s)
            for (std::size_t c = 0; c < loads.size(); ++c)
            {
                const auto times = charge_times(swapped ? table.vector(c, s) : table.vector(s, c), out_rf);
                if (!times)
                    return std::nullopt;
                auto &at = out.times_.emplace_back();
                std::ranges::transform(*times, at.begin(), [](double t) { return static_cast<float>(t); });
            }
        return out;
    }

    CurrentTable CurrentTable::combined(const CurrentTable &a, const CurrentTable &b, const std::function<double(double, double)> &time)
    {
        CurrentTable out;
        out.slews_ = both_axes(a.slews_, b.slews_);
        out.loads_ = both_axes(a.loads_, b.loads_);
        for (const double slew : out.slews_)
            for (const double load : out.loads_)
            {
                const WaveTimes x = a.times(slew, load), y = b.times(slew, load);
                auto &at = out.times_.emplace_back();
                for (std::size_t k = 0; k < wave_points; ++k)
                {
                    at[k] = static_cast<float>(time(x[k], y[k]));
                    if (k > 0)
                        at[k] = std::max(at[k], at[k - 1]);
                }
            }
        return out;
    }

    WaveTimes CurrentTable::times(double slew, double load) const
    {
        const Place s = place(slews_, slew), c = place(loads_, load);
        const std::size_t row = loads_.size();
        const auto &a = times_[s.low * row + c.low], &b = times_[s.low * row + c.high], &d = times_[s.high * row + c.low], &e = times_[s.high * row + c.high];
        const double wa = (1 - s.share) * (1 - c.share), wb = (1 - s.share) * c.share, wd = s.share * (1 - c.share), we = s.share * c.share;
        WaveTimes out;
        for (std::size_t k = 0; k < wave_points; ++k)
            out[k] = wa * a[k] + wb * b[k] + wd * d[k] + we * e[k];
        // Past the table's ends they can cross.
        for (std::size_t k = 1; k < wave_points; ++k)
            out[k] = std::max(out[k], out[k - 1]);
        return out;
    }

    double CurrentTable::beyond(double slew, double load) const { return std::max(outside(slews_, slew), outside(loads_, load)); }

    std::shared_ptr<const CurrentTables> CurrentTables::of(const le::liberty::CompiledLibraries &libraries, util::Executor *executor)
    {
        using K = le::LibertyTableKind;
        std::vector<const le::liberty::CompiledArc *> arcs;
        for (const auto &library : libraries.libraries())
            for (const le::liberty::CompiledCell &cell : library->cells())
                for (const le::liberty::CompiledArc &arc : cell.arcs)
                    if (arc.table(K::OUTPUT_CURRENT_RISE) || arc.table(K::OUTPUT_CURRENT_FALL))
                        arcs.push_back(&arc);
        std::vector<std::array<std::optional<CurrentTable>, 2>> made(arcs.size());
        const auto body = [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t i = begin; i < end; ++i)
                for (int rf : {rise, fall})
                    if (const le::liberty::CompiledTable *table = arcs[i]->table(rf == rise ? K::OUTPUT_CURRENT_RISE : K::OUTPUT_CURRENT_FALL))
                        made[i][rf] = CurrentTable::of(*table, rf);
        };
        if (executor)
            executor->parallel_for(arcs.size(), 16, body);
        else
            body(0, arcs.size());
        auto out = std::make_shared<CurrentTables>();
        out->arcs_.reserve(arcs.size());
        for (std::size_t i = 0; i < arcs.size(); ++i)
            if (made[i][rise] || made[i][fall])
                out->arcs_.emplace(arcs[i], std::move(made[i]));
        return out;
    }

    double CurrentTable::Row::time(std::size_t k, double load) const
    {
        const Place c = place(table_.loads_, load);
        return at(k, c.low) * (1 - c.share) + at(k, c.high) * c.share;
    }

    double CurrentTable::Row::load_passing(std::size_t k, double time, double load, double low, double high) const
    {
        for (int step = 0; step < 4; ++step)
        {
            const Place c = place(table_.loads_, load);
            const double slope = c.high == c.low ? 0.0 : (at(k, c.high) - at(k, c.low)) / (table_.loads_[c.high] - table_.loads_[c.low]);
            const double off = time - (at(k, c.low) * (1 - c.share) + at(k, c.high) * c.share);
            if (!(slope > 0) || off == 0)
                break;
            const double next = std::clamp(load + off / slope, low, high);
            const bool same = place(table_.loads_, next).low == c.low;
            load = next;
            if (same)
                break;
        }
        return load;
    }

    CurrentTable::Row::Row(const CurrentTable &table, double slew) : table_(table)
    {
        const Place s = place(table.slews_, slew);
        const std::size_t row = table.loads_.size();
        low_ = &table.times_[s.low * row];
        high_ = &table.times_[s.high * row];
        share_ = s.share;
    }

    namespace
    {
        // How long a driver that gives `current` (F of charge for the whole swing, each
        // second) takes from one fraction to the next, into a load whose far
        // capacitance is at `far`, which it moves on.
        double charge_time(const parasitics::PiModel &load, double from, double to, double current, double &far)
        {
            const double tau = far_tau(load), swing = to - from;
            const double most = load.c_near * swing + load.c_far * std::max(0.0, to - far);
            if (!(current > 0) || !std::isfinite(current))
                return 0;
            if (!resistive(load))
            {
                far = to;
                return most / current;
            }
            // The far voltage bends down with time, so from the longest it could take
            // each of Newton's steps comes nearer from above.
            double time = most / current;
            for (int step = 0; step < 20; ++step)
            {
                const double u = time / tau, left = std::exp(-u), settled = -std::expm1(-u);
                const double rate = ((settled / u - left) * swing / u + (from - far) * left) / tau;
                const double error = current * time - load.c_near * swing - load.c_far * (pole_after(far, from, to, time, tau) - far);
                const double slope = current - load.c_far * rate;
                if (!(slope > 0) || !(error > 1e-7 * current * time))
                    break;
                time -= error / slope;
            }
            far = pole_after(far, from, to, time, tau);
            return time;
        }
    }

    LoadedArcDelay arc_delay(const CurrentTable &currents, const Thresholds &th, int in_rf, int out_rf, double in_slew, const parasitics::PiModel &before,
                             const parasitics::PiModel &after, Wave *wave)
    {
        const double slew = th.to_table(in_slew, in_rf);
        const double middle = progress(th.output[out_rf], out_rf), start = slew_start(th, out_rf), end = slew_end(th, out_rf);
        LoadedArcDelay out;
        out.from_currents = true;
        out.ceff_delay = before.total();
        out.ceff_slew = after.total();
        WaveTimes times;
        if (!resistive(before) && !resistive(after) && before.total() == after.total())
            times = currents.times(slew, before.total());
        else
        {
            // One fraction to the next. The library's outputs that are at this voltage at this
            // time give the current: the one with the load that gets there then. That load is
            // between the capacitance in front of the wire and all of it.
            const CurrentTable::Row row(currents, slew);
            const double least = std::min(before.c_near, after.c_near), most = std::max(before.total(), after.total());
            double load = before.total(), far = 0, charge = 0, delay_load = 0;
            const auto lasts = [&](std::size_t k) { return std::max(0.0, row.time(k + 1, load) - row.time(k, load)); };
            if (resistive(before))
                // At the start they are all at the same place: the load that takes the same charge.
                out.converged = settle(load, before.c_near, before.total(), out.iterations_delay,
                                       [&](double c)
                                       {
                                           load = c;
                                           return before.c_near + before.c_far * pole_after(0, 0, wave_fractions[1], lasts(0), far_tau(before)) / wave_fractions[1];
                                       });
            times[0] = row.time(0, load);
            for (std::size_t k = 0; k + 1 < wave_points; ++k)
            {
                const double from = wave_fractions[k], to = wave_fractions[k + 1];
                if (k > 0)
                    load = row.load_passing(k, times[k], load, least, most);
                if (from <= middle)
                    delay_load = load;
                // Past the delay threshold the receivers have switched; in the step that has it, partly.
                const double switched = std::clamp((to - middle) / (to - from), 0.0, 1.0);
                const auto mixed = [&](double a, double b) { return switched <= 0 ? a : switched >= 1 ? b : a + (b - a) * switched; };
                const parasitics::PiModel pi{.c_near = mixed(before.c_near, after.c_near), .r = mixed(before.r, after.r), .c_far = mixed(before.c_far, after.c_far)};
                const double current = load * (to - from) / lasts(k), time = load > 0 ? charge_time(pi, from, to, current, far) : lasts(k);
                times[k + 1] = times[k] + time;
                charge += current * time * std::clamp((std::min(end, to) - std::max(middle, from)) / (to - from), 0.0, 1.0);
            }
            out.ceff_delay = delay_load;
            if (end > middle && std::isfinite(charge))
                out.ceff_slew = charge / (end - middle);
        }
        const double passed = time_at(times, middle);
        out.delay = passed;
        out.slew = (time_at(times, end) - time_at(times, start)) / (end - start);
        out.beyond = std::max(currents.beyond(slew, out.ceff_delay), currents.beyond(slew, out.ceff_slew));
        if (wave)
        {
            wave->given = true;
            for (std::size_t k = 0; k < wave_points; ++k)
                wave->at[k] = static_cast<float>(times[k] - passed);
        }
        return out;
    }

    parasitics::PiModel with_more(const parasitics::PiModel &load, const parasitics::Admittance &more)
    {
        if (!resistive(load))
            return {.c_near = std::max(0.0, load.total() + more.y1)};
        const double y2 = -load.r * load.c_far * load.c_far;
        return parasitics::pi_model({.y1 = std::max(0.0, load.total() + more.y1), .y2 = y2 + more.y2, .y3 = -y2 * load.r * load.c_far + more.y3});
    }
}
