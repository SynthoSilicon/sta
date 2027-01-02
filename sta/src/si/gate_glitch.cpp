#include "si/gate_glitch.hpp"

#include <algorithm>
#include <cmath>

namespace sta::si
{
    namespace
    {
        using Stage = le::liberty::CompiledCcsnStage;
        using Kind = le::LibertyTableKind;

        // The most either voltage changes in a step, a part of the supply.
        constexpr double resolution = 0.02;
        // The output is back at its level below this part of the supply.
        constexpr double settled = 0.002;
        constexpr int most_steps = 20000;

        double current(const le::liberty::CompiledTable &table, double in, double out) { return table.lookup({.input_voltage = in, .output_voltage = out}); }

        // A stage as it is worked with, or nothing when its data can't be used.
        struct Gate
        {
            const Stage *stage;
            const le::liberty::CompiledTable *current;

            static std::optional<Gate> of(const Stage &stage, const Rails &rails)
            {
                Gate out{&stage, stage.table(Kind::DC_CURRENT)};
                if (stage.is_pass_gate || stage.stage_type != le::LibertyCcsnStageType::BOTH || !out.current || out.current->dimensions() != 2)
                    return std::nullopt;
                double most = 0;
                for (const double in : {rails.low, rails.high})
                    for (const double at : {rails.low, rails.high})
                        most = std::max(most, std::abs(si::current(*out.current, in, at)));
                // With its input at a rail its output stays at one: otherwise the table is of
                // another voltage, or no gate's.
                for (const bool high : {false, true})
                {
                    const double level = high != stage.is_inverting ? rails.high : rails.low;
                    if (!(std::abs(si::current(*out.current, high ? rails.high : rails.low, level)) <= 0.02 * most))
                        return std::nullopt;
                }
                if (!(most > 0) || !out.waves(true) || !out.waves(false))
                    return std::nullopt;
                return out;
            }
            // Whether the output is high for this input.
            bool output(bool in) const { return in != stage->is_inverting; }
            double miller(bool rises) const { return (rises ? stage->miller_cap_rise : stage->miller_cap_fall).value_or(0.0); }
            const le::liberty::CompiledTable *waves(bool rises) const
            {
                const le::liberty::CompiledTable *table = stage->table(rises ? Kind::OUTPUT_VOLTAGE_RISE : Kind::OUTPUT_VOLTAGE_FALL);
                return table && table->is_ccs() && !table->axis(0).empty() && !table->axis(1).empty() && table->variable(1) == le::LibertyTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE ? table : nullptr;
            }
            // The load inside the cell that a first stage drives: the least its waveforms are of.
            double inner_load(bool rises) const { return waves(rises)->axis(1).front(); }

            // The output's own capacitance: the charge its current brings during a waveform, over how
            // far that takes it, less the load and what couples to the input.
            double own(bool rises, const Rails &rails) const
            {
                const le::liberty::CompiledTable &table = *waves(rises);
                const bool from = rises == stage->is_inverting; // the input's level before
                double sum = 0;
                int count = 0;
                for (std::size_t i = 0; i < table.axis(0).size(); ++i)
                    for (std::size_t j = 0; j < table.axis(1).size(); ++j)
                    {
                        const le::liberty::CcsVector wave = table.vector(i, j);
                        if (wave.voltages.size() < 2 || wave.voltages.size() != wave.times.size())
                            continue;
                        const double ramp = table.axis(0)[i], load = table.axis(1)[j];
                        const auto in = [&](double t)
                        {
                            const double part = ramp > 0 ? std::clamp(t / ramp, 0.0, 1.0) : 1.0;
                            return rails.low + rails.swing() * (from ? 1 - part : part);
                        };
                        double charge = 0;
                        constexpr int pieces = 16;
                        for (std::size_t k = 1; k < wave.times.size(); ++k)
                        {
                            const double begin = wave.times[k - 1], step = (wave.times[k] - begin) / pieces;
                            const double v = wave.voltages[k - 1], change = (wave.voltages[k] - v) / pieces;
                            for (int p = 0; p < pieces; ++p)
                                charge += step * si::current(*current, in(begin + (p + 0.5) * step), v + (p + 0.5) * change);
                        }
                        const double moved = wave.voltages.back() - wave.voltages.front();
                        const double coupled = miller(rises) * (in(wave.times.back()) - in(wave.times.front()));
                        if (moved == 0)
                            continue;
                        sum += (charge + coupled) / moved - load - miller(rises);
                        ++count;
                    }
                return count ? std::max(0.0, sum / count) : 0.0;
            }

            // The output's glitch, towards its other level. Nothing when it doesn't settle.
            std::optional<GlitchWave> response(const GlitchWave &in, bool held_high, const Rails &rails, double load) const
            {
                const bool high = output(held_high), rises = !high;
                const double coupled = miller(rises), total = own(rises, rails) + load + coupled;
                if (!(total > 0) || in.size() < 2)
                    return std::nullopt;
                const double level_in = held_high ? rails.high : rails.low, sign_in = held_high ? -1 : 1;
                const double level = high ? rails.high : rails.low, sign = high ? -1 : 1;
                const double most = resolution * rails.swing(), small = most / 4;
                GlitchWave out{{in.front().first, 0.0}};
                double v = level;
                int steps = 0;
                // Straight pieces of the input, then its level until the output is back.
                for (std::size_t k = 1; k <= in.size(); ++k)
                {
                    const bool after = k == in.size();
                    double t = in[k - 1].first;
                    const double end = after ? HUGE_VAL : in[k].first;
                    if (!(end > t))
                        continue;
                    const double from = after ? level_in : level_in + sign_in * in[k - 1].second;
                    const double slope = after ? 0 : sign_in * (in[k].second - in[k - 1].second) / (end - t);
                    const double begin = t;
                    while (t < end)
                    {
                        if (after && std::abs(v - level) <= settled * rails.swing())
                            break;
                        if (++steps > most_steps)
                            return std::nullopt;
                        const auto pushed = [&](double at_time, double at_volts) { return (si::current(*current, from + slope * (at_time - begin), at_volts) + coupled * slope) / total; };
                        const double now = std::abs(pushed(t, v));
                        double h = end - t;
                        if (slope != 0)
                            h = std::min(h, most / std::abs(slope));
                        if (now > 0)
                            h = std::min(h, most / now);
                        if (!std::isfinite(h))
                            return std::nullopt;
                        // Midway in time, and implicit in the output's voltage as far as the current is linear there.
                        const double middle = t + h / 2, f = pushed(middle, v);
                        const double bend = std::min(0.0, (pushed(middle, v + small) - pushed(middle, v - small)) / (2 * small));
                        v += h * f / (1 - h / 2 * bend);
                        t = h == end - t ? end : t + h;
                        out.emplace_back(t, sign * (v - level));
                    }
                }
                out.back().second = 0;
                out = thinned(out, settled / 2 * rails.swing());
                const double peak = glitch_shape(out).peak_time;
                for (auto &[t, volts] : out)
                    t -= peak;
                return out;
            }
        };
    }

    std::optional<GateGlitches> through_arc(const le::liberty::CompiledArc &arc, const GlitchWave &in, bool held_high, const Rails &rails,
                                            const std::function<double(bool inverted)> &load)
    {
        using K = le::LibertyCcsnStageKind;
        if (!(rails.swing() > 0))
            return std::nullopt;
        std::vector<Gate> first, last;
        for (const Stage &stage : arc.ccsn_stages)
        {
            if (!stage.is_needed)
                continue;
            const auto gate = Gate::of(stage, rails);
            if (!gate || (stage.kind != K::FIRST_STAGE && stage.kind != K::LAST_STAGE))
                return std::nullopt;
            (stage.kind == K::FIRST_STAGE ? first : last).push_back(*gate);
        }
        if (first.empty())
            return std::nullopt;
        GateGlitches out;
        const auto add = [&](const std::optional<GlitchWave> &wave, bool inverted)
        {
            const auto sense = arc.timing_sense;
            if (!wave || sense == (inverted ? le::LibertyTimingSense::POSITIVE_UNATE : le::LibertyTimingSense::NEGATIVE_UNATE))
                return false;
            out[inverted] = out[inverted] ? envelope(*out[inverted], *wave) : *wave;
            return true;
        };
        for (const Gate &one : first)
        {
            const bool middle = one.output(held_high);
            const auto wave = one.response(in, held_high, rails, last.empty() ? load(one.stage->is_inverting) : one.inner_load(!middle));
            if (!wave)
                return std::nullopt;
            if (last.empty() && !add(wave, one.stage->is_inverting))
                return std::nullopt;
            for (const Gate &other : last)
                if (const bool inverted = one.stage->is_inverting != other.stage->is_inverting; !add(other.response(*wave, middle, rails, load(inverted)), inverted))
                    return std::nullopt;
        }
        return out;
    }
}
