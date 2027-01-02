#pragma once
// Which library times a cell at its supplies' voltages (plan §5.11.4): one that was
// characterized there, else two to interpolate between, where a voltage model of theirs
// allows it.

#include "delaycalc/interpolated_cell.hpp"
#include "util/error.hpp"

#include <le/liberty.hpp>

#include <le/extension.hpp>

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sta::power
{
    /// @brief The voltage at each of a cell's power pins, in the order of its pg_pins; none
    /// where it isn't known, which any library fits.
    using PinVolts = std::vector<std::optional<double>>;

    /// @brief Whether two voltages are the same: to within a millivolt.
    bool same_voltage(double a, double b);
    /// @brief The voltage that a library cell is for at its power pin called `pin`; none where it says none.
    std::optional<double> characterized(const le::liberty::CompiledCell &cell, const std::string &pin);

    struct LibraryChoice
    {
        /// @brief The library, or the one below; null: none has the cell.
        const le::liberty::CompiledLibrary *library = nullptr;
        /// @brief Where the cell has to be interpolated; none: `library` is for its voltages.
        std::optional<delaycalc::VoltagePlace> place;
        /// @brief The voltage model that allows it.
        le::StaVoltageModelId model;
        /// @brief Whether `library` is only the nearest: it is for other voltages.
        bool nearest = false;
        bool operator==(const LibraryChoice &) const = default;
    };

    /// @brief Chooses among one corner's libraries, for early or late analysis. Reads the voltage
    /// models when it is made; the libraries have to outlive it.
    class LibraryChooser
    {
    public:
        /// @brief `interpolate`: the option voltage_scaling.
        LibraryChooser(const le::Root &root, const le::liberty::CompiledLibraries &loaded, std::vector<const le::liberty::CompiledLibrary *> libraries, bool late, bool interpolate);

        /// @brief The first library whose voltages for the cell's power pins are `volts`, to
        /// within a millivolt. Else, when interpolating, the two next to it of a voltage model
        /// that has them in its range and no further apart than it was measured for. Without
        /// either STA-UPF-021, which says why. `nearest` (a voltage exception): the library whose
        /// largest difference at one of the pins is the smallest instead, then whose differences
        /// add up to the least, then the first; nothing is interpolated.
        const Result<LibraryChoice> &choose(const le::liberty::CompiledCell &cell, const PinVolts &volts, bool nearest = false);

    private:
        struct Model
        {
            le::StaVoltageModelId id;
            le::StaVoltageModelData data;
            // Empty: `refused` says why.
            std::vector<const le::liberty::CompiledLibrary *> libraries;
            std::string refused;
        };
        std::vector<const le::liberty::CompiledLibrary *> libraries_;
        const bool late_, interpolate_;
        std::vector<Model> models_;
        std::map<std::tuple<std::string, PinVolts, bool>, Result<LibraryChoice>> chosen_;

        Result<LibraryChoice> work_out(const le::liberty::CompiledCell &cell, const PinVolts &volts, bool nearest) const;
        // Nullopt where the model says nothing of the cell at these voltages; `why` then has the reason, if any.
        std::optional<LibraryChoice> between(const Model &model, const le::liberty::CompiledCell &cell, const PinVolts &volts, std::string &why) const;
    };
}
