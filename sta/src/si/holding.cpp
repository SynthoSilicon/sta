#include "si/holding.hpp"

#include "delaycalc/ceff.hpp"
#include "graph/timing_graph.hpp"
#include "si/saturating_driver.hpp"

#include <algorithm>
#include <cmath>

namespace sta::si
{
    using namespace delaycalc;

    std::string_view holding_source_name(HoldingSource source)
    {
        switch (source)
        {
        case HoldingSource::noise_current: return "CCS noise current";
        case HoldingSource::steady_state: return "steady-state resistance";
        case HoldingSource::transition: return "transition tables";
        }
        return "";
    }

    namespace
    {
        using Stage = le::liberty::CompiledCcsnStage;

        bool held_high(NoiseRegion region) { return region == NoiseRegion::below_high || region == NoiseRegion::above_high; }

        // The larger of the two, 0 being none.
        void raise(double &worst, double ohms)
        {
            if (std::isfinite(ohms) && ohms > worst)
                worst = ohms;
        }

        bool disables(le::LibertyTimingType type)
        {
            using T = le::LibertyTimingType;
            return type == T::THREE_STATE_DISABLE || type == T::THREE_STATE_DISABLE_RISE || type == T::THREE_STATE_DISABLE_FALL;
        }

        // The sharpest input (canonical) that an arc's transition table has.
        double sharpest(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int in_rf, int out_rf)
        {
            using Variable = le::LibertyTableVariable;
            const auto *table = arc.table(out_rf == rise ? le::LibertyTableKind::RISE_TRANSITION : le::LibertyTableKind::FALL_TRANSITION);
            for (std::size_t i = 0; table && i < table->dimensions(); ++i)
                if (const Variable v = table->variable(i); (v == Variable::INPUT_NET_TRANSITION || v == Variable::INPUT_TRANSITION_TIME) && !table->axis(i).empty())
                    return thresholds.to_canonical(table->axis(i).front(), in_rf);
            return 0;
        }

        // A stage's resistance at the rail, or 0 when it gives none there.
        double stage_resistance(const Stage &stage, NoiseRegion region, double low, double high)
        {
            const bool up = held_high(region);
            using Type = le::LibertyCcsnStageType;
            if (stage.stage_type == (up ? Type::PULL_DOWN : Type::PULL_UP))
                return 0;
            const le::liberty::CompiledTable *table = stage.table(le::LibertyTableKind::DC_CURRENT);
            if (!stage.is_needed || !table || !(high > low))
                return 0;
            const double rail = up ? high : low;
            const double step = (high - low) / 10;
            const bool upwards = region == NoiseRegion::above_low || region == NoiseRegion::above_high;
            le::liberty::TableArgs args;
            // The input that puts the output at this rail.
            args.input_voltage = up != stage.is_inverting ? high : low;
            args.output_voltage = rail;
            const double at_rail = table->lookup(args);
            args.output_voltage = upwards ? rail + step : rail - step;
            const double siemens = std::abs(table->lookup(args) - at_rail) / step;
            return siemens > 0 ? 1 / siemens : 0;
        }
    }

    HoldingResistance HoldingResistance::at(double noise) const
    {
        HoldingResistance out = *this;
        if (source == HoldingSource::transition)
        {
            out.ohms *= SaturatingDriver::softened(height) / SaturatingDriver::softened(noise);
            out.height = noise;
        }
        return out;
    }

    std::optional<HoldingResistance> holding_resistance(const le::liberty::CompiledLibrary &library, const le::liberty::CompiledCell &cell, int pin,
                                                        NoiseRegion region, const Thresholds &thresholds, double load)
    {
        if (pin < 0 || static_cast<std::size_t>(pin) >= cell.pins.size())
            return std::nullopt;
        const le::liberty::CompiledPin &out = cell.pins[static_cast<std::size_t>(pin)];
        const double high = cell.rail_voltage(out, true).value_or(library.data().nom_voltage);
        const double low = cell.rail_voltage(out, false).value_or(0.0);
        const auto drives = [&](const le::liberty::CompiledArc &arc) { return arc.to_pin == pin && !graph::is_check(arc.timing_type) && !disables(arc.timing_type); };

        double worst = 0;
        // What drives the pin is its last stage. An arc through one stage has
        // only a first one, which is then the last.
        for (const Stage &stage : out.ccsn_stages)
            if (stage.kind == le::LibertyCcsnStageKind::LAST_STAGE || stage.kind == le::LibertyCcsnStageKind::OUTPUT_CCB)
                raise(worst, stage_resistance(stage, region, low, high));
        for (const le::liberty::CompiledArc &arc : cell.arcs)
        {
            if (!drives(arc))
                continue;
            const bool has_last = std::ranges::any_of(
                arc.ccsn_stages, [](const Stage &s) { return s.kind == le::LibertyCcsnStageKind::LAST_STAGE && s.is_needed; });
            for (const Stage &stage : arc.ccsn_stages)
                if (stage.kind == (has_last ? le::LibertyCcsnStageKind::LAST_STAGE : le::LibertyCcsnStageKind::FIRST_STAGE))
                    raise(worst, stage_resistance(stage, region, low, high));
        }
        if (worst > 0)
            return HoldingResistance{worst, HoldingSource::noise_current};

        for (const le::liberty::CompiledArc &arc : cell.arcs)
            if (drives(arc))
                raise(worst, arc.steady_state_resistance[static_cast<std::size_t>(region)].value_or(0.0));
        if (worst > 0)
            return HoldingResistance{worst, HoldingSource::steady_state};

        const int out_rf = held_high(region) ? rise : fall;
        for (const le::liberty::CompiledArc &arc : cell.arcs)
        {
            if (!drives(arc))
                continue;
            const Transitions tr = transitions(arc);
            for (int in_rf : {rise, fall})
                if (tr.has[in_rf][out_rf])
                    raise(worst, driver_resistance(arc, thresholds, in_rf, out_rf, sharpest(arc, thresholds, in_rf, out_rf), load));
        }
        if (worst > 0)
            return HoldingResistance{worst * SaturatingDriver::held(slew_start(thresholds, out_rf), slew_end(thresholds, out_rf)), HoldingSource::transition};
        return std::nullopt;
    }
}
