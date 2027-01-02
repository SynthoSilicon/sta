#pragma once
// Electrical limits of one scenario (plan §5.8.9, STA-068): each pin's
// transition and each driver's load and fanout against the tightest limit that
// the library and the constraints give it.

#include "delaycalc/delay_calc.hpp"
#include "search/arrivals.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace sta::search
{
    enum class LimitKind : std::uint8_t
    {
        max_transition,
        max_capacitance,
        min_capacitance,
        max_fanout,
    };
    inline constexpr std::size_t limit_kinds = 4;
    inline constexpr std::uint8_t limit_bit(LimitKind kind) { return static_cast<std::uint8_t>(1u << static_cast<int>(kind)); }

    /// @brief What a limit was set on.
    enum class LimitSource : std::uint8_t
    {
        library,         ///< the pin, in its library
        library_default, ///< the library, for output pins without one
        driving_cell,    ///< the library pin that set_driving_cell drives the port from
        design,
        clock,
        cell,
        pin, ///< or port
    };

    struct LimitCheck
    {
        netlist::Index pin = netlist::none;
        LimitKind kind{};
        LimitSource source{};
        /// @brief The transition with the least slack; -1 for a fanout.
        std::int8_t rf = -1;
        /// @brief Of `source`: the clock's index, the leaf or the pin.
        std::uint32_t on = netlist::none;
        /// @brief Seconds between the thresholds of DelayCalc::transition_measure(),
        /// farads, or fanout load.
        double limit = 0;
        double actual = 0;

        double slack() const { return kind == LimitKind::min_capacitance ? actual - limit : limit - actual; }
    };

    struct LimitInputs
    {
        const Arrivals &arrivals;
        /// @brief The corner's early and late bindings.
        std::shared_ptr<const graph::CornerBinding> binding[2];
        /// @brief The corner's late libraries, for set_driving_cell.
        std::span<const le::liberty::CompiledLibrary *const> libraries;
        /// @brief Bits of the kinds to check (limit_bit()).
        std::uint8_t kinds = 0b1111;
        /// @brief Also the checks that pass.
        bool passing = false;
    };

    struct LimitChecks
    {
        /// @brief By pin, then kind.
        std::vector<LimitCheck> checks;
        /// @brief By pin: the kinds it has a limit for, as bits.
        std::vector<std::uint8_t> limited;
        /// @brief By pin: on an ideal net or only on ideal clocks' networks, so not checked.
        std::vector<std::uint8_t> ideal;
        /// @brief The least slack of each kind; infinite for none.
        std::array<double, limit_kinds> worst;
    };

    /// @brief `root` is read while it runs (the constraints and the libraries' pins).
    LimitChecks check_limits(const le::Root &root, const LimitInputs &in, util::Executor *executor, util::MessageLog *messages);
}
