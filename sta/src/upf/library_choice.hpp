#pragma once
// Which library times a cell at its supplies' voltages (plan §5.11.4): one that was
// characterized there.

#include "util/error.hpp"

#include <liberty/compiled.hpp>

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sta::power
{
    /// @brief The voltage at each of a cell's power pins, in the order of its pg_pins; none
    /// where it isn't known, which any library fits.
    using PinVolts = std::vector<std::optional<double>>;

    /// @brief Chooses among one corner's libraries, which have to outlive it.
    class LibraryChooser
    {
    public:
        explicit LibraryChooser(std::vector<const liberty::CompiledLibrary *> libraries) : libraries_(std::move(libraries)) {}

        /// @brief The first library whose voltages for the cell's power pins are `volts`, to
        /// within a millivolt; null when none has the cell at all. STA-UPF-021 when those that
        /// have it are for other voltages.
        const Result<const liberty::CompiledLibrary *> &choose(const liberty::CompiledCell &cell, const PinVolts &volts);

    private:
        std::vector<const liberty::CompiledLibrary *> libraries_;
        std::map<std::pair<std::string, PinVolts>, Result<const liberty::CompiledLibrary *>> chosen_;

        Result<const liberty::CompiledLibrary *> work_out(const liberty::CompiledCell &cell, const PinVolts &volts) const;
    };
}
