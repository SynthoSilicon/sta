#pragma once
// Which models a library has of its cells: delay tables (NLDM), output currents
// (CCS), variation (LVF). They often come as a file each for the same cells, of which a corner can only use one.

#include <le/liberty.hpp>

#include <span>
#include <string>
#include <unordered_map>

namespace sta::delaycalc
{
    /// @brief A cell in two libraries of which only one has output currents, or variation.
    struct MixedModels
    {
        const le::liberty::CompiledLibrary *first = nullptr, *second = nullptr;
    };
    /// @brief Such cells, by the cell of the first of `libraries` that has it. Libraries for other
    /// conditions (nominal process, voltage or temperature) aren't compared: a corner has several
    /// when its blocks have several supply voltages.
    std::unordered_map<const le::liberty::CompiledCell *, MixedModels> mixed_models(std::span<const le::liberty::CompiledLibrary *const> libraries);
    /// @brief The models of a cell, for a message.
    std::string models(const le::liberty::CompiledCell &cell);
}
