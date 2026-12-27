#pragma once
// Which library times a cell at its supplies' voltages (plan §5.11.4): one that was
// characterized there, else two to interpolate between, where a voltage model of theirs
// allows it.

#include "delaycalc/interpolated_cell.hpp"
#include "util/error.hpp"

#include <liberty/compiled.hpp>

#include <le/extension.hpp>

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

    struct LibraryChoice
    {
        /// @brief The library, or the one below; null: none has the cell.
        const liberty::CompiledLibrary *library = nullptr;
        /// @brief Where the cell has to be interpolated; none: `library` is for its voltages.
        std::optional<delaycalc::VoltagePlace> place;
        /// @brief The voltage model that allows it.
        le::StaVoltageModelId model;
        bool operator==(const LibraryChoice &) const = default;
    };

    /// @brief Chooses among one corner's libraries, for early or late analysis. Reads the voltage
    /// models when it is made; the libraries have to outlive it.
    class LibraryChooser
    {
    public:
        /// @brief `interpolate`: the option voltage_scaling.
        LibraryChooser(const le::Root &root, const liberty::CompiledLibraries &loaded, std::vector<const liberty::CompiledLibrary *> libraries, bool late, bool interpolate);

        /// @brief The first library whose voltages for the cell's power pins are `volts`, to
        /// within a millivolt. Else, when interpolating, the two next to it of a voltage model
        /// that has them in its range and no further apart than it was measured for. Without
        /// either STA-UPF-021, which says why.
        const Result<LibraryChoice> &choose(const liberty::CompiledCell &cell, const PinVolts &volts);

    private:
        struct Model
        {
            le::StaVoltageModelId id;
            le::StaVoltageModelData data;
            // Empty: `refused` says why.
            std::vector<const liberty::CompiledLibrary *> libraries;
            std::string refused;
        };
        std::vector<const liberty::CompiledLibrary *> libraries_;
        const bool late_, interpolate_;
        std::vector<Model> models_;
        std::map<std::pair<std::string, PinVolts>, Result<LibraryChoice>> chosen_;

        Result<LibraryChoice> work_out(const liberty::CompiledCell &cell, const PinVolts &volts) const;
        // Nullopt where the model says nothing of the cell at these voltages; `why` then has the reason, if any.
        std::optional<LibraryChoice> between(const Model &model, const liberty::CompiledCell &cell, const PinVolts &volts, std::string &why) const;
    };
}
