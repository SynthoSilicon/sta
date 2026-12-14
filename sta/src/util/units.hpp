#pragma once
// Physical units (plan §4.2). STA computes in SI; Tcl takes and returns
// values in the session's user units.

#include "util/error.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace sta::util
{
    enum class Quantity
    {
        time,         // seconds
        capacitance,  // farads
        resistance,   // ohms
        voltage,      // volts
        current,      // amperes
        power,        // watts
    };
    inline constexpr std::size_t quantity_count = 6;

    /// @brief The SI base unit's symbol: s, F, ohm, V, A, W.
    std::string_view si_symbol(Quantity quantity);

    /// @brief Parses a unit such as `1ns`, `10ps`, `1pf`, `1kohm`, `1mV`, `1uA`,
    /// `1nW` (the forms Liberty and SDC use) into the SI value of one such
    /// unit. The base symbol is case-insensitive; the prefix is not (`m` is
    /// milli, `M` mega). A missing number means 1.
    Result<double> parse_unit(std::string_view text, Quantity quantity);

    /// @brief A unit's name from its SI scale: 1e-9 time is `ns`, 1e-12
    /// capacitance `pF`, 1e3 resistance `kohm`; a scale with no prefix is
    /// written with its number (`10ps`).
    std::string format_unit(double scale, Quantity quantity);

    /// @brief The units Tcl values are in: for each quantity, the SI value of
    /// one user unit.
    class UserUnits
    {
    public:
        /// @brief ns, pF, kohm, V, mA, mW: used until a mode's `set_units` or
        /// a library says otherwise.
        UserUnits();

        double scale(Quantity quantity) const { return scales_[index(quantity)]; }
        void set_scale(Quantity quantity, double si_per_unit) { scales_[index(quantity)] = si_per_unit; }

        double to_si(Quantity quantity, double user_value) const { return user_value * scale(quantity); }
        double to_user(Quantity quantity, double si_value) const { return si_value / scale(quantity); }
        std::string name(Quantity quantity) const { return format_unit(scale(quantity), quantity); }

    private:
        static std::size_t index(Quantity quantity) { return static_cast<std::size_t>(quantity); }
        std::array<double, quantity_count> scales_;
    };
}
