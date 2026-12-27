#include "upf/library_choice.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::power
{
    namespace
    {
        using liberty::CompiledCell;
        using liberty::CompiledLibrary;
        using liberty::CompiledPgPin;

        constexpr double same_volts = 1e-3;
        // Sums and differences of voltages that are the same.
        constexpr double rounding = 1e-9;

        bool same(double a, double b) { return std::abs(a - b) <= same_volts + rounding; }

        // A library's voltage for a power pin of the cell, by the pin's name.
        std::optional<double> characterized(const CompiledCell &cell, const std::string &pin)
        {
            const auto found = std::ranges::find(cell.pg_pins, pin, &CompiledPgPin::name);
            return found == cell.pg_pins.end() ? std::nullopt : found->voltage;
        }

        std::string shown(const CompiledCell &cell, const PinVolts &volts)
        {
            std::string out;
            for (std::size_t i = 0; i < volts.size(); ++i)
                if (volts[i])
                    out += std::format("{}{} at {:g} V", out.empty() ? "" : ", ", cell.pg_pins[i].name, *volts[i]);
            return out;
        }
    }

    const Result<const CompiledLibrary *> &LibraryChooser::choose(const CompiledCell &cell, const PinVolts &volts)
    {
        const auto [at, added] = chosen_.try_emplace({cell.name, volts}, nullptr);
        if (added)
            at->second = work_out(cell, volts);
        return at->second;
    }

    Result<const CompiledLibrary *> LibraryChooser::work_out(const CompiledCell &cell, const PinVolts &volts) const
    {
        std::string have;
        bool any = false;
        for (const CompiledLibrary *library : libraries_)
        {
            const CompiledCell *here = library->cell(cell.name);
            if (!here)
                continue;
            any = true;
            bool fits = true;
            std::string theirs;
            for (std::size_t i = 0; i < volts.size(); ++i)
                if (const auto v = characterized(*here, cell.pg_pins[i].name); v && volts[i])
                {
                    fits = fits && same(*v, *volts[i]);
                    theirs += std::format("{}{:g}", theirs.empty() ? "" : "/", *v);
                }
            if (fits)
                return library;
            have += std::format("{}{} ({} V)", have.empty() ? "" : ", ", library->name(), theirs);
        }
        if (!any)
            return nullptr;
        return fail("STA-UPF-021", std::format("no library has cell {} with {}: there are {}", cell.name, shown(cell, volts), have));
    }
}
