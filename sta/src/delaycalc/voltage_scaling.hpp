#pragma once
// Interpolating between libraries of several voltages, and measuring how far off that is
// (plan §5.11.6). Values that were looked up are interpolated, not tables, so the libraries
// may have different table points. Plain values in and out: no database.

#include "util/error.hpp"
#include "util/match.hpp"

#include <le/liberty.hpp>

#include <le/extension.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sta::delaycalc
{
    /// @brief What `value1` at `volts1` and `value2` at `volts2` give at `volts`.
    double between(le::StaVoltageMethod method, double volts1, double value1, double volts2, double value2, double volts);

    /// @brief For each of a cell's arcs, the one of another library's cell between the same pins,
    /// of the same type, sense and condition; null for none. Of several alike, the first with
    /// the first and so on.
    std::vector<const le::liberty::CompiledArc *> equal_arcs(const le::liberty::CompiledCell &cell, const le::liberty::CompiledCell &other);

    /// @brief Libraries that differ only in voltage, the lowest first.
    struct VoltageLibraries
    {
        std::vector<const le::liberty::CompiledLibrary *> libraries;
        std::vector<double> volts;
        /// @brief The supplies that have this voltage, sorted; none where the cells have no
        /// pg_pins and the libraries' nom_voltage says it.
        std::vector<std::string> rails;

        /// @brief The library below `volts` and next to it: with the one after it, those to
        /// interpolate between. Empty outside their range.
        std::optional<std::size_t> below(double volts) const;
        /// @brief The library with that voltage, to within a millivolt.
        std::optional<std::size_t> at(double volts) const;
    };

    /// @brief Puts them in order, looking at the cells that one of `cells` fits. STA-UPF-024
    /// when they have other cells, process, temperature or thresholds, when one supply has the
    /// same voltage twice, or when two supplies change apart from each other.
    Result<VoltageLibraries> voltage_libraries(std::span<const le::liberty::CompiledLibrary *const> libraries, std::span<const util::Pattern> cells);

    /// @brief How far interpolated values are from real ones.
    class VoltageErrors
    {
    public:
        enum Quantity : std::size_t
        {
            delay,
            slew,
            constraint,
            capacitance,
        };
        static constexpr std::size_t quantities = 4;

        /// @brief Of a quantity's values: fractions of the real ones, of 10 ps for a delay or
        /// transition time shorter than that; for constraints seconds.
        struct Statistics
        {
            double median = 0, p95 = 0, max = 0;
            /// @brief The share of values that is above the real one.
            double too_high = 0;
            std::size_t count = 0;
        };
        struct Margins
        {
            double early = 0, late = 0;
        };

        /// @brief The voltages that are measured, each with values of its own.
        explicit VoltageErrors(std::vector<double> volts) : volts_(std::move(volts))
        {
            for (auto &points : points_)
                points.resize(volts_.size());
        }
        const std::vector<double> &volts() const { return volts_; }

        /// @brief A value at volts()[at], and what interpolation gives by StaVoltageMethod.
        /// Left out when it can't be compared: one isn't finite, or it is a capacitance of 0.
        void add(Quantity quantity, std::size_t at, double real, double linear, double log);

        /// @brief At one voltage, or at all of them together. Empty without values.
        std::optional<Statistics> statistics(Quantity quantity, le::StaVoltageMethod method, std::optional<std::size_t> at = std::nullopt) const;
        /// @brief The method whose 95 % delay error is smaller.
        le::StaVoltageMethod method() const;
        /// @brief What interpolated delays and transition times have to be moved by, as a
        /// fraction of themselves, so that 95 % are safe at every voltage: the largest over the
        /// voltages and the two quantities.
        Margins margins(le::StaVoltageMethod method) const;
        std::size_t count() const;

    private:
        struct Point
        {
            double real;
            std::array<double, 2> interpolated; // by StaVoltageMethod
        };
        std::vector<double> volts_;
        std::array<std::vector<std::vector<Point>>, quantities> points_; // by quantity and voltage
    };

    /// @brief What was compared.
    struct Measured
    {
        VoltageErrors errors;
        std::size_t cells = 0;
        /// @brief Tables that a neighbouring library doesn't have, and the first one's cell and arc.
        std::size_t unmatched = 0;
        std::string first_unmatched;
        /// @brief The widest gap that was interpolated over.
        double max_gap = 0;
    };

    /// @brief Interpolates each library but the first and the last from the two next to it, at
    /// the points of its own tables, and compares. There have to be three or more.
    Measured leave_one_out(const VoltageLibraries &libraries, std::span<const util::Pattern> cells);
}
