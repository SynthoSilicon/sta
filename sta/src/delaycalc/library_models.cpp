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
        std::pair<bool, bool> kinds(const liberty::CompiledCell &cell)
        {
            using K = le::LibertyTableKind;
            return {std::ranges::any_of(cell.arcs, [](const liberty::CompiledArc &arc) { return arc.table(K::OUTPUT_CURRENT_RISE) || arc.table(K::OUTPUT_CURRENT_FALL); }),
                    std::ranges::any_of(cell.arcs, [](const liberty::CompiledArc &arc) { return varies(arc, true); })};
        }

        auto conditions(const liberty::CompiledLibrary &library) { return std::tie(library.data().nom_process, library.data().nom_voltage, library.data().nom_temperature); }
    }

    std::unordered_map<const liberty::CompiledCell *, MixedModels> mixed_models(std::span<const liberty::CompiledLibrary *const> libraries)
    {
        std::unordered_map<const liberty::CompiledCell *, MixedModels> out;
        if (libraries.size() < 2)
            return out;
        std::unordered_map<std::string_view, std::pair<const liberty::CompiledCell *, const liberty::CompiledLibrary *>> first;
        for (const liberty::CompiledLibrary *library : libraries)
            for (const liberty::CompiledCell &cell : library->cells())
            {
                const auto [at, added] = first.try_emplace(cell.name, &cell, library);
                const auto &[used, its] = at->second;
                if (!added && used != &cell && conditions(*its) == conditions(*library) && kinds(*used) != kinds(cell))
                    out.try_emplace(used, its, library);
            }
        return out;
    }

    std::string models(const liberty::CompiledCell &cell)
    {
        const auto [currents, variation] = kinds(cell);
        return currents && variation ? "CCS and LVF" : currents ? "CCS" : variation ? "LVF" : "NLDM";
    }
}
