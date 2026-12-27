#pragma once
// sta_show_spice_correlation (plan §5.16.7): how far STA is from SPICE, as text.

#include "spice/correlation.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::report
{
    /// @brief What a result is held to: it is outside when it is off by more than both
    /// this fraction of the simulator's value and this time. A margin has the time only.
    struct CorrelationLimits
    {
        double relative = 0.05;
        double time = 5e-12;
        /// @brief In place of the time, for the height of a glitch.
        double volts = 0.01;
        double of(const spice::SpiceResult &r) const;
    };

    /// @brief The results of one kind of value.
    struct CorrelationSummary
    {
        std::size_t measured = 0, failed = 0, outside = 0;
        /// @brief Of the errors, in seconds (or volts, of heights): the mean, the standard deviation, and the one
        /// furthest from 0.
        double mean = 0, spread = 0, largest = 0;
        /// @brief The same of the errors as fractions, of the results that have one.
        std::size_t fractions = 0;
        double mean_fraction = 0, spread_fraction = 0, largest_fraction = 0;
    };
    CorrelationSummary summarize(std::span<const spice::SpiceResult> results, spice::Quantity::Kind kind, const CorrelationLimits &limits);

    struct CorrelationView
    {
        CorrelationLimits limits;
        std::size_t count = 10; ///< of the largest differences, and of the failures
        double time = 1e-9;     ///< the unit
        std::string unit = "ns";
        double voltage = 1;
        std::string voltage_unit = "V";
        double capacitance = 1e-12; ///< the unit of loads, which decks of library cells have
        std::string capacitance_unit = "pF";
        int digits = 6;
    };
    std::string spice_correlation(std::span<const spice::ListedDeck> decks, std::span<const spice::SpiceResult> results, const CorrelationView &view);
    /// @brief Every result as comma-separated values, in seconds, volts and farads, after a line of titles.
    std::string spice_correlation_csv(std::span<const spice::ListedDeck> decks, std::span<const spice::SpiceResult> results);

    /// @brief The report for the command's arguments, from the files in its -dir, and the
    /// file of -csv. -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> show_spice_correlation(const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
