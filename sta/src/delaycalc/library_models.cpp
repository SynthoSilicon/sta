#include "delaycalc/library_models.hpp"

#include "delaycalc/variation.hpp"

#include <algorithm>
#include <string_view>
#include <tuple>
#include <utility>

namespace sta::delaycalc
{
    namespace
    {
        // Whether it has output currents, and variation.
        std::pair<bool, bool> kinds(const le::liberty::CompiledCell &cell)
        {
            using K = le::LibertyTableKind;
            return {std::ranges::any_of(cell.arcs, [](const le::liberty::CompiledArc &arc) { return arc.table(K::OUTPUT_CURRENT_RISE) || arc.table(K::OUTPUT_CURRENT_FALL); }),
                    std::ranges::any_of(cell.arcs, [](const le::liberty::CompiledArc &arc) { return varies(arc, true); })};
        }

        auto conditions(const le::liberty::CompiledLibrary &library) { return std::tie(library.data().nom_process, library.data().nom_voltage, library.data().nom_temperature); }
    }

    std::unordered_map<const le::liberty::CompiledCell *, MixedModels> mixed_models(std::span<const le::liberty::CompiledLibrary *const> libraries)
    {
        std::unordered_map<const le::liberty::CompiledCell *, MixedModels> out;
        if (libraries.size() < 2)
            return out;
        // The first library with a cell, of each set of conditions.
        std::unordered_map<std::string_view, std::vector<std::pair<const le::liberty::CompiledCell *, const le::liberty::CompiledLibrary *>>> first;
        for (const le::liberty::CompiledLibrary *library : libraries)
            for (const le::liberty::CompiledCell &cell : library->cells())
            {
                auto &seen = first[cell.name];
                const auto alike = std::ranges::find_if(seen, [&](const auto &one) { return conditions(*one.second) == conditions(*library); });
                if (alike == seen.end())
                    seen.emplace_back(&cell, library);
                else if (alike->first != &cell && kinds(*alike->first) != kinds(cell))
                    out.try_emplace(alike->first, alike->second, library);
            }
        return out;
    }

    std::string models(const le::liberty::CompiledCell &cell)
    {
        const auto [currents, variation] = kinds(cell);
        return currents && variation ? "CCS and LVF" : currents ? "CCS" : variation ? "LVF" : "NLDM";
    }
}
