#pragma once
// The clocks' pulses of one scenario (plan §5.8.7, STA-065): how long each clock
// stays high and low at the pins it gets to, and how often it comes, against
// what the library and set_min_pulse_width ask for there.

#include "search/slacks.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace sta::search
{
    enum class PulseKind : std::uint8_t
    {
        high,   ///< from a rising edge to the falling one after it
        low,    ///< from a falling edge to the rising one after it
        period, ///< from an edge to the next one alike
        skew,   ///< from an edge at another pin of the cell to the one after it here: a maximum
    };
    inline constexpr std::size_t pulse_kinds = 4;
    inline constexpr std::uint8_t pulse_bit(PulseKind kind) { return static_cast<std::uint8_t>(1u << static_cast<int>(kind)); }

    /// @brief What a minimum was set on.
    enum class PulseSource : std::uint8_t
    {
        library, ///< the pin, in its library
        design,
        clock,
        cell,
        pin,
    };

    /// @brief One clock's pulse at one pin. Times in seconds.
    struct PulseCheck
    {
        netlist::Index pin = netlist::none;
        PulseKind kind{};
        PulseSource source{};
        /// @brief Of `source`: the leaf or the pin.
        std::uint32_t on = netlist::none;
        int clock = -1;
        /// @brief The shortest there is between the two edges at the clock's source; for
        /// a skew the longest.
        double ideal = 0;
        /// @brief The arrivals of the edge that starts the pulse, late, and of the
        /// one that ends it, early, after their own edges. 0 for a period. For a skew
        /// the first is early and the second late.
        double opens = 0;
        double closes = 0;
        /// @brief The pessimism in those two: they are at the same pin.
        double credit = 0;
        /// @brief set_clock_jitter: -duty_cycle, or -cycle for a period.
        double jitter = 0;
        double limit = 0;
        /// @brief Of a skew: the pin it is measured from.
        netlist::Index from = netlist::none;
        /// @brief One end of it: the edge at the clock's source, and where it gets to
        /// (ClockNetwork::points()) as which transition there; point -1 for a period.
        struct End
        {
            int edge = delaycalc::rise;
            int point = -1;
            int rf = delaycalc::rise;
        };
        End start, end;

        /// @brief With statistical timing, how much worse than its mean the width, period
        /// or skew is taken.
        double variation = 0;

        double sign() const { return kind == PulseKind::skew ? -1 : 1; }
        double actual() const { return ideal + closes - opens + sign() * (credit - jitter - variation); }
        double slack() const { return sign() * (actual() - limit); }
    };

    struct PulseChecks
    {
        /// @brief Each pin's worst clock, by pin, then kind.
        std::vector<PulseCheck> checks;
        /// @brief By pin: the kinds that were checked, as bits.
        std::vector<std::uint8_t> checked;
        /// @brief By pin: it has a minimum that some clock, or all for want of one
        /// that gets there, wasn't checked against: the width isn't known. Or a
        /// largest skew from a pin that has no clock in common.
        std::vector<std::uint8_t> unchecked;
        /// @brief By pin: the kinds it has a limit for, as bits, checked or not. Also at
        /// constant pins, and by timing groups that are switched off in the mode. A library's widths and
        /// periods for a pin that is no clock pin (a reset's) only where a clock gets to it.
        std::vector<std::uint8_t> limited;
        /// @brief The least slack of each kind; infinite for none.
        std::array<double, pulse_kinds> worst;
    };

    /// @brief `root` is read while it runs (the constraints and the libraries'
    /// pins). `kinds`: bits of those to check. `passing`: also those that pass.
    PulseChecks check_pulses(const le::Root &root, const Slacks &slacks, std::uint8_t kinds, bool passing, util::Executor *executor, util::MessageLog *messages);
}
