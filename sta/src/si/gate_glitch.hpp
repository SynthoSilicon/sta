#pragma once
// What comes out of a gate when a glitch goes into it (plan §5.10.4), from its
// CCS noise stages. Plain values in and out: no database, no graph.

#include "si/glitch.hpp"

#include <liberty/compiled.hpp>

#include <array>
#include <functional>
#include <optional>

namespace sta::si
{
    /// @brief A cell's supply and ground.
    struct Rails
    {
        double low = 0, high = 0;
        double swing() const { return high - low; }
    };

    /// @brief What comes out of an arc: by whether the output is at the input's other level, the worst
    /// over the arc's stages; empty where no stage goes that way.
    using GateGlitches = std::array<std::optional<GlitchWave>, 2>;

    /// @brief The glitch `in` at an arc's input, held high or low, after the arc's stages. The last
    /// one drives `load`, which may depend on the way the output goes: `inverted` where its level is the
    /// input's other one. Each stage is
    ///
    ///   (own + load + miller) dVout/dt = dc_current(Vin, Vout) + miller dVin/dt
    ///
    /// where `own`, its output's capacitance, is what its output_voltage waveforms need.
    /// Nothing when the library doesn't say: an arc without stages or with one that can't be used (a
    /// pass gate, one that only pulls up or down, tables missing or of other voltages than `rails`), or
    /// whose stages don't go the way of its timing_sense.
    std::optional<GateGlitches> through_arc(const liberty::CompiledArc &arc, const GlitchWave &in, bool held_high, const Rails &rails,
                                            const std::function<double(bool inverted)> &load);
}
