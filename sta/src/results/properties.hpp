#pragma once
// Timing as computed properties (plan §3.5.3): `.sta_setup_slack` of a pin,
// `.setup_worst_slack` of a scenario and so on, worked out when they are read.

#include "engine/engine.hpp"

#include <le/extension.hpp>

namespace sta::results
{
    /// @brief The properties of pins, ports, instances, nets, scenarios, clocks and the
    /// analysis. They are of the current scenario, or without one the worst of the active
    /// ones, and bring timing up to date with the reader's view first. No value without a
    /// scenario, or when timing can't be worked out: the engine's messages say why, once.
    void register_timing_properties(le::ext::Registry &registry);

    /// @brief Lets go of the timing kept between reads if it is out of date, so that the
    /// next update can reuse its memory. For the mutation listener.
    void release_timing(le::ext::ExtensionContext &ctx, const Engine &engine);
}
