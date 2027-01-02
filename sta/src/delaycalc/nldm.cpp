#include "delaycalc/nldm.hpp"

#include <algorithm>

namespace sta::delaycalc
{
    Thresholds Thresholds::of(const le::liberty::CompiledLibrary *library)
    {
        Thresholds t;
        if (!library)
        {
            t.derive();
            return t;
        }
        const le::LibertyLibraryData &d = library->data();
        auto pct = [](double v, double fallback) { return v > 0 && v < 100 ? v / 100.0 : fallback; };
        t.input[rise] = pct(d.input_threshold_pct_rise, 0.5);
        t.input[fall] = pct(d.input_threshold_pct_fall, 0.5);
        t.output[rise] = pct(d.output_threshold_pct_rise, 0.5);
        t.output[fall] = pct(d.output_threshold_pct_fall, 0.5);
        t.lower[rise] = pct(d.slew_lower_threshold_pct_rise, 0.2);
        t.lower[fall] = pct(d.slew_lower_threshold_pct_fall, 0.2);
        t.upper[rise] = pct(d.slew_upper_threshold_pct_rise, 0.8);
        t.upper[fall] = pct(d.slew_upper_threshold_pct_fall, 0.8);
        for (int rf : {rise, fall})
            if (t.upper[rf] <= t.lower[rf])
            {
                t.lower[rf] = 0.2;
                t.upper[rf] = 0.8;
            }
        t.derate = d.slew_derate_from_library > 0 ? d.slew_derate_from_library : 1.0;
        t.derive();
        return t;
    }

    double table_argument(le::LibertyTableVariable variable, const le::liberty::TableArgs &args)
    {
        using V = le::LibertyTableVariable;
        switch (variable)
        {
        case V::INPUT_NET_TRANSITION:
        case V::INPUT_TRANSITION_TIME:
            return args.input_transition;
        case V::TOTAL_OUTPUT_NET_CAPACITANCE:
            return args.output_load;
        case V::RELATED_PIN_TRANSITION:
            return args.related_transition;
        case V::CONSTRAINED_PIN_TRANSITION:
            return args.constrained_transition;
        case V::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE:
            return args.related_output_load;
        default:
            return 0.0;
        }
    }

    bool alike(const Thresholds &a, const Thresholds &b)
    {
        const auto same = [](double x, double y) { return std::abs(x - y) < 1e-9; };
        for (const int rf : {rise, fall})
            if (!same(a.input[rf], b.input[rf]) || !same(a.output[rf], b.output[rf]) || !same(a.lower[rf], b.lower[rf]) || !same(a.upper[rf], b.upper[rf]))
                return false;
        return same(a.derate, b.derate);
    }

    std::vector<double> both_axes(std::span<const double> a, std::span<const double> b)
    {
        std::vector<double> all(a.begin(), a.end());
        if (a.size() < 2 && b.size() >= 2)
            all.clear();
        if (b.size() >= 2 || all.empty())
            all.insert(all.end(), b.begin(), b.end());
        std::ranges::sort(all);
        std::vector<double> out;
        const double least = all.empty() ? 0 : (all.back() - all.front()) * 1e-6;
        for (const double x : all)
            if (out.empty() || x - out.back() > least)
                out.push_back(x);
        return out;
    }

    Lookup lookup(const le::liberty::CompiledTable &table, const le::liberty::TableArgs &args)
    {
        Lookup out{table.lookup(args), 0.0};
        for (std::size_t i = 0; i < table.dimensions() && i < 3; ++i)
        {
            const auto axis = table.axis(i);
            if (axis.size() < 2)
                continue;
            const double first = axis.front(), last = axis.back(), span = last - first;
            if (span <= 0)
                continue;
            const double x = table_argument(table.variable(i), args);
            out.beyond = std::max({out.beyond, (first - x) / span, (x - last) / span});
        }
        return out;
    }

    bool is_three_state(le::LibertyTimingType type)
    {
        using T = le::LibertyTimingType;
        switch (type)
        {
        case T::THREE_STATE_ENABLE:
        case T::THREE_STATE_DISABLE:
        case T::THREE_STATE_ENABLE_RISE:
        case T::THREE_STATE_ENABLE_FALL:
        case T::THREE_STATE_DISABLE_RISE:
        case T::THREE_STATE_DISABLE_FALL:
            return true;
        default:
            return false;
        }
    }

    Transitions transitions(const le::liberty::CompiledArc &arc)
    {
        using T = le::LibertyTimingType;
        using S = le::LibertyTimingSense;
        bool in[2] = {true, true}, out[2] = {true, true};
        switch (arc.timing_type)
        {
        case T::RISING_EDGE:
            in[fall] = false;
            break;
        case T::FALLING_EDGE:
            in[rise] = false;
            break;
        case T::COMBINATIONAL_RISE:
        case T::THREE_STATE_ENABLE_RISE:
        case T::THREE_STATE_DISABLE_RISE:
        case T::PRESET:
            out[fall] = false;
            break;
        case T::COMBINATIONAL_FALL:
        case T::THREE_STATE_ENABLE_FALL:
        case T::THREE_STATE_DISABLE_FALL:
        case T::CLEAR:
            out[rise] = false;
            break;
        default:
            break;
        }
        out[rise] = out[rise] && arc.table(le::LibertyTableKind::CELL_RISE);
        out[fall] = out[fall] && arc.table(le::LibertyTableKind::CELL_FALL);
        // An enable's (or disable's) sense says which of its transitions does it; the
        // output then goes either way, as the data says.
        const bool three_state = is_three_state(arc.timing_type);
        if (three_state && arc.timing_sense == S::POSITIVE_UNATE)
            in[fall] = false;
        else if (three_state && arc.timing_sense == S::NEGATIVE_UNATE)
            in[rise] = false;
        // An edge-triggered arc's output follows the clock edge whatever its
        // sense; otherwise the sense pairs the transitions.
        const bool either = three_state || arc.timing_type == T::RISING_EDGE || arc.timing_type == T::FALLING_EDGE;
        Transitions t;
        for (int i : {rise, fall})
            for (int o : {rise, fall})
            {
                bool paired = true;
                if (!either && arc.timing_sense == S::POSITIVE_UNATE)
                    paired = i == o;
                else if (!either && arc.timing_sense == S::NEGATIVE_UNATE)
                    paired = i != o;
                t.has[i][o] = in[i] && out[o] && paired;
            }
        return t;
    }

    std::optional<ArcDelay> arc_delay(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int in_rf, int out_rf,
                                      double in_slew, double load)
    {
        const le::liberty::CompiledTable *delay = arc.table(out_rf == rise ? le::LibertyTableKind::CELL_RISE : le::LibertyTableKind::CELL_FALL);
        if (!delay)
            return std::nullopt;
        le::liberty::TableArgs args;
        args.input_transition = thresholds.to_table(in_slew, in_rf);
        args.output_load = load;
        const Lookup d = lookup(*delay, args);
        ArcDelay out{d.value, 0.0, d.beyond};
        if (const le::liberty::CompiledTable *slew =
                arc.table(out_rf == rise ? le::LibertyTableKind::RISE_TRANSITION : le::LibertyTableKind::FALL_TRANSITION))
        {
            const Lookup s = lookup(*slew, args);
            out.slew = std::max(0.0, thresholds.to_canonical(s.value, out_rf));
            out.beyond = std::max(out.beyond, s.beyond);
        }
        return out;
    }
}
